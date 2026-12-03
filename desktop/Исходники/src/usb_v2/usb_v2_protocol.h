#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace usbv2
{
inline constexpr std::uint8_t kCanMagic = 0xA6;
inline constexpr std::uint8_t kControlMagic = 0xA7;
inline constexpr std::uint8_t kVersion = 1;
inline constexpr std::size_t kCanRxSize = 24;
inline constexpr std::size_t kControlHeaderSize = 4;
inline constexpr std::size_t kControlMaxPayload = 96;
inline constexpr std::size_t kControlMaxSize = kControlHeaderSize + kControlMaxPayload + 4;
inline constexpr std::uint32_t kIncompleteTimeoutMs = 250;
inline constexpr std::uint8_t kFlagExtended = 0x01;
inline constexpr std::uint8_t kFlagRtr = 0x02;
inline constexpr std::uint32_t kCapCanRx = 0x00000001u;
inline constexpr std::uint32_t kCapHealth = 0x00000002u;
inline constexpr std::uint32_t kCapLifecycle = 0x00000004u;
inline constexpr std::uint32_t kCapTxFlowControl = 0x00000008u;
inline constexpr std::uint32_t kCapTxBus0 = 0x00000100u;
inline constexpr std::uint32_t kCapTxBus1 = 0x00000200u;
inline constexpr std::uint32_t kCapTxBus2 = 0x00000400u;

enum class Role : std::uint8_t { Host = 0, CanHigh = 1, CanMulti = 2 };
enum class Type : std::uint8_t {
    Hello = 1, CanRx = 2, TxRequest = 3, TxResult = 4, Health = 5, Error = 6
};
enum class SequenceClass : std::uint8_t { Anchor, Forward, Duplicate, Stale, Ambiguous };

struct Raw14 {
    std::uint32_t id = 0;
    std::uint8_t flags = 0;
    std::uint8_t dlc = 0;
    std::array<std::uint8_t, 8> data{};
};

struct CanRx {
    Role role = Role::CanHigh;
    std::uint8_t bus = 0;
    std::uint16_t sequence = 0;
    std::uint16_t deltaTimeMs = 0;
    Raw14 raw;
};

struct Control {
    Type type = Type::Error;
    Role role = Role::Host;
    std::uint8_t bus = 0;
    std::array<std::uint8_t, kControlMaxPayload> payload{};
    std::uint16_t payloadLength = 0;
};

struct BusDescriptor { std::uint8_t bus = 0; std::uint32_t bitrate = 0; };
struct Hello {
    Role role = Role::CanHigh;
    std::uint32_t capabilities = 0;
    std::uint64_t bootEpoch = 0;
    std::uint64_t sessionToken = 0;
    std::uint64_t hardwareId = 0;
    std::uint8_t availableBusMask = 0;
    std::array<BusDescriptor, 3> buses{};
    std::uint8_t busCount = 0;
};

struct TxRequest {
    std::uint32_t correlation = 0;
    std::uint64_t bootEpoch = 0;
    std::uint64_t sessionToken = 0;
    std::uint8_t bus = 0;
    Raw14 raw;
};

struct TxResult {
    std::uint32_t correlation = 0;
    std::uint8_t resultCode = 0;
    std::uint8_t txBuffer = 0xFF;
    std::uint32_t canId = 0;
    std::uint64_t timestampUs = 0;
    Role role = Role::Host;
    std::uint8_t bus = 0;
};

struct ErrorRecord {
    std::uint8_t bus = 0;
    std::uint8_t event = 0;
    std::uint8_t state = 0;
    std::uint32_t sequence = 0;
    std::uint32_t reason = 0;
    std::uint64_t timestampUs = 0;
};

struct Health {
    std::uint8_t version = 0;
    std::uint8_t stateFlags = 0;
    // Firmware format 1 carries 12 counters, format 2 appends eight UART/
    // writer counters. Counter ordering matches UsbV2::encodeHealth.
    std::array<std::uint32_t, 20> counters{};
};

bool raw14Valid(const Raw14& raw, bool canonical);
bool txAuthorized(const TxRequest& request,const Hello& hello);
std::uint32_t crc32(const std::uint8_t* data, std::size_t size);
bool encodeCanRx(const CanRx& frame, std::array<std::uint8_t, kCanRxSize>& wire);
bool decodeCanRx(const std::uint8_t* wire, std::size_t size, CanRx& frame);
SequenceClass classifySequence(std::uint16_t previous, std::uint16_t current, bool first);
std::uint16_t deltaTimeMs(std::uint32_t previous, std::uint32_t current, bool first);
bool encodeControl(const Control& control,
                   std::array<std::uint8_t, kControlMaxSize>& wire,
                   std::size_t& size);
bool decodeControl(const std::uint8_t* wire, std::size_t size, Control& control);
bool encodeHello(const Hello& hello,
                 std::array<std::uint8_t, kControlMaxSize>& wire,
                 std::size_t& size);
bool decodeHello(const Control& control, Hello& hello);
bool encodeTxRequest(const TxRequest& request, const Hello& hello,
                     std::array<std::uint8_t, kControlMaxSize>& wire,
                     std::size_t& size);
bool decodeTxResult(const Control& control, TxResult& result);
bool decodeError(const Control& control, ErrorRecord& error);
bool decodeHealth(const Control& control, Health& health);

class CanRxParser {
public:
    explicit CanRxParser(Role expectedRole) : expectedRole_(expectedRole) {}
    bool feed(std::uint8_t byte, std::uint32_t nowMs, CanRx& frame);
    bool expire(std::uint32_t nowMs);
    void reset();
    std::uint32_t crcErrors() const { return crcErrors_; }
    std::uint32_t framingErrors() const { return framingErrors_; }
    std::uint32_t noiseBytes() const { return noiseBytes_; }
    std::uint32_t timeoutErrors() const { return timeoutErrors_; }

private:
    void discard(std::size_t count, bool noise);
    Role expectedRole_;
    std::array<std::uint8_t, kCanRxSize> buffer_{};
    std::size_t size_ = 0;
    std::uint32_t startedMs_ = 0;
    bool started_ = false;
    std::array<bool, 3> sequenceValid_{};
    std::array<std::uint16_t, 3> lastSequence_{};
    std::uint32_t crcErrors_ = 0;
    std::uint32_t framingErrors_ = 0;
    std::uint32_t noiseBytes_ = 0;
    std::uint32_t timeoutErrors_ = 0;
};

class ControlParser {
public:
    bool feed(std::uint8_t byte, std::uint32_t nowMs, Control& control);
    bool expire(std::uint32_t nowMs);
    void reset();
    std::uint32_t validRecords() const { return validRecords_; }
    std::uint32_t crcErrors() const { return crcErrors_; }
    std::uint32_t framingErrors() const { return framingErrors_; }
    std::uint32_t noiseBytes() const { return noiseBytes_; }
    std::uint32_t timeoutErrors() const { return timeoutErrors_; }

private:
    void discard(std::size_t count, bool noise);
    std::array<std::uint8_t, kControlMaxSize> buffer_{};
    std::size_t size_ = 0;
    std::uint32_t startedMs_ = 0;
    bool started_ = false;
    std::uint32_t validRecords_ = 0;
    std::uint32_t crcErrors_ = 0;
    std::uint32_t framingErrors_ = 0;
    std::uint32_t noiseBytes_ = 0;
    std::uint32_t timeoutErrors_ = 0;
};
}
