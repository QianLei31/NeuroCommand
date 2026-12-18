#pragma once

#include <QColor>
#include <QtGlobal>

namespace ccv2 {

// Shared activity colour ramp for every 16 x 16 ADC map (sidebar overview and
// start-up check), so the same quantity never appears in two palettes.
inline QColor activityRampColor(double intensity)
{
    intensity = qBound(0.0, intensity, 1.0);
    if (intensity < 0.5) {
        const double t = intensity / 0.5;
        return QColor::fromRgbF(0.03, 0.10 + 0.28 * t, 0.24 + 0.48 * t);
    }
    const double t = (intensity - 0.5) / 0.5;
    // Meet the blue ramp at exactly 0.5; floating-point noise must not switch hues.
    const double green = t < 0.35 ? 0.38 + 0.42 * t / 0.35 : 0.80 - 0.42 * (t - 0.35);
    return QColor::fromRgbF(0.03 + 0.90 * t, green, 0.72 * (1.0 - t));
}

}  // namespace ccv2
