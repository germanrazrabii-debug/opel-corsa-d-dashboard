#pragma once

#include "../usb_v2/usb_v2_protocol.h"

#include <QObject>
#include <QSerialPort>
#include <QTimer>
#include <QElapsedTimer>
#include <QQueue>
#include <QHash>
#include <functional>

class UsbSerialWorker final : public QObject
{
    Q_OBJECT

public:
    explicit UsbSerialWorker(QString portName, QObject* parent = nullptr);

    QString portName() const { return portName_; }

public slots:
    void start();
    void stop();
    void sendTx(const usbv2::TxRequest& request);

signals:
    void helloReceived(const QString& port, const usbv2::Hello& hello);
    void frameReceived(const QString& port, const usbv2::CanRx& frame);
    void txResultReceived(const QString& port, const usbv2::TxResult& result);
    void errorReceived(const QString& port, std::uint8_t bus,
                       const usbv2::ErrorRecord& error);
    void txRejected(std::uint32_t correlation, const QString& reason);
    void txWriteFailed(quint32 correlation,const QString& reason,bool mayHaveWritten);
    void healthReceived(const QString& port,quint8 bus,const usbv2::Health& health);
    void opened(const QString& port);
    void closed(const QString& port);
    void warning(const QString& port, const QString& message);
    void diagnostic(const QString& port, const QString& message);

private slots:
    void readAvailable();
    void expireParsers();
    void flushWrites();
    void publishRxDiagnostics();

private:
    static constexpr int kRuntimeBaud = 1000000;
    bool openRuntimePort();
    void failProtocolStream(const QString& reason);
    bool expireReceive(qint64 nowMs);
    struct PendingWrite {
        QByteArray bytes;
        std::uint32_t correlation = 0;
    };
    void handleControl(const usbv2::Control& control);
    void ingestByte(std::uint8_t byte, qint64 nowMs);
    void writeControl(const std::array<std::uint8_t, usbv2::kControlMaxSize>& wire,
                      std::size_t size, std::uint32_t correlation);
    void failWrites(const QString& reason);
    void rejectWrite(quint32 correlation,const QString& reason,bool mayHaveWritten);
    bool matchingResult(const usbv2::Control& control) const;
    bool admitIncomingControl(
        std::size_t wireSize,
        const usbv2::Control* control = nullptr);

    QString portName_;
    QSerialPort* serial_ = nullptr;
    QTimer* expiryTimer_ = nullptr;
    QTimer* rxDiagnosticTimer_ = nullptr;
    QByteArray receiveBuffer_;
    qint64 receiveStartedMs_ = 0;
    usbv2::Hello hello_;
    bool hasHello_ = false;
    // Physical UNKNOWN credits outlive a temporarily unavailable HELLO.
    usbv2::Hello lastSession_;
    bool hasLastSession_ = false;
    QElapsedTimer clock_;
    // Actual first-positive-write starts, shared by both buses of this worker.
    // This clock/ledger survives link close/reopen independently of clock_.
    QElapsedTimer writeRateClock_;
    QQueue<qint64> txWriteTimesNs_;
    QQueue<PendingWrite> writeQueue_;
    QByteArray writeInFlight_;
    std::uint32_t writeCorrelation_ = 0;
    qint64 writeStartedMs_ = 0;
    int writeFailures_ = 0;
    bool writeActive_ = false;
    bool writeMadeProgress_ = false;
    QHash<quint32,usbv2::TxRequest> outstanding_;
    // Injectable serial I/O seam for offline short/zero/error write tests.
    std::function<bool()> writable_;
    std::function<qint64(const QByteArray&)> writer_;
    QQueue<QPair<qint64, int>> controlByteTimes_;
    int controlBytesInWindow_ = 0;
    bool controlBudgetViolated_ = false;
    bool streamFaulted_ = false;
    int activeBaud_ = 0;
    std::array<quint64, 3> rxForwarded_{};
    quint64 rxDroppedNoHello_ = 0;
    quint64 rxDroppedRole_ = 0;
    quint64 rxBadA6_ = 0;
    quint64 junkBytes_ = 0;
    quint64 rxBytes_ = 0;
    quint64 rxDiscardedHealthBudget_ = 0;
    quint64 rxDiscardedRepeatHelloBudget_ = 0;
    quint64 rxAdmittedControlBursts_ = 0;
};

Q_DECLARE_METATYPE(usbv2::Hello)
Q_DECLARE_METATYPE(usbv2::CanRx)
Q_DECLARE_METATYPE(usbv2::TxRequest)
Q_DECLARE_METATYPE(usbv2::TxResult)
Q_DECLARE_METATYPE(usbv2::ErrorRecord)
Q_DECLARE_METATYPE(usbv2::Health)
