// Standalone fake-SDK regression; not common sources for every Unity suite.
#include <Arduino.h>
#include <atomic>
#include <array>
#include <cassert>
#include <iostream>
#define private public
#include "can/swcan_service.h"
#undef private
#include "can/swcan_service.cpp"
std::uint32_t Can::SwcanHal::interruptedTransmissions(){return mockHalInterruptions;}

struct Done {};
static std::vector<Can::Frame> received;
static std::vector<std::pair<std::uint32_t,UsbV2::TxResultCode>> completed;
static void observe(const Can::Frame& f){received.push_back(f);}
static void finish(const Can::TxRequest& r,UsbV2::TxResultCode c){completed.emplace_back(r.requestId,c);}
// Each scenario runs the real worker ONCE, without resetting its local recovery state.
static void scenario(Can::SwcanService& s,const std::function<void(unsigned)>& tick){
 tickHook=[tick]{assert(fakeTime<2000);tick(fakeTime);};
 try{s.run();}catch(Done&){}
 tickHook={};
}
static void reset(){
 fakeTime=mockHalInterruptions=0;mockInstalled=false;mockUninstallFail=false;mockAutoAlert=TWAI_ALERT_TX_SUCCESS;
 mockAlerts=mockTxCalls=mockInstalls=0;mockStatus={};mockRx.clear();received.clear();completed.clear();
}
static Can::TxRequest request(unsigned id=1){
 Can::TxRequest r{};r.requestId=id;r.frame.bus=2;
 r.frame.flags=(id&1)?1:0;r.frame.id=(id&1)?0x1FFFFFFF:0x7FF;
 r.frame.dlc=static_cast<std::uint8_t>(id%9);
 r.frame.data={4,0xAE,1,1,1,0,0,0};
 if(id%4==0){r.frame.flags|=2;r.frame.data={};}
 return r;
}
int main(){
 reset();Can::SwcanService s;assert(s.begin(observe,finish));
 scenario(s,[&](unsigned t){
  if(t==1){
   assert(mockTxCalls==0&&mockConfig.mode==TWAI_MODE_NORMAL);
   assert(mockConfig.tx==22&&mockConfig.rx==18&&mockConfig.tx_queue_len==0);
   assert(txPin==19&&txInverted&&rxPin==18&&!rxInverted);
   auto wrong=request();wrong.frame.bus=1;assert(!s.submit(wrong));
   auto invalid=request();invalid.frame.dlc=9;assert(!s.submit(invalid));
   for(unsigned i=1;i<=32;++i)assert(s.submit(request(i)));
   assert(!s.submit(request(33))); // bounded queue
  }
  if(t==40){assert(completed.size()==32);for(unsigned i=33;i<=64;++i)assert(s.submit(request(i)));}
  if(t==80){
   assert(completed.size()==64&&mockTxCalls==64&&mockLastTx.ss==1);
   for(unsigned i=0;i<64;++i)assert(completed[i].first==i+1&&completed[i].second==UsbV2::TxResultCode::SENT);
   twai_message_t rx{};rx.identifier=0x123;rx.rtr=1;rx.data_length_code=8;
   for(auto& b:rx.data)b=0xFF;mockRx.push_back(rx);
   rx.data_length_code=9;mockRx.push_back(rx);
  }
  if(t==82){
   assert(received.size()==1&&received[0].bus==2&&received[0].flags==2);
   for(auto b:received[0].data)assert(b==0);
   assert(s.statistics().invalidRx==1);throw Done{};
  }
 });assert(s.stopDriver());

 reset();Can::SwcanService timeout;assert(timeout.begin(observe,finish));
 scenario(timeout,[&](unsigned t){
  if(t==1){mockAutoAlert=0;for(unsigned i=1;i<=3;++i)assert(timeout.submit(request(i)));}
  if(t==105){
   assert(completed.size()==3&&mockTxCalls==1);
   assert(completed[0].second==UsbV2::TxResultCode::DELIVERY_UNKNOWN);
   assert(completed[1].second==UsbV2::TxResultCode::CONTROLLER_REJECTED);
   assert(completed[2].second==UsbV2::TxResultCode::CONTROLLER_REJECTED);
   assert(!mockInstalled&&gpioLevels[19]==0&&txRoute==SIG_GPIO_OUT_IDX);
  }
  if(t==1100)assert(!mockInstalled); // one-second recovery delay really elapsed
  if(t==1110){assert(mockTxCalls==1&&mockInstalled&&timeout.statistics().recoveries==1);throw Done{};}
 });assert(timeout.stopDriver());

 reset();Can::SwcanService fault;assert(fault.begin(observe,finish));
 scenario(fault,[&](unsigned t){
  if(t==1){mockAutoAlert=0;assert(fault.submit(request()));}
  if(t==2){
   mockStatus.state=TWAI_STATE_BUS_OFF;mockAlerts=TWAI_ALERT_BUS_OFF;mockUninstallFail=true;
   twai_message_t rx{};rx.identifier=0x456;rx.data_length_code=1;rx.data[0]=0xAB;mockRx.push_back(rx);
  }
  if(t==4){
   assert(!fault.ready_.load()&&gpioLevels[19]==0);
   assert(completed.size()==1&&completed[0].second==UsbV2::TxResultCode::DELIVERY_UNKNOWN);
   assert(received.size()==1&&received[0].id==0x456&&received[0].data[0]==0xAB&&mockRx.empty());
  }
  if(t==1200){assert(mockInstalls==1&&!fault.submit(request()));throw Done{};}
 });mockUninstallFail=false;assert(fault.stopDriver());

 reset();Can::SwcanService failed;assert(failed.begin(observe,finish));
 scenario(failed,[&](unsigned t){
  if(t==1){mockAutoAlert=TWAI_ALERT_TX_FAILED;assert(failed.submit(request()));}
  if(t==4){
   assert(completed.size()==1&&completed[0].second==UsbV2::TxResultCode::CONTROLLER_REJECTED);
   mockStatus.bus_error_count=5;mockStatus.rx_missed_count=2;mockStatus.rx_overrun_count=3;
  }
  if(t==210){
   const auto stats=failed.statistics();
   assert(mockTxCalls==1&&stats.txFailed==1&&stats.busErrors==5&&stats.rxMissed==2&&stats.rxOverrun==3);
   throw Done{};
  }
 });assert(failed.stopDriver());

 reset();Can::SwcanService interrupted;assert(interrupted.begin(observe,finish));
 scenario(interrupted,[&](unsigned t){
  if(t==1){mockAutoAlert=0;assert(interrupted.submit(request()));}
  if(t==2){
   ++mockHalInterruptions;mockAlerts=TWAI_ALERT_TX_SUCCESS;
   twai_message_t rx{};rx.identifier=0x789;mockRx.push_back(rx);
  }
  if(t==4){
   assert(completed.size()==1&&completed[0].second==UsbV2::TxResultCode::DELIVERY_UNKNOWN);
   assert(mockTxCalls==1&&received.size()==1&&mockRx.empty()&&!mockInstalled);
  }
  if(t==1100){assert(mockTxCalls==1&&mockInstalled);throw Done{};}
 });assert(interrupted.stopDriver());
 std::cout<<"SWCAN runtime: 5 continuous scenarios incl. errata-reset and nonempty RX teardown PASS\n";
}
