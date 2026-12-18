#include "network/replay_controller.h"

#include <algorithm>
#include <QPointer>
#include <QtConcurrent>
#include <QtEndian>

#include "core/wire_format.h"
#include "core/channel_routing.h"

namespace ccv2 {
namespace {
constexpr int kTickMs = 25;
constexpr qint64 kIndexStride = 4096;
quint32 timestampAt(const char *frame) {
    return (qFromLittleEndian<quint32>(frame) >> kTimestampShift) & 0xFFFFFu;
}
}

ReplayController::ReplayController(std::shared_ptr<ThreadSafeQueue<QByteArray>> queue, QObject *parent)
    : QObject(parent), m_queue(std::move(queue)), m_frameBytes(kFrameBytes) {
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(kTickMs);
    connect(&m_timer, &QTimer::timeout, this, &ReplayController::tick);
}

ReplayController::~ReplayController() { close(); }

bool ReplayController::open(const QString &binFile, double sampleRate, int bareWordBytes, bool bareTagged) {
    close();
    if (!loadParts(binFile, sampleRate, bareWordBytes,bareTagged) || !openPart(0)) return false;
    m_sourcePath = binFile;
    emit positionChanged(0, m_totalFrames);
    return true;
}

void ReplayController::cancelSeek() {
    ++m_seekGeneration;
    if (m_seekCancel) m_seekCancel->store(true);
    if (m_seekFuture.isRunning()) m_seekFuture.waitForFinished();
    m_seeking = false;
    m_playAfterSeek = false;
}

void ReplayController::close() {
    cancelSeek();
    pause();
    m_file.close();
    m_parts.clear();
    m_gaps.clear();
    m_gapBefore=0;
    m_checkpoints.clear();
    m_partIndex = -1;
    m_sourcePath.clear();
    m_warning.clear();
    m_error.clear();
    m_totalFrames = m_curFrame = 0;
    m_frameAccum = 0.0;
    m_pendingChunk.clear();
    m_pendingInfo = {};
    m_pendingFrames = 0;
    if (m_backpressured) {
        m_backpressured = false;
        emit backpressureChanged(false);
    }
}

void ReplayController::play() {
    if (m_seeking) { m_playAfterSeek = true; return; }
    if (m_parts.isEmpty() || m_timer.isActive()) return;
    if (m_curFrame >= m_totalFrames) {
        m_playAfterSeek = true;
        seekFrame(0);
        return;
    }
    if (!m_file.isOpen() || !m_error.isEmpty()) return;
    m_clock.restart();
    m_timer.start();
    emit playingChanged(true);
}

void ReplayController::pause() {
    m_playAfterSeek = false;
    if (!m_timer.isActive()) return;
    m_timer.stop();
    emit playingChanged(false);
}

void ReplayController::togglePlay() {
    if (m_timer.isActive() || (m_seeking && m_playAfterSeek)) pause();
    else play();
}

void ReplayController::applySeek(qint64 frame, const FrameTimestampReconciler &timeline) {
    int index = m_parts.size() - 1;
    for (int i = 0; i < m_parts.size(); ++i) {
        if (frame < m_parts[i].startFrame + m_parts[i].frames) { index = i; break; }
    }
    if (!openPart(index)) { failPlayback(m_error); return; }
    const qint64 local = qBound<qint64>(0, frame - m_parts[index].startFrame, m_parts[index].frames);
    if (!m_file.seek(local * m_frameBytes)) {
        failPlayback(QStringLiteral("回放定位失败: %1").arg(m_file.errorString()));
        return;
    }
    const bool resume = m_playAfterSeek;
    m_seeking = false;
    m_playAfterSeek = false;
    m_curFrame = frame;
    m_gapBefore = 0;
    m_readerTimeline = timeline;
    m_pendingChunk.clear();
    m_pendingInfo = {};
    m_pendingFrames = 0;
    m_frameAccum = 0.0;
    m_queue->clear();
    emit timelinePositioned(timeline.nextIndex());
    emit positionChanged(m_curFrame, m_totalFrames);
    if (resume && frame < m_totalFrames) play();
}

void ReplayController::seekFrame(qint64 frame) {
    if (m_parts.isEmpty()) return;
    const bool resume = m_timer.isActive() || m_playAfterSeek;
    pause();
    cancelSeek();
    m_playAfterSeek = resume;
    m_error.clear();
    frame = qBound<qint64>(0, frame, m_totalFrames);
    m_queue->clear();
    m_pendingChunk.clear();
    m_pendingInfo = {};
    m_pendingFrames = 0;
    if (m_backpressured) { m_backpressured = false; emit backpressureChanged(false); }
    emit seekStarted(frame);

    auto checkpoint = m_checkpoints.upperBound(frame);
    --checkpoint;
    if (checkpoint.key() == frame) { applySeek(frame, checkpoint.value()); return; }

    const int diskFrame = m_frameBytes;
    const bool tagged=m_tagged;
    m_seeking = true;
    m_seekCancel = std::make_shared<std::atomic_bool>(false);
    const auto cancel = m_seekCancel;
    const auto parts = m_parts;
    const auto gaps = m_gaps;
    const qint64 beginFrame = checkpoint.key();
    const auto beginTimeline = checkpoint.value();
    const quint64 generation = m_seekGeneration;
    QPointer<ReplayController> self(this);
    // Scan only the not-yet-indexed prefix off-thread, retaining sparse
    // checkpoints instead of loading the whole recording into memory.
    m_seekFuture = QtConcurrent::run([self, cancel, parts, gaps, beginFrame, beginTimeline, frame, generation, diskFrame, tagged]() {
        auto timeline = beginTimeline;
        qint64 cursor = beginFrame;
        QMap<qint64, FrameTimestampReconciler> added;
        QString error;
        for (const auto &part : parts) {
            if (cursor >= frame || cancel->load()) break;
            if (cursor >= part.startFrame + part.frames) continue;
            QFile input(part.path);
            if (!input.open(QIODevice::ReadOnly) ||
                !input.seek((cursor - part.startFrame) * diskFrame)) {
                error = QStringLiteral("无法索引回放分片: %1").arg(part.path);
                break;
            }
            while (error.isEmpty() && cursor < frame && cursor < part.startFrame + part.frames && !cancel->load()) {
                const qint64 count = qMin(kIndexStride, qMin(frame - cursor, part.startFrame + part.frames - cursor));
                const QByteArray bytes = input.read(count * diskFrame);
                if (bytes.size() != count * diskFrame) {
                    error = QStringLiteral("回放分片被截断或读取失败: %1").arg(part.path);
                    break;
                }
                for (qint64 f = 0; f < count; ++f, ++cursor) {
                    if (cursor % kIndexStride == 0) added.insert(cursor, timeline);
                    const auto g = nextSessionGap(gaps, cursor);
                    if (g != gaps.cend() && g->firstFrame <= cursor) { timeline.skipFrames(1); continue; }
                    const char *p = bytes.constData() + f*diskFrame;
                    quint32 count=0;
                    if(tagged && !readD28Counter(p,count)){error=QStringLiteral("seek: invalid /28 tag at frame %1").arg(cursor);break;}
                    timeline.advance(tagged?count:diskFrame==512?qFromLittleEndian<quint16>(p)>>12:timestampAt(p));
                }
            }
            if (!error.isEmpty()) break;
        }
        if (cancel->load() || !self) return;
        QMetaObject::invokeMethod(self, [self, generation, frame, timeline, added, error]() {
            if (!self || self->m_seekGeneration != generation) return;
            if (!error.isEmpty()) { self->failPlayback(error); return; }
            for (auto it = added.cbegin(); it != added.cend(); ++it)
                self->m_checkpoints.insert(it.key(), it.value());
            self->applySeek(frame, timeline);
        }, Qt::QueuedConnection);
    });
}

void ReplayController::seekFraction(double frac) { seekFrame(static_cast<qint64>(qBound(0.0, frac, 1.0) * m_totalFrames)); }
void ReplayController::skipSeconds(double seconds) { seekFrame(m_curFrame + static_cast<qint64>(seconds * m_fs)); }
void ReplayController::jumpToStart() { seekFrame(0); }
void ReplayController::jumpToEnd() { seekFrame(m_totalFrames); }

bool ReplayController::loadParts(const QString &path, double fallbackRate, int bareWordBytes, bool bareTagged) {
    SessionInput input;
    if (!SessionManifest::resolveInput(path, fallbackRate, &input, &m_error, bareWordBytes,bareTagged)) return false;
    m_frameBytes = wireFrameBytes(input.metadata.wordBytes);
    m_tagged=input.metadata.groupedTag20;
    m_readerTimeline.setWordBytes(m_tagged?4:input.metadata.wordBytes);
    m_parts = input.parts;
    m_gaps = input.gaps;
    m_totalFrames = input.totalFrames;
    m_triggerIndex = input.metadata.triggerFileIndex < m_totalFrames ? input.metadata.triggerFileIndex : -1;
    m_fs = input.metadata.sampleRate;
    m_tdmKnown = input.hasManifest && input.metadata.tdmKnown;
    m_tdmEnabled = input.metadata.tdmEnabled;
    m_tdmEvenFirst = input.metadata.tdmEvenFirst;
    m_warning = input.warning;
    m_readerTimeline.reset(input.metadata.frameOrigin);
    m_checkpoints.insert(0, m_readerTimeline);
    return true;
}

bool ReplayController::openPart(int index) {
    if (index < 0 || index >= m_parts.size()) return false;
    m_file.close();
    m_file.setFileName(m_parts[index].path);
    if (!m_file.open(QIODevice::ReadOnly)) {
        m_error = QStringLiteral("无法打开回放分片 %1: %2").arg(m_file.fileName(), m_file.errorString());
        return false;
    }
    m_partIndex = index;
    return true;
}

QByteArray ReplayController::readFrames(qint64 count) {
    QByteArray out;
    while (count > 0 && m_partIndex >= 0 && m_partIndex < m_parts.size()) {
        const qint64 remaining = m_parts[m_partIndex].frames - m_file.pos() / m_frameBytes;
        if (remaining <= 0) {
            if (!openPart(m_partIndex + 1)) break;
            continue;
        }
        const qint64 take = qMin(count, remaining);
        const QByteArray chunk = m_file.read(take * m_frameBytes);
        if (chunk.size() != take * m_frameBytes) {
            m_error = QStringLiteral("回放分片被截断或读取失败: %1").arg(m_file.fileName());
            return {};
        }
        out.append(chunk);
        count -= take;
    }
    return out;
}

bool ReplayController::deliverPending() {
    if (m_pendingChunk.isEmpty()) return true;
    const auto pushed=m_queue->pushResult(m_pendingChunk,false,nullptr,m_pendingInfo);
    if(pushed==QueuePushResult::TooLarge){
        failPlayback(QStringLiteral("回放数据块超过队列字节上限，已停止回放"));return false;
    }
    if (pushed==QueuePushResult::WouldBlock) {
        if (!m_backpressured) { m_backpressured = true; emit backpressureChanged(true); }
        return false;
    }
    if (m_backpressured) { m_backpressured = false; emit backpressureChanged(false); }
    m_curFrame += m_pendingFrames;
    m_frameAccum = qMax(0.0, m_frameAccum - m_pendingFrames);
    m_pendingChunk.clear();
    m_pendingInfo = {};
    m_pendingFrames = 0;
    emit positionChanged(m_curFrame, m_totalFrames);
    return true;
}

void ReplayController::failPlayback(const QString &message) {
    m_error = message;
    m_seeking = false;
    pause();
    m_pendingChunk.clear();
    m_pendingInfo = {};
    m_pendingFrames = 0;
    emit errorOccurred(message);
}

void ReplayController::tick() {
    if (!m_file.isOpen() || m_seeking) return;
    if (!deliverPending()) { m_clock.restart(); return; }
    const qint64 elapsed = qMax<qint64>(1, m_clock.restart());
    m_frameAccum = qMin(m_frameAccum + m_fs * elapsed / 1000.0, qMax(4.0, m_fs * 0.25));
    while (m_curFrame < m_totalFrames) {
        const qint64 remaining = m_totalFrames - m_curFrame;
        // Bound individual queue items without capping the 1x sample rate.
        qint64 count = qMin<qint64>(4096, qMin<qint64>(static_cast<qint64>(m_frameAccum), remaining));
        if (count < remaining) count -= count % kTdmPhaseCount;
        const auto gap = nextSessionGap(m_gaps, m_curFrame);
        const bool invalid = gap != m_gaps.cend() && gap->firstFrame <= m_curFrame;
        if (gap != m_gaps.cend())
            count = qMin(count, (invalid ? gap->endFrame() : gap->firstFrame) - m_curFrame);
        if (count <= 0) break;
        m_pendingChunk = readFrames(count);
        if (!m_error.isEmpty() || m_pendingChunk.size() != count * m_frameBytes) {
            failPlayback(m_error.isEmpty() ? QStringLiteral("回放数据读取不完整") : m_error);
            return;
        }
        if (invalid) {
            m_readerTimeline.skipFrames(count);
            m_gapBefore += count;
            m_curFrame += count;
            m_frameAccum -= count;
            m_pendingChunk.clear();
            emit positionChanged(m_curFrame, m_totalFrames);
            continue;
        }
        m_pendingChunk = expandWireWords(m_pendingChunk, wordBytes(),m_tagged);
        if(m_pendingChunk.isEmpty()){failPlayback(QStringLiteral("回放 /28 tag 不匹配，块起始帧 %1").arg(m_curFrame));return;}
        m_pendingInfo.groupedTag20=m_tagged;
        m_pendingInfo.wordBytes = wordBytes();
        m_pendingFrames = count;
        m_pendingInfo.epoch = m_epoch;
        m_pendingInfo.recordedGapBefore = m_gapBefore;
        m_gapBefore=0;
        m_pendingInfo.frameIndices.reserve(static_cast<qsizetype>(count));
        for (qint64 f = 0; f < count; ++f) {
            if ((m_curFrame + f) % kIndexStride == 0) m_checkpoints.insert(m_curFrame + f, m_readerTimeline);
            m_pendingInfo.frameIndices.push_back(m_readerTimeline.advance(timestampAt(m_pendingChunk.constData() + f * kFrameBytes)));
        }
        if (!deliverPending()) break;
    }
    if (m_curFrame >= m_totalFrames && m_pendingChunk.isEmpty()) {
        pause();
        emit finished();
    }
}

}  // namespace ccv2
