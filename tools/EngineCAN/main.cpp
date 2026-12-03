#include "mainwindow.h"
#include "diagnosticlog.h"

#include <QApplication>
#include <QMessageBox>
#include <QSysInfo>
#include <QTimer>

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    a.setApplicationName("EngineCAN");
    a.setApplicationVersion("0.3.0-20261102-CTX1");
    auto &log = DiagnosticLog::instance();
    if (!log.start())
        QMessageBox::warning(nullptr, QStringLiteral("EngineCAN · диагностика"), log.error());
    log.write(QStringLiteral("app"), QStringLiteral("start"), {
        {QStringLiteral("exe"), QCoreApplication::applicationFilePath()},
        {QStringLiteral("version"), QCoreApplication::applicationVersion()},
        {QStringLiteral("os"), QSysInfo::prettyProductName()},
        {QStringLiteral("qt"), QString::fromLatin1(qVersion())},
        {QStringLiteral("build_compiler_local"), QStringLiteral(__DATE__ " " __TIME__)},
        {QStringLiteral("log_path"), log.path()}
    });
    int result = 0;
    {
        MainWindow w;
        const bool smoke=a.arguments().contains("--smoke-test");
        if(smoke)QTimer::singleShot(1500,&a,&QApplication::quit);
        else w.show();
        result = QApplication::exec();
    }
    // Window destruction finishes CAN recording and disconnects links while diagnostics is active.
    log.stop();
    return result;
}
