#ifndef USBV2LINK_H
#define USBV2LINK_H

#include <QObject>
#include <QByteArray>
#include <QSerialPort>
#include <QElapsedTimer>
#include <QTimer>
#include <QVector>

struct UsbCanFrame {
    quint64 arrivalEpochUs = 0;
    quint64 arrivalMonotonicUs = 0;
    quint8 bus = 0;
    quint16 sequence = 0;
    quint16 deltaTimeMs = 0;
    quint32 id = 0;
    quint8 flags = 0;
    quint8 dlc = 0;
    QByteArray data;
};

struct UsbTxResult {
    quint32 correlationId = 0;
    quint8 resultCode = 0;
    quint32 id = 0;
    quint64 deviceTimestampUs = 0;
    quint8 bus = 0;
    quint16 rawCode = 0xffff;
    quint8 outcome = 255;
    quint32 hostCorrelation = 0;
    QString reason = {};
};

class UsbV2Link final : public QObject
{
    Q_OBJECT
public:
    explicit UsbV2Link(QObject *parent = nullptr, quint8 expectedRole = 1);
    bool open(const QString &portName);
    void close();
    bool isReady() const { return ready_; }
    bool canTransmit() const { return expectedRole_ == 1 && ready_ && port_.isOpen() &&
        healthSeen_ && healthFlags_ == 0x05 && healthClock_.isValid() && healthClock_.elapsed() < 6000; }
    bool isOpen() const { return port_.isOpen(); }
    bool busHealthy(quint8 bus) const {
        return bus < 3 && ready_ && busHealthSeen_[bus] &&
            (busHealthFlags_[bus] & 0x05) == 0x05 &&
            busHealthClock_[bus].isValid() && busHealthClock_[bus].elapsed() < 6000;
    }
    QString portName() const { return port_.portName(); }
    quint8 role() const { return expectedRole_; }
    quint32 sendObdRequest(const QByteArray &payload, quint32 canId = 0x7DF);
    quint32 sendFlowControl();
    bool canTransmitRaw(quint8 bus) const;
    quint32 sendRawFrame(const UsbCanFrame &frame);
    static QByteArray encodeRawFrame(const UsbCanFrame &frame, quint32 correlation, quint64 boot, quint64 token);
    void ingestWireBytes(const QByteArray &bytes);
    static QByteArray makeObdTxRequest(const QByteArray &payload, quint32 canId,
                                       quint32 correlation, quint64 bootEpoch, quint64 sessionToken);
    quint64 sequenceGaps() const { return sequenceGaps_; }
    quint64 parserErrors() const { return parserErrors_; }

signals:
    void sessionEnding(quint64 sequenceGaps, quint64 parserErrors);
    void helloReceived(quint8 role, quint64 bootEpoch);
    void lifecycleReceived(quint8 code, quint8 flags);
    void readyChanged(bool ready);
    void txAvailabilityChanged(bool available);
    void busAvailabilityChanged(quint8 bus, bool healthy);
    void canFrameReceived(const UsbCanFrame &frame);
    void txResultReceived(const UsbTxResult &result);
    void healthReceived(quint32 mcpOverflow, quint32 rawDrops, quint32 transportDrops);
    void busHealthReceived(quint8 bus, quint32 mcpOverflow, quint32 rawDrops, quint32 transportDrops);
    void healthDiagnosticsReceived(quint8 bus, quint32 parserErrors, quint32 busOff,
                                   bool extended, quint32 uartDrops, quint32 uartWriteFailures);
    void healthFieldsReceived(quint8 bus, quint8 stateFlags, const QVector<quint32> &fields);
    void errorOccurred(const QString &message);

private:
    void readAvailable();
    void parseBuffer();
    void handleControl(quint8 header, const QByteArray &payload);
    void resetSession();
    quint32 sendCanFrame(const QByteArray &canData, quint32 canId);
    static QByteArray makeRawTxRequest(const QByteArray &canData, quint32 canId,
                                       quint32 correlation, quint64 bootEpoch, quint64 sessionToken);
    static quint16 u16(const char *p);
    static quint32 u32(const char *p);
    static quint64 u64(const char *p);
    static void put32(QByteArray &data, int offset, quint32 value);
    static void put64(QByteArray &data, int offset, quint64 value);
    static quint32 crc32(const QByteArray &data, int length);

    QSerialPort port_;
    QByteArray buffer_;
    bool ready_ = false;
    quint8 expectedRole_ = 1;
    bool hasSequence_[3] = {false, false, false};
    quint16 lastSequence_[3] = {0, 0, 0};
    quint64 sequenceGaps_ = 0;
    quint64 parserErrors_ = 0;
    quint64 bootEpoch_ = 0;
    quint64 sessionToken_ = 0;
    quint64 nextCorrelation_ = 0;
    quint32 capabilities_ = 0;
    QElapsedTimer txClock_;
    QVector<qint64> recentTx_;
    bool healthSeen_ = false;
    quint8 healthFlags_ = 0;
    QElapsedTimer healthClock_;
    QTimer healthWatchdog_;
    bool txAvailable_ = false;
    bool busHealthSeen_[3] = {false, false, false};
    quint8 busHealthFlags_[3] = {0, 0, 0};
    QElapsedTimer busHealthClock_[3];
    bool busAvailable_[3] = {false, false, false};
    void updateTxAvailability();
};

#endif // USBV2LINK_H
