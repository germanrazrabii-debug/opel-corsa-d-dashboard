#include "elm327_server.h"
#include "can_tx_broker.h"

#include <can_protocol.h>

#include <algorithm>

namespace
{
constexpr int MIN_TIMEOUT_MS = 20;
constexpr int MAX_TIMEOUT_MS = 5000;
constexpr qsizetype MAX_COMMAND_BYTES = 4096;
constexpr qint64 MAX_OUTPUT_BYTES = 1024*1024;
constexpr qsizetype MAX_RESPONSE_IDS = 16; // Includes all eight default functional responders.
constexpr qsizetype MAX_RESPONSE_BYTES = 16*4095;
constexpr int MAX_FLOW_WAITS = 3;
constexpr int MAX_TRANSACTION_MS = 120000;
bool hex_digits(const QByteArray& text){
    return std::all_of(text.cbegin(),text.cend(),[](unsigned char c){
        return (c>='0'&&c<='9')||(c>='A'&&c<='F')||(c>='a'&&c<='f');
    });
}
}

ELM327_Server::ELM327_Server(
    std::uint8_t default_bus,
    int default_timeout,
    QObject* parent)
    :QObject(parent),
     bus(default_bus),
     configured_timeout_ms(std::clamp(default_timeout,MIN_TIMEOUT_MS,MAX_TIMEOUT_MS))
{
    timer = new QTimer(this);
    consecutive_timer = new QTimer(this);
    admission_timer = new QTimer(this);
    total_timer = new QTimer(this);
    admission_timer->setSingleShot(true);
    admission_timer->setTimerType(Qt::PreciseTimer);
    total_timer->setSingleShot(true);
    total_timer->setTimerType(Qt::PreciseTimer);
    connect(admission_timer,&QTimer::timeout,this,&ELM327_Server::dispatch_next_tx);
    connect(total_timer,&QTimer::timeout,this,&ELM327_Server::response_timeout);
    server = new QTcpServer(this);
    timer->setSingleShot(true);
    timer->setTimerType(Qt::PreciseTimer);
    connect(timer,&QTimer::timeout,this,&ELM327_Server::response_timeout);
    consecutive_timer->setSingleShot(true);
    consecutive_timer->setTimerType(Qt::PreciseTimer);
    connect(consecutive_timer,&QTimer::timeout,
            this,&ELM327_Server::send_next_consecutive);
    connect(server,&QTcpServer::newConnection,
            this,&ELM327_Server::on_new_connection);
    reset_settings();
}

bool ELM327_Server::start(const QHostAddress& address,quint16 port)
{
    return server->listen(address,port);
}

void ELM327_Server::stop()
{
    clear_request();
    if (client)
    {
        auto* closing=client;
        client = nullptr;
        closing->disconnect(this);
        closing->abort();
        closing->deleteLater();
        emit client_session_closed(client_generation_);
        emit client_disconnected();
    }
    server->close();
    request_active = false;
    active_tx_tokens.clear();
}

quint16 ELM327_Server::server_port() const
{
    return server->serverPort();
}
void ELM327_Server::set_tx_broker(CAN_TX_Broker* broker){
    if(tx_broker_)disconnect(tx_broker_,nullptr,this,nullptr);
    tx_broker_=broker;
    if(broker)connect(broker,&CAN_TX_Broker::tx_dispatched,this,[this](DiagnosticSource source,quint64 token){
        if(source==DiagnosticSource::Elm&&request_active&&active_tx_tokens.contains(token)&&!request_dispatched_){
            request_dispatched_=true;request_fence_=std::chrono::steady_clock::now();
        }
    },Qt::DirectConnection);
}

