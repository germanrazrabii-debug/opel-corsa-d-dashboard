#include "frontend_ipc.h"
#include "presentation_clock.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QUuid>
#include <QElapsedTimer>
#include <thread>
#include <cstdlib>
#include <algorithm>
#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <errno.h>
#endif

namespace {
constexpr qint64 MAX_FRAME = 1024 * 1024;
bool parentAlive(qint64 pid) {
#ifdef Q_OS_WIN
    HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!handle) return false;
    const bool alive = WaitForSingleObject(handle, 0) == WAIT_TIMEOUT;
    CloseHandle(handle);
    return alive;
#else
    return kill(pid, 0) == 0 || errno == EPERM;
#endif
}
double monotonicMs() {
    return PresentationClock::nowMs();
}
QJsonObject value(double number, bool available, int ttl) {
    available = available && ttl > 0;
    QJsonObject result{{"available", available},{"ttl_ms", available ? ttl : 0}};
    if (available) result.insert("value", number);
    return result;
}
}

FrontendIpc::FrontendIpc(VehicleState* state, QObject* parent)
    : QObject(parent), state_(state) {
    socket_.setReadBufferSize(4096);
    timer_.setInterval(100);
    connect(&timer_, &QTimer::timeout, this, &FrontendIpc::publish);
    connect(&socket_, &QLocalSocket::readyRead, this, &FrontendIpc::readControl);
    connect(&socket_, &QLocalSocket::disconnected, this, &FrontendIpc::fail);
}

FrontendIpc::~FrontendIpc() {
    if (parent_watch_stop_) parent_watch_stop_->store(true);
}

