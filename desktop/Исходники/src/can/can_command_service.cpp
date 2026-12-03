#include "can_command_service.h"

#include "../protocol/can_wire_codec.h"
#include "../protocol/coder.h"

#include <QDateTime>

#include <utility>

CAN_Command_Service::CAN_Command_Service(
    std::function<bool(const T_Packet&)> packet_sender,
    std::function<quint64()> generation_reader,
    QObject* parent)
    : QObject(parent),
      send_packet(std::move(packet_sender)),
      current_generation(std::move(generation_reader))
{
}

void CAN_Command_Service::request_tx(const T_CAN_TX_Request& request)
{
    constexpr qsizetype MAX_TRACKED_REQUESTS = 4096;
    std::vector<std::uint8_t> value;
    if (!CAN_WIRE::encode_tx_request(request,value))
    {
        const QString error = QStringLiteral("Invalid CAN TX request");
        emit request_rejected(request.request_id,error);
        emit command_error(error);
        return;
    }

    const quint64 generation =
        current_generation ? current_generation() : 0;
    if (generation == 0)
    {
        const QString error = QStringLiteral("CAN ESP32 is not connected");
        emit request_rejected(request.request_id,error);
        emit command_error(error);
        return;
    }

    const auto existing = requests.constFind(request.request_id);
    const bool replay = existing != requests.constEnd();
    if (replay)
    {
        if (!same_request(existing->request,request))
        {
            const QString error = QStringLiteral("request_id conflict");
            emit request_rejected(request.request_id,error);
            emit command_error(error);
            return;
        }
        if (existing->completed)
        {
            emit result_received(
                existing->result,QDateTime::currentMSecsSinceEpoch());
            return;
        }
        if (existing->generation == generation)
        {
            const QString error = QStringLiteral("CAN TX request is already pending");
            emit request_rejected(request.request_id,error);
            emit command_error(error);
            return;
        }
    }

    if (!replay && requests.size() >= MAX_TRACKED_REQUESTS)
    {
        auto oldest = requests.end();
        for (auto iterator = requests.begin();
             iterator != requests.end();
             ++iterator)
        {
            if (!iterator->completed)continue;
            if (oldest == requests.end() ||
                iterator->age < oldest->age)
                oldest = iterator;
        }
        if (oldest == requests.end())
        {
            const QString error = QStringLiteral("CAN TX pending-result table is full");
            emit request_rejected(request.request_id,error);
            emit command_error(error);
            return;
        }
        requests.erase(oldest);
    }

    const T_Packet packet = CODER::create_packet(
        TelemetryIds::CAN_TX_REQUEST,value);
    if (!send_packet || !send_packet(packet))
    {
        const QString error = QStringLiteral("CAN ESP32 is disconnected or its TCP queue is busy");
        emit request_rejected(request.request_id,error);
        emit command_error(error);
        return;
    }

    PendingRequest pending;
    pending.request = request;
    pending.generation = generation;
    pending.age = ++request_age;
    requests.insert(request.request_id,pending);
    if (!replay)
        emit request_sent(request,QDateTime::currentMSecsSinceEpoch());
}

void CAN_Command_Service::accept_result(
    T_CLIENT client,
    const T_Packet& packet)
{
    if (client != T_CLIENT::CAN || packet.id != TelemetryIds::CAN_TX_RESULT)
    {
        emit command_error(QStringLiteral("CAN TX-result от запрещённого источника"));
        return;
    }

    T_CAN_TX_Result result;
    if (!CAN_WIRE::decode_tx_result(packet.value,result))
    {
        emit command_error(QStringLiteral("Повреждён CAN_TX_RESULT"));
        return;
    }

    const auto pending = requests.find(result.request_id);
    if (pending == requests.end())
    {
        emit command_error(
            QStringLiteral("CAN_TX_RESULT без ожидаемого request_id"));
        return;
    }
    const quint64 generation =
        current_generation ? current_generation() : 0;
    if (pending->generation != generation)
    {
        emit command_error(
            QStringLiteral("CAN_TX_RESULT принадлежит старой TCP generation"));
        return;
    }
    if (pending->request.bus != result.bus ||
        pending->request.can_id != result.can_id)
    {
        emit command_error(
            QStringLiteral("CAN_TX_RESULT не совпадает с bus/can_id запроса"));
        return;
    }
    if (pending->completed)
    {
        if (pending->result.status != result.status ||
            pending->result.tx_buffer != result.tx_buffer ||
            pending->result.timestamp_us != result.timestamp_us)
            emit command_error(
                QStringLiteral("Конфликтующий повтор CAN_TX_RESULT"));
        return;
    }
    pending->completed = true;
    pending->age = ++request_age;
    pending->result = result;
    emit result_received(result,QDateTime::currentMSecsSinceEpoch());
}

bool CAN_Command_Service::same_request(
    const T_CAN_TX_Request& left,
    const T_CAN_TX_Request& right)
{
    return left.bus == right.bus &&
           left.flags == right.flags &&
           left.dlc == right.dlc &&
           left.can_id == right.can_id &&
           left.request_id == right.request_id &&
           left.data == right.data;
}
