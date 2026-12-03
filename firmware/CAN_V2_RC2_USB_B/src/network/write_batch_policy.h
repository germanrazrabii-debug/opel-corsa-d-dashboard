#pragma once

#include <cstddef>
#include <cstdint>

namespace Network
{
namespace Detail
{
    inline std::size_t remainingBatchBytes(
        std::size_t totalLength,
        std::size_t offset)
    {
        return offset < totalLength ? totalLength - offset : 0U;
    }

    inline bool shouldFlushBatch(
        std::size_t queueDepth,
        std::uint32_t oldestPacketAgeMs,
        std::size_t packetThreshold,
        std::uint32_t maximumDelayMs)
    {
        if (queueDepth == 0)return false;
        return queueDepth >= packetThreshold ||
               oldestPacketAgeMs >= maximumDelayMs;
    }
}
}
