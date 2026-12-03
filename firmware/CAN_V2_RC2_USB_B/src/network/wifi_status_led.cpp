#include "wifi_status_led.h"

Network::WifiStatusLed::WifiStatusLed(
    std::uint8_t pin,
    std::uint8_t activeLevel,
    std::uint32_t blinkIntervalMs)
    : pin_(pin),
      activeLevel_(activeLevel),
      blinkIntervalMs_(blinkIntervalMs)
{
}

void Network::WifiStatusLed::begin()
{
    pinMode(pin_,OUTPUT);
    digitalWrite(pin_,activeLevel_ == HIGH ? LOW : HIGH);
    active_ = false;
    connected_ = false;
    lastToggleMs_ = millis();
}

void Network::WifiStatusLed::update(
    bool wifiConnected,
    std::uint32_t nowMs)
{
    if (wifiConnected)
    {
        connected_ = true;
        setActive(true);
        return;
    }

    if (connected_)
    {
        connected_ = false;
        setActive(false);
        lastToggleMs_ = nowMs;
        return;
    }

    if (static_cast<std::uint32_t>(nowMs - lastToggleMs_) <
        blinkIntervalMs_)
        return;

    lastToggleMs_ = nowMs;
    setActive(!active_);
}

bool Network::WifiStatusLed::active() const
{
    return active_;
}

void Network::WifiStatusLed::setActive(bool active)
{
    if (active_ == active)return;
    active_ = active;
    digitalWrite(
        pin_,
        active_ ? activeLevel_ :
            (activeLevel_ == HIGH ? LOW : HIGH));
}
