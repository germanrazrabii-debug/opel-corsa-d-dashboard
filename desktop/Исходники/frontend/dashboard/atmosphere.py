"""Procedural background fragments and brief, RPM-gated panel tears.

All geometry is painted by Qt; no animation videos or backend timers are used.
Seeds make irregular motion and event scheduling reproducible for visual QA.
"""
from dataclasses import dataclass
import math
import random

from PySide6.QtCore import QPoint, QPointF, QRectF, Qt
from PySide6.QtGui import QColor, QPainterPath, QPen, QRegion
from PySide6.QtWidgets import QGraphicsEffect, QGraphicsItem

WIDTH, HEIGHT = 2048, 768
BACKGROUND = QColor('#020301')
PALETTE = ((32,255,110),(255,99,20),(255,28,57))


class PanelRoot(QGraphicsItem):
    """Explicit scene bounds keep captures stable when the view is resized."""
    def boundingRect(self):return QRectF(0,0,WIDTH,HEIGHT)
    def paint(self,painter,option,widget=None):pass


@dataclass(frozen=True)
class Fragment:
    x: float
    y: float
    path: QPainterPath
    phase: float
    drift: float
    rotation: float
    period: float
    glitch_offset: float
    alpha: float


class AmbientGeometry(QGraphicsItem):
    def __init__(self,parent=None,seed=8617):
        super().__init__(parent)
        self.time=0.
        self.intensity=.65
        self.mix=0.
        self.color=QColor(*PALETTE[0])
        self.fragments=[]
        rng=random.Random(seed)
        # Broad side fields leave the tachometer's central silhouette quiet.
        for side in (0,1):
            for index in range(26):
                x=rng.uniform(94,548) if side == 0 else rng.uniform(1500,1954)
                y=rng.uniform(169,597)
                radius=rng.uniform(12,53)
                count=rng.choice((3,4,5,6))
                points=[]
                for vertex in range(count):
                    angle=vertex*2*math.pi/count+rng.uniform(-.32,.32)
                    r=radius*rng.uniform(.55,1.15)
                    points.append(QPointF(math.cos(angle)*r,math.sin(angle)*r))
                path=QPainterPath(points[0])
                for point in points[1:]:path.lineTo(point)
                if index%3:path.closeSubpath()
                if index%4 == 0:
                    path.moveTo(points[0]);path.lineTo(points[count//2])
                    path.moveTo(points[1]);path.lineTo(points[-1])
                self.fragments.append(Fragment(x,y,path,rng.uniform(0,math.tau),
                    rng.uniform(4,17),rng.uniform(-2.8,2.8),rng.uniform(6,19),
                    rng.uniform(0,19),rng.uniform(85,175)))
        self._clip=QRegion(52,155,1944,475)
        for x,y,w,h in ((164,280,338,190),(1547,280,338,190),(680,80,690,570)):
            self._clip=self._clip.subtracted(QRegion(x,y,w,h))

    def boundingRect(self):return QRectF(0,0,WIDTH,HEIGHT)

    def set_mix(self,mix):
        mix=max(0.,min(2.,float(mix)))
        if mix == self.mix:return
        self.mix=mix
        index=min(1,int(mix));t=mix-index
        self.color=QColor(*(round(a*(1-t)+b*t) for a,b in zip(PALETTE[index],PALETTE[index+1])))
        self.update()

    def set_intensity(self,value):
        value=float(value)
        if not math.isfinite(value) or not 0 <= value <= 1:
            raise ValueError('Geometry intensity must be between 0 and 1')
        self.intensity=value
        self.update()

    def advance(self,dt):
        if self.isVisible() and self.intensity:
            self.time+=dt
            self.update()

    def reset(self):
        self.time=0.
        self.update()

    def local_glitch(self,fragment):
        return (self.time+fragment.glitch_offset)%fragment.period < .13

    def paint(self,painter,option,widget=None):
        if not self.intensity:return
        painter.save()
        painter.setClipRegion(self._clip)
        painter.setRenderHint(painter.RenderHint.Antialiasing)
        for index,f in enumerate(self.fragments):
            wave=.5+.5*math.sin(self.time*.24+f.phase)
            alpha=round(f.alpha*self.intensity*(.45+.55*wave))
            x=f.x+math.sin(self.time*.11+f.phase)*f.drift
            y=f.y+math.cos(self.time*.085+f.phase)*f.drift
            glitch=self.local_glitch(f)
            painter.save()
            painter.translate(x,y)
            painter.rotate(f.phase*30+self.time*f.rotation)
            if glitch:
                for dx,dy in ((-7,1),(8,-2)):
                    painter.save();painter.translate(dx,dy)
                    ghost=QColor(self.color);ghost.setAlpha(min(255,round(alpha*.65)))
                    painter.setPen(QPen(ghost,1.2))
                    painter.setBrush(Qt.BrushStyle.NoBrush)
                    painter.drawPath(f.path)
                    painter.restore()
                painter.translate(3*math.sin(self.time*180+index),0)
            color=QColor(self.color);color.setAlpha(alpha)
            painter.setPen(QPen(color,1.5))
            fill=QColor(self.color);fill.setAlpha(round(alpha*.10))
            painter.setBrush(fill if index%5 == 0 else Qt.BrushStyle.NoBrush)
            painter.drawPath(f.path)
            if index%4 == 0:
                point=f.path.pointAtPercent(.0)
                painter.drawLine(QPointF(point.x()-3,point.y()),QPointF(point.x()+3,point.y()))
            painter.restore()
        painter.restore()


class GlitchClock:
    """Wait 8–15 idle seconds, tear for 100–180 ms, then wait again."""
    def __init__(self,seed=4093):
        self.seed=seed
        self.enabled=True
        self.reset()

    def reset(self):
        self._rng=random.Random(self.seed)
        self.idle=False
        self.age=None
        self.duration=.14
        self.elapsed=0.
        self.remaining=self._rng.uniform(8,15)
        self.serial=0

    @property
    def active(self):return self.enabled and self.age is not None

    def set_enabled(self,enabled):
        enabled=bool(enabled)
        if self.enabled == enabled:return
        self.enabled=enabled
        self.cancel()

    def cancel(self):
        self.age=None
        self.elapsed=0.
        self.remaining=self._rng.uniform(8,15)

    def set_rpm(self,rpm):
        idle=self.enabled and rpm < 1000
        if idle != self.idle:
            self.idle=idle
            self.cancel()

    def trigger(self,rpm):
        self.set_rpm(rpm)
        if not self.idle:return False
        self.age=0.
        self.duration=self._rng.uniform(.10,.18)
        self.serial+=1
        self.elapsed=0.
        return True

    def advance(self,dt,rpm):
        self.set_rpm(rpm)
        if not self.idle:return
        if self.active:
            self.age+=dt
            if self.age >= self.duration:self.cancel()
        else:
            self.elapsed+=dt
            if self.elapsed >= self.remaining:self.trigger(rpm)


class PanelGlitchEffect(QGraphicsEffect):
    """Displace the actual panel in narrow bands; protected data stays exact."""
    def __init__(self,clock,protected):
        super().__init__()
        self.clock=clock
        self._serial=-1
        self._region=QRegion(0,0,WIDTH,HEIGHT)
        for x,y,w,h in protected:
            self._region=self._region.subtracted(QRegion(x,y,w,h))
        self.setEnabled(False)

    def synchronize(self):
        active=self.clock.active
        if self.isEnabled() != active:self.setEnabled(active)
        if active:self.update()

    def draw(self,painter):
        if not self.clock.active:
            self.drawSource(painter)
            return
        if self._serial != self.clock.serial:
            self._serial=self.clock.serial
            rng=random.Random(2123+self._serial*53)
            self._bands=[(64,17,12),(330,22,-14),(640,13,18)]
            self._bands += [(rng.randrange(90,742),rng.randrange(5,25),rng.choice((-1,1))*rng.randrange(5,19)) for _ in range(5)]
        # Paint the unmodified layer directly first, so protected regions keep
        # their original compositing rather than an extra transparent buffer.
        painter.save()
        self.drawSource(painter)
        painter.restore()
        offset=QPoint()
        source=self.sourcePixmap(Qt.CoordinateSystem.LogicalCoordinates,offset,self.PixmapPadMode.NoPad)
        pulse=(1.,-.55,.8,-.35,1.)[min(4,int(self.clock.age/.035))]
        painter.save()
        painter.setClipRegion(self._region,Qt.ClipOperation.IntersectClip)
        for y,height,shift in self._bands:
            painter.save()
            painter.setClipRect(QRectF(0,y,WIDTH,height),Qt.ClipOperation.IntersectClip)
            painter.fillRect(QRectF(0,y,WIDTH,height),BACKGROUND)
            painter.drawPixmap(QPointF(offset.x()+round(shift*pulse),offset.y()),source)
            painter.setOpacity(.24)
            painter.drawPixmap(QPointF(offset.x()-round(shift*pulse*.7),offset.y()+1),source)
            painter.restore()
        painter.restore()
