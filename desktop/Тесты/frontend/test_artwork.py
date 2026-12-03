import os
os.environ['QT_QPA_PLATFORM']='offscreen'
from pathlib import Path
import json
import tempfile
import unittest

import numpy as np
from PySide6.QtCore import QRectF
from PySide6.QtGui import QColor, QImage, QPainter
from PySide6.QtWidgets import QApplication, QStyleOptionGraphicsItem
from dashboard.scene import DashboardScene, ThemeGroup, THEMES

APP=QApplication.instance() or QApplication([])
ASSETS=Path(__file__).resolve().parents[2]/'Исходники/frontend/assets'
ORIGINAL_ARTWORK=Path(__file__).resolve().parents[1]/'fixtures/artwork'

def pixels(image):
    image=image.convertToFormat(QImage.Format.Format_RGBA8888_Premultiplied)
    return np.frombuffer(image.constBits(),np.uint8).reshape(image.height(),image.width(),4).copy()

def render(item):
    image=QImage(655,546,QImage.Format.Format_ARGB32_Premultiplied)
    image.fill(0)
    painter=QPainter(image)
    item.paint(painter,None)
    painter.end()
    return image

class HighResolutionArtwork(unittest.TestCase):
    def test_active_manifest_uses_native_clean_portraits_with_registered_silhouettes(self):
        manifest=json.loads((ASSETS/'manifest.json').read_text(encoding='utf-8'))
        masks=[]
        for theme in THEMES:
            self.assertEqual(manifest['art'][theme]['character'],'character_'+theme+'_v5_clean.png')
            image=QImage(str(ASSETS/manifest['art'][theme]['character']))
            self.assertEqual((image.width(),image.height()),(1254,1254))
            self.assertTrue(image.hasAlphaChannel())
            alpha=pixels(image)[:,:,3]
            self.assertTrue(all(alpha[y,x]==0 for y,x in ((0,0),(0,1253),(1253,0),(1253,1253))))
            masks.append(alpha>128)
        for other in masks[1:]:
            overlap=np.count_nonzero(masks[0]&other)/np.count_nonzero(masks[0]|other)
            self.assertGreater(overlap,.98)
        self.assertEqual(manifest['art_layout']['character'],{'box':[700,55,655,460],'opacity':.72,'bottom_fade':1/3})

    def test_square_source_keeps_all_four_corners_and_square_aspect(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            image=QImage(1254,1254,QImage.Format.Format_ARGB32_Premultiplied)
            painter=QPainter(image)
            for rect,color in ((QRectF(0,0,627,627),'red'),(QRectF(627,0,627,627),'green'),
                               (QRectF(0,627,627,627),'blue'),(QRectF(627,627,627,627),'white')):
                painter.fillRect(rect,QColor(color))
            painter.end()
            self.assertTrue(image.save(str(root/'square.png')))
            item=ThemeGroup('character',[700,98,655,546],{t:['square.png'] for t in THEMES},root,native_raster=True)
            self.assertTrue(all((p.width(),p.height())==(1254,1254) for p in item.variants))
            actual=render(item)
            for x,y,color in ((56,1,'red'),(598,1,'green'),(56,544,'blue'),(598,544,'white')):
                self.assertEqual(actual.pixelColor(x,y),QColor(color))
            alpha=pixels(actual)[:,:,3]
            ys,xs=np.where(alpha>127)
            self.assertLessEqual(abs((xs.max()-xs.min()+1)-(ys.max()-ys.min()+1)),1)
            self.assertEqual((ys.min(),ys.max()),(0,545))
            self.assertEqual(actual.pixelColor(0,200).alpha(),0)
            self.assertEqual(actual.pixelColor(654,200).alpha(),0)

    def test_transparent_theme_blend_keeps_native_pixels_alpha_and_alignment(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            for theme,color in zip(THEMES,('red','green','blue')):
                image=QImage(1254,1254,QImage.Format.Format_ARGB32_Premultiplied)
                image.fill(0)
                painter=QPainter(image)
                for n,alpha in enumerate((0,64,128,255)):
                    ink=QColor(color);ink.setAlpha(alpha)
                    painter.fillRect(0,n*300,1254,300,ink)
                painter.end();self.assertTrue(image.save(str(root/(theme+'.png'))))
            item=ThemeGroup('character',[700,98,655,546],{t:[t+'.png'] for t in THEMES},root,native_raster=True)
            first=pixels(item.variants[0].toImage()).astype(float)
            second=pixels(item.variants[1].toImage()).astype(float)
            initial_bounds=item._draw_bounds
            initial_alpha=pixels(render(item))[:,:,3].astype(int)
            for mix in (.001,.25,.5,.75,.999,1,1.5,2):
                item.set_mix(mix)
                self.assertEqual((item._blended.width(),item._blended.height()),(1254,1254))
                self.assertEqual(item._draw_bounds,initial_bounds)
                self.assertLessEqual(np.abs(pixels(render(item))[:,:,3].astype(int)-initial_alpha).max(),2)
            item.set_mix(.5)
            self.assertLessEqual(np.abs(pixels(item._blended.toImage()).astype(float)-(first+second)*.5).max(),2)

    def test_original_artwork_remains_an_exact_fallback_without_resizing(self):
        files={t:['character_'+t+'.png'] for t in THEMES}
        item=ThemeGroup('character',[700,98,655,546],files,ORIGINAL_ARTWORK,native_raster=True)
        for index,theme in enumerate(THEMES):
            item.set_mix(index)
            self.assertEqual(item._draw_bounds,QRectF(0,0,655,546))
            np.testing.assert_array_equal(pixels(render(item)),pixels(QImage(str(ORIGINAL_ARTWORK/files[theme][0]))))

    def test_portrait_opacity_and_smooth_bottom_fade_have_no_ring_or_theme_shift(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            image=QImage(1254,1254,QImage.Format.Format_ARGB32_Premultiplied);image.fill(QColor('white'))
            self.assertTrue(image.save(str(root/'solid.png')))
            files={t:['solid.png'] for t in THEMES}
            item=ThemeGroup('character',[700,98,655,546],files,root,native_raster=True,portrait_opacity=.72,bottom_fade=1/3)
            alpha=pixels(item.variants[0].toImage())[:,:,3]
            self.assertEqual(int(alpha[100,627]),184)
            self.assertEqual(int(alpha[830,627]),184)
            self.assertLessEqual(abs(int(alpha[1045,627])-92),4)
            self.assertLessEqual(int(alpha[-1,627]),1)  # Qt's 8-bit gradient lookup.
            self.assertTrue(np.all(np.diff(alpha[:,627].astype(int))<=0))
            self.assertLessEqual(np.abs(np.diff(alpha[:,627].astype(int))).max(),1)
            for mix in (0,.5,1,1.5,2):
                item.set_mix(mix)
                self.assertLessEqual(np.abs(pixels(item._blended.toImage())[:,:,3].astype(int)-alpha.astype(int)).max(),2)
                actual=pixels(render(item))
                self.assertFalse(actual[:,0,:].any());self.assertFalse(actual[:,-1,:].any())
            # A transparent portrait paints nothing: no circle/glow/ticks exist.
            image.fill(0);self.assertTrue(image.save(str(root/'clear.png')))
            clear=ThemeGroup('character',[700,98,655,546],{t:['clear.png'] for t in THEMES},root,native_raster=True,portrait_opacity=.72,bottom_fade=1/3)
            self.assertFalse(pixels(render(clear)).any())

    def test_artwork_cannot_cover_opaque_speed_digits_or_the_needle(self):
        scene=DashboardScene(ASSETS);scene.timer.stop();scene.set_effects_enabled(False)
        scene.set_values(speed=88,fuel=56,coolant=90);scene.set_rpm(2000,immediate=True)
        def frame():
            image=QImage(2048,768,QImage.Format.Format_ARGB32_Premultiplied);image.fill(0)
            painter=QPainter(image)
            painter.setRenderHints(QPainter.RenderHint.Antialiasing|QPainter.RenderHint.SmoothPixmapTransform)
            scene.render(painter)
            painter.end()
            return pixels(image)
        try:
            mask=QImage(2048,768,QImage.Format.Format_ARGB32_Premultiplied);mask.fill(0)
            painter=QPainter(mask);option=QStyleOptionGraphicsItem()
            painter.setRenderHints(QPainter.RenderHint.Antialiasing|QPainter.RenderHint.SmoothPixmapTransform)
            for item in [*scene.speed_readout.childItems(),scene.needle]:
                painter.save();painter.setWorldTransform(item.sceneTransform())
                item.paint(painter,option);painter.restore()
            painter.end();solid=pixels(mask)[:,:,3]==255
            # Exclude antialiased boundaries, which intentionally blend with
            # the changed background; compare only the opaque glyph/needle ink.
            opaque=solid.copy()
            for dy in (-1,0,1):
                for dx in (-1,0,1):opaque &= np.roll(solid,(dy,dx),(0,1))
            self.assertGreater(np.count_nonzero(opaque),3000)
            scene.set_theme('high',immediate=True)
            for mix in (0,.5,1,2):
                scene.apply_mix(mix);scene.objects['character'].show();with_art=frame()
                scene.objects['character'].hide();without_art=frame()
                np.testing.assert_array_equal(with_art[opaque],without_art[opaque])
        finally:
            scene.deleteLater();APP.processEvents()

if __name__=='__main__':unittest.main()
