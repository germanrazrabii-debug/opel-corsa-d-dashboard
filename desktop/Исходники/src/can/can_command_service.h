#pragma once

#include "can_types.h"
#include "../state/device_registry.h"
#include "../protocol/packet.h"

#include <QObject>
#include <QHash>
#include <QString>

#include <functional>

class CAN_Command_Service: public QObject
{
    Q_OBJECT

public:
    CAN_Command_Service(
        std::function<bool(const T_Packet&)> send_packet,
        std::function<quint64()> current_generation,
        QObject* parent = nullptr);

public slots:
    void request_tx(const T_CAN_TX_Request& request);
    void accept_result(T_CLIENT client,const T_Packet& packet);

signals:
    void request_sent(const T_CAN_TX_Request& request,qint64 computer_time_ms);
    void result_received(const T_CAN_TX_Result& result,qint64 computer_time_ms);
    void request_rejected(quint32 request_id,const QString& error);
    void command_error(const QString& error);

private:
    struct PendingRequest
    {
        T_CAN_TX_Request request;
        quint64 generation = 0;
        quint64 age = 0;
        bool completed = false;
        T_CAN_TX_Result result;
    };

    static bool same_request(
        const T_CAN_TX_Request& left,
        const T_CAN_TX_Request& right);

    std::function<bool(const T_Packet&)> send_packet;
    std::function<quint64()> current_generation;
    QHash<quint32,PendingRequest> requests;
    quint64 request_age = 0;
};
