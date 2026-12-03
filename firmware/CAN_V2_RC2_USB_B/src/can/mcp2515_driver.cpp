#include "mcp2515_driver.h"

#include <algorithm>

namespace
{
    constexpr std::uint8_t COMMAND_RESET = 0xC0;
    constexpr std::uint8_t COMMAND_WRITE = 0x02;
    constexpr std::uint8_t COMMAND_READ = 0x03;
    constexpr std::uint8_t COMMAND_BIT_MODIFY = 0x05;
    constexpr std::uint8_t COMMAND_READ_STATUS = 0xA0;
    constexpr std::uint8_t COMMAND_RX_STATUS = 0xB0;
    constexpr std::uint8_t COMMAND_READ_RX_BUFFER[] = {0x90,0x94};
    constexpr std::uint8_t RECEIVE_AND_ERROR_INTERRUPTS = 0x23;

    constexpr std::uint8_t TX_CTRL_REGISTERS[] = {0x30,0x40,0x50};
    constexpr std::uint8_t TX_SIDH_REGISTERS[] = {0x31,0x41,0x51};
    constexpr std::uint8_t TX_INTERRUPT_FLAGS[] = {0x04,0x08,0x10};
    constexpr std::uint8_t TX_REQUEST_STATUS_FLAGS[] = {0x04,0x10,0x40};
    constexpr std::uint8_t REQUEST_TO_SEND[] = {0x81,0x82,0x84};

    constexpr std::uint8_t TX_ABORTED_FLAG = 0x40;
    constexpr std::uint8_t TX_ARBITRATION_LOST_FLAG = 0x20;
    constexpr std::uint8_t TX_ERROR_FLAG = 0x10;
    constexpr std::uint8_t TX_REQUEST_FLAG = 0x08;

    bool healthIsFilledWith(
        const Can::Mcp2515Health& health,
        std::uint8_t value)
    {
        return health.canstat == value && health.canctrl == value &&
               health.tec == value && health.rec == value &&
               health.cnf1 == value && health.cnf2 == value &&
               health.cnf3 == value && health.caninte == value &&
               health.canintf == value && health.eflg == value &&
               health.rxb0ctrl == value && health.rxb1ctrl == value;
    }
}

Can::Mcp2515Driver::Mcp2515Driver(
    Mcp2515Transport& transport,
    std::uint32_t readbackIntervalFrames)
    : transport_(transport),
      readbackIntervalFrames_(readbackIntervalFrames)
{
}

bool Can::Mcp2515Driver::bitTiming8MHz(
    std::uint32_t speedHz,
    std::uint8_t& cnf1,
    std::uint8_t& cnf2,
    std::uint8_t& cnf3)
{
    if (speedHz == 500000U)
    {
        // Проверенные в автомобиле параметры: BRP=0, 8 TQ.
        cnf1 = 0x00;
        cnf2 = 0x90;
        cnf3 = 0x02;
        return true;
    }

    if (speedHz == 95238U || speedHz == 95000U)
    {
        // Проверенные параметры медленной двухпроводной шины: BRP=2, 14 TQ.
        cnf1 = 0x02;
        cnf2 = 0xB9;
        cnf3 = 0x02;
        return true;
    }

    if (speedHz == 33333U)
    {
        // Проверенный профиль тайминга для кварца 8 MHz и 33.333 kbit/s.
        cnf1 = 0x47;
        cnf2 = 0xE2;
        cnf3 = 0x85;
        return true;
    }

    return false;
}

