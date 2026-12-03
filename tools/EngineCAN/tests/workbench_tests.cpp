#include <QtWidgets>
#include <cstdio>
#include <cstring>
#define private public
#include "../mainwindow.h"
#include "../workbench.h"
#include "../projectpaths.h"
#include "ui_mainwindow.h"
#undef private

static int failures=0;
static void check(bool value,const char *name){std::printf("%s: %s\n",value?"PASS":"FAIL",name);if(!value)++failures;}
static UsbCanFrame f(int bus,int id,QByteArray data,quint8 flags=0){UsbCanFrame x;x.bus=bus;x.id=id;x.data=data;x.dlc=data.size();x.flags=flags;x.arrivalEpochUs=quint64(QDateTime::currentMSecsSinceEpoch())*1000;return x;}
struct Restore {
    QString path;QByteArray data;bool existed;
    explicit Restore(QString name):path(engineCanDataDirectory()+"/"+name){QFile file(path);existed=file.exists();if(file.open(QIODevice::ReadOnly))data=file.readAll();}
    ~Restore(){if(existed){QSaveFile file(path);if(file.open(QIODevice::WriteOnly)){file.write(data);file.commit();}}else QFile::remove(path);}
};
int main(int argc,char **argv){
    QApplication app(argc,argv);
    QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf");
    QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeuib.ttf");
    app.setFont(QFont("Segoe UI",10));
    Restore raw("workbench.json"),obd("obd-session.json"),ids("EngineCAN_txids.ini");
    CanScanEngine scan;CanScanEngine::Options o;QHash<QString,UsbCanFrame> s;auto frame=f(0,0x100,QByteArray::fromHex("10203040"));s[canIdentity(frame)]=frame;
    scan.scan(s,o,false);check(scan.candidates.size()==4,"unknown first scan enumerates byte offsets");
    frame.data[2]=0x35;s[canIdentity(frame)]=frame;o.mode=CanScanEngine::Increased;scan.scan(s,o,true);check(scan.candidates.size()==1&&scan.candidates[0].offset==2,"increased scan keeps only changed numeric window");
    scan.undo();check(scan.candidates.size()==4&&!scan.undoAvailable,"undo restores previous scan");
    o.mode=CanScanEngine::Unknown;scan.scan(s,o,false,{canSignature(frame)},true);check(scan.candidates.isEmpty(),"background exclusion matches exact bus ID flags DLC payload");
    o.width=8;o.mode=CanScanEngine::Exact;o.value=18446744073709551615.0L;frame=f(2,0x100,QByteArray::fromHex("FFFFFFFFFFFFFFFF"));s.clear();s[canIdentity(frame)]=frame;scan.scan(s,o,false);check(scan.candidates.size()==1,"uint64 exact search preserves values above 2^53");
    o.sign=true;o.value=-1;scan.scan(s,o,false);check(scan.candidates.size()==1,"signed 64-bit search");
    o={};o.width=11;o.mode=CanScanEngine::Exact;o.pattern=QByteArray::fromHex("FF00FF");o.mask=QByteArray::fromHex("FF00FF");scan.scan(s,o,false);check(scan.candidates.size()==6,"wildcard byte pattern scans unaligned offsets");
    o={};o.width=0;o.mode=CanScanEngine::Exact;o.value=1;scan.scan(s,o,false);check(scan.candidates.size()==64,"binary search enumerates individual bits");
    o={};o.width=9;o.mode=CanScanEngine::Exact;o.value=0.1L;frame=f(0,0x100,QByteArray::fromHex("CDCCCC3D"));s.clear();s[canIdentity(frame)]=frame;scan.scan(s,o,false);check(scan.candidates.size()==1,"Float exact search rounds input to encoded Float precision");
    o={};o.width=12;scan.scan(s,o,false);check(scan.candidates.size()>4,"All mode includes typed numeric and bit candidates");frame.data[0]=char(0xce);s[canIdentity(frame)]=frame;o.mode=CanScanEngine::Changed;scan.scan(s,o,true);check(!scan.candidates.isEmpty(),"All mode retains each candidate type across next scans");
    auto sw=f(2,0x255,QByteArray::fromHex("04AE010101000000"));auto encoded=UsbV2Link::encodeRawFrame(sw,42,12,34);check(encoded.size()==42&&quint8(encoded[1])==0xb2&&quint8(encoded[29])==8&&encoded.mid(30,8)==sw.data,"raw SW-CAN TX uses Bus2 header and unwrapped payload");
    sw.id=0x800;check(UsbV2Link::encodeRawFrame(sw,42,12,34).isEmpty(),"invalid standard ID rejected");sw.flags=1;check(!UsbV2Link::encodeRawFrame(sw,42,12,34).isEmpty(),"extended ID allowed");
    {
        MainWindow w;w.viewTimer_->stop();w.diagnosticTimer_->stop();w.resize(1500,900);w.show();app.processEvents();
        check(w.ui->rightTabs->isHidden()&&w.ui->workspaceTabs->count()>=8,"workspace replaces sidebar with dedicated pages");
        for(int bus=0;bus<3;++bus)w.handleFrame(f(bus,0x123,QByteArray::fromHex("01020304")));
        w.refreshView();check(w.framesModel_->rowCount()==3,"live rows retained for all buses");
        QImage flash(220,36,QImage::Format_ARGB32),normal(220,36,QImage::Format_ARGB32);flash.fill(Qt::black);normal.fill(Qt::black);QStyleOptionViewItem option;option.rect=QRect(0,0,220,36);option.state=QStyle::State_Enabled;option.widget=w.ui->table_can_data;
        {QPainter painter(&flash);w.ui->table_can_data->itemDelegate()->paint(&painter,option,w.liveProxy_->index(0,4));}
        w.framesModel_->item(0,0)->setData(QDateTime::currentMSecsSinceEpoch()-2000,Qt::UserRole+1);
        {QPainter painter(&normal);w.ui->table_can_data->itemDelegate()->paint(&painter,option,w.liveProxy_->index(0,4));}
        check(flash!=normal,"frame arrival highlight is actually painted and expires");
        w.ui->liveBusCombo->setCurrentIndex(2);check(w.liveProxy_->rowCount()==1&&w.liveProxy_->index(0,1).data().toString()=="CAN1","bus filter immediately hides older rows on other buses");
        w.ui->liveBusCombo->setCurrentIndex(0);check(w.liveProxy_->rowCount()==3,"all buses restores retained rows");
        w.link_->ready_=true;w.beginCapture(true);const int count=w.baselineFrames_.size();check(count==0&&w.workbench_->captureStatus->text().contains("ЗАПИСЫВАЕТСЯ ФОН"),"baseline begins empty with explicit recording status");
        w.handleFrame(f(0,0x321,QByteArray::fromHex("01")));w.endCapture();check(w.baselineFrames_.size()==1&&w.workbench_->background_.size()==1,"baseline contains only frames received after click");
        const auto stopped=w.captureElapsedMs_;w.updateCaptureState();check(stopped==w.captureElapsedMs_&&w.workbench_->captureStatus->text().contains("ОСТАНОВЛЕНА"),"stopped capture state and duration preserved");w.link_->ready_=false;
        auto *bench=w.workbench_;bench->transmit=[](const UsbCanFrame&){return 123U;};bench->supported=[](quint8){return true;};Workbench::Job job;job.frame=f(2,0x255,QByteArray::fromHex("0120000000000000"));job.replyId=0x655;job.reply=QByteArray::fromHex("0160");job.mask=QByteArray::fromHex("FFFF");
        bench->clearInput();bench->ingest(f(0,0x101,QByteArray("ABCD")),false);bench->scanType_->setCurrentIndex(8);bench->scanMode_->setCurrentIndex(1);bench->scanValue_->setText("BC");bench->scan(false);check(bench->scan_.candidates.size()==1&&bench->scan_.candidates.front().offset==1,"UTF-8 string search uses exact bytes without HEX conversion");
        bench->clearInput();bench->ingest(f(0,0x101,QByteArray::fromHex("056400AA")),false);bench->scanType_->setCurrentIndex(10);bench->scanValue_->setText("1:5 2:100 ??");bench->scan(false);check(bench->scan_.candidates.size()==1,"Grouped search combines numeric fields and wildcard bytes");
        bench->setOfflineFrames({f(0,0x101,QByteArray::fromHex("01")),f(1,0x102,QByteArray::fromHex("10")),f(1,0x102,QByteArray::fromHex("20"))});bench->historyId_->setCurrentText(canIdentity(f(1,0x102,QByteArray::fromHex("10"))));check(bench->history_.size()==2&&bench->frequencies_.size()==2,"offline Memory View reconstructs history when selecting another ID");
        bench->sendJob(job,"ReturnToNormal");auto rx=f(2,0x655,QByteArray::fromHex("0160000000000000"));bench->ingest(rx,false);check(!bench->replyMatched_,"imported frames cannot confirm live requests");bench->ingest(rx,true);check(bench->waiting_&&bench->replyMatched_,"RX before TX_RESULT waits for controller confirmation");UsbTxResult result;result.bus=2;result.correlationId=123;result.resultCode=7;bench->running_=true;bench->txResult(2,result);check(!bench->busy()&&bench->rawState_->text().contains("DELIVERY_UNKNOWN"),"unknown delivery stops sweep and never counts as SENT");
        bench->sendJob(job,"ReturnToNormal");result.resultCode=0;bench->txResult(2,result);bench->ingest(f(1,0x655,rx.data));check(bench->waiting_,"response on another bus does not match");bench->ingest(rx);check(!bench->waiting_&&bench->rawState_->text().contains("Ответ RX"),"masked reply and TX_RESULT complete raw request");
bench->sendJob(job,"ReturnToNormal");bench->requestStartUs_=100;rx.arrivalMonotonicUs=99;bench->ingest(rx);check(!bench->replyMatched_,"RX captured before this request cannot confirm it");rx.arrivalMonotonicUs=101;bench->ingest(rx);check(bench->waiting_&&bench->replyMatched_,"early matching RX is retained while terminal result is pending");bench->txResult(2,result);check(!bench->waiting_&&bench->rawState_->text().contains("TX SENT"),"matching RX before delayed SENT completes only after SENT");rx.arrivalMonotonicUs=0;
        bench->idFrom_->setText("255");bench->idTo_->setText("256");bench->rawBus_->setCurrentIndex(2);bench->rawId_->setText("255");bench->rawData_->setText("01 20 00 00 00 00 00 00");bench->rawDlc_->setValue(8);bench->rawExtended_->setChecked(false);bench->rawRtr_->setChecked(false);bench->replyId_->setText("655");bench->sweepByte_->setValue(-1);bench->repeat_->setValue(1);bench->startSweep(false);check(bench->running_&&bench->waiting_&&bench->current_.frame.id==0x255,"sweep starts first ID exactly once");bench->txResult(2,result);bench->ingest(rx);bench->sendSweep();check(bench->current_.frame.id==0x256&&!bench->running_&&bench->waiting_,"sweep includes final ID and waits for its result");bench->abort("test stop");
        auto *catalog=w.obdCatalog_;check(catalog->findChild<QLabel*>("obdCatalogTitle")->parentWidget()!=catalog,"OBD catalog widgets belong to their tab and cannot overlay the subtab bar");catalog->globalGap_->setValue(500);catalog->model_->item(0,3)->setData(500,Qt::EditRole);catalog->autoSave();QFile saved(engineCanDataDirectory()+"/obd-session.json");check(saved.open(QIODevice::ReadOnly)&&saved.readAll().contains("500"),"OBD settings saved without save button");saved.close();
        catalog->calibrationEntry_=catalog->entries_.front();catalog->calibrating_=true;catalog->calibrationGap_=500;catalog->calRepeats_->setValue(1);catalog->calMin_->setValue(500);catalog->responseOutcome(catalog->calibrationEntry_,true,40);check(!catalog->calibrating_&&catalog->calibrationBest_==500,"interval calibration saves successful bounded result");
        catalog->calibrationSequence_={catalog->entries_[0],catalog->entries_[1]};catalog->calibrationEntry_=catalog->entries_[0];catalog->calibrationGlobal_=true;catalog->calibrationIndex_=0;catalog->calibrationSamples_=0;catalog->calibrating_=true;catalog->calibrationClock_.start();catalog->responseOutcome(catalog->entries_[0],true,40);check(catalog->calibrating_&&catalog->calibrationIndex_==1,"global calibration requires each selected PID to pass");catalog->responseOutcome(catalog->entries_[1],true,45);check(!catalog->calibrating_&&catalog->calibrated_.value("__global__")==500,"global pause result is stored independently from per-PID periods");
        const auto dir=engineCanDataDirectory()+"/build/workbench-preview";QDir().mkpath(dir);
        for(int i=0;i<w.ui->workspaceTabs->count();++i)if(w.ui->workspaceTabs->isTabVisible(i)){w.ui->workspaceTabs->setCurrentIndex(i);app.processEvents();w.grab().save(dir+QString("/tab-%1.png").arg(i));}
        w.resize(1366,768);app.processEvents();std::printf("WINDOW_SIZE=%dx%d\n",w.width(),w.height());w.ui->workspaceTabs->setCurrentWidget(catalog);app.processEvents();w.grab().save(dir+"/laptop-obd.png");
    }
    std::printf("WORKBENCH FAILURES=%d\n",failures);return failures?1:0;
}
