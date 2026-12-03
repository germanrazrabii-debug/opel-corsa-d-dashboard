# Сборка и тесты

Прошивки и приложение собираются отдельно. В машину ничего загружать для этих проверок не нужно.

## ESP32

Для обеих плат используется PlatformIO, профиль `esp32_1_usb` с платформой `espressif32@6.13.0`. Заголовки общего протокола лежат рядом с проектами, в `firmware/CorsaProtocol_RC2`. Для тестов `native` нужны GCC и G++ в PATH.

```powershell
python -m pip install platformio
Set-Location firmware

foreach ($board in 'CAN_V2_RC2_USB_A', 'CAN_V2_RC2_USB_B') {
    Push-Location $board
    try {
        if (!(Test-Path src/private_config.h)) {
            Copy-Item src/private_config.example.h src/private_config.h
        }
        python -m platformio test -e native
        if ($LASTEXITCODE) { throw "Тесты $board завершились с ошибкой" }
        python -m platformio run -e esp32_1_usb
        if ($LASTEXITCODE) { throw "Сборка $board завершилась с ошибкой" }
    } finally {
        Pop-Location
    }
}
```

Для компиляции подходят значения из примера. Настоящие параметры Wi‑Fi и OTA задаются только в локальном `src/private_config.h`. У платы B также есть отдельный стендовый профиль `esp32_swcan_bench`.

## Backend Windows

Для исходников приложения используется CMake 3.25 или новее, компилятор C++20 и Qt 6.5 или новее с модулями Core, Network, Sql, SerialPort и WebSockets. В релизе использовались Qt 6.12.0 и MinGW GCC 13.1. Компилятор должен соответствовать комплекту Qt. Для SQLite при запуске нужен плагин `qsqlite`.

При сборке укажи каталог Qt и общий протокол явно. В следующем примере команды выполняются из корня репозитория, Qt и MinGW уже настроены в текущем PowerShell.

```powershell
$qt = 'C:/Qt/6.12.0/mingw_64'
$protocol = (Resolve-Path firmware/CorsaProtocol_RC2).Path
$env:PATH = "$qt/bin;$env:PATH"
$env:CORSA_TEST_DIR = (Resolve-Path desktop/Тесты).Path

cmake -S desktop/Исходники -B desktop/Сборка/native -G 'MinGW Makefiles' `
    "-DCMAKE_PREFIX_PATH=$qt" "-DCORSA_PROTOCOL_INCLUDE_DIR=$protocol" `
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build desktop/Сборка/native --parallel
ctest --test-dir desktop/Сборка/native --output-on-failure
```

Если комплект MinGW не принимает кириллицу в путях, подключи папки исходников, тестов и сборки на временные буквы дисков через `subst`. В релизных скриптах этот обход делается в `desktop/Исходники/tools/Build-Environment.ps1`. Скрипт ожидает локальный комплект SDK в `desktop/Зависимости`.

## Интерфейс и Python-тесты

Приложение использует CPython, PySide6 и NumPy. Точные версии зафиксированы в `desktop/Исходники/frontend/requirements.txt`. Тесты ресурсов требуют также Pillow, OpenCV и scikit-image, список лежит в `desktop/Тесты/requirements-dev.txt`.

```powershell
python -m venv .venv
$python = '.venv/Scripts/python.exe'
& $python -m pip install -r desktop/Тесты/requirements-dev.txt
$env:PYTHONPATH = (Resolve-Path desktop/Исходники/frontend).Path
$env:QT_QPA_PLATFORM = 'offscreen'
& $python -B -m unittest discover -s desktop/Тесты/frontend -v
```

Для полного прогона сначала подготовь три процесса из сборки backend. Кроме основного EXE нужны тестовые процессы частного IPC и диагностических ламп.

```powershell
$helpers = 'desktop/Сборка/ipc-test-backend'
New-Item -ItemType Directory -Force "$helpers/sqldrivers" | Out-Null
foreach ($file in 'Corsa_Backend.exe', 'frontend_ipc_test.exe', 'ipc_status_test.exe') {
    Copy-Item "desktop/Сборка/native/$file" $helpers
}
& "$qt/bin/windeployqt.exe" --release --compiler-runtime --no-translations --no-plugins `
    --dir $helpers "$helpers/Corsa_Backend.exe"
Copy-Item "$qt/plugins/sqldrivers/qsqlite.dll" "$helpers/sqldrivers/qsqlite.dll"
```

После этого запусти команду Python выше. При использовании временных дисков держи их подключёнными до завершения CTest, потому что часть тестов читает данные по пути исходников.
