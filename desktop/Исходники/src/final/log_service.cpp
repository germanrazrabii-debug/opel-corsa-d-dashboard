#include "log_service.h"

#include <QDateTime>

LogService::LogService(QObject* parent)
    : QAbstractListModel(parent)
{
}

int LogService::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : entries_.size();
}

QVariant LogService::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= entries_.size())
        return {};

    const Entry& entry = entries_.at(index.row());
    switch (role)
    {
    case ReceivedAtRole:
        return QDateTime::fromMSecsSinceEpoch(entry.received_at_ms);
    case SourceRole:
        return entry.source;
    case LevelRole:
        return entry.level;
    case PacketIdRole:
        return entry.packet_id;
    case TextRole:
        return entry.text;
    case ErrorRole:
        return entry.error;
    case DebugRole:
        return entry.debug;
    default:
        return {};
    }
}

QHash<int, QByteArray> LogService::roleNames() const
{
    return {
        {ReceivedAtRole, "receivedAt"},
        {SourceRole, "source"},
        {LevelRole, "level"},
        {PacketIdRole, "packetId"},
        {TextRole, "text"},
        {ErrorRole, "isError"},
        {DebugRole, "isDebug"}
    };
}

int LogService::errorCount() const
{
    return error_count_;
}

int LogService::capacity() const
{
    return HISTORY_CAPACITY;
}

void LogService::acceptPacket(
    T_CLIENT source,
    const T_Packet& packet,
    qint64 received_at_ms)
{
    // The product requirement is the central CAN-ESP32 log.  Do not turn
    // generic client telemetry into a second uncontrolled application log.
    if (source != T_CLIENT::CAN)
        return;

    QString level;
    bool error = false;
    bool debug = false;
    if (!logLevelFor(packet.id, &level, &error, &debug))
        return;

    const auto* bytes = reinterpret_cast<const char*>(packet.value.data());
    const QString text = packet.value.empty()
        ? QString()
        : QString::fromUtf8(bytes, static_cast<qsizetype>(packet.value.size()));
    append({
        received_at_ms,
        QStringLiteral("CAN"),
        level,
        packet.id,
        text,
        error,
        debug
    });
}

bool LogService::logLevelFor(
    quint16 id,
    QString* level,
    bool* error,
    bool* debug)
{
    *error = false;
    *debug = false;
    switch (id)
    {
    case TelemetryIds::INFO_LOG:
        *level = QStringLiteral("info");
        return true;
    case TelemetryIds::WARNING_LOG:
        *level = QStringLiteral("warning");
        return true;
    case TelemetryIds::ERROR_LOG:
        *level = QStringLiteral("error");
        *error = true;
        return true;
    case TelemetryIds::DEBUG_LOG:
        *level = QStringLiteral("debug");
        *debug = true;
        return true;
    case TelemetryIds::CRITICAL_LOG:
        *level = QStringLiteral("critical");
        *error = true;
        return true;
    default:
        return false;
    }
}

void LogService::append(Entry entry)
{
    if (entries_.size() == HISTORY_CAPACITY)
    {
        const bool removed_error = entries_.front().error;
        beginRemoveRows(QModelIndex(), 0, 0);
        entries_.removeFirst();
        endRemoveRows();
        if (removed_error)
        {
            --error_count_;
            emit errorCountChanged();
        }
    }

    const int row = entries_.size();
    beginInsertRows(QModelIndex(), row, row);
    const bool added_error = entry.error;
    entries_.append(std::move(entry));
    endInsertRows();
    if (added_error)
    {
        ++error_count_;
        emit errorCountChanged();
    }
}
