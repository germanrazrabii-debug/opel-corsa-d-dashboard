#include "gvret_server.h"

#include <can_protocol.h>
#include <QDateTime>
#include <QTimer>
#include <QRandomGenerator>
#include "../usb_v2/usb_v2_protocol.h"

#include <algorithm>

namespace
{
constexpr qsizetype MAX_OUTPUT_BYTES = 1024 * 1024;
constexpr qsizetype MAX_INPUT_BYTES=16384;
void put64(QByteArray& bytes,quint64 n){for(int i=0;i<8;++i)bytes.append(char(n>>(8*i)));}
quint64 get64(const QByteArray& bytes,int at){quint64 n=0;for(int i=0;i<8;++i)n|=quint64(quint8(bytes[at+i]))<<(8*i);return n;}
constexpr std::uint32_t BUS0_SPEED = 500000;
constexpr std::uint32_t BUS1_SPEED = 95238;
constexpr std::uint32_t BUS2_SPEED = 33333;
}

GVRET_Server::GVRET_Server(QObject* parent):QObject(parent)
{
    health_clock_.start();
    server = new QTcpServer(this);
    connect(server,&QTcpServer::newConnection,
            this,&GVRET_Server::on_new_connection);
}

bool GVRET_Server::start(const QHostAddress& address,quint16 port)
{
    return server->listen(address,port);
}

void GVRET_Server::stop()
{
    if (client)
    {
        auto* old=client;client=nullptr;disconnect(old,nullptr,this,nullptr);old->abort();old->deleteLater();
        emit client_session_closed(generation_);reset_extension();
    }
    server->close();
    input.clear();
    output.clear();
}

quint16 GVRET_Server::server_port() const
{
    return server->serverPort();
}

void GVRET_Server::set_debug(bool enabled)
{
    debug_enabled = enabled;
}

QByteArray GVRET_Server::encode_frame(const T_RAW_CAN_Frame& frame)
{
    // GVRET's frame format has no RTR flag: do not misreport remote requests
    // as data frames. RAW storage still preserves them.
    if (!CorsaCanProtocol::bus_valid(frame.bus) ||
        !CorsaCanProtocol::dlc_valid(frame.dlc) ||
        !CorsaCanProtocol::can_id_valid(frame.can_id,frame.flags) ||
        (frame.flags & CorsaCanProtocol::FLAG_RTR) != 0)return {};
    QByteArray bytes;
    bytes.reserve(12 + frame.dlc);
    bytes.append(char(0xF1));
    bytes.append(char(0x00));
    append_u32(bytes,static_cast<std::uint32_t>(frame.timestamp_us));
    std::uint32_t id = frame.can_id;
    if ((frame.flags & CorsaCanProtocol::FLAG_EXTENDED) != 0)
        id |= 0x80000000U;
    append_u32(bytes,id);
    bytes.append(char((frame.bus << 4U) | frame.dlc));
    for (std::uint8_t index = 0; index < frame.dlc; ++index)
        bytes.append(char(frame.data[index]));
    bytes.append(char(0));
    return bytes;
}

void GVRET_Server::accept_frame(const T_RAW_CAN_Frame& frame)
{
    if (!client)return;
    if((frame.flags&CorsaCanProtocol::FLAG_RTR)&&extended_){
        QByteArray payload;payload.append(char(0x83));payload.append(char(frame.bus));payload.append(char(frame.flags));
        append_u32(payload,frame.can_id);payload.append(char(frame.dlc));put64(payload,frame.timestamp_us);
        payload.append(QByteArray(8,0));enqueue(extension_frame(payload));
    } else enqueue(encode_frame(frame));
}

