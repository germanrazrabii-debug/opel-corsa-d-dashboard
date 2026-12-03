#include "../obdcatalog.h"
#include "../canlogrecorder.h"
#include "../usbv2link.h"
#include "../canlogreader.h"
#include "../gvretlink.h"
#include "../projectpaths.h"
#include "../diagnosticlog.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QElapsedTimer>
#include <QJsonDocument>

namespace {
bool check(bool condition, const char *description)
{
    if (!condition) {
        qCritical() << "FAIL:" << description;
        QFile results("test-results.txt");
        if (results.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            results.write("FAIL: "); results.write(description); results.write("\n");
        }
    }
    return condition;
}

quint32 crc32(const QByteArray &bytes)
{
    quint32 crc = 0xFFFFFFFFU;
    for (char byte : bytes) {
        crc ^= quint8(byte);
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
    }
    return crc ^ 0xFFFFFFFFU;
}

QByteArray finish(QByteArray bytes)
{
    const quint32 crc = crc32(bytes);
    for (int i = 0; i < 4; ++i) bytes.append(char(crc >> (8 * i)));
    return bytes;
}
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QFile::remove("test-results.txt");
    bool okay = true;
    auto &diagnostics = DiagnosticLog::instance();
    okay &= check(diagnostics.start(), "diagnostic journal opens inside EngineCAN");
    const QString diagnosticPath = diagnostics.path();
    diagnostics.write("test", "journal_probe", {{"detail", "COM7"}});
    diagnostics.stop();
    QFile diagnosticFile(diagnosticPath);
    okay &= check(engineCanOutputPath(diagnosticPath) &&
                  diagnosticFile.open(QIODevice::ReadOnly), "diagnostic journal stays inside EngineCAN");
    bool foundProbe = false;
    while (!diagnosticFile.atEnd()) {
        const auto json = QJsonDocument::fromJson(diagnosticFile.readLine());
        if (json.isObject() && json.object().value("event") == "journal_probe" &&
            json.object().value("detail") == "COM7" &&
            !json.object().value("session").toString().isEmpty()) foundProbe = true;
    }
    okay &= check(foundProbe, "diagnostic journal flushes valid JSONL events");
    const auto catalog = standardObdCatalog();
    okay &= check(catalog.size() == 225, "full supplied OBD catalog has 225 entries");
    okay &= check(catalog[0x0C].requestText() == "01 0C" &&
                  catalog[0x0C].payload() == QByteArray::fromHex("010C"), "RPM request");
    okay &= check(catalog[0x2F].name == "Уровень топлива", "fuel PID");
    okay &= check(catalog[0xC8].requestText() == "01 C8", "last supplied Mode 01 PID");
    okay &= check(isReadOnlyObdPayload(QByteArray::fromHex("010C")) &&
                  !isReadOnlyObdPayload(QByteArray::fromHex("1101")) &&
                  !isReadOnlyObdPayload(QByteArray::fromHex("012233")),
                  "read-only OBD allowlist rejects ECU reset and unknown payloads");

