#pragma once
#include <cstdint>
namespace Can { namespace SwcanHal {
// Monotonic ISR-written counter; read atomically as an aligned 32-bit value.
std::uint32_t interruptedTransmissions();
} }
