#include "service/register_verification.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QSaveFile>
#include <QSet>
#include <QTcpSocket>
#include <QUuid>
#include <QtEndian>

namespace ccv2 {
quint16 independentRecValue(quint16 original, int channel) {
    constexpr int bits[] = {1, 5, 0, 6, 7, 8, 9, 10};
    quint16 value = original & (0xfff ^ 0x7e3);
    for (int i = 0; i < 8; ++i) value |= ((channel >> i) & 1) << bits[i];
    return value;
}

bool loadRegisterRecovery(const QString &path, QJsonObject *metadata,
                          QVector<RegisterReadback> *rows, QString *error) {
    QFile file(path);
    auto fail = [error](const QString &text) { if (error) *error = text; return false; };
    if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024)
        return fail(QStringLiteral("恢复快照无法读取或超过16 MiB"));
    QJsonParseError parseError;
    const auto object = QJsonDocument::fromJson(file.readAll(), &parseError).object();
    if (parseError.error != QJsonParseError::NoError || object.value("schema") != QStringLiteral("nl-rec-recovery-v1") ||
        !object.value("restore_required").isBool()) return fail(QStringLiteral("恢复快照格式损坏，禁止自动写入"));
    if (metadata) *metadata = object;
    const auto entries = object.value("registers").toArray();
    if (entries.size() != 256 || object.value("host").toString().isEmpty() ||
        object.value("port").toInt() < 1 || object.value("port").toInt() > 65535 ||
        (object.value("reply_bytes").toInt() != 12 && object.value("reply_bytes").toInt() != 4100))
        return fail(QStringLiteral("恢复快照地址/协议/通道数不合法"));
    QVector<RegisterReadback> decoded(256);
    for (int ch = 0; ch < 256; ++ch) {
        const auto entry = entries[ch].toObject();
        const int rec = entry.value("rec").toInt(-1), dac = entry.value("dac_known").toInt(-1), hp = entry.value("d_hp").toInt(-1);
        if (entry.value("adc").toInt(-1) != ch || !entry.value("valid").toBool() ||
            rec < 0 || rec > 4095 || dac < 0 || dac > 65534 || hp < 0 || hp > 15)
            return fail(QStringLiteral("恢复快照通道 %1 无效").arg(ch));
        auto &r = decoded[ch]; r.rec = rec; r.dac = dac | (entry.value("cb_ok").toInt() & 1); r.dHp = hp; r.valid = true;
        r.recReply = QByteArray::fromHex(entry.value("rec_reply_hex").toString().toLatin1());
        r.dacReply = QByteArray::fromHex(entry.value("dac_reply_hex").toString().toLatin1());
        // The saved REC must agree with its original wire evidence.
        quint16 wireRec = 0; quint8 wireHp = 0; QString why;
        if (!decodeRegisterReply(r.recReply, 1, ch, &wireRec, &wireHp, &why) || wireRec != r.rec || wireHp != r.dHp)
            return fail(QStringLiteral("恢复快照通道 %1 与原始回包不一致").arg(ch));
    }
    if (rows) *rows = std::move(decoded);
    return true;
}

namespace {
bool atomicJson(const QString &path, const QJsonObject &data) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
    return file.write(bytes) == bytes.size() && file.commit();
}

