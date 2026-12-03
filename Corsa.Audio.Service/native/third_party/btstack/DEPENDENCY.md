# Основа и порядок патчей BTstack

Рабочий Bluetooth-процесс зафиксирован на [коммите BTstack `d69ae66`](https://github.com/bluekitchen/btstack/tree/d69ae66d090e7a41839d2be3042da318feec6fc4). [Условия BTstack](LICENSE-BTstack.txt).

`installer/build-btstack.ps1` проверяет SHA‑256 и последовательно применяет патчи:

1. `0001-corsa-mercusys-worker.patch`
2. `0002-corsa-worker-overlapped-queue.patch`
3. `0003-corsa-addressed-connection-state.patch`
4. `0009-corsa-admitted-source-session.patch`
5. `0010-corsa-owner-acl-cleanup.patch`
6. `0011-corsa-advertised-name.patch`

Последний патч выставляет точное Bluetooth-имя `Mad dog` и передаёт это имя в начальном `State`. Отдельные ранние патчи в этой папке остались для истории. Сборка использует список из скрипта. Хэши рассчитаны для патчей с LF. В репозитории это задано через `.gitattributes`.
