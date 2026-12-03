# Пример без машины

Скрипт загружает сцену приборки и рисует PNG с примером показаний. На экране будет 88 км/ч, 2 000 об/мин, 56% топлива и 90 °C. Данные заданы в самом примере. Для отрисовки достаточно зависимостей интерфейса.

```powershell
python -m pip install -r desktop/Исходники/frontend/requirements.txt
python examples/render_dashboard.py dashboard-demo.png
python examples/render_dashboard.py dashboard-high.png --speed 112 --rpm 6500
```
