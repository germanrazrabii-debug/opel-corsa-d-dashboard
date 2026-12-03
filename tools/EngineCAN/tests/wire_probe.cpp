#include <QCoreApplication>
#include <QFile>
#include <QTimer>
#include <cstdio>
#include "../usbv2link.h"

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QSerialPort ports[2];
    QFile files[2];
    UsbV2Link a(nullptr, 1), b(nullptr, 2);
    UsbV2Link *parsers[] = {&a, &b};
    quint64 totals[2] = {};
    for (int i = 0; i < 2; ++i) {
        ports[i].setPortName(i == 0 ? "COM7" : "COM4");
        ports[i].setBaudRate(1000000);
        ports[i].setDataBits(QSerialPort::Data8);
        ports[i].setParity(QSerialPort::NoParity);
        ports[i].setStopBits(QSerialPort::OneStop);
        ports[i].setFlowControl(QSerialPort::NoFlowControl);
        files[i].setFileName(QCoreApplication::applicationDirPath() + "/qt-wire-" + ports[i].portName() + ".bin");
        if (!files[i].open(QIODevice::WriteOnly) || !ports[i].open(QIODevice::ReadWrite)) return 2;
        QObject::connect(&ports[i], &QSerialPort::readyRead, &app, [&, i] {
            const auto bytes = ports[i].readAll();
            if (files[i].write(bytes) != bytes.size()) { app.exit(3); return; }
            totals[i] += bytes.size();
            parsers[i]->ingestWireBytes(bytes);
        });
    }
    QTimer sample;
    QObject::connect(&sample, &QTimer::timeout, &app, [&] {
        std::printf("SAMPLE A_bytes=%llu A_errors=%llu B_bytes=%llu B_errors=%llu\n",
            (unsigned long long)totals[0], (unsigned long long)a.parserErrors(),
            (unsigned long long)totals[1], (unsigned long long)b.parserErrors());
        std::fflush(stdout);
    });
    sample.start(5000);
    QTimer::singleShot(60000, &app, [&] {
        for (int i = 0; i < 2; ++i) {
            ports[i].close();
            if (!files[i].flush()) { app.exit(3); return; }
            files[i].close();
            std::printf("FINAL %s bytes=%llu ready=%d errors=%llu\n", ports[i].portName().toUtf8().constData(),
                (unsigned long long)totals[i], parsers[i]->isReady(), (unsigned long long)parsers[i]->parserErrors());
        }
        app.exit(a.parserErrors() || b.parserErrors() || !a.isReady() || !b.isReady() ? 1 : 0);
    });
    return app.exec();
}
