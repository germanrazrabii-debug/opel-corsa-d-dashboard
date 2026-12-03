#include "obdcatalogwidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QVBoxLayout>
#include "projectpaths.h"
#include <QElapsedTimer>
#include <QTimer>
#include <QRegularExpression>
#include <QGroupBox>

namespace {
constexpr int EntryIndexRole = Qt::UserRole + 1;

class IntervalDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const override {
        auto *editor = new QSpinBox(parent);
        editor->setRange(150, 60000);
        editor->setSuffix(" мс");
        return editor;
    }
    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        static_cast<QSpinBox *>(editor)->setValue(index.data(Qt::EditRole).toInt());
    }
    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override {
        model->setData(index, static_cast<QSpinBox *>(editor)->value(), Qt::EditRole);
    }
};

QByteArray parseHexRequest(QString text)
{
    text.remove(' ');
    text.remove(':');
    text.remove('-');
    if (text.size() < 2 || text.size() > 14 || text.size() % 2 != 0) return {};
    for (const QChar c : text) if (!c.isDigit() && (c.toUpper() < 'A' || c.toUpper() > 'F')) return {};
    return QByteArray::fromHex(text.toLatin1());
}
}

ObdCatalogWidget::ObdCatalogWidget(QWidget *parent) : QWidget(parent)
{
    setObjectName("obdCatalogTab");
    setAttribute(Qt::WA_StyledBackground);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    auto *title = new QLabel("Каталог диагностических запросов", this);
    title->setObjectName("obdCatalogTitle");
    layout->addWidget(title);
    auto *hint = new QLabel("Весь присланный каталог доступен сразу. Поддержку конкретного PID определит ответ ЭБУ. Команды изменения состояния отмечены отдельно.", this);
    hint->setWordWrap(true);
    hint->setObjectName("obdCatalogHint");
    layout->addWidget(hint);

    auto *toolbar = new QHBoxLayout;
    search_ = new QLineEdit(this);
    search_->setPlaceholderText("Найти запрос, например 01 0C или RPM");
    toolbar->addWidget(search_, 1);
    auto *save = new QPushButton("Сохранить набор", this);
    auto *load = new QPushButton("Загрузить набор", this);
    toolbar->addWidget(save);
    toolbar->addWidget(load);
    layout->addLayout(toolbar);
    supportFilter_ = new QComboBox(this);
    supportFilter_->addItems({"Все статусы ЭБУ", "Только подтверждённые", "Нет поддержки", "Не проверено"});
    toolbar->addWidget(supportFilter_);
    globalGap_ = new QSpinBox(this); globalGap_->setRange(150,60000);globalGap_->setValue(1000);globalGap_->setSuffix(" мс");
    auto *gapRow = new QHBoxLayout;gapRow->addWidget(new QLabel("Общая минимальная пауза между запросами:"));gapRow->addWidget(globalGap_);gapRow->addStretch();layout->addLayout(gapRow);
    activity_ = new QLabel("Опрос ОСТАНОВЛЕН · CAN-лог НЕ ПИШЕТСЯ",this);activity_->setWordWrap(true);activity_->setMinimumHeight(42);layout->addWidget(activity_);

    auto *targetRow = new QHBoxLayout;
    targetRow->addWidget(new QLabel("CAN ID запроса:", this));
    targetCanId_ = new QComboBox(this);
    targetCanId_->addItem("0x7DF · функциональный", quint32(0x7DF));
    targetCanId_->addItem("0x7E0 · ЭБУ двигателя", quint32(0x7E0));
    targetRow->addWidget(targetCanId_);
    targetRow->addStretch();
    layout->addLayout(targetRow);

    auto *pollActions = new QHBoxLayout;
    auto *logActions = new QHBoxLayout;
    discover_ = new QPushButton("Проверить PID", this);
    startPolling_ = new QPushButton("Начать опрос", this);
    stopPolling_ = new QPushButton("Остановить опрос", this);
    startRecording_ = new QPushButton("Начать лог", this);
    stopRecording_ = new QPushButton("Завершить лог", this);
    sendOnce_ = new QPushButton("Отправить разово", this);
    for (auto *button : {discover_, startPolling_, stopPolling_}) pollActions->addWidget(button);
    for (auto *button : {startRecording_, stopRecording_, sendOnce_}) logActions->addWidget(button);
    layout->addLayout(pollActions);
    layout->addLayout(logActions);

    model_ = new QStandardItemModel(0, 5, this);
    model_->setHorizontalHeaderLabels({"Опрос", "Запрос", "Что возвращает / делает", "Интервал", "ЭБУ"});
    entries_ = standardObdCatalog();
    for (int i = 0; i < entries_.size(); ++i) appendEntry(i);
    filter_ = new QSortFilterProxyModel(this);
    filter_->setSourceModel(model_);
    filter_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    filter_->setFilterKeyColumn(-1);
    table_ = new QTableView(this);
    table_->setModel(filter_);
    table_->setAlternatingRowColors(true);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSortingEnabled(true);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    table_->setItemDelegateForColumn(3, new IntervalDelegate(table_));
    layout->addWidget(table_, 1);

    auto *customRow = new QHBoxLayout;
    custom_ = new QLineEdit(this);
    custom_->setPlaceholderText("Свой запрос: hex-байты, например 01 0C");
    auto *add = new QPushButton("Добавить свой", this);
    customRow->addWidget(custom_, 1);
    customRow->addWidget(add);
    layout->addLayout(customRow);
    count_ = new QLabel(this);
    count_->setObjectName("obdCatalogHint");
    layout->addWidget(count_);
    statistics_ = new QLabel("CAN: 0 · отправлено: 0 · ответов: 0 · тайм-аутов: 0", this);
    statistics_->setWordWrap(true);
    statistics_->setObjectName("obdCatalogHint");
    layout->addWidget(statistics_);
    updateCount();
    setConnected(false);

    const auto applyFilter = [this] {
        // Search text and ECU support are independent filters.
        if(filter_->filterRegularExpression().pattern()!=QRegularExpression::escape(search_->text()))filter_->setFilterFixedString(search_->text());
        for(int r=0;r<filter_->rowCount();++r) {
            const auto text=filter_->index(r,4).data().toString();const int f=supportFilter_->currentIndex();
            table_->setRowHidden(r, f==1 ? !(text=="Да"||text=="Ответ есть") : f==2 ? text!="Нет" : f==3 ? text!="Не проверено" : false);
        }
    };
    connect(search_,&QLineEdit::textChanged,this,[applyFilter]{applyFilter();});
    connect(supportFilter_,qOverload<int>(&QComboBox::currentIndexChanged),this,[applyFilter]{applyFilter();});
    connect(filter_,&QAbstractItemModel::layoutChanged,this,[applyFilter]{applyFilter();});
    connect(model_,&QAbstractItemModel::dataChanged,this,[applyFilter]{QTimer::singleShot(0,applyFilter);});
    connect(save, &QPushButton::clicked, this, &ObdCatalogWidget::saveProfile);
    connect(load, &QPushButton::clicked, this, &ObdCatalogWidget::loadProfile);
    connect(add, &QPushButton::clicked, this, &ObdCatalogWidget::addCustomRequest);
    connect(custom_, &QLineEdit::returnPressed, this, &ObdCatalogWidget::addCustomRequest);
    connect(startPolling_, &QPushButton::clicked, this, &ObdCatalogWidget::startPollingRequested);
    connect(stopPolling_, &QPushButton::clicked, this, &ObdCatalogWidget::stopPollingRequested);
    connect(startRecording_, &QPushButton::clicked, this, &ObdCatalogWidget::startRecordingRequested);
    connect(stopRecording_, &QPushButton::clicked, this, &ObdCatalogWidget::stopRecordingRequested);
    connect(sendOnce_, &QPushButton::clicked, this, [this] {
        const QModelIndex current = table_->currentIndex();
        if (!current.isValid()) return;
        const int row = filter_->mapToSource(current).row();
        const int index = model_->item(row, 0)->data(EntryIndexRole).toInt();
        if (index >= 0 && index < entries_.size() && entries_[index].use != ObdUse::Command)
            emit sendOnceRequested(entries_[index]);
    });
    connect(discover_, &QPushButton::clicked, this, &ObdCatalogWidget::discoverRequested);
    connect(model_, &QStandardItemModel::itemChanged, this, [this] { updateCount(); emit selectionChanged(); });
    auto *calGroup=new QGroupBox("Подбор интервала · ЭБУ двигателя 0x7E0 → 0x7E8",this);auto *calLayout=new QVBoxLayout(calGroup);auto *calRow=new QHBoxLayout;
    calStart_=new QSpinBox;calMin_=new QSpinBox;calStep_=new QSpinBox;calRepeats_=new QSpinBox;
    for(auto *s:{calStart_,calMin_,calStep_})s->setRange(150,60000);
    calStep_->setRange(1,60000);calStart_->setValue(1000);calMin_->setValue(150);calStep_->setValue(100);calRepeats_->setRange(1,100);calRepeats_->setValue(10);
    for(const auto &p:QList<QPair<QString,QSpinBox*>>{{"Старт мс",calStart_},{"Минимум мс",calMin_},{"Шаг мс",calStep_},{"Повторов",calRepeats_}}){calRow->addWidget(new QLabel(p.first));calRow->addWidget(p.second);}calLayout->addLayout(calRow);
    calibrate_=new QPushButton("Тест выбранного запроса");auto *globalTest=new QPushButton("Тест общей паузы · отмеченные PID");globalCalibrate_=globalTest;auto *cancel=new QPushButton("Остановить тест");applyCalibration_=new QPushButton("Применить найденный интервал");applyCalibration_->setEnabled(false);calRow=new QHBoxLayout;calRow->addWidget(calibrate_);calRow->addWidget(globalTest);calRow->addWidget(cancel);calRow->addWidget(applyCalibration_);calLayout->addLayout(calRow);calibrationState_=new QLabel("Результат и настройки сохраняются автоматически. Успех = положительный ответ в пределах проверяемого интервала.");calibrationState_->setWordWrap(true);calLayout->addWidget(calibrationState_);layout->addWidget(calGroup);
    connect(calibrate_,&QPushButton::clicked,this,[this]{if(!calibrating_){calibrationGlobal_=false;calibrationSequence_.clear();calibrationIndex_=0;}});
    connect(calibrate_,&QPushButton::clicked,this,[this]{if(!connected_||calibrating_)return;const auto idx=table_->currentIndex();if(!idx.isValid()){calibrationState_->setText("Выберите строку запроса");return;}const int i=model_->item(filter_->mapToSource(idx).row(),0)->data(EntryIndexRole).toInt();if(i<0||i>=entries_.size()||entries_[i].use!=ObdUse::PeriodicRead){calibrationState_->setText("Тест доступен для периодического чтения");return;}if(calMin_->value()>calStart_->value()){calibrationState_->setText("Минимум больше начального интервала");return;}emit stopPollingRequested();calibrationEntry_=entries_[i];calibrationGap_=calStart_->value();calibrationBest_=-1;calibrationSamples_=0;calibrating_=true;++calibrationGeneration_;applyCalibration_->setEnabled(false);QTimer::singleShot(1100,this,[this,generation=calibrationGeneration_]{if(calibrating_&&generation==calibrationGeneration_)calibrationSend();});});
    connect(cancel,&QPushButton::clicked,this,&ObdCatalogWidget::stopCalibration);
    connect(globalTest,&QPushButton::clicked,this,[this]{if(!connected_||calibrating_)return;auto selected=selectedPeriodic();if(selected.isEmpty()||calMin_->value()>calStart_->value()){calibrationState_->setText("Отметьте PID для общего теста и задайте корректный диапазон");return;}emit stopPollingRequested();calibrationSequence_.clear();for(const auto &v:selected)calibrationSequence_.append(v.entry);calibrationGlobal_=true;calibrationIndex_=0;calibrationEntry_=calibrationSequence_.first();calibrationGap_=calStart_->value();calibrationBest_=-1;calibrationSamples_=0;calibrating_=true;++calibrationGeneration_;applyCalibration_->setEnabled(false);QTimer::singleShot(1100,this,[this,generation=calibrationGeneration_]{if(calibrating_&&generation==calibrationGeneration_)calibrationSend();});});
    connect(applyCalibration_,&QPushButton::clicked,this,[this]{const int gap=calibrated_.value(calibrationGlobal_?"__global__":calibrationEntry_.requestText(),-1);if(gap<150)return;if(calibrationGlobal_)globalGap_->setValue(gap);else for(int r=0;r<model_->rowCount();++r){const int i=model_->item(r,0)->data(EntryIndexRole).toInt();if(entries_[i].requestText()==calibrationEntry_.requestText())model_->item(r,3)->setData(gap,Qt::EditRole);}autoSave();calibrationState_->setText(QString("Применено: %1 мс (%2). Общая минимальная пауза: %3 мс.").arg(gap).arg(calibrationGlobal_?"общая пауза":"период выбранного запроса").arg(globalGap_->value()));});
    // Keep the catalog usable at the laptop's 1366x768 resolution.
    layout->removeWidget(calGroup);
    auto *catalogPage=new QWidget;auto *catalogLayout=new QVBoxLayout(catalogPage);catalogLayout->setContentsMargins(0,0,0,0);
    while(auto *item=layout->takeAt(0)){
        if(auto *widget=item->widget()){catalogLayout->addWidget(widget);delete item;}
        else if(auto *child=item->layout()){child->setParent(nullptr);catalogLayout->addLayout(child);}
        else catalogLayout->addItem(item);
    }
    auto *subtabs=new QTabWidget(this);subtabs->addTab(catalogPage,"Каталог и CAN-лог");
    auto *calPage=new QWidget;auto *calPageLayout=new QVBoxLayout(calPage);calPageLayout->addWidget(new QLabel("Сначала выберите запрос в каталоге. Тест приостанавливает обычный опрос; результат не применяется без вашей команды."));calPageLayout->addWidget(calGroup);calPageLayout->addStretch();subtabs->addTab(calPage,"Подбор интервала");layout->addWidget(subtabs);
    calGroup->setStyleSheet("QGroupBox {color:#eef5f4;border:1px solid #68857d;border-radius:8px;margin-top:14px;padding:12px;} QGroupBox::title {subcontrol-origin:margin;left:12px;}");
    activity_->setStyleSheet("font-weight:700;padding:8px;border:1px solid #73978c;border-radius:6px;background:rgba(65,98,88,140);");
    connect(calibrate_,&QPushButton::clicked,this,[this,subtabs]{if(calibrating_)subtabs->setCurrentIndex(1);});
    autoLoad();
    connect(table_->selectionModel(),&QItemSelectionModel::currentRowChanged,this,[this](const QModelIndex &idx){if(calibrating_||!idx.isValid())return;calibrationGlobal_=false;const int i=model_->item(filter_->mapToSource(idx).row(),0)->data(EntryIndexRole).toInt();calibrationEntry_=entries_[i];calibrationBest_=calibrated_.value(calibrationEntry_.requestText(),-1);applyCalibration_->setEnabled(calibrationBest_>=150);if(calibrationBest_>=150)calibrationState_->setText(QString("Сохранённый проверенный интервал для %1: %2 мс · можно применить").arg(calibrationEntry_.requestText()).arg(calibrationBest_));});
    if(calibrated_.contains("__global__")){calibrationGlobal_=true;calibrationBest_=calibrated_.value("__global__");applyCalibration_->setEnabled(true);calibrationState_->setText(QString("Сохранённый результат общей паузы: %1 мс").arg(calibrationBest_));}
    connect(model_,&QStandardItemModel::itemChanged,this,[this](QStandardItem *item){if(item->column()==0||item->column()==3)autoSave();});connect(targetCanId_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this]{autoSave();});
    for(auto *s:{globalGap_,calStart_,calMin_,calStep_,calRepeats_})connect(s,qOverload<int>(&QSpinBox::valueChanged),this,[this]{autoSave();});
    setConnected(connected_);
}

