#include "io/session_manifest.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include "core/wire_format.h"

namespace ccv2 {

namespace {

QString manifestPath(const QString &folderOrManifest)
{
    const QFileInfo info(folderOrManifest);
    if (info.isDir()) {
        return QDir(info.absoluteFilePath()).filePath(QStringLiteral("session.json"));
    }
    if (info.fileName().compare(QStringLiteral("session.json"), Qt::CaseInsensitive) == 0) {
        return info.absoluteFilePath();
    }
    return QDir(info.absolutePath()).filePath(QStringLiteral("session.json"));
}

qint64 jsonInt64(const QJsonObject &object, const QString &key, qint64 fallback = 0)
{
    const QJsonValue value = object.value(key);
    if (value.isString()) {
        bool ok = false;
        const qint64 parsed = value.toString().toLongLong(&ok);
        return ok ? parsed : fallback;
    }
    return value.isDouble() ? static_cast<qint64>(value.toDouble()) : fallback;
}

}  // namespace

bool SessionManifest::write(const QString &folderPath,
                            const SessionManifestData &data,
                            QString *error)
{
    QJsonObject format;
    format.insert(QStringLiteral("channels"), kChannelsTotal);
    format.insert(QStringLiteral("bytes_per_point"), data.metadata.wordBytes);
    format.insert(QStringLiteral("frame_bytes"), wireFrameBytes(data.metadata.wordBytes));
    format.insert(QStringLiteral("adc_bits"), kAdcBits);
    format.insert(QStringLiteral("vref_volts"), kVref);
    format.insert(QStringLiteral("timestamp_shift"), kTimestampShift);
    format.insert(QStringLiteral("timestamp_bits"), counterBits(data.metadata.wordBytes,data.metadata.groupedTag20));
    format.insert(QStringLiteral("endianness"), QStringLiteral("little"));
    format.insert("wire_profile", data.metadata.groupedTag20 ? "d28_tag20" : data.metadata.wordBytes==2 ? "u16_count4" : "u32_count20");
    format.insert(QStringLiteral("layout"), data.metadata.groupedTag20 ? QStringLiteral("A5D:count20 / 8 nibbles LSB first / 32 copies; adc[11:0]") : data.metadata.wordBytes == 2 ? QStringLiteral("counter[15:12],adc[11:0]") : QStringLiteral("timestamp[31:12],adc[11:0]"));

    QJsonObject source;
    source.insert(QStringLiteral("type"), data.metadata.source);
    source.insert(QStringLiteral("host"), data.metadata.host);
    source.insert(QStringLiteral("control_port"), data.metadata.controlPort);
    source.insert(QStringLiteral("data_port"), data.metadata.dataPort);
    source.insert(QStringLiteral("command"), data.metadata.command);
    source.insert(QStringLiteral("sample_rate_hz"), data.metadata.sampleRate);
    source.insert(QStringLiteral("frame_origin"), QString::number(data.metadata.frameOrigin));
    if (data.metadata.triggerFrame >= 0) {
        source.insert("trigger_frame", QString::number(data.metadata.triggerFrame));
        source.insert("trigger_file_index", QString::number(data.metadata.triggerFileIndex));
    }
    source.insert(QStringLiteral("tdm_enabled"), data.metadata.tdmEnabled);
    source.insert(QStringLiteral("tdm_pair_02"), data.metadata.tdmEvenFirst);
    // Legacy key retained so older V6 builds can still open new recordings.
    source.insert(QStringLiteral("tdm_even_first"), data.metadata.tdmEvenFirst);

    QJsonArray parts;
    for (const SessionPartInfo &part : data.parts) {
        QJsonObject item;
        item.insert(QStringLiteral("file"), part.fileName);
        item.insert(QStringLiteral("bytes"), QString::number(part.bytes));
        item.insert(QStringLiteral("frames"), QString::number(part.frames));
        if (!part.gaps.isEmpty()) {
            QJsonArray gaps;
            for (const auto &g : part.gaps)
                gaps.append(QJsonObject{{"first_frame",QString::number(g.firstFrame)},{"count",QString::number(g.count)}});
            item.insert("gaps", gaps);
        }
        parts.append(item);
    }

    QJsonObject root;
    root.insert(QStringLiteral("schema_version"), 1);
    root.insert(QStringLiteral("created_at"), data.metadata.createdAt);
    root.insert(QStringLiteral("ended_at"), data.endedAt);
    root.insert(QStringLiteral("active"), data.active);
    root.insert(QStringLiteral("complete"), data.complete);
    root.insert(QStringLiteral("stop_reason"), data.stopReason);
    root.insert(QStringLiteral("format"), format);
    root.insert(QStringLiteral("source"), source);
    root.insert(QStringLiteral("parts"), parts);
    root.insert(QStringLiteral("total_bytes"), QString::number(data.totalBytes));
    root.insert(QStringLiteral("total_frames"), QString::number(data.totalFrames));
    root.insert(QStringLiteral("ingress_dropped_frames"),
                QString::number(data.ingressDroppedFrames));
    root.insert(QStringLiteral("recording_dropped_frames"),
                QString::number(data.recordingDroppedFrames));
    root.insert(QStringLiteral("upstream_missing_frames"), QString::number(data.integrity.upstreamMissingFrames));
    root.insert(QStringLiteral("timestamp_repeated_frames"), QString::number(data.integrity.repeatedFrames));
    root.insert(QStringLiteral("timestamp_irregular_jumps"), QString::number(data.integrity.irregularJumps));
    root.insert(QStringLiteral("intra_frame_mismatch_frames"), QString::number(data.integrity.intraFrameMismatchFrames));

    QDir().mkpath(folderPath);
    QSaveFile file(QDir(folderPath).filePath(QStringLiteral("session.json")));
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    if (file.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0) {
        if (error) *error = file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

bool SessionManifest::read(const QString &folderOrManifest,
                           SessionManifestData *data,
                           QString *error)
{
    if (!data) {
        if (error) *error = QStringLiteral("null manifest output");
        return false;
    }

    *data = SessionManifestData{};
    QFile file(manifestPath(folderOrManifest));
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) *error = parseError.errorString();
        return false;
    }

    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("schema_version")).toInt(-1) != 1) {
        if (error) *error = QStringLiteral("不支持的 session.json schema_version");
        return false;
    }
    const QJsonValue formatValue = root.value(QStringLiteral("format"));
    if (!formatValue.isObject()) {
        if (error) *error = QStringLiteral("session.json 缺少 format");
        return false;
    }
    const QJsonObject format = formatValue.toObject();
    const int wordBytes = format.value("bytes_per_point").toInt(-1);
    data->metadata.wordBytes = wordBytes;
    const QString profile=format.value("wire_profile").toString();
    data->metadata.groupedTag20=profile=="d28_tag20";
    if(!profile.isEmpty() && profile!=(wordBytes==4?"u32_count20":"u16_count4") && !(wordBytes==2 && data->metadata.groupedTag20)) {
        if(error)*error=QStringLiteral("不支持的采样协议或元数据字长冲突");return false;
    }
    if (format.value(QStringLiteral("channels")).toInt(-1) != kChannelsTotal ||
        !validWordBytes(wordBytes) ||
        format.value("timestamp_bits").toInt(counterBits(wordBytes,data->metadata.groupedTag20)) != counterBits(wordBytes,data->metadata.groupedTag20) ||
        format.value("timestamp_shift").toInt(12) != 12 || format.value("adc_bits").toInt(12) != 12 ||
        format.value(QStringLiteral("frame_bytes")).toInt(-1) != wireFrameBytes(wordBytes) ||
        format.value(QStringLiteral("endianness")).toString().compare(
            QStringLiteral("little"), Qt::CaseInsensitive) != 0) {
        if (error) {
            *error = QStringLiteral("session.json 数据格式与256CH/16-bit 或 32-bit little-endian 帧格式不兼容");
        }
        return false;
    }

    const QJsonObject source = root.value(QStringLiteral("source")).toObject();
    data->metadata.source = source.value(QStringLiteral("type")).toString(QStringLiteral("live"));
    data->metadata.host = source.value(QStringLiteral("host")).toString();
    data->metadata.controlPort = source.value(QStringLiteral("control_port")).toInt();
    data->metadata.dataPort = source.value(QStringLiteral("data_port")).toInt();
    data->metadata.command = source.value(QStringLiteral("command")).toString(QStringLiteral("ctre"));
    data->metadata.sampleRate = source.value(QStringLiteral("sample_rate_hz")).toDouble(20000.0);
    data->metadata.frameOrigin = qMax<qint64>(0, jsonInt64(source, QStringLiteral("frame_origin")));
    data->metadata.triggerFrame = source.contains("trigger_frame") ? jsonInt64(source, "trigger_frame") : -1;
    data->metadata.triggerFileIndex = source.contains("trigger_file_index") ? jsonInt64(source,"trigger_file_index") : -1;
    if (data->metadata.sampleRate <= 0.0) {
        if (error) *error = QStringLiteral("session.json 的 sample_rate_hz 无效");
        return false;
    }
    data->metadata.tdmKnown = source.contains(QStringLiteral("tdm_enabled"));
    data->metadata.tdmEnabled =
        source.value(QStringLiteral("tdm_enabled")).toBool(false);
    data->metadata.tdmEvenFirst = source.contains(QStringLiteral("tdm_pair_02"))
                                      ? source.value(QStringLiteral("tdm_pair_02")).toBool(true)
                                      : source.value(QStringLiteral("tdm_even_first")).toBool(true);
    data->metadata.createdAt = root.value(QStringLiteral("created_at")).toString();
    data->endedAt = root.value(QStringLiteral("ended_at")).toString();
    data->active = root.value(QStringLiteral("active")).toBool(false);
    data->complete = root.value(QStringLiteral("complete")).toBool(false);
    data->stopReason = root.value(QStringLiteral("stop_reason")).toString();
    data->totalBytes = jsonInt64(root, QStringLiteral("total_bytes"));
    data->totalFrames = jsonInt64(root, QStringLiteral("total_frames"));
    data->ingressDroppedFrames =
        jsonInt64(root, QStringLiteral("ingress_dropped_frames"));
    data->recordingDroppedFrames =
        jsonInt64(root, QStringLiteral("recording_dropped_frames"));
    data->integrity.upstreamMissingFrames = jsonInt64(root, QStringLiteral("upstream_missing_frames"));
    data->integrity.repeatedFrames = jsonInt64(root, QStringLiteral("timestamp_repeated_frames"));
    data->integrity.irregularJumps = jsonInt64(root, QStringLiteral("timestamp_irregular_jumps"));
    data->integrity.intraFrameMismatchFrames = jsonInt64(root, QStringLiteral("intra_frame_mismatch_frames"));

    data->parts.clear();
    const QJsonValue partsValue = root.value(QStringLiteral("parts"));
    if (!partsValue.isArray()) {
        if (error) *error = QStringLiteral("session.json 缺少 parts 数组");
        return false;
    }
    const QJsonArray parts = partsValue.toArray();
    for (const QJsonValue &value : parts) {
        if (!value.isObject()) {
            if (error) *error = QStringLiteral("session.json 的 parts 项不是对象");
            return false;
        }
        const QJsonObject item = value.toObject();
        SessionPartInfo part;
        part.fileName = item.value(QStringLiteral("file")).toString();
        part.bytes = jsonInt64(item, QStringLiteral("bytes"));
        part.frames = jsonInt64(item, QStringLiteral("frames"));
        if (item.contains("gaps") && !item.value("gaps").isArray()) {
            if (error) *error = QStringLiteral("分卷缺口列表格式无效");
            return false;
        }
        qint64 previousEnd = 0;
        for (const auto &v : item.value("gaps").toArray()) {
            const auto entry = v.toObject();
            auto rangeInteger=[&](const QString &key) {
                const auto value=entry.value(key);
                return value.isDouble() ? value.toInteger(-1) : jsonInt64(entry,key,-1);
            };
            const SessionGap g{rangeInteger("first_frame"),rangeInteger("count")};
            if (g.firstFrame < previousEnd || g.count <= 0 || g.firstFrame > part.frames ||
                g.count > part.frames - g.firstFrame) {
                if (error) *error = QStringLiteral("分卷补零区间无效: %1").arg(part.fileName);
                return false;
            }
            part.gaps.append(g);
            previousEnd = g.endFrame();
        }
        const QFileInfo partNameInfo(part.fileName);
        if (part.fileName.isEmpty() || partNameInfo.isAbsolute() ||
            part.fileName.contains(QStringLiteral(".."))) {
            if (error) *error = QStringLiteral("session.json 包含无效分片路径");
            return false;
        }
        data->parts.push_back(part);
    }
    if (data->parts.isEmpty()) {
        if (error) *error = QStringLiteral("session.json 没有可用分片");
        return false;
    }
    return true;
}

