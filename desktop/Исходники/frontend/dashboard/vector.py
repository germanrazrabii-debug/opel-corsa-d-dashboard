"""SVG geometry with an explicit per-item cache, safe across theme changes.

Qt's implicit SVG device cache can lose tiles during repeated offscreen renders.
Keeping our cache on the item also avoids rerasterizing stationary geometry on
every animation frame. A higher-resolution cache is rebuilt when magnified.
"""
import math
from PySide6.QtCore import QRectF, Qt
from PySide6.QtGui import QColor, QPainter, QPixmap
from PySide6.QtSvg import QSvgRenderer
from PySide6.QtWidgets import QGraphicsItem


class VectorItem(QGraphicsItem):
    _sources={}
    _rasters={}

    def __init__(self, filename, parent=None):
        super().__init__(parent)
        self.filename=filename
        if filename not in self._sources:self._sources[filename]=QSvgRenderer(filename)
        self._renderer=self._sources[filename]
        if not self._renderer.isValid():raise ValueError('Invalid SVG: '+filename)
        self._bounds=QRectF(self._renderer.viewBoxF())
        self._cache_scale=0
        self._pixmap=None
        self.color=None
        self._make_cache(1.)

    def renderer(self):return self._renderer

    def boundingRect(self):return self._bounds

    def _make_cache(self, scale):
        self._cache_scale=scale
        self._pixmap=self.cached_pixmap(self.filename,scale,self.color)

    def set_color(self,color):
        color=QColor(color) if color is not None else None
        if color == self.color:return
        self.color=color
        self._make_cache(self._cache_scale)
        self.update()

    @classmethod
    def cached_pixmap(cls,filename,scale=1.,color=None):
        if filename not in cls._sources:cls._sources[filename]=QSvgRenderer(filename)
        renderer=cls._sources[filename]
        bounds=renderer.viewBoxF()
        key=(filename,scale,color.name(QColor.NameFormat.HexArgb) if color is not None else None)
        if key in cls._rasters:return cls._rasters[key]
        if color is not None:
            pixmap=cls.cached_pixmap(filename,scale).copy()
            painter=QPainter(pixmap)
            painter.setCompositionMode(QPainter.CompositionMode.CompositionMode_SourceIn)
            painter.fillRect(pixmap.rect(),color)
            painter.end()
            cls._rasters[key]=pixmap
            return pixmap
        pixmap=QPixmap(max(1,math.ceil(bounds.width()*scale)),max(1,math.ceil(bounds.height()*scale)))
        pixmap.fill(Qt.GlobalColor.transparent)
        painter=QPainter(pixmap)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        renderer.render(painter,QRectF(0,0,pixmap.width(),pixmap.height()))
        painter.end()
        cls._rasters[key]=pixmap
        return pixmap

    def paint(self,painter,option,widget=None):
        transform=painter.worldTransform()
        scale=math.hypot(transform.m11(),transform.m12())
        wanted=min(4.,max(1.,math.ceil(scale*2)/2))
        if wanted > self._cache_scale:self._make_cache(wanted)
        painter.drawPixmap(self._bounds,self._pixmap,QRectF(self._pixmap.rect()))
