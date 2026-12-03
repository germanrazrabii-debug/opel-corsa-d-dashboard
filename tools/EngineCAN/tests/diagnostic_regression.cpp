#include <QtCore>
#include <cstdio>
#define private public
#include "../diagnosticlog.h"
#include "../canlogrecorder.h"
#undef private

namespace {
constexpr int limit = 10 * 1024 * 1024;
bool check(bool condition, const char *message)
{
    if (!condition) std::fprintf(stderr, "FAIL: %s\n", message);
    return condition;
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QList<QJsonObject> records(const QString &path, bool &okay)
{
    QList<QJsonObject> result;
    QFile file(path);
    okay &= check(file.open(QIODevice::ReadOnly), "journal readable");
    while (!file.atEnd()) {
        const auto document = QJsonDocument::fromJson(file.readLine());
        okay &= check(document.isObject(), "every journal row is a complete JSON object");
        if (document.isObject()) result.append(document.object());
    }
    return result;
}

QByteArray fullFile()
{
    return QByteArray("{\"seed\":\"") + QByteArray(limit - 512, 'x') + "\"}\n";
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 4 && args[1] == "--writer") {
        DiagnosticLog writer;
        writer.startInDirectory(args[2]);
        for (int index = 0; index < 40; ++index) {
            writer.write("test", "parallel", {{"writer", args[3]}, {"index", index},
                         {"padding", QString(40000, QLatin1Char('x'))}});
        }
        int attempts = 40;
        bool completed = false;
        for (int retry = 0; retry < 100; ++retry) {
            writer.write("test", "writer_done", {{"writer", args[3]},
                         {"attempts_before_done", attempts}});
            if (writer.error().isEmpty()) { completed = true; break; }
            ++attempts;
            QThread::msleep(10);
        }
        if (!completed) {
            std::fprintf(stderr, "Writer failed to recover: %s\n", qPrintable(writer.error()));
            return 3;
        }
        writer.stop();
        return writer.error().isEmpty() ? 0 : 4;
    }

    bool okay = true;
    QTemporaryDir temporary(app.applicationDirPath() + "/diagnostic-test-XXXXXX");
    okay &= check(temporary.isValid(), "test data stays in EngineCAN build directory");

    const QString damagedDir = temporary.filePath("damaged");
    QDir().mkpath(damagedDir);
    const QString damagedPath = damagedDir + "/enginecan.jsonl";
    okay &= check(writeFile(damagedPath, "{\"event\":\"preserved\"}\n{\"event\":"),
                  "create journal interrupted during a write");
    DiagnosticLog repaired;
    okay &= check(repaired.startInDirectory(damagedDir), "open interrupted journal");
    repaired.write("test", "after_crash");
    repaired.stop();
    const auto repairedRows = records(damagedPath, okay);
    okay &= check(repairedRows.size() == 3 && repairedRows[0]["event"] == "preserved" &&
                  repairedRows[1]["event"] == "after_crash" &&
                  repairedRows[1]["repaired_tail_bytes"].toInteger() == 9,
                  "partial tail is removed without losing next startup event");

    const QString rotationDir = temporary.filePath("rotation");
    DiagnosticLog rotation;
    okay &= check(rotation.startInDirectory(rotationDir), "rotation journal starts");
    okay &= check(writeFile(rotation.path(), fullFile()) &&
                  writeFile(rotation.path() + ".3", "{}\n"), "seed journal near rotation limit");
    QDir().mkpath(rotation.path() + ".4");
    const QString blocker = rotation.path() + ".4/blocker";
    okay &= check(writeFile(blocker, "occupied"), "create temporary archive obstruction");
    rotation.write("test", "blocked", {{"padding", QString(2000, QLatin1Char('x'))}});
    okay &= check(!rotation.error().isEmpty(), "rotation failure is visible");
    QFile::remove(blocker);
    QDir().rmdir(rotation.path() + ".4");
    rotation.write("test", "recovered", {{"padding", QString(2000, QLatin1Char('x'))}});
    okay &= check(rotation.error().isEmpty(), "journal resumes after obstruction is removed");
    rotation.stop();
    const auto recoveredRows = records(rotation.path(), okay);
    okay &= check(!recoveredRows.isEmpty() && recoveredRows[0]["event"] == "recovered" &&
                  recoveredRows[0]["events_dropped_before"] == "1",
                  "recovery reports the skipped diagnostic event");

    const QString retryDir = temporary.filePath("retry");
    QDir().mkpath(retryDir + "/enginecan.jsonl");
    DiagnosticLog retry;
    okay &= check(!retry.startInDirectory(retryDir) && !retry.path().isEmpty(),
                  "startup failure retains a known journal path");
    QDir().rmdir(retry.path());
    retry.write("test", "startup_recovered");
    okay &= check(retry.error().isEmpty(), "startup open failure is retried automatically");
    retry.stop();
    const auto retryRows = records(retry.path(), okay);
    okay &= check(retryRows.size() == 2 && retryRows[0]["event"] == "startup_recovered",
                  "events can be recorded after startup recovery");

    const QString parallelDir = temporary.filePath("parallel");
    QDir().mkpath(parallelDir);
    const QString parallelPath = parallelDir + "/enginecan.jsonl";
    okay &= check(writeFile(parallelPath, fullFile()), "seed shared journal near limit");
    QProcess first, second;
    first.start(app.applicationFilePath(), {"--writer", parallelDir, "A"});
    second.start(app.applicationFilePath(), {"--writer", parallelDir, "B"});
    const bool firstDone = first.waitForFinished(20000);
    const bool secondDone = second.waitForFinished(20000);
    okay &= check(firstDone && secondDone && first.exitStatus() == QProcess::NormalExit &&
                  second.exitStatus() == QProcess::NormalExit &&
                  first.exitCode() == 0 && second.exitCode() == 0,
                  "two processes append and rotate without handle conflicts");
    QSet<int> indices[2];
    quint64 dropped[2] = {0, 0};
    int expected[2] = {-1, -1};
    const auto sharedFiles = QDir(parallelDir).entryList({"enginecan.jsonl*"}, QDir::Files);
    for (const auto &name : sharedFiles) {
        const QString path = parallelDir + '/' + name;
        okay &= check(QFileInfo(path).size() <= limit, "rotated files stay within size limit");
        for (const auto &row : records(path, okay)) {
            if (row["writer"] != "A" && row["writer"] != "B") continue;
            const int writer = row["writer"] == "A" ? 0 : 1;
            dropped[writer] += row["events_dropped_before"].toString().toULongLong();
            if (row["event"] == "parallel") indices[writer].insert(row["index"].toInt());
            if (row["event"] == "writer_done") expected[writer] = row["attempts_before_done"].toInt();
        }
    }
    okay &= check(expected[0] >= 40 && expected[1] >= 40 &&
                  quint64(indices[0].size()) + dropped[0] == quint64(expected[0]) &&
                  quint64(indices[1].size()) + dropped[1] == quint64(expected[1]) &&
                  QFile::exists(parallelPath + ".1"),
                  "shared rotation keeps complete rows and accounts for all contention losses");

    CanLogRecorder recorder;
    const QString readOnlyPath = temporary.filePath("readonly.csv");
    okay &= check(writeFile(readOnlyPath, "existing") &&
                  (recorder.file_.setFileName(readOnlyPath), recorder.file_.open(QIODevice::ReadOnly)),
                  "simulate a sink that opens but rejects the capture header");
    recorder.pending_ = "header\n";
    okay &= check(!recorder.writeHeader() && !recorder.isRecording() &&
                  recorder.pending_.isEmpty() && !recorder.errorString().isEmpty(),
                  "failed header closes capture and preserves failure reason");
    okay &= check(recorder.start(temporary.filePath("retry.csv")) && recorder.stop(),
                  "capture can restart after failed header");

    if (okay) std::puts("PASS: diagnostic recovery, crash tail, shared rotation and failed capture header");
    else {
        temporary.setAutoRemove(false);
        std::fprintf(stderr, "Retained test data: %s\n", qPrintable(temporary.path()));
    }
    return okay ? 0 : 1;
}
