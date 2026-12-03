#include "audio/audio_service_client.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QJsonDocument>
#include <QFile>
#include <QDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QElapsedTimer>
#include <QThread>

#include <iostream>

static bool expect(bool condition, const char* message)
{
    if (!condition)std::cerr << "FAIL: " << message << '\n';
    return condition;
}

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    bool ok = true;
    const QUrl base(QStringLiteral("http://127.0.0.1:1001/api/v1"));
    ok &= expect(AudioServiceClient::endpoint(base, QStringLiteral("status")) ==
                     QUrl(QStringLiteral("http://127.0.0.1:1001/api/v1/status")),
                 "official status endpoint");

    AudioMediaSnapshot snapshot;
    ok &= expect(AudioServiceClient::parseStatusMedia(
                     QJsonObject{
                         {QStringLiteral("media"), QJsonObject{
                             {QStringLiteral("title"), QStringLiteral("Track")},
                             {QStringLiteral("artist"), QStringLiteral("Artist")},
                             {QStringLiteral("album"), QStringLiteral("Album")},
                             {QStringLiteral("state"), QStringLiteral("playing")},
                             {QStringLiteral("durationMs"), 120000},
                             {QStringLiteral("positionMs"), 2500},
                             {QStringLiteral("volume"), 42},
                             {QStringLiteral("muted"), false}}}},
                     snapshot),
                 "status media parser");
    ok &= expect(snapshot.title == QStringLiteral("Track") &&
                 snapshot.playbackState == QStringLiteral("playing") &&
                 snapshot.positionMs == 2500 && snapshot.volume == 42,
                 "status fields mapped");
    ok &= expect(!AudioServiceClient::parseStatusMedia(
                     QJsonObject{{QStringLiteral("state"), QStringLiteral("ready")} },
                     snapshot),
                 "missing media rejected");
    for(const auto& key:{QString("durationMs"),QString("positionMs"),QString("volume")}) {
        for(const auto& value:{QJsonValue(-1),QJsonValue(1.5),QJsonValue("42"),QJsonValue(true),QJsonValue(1e13)}) {
            AudioMediaSnapshot untouched;untouched.title="sentinel";
            ok &= expect(!AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{"title","Track"},{key,value}}}},untouched)
                && untouched.title=="sentinel","invalid numeric media rejected atomically");
        }
    }
    ok &= expect(!AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{"volume",101}}}},snapshot),"out-of-range media volume rejected");
    ok &= expect(!AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{"muted",1}}}},snapshot),"muted type is strict");
    ok &= expect(AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{"title","Track"}}}},snapshot)
        && snapshot.durationMs==0 && snapshot.positionMs==0 && snapshot.volume==-1,"optional absent numeric fields retain supported defaults");
    // Captured System.Text.Json Web serialization of the actual unmodified
    // MediaStateReducer DTO, reproduced by fixtures/serialize_audio_status.cs.
    QFile fixture(QDir(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()).filePath("fixtures/audio_status.jsonl"));
    ok &= expect(fixture.open(QIODevice::ReadOnly),"serialized service fixture readable");
    int index=0;
    for (const auto& line:fixture.readAll().split('\n')) {
        if(line.isEmpty())continue;
        ok &= expect(AudioServiceClient::parseStatusMedia(QJsonDocument::fromJson(line).object(),snapshot),"real serializer DTO accepted");
        if(index==0||index==3)ok &= expect(snapshot.title.isEmpty()&&snapshot.volume==-1,"unsupported metadata/source volume remain unknown");
        if(index==1)ok &= expect(snapshot.title=="Track"&&snapshot.artist=="Artist"&&snapshot.album.isEmpty(),"partial metadata with null album accepted");
        if(index==2)ok &= expect(snapshot.durationMs==120000&&snapshot.positionMs==25000&&snapshot.volume==42&&snapshot.outputVolume==100,"service timespans and separate volume domains adapted");
        ++index;
    }
    ok &= expect(index==4,"all four real-serializer fixtures covered");
    for(const auto& value:{QJsonValue(-1),QJsonValue(1.5),QJsonValue(true),QJsonValue("42"),QJsonValue(101)})
        for(const auto& key:{QString("sourceVolume"),QString("outputVolume")})
            ok &= expect(!AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{key,value}}}},snapshot),"invalid actual service volume rejected");
    for(const auto& value:{QJsonValue(120),QJsonValue(true),QJsonValue("-00:00:01"),QJsonValue("00:61:00"),QJsonValue("00:00:60"),QJsonValue("24:00:00"),QJsonValue("1e3"),QJsonValue("00:00:01.12345678"),QJsonValue("99999999.00:00:00")})
        ok &= expect(!AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{"duration",value}}}},snapshot),"invalid or excessive TimeSpan rejected");
    ok &= expect(AudioServiceClient::parseStatusMedia(QJsonObject{{"media",QJsonObject{{"duration","1.02:03:04.5678901"},{"position","00:00:00.0000001"}}}},snapshot)
        &&snapshot.durationMs==93784567&&snapshot.positionMs==0,"days and seven-digit TimeSpan fractions converted without locale or rounding up");
    // Loopback mock only: terminal states are the actual API names, and none
    // may be mistaken for a success or cause another command POST.
    QTcpServer server;ok &= expect(server.listen(QHostAddress::LocalHost,0),"command mock listens");
    AudioServiceClient client;client.setBaseUrl(QUrl(QString("http://127.0.0.1:%1/api/v1").arg(server.serverPort())));
    QString terminal="Succeeded";QStringList finished;int failed=0;
    QObject::connect(&client,&AudioServiceClient::commandFinished,[&](auto,auto,const QString& state){finished<<state;});
    QObject::connect(&client,&AudioServiceClient::requestFailed,[&](auto,auto){++failed;});
    QObject::connect(&server,&QTcpServer::newConnection,[&]{while(server.hasPendingConnections()){
        auto* socket=server.nextPendingConnection();
        QObject::connect(socket,&QTcpSocket::readyRead,socket,[&,socket]{
            const auto request=socket->readAll();
            const auto body=request.startsWith("POST")?QByteArray("{\"commandId\":\"fixture-id\",\"state\":\"Accepted\"}")
                :QJsonDocument(QJsonObject{{"state",terminal}}).toJson(QJsonDocument::Compact);
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "+QByteArray::number(body.size())+"\r\nConnection: close\r\n\r\n"+body);
            socket->disconnectFromHost();
        });QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
    }});
    for(const auto& state:{QString("Succeeded"),QString("Failed"),QString("Unsupported"),QString("TimedOut")}){
        terminal=state;const int expected=finished.size()+1;client.postCommand("playback/play");
        QElapsedTimer wait;wait.start();while(finished.size()<expected&&wait.elapsed()<1000){application.processEvents();QThread::msleep(1);}
        ok &= expect(finished.size()==expected&&finished.last()==state,"actual API terminal command state propagated");
    }
    ok &= expect(failed==0,"valid terminal commands cause no parser failure");
    return ok ? 0 : 1;
}
