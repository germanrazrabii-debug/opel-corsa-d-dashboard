#include "arduino_mcp_transport.h"

Can::ArduinoMcpTransport::ArduinoMcpTransport(
    SPIClass& spi,
    std::uint8_t chipSelect,
    std::uint32_t frequencyHz)
    : spi_(spi),
      chipSelect_(chipSelect),
      frequencyHz_(frequencyHz)
{
}

void Can::ArduinoMcpTransport::begin(
    std::uint8_t sck,
    std::uint8_t miso,
    std::uint8_t mosi)
{
    pinMode(chipSelect_,OUTPUT);
    digitalWrite(chipSelect_,HIGH);
    spi_.begin(sck,miso,mosi,chipSelect_);
    // Both VSPI and HSPI are dedicated to one MCP2515 in this firmware.
    // Configure the peripheral once; the service's per-bus mutex provides
    // ownership, so repeating the Arduino HAL lock/configuration around every
    // 2- or 14-byte receive command only consumes the hardware RX margin.
    spi_.beginTransaction(SPISettings(frequencyHz_,MSBFIRST,SPI_MODE0));
    spi_.endTransaction();
}

void Can::ArduinoMcpTransport::beginTransaction()
{
    digitalWrite(chipSelect_,LOW);
}

std::uint8_t Can::ArduinoMcpTransport::transfer(std::uint8_t value)
{
    return spiTransferByteNL(spi_.bus(),value);
}

void Can::ArduinoMcpTransport::transferBytes(
    const std::uint8_t* transmit,
    std::uint8_t* receive,
    std::size_t length)
{
    spiTransferBytesNL(
        spi_.bus(),transmit,receive,static_cast<std::uint32_t>(length));
}

void Can::ArduinoMcpTransport::restartTransaction()
{
    // MCP2515 requires a new CS edge between instructions, but the ESP32 SPI
    // bus configuration and mutex can stay held for the paired RX_STATUS and
    // READ_RX_BUFFER commands.
    digitalWrite(chipSelect_,HIGH);
    digitalWrite(chipSelect_,LOW);
}

void Can::ArduinoMcpTransport::endTransaction()
{
    digitalWrite(chipSelect_,HIGH);
}

void Can::ArduinoMcpTransport::delayMilliseconds(std::uint32_t value)
{
    delay(value);
}