void ObdCatalogWidget::setConnected(bool ready)
{
    connected_ = ready;
    if(calibrate_)calibrate_->setEnabled(ready&&!calibrating_);
    if(globalCalibrate_)globalCalibrate_->setEnabled(ready&&!calibrating_);
    if (!ready && calibrating_) stopCalibration();
    startPolling_->setEnabled(ready && !polling_ && !selectedPeriodic().isEmpty());
    stopPolling_->setEnabled(polling_);
    startRecording_->setEnabled(recordingAvailable_ && !recording_);
    stopRecording_->setEnabled(recording_);
    sendOnce_->setEnabled(ready);
    discover_->setEnabled(ready && !polling_);
}

void ObdCatalogWidget::setRecordingAvailable(bool available)
{
    recordingAvailable_ = available;
    setConnected(connected_);
}

void ObdCatalogWidget::setPolling(bool active)
{
    polling_ = active;
    if(activity_)activity_->setText(QString("Опрос %1 · CAN-лог %2").arg(active?"ИДЁТ":"ОСТАНОВЛЕН",recording_?"ПИШЕТСЯ":"НЕ ПИШЕТСЯ"));
    setConnected(connected_);
}

void ObdCatalogWidget::setRecording(bool active)
{
    recording_ = active;
    if(activity_)activity_->setText(QString("Опрос %1 · CAN-лог %2").arg(polling_?"ИДЁТ":"ОСТАНОВЛЕН",active?"ПИШЕТСЯ":"НЕ ПИШЕТСЯ"));
    setConnected(connected_);
}

