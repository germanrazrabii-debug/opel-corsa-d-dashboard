"""A semantic Qt Graphics Scene: every indicator, glyph and tick is an item."""
from pathlib import Path
import json
import math
import time

from PySide6.QtCore import QPointF, QRectF, Qt, QTimer, QElapsedTimer
from PySide6.QtGui import QColor, QFont, QImage, QLinearGradient, QPainter, QPainterPath, QPen, QPixmap
from .vector import VectorItem
from .calibration import TachometerCalibration, PIVOT
from .telemetry import INDICATORS
from .ipc_status import SLOTS
from .turns import ComfortTurns
from .planet import RotatingPlanet
from .indicator_style import INDICATOR_COLORS, FuelDisplayPolicy, CoolantDisplayPolicy, GREEN, AMBER, WHITE
from .atmosphere import AmbientGeometry, GlitchClock, PanelGlitchEffect, PanelRoot
from PySide6.QtWidgets import (
    QGraphicsScene, QGraphicsItem, QGraphicsItemGroup, QGraphicsPathItem,
    QGraphicsSimpleTextItem,
)


WIDTH, HEIGHT = 2048, 768
_UNCHANGED = object()
THEMES = ('low', 'medium', 'high')


class ThemeGroup(QGraphicsItem):
    """Linear premultiplied-alpha blend; neutral whites never dim at midpoints."""
    def __init__(self, name, box, files, asset_dir, raster=False, parent=None, native_raster=False, portrait_opacity=1., bottom_fade=0.):
        super().__init__(parent)
        self.setData(0, name)
        self.setPos(box[0], box[1])
        self._bounds = QRectF(0,0,box[2],box[3])
        self._native_raster = native_raster
        self._draw_bounds = self._bounds
        self.variants = []
        for theme in THEMES:
            if native_raster:
                # Retain source pixels through blending; scale once at paint.
                if len(files[theme]) != 1:
                    raise ValueError('Native raster themes require one image each')
                pixmap = QPixmap(str(asset_dir / files[theme][0]))
                if pixmap.isNull():
                    raise ValueError('Cannot load character image: '+files[theme][0])
                if self.variants and pixmap.size() != self.variants[0].size():
                    raise ValueError('Character theme images must have equal dimensions')
                if portrait_opacity != 1. or bottom_fade:
                    # Apply one identical source-space mask before theme blending.
                    # The source PNG remains untouched and at native resolution.
                    gradient=QLinearGradient(0,0,0,pixmap.height())
                    gradient.setColorAt(0,QColor(0,0,0,round(255*portrait_opacity)))
                    if bottom_fade:
                        for step in range(33):
                            t=step/32
                            alpha=portrait_opacity*(1-t*t*(3-2*t))
                            gradient.setColorAt(1-bottom_fade+bottom_fade*t,QColor(0,0,0,round(255*alpha)))
                    else:
                        gradient.setColorAt(1,QColor(0,0,0,round(255*portrait_opacity)))
                    masked=QPixmap(pixmap.size());masked.fill(Qt.GlobalColor.transparent)
                    painter=QPainter(masked)
                    painter.drawPixmap(0,0,pixmap)
                    painter.setCompositionMode(QPainter.CompositionMode.CompositionMode_DestinationIn)
                    painter.fillRect(pixmap.rect(),gradient)
                    painter.end()
                    pixmap=masked
                self.variants.append(pixmap)
                continue
            canvas=QPixmap(box[2],box[3])
            canvas.fill(Qt.GlobalColor.transparent)
            painter=QPainter(canvas)
            for filename in files[theme]:
                path = str(asset_dir / filename)
                painter.drawPixmap(0,0,QPixmap(path) if raster else VectorItem.cached_pixmap(path))
            painter.end()
            self.variants.append(canvas)
        if native_raster:
            source = self.variants[0]
            scale = min(box[2]/source.width(),box[3]/source.height())
            width,height = source.width()*scale,source.height()*scale
            self._draw_bounds = QRectF((box[2]-width)/2,(box[3]-height)/2,width,height)
        self._mix = None
        self.set_mix(0)

    def boundingRect(self):
        return self._bounds

    def set_mix(self, mix):
        mix = round(max(0.,min(2.,mix))*1024)/1024
        if mix == self._mix:return
        self._mix = mix
        if mix in (0.,1.,2.):
            self._blended = self.variants[int(mix)]
        else:
            self._blended=QPixmap(self.variants[0].size())
            self._blended.fill(Qt.GlobalColor.transparent)
            painter=QPainter(self._blended)
            painter.setCompositionMode(QPainter.CompositionMode.CompositionMode_Plus)
            for index,pixmap in enumerate(self.variants):
                weight=max(0.,1.-abs(mix-index))
                if weight:
                    # Qt applies global opacity *after* clamping a Plus blend.
                    # Weight each source on transparent first, then add at 1.0.
                    weighted=QPixmap(pixmap.size())
                    weighted.fill(Qt.GlobalColor.transparent)
                    source=QPainter(weighted)
                    source.setOpacity(weight)
                    source.drawPixmap(0,0,pixmap)
                    source.end()
                    painter.drawPixmap(0,0,weighted)
            painter.end()
        self.update()

    def paint(self,painter,option,widget=None):
        if self._native_raster:
            painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform)
        painter.drawPixmap(self._draw_bounds,self._blended,QRectF(self._blended.rect()))



