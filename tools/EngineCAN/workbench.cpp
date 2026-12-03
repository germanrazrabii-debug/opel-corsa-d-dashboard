#include "workbench.h"
#include "projectpaths.h"
#include "diagnosticlog.h"
#include "monotonicclock.h"
#include <algorithm>

namespace {
QPushButton *button(const QString &text, QWidget *p=nullptr) { auto *b=new QPushButton(text,p);b->setCursor(Qt::PointingHandCursor);return b; }
QSpinBox *spin(int lo,int hi,int value) { auto *s=new QSpinBox;s->setRange(lo,hi);s->setValue(value);return s; }
void row(QVBoxLayout *l,std::initializer_list<QWidget*> widgets) { auto *h=new QHBoxLayout;for(auto *w:widgets)h->addWidget(w);l->addLayout(h); }
QTableWidget *table(const QStringList &headers) { auto *t=new QTableWidget(0,headers.size());t->setHorizontalHeaderLabels(headers);t->setEditTriggers(QAbstractItemView::NoEditTriggers);t->setSelectionBehavior(QAbstractItemView::SelectRows);t->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);t->horizontalHeader()->setStretchLastSection(true);t->verticalHeader()->hide();return t; }
void cells(QTableWidget *t,int r,const QStringList &values) { for(int c=0;c<values.size();++c)t->setItem(r,c,new QTableWidgetItem(values[c])); }
bool hexId(QString text,quint32 &id) { text=text.trimmed();if(text.startsWith("0x",Qt::CaseInsensitive))text.remove(0,2);bool ok=false;id=text.toUInt(&ok,16);return ok&&id<=0x1fffffff; }
bool hexBytes(QString text,QByteArray &data,QByteArray *mask=nullptr) {
    text.remove(QRegularExpression("[\\s:,-]"));
    if(text.size()%2||text.size()>16)return false;
    data.clear();if(mask)mask->clear();
    for(int i=0;i<text.size();i+=2) {
        const auto s=text.mid(i,2);bool ok=false;const auto v=s.toUInt(&ok,16);
        if(!ok&&!(mask&&s=="??"))return false;
        data.append(char(ok?v:0));if(mask)mask->append(char(ok?255:0));
    }
    return true;
}
bool numeric(QString s,bool hex,long double &n) {
    bool ok=false;s=s.trimmed();
    if(hex) { n=s.toULongLong(&ok,16);return ok; }
    if(s.contains('.')||s.contains('e',Qt::CaseInsensitive)) { n=s.toDouble(&ok);return ok&&std::isfinite(n); }
    if(s.startsWith('-'))n=s.toLongLong(&ok);else n=s.toULongLong(&ok);return ok;
}
QString statePath() { return engineCanDataDirectory()+"/workbench.json"; }
bool grouped(const QString &text,bool hex,bool big,QByteArray &data,QByteArray &mask) {
    data.clear();mask.clear();
    for(const auto &token:text.split(QRegularExpression("\\s+"),Qt::SkipEmptyParts)){
        if(token=="??"){data.append(char(0));mask.append(char(0));continue;}
        const auto parts=token.split(':');if(parts.size()!=2)return false;
        bool ok=false;int width=parts[0].toInt(&ok);const bool floating=parts[0]=="f"||parts[0]=="d";
        if(floating)width=parts[0]=="f"?4:8;else if(!ok||(width!=1&&width!=2&&width!=4&&width!=8))return false;
        long double value;if(!numeric(parts[1],hex,value))return false;quint64 bits=0;
        if(floating){if(width==4){float v=float(value);if(!std::isfinite(v))return false;quint32 u;std::memcpy(&u,&v,4);bits=u;}else{double v=double(value);if(!std::isfinite(v))return false;std::memcpy(&bits,&v,8);}}
        else {if(value < -std::ldexp(1.0L,width*8-1)||value>=std::ldexp(1.0L,width*8))return false;bits=value<0?quint64(qint64(value)):quint64(value);}
        for(int i=0;i<width;++i){data.append(char(bits>>(8*(big?width-i-1:i))));mask.append(char(255));}
        if(data.size()>8)return false;
    }
    return !data.isEmpty()&&data.size()<=8;
}
}

