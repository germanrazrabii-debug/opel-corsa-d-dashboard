#pragma once

#include <QVector>
#include <QtGlobal>
#include <chrono>

// Stalk requests, never physical lamp feedback. Codes are HS 0x361 B0[7:5].
namespace TurnRequest {
constexpr int FRESHNESS_MS = 500;
constexpr int MAX_EVENTS = 16;
struct Event {
    quint64 sequence = 0;
    int mode = -1; // 0 neutral; 1/2 soft or intermediate; 3/4 full; -1 unknown
    std::chrono::steady_clock::time_point received_at{};
};
struct Sample {
    quint64 generation = 0;
    int mode = -1;
    std::chrono::steady_clock::time_point received_at{};
    QVector<Event> events;
};
inline void append(QVector<Event>& target, const QVector<Event>& events) {
    target += events;
    if (target.size() > MAX_EVENTS) target.remove(0, target.size() - MAX_EVENTS);
}
}
