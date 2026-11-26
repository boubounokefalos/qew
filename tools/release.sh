#!/bin/sh
# dist/Qew-VERSION.zip from a clean build:
#   PSP/GAME/QEW/EBOOT.PBP, usbmidi.prx, MIXXX/  (copy PSP/ to the stick's root)
#   Mixxx/                                       (for the PC's controllers folder)
#   README.md, LICENSE
set -e
cd "$(dirname "$0")/.."
v=$1
[ -n "$v" ] || { echo "usage: tools/release.sh VERSION"; exit 1; }
make clean >/dev/null
make -C prx/usbmidi clean >/dev/null
make >/dev/null
out=dist/Qew-$v
rm -rf "$out" "$out.zip"
mkdir -p "$out/PSP/GAME/QEW/MIXXX" "$out/Mixxx"
cp EBOOT.PBP usbmidi.prx "$out/PSP/GAME/QEW/"
cp mixxx/Qew.midi.xml mixxx/Qew-scripts.js "$out/PSP/GAME/QEW/MIXXX/"
cp mixxx/Qew.midi.xml mixxx/Qew-scripts.js "$out/Mixxx/"
cp README.md LICENSE "$out/"
python3 -I - "$out" <<'PY'
import os, sys, zipfile
out = sys.argv[1]
base = os.path.dirname(out)
with zipfile.ZipFile(out + ".zip", "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for root, dirs, files in os.walk(out):
        dirs.sort()
        for f in sorted(files):
            path = os.path.join(root, f)
            info = zipfile.ZipInfo(os.path.relpath(path, base), (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            with open(path, "rb") as fh:
                z.writestr(info, fh.read())
PY
sha256sum "$out.zip" | sed 's|  dist/|  |'
md5sum EBOOT.PBP
