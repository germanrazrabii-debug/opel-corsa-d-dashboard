import hashlib
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest

from PySide6.QtGui import QColor, QImage


SOURCE = Path(os.environ.get('CORSA_SOURCE_DIR', Path(__file__).resolve().parents[2] / 'Исходники'))
SPEC = importlib.util.spec_from_file_location('loading_wallpaper', SOURCE / 'tools' / 'Prepare-LoadingWallpaper.py')
WALLPAPER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(WALLPAPER)
ASSET = SOURCE / 'frontend' / 'assets' / 'boot' / 'corsa_loading.png'


class WallpaperTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.ini = self.root / 'display.ini'
        self.ini.write_text('[Display]\nscreenName=ASLHDMI\nserialNumber=0001\n'
                            'x=0\ny=0.003703703703703704\nwidth=1\nheight=0.6666666666666666\n', encoding='utf-8')

    def render(self, image=ASSET, name='ASLHDMI', serial='0001'):
        return WALLPAPER.prepare_wallpaper(image, self.root / 'wallpaper.png', 1920, 1080,
                                           self.ini, name, serial)

    def test_original_calibration_and_black_remainder_preserve_source(self):
        before = hashlib.sha256(ASSET.read_bytes()).hexdigest()
        self.assertEqual(before, 'e9588fbcbfca3d6e5634fec2e7056d1fd8b39d0c1ad9507e0d5dee2e457c0c5d')
        result = self.render()
        self.assertEqual(result['roi'], [0, 4, 1920, 720])
        self.assertEqual(result['image_rect'], [0, 4, 1920, 720])
        image = QImage(result['output'])
        self.assertEqual((image.width(), image.height()), (1920, 1080))
        # Inspect every pixel outside the calibrated rectangle, including its edges.
        black = QColor('black').rgba()
        self.assertTrue(all(image.pixel(x, y) == black for y in (*range(4), *range(724, 1080))
                            for x in range(1920)))
        self.assertEqual(hashlib.sha256(ASSET.read_bytes()).hexdigest(), before)

    def test_aspect_ratio_is_preserved_inside_calibration(self):
        source = self.root / 'square.png'
        image = QImage(20, 20, QImage.Format.Format_RGB32)
        image.fill(QColor('red'))
        self.assertTrue(image.save(str(source)))
        result = self.render(source)
        self.assertEqual(result['image_rect'], [600, 4, 720, 720])
        rendered = QImage(result['output'])
        self.assertEqual(rendered.pixelColor(599, 4), QColor('black'))
        self.assertEqual(rendered.pixelColor(600, 4), QColor('red'))
        self.assertEqual(rendered.pixelColor(1319, 723), QColor('red'))
        self.assertEqual(rendered.pixelColor(1320, 723), QColor('black'))

    def test_wrong_display_and_invalid_input_do_not_produce_output(self):
        for name, serial in (('OTHER', '0001'), ('ASLHDMI', '0002'), ('ASLHDMI', '')):
            with self.subTest(name=name, serial=serial), self.assertRaises(ValueError):
                self.render(name=name, serial=serial)
        for value in ('nan', '-1', '1.1', '0'):
            self.ini.write_text('[Display]\nscreenName=ASLHDMI\nserialNumber=0001\n'
                                f'x=0\ny=0\nwidth=1\nheight={value}\n', encoding='utf-8')
            with self.subTest(height=value), self.assertRaises(ValueError):
                self.render()
        self.assertFalse((self.root / 'wallpaper.png').exists())


if __name__ == '__main__':
    unittest.main()