    UsbV2Link link;
    bool ready = false;
    int frames = 0;
    UsbCanFrame observed;
    QObject::connect(&link, &UsbV2Link::readyChanged, &app, [&](bool value) { ready = value; });
    QObject::connect(&link, &UsbV2Link::canFrameReceived, &app, [&](const UsbCanFrame &frame) {
        observed = frame;
        ++frames;
    });
    // Exact on-wire vectors from the ESP32-A firmware test_usb_protocol_v2 tests.
    const QByteArray hello = QByteArray::fromHex(
        "A79425000F01000088776655443322110807060504030201"
        "11223344556677880101C8000020A10700E3D9A362");
    const QByteArray can = QByteArray::fromHex(
        "A6A434127856DEBC1A0001080001020304050607AAE8C719");
    link.ingestWireBytes(hello.left(9));
    okay &= check(!ready, "partial HELLO does not connect");
    link.ingestWireBytes(hello.mid(9) + can.left(7));
    okay &= check(ready && frames == 0, "HELLO accepted before partial CAN frame");
    okay &= check(QFile::exists(engineCanDataDirectory() + "/EngineCAN_txids.ini") &&
                  engineCanOutputPath(engineCanDataDirectory() + "/capture.crtd") &&
                  !engineCanOutputPath(QDir::tempPath() + "/outside.crtd"),
                  "TX state and generated files stay inside EngineCAN");
    link.ingestWireBytes(can.mid(7));
    okay &= check(frames == 1 && observed.id == 0x1ABCDE && observed.sequence == 0x1234 &&
                  observed.deltaTimeMs == 0x5678 && observed.data == QByteArray::fromHex("0001020304050607"),
                  "CAN_RX exact firmware vector decoded");
    QByteArray broken = can;
    broken[23] = char(quint8(broken[23]) ^ 0x80);
    link.ingestWireBytes(broken + can);
    okay &= check(frames == 2 && link.parserErrors() > 0, "CRC corruption rejected and parser resynchronizes");

    UsbV2Link linkB(nullptr, 2);
    int bFrames = 0;
    UsbCanFrame observedB;
    bool bReady = false;
    QObject::connect(&linkB, &UsbV2Link::readyChanged, &app, [&](bool value) { bReady = value; });
    QObject::connect(&linkB, &UsbV2Link::canFrameReceived, &app, [&](const UsbCanFrame &frame) {
        ++bFrames; observedB = frame;
    });
    QByteArray bHello(46, 0);
    bHello[0] = char(0xA7); bHello[1] = char(0x98); bHello[2] = 42;
    bHello[4] = char(0x0F); bHello[5] = 2;
    bHello[32] = 6; bHello[33] = 2; bHello[34] = char(200);
    bHello[36] = 1;
    const quint32 bus1Rate = 95238;
    for (int i = 0; i < 4; ++i) bHello[37 + i] = char(bus1Rate >> (8 * i));
    bHello[41] = 2;
    const quint32 bus2Rate = 33333;
    for (int i = 0; i < 4; ++i) bHello[42 + i] = char(bus2Rate >> (8 * i));
    linkB.ingestWireBytes(finish(bHello));
    okay &= check(bReady, "ESP32-B role 2 HELLO accepted");
    QString wrongRole;
    QObject::connect(&link, &UsbV2Link::errorOccurred, &app, [&](const QString &message) { wrongRole = message; });
    link.ingestWireBytes(finish(bHello));
    okay &= check(wrongRole.contains("ESP32-B"), "wrong COM role is diagnosed");
    QByteArray bCan(20, 0);
    bCan[0] = char(0xA6); bCan[1] = char(0xAA); bCan[6] = char(0xBC);
    bCan[7] = 1; bCan[11] = 2; bCan[12] = char(0x12); bCan[13] = char(0x34);
    linkB.ingestWireBytes(finish(bCan));
    okay &= check(bFrames == 1 && observedB.bus == 2 && observedB.id == 0x1BC &&
                  observedB.data == QByteArray::fromHex("1234"), "ESP32-B CAN2 RX decoded");

