# Build from the frontend directory. Runtime and assets live in _internal.
import os
import json
from pathlib import Path
# Unfinished owner artwork is neither referenced nor a release input.
active_characters={value['character'] for value in json.loads(Path('assets/manifest.json').read_text(encoding='utf-8'))['art'].values()}
asset_files=[(str(path),str(path.parent)) for path in Path('assets').rglob('*')
    if path.is_file() and not (path.name.startswith('character_') and path.name not in active_characters)]
a = Analysis(['main.py'], pathex=[], binaries=[], datas=asset_files,
    hiddenimports=[], hookspath=[], hooksconfig={}, runtime_hooks=[],
    excludes=['PySide6.QtQml','PySide6.QtQuick','PySide6.QtWebEngineCore','PySide6.QtPdf','PySide6.QtTest'],
    noarchive=False, optimize=1)
# Qt uses the Windows ICU system API. A Poppler tool directory on the build
# host PATH also contains an incompatible ICU78 DLL with this same basename.
# Never redistribute that tool DLL over Windows' ICU API (unversioned exports).
a.binaries = [entry for entry in a.binaries
    if os.path.basename(entry[0]).lower() not in ('icuuc.dll','icudt78.dll')]
pyz = PYZ(a.pure)
exe = EXE(pyz, a.scripts, [], exclude_binaries=True, name='Corsa_FINAL_V1',
    debug=False, bootloader_ignore_signals=False, strip=False, upx=False,
    console=False, disable_windowed_traceback=True)
coll = COLLECT(exe, a.binaries, a.datas, strip=False, upx=False, name='CAR_PC')
