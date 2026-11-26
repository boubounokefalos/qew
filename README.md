<p align="center"><img src="docs/banner.png" alt="Qew: the PSP as a USB-MIDI controller for Mixxx" width="100%"></p>

A PSP homebrew that turns the PSP into a USB-MIDI controller for Mixxx. There
is no program on the PC. Over the USB cable the PSP shows up as a standard MIDI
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

## Install

Download `Qew-<version>.zip` from the
[latest release](https://github.com/boubounokefalos/qew/releases/latest).

- **PSP** (needs ARK): copy the zip's `PSP` folder to the root of the Memory
  Stick. That puts `EBOOT.PBP` and `usbmidi.prx` in `ms0:/PSP/GAME/QEW/`,
  and the Mixxx files in `ms0:/PSP/GAME/QEW/MIXXX/`, so any computer can take
  them off the PSP (its normal USB mode) for Mixxx.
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

## Controls

START switches between four pages: **Mixer**, **Performance**, **Library** and **FX**.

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
| **All pages** | |
| SELECT + stick up/down | lasting tempo change (the further it's pushed, the faster it moves) |
| SELECT + START | tempo back to 0 % |
| Analog stick left/right | crossfader |
| Analog stick up/down | nudge the deck faster/slower (as far as it's pushed; scrubs while paused) |
| HOME | the PSP's menu (quit from there) |

## During a set

- **No sleep or dimming:** Qew keeps the PSP awake and the screen at full
  brightness while it runs. The battery icon blinks below 10 % when the PSP
  isn't charging.
- **A pulled cable:** the PSP sends Mixxx a heartbeat. If it stops for 1.5 s,
  the Mixxx script lets go of anything the PSP was holding (a nudge, CUE, a
  hotcue), so no deck stays nudged or cueing. Mixxx 2.5 can't pick the PSP up
  again while it runs, so when the cable goes back in the PSP shows
  **"Restart Mixxx to reconnect"**.
- **Sleep:** if the PSP sleeps anyway (the power switch), Qew restarts its USB
  driver when it wakes, and the same message tells you to restart Mixxx.
- **PSP Go:** ARK's USB charging can block the connection on a Go, so Qew
  turns it off there before starting USB (as XLT does). Not tried on a Go yet.

## Build

`make` (pspdev toolchain), then `tools/release.sh VERSION` for the zip.
`tools/mkmapping.py` writes the Mixxx XML, `tools/make_art.py` and
`tools/make_icon1.sh` the XMB art.
`tools/check.sh` shows what the PC received from the PSP. Notes on how the USB
descriptors are made: the top of `prx/usbmidi/main.c`.

## Licence

GPL-3.0 (see `LICENSE`). The GPU set-up in `src/gfx.c` comes from XLT's
renderer, which is partly adapted from
[psp5 by 08Weber](https://github.com/08Weber/psp5) (GPL-3.0). The USB bus
driver structures follow PSPLINK's usbhostfs (BSD licence, (c) 2006 James F and
the pspdev contributors).