void GVRET_Server::on_new_connection()
{
    while (server->hasPendingConnections())
    {
        QTcpSocket* incoming = server->nextPendingConnection();
        if (client)
        {
            if (client->state() == QAbstractSocket::ClosingState ||
                client->state() == QAbstractSocket::UnconnectedState)
            {
                QTcpSocket* stale = client;
                client = nullptr;
                disconnect(stale,nullptr,this,nullptr);
                stale->abort();
                stale->deleteLater();
                emit client_session_closed(generation_);reset_extension();
                input.clear();
                output.clear();
            }
            else
            {
                emit event_log(QStringLiteral(
                    "GVRET rejected second client %1:%2; active client %3:%4")
                    .arg(incoming->peerAddress().toString())
                    .arg(incoming->peerPort())
                    .arg(client->peerAddress().toString())
                    .arg(client->peerPort()));
                incoming->disconnectFromHost();
                incoming->deleteLater();
                continue;
            }
        }
        client = incoming;const auto previous=generation_;
        do{generation_=QRandomGenerator::system()->generate64();}while(!generation_||generation_==previous);
        reset_extension();
        client->setReadBufferSize(MAX_INPUT_BYTES);
        input.clear();
        output.clear();
        connect(client,&QTcpSocket::readyRead,
                this,&GVRET_Server::on_ready_read);
        connect(client,&QTcpSocket::bytesWritten,
                this,&GVRET_Server::flush_output);
        connect(client,&QTcpSocket::disconnected,
                this,&GVRET_Server::on_disconnected);
        connect(client,&QTcpSocket::errorOccurred,
                this,&GVRET_Server::on_socket_error);
        emit event_log(QStringLiteral("GVRET accepted %1:%2 state=%3")
            .arg(client->peerAddress().toString())
            .arg(client->peerPort())
            .arg(static_cast<int>(client->state())));
        emit client_connected();
        if(client&&client->bytesAvailable())read_client(client);
    }
}

void GVRET_Server::on_ready_read()
{
    QTcpSocket* socket = qobject_cast<QTcpSocket*>(sender());
    read_client(socket);
}
void GVRET_Server::read_client(QTcpSocket* socket)
{
    if (!socket || socket != client)return;
    const QByteArray received = socket->readAll();
    if (debug_enabled)
        emit event_log(QStringLiteral("GVRET input %1 bytes: %2")
            .arg(received.size()).arg(QString::fromLatin1(received.toHex(' '))));
    input.append(received);
    if(input.size()>MAX_INPUT_BYTES){emit warning("GVRET input limit exceeded");client->abort();return;}
    if(!parse_scheduled_)process_input();
}

void GVRET_Server::on_disconnected()
{
    QTcpSocket* socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket)return;
    emit event_log(QStringLiteral("GVRET disconnected %1:%2 error=%3 (%4)")
        .arg(socket->peerAddress().toString())
        .arg(socket->peerPort())
        .arg(static_cast<int>(socket->error()))
        .arg(socket->errorString()));
    socket->deleteLater();
    if (socket != client)return;
    client = nullptr;
    emit client_session_closed(generation_);reset_extension();
    input.clear();
    output.clear();
    emit client_disconnected();
}

void GVRET_Server::on_socket_error(QAbstractSocket::SocketError error)
{
    QTcpSocket* socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket)return;
    emit event_log(QStringLiteral("GVRET socket error %1 for %2:%3: %4")
        .arg(static_cast<int>(error))
        .arg(socket->peerAddress().toString())
        .arg(socket->peerPort())
        .arg(socket->errorString()));
}

void GVRET_Server::flush_output()
{
    if (!client || output.isEmpty())return;
    const qint64 written = client->write(output);
    if (written > 0)output.remove(0,written);
    if (debug_enabled)
        emit event_log(QStringLiteral(
            "GVRET write result=%1 pending=%2 queued=%3 state=%4")
            .arg(written).arg(client->bytesToWrite()).arg(output.size())
            .arg(static_cast<int>(client->state())));
    if (written < 0)
        emit warning(QStringLiteral("GVRET write failed: %1")
            .arg(client->errorString()));
}