Workbench::Workbench(QTabWidget *tabs,QObject *parent):QObject(parent) {
    clock_.start();
    backgroundPage=new QWidget;
    backgroundLayout=new QVBoxLayout(backgroundPage);
    auto *heading=new QLabel("Фон и действие · запись только после нажатия «Начать»");heading->setStyleSheet("font-size:18px;font-weight:600;");backgroundLayout->addWidget(heading);
    captureStatus=new QLabel("ОСТАНОВЛЕНО · фон: 0 · действие: 0");captureStatus->setWordWrap(true);captureStatus->setMinimumHeight(58);captureStatus->setObjectName("captureState");backgroundLayout->addWidget(captureStatus);
    sieveStatus=new QLabel("Отсев ещё не выполнялся");backgroundLayout->addWidget(sieveStatus);
    tabs->addTab(backgroundPage,"Фон и действие");

    auto *scanPage=new QWidget;auto *sl=new QVBoxLayout(scanPage);
    auto *first=button("Новый поиск / First Scan");next_=button("Следующий отсев / Next Scan");undo_=button("Отменить отсев");next_->setEnabled(false);undo_->setEnabled(false);
    scanStatus_=new QLabel("Кандидаты: 0 · получайте CAN или откройте лог");row(sl,{first,next_,undo_,scanStatus_});
    scanValue_=new QLineEdit("0");scanUpper_=new QLineEdit("500");scanHex_=new QCheckBox("HEX");
    row(sl,{new QLabel("Значение"),scanValue_,new QLabel("До / верхняя граница"),scanUpper_,scanHex_});
    scanMode_=new QComboBox;scanMode_->addItems({"Неизвестное начальное значение","Точное значение","Больше чем","Меньше чем","В диапазоне","Изменилось","Не изменилось","Увеличилось","Уменьшилось","Увеличилось на","Уменьшилось на","Не учитывать значение"});
    scanType_=new QComboBox;scanType_->addItems({"Byte / 1 байт","2 байта","4 байта","8 байт","Binary / биты","Float","Double","HEX-последовательность (?? = маска)","Строка UTF-8","Строка UTF-16 LE","Grouped (1:5 2:100)","Все числовые типы"});
    scanOrder_=new QComboBox;scanOrder_->addItems({"Little endian","Big endian"});scanSigned_=new QCheckBox("Со знаком");
    row(sl,{new QLabel("Тип поиска"),scanMode_,new QLabel("Тип значения"),scanType_,scanOrder_,scanSigned_});
    scanBus_=new QComboBox;scanBus_->addItems({"Все шины","CAN0","CAN1","CAN2"});scanId_=new QLineEdit;scanId_->setPlaceholderText("Точный CAN ID (hex), пусто = все");
    scanFirst_=new QCheckBox("Сравнивать с первым поиском");scanBackground_=new QCheckBox("Исключить записанный фон");scanBackground_->setToolTip("Исключаются точные сочетания шины, ID, flags, DLC и данных, встречавшиеся в фоне.");
    row(sl,{scanBus_,scanId_,scanFirst_,scanBackground_});
    scanTable_=table({"Шина:ID:flags:DLC","Смещение","Бит","Значение","Предыдущее","Первое","Тип"});scanTable_->setObjectName("cheatResults");sl->addWidget(scanTable_,1);tabs->addTab(scanPage,"Поиск / Cheat Engine");
    connect(first,&QPushButton::clicked,this,[this]{scan(false);});connect(next_,&QPushButton::clicked,this,[this]{scan(true);});connect(undo_,&QPushButton::clicked,this,[this]{scan_.undo();renderScan();});

    auto *hp=new QWidget;auto *hl=new QVBoxLayout(hp);historyId_=new QComboBox;historyId_->setMinimumWidth(280);auto *clearHistory=button("Очистить историю");auto *exportButton=button("Сохранить историю");
    row(hl,{new QLabel("Шина : ID : flags : DLC"),historyId_,clearHistory,exportButton});
    hl->addWidget(new QLabel("Последние 10 000 кадров выбранного ID. Частоты рассчитаны по этому окну; новый выбор начинает новую историю."));
    byteTable_=table({"Байт","HEX","Биты","Предыдущий","Изменения в окне"});hl->addWidget(byteTable_);
    auto *split=new QSplitter;historyTable_=table({"Время","D0…D7"});frequencyTable_=table({"Payload","Количество","Доля"});split->addWidget(historyTable_);split->addWidget(frequencyTable_);hl->addWidget(split,1);tabs->addTab(hp,"Просмотр ID / Memory View");
    auto *whole=button("Частоты всего payload");hl->addWidget(whole);connect(whole,&QPushButton::clicked,this,[this]{historyByte_=-1;historyDirty_=true;});connect(byteTable_,&QTableWidget::cellClicked,this,[this](int r,int){historyByte_=r;historyDirty_=true;});
    connect(scanTable_,&QTableWidget::cellDoubleClicked,this,[this,tabs,hp](int r,int){if(r<scan_.candidates.size()){const int i=historyId_->findText(scan_.candidates[r].key);if(i>=0)historyId_->setCurrentIndex(i);tabs->setCurrentWidget(hp);}});
    connect(historyId_,&QComboBox::currentTextChanged,this,[this](const QString &key){selectedHistory_=key;history_.clear();historyTotal_=0;frequencies_.clear();historyDirty_=true;for(auto it=offline_.crbegin();it!=offline_.crend();++it)if(canIdentity(*it)==key){history_.append(*it);if(history_.size()==10000)break;}std::reverse(history_.begin(),history_.end());for(const auto &f:history_)++frequencies_[QString::fromLatin1(f.data.toHex(' '))];});
    connect(clearHistory,&QPushButton::clicked,this,[this]{history_.clear();historyTotal_=0;frequencies_.clear();historyDirty_=true;});connect(exportButton,&QPushButton::clicked,this,&Workbench::exportHistory);

    auto *rp=new QWidget;auto *rl=new QVBoxLayout(rp);auto *transportHint=new QLabel("GVRET CTX1: CAN0/1/2 и RTR по маске моста, с подтверждениями TX. USB: у A остаётся whitelist 7DF/7E0; новая B передаёт raw CAN1/2.");transportHint->setWordWrap(true);rl->addWidget(transportHint);saved_=new QComboBox;rawName_=new QLineEdit;rawName_->setPlaceholderText("Имя запроса");auto *save=button("Сохранить запрос");auto *erase=button("Удалить");row(rl,{new QLabel("Сохранённые"),saved_,rawName_,save,erase});
    rawBus_=new QComboBox;rawBus_->addItems({"CAN0 / A","CAN1 / B","CAN2 / SW-CAN"});rawId_=new QLineEdit("7DF");rawData_=new QLineEdit("02 01 0C 00 00 00 00 00");rawExtended_=new QCheckBox("Extended");rawRtr_=new QCheckBox("RTR");rawDlc_=spin(0,8,8);
    row(rl,{new QLabel("Шина"),rawBus_,new QLabel("ID HEX"),rawId_,rawExtended_,rawRtr_,new QLabel("DLC"),rawDlc_});row(rl,{new QLabel("Готовые байты CAN (без упаковки)"),rawData_});
    replyId_=new QLineEdit("7E8");replyData_=new QLineEdit;replyData_->setPlaceholderText("Префикс HEX, ?? = любой байт");replyExtended_=new QCheckBox("Ответ extended");timeout_=spin(50,60000,1000);
    row(rl,{new QLabel("ID ответа HEX"),replyId_,replyExtended_,new QLabel("Маска ответа"),replyData_,new QLabel("Ожидание RX после SENT, мс"),timeout_});
    auto *send=button("Отправить один раз");auto *stop=button("Остановить ожидание / перебор");txButtons_.append(send);rawState_=new QLabel("Остановлено · запросы автоматически не запускаются");rawState_->setWordWrap(true);row(rl,{send,stop});rl->addWidget(rawState_);
    txTable_=table({"Время","Операция","Шина","ID","DATA","Результат"});rl->addWidget(txTable_,1);tabs->addTab(rp,"Свои запросы");
    connect(send,&QPushButton::clicked,this,[this]{bool ok;const auto j=parseJob(ok);if(ok)sendJob(j,"Разовый запрос");});connect(stop,&QPushButton::clicked,this,[this]{abort("Остановлено пользователем; уже отправленный кадр отозвать нельзя");});
    connect(save,&QPushButton::clicked,this,[this]{bool ok;parseJob(ok);if(!ok)return;if(rawName_->text().trimmed().isEmpty()){rawState_->setText("Введите имя запроса");return;}saveState();QFile f(statePath());if(!f.open(QIODevice::ReadOnly))return;auto obj=QJsonDocument::fromJson(f.readAll()).object();auto entry=obj["current"].toObject();entry["name"]=rawName_->text().trimmed();bool replaced=false;for(int i=0;i<savedRequests_.size();++i)if(savedRequests_[i].toObject()["name"]==entry["name"]){savedRequests_[i]=entry;replaced=true;break;}if(!replaced&&savedRequests_.size()<500)savedRequests_.append(entry);fillSaved();saveState();rawState_->setText("Запрос сохранён автоматически на диске");});
    connect(erase,&QPushButton::clicked,this,[this]{if(saved_->currentIndex()>=0)savedRequests_.removeAt(saved_->currentIndex());fillSaved();saveState();});
    connect(saved_,qOverload<int>(&QComboBox::activated),this,[this](int i){if(i<0||i>=savedRequests_.size())return;auto e=savedRequests_[i].toObject();rawName_->setText(e["name"].toString());rawBus_->setCurrentIndex(e["bus"].toInt());rawId_->setText(e["id"].toString());rawData_->setText(e["data"].toString());rawExtended_->setChecked(e["extended"].toBool());rawRtr_->setChecked(e["rtr"].toBool());rawDlc_->setValue(e["dlc"].toInt(8));replyId_->setText(e["reply_id"].toString());replyData_->setText(e["reply"].toString());replyExtended_->setChecked(e["reply_extended"].toBool());timeout_->setValue(e["timeout"].toInt(1000));});

    auto *sp=new QWidget;auto *sw=new QVBoxLayout(sp);sw->addWidget(new QLabel("Используется шаблон из «Свои запросы»: шина, формат, DLC, DATA и правило ответа. Перебор ID × одного байта; только один запрос ожидает ответ."));
    idFrom_=new QLineEdit("7DF");idTo_=new QLineEdit("7DF");idStep_=spin(1,0x1fffffff,1);sweepByte_=spin(-1,7,-1);sweepByte_->setSpecialValueText("Не менять байты");byteFrom_=spin(0,255,0);byteTo_=spin(0,255,255);byteStep_=spin(1,255,1);repeat_=spin(1,1000,1);gap_=spin(150,60000,1000);
    row(sw,{new QLabel("ID HEX от"),idFrom_,new QLabel("до"),idTo_,new QLabel("шаг"),idStep_});row(sw,{new QLabel("Байт D0…D7"),sweepByte_,new QLabel("от"),byteFrom_,new QLabel("до"),byteTo_,new QLabel("шаг"),byteStep_});row(sw,{new QLabel("Повторов комбинации"),repeat_,new QLabel("Мин. интервал между TX, мс"),gap_});
    auto *startSweepButton=button("Начать перебор");auto *stopSweep=button("Остановить перебор");txButtons_.append(startSweepButton);sweepState_=new QLabel("Остановлено");sweepState_->setWordWrap(true);row(sw,{startSweepButton,stopSweep});sw->addWidget(sweepState_);sw->addStretch();tabs->addTab(sp,"Перебор кадров");connect(startSweepButton,&QPushButton::clicked,this,[this]{startSweep(false);});connect(stopSweep,&QPushButton::clicked,this,[this]{abort("Перебор остановлен пользователем");});

    auto *lp=new QWidget;auto *ll=new QVBoxLayout(lp);ll->addWidget(new QLabel("SW-CAN / CAN2 · standard 0x255 · DLC8 · готовые байты. Подтверждение TX и ответ IPC показываются отдельно."));
    auto *grid=new QGridLayout;ll->addLayout(grid);
    const QStringList names={"Аккумулятор / зарядка","Жёлтая маслёнка","Красная маслёнка","Check Engine","Машина с ключом","Жёлтая спираль","ABS","Руль / !","ESP","Ремень","Подушка","Зелёные огни","Перегрев","Круиз-контроль"};
    const QStringList payloads={"04AE010101000000","04AE010202000000","04AE010404000000","04AE010808000000","04AE011010000000","04AE012020000000","04AE014040000000","04AE018080000000","04AE020101000000","04AE022020000000","04AE024040000000","04AE030101000000","04AE040101000000","04AE040202000000"};
    for(int i=0;i<names.size();++i){auto *b=button(names[i]);txButtons_.append(b);b->setToolTip(payloads[i]);grid->addWidget(b,i/3,i%3);connect(b,&QPushButton::clicked,this,[this,i,names,payloads]{lamp(QByteArray::fromHex(payloads[i].toLatin1()),names[i]);});}
    auto *normal=button("ReturnToNormal · вернуть обычное управление");txButtons_.append(normal);normal->setStyleSheet("font-weight:700;border:2px solid #e8bc62;padding:12px;");ll->addWidget(normal);connect(normal,&QPushButton::clicked,this,[this]{abort("Перебор остановлен перед ReturnToNormal");lamp(QByteArray::fromHex("0120000000000000"),"ReturnToNormal");});
    lampState_=new QLabel("Лампы не активировались приложением. Автоматическое погасание не подтверждено; используйте ReturnToNormal.");lampState_->setWordWrap(true);ll->addWidget(lampState_);
    lampGroupFrom_=spin(0,255,1);lampGroupTo_=spin(0,255,4);lampBitFrom_=spin(0,7,0);lampBitTo_=spin(0,7,7);lampMask_=new QCheckBox("D4 = D3 (маска), иначе D4 = 00");lampMask_->setChecked(true);
    row(ll,{new QLabel("Перебор группы D2 от"),lampGroupFrom_,new QLabel("до"),lampGroupTo_,new QLabel("бит D3 от"),lampBitFrom_,new QLabel("до"),lampBitTo_});ll->addWidget(lampMask_);
    auto *lampStart=button("Начать перебор ламп");auto *lampStop=button("Остановить перебор ламп");txButtons_.append(lampStart);row(ll,{lampStart,lampStop});ll->addStretch();tabs->addTab(lp,"Лампочки IPC");connect(lampStart,&QPushButton::clicked,this,[this]{startSweep(true);});connect(lampStop,&QPushButton::clicked,this,[this]{abort("Перебор ламп остановлен. Для возврата нажмите ReturnToNormal");});
    loadState();
    for(auto *e:{rawName_,rawId_,rawData_,replyId_,replyData_,idFrom_,idTo_})connect(e,&QLineEdit::textChanged,this,[this]{saveState();});
    for(auto *s:{rawDlc_,timeout_,idStep_,sweepByte_,byteFrom_,byteTo_,byteStep_,repeat_,gap_,lampGroupFrom_,lampGroupTo_,lampBitFrom_,lampBitTo_})connect(s,qOverload<int>(&QSpinBox::valueChanged),this,[this]{saveState();});
    for(auto *b:{rawExtended_,rawRtr_,replyExtended_,lampMask_})connect(b,&QCheckBox::toggled,this,[this]{saveState();});
    connect(rawBus_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this]{saveState();});
    tick_.setInterval(50);connect(&tick_,&QTimer::timeout,this,&Workbench::tick);tick_.start();setAvailable(false);
}

