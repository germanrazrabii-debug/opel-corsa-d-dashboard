#include "state_store.h"

#include "../GLOBAL.h"
#include "../protocol/T_ID.h"
#include "../protocol/coder.h"

#include <QDebug>

#include <cmath>
#include <utility>

namespace
{
constexpr std::size_t HISTORY_SECONDS = 300;

template<typename T>
bool update_value(
    T_Telemetry_Value<T>& destination,
    const T_Packet& packet,
    qint64 time)
{
    T value{};
    if (!CODER::read_value(packet,value))return false;

    destination.value = std::move(value);
    destination.time = time;
    destination.valid = true;
    return true;
}

void update_event(T_Telemetry_Event& destination,qint64 time)
{
    ++destination.count;
    destination.time = time;
    destination.valid = true;
}
}

STATE_Store::STATE_Store(QObject* parent):QObject(parent)
{
    program_timer.start();

    snapshot_timer.setInterval(1000);
    snapshot_timer.setTimerType(Qt::PreciseTimer);
    connect(&snapshot_timer,&QTimer::timeout,this,&STATE_Store::make_snapshot);
    snapshot_timer.start();
}

bool STATE_Store::update(T_CLIENT client,const T_Packet& packet)
{
    T_ESP_State* state = esp_state(client);

    if (state == nullptr)
    {
        qWarning() << "[STATE] Telemetry received from a non-ESP32 client:"
                   << CLIENTS::name(client);
        return false;
    }

    if (ID::is_v3(packet.id) && client != T_CLIENT::Multimedia)
    {
        qWarning() << "[STATE] V3 multimedia packet received from:"
                   << CLIENTS::name(client) << packet.id;
        return false;
    }
    if (ID::is_v4(packet.id) && client != T_CLIENT::CAN)
    {
        qWarning() << "[STATE] V4 CAN packet received from:"
                   << CLIENTS::name(client) << packet.id;
        return false;
    }

    const qint64 time = now_ms();
    T_CAN_State& can = current_state.CAN;
    T_Multimedia_State& multimedia = current_state.Multimedia;
    bool updated = true;

    switch (packet.id)
    {
    case TelemetryIds::WIFI_RSSI:
    {
        std::int32_t value = 0;
        if (!CODER::read_value(packet,value))return false;

        state->signal_MAD_DOG.value = value;
        state->signal_MAD_DOG.time = time;
        state->signal_MAD_DOG.valid = true;
        break;
    }
    case TelemetryIds::UPTIME_SECONDS:
    {
        std::int32_t value = 0;
        if (!CODER::read_value(packet,value))return false;

        state->uptime_seconds.value = value;
        state->uptime_seconds.time = time;
        state->uptime_seconds.valid = true;
        break;
    }
    case TelemetryIds::UPTIME_MILLISECONDS:
    {
        double value = 0.0;
        if (!CODER::read_value(packet,value))return false;

        state->uptime_milliseconds.value = value;
        state->uptime_milliseconds.time = time;
        state->uptime_milliseconds.valid = std::isfinite(value);
        break;
    }
    case TelemetryIds::ROUTER_PING_MS:
    {
        std::int32_t value = 0;
        if (!CODER::read_value(packet,value))return false;

        state->router_ping.value = value;
        state->router_ping.time = time;
        state->router_ping.valid = true;
        break;
    }
    case TelemetryIds::LAST_RESET_REASON:
    {
        std::string value;
        if (!CODER::read_value(packet,value))return false;

        state->last_reset_reason.value = std::move(value);
        state->last_reset_reason.time = time;
        state->last_reset_reason.valid = true;
        break;
    }
    case TelemetryIds::FREE_HEAP_MEMORY:
        updated = update_value(state->free_heap_memory,packet,time); break;
    case TelemetryIds::MINIMUM_FREE_HEAP_MEMORY:
        updated = update_value(
            state->minimum_free_heap_memory,packet,time); break;
    case TelemetryIds::FIRMWARE_BUILD_DATE:
        updated = update_value(state->firmware_build_date,packet,time); break;
    case TelemetryIds::INFO_LOG:
        updated = update_value(state->info_log,packet,time); break;
    case TelemetryIds::WARNING_LOG:
        updated = update_value(state->warning_log,packet,time); break;
    case TelemetryIds::ERROR_LOG:
        updated = update_value(state->error_log,packet,time); break;
    case TelemetryIds::DEBUG_LOG:
        updated = update_value(state->debug_log,packet,time); break;
    case TelemetryIds::CRITICAL_LOG:
        updated = update_value(state->critical_log,packet,time); break;

    case TelemetryIds::UPTIME_MICROSECONDS:
        updated = update_value(can.uptime_microseconds,packet,time); break;
    case TelemetryIds::TX_LOCK_ENGAGED:
        updated = update_value(can.tx_lock_engaged,packet,time); break;
    case TelemetryIds::ACTIVITY_LED_ACTIVE:
        updated = update_value(can.activity_led_active,packet,time); break;
    case TelemetryIds::CAN_BUS0_SPEED_HZ:
        updated = update_value(can.buses[0].speed_hz,packet,time); break;
    case TelemetryIds::CAN_BUS1_SPEED_HZ:
        updated = update_value(can.buses[1].speed_hz,packet,time); break;
    case TelemetryIds::CAN_BUS0_ENABLED:
        updated = update_value(can.buses[0].enabled,packet,time); break;
    case TelemetryIds::CAN_BUS1_ENABLED:
        updated = update_value(can.buses[1].enabled,packet,time); break;
    case TelemetryIds::CAN_BUS0_LISTEN_ONLY:
        updated = update_value(can.buses[0].listen_only,packet,time); break;
    case TelemetryIds::CAN_BUS1_LISTEN_ONLY:
        updated = update_value(can.buses[1].listen_only,packet,time); break;
    case TelemetryIds::DROPPED_RAW_FRAMES_COUNT:
        updated = update_value(can.dropped_raw_frames,packet,time); break;
    case TelemetryIds::MCP_BUS0_RX_OVERFLOW_COUNT:
        updated = update_value(can.buses[0].rx_overflow_count,packet,time); break;
    case TelemetryIds::MCP_BUS1_RX_OVERFLOW_COUNT:
        updated = update_value(can.buses[1].rx_overflow_count,packet,time); break;
    case TelemetryIds::MCP_BUS0_READ_ERROR_COUNT:
        updated = update_value(can.buses[0].read_error_count,packet,time); break;
    case TelemetryIds::MCP_BUS1_READ_ERROR_COUNT:
        updated = update_value(can.buses[1].read_error_count,packet,time); break;
    case TelemetryIds::MCP_BUS0_TX_REJECTED_COUNT:
        updated = update_value(can.buses[0].tx_rejected_count,packet,time); break;
    case TelemetryIds::MCP_BUS1_TX_REJECTED_COUNT:
        updated = update_value(can.buses[1].tx_rejected_count,packet,time); break;
    case TelemetryIds::MCP_BUS0_TX_ERROR_COUNT:
        updated = update_value(can.buses[0].tx_error_count,packet,time); break;
    case TelemetryIds::MCP_BUS1_TX_ERROR_COUNT:
        updated = update_value(can.buses[1].tx_error_count,packet,time); break;
    case TelemetryIds::MCP_BUS0_CANSTAT:
        updated = update_value(can.buses[0].canstat,packet,time); break;
    case TelemetryIds::MCP_BUS1_CANSTAT:
        updated = update_value(can.buses[1].canstat,packet,time); break;
    case TelemetryIds::MCP_BUS0_CANINTF:
        updated = update_value(can.buses[0].canintf,packet,time); break;
    case TelemetryIds::MCP_BUS1_CANINTF:
        updated = update_value(can.buses[1].canintf,packet,time); break;
    case TelemetryIds::MCP_BUS0_EFLG:
        updated = update_value(can.buses[0].eflg,packet,time); break;
    case TelemetryIds::MCP_BUS1_EFLG:
        updated = update_value(can.buses[1].eflg,packet,time); break;
    case TelemetryIds::ELM_TCP_CLIENT_CONNECTED:
        updated = update_value(can.elm_tcp_connected,packet,time); break;
    case TelemetryIds::ELM_ECHO_ENABLED:
        updated = update_value(can.elm_echo_enabled,packet,time); break;
    case TelemetryIds::ELM_LINEFEEDS_ENABLED:
        updated = update_value(can.elm_linefeeds_enabled,packet,time); break;
    case TelemetryIds::ELM_SPACES_ENABLED:
        updated = update_value(can.elm_spaces_enabled,packet,time); break;
    case TelemetryIds::ELM_HEADERS_ENABLED:
        updated = update_value(can.elm_headers_enabled,packet,time); break;
    case TelemetryIds::ELM_REQUEST_CAN_ID:
        updated = update_value(can.elm_request_can_id,packet,time); break;
    case TelemetryIds::ELM_RESPONSE_FILTER_ENABLED:
        updated = update_value(can.elm_response_filter_enabled,packet,time); break;
    case TelemetryIds::ELM_RESPONSE_FILTER_EXPLICIT:
        updated = update_value(can.elm_response_filter_explicit,packet,time); break;
    case TelemetryIds::ELM_RESPONSE_FILTER_ID:
        updated = update_value(can.elm_response_filter_id,packet,time); break;
    case TelemetryIds::ELM_RESPONSE_TIMEOUT_MS:
        updated = update_value(can.elm_response_timeout_ms,packet,time); break;
    case TelemetryIds::GVRET_STREAM_ALLOWED:
        updated = update_value(can.gvret_stream_allowed,packet,time); break;
    case TelemetryIds::GVRET_BINARY_MODE:
        updated = update_value(can.gvret_binary_mode,packet,time); break;
    case TelemetryIds::FUEL_LEVEL_PERCENT:
    {
        std::uint8_t value = 0;
        if (!CODER::read_value(packet,value) || value > 100U)
            return false;
        can.fuel_level_percent.value = value;
        can.fuel_level_percent.time = time;
        can.fuel_level_percent.valid = true;
        updated = true;
        break;
    }

    case TelemetryIds::TRACK_TITLE:
        updated = update_value(multimedia.track_title,packet,time); break;
    case TelemetryIds::TRACK_ARTIST:
        updated = update_value(multimedia.track_artist,packet,time); break;
    case TelemetryIds::TRACK_ALBUM:
        updated = update_value(multimedia.track_album,packet,time); break;
    case TelemetryIds::TRACK_GENRE:
        updated = update_value(multimedia.track_genre,packet,time); break;
    case TelemetryIds::TRACK_NUMBER:
        updated = update_value(multimedia.track_number,packet,time); break;
    case TelemetryIds::TRACK_COUNT:
        updated = update_value(multimedia.track_count,packet,time); break;
    case TelemetryIds::TRACK_DURATION_MS:
        updated = update_value(multimedia.track_duration_ms,packet,time); break;
    case TelemetryIds::TRACK_POSITION_MS:
        updated = update_value(multimedia.track_position_ms,packet,time); break;
    case TelemetryIds::PLAYBACK_STATE:
        updated = update_value(multimedia.playback_state,packet,time); break;
    case TelemetryIds::VOLUME:
        updated = update_value(multimedia.volume,packet,time); break;
    case TelemetryIds::VOLUME_PERCENT:
        updated = update_value(multimedia.volume_percent,packet,time); break;
    case TelemetryIds::MUTED:
        updated = update_value(multimedia.muted,packet,time); break;
    case TelemetryIds::A2DP_CONNECTION_STATE:
        updated = update_value(multimedia.a2dp_connection_state,packet,time); break;
    case TelemetryIds::A2DP_AUDIO_STATE:
        updated = update_value(multimedia.a2dp_audio_state,packet,time); break;
    case TelemetryIds::AVRCP_CONNECTED:
        updated = update_value(multimedia.avrcp_connected,packet,time); break;
    case TelemetryIds::AUDIO_SAMPLE_RATE:
        updated = update_value(multimedia.audio_sample_rate,packet,time); break;
    case TelemetryIds::AUDIO_CHANNEL_COUNT:
        updated = update_value(multimedia.audio_channel_count,packet,time); break;
    case TelemetryIds::BLUETOOTH_DEVICE_NAME:
        updated = update_value(multimedia.bluetooth_device_name,packet,time); break;
    case TelemetryIds::TRACK_CHANGED:
        update_event(multimedia.track_changed,time); break;
    case TelemetryIds::PLAYBACK_STATE_CHANGED:
        update_event(multimedia.playback_state_changed,time); break;
    case TelemetryIds::PLAYBACK_POSITION_CHANGED:
        update_event(multimedia.playback_position_changed,time); break;
    case TelemetryIds::AVRCP_CAPABILITIES:
        updated = update_value(multimedia.avrcp_capabilities,packet,time); break;

    default:
        qWarning() << "[STATE] No state field for ID:" << packet.id;
        return false;
    }

    if (!updated)return false;

    data_received = true;
    CORSA_DEBUG_LOG << "[STATE] Current state updated:"
              << CLIENTS::name(client) << packet.id;
    emit state_updated();
    return true;
}

