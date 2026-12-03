import os
os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

from PySide6.QtCore import QObject, QRect, QEventLoop, QTimer, Qt, Signal, QElapsedTimer, QCoreApplication, QEvent
from PySide6.QtWidgets import QApplication, QGraphicsScene
from PySide6.QtTest import QTest
from display import DisplayPlacement, preferred_screen
from dashboard.window import DashboardView


APP = QApplication.instance() or QApplication([])


def wait_for(predicate, milliseconds=1000):
    elapsed = QElapsedTimer(); elapsed.start()
    while not predicate() and elapsed.elapsed() < milliseconds:
        QTest.qWait(5)
    return predicate()


def write_calibration(path):
    path.write_text('[Display]\nscreenName=ASLHDMI\nserialNumber=0001\nx=0\ny=0.003703703703703704\nwidth=1\nheight=0.6666666666666666\n', encoding='utf-8')


class CountingDashboardView(DashboardView):
    def __init__(self, scene):
        self.geometry_writes = []
        super().__init__(scene)

    def setGeometry(self, rect):
        self.geometry_writes.append(QRect(rect))
        super().setGeometry(rect)


class Screen(QObject):
    geometryChanged = Signal(QRect)
    availableGeometryChanged = Signal(QRect)
    logicalDotsPerInchChanged = Signal(float)
    physicalDotsPerInchChanged = Signal(float)

    def __init__(self, name, serial, geometry, dpr=1):
        super().__init__()
        self._name, self._serial, self._geometry = name, serial, geometry
        self._dpr = dpr

    def name(self): return self._name
    def serialNumber(self): return self._serial
    def geometry(self): return self._geometry
    def availableGeometry(self): return self._geometry.adjusted(0, 0, 0, -40)
    def devicePixelRatio(self): return self._dpr


class TopologyModel(QObject):
    screenAdded = Signal(object)
    screenRemoved = Signal(object)
    primaryScreenChanged = Signal(object)

    def __init__(self, screens, primary):
        super().__init__()
        self.current_screens, self.primary = screens, primary

    def screens(self): return self.current_screens
    def primaryScreen(self): return self.primary


class ModelWindow(QObject):
    screenChanged = Signal(object)
    xChanged = Signal(int)
    yChanged = Signal(int)
    widthChanged = Signal(int)
    heightChanged = Signal(int)

    def __init__(self, view):
        super().__init__(view)
        self.view = view

    def screen(self): return self.view.screen
    def geometry(self): return self.view.rect
    def setScreen(self, screen):
        self.view.screen = screen
        self.screenChanged.emit(screen)

    def setGeometry(self, rect):
        self.view.rect = QRect(rect)
        self.xChanged.emit(rect.x()); self.yChanged.emit(rect.y())
        self.widthChanged.emit(rect.width()); self.heightChanged.emit(rect.height())


class View(QObject):
    def __init__(self):
        super().__init__()
        self.screen, self.rect = None, QRect()
        self.window = ModelWindow(self)

    def winId(self): return 1
    def windowHandle(self): return self.window
    def geometry(self): return self.rect
    def setGeometry(self, rect): self.window.setGeometry(rect)


