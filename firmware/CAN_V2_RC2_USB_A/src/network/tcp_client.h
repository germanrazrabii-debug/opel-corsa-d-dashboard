#pragma once

#include "protocol/packet.h"
#include "protocol/stream_parser.h"
#include "production_writer.h"

#include <Arduino.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Network
{
    struct TcpStatistics
    {
        std::uint64_t packetsQueued = 0;
        std::uint64_t packetsSent = 0;
        std::uint64_t bytesSent = 0;
        std::uint64_t packetsReceived = 0;
        std::uint32_t droppedOldest = 0;
        std::uint32_t rawDroppedOldest = 0;
        std::uint32_t staleRaw = 0;
        std::uint32_t queueHighWatermark = 0;
        std::uint32_t encodingErrors = 0;
        std::uint32_t enqueueFailures = 0;
        std::uint32_t staleSessionDrops = 0;
        std::uint32_t criticalQueueFailures = 0;
        std::uint32_t connectAttempts = 0;
        std::uint32_t successfulConnections = 0;
        std::uint32_t connectFailures = 0;
        std::uint32_t consecutiveConnectFailures = 0;
        std::uint32_t lastConnectDurationMs = 0;
        std::int32_t lastConnectErrno = 0;
        std::uint32_t forcedWifiRecoveries = 0;
        std::uint32_t lastForcedWifiRecoveryMs = 0;
        std::uint32_t disconnects = 0;
        std::uint32_t parserErrors = 0;
        std::uint32_t writeFailures = 0;
        std::uint32_t partialWriteRetries = 0;
        std::uint32_t sendWouldBlock = 0;
        std::uint32_t sendInterrupted = 0;
        std::uint32_t sendZeroProgress = 0;
        std::uint32_t sendErrors = 0;
        std::int32_t lastSendErrno = 0;
        std::int32_t lastSocketError = 0;
        std::uint32_t socketSendBufferBytes = 0;
        std::uint32_t writeFailureDroppedPackets = 0;
        std::uint32_t rawWriteFailureDroppedPackets = 0;
        std::uint32_t writeStallEpisodes = 0;
        std::uint32_t writeStallRecoveries = 0;
        std::uint32_t lastWriteStallDurationMs = 0;
        std::uint32_t maxWriteStallDurationMs = 0;
        std::uint32_t lastWriteStallAtMs = 0;
        std::uint32_t lastWriteFailureAtMs = 0;
        std::uint32_t lastWriteProgressAtMs = 0;
        std::uint32_t pendingWriteBytes = 0;
        std::uint32_t pendingWriteOffset = 0;
        std::uint32_t pendingWriteAgeMs = 0;
        std::uint32_t wifiStaConnectedEvents = 0;
        std::uint32_t wifiStaDisconnectedEvents = 0;
        std::uint32_t wifiStaGotIpEvents = 0;
        std::uint32_t lastWifiEventMs = 0;
        std::uint16_t lastWifiDisconnectReason = 0;
        std::uint32_t gatewayPingSuccesses = 0;
        std::uint32_t gatewayPingFailures = 0;
        std::uint32_t consecutiveGatewayPingFailures = 0;
        std::uint32_t lastGatewayPingResultMs = 0;
        std::uint32_t lastGatewayPingSuccessMs = 0;
        std::uint32_t wifiDriverRestarts = 0;
        std::uint32_t espRestartRequests = 0;
        std::uint32_t supervisorSocketShutdowns = 0;
        std::uint32_t supervisorTaskStalls = 0;
        std::uint32_t socketProbePeerClosures = 0;
        std::uint32_t socketProbeErrors = 0;
        std::int32_t lastSocketProbeErrno = 0;
        std::uint32_t freeInternalHeapBytes = 0;
        std::uint32_t minimumInternalHeapBytes = 0;
        std::uint32_t largestInternalHeapBlockBytes = 0;
        std::uint32_t tcpTaskStackHighWaterBytes = 0;
        std::uint32_t supervisorTaskStackHighWaterBytes = 0;
    };

    struct TcpClientConfig
    {
        const char* ssid;
        const char* password;
        IPAddress localIp;
        IPAddress gateway;
        IPAddress subnet;
        IPAddress dns;
        IPAddress primaryServerIp;
        IPAddress secondaryServerIp;
        uint16_t serverPort;
    };

    typedef bool (*PacketHandler)(const Protocol::Packet& packet);

    class TcpClient
    {
    public:
        explicit TcpClient(const TcpClientConfig& config);

        bool begin(PacketHandler packetHandler);
        void update();
        bool sendPacket(const Protocol::Packet& packet);
        bool sendValue(
            uint16_t id,const uint8_t* value,size_t valueLength);
        bool sendValueAt(
            uint16_t id,
            const uint8_t* value,
            size_t valueLength,
            uint32_t capturedAtMs,
            uint32_t maximumAgeMs);
        bool sendCriticalValue(
            uint16_t id,
            const uint8_t* value,
            size_t valueLength,
            uint32_t sessionGeneration,
            // TX results and lifecycle events are semantic records, not
            // replaceable samples. Keep them until delivery or session loss.
            uint32_t maximumAgeMs = 0);
        void disconnect(const char* reason);
        void reportGatewayPing(int32_t milliseconds);

        bool isConnected();
        uint32_t connectionGeneration() const;
        uint32_t droppedOldestCount() const;
        uint32_t staleRawCount() const;
        uint32_t queueHighWatermark() const;
        TcpStatistics statistics() const;

    private:
        struct OutgoingPacket;

        void updateWifi(uint32_t now);
        void updateTcp(uint32_t now);
        bool tcpSocketAlive();
        bool updateNetworkWatchdog(uint32_t now);
        void resetConsecutiveConnectFailures();
        void handleWifiEvent(
            arduino_event_id_t event,
            arduino_event_info_t info);
        bool readIncomingData();
        bool enqueueValue(
            uint16_t id,
            const uint8_t* value,
            size_t valueLength,
            uint32_t capturedAtMs,
            uint32_t maximumAgeMs,
            uint32_t sessionGeneration,
            bool critical);
        void flushOutgoing(uint32_t now);
        bool buildPendingWrite(uint32_t now);
        bool appendPendingPacket(
            const OutgoingPacket& packet,
            uint32_t now);
        bool discardExpiredPendingPackets(uint32_t now);
        void advancePendingWrite(uint32_t now);
        void finishPendingWrite(uint32_t now);
        void failPendingWrite(
            uint32_t now,
            int sendErrno,
            int socketError,
            const char* reason);
        void discardPendingWrite();
        void updatePendingWriteStatistics(uint32_t now);
        void accountPendingProgress(size_t previousOffset);
        void closeTcp(const char* reason, bool logReason);
        void clearOutgoingQueues();
        void publishSupervisorState();
        void supervisorLoop();
        void run();
        static void taskEntry(void* parameter);
        static void supervisorTaskEntry(void* parameter);

        static constexpr size_t MAX_ENCODED_PACKET_SIZE = 64;
        static constexpr size_t WRITE_BATCH_PACKET_LIMIT = 44;
        static constexpr size_t WRITE_BATCH_CAPACITY =
            WRITE_BATCH_PACKET_LIMIT * MAX_ENCODED_PACKET_SIZE;
        struct OutgoingPacket
        {
            uint32_t capturedAtMs;
            uint32_t maximumAgeMs;
            uint32_t sessionGeneration;
            uint16_t id;
            uint16_t length;
            uint8_t bytes[MAX_ENCODED_PACKET_SIZE];
        };

        struct PendingWrite
        {
            bool active = false;
            bool stalled = false;
            bool stallReported = false;
            size_t length = 0;
            size_t packetCount = 0;
            size_t accountedPackets = 0;
            uint32_t firstStallAtMs = 0;
            uint32_t lastStallLogAtMs = 0;
            uint8_t bytes[WRITE_BATCH_CAPACITY] = {};
            uint16_t packetLengths[WRITE_BATCH_PACKET_LIMIT] = {};
            uint16_t packetIds[WRITE_BATCH_PACKET_LIMIT] = {};
            uint32_t packetCapturedAtMs[WRITE_BATCH_PACKET_LIMIT] = {};
            uint32_t packetMaximumAgeMs[WRITE_BATCH_PACKET_LIMIT] = {};
            bool packetDiscarded[WRITE_BATCH_PACKET_LIMIT] = {};
            Detail::ProductionWriter writer;
        };

        TcpClientConfig config_;
        WiFiClient client_;
        PacketHandler packetHandler_;

        Protocol::StreamParser streamParser_;

        wl_status_t previousWifiStatus_;
        uint32_t lastWifiAttemptMs_;
        uint32_t lastTcpAttemptMs_;
        uint32_t lastTcpFailureLogMs_;
        uint32_t consecutiveTcpConnectFailures_;
        uint32_t lastHealthyTcpMs_;
        uint32_t connectionGeneration_;
        bool tcpWasConnected_;
        bool hadSuccessfulTcpConnection_;
        bool gatewayPingObserved_;
        uint32_t consecutiveGatewayPingFailures_;
        bool trySecondaryNext_;
        IPAddress connectedServerIp_;
        QueueHandle_t outgoingQueue_;
        QueueHandle_t criticalQueue_;
        SemaphoreHandle_t outgoingQueueMutex_;
        TaskHandle_t taskHandle_;
        TaskHandle_t supervisorTaskHandle_;
        PendingWrite pendingWrite_;
        wifi_event_id_t wifiEventHandlerId_ = 0;
        std::atomic<bool> connected_;
        std::atomic<std::uint32_t> networkTaskHeartbeatMs_{0};
        std::atomic<bool> supervisorPendingActive_{false};
        std::atomic<bool> supervisorShutdownIssued_{false};
        std::atomic<int> supervisorSocketFd_{-1};
        std::atomic<std::uint32_t> supervisorGeneration_{0};
        std::atomic<std::uint32_t> supervisorStartedAtMs_{0};
        std::atomic<std::uint32_t> supervisorLastProgressAtMs_{0};
        std::atomic<std::uint32_t> deferredWifiEventMask_{0};
        std::atomic<std::uint16_t> deferredWifiDisconnectReason_{0};
        mutable portMUX_TYPE statsMux_ = portMUX_INITIALIZER_UNLOCKED;
        TcpStatistics stats_;
    };
}
