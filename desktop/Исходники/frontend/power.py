"""Opt-in engine-idle hibernation; source freshness uses the IPC QPC clock."""
import configparser
import ctypes
from dataclasses import dataclass
import logging
import math
import os
import threading
from pathlib import Path

from PySide6.QtCore import QObject, QTimer, QProcess, QCoreApplication, QAbstractNativeEventFilter
from runtime import monotonic_ms

RPM_RUNNING = 300


class WindowsLidMonitor:
    """Read-only power notification; unknown state inhibits automatic S4."""
    def __init__(self, log=logging.info):
        self._lock = threading.Lock()
        self._snapshot = (0, None)
        self.handle = ctypes.c_void_p()
        self.dll = None
        self.callback = None
        if os.name != 'nt':
            return
        try:
            callback_type = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p,
                                               ctypes.c_ulong, ctypes.c_void_p)
            class Subscription(ctypes.Structure):
                _fields_ = [('callback', callback_type), ('context', ctypes.c_void_p)]
            self.dll = ctypes.WinDLL('powrprof.dll')
            register = self.dll.PowerSettingRegisterNotification
            register.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                 ctypes.POINTER(Subscription), ctypes.POINTER(ctypes.c_void_p)]
            register.restype = ctypes.c_ulong
            self.dll.PowerSettingUnregisterNotification.argtypes = [ctypes.c_void_p]
            self.dll.PowerSettingUnregisterNotification.restype = ctypes.c_ulong
            import uuid
            guid = ctypes.create_string_buffer(uuid.UUID('BA3E0F4D-B817-4094-A2D1-D56379E6A0F3').bytes_le)
            def changed(_context, kind, setting):
                if kind == 0x8013 and setting:
                    length = ctypes.c_uint32.from_address(setting+16).value
                    if length == 4:
                        value = ctypes.c_uint32.from_address(setting+20).value
                        value = value if value in (0, 1) else None
                        with self._lock:
                            revision, old = self._snapshot
                            if old != value:
                                self._snapshot = (revision+1, value)
                return 0
            self.callback = callback_type(changed)
            self.subscription = Subscription(self.callback, None)
            error = register(guid, 2, ctypes.byref(self.subscription), ctypes.byref(self.handle))
            if error:
                raise OSError(error, 'lid notification registration failed')
        except (OSError, AttributeError) as error:
            log('Power lid monitor unavailable; automatic hibernation inhibited: %s' % error)

    def snapshot(self):
        with self._lock:
            return self._snapshot

    def close(self):
        if self.handle.value:
            self.dll.PowerSettingUnregisterNotification(self.handle)
            self.handle = ctypes.c_void_p()


@dataclass(frozen=True)
class PowerConfig:
    enabled: bool = False
    idle_seconds: int = 300


def load_power_config(path, offline=False, log=logging.info):
    if offline:
        log('Power disabled: offline smoke/integration override')
        return PowerConfig()
    path = Path(path)
    if not path.is_file():
        log('Power disabled: power.ini missing (explicit opt-in required)')
        return PowerConfig()
    try:
        parser = configparser.ConfigParser(interpolation=None)
        with path.open(encoding='utf-8-sig') as stream:
            parser.read_file(stream)
        if parser.defaults() or parser.sections() != ['Power']:
            raise ValueError('expected only [Power]')
        section = parser['Power']
        if set(section) != {'enabled', 'idle_seconds'}:
            raise ValueError('expected enabled and idle_seconds')
        enabled = section.getboolean('enabled')
        seconds = section.getint('idle_seconds')
        if not 30 <= seconds <= 3600:
            raise ValueError('idle_seconds must be 30..3600')
        config = PowerConfig(enabled, seconds)
    except (OSError, UnicodeError, configparser.Error, ValueError) as error:
        log('Power disabled: invalid power.ini (%s)' % type(error).__name__)
        return PowerConfig()
    log('Power %s: idle_seconds=%d; running RPM >=300; missing RPM counts as idle' %
        ('enabled' if config.enabled else 'disabled', config.idle_seconds))
    return config


