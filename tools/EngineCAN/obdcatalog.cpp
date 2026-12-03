#include "obdcatalog.h"

#include <QHash>

bool isReadOnlyObdPayload(const QByteArray &payload)
{
    if (payload.isEmpty() || payload.size() > 7) return false;
    const quint8 service = quint8(payload[0]);
    const quint8 parameter = payload.size() > 1 ? quint8(payload[1]) : 0;
    switch (service) {
    case 0x01: return payload.size() == 2 && parameter <= 0xC8;
    case 0x02: return payload.size() == 2 && parameter == 0;
    case 0x03: case 0x05: case 0x07: case 0x0A: return payload.size() == 1;
    case 0x06: return payload.size() == 2 &&
        (parameter == 0 || (parameter >= 0xA2 && parameter <= 0xA5));
    case 0x09: return payload.size() == 2 && parameter <= 0x0B;
    default: return false;
    }
}

QByteArray ObdCatalogEntry::payload() const
{
    if (!rawPayload.isEmpty()) return rawPayload;
    QByteArray result(1, static_cast<char>(service));
    if (parameter >= 0) {
        result.append(static_cast<char>(parameter));
    }
    return result;
}

QString ObdCatalogEntry::requestText() const
{
    if (!rawPayload.isEmpty()) return QString::fromLatin1(rawPayload.toHex(' ').toUpper());
    const QString prefix = QStringLiteral("%1").arg(service, 2, 16, QLatin1Char('0')).toUpper();
    return parameter < 0 ? prefix : prefix + QStringLiteral(" %1").arg(parameter, 2, 16, QLatin1Char('0')).toUpper();
}

namespace {
QString mode01Name(int pid)
{
    static const QHash<int, QString> names = {
        {0x00, "Поддерживаемые PID 01–20"}, {0x01, "MIL и готовность мониторов"},
        {0x02, "DTC для freeze frame"}, {0x03, "Состояние топливной системы"},
        {0x04, "Расчётная нагрузка"}, {0x05, "Температура охлаждающей жидкости"},
        {0x06, "Краткосрочная коррекция топлива, банк 1"},
        {0x07, "Долгосрочная коррекция топлива, банк 1"},
        {0x08, "Краткосрочная коррекция топлива, банк 2"},
        {0x09, "Долгосрочная коррекция топлива, банк 2"},
        {0x0A, "Давление топлива"}, {0x0B, "Давление во впуске (MAP)"},
        {0x0C, "Обороты двигателя (RPM)"}, {0x0D, "Скорость автомобиля"},
        {0x0E, "Угол опережения зажигания"}, {0x0F, "Температура воздуха на впуске"},
        {0x10, "Массовый расход воздуха (MAF)"}, {0x11, "Положение дросселя"},
        {0x12, "Вторичный воздух"}, {0x13, "Наличие датчиков O₂"},
        {0x1C, "Стандарт OBD"}, {0x1D, "Альтернативная карта O₂"},
        {0x1E, "Дополнительный вход"}, {0x1F, "Время работы двигателя"},
        {0x20, "Поддерживаемые PID 21–40"},
        {0x21, "Пробег с включённой MIL"},
        {0x22, "Давление рампы относительно впуска"},
        {0x23, "Высокое давление топливной рампы"},
        {0x2C, "Команда EGR"}, {0x2D, "Ошибка EGR"},
        {0x2E, "Продувка адсорбера"}, {0x2F, "Уровень топлива"},
        {0x30, "Прогревы после сброса DTC"},
        {0x31, "Пробег после сброса DTC"},
        {0x32, "Давление паров топлива"}, {0x33, "Атмосферное давление"},
        {0x40, "Поддерживаемые PID 41–60"},
        {0x41, "Готовность мониторов за текущую поездку"},
        {0x42, "Напряжение ECU"}, {0x43, "Абсолютная нагрузка"},
        {0x44, "Заданное отношение воздух/топливо"},
        {0x45, "Относительное положение дросселя"},
        {0x46, "Наружная температура"},
        {0x47, "Положение дросселя B"}, {0x48, "Положение дросселя C"},
        {0x49, "Положение педали D"}, {0x4A, "Положение педали E"},
        {0x4B, "Положение педали F"}, {0x4C, "Команда привода дросселя"},
        {0x4D, "Время работы с MIL"}, {0x4E, "Время после сброса DTC"},
        {0x4F, "Пределы датчиков"}, {0x50, "Максимальный MAF"},
        {0x51, "Тип топлива"}, {0x52, "Доля этанола"},
        {0x53, "Давление паров топлива"}, {0x54, "Давление паров топлива (вариант 2)"},
        {0x59, "Абсолютное давление рампы"},
        {0x5A, "Относительное положение педали"},
        {0x5B, "Остаток ресурса тяговой батареи гибрида"},
        {0x5C, "Температура масла"}, {0x5D, "Момент впрыска"},
        {0x5E, "Расход топлива, л/ч"}, {0x5F, "Экологический норматив"},
        {0x60, "Поддерживаемые PID 61–80"},
        {0x61, "Запрошенный момент двигателя"},
        {0x62, "Фактический момент двигателя"},
        {0x63, "Опорный момент двигателя"},
        {0x64, "Момент в режимах работы"},
        {0x65, "Дополнительные входы и выходы"},
        {0x80, "Поддерживаемые PID 81–A0"},
        {0xA0, "Поддерживаемые PID A1–C0"},
        {0xC0, "Поддерживаемые PID C1–E0"}
    };
    if (names.contains(pid)) return names.value(pid);
    if (pid >= 0x14 && pid <= 0x1B) return QStringLiteral("Датчик O₂ %1: напряжение и коррекция").arg(pid - 0x13);
    if (pid >= 0x24 && pid <= 0x2B) return QStringLiteral("Датчик O₂ %1: смесь и напряжение").arg(pid - 0x23);
    if (pid >= 0x34 && pid <= 0x3B) return QStringLiteral("Датчик O₂ %1: смесь и ток").arg(pid - 0x33);
    if (pid >= 0x3C && pid <= 0x3F) return "Температура катализатора";
    if (pid >= 0x55 && pid <= 0x58) return "Коррекция вторичного датчика O₂";
    if (pid >= 0x66 && pid <= 0x69) return "Дополнительные датчики MAF / температуры / EGR";
    if (pid >= 0x6A && pid <= 0x6E) return "Дизель: впуск, EGR, дроссель, топливо";
    if (pid >= 0x6F && pid <= 0x77) return "Турбина, наддув или выпуск";
    if (pid >= 0x78 && pid <= 0x7C) return "Температура выхлопа или DPF";
    if (pid >= 0x7D && pid <= 0x7F) return "Контроль NOx / частиц или время работы";
    if (pid >= 0x81 && pid <= 0x8C) return "Расширенная экологическая диагностика";
    if (pid >= 0x8D && pid <= 0x94) return "Дополнительный дроссель, момент или контроль выбросов";
    if (pid >= 0x98 && pid <= 0x9F) return "Расширенные датчики выхлопа, топлива или гибрида";
    if (pid >= 0xA1 && pid <= 0xA9) return "Расширенные данные NOx, топлива, передачи или одометра";
    if (pid >= 0xC3 && pid <= 0xC8) return "Расширенные данные топлива, сажевой системы или выбросов";
    return "Назначение не описано в присланном каталоге";
}

bool mode01Described(int pid)
{
    return !((pid >= 0x95 && pid <= 0x97) ||
             (pid >= 0xAA && pid <= 0xBF) ||
             (pid >= 0xC1 && pid <= 0xC2));
}
}

