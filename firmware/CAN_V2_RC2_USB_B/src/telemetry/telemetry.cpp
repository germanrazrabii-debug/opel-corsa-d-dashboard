#include "telemetry.h"

#include "OTA_UPDATE/OTA.h"
#include "can/can_service.h"
#include "diagnostics/diagnostics_service.h"
#include "protocol/coder.h"
#include "telemetry/ids.h"

#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>

#include <array>
#include <cstdio>
#include <limits>

namespace
{
    constexpr uint32_t RSSI_INTERVAL_MS = 1000;
    constexpr uint32_t UPTIME_SECONDS_INTERVAL_MS = 1000;
    constexpr uint32_t UPTIME_MILLISECONDS_INTERVAL_MS = 500;
    constexpr uint32_t CAN_STATE_INTERVAL_MS = 1000;
    constexpr uint32_t RUNTIME_HEALTH_FIRST_MS = 15000;
    constexpr uint32_t RUNTIME_HEALTH_INTERVAL_MS = 60000;
    constexpr std::size_t RUNTIME_HEALTH_VALUE_LIMIT = 60;
    constexpr std::size_t UINT32_MAX_DECIMAL_LENGTH = 10;
    constexpr char RUNTIME_HEALTH_HEAP_FORMAT[] =
        "rh1 h hf=%lu hm=%lu hl=%lu";
    constexpr char RUNTIME_HEALTH_TASK_A_FORMAT[] =
        "rh1 a hu=B loop=%lu tcp=%lu sup=%lu";
    constexpr char RUNTIME_HEALTH_TASK_B_FORMAT[] =
        "rh1 b c0=%lu c1=%lu r=%lu x=%lu";
    constexpr char RUNTIME_HEALTH_TASK_C_FORMAT[] =
        "rh1 c s=%lu e=%lu g=%lu o=%lu";
    constexpr char RUNTIME_HEALTH_NETWORK_FORMAT[] =
        "rh1 n d=%lu w=%lu e=%lu x=%ld";
    constexpr char RUNTIME_HEALTH_QUEUE_FORMAT[] =
        "rh1 q hi=%lu drop=%lu stale=%lu";
    constexpr char RUNTIME_HEALTH_WIFI_FORMAT[] =
        "rh1 w txq=%d ps=%d";
    constexpr char RUNTIME_HEALTH_FAILURE_FORMAT[] =
        "rh1 f wf=%lu ss=%lu ts=%lu";
    constexpr char RUNTIME_HEALTH_STALL_FORMAT[] =
        "rh1 s ep=%lu rc=%lu mx=%lu";
    constexpr char RUNTIME_HEALTH_PROBE_FORMAT[] =
        "rh1 p fin=%lu err=%lu x=%ld";
    static_assert(
        sizeof(RUNTIME_HEALTH_HEAP_FORMAT) - 1 +
            3 * (UINT32_MAX_DECIMAL_LENGTH - 3) <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_TASK_A_FORMAT) - 1 +
            3 * (UINT32_MAX_DECIMAL_LENGTH - 3) <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_TASK_B_FORMAT) - 1 +
            4 * (UINT32_MAX_DECIMAL_LENGTH - 3) <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_TASK_C_FORMAT) - 1 +
            4 * (UINT32_MAX_DECIMAL_LENGTH - 3) <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_NETWORK_FORMAT) - 1 +
            3 * (UINT32_MAX_DECIMAL_LENGTH - 3) + 8 <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_QUEUE_FORMAT) - 1 +
            3 * (UINT32_MAX_DECIMAL_LENGTH - 3) <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_WIFI_FORMAT) - 1 + 18 <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_FAILURE_FORMAT) - 1 +
            3 * (UINT32_MAX_DECIMAL_LENGTH - 3) <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_STALL_FORMAT) - 1 +
            3 * (UINT32_MAX_DECIMAL_LENGTH - 3) <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    static_assert(
        sizeof(RUNTIME_HEALTH_PROBE_FORMAT) - 1 +
            2 * (UINT32_MAX_DECIMAL_LENGTH - 3) + 8 <=
        RUNTIME_HEALTH_VALUE_LIMIT);
    const char* resetReasonText(esp_reset_reason_t reason)
    {
        switch (reason) {
            case ESP_RST_POWERON:
                return "POWER_ON";
            case ESP_RST_EXT:
                return "EXTERNAL_RESET";
            case ESP_RST_SW:
                return "SOFTWARE_RESET";
            case ESP_RST_PANIC:
                return "PANIC";
            case ESP_RST_INT_WDT:
                return "INTERRUPT_WATCHDOG";
            case ESP_RST_TASK_WDT:
                return "TASK_WATCHDOG";
            case ESP_RST_WDT:
                return "OTHER_WATCHDOG";
            case ESP_RST_DEEPSLEEP:
                return "DEEP_SLEEP";
            case ESP_RST_BROWNOUT:
                return "BROWNOUT";
            case ESP_RST_SDIO:
                return "SDIO_RESET";
            case ESP_RST_UNKNOWN:
            default:
                return "UNKNOWN";
        }
    }
}