class VerificationWire {
public:
    VerificationWire(const QString &host, int port, int size, int spacing, int timeout,
                     std::atomic_bool &cancel, QFile &journal)
        : host(host), port(port), size(size), spacing(spacing), timeout(timeout), cancel(cancel), journal(journal) {
        socket.setProxy(QNetworkProxy::NoProxy); socket.setReadBufferSize(8192);
    }
    bool open(bool restoring) {
        socket.abort(); socket.connectToHost(host, port);
        QElapsedTimer timer; timer.start();
        while (socket.state() != QAbstractSocket::ConnectedState && timer.elapsed() < timeout && (restoring || !cancel)) {
            socket.waitForConnected(50);
            if (socket.state() == QAbstractSocket::UnconnectedState) break;
        }
        healthy = socket.state() == QAbstractSocket::ConnectedState;
        if (!healthy) error = socket.errorString();
        socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
        return healthy;
    }
    bool record(const QJsonObject &entry) {
        const QByteArray line = QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
        const bool ok = journal.write(line) == line.size() && journal.flush();
        if (!ok) logFailed = true;
        return ok;
    }
    bool exchange(quint32 command, QByteArray &reply, bool restoring) {
        while (last.isValid() && last.elapsed() < spacing && (restoring || !cancel)) QThread::msleep(5);
        if (!restoring && cancel) { error = QStringLiteral("用户取消"); return false; }
        const QString hex = QString::number(command, 16).rightJustified(8, '0');
        if (!record({{"event", "intent"}, {"stage", stage}, {"command", hex},
                     {"utc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}}) && !restoring) {
            error = QStringLiteral("无法保存命令日志，停止测试并恢复"); return false;
        }
        last.start(); const QByteArray bytes = "spi" + hex.toLatin1();
        if (socket.write(bytes) != bytes.size()) { healthy = false; error = socket.errorString(); return false; }
        QElapsedTimer timer; timer.start();
        while (socket.bytesToWrite() && timer.elapsed() < timeout && (restoring || !cancel)) socket.waitForBytesWritten(50);
        reply.clear(); timer.restart();
        while (reply.size() < size && timer.elapsed() < timeout && (restoring || !cancel)) {
            reply += socket.read(size - reply.size());
            if (reply.size() == size || socket.state() != QAbstractSocket::ConnectedState) break;
            socket.waitForReadyRead(50);
        }
        healthy = reply.size() == size && qFromLittleEndian<quint32>(reply.constData()) == 3;
        const bool logged = record({{"event", "reply"}, {"stage", stage}, {"command", hex},
                                    {"reply_hex", QString::fromLatin1(reply.toHex())}, {"complete", healthy}});
        if (!healthy) { error = QStringLiteral("SPI回包不完整/包头错误；%1/%2 B").arg(reply.size()).arg(size); return false; }
        if (!logged && !restoring) { error = QStringLiteral("命令日志写入失败"); return false; }
        if (!restoring && cancel) { error = QStringLiteral("用户取消"); return false; }
        return true;
    }
    bool writeRec(int channel, quint16 value, bool restoring) {
        QByteArray reply;
        return exchange(0, reply, restoring) &&
               exchange((4u << 26) | (quint32(channel) << 16) | value, reply, restoring) && exchange(0, reply, restoring);
    }
    bool readRec(int channel, quint16 &value, quint8 &hp, QByteArray &reply, bool restoring) {
        QByteArray ignored;
        if (!exchange(0, ignored, restoring) || !exchange((1u << 26) | (quint32(channel) << 16), ignored, restoring) ||
            !exchange(0, reply, restoring)) return false;
        if (!decodeRegisterReply(reply, 1, channel, &value, &hp, &error)) { healthy = false; return false; }
        return true;
    }
    bool healthy = false, logFailed = false;
    QString error, stage;
private:
    QString host;
    int port, size, spacing, timeout;
    std::atomic_bool &cancel;
    QFile &journal;
    QTcpSocket socket;
    QElapsedTimer last;
};
}

RegisterVerificationWorker::RegisterVerificationWorker(QString host, int port, int bytes,
        QVector<RegisterReadback> original, QString recoveryPath, QString chipId, bool recoveryOnly, QObject *parent)
    : QThread(parent), m_host(std::move(host)), m_recoveryPath(std::move(recoveryPath)),
      m_chipId(std::move(chipId)), m_port(port), m_replyBytes(bytes),
      m_original(std::move(original)), m_recoveryOnly(recoveryOnly) {}

void RegisterVerificationWorker::run() {
    restorationConfirmed = !m_recoveryOnly;
    needsRecovery = m_recoveryOnly;
    if (m_recoveryOnly) {
        QJsonObject previous; QString why; QVector<RegisterReadback> saved;
        if (!loadRegisterRecovery(m_recoveryPath, &previous, &saved, &why) ||
            !previous.value("restore_required").toBool() ||
            previous.value("host").toString().compare(m_host, Qt::CaseInsensitive) != 0 ||
            previous.value("port").toInt() != m_port || previous.value("reply_bytes").toInt() != m_replyBytes ||
            previous.value("chip_id").toString() != m_chipId) {
            error = QStringLiteral("恢复快照或目标身份不匹配，未写入：%1").arg(why); return;
        }
        m_original = std::move(saved);
    }
    if (!m_recoveryOnly && QFile::exists(m_recoveryPath)) {
        QJsonObject previous; QString why;
        if (!loadRegisterRecovery(m_recoveryPath, &previous, nullptr, &why) || previous.value("restore_required").toBool()) {
            needsRecovery = true; restorationConfirmed = false;
            error = QStringLiteral("已有未解决的恢复快照，禁止覆盖或再次测试：%1").arg(why); return;
        }
    }
    if ((m_replyBytes != 12 && m_replyBytes != 4100) || m_original.size() != 256) {
        error = QStringLiteral("验证参数无效"); return;
    }
    QJsonArray baseline, evidence;
    QSet<int> unique;
    QVector<quint16> targets(256);
    for (int ch = 0; ch < 256; ++ch) {
        const auto &r = m_original[ch];
        quint16 rec = 0; quint8 hp = 0; QString why;
        if (!r.valid || r.stimulationActive() || !decodeRegisterReply(r.recReply, 1, ch, &rec, &hp, &why) || rec != r.rec || hp != r.dHp) {
            error = QStringLiteral("CH%1 原始读回不完整或刺激输出未禁用，未进行测试写入").arg(ch); return;
        }
        targets[ch] = independentRecValue(r.rec, ch); unique.insert(targets[ch]);
        baseline.append(registerReadbackJson(ch, r));
        evidence.append(QJsonObject{{"adc", ch}, {"block", ch / 4}, {"local", ch % 4}, {"original_rec", r.rec},
                                    {"target_rec", targets[ch]}, {"tested", false}, {"restored", false}});
    }
    if (unique.size() != 256) { error = QStringLiteral("测试值不是256个唯一值"); return; }
    const QString directory = QFileInfo(m_recoveryPath).absolutePath();
    if (!QDir().mkpath(directory)) { error = QStringLiteral("恢复目录无法创建，未写芯片"); return; }
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString journalPath = QDir(directory).filePath(QStringLiteral("rec_check_%1.jsonl").arg(id));
    QFile journal(journalPath);
    if (!journal.open(QIODevice::WriteOnly | QIODevice::NewOnly)) { error = QStringLiteral("验证日志无法创建"); return; }
    QJsonObject snapshot{{"schema", "nl-rec-recovery-v1"}, {"restore_required", true}, {"host", m_host},
                         {"port", m_port}, {"reply_bytes", m_replyBytes}, {"chip_id", m_chipId}, {"registers", baseline},
                         {"journal", journalPath}, {"utc", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    // The snapshot must exist before even a possibly-successful timed-out write.
    if (!m_recoveryOnly) {
        if (!atomicJson(m_recoveryPath, snapshot) || !atomicJson(journalPath + QStringLiteral(".snapshot.json"), snapshot)) {
            error = QStringLiteral("原配置落盘失败，未写芯片");
            snapshot["restore_required"] = false;
            needsRecovery = QFile::exists(m_recoveryPath) && !atomicJson(m_recoveryPath, snapshot);
            return;
        }
    }
    needsRecovery = true;
    VerificationWire wire(m_host, m_port, m_replyBytes, commandSpacingMs, timeoutMs, m_cancel, journal);
    bool mutations = m_recoveryOnly;
    int done = 0;
    if (!m_recoveryOnly && wire.open(false)) {
        wire.stage = QStringLiteral("写入唯一REC");
        bool ok = true;
        for (int ch = 0; ch < 256 && ok; ++ch) {
            if (m_cancel) { wire.error = QStringLiteral("用户取消"); ok = false; break; }
            mutations = true; restorationConfirmed = false;
            emit stageProgress(wire.stage, ch, done, 1024, false);
            ok = wire.writeRec(ch, targets[ch], false); ++done;
        }
        wire.stage = QStringLiteral("全表读回核对");
        for (int ch = 0; ch < 256 && ok; ++ch) {
            quint16 actual = 0; quint8 hp = 0; QByteArray reply;
            emit stageProgress(wire.stage, ch, done, 1024, false);
            ok = wire.readRec(ch, actual, hp, reply, false); ++done;
            if (ok) {
                auto row = evidence[ch].toObject(); row["actual_rec"] = actual; row["actual_d_hp"] = hp;
                row["tested"] = actual == targets[ch] && hp == m_original[ch].dHp;
                evidence[ch] = row;
                if (!row["tested"].toBool()) {
                    wire.error = QStringLiteral("CH%1 期望REC %2 / D_HP %3，实际 %4 / %5")
                        .arg(ch).arg(targets[ch], 3, 16, QLatin1Char('0')).arg(m_original[ch].dHp)
                        .arg(actual, 3, 16, QLatin1Char('0')).arg(hp);
                    ok = false;
                }
            }
        }
        verified = ok && !m_cancel;
        if (!verified) error = wire.error.isEmpty() ? QStringLiteral("用户取消") : wire.error;
    } else if (!m_recoveryOnly) error = wire.error;

    if (mutations) {
        restorationConfirmed = false;
        wire.stage = QStringLiteral("恢复原REC（不可中断）");
        emit stageProgress(wire.stage, 0, 512, 1024, true);
        // A cancelled/partial reply cannot share framing with restoration.
        bool restored = wire.healthy || wire.open(true);
        for (int ch = 0; ch < 256 && restored; ++ch) {
            emit stageProgress(wire.stage, ch, 512 + ch, 1024, true);
            restored = wire.writeRec(ch, m_original[ch].rec, true);
        }
        restoredRows = m_original;
        for (auto &r : restoredRows) { r.valid = false; r.stable = false; }
        bool allMatch = restored;
        wire.stage = QStringLiteral("全表确认恢复");
        for (int ch = 0; ch < 256 && restored; ++ch) {
            quint16 actual = 0; quint8 hp = 0; QByteArray reply;
            emit stageProgress(wire.stage, ch, 768 + ch, 1024, true);
            if (!wire.readRec(ch, actual, hp, reply, true)) { restored = false; allMatch = false; break; }
            const bool match = actual == m_original[ch].rec && hp == m_original[ch].dHp;
            auto row = evidence[ch].toObject(); row["restored_rec"] = actual; row["restored_d_hp"] = hp; row["restored"] = match; evidence[ch] = row;
            auto &r = restoredRows[ch]; r.rec = actual; r.dHp = hp; r.recReply = reply; r.valid = true; r.stable = match;
            r.readUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            allMatch = allMatch && match;
        }
        restorationConfirmed = restored && allMatch;
        if (!restorationConfirmed) error += QStringLiteral("\n恢复未确认：%1；保留快照 %2").arg(wire.error, m_recoveryPath);
    }
    report = {{"pattern", "256_unique_REC_mask_0x7E3_single_round"}, {"rec_verified", verified},
              {"restoration_confirmed", restorationConfirmed}, {"recovery_only", m_recoveryOnly},
              {"dac_write_check", "skipped_original_amplitude_bit0_unknown"}, {"ct_readback", "unsupported"},
              {"channels", evidence}, {"journal", journalPath}, {"recovery_snapshot", m_recoveryPath},
              {"error", error}, {"utc", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    wire.record({{"event", "result"}, {"result", report}});
    if (restorationConfirmed) {
        snapshot["restore_required"] = false;
        snapshot["result"] = report;
        if (atomicJson(m_recoveryPath, snapshot)) needsRecovery = false;
        else error += QStringLiteral("\n恢复已读回确认，但恢复记录无法落盘，继续保持操作锁定");
    }
    report["recovery_required"] = needsRecovery;
    report["error"] = error;
    emit stageProgress(needsRecovery ? QStringLiteral("恢复未确认") : QStringLiteral("检查结束"), 255, 1024, 1024, false);
}
} // namespace ccv2
