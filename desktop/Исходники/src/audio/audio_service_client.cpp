#include "audio_service_client.h"
#include <cmath>

#include <QJsonDocument>
#include <QJsonValue>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>

#include <memory>

AudioServiceClient::AudioServiceClient(QObject* parent)
    : QObject(parent)
{
    pollTimer_.setInterval(1000);
    reconnectTimer_.setSingleShot(true);
    connect(&reconnectTimer_, &QTimer::timeout, this, [this]
    {
        if (eventStreamWanted_ && websocket_.state() == QAbstractSocket::UnconnectedState)
            websocket_.open(eventUrl_);
    });
    connect(&pollTimer_, &QTimer::timeout,
            this, &AudioServiceClient::requestStatus);
    connect(&websocket_, &QWebSocket::connected,
            this, [this]() {
                reconnectTimer_.stop();
                reconnectDelayMs_ = 1000;
                emit eventStreamChanged(true);
            });
    connect(&websocket_, &QWebSocket::disconnected,
            this, [this]() {
                emit eventStreamChanged(false);
                if (eventStreamWanted_ && !reconnectTimer_.isActive()) {
                    reconnectTimer_.start(reconnectDelayMs_);
                    reconnectDelayMs_ = qMin(reconnectDelayMs_ * 2, 30000);
                }
            });
    connect(&websocket_, &QWebSocket::textMessageReceived,
            this, [this](const QString& text)
    {
        QJsonParseError error;
        const QJsonDocument document =
            QJsonDocument::fromJson(text.toUtf8(), &error);
        if (document.isObject()) emit eventReceived(document.object());
        else emit requestFailed(QStringLiteral("events"),
                                QStringLiteral("invalid websocket JSON"));
    });
    connect(&websocket_, &QWebSocket::errorOccurred,
            this, [this](QAbstractSocket::SocketError)
    {
        emit requestFailed(QStringLiteral("events"), websocket_.errorString());
        if (eventStreamWanted_ && !reconnectTimer_.isActive()) {
            reconnectTimer_.start(reconnectDelayMs_);
            reconnectDelayMs_ = qMin(reconnectDelayMs_ * 2, 30000);
        }
    });
}

void AudioServiceClient::startPolling(int intervalMs)
{
    pollTimer_.setInterval(qBound(250, intervalMs, 60000));
    pollTimer_.start();
    requestStatus();
}

void AudioServiceClient::stopPolling()
{
    pollTimer_.stop();
}

QUrl AudioServiceClient::websocketUrl(const QUrl& url) const
{
    QUrl result = url;
    if (result.scheme() == QStringLiteral("http")) result.setScheme(QStringLiteral("ws"));
    else if (result.scheme() == QStringLiteral("https")) result.setScheme(QStringLiteral("wss"));
    return result;
}

void AudioServiceClient::startEventStream(const QUrl& eventsUrl)
{
    const QUrl url = eventsUrl.isValid()
        ? eventsUrl : endpoint(baseUrl_, QStringLiteral("events"));
    eventUrl_ = websocketUrl(url);
    eventStreamWanted_ = true;
    reconnectTimer_.stop();
    reconnectDelayMs_ = 1000;
    websocket_.open(eventUrl_);
}

void AudioServiceClient::stopEventStream()
{
    eventStreamWanted_ = false;
    reconnectTimer_.stop();
    websocket_.close();
}

void AudioServiceClient::requestArtwork()
{
    const quint64 generation = ++artworkGeneration_;
    QNetworkRequest request(endpoint(baseUrl_, QStringLiteral("artwork")));
    request.setTransferTimeout(2000);
    auto* reply = network_.get(request);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, generation]()
            {
                if (generation != artworkGeneration_)
                {
                    reply->deleteLater();
                    return;
                }
                const QByteArray bytes = reply->readAll();
                if (reply->error() != QNetworkReply::NoError || bytes.isEmpty())
                {
                    emit artworkUnavailable(reply->error() ==
                                                QNetworkReply::NoError
                                            ? QStringLiteral("empty artwork")
                                            : reply->errorString());
                }
                else
                {
                    const QString contentType = reply->header(
                        QNetworkRequest::ContentTypeHeader).toString();
                    if (!contentType.startsWith(QStringLiteral("image/")) ||
                        bytes.size() > 2 * 1024 * 1024)
                        emit artworkUnavailable(QStringLiteral("unsupported artwork response"));
                    else
                        emit artworkReceived(bytes, contentType);
                }
                reply->deleteLater();
            });
}

void AudioServiceClient::setBaseUrl(const QUrl& baseUrl)
{
    baseUrl_ = baseUrl;
    if (baseUrl_.path().endsWith(QLatin1Char('/')))
        baseUrl_.setPath(baseUrl_.path().chopped(1));
}

