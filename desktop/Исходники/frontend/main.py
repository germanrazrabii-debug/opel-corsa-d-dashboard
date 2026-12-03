"""Corsa frontend launcher: one Qt UI owns exactly one private backend."""
import argparse
import logging
from logging.handlers import RotatingFileHandler
from pathlib import Path
import sys
from PySide6.QtCore import QTimer, Qt, QLockFile, QStandardPaths, QSettings
from PySide6.QtGui import QFontDatabase
from PySide6.QtWidgets import QApplication
from dashboard.scene import DashboardScene
from dashboard.controller import DashboardController
from dashboard.window import DashboardView
from display import DisplayPlacement
from panel import PanelAdapter
from runtime import BackendSession
from power import HibernateController, load_power_config


def main():
    parser = argparse.ArgumentParser(description='Corsa FINAL V1')
    parser.add_argument('--offline-smoke', action='store_true', help='Render unknown state without starting any backend or external I/O')
    parser.add_argument('--offline-integration-smoke', action='store_true', help='Test the packaged native IPC chain with external I/O disabled')
    args = parser.parse_args()
    root = Path(sys.executable).parent if getattr(sys, 'frozen', False) else Path(__file__).resolve().parent.parent
    assets = Path(__file__).resolve().parent/'assets'
    logs = root/'logs'; logs.mkdir(exist_ok=True)
    app = QApplication(sys.argv[:1])
    app.setApplicationName('Corsa FINAL V1')
    lock_dir = Path(QStandardPaths.writableLocation(QStandardPaths.StandardLocation.AppLocalDataLocation))
    lock_dir.mkdir(parents=True, exist_ok=True)
    instance_lock = QLockFile(str(lock_dir/'frontend.lock'))
    instance_lock.setStaleLockTime(0)
    if not instance_lock.tryLock(0):
        return 0
    logging.basicConfig(handlers=[RotatingFileHandler(logs/'frontend.log',
        maxBytes=1024*1024, backupCount=3, encoding='utf-8')],
        level=logging.INFO, format='%(asctime)s %(message)s')
    QFontDatabase.addApplicationFont(str(assets/'fonts/DejaVuSans.ttf'))
    scene = DashboardScene(assets)
    settings = QSettings(str(root/'display.ini'), QSettings.Format.IniFormat)
    settings.beginGroup('turns')
    try:
        scene.set_comfort_turn_period(float(settings.value('comfort_period_ms', 1000)))
    except (TypeError, ValueError, OverflowError):
        scene.set_comfort_turn_period(1000)
        logging.warning('Invalid turns/comfort_period_ms; using 1000 ms')
    settings.endGroup()
    controller = DashboardController(scene)
    adapter = PanelAdapter(scene, controller)
    view = DashboardView(scene)
    view.setWindowTitle('Corsa FINAL V1')
    view.setWindowFlags(Qt.WindowType.Window | Qt.WindowType.FramelessWindowHint)
    placement = DisplayPlacement(view, root/'display.ini', logging.info)
    placement.place()
    session = None
    power = None
    def stop_owned_backend():
        return session.stop() if session is not None else True
    def start_owned_backend():
        nonlocal session
        session = BackendSession(root, backend_offline=args.offline_integration_smoke, parent=app)
        session.snapshot.connect(adapter.accept)
        session.status.connect(adapter.set_status)
        session.failed.connect(adapter.unknown)
        session.validated_sample.connect(power.accept)
        session.failed.connect(power.disconnected)
        session.start()
        logging.info('Frontend started; private backend requested')
        logging.info('Backend PID=%s', session.process.processId())
    power = HibernateController(load_power_config(root/'power.ini',
        offline=args.offline_smoke or args.offline_integration_smoke), parent=app)
    app.aboutToQuit.connect(power.stop)
    app.aboutToQuit.connect(stop_owned_backend)
    def capture():
        try:
            scene.render_image(logs/'offline-smoke.png')
            if not view.grab().save(str(logs/'offline-window.png')):
                raise OSError('Window capture failed')
            logging.info('Offline smoke captured')
            app.exit(0)
        except Exception:
            logging.exception('Offline smoke failed')
            app.exit(3)
    if args.offline_smoke:
        adapter.set_status('Локальная проверка · ядро не запущено')
        logging.info('Offline smoke: no backend, COM, GVRET, audio or CAN TX')
        QTimer.singleShot(1000, capture)
    else:
        start_owned_backend()
        if args.offline_integration_smoke:
            captured = [False]
            def received(_packet):
                if not captured[0]:
                    captured[0] = True
                    logging.info('Packaged IPC integration state received')
                    QTimer.singleShot(2000, capture)
            session.snapshot.connect(received)
            QTimer.singleShot(10000, lambda: app.exit(3) if not captured[0] else None)
    def exception_hook(exc_type, value, trace):
        logging.error('Frontend failed', exc_info=(exc_type,value,trace))
        if session:
            session.stop()
        app.exit(1)
    sys.excepthook = exception_hook
    view.show()
    result = app.exec()
    if session:
        session.stop()
    logging.info('Frontend exited code=%s', result)
    return result


if __name__ == '__main__':
    raise SystemExit(main())
