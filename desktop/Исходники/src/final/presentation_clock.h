#pragma once
#include <QtGlobal>
#include <chrono>
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace PresentationClock {
// Matches Python perf_counter() and the existing private IPC sent_ms epoch.
inline double nowMs() {
#ifdef Q_OS_WIN
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now); QueryPerformanceFrequency(&frequency);
    return static_cast<double>(now.QuadPart)*1000.0/frequency.QuadPart;
#else
    return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
}