bool FrontendIpc::start(const QString& name, qint64 parent_pid) {
    token_ = qEnvironmentVariable("CORSA_IPC_TOKEN");
    if (!name.startsWith("corsa-") || name.size() > 128 || token_.size() != 64
        || parent_pid <= 0 || !parentAlive(parent_pid)) return false;
    parent_pid_ = parent_pid;
    session_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    socket_.connectToServer(name);
    if (!socket_.waitForConnected(3000)) return false;
    // readyRead is connected only after the synchronous authentication exchange.
    disconnect(&socket_, &QLocalSocket::readyRead, this, &FrontendIpc::readControl);
    const QJsonObject hello{{"type","hello"},{"version",1},{"token",token_},{"session",session_},{"ready",ready_}};
    socket_.write(QJsonDocument(hello).toJson(QJsonDocument::Compact) + '\n');
    if (socket_.bytesToWrite() && !socket_.waitForBytesWritten(1000)) return false;
    QElapsedTimer deadline; deadline.start();
    while (!socket_.canReadLine()) {
        const int remaining = 3000-static_cast<int>(deadline.elapsed());
        if (socket_.bytesAvailable()>4096 || remaining<=0 || !socket_.waitForReadyRead(remaining)) return false;
    }
    const QByteArray line = socket_.readLine(4097);
    const auto ack = QJsonDocument::fromJson(line).object();
    if (line.size() > 4096 || !line.endsWith('\n') || ack.value("type") != "accept"
        || ack.value("version").toInt() != 1 || ack.value("token").toString() != token_) return false;
    connect(&socket_, &QLocalSocket::readyRead, this, &FrontendIpc::readControl);
    // This watcher also covers a blocked main thread during native startup.
    parent_watch_stop_=std::make_shared<std::atomic_bool>(false);
    const auto stop=parent_watch_stop_;
    auto* application=QCoreApplication::instance();
    std::thread([stop,parent_pid,application] {
        while (!stop->load()) {
            if (!parentAlive(parent_pid)) {
                QMetaObject::invokeMethod(application,[]{QCoreApplication::exit(4);},Qt::QueuedConnection);
                std::this_thread::sleep_for(std::chrono::seconds(5));
                std::_Exit(4);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }).detach();
    timer_.start();
    publish();
    return true;
}

QJsonObject FrontendIpc::snapshot(const VehicleState& s) {
    const auto& request = s.turnRequest();
    const auto now = std::chrono::steady_clock::now();
    auto ageMs = [now](auto received) {
        return std::clamp<qint64>(std::chrono::duration_cast<std::chrono::milliseconds>(now-received).count(), 0, 10000);
    };
    const int turn_ttl = qMax(0, TurnRequest::FRESHNESS_MS - static_cast<int>(ageMs(request.received_at)));
    QJsonArray turn_events;
    for (const auto& event : request.events)
        turn_events.append(QJsonObject{{"seq",static_cast<qint64>(event.sequence)},
            {"mode",event.mode},{"age_ms",ageMs(event.received_at)}});
    const QJsonObject turn_request{{"generation",static_cast<qint64>(request.generation)},
        {"mode",request.mode},{"ttl_ms",turn_ttl},{"events",turn_events}};
    QJsonObject sensors{{"rpm",value(s.rpm(),s.rpmAvailable(),s.rpmRemainingMs())},
        {"speed_kmh",value(s.speedKmh(),s.speedAvailable(),s.speedRemainingMs())},
        {"fuel_percent",value(s.fuelPercent(),s.fuelAvailable(),s.fuelRemainingMs())},
        {"coolant_c",value(s.temperatureCelsius(),s.temperatureAvailable(),s.temperatureRemainingMs())}};
    QJsonObject indicators;
    const auto known = s.indicators();
    for (auto it=known.cbegin(); it!=known.cend(); ++it) {
        auto item=value(0,true,s.indicatorRemainingMs(it.key()));
        if (item.value("available").toBool()) item.insert("value",it.value().toBool());
        indicators.insert(it.key(),item);
    }
    // Images travel only as a bounded data URI, never as a URL/path to fetch.
    const QString art = s.mediaArtwork().size() <= 512*1024 ? s.mediaArtwork() : QString();
    return {{"sensors",sensors},{"indicators",indicators},{"ipc_status",IpcRead::json(s.ipcStatus())},
        {"turn_request",turn_request},
        {"engine_activity",QJsonObject{{"last_running_ms",s.lastRunningMs() < 0 ? QJsonValue() : QJsonValue(s.lastRunningMs())}}},
        {"media",QJsonObject{{"available",s.multimediaConnected()},
            {"title",s.mediaTitle().left(256)},{"artist",s.mediaArtist().left(256)},
            {"album",s.mediaAlbum().left(256)},{"artwork",art},
            {"playback",s.playbackState().left(32)},{"duration_ms",s.mediaDurationMs()},
            {"position_ms",s.mediaPositionMs()},{"volume",s.mediaVolume()},
            {"source_volume",s.mediaVolume()},{"output_volume",s.mediaOutputVolume()},
            {"muted",s.mediaMuted()}}}};
}

void FrontendIpc::setReady(bool ready) {
    ready_ = ready;
    if (socket_.state() == QLocalSocket::ConnectedState) publish();
}

void FrontendIpc::publish() {
    if (!parentAlive(parent_pid_) || socket_.state()!=QLocalSocket::ConnectedState
        || socket_.bytesToWrite() > MAX_FRAME) { fail(); return; }
    // If the peer is slow, skip this snapshot rather than queue stale frames.
    if (socket_.bytesToWrite() > 0) return;
    auto message = snapshot(*state_);
    message.insert("type","state"); message.insert("version",1);
    message.insert("session",session_); message.insert("seq",static_cast<qint64>(++sequence_));
    message.insert("sent_ms",monotonicMs());
    message.insert("ready",ready_);
    const auto bytes = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    if (bytes.size() > MAX_FRAME) { fail(); return; }
    socket_.write(bytes);
}

void FrontendIpc::readControl() {
    control_ += socket_.readAll();
    if (control_.size() > 4096) { fail(); return; }
    if (!control_.contains('\n')) return;
    const auto message = QJsonDocument::fromJson(control_).object();
    control_.clear();
    if (message.value("type") == "shutdown" && message.value("token").toString() == token_)
        QCoreApplication::quit();
    else fail();
}

void FrontendIpc::fail() {
    if (failing_) return;
    failing_=true;
    timer_.stop();
    // Parent death must also release COM if a worker prevents graceful quit.
    // A GUI timer cannot enforce this while aboutToQuit blocks in another worker.
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        std::_Exit(4);
    }).detach();
    QCoreApplication::exit(4);
}
