#pragma once
#include "startup_log.h"
#include <QObject>
#include <QMutex>
#include <QTimer>
#include <QDebug>
#include <array>
#include <memory>

// Diagnostics only. Normal RX/TX results and audit events retain their own
// delivery paths. Floods keep sixteen bounded first/last samples and counters,
// with one main-thread wakeup. Producers never write files themselves.
class CoalescedDiagnostics:public std::enable_shared_from_this<CoalescedDiagnostics> {
public:
    explicit CoalescedDiagnostics(QObject* receiver):receiver_(receiver){}
    void submit(int category,const QString& text,quint64 amount=0){
        bool post=false;
        {QMutexLocker lock(&mutex_);auto& item=items_[static_cast<unsigned>(category)%items_.size()];
            if(!item.count)item.first=text.left(512);
            ++item.count;item.amount+=amount;item.last=text.left(512);
            if(!posted_){posted_=true;post=true;}}
        if(post){const auto self=shared_from_this();QMetaObject::invokeMethod(receiver_,[self]{
            QTimer::singleShot(1000,self->receiver_,[self]{self->flushPending();});},Qt::QueuedConnection);}
    }
    // Call on the receiver thread after producers have stopped, to persist
    // shutdown failures even when the main event loop no longer runs.
    void flushPending(){
        std::array<Item,16> batch;
        {QMutexLocker lock(&mutex_);batch=std::move(items_);items_={};posted_=false;}
        for(const auto& item:batch)if(item.count){const auto line=QStringLiteral("[DIAG x%1 total=%2] %3%4").arg(item.count).arg(item.amount).arg(item.first)
            .arg(item.last==item.first?QString():QStringLiteral(" | last: ")+item.last);STARTUP_LOG::write(line);qInfo().noquote()<<line;}
    }
private:
    struct Item {quint64 count=0,amount=0;QString first,last;};
    QObject* receiver_; // Main application outlives all joined network workers.
    QMutex mutex_;
    std::array<Item,16> items_{};
    bool posted_=false;
};