void Workbench::saveState() {
    QJsonObject current{{"name",rawName_->text()},{"bus",rawBus_->currentIndex()},{"id",rawId_->text()},{"data",rawData_->text()},{"extended",rawExtended_->isChecked()},{"rtr",rawRtr_->isChecked()},{"dlc",rawDlc_->value()},{"reply_id",replyId_->text()},{"reply",replyData_->text()},{"reply_extended",replyExtended_->isChecked()},{"timeout",timeout_->value()}};
    QJsonObject obj{{"version",1},{"current",current},{"requests",savedRequests_},{"gap",gap_->value()},{"id_from",idFrom_->text()},{"id_to",idTo_->text()}};
    QJsonArray values;for(auto *s:{idStep_,sweepByte_,byteFrom_,byteTo_,byteStep_,repeat_,lampGroupFrom_,lampGroupTo_,lampBitFrom_,lampBitTo_})values.append(s->value());obj["ranges"]=values;obj["lamp_mask"]=lampMask_->isChecked();
    QSaveFile file(statePath());const auto bytes=QJsonDocument(obj).toJson();if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())rawState_->setText("Ошибка автоматического сохранения: "+file.errorString());
}
void Workbench::loadState() {
    QFile file(statePath());if(!file.exists())return;if(!file.open(QIODevice::ReadOnly)||file.size()>1024*1024){rawState_->setText("Не удалось прочитать workbench.json");return;}
    QJsonParseError err;const auto doc=QJsonDocument::fromJson(file.readAll(),&err);if(err.error!=QJsonParseError::NoError||doc.object()["version"].toInt()!=1){rawState_->setText("Повреждён workbench.json; автоматический запуск запрещён");return;}
    const auto o=doc.object(),e=o["current"].toObject();savedRequests_=o["requests"].toArray();while(savedRequests_.size()>500)savedRequests_.removeLast();fillSaved();
    rawName_->setText(e["name"].toString());rawBus_->setCurrentIndex(qBound(0,e["bus"].toInt(),2));rawId_->setText(e["id"].toString("7DF"));rawData_->setText(e["data"].toString());rawExtended_->setChecked(e["extended"].toBool());rawRtr_->setChecked(e["rtr"].toBool());rawDlc_->setValue(e["dlc"].toInt(8));replyId_->setText(e["reply_id"].toString("7E8"));replyData_->setText(e["reply"].toString());replyExtended_->setChecked(e["reply_extended"].toBool());timeout_->setValue(e["timeout"].toInt(1000));gap_->setValue(o["gap"].toInt(1000));idFrom_->setText(o["id_from"].toString("7DF"));idTo_->setText(o["id_to"].toString("7DF"));
    const auto v=o["ranges"].toArray();int i=0;for(auto *s:{idStep_,sweepByte_,byteFrom_,byteTo_,byteStep_,repeat_,lampGroupFrom_,lampGroupTo_,lampBitFrom_,lampBitTo_}){if(i<v.size())s->setValue(v[i].toInt());++i;}lampMask_->setChecked(o["lamp_mask"].toBool(true));
}
void Workbench::fillSaved(){saved_->clear();for(const auto &v:savedRequests_)saved_->addItem(v.toObject()["name"].toString());}
void Workbench::clearInput(bool keepScan){offline_.clear();latest_.clear();historyId_->clear();history_.clear();frequencies_.clear();historyTotal_=0;historyDirty_=true;if(!keepScan){scan_.candidates.clear();scan_.undoState.clear();scan_.undoAvailable=false;renderScan();}}
void Workbench::setOfflineFrames(const QVector<UsbCanFrame> &frames){clearInput(true);for(const auto &f:frames)ingest(f,false);offline_=frames;}
void Workbench::setBackground(const QVector<UsbCanFrame>&frames){background_.clear();for(const auto &f:frames)background_.insert(canSignature(f));scanBackground_->setText(QString("Исключить фон (%1 вариантов)").arg(background_.size()));}
void Workbench::setAvailable(bool available){for(auto *b:txButtons_)b->setEnabled(available);if(!available&&busy())abort("Соединение потеряно; перебор остановлен");}
void Workbench::ingest(const UsbCanFrame &f,bool live){
    const auto key=canIdentity(f);
    if(latest_.contains(key)||latest_.size()<10000){
    if(!latest_.contains(key))historyId_->addItem(key);
    latest_[key]=f;
    if(key==selectedHistory_){history_.append(f);++historyTotal_;auto sig=QString::fromLatin1(f.data.toHex(' '));++frequencies_[sig];if(history_.size()>10000){const auto old=QString::fromLatin1(history_.front().data.toHex(' '));if(--frequencies_[old]==0)frequencies_.remove(old);history_.removeFirst();}historyDirty_=true;}
    }
    if(live&&waiting_&&(!f.arrivalMonotonicUs||f.arrivalMonotonicUs>=requestStartUs_)&&f.bus==current_.frame.bus&&f.id==current_.replyId&&!(f.flags&2)&&bool(f.flags&1)==current_.replyExtended){
        if(f.data.size()<current_.reply.size())return;
        for(int i=0;i<current_.reply.size();++i)if((quint8(f.data[i])&quint8(current_.mask[i]))!=(quint8(current_.reply[i])&quint8(current_.mask[i])))return;
        replyMatched_=true;replyDescription_="Ответ RX по условию: "+QString::fromLatin1(f.data.toHex(' ').toUpper());
        if(sentConfirmed_)finish(replyDescription_+" · TX SENT");
    }
}
void Workbench::scan(bool next){
    CanScanEngine::Options o;const int widths[]={1,2,4,8,0,9,10,11,11,11,11,12};o.width=widths[scanType_->currentIndex()];o.mode=CanScanEngine::Mode(scanMode_->currentIndex());o.big=scanOrder_->currentIndex()==1;o.sign=scanSigned_->isChecked();o.first=scanFirst_->isChecked();
    if(next&&(o.width!=scan_.options.width||o.big!=scan_.options.big||o.sign!=scan_.options.sign)){scanStatus_->setText("Тип/порядок изменён — начните новый поиск");return;}
    if(o.width==11){
        bool valid=false;const int type=scanType_->currentIndex();
        if(type==8){o.pattern=scanValue_->text().toUtf8();o.mask=QByteArray(o.pattern.size(),char(255));valid=!o.pattern.isEmpty()&&o.pattern.size()<=8;}
        else if(type==9){for(auto c:scanValue_->text()){o.pattern.append(char(c.unicode()));o.pattern.append(char(c.unicode()>>8));}o.mask=QByteArray(o.pattern.size(),char(255));valid=!o.pattern.isEmpty()&&o.pattern.size()<=8;}
        else if(type==10)valid=grouped(scanValue_->text(),scanHex_->isChecked(),o.big,o.pattern,o.mask);
        else valid=hexBytes(scanValue_->text(),o.pattern,&o.mask)&&!o.pattern.isEmpty();
        if(!valid){scanStatus_->setText("Значение должно занимать 1–8 байт. Grouped: 1:5 2:100 ??, Float f:1.5, Double d:1.5");return;}
        if(next&&o.pattern.size()!=scan_.options.pattern.size()){scanStatus_->setText("Длина шаблона изменилась — начните новый поиск");return;}
        if(o.mode!=CanScanEngine::Exact&&o.mode!=CanScanEngine::Changed&&o.mode!=CanScanEngine::Unchanged&&o.mode!=CanScanEngine::Unknown&&o.mode!=CanScanEngine::Ignore){scanStatus_->setText("Для строк/шаблона: точное, неизвестное, изменилось или не изменилось");return;}
    }
    else if((o.mode>=CanScanEngine::Exact&&o.mode<=CanScanEngine::Between)||o.mode==CanScanEngine::IncreasedBy||o.mode==CanScanEngine::DecreasedBy){if(!numeric(scanValue_->text(),scanHex_->isChecked(),o.value)||(o.mode==CanScanEngine::Between&&(!numeric(scanUpper_->text(),scanHex_->isChecked(),o.upper)||o.upper<o.value))){scanStatus_->setText("Неверное значение или диапазон");return;}}
    if(!next&&o.mode>=CanScanEngine::Changed&&o.mode!=CanScanEngine::Ignore){scanStatus_->setText("Сначала запишите первый поиск с неизвестным или точным значением");return;}
    quint32 id=0;const bool hasId=!scanId_->text().trimmed().isEmpty();if(hasId&&!hexId(scanId_->text(),id)){scanStatus_->setText("Неверный CAN ID");return;}
    QHash<QString,UsbCanFrame> snapshot;for(auto it=latest_.begin();it!=latest_.end();++it)if((!hasId||it->id==id)&&(scanBus_->currentIndex()==0||it->bus==scanBus_->currentIndex()-1))snapshot.insert(it.key(),it.value());
    scan_.scan(snapshot,o,next,background_,scanBackground_->isChecked());renderScan();
}
void Workbench::renderScan(){
    scanTable_->setRowCount(qMin(20000,int(scan_.candidates.size())));
    for(int i=0;i<scanTable_->rowCount();++i){const auto &c=scan_.candidates[i];auto type=scan_.options;if(type.width==12)type.width=c.valueType;
        cells(scanTable_,i,{c.key,QString::number(c.offset),c.bit<0?"—":QString::number(c.bit),CanScanEngine::valueText(c.current,type,c.bit),CanScanEngine::valueText(c.previous,type,c.bit),CanScanEngine::valueText(c.first,type,c.bit),type.width==0?"Бит":type.width==9?"Float":type.width==10?"Double":type.width==11?"Шаблон":QString::number(type.width)+" байт"});
    }
    scanStatus_->setText(QString("Кандидаты: %1 · показано: %2 · снимок %3").arg(scan_.candidates.size()).arg(scanTable_->rowCount()).arg(QTime::currentTime().toString("HH:mm:ss.zzz")));next_->setEnabled(!scan_.candidates.isEmpty());undo_->setEnabled(scan_.undoAvailable);
}
void Workbench::renderHistory(){
    if(!historyDirty_)return;
    historyDirty_=false;
    historyTable_->setUpdatesEnabled(false);
    historyTable_->setRowCount(history_.size());
    for(int i=0;i<history_.size();++i){
        const auto text=QString::fromLatin1(history_[i].data.toHex(' ').toUpper());
        if(!historyTable_->item(i,1)||historyTable_->item(i,1)->text()!=text||historyTable_->item(i,0)->data(Qt::UserRole).toULongLong()!=history_[i].arrivalEpochUs){cells(historyTable_,i,{QDateTime::fromMSecsSinceEpoch(history_[i].arrivalEpochUs/1000).toString("HH:mm:ss.zzz"),text});historyTable_->item(i,0)->setData(Qt::UserRole,QVariant::fromValue(history_[i].arrivalEpochUs));}
    }
    historyTable_->setUpdatesEnabled(true);
    QHash<QString,int> counts=frequencies_;
    if(historyByte_>=0){counts.clear();for(const auto &f:history_)if(historyByte_<f.data.size())++counts[QString::number(quint8(f.data[historyByte_]),16).rightJustified(2,'0').toUpper()];}
    frequencyTable_->setHorizontalHeaderItem(0,new QTableWidgetItem(historyByte_<0?"Payload":QString("D%1 HEX").arg(historyByte_)));
    QVector<QPair<QString,int>> freq;for(auto it=counts.begin();it!=counts.end();++it)freq.append({it.key(),it.value()});std::sort(freq.begin(),freq.end(),[](auto a,auto b){return a.second>b.second;});frequencyTable_->setRowCount(freq.size());for(int i=0;i<freq.size();++i)cells(frequencyTable_,i,{freq[i].first,QString::number(freq[i].second),QString::number(100.0*freq[i].second/qMax(1,int(history_.size())),'f',1)+"%"});
    if(history_.isEmpty()){byteTable_->setRowCount(0);return;}const auto &last=history_.back().data;const auto prev=history_.size()>1?history_[history_.size()-2].data:QByteArray();byteTable_->setRowCount(last.size());for(int b=0;b<last.size();++b){int changes=0;for(int i=1;i<history_.size();++i)if(history_[i].data[b]!=history_[i-1].data[b])++changes;cells(byteTable_,b,{QString("D%1").arg(b),QString::number(quint8(last[b]),16).rightJustified(2,'0').toUpper(),QString::number(quint8(last[b]),2).rightJustified(8,'0'),b<prev.size()?QString::number(quint8(prev[b]),16):"—",QString::number(changes)});if(b<prev.size()&&last[b]!=prev[b])for(int c=0;c<byteTable_->columnCount();++c)byteTable_->item(b,c)->setBackground(QColor(57,114,91));}
}
void Workbench::exportHistory(){const auto path=QFileDialog::getSaveFileName(nullptr,"Сохранить историю ID",engineCanDataDirectory()+"/id-history.csv","CSV (*.csv)");if(path.isEmpty())return;if(!engineCanOutputPath(path)){QMessageBox::warning(nullptr,"EngineCAN","Выберите путь внутри EngineCAN");return;}QSaveFile f(path);QByteArray bytes="epoch_us,bus,id,flags,dlc,data\n";for(const auto &v:history_)bytes+=QByteArray::number(v.arrivalEpochUs)+','+QByteArray::number(v.bus)+','+QByteArray::number(v.id,16)+','+QByteArray::number(v.flags)+','+QByteArray::number(v.dlc)+','+v.data.toHex(' ')+'\n';if(!f.open(QIODevice::WriteOnly)||f.write(bytes)!=bytes.size()||!f.commit())QMessageBox::warning(nullptr,"EngineCAN",f.errorString());}