    GvretLink gvret;
    int netFrames = 0;
    UsbCanFrame observedNet;
    QObject::connect(&gvret, &GvretLink::canFrameReceived, &app, [&](const UsbCanFrame &frame) {
        ++netFrames; observedNet = frame;
    });
    gvret.ingestWireBytes(QByteArray::fromHex("F10078563412BC01000022010200"));
    okay &= check(netFrames == 1 && observedNet.bus == 2 && observedNet.id == 0x1BC &&
                  observedNet.data == QByteArray::fromHex("0102"), "GVRET TCP frame decoded");
    QTcpServer server;
    okay &= check(server.listen(QHostAddress::LocalHost), "GVRET test TCP server listens");
    gvret.open("127.0.0.1", server.serverPort());
    QElapsedTimer networkWait; networkWait.start();
    while (!server.hasPendingConnections() && networkWait.elapsed() < 1000) QCoreApplication::processEvents();
    okay &= check(server.hasPendingConnections() && !gvret.canTransmit(0), "TCP connect does not enable TX");
    QTcpSocket *peer = server.nextPendingConnection();
    if(peer) {
        QByteArray bytes;
        auto receive = [&](int count) { networkWait.restart();while(bytes.size()<count && networkWait.elapsed()<1000){QCoreApplication::processEvents();bytes+=peer->readAll();} };
        receive(2);
        okay &= check(bytes==QByteArray::fromHex("F1E1"), "old-server-safe discovery is exactly two bytes");
        bytes.clear();
        peer->write(QByteArray::fromHex("F1E143545831010700010000000000000007010101"));
        receive(17);
        okay &= check(bytes==QByteArray::fromHex("F1E00D0001435458310100000000000000"), "verified nonce opt-in exact layout");
        peer->write(QByteArray::fromHex("F1E00B008101010000000000000007"));
        networkWait.restart();while(!gvret.canTransmit(2)&&networkWait.elapsed()<1000)QCoreApplication::processEvents();
        okay &= check(gvret.canTransmit(0)&&gvret.canTransmit(2), "CTX1 ACK enables runtime capability routes");
        bytes.clear();
        okay &= check(gvret.sendObdRequest(QByteArray::fromHex("010C"))==1, "GVRET OBD request has correlation ID");
        receive(36);
        okay &= check(bytes.size()==36&&bytes.mid(0,5)==QByteArray::fromHex("F1E0200002")&&bytes.mid(23,5)==QByteArray::fromHex("DF07000008")&&bytes.mid(28,8)==QByteArray::fromHex("02010C0000000000"), "correlated OBD exact wire fields");
        bytes.clear();
        okay &= check(gvret.sendFlowControl()==2, "GVRET Flow Control has a separate correlation");
        receive(36);
        okay &= check(bytes.mid(23,5)==QByteArray::fromHex("E007000008")&&bytes.mid(28,8)==QByteArray::fromHex("3000000000000000"), "Flow Control is literal payload without SF wrapper");
    }
    gvret.close();

    const QByteArray expectedTx = QByteArray::fromHex(
        "A7B02200DDCCBBAA88776655443322110807060504030201"
        "DF070000000802010C0000000000C905D7A9");
    okay &= check(UsbV2Link::makeObdTxRequest(QByteArray::fromHex("010C"), 0x7DF,
                        0xAABBCCDD, 0x1122334455667788ULL, 0x0102030405060708ULL) == expectedTx,
                  "TX_REQUEST exact layout and CRC32/IEEE");
    okay &= check(UsbV2Link::makeObdTxRequest(QByteArray::fromHex("010C"), 0x123,
                        1, 1, 1).isEmpty(), "firmware CAN ID whitelist enforced");

