#pragma once

#include "can_types.h"
#include "../protocol/packet.h"
#include "../state/device_registry.h"
#include "../util/bounded_ring.h"

#include <QObject>
#include <QTimer>

#include <array>
#include <cstdint>

class CAN_Stream_Service: public QObject
{
    Q_OBJECT

public:
    explicit CAN_Stream_Service(
        BOUNDED_Ring<T_STORED_CAN_Frame>* storage_ring,
        QObject* parent = nullptr);

signals:
    void frame_received(const T_RAW_CAN_Frame& frame);
    void epoch_started(const T_CAN_STREAM_Epoch& epoch);
    void lifecycle_received(
        const T_CAN_BUS_Lifecycle& lifecycle,
        quint64 epoch_id,
        qint64 computer_time_ms);
    void stats_updated(const T_CAN_STREAM_Stats& stats);

public slots:
    void start();
    void client_connected(T_CLIENT client);
    void accept_packet(T_CLIENT client,const T_Packet& packet);
    void accept_lifecycle(T_CLIENT client,const T_Packet& packet);
    void accept_usb_frame(const T_RAW_CAN_Frame& frame);

private slots:
    void publish_stats();

private:
    struct T_BUS_Sequence
    {
        bool valid = false;
        std::uint32_t sequence = 0;
        int sequence_bits = 32;
        T_CAN_Progress progress;
    };

    void start_epoch(T_CAN_EPOCH_REASON reason,const T_RAW_CAN_Frame& first_frame);
    void start_lifecycle_epoch(
        T_CAN_EPOCH_REASON reason,
        const T_CAN_BUS_Lifecycle& lifecycle,
        qint64 computer_time_ms);
    bool check_sequence(
        const T_RAW_CAN_Frame& frame,
        std::uint32_t& missed,int sequence_bits=32);
    void accept_frame(const T_RAW_CAN_Frame& frame,int sequence_bits);

    BOUNDED_Ring<T_STORED_CAN_Frame>* ring;
    QTimer* stats_timer;
    std::array<T_BUS_Sequence,CorsaCanProtocol::MAX_BUS_COUNT> bus_sequences{};
    // RAW packets retain their own ordering baseline. Lifecycle packets can
    // overtake RAW packets that were captured earlier and must not advance it.
    std::array<bool,CorsaCanProtocol::MAX_BUS_COUNT> raw_timestamp_valid{};
    std::array<std::uint64_t,CorsaCanProtocol::MAX_BUS_COUNT>
        last_raw_timestamp_us{};
    // The high-water timestamp survives socket replacement and is used only
    // to distinguish a reconnect from an actual ESP reboot.
    std::array<bool,CorsaCanProtocol::MAX_BUS_COUNT>
        connection_timestamp_valid{};
    std::array<std::uint64_t,CorsaCanProtocol::MAX_BUS_COUNT>
        last_connection_timestamp_us{};
    T_CAN_STREAM_Stats stats;
    quint64 next_epoch_id = 1;
    bool connection_epoch_pending = true;
    bool has_started_epoch = false;
    const quint64 progress_origin_;
};
