#pragma once

#include <QString>
#include <QVector>
#include <algorithm>

namespace ccv2 {

struct SessionGap {
    qint64 firstFrame{0}, count{0};
    qint64 endFrame() const { return firstFrame + count; }
};

inline auto nextSessionGap(const QVector<SessionGap> &gaps, qint64 frame) {
    return std::upper_bound(gaps.cbegin(), gaps.cend(), frame,
        [](qint64 value, const SessionGap &gap) { return value < gap.endFrame(); });
}

struct SessionPartInfo {
    QString fileName;
    qint64 bytes{0};
    qint64 frames{0};
    QVector<SessionGap> gaps; // Offsets within this part, never ADC-code based.
};

struct SessionMetadata {
    QString source{QStringLiteral("live")};
    QString host;
    int controlPort{0};
    int dataPort{0};
    QString command{QStringLiteral("ctre")};
    double sampleRate{20000.0};
    QString createdAt;
    int wordBytes{4};
    bool groupedTag20{false};
    qint64 frameOrigin{0};
    qint64 triggerFrame{-1}, triggerFileIndex{-1};
    // Hardware TDM state at recording time. tdmKnown stays false for
    // manifests written before these fields existed. tdmEvenFirst is a legacy
    // field name whose V6 meaning is now true=display pair 0/2, false=pair 1/3.
    bool tdmKnown{false};
    bool tdmEnabled{false};
    bool tdmEvenFirst{true};
};

struct SessionIntegrity {
    qint64 upstreamMissingFrames{0};
    qint64 repeatedFrames{0};
    qint64 irregularJumps{0};
    qint64 intraFrameMismatchFrames{0};
    bool clean() const {
        return upstreamMissingFrames == 0 && repeatedFrames == 0 &&
               irregularJumps == 0 && intraFrameMismatchFrames == 0;
    }
};

struct SessionManifestData {
    SessionMetadata metadata;
    QVector<SessionPartInfo> parts;
    qint64 totalBytes{0};
    qint64 totalFrames{0};
    qint64 ingressDroppedFrames{0};
    qint64 recordingDroppedFrames{0};
    SessionIntegrity integrity;
    bool active{false};
    bool complete{false};
    QString stopReason;
    QString endedAt;
};

struct SessionInputPart {
    QString path;
    qint64 frames{0};
    qint64 startFrame{0};
};

struct SessionInput {
    QVector<SessionInputPart> parts;
    QVector<SessionGap> gaps; // File-frame offsets across the resolved parts.
    SessionMetadata metadata;
    bool hasManifest{false};
    qint64 totalFrames{0};
    qint64 ignoredTailBytes{0};
    QString warning;
};

class SessionManifest {
public:
    static bool resolveInput(const QString &path, double fallbackSampleRate,
                             SessionInput *input, QString *error = nullptr, int bareWordBytes = 4, bool bareTagged = false);
    static bool write(const QString &folderPath,
                      const SessionManifestData &data,
                      QString *error = nullptr);
    static bool read(const QString &folderOrManifest,
                     SessionManifestData *data,
                     QString *error = nullptr);
};

}  // namespace ccv2
