#include "util/coalesced_diagnostics.h"
#include "GLOBAL.h"
#include "can/can_stream_service.h"
#include "diagnostics/can_tx_broker.h"
#include "diagnostics/gvret_server.h"
#include "diagnostics/elm327_server.h"
#include "final/corsa_v28_decoder.h"
#include "final/log_service.h"
#include "final/vehicle_state.h"
#include "final/vehicle_state_bridge.h"
#include "state/device_registry.h"
#include "state/state_store.h"
#include "storage/disk_logger.h"
#include "storage/can_frame_logger.h"
#include "util/startup_log.h"
#include "usb/usb_device_manager.h"
#include "audio/audio_service_client.h"
#include "release_version.h"
#include "final/frontend_ipc.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonObject>
#include <QMetaObject>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QLibraryInfo>
#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif


namespace
{
constexpr std::size_t CAN_STORAGE_QUEUE_CAPACITY = 32768;
}

int main(int argc,char* argv[])
{
    QCoreApplication application(argc,argv);
    application.setApplicationName(QStringLiteral("Corsa FINAL V1"));
    application.setApplicationVersion(
        QString::fromLatin1(CorsaFinalRelease::PRODUCT_VERSION));
    STARTUP_LOG::write(QStringLiteral("Corsa FINAL V1 application created"));
#ifdef Q_OS_WIN
    wchar_t qt_path[32768] = {};
    GetModuleFileNameW(GetModuleHandleW(L"Qt6Core.dll"),qt_path,32768);
    STARTUP_LOG::write(QStringLiteral("Backend Qt library: %1").arg(QString::fromWCharArray(qt_path)));
#endif
    qRegisterMetaType<T_CLIENT>();
    qRegisterMetaType<T_Packet>();
    qRegisterMetaType<T_CAN_STREAM_Epoch>();
    qRegisterMetaType<T_CAN_STREAM_Stats>();
    qRegisterMetaType<T_CAN_TX_Request>();
    qRegisterMetaType<T_CAN_TX_Result>();
    qRegisterMetaType<T_CAN_BUS_Lifecycle>();
    qRegisterMetaType<V28CanUpdate>();

    // Включение отладочного лога через параметр запуска -d или --debug
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({{"d","debug"},"Enable debug mode"});
    const QCommandLineOption run_duration_option(
        QStringLiteral("run-duration-seconds"),
        QStringLiteral("Quit cleanly after 1..300 seconds"),
        QStringLiteral("seconds"));
    const QCommandLineOption offline_smoke_option(
        QStringLiteral("offline-smoke"),
        QStringLiteral("Backend IPC smoke only; "
                       "no USB, CAN, network listeners or audio connections"));
    const QCommandLineOption no_gvret_option(
        QStringLiteral("no-gvret"),
        QStringLiteral("Disable the GVRET TCP server"));
    const QCommandLineOption gvret_bind_option(
        QStringLiteral("gvret-bind"),
        QStringLiteral("GVRET bind address"),
        QStringLiteral("address"),QStringLiteral("127.0.0.1"));
    const QCommandLineOption gvret_port_option(
        QStringLiteral("gvret-port"),
        QStringLiteral("GVRET TCP port"),
        QStringLiteral("port"),QStringLiteral("23"));
    const QCommandLineOption no_elm_option(
        QStringLiteral("no-elm"),
        QStringLiteral("Disable the ELM327 TCP server"));
    const QCommandLineOption elm_bind_option(
        QStringLiteral("elm-bind"),
        QStringLiteral("ELM327 bind address"),
        QStringLiteral("address"),QStringLiteral("127.0.0.1"));
    const QCommandLineOption elm_port_option(
        QStringLiteral("elm-port"),
        QStringLiteral("ELM327 TCP port"),
        QStringLiteral("port"),QStringLiteral("35000"));
    const QCommandLineOption elm_bus_option(
        QStringLiteral("elm-bus"),
        QStringLiteral("ELM327 CAN bus (0, 1 or 2; TX requires device capability)"),
        QStringLiteral("bus"),QStringLiteral("0"));
    const QCommandLineOption elm_timeout_option(
        QStringLiteral("elm-timeout-ms"),
        QStringLiteral("ELM327 response timeout in milliseconds"),
        QStringLiteral("milliseconds"),QStringLiteral("1000"));
    const QCommandLineOption ipc_option("ipc-name","Private frontend pipe","name");
    const QCommandLineOption parent_option("parent-pid","Frontend process id","pid");
    const QCommandLineOption ipc_status_config("ipc-status-config","Vehicle IPC status configuration","path",
        QDir(QCoreApplication::applicationDirPath()).filePath("../vehicle.ini"));
    parser.addOption(ipc_status_config);
    parser.addOption(ipc_option);
    parser.addOption(parent_option);
    parser.addOptions({
        run_duration_option,offline_smoke_option,
        no_gvret_option,gvret_bind_option,gvret_port_option,
        no_elm_option,elm_bind_option,elm_port_option,
        elm_bus_option,elm_timeout_option});
    parser.process(application);
    DEBUG = parser.isSet("debug");
    const bool offline_smoke = parser.isSet(offline_smoke_option);

    const bool gvret_enabled = !parser.isSet(no_gvret_option);
    const bool elm_enabled = !parser.isSet(no_elm_option);
    const QHostAddress gvret_address(parser.value(gvret_bind_option));
    const QHostAddress elm_address(parser.value(elm_bind_option));
    bool gvret_port_ok = false;
    bool elm_port_ok = false;
    bool elm_bus_ok = false;
    bool elm_timeout_ok = false;
    const uint gvret_port_value =
        parser.value(gvret_port_option).toUInt(&gvret_port_ok);
    const uint elm_port_value =
        parser.value(elm_port_option).toUInt(&elm_port_ok);
    const uint elm_bus_value =
        parser.value(elm_bus_option).toUInt(&elm_bus_ok);
    const int elm_timeout_value =
        parser.value(elm_timeout_option).toInt(&elm_timeout_ok);
    if ((gvret_enabled && (gvret_address.isNull() || !gvret_port_ok ||
                           gvret_port_value == 0 || gvret_port_value > 65535)) ||
        (elm_enabled && (elm_address.isNull() || !elm_port_ok ||
                         elm_port_value == 0 || elm_port_value > 65535 ||
                         !elm_bus_ok || elm_bus_value > 2 ||
                         !elm_timeout_ok || elm_timeout_value < 20 ||
                         elm_timeout_value > 5000)))
    {
        qCritical() << "Invalid listener configuration";
        return 2;
    }

    int run_duration_seconds = 0;
    if (parser.isSet(run_duration_option))
    {
        bool duration_ok = false;
        run_duration_seconds =
            parser.value(run_duration_option).toInt(&duration_ok,10);
        if (!duration_ok || run_duration_seconds < 1 ||
            run_duration_seconds > 300)
        {
            qCritical()
                << "[ACCEPTANCE] --run-duration-seconds must be 1..300";
            return 2;
        }
    }

    // One live Core state remains the owner of decoded device telemetry.
    STATE_Store state_store;
    state_store.set_connected(T_CLIENT::CORE,true);

    // QML receives only presentation state.  The bridge runs in this GUI
    // thread; the CAN decoder below delivers a coalesced queued update.
    VehicleState vehicle_state;
    VehicleStateBridge vehicle_state_bridge(&state_store,&vehicle_state);
    LogService log_service;
    QObject::connect(
        &state_store,
        &STATE_Store::state_updated,
        &vehicle_state_bridge,
        &VehicleStateBridge::syncFromCore);
    vehicle_state_bridge.syncFromCore();
    AudioServiceClient audio_service;
    QString last_artwork_key;
    QObject::connect(&audio_service, &AudioServiceClient::statusReceived,
                     &application,
                     [&vehicle_state, &audio_service, &last_artwork_key]
                     (const AudioMediaSnapshot& snapshot)
    {
        vehicle_state.setMultimediaConnected(true);
        vehicle_state.setMediaTitle(snapshot.title);
        vehicle_state.setMediaArtist(snapshot.artist);
        vehicle_state.setMediaAlbum(snapshot.album);
        vehicle_state.setPlaybackState(snapshot.playbackState);
        vehicle_state.setMediaDurationMs(snapshot.durationMs);
        vehicle_state.setMediaPositionMs(snapshot.positionMs);
        vehicle_state.setMediaVolume(snapshot.volume);
        vehicle_state.setMediaOutputVolume(snapshot.outputVolume);
        vehicle_state.setMediaMuted(snapshot.muted);
        const QString artwork_key = snapshot.title + QLatin1Char('\n') +
            snapshot.artist + QLatin1Char('\n') + snapshot.album;
        if (artwork_key != last_artwork_key)
        {
            last_artwork_key = artwork_key;
            vehicle_state.setMediaArtwork({});
            if (!snapshot.title.isEmpty() || !snapshot.artist.isEmpty())
                audio_service.requestArtwork();
        }
    });
    QObject::connect(&audio_service, &AudioServiceClient::artworkReceived,
                     &application,
                     [&vehicle_state](const QByteArray& bytes, const QString& type)
    {
        vehicle_state.setMediaArtwork(QStringLiteral("data:%1;base64,%2")
            .arg(type, QString::fromLatin1(bytes.toBase64())));
    });
    QObject::connect(&audio_service, &AudioServiceClient::artworkUnavailable,
                     &application,
                     [&vehicle_state](const QString&)
    { vehicle_state.setMediaArtwork({}); });
    QObject::connect(&audio_service, &AudioServiceClient::eventReceived,
                     &application,
                     [&audio_service](const QJsonObject&)
    { audio_service.requestStatus(); });
    QObject::connect(&audio_service, &AudioServiceClient::requestFailed,
                     &application,
                     [&vehicle_state](const QString& operation, const QString&)
    { if (operation == QStringLiteral("status"))
          vehicle_state.setMultimediaConnected(false); });

    FrontendIpc frontend(&vehicle_state);
    frontend.setReady(false);
    bool parent_ok = false;
    const qint64 parent_pid = parser.value(parent_option).toLongLong(&parent_ok);
    if (!parent_ok || !frontend.start(parser.value(ipc_option), parent_pid)) {
        STARTUP_LOG::write(QStringLiteral("Frontend IPC authentication failed"));
        return 4;
    }
    STARTUP_LOG::write(QStringLiteral("Frontend IPC authenticated"));
    if (offline_smoke) {
        frontend.setReady(true);
        STARTUP_LOG::write(QStringLiteral("Backend offline smoke: external I/O disabled"));
        if (run_duration_seconds > 0)
            QTimer::singleShot(run_duration_seconds*1000, &application, &QCoreApplication::quit);
        return application.exec();
    }

    audio_service.startPolling();
    audio_service.startEventStream();

    // Лог лежит рядом с программой и спокойно продолжается после гибернации
    const QString log_path = QDir(
        QCoreApplication::applicationDirPath()).filePath(
            QStringLiteral("logs/telemetry.sqlite"));
    const QString telemetry_session_id =
        QUuid::createUuid().toString(QUuid::WithoutBraces);
    bool disk_logger_ready = false;
    BOUNDED_Ring<T_STORED_CAN_Frame> can_storage_ring(CAN_STORAGE_QUEUE_CAPACITY);
    QThread network_thread;
    QThread storage_thread;
    network_thread.setObjectName(QStringLiteral("CORE network"));
    storage_thread.setObjectName(QStringLiteral("CORE CAN storage"));

    CAN_Stream_Service* can_stream = new CAN_Stream_Service(&can_storage_ring);
    CAN_TX_Broker* tx_broker = new CAN_TX_Broker;
    auto* ipc_reader=new IpcStatusReader(tx_broker,IpcRead::Options::load(parser.value(ipc_status_config)));
    UsbDeviceManager* usb_manager = new UsbDeviceManager;
    tx_broker->set_dispatch_admission([usb_manager](quint8 bus){return usb_manager->txAdmissionDelayMs(bus);});
    GVRET_Server* gvret_server = new GVRET_Server;
    gvret_server->set_debug(DEBUG);
    ELM327_Server* elm_server = new ELM327_Server(
        static_cast<std::uint8_t>(elm_bus_value),elm_timeout_value);
    elm_server->set_tx_broker(tx_broker);
    DISK_Logger* disk_logger = new DISK_Logger;
    CAN_Frame_Logger* can_logger = new CAN_Frame_Logger(&can_storage_ring);
    CorsaV28Decoder* v28_decoder = new CorsaV28Decoder;
    can_stream->moveToThread(&network_thread);
    tx_broker->moveToThread(&network_thread);
    ipc_reader->moveToThread(&network_thread);
    usb_manager->moveToThread(&network_thread);
    gvret_server->moveToThread(&network_thread);
    elm_server->moveToThread(&network_thread);
    v28_decoder->moveToThread(&network_thread);
    disk_logger->moveToThread(&storage_thread);
    can_logger->moveToThread(&storage_thread);
    STARTUP_LOG::write(QStringLiteral("Сетевые и storage объекты созданы"));

    QObject::connect(&network_thread,&QThread::finished,
                     can_stream,&QObject::deleteLater);
    QObject::connect(&network_thread,&QThread::finished,
                     tx_broker,&QObject::deleteLater);
    QObject::connect(&network_thread,&QThread::finished,ipc_reader,&QObject::deleteLater);
    QObject::connect(&network_thread,&QThread::started,ipc_reader,&IpcStatusReader::start);
    QObject::connect(usb_manager,&UsbDeviceManager::sessionAuthorized,ipc_reader,&IpcStatusReader::authorize,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::sessionInvalidated,ipc_reader,&IpcStatusReader::invalidate,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::txCapabilitiesChanged,ipc_reader,&IpcStatusReader::setCapabilities,Qt::DirectConnection);
    QObject::connect(tx_broker,&CAN_TX_Broker::tx_event,ipc_reader,&IpcStatusReader::observeTx,Qt::DirectConnection);
    QObject::connect(can_stream,&CAN_Stream_Service::frame_received,ipc_reader,&IpcStatusReader::acceptFrame,Qt::DirectConnection);
    QObject::connect(ipc_reader,&IpcStatusReader::changed,&vehicle_state_bridge,&VehicleStateBridge::enqueueIpcStatus,Qt::DirectConnection);
    QObject::connect(&network_thread,&QThread::finished,
                     usb_manager,&QObject::deleteLater);
    QObject::connect(&network_thread,&QThread::finished,
                     gvret_server,&QObject::deleteLater);
    QObject::connect(&network_thread,&QThread::finished,
                     elm_server,&QObject::deleteLater);
    QObject::connect(&network_thread,&QThread::finished,
                     v28_decoder,&QObject::deleteLater);
    QObject::connect(&storage_thread,&QThread::finished,
                     disk_logger,&QObject::deleteLater);
    QObject::connect(&storage_thread,&QThread::finished,
                     can_logger,&QObject::deleteLater);

    QObject::connect(&network_thread,&QThread::started,
                     can_stream,&CAN_Stream_Service::start);
    QObject::connect(&network_thread,&QThread::started,
                     usb_manager,&UsbDeviceManager::start);
    QObject::connect(usb_manager,&UsbDeviceManager::sessionChanged,
                     can_stream,[can_stream]()
    { can_stream->client_connected(T_CLIENT::CAN); },Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::sessionInvalidated,
                     &vehicle_state_bridge,&VehicleStateBridge::enqueueSourceInvalidation,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::sessionInvalidated,
                     v28_decoder,&CorsaV28Decoder::invalidateSources,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::frameReceived,
                     can_stream,&CAN_Stream_Service::accept_usb_frame,
                     Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::lifecycleReceived,
                     can_logger,&CAN_Frame_Logger::register_bus_lifecycle,
                     Qt::QueuedConnection);
    // Raw CAN остаётся внутри network/storage потоков и не создаёт одно
    // событие GUI на каждый автомобильный кадр.
    QObject::connect(
        can_stream,&CAN_Stream_Service::frame_received,
        gvret_server,&GVRET_Server::accept_frame,Qt::DirectConnection);
    QObject::connect(
        can_stream,&CAN_Stream_Service::frame_received,
        elm_server,&ELM327_Server::accept_frame,Qt::DirectConnection);
    QObject::connect(
        can_stream,&CAN_Stream_Service::frame_received,
        v28_decoder,&CorsaV28Decoder::acceptFrame,Qt::DirectConnection);
    QObject::connect(
        v28_decoder,&CorsaV28Decoder::updateReady,
        &vehicle_state_bridge,&VehicleStateBridge::enqueueCanUpdate,
        Qt::DirectConnection);
    QObject::connect(
        gvret_server,&GVRET_Server::can_tx_requested,
        tx_broker,
        [tx_broker,gvret_server](quint64 token,std::uint8_t bus,std::uint8_t flags,
                    std::uint32_t id,const QByteArray& data,std::uint8_t dlc)
        {
            tx_broker->submit(
                DiagnosticSource::Gvret,token,bus,flags,id,data,dlc,gvret_server->connection_generation(),0);
        },Qt::DirectConnection);
    QObject::connect(
        elm_server,&ELM327_Server::can_tx_requested,
        tx_broker,
        [tx_broker,elm_server](quint64 token,std::uint8_t bus,std::uint8_t flags,
                    std::uint32_t id,const QByteArray& data,std::uint8_t dlc)
        {
            tx_broker->submit(
                DiagnosticSource::Elm,token,bus,flags,id,data,dlc,elm_server->connection_generation(),token);
        },Qt::DirectConnection);
    QObject::connect(
        tx_broker,&CAN_TX_Broker::request_ready,
        usb_manager,&UsbDeviceManager::sendTx,Qt::DirectConnection);
    QObject::connect(gvret_server,&GVRET_Server::correlated_tx_requested,tx_broker,
        [tx_broker](quint64 token,quint64 gen,quint64 clientId,quint8 bus,quint8 flags,quint32 id,const QByteArray& data,quint8 dlc){
            tx_broker->submit(DiagnosticSource::Gvret,token,bus,flags,id,data,dlc,gen,clientId);},Qt::DirectConnection);
    QObject::connect(gvret_server,&GVRET_Server::client_session_closed,tx_broker,
        [tx_broker](quint64 gen){tx_broker->cancel_client(DiagnosticSource::Gvret,gen);},Qt::DirectConnection);
    QObject::connect(elm_server,&ELM327_Server::client_session_closed,tx_broker,
        [tx_broker](quint64 gen){tx_broker->cancel_client(DiagnosticSource::Elm,gen);},Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::txCapabilitiesChanged,gvret_server,&GVRET_Server::set_tx_mask,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::txCapabilitiesChanged,tx_broker,&CAN_TX_Broker::set_tx_mask,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::sessionInvalidated,tx_broker,&CAN_TX_Broker::invalidate_buses,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::healthStatusChanged,gvret_server,&GVRET_Server::update_health,Qt::DirectConnection);
    QObject::connect(tx_broker,&CAN_TX_Broker::tx_event,gvret_server,&GVRET_Server::accept_tx_event,Qt::DirectConnection);
    QObject::connect(tx_broker,&CAN_TX_Broker::tx_event,can_logger,&CAN_Frame_Logger::enqueue_tx_event,Qt::DirectConnection);
    QObject::connect(gvret_server,&GVRET_Server::local_tx_event,can_logger,&CAN_Frame_Logger::enqueue_tx_event,Qt::DirectConnection);
    QObject::connect(
        usb_manager,&UsbDeviceManager::txResultReceived,
        tx_broker,&CAN_TX_Broker::accept_result,Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::txCreditReleased,
        tx_broker,&CAN_TX_Broker::release_wire_credit,Qt::DirectConnection);
    QObject::connect(
        tx_broker,&CAN_TX_Broker::tx_rejected,
        elm_server,
        [elm_server](DiagnosticSource source,quint64 token,const QString& reason)
        {
            if (source == DiagnosticSource::Elm)
                elm_server->accept_tx_rejection(token,reason);
        },Qt::DirectConnection);
    QObject::connect(
        tx_broker,&CAN_TX_Broker::tx_result,
        elm_server,
        [elm_server](DiagnosticSource source,quint64 token,
                     const T_CAN_TX_Result& result)
        {
            if (source == DiagnosticSource::Elm)
                elm_server->accept_tx_result(token,result);
        },Qt::DirectConnection);
    const auto diagnostic_log=std::make_shared<CoalescedDiagnostics>(&application);
    QObject::connect(tx_broker,&CAN_TX_Broker::tx_rejected,&application,
        [diagnostic_log](DiagnosticSource source,quint64,const QString& text){diagnostic_log->submit(0,QString("TX source=%1 %2").arg(int(source)).arg(text));},Qt::DirectConnection);
    QObject::connect(gvret_server,&GVRET_Server::warning,&application,
        [diagnostic_log](const QString& text){diagnostic_log->submit(1,"GVRET "+text);},Qt::DirectConnection);
    QObject::connect(elm_server,&ELM327_Server::warning,&application,
        [diagnostic_log](const QString& text){diagnostic_log->submit(2,"ELM "+text);},Qt::DirectConnection);
    QObject::connect(gvret_server,&GVRET_Server::event_log,&application,
        [diagnostic_log](const QString& text){diagnostic_log->submit(3,text);},Qt::DirectConnection);
    QObject::connect(gvret_server,&GVRET_Server::client_connected,&application,
        [diagnostic_log]{diagnostic_log->submit(4,"GVRET client connected");},Qt::DirectConnection);
    QObject::connect(gvret_server,&GVRET_Server::client_disconnected,&application,
        [diagnostic_log]{diagnostic_log->submit(4,"GVRET client disconnected");},Qt::DirectConnection);
    QObject::connect(elm_server,&ELM327_Server::client_connected,&application,
        [diagnostic_log]{diagnostic_log->submit(4,"ELM client connected");},Qt::DirectConnection);
    QObject::connect(elm_server,&ELM327_Server::client_disconnected,&application,
        [diagnostic_log]{diagnostic_log->submit(4,"ELM client disconnected");},Qt::DirectConnection);
    QObject::connect(
        can_stream,
        &CAN_Stream_Service::epoch_started,
        can_logger,
        &CAN_Frame_Logger::register_epoch,
        Qt::QueuedConnection);
    QObject::connect(
        can_stream,
        &CAN_Stream_Service::lifecycle_received,
        can_logger,
        &CAN_Frame_Logger::register_bus_lifecycle,
        Qt::QueuedConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::txResultReceived,&application,
        [diagnostic_log](const T_CAN_TX_Result& r,qint64){diagnostic_log->submit(7,
            QString("TX id=%1 bus=%2 raw=%3 outcome=%4 %5").arg(r.request_id).arg(r.bus).arg(r.raw_usb_code).arg(int(r.outcome)).arg(r.reason));},Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::warning,&application,
        [diagnostic_log](const QString& text){diagnostic_log->submit(5,text);},Qt::DirectConnection);
    QObject::connect(usb_manager,&UsbDeviceManager::diagnostic,&application,
        [diagnostic_log](const QString& text){const int key=text.contains("HELLO accepted")?(text.contains("role=1")?8:9):6;
            diagnostic_log->submit(key,text);},Qt::DirectConnection);

    QObject::connect(
        disk_logger,
        &DISK_Logger::storage_error,
        &application,
        [diagnostic_log](const QString& error)
        {
            diagnostic_log->submit(10,QStringLiteral("[DISK] ")+error);
        },Qt::DirectConnection);
    QObject::connect(
        disk_logger,
        &DISK_Logger::storage_records_dropped,
        &application,
        [diagnostic_log](quint64 count)
        {
            diagnostic_log->submit(11,QStringLiteral("[DISK] Dropped telemetry records"),count);
        },Qt::DirectConnection);
    QObject::connect(
        can_logger,
        &CAN_Frame_Logger::storage_error,
        &application,
        [diagnostic_log](const QString& error)
        {
            diagnostic_log->submit(12,QStringLiteral("[CAN_DB] ")+error);
        },Qt::DirectConnection);
    QObject::connect(
        can_logger,
        &CAN_Frame_Logger::storage_frames_dropped,
        &application,
        [diagnostic_log](quint64 count)
        {
            diagnostic_log->submit(13,QStringLiteral("[CAN_DB] Dropped RAW CAN frames"),count);
        },Qt::DirectConnection);
    QObject::connect(
        can_stream,
        &CAN_Stream_Service::stats_updated,
        &application,
        [](const T_CAN_STREAM_Stats& stats)
        {
            CORSA_DEBUG_LOG << "[CAN] epoch" << stats.current_epoch
                            << "bus0" << stats.frames_received[0]
                            << "bus1" << stats.frames_received[1]
                            << "missing" << stats.sequence_missing[0] +
                                               stats.sequence_missing[1]
                            << "queue" << stats.queue_size
                            << "drop-oldest" << stats.queue_dropped_oldest;
        });

    // При нормальном закрытии добиваем последнюю транзакцию сразу
    QObject::connect(
        &application,
        &QCoreApplication::aboutToQuit,
        &application,
        [disk_logger,gvret_server,elm_server,can_logger,usb_manager,tx_broker,ipc_reader,
         &network_thread,&storage_thread,diagnostic_log]()
        {
            STARTUP_LOG::write(QStringLiteral("Graceful shutdown started"));
            if (network_thread.isRunning())
            {
                QMetaObject::invokeMethod(ipc_reader,&IpcStatusReader::stop,Qt::BlockingQueuedConnection);
                QMetaObject::invokeMethod(tx_broker,&CAN_TX_Broker::shutdown,Qt::BlockingQueuedConnection);
                QMetaObject::invokeMethod(
                    usb_manager,&UsbDeviceManager::stop,
                    Qt::BlockingQueuedConnection);
                QMetaObject::invokeMethod(
                    gvret_server,&GVRET_Server::stop,
                    Qt::BlockingQueuedConnection);
                QMetaObject::invokeMethod(
                    elm_server,&ELM327_Server::stop,
                    Qt::BlockingQueuedConnection);
            }
            if (storage_thread.isRunning())
            {
                QMetaObject::invokeMethod(
                    disk_logger,&DISK_Logger::stop,Qt::BlockingQueuedConnection);
                QMetaObject::invokeMethod(
                    can_logger,&CAN_Frame_Logger::stop,Qt::BlockingQueuedConnection);
            }
            network_thread.quit();
            storage_thread.quit();
            network_thread.wait();
            storage_thread.wait();
            diagnostic_log->flushPending();
            STARTUP_LOG::write(QStringLiteral("Graceful shutdown complete"));
        });

    storage_thread.start();
    QMetaObject::invokeMethod(
        disk_logger,
        [disk_logger,log_path,telemetry_session_id,&disk_logger_ready]()
        {
            disk_logger->start(log_path,telemetry_session_id);
            disk_logger_ready = disk_logger->ready();
        },
        Qt::BlockingQueuedConnection);
    STARTUP_LOG::write(QStringLiteral("Storage thread запущен"));

    STARTUP_LOG::write(
        disk_logger_ready ? QStringLiteral("Основная SQLite открыта")
                          : QStringLiteral("Основная SQLite недоступна"));
    if (!disk_logger_ready)
        qWarning() << "[DISK] Running without telemetry persistence";

    bool can_storage_ready = false;
    QMetaObject::invokeMethod(
        can_logger,
        [can_logger,log_path,telemetry_session_id,&can_storage_ready]()
        {
            can_logger->start(log_path,telemetry_session_id);
            can_storage_ready = can_logger->ready();
        },
        Qt::BlockingQueuedConnection);
    if (!can_storage_ready)
        qWarning() << "[CAN_DB] Работаем без записи raw CAN на диск";
    STARTUP_LOG::write(
        can_storage_ready ? QStringLiteral("CAN SQLite готова")
                          : QStringLiteral("CAN SQLite недоступна"));

    // The CAN socket must keep draining while SQLite and antivirus activity
    // compete for CPU/disk time.  This thread is event-driven (not a busy
    // loop), so elevated scheduling protects the receive window without
    // starving the GUI or storage worker between readyRead events.
    network_thread.start(QThread::HighPriority);
    STARTUP_LOG::write(QStringLiteral("Network thread запущен"));

    bool gvret_started = !gvret_enabled;
    bool elm_started = !elm_enabled;
    QMetaObject::invokeMethod(
        can_stream,
        [gvret_server,elm_server,gvret_enabled,elm_enabled,
         gvret_address,elm_address,gvret_port_value,elm_port_value,
         &gvret_started,&elm_started]()
        {
            if (gvret_enabled)
                gvret_started = gvret_server->start(
                    gvret_address,static_cast<quint16>(gvret_port_value));
            if (elm_enabled)
                elm_started = elm_server->start(
                    elm_address,static_cast<quint16>(elm_port_value));
        },
        Qt::BlockingQueuedConnection);
    if (!gvret_started || !elm_started)
    {
        qCritical() << "Failed to start diagnostic server(s): GVRET"
                    << gvret_started << "ELM" << elm_started;
        QMetaObject::invokeMethod(
            gvret_server,&GVRET_Server::stop,Qt::BlockingQueuedConnection);
        QMetaObject::invokeMethod(
            elm_server,&ELM327_Server::stop,Qt::BlockingQueuedConnection);
        QMetaObject::invokeMethod(
            disk_logger,&DISK_Logger::stop,Qt::BlockingQueuedConnection);
        QMetaObject::invokeMethod(
            can_logger,&CAN_Frame_Logger::stop,Qt::BlockingQueuedConnection);
        network_thread.quit();
        storage_thread.quit();
        network_thread.wait();
        storage_thread.wait();
        diagnostic_log->flushPending();
        return 1;
    }
    if (gvret_enabled)
    {
        const QString endpoint = QStringLiteral("GVRET listening on %1:%2")
            .arg(gvret_address.toString()).arg(gvret_port_value);
        STARTUP_LOG::write(endpoint);
        qInfo().noquote() << endpoint;
    }
    if (elm_enabled)
    {
        const QString endpoint = QStringLiteral("ELM327 listening on %1:%2")
            .arg(elm_address.toString()).arg(elm_port_value);
        STARTUP_LOG::write(endpoint);
        qInfo().noquote() << endpoint;
    }
    if (run_duration_seconds > 0)
    {
        QTimer::singleShot(
            run_duration_seconds * 1000,
            Qt::PreciseTimer,
            &application,
            &QCoreApplication::quit);
    }
    frontend.setReady(true);
    return application.exec();
}