void ELM327_Server::accept_frame(const T_RAW_CAN_Frame& frame)
{
    if (!client || !request_active || !request_dispatched_ || frame.bus != bus || frame.dlc>8 ||
        frame.received_at==std::chrono::steady_clock::time_point{} ||
        frame.received_at<request_fence_ ||
        (frame.flags & CorsaCanProtocol::FLAG_RTR) != 0 ||
        !response_id_matches(frame))return;

    QByteArray bytes;
    bytes.reserve(frame.dlc);
    for (std::uint8_t index = 0; index < frame.dlc; ++index)
        bytes.append(char(frame.data[index]));
    if (auto_format && !bytes.isEmpty() &&
        (static_cast<quint8>(bytes[0]) & 0xF0U) == 0x30U &&
        awaiting_flow_control)
    {
        const quint8 flow_status = static_cast<quint8>(bytes[0]) & 0x0FU;
        if (flow_status == 1)
        {
            if(++flow_wait_count_>MAX_FLOW_WAITS){finish_obd(false);return;}
            timer->start(timeout_ms);
            return;
        }
        if (flow_status != 0)
        {
            finish_obd(false);
            return;
        }
        outbound_block_size = bytes.size() > 1
            ? static_cast<quint8>(bytes[1]) : 0;
        outbound_block_sent = 0;
        awaiting_flow_control = false;
        flow_wait_count_ = 0;
        int separation_ms = 0;
        if (bytes.size() > 2)
        {
            const quint8 stmin = static_cast<quint8>(bytes[2]);
            if (stmin <= 0x7F)separation_ms = stmin;
            else if (stmin >= 0xF1 && stmin <= 0xF9)separation_ms = 1;
        }
        outbound_separation_ms = std::max(0,separation_ms);
        consecutive_timer->start(outbound_separation_ms);
        return;
    }
    if (!auto_format)
    {
        complete_response(frame.can_id,bytes);
        return;
    }
    if (bytes.isEmpty())return;

    const quint8 pci = static_cast<quint8>(bytes[0]);
    switch (pci & 0xF0U)
    {
    case 0x00:
    {
        const qsizetype length = pci & 0x0FU;
        if (length > bytes.size() - 1)return;
        const QByteArray payload = bytes.mid(1,length);
        if (payload_matches(payload))complete_response(frame.can_id,payload);
        break;
    }
    case 0x10:
    {
        if (bytes.size() < 2)return;
        const qsizetype total = ((pci & 0x0FU) << 8U) |
            static_cast<quint8>(bytes[1]);
        if (total <= 6 || total > 4095)return;
        qsizetype reserved=0;
        for(const auto& a:assemblies)reserved+=a.total;
        for(const auto& p:completed)reserved+=p.size();
        reserved-=assemblies.value(frame.can_id).total;
        if((!assemblies.contains(frame.can_id)&&!completed.contains(frame.can_id)&&
            assemblies.size()+completed.size()>=MAX_RESPONSE_IDS)||
            reserved+total>MAX_RESPONSE_BYTES)return;
        Assembly assembly;
        assembly.total = total;
        assembly.payload = bytes.mid(2,std::min<qsizetype>(6,total));
        assemblies.insert(frame.can_id,assembly);
        if (auto_flow_control)
        {
            QByteArray flow(8,char(0));
            flow[0] = char(0x30);
            std::uint32_t flow_id = request_id;
            if (!extended && frame.can_id >= 0x7E8 && frame.can_id <= 0x7EF)
                flow_id = frame.can_id - 8;
            send_can(flow_id,flow,true);
        }
        break;
    }
    case 0x20:
    {
        auto iterator = assemblies.find(frame.can_id);
        if (iterator == assemblies.end())return;
        const quint8 sequence = pci & 0x0FU;
        if (sequence != iterator->next_sequence)
        {
            assemblies.erase(iterator);
            return;
        }
        iterator->next_sequence = (iterator->next_sequence + 1U) & 0x0FU;
        iterator->payload.append(bytes.mid(1,iterator->total-iterator->payload.size()));
        if (iterator->payload.size() >= iterator->total)
        {
            const QByteArray payload = iterator->payload.left(iterator->total);
            assemblies.erase(iterator);
            if (payload_matches(payload))complete_response(frame.can_id,payload);
        }
        break;
    }
    default:
        break;
    }
}

