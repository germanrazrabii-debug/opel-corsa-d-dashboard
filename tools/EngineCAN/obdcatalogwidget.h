#ifndef OBDCATALOGWIDGET_H
#define OBDCATALOGWIDGET_H

#include "obdcatalog.h"

#include <QWidget>
#include <QVector>
#include <QHash>
#include <QElapsedTimer>

class QStandardItemModel;
class QSortFilterProxyModel;
class QTableView;
class QLineEdit;
class QLabel;
class QPushButton;
class QComboBox;

struct ScheduledObdRequest {
    ObdCatalogEntry entry;
    int intervalMs = 1000;
};

class ObdCatalogWidget final : public QWidget
{
    Q_OBJECT
public:
    explicit ObdCatalogWidget(QWidget *parent = nullptr);
    QVector<ScheduledObdRequest> selectedPeriodic() const;
    quint32 targetCanId() const;
    void setConnected(bool ready);
    void setRecordingAvailable(bool available);
    void setPolling(bool active);
    void setRecording(bool active);
    void setSupportMap(int basePid, quint32 bitmap);
    void setRequestConfirmed(const ObdCatalogEntry &entry);
    int minimumGapMs() const;
    bool calibrating() const { return calibrating_; }
    void responseOutcome(const ObdCatalogEntry &entry, bool success, int elapsedMs);
    void stopCalibration();
    void setStatistics(quint64 frames, quint64 sent, quint64 responses, quint64 timeouts,
                       quint64 sequenceGaps, const QString &healthCounters,
                       const QString &healthDetails, quint64 parserErrors);

signals:
    void selectionChanged();
    void startPollingRequested();
    void stopPollingRequested();
    void startRecordingRequested();
    void stopRecordingRequested();
    void sendOnceRequested(const ObdCatalogEntry &entry);
    void discoverRequested();

private:
    void saveProfile();
    void loadProfile();
    void addCustomRequest();
    void updateCount();
    void autoSave();
    void autoLoad();
    void calibrationSend();
    void finishCalibration();
    void appendEntry(int index, int intervalMs = 1000, bool checked = false);
    int appendCustomPayload(const QByteArray &payload);

    QVector<ObdCatalogEntry> entries_;
    QStandardItemModel *model_ = nullptr;
    QSortFilterProxyModel *filter_ = nullptr;
    QTableView *table_ = nullptr;
    QLineEdit *search_ = nullptr;
    QLineEdit *custom_ = nullptr;
    QComboBox *targetCanId_ = nullptr;
    QLabel *count_ = nullptr;
    QLabel *statistics_ = nullptr;
    QPushButton *startPolling_ = nullptr;
    QPushButton *stopPolling_ = nullptr;
    QPushButton *startRecording_ = nullptr;
    QPushButton *stopRecording_ = nullptr;
    QPushButton *sendOnce_ = nullptr;
    QPushButton *discover_ = nullptr;
    bool connected_ = false;
    bool recordingAvailable_ = false;
    bool polling_ = false;
    bool recording_ = false;
    QComboBox *supportFilter_ = nullptr;
    QLabel *activity_ = nullptr, *calibrationState_ = nullptr;
    class QSpinBox *globalGap_ = nullptr, *calStart_ = nullptr, *calMin_ = nullptr, *calStep_ = nullptr, *calRepeats_ = nullptr;
    QPushButton *calibrate_ = nullptr, *applyCalibration_ = nullptr;
    QPushButton *globalCalibrate_ = nullptr;
    bool loading_ = false, calibrating_ = false;
    int calibrationGap_ = 1000, calibrationBest_ = -1, calibrationSamples_ = 0;
    quint64 calibrationGeneration_ = 0;
    ObdCatalogEntry calibrationEntry_;
    QVector<ObdCatalogEntry> calibrationSequence_;
    bool calibrationGlobal_ = false;
    int calibrationIndex_ = 0;
    QElapsedTimer calibrationClock_;
    QHash<QString,int> calibrated_;
};

#endif // OBDCATALOGWIDGET_H