class DigitReadout(QGraphicsItemGroup):
    """Individual outline glyphs, with a complete 0–9 alphabet.

    The reference's original glyph outlines are reused. Values are laid out at
    runtime, never substituted with a baked multi-digit readout.
    """
    def __init__(self, role, manifest, assets, right, top, height, advance, parent=None):
        super().__init__(parent)
        self.setData(0, role+'_readout')
        self.role, self.manifest, self.assets = role, manifest, assets
        self.right, self.top, self.cap_height, self.advance = right, top, height, advance
        self.glyph_items = []
        self._ink_cache = {}
        self.value = None
        self.color = None

    def set_color(self,color):
        color=QColor(color)
        if color == self.color:return
        self.color=color
        for item in self.glyph_items:
            if isinstance(item,VectorItem):item.set_color(color)
            else:item.setBrush(color)

    def set_value(self, value):
        value = '--' if value is None else str(int(value))
        if value == self.value:
            return
        self.value = value
        for item in self.glyph_items:
            self.scene().removeItem(item) if item.scene() else None
        self.glyph_items = []
        # Native source glyphs have the exact ink origin from the reference.
        native = self.manifest['digits'][self.role]
        fallback = self.manifest['fallback_digits']
        size_factor = .84 if self.role == 'coolant' and len(value) >= 3 else 1.
        advance = self.advance*size_factor
        total = len(value)*advance
        left = self.right-total*.5 if self.role == 'speed' else self.right-total
        for index, digit in enumerate(value):
            if digit == '-':
                path=QPainterPath()
                path.addRoundedRect(0,0,advance*.6,self.cap_height*.09*size_factor,1,1)
                item=QGraphicsPathItem(path,self)
                item.setBrush(self.color or QColor(WHITE))
                item.setPen(QPen(Qt.PenStyle.NoPen))
                item.setPos(left+index*advance+advance*.2,
                            self.top+self.cap_height*.6)
                item.setData(0,f'{self.role}_digit_{index}')
                self.glyph_items.append(item)
                continue
            entry = native.get(digit, fallback[digit])
            item = VectorItem(str(self.assets / entry['file']), self)
            if self.color is not None:item.set_color(self.color)
            item.setCacheMode(QGraphicsItem.CacheMode.NoCache)
            item.setData(0, f'{self.role}_digit_{index}')
            box = entry['box']
            if 'ink' in entry:
                ix,iy,iw,ih = entry['ink']
            else:
                ix,iy,iw,ih = self._ink_bounds(entry['file'])
            scale = size_factor if digit in native else self.cap_height/ih*size_factor
            item.setScale(scale)
            x = left+index*advance
            if digit not in native:
                x += max(0.,(advance-iw*scale)/2-4.5*size_factor)
            # Align the actual painted outline, not the SVG viewport padding.
            item.setPos(x-ix*scale, self.top+self.cap_height-(iy+ih)*scale)
            self.glyph_items.append(item)

    def _ink_bounds(self, filename):
        if filename in self._ink_cache:return self._ink_cache[filename]
        # SVG boundingRect is the viewport. Render once to find true ink bounds.
        from PySide6.QtSvg import QSvgRenderer
        renderer = QSvgRenderer(str(self.assets / filename))
        size = renderer.defaultSize()
        image = QImage(size, QImage.Format.Format_ARGB32_Premultiplied)
        image.fill(Qt.GlobalColor.transparent)
        painter = QPainter(image)
        renderer.render(painter)
        painter.end()
        xs,ys = [],[]
        for y in range(image.height()):
            for x in range(image.width()):
                if image.pixelColor(x,y).alpha() > 100:
                    xs.append(x); ys.append(y)
        result=min(xs),min(ys),max(xs)-min(xs)+1,max(ys)-min(ys)+1
        self._ink_cache[filename]=result
        return result