void ObdCatalogWidget::setStatistics(quint64 frames, quint64 sent, quint64 responses,
                                     quint64 timeouts, quint64 sequenceGaps,
                                     const QString &healthCounters, const QString &healthDetails,
                                     quint64 parserErrors)
{
    setConnected(connected_);
    statistics_->setText(QStringLiteral("CAN: %1 · TX: %2 · OBD ответов: %3 · тайм-аутов: %4 · seq-пропусков: %5 · %6 · ошибок парсера: %7")
                         .arg(frames).arg(sent).arg(responses).arg(timeouts)
                         .arg(sequenceGaps).arg(healthCounters).arg(parserErrors));
    statistics_->setToolTip(healthDetails);
}

void ObdCatalogWidget::appendEntry(int index, int intervalMs, bool checked)
{
    const auto &entry = entries_[index];
    auto *enabled = new QStandardItem;
    enabled->setData(index, EntryIndexRole);
    const bool periodic = entry.use == ObdUse::PeriodicRead;
    enabled->setCheckable(periodic);
    enabled->setCheckState(checked && periodic ? Qt::Checked : Qt::Unchecked);
    enabled->setEditable(false);
    auto *request = new QStandardItem(entry.requestText());
    request->setEditable(false);
    auto *description = new QStandardItem(entry.name);
    description->setEditable(false);
    if (!entry.described) description->setToolTip("Назначение PID не подтверждено источником; поддержка проверяется на машине.");
    if (entry.use == ObdUse::Command) description->setToolTip("Команда меняет состояние автомобиля и не включается в периодический опрос.");
    auto *interval = new QStandardItem;
    interval->setData(periodic ? qBound(150, intervalMs, 60000) : 0, Qt::EditRole);
    interval->setEditable(periodic);
    if (!periodic) interval->setText(entry.use == ObdUse::Command ? "Команда" : "Разово");
    auto *support = new QStandardItem(entry.service == 1 ? "Не проверено" : "—");
    support->setEditable(false);
    model_->appendRow({enabled, request, description, interval, support});
}

