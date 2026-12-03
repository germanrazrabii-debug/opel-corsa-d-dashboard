#include <QCoreApplication>
#include <QTimer>
#include <cstdio>
#include "../usbv2link.h"

// Explicit hardware check. Opens only named ports; never sends CAN requests.
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 3) {
        std::fprintf(stderr, "Usage: enginecan_device_probe PORT_A PORT_B\n");
        return 2;
    }
    UsbV2Link a(nullptr, 1), b(nullptr, 2);
    quint64 frames[2] = {}, hellos[2] = {}, health[2] = {};
    UsbV2Link *links[] = {&a, &b};
    for (int i = 0; i < 2; ++i) {
        auto *link = links[i];
        QObject::connect(link, &UsbV2Link::helloReceived, &app, [&, i](quint8 role, quint64 boot) {
            ++hellos[i];
            std::printf("HELLO role=%u boot=%llu\n", unsigned(role), static_cast<unsigned long long>(boot));
        });
        QObject::connect(link, &UsbV2Link::canFrameReceived, &app, [&, i](const UsbCanFrame &) { ++frames[i]; });
        QObject::connect(link, &UsbV2Link::healthFieldsReceived, &app,
            [&, i](quint8 bus, quint8 flags, const QVector<quint32> &) {
                ++health[i]; std::printf("HEALTH port=%d bus=%u flags=%u\n", i, unsigned(bus), unsigned(flags));
            });
        QObject::connect(link, &UsbV2Link::errorOccurred, &app, [i](const QString &message) {
            std::printf("ERROR port=%d %s\n", i, message.toUtf8().constData());
        });
        std::printf("OPEN port=%s result=%d\n", args[i+1].toUtf8().constData(), link->open(args[i+1]));
    }
    QTimer::singleShot(16000, &app, [&] {
        bool ok = true;
        for (int i = 0; i < 2; ++i) {
            auto *link = links[i];
            std::printf("SUMMARY role=%d open=%d ready=%d hello=%llu health=%llu frames=%llu errors=%llu gaps=%llu\n",
                i+1, link->isOpen(), link->isReady(), static_cast<unsigned long long>(hellos[i]),
                static_cast<unsigned long long>(health[i]), static_cast<unsigned long long>(frames[i]),
                static_cast<unsigned long long>(link->parserErrors()), static_cast<unsigned long long>(link->sequenceGaps()));
            ok &= link->isReady() && hellos[i] > 0 && link->parserErrors() == 0;
            link->close();
        }
        app.exit(ok ? 0 : 1);
    });
    return app.exec();
}
