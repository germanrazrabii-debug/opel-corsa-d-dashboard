#include "mainwindow.h"
#include "ui_mainwindow.h"
#include "obdcatalogwidget.h"
#include "canlogreader.h"
#include "projectpaths.h"
#include "diagnosticlog.h"
#include "workbench.h"
#include "monotonicclock.h"
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QSettings>

namespace {
class LiveFilter final:public QSortFilterProxyModel {
public:
    int bus=-1;QString text;
    using QSortFilterProxyModel::QSortFilterProxyModel;
    void refresh(){beginFilterChange();endFilterChange(Direction::Rows);}
    bool filterAcceptsRow(int r,const QModelIndex &p)const override {
        if(bus>=0&&sourceModel()->index(r,1,p).data(Qt::UserRole).toInt()!=bus)return false;
        return text.isEmpty()||sourceModel()->index(r,2,p).data().toString().contains(text,Qt::CaseInsensitive)||sourceModel()->index(r,4,p).data().toString().contains(text,Qt::CaseInsensitive);
    }
};
class FrameFlash final:public QStyledItemDelegate {
public:
    QElapsedTimer clock;
    explicit FrameFlash(QObject *p):QStyledItemDelegate(p){clock.start();}
    void paint(QPainter *p,const QStyleOptionViewItem &option,const QModelIndex &index)const override {
        auto opt=option;initStyleOption(&opt,index);
        const qint64 age=QDateTime::currentMSecsSinceEpoch()-index.siblingAtColumn(0).data(Qt::UserRole+1).toLongLong();
        if(age>=0&&age<900){const int bus=index.siblingAtColumn(1).data(Qt::UserRole).toInt();QColor c=bus==0?QColor("#53e49b"):bus==1?QColor("#f06a79"):bus==2?QColor("#efd165"):QColor::fromHsv((bus*137)%360,150,240);const int strength=index.siblingAtColumn(0).data(Qt::UserRole+2).toInt();c.setAlpha(qMax(0,int(strength*(1.0-age/900.0))));opt.backgroundBrush=c;}
        const auto *widget=opt.widget;
        auto *style=widget?widget->style():QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem,&opt,p,widget);
    }
};
}

#include <QHeaderView>
#include <QEvent>
#include <QMouseEvent>
#include <QIcon>
#include <QStandardItemModel>
#include <QWindow>
#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QMenu>
#include <QDateTime>
#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QSerialPortInfo>
#include <QTimer>
#include <QDialog>
#include <QDialogButtonBox>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QComboBox>
#include <QRadioButton>
#include <QLineEdit>
#include <QSpinBox>
#include <QFile>
#include <QPainter>
#include <QPixmap>
#include <QFutureWatcher>
#include <QtConcurrent>
#include <QJsonArray>
#include <QDesktopServices>
#include <QUrl>

#include <cstring>
#include <array>
#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#include <windowsx.h>

namespace {
struct AccentPolicy {
    int state;
    int flags;
    unsigned int gradientColor;
    int animationId;
};

struct WindowCompositionAttributeData {
    int attribute;
    void *data;
    size_t size;
};

void enableAcrylic(HWND window)
{
    const auto user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) {
        return;
    }
    // This Windows 10 compositor entry point is loaded at runtime so unsupported systems can fall back.
    const auto procedure = GetProcAddress(user32, "SetWindowCompositionAttribute");
    using SetComposition = BOOL (WINAPI *)(HWND, WindowCompositionAttributeData *);
    static_assert(sizeof(procedure) == sizeof(SetComposition));
    SetComposition setComposition = nullptr;
    std::memcpy(&setComposition, &procedure, sizeof(setComposition));
    if (!setComposition) {
        return;
    }

    // Windows 10 acrylic. The high byte controls tint opacity; the lower bytes are BGR.
    AccentPolicy accent{4, 0, 0x482C2822, 0};
    WindowCompositionAttributeData data{19, &accent, sizeof(accent)};
    setComposition(window, &data);
}
}
#endif

namespace {
class DragTitleBar final : public QFrame {
public:
    explicit DragTitleBar(QWidget *parent = nullptr) : QFrame(parent) {
        setObjectName("dragTitleBar");
        setFixedHeight(39);
        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(13, 0, 5, 0);
        row->setSpacing(5);
        auto *icon = new QLabel(this);
        icon->setPixmap(QIcon(":/icons/enginecan.svg").pixmap(18, 18));
        icon->setAttribute(Qt::WA_TransparentForMouseEvents);
        row->addWidget(icon);
        auto *title = new QLabel("ENGINECAN  /  CAN SIGNAL WORKSPACE", this);
        title->setObjectName("dragTitle");
        title->setAttribute(Qt::WA_TransparentForMouseEvents);
        row->addWidget(title);
        row->addSpacing(18);
        file = menuButton("Файл");
        connection = menuButton("Подключение");
        row->addWidget(file);
        row->addWidget(connection);
        row->addStretch();
        auto *hint = new QLabel("⠿  ПЕРЕТАЩИТЕ ОКНО", this);
        hint->setObjectName("dragHint");
        hint->setAttribute(Qt::WA_TransparentForMouseEvents);
        row->addWidget(hint);
        row->addSpacing(13);
        minimize = control("−", "Свернуть", "titleMinimize");
        maximize = control("□", "Развернуть", "titleMaximize");
        close = control("×", "Закрыть", "titleClose");
        row->addWidget(minimize);
        row->addWidget(maximize);
        row->addWidget(close);
    }

    QToolButton *file = nullptr;
    QToolButton *connection = nullptr;
    QToolButton *minimize = nullptr;
    QToolButton *maximize = nullptr;
    QToolButton *close = nullptr;

protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            dragOffset = event->globalPosition().toPoint() - window()->frameGeometry().topLeft();
            if (window()->windowHandle() && window()->windowHandle()->startSystemMove()) {
                event->accept();
                return;
            }
            dragging = true;
            grabMouse();
            event->accept();
            return;
        }
        QFrame::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (dragging) {
            window()->move(event->globalPosition().toPoint() - dragOffset);
            event->accept();
            return;
        }
        QFrame::mouseMoveEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (dragging) {
            dragging = false;
            releaseMouse();
        }
        QFrame::mouseReleaseEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            window()->isMaximized() ? window()->showNormal() : window()->showMaximized();
            event->accept();
            return;
        }
        QFrame::mouseDoubleClickEvent(event);
    }

private:
    QToolButton *menuButton(const QString &label) {
        auto *button = new QToolButton(this);
        button->setText(label);
        button->setObjectName("titleMenu");
        button->setPopupMode(QToolButton::InstantPopup);
        return button;
    }
    QToolButton *control(const QString &label, const QString &tip, const char *name) {
        auto *button = new QToolButton(this);
        button->setText(label);
        button->setToolTip(tip);
        button->setObjectName(name);
        button->setFixedSize(31, 29);
        return button;
    }
    QPoint dragOffset;
    bool dragging = false;
};
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    // Let Qt clear the backing store: translucent tab pages otherwise retain pixels from the previous page.
    ui->setupUi(this);
    setWindowIcon(QIcon(":/icons/enginecan.svg"));
    ui->menubar->hide();
    ui->rootLayout->setContentsMargins(8, 0, 8, 8);
    auto *titleBar = new DragTitleBar(ui->centralwidget);
    ui->rootLayout->insertWidget(0, titleBar);
    titleBar->file->setMenu(ui->fileMenu);
    titleBar->connection->setMenu(ui->connectionMenu);
    ui->minimizeButton->hide();
    ui->maximizeButton->hide();
    ui->closeButton->hide();
    connect(titleBar->minimize, &QToolButton::clicked, this, &QWidget::showMinimized);
    connect(titleBar->maximize, &QToolButton::clicked, this, [this] {
        isMaximized() ? showNormal() : showMaximized();
    });
    connect(titleBar->close, &QToolButton::clicked, this, &QWidget::close);

    const auto setIcon = [](QPushButton *button, const QString &name) {
        button->setIcon(QIcon(QStringLiteral(":/icons/%1.svg").arg(name)));
        button->setIconSize(QSize(18, 18));
    };
    setIcon(ui->connectButton, "plug");
    setIcon(ui->openLogButton, "folder");
    setIcon(ui->captureBaselineButton, "layers");
    setIcon(ui->captureActionButton, "record");
    setIcon(ui->stopCaptureButton, "stop");
    setIcon(ui->refineButton, "filter");
    setIcon(ui->newSearchButton, "reset");
    setIcon(ui->exportLogButton, "download");
    setIcon(ui->saveSignalButton, "bookmark");
    setIcon(ui->searchNumericButton, "search");
    ui->workspaceTabs->setTabIcon(0, QIcon(":/icons/search.svg"));
    ui->workspaceTabs->setTabIcon(1, QIcon(":/icons/table.svg"));
    ui->workspaceTabs->setTabIcon(2, QIcon(":/icons/chart.svg"));
    ui->rightTabs->setTabIcon(0, QIcon(":/icons/sliders.svg"));
    ui->rightTabs->setTabIcon(1, QIcon(":/icons/info.svg"));
    obdCatalog_ = new ObdCatalogWidget(ui->workspaceTabs);
    ui->workspaceTabs->addTab(obdCatalog_, QIcon(":/icons/search.svg"), "OBD-II");
    captureDurationSpin_ = new QSpinBox(ui->sidebar);
    captureDurationSpin_->setRange(0, 600);
    captureDurationSpin_->setSuffix(" с");
    captureDurationSpin_->setSpecialValueText("Вручную");
    captureDurationSpin_->setToolTip("0 — остановить кнопкой; 1–600 — остановить автоматически");
    ui->actionLayout->insertWidget(2, captureDurationSpin_);

    ui->header->installEventFilter(this);
    ui->brand->installEventFilter(this);
    ui->eyebrow->installEventFilter(this);
    connect(ui->minimizeButton, &QPushButton::clicked, this, &QWidget::showMinimized);
    connect(ui->maximizeButton, &QPushButton::clicked, this, [this] {
        isMaximized() ? showNormal() : showMaximized();
    });
    connect(ui->closeButton, &QPushButton::clicked, this, &QWidget::close);

#ifdef Q_OS_WIN
    enableAcrylic(reinterpret_cast<HWND>(winId()));
