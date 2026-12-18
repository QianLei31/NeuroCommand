#pragma once
#include <QDialog>
#include <QVector>
#include <QMap>
class QLineEdit;
class QComboBox;
class QSpinBox;
class QCheckBox;
class QLabel;
class QGridLayout;
namespace ccv2 {
class SpikeSnippetStore;
class SpikeGridView;
class SweepWaveformView;
class ObservationWindow : public QDialog {
    Q_OBJECT
public:
    explicit ObservationWindow(QWidget *parent=nullptr);
    void setGroup(const QVector<int> &ids, bool tdm);
    void setSource(SpikeSnippetStore *store, double fs, int pre, double scaleUv);
    void setWaveTheme(const QMap<QString,QString> &palette);
    void setSharedMode(bool shared);
    bool sharedMode() const {return m_sharedMode;}
    void append(const QVector<int> &ids, const QVector<QVector<double>> &samples);
    void refresh();
    void clearData();
    void setStatus(const QString &text);
    void focusChannel(int id);
    QVector<int> group() const { return m_ids; }
    void setPhaseOffset(int offset){if(m_offset!=offset){m_offset=offset;rebuild();}}
signals:
    void groupEdited(QVector<int> ids);
    void channelSelected(int id);
private:
    friend class ChipDiagnosticsTestAccess;
    void rebuild();
    QVector<int> visibleIds() const;
    QVector<int> m_ids;
    int m_focus=-1;
    bool m_tdm=false, m_sharedMode=false;
    QWidget *m_localEditor=nullptr;
    SpikeSnippetStore *m_store=nullptr;
    double m_fs=20000,m_scale=200;
    int m_pre=8;
    int m_offset=0;
    QLineEdit *m_edit=nullptr;
    QComboBox *m_count=nullptr;
    QSpinBox *m_page=nullptr;
    QCheckBox *m_freeze=nullptr;
    QLabel *m_status=nullptr;
    QLabel *m_summary=nullptr;
    QVector<QWidget*> m_tiles;
    QVector<QLabel*> m_cellStats;
    SweepWaveformView *m_wave=nullptr;
    QGridLayout *m_grid=nullptr;
    QVector<SpikeGridView*> m_cells;
    QMap<QString,QString> m_palette;
};
}
