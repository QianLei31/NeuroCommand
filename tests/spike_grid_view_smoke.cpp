#include "signal/spike_snippet_store.h"
#include "ui/widgets/spike_grid_view.h"

#include <QApplication>
#include <QDir>
#include <QImage>
#include <QMouseEvent>

#include <cmath>
#include <iostream>

namespace {

bool samePlot(const QImage &a, const QImage &b) {
    if (a.size() != b.size()) return false;
    for (int y = 0; y < a.height(); ++y) {
        for (int x = 0; x < a.width(); ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            // Rasterization can round a trace's antialiasing coverage by one.
            if (std::abs(qRed(p) - qRed(q)) > 2 ||
                std::abs(qGreen(p) - qGreen(q)) > 2 ||
                std::abs(qBlue(p) - qBlue(q)) > 2) return false;
        }
    }
    return true;
}

bool checkAmplitudeScale() {
    ccv2::SpikeSnippetStore store;
    constexpr int len = 33;
    store.configure(1, len, 20);
    ccv2::SpikeGridView automatic;
    ccv2::SpikeGridView fixed;
    for (auto *view : {&automatic, &fixed}) {
        view->resize(800, 500);
        view->setStore(&store);
        view->setFocusLane(0);
        view->setFadeEnabled(false);
        view->setTimebase(4000.0, 8);
    }
    automatic.setAutoScale(true);
    const QImage empty = automatic.grab().toImage();
    auto save = [](const QImage &image, const QString &name) {
        const QString directory = qEnvironmentVariable("CCV2_SPIKE_AUDIT_IMAGES");
        if (!directory.isEmpty()) image.save(QDir(directory).filePath(name + ".png"));
    };

    // The same retained voltages must produce the same ticks and pixels at
    // the same scale, whether the scale was selected by the user or adapted.
    bool ok = true;
    auto compare = [&](double spanUv, const char *stage, const QString &file) {
        fixed.setYFullScaleMicrovolts(spanUv);
        fixed.rebuildAll();
        const QImage actual = automatic.grab().toImage();
        const QImage reference = fixed.grab().toImage();
        save(actual, file);
        save(reference, file + "-fixed");
        if (!samePlot(actual, reference)) {
            std::cerr << "automatic and fixed amplitude displays disagree: "
                      << stage << '\n';
            ok = false;
        }
    };
    constexpr float smallV = -50e-6f;
    constexpr float largeV = 300e-6f;
    const QVector<float> small(len, smallV);
    const QVector<float> large(len, largeV);
    store.addSnippet(0, small.constData());
    automatic.pullNewSnippets();
    compare(std::abs(double(smallV)) * 2.4e6, "first snippet", "first");
    store.addSnippet(0, large.constData());
    automatic.pullNewSnippets();
    const double largeSpanUv = double(largeV) * 2.4e6;
    compare(largeSpanUv, "old and new snippets on the expanded scale", "expanded");
    automatic.rebuildAll();
    compare(largeSpanUv, "rebuild from retained snippets", "rebuilt");

    const QImage beforeTimebase = automatic.grab().toImage();
    automatic.setTimebase(1000.0, 8);
    const QImage afterTimebase = automatic.grab().toImage();
    save(afterTimebase, "tdm-timebase");
    if (afterTimebase == beforeTimebase) {
        std::cerr << "time-axis labels did not update for the TDM sample rate\n";
        ok = false;
    }
    automatic.setTimebase(4000.0, 8);
    store.clear();
    automatic.clearTraces();
    if (automatic.grab().toImage() != empty) {
        std::cerr << "clearing the traces did not restore the empty scale\n";
        ok = false;
    }
    return ok;
}

}  // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);

    ccv2::SpikeSnippetStore store;
    store.configure(1, 33, 20);

    ccv2::SpikeGridView view;
    view.resize(800, 500);
    view.setStore(&store);
    view.setFocusLane(0);
    view.setYFullScaleMicrovolts(200.0);
    view.setThresholds(QVector<double>{-50e-6});
    view.setThresholdEditingEnabled(true);
    view.show();
    app.processEvents();

    int dragSignals = 0;
    double lastThreshold = 0.0;
    QObject::connect(&view, &ccv2::SpikeGridView::thresholdDragged,
                     [&](double threshold) {
        ++dragSignals;
        lastThreshold = threshold;
    });

    const QPointF start(400.0, 180.0);
    const QPointF end(400.0, 360.0);
    QMouseEvent press(QEvent::MouseButtonPress, start, start,
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&view, &press);
    QMouseEvent move(QEvent::MouseMove, end, end,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&view, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, end, end,
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&view, &release);

    if (dragSignals < 2 || !std::isfinite(lastThreshold) ||
        std::abs(lastThreshold + 50e-6) >= 2e-6) {
        std::cerr << "focused threshold drag should be near -50 uV, got "
                  << lastThreshold * 1e6 << " uV\n";
        return 1;
    }
    ccv2::SpikeSnippetStore retained;retained.configure(1024,33,4);
    ccv2::SpikeGridView pages;pages.resize(1200,800);pages.setStore(&retained);
    QVector<int> first,next;
    for(int i=0;i<256;++i){first<<i;next<<256+i;}
    pages.setArrayLayout({},next,false,1);
    pages.show();app.processEvents();
    const QImage before=pages.grab().toImage();
    pages.setArrayLayout({},first,false,0);
    QVector<float> snippet(33,0.f);snippet[16]=-80e-6f;
    retained.addSnippet(256,snippet.constData());
    pages.pullNewSnippets();
    pages.setArrayLayout({},next,false,1);
    if(pages.grab().toImage()==before){std::cerr<<"hidden page lost retained spike\n";return 1;}
    return checkAmplitudeScale() ? 0 : 1;
}
