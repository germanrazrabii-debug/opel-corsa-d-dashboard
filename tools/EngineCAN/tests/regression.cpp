#include <QtWidgets>
#include <cstdio>
#define private public
#include "../mainwindow.h"
#include "../diagnosticlog.h"
#undef private

static bool check(bool condition, const char *name)
{
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", name);
    return condition;
}

static UsbCanFrame frame(const QByteArray &bytes, quint8 flags = 0)
{
    UsbCanFrame f;
    f.id = 0x123;
    f.flags = flags;
    f.dlc = quint8(bytes.size());
    f.data = bytes;
    return f;
}

static UsbCanFrame reply(const QByteArray &bytes, quint8 flags = 0)
{
    auto f = frame(bytes, flags);
    f.id = 0x7E8;
    return f;
}

static void pending(MainWindow &w, bool sent = true)
{
    w.pending_.clear();
    w.activeCorrelation_ = 17;
    MainWindow::PendingRequest p;
    p.entry = ObdCatalogEntry(1, 0x0C, "RPM", ObdUse::PeriodicRead);
    p.canData = QByteArray::fromHex("02010C0000000000");
    p.canId = 0x7E0;
    p.txSent = sent;
    p.nonce = ++w.requestNonce_;
    p.deadlineMs = w.clock_.elapsed() + 1000;
    w.pending_.insert(17, p);
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    MainWindow w;
    w.viewTimer_->stop();
    bool ok = true;
    const int custom = w.obdCatalog_->appendCustomPayload(QByteArray::fromHex("1101"));
    ok &= check(w.obdCatalog_->entries_[custom].use == ObdUse::Command,
                "ECUReset is not classified as a read");
    const auto hello = QByteArray::fromHex(
        "A79425000F01000088776655443322110807060504030201"
        "11223344556677880101C8000020A10700E3D9A362");
    w.link_->ingestWireBytes(hello);
    QByteArray health(84, 0);
    health[0] = 2; health[1] = 5;
    w.link_->handleControl(0xD4, health);
    ok &= check(w.link_->busHealthy(0), "healthy CAN0 snapshot accepted");
    QByteArray lifecycle(20, 0);
    lifecycle[0] = 3; lifecycle[1] = 5;
    w.link_->handleControl(0xE4, lifecycle);
    ok &= check(!w.link_->busHealthy(0), "recovery event revokes stale health");

    pending(w);
    w.handleFrame(reply(QByteArray::fromHex("00410C0000000000")));
    ok &= check(w.activeCorrelation_ == 17, "zero-length response rejected");
    w.handleFrame(reply(QByteArray::fromHex("04410C1234000000"), 1));
    ok &= check(w.activeCorrelation_ == 17, "extended response rejected");
    w.handleFrame(reply(QByteArray::fromHex("1014490201313233")));
    ok &= check(w.activeCorrelation_ == 17, "ISO-TP first frame stays incomplete");
    w.handleFrame(reply(QByteArray::fromHex("04410C1234000000")));
    ok &= check(w.activeCorrelation_ == 0 && w.obdResponses_ == 1,
                "complete standard response counted once");

    pending(w, false);
    w.handleFrame(reply(QByteArray::fromHex("037F011100000000")));
    ok &= check(w.activeCorrelation_ == 17 && w.pending_[17].negativeReply,
                "negative ECU response retains pending TX_RESULT");
    const auto sentBefore = w.txSent_;
    w.handleTxResult({17, 0, 0x7E0, 123});
    ok &= check(w.activeCorrelation_ == 0 && w.txSent_ == sentBefore + 1,
                "late SENT still counted after negative ECU response");

    pending(w);
    w.pending_[17].entry = ObdCatalogEntry(9, 2, "VIN", ObdUse::OneShotRead);
    w.pending_[17].isoResponder = 0x7E8;
    w.pending_[17].isoTotal = 20;
    w.pending_[17].isoData = QByteArray::fromHex("490201313233");
    w.pending_[17].isoSequence = 1;
    const auto beforeVin = w.obdResponses_;
    w.handleFrame(reply(QByteArray::fromHex("2234353637383941")));
    ok &= check(w.activeCorrelation_ == 17, "out-of-sequence ISO-TP CF ignored");
    w.handleFrame(reply(QByteArray::fromHex("2134353637383941")));
    ok &= check(w.activeCorrelation_ == 17, "first CF remains incomplete");
    w.handleFrame(reply(QByteArray::fromHex("2242434445464748")));
    ok &= check(w.activeCorrelation_ == 0 && w.obdResponses_ == beforeVin + 1,
                "complete VIN ISO-TP message counted only after final CF");

    pending(w);
    w.pending_[17].canId = 0x7DF;
    const auto beforeMultiple = w.obdResponses_;
    w.handleFrame(reply(QByteArray::fromHex("04410C1234000000")));
    auto secondEcu = reply(QByteArray::fromHex("04410C5678000000"));
    secondEcu.id = 0x7E9;
    w.handleFrame(secondEcu);
    ok &= check(w.activeCorrelation_ == 17 && w.obdResponses_ == beforeMultiple + 2 &&
                w.pending_[17].responders.size() == 2,
                "functional request keeps separate ECU responses until its deadline");

    pending(w, false);
    w.pending_[17].deadlineMs = w.clock_.elapsed() - 1;
    const auto beforeTimeout = w.obdTimeouts_;
    w.schedulePendingTimeout(17, w.pending_[17].nonce, 1);
    QEventLoop timeoutLoop;
    QTimer::singleShot(20, &timeoutLoop, &QEventLoop::quit);
    timeoutLoop.exec();
    ok &= check(w.activeCorrelation_ == 0 && w.pending_.contains(17) &&
                w.pending_[17].replyTimedOut && w.obdTimeouts_ == beforeTimeout + 1,
                "ECU timeout releases the poll slot but retains pending USB TX_RESULT");
    const auto beforeLateSent = w.txSent_;
    w.handleTxResult({17, 0, 0x7E0, 456});
    ok &= check(!w.pending_.contains(17) && w.txSent_ == beforeLateSent + 1,
                "late SENT is still counted after ECU timeout");

    w.healthCounters_[0].seen = true;
    w.healthCounters_[0].overflow = 2;
    w.healthCounters_[0].raw = 3;
    w.healthCounters_[0].transport = 5;
    w.refreshView();
    ok &= check(w.obdCatalog_->statistics_->text().contains("overflow=2, raw=3, transport=5") &&
                w.obdCatalog_->statistics_->text().contains("категории потерь не суммируются"),
                "overlapping HEALTH counters are displayed separately");

    w.baselineFrames_ = {frame(QByteArray(1, 0))};
    w.actionFrames_ = {frame(QByteArray(1, 1), 1)};
    w.refinedCandidates_.clear();
    w.refinementInitialized_ = false;
    w.refinementPending_ = true;
    w.updateCandidates();
    ok &= check(w.candidatesModel_->rowCount() == 1 &&
                w.candidatesModel_->item(0, 1)->text().contains("EXT"),
                "standard and extended IDs remain separate");
    w.actionFrames_ = {frame(QByteArray(1, 1))};
    w.refinedCandidates_.clear();
    w.refinementInitialized_ = false;
    w.refinementPending_ = true;
    w.updateCandidates();
    w.actionFrames_ = {frame(QByteArray(1, 2))};
    w.refinementPending_ = true;
    w.updateCandidates();
    w.updateCandidates();
    ok &= check(w.refinementInitialized_ && w.refinedCandidates_.isEmpty() &&
                w.candidatesModel_->rowCount() == 0,
                "empty refinement intersection stays empty");
    w.actionFrames_ = {frame(QByteArray(1, 1))};
    w.updateCandidates();
    ok &= check(w.refinedCandidates_.isEmpty() && w.candidatesModel_->rowCount() == 0,
                "view refresh does not reset the empty intersection");

    QTemporaryDir shutdownFiles(app.applicationDirPath() + "/shutdown-test-XXXXXX");
    auto &diagnostics = DiagnosticLog::instance();
    ok &= check(shutdownFiles.isValid() &&
                diagnostics.startInDirectory(shutdownFiles.filePath("diagnostics")),
                "isolated shutdown diagnostics opens");
    quint64 finalGaps = 0, finalErrors = 0;
    QObject::connect(w.link_, &UsbV2Link::sessionEnding, &app,
                     [&](quint64 gaps, quint64 errors) { finalGaps = gaps; finalErrors = errors; });
    w.link_->sequenceGaps_ = 42;
    w.link_->parserErrors_ = 23;
    w.link_->close();
    ok &= check(finalGaps == 42 && finalErrors == 23 && w.link_->sequenceGaps() == 0 &&
                w.link_->parserErrors() == 0, "USB end snapshot precedes counter reset");
    {
        MainWindow closing;
        ok &= check(closing.recorder_.start(shutdownFiles.filePath("active.csv")) &&
                    closing.recorder_.appendRx(frame(QByteArray::fromHex("1234"))),
                    "capture active when window is destroyed");
    }
    {
        MainWindow failing;
        const QString filePath = shutdownFiles.filePath("active.csv");
        failing.recorder_.file_.setFileName(filePath);
        ok &= check(failing.recorder_.file_.open(QIODevice::ReadOnly),
                    "simulate capture final write failure");
        failing.recorder_.pending_ = "unwritten\n";
    }
    diagnostics.stop();
    QFile journal(diagnostics.path());
    ok &= check(journal.open(QIODevice::ReadOnly), "shutdown journal is readable");
    int index = 0, savedAt = -1, failureAt = -1, appStopAt = -1;
    bool finalCountersLogged = false;
    while (!journal.atEnd()) {
        const auto row = QJsonDocument::fromJson(journal.readLine()).object();
        if (row["category"] == "recording" && row["event"] == "stop" && row["saved"].toBool())
            savedAt = index;
        if (row["category"] == "recording" && row["event"] == "stop_failed" &&
            !row["error"].toString().isEmpty()) failureAt = index;
        if (row["category"] == "app" && row["event"] == "stop") appStopAt = index;
        if (row["category"] == "usb" && row["event"] == "session_end" &&
            row["sequence_gaps"] == "42" && row["parser_errors"] == "23")
            finalCountersLogged = true;
        ++index;
    }
    ok &= check(savedAt >= 0 && failureAt > savedAt && appStopAt > failureAt,
                "capture success and final flush failure are logged before app stop");
    ok &= check(finalCountersLogged, "final USB loss counters reach the journal");

    if (ok) std::puts("PASS: GUI regression scenarios including recording shutdown diagnostics");
    return ok ? 0 : 1;
}