#endif

    framesModel_ = new QStandardItemModel(this);
    framesModel_->setHorizontalHeaderLabels({"Время", "Шина", "CAN ID", "DLC", "Данные", "Δ"});
    ui->table_can_data->setModel(framesModel_);
    ui->table_can_data->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    ui->table_can_data->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    ui->table_can_data->setColumnWidth(0, 135);
    ui->table_can_data->setColumnWidth(1, 70);
    ui->table_can_data->setColumnWidth(2, 90);
    ui->table_can_data->setColumnWidth(3, 55);
    ui->table_can_data->setColumnWidth(5, 65);
    ui->table_can_data->verticalHeader()->hide();
    ui->liveBusCombo->addItems({"CAN0", "CAN1", "CAN2"});
    ui->minValueSpin->setRange(-2147483648.0, 4294967295.0);
    ui->maxValueSpin->setRange(-2147483648.0, 4294967295.0);
    ui->footerHint->setText("Поиск анализирует принятые кадры. Опрос OBD-II и запись полного лога запускаются на вкладке OBD-II.");

    candidatesModel_ = new QStandardItemModel(this);
    candidatesModel_->setHorizontalHeaderLabels({"Ранг", "CAN ID", "Биты", "Фон", "Действие", "Совпадение"});
    ui->candidateTable->setModel(candidatesModel_);
    ui->candidateTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    ui->candidateTable->verticalHeader()->hide();

    numericModel_ = new QStandardItemModel(this);
    numericModel_->setHorizontalHeaderLabels({"CAN ID", "Смещение", "Длина", "Порядок", "Мин", "Макс"});
    ui->numericResultsTable->setModel(numericModel_);
    ui->numericResultsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    ui->numericResultsTable->verticalHeader()->hide();

    ui->statusbar->showMessage("CAN не подключён  •  запись не открыта");

    clock_.start();
    link_ = new UsbV2Link(this);
    linkB_ = new UsbV2Link(this, 2);
    network_ = new GvretLink(this);
    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(25);
    viewTimer_ = new QTimer(this);
    viewTimer_->setInterval(250);
    viewTimer_->start();
    diagnosticTimer_ = new QTimer(this);
    diagnosticTimer_->setInterval(5000);
    connect(diagnosticTimer_, &QTimer::timeout, this, [this] {
        QJsonArray buses;
        for (int bus = 0; bus < 3; ++bus) {
            const auto &h = healthCounters_[bus];
            QJsonObject item{{"bus", bus}, {"health_seen", h.seen},
                             {"state_flags", int(h.stateFlags)}, {"overflow", qint64(h.overflow)},
                             {"raw_drops", qint64(h.raw)}, {"transport_drops", qint64(h.transport)},
                             {"parser_errors", qint64(h.parserErrors)}, {"bus_off", qint64(h.busOff)},
                             {"uart_drops", qint64(h.uartDrops)},
                             {"uart_write_failures", qint64(h.uartWriteFailures)}};
            QJsonArray healthFields;
            for (quint32 field : h.fields) healthFields.append(qint64(field));
            item.insert("health_fields", healthFields);
            buses.append(item);
        }
        DiagnosticLog::instance().write("telemetry", "snapshot", {
            {"frames_rx", QString::number(framesReceived_)},
            {"recorded_frames", QString::number(recorder_.frameCount())},
            {"tx_sent", QString::number(txSent_)},
            {"obd_responses", QString::number(obdResponses_)},
            {"obd_timeouts", QString::number(obdTimeouts_)},
            {"usb_a_ready", link_->isReady()}, {"usb_b_ready", linkB_->isReady()},
            {"usb_a_tx_available", link_->canTransmit()}, {"gvret_ready", network_->isReady()},
            {"usb_a_parser_errors", QString::number(link_->parserErrors())},
            {"usb_b_parser_errors", QString::number(linkB_->parserErrors())},
            {"gvret_parser_errors", QString::number(network_->parserErrors())},
            {"usb_a_sequence_gaps", QString::number(link_->sequenceGaps())},
            {"usb_b_sequence_gaps", QString::number(linkB_->sequenceGaps())},
            {"recording", recorder_.isRecording()}, {"buses", buses}
        });
        const QString diagnosticError = DiagnosticLog::instance().error();
        if (!diagnosticError.isEmpty())
            ui->statusbar->showMessage("Ошибка журнала диагностики: " + diagnosticError, 5000);
    });
    diagnosticTimer_->start();
    connect(ui->connectButton, &QPushButton::clicked, this, &MainWindow::connectCan);
    connect(link_, &UsbV2Link::readyChanged, this, [this](bool ready) {
        DiagnosticLog::instance().write("usb", "ready", {{"role", "A"},
            {"port", link_->portName()}, {"ready", ready}});
        if (!ready) {
            healthCounters_[0].seen = false;
            stopPolling();
            discoveryNextPid_ = -1;
            pending_.clear();
            flowControlFor_.clear();
            activeCorrelation_ = 0;
        }
        updateConnectionState();
    });
    connect(linkB_, &UsbV2Link::readyChanged, this, [this](bool ready) {
        DiagnosticLog::instance().write("usb", "ready", {{"role", "B"},
            {"port", linkB_->portName()}, {"ready", ready}});
        if (!ready) { healthCounters_[1].seen = false; healthCounters_[2].seen = false; }
        updateConnectionState();
    });
    connect(linkB_, &UsbV2Link::busAvailabilityChanged, this, &MainWindow::updateConnectionState);
    connect(link_, &UsbV2Link::txAvailabilityChanged, this, [this](bool available) {
        DiagnosticLog::instance().write("usb", "tx_availability", {{"available", available},
            {"port", link_->portName()}});
        if (!available && !networkMode_) {
            stopPolling();
            discoveryNextPid_ = -1;
            // A stale HEALTH closes the gate for new TX; the old TX_RESULT may still arrive.
        }
        updateConnectionState();
    });
    connect(network_, &GvretLink::readyChanged, this, [this](bool ready) {
        DiagnosticLog::instance().write("gvret", "ready", {{"ready", ready}});
        if (!ready && networkMode_) {
            stopPolling();
            discoveryNextPid_ = -1;
            pending_.clear();
            activeCorrelation_ = 0;
        }
        updateConnectionState();
    });
    connect(link_, &UsbV2Link::canFrameReceived, this, &MainWindow::handleFrame);
    connect(linkB_, &UsbV2Link::canFrameReceived, this, &MainWindow::handleFrame);
    connect(network_, &GvretLink::canFrameReceived, this, &MainWindow::handleFrame);
    connect(network_, &GvretLink::capabilitiesChanged, this, &MainWindow::updateConnectionState);
    connect(network_, &GvretLink::txResultReceived, this, &MainWindow::handleTxResult);
    connect(link_, &UsbV2Link::txResultReceived, this, &MainWindow::handleTxResult);
    connect(link_, &UsbV2Link::healthReceived, this, [this](quint32 overflow, quint32 raw, quint32 transport) {
        healthCounters_[0] = HealthCounters{};
        healthCounters_[0].seen = true;
        healthCounters_[0].overflow = overflow;
        healthCounters_[0].raw = raw;
        healthCounters_[0].transport = transport;
    });
    connect(linkB_, &UsbV2Link::busHealthReceived, this,
            [this](quint8 bus, quint32 overflow, quint32 raw, quint32 transport) {
        if (bus > 0 && bus < 3) {
            auto &health = healthCounters_[bus];
            health = HealthCounters{};
            health.seen = true;
            health.overflow = overflow;
            health.raw = raw;
            health.transport = transport;
        }
        updateConnectionState();
    });
    const auto diagnostics = [this](quint8 bus, quint32 parserErrors, quint32 busOff,
                                    bool extended, quint32 uartDrops, quint32 writeFailures) {
        if (bus > 2) return;
        auto &health = healthCounters_[bus];
        health.parserErrors = parserErrors;
        health.busOff = busOff;
        health.extended = extended;
        health.uartDrops = uartDrops;
        health.uartWriteFailures = writeFailures;
    };
    connect(link_, &UsbV2Link::healthDiagnosticsReceived, this, diagnostics);
    connect(linkB_, &UsbV2Link::healthDiagnosticsReceived, this, diagnostics);
    const auto fieldsReceived = [this](quint8 bus, quint8 flags, const QVector<quint32> &fields) {
        if (bus > 2) return;
        healthCounters_[bus].stateFlags = flags;
        healthCounters_[bus].fields = fields;
    };
    connect(link_, &UsbV2Link::healthFieldsReceived, this, fieldsReceived);
    connect(linkB_, &UsbV2Link::healthFieldsReceived, this, fieldsReceived);
    const auto logHello = [](quint8 role, quint64 boot) {
        DiagnosticLog::instance().write("usb", "hello", {
            {"role", role == 1 ? "A" : "B"}, {"boot_epoch", QString::number(boot)} });
    };
    connect(link_, &UsbV2Link::helloReceived, this, logHello);
    connect(linkB_, &UsbV2Link::helloReceived, this, logHello);
    for (auto *usb : {link_, linkB_}) {
        connect(usb, &UsbV2Link::sessionEnding, this, [usb](quint64 gaps, quint64 errors) {
            DiagnosticLog::instance().write("usb", "session_end", {
                {"role", usb->role() == 1 ? "A" : "B"}, {"port", usb->portName()},
                {"sequence_gaps", QString::number(gaps)}, {"parser_errors", QString::number(errors)}});
        });
    }
    connect(link_, &UsbV2Link::lifecycleReceived, this, [](quint8 code, quint8 flags) {
        DiagnosticLog::instance().write("usb", "lifecycle", {
            {"role", "A"}, {"code", int(code)}, {"flags", int(flags)}});
    });
    connect(link_, &UsbV2Link::busAvailabilityChanged, this, [](quint8 bus, bool healthy) {
        DiagnosticLog::instance().write("usb", "bus_availability", {
            {"role", "A"}, {"bus", int(bus)}, {"healthy", healthy}});
    });
    connect(linkB_, &UsbV2Link::busAvailabilityChanged, this, [](quint8 bus, bool healthy) {
        DiagnosticLog::instance().write("usb", "bus_availability", {
            {"role", "B"}, {"bus", int(bus)}, {"healthy", healthy}});
    });
    connect(link_, &UsbV2Link::errorOccurred, this, [this](const QString &message) {
        DiagnosticLog::instance().write("usb", "error", {{"role", "A"},
            {"port", link_->portName()}, {"message", message}}, "error");
        ui->statusbar->showMessage(message, 10000);
    });
    connect(linkB_, &UsbV2Link::errorOccurred, this, [this](const QString &message) {
        DiagnosticLog::instance().write("usb", "error", {{"role", "B"},
            {"port", linkB_->portName()}, {"message", message}}, "error");
        ui->statusbar->showMessage("ESP32-B: " + message, 10000);
    });
    connect(network_, &GvretLink::errorOccurred, this, [this](const QString &message) {
        DiagnosticLog::instance().write("gvret", "error", {{"message", message}}, "error");
        ui->statusbar->showMessage("GVRET: " + message, 10000);
    });
    auto *diagnosticAction = ui->fileMenu->addAction("Открыть папку диагностики");
    connect(diagnosticAction, &QAction::triggered, this, [this] {
        const QString path = QFileInfo(DiagnosticLog::instance().path()).absolutePath();
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
            QMessageBox::warning(this, "EngineCAN", "Не удалось открыть папку: " + path);
    });
    connect(obdCatalog_, &ObdCatalogWidget::startPollingRequested, this, &MainWindow::startPolling);
    connect(obdCatalog_, &ObdCatalogWidget::stopPollingRequested, this, &MainWindow::stopPolling);
    connect(obdCatalog_, &ObdCatalogWidget::startRecordingRequested, this, &MainWindow::startRecording);
    connect(obdCatalog_, &ObdCatalogWidget::stopRecordingRequested, this, &MainWindow::stopRecording);
    connect(obdCatalog_, &ObdCatalogWidget::sendOnceRequested, this, &MainWindow::sendOnce);
    connect(obdCatalog_, &ObdCatalogWidget::discoverRequested, this, &MainWindow::startDiscovery);
    connect(pollTimer_, &QTimer::timeout, this, &MainWindow::pollTick);
    connect(viewTimer_, &QTimer::timeout, this, &MainWindow::refreshView);
    connect(ui->openLogButton, &QPushButton::clicked, this, &MainWindow::openLog);
    connect(ui->exportLogButton, &QPushButton::clicked, this, &MainWindow::exportLog);
    connect(ui->openLogAction, &QAction::triggered, this, &MainWindow::openLog);
    connect(ui->exportLogAction, &QAction::triggered, this, &MainWindow::exportLog);
    connect(ui->connectAction, &QAction::triggered, this, &MainWindow::connectCan);
    connect(ui->disconnectAction, &QAction::triggered, this, &MainWindow::disconnectCan);
    connect(ui->captureBaselineButton, &QPushButton::clicked, this, [this] { beginCapture(true); });
    connect(ui->captureActionButton, &QPushButton::clicked, this, [this] { beginCapture(false); });
    connect(ui->stopCaptureButton, &QPushButton::clicked, this, &MainWindow::endCapture);
    connect(ui->refineButton, &QPushButton::clicked, this, &MainWindow::updateCandidates);
    connect(ui->newSearchButton, &QPushButton::clicked, this, [this] {
        capturePhase_ = CapturePhase::None;
        baselineFrames_.clear(); actionFrames_.clear(); refinedCandidates_.clear(); refinementInitialized_ = false;
        candidatesModel_->removeRows(0, candidatesModel_->rowCount());
        ui->baselineFrameCountLabel->setText("0");
        ui->actionFrameCountLabel->setText("0");
        ui->candidateCountLabel->setText("0 кандидатов");
        ui->baselineStatusLabel->setText("Фон ещё не записан");
    });
    connect(ui->searchNumericButton, &QPushButton::clicked, this, &MainWindow::searchNumeric);
    connect(ui->candidateFilterEdit, &QLineEdit::textChanged, this, &MainWindow::updateCandidates);
    connect(ui->candidateTypeCombo, &QComboBox::currentIndexChanged, this, &MainWindow::updateCandidates);
    connect(ui->candidateTable->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &MainWindow::updateSelectedCandidate);
    connect(ui->saveSignalButton, &QPushButton::clicked, this, &MainWindow::saveSignal);
    setupWorkbench();
}

