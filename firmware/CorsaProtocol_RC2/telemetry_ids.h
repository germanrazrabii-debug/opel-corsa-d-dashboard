#pragma once

#include <cstdint>

// Общие ID телеметрии для ESP32 и CORE.
namespace TelemetryIds
{
    // OBD-II service 01 PID 2F: one byte in the inclusive range 0..100.
    constexpr uint16_t FUEL_LEVEL_PERCENT = 0x005D;

    // V1 — системные данные ESP32
    constexpr uint16_t TEMPERATURE_ESP32 = 0x0001;         // Температура ESP32
    constexpr uint16_t WIFI_RSSI = 0x0002;                 // Уровень сигнала Wi-Fi
    constexpr uint16_t UPTIME_SECONDS = 0x0003;            // Время работы в секундах
    constexpr uint16_t UPTIME_MILLISECONDS = 0x0004;       // Время работы в миллисекундах
    constexpr uint16_t ROUTER_PING_MS = 0x0005;            // Задержка до роутера
    constexpr uint16_t LAST_RESET_REASON = 0x0006;         // Причина последней перезагрузки
    constexpr uint16_t FREE_HEAP_MEMORY = 0x0007;          // Свободный объём оперативной памяти
    constexpr uint16_t MINIMUM_FREE_HEAP_MEMORY = 0x0008;  // Минимальный остаток оперативной памяти
    constexpr uint16_t FIRMWARE_BUILD_DATE = 0x0009;       // Дата сборки прошивки

    // V2 — журналы
    constexpr uint16_t INFO_LOG = 0x000A;                  // Информационное сообщение
    constexpr uint16_t WARNING_LOG = 0x000B;               // Предупреждение
    constexpr uint16_t ERROR_LOG = 0x000C;                 // Сообщение об ошибке
    constexpr uint16_t DEBUG_LOG = 0x000D;                 // Отладочное сообщение
    constexpr uint16_t CRITICAL_LOG = 0x000E;              // Критическая ошибка

    // V3 — мультимедиа
    constexpr uint16_t TRACK_TITLE = 0x000F;               // Название текущего трека
    constexpr uint16_t TRACK_ARTIST = 0x0010;              // Исполнитель текущего трека
    constexpr uint16_t TRACK_ALBUM = 0x0011;               // Название альбома
    constexpr uint16_t TRACK_GENRE = 0x0012;               // Жанр трека
    constexpr uint16_t TRACK_NUMBER = 0x0013;              // Номер текущего трека
    constexpr uint16_t TRACK_COUNT = 0x0014;               // Общее количество треков
    constexpr uint16_t TRACK_DURATION_MS = 0x0015;         // Полная длительность трека
    constexpr uint16_t TRACK_POSITION_MS = 0x0016;         // Текущая позиция воспроизведения
    constexpr uint16_t PLAYBACK_STATE = 0x0017;            // Состояние воспроизведения
    constexpr uint16_t VOLUME = 0x0018;                    // Громкость AVRCP от 0 до 127
    constexpr uint16_t VOLUME_PERCENT = 0x0019;            // Громкость в процентах
    constexpr uint16_t MUTED = 0x001A;                     // Состояние отключения звука
    constexpr uint16_t COVER_READY = 0x001B;               // Готова ли обложка к отправке
    constexpr uint16_t COVER_SIZE = 0x001C;                // Размер обложки в байтах
    constexpr uint16_t COVER_MIME = 0x001D;                // MIME-тип файла обложки
    constexpr uint16_t COVER_DATA = 0x001E;                // Бинарные данные обложки
    constexpr uint16_t COVER_HANDLE = 0x001F;              // Идентификатор обложки AVRCP
    constexpr uint16_t A2DP_CONNECTION_STATE = 0x0020;     // Состояние подключения A2DP
    constexpr uint16_t A2DP_AUDIO_STATE = 0x0021;          // Состояние аудиопотока A2DP
    constexpr uint16_t AVRCP_CONNECTED = 0x0022;           // Состояние подключения AVRCP
    constexpr uint16_t COVER_SUPPORTED = 0x0023;           // Поддерживает ли телефон обложки
    constexpr uint16_t COVER_CONNECTED = 0x0024;           // Подключён ли канал обложки
    constexpr uint16_t COVER_DOWNLOADING = 0x0025;         // Выполняется ли загрузка обложки
    constexpr uint16_t COVER_OVERFLOW = 0x0026;            // Переполнение буфера обложки
    constexpr uint16_t AUDIO_SAMPLE_RATE = 0x0027;         // Частота дискретизации аудио
    constexpr uint16_t AUDIO_CHANNEL_COUNT = 0x0028;       // Количество аудиоканалов
    constexpr uint16_t BLUETOOTH_DEVICE_NAME = 0x0029;     // Имя подключённого Bluetooth-устройства
    constexpr uint16_t TRACK_CHANGED = 0x002A;             // Событие смены трека
    constexpr uint16_t PLAYBACK_STATE_CHANGED = 0x002B;    // Событие изменения воспроизведения
    constexpr uint16_t PLAYBACK_POSITION_CHANGED = 0x002C; // Событие изменения позиции трека
    constexpr uint16_t AVRCP_CAPABILITIES = 0x002D;        // Возможности AVRCP телефона

