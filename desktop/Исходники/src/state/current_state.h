#pragma once

#include <QtGlobal>

#include <cstdint>
#include <array>
#include <string>

struct T_CONNECTION
{
    bool connected = false;
    qint64 time = 0;
};

template<typename T>
struct T_Telemetry_Value
{
    T value{};
    qint64 time = 0;
    bool valid = false;
};

// Полный последний актуальный кадр одной ESP32
struct T_ESP_State
{
    T_CONNECTION connection;

    struct T_MAD_DOG_Signal
    {
        std::int32_t value = 0;
        qint64 time = 0;
        bool valid = false;
    } signal_MAD_DOG;

    struct T_Uptime_Seconds
    {
        std::int32_t value = 0;
        qint64 time = 0;
        bool valid = false;
    } uptime_seconds;

    struct T_Uptime_Milliseconds
    {
        double value = 0.0;
        qint64 time = 0;
        bool valid = false;
    } uptime_milliseconds;

    struct T_Router_Ping
    {
        std::int32_t value = 0;
        qint64 time = 0;
        bool valid = false;
    } router_ping;

    struct T_Last_Reset_Reason
    {
        std::string value;
        qint64 time = 0;
        bool valid = false;
    } last_reset_reason;

    T_Telemetry_Value<std::uint32_t> free_heap_memory;
    T_Telemetry_Value<std::uint32_t> minimum_free_heap_memory;
    T_Telemetry_Value<std::string> firmware_build_date;
    T_Telemetry_Value<std::string> info_log;
    T_Telemetry_Value<std::string> warning_log;
    T_Telemetry_Value<std::string> error_log;
    T_Telemetry_Value<std::string> debug_log;
    T_Telemetry_Value<std::string> critical_log;
};

struct T_Telemetry_Event
{
    std::uint64_t count = 0;
    qint64 time = 0;
    bool valid = false;
};

struct T_CAN_Bus_State
{
    T_Telemetry_Value<std::uint32_t> speed_hz;
    T_Telemetry_Value<std::uint8_t> enabled;
    T_Telemetry_Value<std::uint8_t> listen_only;
    T_Telemetry_Value<std::uint32_t> rx_overflow_count;
    T_Telemetry_Value<std::uint32_t> read_error_count;
    T_Telemetry_Value<std::uint32_t> tx_rejected_count;
    T_Telemetry_Value<std::uint32_t> tx_error_count;
    T_Telemetry_Value<std::uint8_t> canstat;
    T_Telemetry_Value<std::uint8_t> canintf;
    T_Telemetry_Value<std::uint8_t> eflg;
};

struct T_CAN_State: T_ESP_State
{
    T_Telemetry_Value<std::uint64_t> uptime_microseconds;
    T_Telemetry_Value<std::uint8_t> tx_lock_engaged;
    T_Telemetry_Value<std::uint8_t> activity_led_active;
    std::array<T_CAN_Bus_State,2> buses;
    T_Telemetry_Value<std::uint32_t> dropped_raw_frames;
    T_Telemetry_Value<std::uint8_t> fuel_level_percent;

    T_Telemetry_Value<std::uint8_t> elm_tcp_connected;
    T_Telemetry_Value<std::uint8_t> elm_echo_enabled;
    T_Telemetry_Value<std::uint8_t> elm_linefeeds_enabled;
    T_Telemetry_Value<std::uint8_t> elm_spaces_enabled;
    T_Telemetry_Value<std::uint8_t> elm_headers_enabled;
    T_Telemetry_Value<std::uint32_t> elm_request_can_id;
    T_Telemetry_Value<std::uint8_t> elm_response_filter_enabled;
    T_Telemetry_Value<std::uint8_t> elm_response_filter_explicit;
    T_Telemetry_Value<std::uint32_t> elm_response_filter_id;
    T_Telemetry_Value<std::uint32_t> elm_response_timeout_ms;

    T_Telemetry_Value<std::uint8_t> gvret_stream_allowed;
    T_Telemetry_Value<std::uint8_t> gvret_binary_mode;
};

struct T_Multimedia_State: T_ESP_State
{
    T_Telemetry_Value<std::string> track_title;
    T_Telemetry_Value<std::string> track_artist;
    T_Telemetry_Value<std::string> track_album;
    T_Telemetry_Value<std::string> track_genre;
    T_Telemetry_Value<std::string> track_number;
    T_Telemetry_Value<std::string> track_count;
    T_Telemetry_Value<std::string> track_duration_ms;
    T_Telemetry_Value<std::int32_t> track_position_ms;
    T_Telemetry_Value<std::string> playback_state;
    T_Telemetry_Value<std::int32_t> volume;
    T_Telemetry_Value<std::int32_t> volume_percent;
    T_Telemetry_Value<std::int32_t> muted;
    T_Telemetry_Value<std::string> a2dp_connection_state;
    T_Telemetry_Value<std::string> a2dp_audio_state;
    T_Telemetry_Value<std::int32_t> avrcp_connected;
    T_Telemetry_Value<std::int32_t> audio_sample_rate;
    T_Telemetry_Value<std::int32_t> audio_channel_count;
    T_Telemetry_Value<std::string> bluetooth_device_name;
    T_Telemetry_Event track_changed;
    T_Telemetry_Event playback_state_changed;
    T_Telemetry_Event playback_position_changed;
    T_Telemetry_Value<std::int32_t> avrcp_capabilities;
};

struct T_Client_State
{
    T_CONNECTION connection;
};

// Это тот самый один живой кадр всей машины, который меняется в реальном времени
struct T_Current_State
{
    T_CAN_State CAN;
    T_ESP_State Degurka;
    T_Multimedia_State Multimedia;
    T_Client_State PLANSHET;
    T_Client_State CORE;
    T_Client_State PC;
};

// А это его полная копия, которую раз в секунду кладём в историю
struct T_State_Snapshot
{
    qint64 time = 0;
    T_Current_State state;
};
