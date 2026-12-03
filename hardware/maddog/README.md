# Автомобильная точка доступа MAD_DOG

Исходники июльского профиля для TP-Link TL-WR741ND v4 и OpenWrt 18.06.9. Сеть собиралась для связи внутри машины. В исходной конфигурации LAN и Wi-Fi образовывали один мост, DHCP выдавал адреса без шлюза и DNS.

| Файл | Роль |
| --- | --- |
| `overlay/lib/preinit/20_maddog_ap` | Ранний запуск радио и LAN |
| `overlay/lib/preinit/98_maddog_keep_network` | Сохранение LAN между фазами запуска |
| `overlay/etc/init.d/maddog` | Запуск hostapd и DHCP, запись отметок готовности |
| `overlay/etc/init.d/maddog-fallback` | Запасной запуск через обычные службы OpenWrt |
| `overlay/usr/sbin/maddog-leds` | Индикация подключения и активности |
| `overlay/etc/maddog/*.conf.example` | Примеры настроек Wi-Fi и DHCP |

В примерах вместо реальных адресов и пароля стоят отдельные значения. Это исходники части overlay для разбора запуска и индикации, без готового образа. [Замеры перезапуска точки доступа](../../docs/vehicle-integration.md#сеть-внутри-машины).