void GVRET_Server::process_input()
{
    parse_scheduled_=false;
    for (int budget=0;budget<128&&client;++budget)
    {
        while (!input.isEmpty() &&
               static_cast<quint8>(input.front()) == 0xE7)
            input.remove(0,1);
        const qsizetype marker = input.indexOf(char(0xF1));
        if (marker < 0)
        {
            input.clear();
            return;
        }
        if (marker > 0)input.remove(0,marker);
        if (input.size() < 2)return;

        const quint8 command = static_cast<quint8>(input[1]);
        if(command==0xE1){
            input.remove(0,2);if(!admit_input())return;probe_seen_=true;
            QByteArray reply=QByteArray::fromHex("F1E143545831010700");put64(reply,generation_);
            reply.append(char(tx_mask_));reply+=readiness();enqueue(reply);continue;
        }
        if(command==0xE0){
            if(!probe_seen_){input.clear();client->abort();return;}
            if(input.size()<4)return;
            const int count=quint8(input[2])|(quint8(input[3])<<8);
            if(count>256){client->abort();return;}
            if(input.size()<4+count)return;
            const auto body=input.mid(4,count);input.remove(0,4+count);if(!admit_input())return;process_extension(body);continue;
        }
        if (command == 0)
        {
            if(extended_){input.clear();client->abort();return;}
            if (input.size() < 8)
            {
                if (debug_enabled)
                    emit event_log(QStringLiteral(
                        "GVRET incomplete frame header: %1")
                        .arg(QString::fromLatin1(input.toHex(' '))));
                return;
            }
            const quint8 dlc = static_cast<quint8>(input[7]);
            if(dlc>8||quint8(input[6])>2){emit warning("invalid plain GVRET bus/DLC");client->abort();return;}
            const qsizetype total = 9 + dlc;
            if (input.size() < total)
            {
                if (debug_enabled)
                    emit event_log(QStringLiteral(
                        "GVRET incomplete frame packet have=%1 need=%2: %3")
                        .arg(input.size()).arg(total)
                        .arg(QString::fromLatin1(input.toHex(' '))));
                return;
            }
            const std::uint32_t encoded_id = read_u32(input,2);
            const std::uint32_t can_id = encoded_id & 0x7FFFFFFFU;
            const std::uint8_t flags = (encoded_id & 0x80000000U)
                ? CorsaCanProtocol::FLAG_EXTENDED : 0;
            const std::uint8_t bus =
                static_cast<std::uint8_t>(input[6]);
            const QByteArray data = input.mid(8,dlc);
            input.remove(0,total);
            if(!admit_input())return;
            if (!AppTx::busValid(bus))
            {
                emit warning(QStringLiteral("GVRET TX rejected: invalid bus %1")
                    .arg(bus));
                continue;
            }
            emit can_tx_requested(
                next_token++,bus,flags,can_id,data,dlc);
            continue;
        }
        if (command == 5)
        {
            if (input.size() < 11)
            {
                if (debug_enabled)
                    emit event_log(QStringLiteral(
                        "GVRET incomplete command 05 have=%1 need=11")
                        .arg(input.size()));
                return;
            }
            input.remove(0,11);
            if(!admit_input())return;
            continue;
        }
        if (command == 14)
        {
            if (input.size() < 15)
            {
                if (debug_enabled)
                    emit event_log(QStringLiteral(
                        "GVRET incomplete command 0E have=%1 need=15")
                        .arg(input.size()));
                return;
            }
            // Settings do not configure hardware or grant capabilities; HELLO is authoritative.
            input.remove(0,15);
            if(!admit_input())return;
            continue;
        }

        input.remove(0,2);
        if((command==1||command==6||command==7||command==9||command==12||command==13)&&!admit_input())return;
        reply_command(command);
    }
    if(client&&!input.isEmpty()&&!parse_scheduled_){parse_scheduled_=true;QTimer::singleShot(0,this,&GVRET_Server::process_input);}
}

void GVRET_Server::enqueue(const QByteArray& bytes)
{
    if (!client)return;
    if (client->bytesToWrite() + output.size() + bytes.size() >
        MAX_OUTPUT_BYTES)
    {
        emit warning(QStringLiteral(
            "GVRET slow client exceeded the bounded output queue"));
        client->abort();
        return;
    }
    if (debug_enabled)
        emit event_log(QStringLiteral("GVRET output %1 bytes: %2")
            .arg(bytes.size()).arg(QString::fromLatin1(bytes.toHex(' '))));
    output.append(bytes);
    flush_output();
}

