#include <unity.h>
#include "usb/tx_outcome_code.h"

#include "usb/usb_protocol_v2.h"

#include <array>
#include <algorithm>
#include <vector>

namespace
{
    UsbV2::CanRxRecord record()
    {
        UsbV2::CanRxRecord value;
        value.role = UsbV2::Role::CAN_HIGH;
        value.bus = 0;
        value.sequence = 0x1234;
        value.deltaTimeMs = 0x5678;
        value.canId = 0x001ABCDE;
        value.flags = UsbV2::FLAG_EXTENDED;
        value.dlc = 8;
        value.data = {0,1,2,3,4,5,6,7};
        return value;
    }

    void testExactVector()
    {
        std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> wire{};
        TEST_ASSERT_TRUE(UsbV2::encodeCanRx(record(),wire));
        const std::array<std::uint8_t,24> expected = {
            0xA6,0xA4,0x34,0x12,0x78,0x56,
            0xDE,0xBC,0x1A,0x00,0x01,0x08,
            0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
            0xAA,0xE8,0xC7,0x19};
        TEST_ASSERT_EQUAL_UINT8_ARRAY(expected.data(),wire.data(),24);
    }

    void testCanonicalRtrPayload()
    {
        auto value = record();
        value.flags = UsbV2::FLAG_RTR | UsbV2::FLAG_EXTENDED;
        value.dlc = 2;
        value.data.fill(0xFF);
        std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> wire{};
        TEST_ASSERT_TRUE(UsbV2::encodeCanRx(value,wire));
        for (std::size_t index = 12; index < 20; ++index)
            TEST_ASSERT_EQUAL_UINT8(0U,wire[index]);
    }

    void testParserResynchronizesAndRejectsCrc()
    {
        auto first = record();
        first.sequence = 1;
        auto second = record();
        second.sequence = 2;
        std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> firstWire{};
        std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> secondWire{};
        TEST_ASSERT_TRUE(UsbV2::encodeCanRx(first,firstWire));
        TEST_ASSERT_TRUE(UsbV2::encodeCanRx(second,secondWire));
        secondWire[23] ^= 0x80U;
        UsbV2::StreamParser parser(UsbV2::Role::CAN_HIGH);
        std::array<std::uint8_t,48> stream{};
        std::copy(firstWire.begin(),firstWire.end(),stream.begin());
        std::copy(secondWire.begin(),secondWire.end(),stream.begin()+24);
        UsbV2::CanRxRecord decoded;
        std::size_t count = 0;
        for (const auto byte : stream)
            if (parser.feed(byte,decoded))++count;
        TEST_ASSERT_EQUAL_UINT32(1U,count);
        TEST_ASSERT_EQUAL_UINT32(1U,parser.crcErrors());
    }

    void testSequenceAndDeltaBoundaries()
    {
        TEST_ASSERT_EQUAL(UsbV2::SequenceClass::ANCHOR,
            UsbV2::classifySequence(0,0,true));
        TEST_ASSERT_EQUAL(UsbV2::SequenceClass::FORWARD,
            UsbV2::classifySequence(0xFFFF,0,false));
        TEST_ASSERT_EQUAL(UsbV2::SequenceClass::AMBIGUOUS,
            UsbV2::classifySequence(0,0x8000,false));
        TEST_ASSERT_EQUAL_UINT16(0U,UsbV2::deltaTimeMs(0,0,true));
        TEST_ASSERT_EQUAL_UINT16(0xFFFFU,UsbV2::deltaTimeMs(0,70000,false));
    }

