#include "usb_v2/usb_v2_protocol.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace usbv2;

static void require(bool condition, const char* message)
{
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

static Hello hello(Role role)
{
    Hello value;
    value.role = role;
    value.capabilities = role == Role::CanHigh ? 0x10Fu : 0x20Fu;
    value.bootEpoch = 10;
    value.sessionToken = 11;
    value.hardwareId = 12;
    if (role == Role::CanHigh)
    {
        value.availableBusMask = 1;
        value.busCount = 1;
        value.buses[0] = {0, 500000};
    }
    else
    {
        value.availableBusMask = 6;
        value.busCount = 2;
        value.buses[0] = {1, 95238};
        value.buses[1] = {2, 33333};
    }
    return value;
}

static void testCanAndParser()
{
    const std::uint8_t vector[] = {'1','2','3','4','5','6','7','8','9'};
    require(crc32(vector, sizeof(vector)) == 0xCBF43926u, "CRC32 vector");
    CanRx first;
    first.role = Role::CanMulti;
    first.bus = 2;
    first.sequence = 0xFFFE;
    first.deltaTimeMs = 17;
    first.raw.id = 0x123;
    first.raw.dlc = 3;
    first.raw.data = {1,2,3,0,0,0,0,0};
    std::array<std::uint8_t,kCanRxSize> wire{};
    require(encodeCanRx(first,wire), "encode CAN_RX");
    CanRx decoded;
    require(decodeCanRx(wire.data(),wire.size(),decoded) &&
            decoded.raw.id == first.raw.id && decoded.sequence == first.sequence &&
            decoded.bus == 2, "decode CAN_RX");
    auto corrupted = wire;
    corrupted[12] ^= 1;
    require(!decodeCanRx(corrupted.data(),corrupted.size(),decoded),
            "CAN_RX CRC rejection");
    first.raw.data[7] = 0x55;
    require(!raw14Valid(first.raw,true), "noncanonical RAW14 rejected");
    require(classifySequence(0xFFFF,0,false) == SequenceClass::Forward &&
            classifySequence(7,7,false) == SequenceClass::Duplicate &&
            classifySequence(0,0x8000,false) == SequenceClass::Ambiguous,
            "u16 sequence classification");
    require(deltaTimeMs(100,0xFFFFFFFFu,false) == 0xFFFF,
            "delta saturation");

    first.raw.data[7] = 0;
    CanRx second = first;
    second.sequence = 0xFFFF;
    std::array<std::uint8_t,kCanRxSize> secondWire{};
    require(encodeCanRx(second,secondWire), "encode second CAN_RX");
    CanRxParser parser(Role::CanMulti);
    std::vector<std::uint8_t> bytes = {0x11,0x22};
    bytes.insert(bytes.end(),wire.begin(),wire.end());
    bytes.insert(bytes.end(),secondWire.begin(),secondWire.end());
    int received = 0;
    for (std::size_t i=0;i<bytes.size();++i)
        received += parser.feed(bytes[i],static_cast<std::uint32_t>(i),decoded);
    require(received == 2 && decoded.sequence == 0xFFFF &&
            parser.noiseBytes() >= 2, "noise and coalesced CAN_RX");
    parser.reset();
    for (std::size_t i=0;i<5;++i) parser.feed(wire[i],0,decoded);
    require(parser.expire(300) && parser.timeoutErrors() == 1,
            "partial CAN_RX timeout");
}

static void testHelloAndTxCapabilities()
{
    require(kCapCanRx == 0x1 && kCapHealth == 0x2 &&
            kCapLifecycle == 0x4 && kCapTxFlowControl == 0x8 &&
            kCapTxBus0 == 0x100 && kCapTxBus1 == 0x200 &&
            kCapTxBus2 == 0x400, "firmware capability bit positions");
    require(kControlMaxPayload == 96 && kControlMaxSize == 104,
            "firmware A7 payload and record limits");

    std::array<std::uint8_t,kControlMaxSize> wire{};
    std::size_t size = 0;
    auto a = hello(Role::CanHigh);
    auto b = hello(Role::CanMulti);
    require(encodeHello(a,wire,size), "encode A HELLO");
    Control control;
    require(decodeControl(wire.data(),size,control), "decode A control");
    Hello decoded;
    require(decodeHello(control,decoded) && decoded.capabilities == 0x10F,
            "A HELLO retains canonical capabilities");
    require(encodeHello(b,wire,size), "encode B HELLO");
    ControlParser parser;
    bool got = false;
    for (std::size_t i=0;i<size;++i)
        got = parser.feed(wire[i],static_cast<std::uint32_t>(i),control) || got;
    require(got && decodeHello(control,decoded) &&
            decoded.capabilities == 0x20F && decoded.buses[1].bitrate == 33333,
            "B HELLO parser and canonical capabilities");

    TxRequest tx;
    tx.correlation = 7;
    tx.bootEpoch = a.bootEpoch;
    tx.sessionToken = a.sessionToken;
    tx.bus = 0;
    tx.raw.id = 0x7DF;
    tx.raw.dlc = 1;
    tx.raw.data[0] = 2;
    require(encodeTxRequest(tx,a,wire,size) &&
            decodeControl(wire.data(),size,control) &&
            control.type == Type::TxRequest && control.payloadLength == 34,
            "A TX admitted with actual 0x10F capability mask");
    a.capabilities = 0x7;
    require(!encodeTxRequest(tx,a,wire,size),
            "legacy low-bit TX mask cannot authorize A TX");
    a.capabilities = kCapTxBus0 | kCapCanRx | kCapHealth | kCapLifecycle;
    require(!encodeTxRequest(tx,a,wire,size), "missing flow-control bit denies TX");
    a.capabilities = 0x10F;
    tx.raw.id = 0x123;
    require(encodeTxRequest(tx,a,wire,size), "host forwards arbitrary valid ID; A firmware decides whitelist");
    tx.raw.id = 0x7DF;
    tx.bus = 2;
    require(!encodeTxRequest(tx,a,wire,size), "bus 2 TX denied");
    tx.bus = 1;
    require(encodeTxRequest(tx,b,wire,size),
            "B TX admitted with actual 0x20F capability mask");
    b.capabilities = 0xF;
    require(!encodeTxRequest(tx,b,wire,size),
            "B TX requires high bus-1 capability bit");

    Control result;
    result.type = Type::TxResult;
    result.role = Role::CanHigh;
    result.payloadLength = 20;
    result.payload[0] = 7;
    result.payload[8] = 0xDF;
    result.payload[9] = 0x07;
    result.payload[5] = 1;
    require(encodeControl(result,wire,size) &&
            decodeControl(wire.data(),size,control), "TX_RESULT control roundtrip");
    TxResult decodedResult;
    require(decodeTxResult(control,decodedResult) &&
            decodedResult.correlation == 7 && decodedResult.canId == 0x7DF,
            "TX_RESULT fields");
}

static void testHealthAndControlLimit()
{
    Control health;
    health.type = Type::Health;
    health.role = Role::CanMulti;
    health.bus = 1;
    health.payloadLength = 84;
    health.payload[0] = 2;
    health.payload[1] = 0x05;
    for (std::size_t i=0;i<20;++i)
        health.payload[4+i*4] = static_cast<std::uint8_t>(i+1);
    std::array<std::uint8_t,kControlMaxSize> wire{};
    std::size_t size = 0;
    require(encodeControl(health,wire,size) && size == 92,
            "firmware format-2 HEALTH is 92 wire bytes");
    ControlParser parser;
    Control decoded;
    bool got = false;
    for (std::size_t i=0;i<size;++i)
        got = parser.feed(wire[i],static_cast<std::uint32_t>(i),decoded) || got;
    Health snapshot;
    require(got && decodeHealth(decoded,snapshot) && snapshot.version == 2 &&
            snapshot.stateFlags == 0x05 && snapshot.counters[0] == 1 &&
            snapshot.counters[19] == 20,
            "format-2 HEALTH parses and decodes all 20 counters");
    health.payload[2] = 1;
    require(!decodeHealth(health,snapshot), "nonzero HEALTH reserved field rejected");
    health.payload[2] = 0;
    health.payloadLength = 52;
    health.payload[0] = 1;
    require(decodeHealth(health,snapshot) && snapshot.counters[11] == 12 &&
            snapshot.counters[12] == 0, "legacy format-1 HEALTH decodes 12 counters");
    health.payloadLength = 96;
    require(encodeControl(health,wire,size) && size == 104 &&
            decodeControl(wire.data(),size,decoded),
            "96-byte maximum A7 payload accepted");
    ControlParser maxParser;
    bool maxGot = false;
    for (std::size_t i=0;i<size;++i)
        maxGot = maxParser.feed(wire[i],static_cast<std::uint32_t>(i),decoded) || maxGot;
    require(maxGot && decoded.payloadLength == 96,
            "stream parser accepts maximum 96-byte A7 payload");
    require(!decodeHealth(decoded,snapshot), "unsupported HEALTH shape rejected");
    health.payloadLength = 97;
    require(!encodeControl(health,wire,size), "97-byte A7 payload rejected");
    const std::uint8_t overlongHeader[] = {0xA7,0xD9,97,0};
    ControlParser overlongParser;
    bool overlongGot = false;
    for (std::uint8_t byte : overlongHeader)
        overlongGot = overlongParser.feed(byte,0,decoded) || overlongGot;
    require(!overlongGot && overlongParser.framingErrors() > 0,
            "stream parser rejects 97-byte A7 header");
}

int main()
{
    testCanAndParser();
    testHelloAndTxCapabilities();
    testHealthAndControlLimit();
    return 0;
}
