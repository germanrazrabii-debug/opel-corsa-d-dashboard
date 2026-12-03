#include "self_test.h"

#include "coder.h"
#include "can_wire.h"
#include "stream_parser.h"
#include "can/can_frame.h"
#include "telemetry/ids.h"

#include <cstring>
#include <new>
#include <vector>

namespace
{
    bool equalBytes(
        const std::vector<uint8_t>& actual,
        const uint8_t* expected,
        size_t expectedLength
    )
    {
        return actual.size() == expectedLength &&
               memcmp(actual.data(), expected, expectedLength) == 0;
    }
}

bool Protocol::runSelfTests()
{
    if (!TelemetryIds::isUint32(TelemetryIds::FREE_HEAP_MEMORY) ||
        !TelemetryIds::isUint32(
            TelemetryIds::MINIMUM_FREE_HEAP_MEMORY) ||
        !TelemetryIds::isString(TelemetryIds::FIRMWARE_BUILD_DATE) ||
        !TelemetryIds::isString(TelemetryIds::DEBUG_LOG))
        return false;
    Packet uptimePacket;
    std::vector<uint8_t> uptimeBytes;
    if (!createInt32Packet(
            TelemetryIds::UPTIME_SECONDS,
            42,
            uptimePacket) ||
        !encodePacket(uptimePacket, uptimeBytes)) {
        return false;
    }

    const uint8_t expectedUptime[] = {
        0x03, 0x00, 0x04, 0x00, 0x2A, 0x00, 0x00, 0x00
    };
    if (!equalBytes(
            uptimeBytes,
            expectedUptime,
            sizeof(expectedUptime))) {
        return false;
    }

    Packet rssiPacket;
    std::vector<uint8_t> rssiBytes;
    if (!createInt32Packet(TelemetryIds::WIFI_RSSI, -55, rssiPacket) ||
        !encodePacket(rssiPacket, rssiBytes)) {
        return false;
    }

    Can::Frame rawFrame;
    rawFrame.bus = 1;
    rawFrame.flags = CorsaCanProtocol::FLAG_EXTENDED;
    rawFrame.dlc = 8;
    rawFrame.id = 0x001ABCDE;
    rawFrame.timestampUs = 0x0102030405060708ULL;
    rawFrame.sequence = 0x11223344U;
    for (uint8_t index = 0; index < 8; ++index)rawFrame.data[index] = index;

    std::vector<uint8_t> rawValue;
    Packet rawPacket;
    std::vector<uint8_t> rawBytes;
    if (!encodeRawCanValue(rawFrame,rawValue) ||
        !createBinaryPacket(TelemetryIds::RAW_CAN_FRAME,rawValue,rawPacket) ||
        !encodePacket(rawPacket,rawBytes)) {
        return false;
    }
    const uint8_t expectedRawPacket[] = {
        0x59,0x00,0x1C,0x00,
        0x01,0x01,0x01,0x08,0xDE,0xBC,0x1A,0x00,
        0x08,0x07,0x06,0x05,0x04,0x03,0x02,0x01,
        0x44,0x33,0x22,0x11,0x00,0x01,0x02,0x03,
        0x04,0x05,0x06,0x07
    };
    if (!equalBytes(rawBytes,expectedRawPacket,sizeof(expectedRawPacket))) {
        return false;
    }

    StreamParser* parser = new (std::nothrow) StreamParser();
    if (parser == nullptr) {
        return false;
    }

    std::vector<Packet> packets;
    bool result = parser->append(uptimeBytes.data(), 2, packets) &&
                  packets.empty();
    result = result &&
             parser->append(uptimeBytes.data() + 2, 2, packets) &&
             packets.empty();
    result = result &&
             parser->append(uptimeBytes.data() + 4, 2, packets) &&
             packets.empty();
    result = result &&
             parser->append(uptimeBytes.data() + 6, 2, packets) &&
             packets.size() == 1 &&
             packets[0].id == TelemetryIds::UPTIME_SECONDS;

    int32_t decodedUptime = 0;
    result = result &&
             readInt32(packets[0],decodedUptime) &&
             decodedUptime == 42;

    parser->reset();
    std::vector<uint8_t> combined = uptimeBytes;
    combined.insert(combined.end(), rssiBytes.begin(), rssiBytes.end());
    result = result && parser->append(combined.data(), combined.size(), packets) &&
             packets.size() == 2 &&
             packets[0].id == TelemetryIds::UPTIME_SECONDS &&
             packets[1].id == TelemetryIds::WIFI_RSSI;

    parser->reset();
    result = result && parser->append(rawBytes.data(),7,packets) &&
             packets.empty();
    result = result && parser->append(
                 rawBytes.data() + 7,rawBytes.size() - 7,packets) &&
             packets.size() == 1 &&
             packets[0].id == TelemetryIds::RAW_CAN_FRAME;

    parser->reset();
    const uint8_t forbiddenLength[] = {
        0x5A,0x00,0xFF,0x00
    };
    result = result &&
             !parser->append(
                 forbiddenLength,sizeof(forbiddenLength),packets);

    delete parser;
    return result;
}
