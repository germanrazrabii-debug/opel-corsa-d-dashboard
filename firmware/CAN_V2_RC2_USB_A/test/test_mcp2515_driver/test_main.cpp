#include <unity.h>

#include "can/can_health_policy.h"
#include "can/lifecycle_publication_gate.h"
#include "can/mcp2515_driver.h"
#include "can/raw_queue_policy.h"
#include "can/reader_scheduling_policy.h"
#include "can/tx_deduplicator.h"
#include "diagnostics/elm_obd_codec.h"
#include "diagnostics/fuel_level_poller.h"
#include "diagnostics/gvret_codec.h"
#include "network/pending_write_policy.h"
#include "network/production_writer.h"
#include "network/socket_liveness_policy.h"
#include "network/wifi_recovery_policy.h"
#include "network/write_all.h"
#include "network/write_batch_policy.h"
#include "pipeline_task_priorities.h"
#include "protocol/can_wire.h"
#include "telemetry/ids.h"
#include "usb/usb_protocol_v1.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cerrno>
#include <deque>
#include <random>
#include <vector>

namespace
{
    enum class TxSimulation
    {
        SUCCESS,
        ARBITRATION_LOST,
        TX_ERROR,
        ABORTED,
        TIMEOUT
    };

    class FakeTransport: public Can::Mcp2515Transport
    {
    public:
        FakeTransport()
        {
            resetChip();
        }

        void beginTransaction() override
        {
            command_ = 0;
            phase_ = 0;
            address_ = 0;
            snapshotBase_ = 0;
            snapshotRead_ = false;
            transaction_.clear();
        }

        std::uint8_t transfer(std::uint8_t value) override
        {
            transaction_.push_back(value);
            if (phase_ == 0)
            {
                command_ = value;
                phase_ = 1;
                if (command_ == 0xC0)resetChip();
                if (command_ == 0x81 || command_ == 0x82 || command_ == 0x84)
                    simulateTx(command_ == 0x81 ? 0 : command_ == 0x82 ? 1 : 2);
                if (command_ == 0x90)address_ = 0x61;
                if (command_ == 0x94)address_ = 0x71;
                return 0;
            }

            if (command_ == 0x02)
            {
                if (phase_ == 1)address_ = value;
                else
                {
                    const std::uint8_t target = address_++;
                    registers_[target] = value;
                    if (target == 0x60)
                    {
                        registers_[target] = static_cast<std::uint8_t>(
                            (registers_[target] & ~0x02U) |
                            ((registers_[target] & 0x04U) >> 1));
                    }
                }
                ++phase_;
                return 0;
            }
            if (command_ == 0x03)
            {
                if (phase_ == 1)
                {
                    address_ = value;
                    snapshotRead_ = address_ == 0x60 || address_ == 0x70;
                    if (snapshotRead_)
                        snapshotBase_ = address_;
                    ++phase_;
                    return 0;
                }
                ++phase_;
                const std::uint8_t currentAddress = address_++;
                if (snapshotRead_ && currentAddress == snapshotBase_ + 1U)
                    ++rxReadTransactions_;
                std::uint8_t result = registers_[currentAddress];
                return forceAllZeros_ ? 0x00 :
                    (forceAllOnes_ ? 0xFF : result);
            }
            if (command_ == 0x90 || command_ == 0x94)
            {
                ++phase_;
                const std::uint8_t result = registers_[address_++];
                return forceAllZeros_ ? 0x00 :
                    (forceAllOnes_ ? 0xFF : result);
            }
            if (command_ == 0x05)
            {
                if (phase_ == 1)address_ = value;
                else if (phase_ == 2)mask_ = value;
                else
                {
                    registers_[address_] = static_cast<std::uint8_t>(
                        (registers_[address_] & ~mask_) | (value & mask_));
                    if (address_ == 0x0F)
                        registers_[0x0E] = static_cast<std::uint8_t>(
                            (registers_[0x0E] & 0x1FU) |
                            (registers_[0x0F] & 0xE0U));
                }
                ++phase_;
                return 0;
            }
            if (command_ == 0xA0)
            {
                ++phase_;
                return forceAllZeros_ ? 0x00 :
                    (forceAllOnes_ ? 0xFF : readStatus());
            }
            if (command_ == 0xB0)
            {
                ++phase_;
                return forceAllZeros_ ? 0x00 :
                    (forceAllOnes_ ? 0xFF : readRxStatus());
            }
            return 0;
        }

        void transferBytes(
            const std::uint8_t* transmit,
            std::uint8_t* receive,
            std::size_t length) override
        {
            ++bulkTransferCalls;
            for (std::size_t index = 0; index < length; ++index)
            {
                const std::uint8_t value = transfer(
                    transmit == nullptr ? 0U : transmit[index]);
                if (receive != nullptr)receive[index] = value;
            }
        }

        void restartTransaction() override
        {
            ++restartTransactionCalls;
            endTransaction();
            beginTransaction();
        }

        void endTransaction() override
        {
            if (command_ == 0x90)registers_[0x2C] &= 0xFEU;
            if (command_ == 0x94)registers_[0x2C] &= 0xFDU;
            transactions.push_back(transaction_);
        }

        void delayMilliseconds(std::uint32_t value) override
        {
            delayedMs += value;
        }

        std::uint8_t& reg(std::uint8_t address)
        {
            return registers_[address];
        }

        void loadRx(
            std::uint8_t buffer,
            const std::array<std::uint8_t,13>& value,
            bool remote = false)
        {
            const std::uint8_t control = buffer == 0 ? 0x60 : 0x70;
            if (remote)registers_[control] |= 0x08U;
            else registers_[control] &= static_cast<std::uint8_t>(~0x08U);
            for (std::size_t index = 0; index < value.size(); ++index)
                registers_[control + 1U + index] = value[index];
            if (remote)
            {
                if ((value[1] & 0x08U) != 0U)
                    registers_[control + 5U] |= 0x40U;
                else
                    registers_[control + 2U] |= 0x10U;
            }
            registers_[0x2C] |= buffer == 0 ? 0x01 : 0x02;
        }

        void setTxSimulation(TxSimulation value)
        {
            txSimulation_ = value;
        }

        void setForceAllOnes(bool value)
        {
            forceAllOnes_ = value;
        }

        void setForceAllZeros(bool value)
        {
            forceAllZeros_ = value;
        }

        void setCorruptRxStatusType(bool value)
        {
            corruptRxStatusType_ = value;
        }

        std::vector<std::vector<std::uint8_t> > transactions;
        std::uint32_t delayedMs = 0;
        std::uint32_t bulkTransferCalls = 0;
        std::uint32_t restartTransactionCalls = 0;

    private:
        void resetChip()
        {
            registers_.fill(0);
            registers_[0x0E] = 0x80;
            registers_[0x0F] = 0x80;
        }

        std::uint8_t readStatus() const
        {
            std::uint8_t status = registers_[0x2C] & 0x03U;
            if ((registers_[0x30] & 0x08U) != 0U)status |= 0x04;
            if ((registers_[0x40] & 0x08U) != 0U)status |= 0x10;
            if ((registers_[0x50] & 0x08U) != 0U)status |= 0x40;
            return status;
        }

        std::uint8_t readRxStatus() const
        {
            const bool rx0 = (registers_[0x2C] & 0x01U) != 0U;
            const bool rx1 = (registers_[0x2C] & 0x02U) != 0U;
            std::uint8_t status = 0;
            if (rx0)status |= 0x40U;
            if (rx1)status |= 0x80U;
            if (!rx0 && !rx1)return status;

            const std::uint8_t controlAddress = rx0 ? 0x60U : 0x70U;
            if ((registers_[controlAddress + 2U] & 0x08U) != 0U)
                status |= 0x10U;
            if ((registers_[controlAddress] & 0x08U) != 0U)
                status |= 0x08U;
            if (corruptRxStatusType_)status ^= 0x10U;
            return status;
        }

        void simulateTx(std::uint8_t index)
        {
            const std::uint8_t ctrl = static_cast<std::uint8_t>(0x30 + index * 0x10);
            const std::uint8_t interrupt = static_cast<std::uint8_t>(0x04U << index);
            registers_[ctrl] |= 0x08;
            if (txSimulation_ == TxSimulation::TIMEOUT)return;

            registers_[ctrl] &= static_cast<std::uint8_t>(~0x08U);
            if (txSimulation_ == TxSimulation::SUCCESS)
                registers_[0x2C] |= interrupt;
            else if (txSimulation_ == TxSimulation::ARBITRATION_LOST)
                registers_[ctrl] |= 0x20;
            else if (txSimulation_ == TxSimulation::TX_ERROR)
                registers_[ctrl] |= 0x10;
            else if (txSimulation_ == TxSimulation::ABORTED)
                registers_[ctrl] |= 0x40;
        }

