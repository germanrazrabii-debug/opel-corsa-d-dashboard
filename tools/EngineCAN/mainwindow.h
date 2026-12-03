#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QVector>
#include "obdcatalogwidget.h"
#include "canlogrecorder.h"
#include "usbv2link.h"
#include "gvretlink.h"

class QStandardItemModel;
class QTimer;
class QSpinBox;
class Workbench;
class QSortFilterProxyModel;

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;

private:
    struct PollItem {
        ScheduledObdRequest request;
        qint64 nextDueMs = 0;
    };
    struct PendingRequest {
        ObdCatalogEntry entry;
        QByteArray canData;
        quint32 canId = 0x7DF;
        qint64 launchedMs = 0;
        quint64 launchedMonotonicUs = 0;
        bool txSent = false;
        bool viaNetwork = false;
        bool replyMatched = false;
        bool replyTimedOut = false;
        bool negativeReply = false;
        int replyLatencyMs = -1;
        quint64 nonce = 0;
        qint64 deadlineMs = 0;
        quint32 isoResponder = 0;
        int isoTotal = 0;
        int isoSequence = 1;
        QByteArray isoData;
        QSet<quint32> responders;
    };
    struct HealthCounters {
        bool seen = false;
        quint32 overflow = 0;
        quint32 raw = 0;
        quint32 transport = 0;
        quint32 parserErrors = 0;
        quint32 busOff = 0;
        bool extended = false;
        quint32 uartDrops = 0;
        quint32 uartWriteFailures = 0;
        quint8 stateFlags = 0;
        QVector<quint32> fields;
    };

    void connectCan();
    void startPolling();
    void startDiscovery();
    void stopPolling();
    void pollTick();
    void sendOnce(const ObdCatalogEntry &entry);
    void schedulePendingTimeout(quint32 correlation, quint64 nonce, int delayMs);
    void startRecording();
    void stopRecording();
    void handleFrame(const UsbCanFrame &frame);
    void handleTxResult(const UsbTxResult &result);
    void refreshView();
    void updateConnectionState();
    void disconnectCan();
    void openLog();
    void exportLog();
    void beginCapture(bool baseline);
    void endCapture();
    void updateCandidates();
    void searchNumeric();
    void updateSelectedCandidate();
    void saveSignal();
    void setupWorkbench();
    void updateCaptureState();
    bool canTransmit() const;

    Ui::MainWindow *ui;
    ObdCatalogWidget *obdCatalog_ = nullptr;
    UsbV2Link *link_ = nullptr;
    UsbV2Link *linkB_ = nullptr;
    GvretLink *network_ = nullptr;
    QStandardItemModel *candidatesModel_ = nullptr;
    QStandardItemModel *numericModel_ = nullptr;
    QStandardItemModel *framesModel_ = nullptr;
    QSortFilterProxyModel *liveProxy_ = nullptr;
    Workbench *workbench_ = nullptr;
    QHash<QString,QByteArray> liveSeen_;
    QHash<quint64,UsbCanFrame> rawPending_;
    qint64 captureStartedMs_ = 0;
    qint64 captureElapsedMs_ = 0;
    QString captureStartedWall_;
    qint64 recordingStartedMs_ = 0;
    QTimer *pollTimer_ = nullptr;
    QTimer *viewTimer_ = nullptr;
    QTimer *diagnosticTimer_ = nullptr;
    CanLogRecorder recorder_;
    QElapsedTimer clock_;
    QVector<PollItem> pollItems_;
    int nextPollIndex_ = 0;
    QHash<quint32, PendingRequest> pending_;
    QHash<quint32, quint32> flowControlFor_;
    quint32 activeCorrelation_ = 0;
    quint32 networkCorrelation_ = 0;
    quint64 requestNonce_ = 0;
    qint64 lastTxMs_ = -1000;
    int discoveryNextPid_ = -1;
    bool discoveryActive_ = false;
    quint64 framesReceived_ = 0;
    quint64 previousFrameCount_ = 0;
    quint64 txSent_ = 0;
    quint64 obdResponses_ = 0;
    quint64 obdTimeouts_ = 0;
    HealthCounters healthCounters_[3];
    QSet<quint64> activeIds_;
    QVector<UsbCanFrame> displayQueue_;
    QVector<UsbCanFrame> analysisFrames_;
    QVector<UsbCanFrame> baselineFrames_;
    QVector<UsbCanFrame> actionFrames_;
    QSet<QString> refinedCandidates_;
    bool refinementInitialized_ = false;
    bool refinementPending_ = false;
    QString importedLogPath_;
    QString actionName_;
    enum class CapturePhase { None, Baseline, Action } capturePhase_ = CapturePhase::None;
    bool networkMode_ = false;
    bool shuttingDown_ = false;
    bool analysisBufferWrapped_ = false;
    QSpinBox *captureDurationSpin_ = nullptr;
    quint64 captureGeneration_ = 0;
    quint64 logImportGeneration_ = 0;
};
#endif // MAINWINDOW_H
