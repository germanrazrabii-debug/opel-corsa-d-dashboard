#include "diagnostics/gvret_server.h"
#include "diagnostics/elm327_server.h"
#include "protocol/can_wire_codec.h"
#include "can/can_stream_service.h"

#include <can_protocol.h>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTcpSocket>
#include <QThread>

#include <functional>
#include <iostream>

namespace
{
bool spin_until(const std::function<bool()>& condition,int timeout_ms = 1000)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeout_ms)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        QThread::msleep(1);
    }
    return condition();
}

bool expect(bool condition,const char* message)
{
    if (!condition)std::cerr << "FAIL: " << message << '\n';
    return condition;
}

T_RAW_CAN_Frame frame(
    std::uint32_t id,
    const QByteArray& data,
    std::uint8_t flags = 0,
    std::uint8_t bus = 0)
{
    T_RAW_CAN_Frame result;
    result.bus = bus;
    result.flags = flags;
    result.can_id = id;
    const qsizetype length = std::min<qsizetype>(
        data.size(),CorsaCanProtocol::CAN_DATA_SIZE);
    result.dlc = static_cast<std::uint8_t>(length);
    result.timestamp_us = 0x12345678;
    result.received_at = std::chrono::steady_clock::now();
    for (qsizetype index = 0; index < length; ++index)
        result.data[static_cast<std::size_t>(index)] =
            static_cast<std::uint8_t>(data[index]);
    return result;
}
}

