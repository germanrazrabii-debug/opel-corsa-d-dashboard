#pragma once

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QWebSocket>
#include <QTimer>
#include <QByteArray>
#include <QUrl>

struct AudioMediaSnapshot
{
    QString title;
    QString artist;
    QString album;
    QString playbackState;
    qint64 durationMs = 0;
    qint64 positionMs = 0;
    int volume = -1;
    int outputVolume = -1;
    bool muted = false;
};

class AudioServiceClient final : public QObject
{
    Q_OBJECT

public:
    explicit AudioServiceClient(QObject* parent = nullptr);

    void setBaseUrl(const QUrl& baseUrl);
    QUrl baseUrl() const;

    void requestStatus();
    void startPolling(int intervalMs = 1000);
    void stopPolling();
    void startEventStream(const QUrl& eventsUrl = {});
    void stopEventStream();
    void requestArtwork();
    void postCommand(const QString& operation, const QJsonObject& body = {});

    static bool parseStatusMedia(const QJsonObject& status,
                                 AudioMediaSnapshot& snapshot);
    static QUrl endpoint(const QUrl& baseUrl, const QString& path);

signals:
    void statusReceived(const AudioMediaSnapshot& snapshot);
    void commandAccepted(const QString& commandId, const QString& name);
    void commandFinished(const QString& commandId, const QString& name,
                         const QString& state);
    void requestFailed(const QString& operation, const QString& reason);
    void eventReceived(const QJsonObject& event);
    void eventStreamChanged(bool connected);
    void artworkReceived(const QByteArray& bytes, const QString& contentType);
    void artworkUnavailable(const QString& reason);

private:
    void getJson(const QString& operation, const QUrl& url);
    void pollCommand(const QString& commandId, const QString& name, int attempt = 0);
    QUrl websocketUrl(const QUrl& url) const;

    QNetworkAccessManager network_;
    QWebSocket websocket_;
    QTimer pollTimer_;
    QTimer reconnectTimer_;
    QUrl eventUrl_;
    bool eventStreamWanted_ = false;
    int reconnectDelayMs_ = 1000;
    quint64 artworkGeneration_ = 0;
    QUrl baseUrl_ = QUrl(QStringLiteral("http://127.0.0.1:1001/api/v1"));
};