bool Can::Mcp2515Driver::configure(
    std::uint32_t speedHz,
    bool listenOnly)
{
    lastInitReport_ = Mcp2515InitReport();
    lastInitReport_.stage = InitStage::BIT_TIMING;
    lastInitReport_.requestedSpeedHz = speedHz;
    lastInitReport_.requestedListenOnly = listenOnly;

    std::uint8_t cnf1 = 0;
    std::uint8_t cnf2 = 0;
    std::uint8_t cnf3 = 0;
    if (!bitTiming8MHz(speedHz,cnf1,cnf2,cnf3))
        return failInitialization(
            InitStage::BIT_TIMING,InitFailure::UNSUPPORTED_BITRATE);

    const std::uint8_t requestedMode =
        listenOnly ? MODE_LISTEN_ONLY : MODE_NORMAL;
    lastInitReport_.expectedMode = requestedMode;
    lastInitReport_.expectedCnf1 = cnf1;
    lastInitReport_.expectedCnf2 = cnf2;
    lastInitReport_.expectedCnf3 = cnf3;

    enabled_ = false;
    speedHz_ = 0;
    pendingRxBuffer1_ = false;
    lastInitReport_.stage = InitStage::RESET;
    reset();

    lastInitReport_.stage = InitStage::RESET_VERIFY;
    lastInitReport_.afterReset = readHealth();
    if (!healthHasSpiResponse(lastInitReport_.afterReset))
        return failInitialization(
            InitStage::RESET_VERIFY,InitFailure::NO_SPI_RESPONSE);
    if ((lastInitReport_.afterReset.canstat & 0xE0U) != MODE_CONFIG)
        return failInitialization(
            InitStage::RESET_VERIFY,InitFailure::RESET_MODE_INVALID,
            REG_CANSTAT,MODE_CONFIG,
            static_cast<std::uint8_t>(
                lastInitReport_.afterReset.canstat & 0xE0U));

    lastInitReport_.stage = InitStage::ENTER_CONFIG_MODE;
    if (!setMode(MODE_CONFIG))
        return failInitialization(
            InitStage::ENTER_CONFIG_MODE,InitFailure::CONFIG_MODE_TIMEOUT,
            REG_CANSTAT,MODE_CONFIG,
            static_cast<std::uint8_t>(readRegister(REG_CANSTAT) & 0xE0U));

    lastInitReport_.stage = InitStage::WRITE_CONFIGURATION;
    // One attempt only: arbitration loss/error must not trigger automatic
    // retransmission after the caller has received a terminal result.
    bitModify(REG_CANCTRL,0x08,0x08);
    writeRegister(REG_CNF1,cnf1);
    writeRegister(REG_CNF2,cnf2);
    writeRegister(REG_CNF3,cnf3);
    // ERRIE makes overflow, warning, passive and bus-off state changes pull
    // INT low. The reader can therefore inspect EFLG on the fault path rather
    // than interrupting a dense CAN0 stream with periodic health reads.
    writeRegister(REG_CANINTE,RECEIVE_AND_ERROR_INTERRUPTS);
    // RXM=11 is a diagnostic mode that also accepts frames which failed
    // before EOF. Use normal filtered reception with zero masks instead:
    // paired standard/extended filters still accept every valid CAN frame.
    const std::uint8_t catchAllMask[4] = {0,0,0,0};
    writeRegisters(REG_RXM0SIDH,catchAllMask,sizeof(catchAllMask));
    writeRegisters(REG_RXM1SIDH,catchAllMask,sizeof(catchAllMask));
    writeRegister(REG_RXF0SIDL,0x00);
    writeRegister(REG_RXF1SIDL,0x08);
    writeRegister(REG_RXF2SIDL,0x00);
    writeRegister(REG_RXF3SIDL,0x08);
    writeRegister(REG_RXF4SIDL,0x00);
    writeRegister(REG_RXF5SIDL,0x08);
    writeRegister(REG_RXB0CTRL,0x04);
    writeRegister(REG_RXB1CTRL,0x00);

    lastInitReport_.stage = InitStage::VERIFY_CONFIGURATION;
    if (!verifyConfiguration(REG_CANCTRL,0x08,0x08) ||
        !verifyConfiguration(REG_CNF1,cnf1) ||
        !verifyConfiguration(REG_CNF2,cnf2) ||
        !verifyConfiguration(REG_CNF3,cnf3) ||
        !verifyConfiguration(
            REG_CANINTE,RECEIVE_AND_ERROR_INTERRUPTS) ||
        !verifyConfiguration(REG_RXF0SIDL,0x00) ||
        !verifyConfiguration(REG_RXF1SIDL,0x08) ||
        !verifyConfiguration(REG_RXF2SIDL,0x00) ||
        !verifyConfiguration(REG_RXF3SIDL,0x08) ||
        !verifyConfiguration(REG_RXF4SIDL,0x00) ||
        !verifyConfiguration(REG_RXF5SIDL,0x08) ||
        !verifyConfiguration(REG_RXB0CTRL,0x04,0x64) ||
        !verifyConfiguration(REG_RXB1CTRL,0x00,0x60))
        return failInitialization(
            InitStage::VERIFY_CONFIGURATION,
            InitFailure::REGISTER_VERIFY_FAILED,
            lastInitReport_.failedRegister,
            lastInitReport_.expectedValue,
            lastInitReport_.actualValue);

    lastInitReport_.stage = InitStage::CLEAR_ERRORS;
    bitModify(REG_CANINTF,0xFF,0x00);
    bitModify(REG_EFLG,0xFF,0x00);

    // Capture and validate the complete diagnostic snapshot while the MCP is
    // still in CONFIG mode and therefore cannot accumulate RX frames.  Once
    // NORMAL/LISTEN_ONLY is requested, only the bounded mode poll below may
    // touch SPI before the high-priority reader starts draining both buffers.
    Mcp2515Health configuredHealth = readHealth();
    if (!healthHasSpiResponse(configuredHealth))
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::NO_SPI_RESPONSE);
    if ((configuredHealth.canctrl & 0x08U) == 0U)
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::FINAL_STATE_INVALID,
            REG_CANCTRL,0x08,configuredHealth.canctrl);
    if (configuredHealth.cnf1 != cnf1)
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::FINAL_STATE_INVALID,
            REG_CNF1,cnf1,configuredHealth.cnf1);
    if (configuredHealth.cnf2 != cnf2)
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::FINAL_STATE_INVALID,
            REG_CNF2,cnf2,configuredHealth.cnf2);
    if (configuredHealth.cnf3 != cnf3)
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::FINAL_STATE_INVALID,
            REG_CNF3,cnf3,configuredHealth.cnf3);
    if (configuredHealth.caninte != RECEIVE_AND_ERROR_INTERRUPTS)
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::FINAL_STATE_INVALID,
            REG_CANINTE,RECEIVE_AND_ERROR_INTERRUPTS,
            configuredHealth.caninte);
    if ((configuredHealth.rxb0ctrl & 0x64U) != 0x04U)
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::FINAL_STATE_INVALID,
            REG_RXB0CTRL,0x04,configuredHealth.rxb0ctrl);
    if ((configuredHealth.rxb1ctrl & 0x60U) != 0x00U)
        return failInitialization(
            InitStage::FINAL_VERIFY,InitFailure::FINAL_STATE_INVALID,
            REG_RXB1CTRL,0x00,configuredHealth.rxb1ctrl);

    lastInitReport_.stage = InitStage::ENTER_FINAL_MODE;
    if (!setMode(requestedMode,true))
        return failInitialization(
            InitStage::ENTER_FINAL_MODE,InitFailure::FINAL_MODE_TIMEOUT,
            REG_CANSTAT,requestedMode,
            static_cast<std::uint8_t>(readRegister(REG_CANSTAT) & 0xE0U));

    lastInitReport_.stage = InitStage::FINAL_VERIFY;
    configuredHealth.canstat = static_cast<std::uint8_t>(
        (configuredHealth.canstat & 0x1FU) | requestedMode);
    configuredHealth.canctrl = static_cast<std::uint8_t>(
        (configuredHealth.canctrl & 0x1FU) | requestedMode);
    lastInitReport_.finalHealth = configuredHealth;

    enabled_ = true;
    listenOnly_ = listenOnly;
    speedHz_ = speedHz == 95000U ? 95238U : speedHz;
    lastInitReport_.success = true;
    lastInitReport_.stage = InitStage::COMPLETE;
    lastInitReport_.failure = InitFailure::NONE;
    return true;
}

