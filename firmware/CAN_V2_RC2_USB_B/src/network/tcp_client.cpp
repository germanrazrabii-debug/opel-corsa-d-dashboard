#include "tcp_client.h"

#include "socket_liveness_policy.h"
#include "wifi_recovery_policy.h"
#include "write_batch_policy.h"
#include "pipeline_task_priorities.h"
#include "protocol/coder.h"
#include "telemetry/ids.h"

#include <cerrno>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_wifi.h>
#include <lwip/sockets.h>
#include <lwip/tcp.h>
#include <vector>

#include "usb/binary_log_silencer.h"

namespace
{
    constexpr uint32_t WIFI_RECONNECT_INTERVAL_MS = 10000;
    constexpr uint32_t TCP_RECONNECT_INTERVAL_MS = 3000;
    constexpr uint32_t TCP_FAILURE_LOG_INTERVAL_MS = 30000;
    constexpr int32_t TCP_CONNECT_TIMEOUT_MS = 1000;
    // The observed failure class can pause delivery for 5-15 seconds while
    // CAN reception continues. Keep a partial TCP record intact long enough
    // for lwIP retransmission/window recovery, but never block this task.
    constexpr uint32_t TCP_STALL_PROGRESS_LOG_INTERVAL_MS = 5000;
    // Не резервировать RAM под данные, которые RAW freshness policy всё равно
    // отбросит. Остаток internal heap нужен lwIP и безопасному OTA update.
    constexpr size_t OUTGOING_QUEUE_LENGTH = 256;
    constexpr size_t CRITICAL_QUEUE_LENGTH = 32;
    constexpr size_t MAX_INBOUND_BYTES_PER_PASS = 2048;
    // A raw CAN packet is 32 bytes on the wire. Forty-four such packets fit
    // below the configured lwIP MSS (1436 bytes), so one flush normally
    // consumes one TCP segment instead of dozens of pbuf queue entries.
    // Sparse telemetry is still delivered within 100 ms.
    constexpr size_t WRITE_BATCH_PACKET_THRESHOLD = 44;
    constexpr uint32_t WRITE_BATCH_MAX_DELAY_MS = 100;
    // CAN readers own Core 1. The TCP writer runs on Core 0 so socket/queue
    // critical sections cannot mask the MCP2515 GPIO interrupt; its priority
    // still keeps it ahead of the RAW producer on that core.
    constexpr UBaseType_t TCP_TASK_PRIORITY =
        static_cast<UBaseType_t>(PipelineTaskPriorities::TCP_WRITER);
    constexpr UBaseType_t TCP_SUPERVISOR_TASK_PRIORITY = 3;
    constexpr uint32_t TCP_SUPERVISOR_INTERVAL_MS = 50;
    constexpr uint32_t WIFI_EVENT_CONNECTED = 0x01;
    constexpr uint32_t WIFI_EVENT_DISCONNECTED = 0x02;
    constexpr uint32_t WIFI_EVENT_GOT_IP = 0x04;
    static_assert(
        TCP_TASK_PRIORITY > 4U,
        "TCP consumer priority is too low for the release data plane");
}

Network::TcpClient::TcpClient(const TcpClientConfig& config)
    : config_(config),
      packetHandler_(nullptr),
      streamParser_(),
      previousWifiStatus_(WL_NO_SHIELD),
      lastWifiAttemptMs_(0),
      lastTcpAttemptMs_(0),
      lastTcpFailureLogMs_(0),
      consecutiveTcpConnectFailures_(0),
      lastHealthyTcpMs_(0),
      connectionGeneration_(0),
      tcpWasConnected_(false),
      hadSuccessfulTcpConnection_(false),
      gatewayPingObserved_(false),
      consecutiveGatewayPingFailures_(0),
      trySecondaryNext_(false),
      connectedServerIp_(),
      outgoingQueue_(nullptr),
      criticalQueue_(nullptr),
      outgoingQueueMutex_(nullptr),
      taskHandle_(nullptr),
      supervisorTaskHandle_(nullptr),
      connected_(false)
{
}

bool Network::TcpClient::begin(PacketHandler packetHandler)
{
    packetHandler_ = packetHandler;

    outgoingQueue_ = xQueueCreate(
        OUTGOING_QUEUE_LENGTH,sizeof(OutgoingPacket));
    criticalQueue_ = xQueueCreate(
        CRITICAL_QUEUE_LENGTH,sizeof(OutgoingPacket));
    outgoingQueueMutex_ = xSemaphoreCreateMutex();
    if (outgoingQueue_ == nullptr || criticalQueue_ == nullptr ||
        outgoingQueueMutex_ == nullptr) {
        Serial.println("[TCP] Не удалось создать исходящие очереди/mutex");
        if (outgoingQueue_ != nullptr)vQueueDelete(outgoingQueue_);
        if (criticalQueue_ != nullptr)vQueueDelete(criticalQueue_);
        if (outgoingQueueMutex_ != nullptr)vSemaphoreDelete(outgoingQueueMutex_);
        outgoingQueue_ = nullptr;
        criticalQueue_ = nullptr;
        outgoingQueueMutex_ = nullptr;
        return false;
    }

    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    // WiFi.mode() starts the ESP-IDF driver synchronously, but Arduino's
    // setTxPower() rejects the call until its asynchronous STA_STARTED_BIT is
    // published. Configure and read back the driver directly so the result is
    // real, rather than WiFi.getTxPower()'s pre-start fallback value.
    constexpr std::int8_t MAXIMUM_TX_POWER_QUARTER_DBM = 80;
    const esp_err_t txPowerSetResult = esp_wifi_set_max_tx_power(
        MAXIMUM_TX_POWER_QUARTER_DBM);
    std::int8_t actualTxPowerQuarterDbm = 0;
    const esp_err_t txPowerReadResult = esp_wifi_get_max_tx_power(
        &actualTxPowerQuarterDbm);
    // Энергосбережение Wi-Fi добавляет рывки задержки, неприемлемые для живого raw CAN-потока.
    WiFi.setSleep(false);
    Serial.printf(
        "[WiFi] tx_power_set_err=%d tx_power_read_err=%d "
        "tx_power_qdbm=%d sleep=%d\n",
        static_cast<int>(txPowerSetResult),
        static_cast<int>(txPowerReadResult),
        static_cast<int>(actualTxPowerQuarterDbm),
        static_cast<int>(WiFi.getSleep()));
    WiFi.setAutoReconnect(true);
    wifiEventHandlerId_ = WiFi.onEvent(
        [this](arduino_event_id_t event,arduino_event_info_t info)
        {
            handleWifiEvent(event,info);
        });

    if (!WiFi.config(
            config_.localIp,
            config_.gateway,
            config_.subnet,
            config_.dns)) {
        Serial.println("[WiFi] Ошибка статической конфигурации");
    }

    Serial.printf(
        "[WiFi] Подключение к %s, IP %s\n",
        config_.ssid,
        config_.localIp.toString().c_str()
    );

    WiFi.begin(config_.ssid, config_.password);
    lastWifiAttemptMs_ = millis();
    previousWifiStatus_ = WiFi.status();

    const BaseType_t result = xTaskCreatePinnedToCore(
        taskEntry,
        "core-tcp",
        8192,
        this,
        TCP_TASK_PRIORITY,
        &taskHandle_,
        0);
    if (result != pdPASS) {
        taskHandle_ = nullptr;
        Serial.println("[TCP] Не удалось создать сетевую задачу");
        WiFi.removeEvent(wifiEventHandlerId_);
        vQueueDelete(outgoingQueue_);
        vQueueDelete(criticalQueue_);
        vSemaphoreDelete(outgoingQueueMutex_);
        outgoingQueue_ = nullptr;
        criticalQueue_ = nullptr;
        outgoingQueueMutex_ = nullptr;
        return false;
    }

    const BaseType_t supervisorResult = xTaskCreatePinnedToCore(
        supervisorTaskEntry,
        "tcp-supervisor",
        3072,
        this,
        TCP_SUPERVISOR_TASK_PRIORITY,
        &supervisorTaskHandle_,
        0);
    if (supervisorResult != pdPASS)
    {
        Serial.println("[TCP] Не удалось создать независимый writer supervisor");
        vTaskDelete(taskHandle_);
        taskHandle_ = nullptr;
        WiFi.removeEvent(wifiEventHandlerId_);
        vQueueDelete(outgoingQueue_);
        vQueueDelete(criticalQueue_);
        vSemaphoreDelete(outgoingQueueMutex_);
        outgoingQueue_ = nullptr;
        criticalQueue_ = nullptr;
        outgoingQueueMutex_ = nullptr;
        return false;
    }
    return true;
}