void ELM327_Server::accept_tx_rejection(
    quint64 token,
    const QString& reason)
{
    const auto it=active_tx_tokens.find(token);
    if(it==active_tx_tokens.end())return;
    const bool current=request_active && it.value()==request_generation;
    active_tx_tokens.erase(it);
    if(!current)return;
    emit warning(QStringLiteral("ELM CAN TX rejected: %1").arg(reason));
    if (request_active)
    {
        clear_request();
        send_line("CAN ERROR");
        send_prompt();
    }
}

void ELM327_Server::accept_tx_result(
    quint64 token,
    const T_CAN_TX_Result& result)
{
    const auto it=active_tx_tokens.find(token);
    if(it==active_tx_tokens.end())return;
    const bool current=request_active && it.value()==request_generation;
    active_tx_tokens.erase(it);
    if(!current)return;
    if (result.app_outcome_valid ? result.outcome==AppTx::Outcome::Sent : result.status==CorsaCanProtocol::TxStatus::SENT){
        if(!pending_can_.isEmpty())dispatch_next_tx();
        else if(!awaiting_flow_control&&!outbound_payload.isEmpty())consecutive_timer->start(outbound_separation_ms);
        return;
    }
    if (request_active)
    {
        clear_request();
        send_line("CAN ERROR");
        send_prompt();
    }
}

void ELM327_Server::on_new_connection()
{
    while (server->hasPendingConnections())
    {
        QTcpSocket* incoming = server->nextPendingConnection();
        if (client)
        {
            incoming->disconnectFromHost();
            incoming->deleteLater();
            continue;
        }
        client = incoming;++client_generation_;
        client->setReadBufferSize(MAX_COMMAND_BYTES+1);
        input.clear();parse_scheduled_=false;input_times_.clear();input_clock_.start();
        reset_settings();
        connect(client,&QTcpSocket::readyRead,
                this,&ELM327_Server::on_ready_read);
        connect(client,&QTcpSocket::disconnected,
                this,&ELM327_Server::on_disconnected);
        emit client_connected();
        if(client&&client->bytesAvailable()){
            input.append(client->read(MAX_COMMAND_BYTES+1));process_input(client_generation_);
        }
    }
}

void ELM327_Server::on_ready_read()
{
    if (!client||sender()!=client)return;
    input.append(client->read(MAX_COMMAND_BYTES+1-input.size()));
    if(!parse_scheduled_)process_input(client_generation_);
}
void ELM327_Server::process_input(quint64 generation)
{
    if(generation!=client_generation_||!client)return;
    parse_scheduled_=false;
    if (input.size() > MAX_COMMAND_BYTES)
    {
        close_client("ELM input limit exceeded");
        return;
    }
    for (int budget=0;budget<32&&client;++budget)
    {
        const qsizetype cr = input.indexOf('\r');
        if (cr < 0)return;
        const auto now=input_clock_.elapsed();
        while(!input_times_.isEmpty()&&now-input_times_.head()>=1000)input_times_.dequeue();
        if(input_times_.size()>=1024){close_client("ELM command rate exceeded");return;}
        input_times_.enqueue(now);
        QByteArray command = input.left(cr);
        input.remove(0,cr + 1);
        while (!input.isEmpty() && input.front() == '\n')input.remove(0,1);
        process_command(command);
    }
    if(client&&input.contains('\r')){
        parse_scheduled_=true;QTimer::singleShot(0,this,[this,generation]{process_input(generation);});
    }
}

void ELM327_Server::on_disconnected()
{
    auto* disconnected=qobject_cast<QTcpSocket*>(sender());
    if(!disconnected)return;
    if(disconnected!=client){disconnected->deleteLater();return;}
    client = nullptr;
    input.clear();parse_scheduled_=false;input_times_.clear();
    clear_request();
    disconnected->deleteLater();
    emit client_session_closed(client_generation_);
    emit client_disconnected();
}

