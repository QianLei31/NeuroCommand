#include "io/session_recorder.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStorageInfo>
#include <QTextStream>

#include "core/wire_format.h"

namespace ccv2 {

QString SessionRecorder::uniqueFolderPath(const QString &baseDir, const QString &folderName)
{
    QDir base(baseDir);
    const QString requested = folderName.trimmed().isEmpty()
                                  ? QStringLiteral("v6_%1").arg(
                                        QDateTime::currentDateTime().toString(
                                            QStringLiteral("yyyyMMdd_HHmmss")))
                                  : folderName.trimmed();
    QString candidate = base.filePath(requested);
    int suffix = 1;
    while (QFileInfo::exists(candidate)) {
        candidate = base.filePath(
            QStringLiteral("%1_%2").arg(requested).arg(suffix++, 3, 10, QLatin1Char('0')));
    }
    return candidate;
}

QString SessionRecorder::start(const QString &baseDir,
                               const QString &folderName,
                               qint64 maxBytesPerFile,
                               const SessionMetadata &metadata) {
    QMutexLocker locker(&m_mutex);
    if (m_file.isOpen()) {
        m_file.close();
    }

    QDir base(baseDir);
    if (!base.exists()) {
        if (!base.mkpath(QStringLiteral("."))) {
            return QString();
        }
    }

    m_folderPath = uniqueFolderPath(base.absolutePath(), folderName);
    if (!QDir().mkpath(m_folderPath)) {
        return QString();
    }
    if (!validWordBytes(metadata.wordBytes)) return {};
    const int frameSize = wireFrameBytes(metadata.wordBytes);
    m_maxBytesPerFile =
        maxBytesPerFile > 0
            ? qMax<qint64>(frameSize,
                           (maxBytesPerFile / frameSize) * frameSize)
            : 0;
    m_partIndex = 0;
    m_currentBytes = 0;
    m_totalBytes = 0;
    m_paddingFrames = 0;
    m_parts.clear();
    m_metadata = metadata;
    if (m_metadata.createdAt.isEmpty()) {
        m_metadata.createdAt = QDateTime::currentDateTime().toString(Qt::ISODate);
    }

    if (!openPart()) {
        return QString();
    }

    QFile meta(QDir(m_folderPath).filePath(QStringLiteral("metadata.txt")));
    if (meta.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QTextStream ts(&meta);
        ts << "created_at: " << m_metadata.createdAt << "\n";
        ts << "format: uint" << metadata.wordBytes*8 << " little-endian interleaved 256ch\n";
        ts << "frame_bytes: " << frameSize << "\n";
        ts << "sample_rate_hz: " << m_metadata.sampleRate << "\n";
        ts << "adc_bits: " << kAdcBits << "\n";
        ts << "vref_volts: " << kVref << "\n";
        if(metadata.groupedTag20) ts << "counter: 20-bit accepted frame counter in 32 repeated A5D tags\n";
        else ts << "counter: bits[" << metadata.wordBytes*8-1 << ":12]\n";
        ts << "split_bytes: " << m_maxBytesPerFile << "\n";
    }

    if (!writeManifest(true, false, QStringLiteral("recording"), 0, 0)) {
        m_file.close();
        return QString();
    }
    return m_folderPath;
}

bool SessionRecorder::openPart() {
    if (m_file.isOpen()) {
        // QFile buffers writes: on a full disk write() can succeed while
        // flush() is what actually fails. A failed rotation flush means the
        // previous part is truncated — treat it as a write failure.
        const bool flushOk = m_file.flush();
        m_file.close();
        if (!flushOk) {
            return false;
        }
    }
    const QString name = (m_maxBytesPerFile > 0)
        ? QStringLiteral("ADC_DATA_%1.bin").arg(m_partIndex, 4, 10, QLatin1Char('0'))
        : QStringLiteral("ADC_DATA.bin");
    m_file.setFileName(QDir(m_folderPath).filePath(name));
    m_currentBytes = 0;
    if (!m_file.open(QIODevice::WriteOnly)) {
        return false;
    }
    SessionPartInfo part;
    part.fileName = name;
    m_parts.push_back(part);
    return true;
}

bool SessionRecorder::write(const QByteArray &rawBytes, bool padding) {
    QMutexLocker locker(&m_mutex);
    if (!m_file.isOpen() || rawBytes.isEmpty() ||
        rawBytes.size() % kFrameBytes != 0) {
        return false;
    }

    const auto diskBytes = packWireWords(rawBytes, m_metadata.wordBytes, m_metadata.groupedTag20);
    if(diskBytes.isEmpty())return false;
    const int frameSize = wireFrameBytes(m_metadata.wordBytes);
    qint64 offset = 0;
    while (offset < diskBytes.size()) {
        if (m_maxBytesPerFile > 0 && m_currentBytes >= m_maxBytesPerFile) {
            ++m_partIndex;
            if (!openPart()) {
                return false;
            }
            if (!writeManifest(true,
                               false,
                               QStringLiteral("recording"),
                               0,
                               0)) {
                return false;
            }
        }

        qint64 bytesToWrite = diskBytes.size() - offset;
        if (m_maxBytesPerFile > 0) {
            bytesToWrite =
                qMin(bytesToWrite, m_maxBytesPerFile - m_currentBytes);
        }
        bytesToWrite = (bytesToWrite / frameSize) * frameSize;
        if (bytesToWrite <= 0) {
            return false;
        }

        const qint64 written = m_file.write(diskBytes.constData() + offset, bytesToWrite);
        if (written != bytesToWrite) {
            return false;
        }
        offset += written;
        m_currentBytes += written;
        m_totalBytes += written;
        SessionPartInfo &part = m_parts.last();
        if (padding) {
            const qint64 count = written / frameSize;
            if (!part.gaps.isEmpty() && part.gaps.last().endFrame() == part.frames)
                part.gaps.last().count += count;
            else
                part.gaps.push_back({part.frames, count});
            m_paddingFrames += count;
        }
        part.bytes += written;
        part.frames += written / frameSize;
    }
    return !padding || writeManifest(true, false, QStringLiteral("recording"), m_paddingFrames, 0);
}

bool SessionRecorder::setFrameOrigin(qint64 origin) {
    QMutexLocker locker(&m_mutex);
    m_metadata.frameOrigin = qMax<qint64>(0, origin);
    return writeManifest(true, false, QStringLiteral("recording"), 0, 0);
}

bool SessionRecorder::writeManifest(bool active,
                                    bool complete,
                                    const QString &reason,
                                    qint64 ingressDroppedFrames,
                                    qint64 recordingDroppedFrames,
                                    const SessionIntegrity &integrity)
{
    SessionManifestData manifest;
    manifest.metadata = m_metadata;
    manifest.parts = m_parts;
    manifest.totalBytes = m_totalBytes;
    manifest.totalFrames = m_totalBytes / wireFrameBytes(m_metadata.wordBytes);
    manifest.ingressDroppedFrames = qMax(ingressDroppedFrames, m_paddingFrames);
    manifest.recordingDroppedFrames = recordingDroppedFrames;
    manifest.integrity = integrity;
    manifest.active = active;
    manifest.complete = complete && !m_paddingFrames;
    manifest.stopReason = reason;
    if (!active) {
        manifest.endedAt = QDateTime::currentDateTime().toString(Qt::ISODate);
    }
    return SessionManifest::write(m_folderPath, manifest);
}

bool SessionRecorder::stop(bool complete,
                           const QString &reason,
                           qint64 ingressDroppedFrames,
                           qint64 recordingDroppedFrames,
                           const SessionIntegrity &integrity) {
    QMutexLocker locker(&m_mutex);
    bool flushOk = true;
    if (m_file.isOpen()) {
        // A failed final flush means tail data never reached the disk; the
        // manifest must not claim the session is complete with inflated byte
        // counts (replay/export would silently read truncated data).
        flushOk = m_file.flush();
        m_file.close();
    }
    if (!m_folderPath.isEmpty()) {
        const bool manifestOk =
            writeManifest(false,
                          complete && flushOk && integrity.clean(),
                          flushOk ? reason : QStringLiteral("final_flush_failed"),
                          ingressDroppedFrames,
                          recordingDroppedFrames, integrity);
        return manifestOk && flushOk;
    }
    return flushOk;
}

qint64 SessionRecorder::freeSpaceBytes(const QString &dir) {
    QFileInfo probe(QDir(dir).absolutePath());
    while (!probe.exists() && !probe.absolutePath().isEmpty() &&
           probe.absoluteFilePath() != probe.absolutePath()) {
        probe.setFile(probe.absolutePath());
    }
    QStorageInfo info(probe.absoluteFilePath());
    return info.isValid() ? info.bytesAvailable() : -1;
}

}  // namespace ccv2
