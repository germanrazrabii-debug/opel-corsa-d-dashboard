#include "offline_fuel_fixture.h"
#include <cmath>
#include <iostream>

namespace {
bool check(bool ok,const char* why) { if(!ok)std::cerr<<"FAIL: "<<why<<'\n';return ok; }
bool near(double a,double b){return std::abs(a-b)<1e-8;}
void wait(int ms){QEventLoop l;QTimer::singleShot(ms,&l,&QEventLoop::quit);l.exec();}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);bool ok=true;
    OfflineFuelFixture f;
    ok &= check(!f.state.fuelAvailable(),"initial unknown");
    f.sw(10880);f.drain();
    ok &= check(f.state.fuelSourceBus()==2 && near(f.state.fuelPercent(),96.5909090909091),"SW real V46 sample and fraction");
    for(int flag:{0x80,0x82}) {
        f.hs(246,flag);f.drain();
        ok &= check(f.state.fuelSourceBus()==0 && near(f.state.fuelPercent(),96.4705882352941),"both HS validity codes are primary");
    }
    f.hs(0,0);f.drain();
    ok &= check(f.state.fuelSourceBus()==2 && f.state.fuelPercent()>90,"invalid HS zero falls back, not empty tank");
    f.sw(11265);f.drain();ok &= check(!f.state.fuelAvailable(),"SW out of range invalidates");
    f.sw(0,0);f.drain();ok &= check(!f.state.fuelAvailable(),"SW flag zero invalid");
    f.sw(11264,2);f.drain();ok &= check(!f.state.fuelAvailable(),"SW flag must equal one");
    f.sw(0);f.drain();ok &= check(f.state.fuelAvailable() && f.state.fuelPercent()==0,"SW valid zero");
    f.hs(0);f.drain();ok &= check(f.state.fuelSourceBus()==0 && f.state.fuelPercent()==0,"HS valid zero");
    f.hs(255);f.drain();ok &= check(f.state.fuelPercent()==100,"HS max");
    f.sw(11264);f.drain();ok &= check(f.state.fuelSourceBus()==0,"SW does not displace fresh HS");
    // Rejected format/flags/bus/old candidate cannot refresh the current fuel sample.
    const int before=f.state.fuelRemainingMs();wait(90);
    f.frame(0,0x460,4,{0,0,0x80,0});f.frame(0,0x460,6,{0,0,0x80,0});
    f.frame(2,0x191,2,{1,0,0});f.frame(2,0x191,4,{1,0,0});
    f.frame(0,0x460,5,{0,0,0x80,0},1);f.frame(0,0x460,5,{0,0,0x80,0},2);
    f.frame(2,0x191,3,{1,0,0},1);f.frame(2,0x191,3,{1,0,0},2);
    f.frame(1,0x460,5,{0,0,0x80,0});f.frame(0,0x191,3,{1,0,0});
    f.frame(2,0x375,3,{0,0,0});f.drain();
    ok &= check(f.state.fuelPercent()==100 && f.state.fuelRemainingMs()<before-60,"strict guards, unrelated CAN cannot renew HS TTL");
    wait(450);ok &= check(f.state.fuelSourceBus()==2 && f.state.fuelRemainingMs()<2600,"HS expires to SW with original age");
    f.hs(51);f.drain();ok &= check(f.state.fuelSourceBus()==0 && f.state.fuelPercent()==20,"HS returns immediately");
    f.lose(true);f.drain();ok &= check(f.state.fuelSourceBus()==2,"A loss preserves fresh SW");
    f.hello(true);f.drain();ok &= check(f.state.fuelSourceBus()==2,"A hello alone cannot revive old HS");
    f.hs(102);f.drain();f.lose(false);f.drain();
    ok &= check(f.state.fuelSourceBus()==0 && f.state.fuelPercent()==40,"B loss preserves HS");
    wait(550);ok &= check(!f.state.fuelAvailable(),"lost SW cannot revive when HS expires");
    f.hello(false);f.sw(2816);f.drain();
    // Pending pre-reset update is removed; an already queued update is cleared in GUI order.
    f.hs(200);f.lose(true);f.drain();ok &= check(f.state.fuelSourceBus()==2,"pending old A cleared");
    f.hello(true);f.hs(200);QMetaObject::invokeMethod(&f.decoder,"flush",Qt::DirectConnection);
    f.hello(true,11);f.drain();
    ok &= check(f.state.fuelSourceBus()==2,"replacement clears queued old A");
    f.hs(51);f.drain();ok &= check(f.state.fuelPercent()==20,"new generation accepted");
    f.lose(true);f.drain();wait(3100);ok &= check(!f.state.fuelAvailable(),"SW original TTL expires without CAN/heartbeat renewal");

    VehicleState s;
    auto sample=[](double value,int age,quint64 generation=0) {
        return FuelTelemetry::Sample{value,true,std::chrono::steady_clock::now()-std::chrono::milliseconds(age),generation};
    };
    const auto old=sample(50,501);s.applyFuelSample(0,old);
    ok &= check(!s.fuelAvailable(),"delayed GUI update already stale");
    const auto fresh=sample(70,0);s.applyFuelSample(0,fresh);wait(550);s.applyFuelSample(0,fresh);
    ok &= check(!s.fuelAvailable(),"duplicate cannot revive expired cache");
    s.invalidateSources(1);s.applyFuelSample(0,sample(99,0));
    ok &= check(!s.fuelAvailable(),"old generation rejected even if delivered after reset");
    auto next=sample(20,0,1);s.applyFuelSample(0,next);s.applyFuelSample(0,sample(40,200,1));
    ok &= check(s.fuelPercent()==20,"out of order sample rejected");
    s.applyFuelSample(0,sample(NAN,0,1));ok &= check(!s.fuelAvailable(),"nonfinite input invalid");
    s.applyFuelSample(2,sample(12,3001));ok &= check(!s.fuelAvailable(),"SW delayed beyond TTL rejected");
    if(app.arguments().size()>1) {
        QFile csv(app.arguments().at(1));
        ok &= check(csv.open(QIODevice::ReadOnly|QIODevice::Text),"read-only V46 comparison CSV opens");
        csv.readLine();int rows=0,stable_rows=0;double sum=0,max_error=0,stable_sum=0,stable_max=0;
        OfflineFuelFixture replay;
        while(!csv.atEnd()) {
            const auto fields=QString::fromUtf8(csv.readLine()).trimmed().split(',');
            if(fields.size()!=10){ok &= check(false,"V46 row format");continue;}
            bool raw_ok=false,can_ok=false,obd_ok=false;
            const int raw=fields[6].toInt(&raw_ok);
            const double expected=fields[7].toDouble(&can_ok),obd=fields[4].toDouble(&obd_ok);
            replay.hs(raw,rows%2?0x80:0x82);replay.drain();
            ok &= check(raw_ok && can_ok && obd_ok && replay.state.fuelAvailable()
                && near(replay.state.fuelPercent(),expected),"V46 comparison through real USB/decoder/state path");
            const double error=std::abs(replay.state.fuelPercent()-obd);sum+=error;max_error=std::max(max_error,error);++rows;
            if(fields[0]==QStringLiteral("До заправки") || fields[0]==QStringLiteral("После обновления OBD")) {
                ++stable_rows;stable_sum+=error;stable_max=std::max(stable_max,error);
            }
        }
        ok &= check(rows==288 && stable_rows==165,"all V46 comparisons replayed; stable sections kept separate");
        ok &= check(stable_rows && std::abs(stable_sum/stable_rows-0.168746)<0.000001
            && std::abs(stable_max-0.784314)<0.000001,"V46 stable comparison statistics reproduced");
        std::cout<<"V46 rows="<<rows<<" MAE_pp="<<(rows?sum/rows:0)<<" max_pp="<<max_error<<'\n';
        std::cout<<"Stable rows="<<stable_rows<<" MAE_pp="<<(stable_rows?stable_sum/stable_rows:0)<<" max_pp="<<stable_max<<'\n';
    }
    std::cout<<(ok?"Fuel V46 wire/session/arbitration/freshness PASS\n":"Fuel V46 FAIL\n");return ok?0:1;
}