void ELM327_Server::response_timeout()
{
    finish_obd(true);
}

void ELM327_Server::reset_settings()
{
    clear_request();
    timeout_ms = configured_timeout_ms;
    echo = true;
    linefeeds = false;
    spaces = true;
    headers = false;
    auto_format = true;
    auto_flow_control = true;
    request_id = 0x7E0;
    extended = false;
    response_filter_enabled = false;
    response_filter = 0;
    filter_mask = 0;
    filter_value = 0;
    request_active = false;
    assemblies.clear();
    completed.clear();
    outbound_payload.clear();
    awaiting_flow_control = false;
}

void ELM327_Server::process_command(const QByteArray& raw)
{
    QByteArray command = raw.trimmed().toUpper();
    command.replace(" ","");
    command.replace("\t","");
    if (echo && !raw.isEmpty())send_line(raw.trimmed());
    if(!client)return;
    if (command.isEmpty())
    {
        send_prompt();
        return;
    }
    if (request_active)
    {
        send_line("BUSY");
        send_prompt();
        return;
    }
    if (command.startsWith("AT"))
    {
        if (!process_at(command))send_line("?");
        send_prompt();
        return;
    }
    process_obd(command);
}

bool ELM327_Server::process_at(const QByteArray& command)
{
    if (command == "ATZ" || command == "ATWS")
    {
        reset_settings();
        send_line("ELM327 v1.5");
        return true;
    }
    if (command == "ATI") { send_line("ELM327 v1.5"); return true; }
    if (command == "AT@1") { send_line("Corsa Core ELM327"); return true; }
    if (command == "ATD") { reset_settings(); send_ok(); return true; }
    if (command == "ATE0" || command == "ATE1")
    { echo = command.endsWith('1'); send_ok(); return true; }
    if (command == "ATL0" || command == "ATL1")
    { linefeeds = command.endsWith('1'); send_ok(); return true; }
    if (command == "ATS0" || command == "ATS1")
    { spaces = command.endsWith('1'); send_ok(); return true; }
    if (command == "ATH0" || command == "ATH1")
    { headers = command.endsWith('1'); send_ok(); return true; }
    if (command == "ATCAF0" || command == "ATCAF1")
    { auto_format = command.endsWith('1'); send_ok(); return true; }
    if (command == "ATCFC0" || command == "ATCFC1")
    { auto_flow_control = command.endsWith('1'); send_ok(); return true; }
    if (command == "ATSP0" || command == "ATSP6")
    { send_ok(); return true; }
    if (command.startsWith("ATSP") && command != "ATSP0" && command != "ATSP6")
    { send_line("?"); return true; }
    if (command == "ATDP")
    { send_line("AUTO, ISO 15765-4 (CAN 11/500)"); return true; }
    if (command == "ATDPN") { send_line("A6"); return true; }
    // No physical voltage source is connected to this adapter.
    if (command == "ATRV") { send_line("?"); return true; }
    if (command.startsWith("ATST") && command.size() == 6)
    {
        bool ok = false;
        const int value = command.mid(4).toInt(&ok,16);
        if (!ok||!hex_digits(command.mid(4)))return false;
        timeout_ms = std::clamp(value == 0 ? configured_timeout_ms : value * 4,
                                MIN_TIMEOUT_MS,MAX_TIMEOUT_MS);
        send_ok();
        return true;
    }
    if (command.startsWith("ATSH"))
    {
        const QByteArray text = command.mid(4);
        std::uint32_t id = 0;
        if ((text.size() != 3 && text.size() != 8) || !parse_id(text,id))return false;
        request_id = id;
        extended = text.size() == 8;
        send_ok();
        return true;
    }
    if (command.startsWith("ATCRA"))
    {
        const QByteArray text = command.mid(5);
        if (text.isEmpty())
        {
            response_filter_enabled = false;
            send_ok();
            return true;
        }
        std::uint32_t value = 0;
        if (!parse_id(text,value))return false;
        response_filter = value;
        response_filter_enabled = true;
        send_ok();
        return true;
    }
    if (command.startsWith("ATCM") || command.startsWith("ATCF"))
    {
        const bool mask = command.startsWith("ATCM");
        std::uint32_t value = 0;
        if (!parse_id(command.mid(4),value))return false;
        if (mask)filter_mask = value; else filter_value = value;
        send_ok();
        return true;
    }
    if (command == "ATAT0" || command == "ATAT1" || command == "ATAT2" ||
        command == "ATAL" || command == "ATNL")
    { send_ok(); return true; }
    if (command == "ATPC")
    {
        clear_request();
        send_ok();
        return true;
    }
    return false;
}

