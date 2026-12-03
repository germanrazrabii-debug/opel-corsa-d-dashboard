# Локальные файлы для сборки Bluetooth

Нужны чистый checkout BTstack на указанном в [описании зависимости](DEPENDENCY.md) коммите, исходники PortAudio с `include/portaudio.h` и статическая библиотека `portaudio.lib` x64. Пути передаются в `installer/package.ps1` или `installer/build-btstack.ps1`.

Положи два файла Realtek в локальный каталог `Corsa.Audio.Service/native/third_party/btstack/firmware/`. Каталог с бинарными файлами оборудования не входит в историю Git. В сборке принимаются следующие точные значения:

| Файл | Размер в байтах | SHA‑256 |
| --- | ---: | --- |
| `rtl8761bu_fw` | 44 484 | `1D7A9597349AD89344FA16C1913D3E39E9A12E966E417CA16871BC79BBE59EDB` |
| `rtl8761bu_config` | 6 | `6C28A3F07C6A30ED208C4B64862A23F02B7D93543EA980EDD24DF16BAB45095F` |

После проверки зависимостей собирается цель `a2dp_sink_demo`, в пакет её кладут как `Corsa.Audio.Bluetooth.exe`. Одноимённый исполняемый файл из каталога IPC-теста для этого не используется.