QVector<ObdCatalogEntry> standardObdCatalog()
{
    QVector<ObdCatalogEntry> result;
    result.reserve(230);
    for (int pid = 0; pid <= 0xC8; ++pid) {
        result.append({0x01, pid, mode01Name(pid), ObdUse::PeriodicRead, mode01Described(pid)});
    }
    result.append({0x02, 0x00, "Карта PID freeze frame", ObdUse::OneShotRead});
    result.append({0x03, -1, "Подтверждённые DTC", ObdUse::OneShotRead});
    result.append({0x04, -1, "Стереть DTC и связанные данные", ObdUse::Command});
    result.append({0x05, -1, "Тесты старых датчиков O₂", ObdUse::OneShotRead});
    result.append({0x06, 0x00, "Карта поддерживаемых MID", ObdUse::OneShotRead});
    for (int mid = 0xA2; mid <= 0xA5; ++mid) {
        result.append({0x06, mid, QStringLiteral("Монитор пропусков: пример MID %1, поддержка не проверена")
                       .arg(mid, 2, 16, QLatin1Char('0')).toUpper(), ObdUse::OneShotRead});
    }
    result.append({0x07, -1, "Ожидающие DTC", ObdUse::OneShotRead});
    result.append({0x08, 0x00, "Карта поддерживаемых управляющих тестов", ObdUse::OneShotRead});
    static const char *const mode09Names[] = {
        "Карта поддерживаемых InfoType", "Число сообщений VIN", "VIN",
        "Число сообщений CALID", "CALID", "Число сообщений CVN", "CVN",
        "Число сообщений In-Use Performance", "In-Use Performance: бензин",
        "Число сообщений имени ECU", "Имя ECU", "In-Use Performance: дизель"
    };
    for (int info = 0; info <= 0x0B; ++info) {
        result.append({0x09, info, QString::fromUtf8(mode09Names[info]), ObdUse::OneShotRead});
    }
    result.append({0x0A, -1, "Постоянные DTC", ObdUse::OneShotRead});
    return result;
}
