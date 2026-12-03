#include "twai_no_retry.h"
#include <esp_attr.h>
#include <esp_idf_version.h>
#include <hal/twai_hal.h>

// Linked against the pinned Arduino 2.0.17 / IDF 4.4.7 HAL ABI only.
static_assert(ESP_IDF_VERSION == ESP_IDF_VERSION_VAL(4,4,7),
    "Re-audit the TWAI single-shot errata workaround after an SDK update");
#if !defined(CONFIG_TWAI_ERRATA_FIX_RX_FRAME_INVALID) && !defined(CONFIG_TWAI_ERRATA_FIX_RX_FIFO_CORRUPT)
#error Expected IDF 4.4.7 RX errata workarounds
#endif

namespace { volatile std::uint32_t interrupted = 0; }
std::uint32_t Can::SwcanHal::interruptedTransmissions() { return interrupted; }

extern "C" void __real_twai_hal_recover_from_reset(twai_hal_context_t*);
// IDF's RX errata recovery otherwise replays even a single-shot pending TX.
// Preserve all RX errata repairs, but suppress this one retry before it occurs.
// Keep TX_BUFF_OCCUPIED: the owner task returns UNKNOWN and tears down the driver.
extern "C" void IRAM_ATTR __wrap_twai_hal_recover_from_reset(twai_hal_context_t* ctx) {
    if ((ctx->state_flags & TWAI_HAL_STATE_FLAG_TX_NEED_RETRY) &&
            ctx->tx_frame_save.single_shot) {
        ctx->state_flags &= ~TWAI_HAL_STATE_FLAG_TX_NEED_RETRY;
        ++interrupted;
    }
    __real_twai_hal_recover_from_reset(ctx);
}