    void testRaw14BoundariesAndMalformedPayloads()
    {
        auto value = record();
        for (const std::uint32_t id : {0U,UsbV2::EXTENDED_ID_MAX})
        {
            value.canId=id; value.flags=UsbV2::FLAG_EXTENDED;
            std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> wire{};
            TEST_ASSERT_TRUE(UsbV2::encodeCanRx(value,wire));
        }
        for (const std::uint32_t id : {0U,UsbV2::STANDARD_ID_MAX})
        {
            value.canId=id; value.flags=0U;
            std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> wire{};
            TEST_ASSERT_TRUE(UsbV2::encodeCanRx(value,wire));
        }
        value.canId=UsbV2::STANDARD_ID_MAX+1U;
        TEST_ASSERT_FALSE(UsbV2::canRxValid(value));
        value.canId=0U; value.flags=0x04U;
        TEST_ASSERT_FALSE(UsbV2::canRxValid(value));
        value.flags=0U; value.dlc=9U;
        TEST_ASSERT_FALSE(UsbV2::canRxValid(value));

        value.dlc=2U; value.data.fill(0U); value.canId=0x123U;
        std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> wire{};
        TEST_ASSERT_TRUE(UsbV2::encodeCanRx(value,wire));
        wire[14]=0xAAU;
        const std::uint32_t tailCrc=UsbV2::crc32(wire.data(),20U);
        for (std::size_t i=0;i<4U;++i)wire[20U+i]=static_cast<std::uint8_t>(tailCrc>>(8U*i));
        UsbV2::CanRxRecord decoded{};
        TEST_ASSERT_FALSE(UsbV2::decodeCanRx(wire.data(),wire.size(),decoded));

        value.flags=UsbV2::FLAG_RTR|UsbV2::FLAG_EXTENDED;
        value.canId=0x1234U; value.data.fill(0U);
        TEST_ASSERT_TRUE(UsbV2::encodeCanRx(value,wire));
        wire[12]=1U;
        const std::uint32_t rtrCrc=UsbV2::crc32(wire.data(),20U);
        for (std::size_t i=0;i<4U;++i)wire[20U+i]=static_cast<std::uint8_t>(rtrCrc>>(8U*i));
        TEST_ASSERT_FALSE(UsbV2::decodeCanRx(wire.data(),wire.size(),decoded));
    }

    void testParserTimeoutAndCorruptionMatrix()
    {
        auto valid=record();
        valid.sequence=77U;
        std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> wire{};
        TEST_ASSERT_TRUE(UsbV2::encodeCanRx(valid,wire));
        UsbV2::StreamParser parser(UsbV2::Role::CAN_HIGH);
        UsbV2::CanRxRecord decoded{};
        for (std::size_t i=0;i<8U;++i)parser.feed(wire[i],decoded,0U);
        TEST_ASSERT_FALSE(parser.feed(wire[8U],decoded,UsbV2::INCOMPLETE_TIMEOUT_MS+1U));
        std::size_t count=0U;
        for (std::size_t i=0;i<wire.size();++i)
            if (parser.feed(wire[i],decoded,UsbV2::INCOMPLETE_TIMEOUT_MS+1U))++count;
        TEST_ASSERT_EQUAL_UINT32(1U,count);
        TEST_ASSERT_EQUAL_UINT32(1U,parser.timeoutErrors());

        std::vector<std::uint8_t> stream;
        stream.push_back(0x7FU);
        std::array<std::uint8_t,UsbV2::CAN_RX_RECORD_SIZE> bad=wire;
        bad[23]^=0x80U;
        stream.insert(stream.end(),bad.begin(),bad.end());
        stream.insert(stream.end(),wire.begin(),wire.end());
        UsbV2::StreamParser matrix(UsbV2::Role::CAN_HIGH);
        count=0U;
        for (const std::uint8_t byte : stream)
            if (matrix.feed(byte,decoded))++count;
        TEST_ASSERT_EQUAL_UINT32(1U,count);
        TEST_ASSERT_TRUE(matrix.crcErrors() >= 1U);
        TEST_ASSERT_TRUE(matrix.resyncEvents() >= 1U);
    }