MainWindow::~MainWindow()
{
    shuttingDown_ = true;
    diagnosticTimer_->stop();
    viewTimer_->stop();
    disconnectCan();
    delete ui;
}

void MainWindow::connectCan()
{
    if (link_->isOpen() || linkB_->isOpen() || network_->isOpen()) { disconnectCan(); return; }
    QStringList ports;
    QJsonArray portInventory;
    for (const auto &info : QSerialPortInfo::availablePorts()) {
        ports << info.portName();
        QJsonObject item{{"port", info.portName()}, {"description", info.description()},
                         {"manufacturer", info.manufacturer()},
                         {"serial_number", info.serialNumber()},
                         {"system_location", info.systemLocation()}};
        if (info.hasVendorIdentifier()) item.insert("vid", int(info.vendorIdentifier()));
        if (info.hasProductIdentifier()) item.insert("pid", int(info.productIdentifier()));
        portInventory.append(item);
    }
    DiagnosticLog::instance().write("connection", "port_inventory", {{"ports", portInventory}});
    QDialog dialog(this);
    QSettings connectionSettings(engineCanDataDirectory()+"/EngineCAN_connection.ini",QSettings::IniFormat);
    dialog.setWindowTitle("Подключение CAN");
    auto *layout = new QVBoxLayout(&dialog);
    auto *usb = new QRadioButton("USB Protocol V2 · ESP32-A / ESP32-B", &dialog);
    auto *gvret = new QRadioButton("GVRET по TCP · внешний совместимый мост", &dialog);
    usb->setChecked(true);
    if(connectionSettings.value("gvret",true).toBool())gvret->setChecked(true);
    layout->addWidget(usb);
    auto *form = new QFormLayout;
    auto *a = new QComboBox(&dialog);
    auto *b = new QComboBox(&dialog);
    a->addItem("Не подключать"); b->addItem("Не подключать");
    a->addItems(ports); b->addItems(ports);
    if (!ports.isEmpty()) a->setCurrentIndex(1);
    form->addRow("ESP32-A · CAN0, 500 kbit/s", a);
    form->addRow("ESP32-B · CAN1/2", b);
    layout->addLayout(form);
    layout->addWidget(gvret);
    auto *networkForm = new QFormLayout;
    auto *host = new QLineEdit(connectionSettings.value("host","127.0.0.1").toString(), &dialog);
    auto *port = new QSpinBox(&dialog); port->setRange(1, 65535); port->setValue(connectionSettings.value("port",23).toInt());
    networkForm->addRow("Хост", host); networkForm->addRow("TCP порт", port);
    layout->addLayout(networkForm);
    auto *note = new QLabel("Если приборка Corsa уже читает COM, подключайтесь к её GVRET: 127.0.0.1:23. Передача требует CTX1; старый GVRET остаётся только для чтения. Прямой USB требует свободных COM-портов.", &dialog);
    note->setWordWrap(true); layout->addWidget(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        DiagnosticLog::instance().write("connection", "cancelled");
        return;
    }
    networkMode_ = gvret->isChecked();
    if(workbench_)workbench_->clearInput();
    connectionSettings.setValue("gvret",networkMode_);connectionSettings.setValue("host",host->text().trimmed());connectionSettings.setValue("port",port->value());connectionSettings.sync();
    if (networkMode_) {
        DiagnosticLog::instance().write("connection", "gvret_connect", {
            {"host", host->text().trimmed()}, {"port", port->value()}});
        network_->open(host->text().trimmed(), quint16(port->value()));
        ui->statusbar->showMessage("Подключаемся к GVRET TCP…");
    } else {
        const QString portA = a->currentIndex() > 0 ? a->currentText() : QString();
        const QString portB = b->currentIndex() > 0 ? b->currentText() : QString();
        if (portA.isEmpty() && portB.isEmpty()) {
            DiagnosticLog::instance().write("connection", "invalid_selection", {{"reason", "no_port"}}, "warning");
            QMessageBox::warning(this, "EngineCAN", "Выберите хотя бы один COM-порт."); return;
        }
        if (!portA.isEmpty() && portA == portB) {
            DiagnosticLog::instance().write("connection", "invalid_selection", {{"reason", "same_port"},
                {"port", portA}}, "warning");
            QMessageBox::warning(this, "EngineCAN", "Для A и B нужны разные COM-порты."); return;
        }
        DiagnosticLog::instance().write("connection", "usb_connect", {{"port_a", portA}, {"port_b", portB},
            {"baud", 1000000}});
        if (!portA.isEmpty()) DiagnosticLog::instance().write("connection", "usb_open_result", {
            {"role", "A"}, {"port", portA}, {"opened", link_->open(portA)}});
        if (!portB.isEmpty()) DiagnosticLog::instance().write("connection", "usb_open_result", {
            {"role", "B"}, {"port", portB}, {"opened", linkB_->open(portB)}});
        ui->statusbar->showMessage("COM открыт; ожидаем HELLO от ESP32…");
    }
    updateConnectionState();
}

void MainWindow::disconnectCan()
{
    if(workbench_)workbench_->abort("CAN отключён; все операции остановлены");
    obdCatalog_->stopCalibration();
    rawPending_.clear();
    DiagnosticLog::instance().write("connection", "disconnect", {
        {"port_a", link_->portName()}, {"port_b", linkB_->portName()}, {"gvret", networkMode_}});
    stopPolling();
    discoveryNextPid_ = -1;
    if (recorder_.isRecording()) stopRecording();
    link_->close(); linkB_->close(); network_->close();
    pending_.clear();
    flowControlFor_.clear();
    activeCorrelation_ = 0;
    networkMode_ = false;
    updateConnectionState();
}

bool MainWindow::canTransmit() const
{
    return networkMode_ ? network_->canTransmit(0) : link_->canTransmit();
}

void MainWindow::updateConnectionState()
{
    if(networkMode_&&!network_->canTransmit(0)){stopPolling();obdCatalog_->stopCalibration();}
    const bool a = link_->isReady();
    const bool b = linkB_->isReady();
    const bool net = network_->isReady();
    if (!a && !b && !net && recorder_.isRecording()) stopRecording();
    obdCatalog_->setConnected(canTransmit());
    obdCatalog_->setRecordingAvailable(a || b || net);
    QStringList active;
    if (a) active << (link_->busHealthy(0) ? "A: CAN0 (HEALTH: исправен по сообщению)" :
                     "A: CAN0 (состояние неизвестно)");
    if (b) {
        QStringList buses;
        buses << (linkB_->busHealthy(1) ? "CAN1 (HEALTH: исправен по сообщению)" : "CAN1: состояние неизвестно");
        buses << (linkB_->busHealthy(2) ? "CAN2 (HEALTH: исправен по сообщению)" : "CAN2: состояние неизвестно");
        active << (buses.isEmpty() ? "B: HEALTH отсутствует" : "B: " + buses.join("/"));
    }
    if (net) active << (network_->correlated()?QString("GVRET CTX1 · TX mask 0x%1 · готовность %2/%3/%4").arg(network_->txMask(),0,16).arg(network_->readiness(0)).arg(network_->readiness(1)).arg(network_->readiness(2)):"GVRET · только приём / ожидание CTX1");
    if (a && !networkMode_ && !link_->canTransmit()) active << "A: TX заблокирован (HEALTH)";
    ui->stateBadge->setText(active.isEmpty() ? "●  Нет подключения" : "●  " + active.join(" · "));
    ui->connectButton->setText(link_->isOpen() || linkB_->isOpen() || network_->isOpen() ?
                                "Отключить CAN" : "Подключить CAN");
}

void MainWindow::startPolling()
{
    if(workbench_&&workbench_->busy())return;
    obdCatalog_->stopCalibration();
    if (!canTransmit()) {
        DiagnosticLog::instance().write("obd", "poll_blocked", {{"reason", "tx_unavailable"}}, "warning");
        return;
    }
    discoveryNextPid_ = -1;
    const auto selected = obdCatalog_->selectedPeriodic();
    if (selected.isEmpty()) {
        DiagnosticLog::instance().write("obd", "poll_blocked", {{"reason", "no_requests"}}, "warning");
        return;
    }
    pollItems_.clear();
    nextPollIndex_ = 0;
    const qint64 now = clock_.elapsed();
    for (const auto &request : selected) pollItems_.append({request, now});
    DiagnosticLog::instance().write("obd", "poll_start", {{"request_count", pollItems_.size()}});
    pollTimer_->start();
    obdCatalog_->setPolling(true);
    double requestedPerSecond = 0.0;
    for (const auto &request : selected) requestedPerSecond += 1000.0 / request.intervalMs;
    ui->statusbar->showMessage(requestedPerSecond > 1000.0/obdCatalog_->minimumGapMs() ?
        QStringLiteral("Опрос %1 PID: запрошено %2/с; общая пауза и ожидание ответа ограничивают фактическую частоту")
            .arg(pollItems_.size()).arg(requestedPerSecond, 0, 'f', 1) :
        QStringLiteral("Опрос OBD-II запущен: %1 запросов").arg(pollItems_.size()), 12000);
}

void MainWindow::startDiscovery()
{
    if(workbench_&&workbench_->busy())return;
    obdCatalog_->stopCalibration();
    if (!canTransmit()) return;
    DiagnosticLog::instance().write("obd", "discovery_start");
    stopPolling();
    discoveryActive_ = true;
    discoveryNextPid_ = 0;
    ui->statusbar->showMessage("Проверяем карты поддерживаемых PID с 01 00");
}

void MainWindow::stopPolling()
{
    discoveryActive_ = false;
    discoveryNextPid_ = -1;
    if (pollTimer_->isActive()) DiagnosticLog::instance().write("obd", "poll_stop");
    pollTimer_->stop();
    pollItems_.clear();
    obdCatalog_->setPolling(false);
}

void MainWindow::pollTick()
{
    const qint64 now = clock_.elapsed();
    if (activeCorrelation_) return;
    if (!canTransmit() || now - lastTxMs_ < obdCatalog_->minimumGapMs() || (workbench_&&workbench_->busy())) return;
    for (int step = 0; step < pollItems_.size(); ++step) {
        const int index = (nextPollIndex_ + step) % pollItems_.size();
        auto &item = pollItems_[index];
        if (now < item.nextDueMs) continue;
        sendOnce(item.request.entry);
        item.nextDueMs = now + item.request.intervalMs;
        nextPollIndex_ = (index + 1) % pollItems_.size();
        break;
    }
}

