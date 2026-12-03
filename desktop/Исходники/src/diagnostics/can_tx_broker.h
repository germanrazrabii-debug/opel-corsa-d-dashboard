#pragma once

#include "../can/can_types.h"

#include <QObject>
#include <QQueue>
#include <QSet>
#include <QElapsedTimer>
#include <QString>
#include <functional>

enum class DiagnosticSource : quint8
{
    Gvret = 1,
    Elm = 2,
    IpcRead = 3
};

struct DiagnosticTx
{
    DiagnosticSource source = DiagnosticSource::Gvret;
    quint64 token = 0;
    T_CAN_TX_Request request;
    quint64 client_generation = 0;
    quint64 client_request_id = 0;
    qint64 created_ms = 0;
    qint64 admitted_monotonic_ms = 0;
};
struct DiagnosticTxEvent {
    DiagnosticTx tx;
    quint8 phase=0; // 0 accepted, 1 terminal, 2 late evidence
    T_CAN_TX_Result result;
    qint64 pc_ms=0;
};
Q_DECLARE_METATYPE(DiagnosticTxEvent)

Q_DECLARE_METATYPE(DiagnosticSource)

class CAN_TX_Broker final : public QObject
{
    Q_OBJECT

public:
    explicit CAN_TX_Broker(QObject* parent = nullptr);

    void reserve_request_id(std::uint32_t request_id);
    // Same-thread manager gate, rechecked immediately before actual dispatch.
    void set_dispatch_admission(std::function<int(quint8)> query);
    // Same-thread advisory admission: caller submits immediately when zero.
    // Positive values are a bounded wait, -1 is an unavailable route.
    int admission_delay_ms(std::uint8_t bus,DiagnosticSource source=DiagnosticSource::Gvret,quint64 generation=0);
    bool begin_transaction(DiagnosticSource source,quint64 generation,std::uint8_t bus);
    void end_transaction(DiagnosticSource source,quint64 generation);

    bool submit(
        DiagnosticSource source,
        quint64 token,
        std::uint8_t bus,
        std::uint8_t flags,
        std::uint32_t can_id,
        const QByteArray& data,
        std::uint8_t dlc,quint64 client_generation=0,quint64 client_request_id=0);
    void cancel_client(DiagnosticSource source,quint64 generation);
    void cancel_queued(DiagnosticSource source,quint64 generation,const QString& reason);
    void shutdown();
    void set_tx_mask(quint8 mask);
    void invalidate_buses(quint8 mask);

signals:
    void tx_dispatched(DiagnosticSource source,quint64 token);
    void tx_event(const DiagnosticTxEvent& event);
    void request_ready(const T_CAN_TX_Request& request);
    void tx_rejected(
        DiagnosticSource source,
        quint64 token,
        const QString& reason);
    void tx_result(
        DiagnosticSource source,
        quint64 token,
        const T_CAN_TX_Result& result);

public slots:
    void accept_result(const T_CAN_TX_Result& result,qint64 computer_time_ms);
    void accept_rejection(quint32 request_id,const QString& reason);
    void release_wire_credit(quint32 request_id);

private slots:
    void drain_one();

private:
    std::uint32_t next_request_id();
    void publish(const DiagnosticTx& tx,quint8 phase,T_CAN_TX_Result result);
    void finish(const DiagnosticTx& tx,T_CAN_TX_Result result);

    QQueue<DiagnosticTx> queue;
    QHash<quint32,DiagnosticTx> pending;
    QHash<quint32,DiagnosticTx> wire_contexts; // <=64 per device; independent of reject/replay churn.
    QSet<quint32> used_ids;
    QSet<quint32> queued_ids;
    std::uint32_t id_counter = 0;
    bool drain_scheduled = false;
    QElapsedTimer request_clock;
    std::array<QQueue<qint64>,2> request_times;
    QHash<quint32,DiagnosticTx> completed;
    QQueue<quint32> completed_order;
    bool stopping=false;
    quint8 available_mask_=0;
    struct Reservation {bool active=false;DiagnosticSource source=DiagnosticSource::Elm;quint64 generation=0;};
    std::array<Reservation,2> reservations_;
    std::function<int(quint8)> dispatch_admission_;
};
