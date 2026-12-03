"""Select the external display and preserve the laptop's runtime display.ini."""
import math
from PySide6.QtCore import QObject, QSettings, QRect, QTimer, QEvent, QElapsedTimer
from PySide6.QtGui import QGuiApplication


def matches_screen(screen, name, serial=''):
    return bool(name) and screen.name() == name and (not serial or screen.serialNumber() == serial)


def preferred_screen(screens, primary, configured_name='', configured_serial=''):
    # Closing the laptop can make the calibrated external display primary.
    # Physical identity takes precedence over the current primary/secondary role.
    configured = next((s for s in screens if matches_screen(s, configured_name, configured_serial)), None)
    if configured is not None:
        return configured
    return next((s for s in screens if s != primary), primary if primary in screens else (screens[0] if screens else None))


def visible_geometry(screen, available, values=None):
    if values is None:
        return available
    try:
        x, y, width, height = (float(v) for v in values)
    except (ValueError, TypeError):
        return available
    if (not all(math.isfinite(v) for v in (x, y, width, height)) or min(x, y) < 0
            or min(width, height) <= 0 or x+width > 1.000001 or y+height > 1.000001):
        return available
    rnd = lambda v: math.floor(v + .5)
    result = QRect(screen.x()+rnd(x*screen.width()), screen.y()+rnd(y*screen.height()),
                   rnd(width*screen.width()), rnd(height*screen.height())).intersected(screen)
    return available if result.isEmpty() else result


class DisplayPlacement(QObject):
    def __init__(self, view, config_path, log):
        super().__init__(view)
        self.view, self.config_path, self.log = view, config_path, log
        self.pending = False
        self._placing = False
        self._window = None
        self._window_signals = []
        self._target = None
        self._screens = {}
        self._settle_times = (0, 100, 300, 700)
        self._settle_stage = 0
        self._settle_clock = QElapsedTimer()
        self._timer = QTimer(self)
        self._timer.setSingleShot(True)
        self._timer.timeout.connect(self._settle)
        view.installEventFilter(self)
        app = QGuiApplication.instance()
        for screen in app.screens():
            self.watch(screen)
        app.screenAdded.connect(self.added)
        app.screenRemoved.connect(self.removed)
        app.primaryScreenChanged.connect(self.schedule)

    def watch(self, screen):
        if screen in self._screens:
            return
        signals = [screen.geometryChanged, screen.availableGeometryChanged]
        for name in ('logicalDotsPerInchChanged', 'physicalDotsPerInchChanged'):
            signal = getattr(screen, name, None)
            if signal is not None:
                signals.append(signal)
        for signal in signals:
            signal.connect(self.schedule)
        self._screens[screen] = signals

    def added(self, screen):
        self.watch(screen)
        self.schedule()

    def removed(self, screen):
        for signal in self._screens.pop(screen, ()):
            try:
                signal.disconnect(self.schedule)
            except (RuntimeError, TypeError):
                pass  # Qt can already be destroying the removed QScreen.
        self._target = None
        self.schedule()

    def schedule(self, *_args):
        if not self._placing and not self.pending:
            self.pending = True
            self._settle_stage = 0
            self._settle_clock.start()
            self._timer.start(0)

    def _settle(self):
        self.place()
        self._settle_stage += 1
        if self._settle_stage < len(self._settle_times):
            self._timer.start(max(1, self._settle_times[self._settle_stage] - self._settle_clock.elapsed()))
        else:
            self.pending = False

    def _bind_window(self):
        window = self.view.windowHandle()
        if window is None or window is self._window:
            return
        for signal, callback in self._window_signals:
            try:
                signal.disconnect(callback)
            except (RuntimeError, TypeError):
                pass
        self._window_signals = []
        if self._window is not None:
            try:
                self._window.removeEventFilter(self)
            except RuntimeError:
                pass
        self._window = window
        window.installEventFilter(self)
        self._window_signals = [(window.screenChanged, self.schedule), (window.destroyed, self._window_destroyed)]
        # Native relocation can arrive after the last QScreen topology signal,
        # before QWidget has acknowledged the new native geometry.
        for signal in (window.xChanged, window.yChanged, window.widthChanged, window.heightChanged):
            self._window_signals.append((signal, self._window_changed))
        for signal, callback in self._window_signals:
            signal.connect(callback)

    def _window_destroyed(self):
        self._window = None
        self._window_signals = []

    def _window_changed(self, *_args):
        if self._placing or self._target is None:
            return
        screen, rect = self._target
        if (self.view.geometry() != rect or self._window.geometry() != rect
                or self._window.screen() != screen):
            self.schedule()

    def eventFilter(self, watched, event):
        kind = event.type()
        if watched is self.view and kind in (QEvent.Type.Show, QEvent.Type.WinIdChange):
            self._bind_window()
            self.schedule()
        elif kind in (QEvent.Type.Move, QEvent.Type.Resize):
            self._window_changed()
        elif kind in (QEvent.Type.ScreenChangeInternal, QEvent.Type.DevicePixelRatioChange):
            self.schedule()
        return False

    def place(self):
        app = QGuiApplication.instance()
        config = QSettings(str(self.config_path), QSettings.Format.IniFormat)
        config.beginGroup('Display')
        name, serial = config.value('screenName', ''), config.value('serialNumber', '')
        screen = preferred_screen(app.screens(), app.primaryScreen(), name, serial)
        if screen is None:
            self._target = None
            return
        region = None
        if matches_screen(screen, name, serial):
            region = [config.value(k) for k in ('x', 'y', 'width', 'height')]
        rect = visible_geometry(screen.geometry(), screen.availableGeometry(), region)
        self._placing = True
        try:
            self.view.winId()  # Creates a hidden native window; it is not shown yet.
            self._bind_window()
            self._target = screen, QRect(rect)
            changed = False
            if self._window.screen() != screen:
                self._window.setScreen(screen)
                changed = True
            if self.view.geometry() != rect:
                self.view.setGeometry(rect)
                changed = True
            elif self._window.geometry() != rect:
                # A late native event can precede QWidget's cached geometry.
                self._window.setGeometry(rect)
                changed = True
            if changed:
                self.log(f'Display name={screen.name()} serial={screen.serialNumber()} dpr={screen.devicePixelRatio()} '
                         f'window={rect.x()},{rect.y()} {rect.width()}x{rect.height()}')
        finally:
            self._placing = False