void Can::Mcp2515Driver::disable()
{
    enabled_ = false;
    pendingRxBuffer1_ = false;
    setMode(MODE_SLEEP);
}

Can::ReadResult Can::Mcp2515Driver::readFrame(Frame& frame)
{
    if (!enabled_)return ReadResult::NO_FRAME;

    lastReadDiagnostics_ = Mcp2515ReadDiagnostics();
    const bool usePendingRxBuffer1 = pendingRxBuffer1_;
    pendingRxBuffer1_ = false;
    const std::uint8_t status = usePendingRxBuffer1
        ? static_cast<std::uint8_t>(0x80U)
        : readRxStatus(true);
    lastReadDiagnostics_.readStatus = status;
    if (!usePendingRxBuffer1 && status == 0xFF)
    {
        transport_.endTransaction();
        ++driverStatistics_.allOnesResponses;
        return ReadResult::SPI_ERROR;
    }

    std::uint8_t bufferIndex = 0xFF;
    std::uint8_t clearMask = 0;
    if ((status & 0x40U) != 0U)
    {
        bufferIndex = 0;
        clearMask = 0x01;
        pendingRxBuffer1_ = (status & 0x80U) != 0U;
    }
    else if ((status & 0x80U) != 0U)
    {
        bufferIndex = 1;
        clearMask = 0x02;
    }
    else
    {
        if (!usePendingRxBuffer1)transport_.endTransaction();
        return ReadResult::NO_FRAME;
    }

    lastReadDiagnostics_.rxBuffer = bufferIndex;
    // Cache only RX1 availability, never physical CS ownership. RX0IF must
    // clear on CS rising before returning to a different service owner.
    const bool leaveTransactionOpen = false;
    const bool result = readRxBuffer(
        bufferIndex,
        status,
        !usePendingRxBuffer1,
        !usePendingRxBuffer1,
        leaveTransactionOpen,
        frame);
    if (!lastReadDiagnostics_.fastReadPerformed)
        bitModify(REG_CANINTF,clearMask,0x00);
    if (!lastReadDiagnostics_.readbackMatch)
    {
        pendingRxBuffer1_ = false;
        return ReadResult::SPI_READBACK_MISMATCH;
    }
    if (lastReadDiagnostics_.allOnesPayload)
    {
        pendingRxBuffer1_ = false;
        return ReadResult::SPI_ERROR;
    }
    if (!result)
    {
        pendingRxBuffer1_ = false;
    }
    return result ? ReadResult::FRAME_READY : ReadResult::INVALID_FRAME;
}

