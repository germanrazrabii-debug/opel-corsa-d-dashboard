#pragma once
#include "usbv2link.h"
#include <QTcpSocket>
#include <QHash>

class GvretLink final : public QObject {
    Q_OBJECT
public:
    explicit GvretLink(QObject *parent=nullptr);
    void open(const QString &host,quint16 port);
    void close();
    bool isOpen() const {return socket_.state()!=QAbstractSocket::UnconnectedState;}
    bool isReady() const {return ready_&&socket_.state()==QAbstractSocket::ConnectedState;}
    bool canTransmit(quint8 bus) const {return isReady()&&opted_&&bus<3&&(txMask_&(1U<<bus));}
    quint8 txMask() const {return txMask_;}
    bool correlated() const {return opted_;}
    quint8 readiness(quint8 bus) const {return bus<3?readiness_[bus]:0;}
    void ingestWireBytes(const QByteArray &bytes);
    quint32 sendObdRequest(const QByteArray &payload,quint32 canId=0x7DF);
    quint32 sendFlowControl();
    quint32 sendRawFrame(const UsbCanFrame &frame);
    quint64 parserErrors() const {return parserErrors_;}
signals:
    void readyChanged(bool ready);
    void capabilitiesChanged();
    void canFrameReceived(const UsbCanFrame &frame);
    void txResultReceived(const UsbTxResult &result);
    void errorOccurred(const QString &message);
private:
    struct Pending {UsbCanFrame frame;qint64 deadline=0;};
    QTcpSocket socket_;
    QTimer keepalive_,watchdog_;
    QElapsedTimer activityClock_,clock_,handshake_;
    QByteArray buffer_;
    QHash<quint32,Pending> pending_;
    quint16 sequence_[3]={};
    quint32 lastTimestamp_[3]={};
    bool hasTimestamp_[3]={};
    quint64 parserErrors_=0,nonce_=0;
    quint32 nextId_=0;
    quint8 txMask_=0,readiness_[3]={};
    bool ready_=false,opted_=false,probeVerified_=false,negotiationDone_=false,drainScheduled_=false;
    void setReady(bool ready);
    void parseBuffer();
    bool extension(const QByteArray &payload);
    void fail(const QString &reason);
    void unknownPending(const QString &reason);
    static QByteArray envelope(const QByteArray &payload);
};