void MainWindow::sendOnce(const ObdCatalogEntry &entry)
{
    if (!canTransmit() || activeCorrelation_ || clock_.elapsed() - lastTxMs_ < obdCatalog_->minimumGapMs() || (workbench_&&workbench_->busy())) {
        DiagnosticLog::instance().write("obd", "request_blocked", {{"request", entry.requestText()},
            {"reason", "tx_unavailable_or_busy"}}, "warning");
        ui->statusbar->showMessage("Ожидаем ответ на предыдущий запрос", 3000);
        if(obdCatalog_->calibrating())obdCatalog_->stopCalibration();
        return;
    }
    const QByteArray payload = entry.payload();
    if (entry.use == ObdUse::Command || !isReadOnlyObdPayload(payload)) {
        DiagnosticLog::instance().write("obd", "request_blocked", {{"request", entry.requestText()},
            {"reason", "not_read_only"}}, "warning");
        ui->statusbar->showMessage("Запрос не входит в разрешённый список чтения", 10000);
        return;
    }
    QByteArray canData(8, 0);
    canData[0] = char(payload.size());
    for (int i = 0; i < payload.size(); ++i) canData[i + 1] = payload[i];
    const quint32 targetCanId = obdCatalog_->targetCanId();
    const quint32 correlation = networkMode_ ?
        network_->sendObdRequest(payload, targetCanId) :
        link_->sendObdRequest(payload, targetCanId);
    if (!correlation) {
        DiagnosticLog::instance().write("obd", "request_failed", {{"request", entry.requestText()},
            {"can_id", QString::number(targetCanId, 16)}, {"mode", networkMode_ ? "gvret" : "usb"}}, "error");
        ui->statusbar->showMessage("Не удалось поставить запрос в очередь COM-порта", 5000);
        return;
    }
    const qint64 now = clock_.elapsed();
    PendingRequest request;
    request.entry = entry;
    request.canData = canData;
    request.canId = targetCanId;
    request.launchedMs = now;
    request.launchedMonotonicUs=hostMonotonicUs();
    request.txSent = false;
    request.viaNetwork = networkMode_;
    request.nonce = ++requestNonce_;
    request.deadlineMs = now + 35000;
    pending_.insert(correlation, request);
    DiagnosticLog::instance().write("obd", "request_queued", {{"request", entry.requestText()},
        {"payload_hex", QString::fromLatin1(payload.toHex())},
        {"can_id", QString::number(targetCanId, 16)}, {"correlation", QString::number(correlation)},
        {"mode", networkMode_ ? "gvret" : "usb"}});
    activeCorrelation_ = correlation;
    lastTxMs_ = now;
    const quint64 nonce = request.nonce;
    schedulePendingTimeout(correlation, nonce, 35000);
    ui->statusbar->showMessage(networkMode_ ?
        QStringLiteral("GVRET CTX1: %1 ожидает TX_RESULT и ответ ЭБУ").arg(entry.requestText()) :
        QStringLiteral("USB: %1 передан; ждём TX_RESULT и ответ ЭБУ").arg(entry.requestText()), 5000);
}

void MainWindow::schedulePendingTimeout(quint32 correlation, quint64 nonce, int delayMs)
{
    QTimer::singleShot(delayMs, this, [this, correlation, nonce] {
        const auto it = pending_.constFind(correlation);
        if (it == pending_.cend() || it->nonce != nonce) return;
        const qint64 remaining = it->deadlineMs - clock_.elapsed();
        if (remaining > 0) {
            schedulePendingTimeout(correlation, nonce, int(qMin<qint64>(remaining, 60000)));
            return;
        }
        auto expired = pending_.value(correlation);
        if(!expired.txSent){stopPolling();obdCatalog_->stopCalibration();ui->statusbar->showMessage("TX_RESULT не получен: исход передачи неизвестен; опрос остановлен",15000);}
        if (!expired.replyTimedOut && !expired.replyMatched) {
            if(obdCatalog_->calibrating())obdCatalog_->responseOutcome(expired.entry,false,int(clock_.elapsed()-expired.launchedMs));
            ++obdTimeouts_;
            DiagnosticLog::instance().write("obd", "reply_timeout", {
                {"correlation", QString::number(correlation)},
                {"request", expired.entry.requestText()}, {"tx_sent", expired.txSent},
                {"iso_received", expired.isoData.size()}} , "warning");
        }
        if (activeCorrelation_ == correlation) activeCorrelation_ = 0;
        if (!expired.txSent && !expired.viaNetwork && !expired.replyTimedOut) {
            // ECU waiting has ended, but a delayed USB TX_RESULT still belongs to this ID.
            expired.replyTimedOut = true;
            expired.deadlineMs = clock_.elapsed() + 5000;
            pending_[correlation] = expired;
            schedulePendingTimeout(correlation, nonce, 5000);
            return;
        }
        pending_.remove(correlation);
    });
}

void MainWindow::startRecording()
{
    if ((!link_->isReady() && !linkB_->isReady() && !network_->isReady()) || recorder_.isRecording()) {
        DiagnosticLog::instance().write("recording", "start_blocked", {
            {"reason", "no_ready_link_or_already_recording"}}, "warning");
        return;
    }
    const QString suggested = engineCanDataDirectory() + QStringLiteral("/EngineCAN_%1.csv")
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
    QString selectedFilter;
    QString path = QFileDialog::getSaveFileName(this, "Записать все подключённые CAN-шины",
        suggested, "SavvyCAN CSV (*.csv);;SavvyCAN CRTD (*.crtd)", &selectedFilter);
    if (path.isEmpty()) {
        DiagnosticLog::instance().write("recording", "save_cancelled");
        return;
    }
    if (!path.endsWith(".csv", Qt::CaseInsensitive) && !path.endsWith(".crtd", Qt::CaseInsensitive))
        path += selectedFilter.contains("CRTD") ? ".crtd" : ".csv";
    if (!engineCanOutputPath(path)) {
        DiagnosticLog::instance().write("recording", "start_failed", {
            {"path", path}, {"reason", "outside_enginecan"}}, "error");
        QMessageBox::warning(this, "EngineCAN", "Сохраняйте файлы только внутри папки EngineCAN.");
        return;
    }
    if (!recorder_.start(path)) {
        DiagnosticLog::instance().write("recording", "start_failed", {
            {"path", path}, {"error", recorder_.errorString()}}, "error");
        QMessageBox::warning(this, "EngineCAN", "Не удалось создать файл записи.");
        return;
    }
    obdCatalog_->setRecording(true);
    recordingStartedMs_ = clock_.elapsed();
    DiagnosticLog::instance().write("recording", "start", {{"path", path}});
    ui->statusbar->showMessage(QStringLiteral("Запись всех подключённых шин: %1").arg(path));
}

void MainWindow::stopRecording()
{
    if (!recorder_.isRecording()) return;
    const QString path = recorder_.path();
    const quint64 count = recorder_.frameCount();
    const bool saved = recorder_.stop();
    DiagnosticLog::instance().write("recording", saved ? "stop" : "stop_failed", {
        {"path", path}, {"frames", QString::number(count)}, {"saved", saved},
        {"error", recorder_.errorString()}}, saved ? "info" : "error");
    obdCatalog_->setRecording(false);
    if (saved) ui->statusbar->showMessage(QStringLiteral("Сохранено %1 кадров: %2").arg(count).arg(path), 10000);
    else if (!shuttingDown_)
        QMessageBox::warning(this, "EngineCAN", "Ошибка записи файла. Проверьте свободное место и сохранённые данные.");
}

void MainWindow::handleFrame(const UsbCanFrame &frame)
{
    if(workbench_)workbench_->ingest(frame);
    ++framesReceived_;
    activeIds_.insert((quint64(frame.bus) << 30) | (quint64(frame.flags & 1) << 29) | frame.id);
    if (analysisFrames_.size() >= 500000) {
        analysisFrames_.remove(0, 50000);
        if (!analysisBufferWrapped_) {
            analysisBufferWrapped_ = true;
            ui->statusbar->showMessage("Буфер анализа хранит последние 500 000 кадров; CAN-лог пишется полностью.", 15000);
        }
    }
    analysisFrames_.append(frame);
    if (capturePhase_ == CapturePhase::Baseline && baselineFrames_.size() < 200000)
        baselineFrames_.append(frame);
    if (capturePhase_ == CapturePhase::Action && actionFrames_.size() < 200000)
        actionFrames_.append(frame);
    if((capturePhase_==CapturePhase::Baseline&&baselineFrames_.size()==200000)||(capturePhase_==CapturePhase::Action&&actionFrames_.size()==200000))endCapture();
    if (displayQueue_.size() < 500) displayQueue_.append(frame);
    if (recorder_.isRecording() && !recorder_.appendRx(frame)) {
        DiagnosticLog::instance().write("recording", "append_rx_failed", {
            {"bus", int(frame.bus)}, {"can_id", QString::number(frame.id, 16)},
            {"error", recorder_.errorString()}}, "error");
        stopRecording();
        return;
    }
    if (frame.bus != 0 || (frame.flags & 3) != 0 || !activeCorrelation_ ||
        frame.id < 0x7E8 || frame.id > 0x7EF || frame.dlc != frame.data.size() ||
        frame.data.size() < 2) return;
    auto pending = pending_.value(activeCorrelation_);
    if(frame.arrivalMonotonicUs&&pending.launchedMonotonicUs&&frame.arrivalMonotonicUs<pending.launchedMonotonicUs)return;
    if (pending.canId == 0x7E0 && frame.id != 0x7E8) return;
    if (pending.responders.contains(frame.id)) return;
    const quint8 pciType = quint8(frame.data[0]) >> 4;
    QByteArray message;
    if (pciType == 0) {
        const int length = quint8(frame.data[0]) & 0x0F;
        if (length < 1 || length > 7 || length > frame.data.size() - 1) return;
        message = frame.data.mid(1, length);
    } else if (pciType == 1) {
        if (frame.data.size() != 8 || pending.isoTotal != 0) return;
        const int total = ((quint8(frame.data[0]) & 0x0F) << 8) | quint8(frame.data[1]);
        if (total <= 6 || total > 512) return;
        const quint8 service = quint8(frame.data[2]);
        if (service != quint8(pending.entry.service + 0x40) ||
            (pending.entry.parameter >= 0 &&
             (total < 2 || quint8(frame.data[3]) != pending.entry.parameter))) return;
        // The current TX contract can send Flow Control only to ECU 0x7E8 via 0x7E0.
        if (frame.id != 0x7E8) {
            DiagnosticLog::instance().write("obd", "iso_tp_unsupported_responder", {
                {"responder", QString::number(frame.id, 16)}, {"total_bytes", total}}, "warning");
            ui->statusbar->showMessage("Многофреймовый ответ этого ЭБУ: Flow Control недоступен для его TX ID", 10000);
            return;
        }
        const quint32 fc = networkMode_ ? network_->sendFlowControl() :
                                            link_->sendFlowControl();
        if (!fc) {
            DiagnosticLog::instance().write("obd", "flow_control_failed", {
                {"responder", QString::number(frame.id, 16)}, {"total_bytes", total}}, "error");
            ui->statusbar->showMessage("Не удалось отправить ISO-TP Flow Control; ответ остался в сыром логе", 10000);
            return;
        }
        flowControlFor_.insert(fc, activeCorrelation_);
        QTimer::singleShot(35000, this, [this, fc] { flowControlFor_.remove(fc); });
        pending.isoResponder = frame.id;
        DiagnosticLog::instance().write("obd", "iso_tp_start", {
            {"responder", QString::number(frame.id, 16)},
            {"correlation", QString::number(activeCorrelation_)}, {"total_bytes", total}});
        pending.isoTotal = total;
        pending.isoSequence = 1;
        pending.isoData = frame.data.mid(2, 6);
        pending.deadlineMs = clock_.elapsed() + 5000;
        pending_[activeCorrelation_] = pending;
        schedulePendingTimeout(activeCorrelation_, pending.nonce, 5000);
        return;
    } else if (pciType == 2) {
        if (pending.isoTotal == 0 || frame.id != pending.isoResponder ||
            (quint8(frame.data[0]) & 0x0F) != pending.isoSequence) return;
        const int remaining = pending.isoTotal - pending.isoData.size();
        if (remaining <= 0) return;
        pending.isoData += frame.data.mid(1, qMin(remaining, frame.data.size() - 1));
        pending.isoSequence = (pending.isoSequence + 1) & 0x0F;
        if (pending.isoData.size() < pending.isoTotal) {
            pending_[activeCorrelation_] = pending;
            return;
        }
        message = pending.isoData;
        pending.isoData.clear();
        pending.isoTotal = 0;
        pending.isoResponder = 0;
    } else return;
    if (message.isEmpty()) return;
    const quint8 responseService = quint8(message[0]);
    const bool positive = responseService == quint8(pending.entry.service + 0x40) &&
        (pending.entry.parameter < 0 ||
         (message.size() >= 2 && quint8(message[1]) == pending.entry.parameter));
    if (positive) {
        int minimum = pending.entry.parameter >= 0 ? 3 : 1;
        if (pending.entry.service == 0x01 && pending.entry.parameter == 0x0C) minimum = 4;
        if (pending.entry.service == 0x01 && pending.entry.parameter >= 0 &&
            pending.entry.parameter % 0x20 == 0) minimum = 6;
        if (pending.entry.service == 0x09 && pending.entry.parameter == 0x02) minimum = 20;
        if (message.size() < minimum) return;
        DiagnosticLog::instance().write("obd", "positive_reply", {
            {"request", pending.entry.requestText()},
            {"correlation", QString::number(activeCorrelation_)},
            {"responder", QString::number(frame.id, 16)},
            {"bytes", message.size()},
            {"latency_ms", clock_.elapsed() - pending.launchedMs}});
        if (pending.entry.service == 1 && pending.entry.parameter >= 0 &&
            pending.entry.parameter % 0x20 == 0) {
            const quint32 support = (quint32(quint8(message[2])) << 24) |
                                    (quint32(quint8(message[3])) << 16) |
                                    (quint32(quint8(message[4])) << 8) |
                                    quint8(message[5]);
            obdCatalog_->setSupportMap(pending.entry.parameter, support);
            if (discoveryActive_ && (support & 1U) && pending.entry.parameter < 0xC0)
                discoveryNextPid_ = pending.entry.parameter + 0x20;
        }
        pending.replyMatched = true;
        pending.responders.insert(frame.id);
        pending.replyLatencyMs=int(clock_.elapsed()-pending.launchedMs);
        ++obdResponses_;
        obdCatalog_->setRequestConfirmed(pending.entry);
        if(obdCatalog_->calibrating()&&pending.txSent) {
            const auto entry=pending.entry;const int latency=int(clock_.elapsed()-pending.launchedMs);
            QTimer::singleShot(0,this,[this,entry,latency]{obdCatalog_->responseOutcome(entry,true,latency);});
        }
        if (pending.txSent && pending.canId == 0x7E0) {
            pending_.remove(activeCorrelation_);
            activeCorrelation_ = 0;
        } else pending_[activeCorrelation_] = pending;
    } else if (responseService == 0x7F && message.size() >= 3 &&
               quint8(message[1]) == pending.entry.service) {
        const quint8 nrc = quint8(message[2]);
        if (nrc == 0x78) {
            DiagnosticLog::instance().write("obd", "response_pending", {
                {"correlation", QString::number(activeCorrelation_)},
                {"responder", QString::number(frame.id, 16)}});
            pending.deadlineMs = clock_.elapsed() + 5000;
            pending_[activeCorrelation_] = pending;
            schedulePendingTimeout(activeCorrelation_, pending.nonce, 5000);
            return;
        }
        pending.replyMatched = true;
        pending.negativeReply = true;
        if(obdCatalog_->calibrating())obdCatalog_->responseOutcome(pending.entry,false,int(clock_.elapsed()-pending.launchedMs));
        DiagnosticLog::instance().write("obd", "negative_reply", {
            {"request", pending.entry.requestText()},
            {"correlation", QString::number(activeCorrelation_)},
            {"responder", QString::number(frame.id, 16)}, {"nrc", int(nrc)}}, "warning");
        pending.responders.insert(frame.id);
        if (pending.txSent && pending.canId == 0x7E0) {
            pending_.remove(activeCorrelation_);
            activeCorrelation_ = 0;
        } else pending_[activeCorrelation_] = pending;
        ui->statusbar->showMessage(QStringLiteral("ЭБУ отклонил %1: NRC 0x%2")
                                       .arg(pending.entry.requestText())
                                       .arg(nrc, 2, 16, QLatin1Char('0')).toUpper(), 10000);
    }
}

