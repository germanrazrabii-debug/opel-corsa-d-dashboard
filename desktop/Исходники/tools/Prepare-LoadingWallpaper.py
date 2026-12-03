"""Render a physical-pixel wallpaper PNG without changing desktop settings.

The normalized Display rectangle is mapped onto the explicitly supplied physical
canvas. Both configured display identifiers must match; no display is detected,
selected, or reconfigured by this offline helper. The input bitmap is read only.
"""
import argparse
import json
import math
from pathlib import Path

from PySide6.QtCore import QIODevice, QRect, QSaveFile, QSettings, Qt
from PySide6.QtGui import QImage, QPainter


def calibrated_rect(display_ini, screen_width, screen_height, screen_name, serial_number):
    if (not isinstance(screen_width, int) or not isinstance(screen_height, int)
            or min(screen_width, screen_height) <= 0
            or max(screen_width, screen_height) > 32768
            or screen_width * screen_height > 67108864):
        raise ValueError('Physical canvas dimensions must be positive, at most 32768 per side and 64 megapixels')
    if not screen_name or not serial_number:
        raise ValueError('Both the expected screen name and serial number are required')
    path = Path(display_ini)
    if not path.is_file():
        raise ValueError(f'Display INI does not exist: {path}')
    config = QSettings(str(path.resolve()), QSettings.Format.IniFormat)
    config.beginGroup('Display')
    if (config.value('screenName', '') != screen_name
            or config.value('serialNumber', '') != serial_number):
        raise ValueError('Display INI identity does not match the expected screen name and serial number')
    try:
        x, y, width, height = (float(config.value(key)) for key in ('x', 'y', 'width', 'height'))
    except (ValueError, TypeError) as error:
        raise ValueError('Display INI must contain numeric x, y, width and height') from error
    if (config.status() != QSettings.Status.NoError
            or not all(math.isfinite(value) for value in (x, y, width, height))
            or min(x, y) < 0 or min(width, height) <= 0
            or x + width > 1 or y + height > 1):
        raise ValueError('Display INI rectangle must be finite, positive and inside the normalized canvas')
    # Match display.visible_geometry rounding, applied directly to physical pixels.
    rnd = lambda value: math.floor(value + .5)
    rect = QRect(rnd(x * screen_width), rnd(y * screen_height),
                 rnd(width * screen_width), rnd(height * screen_height))
    if rect.isEmpty() or not QRect(0, 0, screen_width, screen_height).contains(rect):
        raise ValueError('Display INI rectangle falls outside the physical canvas after rounding')
    return rect


def prepare_wallpaper(image_path, output_path, screen_width, screen_height,
                      display_ini, screen_name, serial_number):
    source, output = Path(image_path).resolve(), Path(output_path).resolve()
    if output == source:
        raise ValueError('Output must not replace the source image')
    if source.suffix.lower() != '.png' or output.suffix.lower() != '.png':
        raise ValueError('Source and output must be PNG files')
    roi = calibrated_rect(display_ini, screen_width, screen_height, screen_name, serial_number)
    image = QImage(str(source))
    if image.isNull():
        raise ValueError(f'Cannot read source PNG: {source}')
    canvas = QImage(screen_width, screen_height, QImage.Format.Format_RGB32)
    if canvas.isNull():
        raise ValueError('Cannot allocate the physical canvas')
    canvas.fill(Qt.GlobalColor.black)
    scaled_size = image.size().scaled(roi.size(), Qt.AspectRatioMode.KeepAspectRatio)
    target = QRect(roi.x() + (roi.width() - scaled_size.width()) // 2,
                   roi.y() + (roi.height() - scaled_size.height()) // 2,
                   scaled_size.width(), scaled_size.height())
    painter = QPainter(canvas)
    try:
        painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform, True)
        painter.setClipRect(roi)
        painter.drawImage(target, image)
    finally:
        painter.end()
    output.parent.mkdir(parents=True, exist_ok=True)
    destination = QSaveFile(str(output))
    if not destination.open(QIODevice.OpenModeFlag.WriteOnly):
        raise ValueError(f'Cannot open output PNG: {destination.errorString()}')
    if not canvas.save(destination, 'PNG'):
        destination.cancelWriting()
        raise ValueError('Cannot encode output PNG')
    if not destination.commit():
        raise ValueError(f'Cannot write output PNG: {destination.errorString()}')
    return {
        'output': str(output), 'canvas': [screen_width, screen_height],
        'roi': [roi.x(), roi.y(), roi.width(), roi.height()],
        'image_rect': [target.x(), target.y(), target.width(), target.height()],
        'screenName': screen_name, 'serialNumber': serial_number,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--screen-width', required=True, type=int, help='Physical pixel width')
    parser.add_argument('--screen-height', required=True, type=int, help='Physical pixel height')
    parser.add_argument('--display-ini', required=True, type=Path)
    parser.add_argument('--screen-name', required=True)
    parser.add_argument('--serial-number', required=True)
    args = parser.parse_args()
    try:
        result = prepare_wallpaper(args.image, args.output, args.screen_width, args.screen_height,
                                   args.display_ini, args.screen_name, args.serial_number)
    except (ValueError, OSError) as error:
        parser.exit(2, f'error: {error}\n')
    print(json.dumps(result, ensure_ascii=False))


if __name__ == '__main__':
    main()
