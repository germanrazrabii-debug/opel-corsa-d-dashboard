#include "T_ID.h"

#include <can_protocol.h>

namespace
{
constexpr ID::T_INFO ID_TABLE[] =
{
    {TelemetryIds::WIFI_RSSI,"ESP32 Wi-Fi RSSI",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::UPTIME_SECONDS,"ESP32 uptime, seconds",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::UPTIME_MILLISECONDS,"ESP32 uptime, milliseconds",ID::T_VALUE_TYPE::float64},
    {TelemetryIds::ROUTER_PING_MS,"ESP32 router ping",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::LAST_RESET_REASON,"ESP32 last reset reason",ID::T_VALUE_TYPE::string},
    {TelemetryIds::FREE_HEAP_MEMORY,"ESP32 free internal heap",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MINIMUM_FREE_HEAP_MEMORY,"ESP32 minimum internal heap",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::FIRMWARE_BUILD_DATE,"ESP32 firmware build date",ID::T_VALUE_TYPE::string},
    {TelemetryIds::INFO_LOG,"ESP32 info log",ID::T_VALUE_TYPE::string},
    {TelemetryIds::WARNING_LOG,"ESP32 warning log",ID::T_VALUE_TYPE::string},
    {TelemetryIds::ERROR_LOG,"ESP32 error log",ID::T_VALUE_TYPE::string},
    {TelemetryIds::DEBUG_LOG,"ESP32 debug log",ID::T_VALUE_TYPE::string},
    {TelemetryIds::CRITICAL_LOG,"ESP32 critical log",ID::T_VALUE_TYPE::string},

    {TelemetryIds::TRACK_TITLE,"TRACK_TITLE",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_ARTIST,"TRACK_ARTIST",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_ALBUM,"TRACK_ALBUM",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_GENRE,"TRACK_GENRE",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_NUMBER,"TRACK_NUMBER",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_COUNT,"TRACK_COUNT",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_DURATION_MS,"TRACK_DURATION_MS",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_POSITION_MS,"TRACK_POSITION_MS",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::PLAYBACK_STATE,"PLAYBACK_STATE",ID::T_VALUE_TYPE::string},
    {TelemetryIds::VOLUME,"VOLUME",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::VOLUME_PERCENT,"VOLUME_PERCENT",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::MUTED,"MUTED",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::COVER_READY,"COVER_READY",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::COVER_SIZE,"COVER_SIZE",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::COVER_MIME,"COVER_MIME",ID::T_VALUE_TYPE::string},
    {TelemetryIds::COVER_DATA,"COVER_DATA",ID::T_VALUE_TYPE::binary},
    {TelemetryIds::COVER_HANDLE,"COVER_HANDLE",ID::T_VALUE_TYPE::string},
    {TelemetryIds::A2DP_CONNECTION_STATE,"A2DP_CONNECTION_STATE",ID::T_VALUE_TYPE::string},
    {TelemetryIds::A2DP_AUDIO_STATE,"A2DP_AUDIO_STATE",ID::T_VALUE_TYPE::string},
    {TelemetryIds::AVRCP_CONNECTED,"AVRCP_CONNECTED",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::COVER_SUPPORTED,"COVER_SUPPORTED",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::COVER_CONNECTED,"COVER_CONNECTED",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::COVER_DOWNLOADING,"COVER_DOWNLOADING",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::COVER_OVERFLOW,"COVER_OVERFLOW",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::AUDIO_SAMPLE_RATE,"AUDIO_SAMPLE_RATE",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::AUDIO_CHANNEL_COUNT,"AUDIO_CHANNEL_COUNT",ID::T_VALUE_TYPE::int32},
    {TelemetryIds::BLUETOOTH_DEVICE_NAME,"BLUETOOTH_DEVICE_NAME",ID::T_VALUE_TYPE::string},
    {TelemetryIds::TRACK_CHANGED,"TRACK_CHANGED",ID::T_VALUE_TYPE::event},
    {TelemetryIds::PLAYBACK_STATE_CHANGED,"PLAYBACK_STATE_CHANGED",ID::T_VALUE_TYPE::event},
    {TelemetryIds::PLAYBACK_POSITION_CHANGED,"PLAYBACK_POSITION_CHANGED",ID::T_VALUE_TYPE::event},
    {TelemetryIds::AVRCP_CAPABILITIES,"AVRCP_CAPABILITIES",ID::T_VALUE_TYPE::int32},

    {TelemetryIds::UPTIME_MICROSECONDS,"UPTIME_MICROSECONDS",ID::T_VALUE_TYPE::uint64},
    {TelemetryIds::TX_LOCK_ENGAGED,"TX_LOCK_ENGAGED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ACTIVITY_LED_ACTIVE,"ACTIVITY_LED_ACTIVE",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::CAN_BUS0_SPEED_HZ,"CAN_BUS0_SPEED_HZ",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::CAN_BUS1_SPEED_HZ,"CAN_BUS1_SPEED_HZ",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::CAN_BUS0_ENABLED,"CAN_BUS0_ENABLED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::CAN_BUS1_ENABLED,"CAN_BUS1_ENABLED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::CAN_BUS0_LISTEN_ONLY,"CAN_BUS0_LISTEN_ONLY",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::CAN_BUS1_LISTEN_ONLY,"CAN_BUS1_LISTEN_ONLY",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::DROPPED_RAW_FRAMES_COUNT,"DROPPED_RAW_FRAMES_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS0_RX_OVERFLOW_COUNT,"MCP_BUS0_RX_OVERFLOW_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS1_RX_OVERFLOW_COUNT,"MCP_BUS1_RX_OVERFLOW_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS0_READ_ERROR_COUNT,"MCP_BUS0_READ_ERROR_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS1_READ_ERROR_COUNT,"MCP_BUS1_READ_ERROR_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS0_TX_REJECTED_COUNT,"MCP_BUS0_TX_REJECTED_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS1_TX_REJECTED_COUNT,"MCP_BUS1_TX_REJECTED_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS0_TX_ERROR_COUNT,"MCP_BUS0_TX_ERROR_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS1_TX_ERROR_COUNT,"MCP_BUS1_TX_ERROR_COUNT",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::MCP_BUS0_CANSTAT,"MCP_BUS0_CANSTAT",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::MCP_BUS1_CANSTAT,"MCP_BUS1_CANSTAT",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::MCP_BUS0_CANINTF,"MCP_BUS0_CANINTF",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::MCP_BUS1_CANINTF,"MCP_BUS1_CANINTF",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::MCP_BUS0_EFLG,"MCP_BUS0_EFLG",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::MCP_BUS1_EFLG,"MCP_BUS1_EFLG",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_TCP_CLIENT_CONNECTED,"ELM_TCP_CLIENT_CONNECTED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_ECHO_ENABLED,"ELM_ECHO_ENABLED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_LINEFEEDS_ENABLED,"ELM_LINEFEEDS_ENABLED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_SPACES_ENABLED,"ELM_SPACES_ENABLED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_HEADERS_ENABLED,"ELM_HEADERS_ENABLED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_REQUEST_CAN_ID,"ELM_REQUEST_CAN_ID",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::ELM_RESPONSE_FILTER_ENABLED,"ELM_RESPONSE_FILTER_ENABLED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_RESPONSE_FILTER_EXPLICIT,"ELM_RESPONSE_FILTER_EXPLICIT",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::ELM_RESPONSE_FILTER_ID,"ELM_RESPONSE_FILTER_ID",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::ELM_RESPONSE_TIMEOUT_MS,"ELM_RESPONSE_TIMEOUT_MS",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::GVRET_STREAM_ALLOWED,"GVRET_STREAM_ALLOWED",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::GVRET_BINARY_MODE,"GVRET_BINARY_MODE",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::RAW_CAN_FRAME_BUS,"RAW_CAN_FRAME_BUS_LEGACY",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::RAW_CAN_FRAME_ID,"RAW_CAN_FRAME_ID_LEGACY",ID::T_VALUE_TYPE::uint32},
    {TelemetryIds::RAW_CAN_FRAME_EXTENDED,"RAW_CAN_FRAME_EXTENDED_LEGACY",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::RAW_CAN_FRAME_RTR,"RAW_CAN_FRAME_RTR_LEGACY",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::RAW_CAN_FRAME_DLC,"RAW_CAN_FRAME_DLC_LEGACY",ID::T_VALUE_TYPE::uint8},
    {TelemetryIds::RAW_CAN_FRAME_DATA,"RAW_CAN_FRAME_DATA_LEGACY",ID::T_VALUE_TYPE::binary},
    {TelemetryIds::RAW_CAN_FRAME_TIMESTAMP_US,"RAW_CAN_FRAME_TIMESTAMP_US_LEGACY",ID::T_VALUE_TYPE::uint64},
    {TelemetryIds::RAW_CAN_FRAME,"RAW_CAN_FRAME",ID::T_VALUE_TYPE::fixed_binary},
    {TelemetryIds::CAN_TX_REQUEST,"CAN_TX_REQUEST",ID::T_VALUE_TYPE::fixed_binary},
    {TelemetryIds::CAN_TX_RESULT,"CAN_TX_RESULT",ID::T_VALUE_TYPE::fixed_binary},
    {TelemetryIds::CAN_BUS_LIFECYCLE,"CAN_BUS_LIFECYCLE",ID::T_VALUE_TYPE::fixed_binary},
    {TelemetryIds::FUEL_LEVEL_PERCENT,"FUEL_LEVEL_PERCENT",ID::T_VALUE_TYPE::uint8}
};
}

const ID::T_INFO* ID::info(std::uint16_t id)
{
    for (const T_INFO& current : ID_TABLE)
    {
        if (current.id == id)return &current;
    }

    return nullptr;
}

const char* ID::name(std::uint16_t id)
{
    const T_INFO* current = info(id);
    return current == nullptr ? "Unknown ID" : current->name;
}

bool ID::known(std::uint16_t id)
{
    return info(id) != nullptr;
}

bool ID::value_size_valid(std::uint16_t id,std::size_t size)
{
    const T_INFO* current = info(id);
    if (current == nullptr)return false;

    switch (current->value_type)
    {
    case T_VALUE_TYPE::uint8:   return size == 1;
    case T_VALUE_TYPE::int32:
    case T_VALUE_TYPE::uint32:
    case T_VALUE_TYPE::float32: return size == 4;
    case T_VALUE_TYPE::uint64:
    case T_VALUE_TYPE::float64: return size == 8;
    case T_VALUE_TYPE::string:
        return size <= 65535;
    case T_VALUE_TYPE::binary:
        if (id == TelemetryIds::RAW_CAN_FRAME_DATA)return size <= 8;
        return size <= 65535;
    case T_VALUE_TYPE::fixed_binary:
        if (id == TelemetryIds::RAW_CAN_FRAME)
            return size == CorsaCanProtocol::RawFrame::VALUE_SIZE;
        if (id == TelemetryIds::CAN_TX_REQUEST)
            return size == CorsaCanProtocol::TxRequest::VALUE_SIZE;
        if (id == TelemetryIds::CAN_TX_RESULT)
            return size == CorsaCanProtocol::TxResult::VALUE_SIZE;
        if (id == TelemetryIds::CAN_BUS_LIFECYCLE)
            return size == CorsaCanProtocol::BusLifecycle::VALUE_SIZE;
        return false;
    case T_VALUE_TYPE::event:   return size == 0;
    }

    return false;
}

bool ID::is_v3(std::uint16_t id)
{
    return id >= TelemetryIds::TRACK_TITLE &&
           id <= TelemetryIds::AVRCP_CAPABILITIES;
}

bool ID::is_v4(std::uint16_t id)
{
    return id >= TelemetryIds::UPTIME_MICROSECONDS &&
           id <= TelemetryIds::FUEL_LEVEL_PERCENT;
}

bool ID::is_cover(std::uint16_t id)
{
    switch (id)
    {
    case TelemetryIds::COVER_READY:
    case TelemetryIds::COVER_SIZE:
    case TelemetryIds::COVER_MIME:
    case TelemetryIds::COVER_DATA:
    case TelemetryIds::COVER_HANDLE:
    case TelemetryIds::COVER_SUPPORTED:
    case TelemetryIds::COVER_CONNECTED:
    case TelemetryIds::COVER_DOWNLOADING:
    case TelemetryIds::COVER_OVERFLOW:
        return true;
    default:
        return false;
    }
}

bool ID::is_raw_can(std::uint16_t id)
{
    return id == TelemetryIds::RAW_CAN_FRAME;
}
