#pragma once

#include "../can/can_types.h"
#include "can_tx_broker.h"

#include <QObject>
#include <QByteArray>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>

class GVRET_Server final : public QObject
{
    Q_OBJECT

public:
    explicit GVRET_Server(QObject* parent = nullptr);

    bool start(const QHostAddress& address,quint16 port);
    void stop();
    quint16 server_port() const;
    void set_debug(bool enabled);
    quint64 connection_generation() const {return generation_;}

    static QByteArray encode_frame(const T_RAW_CAN_Frame& frame);

signals:
    void local_tx_event(const DiagnosticTxEvent& event);
    void correlated_tx_requested(quint64 token,quint64 generation,quint64 clientId,quint8 bus,quint8 flags,quint32 id,const QByteArray& data,quint8 dlc);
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
    void event_log(const QString& text);

public slots:
    void accept_frame(const T_RAW_CAN_Frame& frame);
    void accept_tx_event(const DiagnosticTxEvent& event);
    void set_tx_mask(quint8 mask);
    void update_health(quint8 bus,quint8 flags,qint64 ageMs=0);

private slots:
    void on_new_connection();
    void on_ready_read();
    void on_disconnected();
    void on_socket_error(QAbstractSocket::SocketError error);
    void flush_output();

private:
    void process_input();
    void read_client(QTcpSocket* socket);
    void enqueue(const QByteArray& bytes);
    void reply_command(quint8 command);
    void process_extension(const QByteArray& payload);
    QByteArray extension_reply(quint64 clientId,quint32 requestId,quint8 phase,const T_CAN_TX_Result& result) const;
    static QByteArray extension_frame(const QByteArray& payload);
    void reset_extension();
    QByteArray readiness() const;
    bool admit_input();
    static void append_u32(QByteArray& bytes,std::uint32_t value);
    static std::uint32_t read_u32(const QByteArray& bytes,qsizetype offset);

    QTcpServer* server = nullptr;
    QTcpSocket* client = nullptr;
    QByteArray input;
    QByteArray output;
    quint64 next_token = 1;
    bool debug_enabled = false;
    quint64 generation_=0,highest_client_id_=0;
    quint8 tx_mask_=0;
    bool extended_=false,parse_scheduled_=false,probe_seen_=false;
    std::array<quint8,3> health_flags_{};
    std::array<qint64,3> health_times_{-1,-1,-1};
    QElapsedTimer health_clock_;
    struct CacheEntry {quint64 token=0;QByteArray fingerprint,response;bool terminal=false;};
    QHash<quint64,CacheEntry> cache_;
    QHash<quint64,quint64> token_client_;
    QElapsedTimer input_clock_;
    QQueue<qint64> input_times_;
};
