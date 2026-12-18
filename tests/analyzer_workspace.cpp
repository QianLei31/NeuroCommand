#include <QtWidgets>
#include <QtEndian>
#include <cmath>
#include <cstdio>
#include <stdexcept>

#include "core/constants.h"
#include "core/tdm_context.h"
#include "io/session_recorder.h"
#include "service/session_hub.h"
#include "theme/theme_manager.h"
#define private public
#include "ui/analyzer_panel.h"
#include "ui/command_center_main_window.h"
#include "ui/waveform_widget.h"
#include "ui/widgets/activity_map_view.h"
#include "ui/widgets/session_toolbar.h"
#undef private

using namespace ccv2;

namespace {
constexpr int kToneFrames=24576;
constexpr double kFs=20480;

void require(bool ok,const char *reason){
    if(!ok)throw std::runtime_error(reason);
}
template<class F> void awaitUi(F ready,const char *reason){
    QElapsedTimer clock;clock.start();
    do{
        QApplication::processEvents(QEventLoop::AllEvents,10);
        if(ready())return;
        QThread::msleep(2);
    }while(clock.elapsed()<6500);
    throw std::runtime_error(reason);
}
QPushButton *button(QWidget &w,const QString &name){
    for(auto *b:w.findChildren<QPushButton*>())if(b->text()==name)return b;
    throw std::runtime_error("missing analyzer workflow button");
}
QToolButton *drawerButton(QWidget &w,const QString &name){
    for(auto *b:w.findChildren<QToolButton*>("analyzerDrawerButton"))if(b->text()==name)return b;
    throw std::runtime_error("missing analyzer drawer");
}
int toneCode(int adc,int frame,bool tdm){
    constexpr double tau=6.283185307179586;
    const int gain=adc==17?850:adc==21?540:0;
    if(!tdm)return qRound(2048+gain*std::sin(tau*(adc==17?100:157)*frame/2048));
    constexpr int bins[]={64,88,120,168};
    return qRound(2048+gain*std::sin(tau*(bins[frame%4]+(adc==21?30:0))*(frame/4)/2048));
}
QString fixture(const QString &out,bool tdm){
    const int origin=tdm?5:0;
    QByteArray bytes(qsizetype(kToneFrames)*kFrameBytes,Qt::Uninitialized);
    for(int i=0;i<kToneFrames;++i){
        const int frame=i+origin;
        const int a=toneCode(17,frame,tdm),b=toneCode(21,frame,tdm);
        for(int adc=0;adc<256;++adc){
            const quint32 word=(quint32(frame)<<12)|(adc==17?a:adc==21?b:2048);
            qToLittleEndian<quint32>(word,bytes.data()+qsizetype(i)*kFrameBytes+4*adc);
        }
    }
    SessionMetadata meta;meta.frameOrigin=origin;meta.sampleRate=kFs;
    meta.tdmKnown=true;meta.tdmEnabled=tdm;meta.tdmEvenFirst=!tdm;
    SessionRecorder writer;
    const auto path=writer.start(out,tdm?"analyzer_tdm":"analyzer_cal",0,meta);
    require(!path.isEmpty() && writer.write(bytes) && writer.stop(true,"user_stop",0,0),"write analyzer tone fixture");
    return path;
}
void capture(QWidget &w,const QString &name){
    const auto dir=qEnvironmentVariable("NL_ANALYZER_SCREENSHOT_DIR");
    if(!dir.isEmpty())require(w.grab().save(QDir(dir).filePath(name+".png")),"capture native analyzer");
}
void clickMap(ActivityMapView *map,int adc,int slot){
    const auto grid=map->mapRect();
    const auto at=grid.topLeft()+QPointF((adc%16+.25+.5*(slot%2))*grid.width()/16,
                                         (adc/16+.25+.5*(slot/2))*grid.height()/16);
    QMouseEvent e(QEvent::MouseButtonPress,at,map->mapToGlobal(at.toPoint()),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(map,&e);
}
}

void analyzerWorkspaceWorkflow(CommandCenterMainWindow &w,const QString &out){
    auto *p=w.m_pageAnalyzer;
    auto *hub=w.m_sessionHub;
    auto *group=w.findChild<ObservationGroup*>();
    auto *map=w.findChild<ActivityMapView*>();
    auto *toolbar=w.m_sessionToolbar;
    const auto direct=fixture(out,false);
    w.resize(1440,900);
    button(w,QStringLiteral("分析器"))->click();
    button(w,QStringLiteral("通道总览"))->click();
    toolbar->replayLoadRequested(direct);
    auto *results=drawerButton(*p,QStringLiteral("指标"));
    auto *settings=drawerButton(*p,QStringLiteral("分析参数"));
    auto *fftStats=p->findChild<QTableWidget*>("analyzerFftStats");
    auto *timeStats=p->findChild<QTableWidget*>("analyzerTimeStats");
    auto *drawer=p->findChild<QStackedWidget*>("analyzerDrawer");
    auto *params=p->findChild<QScrollArea*>("analyzerControlPanel");
    require(fftStats && timeStats && drawer && params,"find analyzer workspace controls");
    require(results->isChecked() && !params->isVisible() && p->m_fftSection->isVisible(),"figures and one result drawer by default");
    require(hub->isReplaying() && !p->m_fsSpin->isEnabled(),"read-only source rate");
    hub->replayTogglePlay();
    auto fin=[&]{return fftStats->item(0,1)->text();};
    awaitUi([&]{return fin()=="1000.00" && hub->currentFrameIndex()>6500;},"analyzer detects 1000 Hz");
    hub->replayPause();
    const auto epoch=hub->timelineEpoch();
    auto drain=[&](int adc){
        awaitUi([&]{
            const auto ring=p->m_dataStore.sharedBuffer(adc);
            if(!ring)return false;
            const auto latest=ring->getLatest(1);
            return !latest.second.isEmpty() && latest.first+latest.second.size()==hub->currentFrameIndex();
        },"analyzer reaches paused file frame");
        p->updatePlots();
    };
    drain(17);
    const auto wave=p->m_wavePlot->m_series;
    for(auto *plot:{p->m_wavePlot,p->m_fftPlot}){
        require(plot->m_maxRenderPoints>0,"ordinary analyzer has a draw-only point budget");
        WaveformWidget::PlotSeries trace;
        trace.data.fill(0.,65536);trace.data[40000]=17.;trace.data[40001]=-9.;
        trace.xData.resize(trace.data.size());
        for(int i=0;i<trace.xData.size();++i)trace.xData[i]=1.+i;
        const auto reduced=plot->downsampleSeries(trace,500,1.,65536.);
        require(reduced.data.size()<=2000 && reduced.data.contains(17.) && reduced.data.contains(-9.)
                && trace.data.size()==65536,"one-bin peaks and troughs survive render reduction on both axes");
    }
    require(wave.size()==2 && wave[0].label=="ADC 17" && wave[1].label=="ADC 21","shared chart identity");
    require(!p->m_wavePlot->m_legendVisible && !p->m_fftPlot->m_legendVisible
        && p->m_legendLayout->count()==3,"no duplicated on-plot legends");
    require(wave[0].lineStyle==Qt::SolidLine && wave[1].lineStyle==Qt::DashLine,"channel distinction survives equal colors");
    const auto sn=fftStats->item(1,1)->text(),en=fftStats->item(2,1)->text();
    require(sn=="66.38" && en=="10.73","6.0.23 numerical baseline retained");
    const int oldUnit=p->m_fftYModeCombo->currentIndex(),oldSide=p->m_referenceSide->currentIndex();
    const auto cache=p->m_spectrumCache;
    require(!cache.isEmpty(),"cached one-sided spectrum is available");
    const int k=100;const double adcDb=cache.first().data[k],gain=p->m_irnGainSpin->value();
    const double hannBw=1.5*kFs/(2*cache.first().data.size()-1);
    require(p->m_noiseAxis->currentIndex()==0,"default noise-density axis is logarithmic");
    p->m_noiseAxis->setCurrentIndex(1);
    for(int unit=0;unit<3;++unit)for(int side=0;side<2;++side){
        p->m_fftYModeCombo->setCurrentIndex(unit);p->m_referenceSide->setCurrentIndex(side);
        const double g=side?gain:1.;
        const double wanted=unit==0?adcDb+10*std::log10(hannBw/(1.8*1.8/8)):
                            unit==1?adcDb-20*std::log10(g):1e9*std::pow(10.,adcDb/20)/g;
        const double got=p->m_fftPlot->m_series.first().data[k];
        require(std::abs(got-wanted)<1e-8*qMax(1.,std::abs(wanted)),"normal channel unit and reference-plane conversion");
        require(!p->m_fftPlot->m_yLog10Labels && (unit!=2 || p->m_fftPlot->m_yMin==0),
                "linear nV/sqrt(Hz) axis starts at zero");
        require(fftStats->item(1,1)->text()==sn && fftStats->item(2,1)->text()==en,"unit change does not alter SNDR or ENOB");
    }
    const double linearNv=p->m_fftPlot->m_series.first().data[k];
    p->m_noiseAxis->setCurrentIndex(0);
    require(p->m_fftPlot->m_yLog10Labels && p->m_fftPlot->m_plainLogLabels &&
            std::abs(std::log10(linearNv)-p->m_fftPlot->m_series.first().data[k])<1e-10,
            "log noise axis uses log10 positions and physical nV labels");
    p->m_fftYModeCombo->setCurrentIndex(oldUnit);p->m_referenceSide->setCurrentIndex(oldSide);
    const auto plotWidth=p->m_wavePlot->plotRectForRange(0,1.8).width();
    require(w.size()==QSize(1440,900) && plotWidth>=745,"wide analyzable plot with results open");
    capture(w,"analyzer-624-dark");
    std::printf("1440x900: waveform data width %d px; ADC 17 Fin=%s Hz SNDR=%s dB ENOB=%s bit\n",plotWidth,qPrintable(fin()),qPrintable(sn),qPrintable(en));

    auto *sorter=p->m_sorter;
    p->m_statsSourceCombo->setCurrentText("ADC 21");
    awaitUi([&]{return fin()=="1570.00";},"selected statistics come from ADC 21");
    require(p->m_sorter==sorter && p->m_wavePlot->m_series[0].data==wave[0].data &&
        hub->timelineEpoch()==epoch,"stats source change preserves traces and playback");
    p->m_resultsTabs->setCurrentIndex(1);
    require(timeStats->isVisible() && !fftStats->isVisible() && timeStats->item(0,1)->text()=="2","time-domain tab covers all displayed traces");
    capture(w,"analyzer-624-time-stats");
    p->m_resultsTabs->setCurrentIndex(0);

    settings->click();QApplication::processEvents();
    require(settings->isChecked() && !results->isChecked() && params->isVisible() &&
        !fftStats->isVisible() && p->m_wavePlot->plotRectForRange(0,1.8).width()==plotWidth,"parameters share the result width");
    capture(w,"analyzer-624-parameters");
    p->m_fftEnabledCheckbox->click();QApplication::processEvents();
    require(!p->m_fftSection->isVisible() && !p->m_resultsTabs->isTabVisible(0) &&
        !p->m_statsSourceCombo->isEnabled() && p->m_sorter==sorter,"FFT off removes the plot and tab only");
    p->m_fftEnabledCheckbox->click();
    require(p->m_fftSection->isVisible() && p->m_resultsTabs->isTabVisible(0),"FFT restores the plot and results");
    awaitUi([&]{return fin()=="1570.00";},"FFT recalculates from paused buffer");
    results->click();p->m_resultsTabs->setCurrentIndex(0);
    results->click();QApplication::processEvents();
    require(!drawer->isVisible() && p->m_wavePlot->plotRectForRange(0,1.8).width()>=plotWidth+230,"full-width view");
    results->click();QApplication::processEvents();
    p->m_wavePlot->m_zoomActive=true;
    QPushButton *reset=nullptr;
    for(auto *b:p->findChildren<QPushButton*>())if(b->accessibleName()==QStringLiteral("复位时域波形缩放"))reset=b;
    require(reset,"zoom reset reachable");
    reset->click();
    require(!p->m_wavePlot->m_zoomActive,"chart reset only resets chart zoom");

    p->m_channelsEdit->setText("17,999");
    p->m_applyChannels->click();
    require(p->m_statusLabel->isVisible() && p->m_statusLabel->text().contains(QStringLiteral("未应用")) &&
        p->m_channels==QVector<int>({17,21}) && p->m_sorter==sorter && p->m_wavePlot->m_series[0].data==wave[0].data,
        "bad draft leaves accepted data and worker alone");
    p->m_channelsEdit->setText("17,21");p->m_applyChannels->click();
    require(p->m_observationSource->currentIndex()==AnalyzerPanel::LocalChannels &&
        !p->m_statusLabel->isVisible() && p->m_sorter==sorter,"explicit apply and paused buffer retained");

    w.m_themeManager->apply("light");w.resize(1280,720);QApplication::processEvents();
    require(w.size()==QSize(1280,720) && p->m_wavePlot->width()>610 && p->m_fftPlot->isVisible(),"compact light layout");
    require(p->m_statsSourceCombo->mapTo(&w,QPoint(p->m_statsSourceCombo->width(),0)).x()<=w.width() &&
            fftStats->horizontalScrollBar()->maximum()==0,"results and picking controls fit window");
    awaitUi([&]{return fin()=="1570.00" && !p->m_fftPlot->m_series.isEmpty();},"render light FFT before capture");
    capture(w,"analyzer-624-light");
    w.m_themeManager->apply("dark");w.resize(1440,900);
    toolbar->replayStopRequested();

    group->setChannels({{17,3},{21,0},{40,2},{112,1}});
    p->m_observationSource->setCurrentIndex(AnalyzerPanel::SharedGroup);
    const auto tdm=fixture(out,true);
    toolbar->replayLoadRequested(tdm);
    require(p->m_statusLabel->text().contains(QStringLiteral("超过 2 个 ADC")) && !p->m_isRunning,
        "shared source explains the limit");
    clickMap(map,17,3);
    p->m_observationSource->setCurrentIndex(AnalyzerPanel::FocusedChannel);
    require(p->m_channels==QVector<int>{17} && p->m_statsSourceCombo->currentText()==QStringLiteral("ADC 17 · R3"),
        "focus reads exactly one TDM slot without editing pins");
    hub->replayTogglePlay();
    awaitUi([&]{return fin()=="420.00" && hub->currentFrameIndex()>10500;},"R3 spectrum uses Fs/4");
    hub->replayPause();drain(17);
    require(p->m_analysisContext->text().contains("5.12 kS/s") && p->m_analysisContext->text().contains("2.5 Hz"),
        "per-slot sample rate and bin spacing shown");
    capture(w,"analyzer-624-tdm");
    sorter=p->m_sorter;
    hub->tdmContext()->setPair02(true);clickMap(map,17,0);
    awaitUi([&]{return fin()=="160.00";},"paused switch to buffered R0 needs no replay restart");
    require(p->m_sorter==sorter && p->m_statsSourceCombo->currentText()==QStringLiteral("ADC 17 · R0") &&
        group->channels().size()==4,"typed exact slot and original group preserved");
    std::printf("TDM ADC17: R3=420.00 Hz; paused R0=%s Hz; Fs=5120 Hz/lane; bin spacing=2.5 Hz\n",qPrintable(fin()));

    settings->click();
    p->m_btnAllChannelsOverview->click();
    require(p->m_allChannelsOverviewMode && hub->tdmContext()->enabled() && !p->m_tdmCheckbox->isChecked() &&
        p->m_channels.size()==256 && !p->m_fftSection->isVisible() && p->m_cfg.channels=="17,21",
        "256-ADC preview is local and does not replace configured channels");
    p->m_btnAllChannelsOverview->click();
    require(!p->m_allChannelsOverviewMode && p->m_tdmCheckbox->isChecked() && p->m_fftSection->isVisible()
        && p->m_channels==QVector<int>{17} && p->m_statsSourceCombo->currentText()==QStringLiteral("ADC 17 · R0"),
        "exit overview restores focus, FFT and TDM");
    toolbar->replayStopRequested();
    require(p->m_fsSpin->isEnabled() && p->m_cfg.samplingRate==kFs && p->m_fftBandwidthSpin->value()==10240,"file never overrides live settings");
    std::puts("PASS: layout, pause, explicit channel input, results, FFT toggles, TDM focus and overview");
}