    void testBusClockResetAndStrictServiceBudget()
    {
        TEST_ASSERT_EQUAL_UINT8(0xFFU,UsbV2::usbBWireBusForInternal(0U));
        TEST_ASSERT_EQUAL_UINT8(1U,UsbV2::usbBWireBusForInternal(1U));
        TEST_ASSERT_EQUAL_UINT8(2U,UsbV2::usbBWireBusForInternal(2U));
        UsbV2::BusClock clock;
        TEST_ASSERT_EQUAL_UINT16(0U,clock.next(1U,100U).sequence);
        TEST_ASSERT_EQUAL_UINT16(0U,clock.next(2U,200U).sequence);
        const auto bus1Next=clock.next(1U,105U);
        TEST_ASSERT_EQUAL_UINT16(1U,bus1Next.sequence);
        TEST_ASSERT_EQUAL_UINT16(5U,bus1Next.deltaTimeMs);
        const auto bus2Next=clock.next(2U,210U);
        TEST_ASSERT_EQUAL_UINT16(1U,bus2Next.sequence);
        TEST_ASSERT_EQUAL_UINT16(10U,bus2Next.deltaTimeMs);
        clock.reset();
        const auto reanchored=clock.next(1U,400U);
        TEST_ASSERT_EQUAL_UINT16(0U,reanchored.sequence);
        TEST_ASSERT_EQUAL_UINT16(0U,reanchored.deltaTimeMs);
        UsbV2::ServiceBudget budget;
        TEST_ASSERT_TRUE(budget.admit(1U,64U,0U));
        TEST_ASSERT_TRUE(budget.admit(2U,100U,0U));
        TEST_ASSERT_TRUE(budget.admit(3U,36U,0U));
        TEST_ASSERT_FALSE(budget.admit(4U,1U,999U));
        TEST_ASSERT_TRUE(budget.admit(5U,200U,1000U));
        TEST_ASSERT_FALSE(budget.admit(6U,1U,1000U));
    }

