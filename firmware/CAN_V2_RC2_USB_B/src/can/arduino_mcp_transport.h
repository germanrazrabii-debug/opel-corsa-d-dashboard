#pragma once

#include "mcp2515_driver.h"

#include <Arduino.h>
#include <SPI.h>

namespace Can
{
    class ArduinoMcpTransport: public Mcp2515Transport
    {
    public:
        ArduinoMcpTransport(
            SPIClass& spi,
            std::uint8_t chipSelect,
            std::uint32_t frequencyHz);

        void begin(
            std::uint8_t sck,
            std::uint8_t miso,
            std::uint8_t mosi);
        void beginTransaction() override;
        std::uint8_t transfer(std::uint8_t value) override;
        void transferBytes(
            const std::uint8_t* transmit,
            std::uint8_t* receive,
            std::size_t length) override;
        void restartTransaction() override;
        void endTransaction() override;
        void delayMilliseconds(std::uint32_t value) override;

    private:
        SPIClass& spi_;
        std::uint8_t chipSelect_;
        std::uint32_t frequencyHz_;
    };
}
