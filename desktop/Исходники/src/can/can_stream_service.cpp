#include "can_stream_service.h"

#include "../protocol/can_wire_codec.h"
#include "../usb_v2/usb_v2_protocol.h"

#include <QDateTime>
#include <atomic>

namespace { std::atomic<quint64> next_progress_origin{1}; }

CAN_Stream_Service::CAN_Stream_Service(
    BOUNDED_Ring<T_STORED_CAN_Frame>* storage_ring,
    QObject* parent):QObject(parent),ring(storage_ring),
    progress_origin_(next_progress_origin.fetch_add(1,std::memory_order_relaxed))
{
    stats_timer = new QTimer(this);
    stats_timer->setInterval(1000);
    stats_timer->setTimerType(Qt::PreciseTimer);
    connect(stats_timer,&QTimer::timeout,this,&CAN_Stream_Service::publish_stats);
}

void CAN_Stream_Service::start()
{
    stats_timer->start();
}

void CAN_Stream_Service::client_connected(T_CLIENT client)
{
    if (client != T_CLIENT::CAN)return;

    // Сам факт замены сокета начинает новую эпоху, но её причина определяется
    // по первому кадру: обычный reconnect или реальная перезагрузка ESP32.
    connection_epoch_pending = true;
    for (T_BUS_Sequence& sequence : bus_sequences)sequence.valid = false;
}

void CAN_Stream_Service::accept_packet(T_CLIENT client,const T_Packet& packet)
{
    // Обычная телеметрия CAN-ESP32 маршрутизируется другим сигналом и не
    // является повреждённым raw-пакетом.
    if (packet.id != TelemetryIds::RAW_CAN_FRAME)return;

    if (client != T_CLIENT::CAN)
    {
        ++stats.invalid_packets;
        return;
    }

    T_RAW_CAN_Frame frame;
    if (!CAN_WIRE::decode_raw_frame(packet.value,frame))
    {
        ++stats.invalid_packets;
        return;
    }

    accept_frame(frame,32);
    return;

    // Kept below only as a source-compatible reference for the legacy packet
    // path; USB is now the sole production ingress.

    T_CAN_EPOCH_REASON pending_reason = has_started_epoch
        ? T_CAN_EPOCH_REASON::RECONNECT
        : T_CAN_EPOCH_REASON::INITIAL;

    if (connection_timestamp_valid[frame.bus] &&
        frame.timestamp_us < last_connection_timestamp_us[frame.bus])
        pending_reason = T_CAN_EPOCH_REASON::REBOOT;

    if (connection_epoch_pending)
        start_epoch(pending_reason,frame);
    else if (raw_timestamp_valid[frame.bus] &&
             frame.timestamp_us < last_raw_timestamp_us[frame.bus])
        start_epoch(T_CAN_EPOCH_REASON::REBOOT,frame);

    std::uint32_t missed = 0;
    if (!check_sequence(frame,missed))
    {
        ++stats.invalid_packets;
        return;
    }

    raw_timestamp_valid[frame.bus] = true;
    last_raw_timestamp_us[frame.bus] = frame.timestamp_us;
    if (!connection_timestamp_valid[frame.bus] ||
        frame.timestamp_us > last_connection_timestamp_us[frame.bus])
    {
        connection_timestamp_valid[frame.bus] = true;
        last_connection_timestamp_us[frame.bus] = frame.timestamp_us;
    }
    ++stats.frames_received[frame.bus];
    stats.sequence_missing[frame.bus] += missed;

    T_STORED_CAN_Frame stored;
    stored.frame = frame;
    stored.epoch_id = stats.current_epoch;
    stored.computer_time_ms = QDateTime::currentMSecsSinceEpoch();
    stored.missed_before = missed;

    if (ring->push_drop_oldest(stored))++stats.queue_dropped_oldest;
    emit frame_received(frame);
}

void CAN_Stream_Service::accept_usb_frame(const T_RAW_CAN_Frame& frame)
{
    accept_frame(frame,16);
}