    void testUsbBRxRoutesBothSlowBusesAndRejectsTxBus2()
    {
        TEST_ASSERT_EQUAL_UINT8(1U,UsbV2::usbBWireBusForInternal(1U));
        TEST_ASSERT_EQUAL_UINT8(2U,UsbV2::usbBWireBusForInternal(2U));

        const UsbV2::TxAuthorization authorization={
            0x1122334455667788ULL,0x0102030405060708ULL};
        Can::Frame frame;
        frame.id=0x7DFU;
        frame.dlc=2U;
        frame.data[0]=0x01U;
        frame.data[1]=0x0CU;
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
        std::size_t length=0U;
        TEST_ASSERT_TRUE(UsbV2::encodeTxRequest(
            2U,0x10203041U,authorization,frame,wire,length));

        UsbV2::ControlRecord record;
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,record));
        Can::TxRequest request;
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::UNSUPPORTED_BUS,
            UsbV2::decodeAuthorizedTxRequest(
                record,authorization,0x02U,1U,request));
    }

    void testUsbBWritableBusesAndArbitraryCanonicalIds()
    {
        const UsbV2::TxAuthorization auth{1U,2U};
        for (std::uint8_t bus : {1U,2U})
        for (std::uint32_t id : {0U,0x255U,0x7FFU,0x1FFFFFFFU})
        {
            Can::Frame f{};
            f.id=id;
            f.flags=id>0x7FFU?UsbV2::FLAG_EXTENDED:0U;
            f.dlc=8;
            f.data={4,0xAE,1,1,1,0,0,0};
            std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
            std::size_t n=0;
            TEST_ASSERT_TRUE(UsbV2::encodeTxRequest(bus,99U,auth,f,wire,n));
            UsbV2::ControlRecord record{};
            TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),n,record));
            Can::TxRequest req{};
            TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::ACCEPTED,
                UsbV2::decodeAuthorizedTxRequest(record,auth,0x06U,bus,req));
            TEST_ASSERT_EQUAL_UINT8(bus,req.frame.bus);
            TEST_ASSERT_EQUAL_UINT32(id,req.frame.id);
            TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::UNAUTHORIZED,
                UsbV2::decodeAuthorizedTxRequest(record,{1U,3U},0x06U,bus,req));
        }
        UsbV2::TxResult result{};
        result.correlationId=42U;
        result.code=UsbV2::TxResultCode::DELIVERY_UNKNOWN;
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
        std::size_t n=0;
        TEST_ASSERT_TRUE(UsbV2::encodeTxResult(UsbV2::Role::CAN_MULTI,2U,result,wire,n));
        UsbV2::ControlRecord record{};
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),n,record));
        TEST_ASSERT_TRUE(UsbV2::decodeTxResult(record,result));
        TEST_ASSERT_EQUAL(UsbV2::TxResultCode::DELIVERY_UNKNOWN,result.code);
        TEST_ASSERT_EQUAL_UINT8(2U,record.bus);
    }

    void testUncorrelatedDiagnosticsAndTxResponseAdmission()
    {
        UsbV2::TxResult zeroResult;
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
        std::size_t length=0U;
        TEST_ASSERT_FALSE(UsbV2::encodeTxResult(
            UsbV2::Role::CAN_MULTI,1U,zeroResult,wire,length));

        UsbV2::Lifecycle diagnostic;
        diagnostic.event=UsbV2::PROTOCOL_DIAGNOSTIC_EVENT;
        diagnostic.sequence=9U;
        diagnostic.reason=static_cast<std::uint32_t>(
            UsbV2::ProtocolDiagnosticReason::PARSER_CRC);
        TEST_ASSERT_TRUE(UsbV2::encodeLifecycle(
            UsbV2::Role::CAN_MULTI,1U,diagnostic,wire,length));
        UsbV2::ControlRecord record;
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,record));
        TEST_ASSERT_EQUAL(UsbV2::ControlType::ERROR,record.type);
        TEST_ASSERT_FALSE(UsbV2::decodeTxResult(record,zeroResult));

        UsbV2::ControlStreamParser parser;
        for (std::size_t index=0U;index<4U;++index)
            TEST_ASSERT_FALSE(parser.feed(wire[index],record,0U));
        TEST_ASSERT_TRUE(parser.expire(UsbV2::INCOMPLETE_TIMEOUT_MS+1U));
        TEST_ASSERT_EQUAL_UINT32(1U,parser.statistics().timeoutErrors);
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> badCrc=wire;
        badCrc[length-1U]^=0x80U;
        for (std::size_t index=0U;index<length;++index)
            TEST_ASSERT_FALSE(parser.feed(badCrc[index],record,300U));
        TEST_ASSERT_TRUE(parser.statistics().crcErrors>=1U);

        UsbV2::TxResponseCredits credits;
        for (std::uint32_t id=1U;id<=UsbV2::TX_RESPONSE_CREDIT_WINDOW;++id)
            TEST_ASSERT_EQUAL(UsbV2::TxResponseReservation::RESERVED,
                credits.reserve(id));
        TEST_ASSERT_TRUE(credits.full());
        TEST_ASSERT_EQUAL(UsbV2::TxResponseReservation::FULL,
            credits.reserve(0xFFFFFFFFU));
        TEST_ASSERT_TRUE(credits.markQueued(1U));
        TEST_ASSERT_TRUE(credits.releaseQueued(1U));
        TEST_ASSERT_EQUAL(UsbV2::TxResponseReservation::RESERVED,
            credits.reserve(0xFFFFFFFFU));

        UsbV2::TxRequestRateLimiter rate;
        for (std::size_t count=0U;
             count<UsbV2::TX_REQUEST_MAX_PER_WINDOW;++count)
            TEST_ASSERT_TRUE(rate.admit(0U));
        TEST_ASSERT_FALSE(rate.admit(999U));
        TEST_ASSERT_TRUE(rate.admit(1000U));

        UsbV2::ServiceBudget budget;
        bool charged=false;
        TEST_ASSERT_TRUE(UsbV2::admitControlOnce(budget,charged,
            static_cast<std::uint8_t>(UsbV2::ControlType::TX_RESULT),
            UsbV2::TX_RESULT_WIRE_SIZE,0U));
        TEST_ASSERT_EQUAL_UINT32(172U,budget.tokens());
        TEST_ASSERT_TRUE(UsbV2::admitControlOnce(budget,charged,
            static_cast<std::uint8_t>(UsbV2::ControlType::TX_RESULT),
            UsbV2::TX_RESULT_WIRE_SIZE,999U));
        TEST_ASSERT_EQUAL_UINT32(172U,budget.tokens());
    }
}

