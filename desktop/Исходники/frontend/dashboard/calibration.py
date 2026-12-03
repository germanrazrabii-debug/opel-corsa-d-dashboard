"""Tachometer calibration through the actual visible numeral centers."""
import math
from PySide6.QtCore import Qt
from PySide6.QtGui import QImage, QPainter
from PySide6.QtSvg import QSvgRenderer

PIVOT = (1024., 405.)


class TachometerCalibration:
    def __init__(self, centers):
        self.centers = tuple(centers)
        angles = []
        for x, y in centers:
            angle = math.degrees(math.atan2(y-PIVOT[1], x-PIVOT[0]))
            while angles and angle <= angles[-1]:
                angle += 360
            angles.append(angle)
        self.angles = tuple(angles)
        slopes = [(b-a)/1000 for a, b in zip(angles, angles[1:])]
        self.tangents = [slopes[0]] + [2*a*b/(a+b) for a,b in zip(slopes,slopes[1:])] + [slopes[-1]]

    @classmethod
    def from_assets(cls, manifest, assets):
        centers = []
        for index in range(9):
            entry = next(e for e in manifest['items'] if e['name'] == f'tach_label_{index}')
            renderer = QSvgRenderer(str(assets/entry['file']))
            image = QImage(renderer.defaultSize(), QImage.Format.Format_ARGB32_Premultiplied)
            image.fill(Qt.GlobalColor.transparent)
            painter = QPainter(image)
            renderer.render(painter)
            painter.end()
            ink = [(x,y) for y in range(image.height()) for x in range(image.width())
                   if image.pixelColor(x,y).alpha() > 100]
            xs, ys = zip(*ink)
            centers.append((entry['box'][0]+(min(xs)+max(xs))/2,
                            entry['box'][1]+(min(ys)+max(ys))/2))
        return cls(centers)

    def angle_for_rpm(self, rpm):
        rpm = max(0., min(8000., rpm))
        index = min(7, int(rpm/1000))
        t = (rpm-index*1000)/1000
        # Monotone cubic interpolation: exact at every numeral, smooth between.
        return ((2*t**3-3*t*t+1)*self.angles[index]
                +(t**3-2*t*t+t)*1000*self.tangents[index]
                +(-2*t**3+3*t*t)*self.angles[index+1]
                +(t**3-t*t)*1000*self.tangents[index+1])
