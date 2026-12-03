#pragma once

#include "can_frame.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Can
{
    class Mcp2515Transport
    {
    public:
        virtual ~Mcp2515Transport() = default;
        virtual void beginTransaction() = 0;
        virtual std::uint8_t transfer(std::uint8_t value) = 0;
        virtual void transferBytes(
            const std::uint8_t* transmit,
            std::uint8_t* receive,
            std::size_t length)
        {
            for (std::size_t index = 0; index < length; ++index)
            {
                const std::uint8_t value = transfer(
                    transmit == nullptr ? 0U : transmit[index]);
                if (receive != nullptr)receive[index] = value;
            }
        }
        virtual void restartTransaction()
        {
            endTransaction();
            beginTransaction();
        }
        virtual void endTransaction() = 0;
        virtual void delayMilliseconds(std::uint32_t value) = 0;
    };

    enum class ReadResult : std::uint8_t
    {
        FRAME_READY,
        NO_FRAME,
        INVALID_FRAME,
        SPI_ERROR,
        SPI_READBACK_MISMATCH
    };

    enum class InitStage : std::uint8_t
    {
        NOT_STARTED,
        BIT_TIMING,
        RESET,
        RESET_VERIFY,
        ENTER_CONFIG_MODE,
        WRITE_CONFIGURATION,
        VERIFY_CONFIGURATION,
        CLEAR_ERRORS,
        ENTER_FINAL_MODE,
        FINAL_VERIFY,
        COMPLETE
    };

    enum class InitFailure : std::uint8_t
    {
        NONE,
        UNSUPPORTED_BITRATE,
        NO_SPI_RESPONSE,
        RESET_MODE_INVALID,
        CONFIG_MODE_TIMEOUT,
        REGISTER_VERIFY_FAILED,
        FINAL_MODE_TIMEOUT,
        FINAL_STATE_INVALID
    };

    enum class TxDelivery : std::uint8_t
    {
        NOT_SENT,
        SENT,
        UNKNOWN
    };

    struct TxOutcome
    {
        // Delivery is independent from the diagnostic reason. After RTS,
        // absence of positive completion evidence is not proof of no send.
        TxDelivery delivery = TxDelivery::NOT_SENT;
        CorsaCanProtocol::TxStatus status =
            CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
        std::uint8_t txBuffer = CorsaCanProtocol::TxResult::NO_TX_BUFFER;
        // Set once by Can::Service when the logical TX operation completes.
        // Keeping it in the deduplication entry makes a replay return the
        // original result byte-for-byte instead of inventing a new timestamp.
        std::uint64_t timestampUs = 0;
    };

    struct TxOperation
    {
        bool active = false;
        std::uint8_t txBuffer = CorsaCanProtocol::TxResult::NO_TX_BUFFER;
        std::uint32_t timeoutMs = 0;
    };

    struct Mcp2515Health
    {
        std::uint8_t canstat = 0;
        std::uint8_t canctrl = 0;
        std::uint8_t tec = 0;
        std::uint8_t rec = 0;
        std::uint8_t cnf1 = 0;
        std::uint8_t cnf2 = 0;
        std::uint8_t cnf3 = 0;
        std::uint8_t caninte = 0;
        std::uint8_t canintf = 0;
        std::uint8_t eflg = 0;
        std::uint8_t rxb0ctrl = 0;
        std::uint8_t rxb1ctrl = 0;
    };

    enum class Mcp2515HealthSlice : std::uint8_t
    {
        INTERRUPTS,
        MODE,
        ERROR_COUNTERS,
        BIT_TIMING,
        RXB0_CONTROL,
        RXB1_CONTROL,
        COUNT
    };

    struct Mcp2515InitReport
    {
        bool success = false;
        InitStage stage = InitStage::NOT_STARTED;
        InitFailure failure = InitFailure::NONE;
        std::uint32_t requestedSpeedHz = 0;
        bool requestedListenOnly = true;
        std::uint8_t expectedMode = 0;
        std::uint8_t expectedCnf1 = 0;
        std::uint8_t expectedCnf2 = 0;
        std::uint8_t expectedCnf3 = 0;
        std::uint8_t failedRegister = 0;
        std::uint8_t expectedValue = 0;
        std::uint8_t actualValue = 0;
        Mcp2515Health afterReset;
        Mcp2515Health finalHealth;
    };

    struct Mcp2515ReadDiagnostics
    {
        std::uint8_t readStatus = 0;
        std::uint8_t rxBuffer = 0xFF;
        std::uint8_t firstRxControl = 0;
        std::uint8_t rxStatusMessageType = 0;
        std::uint8_t rawMessageType = 0;
        bool fastReadPerformed = false;
        bool readbackPerformed = false;
        bool readbackMatch = true;
        bool allOnesPayload = false;
        std::array<std::uint8_t,13> firstRead{};
    };

    struct Mcp2515DriverStatistics
    {
        std::uint64_t spiTransactions = 0;
        std::uint64_t spiBytes = 0;
        std::uint32_t allOnesResponses = 0;
        std::uint32_t verifyFailures = 0;
        std::uint32_t modeTimeouts = 0;
        std::uint32_t invalidDlc = 0;
        std::uint32_t invalidCanId = 0;
        std::uint64_t rxFramesRead = 0;
        std::uint64_t fastRxReads = 0;
        std::uint64_t readbackChecks = 0;
        std::uint32_t readbackMismatches = 0;
    };

    class Mcp2515Driver
    {
    public:
        explicit Mcp2515Driver(
            Mcp2515Transport& transport,
            std::uint32_t readbackIntervalFrames = 0);

        bool configure(std::uint32_t speedHz,bool listenOnly);
        void disable();
        ReadResult readFrame(Frame& frame);
        TxOutcome sendFrame(const Frame& frame,std::uint32_t timeoutMs = 20);
        bool beginSendFrame(
            const Frame& frame,
            TxOperation& operation,
            TxOutcome& immediateOutcome,
            std::uint32_t timeoutMs = 20);
        bool pollSendFrame(
            TxOperation& operation,
            std::uint32_t elapsedMs,
            TxOutcome& outcome);
        Mcp2515Health readHealth();
        bool readHealthSlice(
            Mcp2515HealthSlice slice,
            Mcp2515Health& health);
        void clearRxOverflow();
        void acknowledgeErrorInterrupt();

        bool enabled() const;
        bool listenOnly() const;
        std::uint32_t speedHz() const;
        const Mcp2515InitReport& lastInitReport() const;
        const Mcp2515ReadDiagnostics& lastReadDiagnostics() const;
        const Mcp2515DriverStatistics& driverStatistics() const;
        void setReadbackIntervalFrames(std::uint32_t intervalFrames);
        std::uint32_t readbackIntervalFrames() const;

        static bool bitTiming8MHz(
            std::uint32_t speedHz,
            std::uint8_t& cnf1,
            std::uint8_t& cnf2,
            std::uint8_t& cnf3);

    private:
        static constexpr std::uint8_t REG_CANSTAT = 0x0E;
        static constexpr std::uint8_t REG_CANCTRL = 0x0F;
        static constexpr std::uint8_t REG_CNF3 = 0x28;
        static constexpr std::uint8_t REG_CNF2 = 0x29;
        static constexpr std::uint8_t REG_CNF1 = 0x2A;
        static constexpr std::uint8_t REG_TEC = 0x1C;
        static constexpr std::uint8_t REG_REC = 0x1D;
        static constexpr std::uint8_t REG_CANINTE = 0x2B;
        static constexpr std::uint8_t REG_CANINTF = 0x2C;
        static constexpr std::uint8_t REG_EFLG = 0x2D;
        static constexpr std::uint8_t REG_RXF0SIDL = 0x01;
        static constexpr std::uint8_t REG_RXF1SIDL = 0x05;
        static constexpr std::uint8_t REG_RXF2SIDL = 0x09;
        static constexpr std::uint8_t REG_RXF3SIDL = 0x11;
        static constexpr std::uint8_t REG_RXF4SIDL = 0x15;
        static constexpr std::uint8_t REG_RXF5SIDL = 0x19;
        static constexpr std::uint8_t REG_RXM0SIDH = 0x20;
        static constexpr std::uint8_t REG_RXM1SIDH = 0x24;
        static constexpr std::uint8_t REG_RXB0CTRL = 0x60;
        static constexpr std::uint8_t REG_RXB1CTRL = 0x70;

        static constexpr std::uint8_t MODE_NORMAL = 0x00;
        static constexpr std::uint8_t MODE_SLEEP = 0x20;
        static constexpr std::uint8_t MODE_LISTEN_ONLY = 0x60;
        static constexpr std::uint8_t MODE_CONFIG = 0x80;

        void reset();
        void writeRegister(std::uint8_t reg,std::uint8_t value);
        void writeRegisters(
            std::uint8_t reg,const std::uint8_t* data,std::size_t length);
        std::uint8_t readRegister(std::uint8_t reg);
        void readRegisters(
            std::uint8_t reg,std::uint8_t* data,std::size_t length);
        std::uint8_t readStatus();
        void bitModify(
            std::uint8_t reg,std::uint8_t mask,std::uint8_t value);
        bool setMode(
            std::uint8_t mode,bool immediateFirstPoll = false);
        bool verifyConfiguration(
            std::uint8_t reg,std::uint8_t expected,
            std::uint8_t mask = 0xFF);
        bool readRxBuffer(
            std::uint8_t index,
            std::uint8_t rxStatus,
            bool transactionOpen,
            bool rxStatusTypeAvailable,
            bool leaveTransactionOpen,
            Frame& frame);
        void readRxBufferFast(
            std::uint8_t index,
            std::array<std::uint8_t,13>& raw,
            bool transactionOpen,
            bool leaveTransactionOpen);
        std::uint8_t readRxStatus(bool leaveTransactionOpen);
        static std::uint8_t rawMessageType(
            const std::array<std::uint8_t,13>& raw);
        void recordTransaction(std::size_t bytes);
        bool healthHasSpiResponse(const Mcp2515Health& health) const;
        bool failInitialization(
            InitStage stage,InitFailure failure,
            std::uint8_t reg = 0,std::uint8_t expected = 0,
            std::uint8_t actual = 0);
        std::uint8_t selectFreeTxBuffer();
        void requestToSend(std::uint8_t index);
        void clearTxFlags(std::uint8_t index);

        Mcp2515Transport& transport_;
        bool enabled_ = false;
        bool listenOnly_ = true;
        std::uint32_t speedHz_ = 0;
        Mcp2515InitReport lastInitReport_;
        Mcp2515ReadDiagnostics lastReadDiagnostics_;
        Mcp2515DriverStatistics driverStatistics_;
        std::uint32_t readbackIntervalFrames_ = 0;
        bool pendingRxBuffer1_ = false;
    };
}