Can::TxOutcome Can::Mcp2515Driver::sendFrame(
    const Frame& frame,
    std::uint32_t timeoutMs)
{
    TxOperation operation;
    TxOutcome outcome;
    if (!beginSendFrame(frame,operation,outcome,timeoutMs))return outcome;
    for (std::uint32_t elapsed = 0; elapsed <= timeoutMs; ++elapsed)
    {
        if (pollSendFrame(operation,elapsed,outcome))return outcome;
        if (elapsed < timeoutMs)transport_.delayMilliseconds(1);
    }
    return outcome;
}

bool Can::Mcp2515Driver::beginSendFrame(
    const Frame& frame,
    TxOperation& operation,
    TxOutcome& immediateOutcome,
    std::uint32_t timeoutMs)
{
    operation = TxOperation();
    immediateOutcome = TxOutcome();
    if (!enabled_)
    {
        immediateOutcome.status =
            CorsaCanProtocol::TxStatus::CONTROLLER_DISABLED;
        return false;
    }
    if (listenOnly_)
    {
        immediateOutcome.status = CorsaCanProtocol::TxStatus::LISTEN_ONLY;
        return false;
    }
    if (!CorsaCanProtocol::flags_valid(frame.flags) ||
        !CorsaCanProtocol::can_id_valid(frame.id,frame.flags))
    {
        immediateOutcome.status =
            CorsaCanProtocol::TxStatus::INVALID_CAN_ID;
        return false;
    }
    if (!CorsaCanProtocol::dlc_valid(frame.dlc))
    {
        immediateOutcome.status = CorsaCanProtocol::TxStatus::INVALID_DLC;
        return false;
    }

    const std::uint8_t index = selectFreeTxBuffer();
    if (index > 2)
    {
        immediateOutcome.status =
            CorsaCanProtocol::TxStatus::NO_FREE_TX_BUFFER;
        return false;
    }

    std::array<std::uint8_t,13> raw{};
    if ((frame.flags & CorsaCanProtocol::FLAG_EXTENDED) != 0U)
    {
        const std::uint32_t sid = frame.id >> 18;
        const std::uint32_t eid = frame.id & 0x3FFFFUL;
        raw[0] = static_cast<std::uint8_t>((sid >> 3) & 0xFFU);
        raw[1] = static_cast<std::uint8_t>(
            ((sid & 0x07U) << 5) | 0x08U | ((eid >> 16) & 0x03U));
        raw[2] = static_cast<std::uint8_t>((eid >> 8) & 0xFFU);
        raw[3] = static_cast<std::uint8_t>(eid & 0xFFU);
    }
    else
    {
        raw[0] = static_cast<std::uint8_t>((frame.id >> 3) & 0xFFU);
        raw[1] = static_cast<std::uint8_t>((frame.id & 0x07U) << 5);
    }

    raw[4] = frame.dlc;
    if ((frame.flags & CorsaCanProtocol::FLAG_RTR) != 0U)raw[4] |= 0x40U;
    std::copy(frame.data.begin(),frame.data.end(),raw.begin() + 5);

    clearTxFlags(index);
    writeRegisters(TX_SIDH_REGISTERS[index],raw.data(),raw.size());
    requestToSend(index);
    operation.active = true;
    operation.txBuffer = index;
    operation.timeoutMs = timeoutMs;
    immediateOutcome.txBuffer = index;
    immediateOutcome.delivery = TxDelivery::UNKNOWN;
    return true;
}

Can::Mcp2515Health Can::Mcp2515Driver::readHealth()
{
    Mcp2515Health health;
    for (std::uint8_t value = 0;
         value < static_cast<std::uint8_t>(Mcp2515HealthSlice::COUNT);
         ++value)
    {
        readHealthSlice(static_cast<Mcp2515HealthSlice>(value),health);
    }
    return health;
}

