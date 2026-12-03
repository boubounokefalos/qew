#!/bin/sh
# dist/Qew-VERSION.zip from a clean build:
#   PSP/GAME/QEW/EBOOT.PBP, usbmidi.prx, MIXXX/, OPENDJ/, VIRTUALDJ/
#                                   (copy PSP/ to the stick's root)
#   Mixxx/, openDJ/, VirtualDJ/     (for the PC's DJ app)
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
q=$out/PSP/GAME/QEW
mkdir -p "$q/MIXXX" "$q/OPENDJ" "$q/VIRTUALDJ/Devices" "$q/VIRTUALDJ/Mappers" \
    "$out/Mixxx" "$out/openDJ" "$out/VirtualDJ/Devices" "$out/VirtualDJ/Mappers"
cp EBOOT.PBP usbmidi.prx "$q/"
for d in "$q/MIXXX" "$out/Mixxx"; do cp mixxx/Qew.midi.xml mixxx/Qew-scripts.js "$d/"; done
for d in "$q/OPENDJ" "$out/openDJ"; do
    cp mixxx/Qew-openDJ.midi.xml mixxx/Qew-scripts.js mixxx/Qew-openDJ.js tools/opendj-qew.sh "$d/"
done
for d in "$q/VIRTUALDJ" "$out/VirtualDJ"; do
    cp virtualdj/Devices/Qew.xml "$d/Devices/"
    cp virtualdj/Mappers/Qew.xml "$d/Mappers/"
done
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
            info.external_attr = (0o755 if f.endswith(".sh") else 0o644) << 16
            with open(path, "rb") as fh:
                z.writestr(info, fh.read())
PY
sha256sum "$out.zip" | sed 's|  dist/|  |'
md5sum EBOOT.PBP
