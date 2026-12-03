#pragma once

#include <Arduino.h>

#include <cstdint>

namespace Network
{
    class WifiStatusLed
    {
    public:
        WifiStatusLed(
            std::uint8_t pin,
            std::uint8_t activeLevel,
            std::uint32_t blinkIntervalMs);

        void begin();
        void update(bool wifiConnected,std::uint32_t nowMs);
        bool active() const;

    private:
        void setActive(bool active);

        std::uint8_t pin_;
        std::uint8_t activeLevel_;
        std::uint32_t blinkIntervalMs_;
        std::uint32_t lastToggleMs_ = 0;
        bool active_ = false;
        bool connected_ = false;
    };
}