bool Can::Mcp2515Driver::readHealthSlice(
    Mcp2515HealthSlice slice,
    Mcp2515Health& health)
{
    std::uint8_t values[3]{};
    switch (slice)
    {
    case Mcp2515HealthSlice::MODE:
        readRegisters(REG_CANSTAT,values,2);
        health.canstat = values[0];
        health.canctrl = values[1];
        return true;
    case Mcp2515HealthSlice::ERROR_COUNTERS:
        readRegisters(REG_TEC,values,2);
        health.tec = values[0];
        health.rec = values[1];
        return true;
    case Mcp2515HealthSlice::BIT_TIMING:
        readRegisters(REG_CNF3,values,3);
        health.cnf3 = values[0];
        health.cnf2 = values[1];
        health.cnf1 = values[2];
        return true;
    case Mcp2515HealthSlice::RXB0_CONTROL:
        readRegisters(REG_RXB0CTRL,values,1);
        health.rxb0ctrl = values[0];
        return true;
    case Mcp2515HealthSlice::RXB1_CONTROL:
        readRegisters(REG_RXB1CTRL,values,1);
        health.rxb1ctrl = values[0];
        return true;
    case Mcp2515HealthSlice::INTERRUPTS:
        readRegisters(REG_CANINTE,values,3);
        health.caninte = values[0];
        health.canintf = values[1];
        health.eflg = values[2];
        return true;
    case Mcp2515HealthSlice::COUNT:
        return false;
    }
    return false;
}

void Can::Mcp2515Driver::clearRxOverflow()
{
    bitModify(REG_EFLG,0xC0,0x00);
    bitModify(REG_CANINTF,0x20,0x00);
}

void Can::Mcp2515Driver::acknowledgeErrorInterrupt()
{
    // EFLG and the captured snapshot retain the cause; never clear RX flags.
    bitModify(REG_CANINTF,0x20,0x00);
}

bool Can::Mcp2515Driver::enabled() const
{
    return enabled_;
}

bool Can::Mcp2515Driver::listenOnly() const
{
    return listenOnly_;
}

std::uint32_t Can::Mcp2515Driver::speedHz() const
{
    return speedHz_;
}

const Can::Mcp2515InitReport& Can::Mcp2515Driver::lastInitReport() const
{
    return lastInitReport_;
}

const Can::Mcp2515ReadDiagnostics&
Can::Mcp2515Driver::lastReadDiagnostics() const
{
    return lastReadDiagnostics_;
}

const Can::Mcp2515DriverStatistics&
Can::Mcp2515Driver::driverStatistics() const
{
    return driverStatistics_;
}

void Can::Mcp2515Driver::setReadbackIntervalFrames(
    std::uint32_t intervalFrames)
{
    readbackIntervalFrames_ = intervalFrames;
}

std::uint32_t Can::Mcp2515Driver::readbackIntervalFrames() const
{
    return readbackIntervalFrames_;
}

void Can::Mcp2515Driver::reset()
{
    transport_.beginTransaction();
    transport_.transfer(COMMAND_RESET);
    transport_.endTransaction();
    recordTransaction(1);
    transport_.delayMilliseconds(10);
}

void Can::Mcp2515Driver::writeRegister(
    std::uint8_t reg,
    std::uint8_t value)
{
    transport_.beginTransaction();
    transport_.transfer(COMMAND_WRITE);
    transport_.transfer(reg);
    transport_.transfer(value);
    transport_.endTransaction();
    recordTransaction(3);
}

void Can::Mcp2515Driver::writeRegisters(
    std::uint8_t reg,
    const std::uint8_t* data,
    std::size_t length)
{
    transport_.beginTransaction();
    transport_.transfer(COMMAND_WRITE);
    transport_.transfer(reg);
    for (std::size_t index = 0; index < length; ++index)
        transport_.transfer(data[index]);
    transport_.endTransaction();
    recordTransaction(2 + length);
}

std::uint8_t Can::Mcp2515Driver::readRegister(std::uint8_t reg)
{
    transport_.beginTransaction();
    transport_.transfer(COMMAND_READ);
    transport_.transfer(reg);
    const std::uint8_t value = transport_.transfer(0x00);
    transport_.endTransaction();
    recordTransaction(3);
    if (value == 0xFF)++driverStatistics_.allOnesResponses;
    return value;
}