Telemetry::Service::Service(
    Network::TcpClient& tcpClient,
    Network::PingService& pingService,
    Can::Service& canService,
    Diagnostics::Service& diagnosticsService
)
    : tcpClient_(tcpClient),
      pingService_(pingService),
      canService_(canService),
      diagnosticsService_(diagnosticsService),
      observedConnectionGeneration_(0),
      lastRssiSentMs_(0),
      lastUptimeSecondsSentMs_(0),
      lastUptimeMillisecondsSentMs_(0),
      lastCanStateSentMs_(0),
      lastRuntimeHealthSentMs_(0),
      runtimeHealthSent_(false),
      previousMillis_(0),
      uptimeMilliseconds_(0)
{
}

void Telemetry::Service::begin()
{
    previousMillis_ = millis();
}

void Telemetry::Service::update()
{
    const uint32_t now = millis();
    updateUptime(now);
    // Gateway health must reach the network watchdog even while Core TCP is
    // disconnected; otherwise a dead IP path is indistinguishable from an
    // intentionally stopped server.
    sendPing();

    if (!tcpClient_.isConnected()) {
        return;
    }

    const uint32_t generation = tcpClient_.connectionGeneration();
    const bool newConnection = generation != observedConnectionGeneration_;
    if (newConnection) {
        observedConnectionGeneration_ = generation;
        sendResetReason();
        sendString(
            TelemetryIds::FIRMWARE_BUILD_DATE,
            String(__DATE__ " " __TIME__));
    }

    sendRssi(now, newConnection);
    sendUptimeSeconds(now, newConnection);
    sendUptimeMilliseconds(now, newConnection);
    sendCanState(now,newConnection);
    sendRuntimeHealth(now);
}

void Telemetry::Service::updateUptime(uint32_t now)
{
    uptimeMilliseconds_ += static_cast<uint32_t>(now - previousMillis_);
    previousMillis_ = now;
}

void Telemetry::Service::sendRssi(uint32_t now, bool force)
{
    if (!force &&
        static_cast<uint32_t>(now - lastRssiSentMs_) < RSSI_INTERVAL_MS) {
        return;
    }

    lastRssiSentMs_ = now;
    sendInt32(TelemetryIds::WIFI_RSSI, WiFi.RSSI());
}

void Telemetry::Service::sendUptimeSeconds(uint32_t now, bool force)
{
    if (!force &&
        static_cast<uint32_t>(now - lastUptimeSecondsSentMs_) <
            UPTIME_SECONDS_INTERVAL_MS) {
        return;
    }

    lastUptimeSecondsSentMs_ = now;

    const uint64_t seconds64 = uptimeMilliseconds_ / 1000ULL;
    const int32_t seconds = seconds64 >
            static_cast<uint64_t>(std::numeric_limits<int32_t>::max())
        ? std::numeric_limits<int32_t>::max()
        : static_cast<int32_t>(seconds64);

    sendInt32(TelemetryIds::UPTIME_SECONDS, seconds);
}

void Telemetry::Service::sendUptimeMilliseconds(uint32_t now, bool force)
{
    if (!force &&
        static_cast<uint32_t>(now - lastUptimeMillisecondsSentMs_) <
            UPTIME_MILLISECONDS_INTERVAL_MS) {
        return;
    }

    lastUptimeMillisecondsSentMs_ = now;
    sendDouble(
        TelemetryIds::UPTIME_MILLISECONDS,
        static_cast<double>(uptimeMilliseconds_)
    );
}