void CAN_Stream_Service::accept_frame(const T_RAW_CAN_Frame& frame,int sequence_bits)
{
    if (!CorsaCanProtocol::bus_valid(frame.bus) ||
        frame.dlc > CorsaCanProtocol::CAN_DATA_SIZE ||
        !CorsaCanProtocol::can_id_valid(frame.can_id, frame.flags))
    {
        ++stats.invalid_packets;
        return;
    }
    T_CAN_EPOCH_REASON pending_reason = has_started_epoch
        ? T_CAN_EPOCH_REASON::RECONNECT
        : T_CAN_EPOCH_REASON::INITIAL;
    if (connection_timestamp_valid[frame.bus] &&
        frame.timestamp_us < last_connection_timestamp_us[frame.bus])
        pending_reason = T_CAN_EPOCH_REASON::REBOOT;
    if (connection_epoch_pending)
        start_epoch(pending_reason,frame);
    else if (raw_timestamp_valid[frame.bus] &&
             frame.timestamp_us < last_raw_timestamp_us[frame.bus])
        start_epoch(T_CAN_EPOCH_REASON::REBOOT,frame);
    std::uint32_t missed = 0;
    if (!check_sequence(frame,missed,sequence_bits))
    {
        ++stats.invalid_packets;
        return;
    }
    raw_timestamp_valid[frame.bus] = true;
    last_raw_timestamp_us[frame.bus] = frame.timestamp_us;
    if (!connection_timestamp_valid[frame.bus] ||
        frame.timestamp_us > last_connection_timestamp_us[frame.bus])
    {
        connection_timestamp_valid[frame.bus] = true;
        last_connection_timestamp_us[frame.bus] = frame.timestamp_us;
    }
    ++stats.frames_received[frame.bus];
    stats.sequence_missing[frame.bus] += missed;
    T_STORED_CAN_Frame stored;
    stored.frame = frame;
    stored.epoch_id = stats.current_epoch;
    stored.computer_time_ms = QDateTime::currentMSecsSinceEpoch();
    stored.missed_before = missed;
    stored.sequence_bits=sequence_bits;
    stored.progress=bus_sequences[frame.bus].progress;
    if (ring->push_drop_oldest(stored)) ++stats.queue_dropped_oldest;
    emit frame_received(frame);
}

void CAN_Stream_Service::accept_lifecycle(
    T_CLIENT client,
    const T_Packet& packet)
{
    if (client != T_CLIENT::CAN ||
        packet.id != TelemetryIds::CAN_BUS_LIFECYCLE)
    {
        ++stats.invalid_packets;
        return;
    }

    T_CAN_BUS_Lifecycle lifecycle;
    if (!CAN_WIRE::decode_bus_lifecycle(packet.value,lifecycle))
    {
        ++stats.invalid_packets;
        return;
    }

    const bool outage =
        lifecycle.event ==
            CorsaCanProtocol::BusLifecycleEvent::STOPPED ||
        lifecycle.event ==
            CorsaCanProtocol::BusLifecycleEvent::RECOVERY_STARTED ||
        lifecycle.event ==
            CorsaCanProtocol::BusLifecycleEvent::RECOVERY_FAILED;
    const qint64 computer_time_ms =
        QDateTime::currentMSecsSinceEpoch();
    const bool connection_snapshot =
        lifecycle.event ==
            CorsaCanProtocol::BusLifecycleEvent::STARTED;
    if (connection_snapshot)
    {
        // ESP32 publishes one STARTED state snapshot per healthy bus after
        // every new TCP generation.  The first snapshot opens exactly one
        // connection epoch; the remaining bus snapshots belong to it.
        T_CAN_EPOCH_REASON reason = has_started_epoch
            ? T_CAN_EPOCH_REASON::RECONNECT
            : T_CAN_EPOCH_REASON::INITIAL;
        if (connection_epoch_pending &&
            connection_timestamp_valid[lifecycle.bus] &&
            lifecycle.timestamp_us <
                last_connection_timestamp_us[lifecycle.bus])
            reason = T_CAN_EPOCH_REASON::REBOOT;
        if (connection_epoch_pending)
            start_lifecycle_epoch(
                reason,
                lifecycle,
                computer_time_ms);
    }
    else
    {
        start_lifecycle_epoch(
            outage ? T_CAN_EPOCH_REASON::OUTAGE :
                     T_CAN_EPOCH_REASON::RECOVERY,
            lifecycle,
            computer_time_ms);
    }
    if (!connection_timestamp_valid[lifecycle.bus] ||
        lifecycle.timestamp_us >
            last_connection_timestamp_us[lifecycle.bus])
    {
        connection_timestamp_valid[lifecycle.bus] = true;
        last_connection_timestamp_us[lifecycle.bus] =
            lifecycle.timestamp_us;
    }
    emit lifecycle_received(
        lifecycle,stats.current_epoch,computer_time_ms);
}

