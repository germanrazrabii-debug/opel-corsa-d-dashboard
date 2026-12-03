#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace Can
{
namespace Detail
{
    // Once a frame has been removed, the active-low MCP2515 INT pin is the
    // cheapest exact indication that another enabled RX buffer remains full.
    // Avoiding a speculative RX_STATUS command when INT is already high cuts
    // a complete SPI transaction from the common one-frame receive path.
    inline bool readerShouldContinueDrain(
        bool interruptStillAsserted,
        std::size_t framesRead,
        std::size_t maximumFramesPerPass)
    {
        return interruptStillAsserted &&
               framesRead < maximumFramesPerPass;
    }

    inline constexpr bool readerNeedsIdleDiagnostics(
        std::size_t framesRead)
    {
        return framesRead == 0U;
    }

    // Readers outrank TCP and the bounded RAW consumer. Yield after ordinary
    // progress so the other reader at the same priority can run without
    // inserting a full 1 ms receive gap into an MCP2515 that only has two RX
    // buffers. Block after the bounded maximum burst, or when INT stays
    // asserted but no frame could be drained (stuck-low/error path).
    inline bool readerPassMustBlock(
        bool interruptStillAsserted,
        std::size_t framesRead,
        std::size_t maximumFramesPerPass)
    {
        return framesRead >= maximumFramesPerPass ||
               (interruptStillAsserted && framesRead == 0U);
    }

    // A full register health snapshot uses several separate SPI transactions.
    // On an ordinary idle pin, start a slice only after a complete reader pass
    // without a frame and a real inter-frame quiet period. This keeps the two
    // MCP2515 hardware RX buffers free for a burst that arrives during the
    // diagnostic transaction. An asserted INT with no frame is still passed
    // to the caller, which rechecks the pin under the SPI mutex and only
    // permits a slice after the stuck-low diagnostic threshold has elapsed.
    inline bool readerMaySampleHealth(
        bool interruptStillAsserted,
        std::size_t framesRead,
        std::uint64_t frameIdleMicroseconds,
        std::uint64_t minimumIdleMicroseconds)
    {
        if (framesRead != 0U)return false;
        return interruptStillAsserted ||
               frameIdleMicroseconds >= minimumIdleMicroseconds;
    }

    // Count a scheduled health service only when it actually starts after
    // its deadline. Saturation keeps the exported counter bounded forever.
    inline constexpr std::uint32_t accountHealthDeadlineMiss(
        std::uint32_t current,
        std::uint64_t deadlineUs,
        std::uint64_t servicedUs)
    {
        if (servicedUs <= deadlineUs ||
            current == std::numeric_limits<std::uint32_t>::max())
            return current;
        return current + 1U;
    }

    inline constexpr std::uint32_t addHealthDeadlineMisses(
        std::uint32_t current,std::uint32_t additional)
    {
        const std::uint32_t maximum =
            std::numeric_limits<std::uint32_t>::max();
        return additional > maximum - current
            ? maximum
            : current + additional;
    }

    // A one millisecond wait lets TCP/RAW drain while keeping the fallback
    // poll inside the MCP2515 buffer margin if an IRQ edge is ever coalesced.
    inline constexpr std::uint32_t readerNotificationWaitMilliseconds(
        bool healthSnapshotActive)
    {
        (void)healthSnapshotActive;
        return 1U;
    }

    static_assert(
        readerNotificationWaitMilliseconds(false) == 1U,
        "Fallback polling must fit inside the MCP2515 buffer margin");
    static_assert(
        readerNotificationWaitMilliseconds(true) == 1U,
        "Health sampling must yield CPU without delaying an IRQ wake");
}
}