bool SessionManifest::resolveInput(const QString &path, double fallbackSampleRate,
                                   SessionInput *input, QString *error, int bareWordBytes, bool bareTagged)
{
    if (!input) return false;
    *input = {};
    if (!validWordBytes(bareWordBytes)) { if(error)*error=QStringLiteral("无效采样字长"); return false; }
    input->metadata.wordBytes = bareWordBytes;
    input->metadata.groupedTag20=bareWordBytes==2 && bareTagged;
    input->metadata.sampleRate = qMax(1.0, fallbackSampleRate);
    const QFileInfo selected(path);
    const bool explicitSession = selected.isDir() ||
        selected.fileName().compare(QStringLiteral("session.json"), Qt::CaseInsensitive) == 0;
    const QString candidate = manifestPath(path);
    SessionManifestData manifest;
    if (QFileInfo::exists(candidate)) {
        if (!read(candidate, &manifest, error)) return false;
        const QDir folder(QFileInfo(candidate).absolutePath());
        bool member = explicitSession;
        for (const auto &part : manifest.parts) {
            if (QFileInfo(folder.filePath(part.fileName)).canonicalFilePath() ==
                    selected.canonicalFilePath() && !selected.canonicalFilePath().isEmpty()) {
                member = true;
            }
        }
        if (member) {
            input->hasManifest = true;
            input->metadata = manifest.metadata;
            const int frameSize = wireFrameBytes(input->metadata.wordBytes);
            if (!manifest.complete) input->warning = QStringLiteral("该 Session 数据可能不完整：%1；源起始帧 %2，保存 %3 帧，入口/写盘/上游缺帧 %4/%5/%6")
                .arg(manifest.stopReason).arg(manifest.metadata.frameOrigin).arg(manifest.totalFrames)
                .arg(manifest.ingressDroppedFrames).arg(manifest.recordingDroppedFrames).arg(manifest.integrity.upstreamMissingFrames);
            for (const auto &part : manifest.parts) {
                const QFileInfo info(folder.filePath(part.fileName));
                if (!info.isFile()) {
                    if (error) *error = QStringLiteral("Session 分片不存在: %1").arg(info.absoluteFilePath());
                    return false;
                }
                if (manifest.complete &&
                    (info.size() != part.bytes || info.size() % frameSize != 0 || info.size() / frameSize != part.frames)) {
                    if (error) *error = QStringLiteral("Session 分片大小与元数据不一致: %1").arg(info.fileName());
                    return false;
                }
                const qint64 frames = info.size() / frameSize;
                for (const auto &gap : part.gaps) {
                    if (gap.endFrame() > frames) {
                        if (error) *error = QStringLiteral("补零区间超出实际分卷长度: %1").arg(part.fileName);
                        return false;
                    }
                    input->gaps.append({input->totalFrames + gap.firstFrame, gap.count});
                }
                input->parts.push_back({info.absoluteFilePath(), frames, input->totalFrames});
                input->totalFrames += frames;
                input->ignoredTailBytes += info.size() % frameSize;
            }
            qint64 located = 0;
            for (const auto &gap : input->gaps) located += gap.count;
            if (manifest.ingressDroppedFrames > located)
                input->warning += QStringLiteral(" 入口丢帧位置不全，掩码仅标记已知补零。");
        }
    } else if (explicitSession) {
        if (error) *error = QStringLiteral("Session 缺少 session.json");
        return false;
    }
    if (!input->hasManifest) {
        if (!selected.isFile()) {
            if (error) *error = QStringLiteral("BIN 文件不存在: %1").arg(path);
            return false;
        }
        input->totalFrames = selected.size() / wireFrameBytes(bareWordBytes);
        input->ignoredTailBytes = selected.size() % wireFrameBytes(bareWordBytes);
        input->parts.push_back({selected.absoluteFilePath(), input->totalFrames, 0});
    }
    if (input->ignoredTailBytes > 0) {
        input->warning += QStringLiteral(" 分片残尾已分别忽略 (%1 B)").arg(input->ignoredTailBytes);
    }
    if (input->totalFrames == 0) {
        if (error) *error = QStringLiteral("没有完整数据帧");
        return false;
    }
    return true;
}

}  // namespace ccv2
