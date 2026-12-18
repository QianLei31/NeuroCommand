#include "service/tdm_mode_worker.h"
#include "service/chip_diagnostics.h"

#include <QElapsedTimer>
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QtEndian>
#include <algorithm>

namespace ccv2 {
namespace {
constexpr int kMuxOpcode=17;
constexpr int kProbeCount=16;
constexpr int kTimeoutMs=2500;
constexpr int kOperationMs=9000;
constexpr int kSpacingMs=55;

class ModeWire {
public:
    ModeWire(int replyBytes,const std::atomic_bool &cancel,QString &error)
        : m_replyBytes(replyBytes),m_cancel(cancel),m_error(error) {
        m_socket.setProxy(QNetworkProxy::NoProxy);
        m_socket.setReadBufferSize(8192);
    }

    bool open(const QString &host,int port){
        m_operation.start();
        m_socket.connectToHost(host,quint16(port));
        QElapsedTimer timer;timer.start();
        while(!m_cancel && (m_socket.state()==QAbstractSocket::ConnectingState ||
              m_socket.state()==QAbstractSocket::HostLookupState) && timer.elapsed()<kTimeoutMs)
            m_socket.waitForConnected(50);
        if(m_cancel)return fail(QStringLiteral("已取消"));
        if(m_socket.state()!=QAbstractSocket::ConnectedState)
            return fail(QStringLiteral("SPI 控制口连接失败：%1").arg(m_socket.errorString()));
        m_socket.setSocketOption(QAbstractSocket::LowDelayOption,1);
        return true;
    }

    bool exchange(quint32 command,QByteArray &reply,int extraSpacingMs=0){
        // Drain the *whole* selected reply, and reject trailing data before
        // sending anything else (especially 4100 B mistaken for 12 B).
        const auto until=m_last.isValid()?qMax<qint64>(1,kSpacingMs+extraSpacingMs-m_last.elapsed()):0;
        if(until>0 && !expectSilence(int(until)))return false;
        if(interrupted())return false;
        const QByteArray wire="spi"+QByteArray::number(command,16).rightJustified(8,'0');
        m_last.start();
        if(m_socket.state()!=QAbstractSocket::ConnectedState || m_socket.write(wire)!=wire.size())
            return fail(QStringLiteral("SPI 发送失败：%1").arg(m_socket.errorString()));
        QElapsedTimer timer;timer.start();
        while(m_socket.bytesToWrite()>0 && !m_cancel && m_operation.elapsed()<kOperationMs && timer.elapsed()<kTimeoutMs)
            if(!m_socket.waitForBytesWritten(50) && m_socket.state()!=QAbstractSocket::ConnectedState)break;
        if(m_socket.bytesToWrite()>0)return fail(QStringLiteral("SPI 写入未完成"));
        reply.clear();timer.restart();
        while(reply.size()<m_replyBytes && !m_cancel && m_operation.elapsed()<kOperationMs && timer.elapsed()<kTimeoutMs){
            reply+=m_socket.read(m_replyBytes-reply.size());
            if(reply.size()==m_replyBytes || m_socket.state()!=QAbstractSocket::ConnectedState)break;
            m_socket.waitForReadyRead(50);
        }
        if(interrupted())return false;
        if(reply.size()!=m_replyBytes || qFromLittleEndian<quint32>(reply.constData())!=3)
            return fail(QStringLiteral("SPI 回包长度或包头不符（%1/%2 B）；请检查启动检查中的 SPI 协议")
                        .arg(reply.size()).arg(m_replyBytes));
        return !m_socket.bytesAvailable() || fail(QStringLiteral("SPI 回包有额外数据；请检查 SPI 协议"));
    }

    bool readMux(quint16 &mux,int extraSpacingMs=0){
        QByteArray reply;
        if(!exchange(0,reply,extraSpacingMs) || !exchange(kMuxOpcode<<26,reply) || !exchange(0,reply))
            return false;
        if(!decodeRegisterReply(reply,kMuxOpcode,0,&mux,nullptr,&m_error))return false;
        if(mux&0xccccu)return fail(QStringLiteral("MUX 回读不是合法的 0–3 选择字段：0x%1").arg(mux,4,16,QLatin1Char('0')));
        return true;
    }

    bool expectSilence(int ms){
        QElapsedTimer timer;timer.start();
        do {
            if(interrupted())return false;
            if(m_socket.bytesAvailable() || m_socket.waitForReadyRead(int(std::clamp<qint64>(ms-timer.elapsed(),1,10))))
                return fail(QStringLiteral("SPI 回包有额外数据；请检查 SPI 协议"));
            if(m_socket.state()!=QAbstractSocket::ConnectedState)
                return fail(QStringLiteral("SPI 控制连接提前断开"));
        } while(timer.elapsed()<ms);
        return true;
    }

private:
    bool fail(const QString &error) { m_error=error;return false; }
    bool interrupted(){
        if(m_cancel){m_error=QStringLiteral("已取消");return true;}
        if(m_operation.elapsed()>=kOperationMs){m_error=QStringLiteral("板端模式切换回读总超时");return true;}
        return false;
    }
    int m_replyBytes;
    const std::atomic_bool &m_cancel;
    QString &m_error;
    QTcpSocket m_socket;
    QElapsedTimer m_last,m_operation;
};
} // namespace

TdmModeWorker::TdmModeWorker(QString host,int port,int replyBytes,bool enable,QObject *parent)
    : QThread(parent),m_host(std::move(host)),m_port(port),m_replyBytes(replyBytes),m_enable(enable) {}

void TdmModeWorker::run(){
    if(m_port<1 || m_port>65535 || (m_replyBytes!=12 && m_replyBytes!=4100)){
        m_result.error=QStringLiteral("无效的 SPI 端点或回包配置");
        return;
    }
    ModeWire wire(m_replyBytes,m_cancel,m_result.error);
    quint16 before=0;
    if(!wire.open(m_host,m_port) || !wire.readMux(before))return;
    m_result.spiValidated=true;
    QByteArray reply;
    if(!wire.exchange(0,reply))return;
    // No reset, gain, stimulation, or per-ADC configuration here. A timeout
    // after this point cannot tell us whether the command reached the ASIC.
    m_result.writeAttempted=true;
    if(!wire.exchange(m_enable?kElecShiftOn:kElecShiftOff,reply) || !wire.exchange(0,reply))return;

    unsigned phases=0;
    const int count=m_enable?kProbeCount:10;
    for(int i=0;i<count;++i){
        quint16 value=0;
        // Sample at irregular intervals so a free-running mux is less likely
        // to be observed at just one phase by periodic SPI reads.
        if(!wire.readMux(value,(i*7)%17))return;
        m_result.muxSamples.push_back(value);
        if(m_enable){
            if(value%0x1111u!=0){
                m_result.error=QStringLiteral("TDM 回读未呈现统一的四相槽位");
                return;
            }
            phases|=1u<<(value/0x1111u);
            if(phases==0xfu)break;
        } else if(value!=m_result.muxSamples.first()){
            m_result.error=QStringLiteral("关闭 TDM 后 MUX 读数仍在变化");
            return;
        }
    }
    if(m_enable && phases!=0xfu){
        m_result.error=QStringLiteral("没有在 MUX 回读中看到四相轮转");
        return;
    }
    m_result.confirmed=wire.expectSilence(kSpacingMs);
}

} // namespace ccv2
