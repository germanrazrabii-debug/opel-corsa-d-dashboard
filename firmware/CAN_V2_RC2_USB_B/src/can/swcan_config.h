#pragma once

#include <cstdint>

#ifndef CAN_RELEASE_ENABLE_SWCAN
#define CAN_RELEASE_ENABLE_SWCAN 0
#endif
#ifndef CAN_RELEASE_SWCAN_RX_GPIO
#define CAN_RELEASE_SWCAN_RX_GPIO 18
#endif
#ifndef CAN_RELEASE_SWCAN_TX_GPIO
#define CAN_RELEASE_SWCAN_TX_GPIO 19
#endif

namespace Can { namespace Swcan {
inline constexpr bool ENABLED = CAN_RELEASE_ENABLE_SWCAN != 0;
inline constexpr std::uint8_t BUS = 2U;
inline constexpr int RX_GPIO = CAN_RELEASE_SWCAN_RX_GPIO;
inline constexpr int TX_GPIO = CAN_RELEASE_SWCAN_TX_GPIO;
// Install on an unconnected pad, then attach the inverted external TX.
inline constexpr int UNUSED_TX_GPIO = 22;
inline constexpr std::uint32_t SPEED_HZ = 33333U;
inline constexpr std::uint32_t BRP = 120U;
inline constexpr std::uint8_t TSEG1 = 15U;
inline constexpr std::uint8_t TSEG2 = 4U;
inline constexpr std::uint8_t SJW = 3U;
// Direct TLE6255G RXD, external open-drain pullup to ESP32 3V3.
inline constexpr bool INVERT_RX = false;
inline constexpr bool INVERT_TX = true;
static_assert(80000000U / BRP / (1U + TSEG1 + TSEG2) == SPEED_HZ,
    "SW-CAN timing must be 33 1/3 kbit/s at 80 MHz APB");
static_assert(RX_GPIO == 18 && TX_GPIO == 19 && UNUSED_TX_GPIO == 22,
    "Owner wiring: I1 RX18, K1 TX19; GPIO22 physically unconnected");
} }
