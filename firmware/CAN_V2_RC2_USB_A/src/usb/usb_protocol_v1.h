#pragma once

#include "can/can_frame.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Usb
{
    // CUSB is deliberately not shared with the historical stress fixture
    // (UDS1); this is the production protocol namespace.
    inline constexpr std::array<std::uint8_t,4> MAGIC =
        {'C','U','S','B'};
    inline constexpr std::uint8_t VERSION = 1U;
    inline constexpr std::size_t HEADER_SIZE = 32U;
    inline constexpr std::size_t CRC_SIZE = 4U;
    inline constexpr std::size_t MAX_PAYLOAD_SIZE = 28U;
    inline constexpr std::size_t MAX_RECORD_SIZE =
        HEADER_SIZE + MAX_PAYLOAD_SIZE + CRC_SIZE;
    inline constexpr std::size_t TX_AUTHORIZATION_SIZE = 16U;

    enum class FrameType : std::uint8_t
    {
        HELLO = 1U,
        CAN_RX = 2U,
        CAN_TX_REQUEST = 3U,
        CAN_TX_RESULT = 4U,
        HEALTH = 5U,
        ERROR = 6U
    };

    enum class Role : std::uint8_t
    {
        HOST = 0U,
        CAN_HIGH = 1U
    };

    struct Packet
    {
        FrameType type = FrameType::ERROR;
        Role role = Role::CAN_HIGH;
        std::uint8_t bus = 0U;
        std::uint8_t flags = 0U;
        std::uint8_t dlc = 0U;
        std::uint32_t sequence = 0U;
        std::uint64_t timestampUs = 0U;
        std::uint32_t canId = 0U;
        std::uint32_t correlationId = 0U;
        std::array<std::uint8_t,MAX_PAYLOAD_SIZE> payload{};
        std::uint8_t payloadLength = 0U;
    };

    struct ParserStatistics
    {
        std::uint32_t inputBytes = 0U;
        std::uint32_t validFrames = 0U;
        std::uint32_t noiseBytes = 0U;
        std::uint32_t framingErrors = 0U;
        std::uint32_t crcErrors = 0U;
        std::uint32_t partialBytes = 0U;
    };

    struct TxAuthorization
    {
        std::uint64_t bootId = 0U;
        std::uint64_t capability = 0U;
    };

    enum class TxRequestValidation : std::uint8_t
    {
        ACCEPTED = 0U,
        INVALID_REQUEST = 1U,
        TOKEN_REJECTED = 2U,
        NOT_WHITELISTED = 3U
    };

    std::uint32_t crc32(const std::uint8_t* data,std::size_t length);
    bool encode(
        const Packet& packet,
        std::uint8_t* output,
        std::size_t capacity,
        std::size_t& outputLength);

    bool setTxAuthorization(
        Packet& request,const TxAuthorization& authorization);
    TxRequestValidation validateAuthorizedTxRequest(
        const Packet& request,
        const TxAuthorization& authorization,
        Can::TxRequest* decoded);
    bool decodeAuthorizedTxRequest(
        const Packet& request,
        const TxAuthorization& authorization,
        Can::TxRequest& decoded);

    class StreamParser
    {
    public:
        // Feed one byte so callers can account UART drops/partial writes at
        // the transport boundary. True means one complete packet was emitted.
        bool feed(std::uint8_t byte,Packet& packet);
        void reset();
        ParserStatistics statistics() const { return statistics_; }

    private:
        void discardPrefix(std::size_t count,bool accountNoise = true);
        bool tryDecode(Packet& packet);

        std::array<std::uint8_t,MAX_RECORD_SIZE> buffer_{};
        std::size_t size_ = 0U;
        ParserStatistics statistics_{};
    };
}