void Telemetry::Service::sendPing()
{
    int32_t milliseconds = -1;
    if (pingService_.takeResult(milliseconds)) {
        tcpClient_.reportGatewayPing(milliseconds);
        if (tcpClient_.isConnected())
            sendInt32(TelemetryIds::ROUTER_PING_MS, milliseconds);
    }
}

void Telemetry::Service::sendResetReason()
{
    sendString(
        TelemetryIds::LAST_RESET_REASON,
        String(resetReasonText(esp_reset_reason()))
    );
}

void Telemetry::Service::sendCanState(uint32_t now,bool force)
{
    if (!force && static_cast<uint32_t>(now - lastCanStateSentMs_) <
                      CAN_STATE_INTERVAL_MS)
        return;
    lastCanStateSentMs_ = now;

    sendUint64(
        TelemetryIds::UPTIME_MICROSECONDS,
        static_cast<uint64_t>(esp_timer_get_time()));
    // GPIO32 is CAN1 INT (CAN0 INT is GPIO19). TX_LOCK reports only the
    // explicit emergency profile; the normal release keeps both buses in
    // read/write mode.
    sendUint8(
        TelemetryIds::TX_LOCK_ENGAGED,
        canService_.transmitLocked() ? 1 : 0);
    sendUint8(TelemetryIds::ACTIVITY_LED_ACTIVE,0);

    const uint16_t speedIds[] = {
        TelemetryIds::CAN_BUS0_SPEED_HZ,TelemetryIds::CAN_BUS1_SPEED_HZ};
    const uint16_t enabledIds[] = {
        TelemetryIds::CAN_BUS0_ENABLED,TelemetryIds::CAN_BUS1_ENABLED};
    const uint16_t listenIds[] = {
        TelemetryIds::CAN_BUS0_LISTEN_ONLY,TelemetryIds::CAN_BUS1_LISTEN_ONLY};
    const uint16_t overflowIds[] = {
        TelemetryIds::MCP_BUS0_RX_OVERFLOW_COUNT,
        TelemetryIds::MCP_BUS1_RX_OVERFLOW_COUNT};
    const uint16_t readErrorIds[] = {
        TelemetryIds::MCP_BUS0_READ_ERROR_COUNT,
        TelemetryIds::MCP_BUS1_READ_ERROR_COUNT};
    const uint16_t txRejectedIds[] = {
        TelemetryIds::MCP_BUS0_TX_REJECTED_COUNT,
        TelemetryIds::MCP_BUS1_TX_REJECTED_COUNT};
    const uint16_t txErrorIds[] = {
        TelemetryIds::MCP_BUS0_TX_ERROR_COUNT,
        TelemetryIds::MCP_BUS1_TX_ERROR_COUNT};
    const uint16_t canstatIds[] = {
        TelemetryIds::MCP_BUS0_CANSTAT,TelemetryIds::MCP_BUS1_CANSTAT};
    const uint16_t canintfIds[] = {
        TelemetryIds::MCP_BUS0_CANINTF,TelemetryIds::MCP_BUS1_CANINTF};
    const uint16_t eflgIds[] = {
        TelemetryIds::MCP_BUS0_EFLG,TelemetryIds::MCP_BUS1_EFLG};

    for (uint8_t bus = 0; bus < CorsaCanProtocol::ACTIVE_BUS_COUNT; ++bus) {
        const Can::BusStatistics stats = canService_.statistics(bus);
        sendUint32(speedIds[bus],canService_.busSpeed(bus));
        sendUint8(enabledIds[bus],canService_.busEnabled(bus) ? 1 : 0);
        sendUint8(listenIds[bus],canService_.busListenOnly(bus) ? 1 : 0);
        sendUint32(overflowIds[bus],stats.rxOverflowEvents);
        sendUint32(readErrorIds[bus],stats.readErrors);
        sendUint32(txRejectedIds[bus],stats.txRejected);
        sendUint32(txErrorIds[bus],stats.txErrors);
        sendUint8(canstatIds[bus],stats.health.canstat);
        sendUint8(canintfIds[bus],stats.health.canintf);
        sendUint8(eflgIds[bus],stats.health.eflg);
    }

    sendUint32(
        TelemetryIds::DROPPED_RAW_FRAMES_COUNT,
        canService_.droppedRawFrames() + canService_.staleRawFrames());

    sendUint8(
        TelemetryIds::ELM_TCP_CLIENT_CONNECTED,
        diagnosticsService_.elmConnected() ? 1 : 0);
    sendUint8(
        TelemetryIds::ELM_ECHO_ENABLED,
        diagnosticsService_.elmEchoEnabled() ? 1 : 0);
    sendUint8(
        TelemetryIds::ELM_LINEFEEDS_ENABLED,
        diagnosticsService_.elmLinefeedsEnabled() ? 1 : 0);
    sendUint8(
        TelemetryIds::ELM_SPACES_ENABLED,
        diagnosticsService_.elmSpacesEnabled() ? 1 : 0);
    sendUint8(
        TelemetryIds::ELM_HEADERS_ENABLED,
        diagnosticsService_.elmHeadersEnabled() ? 1 : 0);
    sendUint32(
        TelemetryIds::ELM_REQUEST_CAN_ID,
        diagnosticsService_.elmRequestId());
    sendUint8(
        TelemetryIds::ELM_RESPONSE_FILTER_ENABLED,
        diagnosticsService_.elmFilterEnabled() ? 1 : 0);
    sendUint8(
        TelemetryIds::ELM_RESPONSE_FILTER_EXPLICIT,
        diagnosticsService_.elmFilterExplicit() ? 1 : 0);
    sendUint32(
        TelemetryIds::ELM_RESPONSE_FILTER_ID,
        diagnosticsService_.elmFilterId());
    sendUint32(
        TelemetryIds::ELM_RESPONSE_TIMEOUT_MS,
        diagnosticsService_.elmTimeoutMs());
    sendUint8(
        TelemetryIds::GVRET_STREAM_ALLOWED,
        diagnosticsService_.gvretStreamAllowed() ? 1 : 0);
    sendUint8(
        TelemetryIds::GVRET_BINARY_MODE,
        diagnosticsService_.gvretBinaryMode() ? 1 : 0);
    sendUint8(
        TelemetryIds::FUEL_LEVEL_PERCENT,
        diagnosticsService_.fuelLevelPercent());
}