void ObdCatalogWidget::setSupportMap(int basePid, quint32 bitmap)
{
    if (basePid < 0 || basePid > 0xC0 || basePid % 0x20 != 0) return;
    for (int row = 0; row < model_->rowCount(); ++row) {
        const int index = model_->item(row, 0)->data(EntryIndexRole).toInt();
        if (index < 0 || index >= entries_.size()) continue;
        const auto &entry = entries_[index];
        if (entry.service != 1) continue;
        if (entry.parameter == basePid) model_->item(row, 4)->setText("Ответ есть");
        if (entry.parameter > basePid && entry.parameter <= basePid + 32) {
            const int bit = 31 - (entry.parameter - basePid - 1);
            model_->item(row, 4)->setText((bitmap & (quint32(1) << bit)) ? "Да" : "Нет");
        }
    }
}

void ObdCatalogWidget::setRequestConfirmed(const ObdCatalogEntry &entry) {
    for(int row=0;row<model_->rowCount();++row){const int i=model_->item(row,0)->data(EntryIndexRole).toInt();if(i>=0&&i<entries_.size()&&entries_[i].payload()==entry.payload())model_->item(row,4)->setText("Ответ есть");}
}

QVector<ScheduledObdRequest> ObdCatalogWidget::selectedPeriodic() const
{
    QVector<ScheduledObdRequest> selected;
    for (int row = 0; row < model_->rowCount(); ++row) {
        if (model_->item(row, 0)->checkState() != Qt::Checked) continue;
        const int index = model_->item(row, 0)->data(EntryIndexRole).toInt();
        if (index < 0 || index >= entries_.size()) continue;
        selected.append({entries_[index], qBound(150, model_->item(row, 3)->data(Qt::EditRole).toInt(), 60000)});
    }
    return selected;
}

