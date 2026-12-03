#pragma once
#include <cstdint>
#define CONFIG_TWAI_ERRATA_FIX_RX_FRAME_INVALID 1
#define TWAI_HAL_STATE_FLAG_TX_NEED_RETRY (1U<<7)
#define TWAI_HAL_STATE_FLAG_TX_BUFF_OCCUPIED (1U<<5)
struct twai_hal_context_t {
 std::uint32_t state_flags=0;
 struct { bool single_shot=false; } tx_frame_save;
};