void ELM327_Server::process_obd(const QByteArray& command)
{
    QByteArray payload;
    if (!parse_hex(command,payload) || payload.isEmpty() || payload.size() > 4095 ||
        (!auto_format&&payload.size()>8))
    {
        send_line("?");
        send_prompt();
        return;
    }
    clear_request();
    if(tx_broker_&&!tx_broker_->begin_transaction(DiagnosticSource::Elm,client_generation_,bus)){
        send_line("CAN ERROR");send_prompt();return;
    }
    ++request_generation;
    request_payload = payload;
    request_active = true;
    request_fence_=std::chrono::steady_clock::now();
    const int frames=auto_format&&payload.size()>7?1+int((payload.size()-6+6)/7):1;
    total_timer->start(frames==1?timeout_ms:std::min(MAX_TRANSACTION_MS,timeout_ms+frames*(timeout_ms+1127)));
    functional_request = !extended && request_id == 0x7DF;
    assemblies.clear();
    completed.clear();
    QByteArray frame(8,char(0));
    if (auto_format)
    {
        if (payload.size() <= 7)
        {
            frame[0] = char(payload.size());
            std::copy(payload.cbegin(),payload.cend(),frame.begin() + 1);
        }
        else
        {
            frame[0] = char(0x10U | ((payload.size() >> 8U) & 0x0FU));
            frame[1] = char(payload.size() & 0xFFU);
            std::copy_n(payload.cbegin(),6,frame.begin() + 2);
            outbound_payload = payload;
            outbound_offset = 6;
            outbound_sequence = 1;
            awaiting_flow_control = true;
        }
    }
    else
    {
        frame = payload;
        frame.resize(8);
        for (qsizetype index = payload.size(); index < frame.size(); ++index)
            frame[index] = char(0);
    }
    send_can(request_id,frame,false);
    if(request_active&&!timer->isActive())timer->start(timeout_ms);
}

bool ELM327_Server::parse_hex(
    const QByteArray& text,
    QByteArray& bytes) const
{
    if ((text.size() & 1) != 0||!hex_digits(text))return false;
    bytes.clear();
    bytes.reserve(text.size() / 2);
    for (qsizetype index = 0; index < text.size(); index += 2)
    {
        bool ok = false;
        const int value = text.mid(index,2).toInt(&ok,16);
        if (!ok)return false;
        bytes.append(char(value));
    }
    return true;
}

bool ELM327_Server::parse_id(
    const QByteArray& text,
    std::uint32_t& value) const
{
    if (text.isEmpty() || text.size() > 8||!hex_digits(text))return false;
    bool ok = false;
    const qulonglong parsed = text.toULongLong(&ok,16);
    if (!ok || parsed > CorsaCanProtocol::EXTENDED_ID_MAX)return false;
    value = static_cast<std::uint32_t>(parsed);
    return true;
}

