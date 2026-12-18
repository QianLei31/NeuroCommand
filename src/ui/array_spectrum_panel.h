#pragma once

#include <QWidget>
#include <QFutureWatcher>
#include <QPointer>
#include <QTimer>
#include <QElapsedTimer>
#include <memory>
#include "signal/array_spectrum.h"
#include "core/threadsafe_queue.h"

class QComboBox;
class QPushButton;
class QVBoxLayout;
class QFormLayout;
class QDoubleSpinBox;
class QSpinBox;
class QLabel;
namespace ccv2 {
class SessionHub;
class SpectrumCanvas;
class ArraySpectrumPanel : public QWidget {
public:
    explicit ArraySpectrumPanel(QWidget *parent=nullptr);
    ~ArraySpectrumPanel() override;
    void setHub(SessionHub *hub);
    void bindScales(QDoubleSpinBox *gain,QComboBox *unit,QComboBox *reference,QComboBox *axis);
    void setTheme(const QMap<QString,QString> &colors);
    void shutdown();
protected:
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
private:
    friend class ArraySpectrumTest;
    void sync();
    void detach();
    void clearFrame();
    void poll();
    void repaintSpectrum();
    QPointer<SessionHub> m_hub;
    std::shared_ptr<ThreadSafeQueue<QByteArray>> m_queue;
    std::shared_ptr<std::atomic_bool> m_cancel;
    SpectrumHistory m_history;
    std::shared_ptr<const ArraySpectrum> m_frame;
    QFutureWatcher<ArraySpectrum> m_job;
    QTimer m_poll;
    quint64 m_epoch=0,m_generation=0,m_jobGeneration=0,m_jobRevision=0;
    qint64 m_submitted=-1;
    qint64 m_nextComputeMs=0;
    QElapsedTimer m_clock;
    int m_adc=0;
    bool m_tdm=false,m_busy=false,m_dead=false,m_interrupted=false;
    double m_rate=0;
    QComboBox *m_fft=nullptr,*m_average=nullptr,*m_units=nullptr,*m_range=nullptr,*m_reference=nullptr,*m_axisType=nullptr;
    QDoubleSpinBox *m_gain=nullptr;
    QSpinBox *m_adcSpin=nullptr;
    QComboBox *m_modes=nullptr;
    QPushButton *m_hold=nullptr;
    QFormLayout *m_displayForm=nullptr;
    QVBoxLayout *m_workspace=nullptr;
    QLabel *m_status=nullptr,*m_legend=nullptr,*m_count=nullptr;
    SpectrumCanvas *m_main=nullptr;
};
}
