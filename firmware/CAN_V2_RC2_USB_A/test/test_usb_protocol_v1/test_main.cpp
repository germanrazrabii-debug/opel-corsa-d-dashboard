#include <unity.h>

#include "can/reader_scheduling_policy.h"
#include "usb/usb_protocol_v1.h"

#include <array>

namespace
{
    void testCanRxRoundTrip()
    {
        Usb::Packet source;
        source.type = Usb::FrameType::CAN_RX;
        source.role = Usb::Role::CAN_HIGH;
        source.bus = 0;
        source.flags = 0;
        source.dlc = 8;
        source.sequence = 42;
        source.timestampUs = 0x0102030405060708ULL;
        source.canId = 0x123;
        source.payload = {1,2,3,4,5,6,7,8};
        source.payloadLength = 8;
        std::array<std::uint8_t,Usb::MAX_RECORD_SIZE> wire{};
        std::size_t length = 0;
        TEST_ASSERT_TRUE(Usb::encode(source,wire.data(),wire.size(),length));
        TEST_ASSERT_EQUAL_UINT32(44U,length);

        Usb::StreamParser parser;
        Usb::Packet decoded;
        bool complete = false;
        for (std::size_t i = 0; i < length; ++i)
            complete = parser.feed(wire[i],decoded) || complete;
        TEST_ASSERT_TRUE(complete);
        TEST_ASSERT_EQUAL_UINT32(source.sequence,decoded.sequence);
        TEST_ASSERT_EQUAL_UINT64(source.timestampUs,decoded.timestampUs);
        TEST_ASSERT_EQUAL_UINT32(source.canId,decoded.canId);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(source.payload.data(),decoded.payload.data(),8);
    }

    void testResyncAfterNoiseAndCrc()
    {
        Usb::Packet source;
        source.type = Usb::FrameType::CAN_RX;
        source.role = Usb::Role::CAN_HIGH;
        source.dlc = 0;
        source.sequence = 7;
        std::array<std::uint8_t,Usb::MAX_RECORD_SIZE> wire{};
        std::size_t length = 0;
        TEST_ASSERT_TRUE(Usb::encode(source,wire.data(),wire.size(),length));
        wire[length - 1U] ^= 0x80U;
        Usb::StreamParser parser;
        Usb::Packet decoded;
        for (const std::uint8_t byte : {0x00U,0xFFU,0x42U})parser.feed(byte,decoded);
        for (std::size_t i = 0; i < length; ++i)parser.feed(wire[i],decoded);
        TEST_ASSERT_TRUE(parser.statistics().crcErrors == 1U);
    }

    void testTxAuthorizationAndWhitelist()
    {
        Usb::TxAuthorization auth{0x1122334455667788ULL,0xAABBCCDDEEFF0011ULL};
        Usb::Packet request;
        request.type = Usb::FrameType::CAN_TX_REQUEST;
        request.role = Usb::Role::HOST;
        request.bus = 0;
        request.canId = 0x7DF;
        request.dlc = 2;
        request.correlationId = 9;
        TEST_ASSERT_TRUE(Usb::setTxAuthorization(request,auth));
        request.payload[Usb::TX_AUTHORIZATION_SIZE] = 0x01;
        request.payload[Usb::TX_AUTHORIZATION_SIZE + 1] = 0x0C;
        request.payloadLength = Usb::TX_AUTHORIZATION_SIZE + 2;
        Can::TxRequest decoded;
        TEST_ASSERT_TRUE(Usb::decodeAuthorizedTxRequest(request,auth,decoded));
        request.canId = 0x123;
        TEST_ASSERT_FALSE(Usb::decodeAuthorizedTxRequest(request,auth,decoded));
    }

    void testHealthDeadlineCounterRecordsForcedLateness()
    {
        std::uint32_t misses = 0;
        misses = Can::Detail::accountHealthDeadlineMiss(
            misses,100U,100U);
        TEST_ASSERT_EQUAL_UINT32(0U,misses);
        misses = Can::Detail::accountHealthDeadlineMiss(
            misses,100U,101U);
        TEST_ASSERT_EQUAL_UINT32(1U,misses);
    }

    void testTxValidationDistinguishesRejectReasons()
    {
        const Usb::TxAuthorization auth{
            0x1122334455667788ULL,0xAABBCCDDEEFF0011ULL};
        Usb::Packet request;
        request.type = Usb::FrameType::CAN_TX_REQUEST;
        request.role = Usb::Role::HOST;
        request.bus = 0;
        request.canId = 0x7DF;
        request.dlc = 2;
        request.correlationId = 9;
        TEST_ASSERT_TRUE(Usb::setTxAuthorization(request,auth));
        request.payload[Usb::TX_AUTHORIZATION_SIZE] = 0x01;
        request.payload[Usb::TX_AUTHORIZATION_SIZE + 1U] = 0x0C;
        request.payloadLength = Usb::TX_AUTHORIZATION_SIZE + 2U;

        Can::TxRequest decoded;
        TEST_ASSERT_EQUAL(
            Usb::TxRequestValidation::ACCEPTED,
            Usb::validateAuthorizedTxRequest(request,auth,&decoded));

        request.canId = 0x123;
        TEST_ASSERT_EQUAL(
            Usb::TxRequestValidation::NOT_WHITELISTED,
            Usb::validateAuthorizedTxRequest(request,auth,&decoded));

        request.canId = 0x7DF;
        request.payload[0] ^= 0x01U;
        TEST_ASSERT_EQUAL(
            Usb::TxRequestValidation::TOKEN_REJECTED,
            Usb::validateAuthorizedTxRequest(request,auth,&decoded));

        request.payload[0] ^= 0x01U;
        request.payloadLength = Usb::TX_AUTHORIZATION_SIZE;
        TEST_ASSERT_EQUAL(
            Usb::TxRequestValidation::INVALID_REQUEST,
            Usb::validateAuthorizedTxRequest(request,auth,&decoded));
    }
}

void setUp() {}
void tearDown() {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testCanRxRoundTrip);
    RUN_TEST(testResyncAfterNoiseAndCrc);
    RUN_TEST(testTxAuthorizationAndWhitelist);
    RUN_TEST(testHealthDeadlineCounterRecordsForcedLateness);
    RUN_TEST(testTxValidationDistinguishesRejectReasons);
    return UNITY_END();
}