void GVRET_Server::reply_command(quint8 command)
{
    QByteArray reply;
    switch (command)
    {
    case 1:
        reply.append(char(0xF1));
        reply.append(char(1));
        append_u32(reply,static_cast<std::uint32_t>(
            QDateTime::currentMSecsSinceEpoch() * 1000));
        break;
    case 6:
        reply.append(char(0xF1));
        reply.append(char(6));
        reply.append(char(1));
        append_u32(reply,BUS0_SPEED);
        reply.append(char(1));
        append_u32(reply,BUS1_SPEED);
        break;
    case 7:
        reply = QByteArray::fromHex("F107000401000000");
        break;
    case 9:
        reply = QByteArray::fromHex("F109DEAD");
        break;
    case 12:
        reply = QByteArray::fromHex("F10C03");
        break;
    case 13:
        reply.resize(17);
        reply.fill(char(0));
        reply[0] = char(0xF1);
        reply[1] = char(13);
        reply[2] = char((tx_mask_&4)?0x01:0x11); // Authorized capability, never inferred from bus presence.
        for (int index = 0; index < 4; ++index)
            reply[3 + index] = char(BUS2_SPEED >> (8 * index));
        break;
    default:
        if (debug_enabled)
            emit event_log(QStringLiteral("GVRET unknown command 0x%1")
                .arg(command,2,16,QLatin1Char('0')));
        return;
    }
    enqueue(reply);
}

void GVRET_Server::append_u32(QByteArray& bytes,std::uint32_t value)
{
    for (int shift = 0; shift < 32; shift += 8)
        bytes.append(char(value >> shift));
}

std::uint32_t GVRET_Server::read_u32(
    const QByteArray& bytes,
    qsizetype offset)
{
    std::uint32_t value = 0;
    for (int index = 0; index < 4; ++index)
        value |= static_cast<std::uint32_t>(
            static_cast<quint8>(bytes[offset + index])) << (index * 8);
    return value;
}