class DashboardScene(QGraphicsScene):
    def __init__(self, asset_dir: Path, fuel_policy=None, coolant_policy=None):
        super().__init__(0, 0, WIDTH, HEIGHT)
        self.setItemIndexMethod(QGraphicsScene.ItemIndexMethod.NoIndex)
        self.assets = asset_dir
        self.manifest = json.loads((asset_dir/'manifest.json').read_text(encoding='utf-8'))
        self.objects = {}
        self.themed = []
        self.mix = 0.
        self.rpm = 0.
        self.rpm_available = False
        self.fuel_available = False
        self.speed = 0
        self.fuel = 0
        self.fuel_percent = 0.
        self.fuel_policy = fuel_policy or FuelDisplayPolicy()
        self.coolant = 0
        self.coolant_policy = coolant_policy or CoolantDisplayPolicy()
        self.auto_theme = True
        self._time = 0.
        self._alarm_time = 0.
        self.overrev = False
        self.indicators_visible = True
        self.diagnostic_enabled=False
        self.indicator_enabled={name:True for name in INDICATORS}
        self.turn_enabled={'left':True,'right':True}
        self.indicator_states = {name:False for name in INDICATORS}
        self.turn_states = {'left':False,'right':False}
        self._turn_started = {'left':0.,'right':0.}
        self.comfort_turns = ComfortTurns()
        self._turn_clock = time.perf_counter
        self._target_mix = 0.
        self._target_rpm = 0.
        self.calibration = TachometerCalibration.from_assets(self.manifest,self.assets)
        self.visual_effects_enabled = True
        self.idle_glitch_enabled = True
        self.glitch_clock = GlitchClock()
        self.panel_root = PanelRoot()
        self.addItem(self.panel_root)
        self.semantic_root=PanelRoot()
        self.addItem(self.semantic_root)
        self.semantic_root.setZValue(100)
        self.art_root = PanelRoot(self.panel_root)
        self.art_root.setZValue(0)
        self._build()
        self.set_rpm(None, immediate=True)
        protected=[(164,280,338,190),(1547,280,338,190),(880,348,294,155),(900,595,250,42),
                   (815,548,56,55),(550,115,104,100),(1397,115,104,100)]
        protected += [(e['box'][0]-5,e['box'][1]-5,e['box'][2]+10,e['box'][3]+10)
                      for e in self.manifest['items'] if e['name'] in INDICATORS]
        self.glitch_effect = PanelGlitchEffect(self.glitch_clock,protected)
        self.art_root.setGraphicsEffect(self.glitch_effect)
        self.glitch_clock.set_rpm(1000)
        self.clock = QElapsedTimer()
        self.clock.start()
        self.timer = QTimer(self)
        self.timer.setTimerType(Qt.TimerType.PreciseTimer)
        self.timer.setInterval(16)
        self.timer.timeout.connect(self._tick)
        self.timer.start()

    def register(self, name, item, z=10, blink=True):
        protected=(name in INDICATORS or name.startswith('turn_') or name.endswith('_readout')
                   or name in ('fuel_pump','coolant','fuel_caption','coolant_caption',
                               'speed_unit','fuel_unit','coolant_unit','track_caption','track_text'))
        if blink:item.setParentItem(self.semantic_root if name in INDICATORS or name.startswith('turn_') else self.panel_root if protected else self.art_root)
        else:self.addItem(item)
        self.objects[name] = item
        item.setData(0, name)
        item.setZValue(z)
        return item

    def _build(self):
        self.setBackgroundBrush(QColor('#020301'))
        self.geometry = self.register('ambient_geometry',AmbientGeometry(),-20)
        self.themed.append(self.geometry)
        # Illustration layers carry no live values, ticks, needle or symbols.
        character_layout=self.manifest.get('art_layout',{}).get('character',{})
        character_box=character_layout.get('box',[700,98,655,546])
        for name, box, z in [('character', character_box, 1), ('planet', [0,630,2048,138], 30)]:
            files = {t:[self.manifest['art'][t][name]] for t in THEMES}
            group = ThemeGroup(name, box, files, self.assets, raster=True, native_raster=name=='character',
                               portrait_opacity=character_layout.get('opacity',1.) if name=='character' else 1.,
                               bottom_fade=character_layout.get('bottom_fade',0.) if name=='character' else 0.)
            if name == 'planet':
                group = RotatingPlanet(self.assets,group)
                self.planet = group
            self.register(name, group, z)
            self.themed.append(group)
        for entry in self.manifest['items']:
            if 'themes' in entry:
                item = ThemeGroup(entry['name'], entry['box'], entry['themes'], self.assets)
                self.themed.append(item)
            else:
                item = VectorItem(str(self.assets / entry['file']))
                item.setCacheMode(QGraphicsItem.CacheMode.NoCache)
                item.setPos(entry['box'][0],entry['box'][1])
            self.register(entry['name'], item)
            if entry['name'] in INDICATOR_COLORS:
                item.set_color(INDICATOR_COLORS[entry['name']])
        # The reference has dipped beam, position lights and two fog lamps.
        # A separate horizontal-ray high-beam symbol adds the missing blue lamp.
        high_beam=VectorItem(str(self.assets/'high_beam.svg'))
        high_beam.setPos(821,554)
        high_beam.set_color(INDICATOR_COLORS['high_beam'])
        self.register('high_beam',high_beam)
        # Additional optional telltales use compact project-native primitives;
        # the supplied SVG/PNG files and composition remain unchanged.
        for n,(name,label) in enumerate((('esp','ESP'),('water_in_fuel','H₂O'),('glow_plug','∿∿'),('park_pilot','P)))'),('trailer_turn','TR↔'),('afl','AFL'),('exterior_lighting','EXT?'))):
            item=QGraphicsSimpleTextItem(label);font=QFont('DejaVu Sans');font.setPixelSize(18);font.setBold(True)
            item.setFont(font);item.setBrush(QColor(INDICATOR_COLORS[name]));item.setPos(745+n*82,24)
            self.register(name,item,20)
        entry=next(e for e in self.manifest['items'] if e['name']=='temperature_warning')
        extra=VectorItem(str(self.assets/entry['file']));extra.setPos(1490,203);extra.set_color(INDICATOR_COLORS['high_coolant'])
        self.register('high_coolant',extra)
        # Always-green floating needle, 10 px beyond the outer rim, above all
        # artwork, labels and flashing panel elements. No recoloring by theme.
        path=QPainterPath(QPointF(122,-4))
        path.quadTo(117,0,122,4)
        path.lineTo(330,6)
        path.lineTo(354,0)
        path.lineTo(330,-6)
        path.closeSubpath()
        self.needle=QGraphicsPathItem(path)
        self.needle.setBrush(QColor('#25f652'))
        self.needle.setPen(QPen(QColor('#65ff87'),.8))
        self.needle.setPos(*PIVOT)
        self.register('needle',self.needle,1000,blink=False)
        self.needle_pivot=self.needle
        self.needle.setRotation(self.calibration.angle_for_rpm(self.rpm))

        self.speed_readout = self.register('speed_readout', DigitReadout('speed',self.manifest,self.assets,1029,365,86,69), 14)
        self.fuel_readout = self.register('fuel_readout', DigitReadout('fuel',self.manifest,self.assets,391,372,40,32), 14)
        self.coolant_readout = self.register('coolant_readout', DigitReadout('coolant',self.manifest,self.assets,1782,375,40,33), 14)
        self.set_values(None,None,None)
        self._turn_signal('left',570,135)
        self._turn_signal('right',1419,135)
        for name in self.indicator_states:self._refresh_indicator(name)
        self._update_turns()

    def _turn_signal(self, direction, x, y):
        # Independent geometric arrow, including separately controllable glow.
        from PySide6.QtGui import QPainterPath
        from PySide6.QtWidgets import QGraphicsPathItem
        points = [(0,25),(27,1),(27,15),(58,15),(58,36),(27,36),(27,49),(0,25)]
        if direction == 'right':
            points = [(59-px,py) for px,py in points]
        path = QPainterPath(QPointF(*points[0]))
        for point in points[1:]: path.lineTo(*point)
        group = QGraphicsItemGroup()
        for width,alpha in [(20,3),(14,6),(9,10),(5,23),(2.7,255)]:
            item = QGraphicsPathItem(path)
            color=QColor(GREEN)
            color.setAlpha(alpha)
            item.setPen(QPen(color,width,Qt.PenStyle.SolidLine,Qt.PenCapStyle.SquareCap,Qt.PenJoinStyle.MiterJoin))
            group.addToGroup(item)
        group.setPos(x,y)
        self.register('turn_'+direction,group,20)

    def set_values(self, speed=_UNCHANGED, fuel=_UNCHANGED, coolant=_UNCHANGED):
        if speed is not _UNCHANGED:
            self.speed = None if speed is None else max(0,min(399,round(speed)))
            self.speed_readout.set_value(self.speed)
        if fuel is not _UNCHANGED:
            self.fuel_available = fuel is not None
            self.fuel_percent = max(0.,min(100.,float(fuel))) if self.fuel_available else 0.
            self.fuel = round(self.fuel_percent) if self.fuel_available else None
            self.fuel_readout.set_value(self.fuel)
            self._update_fuel_style()
        if coolant is not _UNCHANGED:
            self.coolant = None if coolant is None else max(-40,min(150,round(coolant)))
            self.coolant_readout.set_value(self.coolant)
            # Match the integer the driver sees, including rounding boundaries.
            color = WHITE if self.coolant is None else self.coolant_policy.color(self.coolant)
            self.coolant_readout.set_color(color)
            for name in ('coolant','coolant_unit','coolant_caption'):
                self.objects[name].set_color(color)

    def _update_fuel_style(self):
        color=self.fuel_policy.color(self.fuel_percent) if self.fuel_available else WHITE
        self.fuel_readout.set_color(color)
        for name in ('fuel_pump','fuel_unit','fuel_caption'):
            self.objects[name].set_color(color)
        self.objects['fuel_warning'].set_color(AMBER if self.diagnostic_enabled else color if self.fuel_policy.low(self.fuel_percent) else AMBER)
        self._refresh_indicator('fuel_warning')

    def _refresh_indicator(self,name):
        value=self.indicator_states[name]
        active=value is True or (self.diagnostic_enabled and value is None and self._time%2<1)
        if name == 'fuel_warning' and not self.diagnostic_enabled:active |= self.fuel_available and self.fuel_policy.low(self.fuel_percent)
        self.objects[name].setVisible(active and self.indicators_visible and self.indicator_enabled[name])

    def set_diagnostic_status(self,enabled,entries):
        self.diagnostic_enabled=enabled
        if enabled:
            self.indicator_enabled={name:name in ('doors','reverse','headlight','position_light') for name in INDICATORS}
            self.turn_enabled={'left':False,'right':False}
            for entry in entries:
                slot=SLOTS[entry.name]
                if slot in ('turn_left','turn_right'):self.turn_enabled[slot[5:]]=entry.enabled
                elif slot is not None:self.indicator_enabled[slot]=entry.enabled
                if slot in self.objects:self.objects[slot].setToolTip(f'{entry.name}: {entry.mapping}; {entry.equipment}')
        else:
            self.indicator_enabled={name:True for name in INDICATORS};self.turn_enabled={'left':True,'right':True}

    def set_rpm(self, value, immediate=False):
        self.rpm_available = value is not None
        self.needle.setVisible(self.rpm_available)
        self._target_rpm = max(0.,min(8000.,float(value))) if self.rpm_available else 0.
        alarm = self._target_rpm >= 6000
        if alarm != self.overrev:
            self._alarm_time = 0.
        self.overrev = alarm
        self.glitch_clock.set_rpm(self._target_rpm if self.rpm_available else 1000)
        if hasattr(self,'glitch_effect'):self.glitch_effect.synchronize()
        if immediate:
            self.rpm = self._target_rpm
            self.needle.setRotation(self.calibration.angle_for_rpm(self.rpm))
        self._update_color_and_flash()

    @staticmethod
    def rpm_to_mix(rpm):
        if rpm <= 1000:return 0.
        if rpm <= 4000:return (rpm-1000)/3000
        return min(2.,1.+(rpm-4000)/2000)

    def set_theme(self, theme, immediate=False):
        self.auto_theme = theme == 'auto'
        self._target_mix = self.rpm_to_mix(self.rpm) if self.auto_theme else float(THEMES.index(theme))
        if immediate:self.apply_mix(self._target_mix)
        self._update_color_and_flash()

    def apply_mix(self, mix):
        self.mix = mix
        for item in self.themed: item.set_mix(mix)

    def set_indicator(self, name, active):
        if name not in self.indicator_states:raise KeyError(name)
        self.indicator_states[name] = active
        self._refresh_indicator(name)

    def set_indicators_visible(self, visible):
        self.indicators_visible=bool(visible)
        for name in self.indicator_states:self._refresh_indicator(name)

    def set_turn_signal(self,direction,active):
        if direction not in self.turn_states:raise KeyError(direction)
        both_before=all(self.turn_states.values())
        if active and not self.turn_states[direction]:self._turn_started[direction]=self._time
        self.turn_states[direction]=active
        if not both_before and all(self.turn_states.values()):
            self._turn_started={'left':self._time,'right':self._time}
        self._update_turns()

    def set_comfort_turn_period(self, milliseconds):
        self.comfort_turns.set_period(milliseconds)

    def set_turn_request(self, request):
        self.comfort_turns.accept(request, self._turn_clock())
        self._update_turns()

    def _update_turns(self):
        computed = self.comfort_turns.visible(self._turn_clock())
        for direction,value in self.turn_states.items():
            on = computed[0 if direction == 'left' else 1] if computed is not None else (
                value is True or (self.diagnostic_enabled and value is None and self._time%2<1))
            self.objects['turn_'+direction].setVisible(on and self.turn_enabled[direction])
            self.objects['turn_'+direction].setToolTip('UI: три вспышки по краткому запросу рычага; фаза ламп не измерена'
                                                      if computed is not None else '')

    def set_track(self, text):
        item = self.objects['track_caption']
        item.setVisible(text == 'Название трека')
        if 'track_text' not in self.objects:
            native = QGraphicsSimpleTextItem()
            font=QFont('DejaVu Sans')
            font.setPixelSize(26)
            native.setFont(font)
            native.setBrush(QColor('#f7f3e7'))
            self.register('track_text',native,15)
        native = self.objects['track_text']
        from PySide6.QtGui import QFontMetrics
        native.setText(QFontMetrics(native.font()).elidedText(text,Qt.TextElideMode.ElideRight,245))
        native.setPos(934,598)
        native.setVisible(text != 'Название трека')

    def _tick(self):
        self.advance(min(.25,self.clock.restart()/1000))

    def set_effects_enabled(self,enabled):
        self.visual_effects_enabled=bool(enabled)
        self.geometry.setVisible(self.visual_effects_enabled)
        self.glitch_clock.set_enabled(self.visual_effects_enabled and self.idle_glitch_enabled)
        self.glitch_effect.synchronize()

    def set_idle_glitch_enabled(self,enabled):
        self.idle_glitch_enabled=bool(enabled)
        self.glitch_clock.set_enabled(self.visual_effects_enabled and self.idle_glitch_enabled)
        self.glitch_effect.synchronize()

    def preview_glitch(self):
        triggered=self.glitch_clock.trigger(self._target_rpm)
        self.glitch_effect.synchronize()
        return triggered

    def advance(self,dt):
        self._time += dt
        self.planet.advance(dt)
        self.geometry.advance(dt)
        self.glitch_clock.advance(dt,self._target_rpm if self.rpm_available else 1000)
        self.glitch_effect.synchronize()
        if abs(self.rpm-self._target_rpm)<.05:self.rpm=self._target_rpm
        else:self.rpm += (self._target_rpm-self.rpm)*(1-math.exp(-dt/.09))
        self.needle.setRotation(self.calibration.angle_for_rpm(self.rpm))
        if not self.auto_theme and not self.overrev:
            delta=self._target_mix-self.mix
            self.apply_mix(self._target_mix if abs(delta)<.0005 else self.mix+delta*(1-math.exp(-dt/.12)))
        if self.overrev:self._alarm_time += dt
        self._update_color_and_flash()
        self._update_turns()
        for name in self.indicator_states:self._refresh_indicator(name)

    def _update_color_and_flash(self):
        if self.overrev:self.apply_mix(2.)
        elif self.auto_theme:self.apply_mix(self.rpm_to_mix(self.rpm))
        # A binary 3 Hz flash, not a brightness/color sine wave. The needle stays
        # visible and green. Semantic lamps have their own unaffected root.
        self.panel_root.setOpacity(.08 if self.overrev and self._alarm_time % (1/3)>=1/6 else 1.)

    def reset_animation_clock(self):
        self.comfort_turns.reset()
        self._time=self._alarm_time=0.
        self.planet.set_phase(0.)
        self.geometry.reset()
        self.glitch_clock.reset()
        self.glitch_clock.set_rpm(self._target_rpm)
        self.glitch_effect.synchronize()
        self._turn_started={'left':0.,'right':0.}
        self._update_turns()
        self._update_color_and_flash()

    def render_image(self, path, scale=1):
        from PySide6.QtWidgets import QApplication
        QApplication.processEvents()
        image = QImage(round(WIDTH*scale),round(HEIGHT*scale),QImage.Format.Format_ARGB32_Premultiplied)
        image.fill(QColor('#020301'))
        painter = QPainter(image)
        painter.setRenderHints(QPainter.RenderHint.Antialiasing | QPainter.RenderHint.TextAntialiasing | QPainter.RenderHint.SmoothPixmapTransform)
        self.render(painter,QRectF(0,0,image.width(),image.height()),self.sceneRect())
        painter.end()
        if not image.save(str(path)):
            raise OSError(f'Cannot save {path}')

    def inventory(self):
        return {name: {'class':type(item).__name__, 'children':len(item.childItems()), 'position':[item.x(),item.y()]} for name,item in self.objects.items()}
