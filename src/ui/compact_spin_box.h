#pragma once

#include <QDoubleSpinBox>

namespace ccv2 {

// Keeps full precision (exact source clocks, fractional cut-offs) but hides
// trailing zeros: "20000 Hz" instead of "20000.000000 Hz".
class CompactDoubleSpinBox : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;

protected:
    QString textFromValue(double value) const override
    {
        QString text = QDoubleSpinBox::textFromValue(value);
        const QString point = locale().decimalPoint();
        if (!point.isEmpty() && text.contains(point)) {
            while (text.endsWith(QLatin1Char('0'))) text.chop(1);
            if (text.endsWith(point)) text.chop(point.size());
        }
        return text;
    }
};

}  // namespace ccv2