    // V4 — Opel Corsa CAN-модуль
    constexpr uint16_t UPTIME_MICROSECONDS = 0x002E;       // Время работы ESP32 в микросекундах
    constexpr uint16_t TX_LOCK_ENGAGED = 0x002F;           // Блокировка TX: аппаратная либо программная пассивная защита
    constexpr uint16_t ACTIVITY_LED_ACTIVE = 0x0030;       // Совместимый признак LED (GPIO2 освобождён, всегда 0)

    // Состояние и параметры CAN-шин
    constexpr uint16_t CAN_BUS0_SPEED_HZ = 0x0031;         // Текущая скорость CAN Bus 0
    constexpr uint16_t CAN_BUS1_SPEED_HZ = 0x0032;         // Текущая скорость CAN Bus 1
    constexpr uint16_t CAN_BUS0_ENABLED = 0x0033;          // CAN Bus 0 включена
    constexpr uint16_t CAN_BUS1_ENABLED = 0x0034;          // CAN Bus 1 включена
    constexpr uint16_t CAN_BUS0_LISTEN_ONLY = 0x0035;      // Bus 0 работает только на приём
    constexpr uint16_t CAN_BUS1_LISTEN_ONLY = 0x0036;      // Bus 1 работает только на приём

    // Диагностические счётчики
    constexpr uint16_t DROPPED_RAW_FRAMES_COUNT = 0x0037;  // Потерянные RAW-кадры при переполнении очереди
    constexpr uint16_t MCP_BUS0_RX_OVERFLOW_COUNT = 0x0038;// Переполнения RX MCP2515 на Bus 0
    constexpr uint16_t MCP_BUS1_RX_OVERFLOW_COUNT = 0x0039;// Переполнения RX MCP2515 на Bus 1
    constexpr uint16_t MCP_BUS0_READ_ERROR_COUNT = 0x003A; // Ошибки чтения MCP2515 на Bus 0
    constexpr uint16_t MCP_BUS1_READ_ERROR_COUNT = 0x003B; // Ошибки чтения MCP2515 на Bus 1
    constexpr uint16_t MCP_BUS0_TX_REJECTED_COUNT = 0x003C;// Отклонённые попытки TX на Bus 0
    constexpr uint16_t MCP_BUS1_TX_REJECTED_COUNT = 0x003D;// Отклонённые попытки TX на Bus 1
    constexpr uint16_t MCP_BUS0_TX_ERROR_COUNT = 0x003E;   // Аппаратные ошибки TX на Bus 0
    constexpr uint16_t MCP_BUS1_TX_ERROR_COUNT = 0x003F;   // Аппаратные ошибки TX на Bus 1