quint32 ObdCatalogWidget::targetCanId() const
{
    if(calibrating_) return 0x7E0;
    return targetCanId_->currentData().toUInt();
}

void ObdCatalogWidget::updateCount()
{
    int selected = 0;
    for (int row = 0; row < model_->rowCount(); ++row)
        if (model_->item(row, 0)->checkState() == Qt::Checked) ++selected;
    count_->setText(QStringLiteral("%1 запросов в каталоге · %2 выбрано для опроса · период 150–60 000 мс")
                    .arg(model_->rowCount()).arg(selected));
    if (startPolling_) startPolling_->setEnabled(connected_ && !polling_ && selected > 0);
}

void ObdCatalogWidget::saveProfile()
{
    const QString path = QFileDialog::getSaveFileName(this, "Сохранить набор OBD-II",
        engineCanDataDirectory() + "/EngineCAN_OBD.json", "EngineCAN OBD profile (*.json)");
    if (path.isEmpty()) return;
    if (!engineCanOutputPath(path)) {
        QMessageBox::warning(this, "EngineCAN", "Сохраняйте файлы только внутри папки EngineCAN.");
        return;
    }
    QJsonArray requests;
    for (const auto &selection : selectedPeriodic()) {
        QJsonObject request{{"service", selection.entry.service},
                            {"parameter", selection.entry.parameter},
                            {"interval_ms", selection.intervalMs}};
        if (!selection.entry.rawPayload.isEmpty())
            request.insert("raw_hex", QString::fromLatin1(selection.entry.rawPayload.toHex().toUpper()));
        requests.append(request);
    }
    QSaveFile file(path);
    const QByteArray data = QJsonDocument(QJsonObject{{"version", 1},
        {"can_id", int(targetCanId())}, {"periodic", requests}}).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        QMessageBox::warning(this, "EngineCAN", "Не удалось сохранить набор запросов.");
    }
}

