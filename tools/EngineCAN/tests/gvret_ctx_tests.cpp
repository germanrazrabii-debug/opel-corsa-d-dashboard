#include <QtCore>
#include <QtNetwork>
#include <cstdio>
#define private public
#include "../gvretlink.h"
#undef private

static int failures=0;
static void check(bool v,const char *name){std::printf("%s: %s\n",v?"PASS":"FAIL",name);if(!v)++failures;}
static void put(QByteArray &b,int o,quint64 v,int n){for(int i=0;i<n;++i)b[o+i]=char(v>>(8*i));}
static bool until(const std::function<bool()> &condition,int ms=1000){QElapsedTimer t;t.start();while(!condition()&&t.elapsed()<ms)QCoreApplication::processEvents(QEventLoop::AllEvents,10);return condition();}
static QByteArray env(QByteArray p){QByteArray b=QByteArray::fromHex("F1E00000");put(b,2,p.size(),2);return b+p;}
static UsbCanFrame frame(int bus=2,int flags=0){UsbCanFrame f;f.bus=bus;f.id=flags&1?0x1234567:0x255;f.flags=flags;f.dlc=8;f.data=(flags&2)?QByteArray(8,0):QByteArray::fromHex("04AE010101000000");return f;}
struct Fixture {
    QTcpServer server;GvretLink link;QTcpSocket *peer=nullptr;QByteArray bytes;QVector<UsbTxResult> results;
    Fixture(){server.listen(QHostAddress::LocalHost);QObject::connect(&link,&GvretLink::txResultReceived,&server,[this](const UsbTxResult &r){results.append(r);});link.open("127.0.0.1",server.serverPort());until([this]{return server.hasPendingConnections();});peer=server.nextPendingConnection();if(peer)until([this]{bytes+=peer->readAll();return bytes.size()>=2;});}
    ~Fixture(){link.close();}
    bool negotiate(){if(!peer)return false;check(bytes==QByteArray::fromHex("F1E1"),"first write is exactly safe two-byte discovery");bytes.clear();auto discovery=QByteArray::fromHex("F1E143545831010700887766554433221107000201");for(char b:discovery){peer->write(QByteArray(1,b));QCoreApplication::processEvents();}until([this]{bytes+=peer->readAll();return bytes.size()>=17;});check(bytes==QByteArray::fromHex("F1E00D0001435458318877665544332211"),"fragmented discovery generates exact nonce-bound opt-in");check(!link.canTransmit(2),"discovery alone never enables TX");peer->write(QByteArray::fromHex("F1E00B008101887766554433221107"));until([this]{return link.correlated();});bytes.clear();return link.canTransmit(0)&&link.canTransmit(1)&&link.canTransmit(2);}
    void status(quint32 id,const UsbCanFrame &f,int phase,int outcome,int raw){QByteArray p(32,0);p[0]=char(0x82);put(p,1,id,8);put(p,9,100+id,4);p[13]=char(phase);p[14]=char(outcome);put(p,15,raw,2);p[17]=char(f.bus);put(p,18,f.id,4);p[22]=char(f.bus==2?0xff:1);peer->write(env(p));QCoreApplication::processEvents();}
};
int main(int argc,char **argv){QCoreApplication app(argc,argv);const auto args=app.arguments();
    QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy,"127.0.0.1",9));
    if(args.size()==4&&args[1]=="--probe"){
        GvretLink link;QObject::connect(&link,&GvretLink::errorOccurred,&app,[](const QString &s){std::printf("PROBE_ERROR %s\n",s.toUtf8().constData());});link.open(args[2],quint16(args[3].toUInt()));const bool ok=until([&]{return link.correlated();},4000);std::printf("METADATA_ONLY correlated=%d tx_mask=%u readiness=%u,%u,%u errors=%llu state=%d socket_error=%d buffered=%lld verified=%d\n",ok,unsigned(link.txMask()),unsigned(link.readiness(0)),unsigned(link.readiness(1)),unsigned(link.readiness(2)),(unsigned long long)link.parserErrors(),int(link.socket_.state()),int(link.socket_.error()),(long long)link.buffer_.size(),link.probeVerified_);link.close();return ok?0:1;
    }
    {
        Fixture f;check(f.negotiate(),"CTX1 runtime masks authorize all three routes even with unknown readiness");
        for(int bus=0;bus<3;++bus)for(int flags=0;flags<4;++flags){const auto fr=frame(bus,flags);auto id=f.link.sendRawFrame(fr);check(id!=0,"canonical std/ext data/RTR queued through CTX1");until([&]{f.bytes+=f.peer->readAll();return f.bytes.size()>=36;});check(f.bytes.size()==36&&quint8(f.bytes[21])==bus&&quint8(f.bytes[22])==flags,"single-socket correlated TX includes exact bus and flags");f.bytes.clear();const int n=f.results.size();f.status(id,fr,0,0,0xffff);until([&]{return f.link.pending_.contains(id);});check(f.results.size()==n,"accepted phase is not controller success");f.status(id,fr,1,1,0);until([&]{return f.results.size()>n;});check(f.results.size()==n+1&&f.results.back().outcome==1&&f.results.back().rawCode==0,"terminal SENT matched by client ID bus and CAN ID");}
        for(int raw=1;raw<=8;++raw){auto fr=frame();auto id=f.link.sendRawFrame(fr);const int n=f.results.size();const int outcome=raw==5?4:raw<=6?2:3;f.status(id,fr,1,outcome,raw);until([&]{return f.results.size()>n;});check(f.results.size()==n+1&&f.results.back().rawCode==raw&&f.results.back().outcome==outcome,"raw USB failure/future code retained with normalized outcome");}
        auto fr=frame();auto id=f.link.sendRawFrame(fr);f.link.pending_[id].deadline=-1;const int n=f.results.size();until([&]{return f.results.size()>n;},500);check(f.results.size()==n+1&&f.results.back().outcome==3,"local deadline produces terminal UNKNOWN");f.status(id,fr,1,1,0);QCoreApplication::processEvents();check(f.results.size()==n+1,"late SENT never overwrites terminal UNKNOWN");
        QByteArray rtr(24,0);rtr[0]=char(0x83);rtr[1]=2;rtr[2]=2;put(rtr,3,0x255,4);rtr[7]=8;int received=0;QObject::connect(&f.link,&GvretLink::canFrameReceived,&app,[&](const UsbCanFrame &r){if(r.flags==2&&r.bus==2&&r.id==0x255&&r.data==QByteArray(8,0))++received;});f.peer->write(env(rtr));until([&]{return received;});check(received==1,"private RTR RX preserves flags DLC and zeros");
        f.peer->write(env(QByteArray::fromHex("8403010101")));until([&]{return f.link.txMask()==3;});check(!f.link.canTransmit(2)&&f.link.sendRawFrame(fr)==0,"capability loss immediately blocks only affected route");
    }
    {
        Fixture f;f.negotiate();auto fr=frame();auto id=f.link.sendRawFrame(fr);const int n=f.results.size();fr.id=0x256;f.status(id,fr,1,1,0);until([&]{return !f.link.isOpen();});check(f.results.size()==n+1&&f.results.back().outcome==3,"wrong CAN ID status fails closed with UNKNOWN");
    }
    {
        Fixture f;check(f.link.sendRawFrame(frame())==0,"no long request before verified handshake");auto bad=QByteArray::fromHex("F1E143545831010600887766554433221107010101");f.peer->write(bad);until([&]{return !f.link.isOpen();});f.bytes+=f.peer->readAll();check(f.bytes==QByteArray::fromHex("F1E1"),"unsupported feature set sends no long packet to legacy server");
    }
    {
        Fixture f;f.negotiate();auto fr=frame();auto id=f.link.sendRawFrame(fr);const int n=f.results.size();f.peer->abort();until([&]{return f.results.size()>n;});check(id&&f.results.size()==n+1&&f.results.back().outcome==3,"disconnect never reports pending request as SENT");
    }
    std::printf("CTX1 FAILURES=%d\n",failures);return failures?1:0;
}
