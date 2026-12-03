#pragma once

#include "../can/can_types.h"
#include "../diagnostics/can_tx_broker.h"
#include <QMutex>
#include "../util/bounded_ring.h"

#include <QObject>
#include <QSqlDatabase>
#include <QString>
#include <QTimer>

#include <array>
#include <cstdint>
#include <vector>

class CAN_Frame_Logger: public QObject
{
    Q_OBJECT

public:
    explicit CAN_Frame_Logger(
        BOUNDED_Ring<T_STORED_CAN_Frame>* storage_ring,
        QObject* parent = nullptr);
    ~CAN_Frame_Logger() override;
    bool ready() const;
    void enqueue_tx_event(const DiagnosticTxEvent& event);

signals:
    void storage_error(const QString& error);
    void storage_ready(bool ready);
    void storage_frames_dropped(quint64 count);

public slots:
    void start(const QString& database_path,const QString& session_id);
    void stop();
    void register_epoch(const T_CAN_STREAM_Epoch& epoch);
    void register_tx_request(
        const T_CAN_TX_Request& request,qint64 computer_time_ms);
    void register_tx_result(
        const T_CAN_TX_Result& result,qint64 computer_time_ms);
    void register_bus_lifecycle(
        const T_CAN_BUS_Lifecycle& lifecycle,
        quint64 epoch_id,
        qint64 computer_time_ms);

private slots:
    void drain();

private:
    bool drain_tx_events();
    bool write_tx_event(const DiagnosticTxEvent& event);
    QMutex tx_mutex_;
    QQueue<DiagnosticTxEvent> tx_events_;
    bool tx_notification_=false;
    quint64 tx_audit_dropped_=0;
    struct T_PERSISTED_Sequence
    {
        bool valid = false;
        quint64 epoch_id = 0;
        std::uint32_t sequence = 0;
        std::uint8_t sequence_bits = 32;
        T_CAN_Progress progress;
    };

    bool migrate_schema();
    bool execute(const QString& sql);
    bool write_epoch(const T_CAN_STREAM_Epoch& epoch);
    bool write_lifecycle(const T_CAN_BUS_Lifecycle& lifecycle,
                         quint64 epoch_id,qint64 computer_time_ms,
                         bool& constraint_error);
    bool ensure_implicit_epoch(qint64 computer_time_ms);
    bool write_batch(const std::vector<T_STORED_CAN_Frame>& batch);
    QString epoch_reason(T_CAN_EPOCH_REASON reason) const;

    BOUNDED_Ring<T_STORED_CAN_Frame>* ring;
    QTimer* drain_timer;
    QString connection_name;
    QString current_session_id;
    QSqlDatabase database;
    std::vector<T_CAN_STREAM_Epoch> pending_epochs;
    static constexpr std::size_t MAX_PENDING_METADATA = 256;
    struct PendingLifecycle
    {
        T_CAN_BUS_Lifecycle lifecycle;
        quint64 epoch_id = 0;
        qint64 computer_time_ms = 0;
    };
    std::vector<PendingLifecycle> pending_lifecycles;
    std::vector<T_STORED_CAN_Frame> retry_batch;
    std::array<T_PERSISTED_Sequence,CorsaCanProtocol::MAX_BUS_COUNT>
        persisted_sequences{};
    bool last_write_error_transient = false;
    bool logger_ready = false;
    bool storage_healthy = false;
};
