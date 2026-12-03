#pragma once

#include "../protocol/packet.h"
#include "../state/device_registry.h"

#include <QAbstractListModel>
#include <QVector>

class LogService final : public QAbstractListModel
{
    Q_OBJECT

    Q_PROPERTY(int errorCount READ errorCount NOTIFY errorCountChanged)
    Q_PROPERTY(int capacity READ capacity CONSTANT)

public:
    enum Role
    {
        ReceivedAtRole = Qt::UserRole + 1,
        SourceRole,
        LevelRole,
        PacketIdRole,
        TextRole,
        ErrorRole,
        DebugRole
    };
    Q_ENUM(Role)

    explicit LogService(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int errorCount() const;
    int capacity() const;

    // Called from the existing decoded TCP ingress in the GUI thread.
    void acceptPacket(
        T_CLIENT source,
        const T_Packet& packet,
        qint64 received_at_ms);

signals:
    void errorCountChanged();

private:
    struct Entry
    {
        qint64 received_at_ms = 0;
        QString source;
        QString level;
        quint16 packet_id = 0;
        QString text;
        bool error = false;
        bool debug = false;
    };

    static bool logLevelFor(quint16 id, QString* level, bool* error,
                            bool* debug);
    void append(Entry entry);

    static constexpr int HISTORY_CAPACITY = 512;
    QVector<Entry> entries_;
    int error_count_ = 0;
};