Workbench::Job Workbench::parseJob(bool &ok){Job j;ok=false;j.frame.bus=rawBus_->currentIndex();j.frame.flags=(rawExtended_->isChecked()?1:0)|(rawRtr_->isChecked()?2:0);j.frame.dlc=rawDlc_->value();j.timeout=timeout_->value();if(!hexId(rawId_->text(),j.frame.id)||(!(j.frame.flags&1)&&j.frame.id>0x7ff)||!hexId(replyId_->text(),j.replyId)||(!replyExtended_->isChecked()&&j.replyId>0x7ff)||!hexBytes(rawData_->text(),j.frame.data)||!hexBytes(replyData_->text(),j.reply,&j.mask)||(!(j.frame.flags&2)&&j.frame.data.size()!=j.frame.dlc)){rawState_->setText("Ошибка ID/DLC/HEX. DATA должен содержать ровно DLC байт; ответ задаётся ID и префиксом/маской.");return j;}if(j.frame.flags&2)j.frame.data=QByteArray(j.frame.dlc,0);ok=true;return j;}
void Workbench::sendJob(const Job &job,const QString &operation){
    if(waiting_||!transmit){rawState_->setText("Предыдущая операция ещё выполняется");return;}
    if(supported&&!supported(job.frame.bus)){abort("Передача на выбранную шину недоступна по текущему контракту/HEALTH");return;}
    current_=job;operation_=operation;current_.replyExtended=operation=="Разовый запрос"||operation=="Перебор кадров"?replyExtended_->isChecked():false;transmitError.clear();requestStartUs_=hostMonotonicUs();currentCorrelation_=transmit(job.frame);if(!currentCorrelation_){abort(transmitError.isEmpty()?"Не удалось поставить кадр на передачу; проверьте соединение и паузу между запросами":transmitError);return;}
    waiting_=true;sentConfirmed_=false;networkQueued_=usesNetwork&&usesNetwork();replyMatched_=false;replyDescription_.clear();deadline_=clock_.elapsed()+35000;lastSend_=clock_.elapsed();++sent_;rawState_->setText(operation+" · ожидаем коррелированный TX_RESULT (до 35 с), затем ответ RX");lampState_->setText(rawState_->text());sweepState_->setText("ПЕРЕБОР ИДЁТ · запросов "+QString::number(sent_)+" · ожидаем результат / RX");
    DiagnosticLog::instance().write("raw_tx","queued",{{"bus",job.frame.bus},{"id",QString::number(job.frame.id,16)},{"data",QString::fromLatin1(job.frame.data.toHex())},{"operation",operation},{"correlation",QString::number(currentCorrelation_)}});
}
void Workbench::txResult(quint8 bus,const UsbTxResult &r){if(!waiting_||bus!=current_.frame.bus||r.correlationId!=currentCorrelation_||(r.id&&r.id!=current_.frame.id))return;if(r.resultCode==0){sentConfirmed_=true;deadline_=clock_.elapsed()+current_.timeout;rawState_->setText(operation_+" · TX SENT, ждём ответ RX");lampState_->setText(rawState_->text());if(replyMatched_)finish(replyDescription_+" · TX SENT");}else{running_=false;finish((r.outcome==3||r.resultCode>=7?"DELIVERY_UNKNOWN · выполнение неизвестно; повтор запрещён":"TX не подтверждён, код "+QString::number(r.resultCode))+(r.reason.isEmpty()?"":" · "+r.reason));}}
void Workbench::resultRow(const QString &status){int rowIndex=txTable_->rowCount();if(rowIndex>=2000){txTable_->removeRow(0);--rowIndex;}txTable_->insertRow(rowIndex);cells(txTable_,rowIndex,{QTime::currentTime().toString("HH:mm:ss.zzz"),operation_,QString::number(current_.frame.bus),QString::number(current_.frame.id,16).toUpper(),QString::fromLatin1(current_.frame.data.toHex(' ').toUpper()),status});txTable_->scrollToBottom();}
void Workbench::finish(const QString &status){if(!waiting_)return;waiting_=false;if(replyMatched_)++replies_;else ++misses_;resultRow(status);const auto text=QString("%1 · запросов %2, ответов %3, без ответа/отказов %4").arg(status).arg(sent_).arg(replies_).arg(misses_);rawState_->setText(text);sweepState_->setText((running_?"ПЕРЕБОР ИДЁТ · ":"ОСТАНОВЛЕНО · ")+text);lampState_->setText(text);DiagnosticLog::instance().write("raw_tx","result",{{"status",status},{"operation",operation_}});}
void Workbench::abort(const QString &reason){running_=false;if(waiting_)finish(reason);rawState_->setText(reason);sweepState_->setText("ОСТАНОВЛЕНО · "+reason);}
void Workbench::tick(){
    if(captureInputsFrozen_!=busy()){
        captureInputsFrozen_=busy();
        for(QWidget *w:QList<QWidget*>{rawBus_,saved_,rawName_,rawId_,rawData_,rawExtended_,rawRtr_,rawDlc_,replyId_,replyData_,replyExtended_,timeout_,idFrom_,idTo_,idStep_,sweepByte_,byteFrom_,byteTo_,byteStep_,repeat_,gap_,lampGroupFrom_,lampGroupTo_,lampBitFrom_,lampBitTo_,lampMask_})w->setEnabled(!captureInputsFrozen_);
    }
    if(waiting_&&clock_.elapsed()>=deadline_){if(!sentConfirmed_){running_=false;finish("TX_RESULT не получен · исход передачи неизвестен; перебор остановлен");}else finish("TX SENT · тайм-аут ответа RX");}
    if(running_&&!waiting_&&clock_.elapsed()-lastSend_>=gap_->value())sendSweep();
    static int redraw=0;if(++redraw%10==0&&historyTable_->isVisible())renderHistory();
}
void Workbench::lamp(const QByteArray &bytes,const QString &name){if(busy()){lampState_->setText("Сначала остановите текущую операцию");return;}Job j;j.frame.bus=2;j.frame.id=0x255;j.frame.dlc=8;j.frame.data=bytes;j.replyId=0x655;j.timeout=timeout_->value();j.reply=QByteArray::fromHex(bytes[1]==char(0x20)?"0160":"");j.mask=QByteArray(j.reply.size(),char(255));replyExtended_->setChecked(false);sendJob(j,name);}
void Workbench::startSweep(bool lamps){if(busy())return;lampSweep_=lamps;repeatCount_=repeat_->value();repeatsLeft_=repeatCount_;sent_=replies_=misses_=0;
    if(lamps){if(lampGroupFrom_->value()>lampGroupTo_->value()||lampBitFrom_->value()>lampBitTo_->value()){lampState_->setText("Неверные границы групп/битов");return;}lampGroup_=lampGroupFrom_->value();lampBit_=lampBitFrom_->value();}
    else {bool ok;current_=parseJob(ok);if(!ok)return;if(!hexId(idFrom_->text(),cursorId_)||!hexId(idTo_->text(),endId_)||cursorId_>endId_||(!(current_.frame.flags&1)&&endId_>0x7ff)||byteFrom_->value()>byteTo_->value()||(sweepByte_->value()>=current_.frame.dlc)){sweepState_->setText("Неверные границы перебора ID/байта");return;}cursorByte_=byteFrom_->value();endByte_=byteTo_->value();quint64 total=(quint64(endId_-cursorId_)/idStep_->value()+1)*(sweepByte_->value()<0?1:(endByte_-cursorByte_)/byteStep_->value()+1)*repeatCount_;if(total>100000){sweepState_->setText("Более 100 000 комбинаций: сузьте диапазон");return;}}
    saveState();running_=true;sendSweep();
}
void Workbench::sendSweep(){
    Job j=current_;
    if(lampSweep_){j.frame={};j.frame.bus=2;j.frame.id=0x255;j.frame.dlc=8;j.frame.data=QByteArray(8,0);j.frame.data[0]=4;j.frame.data[1]=char(0xae);j.frame.data[2]=char(lampGroup_);j.frame.data[3]=char(1<<lampBit_);j.frame.data[4]=lampMask_->isChecked()?j.frame.data[3]:0;j.replyId=0x655;j.reply.clear();j.mask.clear();j.timeout=timeout_->value();replyExtended_->setChecked(false);}
    else {j.frame.id=cursorId_;if(sweepByte_->value()>=0)j.frame.data[sweepByte_->value()]=char(cursorByte_);}
    sendJob(j,lampSweep_?"Перебор ламп":"Перебор кадров");if(!waiting_){running_=false;return;}
    if(--repeatsLeft_>0)return;
    repeatsLeft_=repeatCount_;
    if(lampSweep_){if(++lampBit_>lampBitTo_->value()){lampBit_=lampBitFrom_->value();++lampGroup_;}if(lampGroup_>lampGroupTo_->value())running_=false;}
    else {if(sweepByte_->value()>=0){cursorByte_+=byteStep_->value();if(cursorByte_<=endByte_)return;cursorByte_=byteFrom_->value();}if(quint64(cursorId_)+idStep_->value()>endId_)running_=false;else cursorId_+=idStep_->value();}
}
