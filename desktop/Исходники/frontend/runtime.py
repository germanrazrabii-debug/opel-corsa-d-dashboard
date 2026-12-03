"""Bounded, authenticated, local-only presentation IPC and child ownership."""
import base64
import ctypes
import json
import logging
import math
import os
from pathlib import Path
import secrets
import sys
import time
import uuid

from PySide6.QtCore import QObject, Signal, QTimer, QProcess, QProcessEnvironment
from PySide6.QtNetwork import QLocalServer, QLocalSocket
from dashboard.telemetry import INDICATORS, RANGES
from dashboard.ipc_status import SLOTS, parse_status
from dashboard.turns import parse_request

MAX_FRAME = 1024 * 1024
STARTUP_TIMEOUT_MS = 15000
FRESH_TIMEOUT_MS = 2000


class StaleSnapshot(ValueError):
    """A fully validated envelope that may be drained, never presented."""
INDICATOR_MAP = {
    'high_beam_enabled': 'high_beam', 'low_beam_enabled': 'headlight',
    'position_lights_enabled': 'position_light',
    'driver_door_open': 'doors', 'reverse_enabled': 'reverse',
}
TURN_MAP = {'left_turn_signal': 'turn_left', 'right_turn_signal': 'turn_right'}


def monotonic_ms():
    # Same system QPC epoch as the C++ backend, independent of wall clock/DPI.
    return time.perf_counter() * 1000


def encode(message):
    return (json.dumps(message, separators=(',', ':'), allow_nan=False) + '\n').encode('utf-8')


def finite_number(value):
    return type(value) in (int, float) and -1e12 <= value <= 1e12 and math.isfinite(value)


def parse_engine_activity(message):
    if 'engine_activity' not in message:
        return None
    activity = message['engine_activity']
    if not isinstance(activity, dict) or set(activity) != {'last_running_ms'}:
        raise ValueError('Invalid engine activity proof')
    value = activity['last_running_ms']
    if value is not None and (not finite_number(value) or not 0 <= value <= message['sent_ms']+5):
        raise ValueError('Invalid engine activity time')
    return value


def parse_media(media):
    """An invalid audio section clears music; valid CAN data still advances."""
    valid = isinstance(media, dict) and type(media.get('available')) is bool
    if valid:
        valid = all(isinstance(media.get(key), str) and len(media[key]) <= (512*1024 if key == 'artwork' else 256)
                    for key in ('title', 'artist', 'album', 'playback', 'artwork'))
        valid &= all(type(media.get(key)) is int and (-1 if key == 'volume' else 0) <= media[key] <= (100 if key == 'volume' else 10**12)
                     for key in ('duration_ms', 'position_ms', 'volume'))
        valid &= all(type(media[key]) is int and -1 <= media[key] <= 100
                     for key in ('source_volume', 'output_volume') if key in media)
        valid &= type(media.get('muted')) is bool
    return media if valid else {'available': False}


