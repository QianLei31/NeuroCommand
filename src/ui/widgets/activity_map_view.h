#pragma once
#include <QWidget>
#include <QVector>
#include <QColor>
#include <QMap>
#include <QSet>

#include "core/observation_group.h"
#include "src/network/data_sorter.h"
#include "src/theme/theme_manager.h"

namespace ccv2 {

/// Row-major ADC overview with selectable source-relative TDM slots.
class ActivityMapView : public QWidget {
    Q_OBJECT
public:
    enum MetricMode {
        MetricRms = 0,
        MetricP2p = 1,
        MetricMean = 2,
        MetricSaturation = 3,
    };

    explicit ActivityMapView(QWidget *parent = nullptr);

    void setPalette(const ThemePalette &palette);
    void setPaletteColors(const QMap<QString, QString> &palette);
    void setHighlights(const QVector<ObservationChannel> &pins, ObservationChannel focus);
    QString valueText(ObservationChannel lane) const;
    void setMetricMode(int mode);
    void setTdmDisplay(bool enabled, bool pair02);
    void clearMetrics();
    double maxRms() const;

signals:
    void channelClicked(int globalChannel);
    void lanePicked(int adc,int relativeSlot);

public slots:
    void onChannelMetrics(int globalChannel, double rms, double p2p, bool saturated, bool packetLoss);
    void setMetrics(const QVector<RealtimeChannelMetric> &metrics);
    void setTdmMetrics(const QVector<RealtimeChannelMetric> &metrics);

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    struct ChannelState {
        double mean = 0.0;
        double rms = 0.0;
        double p2p = 0.0;
        bool saturated = false;
        bool packetLoss = false;
        bool valid = false;
        bool displaySkipped = false;
    };
    QColor emptyTileColor() const;
    bool isPinned(ObservationChannel lane) const;
    const ChannelState &stateFor(ObservationChannel lane) const;
    QColor colorFromPalette(const QString &key, const QColor &fallback) const;
    QColor activityColor(double intensity) const;
    double metricValue(const ChannelState &state) const;
    double metricMax() const;
    QString metricName() const;
    QString metricScaleText() const;
    QColor colorForState(const ChannelState &state,
                         const QColor &warning,
                         const QColor &error) const;
    QRectF mapRect() const;
    ObservationChannel laneAt(const QPointF &point) const;

    QVector<ChannelState> m_states;  // size = 256
    QVector<ChannelState> m_tdmStates;  // ADC * 4 + source-relative slot
    QSet<int> m_pinnedAdcs, m_pinnedSlots;
    ObservationChannel m_focus;
    ThemePalette m_palette;
    QMap<QString, QString> m_paletteColors;
    double m_maxRms = 1.0;
    double m_maxP2p = 1.0;
    double m_tdmMaxRms = 1.0;
    double m_tdmMaxP2p = 1.0;
    int m_metricMode{MetricRms};
    bool m_tdmDisplay{false};
    bool m_pair02{true};
};

} // namespace ccv2