void MainWindow::handleTxResult(const UsbTxResult &result)
{
    DiagnosticLog::instance().write("obd", "tx_result", {
        {"correlation", QString::number(result.correlationId)},
        {"result_code", int(result.resultCode)},
        {"raw_code", result.rawCode==0xffff?QString("absent"):QString::number(result.rawCode)},
        {"normalized_outcome",int(result.outcome)}, {"reason",result.reason},
        {"host_correlation",QString::number(result.hostCorrelation)},
        {"can_id", QString::number(result.id, 16)},
        {"device_timestamp_us", QString::number(result.deviceTimestampUs)},
        {"matched", pending_.contains(result.correlationId) || flowControlFor_.contains(result.correlationId)}},
        result.resultCode == 0 ? "info" : "warning");
    if (flowControlFor_.contains(result.correlationId)) {
        if(result.bus!=0||result.id!=0x7e0)return;
        const quint32 requestId = flowControlFor_.take(result.correlationId);
        if (result.resultCode == 0) {
            if (recorder_.isRecording() &&
                !recorder_.appendTx(0x7E0, QByteArray::fromHex("3000000000000000"))) stopRecording();
        } else {
            auto it = pending_.find(requestId);
            if (it != pending_.end()) { it->isoTotal = 0; it->isoData.clear(); }
            ui->statusbar->showMessage(QStringLiteral("ISO-TP Flow Control отклонён: код %1")
                .arg(result.resultCode), 10000);
        }
        return;
    }
    if (!pending_.contains(result.correlationId)) return;
    auto pending = pending_.value(result.correlationId);
    if(result.id!=pending.canId||result.bus!=0)return;
    if (result.resultCode == 0) {
        ++txSent_;
        pending.txSent = true;
        pending.deadlineMs=clock_.elapsed()+1000;
        if(pending.replyMatched&&!pending.negativeReply&&pending.replyLatencyMs>=0)obdCatalog_->responseOutcome(pending.entry,true,pending.replyLatencyMs);
        schedulePendingTimeout(result.correlationId,pending.nonce,1000);
        if (recorder_.isRecording() && !recorder_.appendTx(result.id, pending.canData)) {
            stopRecording();
        }
        if (pending.replyTimedOut || (pending.replyMatched && pending.canId == 0x7E0)) {
            pending_.remove(result.correlationId);
            if (activeCorrelation_ == result.correlationId) activeCorrelation_ = 0;
        } else pending_[result.correlationId] = pending;
    } else {
        stopPolling();
        if(obdCatalog_->calibrating())obdCatalog_->responseOutcome(pending.entry,false,int(clock_.elapsed()-pending.launchedMs));
        pending_.remove(result.correlationId);
        if (activeCorrelation_ == result.correlationId) activeCorrelation_ = 0;
        ui->statusbar->showMessage(QStringLiteral("ESP32-A отклонил TX_REQUEST: код %1").arg(result.resultCode), 10000);
    }
}

void MainWindow::refreshView()
{
    if(workbench_){
        workbench_->setAvailable(link_->isReady()||linkB_->isReady()||network_->isReady());
        updateCaptureState();
        if(workbench_->globalStatus)workbench_->globalStatus->setText(recorder_.isRecording()?QString("● CAN-ЛОГ ПИШЕТСЯ · %1 с · %2 кадров · %3").arg((clock_.elapsed()-recordingStartedMs_)/1000).arg(recorder_.frameCount()).arg(recorder_.path()):"CAN-лог остановлен");
    }
    if (discoveryNextPid_ >= 0 && canTransmit() && !activeCorrelation_ &&
        clock_.elapsed() - lastTxMs_ >= obdCatalog_->minimumGapMs() && !(workbench_&&workbench_->busy())) {
        const int pid = discoveryNextPid_;
        discoveryNextPid_ = -1;
        ObdCatalogEntry probe(1, pid,
                              QStringLiteral("Карта поддерживаемых PID"), ObdUse::OneShotRead);
        sendOnce(probe);
    }
    const int count = qMin(displayQueue_.size(), 200);
    const QString idFilter = ui->liveIdFilterEdit->text().trimmed();
    for (int i = 0; i < count; ++i) {
        const auto &frame = displayQueue_[i];
        const QString data = QString::fromLatin1(frame.data.toHex(' ').toUpper());
        const QString id = QStringLiteral("0x%1").arg(frame.id, frame.flags & 1 ? 8 : 3, 16, QLatin1Char('0')).toUpper();
        if (ui->pauseLiveCheck->isChecked()) continue;
        QList<QStandardItem *> row;
        for (const QString &value : {QDateTime::fromMSecsSinceEpoch(qint64(frame.arrivalEpochUs / 1000)).toString("HH:mm:ss.zzz"),
                                     QStringLiteral("CAN%1").arg(frame.bus), id,
                                     QString::number(frame.dlc), data,
                                     QString::number(frame.deltaTimeMs)}) {
            auto *item = new QStandardItem(value);
            item->setEditable(false);
            row.append(item);
        }
        const auto key=canIdentity(frame);const bool fresh=!liveSeen_.contains(key);const bool changed=!fresh&&liveSeen_.value(key)!=frame.data;
        row[0]->setData(QDateTime::currentMSecsSinceEpoch(),Qt::UserRole+1);row[0]->setData(fresh?210:changed?105:0,Qt::UserRole+2);row[1]->setData(int(frame.bus),Qt::UserRole);
        liveSeen_[key]=frame.data;
        framesModel_->appendRow(row);
    }
    displayQueue_.clear();
    while (framesModel_->rowCount() > 1000) framesModel_->removeRows(0, framesModel_->rowCount() - 1000);
    ui->idsValue->setText(QString::number(activeIds_.size()));
    ui->rateValue->setText(QString::number((framesReceived_ - previousFrameCount_) * 4));
    previousFrameCount_ = framesReceived_;
    if (recorder_.isRecording() && !recorder_.flush()) {
        DiagnosticLog::instance().write("recording", "flush_failed", {
            {"path", recorder_.path()}, {"error", recorder_.errorString()}}, "error");
        stopRecording();
    }
    QStringList counters;
    QStringList healthDetails;
    static const char *const fieldNames[] = {
        "mcpOverflow", "rawDrops", "transportDrops", "parserErrors", "parserTimeouts",
        "txAccepted", "txRejected", "txResults", "queueHighWatermark", "deadlineLate",
        "busOff", "recoveries", "uartDrops", "currentQueueDepth", "maxQueueDepth",
        "writerMaxLatencyMs", "writerLateCount", "uartBytesWritten", "uartWriteAttempts",
        "uartWriteFailures"
    };
    for (int bus = 0; bus < 3; ++bus) {
        const auto &health = healthCounters_[bus];
        if (!health.seen) {
            counters << QStringLiteral("CAN%1 HEALTH: нет данных").arg(bus);
            continue;
        }
        QString item = QStringLiteral("CAN%1 HEALTH: overflow=%2, raw=%3, transport=%4, parser=%5, busOff=%6")
            .arg(bus).arg(health.overflow).arg(health.raw).arg(health.transport)
            .arg(health.parserErrors).arg(health.busOff);
        if (health.extended)
            item += QStringLiteral(", UART drops=%1, write failures=%2")
                .arg(health.uartDrops).arg(health.uartWriteFailures);
        counters << item;
        QStringList details;
        details << QStringLiteral("CAN%1 stateFlags=0x%2").arg(bus)
            .arg(health.stateFlags, 2, 16, QLatin1Char('0'));
        for (int i = 0; i < health.fields.size() && i < 20; ++i)
            details << QStringLiteral("%1=%2").arg(QLatin1String(fieldNames[i]))
                .arg(health.fields[i]);
        healthDetails << details.join(" · ");
    }
    obdCatalog_->setStatistics(framesReceived_, txSent_, obdResponses_, obdTimeouts_,
                               link_->sequenceGaps() + linkB_->sequenceGaps(),
                               counters.join(" · ") + " · категории потерь не суммируются",
                               healthDetails.join("\n"),
                               link_->parserErrors() + linkB_->parserErrors() + network_->parserErrors());
}

