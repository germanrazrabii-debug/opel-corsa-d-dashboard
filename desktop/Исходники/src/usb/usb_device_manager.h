#pragma once

#include "usb_serial_worker.h"
#include "usb_rx_mailbox.h"
#include <memory>
#include "../can/can_types.h"

#include <QObject>
#include <QHash>
#include <QThread>
#include <QTimer>
#include <QElapsedTimer>
#include <QQueue>
#include <QSet>

class UsbDeviceManager final : public QObject
{
    Q_OBJECT

public:
    explicit UsbDeviceManager(QObject* parent = nullptr);
    ~UsbDeviceManager() override;
    // Same-thread dispatch hint only. Does not consume rate slots or credits;
    // sendTx still enforces both limits at the physical dispatch boundary.
    int txAdmissionDelayMs(quint8 bus);

public slots:
    void start();
    void stop();
    void sendTx(const T_CAN_TX_Request& request);

signals:
    void frameReceived(const T_RAW_CAN_Frame& frame);
    void lifecycleReceived(const T_CAN_BUS_Lifecycle& lifecycle,
                           quint64 epochId, qint64 computerTimeMs);
    void txResultReceived(const T_CAN_TX_Result& result, qint64 computerTimeMs);
    void txCreditReleased(quint32 requestId);
    void txRejected(quint32 requestId, const QString& reason);
    void sessionChanged();
    void sessionAuthorized(quint8 busMask);
    void sessionInvalidated(quint8 busMask);
    void warning(const QString& message);
    void diagnostic(const QString& message);
    void txCapabilitiesChanged(quint8 mask);
    void healthStatusChanged(quint8 bus,quint8 flags,qint64 ageMs);

private:
    static bool isCandidateUsbBridge(quint16 vendorId, quint16 productId);
    struct Device {
        QThread* thread = nullptr;
        UsbSerialWorker* worker = nullptr;
        usbv2::Hello hello;
        bool hasHello = false;
        quint64 sessionGeneration = 0;
        std::array<std::uint64_t, 3> clocks{};
        std::array<quint64, 3> rxAccepted{};
        quint64 rxDroppedNoSession = 0;
        quint64 rxDroppedRole = 0;
        quint64 rxDroppedBus = 0;
        std::shared_ptr<UsbRxMailbox> rx=std::make_shared<UsbRxMailbox>();
        QMap<int,usbv2::Health> health;
        QMap<int,std::chrono::steady_clock::time_point> health_at;
        usbv2::Health shared_health;
    };

    struct PendingTx {
        QString port;
        std::uint8_t bus = 0;
        std::uint32_t canId = 0;
        std::uint64_t hardwareId = 0;
        std::uint64_t bootEpoch = 0;
        std::uint64_t sessionToken = 0;
        quint64 sessionGeneration = 0;
        qint64 createdAtMs = 0;
        bool timedOut = false;
    };

    void addPort(const QString& portName);
    void removePort(const QString& portName);
    void discover();
    Device* deviceForBus(std::uint8_t bus);
    void onHello(const QString& port, const usbv2::Hello& hello);
    void onFrame(const QString& port, const usbv2::CanRx& frame);
    void onFrameReceived(const QString& port,const usbv2::CanRx& frame,
                         std::chrono::steady_clock::time_point received_at,std::uint64_t capture_us);
    void attachRx(Device* device,const QString& port);
    void queueRx(const QString& port,const std::shared_ptr<UsbRxMailbox>& rx,UsbRxMailbox::Record record);
    void drainRx(const QString& port,const std::shared_ptr<UsbRxMailbox>& rx);
    void onTxResult(const QString& port, const usbv2::TxResult& result,qint64 receivedMs=0,
                    std::chrono::steady_clock::time_point receivedAt={});
    void completeLocal(quint32 id,AppTx::Outcome outcome,const QString& reason,bool release=true,
                       qint64 receivedMs=0,std::chrono::steady_clock::time_point receivedAt={});
    void publishTxCapabilities();
    void invalidatePortSession(const QString& port, const QString& reason);
    bool sameHello(const usbv2::Hello& left, const usbv2::Hello& right) const;
    bool admitTx(const T_CAN_TX_Request& request, QString& rejection);
    void expirePendingTx();
    void publishRxDiagnostics();
    void removeDevices();

    QHash<QString, Device*> devices_;
    QHash<quint32, QString> pendingPorts_;
    QHash<quint32, std::uint8_t> pendingBuses_;
    QHash<quint32, PendingTx> pendingTx_;
    std::shared_ptr<UsbTxCredits> txCredits_=std::make_shared<UsbTxCredits>();
    QElapsedTimer txClock_;
    QQueue<qint64> txRequestTimes_;
    std::array<QQueue<qint64>,2> deviceTxTimes_;
    QTimer discoveryTimer_;
    QTimer pendingTimer_;
    QTimer rxDiagnosticTimer_;
    QSet<QString> lastCandidatePorts_;
    QString lastDiscoveryInventory_;
    bool discoverySnapshotLogged_ = false;
};