void CAN_Stream_Service::start_lifecycle_epoch(
    T_CAN_EPOCH_REASON reason,
    const T_CAN_BUS_Lifecycle& lifecycle,
    qint64 computer_time_ms)
{
    T_CAN_STREAM_Epoch epoch;
    epoch.epoch_id = next_epoch_id++;
    epoch.reason = reason;
    epoch.computer_time_ms = computer_time_ms;
    epoch.first_bus = lifecycle.bus;
    epoch.first_timestamp_us = lifecycle.timestamp_us;
    epoch.first_sequence = lifecycle.sequence;

    stats.current_epoch = epoch.epoch_id;
    connection_epoch_pending = false;
    has_started_epoch = true;
    if (reason == T_CAN_EPOCH_REASON::INITIAL ||
        reason == T_CAN_EPOCH_REASON::RECONNECT ||
        reason == T_CAN_EPOCH_REASON::REBOOT)
    {
        for (T_BUS_Sequence& sequence : bus_sequences)sequence.valid = false;
        raw_timestamp_valid.fill(false);
    }
    else
    {
        bus_sequences[lifecycle.bus].valid = false;
        raw_timestamp_valid[lifecycle.bus] = false;
    }
    if (reason == T_CAN_EPOCH_REASON::INITIAL ||
        reason == T_CAN_EPOCH_REASON::REBOOT)
        connection_timestamp_valid.fill(false);
    emit epoch_started(epoch);
}

void CAN_Stream_Service::start_epoch(
    T_CAN_EPOCH_REASON reason,
    const T_RAW_CAN_Frame& first_frame)
{
    for (T_BUS_Sequence& sequence : bus_sequences)sequence.valid = false;
    if (reason == T_CAN_EPOCH_REASON::INITIAL ||
        reason == T_CAN_EPOCH_REASON::RECONNECT ||
        reason == T_CAN_EPOCH_REASON::REBOOT)
        raw_timestamp_valid.fill(false);
    if (reason == T_CAN_EPOCH_REASON::INITIAL ||
        reason == T_CAN_EPOCH_REASON::REBOOT)
        connection_timestamp_valid.fill(false);

    T_CAN_STREAM_Epoch epoch;
    epoch.epoch_id = next_epoch_id++;
    epoch.reason = reason;
    epoch.computer_time_ms = QDateTime::currentMSecsSinceEpoch();
    epoch.first_bus = first_frame.bus;
    epoch.first_timestamp_us = first_frame.timestamp_us;
    epoch.first_sequence = first_frame.sequence;

    stats.current_epoch = epoch.epoch_id;
    connection_epoch_pending = false;
    has_started_epoch = true;
    emit epoch_started(epoch);
}

bool CAN_Stream_Service::check_sequence(
    const T_RAW_CAN_Frame& frame,
    std::uint32_t& missed,int sequence_bits)
{
    missed = 0;
    T_BUS_Sequence& current = bus_sequences[frame.bus];
    current.progress.origin=progress_origin_;
    const auto admit=[&](std::uint32_t gap) {
        ++current.progress.admitted;
        current.progress.missing_lower_bound+=gap;
        // Raw modulo sequence cannot disprove additional unobserved wraps.
        if(gap)++current.progress.ambiguities;
        missed=gap;
        return true;
    };
    const std::uint32_t incoming = sequence_bits==16
        ? static_cast<std::uint16_t>(frame.sequence) : frame.sequence;
    if (!current.valid || current.sequence_bits!=sequence_bits)
    {
        if(current.progress.admitted)++current.progress.ambiguities;
        current.valid = true;
        current.sequence = incoming;
        current.sequence_bits=sequence_bits;
        return admit(0);
    }
    if(sequence_bits==32) {
        const std::uint32_t distance=incoming-current.sequence;
        if(distance==0)return false;
        if(distance==0x80000000U){++current.progress.ambiguities;current.sequence=incoming;return false;}
        if(distance>0x80000000U){++current.progress.ambiguities;return false;}
        current.sequence=incoming;return admit(distance-1U);
    }
    const usbv2::SequenceClass sequenceClass = usbv2::classifySequence(
        current.sequence,incoming,false);
    if (sequenceClass == usbv2::SequenceClass::Ambiguous)
    {
        ++current.progress.ambiguities;
        // Fence the unknown half-range transition. It is never fanned out,
        // but retaining its endpoint prevents a following pre-fence packet
        // from being mistaken for a giant forward gap.
        current.sequence = incoming;
        return false;
    }
    if (sequenceClass != usbv2::SequenceClass::Forward) {
        if(sequenceClass==usbv2::SequenceClass::Stale)++current.progress.ambiguities;
        return false;
    }
    const std::uint16_t distance =
        static_cast<std::uint16_t>(incoming - current.sequence);
    current.sequence = incoming;
    return admit(static_cast<std::uint32_t>(distance-1U));
}

void CAN_Stream_Service::publish_stats()
{
    stats.queue_size = ring->size();
    stats.queue_high_watermark = ring->high_watermark();
    emit stats_updated(stats);
}
