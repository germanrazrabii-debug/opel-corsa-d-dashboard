# Bluetooth-аудиосервис «Mad dog»

Я перенёс Bluetooth-приёмник на автомобильный ноутбук. Телефон подключается к `Mad dog`, звук идёт через Mercusys RTL8761BU и BTstack на Realtek, дальше по AUX в магнитолу. Служба Windows отдельно принимает команды интерфейса и отвечает за выбор источника.

POCO X7 Pro назначен владельцем. Если играет другой разрешённый телефон или планшет, POCO может занять его место. Пока играет POCO, гости его не вытесняют. Одновременно выводится звук только одного устройства.

- [HTTP, WebSocket и команды](docs/API.md)
- [Процессы, политика подключения и восстановление](docs/ARCHITECTURE.md)
- [Откуда взят код BTstack и какие патчи применяются](native/third_party/btstack/DEPENDENCY.md)
- [Входные файлы для сборки Bluetooth](native/third_party/btstack/BUILD_INPUTS.md)
- [Машиночитаемый API](api/openapi.yaml)

## Что в исходниках

| Каталог | Содержимое |
| --- | --- |
| `src/Corsa.Audio.Service` | Служба Windows на .NET 8, выбор источника, API, запуск worker |
| `src/Corsa.Audio.Contracts` | Формат IPC и общий код кодирования кадров |
| `src/Corsa.Audio.Cli` | Клиент для запросов к службе |
| `native/Corsa.Audio.Bluetooth` | Небольшой процесс для проверки IPC-контракта |
| `native/third_party/btstack` | Адаптация рабочего Bluetooth-процесса |
| `installer` | Сборка, упаковка, установка, проверка и обновление |
| `tests` | Тесты контракта, политики, отказов и сборочных правил |

## Настройка

Служба слушает порт `1001`. Приёмник называется ровно `Mad dog`. Для установки использовались Mercusys с `VID_2C4E&PID_0115` и Realtek High Definition Audio. Серийная часть идентификатора адаптера и адрес телефона в этой копии заменены примерами. В рабочем комплекте используются значения конкретного оборудования. Привязка WinUSB проверяет полный идентификатор экземпляра. Вывод на другой адаптер или аудиоустройство нельзя настроить одним JSON-файлом.

Стандартные параметры — громкость источника и выхода 100, лимит обложки 5 МиБ, хранение логов 7 дней и 500 МиБ. Текущий worker сообщает, что обложки не поддерживаются.

## Сборка и проверка

Из корня репозитория запусти проверки на Windows с .NET 8, CMake и инструментами C++:

```powershell
dotnet run --project Corsa.Audio.Service/tests/Corsa.Audio.Service.Tests/Corsa.Audio.Service.Tests.csproj -c Release
Get-ChildItem Corsa.Audio.Service/tests/*.Test.ps1 | ForEach-Object { & $_.FullName }
```

Рабочий BTstack worker собирается отдельно. Нужны MSVC x64, CMake, NMake, чистый BTstack на зафиксированном коммите, заголовок и статическая библиотека PortAudio. Два файла Realtek указываются в [списке локальных входов](native/third_party/btstack/BUILD_INPUTS.md). Сборка сверяет хэши и не скачивает зависимости сама.

```powershell
& ./Corsa.Audio.Service/installer/package.ps1 `
    -OutputRoot C:/build/corsa-audio-package `
    -BtstackRoot C:/src/btstack `
    -PortAudioRoot C:/src/portaudio `
    -PortAudioLibrary C:/build/portaudio/portaudio.lib
```

`install.ps1` регистрирует службу из пакета. `update.ps1` проверяет манифест, меняет каталог на том же томе и откатывается, если служба не запускается. `verify.ps1` проверяет установку и HTTP. Звук через реальный адаптер, SBC и аналоговый выход проверяется отдельно.

SHA‑256 рабочего worker p12, записанного в отчёте исходного развёртывания:

```text
EF5335867AD72C1E92AEC6630CC2D14F241D9D7A139F3F15458294526E71CE12
```

## Где служба хранит состояние

В `%ProgramData%/CorsaAudio` лежат JSON-конфигурация, реестр доверенных устройств, резервные копии настроек, JSONL-журналы и каталоги восстановления обновлений. `CORSA_AUDIO_STATE_ROOT` меняет каталог конфигурации и реестра для тестов. Каталог журнала настраивается отдельно кодом службы.
