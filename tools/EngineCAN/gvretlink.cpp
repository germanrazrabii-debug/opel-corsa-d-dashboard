#include "gvretlink.h"
#include "monotonicclock.h"
#include "obdcatalog.h"
#include "diagnosticlog.h"
#include <QDateTime>
#include <QNetworkProxy>

namespace {
quint16 u16(const char *p){return quint8(p[0])|(quint16(quint8(p[1]))<<8);}
quint32 u32(const char *p){quint32 v=0;for(int i=0;i<4;++i)v|=quint32(quint8(p[i]))<<(i*8);return v;}
quint64 u64(const char *p){quint64 v=0;for(int i=0;i<8;++i)v|=quint64(quint8(p[i]))<<(i*8);return v;}
void put(QByteArray &b,int offset,quint64 v,int size){for(int i=0;i<size;++i)b[offset+i]=char(v>>(i*8));}
quint8 normalized(quint16 raw){return raw==0?1:raw==5?4:raw<=6?2:3;}
}
GvretLink::GvretLink(QObject *parent):QObject(parent){
    socket_.setProxy(QNetworkProxy::NoProxy); // GVRET is a direct LAN/loopback TCP protocol, never HTTP proxy traffic.
    clock_.start();keepalive_.setInterval(2000);watchdog_.setInterval(100);
    connect(&socket_,&QTcpSocket::connected,this,[this]{
        // Only two harmless bytes first; no long E0 packet before verified discovery.
        socket_.write(QByteArray::fromHex("F1E1"));handshake_.start();activityClock_.start();watchdog_.start();keepalive_.start();
    });
    connect(&keepalive_,&QTimer::timeout,this,[this]{
        if(activityClock_.isValid()&&activityClock_.elapsed()>10000){fail("GVRET: нет данных более 10 секунд");return;}
        if(socket_.state()==QAbstractSocket::ConnectedState)socket_.write(QByteArray::fromHex("F109"));
    });
    connect(&watchdog_,&QTimer::timeout,this,[this]{
        if(!negotiationDone_&&handshake_.isValid()&&handshake_.elapsed()>2500){
            if(probeVerified_){fail("CTX1: не получен opt-in ACK; передача запрещена");return;}
            negotiationDone_=true;txMask_=0;emit capabilitiesChanged();emit errorOccurred("Старый GVRET: только приём; подтверждённый TX требует CTX1");
        }
        QVector<quint32> expired;for(auto it=pending_.begin();it!=pending_.end();++it)if(clock_.elapsed()>=it->deadline)expired.append(it.key());
        for(auto id:expired){if(!pending_.contains(id))continue;const auto p=pending_.take(id);UsbTxResult r;r.correlationId=id;r.bus=p.frame.bus;r.id=p.frame.id;r.resultCode=7;r.outcome=3;r.reason="GVRET terminal timeout; доставка неизвестна, не повторять";emit txResultReceived(r);}
    });
    connect(&socket_,&QTcpSocket::disconnected,this,[this]{unknownPending("GVRET disconnected; доставка неизвестна");opted_=false;txMask_=0;keepalive_.stop();watchdog_.stop();setReady(false);emit capabilitiesChanged();});
    connect(&socket_,&QTcpSocket::readyRead,this,[this]{ingestWireBytes(socket_.readAll());});
    connect(&socket_,&QTcpSocket::errorOccurred,this,[this](QAbstractSocket::SocketError){emit errorOccurred(socket_.errorString());});
}
void GvretLink::open(const QString &host,quint16 port){close();socket_.connectToHost(host,port);}
void GvretLink::unknownPending(const QString &reason){const auto pending=pending_;pending_.clear();for(auto it=pending.begin();it!=pending.end();++it){UsbTxResult r;r.correlationId=it.key();r.id=it->frame.id;r.bus=it->frame.bus;r.resultCode=7;r.outcome=3;r.reason=reason;emit txResultReceived(r);}}
void GvretLink::close(){unknownPending("GVRET закрыт; незавершённая передача неизвестна");keepalive_.stop();watchdog_.stop();opted_=false;txMask_=0;probeVerified_=false;negotiationDone_=false;nonce_=0;nextId_=0;buffer_.clear();handshake_.invalidate();activityClock_.invalidate();for(int i=0;i<3;++i){sequence_[i]=0;hasTimestamp_[i]=false;readiness_[i]=0;}socket_.abort();setReady(false);emit capabilitiesChanged();}
void GvretLink::fail(const QString &reason){++parserErrors_;emit errorOccurred(reason);unknownPending(reason);close();}
void GvretLink::setReady(bool r){if(ready_!=r){ready_=r;emit readyChanged(r);}}
QByteArray GvretLink::envelope(const QByteArray &p){QByteArray b(4,0);b[0]=char(0xf1);b[1]=char(0xe0);put(b,2,p.size(),2);return b+p;}
quint32 GvretLink::sendObdRequest(const QByteArray &p,quint32 id){if(!isReadOnlyObdPayload(p)||(id!=0x7df&&id!=0x7e0))return 0;UsbCanFrame f;f.id=id;f.dlc=8;f.data=QByteArray(8,0);f.data[0]=char(p.size());for(int i=0;i<p.size();++i)f.data[i+1]=p[i];return sendRawFrame(f);}
quint32 GvretLink::sendFlowControl(){UsbCanFrame f;f.id=0x7e0;f.dlc=8;f.data=QByteArray::fromHex("3000000000000000");return sendRawFrame(f);}
quint32 GvretLink::sendRawFrame(const UsbCanFrame &f){
    if(!canTransmit(f.bus)||pending_.size()>=64||nextId_==0xffffffffU||f.dlc>8||(f.flags&~3U)||f.data.size()!=f.dlc||f.id>((f.flags&1)?0x1fffffffU:0x7ffU))return 0;
    if(f.flags&2)for(char b:f.data)if(b)return 0;
    const quint32 id=++nextId_;QByteArray p(32,0);p[0]=2;put(p,1,nonce_,8);put(p,9,id,8);p[17]=char(f.bus);p[18]=char(f.flags);put(p,19,f.id,4);p[23]=char(f.dlc);for(int i=0;i<f.data.size();++i)p[24+i]=f.data[i];
    const auto wire=envelope(p);pending_.insert(id,{f,clock_.elapsed()+35000});
    const auto written=socket_.write(wire);
    if(written!=wire.size()){
        if(written<=0){pending_.remove(id);fail("GVRET: запрос не записан в TCP");return 0;}
        QTimer::singleShot(0,this,[this]{fail("GVRET partial write: доставка неизвестна, повтор запрещён");});
    }
    return id;
}
void GvretLink::ingestWireBytes(const QByteArray &b){if(buffer_.size()+b.size()>1024*1024){fail("GVRET input buffer overflow");return;}buffer_+=b;parseBuffer();}
bool GvretLink::extension(const QByteArray &p){
    if(p.isEmpty())return false;
    const quint8 kind=quint8(p[0]);
    if(kind==0x81){if(p.size()!=11||!probeVerified_||opted_||quint8(p[1])!=1||u64(p.constData()+2)!=nonce_||(quint8(p[10])&~7U))return false;opted_=true;negotiationDone_=true;txMask_=quint8(p[10]);setReady(true);emit capabilitiesChanged();return true;}
    if(!opted_)return false;
    if(kind==0x84){if(p.size()!=5||(quint8(p[1])&~7U))return false;for(int i=0;i<3;++i)if(quint8(p[2+i])>2)return false;txMask_=quint8(p[1]);for(int i=0;i<3;++i)readiness_[i]=quint8(p[2+i]);emit capabilitiesChanged();return true;}
    if(kind==0x83){
        if(p.size()!=24||quint8(p[1])>2||(quint8(p[2])&~3U)||!(quint8(p[2])&2)||quint8(p[7])>8)return false;
        for(int i=16;i<24;++i)if(p[i])return false;
        UsbCanFrame f;f.bus=quint8(p[1]);f.flags=quint8(p[2]);f.id=u32(p.constData()+3);f.dlc=quint8(p[7]);if(f.id>((f.flags&1)?0x1fffffffU:0x7ffU))return false;
        f.data=QByteArray(f.dlc,0);f.sequence=sequence_[f.bus]++;f.arrivalEpochUs=quint64(QDateTime::currentMSecsSinceEpoch())*1000;f.arrivalMonotonicUs=hostMonotonicUs();emit canFrameReceived(f);return true;
    }
    if(kind!=0x82||p.size()<32||quint8(p[31])>96||p.size()!=32+quint8(p[31]))return false;
    const quint64 client=u64(p.constData()+1);const quint8 phase=quint8(p[13]),outcome=quint8(p[14]);const quint16 raw=u16(p.constData()+15);const quint8 bus=quint8(p[17]);const quint32 canId=u32(p.constData()+18);
    if(!client||client>0xffffffffU||phase>1||outcome>4||bus>2)return false;
    auto it=pending_.find(quint32(client));if(it==pending_.end())return true; // Late evidence cannot rewrite terminal UNKNOWN.
    if(it->frame.bus!=bus||it->frame.id!=canId)return false;
    if(phase==0){if(outcome!=0||raw!=0xffff)return false;DiagnosticLog::instance().write("gvret","tx_accepted",{{"client_id",QString::number(client)},{"host_id",QString::number(u32(p.constData()+9))}});return true;}
    if(outcome==0||(raw!=0xffff&&outcome!=normalized(raw))||(outcome==1&&raw!=0))return false;
    const quint8 buffer=quint8(p[22]);if(outcome==1&&(bus==2?buffer!=0xff:buffer>2))return false;
    UsbTxResult r;r.bus=bus;r.id=canId;r.correlationId=quint32(client);r.rawCode=raw;r.outcome=outcome;r.hostCorrelation=u32(p.constData()+9);r.reason=QString::fromUtf8(p.mid(32));r.deviceTimestampUs=u64(p.constData()+23);r.resultCode=outcome==1?0:raw<=255?quint8(raw):outcome==2?1:outcome==4?5:7;
    pending_.erase(it);emit txResultReceived(r);return true;
}
void GvretLink::parseBuffer(){
    int budget=256;
    while(!buffer_.isEmpty()&&budget-->0){
        const int prefix=buffer_.indexOf(char(0xf1));if(prefix<0){parserErrors_+=buffer_.size();buffer_.clear();return;}if(prefix){parserErrors_+=prefix;buffer_.remove(0,prefix);}if(buffer_.size()<2)return;
        const auto command=quint8(buffer_[1]);
        if(command==0xe1){
            if(buffer_.size()<21)return;
            const auto record=buffer_.first(21);buffer_.remove(0,21);
            if(probeVerified_||negotiationDone_||record.mid(2,4)!="CTX1"||quint8(record[6])!=1||u16(record.constData()+7)!=7||!u64(record.constData()+9)||(quint8(record[17])&~7U)){fail("CTX1: неверный discovery; длинные команды не отправлены");return;}
            for(int i=18;i<21;++i)if(quint8(record[i])>2){fail("CTX1 invalid readiness");return;}
            nonce_=u64(record.constData()+9);txMask_=0;probeVerified_=true;for(int i=0;i<3;++i)readiness_[i]=quint8(record[18+i]);QByteArray p=QByteArray::fromHex("0143545831");p.append(QByteArray(8,0));put(p,5,nonce_,8);socket_.write(envelope(p));activityClock_.restart();continue;
        }
        if(command==0xe0){if(buffer_.size()<4)return;const int n=u16(buffer_.constData()+2);if(n<1||n>256){fail("CTX1 invalid extension length");return;}if(buffer_.size()<4+n)return;const auto p=buffer_.mid(4,n);buffer_.remove(0,4+n);if(!extension(p)){fail("CTX1 malformed extension/status");return;}activityClock_.restart();continue;}
        if(command==9){if(buffer_.size()<4)return;buffer_.remove(0,4);activityClock_.restart();if(socket_.state()==QAbstractSocket::ConnectedState)setReady(true);continue;}
        if(command!=0){++parserErrors_;buffer_.remove(0,1);continue;}
        if(buffer_.size()<11)return;
        const int bus=quint8(buffer_[10])>>4,dlc=quint8(buffer_[10])&15;if(bus>2||dlc>8){fail("GVRET invalid bus/DLC");return;}const int n=12+dlc;if(buffer_.size()<n)return;
        if(buffer_[n-1]){fail("GVRET missing frame terminator");return;}
        const quint32 encoded=u32(buffer_.constData()+6);UsbCanFrame f;f.bus=bus;f.flags=(encoded&0x80000000U)?1:0;f.id=encoded&0x7fffffffU;f.dlc=dlc;if(f.id>((f.flags&1)?0x1fffffffU:0x7ffU)){fail("GVRET invalid CAN ID");return;}
        const quint32 timestamp=u32(buffer_.constData()+2);f.deltaTimeMs=hasTimestamp_[bus]?quint16(qMin<quint32>(65535,quint32(timestamp-lastTimestamp_[bus])/1000)):0;lastTimestamp_[bus]=timestamp;hasTimestamp_[bus]=true;f.sequence=sequence_[bus]++;f.arrivalEpochUs=quint64(QDateTime::currentMSecsSinceEpoch())*1000;f.arrivalMonotonicUs=hostMonotonicUs();f.data=buffer_.mid(11,dlc);buffer_.remove(0,n);activityClock_.restart();if(socket_.state()==QAbstractSocket::ConnectedState)setReady(true);emit canFrameReceived(f);
    }
    if(!buffer_.isEmpty()&&!drainScheduled_){drainScheduled_=true;QTimer::singleShot(0,this,[this]{drainScheduled_=false;parseBuffer();});}
}
