#include <unity.h>

#include "usb/usb_protocol_v1.h"

namespace
{
    void testMalformedTxRequestIsInvalid()
    {
        const Usb::TxAuthorization auth{1U,2U};
        Usb::Packet request;
        request.type = Usb::FrameType::CAN_TX_REQUEST;
        request.role = Usb::Role::HOST;
        request.bus = 0U;
        request.canId = 0x7DFU;
        request.correlationId = 1U;
        request.dlc = 0U;
        request.payloadLength = 0U;
        Can::TxRequest decoded;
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
    RUN_TEST(testMalformedTxRequestIsInvalid);
    return UNITY_END();
}