void ObdCatalogWidget::loadProfile()
{
    const QString path = QFileDialog::getOpenFileName(this, "Загрузить набор OBD-II", {}, "EngineCAN OBD profile (*.json)");
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, "EngineCAN", "Не удалось открыть набор запросов.");
        return;
    }
    constexpr qint64 MaxProfileBytes = 1024 * 1024;
    if (file.size() < 0 || file.size() > MaxProfileBytes) {
        QMessageBox::warning(this, "EngineCAN", "Набор запросов превышает предел 1 МиБ.");
        return;
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(file.read(MaxProfileBytes + 1), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject() || document.object().value("version").toInt() != 1) {
        QMessageBox::warning(this, "EngineCAN", "Неверный формат набора запросов.");
        return;
    }
    const int savedCanId = document.object().value("can_id").toInt(0x7DF);
    const int targetIndex = targetCanId_->findData(quint32(savedCanId));
    if (targetIndex >= 0) targetCanId_->setCurrentIndex(targetIndex);
    const auto requests = document.object().value("periodic").toArray();
    if (requests.size() > 500) {
        QMessageBox::warning(this, "EngineCAN", "В наборе слишком много запросов (предел 500).");
        return;
    }
    for (int row = 0; row < model_->rowCount(); ++row) {
        auto *check = model_->item(row, 0);
        if (check->isCheckable()) check->setCheckState(Qt::Unchecked);
    }
    for (const auto &value : requests) {
        const auto object = value.toObject();
        const int service = object.value("service").toInt(-1);
        const int parameter = object.value("parameter").toInt(-1);
        const int interval = object.value("interval_ms").toInt(1000);
        const QByteArray raw = parseHexRequest(object.value("raw_hex").toString());
        if (object.contains("raw_hex") && raw.isEmpty()) continue;
        if (!raw.isEmpty() && raw != QByteArray::fromHex(object.value("raw_hex").toString().toLatin1())) continue;
        if (!raw.isEmpty()) appendCustomPayload(raw);
        for (int row = 0; row < model_->rowCount(); ++row) {
            const int index = model_->item(row, 0)->data(EntryIndexRole).toInt();
            if (index < 0 || index >= entries_.size()) continue;
            if (entries_[index].rawPayload == raw &&
                entries_[index].service == service && entries_[index].parameter == parameter &&
                entries_[index].use == ObdUse::PeriodicRead) {
                model_->item(row, 0)->setCheckState(Qt::Checked);
                model_->item(row, 3)->setData(qBound(150, interval, 60000), Qt::EditRole);
                break;
            }
        }
    }
    updateCount();
}

