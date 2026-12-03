#!/usr/bin/env python3
"""VirtualDJ support for Qew: writes virtualdj/Devices/Qew.xml (what the PSP
sends and what it shows) and virtualdj/Mappers/Qew.xml (what each does), from
the message numbers in src/proto.h (keep them the same).

VirtualDJ finds the PSP by its USB ids (054C:01CD). Deck channel 0 = deck 1,
1 = deck 2. Qew's knobs are relative (1..63 up, 65..127 down) = VirtualDJ
<encoder>s (zero 0, the default); the knobs map to the plain slider verb, an
encoder step on it being 1/32 of the range (param_multiply in front makes the
step an absolute value: one click sent the knob to an end). VirtualDJ's effects are per deck, so the FX page's unit
FX 1 is deck 1's three effect slots and FX 2 deck 2's.

Written from VirtualDJ's v8 controller docs (ControllerDefinitionMIDIv8,
ControllerMappingFile_v8, VDJscript_verbs_v8); works in VirtualDJ on Windows (2026-12-03).
"""
import os

DECKS = (1, 2)
KNOBS = [  # K_VOL .. K_GAIN (proto.h): verb, its default
    ("level", "100%"), ("eq_high", "50%"), ("eq_mid", "50%"),
    ("eq_low", "50%"), ("filter", "50%"), ("gain", "50%"),
]
MASTER = [("headphone_mix", "50%"), ("headphone_volume", "100%"), ("master_volume", "100%")]

dev, mapr = [], []


def el(kind, name, deck=None, **attrs):
    a = "".join(f' {k}="{v}"' for k, v in attrs.items())
    d = f' deck="{deck}" channel="{deck - 1}"' if deck else ' channel="0"'
    dev.append(f'  <{kind} name="{name}"{d}{a} />')


def m(value, action):
    action = action.replace("&", "&amp;").replace('"', "&quot;").replace("<", "&lt;")
    mapr.append(f'  <map value="{value}" action="{action}" />')


def hx(n):
    return "0x%02X" % n