bool ELM327_Server::response_id_matches(const T_RAW_CAN_Frame& frame) const
{
    const bool frame_extended =
        (frame.flags & CorsaCanProtocol::FLAG_EXTENDED) != 0;
    if (frame_extended != extended)return false;
    if (response_filter_enabled && frame.can_id != response_filter)return false;
    if (filter_mask != 0 &&
        (frame.can_id & filter_mask) != (filter_value & filter_mask))return false;
    if (extended)return response_filter_enabled || frame.can_id != request_id;
    if (request_id == 0x7DF)
        return frame.can_id >= 0x7E8 && frame.can_id <= 0x7EF;
    if (request_id >= 0x7E0 && request_id <= 0x7E7)
        return frame.can_id == request_id + 8;
    return response_filter_enabled || frame.can_id != request_id;
}

bool ELM327_Server::payload_matches(const QByteArray& payload) const
{
    if (payload.isEmpty() || request_payload.isEmpty())return false;
    const quint8 service = static_cast<quint8>(request_payload[0]);
    if (static_cast<quint8>(payload[0]) == 0x7F)
        return payload.size() >= 2 &&
               static_cast<quint8>(payload[1]) == service;
    if (static_cast<quint8>(payload[0]) != quint8(service + 0x40U))return false;
    const qsizetype compare = std::min<qsizetype>(2,request_payload.size() - 1);
    return payload.size() >= compare + 1 &&
           payload.mid(1,compare) == request_payload.mid(1,compare);
}

void ELM327_Server::complete_response(
    std::uint32_t id,
    const QByteArray& payload)
{
    if(!completed.contains(id)&&completed.size()+assemblies.size()>=MAX_RESPONSE_IDS)return;
    qsizetype size=payload.size();
    for(auto it=completed.cbegin();it!=completed.cend();++it)if(it.key()!=id)size+=it->size();
    for(const auto& a:assemblies)size+=a.total;
    if(size>MAX_RESPONSE_BYTES)return;
    completed.insert(id,payload);
    if (!functional_request)finish_obd(false);
}

void ELM327_Server::finish_obd(bool timed_out)
{
    if (!request_active)return;
    timer->stop();
    consecutive_timer->stop();
    request_active = false;
    if (completed.isEmpty())
    {
        send_line(timed_out ? QByteArray("NO DATA") : QByteArray("CAN ERROR"));
    }
    else
    {
        QList<std::uint32_t> ids = completed.keys();
        std::sort(ids.begin(),ids.end());
        for (std::uint32_t id : ids)
            send_line(format_payload(id,completed.value(id)));
    }
    clear_request();
    send_prompt();
}

void ELM327_Server::clear_request()
{
    timer->stop();consecutive_timer->stop();request_active=false;
    admission_timer->stop();total_timer->stop();pending_can_.clear();flow_wait_count_=0;request_dispatched_=false;
    active_tx_tokens.clear();assemblies.clear();completed.clear();
    if(tx_broker_)tx_broker_->cancel_queued(DiagnosticSource::Elm,client_generation_,"elm_request_closed_before_dispatch");
    if(tx_broker_)tx_broker_->end_transaction(DiagnosticSource::Elm,client_generation_);
    outbound_payload.clear();request_payload.clear();awaiting_flow_control=false;
}

void ELM327_Server::send_next_consecutive()
{
    if (!request_active || awaiting_flow_control || outbound_payload.isEmpty() ||
        !active_tx_tokens.isEmpty()||!pending_can_.isEmpty())
        return;
    QByteArray frame(8,char(0));
    frame[0] = char(0x20U | outbound_sequence);
    const qsizetype count = std::min<qsizetype>(
        7,outbound_payload.size() - outbound_offset);
    std::copy_n(outbound_payload.cbegin() + outbound_offset,
                count,frame.begin() + 1);
    outbound_offset += count;
    outbound_sequence = (outbound_sequence + 1U) & 0x0FU;
    ++outbound_block_sent;
    send_can(request_id,frame,false);
    if(!request_active)return;
    if (outbound_offset >= outbound_payload.size())
    {
        outbound_payload.clear();
        return;
    }
    if (outbound_block_size != 0 &&
        outbound_block_sent >= outbound_block_size)
    {
        awaiting_flow_control = true;
        return;
    }
    // The next CF is scheduled only after this frame has a definite SENT result.
}