        std::array<std::uint8_t,256> registers_{};
        std::vector<std::uint8_t> transaction_;
        std::uint8_t command_ = 0;
        std::uint8_t phase_ = 0;
        std::uint8_t address_ = 0;
        std::uint8_t mask_ = 0;
        std::uint8_t snapshotBase_ = 0;
        std::uint32_t rxReadTransactions_ = 0;
        bool snapshotRead_ = false;
        bool forceAllOnes_ = false;
        bool forceAllZeros_ = false;
        bool corruptRxStatusType_ = false;
        TxSimulation txSimulation_ = TxSimulation::SUCCESS;
    };

void testBitTimingAndConfiguration()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,false));
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x2A));
        TEST_ASSERT_EQUAL_UINT8(0x90,transport.reg(0x29));
        TEST_ASSERT_EQUAL_HEX8(0x02,transport.reg(0x28));
        TEST_ASSERT_EQUAL_HEX8(0x23,transport.reg(0x2B));
        TEST_ASSERT_EQUAL_HEX8(0x04,transport.reg(0x60) & 0x64U);
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x70) & 0x60U);
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x01));
        TEST_ASSERT_EQUAL_HEX8(0x08,transport.reg(0x05));
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x09));
        TEST_ASSERT_EQUAL_HEX8(0x08,transport.reg(0x11));
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x15));
        TEST_ASSERT_EQUAL_HEX8(0x08,transport.reg(0x19));
        for (std::uint8_t address = 0x20; address <= 0x27; ++address)
            TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(address));
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x0E) & 0xE0);
        TEST_ASSERT_EQUAL_UINT8(3,transport.transactions.back().size());
        TEST_ASSERT_EQUAL_HEX8(0x03,transport.transactions.back()[0]);
        TEST_ASSERT_EQUAL_HEX8(0x0E,transport.transactions.back()[1]);

        TEST_ASSERT_TRUE(driver.configure(95238,true));
        TEST_ASSERT_EQUAL_HEX8(0x02,transport.reg(0x2A));
        TEST_ASSERT_EQUAL_UINT8(0xB9,transport.reg(0x29));
        TEST_ASSERT_EQUAL_HEX8(0x02,transport.reg(0x28));
        TEST_ASSERT_EQUAL_HEX8(0x60,transport.reg(0x0E) & 0xE0);

        TEST_ASSERT_TRUE(driver.configure(33333,true));
        TEST_ASSERT_EQUAL_HEX8(0x47,transport.reg(0x2A));
        TEST_ASSERT_EQUAL_UINT8(0xE2,transport.reg(0x29));
        TEST_ASSERT_EQUAL_UINT8(0x85,transport.reg(0x28));
        TEST_ASSERT_EQUAL_HEX8(0x60,transport.reg(0x0E) & 0xE0);

        TEST_ASSERT_FALSE(driver.configure(83000,false));
    }

    void testReceiveExtendedRtrFrame()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,false));

        const std::uint32_t id = 0x18DAF110;
        const std::uint32_t sid = id >> 18;
        const std::uint32_t eid = id & 0x3FFFFUL;
        std::array<std::uint8_t,13> raw{};
        raw[0] = static_cast<std::uint8_t>(sid >> 3);
        raw[1] = static_cast<std::uint8_t>(
            ((sid & 7U) << 5) | 0x08U | ((eid >> 16) & 3U));
        raw[2] = static_cast<std::uint8_t>(eid >> 8);
        raw[3] = static_cast<std::uint8_t>(eid);
        raw[4] = 0x03;
        raw[5] = 0x11;
        raw[6] = 0x22;
        raw[7] = 0x33;
        transport.loadRx(0,raw,true);
        const std::uint64_t transactionsBefore =
            driver.driverStatistics().spiTransactions;
        const std::uint64_t bytesBefore =
            driver.driverStatistics().spiBytes;

        Can::Frame frame;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_EQUAL_UINT32(id,frame.id);
        TEST_ASSERT_EQUAL_UINT8(3,frame.dlc);
        TEST_ASSERT_EQUAL_HEX8(
            CorsaCanProtocol::FLAG_EXTENDED | CorsaCanProtocol::FLAG_RTR,
            frame.flags);
        TEST_ASSERT_EQUAL_HEX8(0x00,frame.data[0]);
        TEST_ASSERT_EQUAL_HEX8(0x11,frame.mcpRaw[5]);
        TEST_ASSERT_EQUAL_HEX8(0x08,frame.mcpRxControl & 0x08U);
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x2C) & 0x01);

        std::uint32_t fastReadTransactions = 0;
        std::uint32_t standardReadSnapshots = 0;
        for (const std::vector<std::uint8_t>& transaction :
             transport.transactions)
        {
            if (transaction.size() == 14 && transaction[0] == 0x90)
                ++fastReadTransactions;
            if (transaction.size() == 16 && transaction[0] == 0x03 &&
                transaction[1] == 0x60)
                ++standardReadSnapshots;
        }
        TEST_ASSERT_EQUAL_UINT32(1,fastReadTransactions);
        TEST_ASSERT_EQUAL_UINT32(0,standardReadSnapshots);
        TEST_ASSERT_TRUE(driver.lastReadDiagnostics().fastReadPerformed);
        TEST_ASSERT_FALSE(driver.lastReadDiagnostics().readbackPerformed);
        TEST_ASSERT_EQUAL_UINT64(
            1,driver.driverStatistics().rxFramesRead);
        TEST_ASSERT_EQUAL_UINT64(
            0,driver.driverStatistics().readbackChecks);
        TEST_ASSERT_EQUAL_UINT64(
            1,driver.driverStatistics().fastRxReads);
        TEST_ASSERT_EQUAL_UINT64(
            2,driver.driverStatistics().spiTransactions - transactionsBefore);
        TEST_ASSERT_EQUAL_UINT64(
            16,driver.driverStatistics().spiBytes - bytesBefore);
        TEST_ASSERT_EQUAL_UINT32(2,transport.bulkTransferCalls);
        TEST_ASSERT_EQUAL_UINT32(1,transport.restartTransactionCalls);
    }

    void testReceiveStandardDataFrame()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(95238,true));

        constexpr std::uint32_t id = 0x5A3;
        std::array<std::uint8_t,13> raw{};
        raw[0] = static_cast<std::uint8_t>(id >> 3);
        raw[1] = static_cast<std::uint8_t>((id & 0x07U) << 5);
        raw[4] = 8;
        for (std::size_t index = 0; index < 8; ++index)
            raw[5 + index] = static_cast<std::uint8_t>(0xA0U + index);
        transport.loadRx(1,raw,false);

        Can::Frame frame;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_EQUAL_UINT32(id,frame.id);
        TEST_ASSERT_EQUAL_HEX8(0,frame.flags);
        TEST_ASSERT_EQUAL_UINT8(8,frame.dlc);
        TEST_ASSERT_EQUAL_UINT8(0xA0,frame.data[0]);
        TEST_ASSERT_EQUAL_UINT8(0xA7,frame.data[7]);
        TEST_ASSERT_EQUAL_UINT8(1,frame.mcpRxBuffer);
        TEST_ASSERT_EQUAL_HEX8(0,frame.mcpRxControl & 0x08U);
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x2C) & 0x02);
        TEST_ASSERT_TRUE(driver.lastReadDiagnostics().fastReadPerformed);

        std::uint32_t fastReadTransactions = 0;
        for (const std::vector<std::uint8_t>& transaction :
             transport.transactions)
        {
            if (transaction.size() == 14 && transaction[0] == 0x94)
                ++fastReadTransactions;
        }
        TEST_ASSERT_EQUAL_UINT32(1,fastReadTransactions);
    }

    void testReceiveBothBuffersSkipsSecondStatusTransaction()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,false));

        std::array<std::uint8_t,13> first{};
        first[0] = 0x20;
        first[4] = 1;
        first[5] = 0xA1;
        std::array<std::uint8_t,13> second{};
        second[0] = 0x40;
        second[4] = 1;
        second[5] = 0xB2;
        transport.loadRx(0,first,false);
        transport.loadRx(1,second,false);

        Can::Frame firstFrame;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(firstFrame)));
        const std::uint64_t transactionsAfterFirst =
            driver.driverStatistics().spiTransactions;
        const std::uint64_t bytesAfterFirst =
            driver.driverStatistics().spiBytes;
        const std::uint32_t bulkCallsAfterFirst =
            transport.bulkTransferCalls;

        Can::Frame secondFrame;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(secondFrame)));
        TEST_ASSERT_EQUAL_UINT8(0xA1U,firstFrame.data[0]);
        TEST_ASSERT_EQUAL_UINT8(0xB2U,secondFrame.data[0]);
        TEST_ASSERT_EQUAL_UINT8(0,firstFrame.mcpRxBuffer);
        TEST_ASSERT_EQUAL_UINT8(1,secondFrame.mcpRxBuffer);
        TEST_ASSERT_EQUAL_UINT64(
            1,driver.driverStatistics().spiTransactions -
                transactionsAfterFirst);
        TEST_ASSERT_EQUAL_UINT64(
            14,driver.driverStatistics().spiBytes - bytesAfterFirst);
        TEST_ASSERT_EQUAL_UINT32(
            1,transport.bulkTransferCalls - bulkCallsAfterFirst);
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x2C) & 0x03U);
    }

    void testReceiveStandardRtrFrameViaRxStatus()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,true));

        constexpr std::uint32_t id = 0x321;
        std::array<std::uint8_t,13> raw{};
        raw[0] = static_cast<std::uint8_t>(id >> 3);
        raw[1] = static_cast<std::uint8_t>((id & 0x07U) << 5);
        raw[4] = 4;
        transport.loadRx(1,raw,true);

        Can::Frame frame;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_EQUAL_UINT32(id,frame.id);
        TEST_ASSERT_EQUAL_HEX8(CorsaCanProtocol::FLAG_RTR,frame.flags);
        TEST_ASSERT_EQUAL_UINT8(4,frame.dlc);
        TEST_ASSERT_EQUAL_UINT8(1,frame.mcpRxBuffer);
        TEST_ASSERT_EQUAL_HEX8(0x08,frame.mcpRxControl & 0x08U);
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x2C) & 0x02U);
    }

    void testClassicalCanDlcAboveEightIsNormalized()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,true));

        constexpr std::uint32_t id = 0x206;
        std::array<std::uint8_t,13> raw{};
        raw[0] = static_cast<std::uint8_t>(id >> 3);
        raw[1] = static_cast<std::uint8_t>((id & 0x07U) << 5);
        raw[4] = 0x0C;
        for (std::size_t index = 0; index < 8; ++index)
            raw[5 + index] = static_cast<std::uint8_t>(0x10U + index);
        transport.loadRx(0,raw,false);

        Can::Frame frame;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_EQUAL_UINT8(8,frame.dlc);
        TEST_ASSERT_EQUAL_HEX8(0x0C,frame.mcpRaw[4] & 0x0FU);
        TEST_ASSERT_EQUAL_HEX8(0x10,frame.data[0]);
        TEST_ASSERT_EQUAL_HEX8(0x17,frame.data[7]);
        TEST_ASSERT_EQUAL_UINT32(0,driver.driverStatistics().invalidDlc);
    }

    void testDetailedHealthAndInitializationReport()
    {
        FakeTransport transport;
        transport.reg(0x1C) = 37;
        transport.reg(0x1D) = 19;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(95238,true));

        transport.reg(0x1C) = 37;
        transport.reg(0x1D) = 19;
        const std::uint64_t transactionsBefore =
            driver.driverStatistics().spiTransactions;
        const std::uint64_t bytesBefore =
            driver.driverStatistics().spiBytes;
        const Can::Mcp2515Health health = driver.readHealth();
        TEST_ASSERT_EQUAL_UINT8(37,health.tec);
        TEST_ASSERT_EQUAL_UINT8(19,health.rec);
        TEST_ASSERT_EQUAL_HEX8(0x23,health.caninte);
        TEST_ASSERT_EQUAL_HEX8(0x06,health.rxb0ctrl);
        TEST_ASSERT_EQUAL_HEX8(0x00,health.rxb1ctrl);
        TEST_ASSERT_EQUAL_UINT64(
            6,driver.driverStatistics().spiTransactions - transactionsBefore);
        TEST_ASSERT_EQUAL_UINT64(
            24,driver.driverStatistics().spiBytes - bytesBefore);

        const Can::Mcp2515InitReport& report = driver.lastInitReport();
        TEST_ASSERT_TRUE(report.success);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::InitStage::COMPLETE),
            static_cast<int>(report.stage));
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::InitFailure::NONE),
            static_cast<int>(report.failure));
        TEST_ASSERT_EQUAL_UINT32(95238,report.requestedSpeedHz);
        TEST_ASSERT_TRUE(report.requestedListenOnly);
        TEST_ASSERT_EQUAL_HEX8(0x60,report.finalHealth.canstat & 0xE0U);
        TEST_ASSERT_EQUAL_HEX8(0x60,report.finalHealth.canctrl & 0xE0U);
        TEST_ASSERT_EQUAL_HEX8(0x02,report.finalHealth.cnf1);
        TEST_ASSERT_EQUAL_UINT8(0xB9,report.finalHealth.cnf2);
        TEST_ASSERT_EQUAL_HEX8(0x02,report.finalHealth.cnf3);
        TEST_ASSERT_EQUAL_HEX8(0x23,report.finalHealth.caninte);
        TEST_ASSERT_EQUAL_HEX8(0x00,report.finalHealth.eflg);
        TEST_ASSERT_GREATER_THAN_UINT32(0,
            static_cast<std::uint32_t>(
                driver.driverStatistics().spiTransactions));
    }

    void testHealthSnapshotSlicesAreSingleBoundedTransactions()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(95238,true));

        transport.reg(0x1C) = 37;
        transport.reg(0x1D) = 19;
        transport.reg(0x2C) = 0x21;
        transport.reg(0x2D) = 0x40;
        transport.transactions.clear();
        const std::uint64_t transactionsBefore =
            driver.driverStatistics().spiTransactions;
        const std::uint64_t bytesBefore =
            driver.driverStatistics().spiBytes;

        Can::Mcp2515Health health;
        for (std::uint8_t value = 0;
             value < static_cast<std::uint8_t>(
                 Can::Mcp2515HealthSlice::COUNT);
             ++value)
        {
            const std::size_t before = transport.transactions.size();
            TEST_ASSERT_TRUE(driver.readHealthSlice(
                static_cast<Can::Mcp2515HealthSlice>(value),health));
            TEST_ASSERT_EQUAL_UINT32(
                static_cast<std::uint32_t>(before + 1U),
                static_cast<std::uint32_t>(transport.transactions.size()));
            TEST_ASSERT_LESS_OR_EQUAL_UINT32(
                5,static_cast<std::uint32_t>(
                    transport.transactions.back().size()));
            TEST_ASSERT_EQUAL_HEX8(0x03,transport.transactions.back()[0]);
        }

        const std::size_t beforeInvalid = transport.transactions.size();
        TEST_ASSERT_FALSE(driver.readHealthSlice(
            Can::Mcp2515HealthSlice::COUNT,health));
        TEST_ASSERT_EQUAL_UINT32(
            static_cast<std::uint32_t>(beforeInvalid),
            static_cast<std::uint32_t>(transport.transactions.size()));
        TEST_ASSERT_EQUAL_UINT64(
            6,driver.driverStatistics().spiTransactions - transactionsBefore);
        TEST_ASSERT_EQUAL_UINT64(
            24,driver.driverStatistics().spiBytes - bytesBefore);
        TEST_ASSERT_EQUAL_HEX8(0x60,health.canstat & 0xE0U);
        TEST_ASSERT_EQUAL_UINT8(37,health.tec);
        TEST_ASSERT_EQUAL_UINT8(19,health.rec);
        TEST_ASSERT_EQUAL_HEX8(0x23,health.caninte);
        TEST_ASSERT_EQUAL_HEX8(0x21,health.canintf);
        TEST_ASSERT_EQUAL_HEX8(0x40,health.eflg);
        TEST_ASSERT_EQUAL_HEX8(0x06,health.rxb0ctrl);
        TEST_ASSERT_EQUAL_HEX8(0x00,health.rxb1ctrl);
    }

    void testInitializationDetectsMissingSpiResponse()
    {
        FakeTransport transport;
        transport.setForceAllOnes(true);
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_FALSE(driver.configure(500000,true));
        const Can::Mcp2515InitReport& report = driver.lastInitReport();
        TEST_ASSERT_FALSE(report.success);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::InitFailure::NO_SPI_RESPONSE),
            static_cast<int>(report.failure));
        TEST_ASSERT_GREATER_THAN_UINT32(
            0,driver.driverStatistics().allOnesResponses);
    }

    void testInitializationDetectsMisoStuckLow()
    {
        FakeTransport transport;
        transport.setForceAllZeros(true);
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_FALSE(driver.configure(500000,true));
        TEST_ASSERT_EQUAL_UINT8(
            static_cast<std::uint8_t>(Can::InitFailure::NO_SPI_RESPONSE),
            static_cast<std::uint8_t>(driver.lastInitReport().failure));
    }

    void testReceiveDetectsRxStatusSnapshotMismatch()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport,1);
        TEST_ASSERT_TRUE(driver.configure(500000,true));

        std::array<std::uint8_t,13> raw{};
        raw[0] = 0x24;
        raw[1] = 0x60;
        raw[4] = 2;
        raw[5] = 0x11;
        raw[6] = 0x22;
        transport.loadRx(0,raw);
        transport.setCorruptRxStatusType(true);
        const std::uint64_t transactionsBefore =
            driver.driverStatistics().spiTransactions;
        const std::uint64_t bytesBefore =
            driver.driverStatistics().spiBytes;

        Can::Frame frame;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::SPI_READBACK_MISMATCH),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_FALSE(driver.lastReadDiagnostics().readbackMatch);
        TEST_ASSERT_TRUE(driver.lastReadDiagnostics().readbackPerformed);
        TEST_ASSERT_EQUAL_UINT64(
            1,driver.driverStatistics().readbackChecks);
        TEST_ASSERT_EQUAL_UINT32(
            1,driver.driverStatistics().readbackMismatches);
        TEST_ASSERT_TRUE(driver.lastReadDiagnostics().fastReadPerformed);
        TEST_ASSERT_EQUAL_HEX8(
            0x10,driver.lastReadDiagnostics().rxStatusMessageType);
        TEST_ASSERT_EQUAL_HEX8(
            0x00,driver.lastReadDiagnostics().rawMessageType);
        TEST_ASSERT_EQUAL_UINT64(
            2,driver.driverStatistics().spiTransactions - transactionsBefore);
        TEST_ASSERT_EQUAL_UINT64(
            16,driver.driverStatistics().spiBytes - bytesBefore);
        TEST_ASSERT_EQUAL_HEX8(0x00,transport.reg(0x2C) & 0x01);
    }

    void testReceiveReadbackIsSampledAtConfiguredInterval()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport,2);
        TEST_ASSERT_TRUE(driver.configure(500000,true));

        std::array<std::uint8_t,13> raw{};
        raw[0] = 0x24;
        raw[1] = 0x60;
        raw[4] = 1;
        raw[5] = 0x55;

        Can::Frame frame;
        transport.loadRx(0,raw);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_FALSE(driver.lastReadDiagnostics().readbackPerformed);
        TEST_ASSERT_EQUAL_UINT64(
            0,driver.driverStatistics().readbackChecks);

        transport.loadRx(0,raw);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_TRUE(driver.lastReadDiagnostics().readbackPerformed);
        TEST_ASSERT_TRUE(driver.lastReadDiagnostics().readbackMatch);
        TEST_ASSERT_EQUAL_UINT64(
            2,driver.driverStatistics().rxFramesRead);
        TEST_ASSERT_EQUAL_UINT64(
            1,driver.driverStatistics().readbackChecks);
        TEST_ASSERT_EQUAL_UINT32(
            0,driver.driverStatistics().readbackMismatches);

        driver.setReadbackIntervalFrames(0);
        TEST_ASSERT_EQUAL_UINT32(0,driver.readbackIntervalFrames());
        transport.loadRx(0,raw);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Can::ReadResult::FRAME_READY),
            static_cast<int>(driver.readFrame(frame)));
        TEST_ASSERT_FALSE(driver.lastReadDiagnostics().readbackPerformed);
        TEST_ASSERT_EQUAL_UINT64(
            1,driver.driverStatistics().readbackChecks);
    }

    void testRxStatusSnapshotConsistencyForAllCanFrameTypes()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport,1);
        TEST_ASSERT_TRUE(driver.configure(500000,true));

        for (std::uint8_t value = 0; value < 4; ++value)
        {
            const bool extended = (value & 0x02U) != 0U;
            const bool remote = (value & 0x01U) != 0U;
            std::array<std::uint8_t,13> raw{};
            raw[0] = 0x24;
            raw[1] = extended ? 0x08U : 0x60U;
            if (!extended && remote)raw[1] |= 0x10U;
            raw[4] = static_cast<std::uint8_t>(
                2U | (extended && remote ? 0x40U : 0x00U));
            transport.loadRx(value & 0x01U,raw,remote);

            Can::Frame frame;
            TEST_ASSERT_EQUAL(
                static_cast<int>(Can::ReadResult::FRAME_READY),
                static_cast<int>(driver.readFrame(frame)));
            TEST_ASSERT_TRUE(driver.lastReadDiagnostics().readbackPerformed);
            TEST_ASSERT_TRUE(driver.lastReadDiagnostics().readbackMatch);
            TEST_ASSERT_EQUAL_HEX8(
                static_cast<std::uint8_t>(
                    (extended ? 0x10U : 0x00U) |
                    (remote ? 0x08U : 0x00U)),
                driver.lastReadDiagnostics().rawMessageType);
        }
        TEST_ASSERT_EQUAL_UINT64(4,driver.driverStatistics().readbackChecks);
        TEST_ASSERT_EQUAL_UINT64(4,driver.driverStatistics().fastRxReads);
        TEST_ASSERT_EQUAL_UINT32(0,
            driver.driverStatistics().readbackMismatches);
    }

    Can::TxOutcome sendWithSimulation(TxSimulation simulation)
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        if (!driver.configure(500000,false))return Can::TxOutcome();
        transport.setTxSimulation(simulation);

        Can::Frame frame;
        frame.id = 0x7E0;
        frame.dlc = 3;
        frame.data[0] = 0x02;
        frame.data[1] = 0x01;
        frame.data[2] = 0x0C;
        return driver.sendFrame(frame,2);
    }

    void testTransmitSuccessAndAllFlags()
    {
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::SENT),
            static_cast<int>(sendWithSimulation(TxSimulation::SUCCESS).status));
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::ARBITRATION_LOST),
            static_cast<int>(sendWithSimulation(
                TxSimulation::ARBITRATION_LOST).status));
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::MCP_TX_ERROR),
            static_cast<int>(sendWithSimulation(TxSimulation::TX_ERROR).status));
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::MCP_TX_ABORTED),
            static_cast<int>(sendWithSimulation(TxSimulation::ABORTED).status));
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::TX_TIMEOUT),
            static_cast<int>(sendWithSimulation(TxSimulation::TIMEOUT).status));
    }

    void testNoFreeTxBuffer()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,false));
        transport.reg(0x30) = 0x08;
        transport.reg(0x40) = 0x08;
        transport.reg(0x50) = 0x08;

        Can::Frame frame;
        frame.id = 0x123;
        const Can::TxOutcome outcome = driver.sendFrame(frame);
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::NO_FREE_TX_BUFFER),
            static_cast<int>(outcome.status));
    }

    void testQuantizedTransmitDoesNotSleepInsideSpiCriticalSection()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,false));
        transport.setTxSimulation(TxSimulation::TIMEOUT);
        Can::Frame frame;
        frame.id = 0x123;
        frame.dlc = 1;
        frame.data[0] = 0x55;
        Can::TxOperation operation;
        Can::TxOutcome outcome;
        const std::uint32_t delayedBefore = transport.delayedMs;
        TEST_ASSERT_TRUE(
            driver.beginSendFrame(frame,operation,outcome,20));
        TEST_ASSERT_EQUAL_UINT32(delayedBefore,transport.delayedMs);
        TEST_ASSERT_FALSE(driver.pollSendFrame(operation,0,outcome));
        TEST_ASSERT_EQUAL_UINT32(delayedBefore,transport.delayedMs);
        TEST_ASSERT_TRUE(driver.pollSendFrame(operation,20,outcome));
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::TX_TIMEOUT),
            static_cast<int>(outcome.status));
        TEST_ASSERT_EQUAL_UINT32(delayedBefore,transport.delayedMs);
    }

    void testInterleavedDualBusSyntheticLoad()
    {
        FakeTransport transport0;
        FakeTransport transport1;
        Can::Mcp2515Driver driver0(transport0,1024);
        Can::Mcp2515Driver driver1(transport1,1024);
        TEST_ASSERT_TRUE(driver0.configure(500000,false));
        TEST_ASSERT_TRUE(driver1.configure(500000,false));
        std::array<Can::Mcp2515Health,2> health{};
        std::array<std::uint8_t,2> healthSlice{};

        for (std::uint32_t sequence = 0; sequence < 20000; ++sequence)
        {
            const std::uint8_t bus =
                static_cast<std::uint8_t>(sequence & 1U);
            FakeTransport& transport =
                bus == 0 ? transport0 : transport1;
            Can::Mcp2515Driver& driver =
                bus == 0 ? driver0 : driver1;
            const std::uint32_t id =
                0x100U + (sequence % 0x600U);
            std::array<std::uint8_t,13> raw{};
            raw[0] = static_cast<std::uint8_t>(id >> 3);
            raw[1] = static_cast<std::uint8_t>((id & 7U) << 5);
            raw[4] = 8;
            for (std::size_t index = 0; index < 8; ++index)
                raw[index + 5] = static_cast<std::uint8_t>(
                    sequence + index);
            transport.loadRx(0,raw);

            Can::Frame frame;
            TEST_ASSERT_EQUAL(
                static_cast<int>(Can::ReadResult::FRAME_READY),
                static_cast<int>(driver.readFrame(frame)));
            TEST_ASSERT_EQUAL_UINT32(id,frame.id);
            TEST_ASSERT_EQUAL_UINT8(8,frame.dlc);
            for (std::size_t index = 0; index < 8; ++index)
                TEST_ASSERT_EQUAL_UINT8(
                    static_cast<std::uint8_t>(sequence + index),
                    frame.data[index]);

            if ((sequence % 80U) == bus)
            {
                TEST_ASSERT_TRUE(driver.readHealthSlice(
                    static_cast<Can::Mcp2515HealthSlice>(
                        healthSlice[bus]),
                    health[bus]));
                healthSlice[bus] = static_cast<std::uint8_t>(
                    (healthSlice[bus] + 1U) %
                    static_cast<std::uint8_t>(
                        Can::Mcp2515HealthSlice::COUNT));
            }
        }
        TEST_ASSERT_EQUAL_UINT32(10000,
            driver0.driverStatistics().rxFramesRead);
        TEST_ASSERT_EQUAL_UINT32(10000,
            driver1.driverStatistics().rxFramesRead);
        TEST_ASSERT_EQUAL_UINT32(9,
            driver0.driverStatistics().readbackChecks);
        TEST_ASSERT_EQUAL_UINT32(9,
            driver1.driverStatistics().readbackChecks);
        TEST_ASSERT_EQUAL_UINT32(0,
            driver0.driverStatistics().readbackMismatches);
        TEST_ASSERT_EQUAL_UINT32(0,
            driver1.driverStatistics().readbackMismatches);

        for (const FakeTransport* transport : {&transport0,&transport1})
        {
            for (const std::vector<std::uint8_t>& transaction :
                 transport->transactions)
            {
                const bool legacyLiveSnapshot =
                    transaction.size() == 16U &&
                    transaction[0] == 0x03U &&
                    (transaction[1] == 0x60U ||
                     transaction[1] == 0x70U);
                TEST_ASSERT_FALSE(legacyLiveSnapshot);
            }
        }
    }

    void testListenOnlyRejectsTransmit()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,true));

        Can::Frame frame;
        frame.id = 0x123;
        frame.dlc = 1;
        frame.data[0] = 0x55;
        const Can::TxOutcome outcome = driver.sendFrame(frame);
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::LISTEN_ONLY),
            static_cast<int>(outcome.status));
        TEST_ASSERT_EQUAL_HEX8(0x60,transport.reg(0x0E) & 0xE0);
    }

    void testTransmitSelectsThirdBufferAndEncodesExtendedFrame()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,false));

        // TXB0 и TXB1 заняты: драйвер обязан выбрать TXB2.
        transport.reg(0x30) = 0x08;
        transport.reg(0x40) = 0x08;

        Can::Frame frame;
        frame.flags = CorsaCanProtocol::FLAG_EXTENDED;
        frame.id = 0x18DAF110;
        frame.dlc = 8;
        for (std::uint8_t index = 0; index < frame.dlc; ++index)
            frame.data[index] = static_cast<std::uint8_t>(0xA0U + index);

        const Can::TxOutcome outcome = driver.sendFrame(frame);
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::SENT),
            static_cast<int>(outcome.status));
        TEST_ASSERT_EQUAL_UINT8(2,outcome.txBuffer);
        TEST_ASSERT_NOT_EQUAL(0,transport.reg(0x52) & 0x08U);
        TEST_ASSERT_EQUAL_HEX8(8,transport.reg(0x55) & 0x0FU);
        TEST_ASSERT_EQUAL_UINT8(0xA0,transport.reg(0x56));
        TEST_ASSERT_EQUAL_UINT8(0xA7,transport.reg(0x5D));
    }

    void testInvalidTransmitInputsAreRejected()
    {
        FakeTransport transport;
        Can::Mcp2515Driver driver(transport);
        TEST_ASSERT_TRUE(driver.configure(500000,false));

        Can::Frame frame;
        frame.id = 0x800;
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::INVALID_CAN_ID),
            static_cast<int>(driver.sendFrame(frame).status));

        frame.id = 0x123;
        frame.dlc = 9;
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::INVALID_DLC),
            static_cast<int>(driver.sendFrame(frame).status));

        frame.dlc = 0;
        frame.flags = 0x80;
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::INVALID_CAN_ID),
            static_cast<int>(driver.sendFrame(frame).status));
    }

    void testWriteAllHandlesPartialWrites()
    {
        const std::uint8_t data[] = {0,1,2,3,4,5,6,7};
        std::vector<std::uint8_t> written;
        std::size_t call = 0;
        const std::size_t portions[] = {3,2,8};
        std::uint32_t now = 0;

        const Network::Detail::WriteAllResult result =
            Network::Detail::writeAll(
                data,sizeof(data),100,500,
                []() { return true; },
                [&written,&call,&portions](
                    const std::uint8_t* bytes,std::size_t remaining)
                {
                    const std::size_t requested = portions[call++];
                    const std::size_t count =
                        requested < remaining ? requested : remaining;
                    written.insert(written.end(),bytes,bytes + count);
                    return count;
                },
                [&now]() { return now; },
                [&now]() { ++now; });

        TEST_ASSERT_TRUE(result.success);
        TEST_ASSERT_EQUAL_UINT32(sizeof(data),result.bytesWritten);
        TEST_ASSERT_EQUAL_UINT32(2,result.retries);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(data,written.data(),sizeof(data));
    }

    void testWriteAllStopsOnTimeoutWithoutProgress()
    {
        const std::uint8_t data[] = {1,2,3,4};
        std::uint32_t now = 0;
        const Network::Detail::WriteAllResult result =
            Network::Detail::writeAll(
                data,sizeof(data),100,500,
                []() { return true; },
                [](const std::uint8_t*,std::size_t)
                {
                    return static_cast<std::size_t>(0);
                },
                [&now]() { return now; },
                [&now]() { now += 25; });

        TEST_ASSERT_FALSE(result.success);
        TEST_ASSERT_EQUAL_UINT32(0,result.bytesWritten);
        TEST_ASSERT_EQUAL_UINT32(4,result.retries);
        TEST_ASSERT_EQUAL_UINT32(100,now);
    }

    void testWriteAllStopsAfterDisconnect()
    {
        const std::uint8_t data[] = {1,2,3,4};
        bool connected = true;
        const Network::Detail::WriteAllResult result =
            Network::Detail::writeAll(
                data,sizeof(data),100,500,
                [&connected]() { return connected; },
                [&connected](const std::uint8_t*,std::size_t)
                {
                    connected = false;
                    return static_cast<std::size_t>(2);
                },
                []() { return static_cast<std::uint32_t>(0); },
                []() {});

        TEST_ASSERT_FALSE(result.success);
        TEST_ASSERT_EQUAL_UINT32(2,result.bytesWritten);
        TEST_ASSERT_EQUAL_UINT32(1,result.retries);
    }

    void testWriteAllTimeoutRestartsAfterProgress()
    {
        const std::uint8_t data[] = {1,2,3,4};
        std::uint32_t now = 0;
        const Network::Detail::WriteAllResult result =
            Network::Detail::writeAll(
                data,sizeof(data),100,500,
                []() { return true; },
                [&now](const std::uint8_t*,std::size_t)
                {
                    now += 75;
                    return static_cast<std::size_t>(1);
                },
                [&now]() { return now; },
                [&now]() { ++now; });

        TEST_ASSERT_TRUE(result.success);
        TEST_ASSERT_EQUAL_UINT32(sizeof(data),result.bytesWritten);
        TEST_ASSERT_EQUAL_UINT32(3,result.retries);
        TEST_ASSERT_EQUAL_UINT32(300,now);
    }

    void testWriteAllAbsoluteTimeoutCapsTrickleProgress()
    {
        const std::uint8_t data[] = {1,2,3,4,5,6,7,8};
        std::uint32_t now = 0;
        const Network::Detail::WriteAllResult result =
            Network::Detail::writeAll(
                data,sizeof(data),100,250,
                []() { return true; },
                [&now](const std::uint8_t*,std::size_t)
                {
                    now += 75;
                    return static_cast<std::size_t>(1);
                },
                [&now]() { return now; },
                [&now]() { ++now; });

        TEST_ASSERT_FALSE(result.success);
        TEST_ASSERT_EQUAL_UINT32(4,result.bytesWritten);
        TEST_ASSERT_EQUAL_UINT32(4,result.retries);
        TEST_ASSERT_EQUAL_UINT32(300,now);
    }

    void testWriteBatchPolicyLimitsLatencyAndPacketRate()
    {
        TEST_ASSERT_FALSE(Network::Detail::shouldFlushBatch(0,100,16,10));
        TEST_ASSERT_FALSE(Network::Detail::shouldFlushBatch(1,9,16,10));
        TEST_ASSERT_TRUE(Network::Detail::shouldFlushBatch(1,10,16,10));
        TEST_ASSERT_FALSE(Network::Detail::shouldFlushBatch(15,9,16,10));
        TEST_ASSERT_TRUE(Network::Detail::shouldFlushBatch(16,0,16,10));

        TEST_ASSERT_EQUAL_UINT32(
            1408,Network::Detail::remainingBatchBytes(1408,0));
        TEST_ASSERT_EQUAL_UINT32(
            992,Network::Detail::remainingBatchBytes(1408,416));
        TEST_ASSERT_EQUAL_UINT32(
            0,Network::Detail::remainingBatchBytes(1408,1408));
        TEST_ASSERT_EQUAL_UINT32(
            0,Network::Detail::remainingBatchBytes(1408,1409));
    }

    void testPipelineTaskPrioritiesProtectHardwareAndDrainTcp()
    {
        TEST_ASSERT_EQUAL_UINT32(22,PipelineTaskPriorities::CAN_READER);
        TEST_ASSERT_EQUAL_UINT32(7,PipelineTaskPriorities::TCP_WRITER);
        TEST_ASSERT_EQUAL_UINT32(6,PipelineTaskPriorities::RAW_PRODUCER);
        TEST_ASSERT_TRUE(
            PipelineTaskPriorities::CAN_READER >
            PipelineTaskPriorities::TCP_WRITER);
        TEST_ASSERT_TRUE(
            PipelineTaskPriorities::TCP_WRITER >
            PipelineTaskPriorities::RAW_PRODUCER);
    }

    void testNetworkRestartRequiresExplicitIndependentDriverFault()
    {
        using namespace Network::Detail;

        const std::uint32_t threshold =
            NETWORK_RESTART_GATEWAY_FAILURE_THRESHOLD;
        const std::uint32_t outage = NETWORK_RESTART_MIN_OUTAGE_MS;

        TEST_ASSERT_FALSE(shouldRestartEspAfterNetworkFailure(
            false,false,true,true,threshold,outage,0));
        TEST_ASSERT_FALSE(shouldRestartEspAfterNetworkFailure(
            false,true,false,true,threshold,outage,0));
        TEST_ASSERT_FALSE(shouldRestartEspAfterNetworkFailure(
            false,true,true,false,threshold,outage,0));
        TEST_ASSERT_FALSE(shouldRestartEspAfterNetworkFailure(
            false,true,true,true,threshold - 1,outage,0));
        TEST_ASSERT_FALSE(shouldRestartEspAfterNetworkFailure(
            false,true,true,true,threshold,outage - 1,0));
        TEST_ASSERT_FALSE(shouldRestartEspAfterNetworkFailure(
            false,true,true,true,threshold,outage,0));
        TEST_ASSERT_TRUE(shouldRestartEspAfterNetworkFailure(
            true,true,true,true,threshold,outage,0));

        const std::uint32_t lastHealthy = 0xFFFFF000U;
        const std::uint32_t wrappedNow =
            lastHealthy + NETWORK_RESTART_MIN_OUTAGE_MS;
        TEST_ASSERT_TRUE(shouldRestartEspAfterNetworkFailure(
            true,true,true,true,threshold,wrappedNow,lastHealthy));
    }

    void testLifecyclePublicationOncePerConnectedGeneration()
    {
        Can::LifecyclePublicationGate<2> gate;
        TEST_ASSERT_FALSE(gate.needed(0,false,0));
        TEST_ASSERT_FALSE(gate.needed(0,true,0));
        TEST_ASSERT_FALSE(gate.needed(2,true,1));
        TEST_ASSERT_TRUE(gate.needed(0,true,1));
        TEST_ASSERT_TRUE(gate.needed(1,true,1));
        gate.markPublished(0,1);
        TEST_ASSERT_FALSE(gate.needed(0,true,1));
        TEST_ASSERT_TRUE(gate.needed(1,true,1));
        gate.markPublished(1,1);
        TEST_ASSERT_FALSE(gate.needed(1,true,1));
        TEST_ASSERT_FALSE(gate.needed(0,false,2));
        TEST_ASSERT_TRUE(gate.needed(0,true,2));
        gate.markPublished(0,2);
        TEST_ASSERT_EQUAL_UINT32(2,gate.lastPublishedGeneration(0));
        TEST_ASSERT_EQUAL_UINT32(1,gate.lastPublishedGeneration(1));
        TEST_ASSERT_EQUAL_UINT32(0,gate.lastPublishedGeneration(2));
        TEST_ASSERT_TRUE(gate.needed(0,true,UINT32_MAX));
        gate.markPublished(0,UINT32_MAX);
        TEST_ASSERT_TRUE(gate.needed(0,true,1));
    }

    void testPendingWriteExpiryAndPacketBoundaries()
    {
        using namespace Network::Detail;

        const std::uint16_t lengths[] = {4,8,3};
        TEST_ASSERT_EQUAL_UINT32(0,completePacketCount(lengths,3,0));
        TEST_ASSERT_EQUAL_UINT32(0,completePacketCount(lengths,3,3));
        TEST_ASSERT_EQUAL_UINT32(1,completePacketCount(lengths,3,4));
        TEST_ASSERT_EQUAL_UINT32(1,completePacketCount(lengths,3,11));
        TEST_ASSERT_EQUAL_UINT32(2,completePacketCount(lengths,3,12));
        TEST_ASSERT_EQUAL_UINT32(3,completePacketCount(lengths,3,15));
        TEST_ASSERT_EQUAL_UINT32(3,completePacketCount(lengths,3,100));
        TEST_ASSERT_EQUAL_UINT32(0,completePacketCount(nullptr,3,100));

        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::NONE),
            static_cast<int>(pendingWriteExpiry(99,0,0,100,500)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::IDLE_TIMEOUT),
            static_cast<int>(pendingWriteExpiry(100,0,0,100,500)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::ABSOLUTE_TIMEOUT),
            static_cast<int>(pendingWriteExpiry(500,0,450,100,500)));

        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::NONE),
            static_cast<int>(pendingWriteExpiry(
                9700,0,0,
                PENDING_WRITE_IDLE_TIMEOUT_MS,
                PENDING_WRITE_ABSOLUTE_TIMEOUT_MS)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::NONE),
            static_cast<int>(pendingWriteExpiry(
                PENDING_WRITE_IDLE_TIMEOUT_MS - 1,0,0,
                PENDING_WRITE_IDLE_TIMEOUT_MS,
                PENDING_WRITE_ABSOLUTE_TIMEOUT_MS)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::IDLE_TIMEOUT),
            static_cast<int>(pendingWriteExpiry(
                PENDING_WRITE_IDLE_TIMEOUT_MS,0,0,
                PENDING_WRITE_IDLE_TIMEOUT_MS,
                PENDING_WRITE_ABSOLUTE_TIMEOUT_MS)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::ABSOLUTE_TIMEOUT),
            static_cast<int>(pendingWriteExpiry(
                PENDING_WRITE_ABSOLUTE_TIMEOUT_MS,
                0,
                PENDING_WRITE_ABSOLUTE_TIMEOUT_MS - 1,
                PENDING_WRITE_IDLE_TIMEOUT_MS,
                PENDING_WRITE_ABSOLUTE_TIMEOUT_MS)));

        // A concurrently published heartbeat/progress timestamp can be one
        // tick newer than the supervisor's previously sampled now value. It
        // must not underflow into an immediate multi-day timeout.
        TEST_ASSERT_FALSE(elapsedAtLeast(1000,1001,1));
        TEST_ASSERT_FALSE(elapsedAtLeast(
            999,0,TCP_STALL_REPORT_THRESHOLD_MS));
        TEST_ASSERT_TRUE(elapsedAtLeast(
            1000,0,TCP_STALL_REPORT_THRESHOLD_MS));
        TEST_ASSERT_FALSE(elapsedAtLeast(
            0x000002E7U,0xFFFFFF00U,
            TCP_STALL_REPORT_THRESHOLD_MS));
        TEST_ASSERT_TRUE(elapsedAtLeast(
            0x000002E8U,0xFFFFFF00U,
            TCP_STALL_REPORT_THRESHOLD_MS));
        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::NONE),
            static_cast<int>(pendingWriteExpiry(
                1000,999,1001,20,500)));

        TEST_ASSERT_EQUAL(
            static_cast<int>(SendAttemptClassification::PROGRESS),
            static_cast<int>(classifySendAttempt(1,0)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(SendAttemptClassification::ZERO_PROGRESS),
            static_cast<int>(classifySendAttempt(0,0)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(SendAttemptClassification::INTERRUPTED),
            static_cast<int>(classifySendAttempt(-1,EINTR)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                SendAttemptClassification::RETRYABLE_RESOURCE_PRESSURE),
            static_cast<int>(classifySendAttempt(-1,EAGAIN)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                SendAttemptClassification::RETRYABLE_RESOURCE_PRESSURE),
            static_cast<int>(classifySendAttempt(-1,EWOULDBLOCK)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                SendAttemptClassification::RETRYABLE_RESOURCE_PRESSURE),
            static_cast<int>(classifySendAttempt(-1,ENOBUFS)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                SendAttemptClassification::RETRYABLE_RESOURCE_PRESSURE),
            static_cast<int>(classifySendAttempt(-1,ENOMEM)));
        TEST_ASSERT_EQUAL(
            static_cast<int>(SendAttemptClassification::FATAL),
            static_cast<int>(classifySendAttempt(-1,ECONNRESET)));

        const std::uint32_t start = 0xFFFFFF00U;
        TEST_ASSERT_EQUAL(
            static_cast<int>(PendingWriteExpiry::IDLE_TIMEOUT),
            static_cast<int>(pendingWriteExpiry(
                start + 100U,start,start,100,500)));
    }

    void testSocketPeekLivenessPolicy()
    {
        using Network::Detail::socketPeekIndicatesAlive;
        TEST_ASSERT_TRUE(socketPeekIndicatesAlive(1,0));
        TEST_ASSERT_TRUE(socketPeekIndicatesAlive(-1,EAGAIN));
        TEST_ASSERT_TRUE(socketPeekIndicatesAlive(-1,EWOULDBLOCK));
        TEST_ASSERT_TRUE(socketPeekIndicatesAlive(-1,EINTR));
        TEST_ASSERT_TRUE(socketPeekIndicatesAlive(-1,ENOENT));
        TEST_ASSERT_FALSE(socketPeekIndicatesAlive(0,0));
        TEST_ASSERT_FALSE(socketPeekIndicatesAlive(-1,ECONNRESET));
        TEST_ASSERT_FALSE(socketPeekIndicatesAlive(-1,ENOTCONN));
    }

    void testReaderSchedulingBlocksContinuousHighPriorityBacklog()
    {
        using Can::Detail::readerPassMustBlock;
        using Can::Detail::readerMaySampleHealth;
        using Can::Detail::readerNotificationWaitMilliseconds;
        using Can::Detail::readerNeedsIdleDiagnostics;
        using Can::Detail::readerShouldContinueDrain;
        TEST_ASSERT_TRUE(readerNeedsIdleDiagnostics(0));
        TEST_ASSERT_FALSE(readerNeedsIdleDiagnostics(1));
        TEST_ASSERT_FALSE(readerNeedsIdleDiagnostics(32));
        TEST_ASSERT_FALSE(readerShouldContinueDrain(false,1,32));
        TEST_ASSERT_TRUE(readerShouldContinueDrain(true,1,32));
        TEST_ASSERT_TRUE(readerShouldContinueDrain(true,31,32));
        TEST_ASSERT_FALSE(readerShouldContinueDrain(true,32,32));
        TEST_ASSERT_FALSE(readerPassMustBlock(false,0,32));
        TEST_ASSERT_FALSE(readerPassMustBlock(false,1,32));
        TEST_ASSERT_TRUE(readerPassMustBlock(false,32,32));
        TEST_ASSERT_TRUE(readerPassMustBlock(true,0,32));
        TEST_ASSERT_FALSE(readerPassMustBlock(true,1,32));

        TEST_ASSERT_FALSE(readerMaySampleHealth(false,0,1999,2000));
        TEST_ASSERT_TRUE(readerMaySampleHealth(false,0,2000,2000));
        TEST_ASSERT_FALSE(readerMaySampleHealth(false,1,5000,2000));
        TEST_ASSERT_TRUE(readerMaySampleHealth(true,0,0,2000));
        TEST_ASSERT_FALSE(readerMaySampleHealth(true,1,5000,2000));
        TEST_ASSERT_FALSE(readerMaySampleHealth(true,32,5000,2000));

        TEST_ASSERT_EQUAL_UINT32(
            1U,readerNotificationWaitMilliseconds(false));
        TEST_ASSERT_EQUAL_UINT32(
            1U,readerNotificationWaitMilliseconds(true));
    }

    void testRawQueueDropOldestPolicyAndSyntheticStress()
    {
        using Can::Detail::RawQueueEnqueueResult;

        std::uint32_t sendCalls = 0;
        std::uint32_t dropCalls = 0;
        RawQueueEnqueueResult result =
            Can::Detail::enqueueRawWithDropOldest(
                [&sendCalls]()
                {
                    ++sendCalls;
                    return true;
                },
                [&dropCalls]()
                {
                    ++dropCalls;
                    return true;
                });
        TEST_ASSERT_EQUAL(
            static_cast<int>(RawQueueEnqueueResult::QUEUED_AFTER_RETRY),
            static_cast<int>(result));
        TEST_ASSERT_EQUAL_UINT32(1,sendCalls);
        TEST_ASSERT_EQUAL_UINT32(0,dropCalls);

        sendCalls = 0;
        dropCalls = 0;
        result = Can::Detail::enqueueRawWithDropOldest(
            [&sendCalls]()
            {
                ++sendCalls;
                return sendCalls == 2U;
            },
            [&dropCalls]()
            {
                ++dropCalls;
                return true;
            });
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                RawQueueEnqueueResult::DROPPED_OLDEST_AND_QUEUED),
            static_cast<int>(result));
        TEST_ASSERT_EQUAL_UINT32(2,sendCalls);
        TEST_ASSERT_EQUAL_UINT32(1,dropCalls);

        sendCalls = 0;
        result = Can::Detail::enqueueRawWithDropOldest(
            [&sendCalls]()
            {
                ++sendCalls;
                return false;
            },
            [](){ return false; });
        TEST_ASSERT_EQUAL(
            static_cast<int>(RawQueueEnqueueResult::FAILED_WITHOUT_DROP),
            static_cast<int>(result));
        TEST_ASSERT_EQUAL_UINT32(2,sendCalls);

        sendCalls = 0;
        result = Can::Detail::enqueueRawWithDropOldest(
            [&sendCalls]()
            {
                ++sendCalls;
                return sendCalls == 2U;
            },
            [](){ return false; });
        TEST_ASSERT_EQUAL(
            static_cast<int>(RawQueueEnqueueResult::QUEUED_AFTER_RETRY),
            static_cast<int>(result));
        TEST_ASSERT_EQUAL_UINT32(2,sendCalls);
        result = Can::Detail::enqueueRawWithDropOldest(
            [](){ return false; },
            [](){ return true; });
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                RawQueueEnqueueResult::DROPPED_OLDEST_AND_FAILED),
            static_cast<int>(result));

        constexpr std::size_t capacity = 256;
        std::deque<std::uint32_t> queue;
        std::uint32_t dropped = 0;
        std::uint32_t failed = 0;
        std::size_t highWatermark = 0;
        for (std::uint32_t sequence = 0; sequence < 100000; ++sequence)
        {
            const auto trySend = [&queue,sequence,capacity]()
            {
                if (queue.size() >= capacity)return false;
                queue.push_back(sequence);
                return true;
            };
            if (!trySend())
            {
                const RawQueueEnqueueResult stressResult =
                    Can::Detail::enqueueRawWithDropOldest(
                        trySend,
                        [&queue]()
                        {
                            if (queue.empty())return false;
                            queue.pop_front();
                            return true;
                        });
                if (stressResult ==
                    RawQueueEnqueueResult::DROPPED_OLDEST_AND_QUEUED)
                    ++dropped;
                else if (stressResult !=
                         RawQueueEnqueueResult::QUEUED_AFTER_RETRY)
                    ++failed;
            }
            if ((sequence & 1U) == 0U && !queue.empty())queue.pop_front();
            highWatermark = std::max(highWatermark,queue.size());
        }
        TEST_ASSERT_EQUAL_UINT32(0,failed);
        TEST_ASSERT_GREATER_THAN_UINT32(0,dropped);
        TEST_ASSERT_LESS_OR_EQUAL_UINT32(
            static_cast<std::uint32_t>(capacity),
            static_cast<std::uint32_t>(highWatermark));

        std::uint32_t previous = 0;
        bool first = true;
        while (!queue.empty())
        {
            const std::uint32_t current = queue.front();
            queue.pop_front();
            if (!first)TEST_ASSERT_GREATER_THAN_UINT32(previous,current);
            previous = current;
            first = false;
        }
    }

    void testSpscRawRingWrapAndCapacity()
    {
        Can::Detail::SpscRing<std::uint32_t,8> ring;
        TEST_ASSERT_EQUAL_UINT32(7,ring.usableCapacity());
        TEST_ASSERT_EQUAL_UINT32(0,ring.size());
        for (std::uint32_t value = 1; value <= 7; ++value)
            TEST_ASSERT_TRUE(ring.tryPush(value));
        TEST_ASSERT_EQUAL_UINT32(7,ring.size());
        TEST_ASSERT_FALSE(ring.tryPush(8));

        std::uint32_t value = 0;
        for (std::uint32_t expected = 1; expected <= 3; ++expected)
        {
            TEST_ASSERT_TRUE(ring.tryPop(value));
            TEST_ASSERT_EQUAL_UINT32(expected,value);
        }
        TEST_ASSERT_EQUAL_UINT32(4,ring.size());
        for (std::uint32_t next = 8; next <= 10; ++next)
            TEST_ASSERT_TRUE(ring.tryPush(next));
        TEST_ASSERT_EQUAL_UINT32(7,ring.size());

        for (std::uint32_t expected = 4; expected <= 10; ++expected)
        {
            TEST_ASSERT_TRUE(ring.tryPop(value));
            TEST_ASSERT_EQUAL_UINT32(expected,value);
        }
        TEST_ASSERT_FALSE(ring.tryPop(value));
        TEST_ASSERT_EQUAL_UINT32(0,ring.size());
    }

    void testProductionWriterFaultsGenerationAndDeadlines()
    {
        using namespace Network::Detail;
        ProductionWriter writer(5,20,30);
        TEST_ASSERT_TRUE(writer.begin(10,7,3,100));
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::ATTEMPT),
            static_cast<int>(writer.prepare(100,7,3,true).action));

        WriterDecision result = writer.recordSendResult(3,0,100);
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::PROGRESS),
            static_cast<int>(result.action));
        TEST_ASSERT_EQUAL_UINT32(3,writer.offset());
        result = writer.recordSendResult(-1,EINTR,101);
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::RETRY),
            static_cast<int>(result.action));
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::WAIT),
            static_cast<int>(writer.prepare(105,7,3,true).action));
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::ATTEMPT),
            static_cast<int>(writer.prepare(106,7,3,true).action));

        result = writer.prepare(106,8,3,true);
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterCloseReason::SOCKET_CHANGED),
            static_cast<int>(result.closeReason));
        result = writer.prepare(106,7,4,true);
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterCloseReason::SESSION_CHANGED),
            static_cast<int>(result.closeReason));

        writer.reset();
        TEST_ASSERT_TRUE(writer.begin(10,7,3,0));
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterCloseReason::IDLE_TIMEOUT),
            static_cast<int>(writer.prepare(20,7,3,true).closeReason));
        writer.reset();
        TEST_ASSERT_TRUE(writer.begin(10,7,3,0));
        writer.recordSendResult(1,0,19);
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterCloseReason::ABSOLUTE_TIMEOUT),
            static_cast<int>(writer.prepare(30,7,3,true).closeReason));

        const std::uint32_t wrappedStart = 0xFFFFFFF0U;
        writer.reset();
        TEST_ASSERT_TRUE(writer.begin(10,7,3,wrappedStart));
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterCloseReason::IDLE_TIMEOUT),
            static_cast<int>(
                writer.prepare(
                    wrappedStart + 20U,7,3,true).closeReason));

        writer.reset();
        TEST_ASSERT_TRUE(writer.begin(8,7,3,0));
        result = writer.discardUnwritten(3);
        TEST_ASSERT_EQUAL_UINT32(3,writer.offset());
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::PROGRESS),
            static_cast<int>(result.action));
        result = writer.discardUnwritten(5);
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::COMPLETE),
            static_cast<int>(result.action));

        writer.reset();
        TEST_ASSERT_FALSE(writer.begin(0,7,3,0));
        TEST_ASSERT_FALSE(writer.begin(1,-1,3,0));
        TEST_ASSERT_FALSE(writer.begin(1,7,0,0));
        TEST_ASSERT_TRUE(writer.begin(8,7,3,0));
        result = writer.recordSendResult(-1,ECONNRESET,0);
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterAction::CLOSE),
            static_cast<int>(result.action));
        TEST_ASSERT_EQUAL(
            static_cast<int>(WriterCloseReason::FATAL_SEND_ERROR),
            static_cast<int>(result.closeReason));
        TEST_ASSERT_EQUAL_UINT32(0,writer.offset());
    }

    void testSupervisorSnapshotRejectsStaleShutdownClaim()
    {
        using namespace Network::Detail;
        const SupervisorSnapshot observed{true,7,3,100,120,130};
        TEST_ASSERT_TRUE(sameSupervisorSnapshot(observed,observed));

        SupervisorSnapshot changed = observed;
        changed.active = false;
        TEST_ASSERT_FALSE(sameSupervisorSnapshot(observed,changed));
        changed = observed;
        changed.socketFd = 8;
        TEST_ASSERT_FALSE(sameSupervisorSnapshot(observed,changed));
        changed = observed;
        changed.generation = 4;
        TEST_ASSERT_FALSE(sameSupervisorSnapshot(observed,changed));
        changed = observed;
        changed.startedAtMs = 101;
        TEST_ASSERT_FALSE(sameSupervisorSnapshot(observed,changed));
        changed = observed;
        changed.lastProgressAtMs = 121;
        TEST_ASSERT_FALSE(sameSupervisorSnapshot(observed,changed));
        changed = observed;
        changed.taskHeartbeatMs = 131;
        TEST_ASSERT_FALSE(sameSupervisorSnapshot(observed,changed));
    }

    void testSupervisorKeepsTenSecondBackpressureSocket()
    {
        using namespace Network::Detail;
        TEST_ASSERT_EQUAL_UINT32(
            PENDING_WRITE_IDLE_TIMEOUT_MS,
            SUPERVISOR_TASK_STALL_LIMIT_MS);
        TEST_ASSERT_FALSE(supervisorTaskStalled(10999,1000));
        TEST_ASSERT_FALSE(supervisorTaskStalled(11000,1000));
        TEST_ASSERT_TRUE(supervisorTaskStalled(21000,1000));
        TEST_ASSERT_FALSE(supervisorTaskStalled(1000,1001));
        TEST_ASSERT_FALSE(supervisorTaskStalled(4999,0xFFFFF000U));
        TEST_ASSERT_TRUE(supervisorTaskStalled(15904,0xFFFFF000U));
    }

    void testProductionWriterRandomExactBytes()
    {
        using namespace Network::Detail;
        for (std::uint32_t seed = 1; seed <= 2048; ++seed)
        {
            std::mt19937 random(seed);
            const std::size_t length =
                1U + static_cast<std::size_t>(random() % 2816U);
            std::vector<std::uint8_t> source(length);
            for (std::size_t index = 0; index < length; ++index)
                source[index] = static_cast<std::uint8_t>(
                    random() & 0xFFU);
            std::vector<std::uint8_t> sink;
            ProductionWriter writer(1,20000,30000);
            TEST_ASSERT_TRUE(writer.begin(length,11,9,0));

            std::uint32_t now = 0;
            std::size_t iterations = 0;
            while (writer.active() && writer.offset() < writer.length())
            {
                TEST_ASSERT_LESS_THAN_UINT32(20000,iterations++);
                const WriterDecision preparation =
                    writer.prepare(now,11,9,true);
                if (preparation.action == WriterAction::WAIT)
                {
                    ++now;
                    continue;
                }
                TEST_ASSERT_EQUAL(
                    static_cast<int>(WriterAction::ATTEMPT),
                    static_cast<int>(preparation.action));

                const std::uint32_t choice = random() % 13U;
                int sent = 0;
                int sendErrno = 0;
                if (choice == 0)
                {
                    sent = -1;
                    sendErrno = EINTR;
                }
                else if (choice == 1)
                {
                    sent = -1;
                    sendErrno = EAGAIN;
                }
                else if (choice == 2)
                {
                    sent = -1;
                    sendErrno = ENOBUFS;
                }
                else if (choice == 3)
                {
                    sent = -1;
                    sendErrno = ENOMEM;
                }
                else if (choice == 4)
                {
                    sent = 0;
                }
                else
                {
                    const std::size_t count = std::min<std::size_t>(
                        writer.length() - writer.offset(),
                        1U + static_cast<std::size_t>(random() % 97U));
                    sink.insert(
                        sink.end(),
                        source.begin() +
                            static_cast<std::ptrdiff_t>(writer.offset()),
                        source.begin() +
                            static_cast<std::ptrdiff_t>(
                                writer.offset() + count));
                    sent = static_cast<int>(count);
                }
                const WriterDecision result =
                    writer.recordSendResult(sent,sendErrno,now);
                TEST_ASSERT_NOT_EQUAL(
                    static_cast<int>(WriterAction::CLOSE),
                    static_cast<int>(result.action));
                if (result.action == WriterAction::COMPLETE)break;
                ++now;
            }
            TEST_ASSERT_EQUAL_UINT32(length,writer.offset());
            TEST_ASSERT_EQUAL_UINT32(length,sink.size());
            TEST_ASSERT_EQUAL_UINT8_ARRAY(
                source.data(),sink.data(),source.size());
        }
    }

    void testTxDeduplicationReconnectReplayConflictAndCapacity()
    {
        using Deduplicator = Can::TxDeduplicator<2>;
        Deduplicator deduplicator;
        Can::TxRequest first;
        first.requestId = 41;
        first.sessionGeneration = 7;
        first.frame.bus = 0;
        first.frame.id = 0x123;
        first.frame.dlc = 1;
        first.frame.data[0] = 0xA5;

        Deduplicator::Decision decision = deduplicator.accept(first);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Deduplicator::Action::RESERVED),
            static_cast<int>(decision.action));
        TEST_ASSERT_EQUAL_UINT32(1,deduplicator.usedCount());
        TEST_ASSERT_EQUAL_UINT32(1,deduplicator.pendingCount());

        Can::TxRequest reconnected = first;
        reconnected.sessionGeneration = 8;
        decision = deduplicator.accept(reconnected);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Deduplicator::Action::DUPLICATE_PENDING),
            static_cast<int>(decision.action));

        Can::TxOutcome sent;
        sent.status = CorsaCanProtocol::TxStatus::SENT;
        sent.txBuffer = 2;
        sent.timestampUs = 0x0102030405060708ULL;
        std::uint32_t replyGeneration = 0;
        TEST_ASSERT_TRUE(deduplicator.complete(
            first,sent,replyGeneration));
        TEST_ASSERT_EQUAL_UINT32(8,replyGeneration);
        TEST_ASSERT_EQUAL_UINT32(0,deduplicator.pendingCount());

        decision = deduplicator.accept(reconnected);
        TEST_ASSERT_EQUAL(
            static_cast<int>(Deduplicator::Action::REPLAY_COMPLETED),
            static_cast<int>(decision.action));
        TEST_ASSERT_EQUAL(
            static_cast<int>(CorsaCanProtocol::TxStatus::SENT),
            static_cast<int>(decision.replayOutcome.status));
        TEST_ASSERT_EQUAL_UINT8(2,decision.replayOutcome.txBuffer);
        TEST_ASSERT_EQUAL_UINT64(
            sent.timestampUs,decision.replayOutcome.timestampUs);

        std::array<Can::TxRequest,5> conflicts = {
            first,first,first,first,first};
        conflicts[0].frame.bus = 1;
        conflicts[1].frame.flags = CorsaCanProtocol::FLAG_EXTENDED;
        conflicts[2].frame.dlc = 2;
        conflicts[3].frame.id = 0x124;
        conflicts[4].frame.data[7] = 0x5A;
        for (const Can::TxRequest& conflict : conflicts)
        {
            decision = deduplicator.accept(conflict);
            TEST_ASSERT_EQUAL(
                static_cast<int>(Deduplicator::Action::CONFLICT),
                static_cast<int>(decision.action));
        }

        Can::TxRequest second = first;
        second.requestId = 42;
        second.sessionGeneration = 9;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Deduplicator::Action::RESERVED),
            static_cast<int>(deduplicator.accept(second).action));

        // Completed entry 41 is evictable; pending entry 42 is not.
        Can::TxRequest third = first;
        third.requestId = 43;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Deduplicator::Action::RESERVED),
            static_cast<int>(deduplicator.accept(third).action));
        Can::TxRequest fourth = first;
        fourth.requestId = 44;
        TEST_ASSERT_EQUAL(
            static_cast<int>(Deduplicator::Action::FULL),
            static_cast<int>(deduplicator.accept(fourth).action));
    }

    void testGvretGoldenVectorsAndHostFrameValidation()
    {
        for (std::uint32_t index = 0; index < 100; ++index)
        {
            Can::Frame source;
            source.bus = static_cast<std::uint8_t>(index & 1U);
            source.flags = (index & 1U) != 0U
                ? CorsaCanProtocol::FLAG_EXTENDED : 0U;
            source.id = (source.flags & CorsaCanProtocol::FLAG_EXTENDED)
                ? 0x10000U + index
                : index;
            source.dlc = static_cast<std::uint8_t>(index % 9U);
            source.timestampUs = 0x10203040U + index;
            for (std::size_t byte = 0; byte < source.dlc; ++byte)
                source.data[byte] = static_cast<std::uint8_t>(
                    index + byte);

            std::array<std::uint8_t,32> devicePacket{};
            const std::size_t deviceLength =
                Diagnostics::Gvret::encodeDeviceFrame(
                    source,
                    static_cast<std::uint32_t>(source.timestampUs),
                    devicePacket.data(),
                    devicePacket.size());
            TEST_ASSERT_EQUAL_UINT32(12U + source.dlc,deviceLength);
            TEST_ASSERT_EQUAL_HEX8(
                static_cast<std::uint8_t>(0xF1U),devicePacket[0]);
            TEST_ASSERT_EQUAL_HEX8(0x00,devicePacket[1]);
            TEST_ASSERT_EQUAL_HEX8(source.dlc,devicePacket[10] & 0x0F);
            TEST_ASSERT_EQUAL_HEX8(source.bus,devicePacket[10] >> 4);
            TEST_ASSERT_EQUAL_HEX8(0,devicePacket[deviceLength - 1]);

            std::array<std::uint8_t,24> hostPayload{};
            std::uint32_t rawId = source.id;
            if ((source.flags &
                 CorsaCanProtocol::FLAG_EXTENDED) != 0U)
                rawId |= 0x80000000UL;
            hostPayload[0] = static_cast<std::uint8_t>(rawId);
            hostPayload[1] = static_cast<std::uint8_t>(rawId >> 8);
            hostPayload[2] = static_cast<std::uint8_t>(rawId >> 16);
            hostPayload[3] = static_cast<std::uint8_t>(rawId >> 24);
            hostPayload[4] = source.bus;
            hostPayload[5] = source.dlc;
            for (std::size_t byte = 0; byte < source.dlc; ++byte)
                hostPayload[6 + byte] = source.data[byte];
            hostPayload[6 + source.dlc] = 0;

            std::size_t expectedLength = 0;
            TEST_ASSERT_TRUE(Diagnostics::Gvret::hostFramePayloadLength(
                hostPayload.data(),6,expectedLength));
            TEST_ASSERT_EQUAL_UINT32(7U + source.dlc,expectedLength);
            Can::Frame decoded;
            TEST_ASSERT_TRUE(Diagnostics::Gvret::decodeHostFrame(
                hostPayload.data(),expectedLength,decoded));
            TEST_ASSERT_EQUAL_UINT8(source.bus,decoded.bus);
            TEST_ASSERT_EQUAL_UINT8(source.flags,decoded.flags);
            TEST_ASSERT_EQUAL_UINT8(source.dlc,decoded.dlc);
            TEST_ASSERT_EQUAL_UINT32(source.id,decoded.id);
            if (source.dlc > 0)
                TEST_ASSERT_EQUAL_UINT8_ARRAY(
                    source.data.data(),decoded.data.data(),source.dlc);
        }

        const std::uint8_t invalidStandard[] =
            {0x00,0x08,0x00,0x00,0,0,0};
        Can::Frame decoded;
        TEST_ASSERT_FALSE(Diagnostics::Gvret::decodeHostFrame(
            invalidStandard,sizeof(invalidStandard),decoded));
        const std::uint8_t invalidExtended[] =
            {0x00,0x00,0x00,0xC0,0,0,0};
        TEST_ASSERT_FALSE(Diagnostics::Gvret::decodeHostFrame(
            invalidExtended,sizeof(invalidExtended),decoded));
        const std::uint8_t invalidBus[] =
            {0,0,0,0,2,0,0};
        TEST_ASSERT_FALSE(Diagnostics::Gvret::decodeHostFrame(
            invalidBus,sizeof(invalidBus),decoded));
        const std::uint8_t invalidDlc[] =
            {0,0,0,0,0,9,0};
        TEST_ASSERT_FALSE(Diagnostics::Gvret::decodeHostFrame(
            invalidDlc,sizeof(invalidDlc),decoded));

        Can::Frame rtr;
        rtr.id = 0x123;
        rtr.flags = CorsaCanProtocol::FLAG_RTR;
        rtr.dlc = 4;
        std::array<std::uint8_t,32> output{};
        TEST_ASSERT_EQUAL_UINT32(
            0,
            Diagnostics::Gvret::encodeDeviceFrame(
                rtr,0,output.data(),output.size()));
    }

    void testElmObdSingleAndIsoTpMultiFrameContracts()
    {
        const std::uint8_t modeOneRequest[] = {0x01,0x0C};
        Can::Frame requestFrame;
        TEST_ASSERT_TRUE(Diagnostics::Elm::buildSingleFrameRequest(
            modeOneRequest,sizeof(modeOneRequest),0x7E0,requestFrame));
        TEST_ASSERT_EQUAL_UINT8(0,requestFrame.bus);
        TEST_ASSERT_EQUAL_UINT32(0x7E0,requestFrame.id);
        TEST_ASSERT_EQUAL_UINT8(8,requestFrame.dlc);
        TEST_ASSERT_EQUAL_HEX8(2,requestFrame.data[0]);
        TEST_ASSERT_EQUAL_HEX8(0x01,requestFrame.data[1]);
        TEST_ASSERT_EQUAL_HEX8(0x0C,requestFrame.data[2]);
        TEST_ASSERT_FALSE(Diagnostics::Elm::buildSingleFrameRequest(
            nullptr,2,0x7E0,requestFrame));
        TEST_ASSERT_FALSE(Diagnostics::Elm::buildSingleFrameRequest(
            modeOneRequest,0,0x7E0,requestFrame));
        TEST_ASSERT_FALSE(Diagnostics::Elm::buildSingleFrameRequest(
            modeOneRequest,2,0x800,requestFrame));

        TEST_ASSERT_TRUE(Diagnostics::Elm::responseIdAccepted(
            0x7E0,true,false,0x7E8,0x7E8));
        TEST_ASSERT_TRUE(Diagnostics::Elm::responseIdAccepted(
            0x7E0,true,false,0x7E8,0x643));
        TEST_ASSERT_FALSE(Diagnostics::Elm::responseIdAccepted(
            0x7E0,true,true,0x7E8,0x643));
        TEST_ASSERT_TRUE(Diagnostics::Elm::responseIdAccepted(
            0x7E0,false,false,0,0x7EF));
        TEST_ASSERT_FALSE(Diagnostics::Elm::responseIdAccepted(
            0x7E0,false,false,0,0x700));

        Diagnostics::Elm::IsoTpAssembler assembler;
        Can::Frame single;
        single.bus = 0;
        single.id = 0x7E8;
        single.dlc = 8;
        single.data = {4,0x41,0x0C,0x1A,0xF8,0,0,0};
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                Diagnostics::Elm::IsoTpAssembler::Result::COMPLETE),
            static_cast<int>(assembler.consume(
                single,modeOneRequest,sizeof(modeOneRequest))));
        TEST_ASSERT_EQUAL_UINT32(4,assembler.payloadLength());
        const std::uint8_t expectedSingle[] = {0x41,0x0C,0x1A,0xF8};
        TEST_ASSERT_EQUAL_UINT8_ARRAY(
            expectedSingle,assembler.payload(),sizeof(expectedSingle));

        single.data = {3,0x42,0x0C,0,0,0,0,0};
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                Diagnostics::Elm::IsoTpAssembler::Result::IGNORED),
            static_cast<int>(assembler.consume(
                single,modeOneRequest,sizeof(modeOneRequest))));

        const std::uint8_t modeNineRequest[] = {0x09,0x02};
        Can::Frame first;
        first.bus = 0;
        first.id = 0x7E8;
        first.dlc = 8;
        first.data = {0x10,0x0A,0x49,0x02,0x01,'A','B','C'};
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                Diagnostics::Elm::IsoTpAssembler::Result::NEED_FLOW_CONTROL),
            static_cast<int>(assembler.consume(
                first,modeNineRequest,sizeof(modeNineRequest))));
        TEST_ASSERT_EQUAL_UINT32(0x7E8,assembler.responseId());

        Can::Frame consecutive;
        consecutive.bus = 0;
        consecutive.id = 0x7E8;
        consecutive.dlc = 8;
        consecutive.data = {0x21,'D','E','F','G',0,0,0};
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                Diagnostics::Elm::IsoTpAssembler::Result::COMPLETE),
            static_cast<int>(assembler.consume(
                consecutive,modeNineRequest,sizeof(modeNineRequest))));
        const std::uint8_t expectedMulti[] =
            {0x49,0x02,0x01,'A','B','C','D','E','F','G'};
        TEST_ASSERT_EQUAL_UINT32(
            sizeof(expectedMulti),assembler.payloadLength());
        TEST_ASSERT_EQUAL_UINT8_ARRAY(
            expectedMulti,assembler.payload(),sizeof(expectedMulti));

        assembler.reset();
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                Diagnostics::Elm::IsoTpAssembler::Result::NEED_FLOW_CONTROL),
            static_cast<int>(assembler.consume(
                first,modeNineRequest,sizeof(modeNineRequest))));
        consecutive.data[0] = 0x22;
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                Diagnostics::Elm::IsoTpAssembler::Result::PROTOCOL_ERROR),
            static_cast<int>(assembler.consume(
                consecutive,modeNineRequest,sizeof(modeNineRequest))));

        Can::Frame oversized = first;
        oversized.data[0] = 0x10;
        oversized.data[1] =
            static_cast<std::uint8_t>(Diagnostics::Elm::MAX_PAYLOAD + 1);
        TEST_ASSERT_EQUAL(
            static_cast<int>(
                Diagnostics::Elm::IsoTpAssembler::Result::PROTOCOL_ERROR),
            static_cast<int>(assembler.consume(
                oversized,modeNineRequest,sizeof(modeNineRequest))));

        const std::uint8_t negative[] = {0x7F,0x01,0x12};
        TEST_ASSERT_TRUE(Diagnostics::Elm::payloadMatches(
            negative,sizeof(negative),
            modeOneRequest,sizeof(modeOneRequest)));
    }

    void testAtomicRawGoldenVectorAndTxRequest()
    {
        Can::Frame frame;
        frame.bus = 1;
        frame.flags = CorsaCanProtocol::FLAG_EXTENDED;
        frame.dlc = 8;
        frame.id = 0x001ABCDE;
        frame.timestampUs = 0x0102030405060708ULL;
        frame.sequence = 0x11223344U;
        for (std::uint8_t index = 0; index < 8; ++index)frame.data[index] = index;

        std::vector<std::uint8_t> value;
        TEST_ASSERT_TRUE(Protocol::encodeRawCanValue(frame,value));
        const std::uint8_t expected[] =
        {
            0x01,0x01,0x01,0x08,0xDE,0xBC,0x1A,0x00,
            0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,
            0x44,0x33,0x22,0x11,0x00,0x01,0x02,0x03,
            0x04,0x05,0x06,0x07
        };
        TEST_ASSERT_EQUAL_UINT32(sizeof(expected),value.size());
        TEST_ASSERT_EQUAL_UINT8_ARRAY(expected,value.data(),sizeof(expected));

        std::vector<std::uint8_t> requestValue =
        {
            0x01,0x00,0x00,0x03,0xE0,0x07,0x00,0x00,
            0x78,0x56,0x34,0x12,0x02,0x01,0x0C,0x00,
            0x00,0x00,0x00,0x00
        };
        Can::TxRequest request;
        TEST_ASSERT_TRUE(Protocol::decodeTxRequestValue(requestValue,request));
        TEST_ASSERT_EQUAL_UINT32(0x7E0,request.frame.id);
        TEST_ASSERT_EQUAL_UINT32(0x12345678,request.requestId);
        TEST_ASSERT_EQUAL_UINT8(3,request.frame.dlc);
    }

    void testHealthClassificationAndRecoveryPolicy()
    {
        Can::Mcp2515InitReport report;
        report.expectedMode = 0x60;
        report.expectedCnf1 = 0x02;
        report.expectedCnf2 = 0xB9;
        report.expectedCnf3 = 0x02;

        Can::Mcp2515Health health;
        health.canstat = 0x60;
        health.canctrl = 0x67;
        health.cnf1 = 0x02;
        health.cnf2 = 0xB9;
        health.cnf3 = 0x02;
        health.caninte = 0x23;
        health.rxb0ctrl = 0x06;
        health.rxb1ctrl = 0x00;
        const Can::Mcp2515Health healthy = health;

        Can::HealthClassification state =
            Can::classifyHealth(health,report);
        TEST_ASSERT_TRUE(state.spiValid);
        TEST_ASSERT_FALSE(state.requiresRecovery);

        health.eflg = 0x40;
        state = Can::classifyHealth(health,report);
        TEST_ASSERT_TRUE(state.overflow);
        TEST_ASSERT_FALSE(state.requiresRecovery);

        health.eflg = 0;
        health.canstat = 0x00;
        state = Can::classifyHealth(health,report);
        TEST_ASSERT_TRUE(state.modeMismatch);
        TEST_ASSERT_TRUE(state.requiresRecovery);

        health.canstat = 0x60;
        health.canctrl = 0x07;
        state = Can::classifyHealth(health,report);
        TEST_ASSERT_TRUE(state.modeMismatch);
        TEST_ASSERT_TRUE(state.requiresRecovery);

        health.canctrl = 0x67;
        health.cnf2 = 0x90;
        state = Can::classifyHealth(health,report);
        TEST_ASSERT_TRUE(state.configurationMismatch);
        TEST_ASSERT_TRUE(state.requiresRecovery);
        TEST_ASSERT_FALSE(
            Can::requiresConfirmedRecovery(health,healthy,report));
        TEST_ASSERT_TRUE(
            Can::requiresConfirmedRecovery(health,health,report));

        Can::Mcp2515Health allOnes;
        allOnes.canstat = allOnes.canctrl = allOnes.tec = allOnes.rec = 0xFF;
        allOnes.cnf1 = allOnes.cnf2 = allOnes.cnf3 = 0xFF;
        allOnes.caninte = allOnes.canintf = allOnes.eflg = 0xFF;
        allOnes.rxb0ctrl = allOnes.rxb1ctrl = 0xFF;
        state = Can::classifyHealth(allOnes,report);
        TEST_ASSERT_FALSE(state.spiValid);
        TEST_ASSERT_TRUE(state.requiresRecovery);
        TEST_ASSERT_FALSE(state.overflow);
        TEST_ASSERT_FALSE(state.errorWarning);
        TEST_ASSERT_FALSE(state.errorPassive);
        TEST_ASSERT_FALSE(state.busOff);
        TEST_ASSERT_FALSE(state.modeMismatch);
        TEST_ASSERT_FALSE(state.configurationMismatch);
        TEST_ASSERT_FALSE(
            Can::requiresConfirmedRecovery(allOnes,healthy,report));
        TEST_ASSERT_TRUE(
            Can::requiresConfirmedRecovery(allOnes,allOnes,report));

        Can::Mcp2515Health allZero;
        state = Can::classifyHealth(allZero,report);
        TEST_ASSERT_FALSE(state.spiValid);
        TEST_ASSERT_TRUE(state.requiresRecovery);
    }

    void testSystemHealthTelemetryIdContract()
    {
        TEST_ASSERT_TRUE(
            TelemetryIds::isUint32(TelemetryIds::FREE_HEAP_MEMORY));
        TEST_ASSERT_TRUE(TelemetryIds::isUint32(
            TelemetryIds::MINIMUM_FREE_HEAP_MEMORY));
        TEST_ASSERT_TRUE(
            TelemetryIds::isString(TelemetryIds::FIRMWARE_BUILD_DATE));
        TEST_ASSERT_TRUE(
            TelemetryIds::isString(TelemetryIds::DEBUG_LOG));
        TEST_ASSERT_TRUE(TelemetryIds::isValidLength(
            TelemetryIds::FREE_HEAP_MEMORY,4));
        TEST_ASSERT_FALSE(TelemetryIds::isValidLength(
            TelemetryIds::FREE_HEAP_MEMORY,8));
        TEST_ASSERT_TRUE(TelemetryIds::isValidLength(
            TelemetryIds::DEBUG_LOG,200));
        TEST_ASSERT_EQUAL_HEX16(0x005D,TelemetryIds::FUEL_LEVEL_PERCENT);
        TEST_ASSERT_TRUE(TelemetryIds::isUint8(
            TelemetryIds::FUEL_LEVEL_PERCENT));
        TEST_ASSERT_TRUE(TelemetryIds::isValidLength(
            TelemetryIds::FUEL_LEVEL_PERCENT,1));
        TEST_ASSERT_FALSE(TelemetryIds::isValidLength(
            TelemetryIds::FUEL_LEVEL_PERCENT,2));
    }

    Can::Frame fuelResponse(std::uint8_t rawValue)
    {
        Can::Frame frame;
        frame.bus = 0;
        frame.id = 0x7E8;
        frame.dlc = 8;
        frame.data = {0x03U,0x41U,0x2FU,rawValue,0,0,0,0};
        return frame;
    }

    void submitFuelRequest(
        Diagnostics::FuelLevelPoller& poller,std::uint32_t nowMs)
    {
        TEST_ASSERT_TRUE(poller.requestDue(nowMs));
        poller.markRequestSubmitted(nowMs);
        poller.completeTransmit(CorsaCanProtocol::TxStatus::SENT,nowMs);
        TEST_ASSERT_TRUE(poller.waitingForResponse());
    }

    void testObdFuelLevelPollerContracts()
    {
        const std::uint8_t request[] = {0x01U,0x2FU};
        Can::Frame requestFrame;
        TEST_ASSERT_TRUE(Diagnostics::Elm::buildSingleFrameRequest(
            request,sizeof(request),0x7DFU,requestFrame));
        TEST_ASSERT_EQUAL_UINT8(0,requestFrame.bus);
        TEST_ASSERT_EQUAL_HEX32(0x7DF,requestFrame.id);
        TEST_ASSERT_EQUAL_UINT8(8,requestFrame.dlc);
        TEST_ASSERT_EQUAL_HEX8(0x02,requestFrame.data[0]);
        TEST_ASSERT_EQUAL_HEX8(0x01,requestFrame.data[1]);
        TEST_ASSERT_EQUAL_HEX8(0x2F,requestFrame.data[2]);

        Diagnostics::FuelLevelPoller firstAttempt;
        submitFuelRequest(firstAttempt,0);
        Can::Frame unrelated = fuelResponse(100);
        unrelated.data[2] = 0x2EU;
        TEST_ASSERT_FALSE(firstAttempt.acceptResponse(unrelated,10));
        TEST_ASSERT_TRUE(firstAttempt.waitingForResponse());
        TEST_ASSERT_TRUE(firstAttempt.acceptResponse(fuelResponse(128),10));
        TEST_ASSERT_EQUAL_UINT8(50,firstAttempt.fuelPercent());
        TEST_ASSERT_FALSE(firstAttempt.requestDue(10));

        Diagnostics::FuelLevelPoller retried;
        submitFuelRequest(retried,0);
        retried.update(400);
        submitFuelRequest(retried,400);
        retried.update(800);
        submitFuelRequest(retried,800);
        TEST_ASSERT_TRUE(retried.acceptResponse(fuelResponse(255),801));
        TEST_ASSERT_EQUAL_UINT8(100,retried.fuelPercent());

        Diagnostics::FuelLevelPoller realZero;
        submitFuelRequest(realZero,0);
        TEST_ASSERT_TRUE(realZero.acceptResponse(fuelResponse(0),1));
        TEST_ASSERT_EQUAL_UINT8(0,realZero.fuelPercent());
        TEST_ASSERT_FALSE(realZero.requestDue(1));

        Diagnostics::FuelLevelPoller fallback;
        for (std::uint8_t attempt = 0;
             attempt < Diagnostics::FuelLevelPoller::MAX_ATTEMPTS;
             ++attempt)
        {
            const std::uint32_t nowMs =
                static_cast<std::uint32_t>(attempt) *
                Diagnostics::FuelLevelPoller::RESPONSE_TIMEOUT_MS;
            submitFuelRequest(fallback,nowMs);
            fallback.update(
                nowMs + Diagnostics::FuelLevelPoller::RESPONSE_TIMEOUT_MS);
        }
        TEST_ASSERT_EQUAL_UINT8(0,fallback.fuelPercent());
        TEST_ASSERT_FALSE(fallback.requestDue(
            Diagnostics::FuelLevelPoller::MAX_ATTEMPTS *
            Diagnostics::FuelLevelPoller::RESPONSE_TIMEOUT_MS));
    }

    void testUsbV1CanRxRoundTripPreservesContractFields()
    {
        // This catches any encoder/decoder mutation of the on-wire CAN
        // identity, timestamp, sequence, or actual DLC-sized payload.
        Usb::Packet source;
        source.type = Usb::FrameType::CAN_RX;
        source.role = Usb::Role::CAN_HIGH;
        source.bus = 0U;
        source.flags = CorsaCanProtocol::FLAG_EXTENDED;
        source.dlc = 3U;
        source.sequence = 0x11223344U;
        source.timestampUs = 0x0102030405060708ULL;
        source.canId = 0x001ABCDEU;
        source.correlationId = 0U;
        source.payload = {0xAAU,0xBBU,0xCCU};
        source.payloadLength = 3U;

        std::array<std::uint8_t,Usb::MAX_RECORD_SIZE> encoded{};
        std::size_t encodedLength = 0U;
        TEST_ASSERT_TRUE(Usb::encode(source,encoded.data(),encoded.size(),encodedLength));
        TEST_ASSERT_EQUAL_UINT32(Usb::HEADER_SIZE + 3U + Usb::CRC_SIZE,encodedLength);

        Usb::StreamParser parser;
        Usb::Packet decoded;
        bool completed = false;
        for (std::size_t index = 0; index < encodedLength; ++index)
            completed = parser.feed(encoded[index],decoded) || completed;

        TEST_ASSERT_TRUE(completed);
        TEST_ASSERT_EQUAL_UINT8(static_cast<std::uint8_t>(Usb::FrameType::CAN_RX),
                                static_cast<std::uint8_t>(decoded.type));
        TEST_ASSERT_EQUAL_UINT8(static_cast<std::uint8_t>(Usb::Role::CAN_HIGH),
                                static_cast<std::uint8_t>(decoded.role));
        TEST_ASSERT_EQUAL_UINT8(0U,decoded.bus);
        TEST_ASSERT_EQUAL_UINT8(CorsaCanProtocol::FLAG_EXTENDED,decoded.flags);
        TEST_ASSERT_EQUAL_UINT8(3U,decoded.dlc);
        TEST_ASSERT_EQUAL_UINT32(0x11223344U,decoded.sequence);
        TEST_ASSERT_EQUAL_UINT64(0x0102030405060708ULL,decoded.timestampUs);
        TEST_ASSERT_EQUAL_UINT32(0x001ABCDEU,decoded.canId);
        const std::uint8_t expected[] = {0xAAU,0xBBU,0xCCU};
        TEST_ASSERT_EQUAL_UINT8_ARRAY(expected,decoded.payload.data(),sizeof(expected));
    }

    void testUsbV1ParserRecoversAfterNoiseAndBadCrc()
    {
        // This catches a parser that loses a valid following record after a
        // corrupt prefix or treats the byte stream as aligned packets.
        Usb::Packet source;
        source.type = Usb::FrameType::CAN_RX;
        source.role = Usb::Role::CAN_HIGH;
        source.bus = 0U;
        source.dlc = 0U;
        source.sequence = 17U;
        source.timestampUs = 1234U;
        source.canId = 0x321U;

        std::array<std::uint8_t,Usb::MAX_RECORD_SIZE> good{};
        std::size_t goodLength = 0U;
        TEST_ASSERT_TRUE(Usb::encode(source,good.data(),good.size(),goodLength));
        std::array<std::uint8_t,Usb::MAX_RECORD_SIZE> bad = good;
        bad[Usb::HEADER_SIZE - 1U] ^= 0x80U;

        Usb::StreamParser parser;
        Usb::Packet decoded;
        bool completed = false;
        const std::uint8_t noise[] = {0x00U,0x55U,0x99U};
        for (const std::uint8_t byte : noise)parser.feed(byte,decoded);
        for (std::size_t index = 0; index < goodLength; ++index)
            parser.feed(bad[index],decoded);
        for (std::size_t index = 0; index < goodLength; ++index)
            completed = parser.feed(good[index],decoded) || completed;

        TEST_ASSERT_TRUE(completed);
        TEST_ASSERT_EQUAL_UINT32(17U,decoded.sequence);
        TEST_ASSERT_EQUAL_UINT32(1U,parser.statistics().crcErrors);
        TEST_ASSERT_EQUAL_UINT32(0U,parser.statistics().framingErrors);
    }

    void testUsbV1ParserRejectsMalformedLength()
    {
        Usb::Packet source;
        source.type = Usb::FrameType::CAN_RX;
        source.role = Usb::Role::CAN_HIGH;
        source.bus = 0U;
        source.dlc = 0U;

        std::array<std::uint8_t,Usb::MAX_RECORD_SIZE> malformed{};
        std::size_t length = 0U;
        TEST_ASSERT_TRUE(Usb::encode(
            source,malformed.data(),malformed.size(),length));
        malformed[6U] = 0xFFU;
        malformed[7U] = 0xFFU;

        Usb::StreamParser parser;
        Usb::Packet decoded;
        for (std::size_t index = 0U; index < Usb::HEADER_SIZE; ++index)
            parser.feed(malformed[index],decoded);

        TEST_ASSERT_GREATER_THAN_UINT32(
            0U,parser.statistics().framingErrors);
    }

    void testUsbV1TxAuthorizationRequiresBootCapabilityAndWhitelist()
    {
        // This catches accepting an arbitrary CRC-valid USB record as CAN TX.
        Usb::TxAuthorization authorization;
        authorization.bootId = 0x0102030405060708ULL;
        authorization.capability = 0x8877665544332211ULL;

        Usb::Packet request;
        request.type = Usb::FrameType::CAN_TX_REQUEST;
        request.role = Usb::Role::HOST;
        request.bus = 0U;
        request.dlc = 2U;
        request.sequence = 9U;
        request.canId = 0x7DFU;
        request.correlationId = 0x10203040U;
        TEST_ASSERT_TRUE(Usb::setTxAuthorization(request,authorization));
        request.payload[Usb::TX_AUTHORIZATION_SIZE] = 0x01U;
        request.payload[Usb::TX_AUTHORIZATION_SIZE + 1U] = 0x0CU;
        request.payloadLength = Usb::TX_AUTHORIZATION_SIZE + 2U;

        Can::TxRequest decoded;
        TEST_ASSERT_TRUE(Usb::decodeAuthorizedTxRequest(request,authorization,decoded));
        TEST_ASSERT_EQUAL_UINT32(0x10203040U,decoded.requestId);
        TEST_ASSERT_EQUAL_UINT32(0x7DFU,decoded.frame.id);
        TEST_ASSERT_EQUAL_UINT8(2U,decoded.frame.dlc);

        request.canId = 0x123U;
        TEST_ASSERT_FALSE(Usb::decodeAuthorizedTxRequest(request,authorization,decoded));
        request.canId = 0x7DFU;
        request.payload[0] ^= 0x01U;
        TEST_ASSERT_FALSE(Usb::decodeAuthorizedTxRequest(request,authorization,decoded));
    }
}