def parse_snapshot(message, session, sequence, now=None):
    now = monotonic_ms() if now is None else now
    if (message.get('type') != 'state' or type(message.get('version')) is not int or message.get('version') != 1
            or message.get('session') != session or type(message.get('seq')) is not int
            or not sequence < message['seq'] <= 2**53-1 or not finite_number(message.get('sent_ms'))):
        raise ValueError('Invalid IPC envelope')
    sent = message['sent_ms']
    if now - sent < -5:
        raise ValueError('Delayed IPC snapshot')
    if 'ready' in message and type(message['ready']) is not bool:
        raise ValueError('Invalid backend readiness')
    parse_engine_activity(message)
    sensors = message.get('sensors')
    indicators = message.get('indicators')
    media = message.get('media')
    if not isinstance(sensors, dict) or set(sensors) != set(RANGES) or not isinstance(indicators, dict):
        raise ValueError('Invalid snapshot sections')
    deadlines = {}

    def sample(name, item, boolean=False):
        if not isinstance(item, dict) or type(item.get('available')) is not bool:
            raise ValueError('Invalid availability')
        ttl = item.get('ttl_ms')
        if type(ttl) is not int or not 0 <= ttl <= 10000:
            raise ValueError('Invalid source TTL')
        if not item['available']:
            return None
        value = item.get('value')
        if boolean:
            if type(value) is not bool:
                raise ValueError('Invalid indicator value')
        elif not finite_number(value) or not RANGES[name][0] <= value <= RANGES[name][1]:
            raise ValueError('Invalid sensor value')
        deadline = sent + ttl
        if deadline <= now:
            return None
        deadlines[name] = deadline
        return value

    payload = {key: sample(key, item) for key, item in sensors.items()}
    lamps = {name: None for name in INDICATORS}
    payload.update(turn_left=None, turn_right=None)
    if set(indicators) - (set(INDICATOR_MAP) | set(TURN_MAP) | {'hazard_enabled'}):
        raise ValueError('Unknown backend indicator key')
    for key, item in indicators.items():
        if key == 'hazard_enabled':
            continue
        name = INDICATOR_MAP.get(key, TURN_MAP.get(key))
        value = sample(name, item, boolean=True)
        if key in TURN_MAP:
            payload[name] = value
        else:
            lamps[name] = value
    # Hazard requests survive a neutral HS stalk. Unknown is distinct from OFF.
    hazard = sample('hazard', indicators['hazard_enabled'], boolean=True) if 'hazard_enabled' in indicators else None
    hazard_deadline = deadlines.pop('hazard', None)
    payload['turn_request'] = None
    if 'turn_request' in message:
        request = parse_request(message['turn_request'], sent, hazard, hazard_deadline)
        payload['turn_request'] = request
        if request.expires_at*1000 > now:
            deadlines['turn_request'] = request.expires_at*1000
    for turn in ('turn_left', 'turn_right'):
        direct = payload[turn]
        direct_deadline = deadlines.pop(turn, None)
        if direct is True or hazard is True:
            payload[turn] = True
            deadlines[turn] = max(d for d in (direct_deadline if direct is True else None,
                                             hazard_deadline if hazard is True else None) if d is not None)
        elif direct is False and hazard is False:
            payload[turn] = False
            deadlines[turn] = min(direct_deadline, hazard_deadline)
        else:
            payload[turn] = None
    if 'ipc_status' in message:
        diagnostic_authority,entries,diagnostic_deadlines=parse_status(message['ipc_status'],sent,now)
        payload.update(diagnostic_enabled=diagnostic_authority,diagnostics=entries,diagnostic_status=message['ipc_status']['status'])
        deadlines.update(diagnostic_deadlines)
        if diagnostic_authority:
            for entry in entries:
                slot=SLOTS[entry.name]
                if slot is None:continue
                deadlines.pop(slot,None)
                if entry.active is not None:deadlines[slot]=sent+entry.ttl_ms
                if slot in ('turn_left','turn_right'):payload[slot]=entry.active
                else:lamps[slot]=entry.active
    payload['indicators'] = lamps
    media = parse_media(media)
    payload['track'] = media['title'] if media['available'] else ''
    # Validate every section before classifying an old message as discardable.
    # Receipt time must never extend original source deadlines.
    if now - sent > 500:
        raise StaleSnapshot('Delayed IPC snapshot')
    return payload, deadlines, media


