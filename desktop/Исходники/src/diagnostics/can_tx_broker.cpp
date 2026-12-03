#include "can_tx_broker.h"
#include <QDateTime>
#include <QTimer>
#include <algorithm>

namespace {
T_CAN_TX_Result localResult(AppTx::Outcome outcome,const QString& reason){
    T_CAN_TX_Result r;r.app_outcome_valid=true;r.outcome=outcome;r.reason=reason;return r;
}
}
CAN_TX_Broker::CAN_TX_Broker(QObject* parent):QObject(parent){
    id_counter=static_cast<quint32>(QDateTime::currentMSecsSinceEpoch());request_clock.start();
}
void CAN_TX_Broker::reserve_request_id(std::uint32_t id){if(id)used_ids.insert(id);}
void CAN_TX_Broker::set_dispatch_admission(std::function<int(quint8)> query){dispatch_admission_=std::move(query);}
bool CAN_TX_Broker::begin_transaction(DiagnosticSource source,quint64 generation,std::uint8_t bus){
    if(stopping||!AppTx::busValid(bus)||!(available_mask_&(1U<<bus)))return false;
    auto& r=reservations_[AppTx::deviceIndex(bus)];
    if(r.active&&(r.source!=source||r.generation!=generation))return false;
    r={true,source,generation};return true;
}
void CAN_TX_Broker::end_transaction(DiagnosticSource source,quint64 generation){
    for(auto& r:reservations_)if(r.active&&r.source==source&&r.generation==generation)r.active=false;
}
int CAN_TX_Broker::admission_delay_ms(std::uint8_t bus,DiagnosticSource source,quint64 generation){
    if(stopping||!AppTx::busValid(bus)||!(available_mask_&(1U<<bus)))return -1;
    const auto& r=reservations_[AppTx::deviceIndex(bus)];
    const int reserved=r.active&&(r.source!=source||r.generation!=generation)?1:0;
    int credits=0;
    for(const auto& tx:queue)if(AppTx::deviceIndex(tx.request.bus)==AppTx::deviceIndex(bus))++credits;
    for(const auto& tx:wire_contexts)if(AppTx::deviceIndex(tx.request.bus)==AppTx::deviceIndex(bus))++credits;
    if(queue.size()>=128-reserved||credits>=64-reserved)return 10;
    auto& times=request_times[AppTx::deviceIndex(bus)];const auto now=request_clock.elapsed();
    while(!times.isEmpty()&&now-times.head()>=1000)times.dequeue();
    int queued=0;for(const auto& tx:queue)if(AppTx::deviceIndex(tx.request.bus)==AppTx::deviceIndex(bus))++queued;
    const int local=times.size()+queued<7-reserved?0:(times.isEmpty()?10:int(1000-(now-times.head())));
    if(!dispatch_admission_)return local;
    const int actual=dispatch_admission_(bus);return actual<0?-1:std::max(local,actual);
}
void CAN_TX_Broker::publish(const DiagnosticTx& tx,quint8 phase,T_CAN_TX_Result result){
    result.request_id=tx.request.request_id;result.bus=tx.request.bus;result.can_id=tx.request.can_id;
    emit tx_event({tx,phase,result,result.host_received_ms?result.host_received_ms:QDateTime::currentMSecsSinceEpoch()});
}
void CAN_TX_Broker::finish(const DiagnosticTx& tx,T_CAN_TX_Result result){
    result.request_id=tx.request.request_id;result.bus=tx.request.bus;result.can_id=tx.request.can_id;
    used_ids.remove(tx.request.request_id);queued_ids.remove(tx.request.request_id);
    completed.insert(tx.request.request_id,tx);completed_order.enqueue(tx.request.request_id);
    while(completed_order.size()>512)completed.remove(completed_order.dequeue());
    publish(tx,1,result);
    emit tx_result(tx.source,tx.token,result);
}
bool CAN_TX_Broker::submit(DiagnosticSource source,quint64 token,std::uint8_t bus,
    std::uint8_t flags,std::uint32_t id,const QByteArray& data,std::uint8_t dlc,
    quint64 generation,quint64 client_id){
    DiagnosticTx tx;tx.source=source;tx.token=token;tx.client_generation=generation;tx.client_request_id=client_id;
    tx.created_ms=QDateTime::currentMSecsSinceEpoch();
    tx.admitted_monotonic_ms=request_clock.elapsed();
    tx.request.request_id=next_request_id();tx.request.bus=bus;tx.request.flags=flags;tx.request.can_id=id;tx.request.dlc=dlc;
    std::copy_n(data.cbegin(),std::min<qsizetype>(8,data.size()),tx.request.data.begin());
    const auto reject=[&](const QString& why){auto r=localResult(AppTx::Outcome::NotSent,why);finish(tx,r);emit tx_rejected(source,token,why);return false;};
    if(!AppTx::busValid(bus)||!CorsaCanProtocol::flags_valid(flags)||!CorsaCanProtocol::dlc_valid(dlc)
        ||!CorsaCanProtocol::can_id_valid(id,flags)||data.size()>8||data.size()>dlc
        ||((flags&CorsaCanProtocol::FLAG_RTR)&&!data.isEmpty()))return reject("invalid_frame");
    if(stopping)return reject("shutting_down");
    if(!(available_mask_&(1U<<bus)))return reject("unsupported_or_unauthorized_route");
    int credits=0;
    for(const auto& q:queue)if(AppTx::deviceIndex(q.request.bus)==AppTx::deviceIndex(bus))++credits;
    for(const auto& q:wire_contexts)if(AppTx::deviceIndex(q.request.bus)==AppTx::deviceIndex(bus))++credits;
    const auto& reservation=reservations_[AppTx::deviceIndex(bus)];
    const int reserved=reservation.active&&(reservation.source!=source||reservation.generation!=generation)?1:0;
    if(queue.size()>=128-reserved||credits>=64-reserved)return reject("device_credit_exhausted");
    auto& times=request_times[AppTx::deviceIndex(bus)];const auto now=request_clock.elapsed();
    while(!times.isEmpty()&&now-times.head()>=1000)times.dequeue();
    int queued=0;for(const auto& q:queue)if(AppTx::deviceIndex(q.request.bus)==AppTx::deviceIndex(bus))++queued;
    if(times.size()+queued>=7-reserved)return reject("device_rate_limited");
    queued_ids.insert(tx.request.request_id);queue.enqueue(tx);
    publish(tx,0,localResult(AppTx::Outcome::Pending,"accepted"));
    if(!drain_scheduled){drain_scheduled=true;QTimer::singleShot(0,this,&CAN_TX_Broker::drain_one);}return true;
}
void CAN_TX_Broker::accept_result(const T_CAN_TX_Result& input,qint64 pc_ms){
    auto r=input;if(!r.host_received_ms)r.host_received_ms=pc_ms;
    auto it=pending.find(r.request_id);
    if(it==pending.end()){
        if(wire_contexts.contains(r.request_id))publish(wire_contexts.value(r.request_id),2,r);
        else if(completed.contains(r.request_id))publish(completed.value(r.request_id),2,r);
        if(!r.wire_credit_held)wire_contexts.remove(r.request_id);
        return;
    }
    const auto tx=it.value();pending.erase(it);finish(tx,r);
    if(!r.wire_credit_held)wire_contexts.remove(r.request_id);
}
void CAN_TX_Broker::release_wire_credit(quint32 id){wire_contexts.remove(id);}
void CAN_TX_Broker::accept_rejection(quint32 id,const QString& reason){
    auto it=pending.find(id);if(it==pending.end())return;
    const auto tx=it.value();pending.erase(it);
    // Compatibility seam: an unclassified legacy rejection cannot prove that
    // no bytes were written. Structured USB results use accept_result instead.
    finish(tx,localResult(AppTx::Outcome::Unknown,reason));emit tx_rejected(tx.source,tx.token,reason);
}
void CAN_TX_Broker::drain_one(){
    drain_scheduled=false;if(queue.isEmpty()||stopping)return;
    const auto& head=queue.head();const auto now=request_clock.elapsed();
    auto& times=request_times[AppTx::deviceIndex(head.request.bus)];
    while(!times.isEmpty()&&now-times.head()>=1000)times.dequeue();
    int delay=times.size()<7?0:int(1000-(now-times.head()));
    if(dispatch_admission_){const int actual=dispatch_admission_(head.request.bus);delay=actual<0?-1:std::max(delay,actual);}
    if(delay<0||now-head.admitted_monotonic_ms>=5000){
        const auto tx=queue.dequeue();finish(tx,localResult(AppTx::Outcome::NotSent,delay<0?"dispatch_route_unavailable":"dispatch_admission_timeout"));
    }else if(delay>0){
        drain_scheduled=true;QTimer::singleShot(std::min(delay,int(5000-(now-head.admitted_monotonic_ms))),this,&CAN_TX_Broker::drain_one);return;
    }else{
    const auto tx=queue.dequeue();queued_ids.remove(tx.request.request_id);
    used_ids.insert(tx.request.request_id);pending.insert(tx.request.request_id,tx);
    wire_contexts.insert(tx.request.request_id,tx);
    // Reserve the dispatch slot before callbacks; stamp it again after the
    // synchronous manager handoff so this window never predates manager's.
    times.enqueue(request_clock.elapsed());
    emit tx_dispatched(tx.source,tx.token);
    emit request_ready(tx.request);
    times.back()=request_clock.elapsed();
    }
    if(!queue.isEmpty()){drain_scheduled=true;QTimer::singleShot(0,this,&CAN_TX_Broker::drain_one);}
}
void CAN_TX_Broker::cancel_client(DiagnosticSource source,quint64 generation){
    end_transaction(source,generation);
    cancel_queued(source,generation,"client_disconnected_before_dispatch");
    const auto ids=pending.keys();
    for(auto id:ids){auto tx=pending.value(id);if(tx.source==source&&tx.client_generation==generation){
        pending.remove(id);finish(tx,localResult(AppTx::Outcome::Unknown,"client_disconnected_after_dispatch"));}}
}
void CAN_TX_Broker::cancel_queued(DiagnosticSource source,quint64 generation,const QString& reason){
    QQueue<DiagnosticTx> retained;
    while(!queue.isEmpty()){auto tx=queue.dequeue();if(tx.source==source&&tx.client_generation==generation)
        finish(tx,localResult(AppTx::Outcome::NotSent,reason));else retained.enqueue(tx);}
    queue=std::move(retained);
}
void CAN_TX_Broker::shutdown(){
    stopping=true;
    while(!queue.isEmpty())finish(queue.dequeue(),localResult(AppTx::Outcome::NotSent,"shutdown_before_dispatch"));
    const auto requests=pending;pending.clear();
    for(const auto& tx:requests)finish(tx,localResult(AppTx::Outcome::Unknown,"shutdown_after_dispatch"));
}
void CAN_TX_Broker::invalidate_buses(quint8 mask){
    QQueue<DiagnosticTx> keep;
    while(!queue.isEmpty()){auto tx=queue.dequeue();if(mask&(1U<<tx.request.bus))finish(tx,localResult(AppTx::Outcome::NotSent,"session_lost_before_dispatch"));else keep.enqueue(tx);}
    queue=std::move(keep);
}
void CAN_TX_Broker::set_tx_mask(quint8 mask){const auto lost=available_mask_&~mask;available_mask_=mask;if(lost)invalidate_buses(lost);}
std::uint32_t CAN_TX_Broker::next_request_id(){
    do{++id_counter;if(!id_counter)++id_counter;}while(used_ids.contains(id_counter)||queued_ids.contains(id_counter)||completed.contains(id_counter)||wire_contexts.contains(id_counter));return id_counter;
}