void Can::Mcp2515Driver::readRegisters(
    std::uint8_t reg,
    std::uint8_t* data,
    std::size_t length)
{
    transport_.beginTransaction();
    transport_.transfer(COMMAND_READ);
    transport_.transfer(reg);
    for (std::size_t index = 0; index < length; ++index)
    {
        data[index] = transport_.transfer(0x00);
        if (data[index] == 0xFF)++driverStatistics_.allOnesResponses;
    }
    transport_.endTransaction();
    recordTransaction(2 + length);
}

std::uint8_t Can::Mcp2515Driver::readStatus()
{
    transport_.beginTransaction();
    transport_.transfer(COMMAND_READ_STATUS);
    const std::uint8_t value = transport_.transfer(0x00);
    transport_.endTransaction();
    recordTransaction(2);
    return value;
}

void Can::Mcp2515Driver::bitModify(
    std::uint8_t reg,
    std::uint8_t mask,
    std::uint8_t value)
{
    transport_.beginTransaction();
    transport_.transfer(COMMAND_BIT_MODIFY);
    transport_.transfer(reg);
    transport_.transfer(mask);
    transport_.transfer(value);
    transport_.endTransaction();
    recordTransaction(4);
}

bool Can::Mcp2515Driver::setMode(
    std::uint8_t mode,
    bool immediateFirstPoll)
{
    bitModify(REG_CANCTRL,0xE0,mode);
    for (std::size_t attempt = 0; attempt < 30; ++attempt)
    {
        if (!immediateFirstPoll || attempt != 0U)
            transport_.delayMilliseconds(immediateFirstPoll ? 1U : 2U);
        if ((readRegister(REG_CANSTAT) & 0xE0U) == mode)return true;
    }
    ++driverStatistics_.modeTimeouts;
    return false;
}

bool Can::Mcp2515Driver::verifyConfiguration(
    std::uint8_t reg,
    std::uint8_t expected,
    std::uint8_t mask)
{
    const std::uint8_t actual = readRegister(reg);
    if ((actual & mask) == (expected & mask))return true;

    ++driverStatistics_.verifyFailures;
    lastInitReport_.failedRegister = reg;
    lastInitReport_.expectedValue = expected;
    lastInitReport_.actualValue = actual;
    return false;
}

bool Can::Mcp2515Driver::readRxBuffer(
    std::uint8_t index,
    std::uint8_t rxStatus,
    bool transactionOpen,
    bool rxStatusTypeAvailable,
    bool leaveTransactionOpen,
    Frame& frame)
{
    ++driverStatistics_.rxFramesRead;

    // READ RX BUFFER is the only live-buffer read. It clears RXnIF when CS
    // rises, so a second diagnostic read would consume scarce MCP2515 buffer
    // time and could observe a different frame.
    lastReadDiagnostics_.fastReadPerformed = true;
    ++driverStatistics_.fastRxReads;
    lastReadDiagnostics_.firstRxControl =
        static_cast<std::uint8_t>(rxStatus & 0x0FU);
    readRxBufferFast(
        index,lastReadDiagnostics_.firstRead,transactionOpen,
        leaveTransactionOpen);

    lastReadDiagnostics_.readbackPerformed =
        rxStatusTypeAvailable &&
        readbackIntervalFrames_ != 0U &&
        (driverStatistics_.rxFramesRead % readbackIntervalFrames_) == 0U;
    if (lastReadDiagnostics_.readbackPerformed)
    {
        ++driverStatistics_.readbackChecks;
        lastReadDiagnostics_.rxStatusMessageType =
            static_cast<std::uint8_t>(rxStatus & 0x18U);
        lastReadDiagnostics_.rawMessageType =
            rawMessageType(lastReadDiagnostics_.firstRead);
        lastReadDiagnostics_.readbackMatch =
            lastReadDiagnostics_.rxStatusMessageType ==
                lastReadDiagnostics_.rawMessageType;
        if (!lastReadDiagnostics_.readbackMatch)
        {
            ++driverStatistics_.readbackMismatches;
            return false;
        }
    }

    const std::array<std::uint8_t,13>& raw = lastReadDiagnostics_.firstRead;
    bool allOnes = true;
    for (std::uint8_t value : raw)
    {
        if (value != 0xFF)
        {
            allOnes = false;
            break;
        }
    }
    lastReadDiagnostics_.allOnesPayload = allOnes;
    if (allOnes)++driverStatistics_.allOnesResponses;

    const std::uint8_t rawDlc = raw[4] & 0x0FU;
    // В Classical CAN коды DLC 9..15 также означают восемь байт данных.
    const std::uint8_t dlc = std::min(
        rawDlc,static_cast<std::uint8_t>(CorsaCanProtocol::CAN_DATA_SIZE));

    frame.flags = 0;
    frame.dlc = dlc;
    frame.mcpReadStatus = lastReadDiagnostics_.readStatus;
    frame.mcpRxBuffer = index;
    frame.mcpRxControl = lastReadDiagnostics_.firstRxControl;
    frame.mcpRaw = raw;
    if ((raw[1] & 0x08U) != 0U)
    {
        const std::uint32_t sid =
            (static_cast<std::uint32_t>(raw[0]) << 3) |
            (static_cast<std::uint32_t>(raw[1]) >> 5);
        const std::uint32_t eid =
            ((static_cast<std::uint32_t>(raw[1]) & 0x03U) << 16) |
            (static_cast<std::uint32_t>(raw[2]) << 8) |
            static_cast<std::uint32_t>(raw[3]);
        frame.id = (sid << 18) | eid;
        frame.flags |= CorsaCanProtocol::FLAG_EXTENDED;
    }
    else
    {
        frame.id =
            ((static_cast<std::uint32_t>(raw[0]) << 3) |
             (static_cast<std::uint32_t>(raw[1]) >> 5)) &
            CorsaCanProtocol::STANDARD_ID_MAX;
    }
    if ((rawMessageType(raw) & 0x08U) != 0U)
        frame.flags |= CorsaCanProtocol::FLAG_RTR;
    else
        std::copy(raw.begin() + 5,raw.begin() + 13,frame.data.begin());
    const bool idValid = CorsaCanProtocol::can_id_valid(frame.id,frame.flags);
    if (!idValid)++driverStatistics_.invalidCanId;
    return idValid;
}