void Network::TcpClient::handleWifiEvent(
    arduino_event_id_t event,
    arduino_event_info_t info)
{
    const std::uint32_t now = millis();
    std::uint16_t disconnectReason = 0;

    portENTER_CRITICAL(&statsMux_);
    stats_.lastWifiEventMs = now;
    if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED)
        ++stats_.wifiStaConnectedEvents;
    else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    {
        ++stats_.wifiStaDisconnectedEvents;
        disconnectReason = info.wifi_sta_disconnected.reason;
        stats_.lastWifiDisconnectReason = disconnectReason;
    }
    else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP)
        ++stats_.wifiStaGotIpEvents;
    portEXIT_CRITICAL(&statsMux_);

    // The Arduino Wi-Fi callback runs in an event task. Keep it bounded:
    // counters and an atomic deferred log only; no Serial/WiFi calls here.
    if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED)
        deferredWifiEventMask_.fetch_or(WIFI_EVENT_CONNECTED);
    else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    {
        deferredWifiDisconnectReason_.store(disconnectReason);
        deferredWifiEventMask_.fetch_or(WIFI_EVENT_DISCONNECTED);
    }
    else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP)
        deferredWifiEventMask_.fetch_or(WIFI_EVENT_GOT_IP);
}

void Network::TcpClient::update()
{
    if (taskHandle_ != nullptr)return;
    // A failed begin() deletes the protocol queues. Do not fall back to a
    // half-initialized synchronous Core connection that could accept a CAN TX
    // request but have no queue in which to return its result. Wi-Fi/OTA keep
    // their own Arduino tasks and auto-reconnect policy.
    if (outgoingQueue_ == nullptr || criticalQueue_ == nullptr ||
        outgoingQueueMutex_ == nullptr)
        return;
}

void Network::TcpClient::updateWifi(uint32_t now)
{
    const std::uint32_t deferredEvents =
        deferredWifiEventMask_.exchange(0);
    if ((deferredEvents & WIFI_EVENT_CONNECTED) != 0U)
        Serial.printf("[WiFi EVENT] STA_CONNECTED at_ms=%lu\n",
                      static_cast<unsigned long>(now));
    if ((deferredEvents & WIFI_EVENT_DISCONNECTED) != 0U)
        Serial.printf(
            "[WiFi EVENT] STA_DISCONNECTED at_ms=%lu reason=%u status=%d\n",
            static_cast<unsigned long>(now),
            static_cast<unsigned>(deferredWifiDisconnectReason_.load()),
            static_cast<int>(WiFi.status()));
    if ((deferredEvents & WIFI_EVENT_GOT_IP) != 0U)
        Serial.printf(
            "[WiFi EVENT] STA_GOT_IP at_ms=%lu ip=%s\n",
            static_cast<unsigned long>(now),
            WiFi.localIP().toString().c_str());

    const wl_status_t status = WiFi.status();

    if (status != previousWifiStatus_) {
        if (status == WL_CONNECTED) {
            Serial.printf(
                "[WiFi] Подключено: IP=%s RSSI=%d dBm\n",
                WiFi.localIP().toString().c_str(),
                WiFi.RSSI()
            );
        } else if (previousWifiStatus_ == WL_CONNECTED) {
            Serial.printf("[WiFi] Соединение потеряно, status=%d\n", status);
            closeTcp("Wi-Fi отключён", true);
            resetConsecutiveConnectFailures();
        }

        previousWifiStatus_ = status;
    }

    if (status != WL_CONNECTED &&
        static_cast<uint32_t>(now - lastWifiAttemptMs_) >=
            WIFI_RECONNECT_INTERVAL_MS) {
        lastWifiAttemptMs_ = now;
        WiFi.disconnect(false, false);
        WiFi.begin(config_.ssid, config_.password);
        Serial.println("[WiFi] Повторная попытка подключения");
    }
}

void Network::TcpClient::updateTcp(uint32_t now)
{
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }

    if (tcpSocketAlive()) {
        connected_.store(true);
        tcpWasConnected_ = true;

        if (!readIncomingData()) {
            closeTcp("Повреждён входной пакет", true);
            return;
        }
        flushOutgoing(now);
        return;
    }

    if (tcpWasConnected_) {
        closeTcp("Сервер закрыл соединение", true);
    }

    if (static_cast<uint32_t>(now - lastTcpAttemptMs_) <
        TCP_RECONNECT_INTERVAL_MS) {
        return;
    }

    lastTcpAttemptMs_ = now;
    client_.stop();

    const IPAddress candidateIp = trySecondaryNext_
        ? config_.secondaryServerIp
        : config_.primaryServerIp;
    trySecondaryNext_ = !trySecondaryNext_;

    portENTER_CRITICAL(&statsMux_);
    ++stats_.connectAttempts;
    portEXIT_CRITICAL(&statsMux_);
    const std::uint32_t connectStartedAt = millis();
    errno = 0;
    const bool connected = client_.connect(
            candidateIp,
            config_.serverPort,
            TCP_CONNECT_TIMEOUT_MS);
    const std::uint32_t connectDurationMs =
        static_cast<std::uint32_t>(millis() - connectStartedAt);
    const int connectErrno = connected ? 0 : errno;

    portENTER_CRITICAL(&statsMux_);
    stats_.lastConnectDurationMs = connectDurationMs;
    stats_.lastConnectErrno = connectErrno;
    if (!connected) {
        ++stats_.connectFailures;
        if (consecutiveTcpConnectFailures_ < UINT32_MAX)
            ++consecutiveTcpConnectFailures_;
        stats_.consecutiveConnectFailures =
            consecutiveTcpConnectFailures_;
    }
    portEXIT_CRITICAL(&statsMux_);

    if (connected) {
        // Application batching already coalesces RAW records to one MSS-sized
        // write. Disable Nagle so a partial tail cannot wait on delayed ACKs.
        const int noDelayResult = client_.setNoDelay(true);
        const bool noDelayEnabled = client_.getNoDelay();
        const int keepAliveEnabled = 1;
        const int keepIdleSeconds = 10;
        const int keepIntervalSeconds = 3;
        const int keepCount = 3;
        const int keepAliveResult = ::setsockopt(
            client_.fd(),
            SOL_SOCKET,
            SO_KEEPALIVE,
            &keepAliveEnabled,
            sizeof(keepAliveEnabled));
        const int keepIdleResult = ::setsockopt(
            client_.fd(),
            IPPROTO_TCP,
            TCP_KEEPIDLE,
            &keepIdleSeconds,
            sizeof(keepIdleSeconds));
        const int keepIntervalResult = ::setsockopt(
            client_.fd(),
            IPPROTO_TCP,
            TCP_KEEPINTVL,
            &keepIntervalSeconds,
            sizeof(keepIntervalSeconds));
        const int keepCountResult = ::setsockopt(
            client_.fd(),
            IPPROTO_TCP,
            TCP_KEEPCNT,
            &keepCount,
            sizeof(keepCount));
        streamParser_.reset();
        tcpWasConnected_ = true;
        connectedServerIp_ = candidateIp;
        int sendBufferBytes = 0;
        socklen_t sendBufferLength = sizeof(sendBufferBytes);
        if (::getsockopt(
                client_.fd(),
                SOL_SOCKET,
                SO_SNDBUF,
                &sendBufferBytes,
                &sendBufferLength) != 0) {
            sendBufferBytes = 0;
        }
        portENTER_CRITICAL(&statsMux_);
        ++connectionGeneration_;
        ++stats_.successfulConnections;
        stats_.consecutiveConnectFailures = 0;
        stats_.socketSendBufferBytes =
            sendBufferBytes > 0
                ? static_cast<std::uint32_t>(sendBufferBytes)
                : 0U;
        portEXIT_CRITICAL(&statsMux_);
        connected_.store(true);
        hadSuccessfulTcpConnection_ = true;
        consecutiveTcpConnectFailures_ = 0;
        lastHealthyTcpMs_ = now;
        lastTcpFailureLogMs_ = 0;

        Serial.printf(
            "[TCP] Подключено к %s:%u, "
            "TCP_NODELAY=0 option_set=%u readback=%u "
            "keepalive=%u/%u/%u/%u fd=%d sndbuf=%d "
            "connect_ms=%lu send_mode=MSG_DONTWAIT "
            "batch=%u packets/%lu ms capacity=%uB "
            "stall_idle=%lums absolute=%lums\n",
            candidateIp.toString().c_str(),
            static_cast<unsigned>(config_.serverPort),
            noDelayResult == 0 ? 1U : 0U,
            noDelayEnabled ? 1U : 0U,
            keepAliveResult == 0 ? 1U : 0U,
            keepIdleResult == 0 ? 1U : 0U,
            keepIntervalResult == 0 ? 1U : 0U,
            keepCountResult == 0 ? 1U : 0U,
            client_.fd(),
            sendBufferBytes,
            static_cast<unsigned long>(connectDurationMs),
            static_cast<unsigned>(WRITE_BATCH_PACKET_THRESHOLD),
            static_cast<unsigned long>(WRITE_BATCH_MAX_DELAY_MS),
            static_cast<unsigned>(WRITE_BATCH_CAPACITY),
            static_cast<unsigned long>(
                Detail::PENDING_WRITE_IDLE_TIMEOUT_MS),
            static_cast<unsigned long>(
                Detail::PENDING_WRITE_ABSOLUTE_TIMEOUT_MS)
        );
        return;
    }

    const bool firstFailure = lastTcpFailureLogMs_ == 0;
    if (firstFailure ||
        static_cast<uint32_t>(now - lastTcpFailureLogMs_) >=
            TCP_FAILURE_LOG_INTERVAL_MS) {
        lastTcpFailureLogMs_ = now;
        Serial.printf(
            "[TCP] Адрес %s:%u пока недоступен, "
            "connect_ms=%lu errno=%d, пробуем второй\n",
            candidateIp.toString().c_str(),
            static_cast<unsigned>(config_.serverPort),
            static_cast<unsigned long>(connectDurationMs),
            connectErrno
        );
    }
}