class IdlePolicy:
    """Pure state machine. Each continuous idle interval allows one attempt."""
    def __init__(self, config, clock=monotonic_ms, log=lambda _message: None):
        self.config, self.clock, self.log = config, clock, log
        self.rpm = None
        self.rpm_deadline = None
        self.idle_since = clock() if config.enabled else None
        self.attempted = False
        self.last_bucket = None
        self.mode = None
        self.last_running_evidence = clock()

    def _expire(self, now):
        if self.rpm_deadline is not None and self.rpm_deadline <= now:
            expiry = self.rpm_deadline
            was_running = self.rpm is not None and self.rpm >= RPM_RUNNING
            self.rpm = self.rpm_deadline = None
            if was_running and self.idle_since is None:
                self.idle_since = expiry

    def observe(self, rpm, deadline, last_running_ms=None):
        if not self.config.enabled:
            return
        now = self.clock()
        self._expire(now)
        # Original backend receipt proof survives native/IPC value coalescing.
        # A repeated timestamp must never extend an idle interval.
        if (type(last_running_ms) in (int, float) and math.isfinite(last_running_ms)
                and self.last_running_evidence < last_running_ms <= now+5):
            self.last_running_evidence = last_running_ms
            self.idle_since = None
            self.attempted = False
            self.last_bucket = None
            self.mode = 'running evidence'
            self.log('Power countdown cancelled/reset: new source RPM >=300 evidence')
        fresh = (type(rpm) in (int, float) and math.isfinite(rpm)
                 and 0 <= rpm <= 20000 and type(deadline) in (int, float)
                 and math.isfinite(deadline) and deadline > now)
        self.rpm, self.rpm_deadline = (rpm, deadline) if fresh else (None, None)
        if fresh and rpm >= RPM_RUNNING:
            self.last_running_evidence = max(self.last_running_evidence, now)
            self.idle_since = None
            self.attempted = False
            self.last_bucket = None
            if self.mode != 'running':
                self.log('Power countdown cancelled/reset: fresh RPM >=300')
            self.mode = 'running'
        elif self.idle_since is None:
            self.idle_since = now

    def disconnected(self):
        self.observe(None, None)

    def tick(self):
        if not self.config.enabled:
            return False
        now = self.clock()
        self._expire(now)
        if self.rpm is not None and self.rpm >= RPM_RUNNING:
            return False
        if self.idle_since is None:
            self.idle_since = now
        if self.attempted:
            return False
        remaining = max(0, self.config.idle_seconds - (now-self.idle_since)/1000)
        bucket = math.ceil(remaining/60)
        mode = 'missing' if self.rpm is None else 'low'
        if self.mode != mode or self.last_bucket != bucket:
            self.log('Power countdown: %s RPM; remaining_seconds=%d' % (mode, math.ceil(remaining)))
            self.mode, self.last_bucket = mode, bucket
        if remaining > 0:
            return False
        self.attempted = True
        self.log('Power idle deadline reached; one hibernation attempt')
        return True

    def resume(self):
        self.rpm = self.rpm_deadline = None
        self.idle_since = self.clock() if self.config.enabled else None
        self.attempted = False
        self.last_bucket = None
        self.mode = None
        self.last_running_evidence = max(self.last_running_evidence, self.clock())
        self.log('Power resumed: stale RPM cleared; new full idle interval')

    def deadline_reached(self):
        """Revalidate a queued attempt without consuming a second attempt."""
        now = self.clock()
        self._expire(now)
        return (self.config.enabled and self.idle_since is not None
                and (self.rpm is None or self.rpm < RPM_RUNNING)
                and now-self.idle_since >= self.config.idle_seconds*1000)


def flush_logs():
    for handler in logging.getLogger().handlers:
        handler.flush()


class WindowsHibernateAction(QObject):
    """One asynchronous absolute executable invocation, never a shell or /f."""
    def __init__(self, parent=None):
        super().__init__(parent)
        self.process = QProcess(self)
        self.process.setStandardOutputFile(QProcess.nullDevice())
        self.process.setStandardErrorFile(QProcess.nullDevice())
        self.process.finished.connect(self._finished)
        self.process.errorOccurred.connect(lambda _error: self._complete(False, 'shutdown process error'))
        self.timeout = QTimer(self)
        self.timeout.setSingleShot(True)
        self.timeout.timeout.connect(self._timed_out)
        self.callback = None

    def request(self, callback):
        if self.callback is not None:
            callback(False, 'shutdown request already pending')
            return
        executable = Path(os.environ.get('SystemRoot', r'C:\Windows'))/'System32'/'shutdown.exe'
        if os.name != 'nt' or not executable.is_absolute() or not executable.is_file():
            callback(False, 'absolute Windows shutdown.exe unavailable')
            return
        self.callback = callback
        self.timeout.start(15000)
        self.process.start(str(executable), ['/h'])

    def _finished(self, exit_code, status):
        accepted = status == QProcess.ExitStatus.NormalExit and exit_code == 0
        self._complete(accepted, 'request accepted' if accepted else 'shutdown exit code=%d' % exit_code)

    def _timed_out(self):
        self.process.kill()
        self._complete(False, 'shutdown command timeout')

    def _complete(self, accepted, reason):
        if self.callback is None:
            return
        self.timeout.stop()
        callback, self.callback = self.callback, None
        callback(accepted, reason)