for d in DECKS:
    D = f"_{d}"
    # transport and deck buttons (note on = down, off = up)
    for note, name, action in [
        (0x01, "PLAY", "play_pause"), (0x02, "CUE", "cue_stop"), (0x03, "SYNC", "sync"),
        (0x04, "PFL", "pfl"), (0x06, "KEYLOCK", "key_lock"), (0x07, "LEADER", "masterdeck"),
        (0x50, "LOOP", "loop ? loop_exit : loop"), (0x51, "RELOOP", "reloop"),
        (0x52, "LOOP_DBL", "loop_double"), (0x53, "LOOP_HALF", "loop_half"),
        (0x54, "JUMP_BACK", "beatjump -1"), (0x55, "JUMP_FWD", "beatjump +1"),
        (0x5D, "EJECT", "unload"), (0x5E, "TEMPO_ZERO", "pitch_zero"),
        (0x5F, "TOUCH", "touchwheel_touch"),
        # the Library page: Left / Right the folder / song list, Up / Down scroll it,
        # X opens or closes the folder (folders) or loads onto this deck (songs), O back
        # to the folders. VirtualDJ can't be asked which list has the focus (browser_window
        # 'x' is never true as a query), so $qew_songs is the list Left / Right chose, and
        # every button first puts VirtualDJ's focus there (in case it or the mouse moved it).
        (0x58, "LIB_SIDEBAR", "set '$qew_songs' 0 & browser_window 'folders'"),
        (0x59, "LIB_TRACKS", "set '$qew_songs' 1 & browser_window 'songs'"),
        (0x5A, "LIB_OK", "var '$qew_songs' ? browser_window 'songs' & load : browser_window 'folders' & browser_open_folder"),
        (0x5B, "LIB_BACK", "set '$qew_songs' 0 & browser_window 'folders'"),
        (0x5C, "LIB_PREVIEW", "prelisten"),
    ]:
        el("button", name + D, d, note=hx(note))
        m(name + D, action)
    for n in range(4):  # hotcues (SELECT + button: delete)
        el("button", f"HOTCUE{n + 1}{D}", d, note=hx(0x08 + n))
        m(f"HOTCUE{n + 1}{D}", f"hot_cue {n + 1}")
        el("button", f"HOTCUE{n + 1}_DEL{D}", d, note=hx(0x0C + n))
        m(f"HOTCUE{n + 1}_DEL{D}", f"delete_cue {n + 1}")
    for k, (verb, default) in enumerate(KNOBS):  # knobs turn (CC), reset (note)
        el("encoder", f"KNOB{k}{D}", d, cc=hx(0x10 + k))
        m(f"KNOB{k}{D}", verb)
        el("button", f"KNOB{k}_RESET{D}", d, note=hx(0x10 + k))
        m(f"KNOB{k}_RESET{D}", f"{verb} {default}")
    # the stick's up/down: 64 = let go; a bend while it's pushed
    el("slider", "NUDGE" + D, d, cc=hx(0x21), zero="0x40", zerorange="4")
    m("NUDGE" + D, "param_bigger 0.53 ? pitch_bend +2% : param_smaller 0.47 ? pitch_bend -2% : pitch_bend 0%")
    # SELECT + stick: a lasting tempo change. The PSP sends a few 1/100 % steps a message
    # (more, more often, the further it's pushed); the plain verb would move 1/32 of the
    # slider a step and param_multiply makes it absolute, so each message is a small fixed
    # nudge its way instead: 0.2 % of the slider (0.03 % tempo at +-8 %), up to ~60 a second
    el("encoder", "TEMPO" + D, d, cc=hx(0x23))
    m("TEMPO" + D, "param_bigger 0 ? pitch +0.2% : pitch -0.2%")
    # the Vinyl page: the stick round = the record (256 ticks a turn), L / R held = touched
    el("jog", "PLATTER" + D, d, cc=hx(0x24), full="256")
    m("PLATTER" + D, "touchwheel")
    # FX page square / circle: FX 1 / FX 2 on this deck = its effect slot 1 / 2
    for u in range(2):
        el("button", f"FX{u + 1}_DECK{D}", d, note=hx(0x18 + u))
        m(f"FX{u + 1}_DECK{D}", f"effect_active {u + 1}")

    # what the PSP shows
    for note, name, query in [
        (0x01, "PLAY", "play"), (0x02, "CUE", "cue_stop"), (0x03, "SYNC", "is_sync"), (0x04, "PFL", "pfl"),
        (0x06, "KEYLOCK", "key_lock"), (0x07, "LEADER", "masterdeck"), (0x50, "LOOP", "loop"),
    ] + ([(0x5C, "LIB_PREVIEW", "prelisten")] if d == 1 else []):  # (the PSP reads that one on channel 0)
        el("led", f"LED_{name}{D}", d, note=hx(note))
        m(f"LED_{name}{D}", query)
    el("led", "LED_BEAT" + D, d, note=hx(0x05), min="0x00", max="0x7F")
    m("LED_BEAT" + D, "get_beat")
    for n in range(4):  # 64 = set (the PSP lights it dimmer than playing)
        el("led", f"LED_HOTCUE{n + 1}{D}", d, note=hx(0x08 + n), max="0x40")
        m(f"LED_HOTCUE{n + 1}{D}", f"has_cue {n + 1}")
    for u in range(2):
        el("led", f"LED_FX{u + 1}_DECK{D}", d, note=hx(0x18 + u))
        m(f"LED_FX{u + 1}_DECK{D}", f"effect_active {u + 1}")
    for k, (verb, _) in enumerate(KNOBS):
        el("bar", f"BAR_KNOB{k}{D}", d, cc=hx(0x10 + k))
        m(f"BAR_KNOB{k}{D}", verb)
    el("bar", "BAR_VU" + D, d, cc=hx(0x30))
    m("BAR_VU" + D, "get_level")
    # 14-bit numbers: low 7 bits on cc, high 7 on ccmsb (base 128)
    el("digit", "DIGIT_BPM" + D, d, cc=hx(0x41), ccmsb=hx(0x40), base="128", multiply="10", max="16383")
    m("DIGIT_BPM" + D, "get_bpm")
    el("digit", "DIGIT_POS" + D, d, cc=hx(0x43), ccmsb=hx(0x42), base="128", multiply="16383", max="16383")
    m("DIGIT_POS" + D, "get_position")
    el("digit", "DIGIT_LEN" + D, d, cc=hx(0x45), ccmsb=hx(0x44), base="128", max="16383")
    m("DIGIT_LEN" + D, "get_songlength")
    el("digit", "DIGIT_LOOP" + D, d, cc=hx(0x49), ccmsb=hx(0x48), base="128", multiply="32", max="16383")
    m("DIGIT_LOOP" + D, "get_loop")

