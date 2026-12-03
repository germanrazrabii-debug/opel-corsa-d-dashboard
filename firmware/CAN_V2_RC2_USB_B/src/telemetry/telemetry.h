#pragma once

#include "network/ping_service.h"
#include "network/tcp_client.h"
#include <cstdint>

namespace Can { class Service; }
namespace Diagnostics { class Service; }

namespace Telemetry
{
    class Service
    {
    public:
        Service(
            Network::TcpClient& tcpClient,
            Network::PingService& pingService,
            Can::Service& canService,
            Diagnostics::Service& diagnosticsService
        );

        void begin();
        void update();

    private:
        void updateUptime(uint32_t now);
        void sendRssi(uint32_t now, bool force);
        void sendUptimeSeconds(uint32_t now, bool force);
        void sendUptimeMilliseconds(uint32_t now, bool force);
        void sendPing();
        void sendResetReason();
        void sendCanState(uint32_t now,bool force);
        void sendRuntimeHealth(uint32_t now);
        bool sendUint8(uint16_t id,uint8_t value);
        bool sendUint32(uint16_t id,uint32_t value);
        bool sendUint64(uint16_t id,uint64_t value);
        bool sendInt32(uint16_t id, int32_t value);
        bool sendDouble(uint16_t id, double value);
        bool sendString(uint16_t id, const String& value);

        Network::TcpClient& tcpClient_;
        Network::PingService& pingService_;
        Can::Service& canService_;
        Diagnostics::Service& diagnosticsService_;

        uint32_t observedConnectionGeneration_;
        uint32_t lastRssiSentMs_;
        uint32_t lastUptimeSecondsSentMs_;
        uint32_t lastUptimeMillisecondsSentMs_;
        uint32_t lastCanStateSentMs_;
        uint32_t lastRuntimeHealthSentMs_;
        bool runtimeHealthSent_;
        uint32_t previousMillis_;
        uint64_t uptimeMilliseconds_;
    };
}
