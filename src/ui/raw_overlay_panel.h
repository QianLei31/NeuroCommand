#pragma once
#include <QWidget>
#include <memory>
namespace ccv2 {
class ChannelAddressState;
class ObservationGroup;
class SessionHub;
struct ThemePalette;
class RawOverlayPanel : public QWidget {
public:
    RawOverlayPanel(SessionHub *hub, ChannelAddressState *channels, QWidget *parent=nullptr);
    ~RawOverlayPanel() override;
    void setObservationGroup(ObservationGroup *group);
    void setTheme(const ThemePalette &palette);
    void onActivated();
    void onDeactivated();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
}
