"""Presentation adapter. All callbacks run in the GUI thread."""
import base64
from PySide6.QtCore import QObject, QTimer, QByteArray, QBuffer, QIODevice, QSize, Qt
from PySide6.QtGui import QColor, QFont, QFontMetrics, QImageReader, QPixmap
from PySide6.QtWidgets import QGraphicsSimpleTextItem, QGraphicsPixmapItem
from dashboard.telemetry import INDICATORS, RANGES
from runtime import monotonic_ms


class PanelAdapter(QObject):
    def __init__(self, scene, controller):
        super().__init__(controller)
        self.scene, self.controller = scene, controller
        self.deadlines = {}
        self.connection = 'Нет связи с ядром'
        self.status_item = QGraphicsSimpleTextItem()
        font = QFont('DejaVu Sans'); font.setPixelSize(16)
        self.status_item.setFont(font)
        self.status_item.setBrush(QColor('#b6c3bb'))
        self.status_item.setPos(52, 738)
        scene.register('connection_status', self.status_item, 2000, blink=False)
        self.subtitle = QGraphicsSimpleTextItem()
        font = QFont('DejaVu Sans'); font.setPixelSize(14)
        self.subtitle.setFont(font); self.subtitle.setBrush(QColor('#d3d8d3'))
        self.subtitle.setPos(934, 627)
        scene.register('media_details', self.subtitle, 50)
        self.cover = QGraphicsPixmapItem()
        self.cover.setPos(870, 596)
        scene.register('media_cover', self.cover, 50)
        self.cover_note = QGraphicsSimpleTextItem('♪')
        font = QFont('DejaVu Sans'); font.setPixelSize(35)
        self.cover_note.setFont(font); self.cover_note.setBrush(QColor('#d3d8d3'))
        self.cover_note.setPos(875, 593)
        scene.register('media_cover_fallback', self.cover_note, 50)
        self.artwork_key = None
        self.expiry = QTimer(self); self.expiry.setInterval(50)
        self.expiry.timeout.connect(self.expire)
        self.expiry.start()
        self.unknown(self.connection)

    def set_status(self, text):
        self.connection = text
        self.refresh_status()

    def unknown(self, reason):
        self.deadlines.clear()
        self.controller.apply_update({**{key: None for key in RANGES},
            'turn_left': None, 'turn_right': None, 'turn_request': None, 'track': '',
            'indicators': {name: None for name in INDICATORS},
            'diagnostics':tuple(item.expired() for item in self.controller.state.diagnostics)})
        self.present_media({'available': False})
        self.set_status(reason)

    def accept(self, packet):
        payload, deadlines, media = packet
        self.deadlines = deadlines
        self.controller.apply_update(payload)
        self.present_media(media)
        self.refresh_status()

    def expire(self):
        now = monotonic_ms()
        expired = [name for name, deadline in self.deadlines.items() if deadline <= now]
        if not expired:
            return
        patch, lamps = {}, {}
        expired_diagnostics=set()
        for name in expired:
            del self.deadlines[name]
            if name.startswith('diag:'):
                expired_diagnostics.add(name[5:])
            elif name in INDICATORS:
                lamps[name] = None
            else:
                patch[name] = None
        if lamps:
            patch['indicators'] = lamps
        if expired_diagnostics:
            patch['diagnostics']=tuple(item.expired() if item.name in expired_diagnostics else item for item in self.controller.state.diagnostics)
        self.controller.apply_update(patch)
        self.refresh_status()

    def refresh_status(self):
        state = self.controller.state
        names = {'rpm': 'обороты', 'speed_kmh': 'скорость', 'fuel_percent': 'топливо', 'coolant_c': 'ОЖ'}
        missing = ', '.join(names[key] for key in RANGES if getattr(state, key) is None)
        lamps = sum(value is not None for _, value in state.indicators)
        door = dict(state.indicators)['doors']
        door_text = 'нет данных' if door is None else ('открыта' if door else 'закрыта')
        text = self.connection + ((' · Нет данных: ' + missing) if missing else '')
        text += f' · Лампы: {lamps}/{len(INDICATORS)}; остальные не подтверждены'
        text += ' · Дверь водителя: ' + door_text
        diagnostic={'no_session':'нет USB-B','await_identity':'ожидание ID','reading':'чтение',
            'unsupported_ipc':'чужой ID — таблица закрыта','invalid_identity':'ошибка ответа ID',
            'configuration_error':'ошибка конфигурации','disabled':'отключено','exclusive_pause':'пауза диагностики','stopped':'остановлено'}
        if state.diagnostic_status:text += ' · IPC: '+diagnostic.get(state.diagnostic_status,state.diagnostic_status)
        self.status_item.setText(QFontMetrics(self.status_item.font()).elidedText(text, Qt.TextElideMode.ElideRight, 1940))

    def present_media(self, media):
        available = media.get('available', False)
        self.scene.set_track(media.get('title', '') if available else '')
        title = self.scene.objects['track_text']
        title.setPos(934, 598)
        title.setZValue(50)
        details = ' · '.join(filter(None, [media.get('artist', ''), media.get('album', '')])) if available else ''
        self.subtitle.setText(QFontMetrics(self.subtitle.font()).elidedText(details, Qt.TextElideMode.ElideRight, 300))
        uri = media.get('artwork', '') if available else ''
        if uri == self.artwork_key:
            return
        self.artwork_key = uri
        pixmap = QPixmap()
        try:
            if uri.startswith(('data:image/png;base64,', 'data:image/jpeg;base64,')) and len(uri) <= 512*1024:
                encoded = uri.split(',', 1)[1]
                raw = base64.b64decode(encoded, validate=True)
                buffer = QBuffer(); buffer.setData(QByteArray(raw)); buffer.open(QIODevice.OpenModeFlag.ReadOnly)
                reader = QImageReader(buffer)
                size = reader.size()
                if 0 < size.width() <= 2048 and 0 < size.height() <= 2048:
                    reader.setScaledSize(size.scaled(QSize(48,48), Qt.AspectRatioMode.KeepAspectRatio))
                    pixmap = QPixmap.fromImage(reader.read())
        except (ValueError, TypeError):
            pass
        self.cover.setPixmap(pixmap)
        self.cover.setVisible(not pixmap.isNull())
        self.cover_note.setVisible(pixmap.isNull())
