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

    void testHelloExactVectorAndAllServicePayloads()
    {
        UsbV2::Hello hello;
        hello.role=UsbV2::Role::CAN_HIGH;
        hello.capabilities=UsbV2::CAP_CAN_RX|UsbV2::CAP_HEALTH|
            UsbV2::CAP_LIFECYCLE|UsbV2::CAP_TX_FLOW_CONTROL|
            UsbV2::CAP_TX_BUS0;
        hello.authorization={0x1122334455667788ULL,0x0102030405060708ULL};
        hello.hardwareId=0x8877665544332211ULL;
        hello.availableBusMask=0x01U;
        hello.busCount=1U;
        hello.buses[0]={0U,500000U};
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
        std::size_t length=0U;
        TEST_ASSERT_TRUE(UsbV2::encodeHello(hello,wire,length));
        const std::array<std::uint8_t,45> expected={
            0xA7,0x94,0x25,0x00,0x0F,0x01,0x00,0x00,
            0x88,0x77,0x66,0x55,0x44,0x33,0x22,0x11,
            0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,
            0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,
            0x01,0x01,0xC8,0x00,0x00,0x20,0xA1,0x07,0x00,
            0xE3,0xD9,0xA3,0x62};
        TEST_ASSERT_EQUAL_UINT32(expected.size(),length);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(expected.data(),wire.data(),expected.size());
        UsbV2::ControlRecord control;
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,control));
        UsbV2::Hello decodedHello;
        TEST_ASSERT_TRUE(UsbV2::decodeHello(control,decodedHello));
        TEST_ASSERT_EQUAL_UINT64(hello.authorization.bootEpoch,
            decodedHello.authorization.bootEpoch);
        TEST_ASSERT_EQUAL_UINT32(500000U,decodedHello.buses[0].bitrate);

        UsbV2::Health health;
        health.stateFlags=0xA5U;
        health.mcpOverflow=1U;
        health.recoveries=12U;
        TEST_ASSERT_TRUE(UsbV2::encodeHealth(
            UsbV2::Role::CAN_HIGH,0U,health,wire,length));
        TEST_ASSERT_EQUAL_UINT32(92U,length);
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,control));
        UsbV2::Health decodedHealth;
        TEST_ASSERT_TRUE(UsbV2::decodeHealth(control,decodedHealth));
        TEST_ASSERT_EQUAL_UINT8(0xA5U,decodedHealth.stateFlags);
        TEST_ASSERT_EQUAL_UINT32(12U,decodedHealth.recoveries);
        control.payload[2]=1U;
        TEST_ASSERT_FALSE(UsbV2::decodeHealth(control,decodedHealth));

        UsbV2::TxResult result;
        result.correlationId=0xAABBCCDDU;
        result.code=UsbV2::TxResultCode::SENT;
        result.txBuffer=2U;
        result.canId=0x7DFU;
        result.timestampUs=0x0102030405060708ULL;
        TEST_ASSERT_TRUE(UsbV2::encodeTxResult(
            UsbV2::Role::CAN_HIGH,0U,result,wire,length));
        TEST_ASSERT_EQUAL_UINT32(28U,length);
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,control));
        UsbV2::TxResult decodedResult;
        TEST_ASSERT_TRUE(UsbV2::decodeTxResult(control,decodedResult));
        TEST_ASSERT_EQUAL_UINT32(result.correlationId,decodedResult.correlationId);
        TEST_ASSERT_EQUAL_UINT64(result.timestampUs,decodedResult.timestampUs);
        control.payload[6]=1U;
        TEST_ASSERT_FALSE(UsbV2::decodeTxResult(control,decodedResult));

        UsbV2::Lifecycle lifecycle;
        lifecycle.event=4U;
        lifecycle.stateFlags=3U;
        lifecycle.sequence=9U;
        lifecycle.reason=0x11223344U;
        lifecycle.timestampUs=10U;
        TEST_ASSERT_TRUE(UsbV2::encodeLifecycle(
            UsbV2::Role::CAN_HIGH,0U,lifecycle,wire,length));
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,control));
        UsbV2::Lifecycle decodedLifecycle;
        TEST_ASSERT_TRUE(UsbV2::decodeLifecycle(control,decodedLifecycle));
        TEST_ASSERT_EQUAL_UINT32(lifecycle.reason,decodedLifecycle.reason);
        control.payload[2]=1U;
        TEST_ASSERT_FALSE(UsbV2::decodeLifecycle(control,decodedLifecycle));
    }

    void testControlParserSessionAndRouteAuthorization()
    {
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
            1U,0x10203040U,authorization,frame,wire,length));
        TEST_ASSERT_EQUAL_UINT32(42U,length);

        UsbV2::ControlStreamParser parser;
        UsbV2::ControlRecord record;
        for (std::size_t i=0U;i<8U;++i)
            TEST_ASSERT_FALSE(parser.feed(wire[i],record,0U));
        std::size_t decoded=0U;
        for (std::size_t i=0U;i<length;++i)
            if (parser.feed(wire[i],record,UsbV2::INCOMPLETE_TIMEOUT_MS+1U))
                ++decoded;
        TEST_ASSERT_EQUAL_UINT32(1U,decoded);
        TEST_ASSERT_EQUAL_UINT32(1U,parser.statistics().timeoutErrors);
        Can::TxRequest request;
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::ACCEPTED,
            UsbV2::decodeAuthorizedTxRequest(
                record,authorization,0x02U,1U,request));
        TEST_ASSERT_EQUAL_UINT8(1U,request.frame.bus);
        TEST_ASSERT_EQUAL_UINT32(0x7DFU,request.frame.id);

        UsbV2::TxAuthorization stale=authorization;
        ++stale.sessionToken;
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::UNAUTHORIZED,
            UsbV2::decodeAuthorizedTxRequest(record,stale,0x02U,1U,request));
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::UNSUPPORTED_BUS,
            UsbV2::decodeAuthorizedTxRequest(record,authorization,0x01U,1U,request));
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> bus2Wire{};
        std::size_t bus2Length=0U;
        TEST_ASSERT_TRUE(UsbV2::encodeTxRequest(
            2U,0x10203041U,authorization,frame,bus2Wire,bus2Length));
        UsbV2::ControlRecord bus2Request;
        TEST_ASSERT_TRUE(UsbV2::decodeControl(
            bus2Wire.data(),bus2Length,bus2Request));
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::UNSUPPORTED_BUS,
            UsbV2::decodeAuthorizedTxRequest(
                bus2Request,authorization,0x02U,1U,request));
        record.payload[20]=0x23U;
        record.payload[21]=0x01U;
        record.payload[22]=0U;
        record.payload[23]=0U;
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::NOT_WHITELISTED,
            UsbV2::decodeAuthorizedTxRequest(record,authorization,0x02U,1U,request));
        record.payload[20]=0xDFU;
        record.payload[21]=0x07U;
        record.payload[24]=0U;
        record.payload[25]=2U;
        record.payload[28]=0xFFU;
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::INVALID_REQUEST,
            UsbV2::decodeAuthorizedTxRequest(record,authorization,0x02U,1U,request));
    }

    void testUncorrelatedDiagnosticsAndTxResponseAdmission()
    {
        UsbV2::TxResult zeroResult;
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> wire{};
        std::size_t length=0U;
        TEST_ASSERT_FALSE(UsbV2::encodeTxResult(
            UsbV2::Role::CAN_HIGH,0U,zeroResult,wire,length));

        UsbV2::ControlRecord malformed;
        malformed.type=UsbV2::ControlType::TX_REQUEST;
        malformed.role=UsbV2::Role::HOST;
        malformed.bus=0U;
        malformed.payloadLength=34U;
        TEST_ASSERT_TRUE(UsbV2::encodeControl(malformed,wire,length));
        UsbV2::ControlRecord decoded;
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,decoded));
        Can::TxRequest request;
        const UsbV2::TxAuthorization authorization={1U,2U};
        TEST_ASSERT_EQUAL(UsbV2::TxRequestValidation::INVALID_REQUEST,
            UsbV2::decodeAuthorizedTxRequest(
                decoded,authorization,0x01U,0U,request));

        UsbV2::Lifecycle diagnostic;
        diagnostic.event=UsbV2::PROTOCOL_DIAGNOSTIC_EVENT;
        diagnostic.sequence=7U;
        diagnostic.reason=static_cast<std::uint32_t>(
            UsbV2::ProtocolDiagnosticReason::ZERO_CORRELATION);
        TEST_ASSERT_TRUE(UsbV2::encodeLifecycle(
            UsbV2::Role::CAN_HIGH,0U,diagnostic,wire,length));
        TEST_ASSERT_TRUE(UsbV2::decodeControl(wire.data(),length,decoded));
        TEST_ASSERT_EQUAL(UsbV2::ControlType::ERROR,decoded.type);
        TEST_ASSERT_FALSE(UsbV2::decodeTxResult(decoded,zeroResult));
        UsbV2::Lifecycle decodedDiagnostic;
        TEST_ASSERT_TRUE(UsbV2::decodeLifecycle(decoded,decodedDiagnostic));
        TEST_ASSERT_EQUAL_UINT32(7U,decodedDiagnostic.sequence);

        UsbV2::ControlStreamParser parser;
        for (std::size_t index=0U;index<4U;++index)
            TEST_ASSERT_FALSE(parser.feed(wire[index],decoded,0U));
        TEST_ASSERT_TRUE(parser.expire(UsbV2::INCOMPLETE_TIMEOUT_MS+1U));
        TEST_ASSERT_EQUAL_UINT32(1U,parser.statistics().timeoutErrors);
        std::array<std::uint8_t,UsbV2::CONTROL_MAX_RECORD_SIZE> badCrc=wire;
        badCrc[length-1U]^=0x80U;
        for (std::size_t index=0U;index<length;++index)
            TEST_ASSERT_FALSE(parser.feed(badCrc[index],decoded,300U));
        TEST_ASSERT_TRUE(parser.statistics().crcErrors>=1U);

        UsbV2::TxResponseCredits credits;
        for (std::uint32_t id=1U;id<=UsbV2::TX_RESPONSE_CREDIT_WINDOW;++id)
            TEST_ASSERT_EQUAL(UsbV2::TxResponseReservation::RESERVED,
                credits.reserve(id));
        TEST_ASSERT_TRUE(credits.full());
        TEST_ASSERT_EQUAL(UsbV2::TxResponseReservation::FULL,
            credits.reserve(0xFFFFFFFFU));
        TEST_ASSERT_TRUE(credits.markQueued(1U));
        TEST_ASSERT_TRUE(credits.restorePending(1U));
        TEST_ASSERT_TRUE(credits.markQueued(1U));
        TEST_ASSERT_TRUE(credits.releaseQueued(1U));
        TEST_ASSERT_EQUAL(UsbV2::TxResponseReservation::RESERVED,
            credits.reserve(0xFFFFFFFFU));
        TEST_ASSERT_EQUAL(UsbV2::TxResponseReservation::ALREADY_RESERVED,
            credits.reserve(2U));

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
    RUN_TEST(testHelloExactVectorAndAllServicePayloads);
    RUN_TEST(testControlParserSessionAndRouteAuthorization);
    RUN_TEST(testUncorrelatedDiagnosticsAndTxResponseAdmission);
    RUN_TEST(testAuditNestedPayloadAndSessionGeneration);
    RUN_TEST(testAuditDeliveryUnknownWireContract);
    return UNITY_END();
}