void STATE_Store::set_connected(T_CLIENT client,bool connected_value)
{
    T_CONNECTION* current_connection = connection(client);
    if (current_connection == nullptr)return;

    current_connection->connected = connected_value;
    current_connection->time = now_ms();

    emit state_updated();
}

void STATE_Store::make_snapshot()
{
    if (!has_any_data())return;

    if (state_history.size() >= HISTORY_SECONDS)
        state_history.pop_front();

    T_State_Snapshot snapshot;
    snapshot.time = now_ms();
    snapshot.state = current_state;
    state_history.push_back(std::move(snapshot));

    CORSA_DEBUG_LOG << "[STATE] Snapshot ready. History size:"
              << state_history.size();
    emit history_updated();
}

qint64 STATE_Store::now_ms() const
{
    return program_timer.elapsed();
}

const T_Current_State& STATE_Store::current() const
{
    return current_state;
}

const std::deque<T_State_Snapshot>& STATE_Store::history() const
{
    return state_history;
}

T_ESP_State* STATE_Store::esp_state(T_CLIENT client)
{
    switch (client)
    {
    case T_CLIENT::CAN:        return &current_state.CAN;
    case T_CLIENT::Degurka:    return &current_state.Degurka;
    case T_CLIENT::Multimedia: return &current_state.Multimedia;
    default:                   return nullptr;
    }
}

T_CONNECTION* STATE_Store::connection(T_CLIENT client)
{
    switch (client)
    {
    case T_CLIENT::CAN:        return &current_state.CAN.connection;
    case T_CLIENT::Degurka:    return &current_state.Degurka.connection;
    case T_CLIENT::Multimedia: return &current_state.Multimedia.connection;
    case T_CLIENT::PLANSHET:   return &current_state.PLANSHET.connection;
    case T_CLIENT::CORE:       return &current_state.CORE.connection;
    case T_CLIENT::PC:         return &current_state.PC.connection;
    default:                   return nullptr;
    }
}

bool STATE_Store::has_any_data() const
{
    return data_received;
}