void MainWindow::openLog()
{
    if(link_->isOpen()||linkB_->isOpen()||network_->isOpen()){QMessageBox::information(this,"EngineCAN","Для анализа готового файла сначала отключите живое соединение. Это разделяет данные файла и текущей шины.");return;}
    const QString path = QFileDialog::getOpenFileName(this, "Открыть CAN-лог",
        QString(), "CAN logs (*.csv *.crtd);;SavvyCAN CSV (*.csv);;CRTD (*.crtd)");
    if (path.isEmpty()) return;
    DiagnosticLog::instance().write("log_io", "import_start", {{"path", path}});
    const quint64 generation = ++logImportGeneration_;
    auto *watcher = new QFutureWatcher<CanLogReadResult>(this);
    ui->statusbar->showMessage("Читаем CAN-лог: " + path);
    connect(watcher, &QFutureWatcher<CanLogReadResult>::finished, this,
            [this, watcher, path, generation] {
        CanLogReadResult result = watcher->result();
        watcher->deleteLater();
        if (generation != logImportGeneration_) {
            DiagnosticLog::instance().write("log_io", "import_superseded", {{"path", path}});
            return;
        }
        if (!result.error.isEmpty()) {
            DiagnosticLog::instance().write("log_io", "import_failed", {
                {"path", path}, {"error", result.error}}, "error");
            QMessageBox::warning(this, "EngineCAN", result.error); return;
        }
        DiagnosticLog::instance().write("log_io", "import_complete", {
            {"path", path}, {"total_frames", QString::number(result.totalFrames)},
            {"analysis_frames", result.frames.size()},
            {"rejected_rows", QString::number(result.rejectedRows)},
            {"first_rejected_line", QString::number(result.firstRejectedLine)}});
        importedLogPath_ = path;
        const qsizetype loadedFrames = result.frames.size();
        analysisFrames_ = std::move(result.frames);
        analysisBufferWrapped_ = false;
        candidatesModel_->removeRows(0, candidatesModel_->rowCount());
        framesModel_->removeRows(0, framesModel_->rowCount());
        displayQueue_.clear();
        for (int i = qMax(0, analysisFrames_.size() - 1000); i < analysisFrames_.size(); ++i)
            displayQueue_.append(analysisFrames_[i]);
        if(workbench_)workbench_->setOfflineFrames(analysisFrames_);
        ui->workspaceTabs->setCurrentWidget(ui->liveTab);
        ui->statusbar->showMessage(QStringLiteral("Открыт %1 · %2 кадров%3 · отклонено строк: %4 (первая: %5)")
            .arg(path).arg(result.totalFrames)
            .arg(result.totalFrames > quint64(loadedFrames) ? " · анализ первых 500 000" : "")
            .arg(result.rejectedRows).arg(result.firstRejectedLine), 15000);
    });
    watcher->setFuture(QtConcurrent::run([path] { return CanLogReader::read(path); }));
}

void MainWindow::exportLog()
{
    if (analysisFrames_.isEmpty()) {
        QMessageBox::information(this, "EngineCAN", "Сначала запиши поток или открой лог."); return;
    }
    QString selectedFilter;
    QString path = QFileDialog::getSaveFileName(this, "Экспорт CAN-кадров",
        engineCanDataDirectory() + "/EngineCAN_export.csv",
        "SavvyCAN CSV (*.csv);;SavvyCAN CRTD (*.crtd)", &selectedFilter);
    if (path.isEmpty()) return;
    if (!path.endsWith(".csv", Qt::CaseInsensitive) && !path.endsWith(".crtd", Qt::CaseInsensitive))
        path += selectedFilter.contains("CRTD") ? ".crtd" : ".csv";
    if (!engineCanOutputPath(path)) {
        QMessageBox::warning(this, "EngineCAN", "Сохраняйте файлы только внутри папки EngineCAN.");
        return;
    }
    CanLogRecorder exportRecorder;
    if (!exportRecorder.start(path)) {
        QMessageBox::warning(this, "EngineCAN", "Не удалось создать файл."); return;
    }
    bool okay = true;
    for (const auto &frame : analysisFrames_) {
        if (!exportRecorder.appendRx(frame)) { okay = false; break; }
    }
    okay = exportRecorder.stop() && okay;
    DiagnosticLog::instance().write("log_io", okay ? "export_complete" : "export_failed", {
        {"path", path}, {"frames", analysisFrames_.size()}}, okay ? "info" : "error");
    if (okay) ui->statusbar->showMessage(QStringLiteral("Экспортировано %1 кадров: %2")
                                              .arg(analysisFrames_.size()).arg(path), 12000);
    else QMessageBox::warning(this, "EngineCAN", "Ошибка записи экспорта.");
}

void MainWindow::beginCapture(bool baseline)
{
    if (!link_->isReady() && !linkB_->isReady() && !network_->isReady()) {
        QMessageBox::information(this,"EngineCAN","Нет подключения. Для готового лога используйте отдельные кнопки загрузки фона/действия.");
        return;
    }
    const auto requestedPhase=baseline?CapturePhase::Baseline:CapturePhase::Action;
    if(capturePhase_==requestedPhase){endCapture();return;}
    if (capturePhase_ != CapturePhase::None) endCapture();
    const quint64 generation = ++captureGeneration_;
    captureStartedMs_=clock_.elapsed();captureStartedWall_=QDateTime::currentDateTime().toString("HH:mm:ss.zzz");
    if (baseline) {
        DiagnosticLog::instance().write("analysis", "baseline_start", {
            {"duration_s", captureDurationSpin_->value()}});
        baselineFrames_.clear(); actionFrames_.clear(); refinedCandidates_.clear(); refinementInitialized_ = false;
        refinementPending_ = false;
        capturePhase_ = CapturePhase::Baseline;
        if(workbench_)workbench_->setBackground({});
        ui->baselineStatusLabel->setText("Идёт запись фона…");
        ui->statusbar->showMessage("Идёт запись фона. Нажми «Остановить запись» в нужный момент.");
    } else {
        if (baselineFrames_.isEmpty()) {
            QMessageBox::information(this, "EngineCAN", "Сначала запиши фон."); return;
        }
        actionFrames_.clear();
        actionName_ = ui->actionNameEdit->text().trimmed();
        DiagnosticLog::instance().write("analysis", "action_start", {
            {"name", actionName_}, {"duration_s", captureDurationSpin_->value()}});
        capturePhase_ = CapturePhase::Action;
        ui->statusbar->showMessage("Идёт запись действия. Повтори изменение несколько раз и останови запись.");
    }
    if (captureDurationSpin_->value() > 0) {
        QTimer::singleShot(captureDurationSpin_->value() * 1000, this, [this, generation] {
            if (captureGeneration_ == generation && capturePhase_ != CapturePhase::None) endCapture();
        });
    }
    updateCaptureState();
}

void MainWindow::endCapture()
{
    const auto phase = capturePhase_;
    if(phase!=CapturePhase::None)captureElapsedMs_=clock_.elapsed()-captureStartedMs_;
    capturePhase_ = CapturePhase::None;
    ++captureGeneration_;
    if (phase == CapturePhase::Baseline) {
        if(workbench_)workbench_->setBackground(baselineFrames_);
        DiagnosticLog::instance().write("analysis", "baseline_stop", {{"frames", baselineFrames_.size()}});
        ui->baselineFrameCountLabel->setText(QString::number(baselineFrames_.size()));
        ui->baselineStatusLabel->setText(QStringLiteral("Записано %1 кадров фона%2")
            .arg(baselineFrames_.size()).arg(baselineFrames_.size() == 200000 ? " (лимит анализа)" : ""));
        ui->statusbar->showMessage("Фон записан. Выполни действие и запиши его отдельно.", 10000);
    } else if (phase == CapturePhase::Action) {
        DiagnosticLog::instance().write("analysis", "action_stop", {
            {"frames", actionFrames_.size()}, {"name", actionName_}});
        ui->actionFrameCountLabel->setText(QString::number(actionFrames_.size()));
        refinementPending_ = true;
        updateCandidates();
        if(workbench_)ui->workspaceTabs->setCurrentWidget(workbench_->backgroundPage);
    }
    updateCaptureState();
}

void MainWindow::updateCaptureState()
{
    if(!workbench_)return;
    const bool baseline=capturePhase_==CapturePhase::Baseline,action=capturePhase_==CapturePhase::Action;
    const bool active=baseline||action;
    ui->captureBaselineButton->setText(baseline?"■ Остановить фон":"● Начать запись фона");
    ui->captureActionButton->setText(action?"■ Остановить действие":"● Начать запись действия");
    for(const auto &p:QList<QPair<QPushButton*,bool>>{{ui->captureBaselineButton,baseline},{ui->captureActionButton,action}})if(p.first->property("recording").toBool()!=p.second){p.first->setProperty("recording",p.second);p.first->style()->unpolish(p.first);p.first->style()->polish(p.first);}
    ui->stopCaptureButton->setEnabled(active);
    ui->refineButton->setEnabled(!active&&!baselineFrames_.isEmpty()&&!actionFrames_.isEmpty());
    ui->baselineFrameCountLabel->setText(QString::number(baselineFrames_.size()));ui->actionFrameCountLabel->setText(QString::number(actionFrames_.size()));
    const auto text=QString("%1 · начало %2 · %3 с · фон %4 кадров · действие %5 кадров%6")
        .arg(baseline?"● ЗАПИСЫВАЕТСЯ ФОН":action?"● ЗАПИСЫВАЕТСЯ ДЕЙСТВИЕ":"■ ЗАПИСЬ ОСТАНОВЛЕНА")
        .arg(captureStartedWall_.isEmpty()?"—":captureStartedWall_).arg(captureStartedWall_.isEmpty()?0:(active?clock_.elapsed()-captureStartedMs_:captureElapsedMs_)/1000)
        .arg(baselineFrames_.size()).arg(actionFrames_.size()).arg(active?" · только кадры после нажатия":"");
    workbench_->captureStatus->setText(text);workbench_->captureStatus->setStyleSheet(active?"background:rgba(126,45,59,180);border:1px solid #f78c9c;padding:10px;font-weight:700;":"background:rgba(45,79,69,150);border:1px solid #77b69b;padding:10px;");
}