void Can::Mcp2515Driver::readRxBufferFast(
    std::uint8_t index,
    std::array<std::uint8_t,13>& raw,
    bool transactionOpen,
    bool leaveTransactionOpen)
{
    std::array<std::uint8_t,14> transmit{};
    std::array<std::uint8_t,14> receive{};
    transmit[0] = COMMAND_READ_RX_BUFFER[index == 0 ? 0 : 1];
    if (transactionOpen)transport_.restartTransaction();
    else transport_.beginTransaction();
    transport_.transferBytes(
        transmit.data(),receive.data(),transmit.size());
    if (!leaveTransactionOpen)transport_.endTransaction();
    std::copy(receive.begin() + 1,receive.end(),raw.begin());
    recordTransaction(1 + raw.size());
}

std::uint8_t Can::Mcp2515Driver::readRxStatus(bool leaveTransactionOpen)
{
    const std::array<std::uint8_t,2> transmit{{COMMAND_RX_STATUS,0x00}};
    std::array<std::uint8_t,2> receive{};
    transport_.beginTransaction();
    transport_.transferBytes(
        transmit.data(),receive.data(),transmit.size());
    if (!leaveTransactionOpen)transport_.endTransaction();
    recordTransaction(2);
    return receive[1];
}

std::uint8_t Can::Mcp2515Driver::rawMessageType(
    const std::array<std::uint8_t,13>& raw)
{
    const bool extended = (raw[1] & 0x08U) != 0U;
    const bool remote = extended
        ? (raw[4] & 0x40U) != 0U
        : (raw[1] & 0x10U) != 0U;
    return static_cast<std::uint8_t>(
        (extended ? 0x10U : 0x00U) |
        (remote ? 0x08U : 0x00U));
}

void Can::Mcp2515Driver::recordTransaction(std::size_t bytes)
{
    ++driverStatistics_.spiTransactions;
    driverStatistics_.spiBytes += bytes;
}

bool Can::Mcp2515Driver::healthHasSpiResponse(
    const Mcp2515Health& health) const
{
    return !healthIsFilledWith(health,0xFF) &&
           !healthIsFilledWith(health,0x00);
}

bool Can::Mcp2515Driver::failInitialization(
    InitStage stage,
    InitFailure failure,
    std::uint8_t reg,
    std::uint8_t expected,
    std::uint8_t actual)
{
    enabled_ = false;
    speedHz_ = 0;
    lastInitReport_.success = false;
    lastInitReport_.stage = stage;
    lastInitReport_.failure = failure;
    if (reg != 0 || expected != 0 || actual != 0)
    {
        lastInitReport_.failedRegister = reg;
        lastInitReport_.expectedValue = expected;
        lastInitReport_.actualValue = actual;
    }
    lastInitReport_.finalHealth = readHealth();
    return false;
}

std::uint8_t Can::Mcp2515Driver::selectFreeTxBuffer()
{
    const std::uint8_t status = readStatus();
    for (std::uint8_t index = 0; index < 3; ++index)
    {
        if ((status & TX_REQUEST_STATUS_FLAGS[index]) == 0U)return index;
    }

    // Error bits do not transfer ownership: a buffer with TXREQ set may
    // still be on the wire. Never cancel another unresolved operation here.
    return 0xFF;
}