void testAuditNestedPayloadAndSessionGeneration()
{
    const std::uint64_t epochs[] = {0U,1U,0x100000001ULL,0xFFFFFFFFFFFFFFFFULL};
    for (const auto epoch : epochs)
    {
        const UsbV2::TxAuthorization auth{epoch,0x1234U};
        Can::Frame frame;
        frame.id=0x7DFU;frame.dlc=8U;
        frame.data={{0xA7,0xE0,0,0,0,0x2E,0x1A,0x58}};
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> bytes{};
        std::size_t length=0U;
        TEST_ASSERT_TRUE(UsbV2::encodeTxRequest(0U,17U,auth,frame,bytes,length));
        UsbV2::ControlStreamParser parser;
        UsbV2::ControlRecord decoded;
        unsigned emitted=0U;
        for (std::size_t i=0;i<length;++i)
        {
            if (!parser.feed(bytes[i],decoded,static_cast<std::uint32_t>(i)))continue;
            ++emitted;
            TEST_ASSERT_EQUAL_UINT32(length-1U,i);
            TEST_ASSERT_EQUAL_INT(static_cast<int>(UsbV2::ControlType::TX_REQUEST),static_cast<int>(decoded.type));
        }
        TEST_ASSERT_EQUAL_UINT32(1U,emitted);
        Can::TxRequest request;
        TEST_ASSERT_EQUAL_INT(static_cast<int>(UsbV2::TxRequestValidation::ACCEPTED),
            static_cast<int>(UsbV2::decodeAuthorizedTxRequest(decoded,auth,1U,0U,request)));
        TEST_ASSERT_NOT_EQUAL(0U,request.sessionGeneration);
        TEST_ASSERT_EQUAL_UINT32(UsbV2::sessionGeneration(epoch),request.sessionGeneration);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(frame.data.data(),request.frame.data.data(),8U);
        TEST_ASSERT_EQUAL_UINT32(0U,parser.statistics().noiseBytes);
    }
}

void testAuditDeliveryUnknownWireContract()
{
    Can::TxOutcome outcome;
    outcome.status=CorsaCanProtocol::TxStatus::SENT;
    outcome.delivery=Can::TxDelivery::UNKNOWN;
    TEST_ASSERT_EQUAL_INT(7,static_cast<int>(UsbV2::txResultCode(outcome)));
    UsbV2::TxResult result;
    result.correlationId=4U;result.code=UsbV2::txResultCode(outcome);
    result.canId=0x7DFU;
    std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> bytes{};
    std::size_t length=0U;
    TEST_ASSERT_TRUE(UsbV2::encodeTxResult(UsbV2::Role::CAN_HIGH,0U,result,bytes,length));
    UsbV2::ControlRecord control;
    TEST_ASSERT_TRUE(UsbV2::decodeControl(bytes.data(),length,control));
    UsbV2::TxResult decoded;
    TEST_ASSERT_TRUE(UsbV2::decodeTxResult(control,decoded));
    TEST_ASSERT_EQUAL_INT(7,static_cast<int>(decoded.code));
    outcome.delivery=Can::TxDelivery::SENT;
    TEST_ASSERT_EQUAL_INT(0,static_cast<int>(UsbV2::txResultCode(outcome)));
    outcome.delivery=Can::TxDelivery::NOT_SENT;
    TEST_ASSERT_EQUAL_INT(5,static_cast<int>(UsbV2::txResultCode(outcome)));
}

void setUp() {}
void tearDown() {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testExactVector);
    RUN_TEST(testCanonicalRtrPayload);
    RUN_TEST(testParserResynchronizesAndRejectsCrc);
    RUN_TEST(testSequenceAndDeltaBoundaries);
    RUN_TEST(testRaw14BoundariesAndMalformedPayloads);
    RUN_TEST(testParserTimeoutAndCorruptionMatrix);
    RUN_TEST(testBusClockResetAndStrictServiceBudget);
    RUN_TEST(testUsbBRxRoutesBothSlowBusesAndRejectsTxBus2);
    RUN_TEST(testUsbBWritableBusesAndArbitraryCanonicalIds);
    RUN_TEST(testUncorrelatedDiagnosticsAndTxResponseAdmission);
    RUN_TEST(testAuditNestedPayloadAndSessionGeneration);
    RUN_TEST(testAuditDeliveryUnknownWireContract);
    return UNITY_END();
}