void ObdCatalogWidget::addCustomRequest()
{
    const QByteArray payload = parseHexRequest(custom_->text());
    if (payload.isEmpty()) {
        QMessageBox::warning(this, "EngineCAN", "Введите от 1 до 7 байт в hex, например 01 0C.");
        return;
    }
    appendCustomPayload(payload);
    custom_->clear();
    updateCount();
    autoSave();
}

int ObdCatalogWidget::appendCustomPayload(const QByteArray &payload)
{
    for (int i = 0; i < entries_.size(); ++i)
        if (entries_[i].rawPayload == payload) return i;
    ObdCatalogEntry entry;
    entry.service = static_cast<quint8>(payload[0]);
    entry.parameter = payload.size() == 2 ? static_cast<quint8>(payload[1]) : -1;
    const bool permitted = isReadOnlyObdPayload(payload);
    entry.name = QStringLiteral("Пользовательский %1: %2")
                     .arg(permitted ? "запрос чтения" : "неразрешённый запрос (только справка)",
                          QString::fromLatin1(payload.toHex(' ').toUpper()));
    entry.use = permitted ? (entry.service == 0x01 ? ObdUse::PeriodicRead : ObdUse::OneShotRead)
                          : ObdUse::Command;
    entry.described = false;
    entry.rawPayload = payload;
    entries_.append(entry);
    appendEntry(entries_.size() - 1);
    return entries_.size() - 1;
}