class DisplayTests(unittest.TestCase):
    def test_qt_window_late_resize_after_last_screen_notice_is_repaired(self):
        # Real offscreen QWidget/QWindow lifecycle, real QScreen throughout.
        # Inject only the late OS-style relocation, after the app's signal wave.
        # Offscreen QScreen has no physical name; calibration is tested in the
        # separate topology model, never by giving QWindow a fake QScreen.
        screen = APP.primaryScreen()
        scene = QGraphicsScene(); scene.setSceneRect(0, 0, 2048, 768)
        view = CountingDashboardView(scene)
        view.setWindowFlags(Qt.WindowType.Window | Qt.WindowType.FramelessWindowHint)
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory)/'display.ini'
            config.write_text('[Display]\nscreenName=ASLHDMI\nserialNumber=0001\nx=0\ny=0.003703703703703704\nwidth=1\nheight=0.6666666666666666\n', encoding='utf-8')
            original = config.read_bytes()
            placement = DisplayPlacement(view, config, lambda _text: None)
            placement.place(); view.show(); QTest.qWait(30)
            target = QRect(view.geometry())
            self.assertIs(view.windowHandle().screen(), screen)
            placement.schedule()
            injected = []
            def late_relocation():
                view.windowHandle().setGeometry(QRect(0, 0, 1920, 1040))
                injected.append(QRect(view.windowHandle().geometry()))
            QTimer.singleShot(80, late_relocation)
            loop = QEventLoop(); QTimer.singleShot(850, loop.quit); loop.exec()
            self.assertTrue(injected)
            self.assertNotEqual(injected[0], target)
            self.assertEqual(view.windowHandle().geometry(), target,
                'late native resize must recover without a second screen geometry signal')
            self.assertEqual(config.read_bytes(), original)
        view.close(); view.deleteLater(); APP.processEvents()

    def test_qt_unchanged_placement_does_not_write_geometry_or_repeat_log(self):
        screen = APP.primaryScreen()
        scene = QGraphicsScene(); view = CountingDashboardView(scene)
        view.setWindowFlags(Qt.WindowType.Window | Qt.WindowType.FramelessWindowHint)
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory)/'display.ini'
            logs = []
            placement = DisplayPlacement(view, config, logs.append)
            placement.place(); view.show(); QTest.qWait(30)
            writes, messages = len(view.geometry_writes), len(logs)
            placement.place(); placement.place(); APP.processEvents()
            self.assertEqual(len(view.geometry_writes), writes)
            self.assertEqual(len(logs), messages)
            self.assertFalse(config.exists(), 'runtime placement must not create calibration')
        view.close(); view.deleteLater(); APP.processEvents()

    def test_qt_widget_move_resize_after_settle_recovers_then_stays_quiet(self):
        scene = QGraphicsScene(); view = CountingDashboardView(scene)
        view.setWindowFlags(Qt.WindowType.Window | Qt.WindowType.FramelessWindowHint)
        with tempfile.TemporaryDirectory() as directory:
            logs = []
            placement = DisplayPlacement(view, Path(directory)/'missing.ini', logs.append)
            placement.place(); view.show()
            self.assertTrue(wait_for(lambda: not placement.pending))
            target = QRect(view.geometry())
            view.move(-31, -27); view.resize(640, 480)
            self.assertNotEqual(view.geometry(), target)
            self.assertTrue(wait_for(lambda: view.geometry() == target and view.windowHandle().geometry() == target))
            self.assertTrue(wait_for(lambda: not placement.pending))
            writes, messages = len(view.geometry_writes), len(logs)
            QTest.qWait(150)
            self.assertEqual((len(view.geometry_writes), len(logs)), (writes, messages))
        view.close(); view.deleteLater(); APP.processEvents()

    def test_qt_pending_settle_is_cancelled_with_view_lifetime(self):
        from shiboken6 import isValid
        scene = QGraphicsScene(); view = CountingDashboardView(scene)
        with tempfile.TemporaryDirectory() as directory:
            logs = []
            placement = DisplayPlacement(view, Path(directory)/'missing.ini', logs.append)
            placement.place(); placement.schedule()
            view.deleteLater()
            QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)
            self.assertFalse(isValid(placement))
            messages = len(logs); QTest.qWait(150)
            self.assertEqual(len(logs), messages)

    def test_topology_model_signals_repair_sole_primary_and_reconnect_new_screen(self):
        internal = Screen('internal', 'laptop', QRect(0, 0, 1366, 768))
        external = Screen('ASLHDMI', '0001', QRect(1366, 0, 1920, 1080))
        app = TopologyModel([internal, external], internal)
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory)/'display.ini'; write_calibration(config)
            original = config.read_bytes(); view = View()
            with patch('display.QGuiApplication', SimpleNamespace(instance=lambda: app)):
                placement = DisplayPlacement(view, config, lambda _text: None); placement.place()
                external._geometry = QRect(0, 0, 1920, 1080)
                app.current_screens, app.primary = [external], external
                app.screenRemoved.emit(internal); app.primaryScreenChanged.emit(external)
                for _ in range(100): external.geometryChanged.emit(external.geometry())
                self.assertTrue(wait_for(lambda: view.rect == QRect(0, 4, 1920, 720)))
                app.current_screens, app.primary = [], None; app.screenRemoved.emit(external)
                placement.place()  # No screen must not dereference a removed target.
                replacement = Screen('ASLHDMI', '0001', QRect(-1920, -100, 1920, 1080))
                app.current_screens, app.primary = [replacement], replacement
                app.screenAdded.emit(replacement)
                self.assertTrue(wait_for(lambda: view.screen is replacement and view.rect == QRect(-1920, -96, 1920, 720)))
                self.assertEqual(config.read_bytes(), original)
            view.deleteLater(); QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)

    def test_topology_model_mixed_dpi_uses_logical_coordinates_without_scaling_dpr(self):
        external = Screen('ASLHDMI', '0001', QRect(-1280, -40, 1280, 720), dpr=1.5)
        other = Screen('ASLHDMI', 'other', QRect(0, 0, 1920, 1080), dpr=2)
        app = TopologyModel([other, external], other)
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory)/'display.ini'; write_calibration(config)
            view = View()
            with patch('display.QGuiApplication', SimpleNamespace(instance=lambda: app)):
                placement = DisplayPlacement(view, config, lambda _text: None); placement.place()
                self.assertEqual(view.rect, QRect(-1280, -37, 1280, 480))
                external._geometry = QRect(-1920, -100, 1920, 1080); external._dpr = 1
                external.logicalDotsPerInchChanged.emit(96)
                self.assertTrue(wait_for(lambda: view.rect == QRect(-1920, -96, 1920, 720)))
                app.current_screens, app.primary = [other], other; app.screenRemoved.emit(external)
                self.assertTrue(wait_for(lambda: view.screen is other))
                self.assertEqual(view.rect, QRect(0, 0, 1920, 1040))
            view.deleteLater(); QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)

    def test_configured_identity_wins_over_primary_role_and_respects_serial(self):
        internal = Screen('internal', 'laptop', QRect(0, 0, 1366, 768))
        external = Screen('ASLHDMI', '0001', QRect(1366, 0, 1920, 1080))
        other = Screen('ASLHDMI', 'other', QRect(-1920, 0, 1920, 1080))
        self.assertIs(preferred_screen([internal, external], external, 'ASLHDMI', '0001'), external)
        self.assertIs(preferred_screen([other, external], external, 'ASLHDMI', '0001'), external)
        self.assertIs(preferred_screen([internal], internal, 'ASLHDMI', '0001'), internal)

    def test_topology_model_preserves_calibration_through_lid_and_removal(self):
        internal = Screen('internal', 'laptop', QRect(0, 0, 1366, 768))
        external = Screen('ASLHDMI', '0001', QRect(1366, 0, 1920, 1080))
        app = SimpleNamespace(screens=lambda: [internal, external], primaryScreen=lambda: internal,
                              screenAdded=Mock(), screenRemoved=Mock(), primaryScreenChanged=Mock())
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / 'display.ini'
            config.write_text('[Display]\nscreenName=ASLHDMI\nserialNumber=0001\nx=0\ny=0.003703703703703704\nwidth=1\nheight=0.6666666666666666\n', encoding='utf-8')
            original = config.read_bytes()
            view = View()
            with patch('display.QGuiApplication', SimpleNamespace(instance=lambda: app)):
                placement = DisplayPlacement(view, config, lambda text: None)
                # Keep both wrappers alive until the parent and its placement
                # child are destroyed; GC alone can invalidate Python slots.
                def cleanup_model_view(view=view, placement=placement):
                    view.deleteLater()
                    QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)
                self.addCleanup(cleanup_model_view)
                placement.place()
                self.assertEqual(view.rect, QRect(1366, 4, 1920, 720))
                # Lid closed: the very same HDMI screen becomes the sole primary.
                external._geometry = QRect(0, 0, 1920, 1080)
                app.screens, app.primaryScreen = lambda: [external], lambda: external
                placement.place()
                self.assertEqual(view.rect, QRect(0, 4, 1920, 720))
                # Internal reappears while HDMI remains primary; do not jump to it.
                app.screens = lambda: [external, internal]
                placement.place()
                self.assertIs(view.screen, external)
                self.assertEqual(view.rect, QRect(0, 4, 1920, 720))
                # Actual HDMI removal uses internal available geometry, not its calibration.
                app.screens, app.primaryScreen = lambda: [internal], lambda: internal
                placement.place()
                self.assertEqual(view.rect, QRect(0, 0, 1366, 728))
                external._geometry = QRect(-1920, -100, 1920, 1080)
                app.screens = lambda: [internal, external]
                placement.place()
                self.assertEqual(view.rect, QRect(-1920, -96, 1920, 720))
            self.assertEqual(config.read_bytes(), original)


if __name__ == '__main__':
    unittest.main()
