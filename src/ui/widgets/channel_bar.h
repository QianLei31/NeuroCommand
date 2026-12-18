#pragma once
#include <QWidget>
#include <QColor>
#include <QTimer>
#include "network/data_sorter.h"
#include "core/threadsafe_queue.h"

class QTreeWidget;
class QPushButton;
class QLabel;

namespace ccv2 {
class SessionHub;
class ObservationGroup;
class ActivityMapView;
struct ThemePalette;

class ChannelBar : public QWidget {
    Q_OBJECT
public:
    ChannelBar(SessionHub *hub, ObservationGroup *group, QWidget *parent=nullptr);
    ~ChannelBar() override;
    void setTheme(const ThemePalette &palette);
    void setModeControlState(const QString &status,const QString &tip,bool enabled,bool fileMode);
signals:
    void openObservation();
protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    void rebuildPinList();
    void syncPinFocus();
    void unsubscribeMetrics();
    SessionHub *m_hub;
    ObservationGroup *m_group;
    QTreeWidget *m_pins=nullptr;
    QPushButton *m_directMode=nullptr,*m_tdmMode=nullptr;
    QLabel *m_modeStatus=nullptr;
    QColor m_plotBackground{QStringLiteral("#15191a")};
    ActivityMapView *m_map;
    QTimer m_refresh;
    std::shared_ptr<ThreadSafeQueue<QByteArray>> m_queue;
    std::shared_ptr<RealtimeStreamState> m_state;
    std::atomic_bool m_stop{false};
    DataSorter *m_sorter=nullptr;
    quint64 m_seen=0;
};
}

