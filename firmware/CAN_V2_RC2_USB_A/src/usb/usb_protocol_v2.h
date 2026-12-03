#pragma once

#include "can/can_frame.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace UsbV2
{
inline constexpr std::uint8_t MAGIC = 0xA6U;
inline constexpr std::uint8_t CONTROL_MAGIC = 0xA7U;
inline constexpr std::uint8_t VERSION = 1U;
inline constexpr std::uint8_t CAN_RX_TYPE = 2U;
inline constexpr std::size_t CAN_RX_RECORD_SIZE = 24U;
inline constexpr std::uint8_t FLAG_EXTENDED = 0x01U;
inline constexpr std::uint8_t FLAG_RTR = 0x02U;
inline constexpr std::uint8_t ALLOWED_FLAGS = FLAG_EXTENDED | FLAG_RTR;
inline constexpr std::uint32_t STANDARD_ID_MAX = 0x7FFU;
inline constexpr std::uint32_t EXTENDED_ID_MAX = 0x1FFFFFFFU;
inline constexpr std::uint32_t SERVICE_BUDGET_BYTES_PER_SECOND = 200U;
inline constexpr std::uint32_t SERVICE_WINDOW_MS = 1000U;
inline constexpr std::uint32_t INCOMPLETE_TIMEOUT_MS = 250U;
inline constexpr std::size_t CONTROL_HEADER_SIZE = 4U;
inline constexpr std::size_t CONTROL_CRC_SIZE = 4U;
inline constexpr std::size_t CONTROL_MAX_PAYLOAD = 96U;
inline constexpr std::size_t CONTROL_MAX_RECORD_SIZE =
    CONTROL_HEADER_SIZE + CONTROL_MAX_PAYLOAD + CONTROL_CRC_SIZE;
inline constexpr std::size_t TX_RESULT_WIRE_SIZE =
    CONTROL_HEADER_SIZE + 20U + CONTROL_CRC_SIZE;
inline constexpr std::size_t TX_RESPONSE_CREDIT_WINDOW = 64U;
inline constexpr std::size_t TX_REQUEST_MAX_PER_WINDOW = 7U;

enum class Role : std::uint8_t { HOST = 0U, CAN_HIGH = 1U, CAN_MULTI = 2U };
enum class ControlType : std::uint8_t
{
    HELLO = 1U,
    CAN_RX = 2U,
    TX_REQUEST = 3U,
    TX_RESULT = 4U,
    HEALTH = 5U,
    ERROR = 6U
};
enum class SequenceClass : std::uint8_t { ANCHOR, FORWARD, DUPLICATE, STALE, AMBIGUOUS };
enum class TxRequestValidation : std::uint8_t
{
    ACCEPTED = 0U,
    INVALID_REQUEST = 1U,
    UNAUTHORIZED = 2U,
    NOT_WHITELISTED = 3U,
    UNSUPPORTED_BUS = 4U
};
enum class TxResultCode : std::uint8_t
{
    SENT = 0U,
    INVALID_REQUEST = 1U,
    UNAUTHORIZED = 2U,
    NOT_WHITELISTED = 3U,
    UNSUPPORTED_BUS = 4U,
    CONTROLLER_REJECTED = 5U,
    BACKPRESSURED = 6U,
    DELIVERY_UNKNOWN = 7U
};
enum class ProtocolDiagnosticReason : std::uint32_t
{
    ZERO_CORRELATION = 1U,
    MALFORMED_TX_REQUEST = 2U,
    PARSER_CRC = 3U,
    PARSER_FRAMING = 4U,
    PARSER_TIMEOUT = 5U,
    DUPLICATE_CORRELATION = 6U,
    TX_CREDITS_EXHAUSTED = 7U
};
enum class TxResponseReservation : std::uint8_t
{
    RESERVED = 0U,
    ALREADY_RESERVED = 1U,
    ZERO_CORRELATION = 2U,
    FULL = 3U
};
inline constexpr std::uint8_t PROTOCOL_DIAGNOSTIC_EVENT = 0x80U;

inline constexpr std::uint32_t CAP_CAN_RX = 0x00000001U;
inline constexpr std::uint32_t CAP_HEALTH = 0x00000002U;
inline constexpr std::uint32_t CAP_LIFECYCLE = 0x00000004U;
inline constexpr std::uint32_t CAP_TX_FLOW_CONTROL = 0x00000008U;
inline constexpr std::uint32_t CAP_TX_BUS0 = 0x00000100U;
inline constexpr std::uint32_t CAP_TX_BUS1 = 0x00000200U;
inline constexpr std::uint32_t CAP_TX_BUS2 = 0x00000400U;

struct CanRxRecord
{
    Role role = Role::CAN_HIGH;
    std::uint8_t bus = 0U;
    std::uint16_t sequence = 0U;
    std::uint16_t deltaTimeMs = 0U;
    std::uint32_t canId = 0U;
    std::uint8_t flags = 0U;
    std::uint8_t dlc = 0U;
    std::array<std::uint8_t,8> data{};
};

struct TxAuthorization
{
    std::uint64_t bootEpoch = 0U;
    std::uint64_t sessionToken = 0U;
};

inline constexpr std::uint32_t sessionGeneration(std::uint64_t bootEpoch)
{
    const auto folded=static_cast<std::uint32_t>(bootEpoch^(bootEpoch>>32U));
    return folded==0U ? 1U : folded;
}

struct ControlRecord
{
    ControlType type = ControlType::ERROR;
    Role role = Role::HOST;
    std::uint8_t bus = 0U;
    std::array<std::uint8_t,CONTROL_MAX_PAYLOAD> payload{};
    std::uint16_t payloadLength = 0U;
};

struct BusDescriptor
{
    std::uint8_t bus = 0U;
    std::uint32_t bitrate = 0U;
};

struct Hello
{
    Role role = Role::CAN_HIGH;
    std::uint64_t hardwareId = 0U;
    TxAuthorization authorization;
    std::uint32_t capabilities = 0U;
    std::uint8_t availableBusMask = 0U;
    std::array<BusDescriptor,3> buses{};
    std::uint8_t busCount = 0U;
};

struct Health
{
    std::uint8_t stateFlags = 0U;
    std::uint32_t mcpOverflow = 0U;
    std::uint32_t rawDrops = 0U;
    std::uint32_t transportDrops = 0U;
    std::uint32_t parserErrors = 0U;
    std::uint32_t parserTimeouts = 0U;
    std::uint32_t txAccepted = 0U;
    std::uint32_t txRejected = 0U;
    std::uint32_t txResults = 0U;
    std::uint32_t queueHighWatermark = 0U;
    std::uint32_t deadlineLate = 0U;
    std::uint32_t busOff = 0U;
    std::uint32_t recoveries = 0U;
    std::uint32_t uartDrops = 0U;
    std::uint32_t currentQueueDepth = 0U;
    std::uint32_t maxQueueDepth = 0U;
    std::uint32_t writerMaxLatencyMs = 0U;
    std::uint32_t writerLateCount = 0U;
    std::uint32_t uartBytesWritten = 0U;
    std::uint32_t uartWriteAttempts = 0U;
    std::uint32_t uartWriteFailures = 0U;
};

struct TxResult
{
    std::uint32_t correlationId = 0U;
    TxResultCode code = TxResultCode::INVALID_REQUEST;
    std::uint8_t txBuffer = 0xFFU;
    std::uint32_t canId = 0U;
    std::uint64_t timestampUs = 0U;
};

struct Lifecycle
{
    std::uint8_t event = 0U;
    std::uint8_t stateFlags = 0U;
    std::uint32_t sequence = 0U;
    std::uint32_t reason = 0U;
    std::uint64_t timestampUs = 0U;
};

struct ParserStatistics
{
    std::uint32_t inputBytes = 0U;
    std::uint32_t validFrames = 0U;
    std::uint32_t noiseBytes = 0U;
    std::uint32_t framingErrors = 0U;
    std::uint32_t crcErrors = 0U;
    std::uint32_t timeoutErrors = 0U;
};

bool canRxValid(const CanRxRecord& record);
std::uint32_t crc32(const std::uint8_t* data,std::size_t length);
bool encodeCanRx(
    const CanRxRecord& record,
    std::array<std::uint8_t,CAN_RX_RECORD_SIZE>& wire);
bool decodeCanRx(
    const std::uint8_t* wire,
    std::size_t length,
    CanRxRecord& record);
SequenceClass classifySequence(
    std::uint16_t previous,
    std::uint16_t current,
    bool first);
std::uint16_t deltaTimeMs(
    std::uint32_t previousMs,
    std::uint32_t currentMs,
    bool first);
// Explicit USB-B receive mapping. It deliberately has no TX implication:
// wire bus 2 remains receive-only until a separately verified SW-CAN TX path.
std::uint8_t usbBWireBusForInternal(std::uint8_t internalBus);

struct BusClockSample
{
    std::uint16_t sequence = 0U;
    std::uint16_t deltaTimeMs = 0U;
};

class BusClock
{
public:
    BusClockSample next(std::uint8_t wireBus,std::uint32_t nowMs);
    void reset();

private:
    std::array<std::uint16_t,3> sequences_{};
    std::array<std::uint32_t,3> lastMs_{};
    std::array<bool,3> hasLastMs_{};
};

bool encodeControl(
    const ControlRecord& record,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength);
bool decodeControl(
    const std::uint8_t* wire,
    std::size_t wireLength,
    ControlRecord& record);
bool encodeHello(
    const Hello& hello,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength);
bool decodeHello(const ControlRecord& record,Hello& hello);
bool encodeHealth(
    Role role,std::uint8_t bus,const Health& health,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength);
bool decodeHealth(const ControlRecord& record,Health& health);
bool encodeTxResult(
    Role role,std::uint8_t bus,const TxResult& result,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength);
bool decodeTxResult(const ControlRecord& record,TxResult& result);
bool encodeLifecycle(
    Role role,std::uint8_t bus,const Lifecycle& lifecycle,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength);
bool decodeLifecycle(const ControlRecord& record,Lifecycle& lifecycle);
bool encodeTxRequest(
    std::uint8_t bus,std::uint32_t correlationId,const TxAuthorization& authorization,
    const Can::Frame& frame,
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE>& wire,
    std::size_t& wireLength);
TxRequestValidation decodeAuthorizedTxRequest(
    const ControlRecord& record,
    const TxAuthorization& authorization,
    std::uint8_t writableBusMask,
    std::uint8_t internalBus,
    Can::TxRequest& decoded);

class StreamParser
{
public:
    explicit StreamParser(Role expectedRole = Role::CAN_HIGH)
        : expectedRole_(expectedRole) {}
    bool feed(std::uint8_t byte,CanRxRecord& record);
    bool feed(std::uint8_t byte,CanRxRecord& record,std::uint32_t nowMs);
    void reset();
    std::uint32_t crcErrors() const { return crcErrors_; }
    std::uint32_t framingErrors() const { return framingErrors_; }
    std::uint32_t noiseBytes() const { return noiseBytes_; }
    std::uint32_t resyncEvents() const { return resyncEvents_; }
    std::uint32_t timeoutErrors() const { return timeoutErrors_; }

private:
    void discard(std::size_t count,bool noise);
    Role expectedRole_;
    std::array<std::uint8_t,CAN_RX_RECORD_SIZE> buffer_{};
    std::size_t size_ = 0U;
    std::uint32_t crcErrors_ = 0U;
    std::uint32_t framingErrors_ = 0U;
    std::uint32_t noiseBytes_ = 0U;
    std::uint32_t resyncEvents_ = 0U;
    std::uint32_t timeoutErrors_ = 0U;
    std::uint32_t candidateStartedMs_ = 0U;
    bool candidateStarted_ = false;
};

class ControlStreamParser
{
public:
    bool feed(std::uint8_t byte,ControlRecord& record,std::uint32_t nowMs);
    bool expire(std::uint32_t nowMs);
    void reset();
    ParserStatistics statistics() const { return statistics_; }

private:
    void discard(std::size_t count,bool noise);
    std::array<std::uint8_t,CONTROL_MAX_RECORD_SIZE> buffer_{};
    std::size_t size_ = 0U;
    std::uint32_t candidateStartedMs_ = 0U;
    bool candidateStarted_ = false;
    ParserStatistics statistics_{};
};

class ServiceBudget
{
public:
    bool admit(std::uint8_t kind,std::size_t length,std::uint32_t nowMs);
    std::uint32_t tokens() const { return SERVICE_BUDGET_BYTES_PER_SECOND - used_; }

private:
    struct Event { std::uint32_t atMs; std::uint16_t bytes; };
    static constexpr std::size_t MAX_EVENTS = SERVICE_BUDGET_BYTES_PER_SECOND;
    void prune(std::uint32_t nowMs);
    std::array<Event,MAX_EVENTS> events_{};
    std::size_t head_ = 0U;
    std::size_t count_ = 0U;
    std::uint32_t used_ = 0U;
};

// `charged` belongs to the queued record. Once it is set, moving that record
// between bounded queues must not consume the rolling window a second time.
bool admitControlOnce(
    ServiceBudget& budget,bool& charged,std::uint8_t kind,
    std::size_t length,std::uint32_t nowMs);

// A request must reserve one response credit before it can be accepted for
// CAN transmission. The window is deliberately no larger than either bounded
// TX_RESULT queue, so a pending result can always be placed without dropping
// another result when the rolling service budget defers it.
class TxResponseCredits
{
public:
    TxResponseReservation reserve(std::uint32_t correlationId);
    bool markQueued(std::uint32_t correlationId);
    bool restorePending(std::uint32_t correlationId);
    bool releaseQueued(std::uint32_t correlationId);
    bool full() const { return count_==TX_RESPONSE_CREDIT_WINDOW; }
    std::size_t outstanding() const { return count_; }

private:
    struct Entry
    {
        std::uint32_t correlationId = 0U;
        bool queued = false;
    };
    std::array<Entry,TX_RESPONSE_CREDIT_WINDOW> entries_{};
    std::size_t count_ = 0U;
};

class TxRequestRateLimiter
{
public:
    bool admit(std::uint32_t nowMs);

private:
    std::array<std::uint32_t,TX_REQUEST_MAX_PER_WINDOW> times_{};
    std::size_t head_ = 0U;
    std::size_t count_ = 0U;
};
}