int main(int argc,char** argv)
{
    QCoreApplication app(argc,argv);
    bool ok = true;

    T_RAW_CAN_Frame standard = frame(0x123,QByteArray::fromHex("112233"));
    QByteArray encoded = GVRET_Server::encode_frame(standard);
    ok &= expect(encoded == QByteArray::fromHex(
        "F10078563412230100000311223300"),"GVRET standard RX encoding");
    T_RAW_CAN_Frame extended = frame(
        0x1ABCDE,QByteArray::fromHex("AA"),
        CorsaCanProtocol::FLAG_EXTENDED,1);
    encoded = GVRET_Server::encode_frame(extended);
    ok &= expect(encoded.mid(6,4) == QByteArray::fromHex("DEBC1A80") &&
                 static_cast<quint8>(encoded[10]) == 0x11,
                 "GVRET extended/bus RX encoding");

    GVRET_Server gvret;
    ok &= expect(gvret.start(QHostAddress::LocalHost,0),"GVRET listen");
    QTcpSocket gvret_client;
    gvret_client.connectToHost(QHostAddress::LocalHost,gvret.server_port());
    ok &= expect(spin_until([&]{ return gvret_client.state() ==
        QAbstractSocket::ConnectedState; }),"GVRET connect");
    QByteArray gvret_rx;
    QObject::connect(&gvret_client,&QTcpSocket::readyRead,[&]
    { gvret_rx += gvret_client.readAll(); });
    int gvret_tx_count = 0;
    std::uint8_t gvret_tx_bus = 0;
    std::uint32_t gvret_tx_id = 0;
    QObject::connect(&gvret,&GVRET_Server::can_tx_requested,
        [&](quint64,std::uint8_t bus,std::uint8_t,std::uint32_t id,
            const QByteArray&,std::uint8_t)
        { ++gvret_tx_count; gvret_tx_bus = bus; gvret_tx_id = id; });
    gvret_client.write(QByteArray::fromHex("E7E7F10C"));
    gvret_client.write(QByteArray::fromHex("F106F107F101F109"));
    ok &= expect(spin_until([&]{ return gvret_rx.contains(
        QByteArray::fromHex("F10C03")) &&
        gvret_rx.contains(QByteArray::fromHex("F109DEAD")); }),
        "GVRET handshake, buses, parameters, info, time, validation");
    const QByteArray tx_command = QByteArray::fromHex(
        "F10023010000010311223300");
    gvret_client.write(tx_command.left(4));
    gvret_client.write(tx_command.mid(4));
    ok &= expect(spin_until([&]{ return gvret_tx_count == 1; }),
                 "GVRET fragmented TX command");
    ok &= expect(gvret_tx_bus == 1 && gvret_tx_id == 0x123,
                 "GVRET TX bus/id");

    // Local-only RAW -> stream/storage queue -> GVRET regression for bus 2.
    BOUNDED_Ring<T_STORED_CAN_Frame> raw_ring(8);
    CAN_Stream_Service stream(&raw_ring);
    QObject::connect(&stream,&CAN_Stream_Service::frame_received,
                     &gvret,&GVRET_Server::accept_frame);
    T_Packet raw_packet;
    raw_packet.id = TelemetryIds::RAW_CAN_FRAME;
    auto swcan = frame(0x1ABCDE,QByteArray::fromHex("AA"),
                       CorsaCanProtocol::FLAG_EXTENDED,2);
    ok &= expect(CAN_WIRE::encode_raw_frame(swcan,raw_packet.value),
                 "SWCAN RAW encoding");
    gvret_rx.clear();
    stream.accept_packet(T_CLIENT::CAN,raw_packet);
    ok &= expect(spin_until([&]{ return gvret_rx.contains(
        QByteArray::fromHex("F10078563412DEBC1A8021AA00")); }),
        "SWCAN RAW passes through stream into GVRET bus 2");
    std::vector<T_STORED_CAN_Frame> stored;
    ok &= expect(raw_ring.pop_batch(8,stored) == 1 &&
                 stored[0].frame.bus == 2,"SWCAN reaches storage queue");
    T_CAN_TX_Request forbidden;
    forbidden.bus = 2;
    forbidden.can_id = 0x123;
    forbidden.request_id = 1;
    std::vector<std::uint8_t> forbidden_bytes;
    ok &= expect(CAN_WIRE::encode_tx_request(forbidden,forbidden_bytes),
                 "app-owned RAW codec permits canonical SWCAN TX");
    raw_packet.value[CorsaCanProtocol::RawFrame::BUS_OFFSET] = 3;
    T_RAW_CAN_Frame invalid_frame;
    ok &= expect(!CAN_WIRE::decode_raw_frame(raw_packet.value,invalid_frame),
                 "RAW rejects bus 3");

    gvret_rx.clear();
    // SET_EXT_BUSES has exactly 15 bytes including F1/command/checksum.
    // Follow it with a query to catch accidental overconsumption.
    gvret_client.write(QByteArray::fromHex(
        "F10E358200E0000000000000000000F10DF109"));
    ok &= expect(spin_until([&]{ return gvret_rx.contains(
        QByteArray::fromHex("F10D113582000000000000000000000000")) &&
        gvret_rx.contains(QByteArray::fromHex("F109DEAD")); }),
        "SWCAN settings framing and receive-only advertisement");
    gvret_rx.clear();
    gvret_client.write(QByteArray::fromHex("F100230100000201F100F109"));
    ok &= expect(spin_until([&]{ return gvret_rx.contains(
        QByteArray::fromHex("F109DEAD")); }) && gvret_tx_count == 2,
        "SWCAN TX forwards literally without parser desync");
    swcan.flags |= CorsaCanProtocol::FLAG_RTR;
    swcan.data.fill(0);
    ok &= expect(GVRET_Server::encode_frame(swcan).isEmpty(),
                 "RTR is not misrepresented as GVRET data");

    ELM327_Server elm(0,80);
    ok &= expect(elm.start(QHostAddress::LocalHost,0),"ELM listen");
    QTcpSocket elm_client;
    elm_client.connectToHost(QHostAddress::LocalHost,elm.server_port());
    ok &= expect(spin_until([&]{ return elm_client.state() ==
        QAbstractSocket::ConnectedState; }),"ELM connect");
    QByteArray elm_rx;
    QObject::connect(&elm_client,&QTcpSocket::readyRead,[&]
    { elm_rx += elm_client.readAll(); });
    QList<QByteArray> elm_tx;
    QObject::connect(&elm,&ELM327_Server::can_tx_requested,
        [&](quint64 token,std::uint8_t,std::uint8_t,std::uint32_t,
            const QByteArray& data,std::uint8_t)
        { elm_tx.append(data);T_CAN_TX_Result sent;sent.status=CorsaCanProtocol::TxStatus::SENT;elm.accept_tx_result(token,sent); });
    elm_client.write(QByteArray("ATZ\rATE0\rATL1\rATS0\rATH1\r"));
    ok &= expect(spin_until([&]{ return elm_rx.count('>') >= 5; }),
                 "ELM coalesced AT commands and prompts");
    elm_rx.clear();
    elm_client.write("01",2);
    elm_client.write("0C\r",3);
    ok &= expect(spin_until([&]{ return !elm_tx.isEmpty(); }),
                 "ELM fragmented OBD command");
    elm.accept_frame(frame(0x7E8,QByteArray::fromHex("04410C1AF8000000")));
    ok &= expect(spin_until([&]{ return elm_rx.contains("41 0C 1A F8") ||
                                      elm_rx.contains("410C1AF8"); }),
                 "ELM ISO-TP single frame");

    elm_rx.clear();
    elm_client.write(QByteArray("ATH0\r0902\r"));
    ok &= expect(spin_until([&]{ return elm_tx.size() >= 2; }),
                 "ELM second OBD request");
    elm.accept_frame(frame(0x7E8,QByteArray::fromHex("100A49020156494E")));
    ok &= expect(spin_until([&]{
        return std::any_of(elm_tx.cbegin(),elm_tx.cend(),[](const QByteArray& d)
        { return !d.isEmpty() && static_cast<quint8>(d[0]) == 0x30; });
    }),"ELM Flow Control");
    elm.accept_frame(frame(0x7E8,QByteArray::fromHex("2131323334000000")));
    ok &= expect(spin_until([&]{ return elm_rx.contains("49 02 01") ||
                                      elm_rx.contains("490201"); }),
                 "ELM ISO-TP multi-frame reassembly");

    elm_rx.clear();
    elm_client.write(QByteArray("ATSH7DF\r0100\r"));
    ok &= expect(spin_until([&]{ return elm_tx.size() >= 4; }),
                 "ELM functional request");
    elm.accept_frame(frame(0x7E8,QByteArray::fromHex("064100BE1FA81300")));
    elm.accept_frame(frame(0x7E9,QByteArray::fromHex("0641008818001000")));
    ok &= expect(spin_until([&]{ return elm_rx.contains("BE") &&
                                      elm_rx.contains("88") &&
                                      elm_rx.contains('>'); },300),
                 "ELM multiple ECU responses");

    elm_rx.clear();
    elm_client.write("010C\r",5);
    ok &= expect(spin_until([&]{ return elm_rx.contains("NO DATA") &&
                                      elm_rx.contains('>'); },300),
                 "ELM timeout and NO DATA");

    elm_rx.clear();
    const qsizetype before_long_request = elm_tx.size();
    elm_client.write(QByteArray("ATSH7E0\r2E010203040506070809\r"));
    ok &= expect(spin_until([&]{ return elm_tx.size() > before_long_request &&
        (static_cast<quint8>(elm_tx.last()[0]) & 0xF0U) == 0x10U; }),
        "ELM outbound ISO-TP First Frame");
    elm.accept_frame(frame(0x7E8,QByteArray::fromHex("3000000000000000")));
    ok &= expect(spin_until([&]{
        return std::any_of(elm_tx.cbegin() + before_long_request,
                           elm_tx.cend(),[](const QByteArray& data)
        { return !data.isEmpty() &&
                 (static_cast<quint8>(data[0]) & 0xF0U) == 0x20U; });
    }),"ELM outbound ISO-TP Consecutive Frame after ECU Flow Control");
    elm.accept_frame(frame(0x7E8,QByteArray::fromHex("037F2E1300000000")));
    ok &= expect(spin_until([&]{ return elm_rx.contains("7F") &&
                                      elm_rx.contains("2E") &&
                                      elm_rx.contains("13"); }),
                 "ELM negative diagnostic response");

    QObject::disconnect(&gvret_client,nullptr,nullptr,nullptr);
    QElapsedTimer non_blocking;
    non_blocking.start();
    for (int index = 0; index < 100000; ++index)gvret.accept_frame(standard);
    ok &= expect(non_blocking.elapsed() < 2000,
                 "slow GVRET client does not block producer");

    gvret.stop();
    elm.stop();
    if (ok)std::cout << "diagnostics synthetic tests passed\n";
    return ok ? 0 : 1;
}