void Telemetry::Service::sendRuntimeHealth(uint32_t now)
{
    const std::uint32_t interval = runtimeHealthSent_
        ? RUNTIME_HEALTH_INTERVAL_MS
        : RUNTIME_HEALTH_FIRST_MS;
    if (static_cast<std::uint32_t>(now - lastRuntimeHealthSentMs_) < interval)
        return;

    lastRuntimeHealthSentMs_ = now;
    runtimeHealthSent_ = true;

    const std::uint32_t freeHeap = static_cast<std::uint32_t>(
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    const std::uint32_t minimumHeap = static_cast<std::uint32_t>(
        heap_caps_get_minimum_free_size(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    const std::uint32_t largestHeap = static_cast<std::uint32_t>(
        heap_caps_get_largest_free_block(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    const Network::TcpStatistics tcp = tcpClient_.statistics();

    sendUint32(TelemetryIds::FREE_HEAP_MEMORY,freeHeap);
    sendUint32(TelemetryIds::MINIMUM_FREE_HEAP_MEMORY,minimumHeap);

    // TcpClient queue records are capped at 64 encoded bytes: four header
    // bytes plus at most 60 value bytes. Split one coherent rh1 snapshot into
    // four bounded records instead of inflating every high-rate queue entry.
    const auto sendHealthLine = [this](const char* format,auto... values) {
        std::array<char,RUNTIME_HEALTH_VALUE_LIMIT + 1> text{};
        const int length = std::snprintf(
            text.data(),text.size(),format,values...);
        if (length <= 0 || static_cast<std::size_t>(length) >= text.size())
            return false;
        return tcpClient_.sendValue(
            TelemetryIds::DEBUG_LOG,
            reinterpret_cast<const std::uint8_t*>(text.data()),
            static_cast<std::size_t>(length));
    };
    sendHealthLine(
        RUNTIME_HEALTH_HEAP_FORMAT,
        static_cast<unsigned long>(freeHeap),
        static_cast<unsigned long>(minimumHeap),
        static_cast<unsigned long>(largestHeap));
    sendHealthLine(
        RUNTIME_HEALTH_TASK_A_FORMAT,
        static_cast<unsigned long>(uxTaskGetStackHighWaterMark(nullptr)),
        static_cast<unsigned long>(tcp.tcpTaskStackHighWaterBytes),
        static_cast<unsigned long>(tcp.supervisorTaskStackHighWaterBytes));
    sendHealthLine(
        RUNTIME_HEALTH_TASK_B_FORMAT,
        static_cast<unsigned long>(canService_.readerStackHighWaterBytes(0)),
        static_cast<unsigned long>(canService_.readerStackHighWaterBytes(1)),
        static_cast<unsigned long>(canService_.rawTaskStackHighWaterBytes()),
        static_cast<unsigned long>(canService_.txTaskStackHighWaterBytes()));
    sendHealthLine(
        RUNTIME_HEALTH_TASK_C_FORMAT,
        static_cast<unsigned long>(canService_.summaryTaskStackHighWaterBytes()),
        static_cast<unsigned long>(
            diagnosticsService_.elmTaskStackHighWaterBytes()),
        static_cast<unsigned long>(
            diagnosticsService_.gvretTaskStackHighWaterBytes()),
        static_cast<unsigned long>(OTAService::taskStackHighWaterBytes()));
    sendHealthLine(
        RUNTIME_HEALTH_NETWORK_FORMAT,
        static_cast<unsigned long>(tcp.disconnects),
        static_cast<unsigned long>(tcp.sendWouldBlock),
        static_cast<unsigned long>(tcp.sendErrors),
        static_cast<long>(tcp.lastSendErrno));
    sendHealthLine(
        RUNTIME_HEALTH_QUEUE_FORMAT,
        static_cast<unsigned long>(tcp.queueHighWatermark),
        static_cast<unsigned long>(tcp.droppedOldest),
        static_cast<unsigned long>(tcp.staleRaw));
    sendHealthLine(
        RUNTIME_HEALTH_WIFI_FORMAT,
        static_cast<int>(WiFi.getTxPower()),
        static_cast<int>(WiFi.getSleep()));
    sendHealthLine(
        RUNTIME_HEALTH_FAILURE_FORMAT,
        static_cast<unsigned long>(tcp.writeFailures),
        static_cast<unsigned long>(tcp.supervisorSocketShutdowns),
        static_cast<unsigned long>(tcp.supervisorTaskStalls));
    sendHealthLine(
        RUNTIME_HEALTH_STALL_FORMAT,
        static_cast<unsigned long>(tcp.writeStallEpisodes),
        static_cast<unsigned long>(tcp.writeStallRecoveries),
        static_cast<unsigned long>(tcp.maxWriteStallDurationMs));
    sendHealthLine(
        RUNTIME_HEALTH_PROBE_FORMAT,
        static_cast<unsigned long>(tcp.socketProbePeerClosures),
        static_cast<unsigned long>(tcp.socketProbeErrors),
        static_cast<long>(tcp.lastSocketProbeErrno));
}

bool Telemetry::Service::sendUint8(uint16_t id,uint8_t value)
{
    Protocol::Packet packet;
    return Protocol::createUint8Packet(id,value,packet) &&
           tcpClient_.sendPacket(packet);
}

bool Telemetry::Service::sendUint32(uint16_t id,uint32_t value)
{
    Protocol::Packet packet;
    return Protocol::createUint32Packet(id,value,packet) &&
           tcpClient_.sendPacket(packet);
}

bool Telemetry::Service::sendUint64(uint16_t id,uint64_t value)
{
    Protocol::Packet packet;
    return Protocol::createUint64Packet(id,value,packet) &&
           tcpClient_.sendPacket(packet);
}

bool Telemetry::Service::sendInt32(uint16_t id, int32_t value)
{
    Protocol::Packet packet;
    return Protocol::createInt32Packet(id, value, packet) &&
           tcpClient_.sendPacket(packet);
}

bool Telemetry::Service::sendDouble(uint16_t id, double value)
{
    Protocol::Packet packet;
    return Protocol::createDoublePacket(id, value, packet) &&
           tcpClient_.sendPacket(packet);
}

bool Telemetry::Service::sendString(uint16_t id, const String& value)
{
    Protocol::Packet packet;
    return Protocol::createStringPacket(id, value, packet) &&
           tcpClient_.sendPacket(packet);
}