QUrl AudioServiceClient::baseUrl() const
{
    return baseUrl_;
}

QUrl AudioServiceClient::endpoint(const QUrl& baseUrl, const QString& path)
{
    QUrl result = baseUrl;
    QString basePath = result.path();
    if (!basePath.endsWith(QLatin1Char('/')))basePath += QLatin1Char('/');
    result.setPath(basePath + path);
    return result;
}

bool AudioServiceClient::parseStatusMedia(
    const QJsonObject& status,
    AudioMediaSnapshot& snapshot)
{
    const QJsonObject media = status.value(QStringLiteral("media")).toObject();
    if (media.isEmpty())return false;
    const auto stringOrMissing = [&media](const QString& key)
    { return !media.contains(key) || media.value(key).isNull() || media.value(key).isString(); };
    if (!stringOrMissing(QStringLiteral("title")) ||
        !stringOrMissing(QStringLiteral("artist")) ||
        !stringOrMissing(QStringLiteral("album")) ||
        !stringOrMissing(QStringLiteral("playbackState")) ||
        !stringOrMissing(QStringLiteral("state"))) return false;
    const auto integerOrMissing=[&media](const QString& key,double maximum) {
        if(!media.contains(key) || media.value(key).isNull())return true;
        const auto value=media.value(key);
        if(!value.isDouble())return false;
        const double number=value.toDouble();
        return std::isfinite(number) && number>=0 && number<=maximum && std::floor(number)==number;
    };
    if(!integerOrMissing(QStringLiteral("durationMs"),1e12)
        || !integerOrMissing(QStringLiteral("positionMs"),1e12)
        || !integerOrMissing(QStringLiteral("volume"),100)
        || !integerOrMissing(QStringLiteral("sourceVolume"),100)
        || !integerOrMissing(QStringLiteral("outputVolume"),100)
        || (media.contains(QStringLiteral("muted")) && !media.value(QStringLiteral("muted")).isBool()))return false;

    AudioMediaSnapshot parsed;
    // System.Text.Json serializes nullable TimeSpan as null or the invariant
    // constant format [d.]hh:mm:ss[.fffffff], not milliseconds. No locale,
    // signs, partial parses, or out-of-range values are accepted.
    const auto timespan = [&media](const QString& key, qint64& output) {
        const auto value = media.value(key);
        if (value.isUndefined() || value.isNull()) return true;
        if (!value.isString() || value.toString().size() > 32) return false;
        static const QRegularExpression pattern(QStringLiteral(
            "\\A(?:([0-9]{1,8})\\.)?([0-1][0-9]|2[0-3]):([0-5][0-9]):([0-5][0-9])(?:\\.([0-9]{1,7}))?\\z"));
        const auto match = pattern.match(value.toString());
        if (!match.hasMatch()) return false;
        const qint64 days = match.captured(1).toLongLong();
        if (days > 11574) return false;
        const qint64 milliseconds = ((days*24 + match.captured(2).toInt())*60
            + match.captured(3).toInt())*60000 + match.captured(4).toInt()*1000
            + match.captured(5).leftJustified(3, QLatin1Char('0')).left(3).toInt();
        if (milliseconds > 1000000000000LL) return false;
        output = milliseconds;
        return true;
    };
    parsed.title = media.value(QStringLiteral("title")).toString();
    parsed.artist = media.value(QStringLiteral("artist")).toString();
    parsed.album = media.value(QStringLiteral("album")).toString();
    parsed.playbackState = media.value(QStringLiteral("playbackState"))
        .toString(media.value(QStringLiteral("state")).toString());
    parsed.durationMs = media.value(QStringLiteral("durationMs")).toVariant()
        .toLongLong();
    parsed.positionMs = media.value(QStringLiteral("positionMs")).toVariant()
        .toLongLong();
    if (!timespan(QStringLiteral("duration"), parsed.durationMs) ||
        !timespan(QStringLiteral("position"), parsed.positionMs)) return false;
    if (media.contains(QStringLiteral("volume")))
        parsed.volume = media.value(QStringLiteral("volume")).toInt(-1);
    if (media.contains(QStringLiteral("sourceVolume")))
        parsed.volume = media.value(QStringLiteral("sourceVolume")).toInt(-1);
    parsed.outputVolume = media.value(QStringLiteral("outputVolume")).toInt(-1);
    parsed.muted = media.value(QStringLiteral("muted")).toBool(false);
    snapshot = parsed;
    return true;
}

void AudioServiceClient::requestStatus()
{
    getJson(QStringLiteral("status"), endpoint(baseUrl_, QStringLiteral("status")));
}

