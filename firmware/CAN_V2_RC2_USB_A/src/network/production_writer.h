#pragma once

#include "pending_write_policy.h"

#include <cstddef>
#include <cstdint>

namespace Network
{
namespace Detail
{
    enum class WriterAction : std::uint8_t
    {
        WAIT,
        ATTEMPT,
        PROGRESS,
        RETRY,
        COMPLETE,
        CLOSE
    };

    enum class WriterCloseReason : std::uint8_t
    {
        NONE,
        SOCKET_CHANGED,
        SESSION_CHANGED,
        IDLE_TIMEOUT,
        ABSOLUTE_TIMEOUT,
        FATAL_SEND_ERROR
    };

    struct WriterDecision
    {
        WriterAction action = WriterAction::WAIT;
        WriterCloseReason closeReason = WriterCloseReason::NONE;
        SendAttemptClassification classification =
            SendAttemptClassification::PROGRESS;
        std::size_t offset = 0;
        std::size_t remaining = 0;
    };

    struct SupervisorSnapshot
    {
        bool active = false;
        int socketFd = -1;
        std::uint32_t generation = 0;
        std::uint32_t startedAtMs = 0;
        std::uint32_t lastProgressAtMs = 0;
        std::uint32_t taskHeartbeatMs = 0;
    };

    inline bool sameSupervisorSnapshot(
        const SupervisorSnapshot& left,
        const SupervisorSnapshot& right)
    {
        return left.active == right.active &&
            left.socketFd == right.socketFd &&
            left.generation == right.generation &&
            left.startedAtMs == right.startedAtMs &&
            left.lastProgressAtMs == right.lastProgressAtMs &&
            left.taskHeartbeatMs == right.taskHeartbeatMs;
    }

    // The independent supervisor exists to enforce the same hard write
    // boundary as ProductionWriter when the network task is genuinely stuck.
    // A shorter watchdog would violate the 10 s same-socket backpressure
    // contract even though the writer's idle deadline is 20 s.
    constexpr std::uint32_t SUPERVISOR_TASK_STALL_LIMIT_MS =
        PENDING_WRITE_IDLE_TIMEOUT_MS;

    inline bool supervisorTaskStalled(
        std::uint32_t nowMs,
        std::uint32_t taskHeartbeatMs)
    {
        return elapsedAtLeast(
            nowMs,
            taskHeartbeatMs,
            SUPERVISOR_TASK_STALL_LIMIT_MS);
    }

    // This state machine is compiled into both firmware and the native
    // fault-injection harness. Socket I/O and the clock stay behind the caller
    // interface, while byte offsets, retry classification, generation and
    // deadlines have one production implementation.
    class ProductionWriter
    {
    public:
        explicit ProductionWriter(
            std::uint32_t retryIntervalMs = 20,
            std::uint32_t idleTimeoutMs =
                PENDING_WRITE_IDLE_TIMEOUT_MS,
            std::uint32_t absoluteTimeoutMs =
                PENDING_WRITE_ABSOLUTE_TIMEOUT_MS);

        bool begin(
            std::size_t length,
            int socketFd,
            std::uint32_t generation,
            std::uint32_t nowMs);
        WriterDecision prepare(
            std::uint32_t nowMs,
            int socketFd,
            std::uint32_t generation,
            bool connected) const;
        WriterDecision recordSendResult(
            int sentBytes,
            int sendErrno,
            std::uint32_t nowMs);
        WriterDecision discardUnwritten(std::size_t bytes);
        void reset();

        bool active() const;
        std::size_t length() const;
        std::size_t offset() const;
        std::uint32_t startedAtMs() const;
        std::uint32_t lastProgressAtMs() const;
        std::uint32_t nextAttemptAtMs() const;
        int socketFd() const;
        std::uint32_t generation() const;

    private:
        WriterDecision decision(
            WriterAction action,
            WriterCloseReason closeReason =
                WriterCloseReason::NONE) const;

        bool active_ = false;
        std::size_t length_ = 0;
        std::size_t offset_ = 0;
        int socketFd_ = -1;
        std::uint32_t generation_ = 0;
        std::uint32_t startedAtMs_ = 0;
        std::uint32_t lastProgressAtMs_ = 0;
        std::uint32_t nextAttemptAtMs_ = 0;
        std::uint32_t retryIntervalMs_ = 0;
        std::uint32_t idleTimeoutMs_ = 0;
        std::uint32_t absoluteTimeoutMs_ = 0;
    };
}
}
