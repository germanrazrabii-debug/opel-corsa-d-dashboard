#include "offline_fuel_fixture.h"
#include "final/frontend_ipc.h"
#include "final/vehicle_state_bridge.h"
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QEventLoop>
#include <QThread>
#include <iostream>
#include "storage/can_frame_logger.h"
#include "storage/disk_logger.h"
#include "audio/audio_service_client.h"

int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    QCommandLineParser parser;
    parser.addOption({"ipc-name","Private test pipe","name"});
    parser.addOption({"parent-pid","Test parent","pid"});
    parser.addOption({"ipc-status-config","Test vehicle configuration","path"});
    parser.addOption({"offline-smoke","Synthetic test helper; never constructs USB"});
    parser.addOption({"hold-shutdown-for-test","Simulate an unresponsive cleanup worker"});
    parser.addOption({"block-main-for-test","Simulate main-thread startup stall"});
    parser.process(app);
    OfflineFuelFixture fixture;
    auto& state=fixture.state;
    // Legacy fixture explicitly selects passive presentation. Production's
    // default authority remains diagnostic, including before reader startup.
    IpcRead::Snapshot legacy;legacy.options.enabled=false;legacy.options.diagnostic_authority=false;
    state.setIpcStatus(legacy);
    if(parser.isSet("ipc-name")) {
        BOUNDED_Ring<T_STORED_CAN_Frame> shutdownRing(4);
        CAN_Frame_Logger shutdownLogger(&shutdownRing);
        const auto shutdownDb=qEnvironmentVariable("CORSA_TEST_SHUTDOWN_DB");
        if(!shutdownDb.isEmpty()){
            shutdownLogger.start(shutdownDb,"shutdown-fixture");
            if(!shutdownLogger.ready())return 5;
            QObject::connect(&app,&QCoreApplication::aboutToQuit,[&]{
                for(quint32 n=1;n<=400;++n){DiagnosticTxEvent e;e.phase=1;e.pc_ms=200;e.tx.created_ms=100;
                    e.tx.source=DiagnosticSource::Gvret;e.tx.request.request_id=n;e.tx.request.bus=2;e.tx.request.can_id=0x255;
                    e.result.app_outcome_valid=true;e.result.outcome=AppTx::Outcome::Unknown;e.result.reason="shutdown-fixture";
                    shutdownLogger.enqueue_tx_event(e);
                }
                shutdownLogger.stop();
                QFile marker(shutdownDb+".exited");if(marker.open(QIODevice::WriteOnly))marker.write("normal cleanup complete");
            });
        }
        if(parser.isSet("hold-shutdown-for-test"))
            QObject::connect(&app,&QCoreApplication::aboutToQuit,[]{QThread::msleep(9000);});
        state.setRpm(7000,true);state.setSpeedKmh(101.0234375,true);
        fixture.hs(0);fixture.drain();state.setTemperatureCelsius(120,true);
        state.setIndicator("high_beam_enabled",true,500);
        state.setIndicator("left_turn_signal",true,500);
        state.setIndicator("right_turn_signal",false,500);
        state.setIndicator("driver_door_open",true,5000);
        state.setIndicator("reverse_enabled",true,1000);
        state.setIndicator("hazard_enabled",true,3000);
        state.setMediaTitle("IPC test track");state.setMediaArtist("IPC artist");state.setMediaAlbum("IPC album");
        state.setMultimediaConnected(true);
        if(qEnvironmentVariableIsSet("CORSA_TEST_BAD_MEDIA")) {
            state.setMediaDurationMs(-1);state.setMediaPositionMs(-1);state.setMediaVolume(101);
            QTimer::singleShot(600,&app,[&]{state.setRpm(4321,true);});
        }
        FrontendIpc pipe(&state);
        QThread readThread;
        QObject* readOwner=nullptr;
        if(qEnvironmentVariableIsSet("CORSA_TEST_IPC_READ")){
            IpcRead::Snapshot status;status.generation=1;status.revision=1;status.authorized=status.identified=true;
            status.observed_id=0x2004;status.status="reading";status.options.ttl_ms=700;
            status.blocks[0].raw={3,0,0,4,0xA0,0,4,0};status.blocks[1].raw={5,0,0,0,0,0,0,0};
            for(auto& block:status.blocks){block.valid=true;block.received=IpcRead::Clock::now();}
            state.setIpcStatus(status);
            QTimer::singleShot(400,&app,[&]{state.setIndicator("high_beam_enabled",true,5000);state.setIndicator("hazard_enabled",true,5000);});
        }
        if(qEnvironmentVariableIsSet("CORSA_TEST_IPC_CONFIG")){
            IpcRead::Snapshot status;status.generation=1;status.revision=1;
            status.options=IpcRead::Options::load(parser.value("ipc-status-config"));
            state.setIpcStatus(status);
            for(const auto* name:{"high_beam_enabled","left_turn_signal","right_turn_signal","hazard_enabled"})state.setIndicator(name,true,10000);
            const auto trace=qEnvironmentVariable("CORSA_TEST_IPC_CONFIG_TRACE");
            if(!trace.isEmpty()){QFile file(trace);if(file.open(QIODevice::WriteOnly))file.write(QJsonDocument(FrontendIpc::snapshot(state)).toJson());}
        }
        const auto startupDb=qEnvironmentVariable("CORSA_TEST_STARTUP_DB");
        const bool neverReady=qEnvironmentVariableIsSet("CORSA_TEST_INITIALIZATION_HANG");
        if (!startupDb.isEmpty() || neverReady) {
            state.invalidateSources(0xFF);
            pipe.setReady(false);
        }
        if(!pipe.start(parser.value("ipc-name"),parser.value("parent-pid").toLongLong()))return 4;
        if (!startupDb.isEmpty()) {
            DISK_Logger startupLogger;
            startupLogger.start(startupDb,"startup-fixture");
            if (!startupLogger.ready()) return 5;
            startupLogger.stop();
            pipe.setReady(true);
        }
        const auto audioFixture=qEnvironmentVariable("CORSA_TEST_AUDIO_FIXTURE");
        if (!audioFixture.isEmpty()) {
            QFile input(audioFixture);
            if (!input.open(QIODevice::ReadOnly)) return 6;
            const auto lines=input.readAll().split('\n');
            int index=0;
            for (const auto& line:lines) {
                if (line.trimmed().isEmpty()) continue;
                const auto document=QJsonDocument::fromJson(line);
                if (!document.isObject()) return 7;
                const auto object=document.object();
                QTimer::singleShot(300*(++index),&app,[&,object]{
                    AudioMediaSnapshot media;
                    const bool valid=AudioServiceClient::parseStatusMedia(object,media);
                    state.setMultimediaConnected(valid);
                    if (!valid) return;
                    state.setMediaTitle(media.title);state.setMediaArtist(media.artist);state.setMediaAlbum(media.album);
                    state.setPlaybackState(media.playbackState);state.setMediaDurationMs(media.durationMs);
                    state.setMediaPositionMs(media.positionMs);state.setMediaVolume(media.volume);
                    state.setMediaOutputVolume(media.outputVolume);state.setMediaMuted(media.muted);
                });
            }
        }
        if(qEnvironmentVariableIsSet("CORSA_TEST_IPC_PIPELINE")){
            readOwner=new QObject;readOwner->moveToThread(&readThread);
            QObject::connect(&readThread,&QThread::finished,readOwner,&QObject::deleteLater);readThread.start();
            const auto tracePath=qEnvironmentVariable("CORSA_TEST_IPC_TRACE");
            const auto configPath=parser.value("ipc-status-config");
            const auto mainId=QString::number(reinterpret_cast<quintptr>(QThread::currentThreadId()));
            QMetaObject::invokeMethod(readOwner,[&,tracePath,mainId,configPath]{
                auto* manager=new UsbDeviceManager(readOwner);auto* broker=new CAN_TX_Broker(readOwner);
                auto* ring=new BOUNDED_Ring<T_STORED_CAN_Frame>(64);
                auto* stream=new CAN_Stream_Service(ring,readOwner);
                auto options=IpcRead::Options::load(configPath);auto* reader=new IpcStatusReader(broker,options,readOwner);
                auto* device=new UsbDeviceManager::Device;device->thread=new QThread;device->worker=new UsbSerialWorker("FAKE_IPC_B");
                manager->devices_.insert("FAKE_IPC_B",device);manager->attachRx(device,"FAKE_IPC_B");auto* worker=device->worker;
                QObject::connect(manager,&UsbDeviceManager::sessionAuthorized,reader,&IpcStatusReader::authorize);
                QObject::connect(manager,&UsbDeviceManager::sessionInvalidated,reader,&IpcStatusReader::invalidate);
                QObject::connect(manager,&UsbDeviceManager::txCapabilitiesChanged,reader,&IpcStatusReader::setCapabilities);
                QObject::connect(manager,&UsbDeviceManager::txCapabilitiesChanged,broker,&CAN_TX_Broker::set_tx_mask);
                QObject::connect(manager,&UsbDeviceManager::frameReceived,stream,&CAN_Stream_Service::accept_usb_frame);
                QObject::connect(stream,&CAN_Stream_Service::frame_received,reader,&IpcStatusReader::acceptFrame);
                QObject::connect(reader,&IpcStatusReader::changed,&fixture.bridge,&VehicleStateBridge::enqueueIpcStatus,Qt::DirectConnection);
                QObject::connect(broker,&CAN_TX_Broker::request_ready,manager,&UsbDeviceManager::sendTx);
                QObject::connect(broker,&CAN_TX_Broker::tx_event,reader,&IpcStatusReader::observeTx);
                auto payloads=std::make_shared<QJsonArray>();auto threes=std::make_shared<int>(0);auto fives=std::make_shared<int>(0);auto sequence=std::make_shared<quint16>(0);
                const auto networkId=QString::number(reinterpret_cast<quintptr>(QThread::currentThreadId()));
                worker->writable_=[]{return true;};worker->activeBaud_=1000000;worker->clock_.start();
                worker->writer_=[&,worker,payloads,threes,fives,sequence](const QByteArray& bytes)->qint64{
                    usbv2::Control tx;if(!usbv2::decodeControl(reinterpret_cast<const quint8*>(bytes.constData()),bytes.size(),tx))return -1;
                    const auto data=QByteArray(reinterpret_cast<const char*>(tx.payload.data()+26),8);payloads->append(QString::fromLatin1(data.toHex()));
                    usbv2::CanRx rx;rx.role=usbv2::Role::CanMulti;rx.bus=2;rx.raw.dlc=8;bool deliver=false;
                    if(data==QByteArray::fromHex("021A9AAAAAAAAAAA")){rx.raw.id=0x655;rx.raw.data={4,0x5A,0x9A,0x20,4};deliver=true;}
                    else if(data==QByteArray::fromHex("03AA0103AAAAAAAA")){
                        ++*threes;rx.raw.id=0x555;rx.raw.data={3,0,0,4,0xA0,0x20,4};deliver=*threes<=2;
                        if(*threes==2){rx.raw.data[5]=0;QMetaObject::invokeMethod(&app,[]{QThread::msleep(1100);},Qt::QueuedConnection);}
                    }else if(data==QByteArray::fromHex("03AA0105AAAAAAAA")){++*fives;rx.raw.id=0x555;rx.raw.data={5,0,0,0};deliver=*fives==1;}
                    else return -1;
                    if(deliver){rx.sequence=++*sequence;rx.deltaTimeMs=500;std::array<quint8,usbv2::kCanRxSize> wire{};usbv2::encodeCanRx(rx,wire);QTimer::singleShot(0,worker,[worker,wire]{for(auto byte:wire)worker->ingestByte(byte,0);});}
                    return bytes.size();
                };
                reader->start();usbv2::Hello hello;hello.role=usbv2::Role::CanMulti;hello.hardwareId=84461904674736ULL;hello.bootEpoch=10;hello.sessionToken=20;hello.capabilities=0x60F;hello.availableBusMask=6;hello.busCount=2;hello.buses[0]={1,95238};hello.buses[1]={2,33333};
                std::array<quint8,usbv2::kControlMaxSize> wire{};std::size_t count=0;usbv2::encodeHello(hello,wire,count);for(std::size_t i=0;i<count;++i)worker->ingestByte(wire[i],0);
                QObject::connect(&app,&QCoreApplication::aboutToQuit,&app,[&,reader,manager,ring,payloads,networkId,tracePath,mainId,configPath]{
                    QMetaObject::invokeMethod(readOwner,[=]{reader->stop();manager->stop();if(!tracePath.isEmpty()){QFile out(tracePath);if(out.open(QIODevice::WriteOnly))out.write(QJsonDocument(QJsonObject{{"network_thread",networkId},{"main_thread",mainId},{"config_path",configPath},{"payloads",*payloads}}).toJson());}},Qt::BlockingQueuedConnection);
                    readThread.quit();readThread.wait();delete ring;
                },Qt::DirectConnection);
            },Qt::BlockingQueuedConnection);
        }
        if(qEnvironmentVariableIsSet("CORSA_TEST_FUEL_V46")) {
            fixture.lose(true);fixture.lose(false);fixture.drain();
            QTimer::singleShot(400,&app,[&]{fixture.hello(false);fixture.sw(2816);fixture.drain();});
            QTimer::singleShot(900,&app,[&]{fixture.hello(true);fixture.hs(246,0x82);fixture.drain();});
            QTimer::singleShot(1200,&app,[&]{fixture.hs(0,0);fixture.drain();});
            QTimer::singleShot(1600,&app,[&]{fixture.hs(0);fixture.drain();});
            QTimer::singleShot(1900,&app,[&]{fixture.lose(true);fixture.drain();});
            QTimer::singleShot(2300,&app,[&]{fixture.lose(false);fixture.drain();});
            QTimer::singleShot(2700,&app,[&]{fixture.hello(true);fixture.hs(153);fixture.drain();});
        }
        if(parser.isSet("block-main-for-test"))QTimer::singleShot(250,&app,[]{QThread::msleep(9000);});
        QTimer::singleShot(10000,&app,&QCoreApplication::quit);
        return app.exec();
    }
    auto sensors=FrontendIpc::snapshot(state).value("sensors").toObject();
    if(sensors.value("rpm").toObject().value("available").toBool())return 1;
    state.setRpm(7000,true,100);state.setTemperatureCelsius(91,true,100);
    state.setSpeedKmh(0,true,100);
    state.setIndicator("high_beam_enabled",false,100);
    auto snap=FrontendIpc::snapshot(state);
    auto lamp=snap.value("indicators").toObject().value("high_beam_enabled").toObject();
    if(!lamp.value("available").toBool() || lamp.value("value").toBool() || !lamp.value("value").isBool())return 1;
    QEventLoop loop;QTimer::singleShot(180,&loop,&QEventLoop::quit);loop.exec();
    if(state.rpmAvailable() || state.temperatureAvailable() || state.speedAvailable())return 1;
    state.setRpm(7000,true);state.setTemperatureCelsius(91,true);
    state.invalidateSources(6);
    if(!state.rpmAvailable() || !state.temperatureAvailable())return 1;
    state.invalidateSources(1);
    if(state.rpmAvailable() || state.temperatureAvailable())return 1;
    CorsaV28Decoder decoder;VehicleStateBridge bridge(nullptr,&state);
    QObject::connect(&decoder,&CorsaV28Decoder::updateReady,&bridge,&VehicleStateBridge::applyCanUpdate);
    T_RAW_CAN_Frame rpm;rpm.bus=0;rpm.can_id=0xC9;rpm.dlc=8;rpm.data={0x80,0x29,0xD7,0,0xFF,0x50,0,0};
    decoder.acceptFrame(rpm);decoder.invalidateSources(1);
    QMetaObject::invokeMethod(&decoder,"flush",Qt::DirectConnection);
    if(state.rpmAvailable())return 1;
    V28CanUpdate delayed;delayed.rpm_updated=true;delayed.rpm_available=true;delayed.rpm=7000;
    delayed.rpm_received_at=std::chrono::steady_clock::now()-std::chrono::milliseconds(1100);
    bridge.applyCanUpdate(delayed);
    if(state.rpmAvailable())return 1;
    std::cout<<"IPC typed snapshots / per-source expiry / reset PASS\n";
    return 0;
}
