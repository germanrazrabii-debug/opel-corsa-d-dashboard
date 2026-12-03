"""Scrolling 2D Earth atlas with a fixed curved horizon and UV distortion.

This is a QGraphicsItem painted with QPainter. It needs no 3D scene, OpenGL,
network connection, pre-rendered rotation movie, or graphics-driver-specific API.
"""
import math
import numpy as np
from PySide6.QtCore import QRectF, Qt
from PySide6.QtGui import QColor, QImage, QPainterPath, QPen, QPixmap
from PySide6.QtWidgets import QGraphicsItem

WIDTH, HEIGHT = 2048, 138
TOP = 12.
CURVATURE = .000153
THEME_COLORS = np.array([[28,255,104],[255,77,0],[255,6,49]],dtype=np.float32)
DEFAULT_SPEED = .4


class RotatingPlanet(QGraphicsItem):
    """An independently pausable visual effect, unrelated to telemetry values."""
    def __init__(self, assets, reference, parent=None):
        super().__init__(parent)
        self.setPos(0,630)
        self.reference = reference
        reference.setParentItem(self)
        reference.setPos(0,0)
        reference.setVisible(False)
        self.original = False
        self.motion_enabled = True
        self.speed = DEFAULT_SPEED  # degrees / second; full revolution in 15 minutes
        self.phase = 0.
        self.mix = 0.
        self._dirty = True
        self._needs_sample = True
        self._frame_time = 0.
        self._pixels = np.zeros((HEIGHT,WIDTH,4),np.uint8)
        image = QImage(str(assets/'earth-atlas.png')).convertToFormat(QImage.Format.Format_Grayscale8)
        if image.isNull(): raise ValueError('Missing Earth atlas: assets/earth-atlas.png')
        self.texture = np.frombuffer(image.constBits(),np.uint8).reshape(image.height(),image.bytesPerLine())[:,:image.width()].copy()
        self._prepare_uv()
        self._update_palette()
        edge = TOP+CURVATURE*1024**2
        self.horizon = QPainterPath()
        self.horizon.moveTo(0,edge)
        self.horizon.quadTo(1024,2*TOP-edge,2048,edge)

    def boundingRect(self):
        return QRectF(0,0,WIDTH,HEIGHT)

    def _prepare_uv(self):
        y,x = np.mgrid[:HEIGHT,:WIDTH].astype(np.float32)
        horizon = TOP+CURVATURE*(x-1024)**2
        depth = y-horizon
        sx = (x-1024)/1050
        valid = (depth >= -.5) & (np.abs(sx)<1)
        self._indices = np.flatnonzero(valid)
        sx = sx[valid]
        depth = np.maximum(0,depth[valid])
        # Inverse spherical-style UVs, vertically compressed into the original
        # shallow cap. The mask, horizon, light and silhouette never translate.
        sy = (1-depth/240)*np.sqrt(np.maximum(0,1-sx*sx))
        z = np.sqrt(np.maximum(0,1-sx*sx-sy*sy))
        tilt = math.radians(-25)
        latitude = np.arcsin(np.clip(sy*math.cos(tilt)+z*math.sin(tilt),-1,1))
        longitude = np.arctan2(sx,z*math.cos(tilt)-sy*math.sin(tilt))*1.5
        self._u = (longitude/(2*math.pi)+.5-30/360)*self.texture.shape[1]
        v = np.clip((.5-latitude/math.pi)*(self.texture.shape[0]-1),0,self.texture.shape[0]-1)
        self._v0 = v.astype(np.int32)
        self._v1 = np.minimum(self._v0+1,self.texture.shape[0]-1)
        self._vf = (v-self._v0).astype(np.float32)
        self._shade = .58+.42*z
        self._edge_alpha = (np.clip((y-horizon+.5)[valid],0,1)*255).astype(np.uint8)

    def _update_palette(self):
        index = min(1,int(self.mix))
        t = self.mix-index
        self._color = THEME_COLORS[index]*(1-t)+THEME_COLORS[index+1]*t
        levels = np.arange(256,dtype=np.float32)[:,None]/255
        highlights = np.clip((levels-.70)/.30,0,1)*.45
        colors = self._color[None,:]*levels**.92
        colors = colors*(1-highlights)+np.array([220,255,233])*highlights
        self._lut = np.clip(colors,0,255).astype(np.uint8)

    def set_mix(self,mix):
        mix = round(max(0.,min(2.,mix))*1024)/1024
        if mix == self.mix:return
        self.mix = mix
        self._update_palette()
        if self.original:self.reference.set_mix(mix)
        self._dirty = True
        self.update()

    def set_original(self,enabled):
        self.original = bool(enabled)
        if self.original:self.reference.set_mix(self.mix)
        self.reference.setVisible(self.original)
        self.update()

    def set_motion(self,enabled):
        self.motion_enabled = bool(enabled)

    def set_speed(self,degrees_per_second):
        value = float(degrees_per_second)
        if not math.isfinite(value) or not 0 <= value <= 15:
            raise ValueError('Planet speed must be between 0 and 15 degrees/second')
        self.speed = value

    def set_phase(self,degrees):
        value = float(degrees)
        if not math.isfinite(value):raise ValueError('Planet phase must be finite')
        phase = value % 360
        if phase == self.phase:return
        self.phase = phase
        self._needs_sample = True
        self._dirty = True
        self.update()

    def advance(self,dt):
        if self.motion_enabled and not self.original and self.speed:
            self.phase = (self.phase+self.speed*dt) % 360
            self._frame_time += dt
            # Surface samples run at 30 Hz; gauges and color still render at
            # the main 60 Hz cadence. Phase integrates every tick without drift.
            if self._frame_time >= 1/30:
                self._frame_time %= 1/30
                self._needs_sample = self._dirty = True
                self.update()

    def _render_surface(self):
        if self._needs_sample:
            u = self._u+np.float32(self.phase/360*self.texture.shape[1])
            floor = np.floor(u).astype(np.int32)
            uf = (u-floor).astype(np.float32)
            u0 = floor % self.texture.shape[1]
            u1 = (u0+1) % self.texture.shape[1]
            upper = self.texture[self._v0,u0]*(1-uf)+self.texture[self._v0,u1]*uf
            lower = self.texture[self._v1,u0]*(1-uf)+self.texture[self._v1,u1]*uf
            self._values = np.clip((upper*(1-self._vf)+lower*self._vf)*self._shade,0,255).astype(np.uint8)
            self._needs_sample = False
        pixels = self._pixels.reshape(-1,4)
        pixels[self._indices,:3] = self._lut[self._values]
        pixels[self._indices,3] = self._edge_alpha
        image = QImage(self._pixels.data,WIDTH,HEIGHT,self._pixels.strides[0],QImage.Format.Format_RGBA8888)
        self._surface = QPixmap.fromImage(image.copy())
        self._dirty = False

    def paint(self,painter,option,widget=None):
        if self.original:return  # the child reference item paints the old image
        if self._dirty:self._render_surface()
        painter.setRenderHint(painter.RenderHint.SmoothPixmapTransform)
        painter.drawPixmap(0,0,self._surface)
        # This rim is static geometry. Only its RPM-controlled color changes.
        for width,alpha in ((20,7),(12,17),(7,42),(3,125),(1.5,245)):
            color = QColor(*(int(c) for c in self._color),alpha)
            painter.setPen(QPen(color,width))
            painter.drawPath(self.horizon)