void setUp()
{
}

void tearDown()
{
}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testBitTimingAndConfiguration);
    RUN_TEST(testReceiveExtendedRtrFrame);
    RUN_TEST(testReceiveStandardDataFrame);
    RUN_TEST(testReceiveBothBuffersSkipsSecondStatusTransaction);
    RUN_TEST(testReceiveStandardRtrFrameViaRxStatus);
    RUN_TEST(testClassicalCanDlcAboveEightIsNormalized);
    RUN_TEST(testDetailedHealthAndInitializationReport);
    RUN_TEST(testHealthSnapshotSlicesAreSingleBoundedTransactions);
    RUN_TEST(testInitializationDetectsMissingSpiResponse);
    RUN_TEST(testInitializationDetectsMisoStuckLow);
    RUN_TEST(testReceiveDetectsRxStatusSnapshotMismatch);
    RUN_TEST(testReceiveReadbackIsSampledAtConfiguredInterval);
    RUN_TEST(testRxStatusSnapshotConsistencyForAllCanFrameTypes);
    RUN_TEST(testTransmitSuccessAndAllFlags);
    RUN_TEST(testNoFreeTxBuffer);
    RUN_TEST(testQuantizedTransmitDoesNotSleepInsideSpiCriticalSection);
    RUN_TEST(testInterleavedDualBusSyntheticLoad);
    RUN_TEST(testListenOnlyRejectsTransmit);
    RUN_TEST(testTransmitSelectsThirdBufferAndEncodesExtendedFrame);
    RUN_TEST(testInvalidTransmitInputsAreRejected);
    RUN_TEST(testWriteAllHandlesPartialWrites);
    RUN_TEST(testWriteAllStopsOnTimeoutWithoutProgress);
    RUN_TEST(testWriteAllStopsAfterDisconnect);
    RUN_TEST(testWriteAllTimeoutRestartsAfterProgress);
    RUN_TEST(testWriteAllAbsoluteTimeoutCapsTrickleProgress);
    RUN_TEST(testWriteBatchPolicyLimitsLatencyAndPacketRate);
    RUN_TEST(testPipelineTaskPrioritiesProtectHardwareAndDrainTcp);
    RUN_TEST(testNetworkRestartRequiresExplicitIndependentDriverFault);
    RUN_TEST(testLifecyclePublicationOncePerConnectedGeneration);
    RUN_TEST(testPendingWriteExpiryAndPacketBoundaries);
    RUN_TEST(testSocketPeekLivenessPolicy);
    RUN_TEST(testReaderSchedulingBlocksContinuousHighPriorityBacklog);
    RUN_TEST(testRawQueueDropOldestPolicyAndSyntheticStress);
    RUN_TEST(testSpscRawRingWrapAndCapacity);
    RUN_TEST(testProductionWriterFaultsGenerationAndDeadlines);
    RUN_TEST(testSupervisorSnapshotRejectsStaleShutdownClaim);
    RUN_TEST(testSupervisorKeepsTenSecondBackpressureSocket);
    RUN_TEST(testProductionWriterRandomExactBytes);
    RUN_TEST(testTxDeduplicationReconnectReplayConflictAndCapacity);
    RUN_TEST(testGvretGoldenVectorsAndHostFrameValidation);
    RUN_TEST(testElmObdSingleAndIsoTpMultiFrameContracts);
    RUN_TEST(testAtomicRawGoldenVectorAndTxRequest);
    RUN_TEST(testHealthClassificationAndRecoveryPolicy);
    RUN_TEST(testSystemHealthTelemetryIdContract);
    RUN_TEST(testObdFuelLevelPollerContracts);
    RUN_TEST(testUsbV1CanRxRoundTripPreservesContractFields);
    RUN_TEST(testUsbV1ParserRecoversAfterNoiseAndBadCrc);
    RUN_TEST(testUsbV1ParserRejectsMalformedLength);
    RUN_TEST(testUsbV1TxAuthorizationRequiresBootCapabilityAndWhitelist);
    return UNITY_END();
}