void MainWindow::setupWorkbench()
{
    workbench_=new Workbench(ui->workspaceTabs,this);
    ui->actionLayout->insertWidget(2,new QLabel("Длительность фона / действия (0 — вручную):"));
    ui->rightTabs->hide();
    // Background/action controls belong to their own full-width workspace.
    auto *controls=new QHBoxLayout;
    for(auto *card:{ui->phaseCard,ui->actionCard,ui->refineCard}){card->setParent(workbench_->backgroundPage);card->setMinimumWidth(0);card->setMaximumWidth(QWIDGETSIZE_MAX);controls->addWidget(card,1);}
    workbench_->backgroundLayout->addLayout(controls);
    auto *files=new QHBoxLayout;
    for(bool baseline:{true,false}) {
        auto *save=new QPushButton(baseline?"Сохранить фон в файл":"Сохранить действие в файл");auto *load=new QPushButton(baseline?"Загрузить фон из файла":"Загрузить действие из файла");files->addWidget(save);files->addWidget(load);
        connect(save,&QPushButton::clicked,this,[this,baseline]{const auto &frames=baseline?baselineFrames_:actionFrames_;if(frames.isEmpty()){ui->statusbar->showMessage("Запись пуста",5000);return;}const auto path=QFileDialog::getSaveFileName(this,"Сохранить захват",engineCanDataDirectory()+(baseline?"/background.crtd":"/action.crtd"),"CRTD (*.crtd)");if(path.isEmpty())return;if(!engineCanOutputPath(path)){QMessageBox::warning(this,"EngineCAN","Выберите путь внутри EngineCAN");return;}CanLogRecorder writer;bool ok=writer.start(path);if(ok)for(const auto &f:frames)if(!writer.appendRx(f)){ok=false;break;}ok=writer.stop()&&ok;ui->statusbar->showMessage(ok?"Захват сохранён: "+path:"Не удалось сохранить захват",10000);});
        connect(load,&QPushButton::clicked,this,[this,baseline]{if(capturePhase_!=CapturePhase::None)endCapture();const auto path=QFileDialog::getOpenFileName(this,"Загрузить захват",engineCanDataDirectory(),"CAN (*.csv *.crtd)");if(path.isEmpty())return;auto result=CanLogReader::read(path,200000);if(!result.error.isEmpty()){QMessageBox::warning(this,"EngineCAN",result.error);return;}if(baseline){baselineFrames_=result.frames;workbench_->setBackground(baselineFrames_);}else actionFrames_=result.frames;refinementInitialized_=false;refinedCandidates_.clear();captureStartedWall_.clear();workbench_->sieveStatus->setText(QString("Загружен %1: %2 кадров · отклонено строк %3").arg(baseline?"фон":"действие").arg(result.frames.size()).arg(result.rejectedRows));updateCaptureState();});
    }
    workbench_->backgroundLayout->addLayout(files);
    auto *candidates=ui->candidatesTab;ui->workspaceTabs->removeTab(ui->workspaceTabs->indexOf(candidates));workbench_->backgroundLayout->addWidget(candidates,1);candidates->show();
    ui->workspaceTabs->setTabVisible(ui->workspaceTabs->indexOf(ui->numericTab),false);
    auto *details=ui->signalTab;ui->rightTabs->removeTab(ui->rightTabs->indexOf(details));ui->workspaceTabs->addTab(details,"Детали кандидата");
    workbench_->globalStatus=new QLabel("CAN-лог остановлен",ui->centralwidget);workbench_->globalStatus->setWordWrap(true);ui->rootLayout->insertWidget(1,workbench_->globalStatus);
    liveProxy_=new LiveFilter(this);liveProxy_->setSourceModel(framesModel_);ui->table_can_data->setModel(liveProxy_);ui->table_can_data->setItemDelegate(new FrameFlash(ui->table_can_data));
    const auto filter=[this]{auto *p=static_cast<LiveFilter*>(liveProxy_);p->bus=ui->liveBusCombo->currentIndex()-1;p->text=ui->liveIdFilterEdit->text().trimmed();p->refresh();};
    connect(ui->liveBusCombo,qOverload<int>(&QComboBox::currentIndexChanged),this,[filter]{filter();});connect(ui->liveIdFilterEdit,&QLineEdit::textChanged,this,[filter]{filter();});
    auto *clear=new QPushButton("Очистить отображение · только новые кадры",ui->liveTab);ui->liveFilters->addWidget(clear);connect(clear,&QPushButton::clicked,this,[this]{framesModel_->removeRows(0,framesModel_->rowCount());displayQueue_.clear();liveSeen_.clear();});
    auto *animation=new QTimer(this);animation->setInterval(50);connect(animation,&QTimer::timeout,ui->table_can_data->viewport(),qOverload<>(&QWidget::update));animation->start();
    workbench_->supported=[this](quint8 bus){return networkMode_?network_->canTransmit(bus):(bus==0?link_:linkB_)->canTransmitRaw(bus);};
    workbench_->usesNetwork=[this]{return networkMode_;};
    for(auto *usb:{link_,linkB_})connect(usb,&UsbV2Link::readyChanged,this,[this](bool ready){if(!ready){workbench_->abort("USB-сессия завершена или изменилась; операции остановлены");rawPending_.clear();obdCatalog_->stopCalibration();}});
    workbench_->transmit=[this](const UsbCanFrame &frame)->quint32 {
        if(activeCorrelation_||pollTimer_->isActive()||obdCatalog_->calibrating()||clock_.elapsed()-lastTxMs_<150)return 0;
        if(!networkMode_&&frame.bus==0&&(frame.flags||frame.dlc!=8||(frame.id!=0x7df&&frame.id!=0x7e0))){workbench_->transmitError="Прошивка A разрешает только standard DLC8 ID 7DF/7E0. Для произвольного TX используйте новую B.";return 0;}
        if(networkMode_){const auto id=network_->sendRawFrame(frame);if(id){rawPending_.insert((quint64(frame.bus)<<32)|id,frame);lastTxMs_=clock_.elapsed();}return id;}
        if(rawPending_.size()>=64)return 0;
        auto *usb=frame.bus==0?link_:linkB_;const auto id=usb->sendRawFrame(frame);if(id){rawPending_.insert((quint64(frame.bus)<<32)|id,frame);lastTxMs_=clock_.elapsed();}return id;
    };
    for(auto *usb:{link_,linkB_})connect(usb,&UsbV2Link::txResultReceived,this,[this](const UsbTxResult &r){const auto key=(quint64(r.bus)<<32)|r.correlationId;if(rawPending_.contains(key)&&rawPending_[key].id==r.id){const auto frame=rawPending_.take(key);if(r.resultCode==0&&recorder_.isRecording()&&!recorder_.appendTx(frame))stopRecording();workbench_->txResult(r.bus,r);}});
    connect(network_,&GvretLink::txResultReceived,this,[this](const UsbTxResult &r){const auto key=(quint64(r.bus)<<32)|r.correlationId;if(rawPending_.contains(key)&&rawPending_[key].id==r.id){const auto frame=rawPending_.take(key);if(r.resultCode==0&&recorder_.isRecording()&&!recorder_.appendTx(frame))stopRecording();workbench_->txResult(r.bus,r);}});
    connect(ui->newSearchButton,&QPushButton::clicked,this,[this]{if(capturePhase_!=CapturePhase::None)endCapture();captureStartedWall_.clear();workbench_->setBackground({});workbench_->sieveStatus->setText("Новая сессия · фон и действие очищены");updateCaptureState();});
    disconnect(ui->refineButton,&QPushButton::clicked,this,&MainWindow::updateCandidates);
    connect(ui->refineButton,&QPushButton::clicked,this,[this]{ui->refineButton->setEnabled(false);ui->refineButton->setText("Выполняется отсев…");workbench_->sieveStatus->setText("ОТСЕВ ВЫПОЛНЯЕТСЯ…");QTimer::singleShot(0,this,[this]{updateCandidates();ui->refineButton->setText("Сузить кандидатов");workbench_->sieveStatus->setText(QString("Отсев выполнен %1 · осталось %2 кандидатов").arg(QTime::currentTime().toString("HH:mm:ss.zzz")).arg(candidatesModel_->rowCount()));updateCaptureState();});});
    for(auto *b:findChildren<QPushButton*>()) {b->setCursor(Qt::PointingHandCursor);b->setStyleSheet(b->styleSheet()+" QPushButton:hover {background-color:rgba(117,174,160,210);border:1px solid #b5ecdb;color:#ffffff;} QPushButton:pressed {background-color:#c5eee1;color:#102b25;border:2px solid #eefef8;} QPushButton:focus {border:2px solid #9edbca;} QPushButton[recording=true] {background-color:#9e4052;color:white;border:2px solid #ffb0bb;}");}
    for(auto *b:findChildren<QToolButton*>())b->setStyleSheet(b->styleSheet()+" QToolButton:hover {background:#5c857a;border:1px solid #c1f0df;} QToolButton:pressed {background:#b5e7d5;color:#102b25;}");
    ui->workspaceTabs->setCurrentWidget(ui->liveTab);updateCaptureState();
}

void MainWindow::updateCandidates()
{
    struct Stats {
        std::array<quint8, 8> all;
        std::array<quint8, 8> any{};
        quint32 count = 0;
        quint8 maxDlc = 0;
        Stats() { all.fill(0xFF); }
    };
    using StatsMap = QHash<quint64, Stats>;
    const auto collect = [](const QVector<UsbCanFrame> &frames) {
        StatsMap map;
        for (const auto &frame : frames) {
            if (frame.flags & 2) continue;
            const quint64 key = (quint64(frame.bus) << 33) | (quint64(frame.flags & 1) << 32) | frame.id;
            auto &stats = map[key];
            ++stats.count;
            stats.maxDlc = qMax(stats.maxDlc, frame.dlc);
            for (int i = 0; i < frame.data.size(); ++i) {
                const quint8 byte = quint8(frame.data[i]);
                stats.all[i] &= byte;
                stats.any[i] |= byte;
            }
        }
        return map;
    };
    const StatsMap baseline = collect(baselineFrames_);
    const StatsMap action = collect(actionFrames_);
    struct Candidate {
        int score;
        quint8 bus;
        quint32 id;
        bool extended;
        int byte;
        int bit;
        int base;
        QString action;
        QString key;
    };
    QVector<Candidate> ranked;
    QSet<QString> current;
    for (auto it = action.cbegin(); it != action.cend(); ++it) {
        const auto baseIt = baseline.constFind(it.key());
        if (baseIt == baseline.cend()) {
            const quint8 bus = quint8(it.key() >> 33);
            const bool extended = ((it.key() >> 32) & 1) != 0;
            const quint32 id = quint32(it.key());
            const QString key = QStringLiteral("%1:%2:%3:-1:-1").arg(bus).arg(id).arg(extended ? 1 : 0);
            current.insert(key);
            ranked.append({100, bus, id, extended, -1, -1, -1,
                           QStringLiteral("Новый ID · %1 кадров").arg(it.value().count), key});
            continue;
        }
        const auto &b = baseIt.value();
        const auto &a = it.value();
        for (int byte = 0; byte < qMin(b.maxDlc, a.maxDlc); ++byte) for (int bit = 0; bit < 8; ++bit) {
            const int mask = 1 << bit;
            if ((b.all[byte] & mask) != (b.any[byte] & mask)) continue;
            const bool base = (b.any[byte] & mask) != 0;
            const bool actionLow = (a.all[byte] & mask) != 0;
            const bool actionHigh = (a.any[byte] & mask) != 0;
            if (actionLow == base && actionHigh == base) continue;
            const quint8 bus = quint8(it.key() >> 33);
            const bool extended = ((it.key() >> 32) & 1) != 0;
            const quint32 id = quint32(it.key());
            const QString key = QStringLiteral("%1:%2:%3:%4:%5").arg(bus).arg(id).arg(extended ? 1 : 0).arg(byte).arg(bit);
            current.insert(key);
            const bool toggled = actionLow != actionHigh;
            const int score = (toggled ? 90 : 75) + qMin(9U, qMin(b.count, a.count) / 5);
            ranked.append({score, bus, id, extended, byte, bit, base ? 1 : 0,
                           toggled ? "0 ↔ 1" : (actionHigh ? "1" : "0"), key});
        }
    }
    if (refinementPending_ && capturePhase_ == CapturePhase::None) {
        if (!refinementInitialized_) { refinedCandidates_ = current; refinementInitialized_ = true; }
        else refinedCandidates_.intersect(current);
        refinementPending_ = false;
    }
    std::sort(ranked.begin(), ranked.end(), [](const Candidate &a, const Candidate &b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.bus != b.bus) return a.bus < b.bus;
        if (a.id != b.id) return a.id < b.id;
        if (a.byte != b.byte) return a.byte < b.byte;
        return a.bit < b.bit;
    });
    candidatesModel_->removeRows(0, candidatesModel_->rowCount());
    const QString filter = ui->candidateFilterEdit->text().trimmed();
    int displayed = 0;
    QSet<QString> byteGroups;
    for (const auto &candidate : ranked) {
        if (refinementInitialized_ && !refinedCandidates_.contains(candidate.key)) continue;
        const QString id = QStringLiteral("CAN%1  %2 0x%3").arg(candidate.bus)
            .arg(candidate.extended ? "EXT" : "STD")
            .arg(candidate.id, candidate.extended ? 8 : 3, 16, QLatin1Char('0')).toUpper();
        if (!filter.isEmpty() && !id.contains(filter, Qt::CaseInsensitive) &&
            !QStringLiteral("%1.%2").arg(candidate.byte).arg(candidate.bit).contains(filter)) continue;
        const bool newId = candidate.byte < 0;
        const bool byteView = ui->candidateTypeCombo->currentIndex() == 2 && !newId;
        const QString byteKey = QStringLiteral("%1:%2:%3:%4").arg(candidate.bus).arg(candidate.id)
            .arg(candidate.extended ? 1 : 0).arg(candidate.byte);
        if (byteView && byteGroups.contains(byteKey)) continue;
        byteGroups.insert(byteKey);
        const quint64 sourceKey = (quint64(candidate.bus) << 33) |
            (quint64(candidate.extended) << 32) | candidate.id;
        const auto &baseStats = baseline[sourceKey];
        const auto &actionStats = action[sourceKey];
        const QString bitsText = newId ? QStringLiteral("Новый ID") : byteView ? QStringLiteral("Byte %1 · 8 бит").arg(candidate.byte) :
            QStringLiteral("Byte %1 · bit %2").arg(candidate.byte).arg(candidate.bit);
        const QString baseText = newId ? QStringLiteral("Нет") : byteView ? QStringLiteral("0x%1").arg(baseStats.any[candidate.byte], 2, 16, QLatin1Char('0')).toUpper() :
            QString::number(candidate.base);
        const QString actionText = newId ? candidate.action : byteView ? QStringLiteral("0x%1…0x%2")
            .arg(actionStats.all[candidate.byte], 2, 16, QLatin1Char('0'))
            .arg(actionStats.any[candidate.byte], 2, 16, QLatin1Char('0')).toUpper() : candidate.action;
        QList<QStandardItem *> row;
        for (const QString &value : {QString::number(++displayed), id, bitsText,
                 baseText, actionText,
                 QString::number(candidate.score) + "%"}) {
            auto *item = new QStandardItem(value); item->setEditable(false); row.append(item);
        }
        row[0]->setData(candidate.key, Qt::UserRole);
        candidatesModel_->appendRow(row);
        if (displayed >= 2000) break;
    }
    ui->candidateCountLabel->setText(QStringLiteral("%1 кандидатов").arg(displayed));
    ui->candidateHelpLabel->setText(displayed ?
        "Показаны биты, стабильные в фоне и изменившиеся во время действия. Повтори действие для уточнения." :
        "Совпадений нет. Увеличь длительность записи или проверь выбор шины.");
}

