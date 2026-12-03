#include "can_frame_logger.h"
#include <QDateTime>
#include <QSqlQuery>
#include <QSqlError>
#include <QDebug>
#include <QTimer>
#include <algorithm>

void CAN_Frame_Logger::enqueue_tx_event(const DiagnosticTxEvent& input){
    QMutexLocker lock(&tx_mutex_);auto event=input;event.result.reason=event.result.reason.left(256);
    if(tx_events_.size()>=512){
        auto accepted=std::find_if(tx_events_.begin(),tx_events_.end(),[](const auto& e){return e.phase==0;});
        if(accepted!=tx_events_.end())tx_events_.erase(accepted);else tx_events_.dequeue();
        ++tx_audit_dropped_;
    }
    tx_events_.enqueue(event);
    if(!tx_notification_){tx_notification_=true;QMetaObject::invokeMethod(this,[this]{drain_tx_events();},Qt::QueuedConnection);}
}
bool CAN_Frame_Logger::drain_tx_events(){
    QQueue<DiagnosticTxEvent> batch;quint64 lost=0;
    {QMutexLocker lock(&tx_mutex_);for(int i=0;i<128&&!tx_events_.isEmpty();++i)batch.enqueue(tx_events_.dequeue());lost=tx_audit_dropped_;tx_audit_dropped_=0;if(batch.isEmpty())tx_notification_=false;}
    if(lost)emit storage_error(QStringLiteral("TX audit bounded queue dropped %1 events").arg(lost));
    if(batch.isEmpty())return true;
    bool ok=logger_ready&&database.transaction();
    for(const auto& event:batch)if(ok)ok=write_tx_event(event);
    if(ok)ok=database.commit();
    if(!ok){database.rollback();emit storage_error("TX audit transaction failed: "+database.lastError().text());}
    {QMutexLocker lock(&tx_mutex_);
        if(!ok)while(!batch.isEmpty()){
            if(tx_events_.size()>=512){tx_events_.removeLast();++tx_audit_dropped_;}
            tx_events_.prepend(batch.takeLast());
        }
        if(tx_events_.isEmpty())tx_notification_=false;
        else if(logger_ready)QTimer::singleShot(ok?0:100,this,[this]{drain_tx_events();});
        else tx_notification_=false;
    }
    return ok;
}
bool CAN_Frame_Logger::write_tx_event(const DiagnosticTxEvent& e){
    const auto& r=e.tx.request;const auto& result=e.result;const auto now=e.pc_ms?e.pc_ms:QDateTime::currentMSecsSinceEpoch();
    const auto outcome=result.app_outcome_valid?result.outcome:(result.status==CorsaCanProtocol::TxStatus::SENT?AppTx::Outcome::Sent:AppTx::Outcome::Unknown);
    const QByteArray data(reinterpret_cast<const char*>(r.data.data()),8);
    QSqlQuery q(database);q.prepare("INSERT INTO can_tx_audit(session_id,request_id,source,client_generation,client_request_id,host_token,"
        "phase,outcome,raw_usb_code,reason,pc_ms,bus,can_id,flags,dlc,data,esp_timestamp_us,tx_buffer) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    q.addBindValue(current_session_id);q.addBindValue(r.request_id?QVariant(qulonglong(r.request_id)):QVariant());
    q.addBindValue(int(e.tx.source));q.addBindValue(QString::number(e.tx.client_generation));q.addBindValue(QString::number(e.tx.client_request_id));q.addBindValue(QString::number(e.tx.token));
    q.addBindValue(e.phase);q.addBindValue(int(outcome));q.addBindValue(result.raw_usb_code<0?QVariant():QVariant(result.raw_usb_code));
    q.addBindValue(result.reason);q.addBindValue(now);q.addBindValue(r.bus);q.addBindValue(qulonglong(r.can_id));q.addBindValue(r.flags);q.addBindValue(r.dlc);q.addBindValue(data);
    q.addBindValue(qulonglong(result.timestamp_us));q.addBindValue(result.tx_buffer);
    if(!q.exec()){emit storage_error(q.lastError().text());return false;}
    // New primary TX rows are inserted complete, never left with NULL status by
    // a synchronous local rejection/timeout. Accepted/late events stay in audit.
    if(e.phase!=1||!r.request_id||!AppTx::busValid(r.bus)||!CorsaCanProtocol::flags_valid(r.flags)
        ||!CorsaCanProtocol::dlc_valid(r.dlc)||!CorsaCanProtocol::can_id_valid(r.can_id,r.flags))return true;
    const int legacy=outcome==AppTx::Outcome::Sent?int(CorsaCanProtocol::TxStatus::SENT):int(CorsaCanProtocol::TxStatus::INTERNAL_ERROR);
    q.prepare("INSERT OR IGNORE INTO can_tx_events(session_id,request_id,requested_pc_ms,completed_pc_ms,bus,can_id,flags,dlc,data,status,esp_timestamp_us,"
        "source,client_generation,client_request_id,normalized_outcome,raw_usb_code,reason) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    q.addBindValue(current_session_id);q.addBindValue(qulonglong(r.request_id));q.addBindValue(e.tx.created_ms?e.tx.created_ms:now);q.addBindValue(now);q.addBindValue(r.bus);q.addBindValue(qulonglong(r.can_id));
    q.addBindValue(r.flags);q.addBindValue(r.dlc);q.addBindValue(data);q.addBindValue(legacy);q.addBindValue(qulonglong(result.timestamp_us));q.addBindValue(int(e.tx.source));
    q.addBindValue(QString::number(e.tx.client_generation));q.addBindValue(QString::number(e.tx.client_request_id));q.addBindValue(int(outcome));
    q.addBindValue(result.raw_usb_code<0?QVariant():QVariant(result.raw_usb_code));q.addBindValue(result.reason);
    if(!q.exec()){emit storage_error(q.lastError().text());return false;}
    return true;
}