void ELM327_Server::send_can(
    std::uint32_t id,
    const QByteArray& data,
    bool flow_control)
{
    if(!client||!request_active)return;
    if(pending_can_.size()>=MAX_RESPONSE_IDS){finish_obd(false);return;}
    pending_can_.enqueue({id,data,flow_control});
    if(pending_can_.size()==1){
        admission_deadline_=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeout_ms+1000);
        dispatch_next_tx();
    }
}
void ELM327_Server::dispatch_next_tx(){
    if(!client||!request_active||pending_can_.isEmpty()||!active_tx_tokens.isEmpty())return;
    const int delay=tx_broker_?tx_broker_->admission_delay_ms(bus,DiagnosticSource::Elm,client_generation_):0;
    if(delay<0||std::chrono::steady_clock::now()>=admission_deadline_){finish_obd(false);return;}
    if(delay>0){admission_timer->start(std::max(1,delay));timer->start(timeout_ms+1000);return;}
    const auto next=pending_can_.dequeue();
    admission_deadline_=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeout_ms+1000);
    const quint64 token = next_token++;
    active_tx_tokens.insert(token,request_generation);
    if(!tx_broker_&&!request_dispatched_){request_dispatched_=true;request_fence_=std::chrono::steady_clock::now();}
    timer->start(timeout_ms);
    emit can_tx_requested(
        token,bus,
        extended ? CorsaCanProtocol::FLAG_EXTENDED : 0,
        next.id,next.data,static_cast<std::uint8_t>(next.data.size()));
}

void ELM327_Server::send_line(const QByteArray& text)
{
    if(text.size()>MAX_OUTPUT_BYTES){close_client("ELM output limit exceeded");return;}
    send_bytes(text+(linefeeds?"\r\n":"\r"));
}

void ELM327_Server::send_prompt()
{
    send_bytes(">");
}
void ELM327_Server::send_bytes(const QByteArray& bytes){
    if(!client)return;
    if(client->bytesToWrite()+bytes.size()>MAX_OUTPUT_BYTES){close_client("ELM output limit exceeded");return;}
    if(client->write(bytes)<0)close_client("ELM output failed");
}
void ELM327_Server::close_client(const QString& reason){
    if(!client)return;
    auto* old=client;client=nullptr;disconnect(old,nullptr,this,nullptr);
    input.clear();parse_scheduled_=false;input_times_.clear();clear_request();old->abort();old->deleteLater();
    emit warning(reason);emit client_session_closed(client_generation_);emit client_disconnected();
}

void ELM327_Server::send_ok()
{
    send_line("OK");
}

QByteArray ELM327_Server::format_payload(
    std::uint32_t id,
    const QByteArray& payload) const
{
    QByteArray result;
    if (headers)
    {
        result.append(format_header(id));
        if (spaces)result.append(' ');
        if (auto_format && payload.size() <= 7)
        {
            result.append(QByteArray::number(payload.size(),16)
                .rightJustified(2,'0').toUpper());
            if (spaces)result.append(' ');
        }
    }
    result.append(format_bytes(payload));
    return result;
}

QByteArray ELM327_Server::format_bytes(const QByteArray& bytes) const
{
    QByteArray result;
    for (qsizetype index = 0; index < bytes.size(); ++index)
    {
        if (spaces && index != 0)result.append(' ');
        result.append(QByteArray::number(static_cast<quint8>(bytes[index]),16)
            .rightJustified(2,'0').toUpper());
    }
    return result;
}

QByteArray ELM327_Server::format_header(std::uint32_t id) const
{
    return QByteArray::number(id,16)
        .rightJustified(extended ? 8 : 3,'0').toUpper();
}
