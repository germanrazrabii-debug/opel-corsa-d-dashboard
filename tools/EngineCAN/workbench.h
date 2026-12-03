#pragma once
#include <QtWidgets>
#include <functional>
#include "scanengine.h"

// Stateful analysis and explicit raw-transmission tools. No jobs resume on startup.
class Workbench final : public QObject {
    Q_OBJECT
public:
    explicit Workbench(QTabWidget *tabs, QObject *parent = nullptr);
    void ingest(const UsbCanFrame &frame, bool live = true);
    void setBackground(const QVector<UsbCanFrame> &frames);
    void clearInput(bool keepScan = false);
    void setOfflineFrames(const QVector<UsbCanFrame> &frames);
    void setAvailable(bool available);
    void txResult(quint8 bus, const UsbTxResult &result);
    void abort(const QString &reason);
    bool busy() const { return waiting_ || running_; }
    std::function<quint32(const UsbCanFrame &)> transmit;
    std::function<bool(quint8)> supported;
    std::function<bool()> usesNetwork;
    QString transmitError;
    QWidget *backgroundPage = nullptr;
    QLabel *captureStatus = nullptr;
    QLabel *sieveStatus = nullptr;
    QLabel *globalStatus = nullptr;
    QVBoxLayout *backgroundLayout = nullptr;
private:
    struct Job { UsbCanFrame frame; quint32 replyId=0; QByteArray reply, mask; int timeout=1000; bool replyExtended=false; };
    QHash<QString,UsbCanFrame> latest_;
    QSet<QString> background_;
    CanScanEngine scan_;
    QLineEdit *scanId_, *scanValue_, *scanUpper_;
    QComboBox *scanBus_, *scanType_, *scanMode_, *scanOrder_;
    QCheckBox *scanSigned_, *scanHex_, *scanFirst_, *scanBackground_;
    QTableWidget *scanTable_;
    QLabel *scanStatus_;
    QPushButton *next_, *undo_;
    QComboBox *historyId_;
    QTableWidget *historyTable_, *frequencyTable_, *byteTable_;
    QVector<UsbCanFrame> history_;
    QVector<UsbCanFrame> offline_;
    QHash<QString,int> frequencies_;
    quint64 historyTotal_=0;
    QString selectedHistory_;
    int historyByte_ = -1;
    bool historyDirty_=false;
    QComboBox *rawBus_, *saved_;
    QLineEdit *rawName_, *rawId_, *rawData_, *replyId_, *replyData_;
    QCheckBox *rawExtended_, *rawRtr_, *replyExtended_;
    QSpinBox *rawDlc_, *timeout_;
    QLabel *rawState_, *sweepState_, *lampState_;
    QTableWidget *txTable_;
    QLineEdit *idFrom_, *idTo_;
    QSpinBox *idStep_, *sweepByte_, *byteFrom_, *byteTo_, *byteStep_, *repeat_, *gap_;
    QSpinBox *lampGroupFrom_, *lampGroupTo_, *lampBitFrom_, *lampBitTo_;
    QCheckBox *lampMask_;
    QJsonArray savedRequests_;
    QElapsedTimer clock_;
    QTimer tick_;
    Job current_;
    quint32 currentCorrelation_=0;
    quint64 sent_=0, replies_=0, misses_=0;
    qint64 deadline_=0, lastSend_=-100000;
    quint64 requestStartUs_=0;
    bool waiting_=false, running_=false, sentConfirmed_=false, networkQueued_=false;
    bool replyMatched_=false;
    QString replyDescription_;
    QString operation_;
    bool captureInputsFrozen_ = false;
    quint32 cursorId_=0, endId_=0;
    int cursorByte_=0, endByte_=0, repeatsLeft_=0, repeatCount_=1;
    bool lampSweep_=false;
    int lampGroup_=1,lampBit_=0;
    QVector<QPushButton*> txButtons_;
    Job parseJob(bool &ok);
    void saveState();
    void loadState();
    void fillSaved();
    void sendJob(const Job &job, const QString &operation);
    void finish(const QString &status);
    void tick();
    void scan(bool next);
    void renderScan();
    void renderHistory();
    void exportHistory();
    void startSweep(bool lamps);
    void sendSweep();
    void lamp(const QByteArray &bytes, const QString &name);
    void resultRow(const QString &status);
};