void AudioServiceClient::getJson(const QString& operation, const QUrl& url)
{
    QNetworkRequest request(url);
    request.setTransferTimeout(75);
    auto* reply = network_.get(request);
    const auto handled = std::make_shared<bool>(false);
    // The service is strictly localhost. Bound a refusal/stalled loopback
    // request so a missing service cannot leave UI state waiting indefinitely.
    QTimer::singleShot(50, reply, [this, reply, operation, handled]()
    {
        if (*handled || reply->isFinished()) return;
        *handled = true;
        reply->abort();
        emit requestFailed(operation, QStringLiteral("localhost request timeout"));
    });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, operation, handled]()
            {
                if (*handled)
                {
                    reply->deleteLater();
                    return;
                }
                *handled = true;
                const QByteArray body = reply->readAll();
                if (reply->error() != QNetworkReply::NoError)
                {
                    emit requestFailed(operation, reply->errorString());
                    reply->deleteLater();
                    return;
                }
                QJsonParseError parseError;
                const QJsonDocument document =
                    QJsonDocument::fromJson(body, &parseError);
                AudioMediaSnapshot snapshot;
                if (!document.isObject() ||
                    !parseStatusMedia(document.object(), snapshot))
                {
                    emit requestFailed(operation,
                                       QStringLiteral("invalid status media"));
                }
                else
                {
                    emit statusReceived(snapshot);
                }
                reply->deleteLater();
            });
}

void AudioServiceClient::postCommand(
    const QString& operation,
    const QJsonObject& body)
{
    const QString normalized = operation.startsWith(QLatin1Char('/'))
        ? operation.mid(1) : operation;
    QNetworkRequest request(endpoint(baseUrl_, normalized));
    request.setHeader(QNetworkRequest::ContentTypeHeader,
                      QStringLiteral("application/json"));
    request.setTransferTimeout(2000);
    auto* reply = network_.post(request,
                                QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, normalized]()
            {
                const QByteArray bytes = reply->readAll();
                if (reply->error() != QNetworkReply::NoError)
                {
                    emit requestFailed(normalized, reply->errorString());
                    reply->deleteLater();
                    return;
                }
                const QJsonDocument document = QJsonDocument::fromJson(bytes);
                const QJsonObject object = document.object();
                const QString commandId = object.value(QStringLiteral("commandId"))
                    .toString();
                if (commandId.isEmpty())
                    emit requestFailed(normalized,
                                       QStringLiteral("missing commandId"));
                else
                {
                    const QString name = object.value(QStringLiteral("name"))
                        .toString(normalized);
                    emit commandAccepted(commandId,name);
                    pollCommand(commandId,name);
                }
                reply->deleteLater();
            });
}

void AudioServiceClient::pollCommand(
    const QString& commandId, const QString& name, int attempt)
{
    if (attempt >= 20)
    {
        emit requestFailed(QStringLiteral("commands/%1").arg(commandId),
                           QStringLiteral("command did not reach terminal state"));
        return;
    }
    QNetworkRequest request(endpoint(
        baseUrl_, QStringLiteral("commands/%1").arg(commandId)));
    request.setTransferTimeout(75);
    auto* reply = network_.get(request);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, commandId, name, attempt]()
            {
                const QByteArray body = reply->readAll();
                if (reply->error() != QNetworkReply::NoError)
                    emit requestFailed(QStringLiteral("commands/%1").arg(commandId),
                                       reply->errorString());
                else if (!QJsonDocument::fromJson(body).isObject())
                    emit requestFailed(QStringLiteral("commands/%1").arg(commandId),
                                       QStringLiteral("invalid command status"));
                else
                {
                    const QJsonObject object = QJsonDocument::fromJson(body).object();
                    const QString state = object.value(QStringLiteral("state")).toString();
                    if (state.compare(QStringLiteral("Succeeded"), Qt::CaseInsensitive) == 0 ||
                        state.compare(QStringLiteral("Failed"), Qt::CaseInsensitive) == 0 ||
                        state.compare(QStringLiteral("Unsupported"), Qt::CaseInsensitive) == 0 ||
                        state.compare(QStringLiteral("TimedOut"), Qt::CaseInsensitive) == 0)
                        emit commandFinished(commandId, name, state);
                    else if (state.compare(QStringLiteral("Accepted"), Qt::CaseInsensitive) == 0 ||
                             state.compare(QStringLiteral("Running"), Qt::CaseInsensitive) == 0 ||
                             state.compare(QStringLiteral("Pending"), Qt::CaseInsensitive) == 0)
                        QTimer::singleShot(500, this, [this, commandId, name, attempt]
                        { pollCommand(commandId, name, attempt + 1); });
                    else
                        emit requestFailed(QStringLiteral("commands/%1").arg(commandId),
                                           QStringLiteral("unknown command state"));
                }
                reply->deleteLater();
            });
}