    QTemporaryDir temporary(QCoreApplication::applicationDirPath() + "/test-XXXXXX");
    CanLogRecorder recorder;
    const QString path = temporary.filePath("session.crtd");
    okay &= check(recorder.start(path), "recorder opens CRTD file");
    okay &= check(recorder.appendRx(observed), "recorder writes RX");
    okay &= check(recorder.appendTx(0x7DF, QByteArray::fromHex("02010C0000000000")),
                  "recorder writes confirmed TX");
    UsbCanFrame remote;
    remote.id = 0x123;
    remote.flags = 2;
    remote.dlc = 8;
    remote.sequence = 0x1235;
    remote.deltaTimeMs = 5;
    okay &= check(recorder.appendRx(remote), "recorder preserves RTR metadata");
    okay &= check(recorder.stop(), "recorder flushes and closes");
    QFile file(path);
    okay &= check(file.open(QIODevice::ReadOnly), "recorded file readable");
    const QList<QByteArray> lines = file.readAll().split('\n');
    okay &= check(lines.size() >= 6 && lines[0].contains("CXX EngineCAN") &&
                  lines[1].contains(" 1R29 001ABCDE 00 01 02 03 04 05 06 07 ") &&
                  lines[2].contains(" CEV ENGINECAN_RX seq=4660 delta_ms=22136 flags=0x01 dlc=8") &&
                  lines[3].contains(" 1T11 000007DF 02 01 0C 00 00 00 00 00 ") &&
                  lines[4].contains(" 1R11 00000123 ") &&
                  lines[5].contains(" CEV ENGINECAN_RX seq=4661 delta_ms=5 flags=0x02 dlc=8"),
                  "CRTD RX/TX rows and metadata match SavvyCAN format");
    const auto crtd = CanLogReader::read(path);
    okay &= check(crtd.frames.size() == 2 && crtd.frames[0].id == observed.id &&
                  crtd.frames[1].flags == 2 && crtd.frames[1].dlc == 8,
                  "CRTD can be imported with RTR metadata");
    const auto limitedCrtd = CanLogReader::read(path, 1);
    okay &= check(limitedCrtd.totalFrames == 2 && limitedCrtd.frames.size() == 1 &&
                  limitedCrtd.rejectedRows == 0,
                  "valid metadata past the analysis limit is still accepted");
    CanLogRecorder csvRecorder;
    const QString csvPath = temporary.filePath("session.csv");
    okay &= check(csvRecorder.start(csvPath) && csvRecorder.appendRx(observedB) &&
                  csvRecorder.stop(), "SavvyCAN CSV recorded");
    const auto csv = CanLogReader::read(csvPath);
    okay &= check(csv.frames.size() == 1 && csv.frames[0].bus == 2 &&
                  csv.frames[0].data == QByteArray::fromHex("1234"), "SavvyCAN CSV round trip keeps CAN2");
    UsbCanFrame rtr;
    rtr.id = 0x123; rtr.flags = 2; rtr.dlc = 8;
    const QString rtrPath = temporary.filePath("rtr.csv");
    CanLogRecorder rtrRecorder;
    okay &= check(rtrRecorder.start(rtrPath) && rtrRecorder.appendRx(rtr) &&
                  rtrRecorder.stop(), "CSV RTR written");
    const auto rtrRead = CanLogReader::read(rtrPath);
    okay &= check(rtrRead.frames.size() == 1 && rtrRead.frames[0].flags == 2 &&
                  rtrRead.frames[0].dlc == 8 && rtrRead.frames[0].data.isEmpty(),
                  "CSV RTR round trip retains frame type and DLC");
    QFile invalid(temporary.filePath("invalid.crtd"));
    if (invalid.open(QIODevice::WriteOnly)) {
        invalid.write("1.000000 1R11 FFFFFFFF 01 GG\n");
        invalid.close();
    }
    const auto bad = CanLogReader::read(invalid.fileName());
    okay &= check(bad.frames.isEmpty() && bad.rejectedRows == 1,
                  "invalid standard ID and damaged CRTD payload rejected");
    QFile badMetadata(temporary.filePath("invalid-metadata.crtd"));
    if (badMetadata.open(QIODevice::WriteOnly)) {
        badMetadata.write("1.000000 1R11 00000123 01\n"
                          "1.000000 CEV ENGINECAN_RX seq=1 delta_ms=0 flags=0x02 dlc=8\n");
        badMetadata.close();
    }
    const auto damagedMetadata = CanLogReader::read(badMetadata.fileName());
    okay &= check(damagedMetadata.frames.isEmpty() && damagedMetadata.rejectedRows == 1 &&
                  damagedMetadata.firstRejectedLine == 2,
                  "invalid RTR metadata invalidates the preceding RX frame");
    if (argc > 1) {
        const auto imported = CanLogReader::read(QCoreApplication::arguments().at(1));
        okay &= check(imported.error.isEmpty() && imported.totalFrames > 0,
                      "external SavvyCAN log imported");
        qInfo() << "External log:" << imported.totalFrames << "frames; loaded"
                << imported.frames.size();
    }
    if (okay) qInfo() << "PASS: catalog, USB V2 A/B, GVRET, TX, CRTD and CSV";
    return okay ? 0 : 1;
}