    // Регистры MCP2515
    constexpr uint16_t MCP_BUS0_CANSTAT = 0x0040;          // Регистр состояния CANSTAT Bus 0
    constexpr uint16_t MCP_BUS1_CANSTAT = 0x0041;          // Регистр состояния CANSTAT Bus 1
    constexpr uint16_t MCP_BUS0_CANINTF = 0x0042;          // Флаги прерываний CANINTF Bus 0
    constexpr uint16_t MCP_BUS1_CANINTF = 0x0043;          // Флаги прерываний CANINTF Bus 1
    constexpr uint16_t MCP_BUS0_EFLG = 0x0044;             // Флаги ошибок EFLG Bus 0
    constexpr uint16_t MCP_BUS1_EFLG = 0x0045;             // Флаги ошибок EFLG Bus 1

    // Wi-Fi и ELM327
    constexpr uint16_t ELM_TCP_CLIENT_CONNECTED = 0x0046; // Подключён ли TCP-клиент ELM327
    constexpr uint16_t ELM_ECHO_ENABLED = 0x0047;          // Включено ли эхо ELM327
    constexpr uint16_t ELM_LINEFEEDS_ENABLED = 0x0048;     // Включён ли символ LF
    constexpr uint16_t ELM_SPACES_ENABLED = 0x0049;        // Включены ли пробелы между байтами
    constexpr uint16_t ELM_HEADERS_ENABLED = 0x004A;       // Включён ли вывод CAN-заголовков
    constexpr uint16_t ELM_REQUEST_CAN_ID = 0x004B;        // Настоящий CAN ID текущего ELM-запроса
    constexpr uint16_t ELM_RESPONSE_FILTER_ENABLED = 0x004C;// Включён ли фильтр CAN-ответов
    constexpr uint16_t ELM_RESPONSE_FILTER_EXPLICIT = 0x004D;// Фильтр задан явно командой
    constexpr uint16_t ELM_RESPONSE_FILTER_ID = 0x004E;    // Настоящий CAN ID фильтра ответов
    constexpr uint16_t ELM_RESPONSE_TIMEOUT_MS = 0x004F;   // Таймаут ожидания ELM-ответа

    // Протокол GVRET
    constexpr uint16_t GVRET_STREAM_ALLOWED = 0x0050;      // Разрешена потоковая передача GVRET
    constexpr uint16_t GVRET_BINARY_MODE = 0x0051;         // Активен бинарный режим GVRET

    // Поля RAW CAN-кадра
    constexpr uint16_t RAW_CAN_FRAME_BUS = 0x0052;         // Номер CAN-шины кадра
    constexpr uint16_t RAW_CAN_FRAME_ID = 0x0053;          // Настоящий CAN ID принятого кадра
    constexpr uint16_t RAW_CAN_FRAME_EXTENDED = 0x0054;    // Кадр использует расширенный 29-битный ID
    constexpr uint16_t RAW_CAN_FRAME_RTR = 0x0055;         // Кадр является запросом RTR
    constexpr uint16_t RAW_CAN_FRAME_DLC = 0x0056;         // Количество байтов данных от 0 до 8
    constexpr uint16_t RAW_CAN_FRAME_DATA = 0x0057;        // Байты данных принятого CAN-кадра
    constexpr uint16_t RAW_CAN_FRAME_TIMESTAMP_US = 0x0058;// Время формирования GVRET-пакета

    // Атомарный обмен CAN-кадрами. Старые раздельные поля 0x0052-0x0058
    // сохранены для совместимости, но новая CAN-прошивка их не отправляет.
    constexpr uint16_t RAW_CAN_FRAME = 0x0059;              // Один полный принятый CAN-кадр
    constexpr uint16_t CAN_TX_REQUEST = 0x005A;             // Запрос Core на отправку CAN-кадра
    constexpr uint16_t CAN_TX_RESULT = 0x005B;              // Фактический результат CAN TX
    constexpr uint16_t CAN_BUS_LIFECYCLE = 0x005C;          // Версионированное событие outage/recovery CAN
}
