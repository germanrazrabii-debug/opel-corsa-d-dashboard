#pragma once

#include <array>
#include <cstdint>
#include <chrono>

#include <can_protocol.h>
#include <QMetaType>
#include <QtGlobal>
#include "tx_policy.h"

struct T_RAW_CAN_Frame
{
    std::uint8_t bus = 0;
    std::uint8_t flags = 0;
    std::uint8_t dlc = 0;
    std::uint32_t can_id = 0;
    std::uint64_t timestamp_us = 0;
    std::uint32_t sequence = 0;
    std::array<std::uint8_t,CorsaCanProtocol::CAN_DATA_SIZE> data{};
    // Host monotonic receipt at worker RX, never the reconstructed ESP clock.
    // App metadata only; CAN_WIRE encoding deliberately excludes this member.
    std::chrono::steady_clock::time_point received_at{};
};

struct T_CAN_TX_Request
{
    std::uint8_t bus = 0;
    std::uint8_t flags = 0;
    std::uint8_t dlc = 0;
    std::uint32_t can_id = 0;
    std::uint32_t request_id = 0;
    std::array<std::uint8_t,CorsaCanProtocol::CAN_DATA_SIZE> data{};
};

struct T_CAN_TX_Result
{
    std::uint8_t bus = 0;
    CorsaCanProtocol::TxStatus status = CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
    std::uint8_t tx_buffer = CorsaCanProtocol::TxResult::NO_TX_BUFFER;
    std::uint32_t request_id = 0;
    std::uint32_t can_id = 0;
    std::uint64_t timestamp_us = 0;
    // Authoritative USB/app outcome. The legacy status is only a compatibility
    // summary; USB wire codes must never be cast into the shared legacy enum.
    bool app_outcome_valid = false;
    AppTx::Outcome outcome = AppTx::Outcome::Unknown;
    int raw_usb_code = -1;
    QString reason;
    bool wire_credit_held = false;
    qint64 host_received_ms = 0;
    std::chrono::steady_clock::time_point host_received_at{};
};

struct T_CAN_BUS_Lifecycle
{
    std::uint8_t bus = 0;
    CorsaCanProtocol::BusLifecycleEvent event =
        CorsaCanProtocol::BusLifecycleEvent::STARTED;
    std::uint8_t state_flags = 0;
    std::uint32_t sequence = 0;
    std::uint32_t reason = 0;
    std::uint64_t timestamp_us = 0;
};

enum class T_CAN_EPOCH_REASON : std::uint8_t
{
    INITIAL = 0,
    RECONNECT = 1,
    REBOOT = 2,
    SEQUENCE_RESET = 3,
    OUTAGE = 4,
    RECOVERY = 5
};

struct T_CAN_STREAM_Epoch
{
    quint64 epoch_id = 0;
    T_CAN_EPOCH_REASON reason = T_CAN_EPOCH_REASON::INITIAL;
    qint64 computer_time_ms = 0;
    std::uint8_t first_bus = 0;
    std::uint64_t first_timestamp_us = 0;
    std::uint32_t first_sequence = 0;
};

// App-only progress per bus and stream instance, continuing across wire epochs.
// Ordinal counts admitted frames; raw sequence remains unchanged. Transport gaps provide
// only a lower bound, and ambiguity events survive later ring-buffer drops.
struct T_CAN_Progress
{
    quint64 origin = 0;
    quint64 admitted = 0;
    quint64 missing_lower_bound = 0;
    quint64 ambiguities = 0;
};

struct T_STORED_CAN_Frame
{
    T_RAW_CAN_Frame frame;
    quint64 epoch_id = 0;
    qint64 computer_time_ms = 0;
    std::uint32_t missed_before = 0;
    std::uint8_t sequence_bits = 32;
    T_CAN_Progress progress;
};

struct T_CAN_STREAM_Stats
{
    std::array<quint64,CorsaCanProtocol::MAX_BUS_COUNT> frames_received{};
    std::array<quint64,CorsaCanProtocol::MAX_BUS_COUNT> sequence_missing{};
    quint64 invalid_packets = 0;
    quint64 queue_dropped_oldest = 0;
    quint64 current_epoch = 0;
    quint64 queue_size = 0;
    quint64 queue_high_watermark = 0;
};

Q_DECLARE_METATYPE(T_RAW_CAN_Frame)
Q_DECLARE_METATYPE(T_CAN_TX_Request)
Q_DECLARE_METATYPE(T_CAN_TX_Result)
Q_DECLARE_METATYPE(T_CAN_BUS_Lifecycle)
Q_DECLARE_METATYPE(T_CAN_STREAM_Epoch)
Q_DECLARE_METATYPE(T_CAN_STREAM_Stats)
