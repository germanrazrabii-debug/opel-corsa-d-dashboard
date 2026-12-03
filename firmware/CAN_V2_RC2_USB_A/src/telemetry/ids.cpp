#include "ids.h"

#include "protocol/packet.h"

bool TelemetryIds::isKnown(uint16_t id)
{
    return isInt32(id) || isUint8(id) || isUint32(id) || isUint64(id) ||
           isDouble(id) || isString(id) || isBinary(id);
}

bool TelemetryIds::isUint8(uint16_t id)
{
    switch (id) {
        case TX_LOCK_ENGAGED:
        case ACTIVITY_LED_ACTIVE:
        case CAN_BUS0_ENABLED:
        case CAN_BUS1_ENABLED:
        case CAN_BUS0_LISTEN_ONLY:
        case CAN_BUS1_LISTEN_ONLY:
        case MCP_BUS0_CANSTAT:
        case MCP_BUS1_CANSTAT:
        case MCP_BUS0_CANINTF:
        case MCP_BUS1_CANINTF:
        case MCP_BUS0_EFLG:
        case MCP_BUS1_EFLG:
        case ELM_TCP_CLIENT_CONNECTED:
        case ELM_ECHO_ENABLED:
        case ELM_LINEFEEDS_ENABLED:
        case ELM_SPACES_ENABLED:
        case ELM_HEADERS_ENABLED:
        case ELM_RESPONSE_FILTER_ENABLED:
        case ELM_RESPONSE_FILTER_EXPLICIT:
        case GVRET_STREAM_ALLOWED:
        case GVRET_BINARY_MODE:
        case FUEL_LEVEL_PERCENT:
            return true;
        default:
            return false;
    }
}

bool TelemetryIds::isUint32(uint16_t id)
{
    switch (id) {
        case FREE_HEAP_MEMORY:
        case MINIMUM_FREE_HEAP_MEMORY:
        case CAN_BUS0_SPEED_HZ:
        case CAN_BUS1_SPEED_HZ:
        case DROPPED_RAW_FRAMES_COUNT:
        case MCP_BUS0_RX_OVERFLOW_COUNT:
        case MCP_BUS1_RX_OVERFLOW_COUNT:
        case MCP_BUS0_READ_ERROR_COUNT:
        case MCP_BUS1_READ_ERROR_COUNT:
        case MCP_BUS0_TX_REJECTED_COUNT:
        case MCP_BUS1_TX_REJECTED_COUNT:
        case MCP_BUS0_TX_ERROR_COUNT:
        case MCP_BUS1_TX_ERROR_COUNT:
        case ELM_REQUEST_CAN_ID:
        case ELM_RESPONSE_FILTER_ID:
        case ELM_RESPONSE_TIMEOUT_MS:
            return true;
        default:
            return false;
    }
}

bool TelemetryIds::isUint64(uint16_t id)
{
    return id == UPTIME_MICROSECONDS;
}

bool TelemetryIds::isInt32(uint16_t id)
{
    return id == WIFI_RSSI ||
           id == UPTIME_SECONDS ||
           id == ROUTER_PING_MS;
}

bool TelemetryIds::isDouble(uint16_t id)
{
    return id == UPTIME_MILLISECONDS;
}

bool TelemetryIds::isString(uint16_t id)
{
    return id == LAST_RESET_REASON ||
           id == FIRMWARE_BUILD_DATE ||
           id == INFO_LOG ||
           id == WARNING_LOG ||
           id == ERROR_LOG ||
           id == DEBUG_LOG ||
           id == CRITICAL_LOG;
}

bool TelemetryIds::isBinary(uint16_t id)
{
    return id == RAW_CAN_FRAME ||
           id == CAN_TX_REQUEST ||
           id == CAN_TX_RESULT ||
           id == CAN_BUS_LIFECYCLE;
}

bool TelemetryIds::isValidLength(uint16_t id, size_t length)
{
    if (length > Protocol::MAX_VALUE_SIZE) {
        return false;
    }

    if (isUint8(id)) {
        return length == 1;
    }

    if (isInt32(id) || isUint32(id)) {
        return length == 4;
    }

    if (isUint64(id) || isDouble(id)) {
        return length == 8;
    }

    if (isString(id)) {
        return true;
    }

    if (id == RAW_CAN_FRAME) {
        return length == 28;
    }
    if (id == CAN_TX_REQUEST || id == CAN_TX_RESULT ||
        id == CAN_BUS_LIFECYCLE) {
        return length == 20;
    }

    return false;
}
