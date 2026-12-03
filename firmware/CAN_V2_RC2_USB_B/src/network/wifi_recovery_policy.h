#pragma once

#include <cstdint>

namespace Network
{
namespace Detail
{
    constexpr std::uint32_t NETWORK_RESTART_GATEWAY_FAILURE_THRESHOLD = 30;
    constexpr std::uint32_t NETWORK_RESTART_MIN_OUTAGE_MS = 30000;

    // TCP сам по себе не отличает остановленный Core от зависшего IP-стека.
    // Перезапуск ESP разрешён только когда ранее рабочий TCP перестал делать
    // прогресс одновременно с длительной серией неудачных ICMP-запросов к
    // локальному роутеру. WL_CONNECTED без этого недостаточно.
    inline bool shouldRestartEspAfterNetworkFailure(
        bool independentDriverFault,
        bool wifiConnected,
        bool hadSuccessfulTcpConnection,
        bool gatewayPingObserved,
        std::uint32_t consecutiveGatewayPingFailures,
        std::uint32_t nowMs,
        std::uint32_t lastTcpProgressMs)
    {
        // TCP outage plus ICMP loss is only network evidence: Core may be
        // stopped and a healthy router may reject ping.  A whole ESP restart
        // additionally requires an independently confirmed local driver fault.
        if (!independentDriverFault ||
            !wifiConnected || !hadSuccessfulTcpConnection)return false;
        if (!gatewayPingObserved ||
            consecutiveGatewayPingFailures <
                NETWORK_RESTART_GATEWAY_FAILURE_THRESHOLD)return false;
        return static_cast<std::uint32_t>(nowMs - lastTcpProgressMs) >=
            NETWORK_RESTART_MIN_OUTAGE_MS;
    }
}
}