# channel 0 only: the crossfader, library scroll, master knobs, the FX page's slots
el("slider", "XFADE", cc=hx(0x20))
m("XFADE", "crossfader")
el("bar", "BAR_XFADE", cc=hx(0x20))
m("BAR_XFADE", "crossfader")
el("encoder", "LIB_MOVE", cc=hx(0x22))
m("LIB_MOVE", "var '$qew_songs' ? browser_window 'songs' & browser_scroll : browser_window 'folders' & browser_scroll")
# the list Left / Right chose, for the PSP's X label (OPEN / LOAD): 2 folders, 3 songs (P_LIB_FOCUS)
el("led", "LED_LIB_FOCUS", cc=hx(0x4C), min="0x02", max="0x03", sendstatic="true")
m("LED_LIB_FOCUS", "var '$qew_songs'")
for i, (verb, default) in enumerate(MASTER):
    el("encoder", f"MASTER{i}", cc=hx(0x28 + i))
    m(f"MASTER{i}", verb)
    el("button", f"MASTER{i}_RESET", note=hx(0x28 + i))
    m(f"MASTER{i}_RESET", f"{verb} {default}")
    el("bar", f"BAR_MASTER{i}", cc=hx(0x28 + i))
    m(f"BAR_MASTER{i}", verb)
for u in range(2):
    deck = u + 1
    # the units are always on here (no "UNIT OFF" on the PSP)
    el("led", f"LED_FX{deck}_ON", note=hx(0x31 + u), sendstatic="true")
    m(f"LED_FX{deck}_ON", "true")
    for s in range(3):
        n, slot = 3 * u + s, s + 1
        el("button", f"FX{deck}_EFF{slot}", note=hx(0x40 + n))
        m(f"FX{deck}_EFF{slot}", f"deck {deck} effect_active {slot}")
        el("encoder", f"FX{deck}_CHOOSE{slot}", cc=hx(0x33 + n))
        m(f"FX{deck}_CHOOSE{slot}", f"param_bigger 0 ? deck {deck} effect_select {slot} +1 : deck {deck} effect_select {slot} -1")
        el("encoder", f"FX{deck}_KNOB{slot}", cc=hx(0x39 + n))
        m(f"FX{deck}_KNOB{slot}", f"deck {deck} effect_slider {slot} 1")
        el("button", f"FX{deck}_RESET{slot}", note=hx(0x46 + n))
        m(f"FX{deck}_RESET{slot}", f"deck {deck} effect_slider {slot} 1 50%")
        # 127 on, 64 loaded but off (the PSP's "OFF")
        el("led", f"LED_FX{deck}_SLOT{slot}", note=hx(0x33 + n), zero="0x40", sendstatic="true")
        m(f"LED_FX{deck}_SLOT{slot}", f"deck {deck} effect_active {slot}")
        el("bar", f"BAR_FX{deck}_KNOB{slot}", cc=hx(0x39 + n))
        m(f"BAR_FX{deck}_KNOB{slot}", f"deck {deck} effect_slider {slot} 1")

head = '<?xml version="1.0" encoding="UTF-8"?>\n<!-- generated by tools/mkvdj.py: edit that, not this -->\n'
device = (head + '<device name="QEW" author="Qew" description="Sony PSP running Qew" version="800" type="MIDI" '
          'decks="2" vid="0x054C" pid="0x01CD">\n' + "\n".join(dev) + "\n</device>\n")
mapper = (head + '<mapper device="QEW" author="Qew" version="800">\n'
          '  <info>https://github.com/boubounokefalos/qew</info>\n' + "\n".join(mapr) + "\n</mapper>\n")
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "virtualdj")
for sub, text in (("Devices", device), ("Mappers", mapper)):
    os.makedirs(os.path.join(root, sub), exist_ok=True)
    out = os.path.join(root, sub, "Qew.xml")
    open(out, "w", encoding="utf-8").write(text)
    print(out, text.count("\n"), "lines")