bool Can::Mcp2515Driver::pollSendFrame(
    TxOperation& operation,
    std::uint32_t elapsedMs,
    TxOutcome& outcome)
{
    if (!operation.active || operation.txBuffer > 2)
    {
        outcome = TxOutcome();
        outcome.delivery = TxDelivery::UNKNOWN;
        return true;
    }

    const std::uint8_t index = operation.txBuffer;
    outcome.txBuffer = index;
    outcome.delivery = TxDelivery::UNKNOWN;
    std::uint8_t ctrl = readRegister(TX_CTRL_REGISTERS[index]);
    if ((ctrl & TX_REQUEST_FLAG) != 0U && ctrl != 0xFFU)
    {
        // Allow an in-progress terminal transition to settle across the
        // two SPI commands, then classify from a fresh stopped snapshot.
        (void)readRegister(REG_CANINTF);
        ctrl = readRegister(TX_CTRL_REGISTERS[index]);
    }
    if (ctrl == 0xFFU)
    {
        outcome.status = CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
        operation.active = false;
        return true;
    }
    bool abortRequested = false;
    if ((ctrl & TX_REQUEST_FLAG) != 0U)
    {
        // MLOA/TXERR can precede the terminal transition. In particular,
        // success can race this SPI read. Only TXREQ clear is terminal.
        if (elapsedMs < operation.timeoutMs)return false;
        abortRequested = true;
        bitModify(TX_CTRL_REGISTERS[index],TX_REQUEST_FLAG,0x00);
        // Clearing TXREQ requests abort; a frame already transmitting can
        // finish first. Bound recovery and inspect the final state before
        // assigning delivery. Never clear completion/error evidence here.
        for (unsigned attempt = 0; attempt < 3; ++attempt)
        {
            ctrl = readRegister(TX_CTRL_REGISTERS[index]);
            if ((ctrl & TX_REQUEST_FLAG) == 0U)break;
            if (attempt != 2U)transport_.delayMilliseconds(1);
        }
    }

    if ((ctrl & TX_REQUEST_FLAG) != 0U || ctrl == 0xFFU)
        outcome.status = CorsaCanProtocol::TxStatus::TX_TIMEOUT;
    else
    {
        // Read TXIF AFTER observing TXREQ clear. TXIF is sticky until our
        // next beginSendFrame on this idle buffer, avoiding a split-read
        // arbitration-to-success or abort-to-success misclassification.
        const std::uint8_t canintf = readRegister(REG_CANINTF);
        if (canintf == 0xFFU)
            outcome.status = CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
        else if ((canintf & TX_INTERRUPT_FLAGS[index]) != 0U)
        {
            outcome.status = CorsaCanProtocol::TxStatus::SENT;
            outcome.delivery = TxDelivery::SENT;
        }
        else if (abortRequested)
            outcome.status = CorsaCanProtocol::TxStatus::TX_TIMEOUT;
        else if ((ctrl & TX_ABORTED_FLAG) != 0U)
            outcome.status = CorsaCanProtocol::TxStatus::MCP_TX_ABORTED;
        else if ((ctrl & TX_ERROR_FLAG) != 0U)
            outcome.status = CorsaCanProtocol::TxStatus::MCP_TX_ERROR;
        else if ((ctrl & TX_ARBITRATION_LOST_FLAG) != 0U)
        {
            outcome.status = CorsaCanProtocol::TxStatus::ARBITRATION_LOST;
            outcome.delivery = TxDelivery::NOT_SENT;
        }
        else
            outcome.status = CorsaCanProtocol::TxStatus::INTERNAL_ERROR;
    }
    // A pending TXREQ remains unavailable to selectFreeTxBuffer. A stopped
    // buffer's evidence is cleared only before a new explicit request.
    operation.active = false;
    return true;
}

void Can::Mcp2515Driver::requestToSend(std::uint8_t index)
{
    transport_.beginTransaction();
    transport_.transfer(REQUEST_TO_SEND[index]);
    transport_.endTransaction();
    recordTransaction(1);
}

void Can::Mcp2515Driver::clearTxFlags(std::uint8_t index)
{
    bitModify(
        TX_CTRL_REGISTERS[index],
        TX_ABORTED_FLAG | TX_ARBITRATION_LOST_FLAG | TX_ERROR_FLAG,
        0x00);
    bitModify(REG_CANINTF,TX_INTERRUPT_FLAGS[index],0x00);
}