class BackendSession(QObject):
    snapshot = Signal(object)
    validated_sample = Signal(object)
    status = Signal(str)
    failed = Signal(str)

    def __init__(self, root, backend=None, backend_offline=False, parent=None):
        super().__init__(parent)
        self.root = Path(root)
        self.backend = Path(backend) if backend else self.root/'backend'/'Corsa_Backend.exe'
        self.backend_offline = backend_offline
        self.name = 'corsa-' + uuid.uuid4().hex
        self.token = secrets.token_hex(32)
        self.server = QLocalServer(self)
        self.server.setSocketOptions(QLocalServer.SocketOption.UserAccessOption)
        self.server.setMaxPendingConnections(1)
        self.server.newConnection.connect(self._accept)
        self.process = QProcess(self)
        self.process.setStandardOutputFile(QProcess.nullDevice())
        self.process.setStandardErrorFile(QProcess.nullDevice())
        self.process.finished.connect(self._finished)
        self.process.errorOccurred.connect(lambda _error: self._fail('Ядро не запущено'))
        self.socket = None
        self.buffer = bytearray()
        self.session = None
        self.sequence = 0
        self.last_running_ms = None
        self.last_frame = 0.
        self.started_at = 0.
        self.ready = False
        self.stopping = False
        self.failed_once = False
        self.watchdog = QTimer(self)
        self.watchdog.setInterval(100)
        self.watchdog.timeout.connect(self._watch)

    def start(self):
        if not self.backend.is_file() or not self.server.listen(self.name):
            self._fail('Ядро недоступно', 'backend_unavailable')
            return False
        env = QProcessEnvironment.systemEnvironment()
        env.insert('CORSA_IPC_TOKEN', self.token)
        for name in ('QT_PLUGIN_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QML_IMPORT_PATH', 'QML2_IMPORT_PATH', 'PYTHONPATH'):
            env.remove(name)
        if os.name == 'nt':
            env.insert('PATH', str(self.backend.parent) + ';' + os.environ.get('SystemRoot', r'C:\Windows') + r'\System32')
        self.process.setProcessEnvironment(env)
        self.process.setWorkingDirectory(str(self.backend.parent))
        args = ['--ipc-name', self.name, '--parent-pid', str(os.getpid())]
        args += ['--ipc-status-config', str((self.root/'vehicle.ini').resolve())]
        args += ['--offline-smoke'] if self.backend_offline else ['--gvret-bind', '0.0.0.0', '--elm-bind', '0.0.0.0']
        # PyInstaller's Qt DLL search directory must not leak into the MinGW child.
        if os.name == 'nt':
            ctypes.windll.kernel32.SetDllDirectoryW(None)
        try:
            self.process.start(str(self.backend), args)
            if not self.process.waitForStarted(2000):
                self._fail('Не удалось запустить ядро', 'process_start_timeout')
                return False
        finally:
            if os.name == 'nt' and getattr(sys, 'frozen', False):
                ctypes.windll.kernel32.SetDllDirectoryW(str(sys._MEIPASS))
        self.started_at = monotonic_ms()
        self.watchdog.start()
        self.status.emit('Ожидание ядра')
        return True

    def _accept(self):
        while self.server.hasPendingConnections():
            candidate = self.server.nextPendingConnection()
            if self.socket is not None:
                candidate.abort(); candidate.deleteLater(); continue
            self.socket = candidate
            candidate.setReadBufferSize(MAX_FRAME + 1)
            candidate.readyRead.connect(self._read)
            candidate.disconnected.connect(self._disconnected)
            self._read()

    def _read(self):
        if self.socket is None or self.stopping:
            return
        self.buffer.extend(bytes(self.socket.readAll()))
        limit = MAX_FRAME if self.session else 4096
        if len(self.buffer) > limit and b'\n' not in self.buffer:
            self._fail('Превышен размер IPC сообщения', 'ipc_size_limit'); return
        latest = None
        count = 0
        try:
            while b'\n' in self.buffer:
                count += 1
                if count > 10:
                    raise ValueError('IPC frame burst exceeded')
                line, _, rest = self.buffer.partition(b'\n')
                self.buffer = bytearray(rest)
                if len(line) > (MAX_FRAME if self.session else 4096):
                    raise ValueError('IPC frame size exceeded')
                message = json.loads(line)
                if not isinstance(message, dict):
                    raise ValueError('Invalid IPC object')
                if self.session is None:
                    if (message.get('type') != 'hello' or type(message.get('version')) is not int or message.get('version') != 1
                            or not isinstance(message.get('token'), str)
                            or not secrets.compare_digest(message['token'], self.token)
                            or not isinstance(message.get('session'), str) or len(message['session']) != 36
                            or type(message.get('ready', True)) is not bool):
                        raise ValueError('Authentication failed')
                    self.session = message['session']
                    self.ready = message.get('ready', True)
                    self.socket.write(encode({'type': 'accept', 'version': 1, 'token': self.token}))
                    self.last_frame = monotonic_ms()
                    self.status.emit('Ядро подключено' if self.ready else 'Инициализация ядра')
                else:
                    try:
                        parsed = parse_snapshot(message, self.session, self.sequence)
                    except StaleSnapshot:
                        # This frame is authenticated, ordered and structurally
                        # valid. Drain at most ten; only a fresh frame renews liveness.
                        self.sequence = message['seq']
                        continue
                    ready = message.get('ready', True)
                    # readyRead can run before an overdue watchdog callback.
                    # A fresh ready frame cannot bypass the absolute startup cap.
                    if not self.ready and monotonic_ms() - self.started_at > STARTUP_TIMEOUT_MS:
                        self._fail('Инициализация ядра не завершена', 'initialization_timeout')
                        return
                    if self.ready and not ready:
                        raise ValueError('Backend readiness regressed')
                    if ready and not self.ready:
                        self.status.emit('Ядро подключено')
                    self.ready = ready
                    activity = parse_engine_activity(message)
                    if activity is not None:
                        if self.last_running_ms is not None and activity < self.last_running_ms:
                            raise ValueError('Engine activity proof regressed')
                        self.last_running_ms = activity
                    self.validated_sample.emit((*parsed, activity))
                    latest = parsed
                    self.sequence = message['seq']
                    self.last_frame = message['sent_ms']
            if latest is not None:
                self.snapshot.emit(latest)
            if len(self.buffer) > (MAX_FRAME if self.session else 4096):
                raise ValueError('IPC partial frame size exceeded')
        except (ValueError, TypeError, KeyError, UnicodeError):
            self._fail('Ошибка протокола ядра', 'ipc_validation')

    def _watch(self):
        now = monotonic_ms()
        if self.session and not self.ready:
            if now - self.started_at > STARTUP_TIMEOUT_MS:
                self._fail('Инициализация ядра не завершена', 'initialization_timeout')
        elif now - (self.last_frame or self.started_at) > (FRESH_TIMEOUT_MS if self.session else 8000):
            self._fail('Нет данных от ядра', 'fresh_snapshot_timeout')

    def _disconnected(self):
        if not self.stopping:
            self._fail('Связь с ядром потеряна', 'ipc_disconnected')

    def _finished(self, *_args):
        if not self.stopping:
            self._fail('Ядро завершило работу', 'process_exited')

    def _fail(self, reason, code='process_error'):
        if self.stopping or self.failed_once:
            return
        self.failed_once = True
        # Fixed categories only: never write the token, media payload or raw IPC.
        logging.error('Backend failure code=%s phase=%s seq=%d', code,
                      'ready' if self.ready else 'initializing', self.sequence)
        self.failed.emit(reason)
        self.stop()

    def stop(self):
        if self.stopping:
            return
        self.stopping = True
        self.watchdog.stop()
        if self.socket is not None and self.socket.state() == QLocalSocket.LocalSocketState.ConnectedState:
            self.socket.write(encode({'type': 'shutdown', 'token': self.token}))
            self.socket.flush()
        if self.process.state() != QProcess.ProcessState.NotRunning:
            # One in-flight SQLite busy wait (3s), then up to two failed
            # transactions for telemetry, raw CAN and TX audit (18s total).
            # Allow cleanup to report bounded loss before forcing the child.
            if not self.process.waitForFinished(22000):
                self.process.terminate()
                if not self.process.waitForFinished(1000):
                    self.process.kill(); self.process.waitForFinished(1000)
        if self.socket is not None:
            self.socket.abort()
        self.server.close()
