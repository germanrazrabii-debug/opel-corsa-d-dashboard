#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Can
{
namespace Detail
{
    template<typename Value,std::size_t Capacity>
    class SpscRing
    {
    public:
        static_assert(
            Capacity >= 2U && (Capacity & (Capacity - 1U)) == 0U,
            "SPSC ring capacity must be a power of two");

        bool tryPush(const Value& value)
        {
            const std::uint32_t write = write_.load(
                std::memory_order_relaxed);
            const std::uint32_t next =
                (write + 1U) & static_cast<std::uint32_t>(Capacity - 1U);
            if (next == read_.load(std::memory_order_acquire))return false;
            values_[write] = value;
            write_.store(next,std::memory_order_release);
            return true;
        }

        bool tryPop(Value& value)
        {
            const std::uint32_t read = read_.load(
                std::memory_order_relaxed);
            if (read == write_.load(std::memory_order_acquire))return false;
            value = values_[read];
            read_.store(
                (read + 1U) &
                    static_cast<std::uint32_t>(Capacity - 1U),
                std::memory_order_release);
            return true;
        }

        std::uint32_t size() const
        {
            const std::uint32_t write = write_.load(
                std::memory_order_acquire);
            const std::uint32_t read = read_.load(
                std::memory_order_acquire);
            return (write - read) &
                static_cast<std::uint32_t>(Capacity - 1U);
        }

        static constexpr std::uint32_t usableCapacity()
        {
            return static_cast<std::uint32_t>(Capacity - 1U);
        }

    private:
        std::array<Value,Capacity> values_{};
        std::atomic<std::uint32_t> write_{0};
        std::atomic<std::uint32_t> read_{0};
    };

    enum class RawQueueEnqueueResult : std::uint8_t
    {
        QUEUED_AFTER_RETRY,
        DROPPED_OLDEST_AND_QUEUED,
        FAILED_WITHOUT_DROP,
        DROPPED_OLDEST_AND_FAILED
    };

    // Called only after the lock-free production enqueue reported a full
    // queue and the producer acquired the rare slow-path lock. Queue send and
    // receive operations themselves remain the thread-safe FreeRTOS APIs.
    template<typename TrySend,typename TryDropOldest>
    RawQueueEnqueueResult enqueueRawWithDropOldest(
        TrySend trySend,
        TryDropOldest tryDropOldest)
    {
        // The consumer may have freed space while the lock was acquired.
        if (trySend())return RawQueueEnqueueResult::QUEUED_AFTER_RETRY;
        if (!tryDropOldest())
        {
            // The consumer may have drained the queue between the failed send
            // and this receive. Give the current frame one final non-blocking
            // opportunity instead of reporting a false enqueue loss.
            return trySend()
                ? RawQueueEnqueueResult::QUEUED_AFTER_RETRY
                : RawQueueEnqueueResult::FAILED_WITHOUT_DROP;
        }
        return trySend()
            ? RawQueueEnqueueResult::DROPPED_OLDEST_AND_QUEUED
            : RawQueueEnqueueResult::DROPPED_OLDEST_AND_FAILED;
    }
}
}
