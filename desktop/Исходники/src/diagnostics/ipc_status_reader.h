#pragma once
#include "can_tx_broker.h"
#include <QJsonObject>
#include <QMap>
#include <QTimer>
#include <array>
#include <functional>

namespace IpcRead {
using Clock=std::chrono::steady_clock;
struct Field {const char* name;int block,byte,mask;const char* mapping;bool inverted=false;};
const std::array<Field,27>& fields();
struct Options {
    bool enabled=true,yield_to_external_tx=true,exclusive_pause=false;
    // Source selection survives configuration failure; enabled gates polling.
    bool diagnostic_authority=true;
    int interval_ms=500,ttl_ms=3000,external_quiet_ms=1000;
    QMap<QString,bool> equipment;
    QString engine="petrol";
    QString error;
    Options();
    static Options load(const QString& path);
};
struct Block {std::array<quint8,8> raw{};Clock::time_point received{};bool valid=false;};
struct Snapshot {
    Options options;
    quint64 generation=0,revision=0;
    bool authorized=false,identified=false;
    int observed_id=-1;
    QString status="no_session";
    std::array<Block,2> blocks{};
};
QJsonObject json(const Snapshot& state,Clock::time_point now=Clock::now());
}
Q_DECLARE_METATYPE(IpcRead::Snapshot)

// A small owner of scheduled read-only requests in the existing network thread.
class IpcStatusReader final:public QObject {
    Q_OBJECT
public:
    explicit IpcStatusReader(CAN_TX_Broker* broker,IpcRead::Options options={},QObject* parent=nullptr);
public slots:
    void start();
    void stop();
    void authorize(quint8 bus_mask);
    void invalidate(quint8 bus_mask);
    void setCapabilities(quint8 bus_mask);
    void observeTx(const DiagnosticTxEvent& event);
    void acceptFrame(const T_RAW_CAN_Frame& frame);
signals:
    void changed(const IpcRead::Snapshot& snapshot);
private:
    void step();
    void publish();
    CAN_TX_Broker* broker_;
    IpcRead::Snapshot state_;
    QTimer timer_;
    std::function<IpcRead::Clock::time_point()> now_=[]{return IpcRead::Clock::now();};
    IpcRead::Clock::time_point session_start_{},identity_sent_{},identity_received_{},next_{},quiet_until_{};
    quint64 token_=0;
    quint8 caps_=0,next_block_=3;
    bool running_=false,identity_requested_=false,unsupported_=false;
};
