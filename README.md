<p align="center"><img src="docs/banner.png" alt="Qew: a two-deck DJ player on the PSP and a USB-MIDI controller for Mixxx, openDJ and VirtualDJ" width="100%"></p>

A PSP homebrew for DJing, in two modes. **Player** mixes two decks on the PSP
itself, from the MP3s in its MUSIC folder. **Controller** turns the PSP into a
USB-MIDI controller for Mixxx (also openDJ and VirtualDJ, see below); there
is no program to install on the PC. Over the USB cable the PSP shows up as a standard MIDI
device (Linux, Windows and macOS have the driver built in).

It covers transport, the mixer and beatmatching for two decks: play, cue,
sync, PFL, hotcues, loops, beat jump, loading tracks, nudge, tempo, key lock, sync leader, gain, 3-band EQ, filter, volume,
the crossfader, the headphone cue mix and level, the main level, and two effect units. The PSP
screen shows each deck's state as sent back by Mixxx: the lit buttons, the
knobs, the level, the BPM and tempo, a beat light, and the time left.

| Mixer | Performance |
|---|---|
| ![Qew's Mixer page: two decks, gain, EQ, filter and volume for each, the crossfader](docs/screenshots/mixer.png) | ![Qew's Performance page: hotcues and loops for each deck](docs/screenshots/performance.png) |
| **Library** | **FX** |
| ![Qew's Library page: browsing Mixxx's library from the PSP](docs/screenshots/library.png) | ![Qew's FX page: effect units 1 and 2](docs/screenshots/fx.png) |

<p align="center"><b>Vinyl</b> (here in Player mode, mixing on the PSP)<br>
<img src="docs/screenshots/vinyl.png" alt="Qew's Vinyl page in Player mode: both decks as turning records, scratched with the stick while L or R is held" width="49%"></p>

## Install

Download `Qew-<version>.zip` from the
[latest release](https://github.com/boubounokefalos/qew/releases/latest).

- **PSP** (needs ARK): copy the zip's `PSP` folder to the root of the Memory
  Stick. That puts `EBOOT.PBP` and `usbmidi.prx` in `ms0:/PSP/GAME/QEW/`,
  and the DJ app files in `ms0:/PSP/GAME/QEW/MIXXX/`, `OPENDJ/` and
  `VIRTUALDJ/`, so any computer can take them off the PSP (its normal USB
  mode).
- **Mixxx**: copy `Qew.midi.xml` and `Qew-scripts.js` (the zip's `Mixxx`
  folder) to
  `~/.mixxx/controllers/` (or `~/.local/share/mixxx/controllers/`, whichever folder your Mixxx uses for its settings) on Linux,
  `%LOCALAPPDATA%\Mixxx\controllers\` on Windows, or
  `~/Library/Containers/org.mixxx.mixxx/Data/Library/Application Support/Mixxx/controllers/` on macOS. Then, in Preferences > Controllers, pick
  the PSP's MIDI device ("USB Device 0x54c:0x1cd MIDI 1" on Linux,
  "USBMidi2-ACX" on Windows 11), enable it, choose the "Qew" mapping in
  **Load Mapping**, and click Apply.

Start Qew on the PSP before starting Mixxx. Mixxx 2.5 doesn't pick up MIDI
devices that are plugged in while it runs.

### Windows

Tried on Windows 11 with Mixxx 2.5.6 (2026-11-26). No driver to install.

1. Start Qew on the PSP and plug in the cable. Device Manager shows a
   "USB Composite Device" (`VID_054C&PID_01CD`) with a sound device
   "USBMidi2-ACX" under it: that's Windows' own MIDI driver.
2. Copy `Qew.midi.xml` and `Qew-scripts.js` to
   `%LOCALAPPDATA%\Mixxx\controllers\` (create the folder if it isn't there).
3. Start Mixxx. In Preferences > Controllers the PSP is **USBMidi2-ACX**:
   the PSP gives no product name, so Windows names it after its driver.
4. Tick **Enabled** and set **Load Mapping** to **Qew** before clicking
   Apply. Enabled with "No Mapping" opens the port but does nothing: Mixxx's
   log (`%LOCALAPPDATA%\Mixxx\mixxx.log`) then says "No script functions
   available!" and has no "Loading controller mapping from" line.
5. The PSP's screen shows Mixxx's decks as soon as the mapping loads.

### openDJ

[openDJ](https://github.com/openwave-studio/opendj) runs Mixxx mappings, so
Qew uses the same script there with a small switch file. Tried on Linux
with openDJ 0.9.6 (2026-12-04).

openDJ 0.9.6 only reads mappings from its own folder inside the AppImage, so
on Linux start it with `tools/opendj-qew.sh` (the zip's `openDJ` folder):

1. Copy `Qew-openDJ.midi.xml`, `Qew-scripts.js` and `Qew-openDJ.js` to
   `~/.local/share/qew/opendj/`.
2. Run `opendj-qew.sh`. It finds the newest `openDJ-*.AppImage` in
   `~/Applications` or `~/Downloads` (or set `OPENDJ_APPIMAGE`), copies
   openDJ's own mappings plus Qew's to `~/.local/share/qew/opendj-controllers/`
   and starts openDJ on that folder (`OPENDJ_CONTROLLERS`).
3. In Settings > Controllers, set the PSP's ("USB Device 0x54c") mapping to
   **Qew (openDJ)**. openDJ remembers it.

On the Library page Left / O step back from the songs to the folders, then
up to openDJ's sources (the rail on the left); Right steps in again.

Missing in openDJ, as it has no such controls yet: hotcue colours and
position marks on the PSP, and loading a track into the preview deck from
the Library page (square only starts/stops it).

### VirtualDJ

A VirtualDJ 8+ device definition and mapping, made from VirtualDJ's controller
docs. Tried on Windows with VirtualDJ 2026 (2026-12-04).

1. Copy `VirtualDJ/Devices/Qew.xml` to `Documents/VirtualDJ/Devices/` and
   `VirtualDJ/Mappers/Qew.xml` to `Documents/VirtualDJ/Mappers/` (or the
   same folders in VirtualDJ's home folder, if yours is elsewhere: recent
   versions use `%LOCALAPPDATA%\VirtualDJ\`).
2. Start Qew, plug in the PSP, then start VirtualDJ. It finds the PSP by its
   USB ids and shows it as **QEW** in Settings > Controllers.

On the Library page Left picks the folders and Right the songs; X opens or
closes a folder, or loads the song onto the deck (the PSP shows OPEN / LOAD).
A folder with no subfolders doesn't visibly open: its songs are in the song
list, so press Right.

Differences from Mixxx: the FX page drives each deck's three effect slots
(FX 1 = deck 1, FX 2 = deck 2); the units' MIX / META knobs and presets do
nothing; a knob takes 32 clicks end to end instead of 64; the PSP's tempo
readout stays at 0 %; set hotcues show lit but not in colour. VirtualDJ's
controller licence rules apply (the Home edition only allows some
controllers).

## Controls

START switches between five pages: **Mixer**, **Performance**, **Library**, **FX** and **Vinyl**.

| PSP | Does |
|---|---|
| L / R | work on deck A / deck B |
| START | switch page |
| **Mixer page** | |
| X, Square, Triangle, Circle | play, cue, sync, PFL |
| Up / Down | choose a knob: gain, high, mid, low, filter, volume, then the shared ones under the crossfader: headphone cue mix, headphone level, main level |
| Left / Right (hold) | turn it |
| SELECT + Left/Right | reset it |
| SELECT + Triangle / Circle | sync leader / key lock on or off (shown under the deck's buttons) |
| **Performance page** | |
| Triangle, Circle, X, Square | hotcues 1–4 (sets one where there is none) |
| SELECT + that button | delete the hotcue |
| Left / Right | loop on/off, reloop |
| Up / Down | loop twice / half as long |
| SELECT + Left/Right | beat jump back / forward |
| **Library page** | (track names show on Mixxx's screen only: its scripts can't read them) |
| Up / Down (hold) | move in the library; with SELECT, 10 rows at a time |
| Left / Right | the sidebar / the track list |
| X | sidebar: open; track list: load to the deck |
| Circle | back to the sidebar |
| Square | listen on the preview deck (on/off) |
| Triangle | eject the deck |
| **FX page** | (effect units 1 and 2; which effects they hold is chosen in Mixxx) |
| L / R | also pick the unit: FX 1 on deck A's side, FX 2 on deck B's |
| Square / Circle | FX 1 / FX 2 on or off for the deck |
| Up / Down | choose in that unit: mix, meta, effects 1–3 |
| SELECT + Up / Down | on an effect: load the next / previous effect there |
| Left / Right (hold) | turn the knob, or on an effect its own knob (the one by its power button in Mixxx) |
| SELECT + Left / Right | reset that knob |
| X | the chosen effect on/off |
| SELECT + X | the whole unit on/off (the panel warns when it's off) |
| Triangle | the chosen unit's next chain preset (SELECT: previous) |
| **Vinyl page** | (the decks as turning records; X, Square, Triangle, Circle as on the Mixer page) |
| Analog stick round in circles | turn the deck's record: clockwise forward, anticlockwise back. Bends the tempo while it plays, seeks while paused |
| Hold L / R | hand on deck A's / B's record: the stick scratches it, and it spins back up when you let go |
| SELECT + stick round | four times faster (to seek through a track) |
| Left / Right (hold) | crossfader cut: only deck A / only deck B while held |
| Up / Down | beat jump forward / back |
| **All pages** | (the stick as below on every page but Vinyl) |
| SELECT + stick up/down | lasting tempo change (the further it's pushed, the faster it moves) |
| SELECT + START | tempo back to 0 % |
| Analog stick left/right | crossfader |
| Analog stick up/down | nudge the deck faster/slower (as far as it's pushed; scrubs while paused) |
| HOME | the PSP's menu (quit from there) |

### Player mode

Pick **Player** after the welcome (Qew remembers the choice in `mode.txt` next
to the EBOOT). The decks play MP3s from `ms0:/MUSIC` on the PSP itself, and the
pages work as above, with these differences:

| PSP | Does |
|---|---|
| **Library page** | (the MUSIC folder, folders first) |
| Left / Right | up a folder / into the folder |
| X | open the folder, or load the track to the deck (L / R picks the deck) |
| Square | Automix from the chosen track, in folder order; with SELECT, shuffled. Again: stop |
| **FX page** | two units with Qew's own effects: echo, reverb, flanger, phaser, filter, bitcrusher, trance gate |

- **BPM:** worked out when a track loads, and kept in `qew-tempo.txt` next to
  the EBOOT, so a track is only analysed once. Sync, beat loops and beat jump
  use it.
- **Hotcues** are kept per track in `qew-cues.txt`.
- **Automix** mixes each track into the next, beat-matched, 16 beats before
  the end of the music; touching the decks or the crossfader hands back
  control.

## During a set

- **No sleep or dimming:** Qew keeps the PSP awake and the screen at full
  brightness while it runs. The battery icon blinks below 10 % when the PSP
  isn't charging.
- **A pulled cable:** the PSP sends Mixxx a heartbeat. If it stops for 1.5 s,
  the Mixxx script lets go of anything the PSP was holding (a nudge, CUE, a
  hotcue), so no deck stays nudged or cueing. Mixxx 2.5 can't pick the PSP up
  again while it runs, so when the cable goes back in the PSP shows
  **"Restart DJ app"**.
- **Sleep:** if the PSP sleeps anyway (the power switch), Qew restarts its USB
  driver when it wakes, and the same message tells you to restart the DJ app.
- **PSP Go:** ARK's USB charging can block the connection on a Go, so Qew
  turns it off there before starting USB (as XLT does). Not tried on a Go yet.

## Build

`make` (pspdev toolchain), then `tools/release.sh VERSION` for the zip.
`tools/mkmapping.py` writes the Mixxx and openDJ XML, `tools/mkvdj.py` the
VirtualDJ files, `tools/make_art.py` and
`tools/make_icon1.sh` the XMB art.
`tools/check.sh` shows what the PC received from the PSP. Notes on how the USB
descriptors are made: the top of `prx/usbmidi/main.c`.

## Licence

GPL-3.0 (see `LICENSE`). The GPU set-up in `src/gfx.c` comes from XLT's
renderer, which is partly adapted from
[psp5 by 08Weber](https://github.com/08Weber/psp5) (GPL-3.0). The USB bus
driver structures follow PSPLINK's usbhostfs (BSD licence, (c) 2006 James F and
the pspdev contributors).
