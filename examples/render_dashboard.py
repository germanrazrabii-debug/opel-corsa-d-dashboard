"""Сохранение снимка приборки с демонстрационными показаниями."""

import argparse
import os
from pathlib import Path
import sys

from PySide6.QtGui import QFontDatabase
from PySide6.QtWidgets import QApplication


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="Путь к файлу PNG")
    parser.add_argument("--speed", type=float, default=88, help="Скорость в км/ч")
    parser.add_argument("--rpm", type=int, default=2000, help="Обороты двигателя")
    args = parser.parse_args()

    frontend = Path(__file__).resolve().parents[1] / "desktop" / "Исходники" / "frontend"
    sys.path.insert(0, str(frontend))
    from dashboard.scene import DashboardScene

    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    app = QApplication([])
    assets = frontend / "assets"
    QFontDatabase.addApplicationFont(str(assets / "fonts" / "DejaVuSans.ttf"))
    scene = DashboardScene(assets)
    scene.set_values(speed=args.speed, fuel=56, coolant=90)
    scene.set_rpm(args.rpm, immediate=True)
    app.processEvents()
    scene.render_image(args.output)
    print(args.output.resolve())


if __name__ == "__main__":
    main()
