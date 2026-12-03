# API аудиосервиса

Базовый адрес — `http://127.0.0.1:1001/api/v1`. Служба слушает все интерфейсы. В API нет авторизации и TLS, поэтому его использовал только в локальной сети. [Схема OpenAPI](../api/openapi.yaml).

## Чтение состояния

| GET | Что возвращается |
| --- | --- |
| `/health` | Готовность HTTP и версия API |
| `/status` | Эпоха процесса, последний State от worker, снимок медиа и вывод |
| `/capabilities` | Возможности pairing, discoverability и медиа, которые сообщил worker |
| `/radio` | Идентификатор адаптера и наличие полученного State |
| `/discoverability`, `/pairing` | Наличие соответствующей возможности по данным worker |
| `/devices` | Пустой список, реальные записи реестра не возвращаются |
| `/policy` | Признаки Owner и одного источника. `activeSource` в этом ответе пустой |
| `/recovery` | Сохранённый источник и намерение восстановления |
| `/config` | Две громкости и лимит размера обложки |
| `/output` | Настроенный endpoint Realtek |
| `/metadata` | Текущие поля `MediaSnapshot` |
| `/volumes/source`, `/volumes/output` | Громкость AVRCP и локального вывода |
| `/artwork` | `404`. Worker не передаёт обложки |
| `/diagnostics`, `/logs` | Снимок диагностики, имена журналов и параметры хранения |
| `/commands/{uuid}` | Статус команды в памяти или `404` |

Неизвестный GET попадает в обработчик совместимости. Его `200` с `capability:false` лишь сообщает, что маршрут обработан. Работу HCI и звука проверяем отдельно от `/health`.

## Управление

Обработчик POST возвращает `202` и `commandId`. Дальше нужно спросить `GET /commands/{commandId}` и дождаться `Succeeded`, `Failed`, `Unsupported` или `TimedOut`. После перезапуска история команд пустая.

| POST | Параметры и действие |
| --- | --- |
| `/discoverability`, `/discoverability/set` | `{"enabled":true}`. Профиль p12 остаётся видимым |
| `/policy/owner` | `{"address":"02:00:00:00:00:01"}`. Политика в памяти worker |
| `/devices/connect`, `/a2dp/connect` | Адрес для соединения A2DP |
| `/devices/disconnect`, `/a2dp/disconnect` | Завершение A2DP, параметры зависят от цели |
| `/devices/reconnect`, `/a2dp/reconnect` | Адрес для переподключения A2DP |
| `/avrcp/connect`, `/avrcp/disconnect` | Управление каналом AVRCP |
| `/volumes/source`, `/volumes/output` | `{"volume":65}`, допустимый диапазон 0–100 |
| `/playback/play`, `/playback/pause`, `/playback/stop` | Команды воспроизведения |
| `/playback/next`, `/playback/previous` | Соседний трек |
| `/playback/fast-forward/press`, `/playback/fast-forward/release` | Нажатие и отпускание перемотки вперёд |
| `/playback/rewind/press`, `/playback/rewind/release` | Нажатие и отпускание перемотки назад |

`/playback/toggle` и `/playback/seek` завершаются `Unsupported`. Доступность pairing и discoverability берётся из сообщения worker. Пока он её не заявил, соответствующие команды возвращают `503`. Управляющие маршруты с `reset`, `restart`, `forget` или `block` требуют `confirm=true`, а фактическое управление командой в API для них не реализовано.

```powershell
$accepted = Invoke-RestMethod -Method Post `
    -Uri http://127.0.0.1:1001/api/v1/playback/play `
    -ContentType application/json -Body '{}'
Invoke-RestMethod "http://127.0.0.1:1001/api/v1/commands/$($accepted.commandId)"
```

## События WebSocket

Клиент подключается к `ws://127.0.0.1:1001/api/v1/events`. Одно событие включает `eventId`, `epoch`, `sequence`, `timestampUtc`, `type` и `payload`. Счётчик `sequence` возрастает только внутри одной эпохи. У каждого клиента очередь на 128 событий, при переполнении старые вытесняются. При повторном подключении клиент начинает с нового снимка. Повтор старых событий и подтверждение доставки не реализованы.
