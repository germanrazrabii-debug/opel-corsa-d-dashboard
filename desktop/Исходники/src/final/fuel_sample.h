#pragma once

#include <QtGlobal>
#include <array>
#include <chrono>

namespace FuelTelemetry
{
inline constexpr std::array<int,2> TTL_MS{500,3000};
inline constexpr int indexForBus(int bus) { return bus==0 ? 0 : bus==2 ? 1 : -1; }

struct Sample
{
    double percent = 0;
    bool available = false;
    std::chrono::steady_clock::time_point received_at{};
    quint64 generation = 0;
};
}