void MainWindow::updateSelectedCandidate()
{
    const auto indexes = ui->candidateTable->selectionModel()->selectedRows();
    if (indexes.isEmpty()) return;
    const int row = indexes.first().row();
    ui->detailIdLabel->setText("ID       " + candidatesModel_->item(row, 1)->text());
    ui->detailBitsLabel->setText("Биты     " + candidatesModel_->item(row, 2)->text());
    ui->detailBaseLabel->setText("Фон      " + candidatesModel_->item(row, 3)->text());
    ui->detailActionLabel->setText("Действие " + candidatesModel_->item(row, 4)->text());
    const QStringList key = candidatesModel_->item(row, 0)->data(Qt::UserRole).toString().split(':');
    if (key.size() != 5) return;
    const int bus = key[0].toInt();
    const quint32 id = key[1].toUInt();
    const bool extended = key[2].toInt() != 0;
    const int byte = key[3].toInt();
    const int bit = key[4].toInt();
    if (byte < 0 || bit < 0) {
        ui->graphPlaceholderLabel->clear();
        ui->graphPlaceholderLabel->setText("Этот CAN ID встретился во время действия и отсутствовал в фоне.");
        return;
    }
    QVector<quint8> values;
    for (const auto &frame : actionFrames_) {
        if (frame.bus == bus && frame.id == id && ((frame.flags & 1) != 0) == extended &&
            !(frame.flags & 2) && frame.data.size() > byte)
            values.append((quint8(frame.data[byte]) >> bit) & 1);
    }
    QPixmap plot(480, 150);
    plot.fill(QColor("#222930"));
    QPainter painter(&plot);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor("#53636B"), 1));
    painter.drawLine(25, 20, 25, 125);
    painter.drawLine(25, 125, 460, 125);
    painter.drawText(5, 34, "1"); painter.drawText(5, 121, "0");
    if (!values.isEmpty()) {
        painter.setPen(QPen(QColor("#93DFD4"), 2));
        QPoint previous(25, values.first() ? 32 : 112);
        for (int x = 26; x <= 460; ++x) {
            const int index = qMin(values.size() - 1, (x - 25) * values.size() / 436);
            const QPoint current(x, values[index] ? 32 : 112);
            painter.drawLine(previous, current);
            previous = current;
        }
    }
    painter.end();
    ui->graphPlaceholderLabel->setText(QString());
    ui->graphPlaceholderLabel->setScaledContents(true);
    ui->graphPlaceholderLabel->setPixmap(plot);
}

void MainWindow::saveSignal()
{
    const auto indexes = ui->candidateTable->selectionModel()->selectedRows();
    if (indexes.isEmpty()) {
        QMessageBox::information(this, "EngineCAN", "Выбери строку кандидата."); return;
    }
    const int row = indexes.first().row();
    bool okay = false;
    const QString name = QInputDialog::getText(this, "Сохранить сигнал", "Название сигнала:",
        QLineEdit::Normal, actionName_.isEmpty() ? "Сигнал" : actionName_, &okay);
    if (!okay || name.trimmed().isEmpty()) return;
    const QString path = QFileDialog::getSaveFileName(this, "Сохранить описание сигнала",
        engineCanDataDirectory() + "/EngineCAN_signal.txt", "Text (*.txt)");
    if (path.isEmpty()) return;
    if (!engineCanOutputPath(path)) {
        QMessageBox::warning(this, "EngineCAN", "Сохраняйте файлы только внутри папки EngineCAN.");
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QMessageBox::warning(this, "EngineCAN", file.errorString()); return;
    }
    const QString body = QStringLiteral("EngineCAN signal: %1\n%2\n%3\nBaseline: %4\nAction: %5\nScore: %6\n")
        .arg(name.trimmed(), candidatesModel_->item(row, 1)->text(),
             candidatesModel_->item(row, 2)->text(), candidatesModel_->item(row, 3)->text(),
             candidatesModel_->item(row, 4)->text(), candidatesModel_->item(row, 5)->text());
    file.write(body.toUtf8());
    ui->statusbar->showMessage("Сигнал сохранён: " + path, 10000);
}

void MainWindow::searchNumeric()
{
    if (analysisFrames_.isEmpty()) {
        QMessageBox::information(this, "EngineCAN", "Сначала запиши поток или открой CAN-лог."); return;
    }
    const qint64 lower = qint64(ui->minValueSpin->value());
    const qint64 upper = qint64(ui->maxValueSpin->value());
    if (lower > upper) {
        QMessageBox::warning(this, "EngineCAN", "Минимум больше максимума."); return;
    }
    const int selectedWidth = ui->bitWidthCombo->currentIndex() + 1;
    struct Hit { quint64 key; quint32 count = 0; qint64 low = 0; qint64 high = 0; };
    QHash<quint64, Hit> hits;
    for (const auto &frame : analysisFrames_) {
        if (frame.flags & 2) continue;
        for (int width = 1; width <= 4; ++width) {
            if (selectedWidth <= 4 && width != selectedWidth) continue;
            for (int offset = 0; offset + width <= frame.data.size(); ++offset) {
                for (int order = 0; order < 2; ++order) {
                    if ((order == 0 && !ui->littleEndianCheck->isChecked()) ||
                        (order == 1 && !ui->bigEndianCheck->isChecked()) ||
                        (width == 1 && order == 1)) continue;
                    quint64 raw = 0;
                    for (int byte = 0; byte < width; ++byte) {
                        const int source = order == 0 ? offset + byte : offset + width - 1 - byte;
                        raw |= quint64(quint8(frame.data[source])) << (8 * byte);
                    }
                    qint64 value = qint64(raw);
                    if (ui->signedCheck->isChecked() && (raw & (quint64(1) << (width * 8 - 1))))
                        value -= qint64(1) << (width * 8);
                    if (value < lower || value > upper) continue;
                    const quint64 key = quint64(frame.id) | (quint64(frame.bus) << 29) |
                        (quint64(offset) << 31) | (quint64(width) << 34) |
                        (quint64(order) << 37) | (quint64(frame.flags & 1) << 38);
                    auto &hit = hits[key];
                    if (!hit.count) { hit.key = key; hit.low = value; hit.high = value; }
                    ++hit.count;
                    hit.low = qMin(hit.low, value); hit.high = qMax(hit.high, value);
                }
            }
        }
    }
    QVector<Hit> ordered;
    ordered.reserve(hits.size());
    for (const auto &hit : hits) ordered.append(hit);
    std::sort(ordered.begin(), ordered.end(), [](const Hit &a, const Hit &b) {
        return a.count > b.count;
    });
    numericModel_->removeRows(0, numericModel_->rowCount());
    numericModel_->setHorizontalHeaderLabels({"CAN ID / шина", "Смещение", "Длина", "Порядок", "Мин", "Макс / попаданий"});
    for (int i = 0; i < qMin(ordered.size(), 1000); ++i) {
        const auto &hit = ordered[i];
        const int bus = int((hit.key >> 29) & 3);
        const int offset = int((hit.key >> 31) & 7);
        const int width = int((hit.key >> 34) & 7);
        const int order = int((hit.key >> 37) & 1);
        const bool extended = ((hit.key >> 38) & 1) != 0;
        const quint32 id = quint32(hit.key & 0x1FFFFFFFU);
        QList<QStandardItem *> row;
        for (const QString &value : {QStringLiteral("CAN%1  %2 0x%3").arg(bus)
                     .arg(extended ? "EXT" : "STD")
                     .arg(id, extended ? 8 : 3, 16, QLatin1Char('0')).toUpper(),
                 QString::number(offset), QString::number(width) + " байт",
                 order ? QStringLiteral("BE") : QStringLiteral("LE"), QString::number(hit.low),
                 QStringLiteral("%1 · %2 раз").arg(hit.high).arg(hit.count)}) {
            auto *item = new QStandardItem(value); item->setEditable(false); row.append(item);
        }
        numericModel_->appendRow(row);
    }
    ui->statusbar->showMessage(QStringLiteral("Числовой поиск: %1 вариантов, показано %2")
        .arg(hits.size()).arg(numericModel_->rowCount()), 10000);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == ui->header || watched == ui->brand || watched == ui->eyebrow) {
        if (event->type() == QEvent::MouseButtonDblClick) {
            isMaximized() ? showNormal() : showMaximized();
            return true;
        }
        if (event->type() == QEvent::MouseButtonPress) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && windowHandle()) {
                windowHandle()->startSystemMove();
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
#ifdef Q_OS_WIN
    Q_UNUSED(eventType)
    auto *msg = static_cast<MSG *>(message);
    if (msg->message == WM_NCHITTEST && !isMaximized()) {
        RECT rect;
        GetWindowRect(msg->hwnd, &rect);
        const int x = GET_X_LPARAM(msg->lParam);
        const int y = GET_Y_LPARAM(msg->lParam);
        constexpr int edge = 8;
        const bool left = x < rect.left + edge;
        const bool right = x >= rect.right - edge;
        const bool top = y < rect.top + edge;
        const bool bottom = y >= rect.bottom - edge;
        if (top && left) *result = HTTOPLEFT;
        else if (top && right) *result = HTTOPRIGHT;
        else if (bottom && left) *result = HTBOTTOMLEFT;
        else if (bottom && right) *result = HTBOTTOMRIGHT;
        else if (left) *result = HTLEFT;
        else if (right) *result = HTRIGHT;
        else if (top) *result = HTTOP;
        else if (bottom) *result = HTBOTTOM;
        else return QMainWindow::nativeEvent(eventType, message, result);
        return true;
    }
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}