bool Network::TcpClient::tcpSocketAlive()
{
    const int socketFd = client_.fd();
    if (!tcpWasConnected_ || socketFd < 0)return false;

    std::uint8_t peekByte = 0;
    errno = 0;
    const int received = ::recv(
        socketFd,&peekByte,1,MSG_DONTWAIT | MSG_PEEK);
    const int receiveErrno = received < 0 ? errno : 0;
    if (Detail::socketPeekIndicatesAlive(received,receiveErrno))return true;

    portENTER_CRITICAL(&statsMux_);
    if (received == 0)++stats_.socketProbePeerClosures;
    else ++stats_.socketProbeErrors;
    stats_.lastSocketProbeErrno = receiveErrno;
    portEXIT_CRITICAL(&statsMux_);
    Serial.printf(
        "[TCP PROBE] closed fd=%d recv=%d errno=%d\n",
        socketFd,received,receiveErrno);
    return false;
}

bool Network::TcpClient::updateNetworkWatchdog(uint32_t now)
{
    bool gatewayPingObserved = false;
    std::uint32_t consecutiveGatewayPingFailures = 0;
    portENTER_CRITICAL(&statsMux_);
    gatewayPingObserved = gatewayPingObserved_;
    consecutiveGatewayPingFailures =
        consecutiveGatewayPingFailures_;
    portEXIT_CRITICAL(&statsMux_);

    if (!Detail::shouldRestartEspAfterNetworkFailure(
            false,
            WiFi.status() == WL_CONNECTED,
            hadSuccessfulTcpConnection_,
            gatewayPingObserved,
            consecutiveGatewayPingFailures,
            now,
            lastHealthyTcpMs_))
        return false;

    portENTER_CRITICAL(&statsMux_);
    ++stats_.espRestartRequests;
    portEXIT_CRITICAL(&statsMux_);

    Serial.printf(
        "[NETWORK WATCHDOG] TCP progress and gateway ping absent for "
        "%lu ms, ping_failures=%lu wifi=%d rssi=%ld "
        "heap=%u min_heap=%u largest=%u stack_hwm=%u; "
        "ESP.restart(), new CAN epoch\n",
        static_cast<unsigned long>(
            static_cast<std::uint32_t>(now - lastHealthyTcpMs_)),
        static_cast<unsigned long>(consecutiveGatewayPingFailures),
        static_cast<int>(WiFi.status()),
        static_cast<long>(
            WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0),
        static_cast<unsigned>(
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(
            heap_caps_get_minimum_free_size(
                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(
            heap_caps_get_largest_free_block(
                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    Serial.flush();
    delay(50);
    ESP.restart();
    return true;
}

void Network::TcpClient::reportGatewayPing(int32_t milliseconds)
{
    const std::uint32_t now = millis();
    portENTER_CRITICAL(&statsMux_);
    stats_.lastGatewayPingResultMs = now;
    if (milliseconds >= 0)
    {
        gatewayPingObserved_ = true;
        ++stats_.gatewayPingSuccesses;
        stats_.lastGatewayPingSuccessMs = now;
        consecutiveGatewayPingFailures_ = 0;
        stats_.consecutiveGatewayPingFailures = 0;
    }
    else
    {
        ++stats_.gatewayPingFailures;
        if (consecutiveGatewayPingFailures_ < UINT32_MAX)
            ++consecutiveGatewayPingFailures_;
        stats_.consecutiveGatewayPingFailures =
            consecutiveGatewayPingFailures_;
    }
    portEXIT_CRITICAL(&statsMux_);
}

void Network::TcpClient::resetConsecutiveConnectFailures()
{
    consecutiveTcpConnectFailures_ = 0;
    portENTER_CRITICAL(&statsMux_);
    stats_.consecutiveConnectFailures = 0;
    portEXIT_CRITICAL(&statsMux_);
}

bool Network::TcpClient::readIncomingData()
{
    uint8_t chunk[512] = {};
    std::size_t processedBytes = 0;

    while (client_.available() > 0 &&
           processedBytes < MAX_INBOUND_BYTES_PER_PASS) {
        const int availableBytes = client_.available();
        size_t requested =
            static_cast<size_t>(availableBytes) < sizeof(chunk)
                ? static_cast<size_t>(availableBytes)
                : sizeof(chunk);
        const std::size_t budget =
            MAX_INBOUND_BYTES_PER_PASS - processedBytes;
        if (requested > budget)requested = budget;

        const int received = client_.read(chunk, requested);

        if (received < 0) {
            return false;
        }

        if (received == 0) {
            break;
        }
        processedBytes += static_cast<std::size_t>(received);

        lastHealthyTcpMs_ = millis();
        std::vector<Protocol::Packet> packets;
        if (!streamParser_.append(
                chunk,
                static_cast<size_t>(received),
                packets)) {
            portENTER_CRITICAL(&statsMux_);
            ++stats_.parserErrors;
            portEXIT_CRITICAL(&statsMux_);
            return false;
        }

        portENTER_CRITICAL(&statsMux_);
        stats_.packetsReceived += packets.size();
        portEXIT_CRITICAL(&statsMux_);
        if (packetHandler_ != nullptr) {
            for (size_t index = 0; index < packets.size(); ++index) {
                if (!packetHandler_(packets[index])) {
                    return false;
                }
            }
        }
    }

    return true;
}

bool Network::TcpClient::sendPacket(const Protocol::Packet& packet)
{
    return sendValue(packet.id,packet.value.data(),packet.value.size());
}

bool Network::TcpClient::sendValue(
    uint16_t id,
    const uint8_t* value,
    size_t valueLength)
{
    return sendValueAt(
        id,value,valueLength,millis(),0);
}

bool Network::TcpClient::sendValueAt(
    uint16_t id,
    const uint8_t* value,
    size_t valueLength,
    uint32_t capturedAtMs,
    uint32_t maximumAgeMs)
{
    return enqueueValue(
        id,value,valueLength,capturedAtMs,maximumAgeMs,
        connectionGeneration(),false);
}

bool Network::TcpClient::sendCriticalValue(
    uint16_t id,
    const uint8_t* value,
    size_t valueLength,
    uint32_t sessionGeneration,
    uint32_t maximumAgeMs)
{
    return enqueueValue(
        id,value,valueLength,millis(),maximumAgeMs,
        sessionGeneration,true);
}

bool Network::TcpClient::enqueueValue(
    uint16_t id,
    const uint8_t* value,
    size_t valueLength,
    uint32_t capturedAtMs,
    uint32_t maximumAgeMs,
    uint32_t sessionGeneration,
    bool critical)
{
    if (!TelemetryIds::isValidLength(id,valueLength) ||
        (valueLength > 0 && value == nullptr)) {
        portENTER_CRITICAL(&statsMux_);
        ++stats_.encodingErrors;
        portEXIT_CRITICAL(&statsMux_);
        Serial.printf(
            "[TCP] Ошибка кодирования ID=0x%04X\n",
            id
        );
        return false;
    }

    const size_t encodedLength = Protocol::HEADER_SIZE + valueLength;
    if (encodedLength > MAX_ENCODED_PACKET_SIZE ||
        outgoingQueue_ == nullptr || criticalQueue_ == nullptr ||
        outgoingQueueMutex_ == nullptr) {
        portENTER_CRITICAL(&statsMux_);
        ++stats_.encodingErrors;
        portEXIT_CRITICAL(&statsMux_);
        Serial.printf("[TCP] Пакет ID=0x%04X не помещается в очередь\n",id);
        return false;
    }

    if (!connected_.load() || sessionGeneration == 0 ||
        sessionGeneration != connectionGeneration())
    {
        portENTER_CRITICAL(&statsMux_);
        ++stats_.staleSessionDrops;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }

    OutgoingPacket queued = {};
    queued.capturedAtMs = capturedAtMs;
    queued.maximumAgeMs = maximumAgeMs;
    queued.sessionGeneration = sessionGeneration;
    queued.id = id;
    queued.length = static_cast<uint16_t>(encodedLength);
    queued.bytes[0] = static_cast<uint8_t>(id & 0xFFU);
    queued.bytes[1] = static_cast<uint8_t>(id >> 8);
    queued.bytes[2] = static_cast<uint8_t>(valueLength & 0xFFU);
    queued.bytes[3] = static_cast<uint8_t>(valueLength >> 8);
    if (valueLength > 0)
        memcpy(queued.bytes + Protocol::HEADER_SIZE,value,valueLength);

    if (xSemaphoreTake(outgoingQueueMutex_,pdMS_TO_TICKS(5)) != pdTRUE)
    {
        portENTER_CRITICAL(&statsMux_);
        ++stats_.enqueueFailures;
        if (critical)++stats_.criticalQueueFailures;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }

    QueueHandle_t destination = critical ? criticalQueue_ : outgoingQueue_;
    bool queuedSuccessfully = xQueueSend(destination,&queued,0) == pdTRUE;
    if (!queuedSuccessfully && !critical) {
        // Для живого автомобиля сохраняем самый новый кадр, а не старый backlog.
        OutgoingPacket discarded = {};
        const bool removed =
            xQueueReceive(outgoingQueue_,&discarded,0) == pdTRUE;
        portENTER_CRITICAL(&statsMux_);
        if (removed) {
            ++stats_.droppedOldest;
            if (discarded.id == TelemetryIds::RAW_CAN_FRAME)
                ++stats_.rawDroppedOldest;
        }
        else ++stats_.enqueueFailures;
        portEXIT_CRITICAL(&statsMux_);
        queuedSuccessfully =
            xQueueSend(outgoingQueue_,&queued,0) == pdTRUE;
        if (!queuedSuccessfully) {
            portENTER_CRITICAL(&statsMux_);
            ++stats_.enqueueFailures;
            portEXIT_CRITICAL(&statsMux_);
        }
    }
    else if (!queuedSuccessfully)
    {
        portENTER_CRITICAL(&statsMux_);
        ++stats_.criticalQueueFailures;
        portEXIT_CRITICAL(&statsMux_);
    }

    const uint32_t depth = static_cast<uint32_t>(
        uxQueueMessagesWaiting(outgoingQueue_) +
        uxQueueMessagesWaiting(criticalQueue_));
    xSemaphoreGive(outgoingQueueMutex_);
    if (!queuedSuccessfully)return false;

    portENTER_CRITICAL(&statsMux_);
    ++stats_.packetsQueued;
    if (depth > stats_.queueHighWatermark)
        stats_.queueHighWatermark = depth;
    portEXIT_CRITICAL(&statsMux_);
    return true;
}

void Network::TcpClient::flushOutgoing(uint32_t now)
{
    static_assert(
        WRITE_BATCH_CAPACITY >=
            WRITE_BATCH_PACKET_LIMIT * MAX_ENCODED_PACKET_SIZE,
        "TCP write batch cannot hold the configured number of packets");
    if (!connected_.load() || client_.fd() < 0 ||
        outgoingQueue_ == nullptr)return;
    if (!pendingWrite_.active && !buildPendingWrite(now))return;

    // Each attempt passes the complete remaining contiguous batch to lwIP.
    // This preserves framing while avoiding one send() call per 32-byte RAW
    // record. Repeat only when lwIP accepted a partial batch, and stop
    // immediately when the nonblocking writer makes no progress.
    for (std::size_t attempt = 0;
         attempt < WRITE_BATCH_PACKET_LIMIT && pendingWrite_.active;
         ++attempt)
    {
        const std::size_t previousOffset =
            pendingWrite_.writer.offset();
        advancePendingWrite(now);
        if (!pendingWrite_.active)break;
        if (pendingWrite_.writer.offset() == previousOffset)break;
    }
}

bool Network::TcpClient::buildPendingWrite(uint32_t now)
{
    if (outgoingQueueMutex_ == nullptr ||
        xSemaphoreTake(outgoingQueueMutex_,pdMS_TO_TICKS(5)) != pdTRUE)
        return false;

    const std::uint32_t generation = connectionGeneration();
    QueueHandle_t source = nullptr;
    bool critical = false;
    OutgoingPacket oldestPacket = {};

    for (QueueHandle_t candidate : {criticalQueue_,outgoingQueue_})
    {
        while (candidate != nullptr &&
               xQueuePeek(candidate,&oldestPacket,0) == pdTRUE)
        {
            const bool staleSession =
                oldestPacket.sessionGeneration != generation;
            const bool staleAge =
                oldestPacket.maximumAgeMs != 0 &&
                static_cast<std::uint32_t>(
                    now - oldestPacket.capturedAtMs) >
                    oldestPacket.maximumAgeMs;
            if (!staleSession && !staleAge)break;
            OutgoingPacket discarded = {};
            xQueueReceive(candidate,&discarded,0);
            portENTER_CRITICAL(&statsMux_);
            if (staleSession)++stats_.staleSessionDrops;
            else if (discarded.id == TelemetryIds::RAW_CAN_FRAME)
                ++stats_.staleRaw;
            portEXIT_CRITICAL(&statsMux_);
        }
        if (candidate != nullptr &&
            xQueuePeek(candidate,&oldestPacket,0) == pdTRUE)
        {
            source = candidate;
            critical = candidate == criticalQueue_;
            break;
        }
    }

    if (source == nullptr)
    {
        xSemaphoreGive(outgoingQueueMutex_);
        return false;
    }

    const std::size_t queueDepth = static_cast<std::size_t>(
        uxQueueMessagesWaiting(source));
    if (!critical && !Detail::shouldFlushBatch(
            queueDepth,
            static_cast<std::uint32_t>(now - oldestPacket.capturedAtMs),
            WRITE_BATCH_PACKET_THRESHOLD,
            WRITE_BATCH_MAX_DELAY_MS)) {
        xSemaphoreGive(outgoingQueueMutex_);
        return false;
    }

    pendingWrite_ = PendingWrite();

    for (size_t index = 0; index < WRITE_BATCH_PACKET_LIMIT; ++index) {
        OutgoingPacket packet = {};
        if (xQueueReceive(source,&packet,0) != pdTRUE)break;

        if (packet.sessionGeneration != generation)
        {
            portENTER_CRITICAL(&statsMux_);
            ++stats_.staleSessionDrops;
            portEXIT_CRITICAL(&statsMux_);
            continue;
        }
        if (!appendPendingPacket(packet,now))continue;
    }
    xSemaphoreGive(outgoingQueueMutex_);

    if (pendingWrite_.length == 0)return false;

    pendingWrite_.active = true;
    if (!pendingWrite_.writer.begin(
            pendingWrite_.length,client_.fd(),generation,now))
    {
        pendingWrite_ = PendingWrite();
        return false;
    }
    publishSupervisorState();
    updatePendingWriteStatistics(now);
    return true;
}

bool Network::TcpClient::appendPendingPacket(
    const OutgoingPacket& packet,
    uint32_t now)
{
    if (packet.maximumAgeMs != 0 &&
        static_cast<std::uint32_t>(now - packet.capturedAtMs) >
            packet.maximumAgeMs)
    {
        portENTER_CRITICAL(&statsMux_);
        if (packet.id == TelemetryIds::RAW_CAN_FRAME)++stats_.staleRaw;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }
    if (pendingWrite_.length + packet.length > WRITE_BATCH_CAPACITY)
    {
        portENTER_CRITICAL(&statsMux_);
        ++stats_.encodingErrors;
        portEXIT_CRITICAL(&statsMux_);
        return false;
    }

    const std::size_t index = pendingWrite_.packetCount;
    memcpy(
        pendingWrite_.bytes + pendingWrite_.length,
        packet.bytes,
        packet.length);
    pendingWrite_.packetLengths[index] = packet.length;
    pendingWrite_.packetIds[index] = packet.id;
    pendingWrite_.packetCapturedAtMs[index] = packet.capturedAtMs;
    pendingWrite_.packetMaximumAgeMs[index] = packet.maximumAgeMs;
    pendingWrite_.length += packet.length;
    ++pendingWrite_.packetCount;
    return true;
}

bool Network::TcpClient::discardExpiredPendingPackets(uint32_t now)
{
    while (pendingWrite_.active &&
           pendingWrite_.accountedPackets < pendingWrite_.packetCount)
    {
        std::size_t boundary = 0;
        for (std::size_t index = 0;
             index < pendingWrite_.accountedPackets;
             ++index)
            boundary += pendingWrite_.packetLengths[index];

        // A partially accepted record must be finished to preserve framing.
        if (pendingWrite_.writer.offset() != boundary)return true;

        const std::size_t index = pendingWrite_.accountedPackets;
        const std::uint32_t maximumAge =
            pendingWrite_.packetMaximumAgeMs[index];
        if (maximumAge == 0 ||
            static_cast<std::uint32_t>(
                now - pendingWrite_.packetCapturedAtMs[index]) <= maximumAge)
            return true;

        pendingWrite_.packetDiscarded[index] = true;
        const Detail::WriterDecision discarded =
            pendingWrite_.writer.discardUnwritten(
                pendingWrite_.packetLengths[index]);
        portENTER_CRITICAL(&statsMux_);
        if (pendingWrite_.packetIds[index] == TelemetryIds::RAW_CAN_FRAME)
            ++stats_.staleRaw;
        portEXIT_CRITICAL(&statsMux_);
        accountPendingProgress(boundary);
        publishSupervisorState();
        if (discarded.action == Detail::WriterAction::COMPLETE)
        {
            finishPendingWrite(now);
            return false;
        }
    }
    return pendingWrite_.active;
}

void Network::TcpClient::advancePendingWrite(uint32_t now)
{
    if (!pendingWrite_.active)return;
    if (!discardExpiredPendingPackets(now))return;

    const Detail::WriterDecision preparation =
        pendingWrite_.writer.prepare(
            now,
            client_.fd(),
            connectionGeneration(),
            connected_.load());
    if (preparation.action == Detail::WriterAction::WAIT)
    {
        updatePendingWriteStatistics(now);
        return;
    }
    if (preparation.action == Detail::WriterAction::CLOSE)
    {
        int socketError = 0;
        socklen_t length = sizeof(socketError);
        const int socketFd = pendingWrite_.writer.socketFd();
        if (socketFd >= 0 &&
            ::getsockopt(
                socketFd,SOL_SOCKET,SO_ERROR,
                &socketError,&length) != 0)
            socketError = errno;
        const bool timeout =
            preparation.closeReason ==
                Detail::WriterCloseReason::IDLE_TIMEOUT ||
            preparation.closeReason ==
                Detail::WriterCloseReason::ABSOLUTE_TIMEOUT;
        const char* reason = "TCP socket/session changed";
        if (preparation.closeReason ==
            Detail::WriterCloseReason::IDLE_TIMEOUT)
            reason = "TCP write idle timeout";
        else if (preparation.closeReason ==
                 Detail::WriterCloseReason::ABSOLUTE_TIMEOUT)
            reason = "TCP write absolute timeout";
        failPendingWrite(
            now,timeout ? ETIMEDOUT : ENOTCONN,socketError,reason);
        return;
    }

    const size_t previousOffset = pendingWrite_.writer.offset();
    const size_t remaining = Detail::remainingBatchBytes(
        pendingWrite_.length,previousOffset);
    if (remaining == 0U)
    {
        failPendingWrite(now,EINVAL,0,"invalid TCP batch offset");
        return;
    }
    errno = 0;
    const int sent = ::send(
        pendingWrite_.writer.socketFd(),
        pendingWrite_.bytes + previousOffset,
        remaining,
        MSG_DONTWAIT);
    const int sendErrno = sent < 0 ? errno : 0;
    const Detail::WriterDecision result =
        pendingWrite_.writer.recordSendResult(sent,sendErrno,now);
    publishSupervisorState();

    if (result.action == Detail::WriterAction::PROGRESS ||
        result.action == Detail::WriterAction::COMPLETE) {
        size_t progress = static_cast<size_t>(sent);
        if (progress > remaining)progress = remaining;
        lastHealthyTcpMs_ = now;

        portENTER_CRITICAL(&statsMux_);
        stats_.bytesSent += progress;
        stats_.lastWriteProgressAtMs = now;
        if (progress < remaining)++stats_.partialWriteRetries;
        portEXIT_CRITICAL(&statsMux_);
        accountPendingProgress(previousOffset);

        if (result.action == Detail::WriterAction::COMPLETE)
            finishPendingWrite(now);
        else
            updatePendingWriteStatistics(now);
        return;
    }

    const bool interrupted =
        result.classification ==
            Detail::SendAttemptClassification::INTERRUPTED;
    if (result.action == Detail::WriterAction::RETRY) {
        const bool firstRetry = !pendingWrite_.stalled;
        if (firstRetry) {
            pendingWrite_.stalled = true;
            pendingWrite_.firstStallAtMs = now;
        }
        const bool firstReportedStall =
            !pendingWrite_.stallReported &&
            Detail::elapsedAtLeast(
                now,
                pendingWrite_.firstStallAtMs,
                Detail::TCP_STALL_REPORT_THRESHOLD_MS);
        if (firstReportedStall) {
            pendingWrite_.stallReported = true;
            pendingWrite_.lastStallLogAtMs = now;
        }
        portENTER_CRITICAL(&statsMux_);
        ++stats_.partialWriteRetries;
        if (sent == 0)++stats_.sendZeroProgress;
        else if (interrupted)++stats_.sendInterrupted;
        else ++stats_.sendWouldBlock;
        if (sendErrno != 0)stats_.lastSendErrno = sendErrno;
        if (firstReportedStall) {
            ++stats_.writeStallEpisodes;
            stats_.lastWriteStallAtMs = pendingWrite_.firstStallAtMs;
        }
        portEXIT_CRITICAL(&statsMux_);
        updatePendingWriteStatistics(now);

        if (firstReportedStall) {
            Serial.printf(
                "[TCP STALL] start at_ms=%lu detected_at_ms=%lu "
                "duration_ms=%lu fd=%d length=%u "
                "offset=%u queue=%u rssi=%ld errno=%d heap=%u\n",
                static_cast<unsigned long>(pendingWrite_.firstStallAtMs),
                static_cast<unsigned long>(now),
                static_cast<unsigned long>(
                    static_cast<std::uint32_t>(
                        now - pendingWrite_.firstStallAtMs)),
                pendingWrite_.writer.socketFd(),
                static_cast<unsigned>(pendingWrite_.length),
                static_cast<unsigned>(pendingWrite_.writer.offset()),
                outgoingQueue_ == nullptr ? 0U :
                    static_cast<unsigned>(
                        uxQueueMessagesWaiting(outgoingQueue_)),
                static_cast<long>(
                    WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0),
                sendErrno,
                static_cast<unsigned>(
                    heap_caps_get_free_size(
                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
        }
        else if (pendingWrite_.stallReported &&
                 static_cast<std::uint32_t>(
                     now - pendingWrite_.lastStallLogAtMs) >=
                 TCP_STALL_PROGRESS_LOG_INTERVAL_MS) {
            pendingWrite_.lastStallLogAtMs = now;
            Serial.printf(
                "[TCP STALL] ongoing at_ms=%lu duration_ms=%lu "
                "length=%u offset=%u queue=%u errno=%d heap=%u\n",
                static_cast<unsigned long>(now),
                static_cast<unsigned long>(
                    static_cast<std::uint32_t>(
                        now - pendingWrite_.firstStallAtMs)),
                static_cast<unsigned>(pendingWrite_.length),
                static_cast<unsigned>(pendingWrite_.writer.offset()),
                outgoingQueue_ == nullptr ? 0U :
                    static_cast<unsigned>(
                        uxQueueMessagesWaiting(outgoingQueue_)),
                sendErrno,
                static_cast<unsigned>(
                    heap_caps_get_free_size(
                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
        }
        return;
    }

    int socketError = 0;
    socklen_t socketErrorLength = sizeof(socketError);
    if (::getsockopt(
            pendingWrite_.writer.socketFd(),
            SOL_SOCKET,
            SO_ERROR,
            &socketError,
            &socketErrorLength) != 0)
        socketError = errno;
    portENTER_CRITICAL(&statsMux_);
    ++stats_.sendErrors;
    stats_.lastSendErrno = sendErrno;
    portEXIT_CRITICAL(&statsMux_);
    failPendingWrite(
        now,
        sendErrno,
        socketError,
        "fatal TCP send error");
}

void Network::TcpClient::accountPendingProgress(size_t previousOffset)
{
    (void)previousOffset;
    const size_t currentComplete = Detail::completePacketCount(
        pendingWrite_.packetLengths,
        pendingWrite_.packetCount,
        pendingWrite_.writer.offset());
    if (currentComplete <= pendingWrite_.accountedPackets)return;

    std::size_t delivered = 0;
    while (pendingWrite_.accountedPackets < currentComplete)
    {
        if (!pendingWrite_.packetDiscarded[
                pendingWrite_.accountedPackets])
            ++delivered;
        ++pendingWrite_.accountedPackets;
    }
    portENTER_CRITICAL(&statsMux_);
    stats_.packetsSent += delivered;
    portEXIT_CRITICAL(&statsMux_);
}

void Network::TcpClient::finishPendingWrite(uint32_t now)
{
    const bool stalled = pendingWrite_.stalled;
    const uint32_t stallStartedAt = pendingWrite_.firstStallAtMs;
    const uint32_t stallDuration = stalled
        ? static_cast<std::uint32_t>(now - stallStartedAt)
        : 0U;
    const bool reportableStall =
        pendingWrite_.stallReported ||
        (stalled && Detail::elapsedAtLeast(
            now,
            stallStartedAt,
            Detail::TCP_STALL_REPORT_THRESHOLD_MS));
    const size_t length = pendingWrite_.length;

    if (reportableStall) {
        portENTER_CRITICAL(&statsMux_);
        if (!pendingWrite_.stallReported) {
            ++stats_.writeStallEpisodes;
            stats_.lastWriteStallAtMs = stallStartedAt;
        }
        ++stats_.writeStallRecoveries;
        stats_.lastWriteStallDurationMs = stallDuration;
        if (stallDuration > stats_.maxWriteStallDurationMs)
            stats_.maxWriteStallDurationMs = stallDuration;
        portEXIT_CRITICAL(&statsMux_);
        Serial.printf(
            "[TCP STALL] recovered at_ms=%lu duration_ms=%lu "
            "length=%u queue=%u\n",
            static_cast<unsigned long>(now),
            static_cast<unsigned long>(stallDuration),
            static_cast<unsigned>(length),
            outgoingQueue_ == nullptr ? 0U :
                static_cast<unsigned>(
                    uxQueueMessagesWaiting(outgoingQueue_)));
    }

    pendingWrite_ = PendingWrite();
    publishSupervisorState();
    updatePendingWriteStatistics(now);
}

void Network::TcpClient::failPendingWrite(
    uint32_t now,
    int sendErrno,
    int socketError,
    const char* reason)
{
    if (!pendingWrite_.active)return;

    const size_t droppedPackets =
        pendingWrite_.packetCount - pendingWrite_.accountedPackets;
    uint32_t rawDropped = 0;
    for (size_t index = pendingWrite_.accountedPackets;
         index < pendingWrite_.packetCount;
         ++index)
        if (pendingWrite_.packetIds[index] ==
            TelemetryIds::RAW_CAN_FRAME)
            ++rawDropped;

    const uint32_t stallDuration = pendingWrite_.stalled
        ? static_cast<std::uint32_t>(
            now - pendingWrite_.firstStallAtMs)
        : 0U;
    const bool reportableStall =
        pendingWrite_.stallReported ||
        (pendingWrite_.stalled && Detail::elapsedAtLeast(
            now,
            pendingWrite_.firstStallAtMs,
            Detail::TCP_STALL_REPORT_THRESHOLD_MS));
    const int socketFd = pendingWrite_.writer.socketFd();
    const size_t length = pendingWrite_.length;
    const size_t offset = pendingWrite_.writer.offset();

    portENTER_CRITICAL(&statsMux_);
    ++stats_.writeFailures;
    stats_.lastWriteFailureAtMs = now;
    stats_.lastSendErrno = sendErrno;
    stats_.lastSocketError = socketError;
    stats_.writeFailureDroppedPackets += droppedPackets;
    stats_.rawWriteFailureDroppedPackets += rawDropped;
    if (reportableStall) {
        if (!pendingWrite_.stallReported) {
            ++stats_.writeStallEpisodes;
            stats_.lastWriteStallAtMs = pendingWrite_.firstStallAtMs;
        }
        stats_.lastWriteStallDurationMs = stallDuration;
        if (stallDuration > stats_.maxWriteStallDurationMs)
            stats_.maxWriteStallDurationMs = stallDuration;
    }
    portEXIT_CRITICAL(&statsMux_);

    Serial.printf(
        "[TCP WRITE] failed at_ms=%lu fd=%d reason=%s "
        "length=%u offset=%u dropped=%u raw_dropped=%lu "
        "stall_ms=%lu errno=%d so_error=%d queue=%u "
        "heap=%u min_heap=%u largest=%u\n",
        static_cast<unsigned long>(now),
        socketFd,
        reason == nullptr ? "unknown" : reason,
        static_cast<unsigned>(length),
        static_cast<unsigned>(offset),
        static_cast<unsigned>(droppedPackets),
        static_cast<unsigned long>(rawDropped),
        static_cast<unsigned long>(stallDuration),
        sendErrno,
        socketError,
        outgoingQueue_ == nullptr ? 0U :
            static_cast<unsigned>(
                uxQueueMessagesWaiting(outgoingQueue_)),
        static_cast<unsigned>(
            heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(
            heap_caps_get_minimum_free_size(
                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(
            heap_caps_get_largest_free_block(
                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));

    pendingWrite_ = PendingWrite();
    publishSupervisorState();
    updatePendingWriteStatistics(now);
    closeTcp(reason == nullptr ? "TCP write failed" : reason,true);
}

void Network::TcpClient::discardPendingWrite()
{
    if (!pendingWrite_.active)return;

    const size_t droppedPackets =
        pendingWrite_.packetCount - pendingWrite_.accountedPackets;
    uint32_t rawDropped = 0;
    for (size_t index = pendingWrite_.accountedPackets;
         index < pendingWrite_.packetCount;
         ++index)
        if (pendingWrite_.packetIds[index] ==
            TelemetryIds::RAW_CAN_FRAME)
            ++rawDropped;

    portENTER_CRITICAL(&statsMux_);
    stats_.writeFailureDroppedPackets += droppedPackets;
    stats_.rawWriteFailureDroppedPackets += rawDropped;
    portEXIT_CRITICAL(&statsMux_);
    pendingWrite_ = PendingWrite();
    publishSupervisorState();
    updatePendingWriteStatistics(millis());
}

void Network::TcpClient::updatePendingWriteStatistics(uint32_t now)
{
    portENTER_CRITICAL(&statsMux_);
    stats_.pendingWriteBytes = pendingWrite_.active
        ? static_cast<uint32_t>(pendingWrite_.length)
        : 0U;
    stats_.pendingWriteOffset = pendingWrite_.active
        ? static_cast<uint32_t>(pendingWrite_.writer.offset())
        : 0U;
    stats_.pendingWriteAgeMs = pendingWrite_.active
        ? static_cast<uint32_t>(
            now - pendingWrite_.writer.startedAtMs())
        : 0U;
    portEXIT_CRITICAL(&statsMux_);
}

void Network::TcpClient::disconnect(const char* reason)
{
    closeTcp(reason, true);
}

void Network::TcpClient::closeTcp(const char* reason, bool logReason)
{
    const bool hadConnection = tcpWasConnected_ || connected_.load();
    discardPendingWrite();
    client_.stop();
    streamParser_.reset();
    tcpWasConnected_ = false;
    connected_.store(false);
    connectedServerIp_ = IPAddress();
    clearOutgoingQueues();

    if (hadConnection) {
        portENTER_CRITICAL(&statsMux_);
        ++stats_.disconnects;
        portEXIT_CRITICAL(&statsMux_);
    }
    if (logReason && hadConnection) {
        Serial.printf("[TCP] Отключено: %s\n", reason);
    }
}

bool Network::TcpClient::isConnected()
{
    return connected_.load();
}

void Network::TcpClient::clearOutgoingQueues()
{
    if (outgoingQueueMutex_ == nullptr)return;
    if (xSemaphoreTake(outgoingQueueMutex_,pdMS_TO_TICKS(20)) != pdTRUE)
        return;
    if (outgoingQueue_ != nullptr)xQueueReset(outgoingQueue_);
    if (criticalQueue_ != nullptr)xQueueReset(criticalQueue_);
    xSemaphoreGive(outgoingQueueMutex_);
}

uint32_t Network::TcpClient::droppedOldestCount() const
{
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t value = stats_.droppedOldest;
    portEXIT_CRITICAL(&statsMux_);
    return value;
}

uint32_t Network::TcpClient::staleRawCount() const
{
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t value = stats_.staleRaw;
    portEXIT_CRITICAL(&statsMux_);
    return value;
}

uint32_t Network::TcpClient::queueHighWatermark() const
{
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t value = stats_.queueHighWatermark;
    portEXIT_CRITICAL(&statsMux_);
    return value;
}

Network::TcpStatistics Network::TcpClient::statistics() const
{
    portENTER_CRITICAL(&statsMux_);
    const TcpStatistics copy = stats_;
    portEXIT_CRITICAL(&statsMux_);
    return copy;
}

void Network::TcpClient::taskEntry(void* parameter)
{
    static_cast<TcpClient*>(parameter)->run();
}

void Network::TcpClient::supervisorTaskEntry(void* parameter)
{
    static_cast<TcpClient*>(parameter)->supervisorLoop();
}

void Network::TcpClient::publishSupervisorState()
{
    const bool active =
        pendingWrite_.active && pendingWrite_.writer.active();
    if (!active)
    {
        supervisorPendingActive_.store(false);
        supervisorSocketFd_.store(-1);
        supervisorGeneration_.store(0);
        supervisorStartedAtMs_.store(0);
        supervisorLastProgressAtMs_.store(0);
        supervisorShutdownIssued_.store(false);
        return;
    }

    const int socketFd = pendingWrite_.writer.socketFd();
    const std::uint32_t generation =
        pendingWrite_.writer.generation();
    const std::uint32_t started =
        pendingWrite_.writer.startedAtMs();
    if (!supervisorPendingActive_.load() ||
        supervisorSocketFd_.load() != socketFd ||
        supervisorGeneration_.load() != generation ||
        supervisorStartedAtMs_.load() != started)
        supervisorShutdownIssued_.store(false);
    supervisorSocketFd_.store(socketFd);
    supervisorGeneration_.store(generation);
    supervisorStartedAtMs_.store(started);
    supervisorLastProgressAtMs_.store(
        pendingWrite_.writer.lastProgressAtMs());
    supervisorPendingActive_.store(true);
}

void Network::TcpClient::supervisorLoop()
{
    for (;;)
    {
        const std::uint32_t now = millis();
        const std::uint32_t stackHwm = static_cast<std::uint32_t>(
            uxTaskGetStackHighWaterMark(nullptr));
        portENTER_CRITICAL(&statsMux_);
        stats_.supervisorTaskStackHighWaterBytes = stackHwm;
        portEXIT_CRITICAL(&statsMux_);

        if (supervisorPendingActive_.load())
        {
            const int socketFd = supervisorSocketFd_.load();
            const std::uint32_t generation =
                supervisorGeneration_.load();
            const std::uint32_t started =
                supervisorStartedAtMs_.load();
            const std::uint32_t lastProgress =
                supervisorLastProgressAtMs_.load();
            const std::uint32_t heartbeat =
                networkTaskHeartbeatMs_.load();
            const Detail::PendingWriteExpiry expiry =
                Detail::pendingWriteExpiry(
                    now,started,lastProgress,
                    Detail::PENDING_WRITE_IDLE_TIMEOUT_MS,
                    Detail::PENDING_WRITE_ABSOLUTE_TIMEOUT_MS);
            const bool taskStalled =
                Detail::supervisorTaskStalled(now,heartbeat);
            const Detail::SupervisorSnapshot observed{
                true,
                socketFd,
                generation,
                started,
                lastProgress,
                heartbeat
            };
            const auto snapshotStillCurrent = [this,&observed]()
            {
                const Detail::SupervisorSnapshot current{
                    supervisorPendingActive_.load(),
                    supervisorSocketFd_.load(),
                    supervisorGeneration_.load(),
                    supervisorStartedAtMs_.load(),
                    supervisorLastProgressAtMs_.load(),
                    networkTaskHeartbeatMs_.load()
                };
                return Detail::sameSupervisorSnapshot(observed,current);
            };
            if ((expiry != Detail::PendingWriteExpiry::NONE ||
                 taskStalled) &&
                socketFd >= 0 &&
                snapshotStillCurrent() &&
                !supervisorShutdownIssued_.exchange(true))
            {
                // Revalidate after claiming the shutdown. The writer may have
                // completed this batch, started another one on the same fd, or
                // made progress between the expiry calculation and the claim.
                if (!snapshotStillCurrent())
                {
                    supervisorShutdownIssued_.store(false);
                }
                else
                {
                    ::shutdown(socketFd,SHUT_RDWR);
                    portENTER_CRITICAL(&statsMux_);
                    ++stats_.supervisorSocketShutdowns;
                    if (taskStalled)++stats_.supervisorTaskStalls;
                    portEXIT_CRITICAL(&statsMux_);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TCP_SUPERVISOR_INTERVAL_MS));
    }
}

void Network::TcpClient::run()
{
    std::uint32_t lastSummaryMs = 0;
    for (;;) {
        const uint32_t now = millis();
        networkTaskHeartbeatMs_.store(now);
        updateWifi(now);
        if (!updateNetworkWatchdog(now))updateTcp(now);
        if (static_cast<std::uint32_t>(now - lastSummaryMs) >= 10000U) {
            lastSummaryMs = now;
            updatePendingWriteStatistics(now);
            const std::uint32_t freeHeap = static_cast<std::uint32_t>(
                heap_caps_get_free_size(
                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
            const std::uint32_t minimumHeap = static_cast<std::uint32_t>(
                heap_caps_get_minimum_free_size(
                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
            const std::uint32_t largestHeap = static_cast<std::uint32_t>(
                heap_caps_get_largest_free_block(
                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
            const std::uint32_t stackHwm = static_cast<std::uint32_t>(
                uxTaskGetStackHighWaterMark(nullptr));
            portENTER_CRITICAL(&statsMux_);
            stats_.freeInternalHeapBytes = freeHeap;
            stats_.minimumInternalHeapBytes = minimumHeap;
            stats_.largestInternalHeapBlockBytes = largestHeap;
            stats_.tcpTaskStackHighWaterBytes = stackHwm;
            portEXIT_CRITICAL(&statsMux_);
            const TcpStatistics snapshot = statistics();
            const unsigned depth =
                outgoingQueue_ == nullptr || criticalQueue_ == nullptr ? 0U :
                static_cast<unsigned>(
                    uxQueueMessagesWaiting(outgoingQueue_) +
                    uxQueueMessagesWaiting(criticalQueue_));
            Serial.printf(
                "[TCP] connected=%u generation=%lu queue=%u/%lu "
                "sent=%llu/%lluB drop=%lu stale=%lu session_drop=%lu "
                "enqueue_err=%lu critical_err=%lu "
                "write_err=%lu write_drop=%lu retries=%lu "
                "connect=%lu/%lu fail=%lu consecutive=%lu "
                "c_ms=%lu c_errno=%ld "
                "wait=%lu send_err=%lu errno=%ld so_error=%ld "
                "sndbuf=%lu stall=%lu/%lu last=%lu max=%lu at=%lu "
                "fail_at=%lu progress_at=%lu pending=%lu/%lu age=%lu "
                "wifi_evt=%lu/%lu/%lu reason=%u evt_at=%lu "
                "gw_ping=%lu/%lu/%lu gw_last=%lu/%lu "
                "driver_restart=%lu esp_restart=%lu supervisor=%lu/%lu "
                "wifi=%d rssi=%ld heap=%lu min_heap=%lu largest=%lu "
                "stack_hwm_bytes=%lu/%lu\n",
                isConnected() ? 1U : 0U,
                static_cast<unsigned long>(connectionGeneration()),
                depth,
                static_cast<unsigned long>(snapshot.queueHighWatermark),
                static_cast<unsigned long long>(snapshot.packetsSent),
                static_cast<unsigned long long>(snapshot.bytesSent),
                static_cast<unsigned long>(snapshot.droppedOldest),
                static_cast<unsigned long>(snapshot.staleRaw),
                static_cast<unsigned long>(snapshot.staleSessionDrops),
                static_cast<unsigned long>(snapshot.enqueueFailures),
                static_cast<unsigned long>(snapshot.criticalQueueFailures),
                static_cast<unsigned long>(snapshot.writeFailures),
                static_cast<unsigned long>(
                    snapshot.writeFailureDroppedPackets),
                static_cast<unsigned long>(snapshot.partialWriteRetries),
                static_cast<unsigned long>(snapshot.successfulConnections),
                static_cast<unsigned long>(snapshot.connectAttempts),
                static_cast<unsigned long>(snapshot.connectFailures),
                static_cast<unsigned long>(
                    snapshot.consecutiveConnectFailures),
                static_cast<unsigned long>(snapshot.lastConnectDurationMs),
                static_cast<long>(snapshot.lastConnectErrno),
                static_cast<unsigned long>(snapshot.sendWouldBlock),
                static_cast<unsigned long>(snapshot.sendErrors),
                static_cast<long>(snapshot.lastSendErrno),
                static_cast<long>(snapshot.lastSocketError),
                static_cast<unsigned long>(
                    snapshot.socketSendBufferBytes),
                static_cast<unsigned long>(snapshot.writeStallEpisodes),
                static_cast<unsigned long>(snapshot.writeStallRecoveries),
                static_cast<unsigned long>(
                    snapshot.lastWriteStallDurationMs),
                static_cast<unsigned long>(
                    snapshot.maxWriteStallDurationMs),
                static_cast<unsigned long>(snapshot.lastWriteStallAtMs),
                static_cast<unsigned long>(snapshot.lastWriteFailureAtMs),
                static_cast<unsigned long>(
                    snapshot.lastWriteProgressAtMs),
                static_cast<unsigned long>(
                    snapshot.pendingWriteOffset),
                static_cast<unsigned long>(
                    snapshot.pendingWriteBytes),
                static_cast<unsigned long>(
                    snapshot.pendingWriteAgeMs),
                static_cast<unsigned long>(
                    snapshot.wifiStaConnectedEvents),
                static_cast<unsigned long>(
                    snapshot.wifiStaDisconnectedEvents),
                static_cast<unsigned long>(
                    snapshot.wifiStaGotIpEvents),
                static_cast<unsigned>(
                    snapshot.lastWifiDisconnectReason),
                static_cast<unsigned long>(snapshot.lastWifiEventMs),
                static_cast<unsigned long>(
                    snapshot.gatewayPingSuccesses),
                static_cast<unsigned long>(
                    snapshot.gatewayPingFailures),
                static_cast<unsigned long>(
                    snapshot.consecutiveGatewayPingFailures),
                static_cast<unsigned long>(
                    snapshot.lastGatewayPingResultMs),
                static_cast<unsigned long>(
                    snapshot.lastGatewayPingSuccessMs),
                static_cast<unsigned long>(
                    snapshot.wifiDriverRestarts),
                static_cast<unsigned long>(
                    snapshot.espRestartRequests),
                static_cast<unsigned long>(
                    snapshot.supervisorSocketShutdowns),
                static_cast<unsigned long>(
                    snapshot.supervisorTaskStalls),
                static_cast<int>(WiFi.status()),
                static_cast<long>(
                    WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0),
                static_cast<unsigned long>(
                    snapshot.freeInternalHeapBytes),
                static_cast<unsigned long>(
                    snapshot.minimumInternalHeapBytes),
                static_cast<unsigned long>(
                    snapshot.largestInternalHeapBlockBytes),
                static_cast<unsigned long>(
                    snapshot.tcpTaskStackHighWaterBytes),
                static_cast<unsigned long>(
                    snapshot.supervisorTaskStackHighWaterBytes));
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

uint32_t Network::TcpClient::connectionGeneration() const
{
    portENTER_CRITICAL(&statsMux_);
    const std::uint32_t value = connectionGeneration_;
    portEXIT_CRITICAL(&statsMux_);
    return value;
}
