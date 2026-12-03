#!/bin/sh
# Starts openDJ with Qew among its controller mappings.
#
# openDJ 0.9.6 only reads mappings from its own controllers folder (inside
# the AppImage, read-only); OPENDJ_CONTROLLERS points it at another folder
# instead. So this copies openDJ's own mappings out of the AppImage it starts
# (each time, so they follow openDJ updates), adds Qew's, and starts openDJ
# on that folder.
#
#   OPENDJ_APPIMAGE  the AppImage (default: newest openDJ-*.AppImage in
#                    ~/Applications or ~/Downloads)
#   QEW_OPENDJ       folder with Qew-openDJ.midi.xml, Qew-scripts.js and
#                    Qew-openDJ.js (default: ~/.local/share/qew/opendj)
set -e
app=${OPENDJ_APPIMAGE:-$(ls -t "$HOME"/Applications/openDJ-*.AppImage "$HOME"/Downloads/openDJ-*.AppImage 2>/dev/null | head -n 1)}
[ -x "$app" ] || { echo "openDJ AppImage not found: set OPENDJ_APPIMAGE" >&2; exit 1; }
qew=${QEW_OPENDJ:-$HOME/.local/share/qew/opendj}
dir=${XDG_DATA_HOME:-$HOME/.local/share}/qew/opendj-controllers

tmp=$(mktemp -d)
"$app" --appimage-mount >"$tmp/mount" &
pid=$!
n=0
while [ ! -s "$tmp/mount" ] && [ $n -lt 100 ]; do sleep 0.1; n=$((n + 1)); done
mnt=$(head -n 1 "$tmp/mount")
if [ -d "$mnt/usr/share/opendj/controllers" ]; then
    rm -rf "$dir.new"
    mkdir -p "$(dirname "$dir")"
    cp -r "$mnt/usr/share/opendj/controllers" "$dir.new"
    chmod -R u+w "$dir.new"
    cp "$qew"/Qew-openDJ.midi.xml "$qew"/Qew-scripts.js "$qew"/Qew-openDJ.js "$dir.new"/
    rm -rf "$dir"
    mv "$dir.new" "$dir"
fi
kill $pid 2>/dev/null || true
rm -rf "$tmp"
[ -f "$dir/Qew-openDJ.midi.xml" ] || { echo "couldn't set up $dir" >&2; exit 1; }
OPENDJ_CONTROLLERS=$dir exec "$app" "$@"