class _PowerEvents(QAbstractNativeEventFilter):
    def __init__(self, controller):
        super().__init__()
        self.controller = controller
        self.suspended = False

    def nativeEventFilter(self, event_type, message):
        if os.name == 'nt' and bytes(event_type) in (b'windows_generic_MSG', b'windows_dispatcher_MSG'):
            from ctypes.wintypes import MSG
            msg = ctypes.cast(int(message), ctypes.POINTER(MSG)).contents
            if msg.message == 0x0218:  # WM_POWERBROADCAST
                if msg.wParam == 4:  # PBT_APMSUSPEND
                    self.suspended = True
                elif msg.wParam in (7, 18) and (self.suspended or self.controller.request_accepted):
                    self.suspended = False
                    self.controller.resume()
        return False, 0


class HibernateController(QObject):
    def __init__(self, config, parent=None,
                 clock=monotonic_ms, action=None, flush=flush_logs, log=logging.info,
                 lid_monitor=None):
        super().__init__(parent)
        self.policy = IdlePolicy(config, clock, log)
        self.flush, self.log = flush, log
        self.action = action if action is not None else WindowsHibernateAction(self)
        self.request_accepted = False
        self.preflight_pending = False
        self.inflight = False
        self.generation = 0
        self.lid_monitor = (lid_monitor if lid_monitor is not None else WindowsLidMonitor(log)) if config.enabled else None
        self.lid_snapshot = None
        self.timer = QTimer(self)
        self.timer.setInterval(250)
        self.timer.timeout.connect(self.check)
        self.events = _PowerEvents(self)
        if config.enabled:
            self._lid_allows_hibernation()
            QCoreApplication.instance().installNativeEventFilter(self.events)
            self.timer.start()

    def accept(self, packet):
        payload, deadlines, _media = packet[:3]
        proof = packet[3] if len(packet) == 4 else None
        self.policy.observe(payload.get('rpm'), deadlines.get('rpm'), proof)

    def disconnected(self, _reason=''):
        self.policy.disconnected()

    def check(self):
        if not self._lid_allows_hibernation() or self.inflight or not self.policy.tick():
            return
        self.inflight = True
        self.preflight_pending = True
        self.generation += 1
        generation = self.generation
        # Give already queued fresh IPC samples a turn before the OS request.
        # The backend stays alive; never block the GUI on its shutdown/flush.
        QTimer.singleShot(0, lambda: self._preflight(generation))

    def _preflight(self, generation):
        if not self._lid_allows_hibernation():
            return
        if generation != self.generation or not self.preflight_pending:
            return
        self.preflight_pending = False
        try:
            self.flush()
            if not self._lid_allows_hibernation() or not self.policy.deadline_reached():
                self.inflight = False
                self.log('Power queued request cancelled: idle deadline no longer holds')
                return
            self.action.request(lambda accepted, reason: self._completed(generation, accepted, reason))
        except Exception as error:
            self._completed(generation, False, str(error))

    def _completed(self, generation, accepted, reason):
        if generation != self.generation or not self.inflight:
            return
        self.inflight = False
        self.request_accepted = accepted
        self.log('Power hibernation %s: %s' % ('request accepted (S4 not verified)' if accepted else 'failed', reason))

    def resume(self):
        self.generation += 1
        self.inflight = False
        self.preflight_pending = False
        self.request_accepted = False
        self.policy.resume()

    def stop(self):
        self.generation += 1
        self.inflight = False
        self.preflight_pending = False
        self.timer.stop()
        if self.lid_monitor is not None:
            self.lid_monitor.close()
        QCoreApplication.instance().removeNativeEventFilter(self.events)

    def _lid_allows_hibernation(self):
        snapshot = self.lid_monitor.snapshot() if self.lid_monitor is not None else (0, None)
        if snapshot != self.lid_snapshot:
            self.lid_snapshot = snapshot
            self.policy.idle_since = None
            self.policy.attempted = False
            self.policy.last_bucket = self.policy.mode = None
            if self.preflight_pending:
                self.generation += 1
                self.preflight_pending = self.inflight = False
            state = {0: 'closed; new full idle interval', 1: 'open; hibernation inhibited'}.get(snapshot[1], 'unknown; hibernation inhibited')
            self.log('Power lid: '+state)
            if snapshot[1] == 0:
                self.policy.idle_since = self.policy.clock()
        if snapshot[1] != 0:
            self.policy.idle_since = None
            return False
        return True
