#ifndef OBDCATALOG_H
#define OBDCATALOG_H

#include <QByteArray>
#include <QString>
#include <QVector>

enum class ObdUse {
    PeriodicRead,
    OneShotRead,
    Command
};

struct ObdCatalogEntry {
    ObdCatalogEntry() = default;
    ObdCatalogEntry(quint8 serviceValue, int parameterValue, QString entryName,
                    ObdUse entryUse, bool isDescribed = true)
        : service(serviceValue), parameter(parameterValue), name(entryName),
          use(entryUse), described(isDescribed) {}
    quint8 service = 0;
    int parameter = -1;
    QString name;
    ObdUse use = ObdUse::OneShotRead;
    bool described = true;
    QByteArray rawPayload;

    QByteArray payload() const;
    QString requestText() const;
};

QVector<ObdCatalogEntry> standardObdCatalog();
bool isReadOnlyObdPayload(const QByteArray &payload);

#endif // OBDCATALOG_H