void GVRET_Server::reset_extension(){
    extended_=false;probe_seen_=false;highest_client_id_=0;cache_.clear();token_client_.clear();parse_scheduled_=false;input_times_.clear();input_clock_.start();
}
bool GVRET_Server::admit_input(){
    const auto now=input_clock_.elapsed();while(!input_times_.isEmpty()&&now-input_times_.head()>=1000)input_times_.dequeue();
    if(input_times_.size()>=1024){emit warning("client control rate exceeded");if(client)client->abort();return false;}
    input_times_.enqueue(now);return true;
}
QByteArray GVRET_Server::extension_frame(const QByteArray& payload){
    QByteArray wire=QByteArray::fromHex("F1E0");wire.append(char(payload.size()));wire.append(char(payload.size()>>8));wire+=payload;return wire;
}
QByteArray GVRET_Server::extension_reply(quint64 id,quint32 request,quint8 phase,const T_CAN_TX_Result& r) const{
    QByteArray body;body.append(char(0x82));put64(body,id);append_u32(body,request);
    body.append(char(phase));body.append(char(r.outcome));const quint16 raw=r.raw_usb_code<0?0xFFFF:quint16(r.raw_usb_code);
    body.append(char(raw));body.append(char(raw>>8));body.append(char(r.bus));append_u32(body,r.can_id);
    body.append(char(r.tx_buffer));put64(body,r.timestamp_us);
    const auto reason=r.reason.toUtf8().left(96);body.append(char(reason.size()));body+=reason;return extension_frame(body);
}
void GVRET_Server::process_extension(const QByteArray& body){
    if(probe_seen_&&body.size()==13&&body.left(5)==QByteArray::fromHex("0143545831")&&get64(body,5)==generation_){
        extended_=true;QByteArray reply;reply.append(char(0x81));reply.append(char(1));put64(reply,generation_);reply.append(char(tx_mask_));enqueue(extension_frame(reply));return;
    }
    const quint64 id=body.size()>=17?get64(body,9):0;
    auto reject=[&](const QString& why){
        DiagnosticTxEvent e;e.tx.source=DiagnosticSource::Gvret;e.tx.client_generation=generation_;e.tx.client_request_id=id;e.phase=1;
        e.result.app_outcome_valid=true;e.result.outcome=AppTx::Outcome::NotSent;e.result.reason=why;
        if(body.size()==32){e.tx.request.bus=quint8(body[17]);e.tx.request.flags=quint8(body[18]);e.tx.request.can_id=read_u32(body,19);e.tx.request.dlc=quint8(body[23]);
            std::copy_n(body.cbegin()+24,8,e.tx.request.data.begin());e.result.bus=e.tx.request.bus;e.result.can_id=e.tx.request.can_id;}
        e.pc_ms=QDateTime::currentMSecsSinceEpoch();e.tx.created_ms=e.pc_ms;
        emit local_tx_event(e);enqueue(extension_reply(id,0,1,e.result));
    };
    if(!extended_){reject("handshake_required");input.clear();if(client)client->abort();return;}
    if(body.size()!=32||quint8(body[0])!=2||!id){reject("invalid_extension_request");input.clear();if(client)client->abort();return;}
    if(get64(body,1)!=generation_){reject("wrong_connection_nonce");input.clear();if(client)client->abort();return;}
    if(cache_.contains(id)){
        const auto entry=cache_.value(id);
        if(entry.fingerprint!=body){reject("request_id_conflict");return;}
        enqueue(entry.response);return; // Exact replay is a response lookup, never another CAN request.
    }
    if(id<=highest_client_id_){reject("expired_request_id");return;}
    highest_client_id_=id;
    if(cache_.size()>=256){
        auto victim=std::find_if(cache_.begin(),cache_.end(),[](const auto& e){return e.terminal;});
        if(victim==cache_.end()){reject("client_cache_full");return;}
        token_client_.remove(victim->token);cache_.erase(victim);
    }
    usbv2::Raw14 raw;raw.id=read_u32(body,19);raw.flags=quint8(body[18]);raw.dlc=quint8(body[23]);std::copy_n(body.cbegin()+24,8,raw.data.begin());
    if(!AppTx::busValid(quint8(body[17]))||!usbv2::raw14Valid(raw,true)){reject("invalid_canonical_frame");return;}
    CacheEntry entry;entry.token=next_token++;entry.fingerprint=body;
    cache_.insert(id,entry);token_client_.insert(entry.token,id);
    const auto data=(raw.flags&usbv2::kFlagRtr)?QByteArray():body.mid(24,raw.dlc);
    emit correlated_tx_requested(entry.token,generation_,id,quint8(body[17]),raw.flags,raw.id,data,raw.dlc);
}
QByteArray GVRET_Server::readiness() const {
    QByteArray states;for(int bus=0;bus<3;++bus){
        const bool known=health_times_[bus]>=0&&health_clock_.elapsed()-health_times_[bus]<10000&&(tx_mask_&(1U<<bus));
        states.append(char(!known?0:((health_flags_[bus]&7)==5?1:2)));
    }return states;
}
void GVRET_Server::set_tx_mask(quint8 mask){
    if(tx_mask_==mask)return;
    for(int bus=0;bus<3;++bus)if((tx_mask_^mask)&(1U<<bus))health_times_[bus]=-1;
    tx_mask_=mask;
    if(client&&extended_){QByteArray body;body.append(char(0x84));body.append(char(mask));body+=readiness();enqueue(extension_frame(body));}
}
void GVRET_Server::update_health(quint8 bus,quint8 flags,qint64 ageMs){
    if(bus>=3)return;
    health_flags_[bus]=flags;health_times_[bus]=health_clock_.elapsed()-qMax<qint64>(0,ageMs);
    if(client&&extended_){QByteArray body;body.append(char(0x84));body.append(char(tx_mask_));body+=readiness();enqueue(extension_frame(body));}
}
void GVRET_Server::accept_tx_event(const DiagnosticTxEvent& event){
    if(!client||!extended_||event.tx.source!=DiagnosticSource::Gvret||event.tx.client_generation!=generation_||event.phase>1)return;
    auto token=token_client_.constFind(event.tx.token);if(token==token_client_.cend())return;
    auto it=cache_.find(token.value());if(it==cache_.end()||it->token!=event.tx.token)return;
    it->response=extension_reply(token.value(),event.tx.request.request_id,event.phase,event.result);
    it->terminal=event.phase==1;enqueue(it->response);
}
