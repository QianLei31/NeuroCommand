#pragma once

#include <QVector>

namespace ccv2 {

// Immutable source coordinates travel with the bytes through queue eviction
// and timeline resets. Empty indices denote an unstamped, standalone producer.
struct StreamBlockInfo {
    quint64 epoch{0};
    QVector<qint64> frameIndices;

    int wordBytes{4};
    bool groupedTag20{false}; // original transport/file width, not the internal slot size
    bool recordingPadding{false}; // Recorder-only synthetic block.
    qint64 recordedGapBefore{0};  // Known padding omitted from replay before this block.

    bool valid() const { return !frameIndices.isEmpty(); }
    qint64 firstFrame() const { return frameIndices.first(); }
    qint64 nextFrame() const { return frameIndices.last() + 1; }
};

}  // namespace ccv2
