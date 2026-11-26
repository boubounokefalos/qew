#!/bin/sh
# Qew probe 1, PC side: what did the PC get from the PSP?
# Run with the PSP connected (any mode). Needs nothing beyond python3 and alsa-utils.
dev=""
for d in /sys/bus/usb/devices/*; do
    [ -f "$d/idVendor" ] || continue
    if [ "$(cat "$d/idVendor")" = 054c ] && [ "$(cat "$d/idProduct")" = 01cd ]; then dev=$d; fi
done
if [ -z "$dev" ]; then
    echo "No PSP (054c:01cd) on USB. Connected and the mode started with X?"
    exit 1
fi
echo "== device $dev ($(cat "$dev/product" 2>/dev/null), speed $(cat "$dev/speed") Mb/s)"
echo "== interfaces and their drivers"
for i in "$dev":*; do
    [ -d "$i" ] || continue
    drv=$(basename "$(readlink "$i/driver" 2>/dev/null)" 2>/dev/null)
    echo "  $(basename "$i"): class $(cat "$i/bInterfaceClass") sub $(cat "$i/bInterfaceSubClass") endpoints $(cat "$i/bNumEndpoints") driver ${drv:-none}"
done
echo "== configuration descriptor as received (raw, then walked)"
python3 -I - "$dev/descriptors" <<'EOF'
import sys
b = open(sys.argv[1], 'rb').read()[18:]   # skip the device descriptor
total = b[2] | b[3] << 8 if len(b) >= 4 else 0
print('  wTotalLength', total, 'bytes; got', len(b))
print('  ' + b[:total].hex(' '))
names = {2: 'CONFIG', 4: 'INTERFACE', 5: 'ENDPOINT', 0x24: 'CS_INTERFACE', 0x25: 'CS_ENDPOINT'}
i = 0
while i + 2 <= min(len(b), total) and b[i]:
    n, t = b[i], b[i + 1]
    print('   %-13s %s' % (names.get(t, hex(t)), b[i:i + n].hex(' ')))
    i += n
EOF
echo "== ALSA MIDI"
cat /proc/asound/cards
grep -B1 -A3 -i "psp\|sony\|0x54c" /proc/asound/seq/clients 2>/dev/null || echo "  (no PSP MIDI port: the class bytes didn't make it, see above)"
echo "== kernel messages about it"
journalctl -k -n 40 --no-pager 2>/dev/null | grep -i "usb\|snd\|midi" | tail -15
echo
echo "If a MIDI port is listed: open Mixxx > Preferences > Controllers, the PSP should be there;"
echo "or install alsa-utils and run  aseqdump -p <client>:0  while pressing PSP buttons."
