#pragma once

#include <QComboBox>
#include <QIcon>
#include <QPushButton>
#include <QPainter>
#include <QPixmap>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QScrollArea>
#include <QVBoxLayout>

namespace ccv2 {

// Both plot pages use the same compact sidebar as the instrument controls.
inline QVBoxLayout *addPlotSidebar(QHBoxLayout *row, const char *name, QScrollArea **pane=nullptr) {
    auto *scroll=new QScrollArea;
    if (pane) *pane=scroll;
    scroll->setObjectName(QString::fromLatin1(name));
    scroll->setFixedWidth(300);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *body=new QWidget;
    body->setProperty("role","page-control-panel");
    auto *column=new QVBoxLayout(body);
    column->setContentsMargins(0,0,6,0);
    column->setSpacing(6);
    scroll->setWidget(body);
    row->addWidget(scroll);
    return column;
}

inline QFormLayout *addPlotSection(QVBoxLayout *column, const QString &name) {
    auto *group=new QGroupBox(name);
    group->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    auto *form=new QFormLayout(group);
    form->setContentsMargins(8,8,8,6);
    form->setHorizontalSpacing(8);
    form->setVerticalSpacing(5);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    column->addWidget(group);
    return form;
}

inline QComboBox *observationSource(QWidget *parent=nullptr) {
    auto *source=new QComboBox(parent);
    source->setObjectName("observationSource");
    source->addItem(QStringLiteral("共享观察组"));
    source->addItem(QStringLiteral("本页自选"));
    source->setToolTip(QStringLiteral("共享组为空时使用本页选择。只影响显示，不改变硬件选区和录制触发。"));
    return source;
}

inline bool followsObservation(const QComboBox *source) {return source && source->currentIndex()==0;}

inline void compactPlotButton(QPushButton *button) {
    button->setProperty("variant","secondary");
    button->setProperty("role","plot-tool");
    button->setFixedSize(32,28);
    button->setIconSize(QSize(16,16));
}

enum class PlotTool { Pause, Resume, ResetZoom, Observe, Remove, Pin, More, Settings, Info };
inline auto &plotToolColors() {
    static std::pair<QColor,QColor> colors{QColor("#91a0b0"),QColor("#58626e")};
    return colors;
}
inline QIcon plotToolIcon(PlotTool tool) {
    QIcon icon;
    const auto &colors=plotToolColors();
    for(const auto &entry:{std::pair{colors.first,QIcon::Normal},std::pair{colors.second,QIcon::Disabled}}){
        QPixmap pm(32,32);pm.setDevicePixelRatio(2);pm.fill(Qt::transparent);
        QPainter p(&pm);p.setRenderHint(QPainter::Antialiasing);p.setPen(QPen(entry.first,1.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        switch(tool){
        case PlotTool::Pause:p.drawLine(6,4,6,12);p.drawLine(10,4,10,12);break;
        case PlotTool::Resume:p.setBrush(entry.first);p.drawPolygon(QPolygonF{{6,4},{12,8},{6,12}});break;
        case PlotTool::ResetZoom:p.drawArc(QRectF(4,4,8,8),180*16,285*16);p.drawPolyline(QPolygonF{{2,7},{4,9},{6,7}});break;
        case PlotTool::Observe:p.drawRoundedRect(QRectF(3,3,10,10),1,1);p.drawPolyline(QPolygonF{{4,9},{6,9},{7,6},{9,10},{10,8},{12,8}});break;
        case PlotTool::Pin:p.drawPolyline(QPolygonF{{5,3},{11,3},{10,4},{10,7},{12,9},{4,9},{6,7},{6,4},{5,3}});p.drawLine(8,9,8,14);break;
        case PlotTool::Remove:p.drawLine(5,5,11,11);p.drawLine(11,5,5,11);break;
        case PlotTool::More:
            p.setPen(Qt::NoPen);p.setBrush(entry.first);
            for(double x:{4.0,8.0,12.0})p.drawEllipse(QPointF(x,8),1.2,1.2);
            break;
        case PlotTool::Settings:
            p.drawLine(QPointF(2.5,5),QPointF(13.5,5));p.drawLine(QPointF(2.5,11),QPointF(13.5,11));
            p.setBrush(Qt::transparent);p.drawEllipse(QPointF(10,5),1.8,1.8);p.drawEllipse(QPointF(6,11),1.8,1.8);
            break;
        case PlotTool::Info:
            p.drawEllipse(QPointF(8,8),6,6);p.drawLine(QPointF(8,7.2),QPointF(8,11));
            p.setPen(Qt::NoPen);p.setBrush(entry.first);p.drawEllipse(QPointF(8,5),0.9,0.9);
            break;
        }
        p.end();icon.addPixmap(pm,entry.second);
    }
    return icon;
}
inline void setPlotTool(QAbstractButton *button,PlotTool tool) {
    button->setProperty("plotToolId",int(tool));
    button->setIcon(plotToolIcon(tool));
}
inline QPushButton *plotButton(PlotTool tool,const QString &text={},QWidget *parent=nullptr) {
    auto *button=new QPushButton(text,parent);
    setPlotTool(button,tool);
    return button;
}
inline void applyPlotToolPalette(QWidget *root,const QColor &normal,const QColor &disabled) {
    plotToolColors()={normal,disabled};
    for(auto *button:root->findChildren<QAbstractButton*>()) {
        const auto id=button->property("plotToolId");
        if(id.isValid())setPlotTool(button,static_cast<PlotTool>(id.toInt()));
    }
}
}