int ObdCatalogWidget::minimumGapMs() const { return calibrating_ ? calibrationGap_ : globalGap_->value(); }
void ObdCatalogWidget::calibrationSend() {
    if(!calibrating_)return;
    calibrationClock_.restart();
    calibrationState_->setText(QString("ТЕСТ ИДЁТ · %1 · пауза %2 мс · повтор %3/%4").arg(calibrationEntry_.requestText()).arg(calibrationGap_).arg(calibrationSamples_+1).arg(calRepeats_->value()));
    emit sendOnceRequested(calibrationEntry_);
}
void ObdCatalogWidget::responseOutcome(const ObdCatalogEntry &entry,bool success,int elapsedMs) {
    if(!calibrating_||entry.requestText()!=calibrationEntry_.requestText())return;
    if(!success||elapsedMs>calibrationGap_){finishCalibration();return;}
    if(++calibrationSamples_>=calRepeats_->value()) {
        calibrationSamples_=0;
        if(calibrationGlobal_&&calibrationIndex_+1<calibrationSequence_.size())calibrationEntry_=calibrationSequence_[++calibrationIndex_];
        else {
            calibrationBest_=calibrationGap_;calibrated_[calibrationGlobal_?"__global__":entry.requestText()]=calibrationBest_;autoSave();
            if(calibrationGap_<=calMin_->value()){finishCalibration();return;}
            calibrationGap_=qMax(calMin_->value(),calibrationGap_-calStep_->value());
            if(calibrationGlobal_){calibrationIndex_=0;calibrationEntry_=calibrationSequence_.first();}
        }
    }
    const quint64 generation=calibrationGeneration_;
    QTimer::singleShot(qMax(1,calibrationGap_-int(calibrationClock_.elapsed())),this,[this,generation]{if(calibrating_&&generation==calibrationGeneration_)calibrationSend();});
}
void ObdCatalogWidget::finishCalibration(){calibrating_=false;++calibrationGeneration_;applyCalibration_->setEnabled(calibrationBest_>=150);calibrationState_->setText(calibrationBest_>=150?QString("Тест завершён · проверенный интервал %1 мс · сохранён автоматически. Нажмите «Применить».").arg(calibrationBest_):"Тест завершён: начальный интервал не подтверждён. Настройки не применены.");autoSave();}
void ObdCatalogWidget::stopCalibration(){if(!calibrating_)return;calibrating_=false;++calibrationGeneration_;calibrationState_->setText("Тест остановлен; подтверждённые результаты сохранены");applyCalibration_->setEnabled(calibrationBest_>=150);autoSave();}
void ObdCatalogWidget::autoSave(){
    if(loading_)return;
    QJsonArray requests;
    for(int r=0;r<model_->rowCount();++r){const int i=model_->item(r,0)->data(EntryIndexRole).toInt();requests.append(QJsonObject{{"payload",QString::fromLatin1(entries_[i].payload().toHex())},{"interval",model_->item(r,3)->data(Qt::EditRole).toInt()},{"checked",model_->item(r,0)->checkState()==Qt::Checked},{"custom",!entries_[i].rawPayload.isEmpty()}});}
    QJsonObject results;for(auto it=calibrated_.begin();it!=calibrated_.end();++it)results[it.key()]=it.value();
    QJsonArray cal;for(auto *s:{calStart_,calMin_,calStep_,calRepeats_})cal.append(s->value());
    const auto bytes=QJsonDocument(QJsonObject{{"version",1},{"requests",requests},{"can_id",int(targetCanId_->currentData().toUInt())},{"gap",globalGap_->value()},{"calibration",cal},{"tested_intervals",results}}).toJson();
    QSaveFile f(engineCanDataDirectory()+"/obd-session.json");if(!f.open(QIODevice::WriteOnly)||f.write(bytes)!=bytes.size()||!f.commit())activity_->setText("Ошибка сохранения OBD: "+f.errorString());
}
void ObdCatalogWidget::autoLoad(){
    QFile f(engineCanDataDirectory()+"/obd-session.json");if(!f.exists())return;if(!f.open(QIODevice::ReadOnly)||f.size()>1024*1024){activity_->setText("Не удалось прочитать obd-session.json");return;}QJsonParseError err;auto doc=QJsonDocument::fromJson(f.readAll(),&err);if(err.error!=QJsonParseError::NoError||doc.object()["version"].toInt()!=1){activity_->setText("Повреждён obd-session.json; настройки не восстановлены");return;}
    loading_=true;const auto o=doc.object();const auto array=o["requests"].toArray();int count=0;
    for(auto v:array){if(++count>1000)break;auto e=v.toObject();QByteArray p=parseHexRequest(e["payload"].toString());if(p.isEmpty())continue;if(e["custom"].toBool())appendCustomPayload(p);for(int r=0;r<model_->rowCount();++r){const int i=model_->item(r,0)->data(EntryIndexRole).toInt();if(entries_[i].payload()!=p)continue;if(entries_[i].use==ObdUse::PeriodicRead){model_->item(r,3)->setData(qBound(150,e["interval"].toInt(1000),60000),Qt::EditRole);model_->item(r,0)->setCheckState(e["checked"].toBool()?Qt::Checked:Qt::Unchecked);}break;}}
    globalGap_->setValue(o["gap"].toInt(1000));const int idx=targetCanId_->findData(quint32(o["can_id"].toInt(0x7df)));if(idx>=0)targetCanId_->setCurrentIndex(idx);int i=0;const auto cal=o["calibration"].toArray();for(auto *s:{calStart_,calMin_,calStep_,calRepeats_}){if(i<cal.size())s->setValue(cal[i].toInt());++i;}auto tested=o["tested_intervals"].toObject();for(auto it=tested.begin();it!=tested.end();++it)if(it.value().toInt()>=150&&it.value().toInt()<=60000)calibrated_[it.key()]=it.value().toInt();loading_=false;
}
