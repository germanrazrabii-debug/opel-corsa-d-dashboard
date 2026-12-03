#pragma once

#include "../can/can_types.h"

#include <QObject>
#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QElapsedTimer>
#include <QQueue>
#include <QPointer>

class CAN_TX_Broker;

class ELM327_Server final : public QObject
{
    Q_OBJECT

public:
    quint64 connection_generation()const{return client_generation_;}
    explicit ELM327_Server(
        std::uint8_t default_bus = 0,
        int default_timeout_ms = 1000,
        QObject* parent = nullptr);

    bool start(const QHostAddress& address,quint16 port);
    void stop();
    quint16 server_port() const;
    void set_tx_broker(CAN_TX_Broker* broker);

signals:
    void client_session_closed(quint64 generation);
    void can_tx_requested(
        quint64 token,
        std::uint8_t bus,
        std::uint8_t flags,
        std::uint32_t can_id,
        const QByteArray& data,
        std::uint8_t dlc);
    void client_connected();
    void client_disconnected();
    void warning(const QString& text);

public slots:
    void accept_frame(const T_RAW_CAN_Frame& frame);
    void accept_tx_rejection(quint64 token,const QString& reason);
    void accept_tx_result(quint64 token,const T_CAN_TX_Result& result);

private slots:
    void on_new_connection();
    void on_ready_read();
    void on_disconnected();
    void response_timeout();
    void send_next_consecutive();
    void dispatch_next_tx();

private:
    struct Assembly
    {
        qsizetype total = 0;
        quint8 next_sequence = 1;
        QByteArray payload;
    };

    void reset_settings();
    void process_command(const QByteArray& raw);
    bool process_at(const QByteArray& command);
    void process_obd(const QByteArray& command);
    bool parse_hex(const QByteArray& text,QByteArray& bytes) const;
    bool parse_id(const QByteArray& text,std::uint32_t& value) const;
    bool response_id_matches(const T_RAW_CAN_Frame& frame) const;
    bool payload_matches(const QByteArray& payload) const;
    void complete_response(std::uint32_t id,const QByteArray& payload);
    void finish_obd(bool timed_out);
    void clear_request();
    void send_can(std::uint32_t id,const QByteArray& data,bool flow_control);
    void send_line(const QByteArray& text);
    void send_prompt();
    void send_ok();
    void send_bytes(const QByteArray& bytes);
    void close_client(const QString& reason);
    void process_input(quint64 generation);
    QByteArray format_payload(std::uint32_t id,const QByteArray& payload) const;
    QByteArray format_bytes(const QByteArray& bytes) const;
    QByteArray format_header(std::uint32_t id) const;

    QTcpServer* server = nullptr;
    QTcpSocket* client = nullptr;
    QByteArray input;
    bool parse_scheduled_=false;
    QElapsedTimer input_clock_;
    QQueue<qint64> input_times_;
    QTimer* timer = nullptr;
    QTimer* consecutive_timer = nullptr;
    QTimer* admission_timer = nullptr;
    QTimer* total_timer = nullptr;
    QPointer<CAN_TX_Broker> tx_broker_;
    struct PendingCan { std::uint32_t id; QByteArray data; bool flow_control; };
    QQueue<PendingCan> pending_can_;
    std::chrono::steady_clock::time_point request_fence_{};
    std::chrono::steady_clock::time_point admission_deadline_{};
    int flow_wait_count_ = 0;
    bool request_dispatched_ = false;
    std::uint8_t bus = 0;
    int configured_timeout_ms = 1000;
    int timeout_ms = 1000;
    bool echo = true;
    bool linefeeds = false;
    bool spaces = true;
    bool headers = false;
    bool auto_format = true;
    bool auto_flow_control = true;
    std::uint32_t request_id = 0x7E0;
    bool extended = false;
    bool response_filter_enabled = false;
    std::uint32_t response_filter = 0;
    std::uint32_t filter_mask = 0;
    std::uint32_t filter_value = 0;
    QByteArray request_payload;
    bool request_active = false;
    bool functional_request = false;
    quint64 next_token = 1;
    quint64 request_generation=0;
    quint64 client_generation_=0;
    QHash<quint64,quint64> active_tx_tokens;
    QHash<std::uint32_t,Assembly> assemblies;
    QHash<std::uint32_t,QByteArray> completed;
    QByteArray outbound_payload;
    qsizetype outbound_offset = 0;
    quint8 outbound_sequence = 1;
    quint8 outbound_block_size = 0;
    quint8 outbound_block_sent = 0;
    int outbound_separation_ms = 0;
    bool awaiting_flow_control = false;
};
