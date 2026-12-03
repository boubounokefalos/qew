// Qew: the PSP as a USB-MIDI controller: transport, mixer, nudge, scratching.
// Messages: src/proto.h in the Qew repository (keep the numbers the same).
//
// Deck channel 0 = [Channel1] (deck A), 1 = [Channel2] (deck B).

var Qew = {};

// true under openDJ (set by Qew-openDJ.js, loaded after this file): it runs
// Mixxx mappings, but has no rate_ratio, track_samples, wheel, hotcue colours
// or preview-deck loading, so those few places use what it has instead
Qew.OPENDJ = false;

Qew.PLAY = 0x01;
Qew.CUE = 0x02;
Qew.SYNC = 0x03;
Qew.PFL = 0x04;
Qew.BEAT = 0x05;
Qew.KEYLOCK = 0x06;
Qew.LEADER = 0x07;
Qew.HOTCUE = 0x08;
Qew.HOTCUE_CLR = 0x0C;
Qew.HOTCUES = 4;
Qew.KNOB = 0x10;
Qew.XFADE = 0x20;
Qew.NUDGE = 0x21;
Qew.VU = 0x30;
Qew.BPM_HI = 0x40;
Qew.BPM_LO = 0x41;
Qew.POS_HI = 0x42;
Qew.POS_LO = 0x43;
Qew.DUR_HI = 0x44;
Qew.DUR_LO = 0x45;
Qew.TEMPO_HI = 0x46;
Qew.TEMPO_LO = 0x47;
Qew.LOOP_HI = 0x48;
Qew.LOOP_LO = 0x49;
Qew.JUMP_HI = 0x4A;
Qew.JUMP_LO = 0x4B;
Qew.LOOP = 0x50;
Qew.RELOOP = 0x51;
Qew.LOOP_DBL = 0x52;
Qew.LOOP_HALF = 0x53;
Qew.JUMP_BACK = 0x54;
Qew.JUMP_FWD = 0x55;
Qew.HC_COLOR = 0x60;
Qew.LIB_MOVE = 0x22;
Qew.LIB_FOCUS = 0x4C;
Qew.LIB_SIDEBAR = 0x58;
Qew.LIB_TRACKS = 0x59;
Qew.LIB_OK = 0x5A;
Qew.LIB_BACK = 0x5B;
Qew.LIB_PREVIEW = 0x5C;
Qew.EJECT = 0x5D;
Qew.TEMPO_MOVE = 0x23;
Qew.TEMPO_ZERO = 0x5E;
Qew.TOUCH = 0x5F;
Qew.PLATTER = 0x24;
// ticks in one turn of the stick (= one turn of the record at 33 1/3 rpm): P_PLATTER_REV
Qew.PLATTER_REV = 256;
// scratch filter (Mixxx's usual values for a jog wheel)
Qew.SCRATCH_ALPHA = 1 / 8;
Qew.SCRATCH_BETA = Qew.SCRATCH_ALPHA / 32;
// not touched: "jog" per tick (bends while playing, seeks while paused)
Qew.JOG = 0.5;
Qew.MKNOB = 0x28;
Qew.FX_DECK = 0x18;
Qew.FX_KNOB = 0x2C;
Qew.FX_ON = 0x31;
Qew.FX_PRESET = 0x31;
Qew.FX_SLOT = 0x33;
Qew.FX_NEXT = 0x39;
Qew.FX_CHOOSE = 0x33;
Qew.FX_EFF = 0x40;
Qew.FX_EMETA = 0x39;
Qew.FX_ERESET = 0x46;
Qew.FX_PREV = 0x3B;
Qew.FX = ["[EffectRack1_EffectUnit1]", "[EffectRack1_EffectUnit2]"];
Qew.FX_KEYS = ["mix", "super1"];
// master knobs, as M_CUEMIX, M_PHONES, M_MAIN: headphones cue/main mix, headphone level, main level
Qew.MASTER = ["headMix", "headGain", "gain"];
// [Library] focused_widget
Qew.FOCUS_SIDEBAR = 2;
Qew.FOCUS_TRACKS = 3;
Qew.HC_POS = 0x70;

// one knob step = 1/64 of the knob's range
Qew.STEP = 1 / 64;

// the stick pushed all the way: playing this much faster/slower (0.08 = 8 %).
// It's squared, so small pushes are fine. While paused it scrubs instead.
Qew.NUDGE_MAX = 0.08;

Qew.decks = ["[Channel1]", "[Channel2]"];

// knob k on deck d: [group, key]. Order as K_VOL, K_HIGH, K_MID, K_LOW, K_FILTER, K_GAIN.
Qew.knob = function(d, k) {
    var ch = Qew.decks[d];
    var eq = "[EqualizerRack1_" + ch + "_Effect1]";
    switch (k) {
    case 0: return [ch, "volume"];
    case 1: return [eq, "parameter3"];
    case 2: return [eq, "parameter2"];
    case 3: return [eq, "parameter1"];
    case 4: return ["[QuickEffectRack1_" + ch + "]", "super1"];
    default: return [ch, "pregain"];
    }
};
Qew.KNOBS = 6;

Qew.deckOf = function(status) {
    var d = status & 0x0F;
    return d < 2 ? d : -1;
};

// crossfader: 64 is exactly the middle
Qew.toXfade = function(v) { return v <= 64 ? v / 128 : 0.5 + (v - 64) / 126; };
Qew.fromXfade = function(p) {
    var v = p <= 0.5 ? p * 128 : 64 + (p - 0.5) * 126;
    return Math.max(0, Math.min(127, Math.round(v)));
};

Qew.connections = [];

// What the PSP holds down right now ("group|key" -> true): a nudge, CUE, hotcues.
// If its heartbeat (P_ALIVE every 0.25 s) stops for 1.5 s, the cable is gone or
// the PSP went to sleep: let go of all of it, so no deck stays nudged or cueing.
Qew.ALIVE = 0x7E;
Qew.held = {};
Qew.lastAlive = 0;

// the deck's speed, 1 = its own tempo. openDJ has no rate_ratio: there it's
// 1 + rate x rateRange x sign(rate_dir), as its engine works it out
Qew.ratio = function(ch) {
    if (!Qew.OPENDJ) return engine.getValue(ch, "rate_ratio");
    var dir = engine.getValue(ch, "rate_dir") < 0 ? -1 : 1;
    return 1 + engine.getValue(ch, "rate") * engine.getValue(ch, "rateRange") * dir;
};

Qew.setRatio = function(ch, r) {
    if (!Qew.OPENDJ) {
        engine.setValue(ch, "rate_ratio", r);
        return;
    }
    var dir = engine.getValue(ch, "rate_dir") < 0 ? -1 : 1;
    var range = engine.getValue(ch, "rateRange") || 0.08;
    engine.setValue(ch, "rate", Math.max(-1, Math.min(1, (r - 1) / (range * dir))));
};

Qew.hold = function(group, key, value) {
    engine.setValue(group, key, value);
    if (value) Qew.held[group + "|" + key] = true;
    else delete Qew.held[group + "|" + key];
};

Qew.letGo = function() {
    // a hand left on a record
    for (var d = 0; d < 2; d++) {
        if (engine.isScratching(d + 1)) engine.scratchDisable(d + 1, true);
    }
    for (var gk in Qew.held) {
        var i = gk.indexOf("|");
        engine.setValue(gk.substring(0, i), gk.substring(i + 1), 0);
    }
    Qew.held = {};
};

Qew.watch = function() {
    if (Qew.lastAlive && Date.now() - Qew.lastAlive > 1500) {
        Qew.lastAlive = 0;
        Qew.letGo();
    }
};

Qew.alive = function(channel, control, value, status, group) {
    Qew.lastAlive = Date.now();
};

Qew.init = function(id, debugging) {
    var c = Qew.connections;
    for (var d = 0; d < 2; d++) {
        (function(d) {
            var ch = Qew.decks[d];
            var note = 0x90 | d, cc = 0xB0 | d;
            var light = function(key, number) {
                c.push(engine.makeConnection(ch, key, function(value) {
                    midi.sendShortMsg(note, number, value > 0 ? 127 : 0);
                }));
            };
            light("play_indicator", Qew.PLAY);
            light("cue_indicator", Qew.CUE);
            light("sync_enabled", Qew.SYNC);
            light("pfl", Qew.PFL);
            light("beat_active", Qew.BEAT);
            light("keylock", Qew.KEYLOCK);
            light("sync_leader", Qew.LEADER);
            for (var k = 0; k < Qew.KNOBS; k++) {
                (function(k) {
                    var gk = Qew.knob(d, k);
                    c.push(engine.makeConnection(gk[0], gk[1], function() {
                        var p = engine.getParameter(gk[0], gk[1]);
                        midi.sendShortMsg(cc, Qew.KNOB + k, Math.max(0, Math.min(127, Math.round(p * 127))));
                    }));
                })(k);
            }
            c.push(engine.makeConnection(ch, "vu_meter", function(value) {
                midi.sendShortMsg(cc, Qew.VU, Math.max(0, Math.min(127, Math.round(value * 127))));
            }));
            var send14 = function(hi, lo, v) {
                v = Math.max(0, Math.min(16383, Math.round(v)));
                midi.sendShortMsg(cc, hi, v >> 7);
                midi.sendShortMsg(cc, lo, v & 0x7F);
            };
            c.push(engine.makeConnection(ch, "bpm", function(value) {
                send14(Qew.BPM_HI, Qew.BPM_LO, value * 10);
            }));
            // the position changes every audio buffer: send it only when it moved
            // 8/16383 of the track (a 4-minute track: about every 0.1 s)
            var lastPos = -100;
            var posConn = engine.makeConnection(ch, "playposition", function(value) {
                var v = Math.round(Math.max(0, Math.min(1, value)) * 16383);
                if (Math.abs(v - lastPos) < 8 && v !== 0 && v !== 16383) return;
                lastPos = v;
                send14(Qew.POS_HI, Qew.POS_LO, v);
            });
            c.push({trigger: function() { lastPos = -100; posConn.trigger(); }});
            c.push(engine.makeConnection(ch, "duration", function(value) {
                send14(Qew.DUR_HI, Qew.DUR_LO, value);
            }));
            light("loop_enabled", Qew.LOOP);
            c.push(engine.makeConnection(ch, "beatloop_size", function(value) {
                send14(Qew.LOOP_HI, Qew.LOOP_LO, value * 32);
            }));
            c.push(engine.makeConnection(ch, "beatjump_size", function(value) {
                send14(Qew.JUMP_HI, Qew.JUMP_LO, value * 32);
            }));
            // hotcues: state, colour, and where they are (for the marks on the position bar)
            var hcPos = function(n) {
                var samples = engine.getValue(ch, "track_samples");
                var p = engine.getValue(ch, "hotcue_" + (n + 1) + "_position");
                var at = Qew.HC_POS + 2 * n;
                send14(at, at + 1, samples > 0 && p >= 0 ? p / samples * 16383 : 0);
            };
            for (var n = 0; n < Qew.HOTCUES; n++) {
                (function(n) {
                    var hc = "hotcue_" + (n + 1) + "_";
                    c.push(engine.makeConnection(ch, hc + "status", function(value) {
                        midi.sendShortMsg(note, Qew.HOTCUE + n, value >= 2 ? 127 : value >= 1 ? 64 : 0);
                    }));
                    if (!Qew.OPENDJ) c.push(engine.makeConnection(ch, hc + "color", function(value) {
                        var rgb = Math.max(0, value);
                        midi.sendShortMsg(cc, Qew.HC_COLOR + 4 * n, (rgb >> 17) & 0x7F);
                        midi.sendShortMsg(cc, Qew.HC_COLOR + 4 * n + 1, (rgb >> 9) & 0x7F);
                        midi.sendShortMsg(cc, Qew.HC_COLOR + 4 * n + 2, (rgb >> 1) & 0x7F);
                    }));
                    if (!Qew.OPENDJ) c.push(engine.makeConnection(ch, hc + "position", function() { hcPos(n); }));
                })(n);
            }
            // (openDJ: no track length in samples, so no marks)
            if (!Qew.OPENDJ) c.push(engine.makeConnection(ch, "track_samples", function() {
                for (var n = 0; n < Qew.HOTCUES; n++) hcPos(n);
            }));
            // tempo in 1/100 %, 8192 = no change (rate_ratio 1.0)
            var tempo = function() {
                send14(Qew.TEMPO_HI, Qew.TEMPO_LO, 8192 + (Qew.ratio(ch) - 1) * 10000);
            };
            if (!Qew.OPENDJ) {
                c.push(engine.makeConnection(ch, "rate_ratio", tempo));
            } else {
                c.push(engine.makeConnection(ch, "rate", tempo));
                c.push(engine.makeConnection(ch, "rateRange", tempo));
            }
        })(d);
    }
    for (var u = 0; u < Qew.FX.length; u++) {
        (function(u) {
            var fx = Qew.FX[u];
            for (var dk = 0; dk < 2; dk++) {
                (function(dk) {
                    c.push(engine.makeConnection(fx, "group_" + Qew.decks[dk] + "_enable", function(value) {
                        midi.sendShortMsg(0x90 | dk, Qew.FX_DECK + u, value > 0 ? 127 : 0);
                    }));
                })(dk);
            }
            for (var k = 0; k < 2; k++) {
                (function(k) {
                    c.push(engine.makeConnection(fx, Qew.FX_KEYS[k], function() {
                        var p = engine.getParameter(fx, Qew.FX_KEYS[k]);
                        midi.sendShortMsg(0xB0, Qew.FX_KNOB + 2 * u + k, Math.max(0, Math.min(127, Math.round(p * 127))));
                    }));
                })(k);
            }
            c.push(engine.makeConnection(fx, "enabled", function(value) {
                midi.sendShortMsg(0x90, Qew.FX_ON + u, value > 0 ? 127 : 0);
            }));
            // 0-based preset index, -1 for a chain that isn't a saved preset
            c.push(engine.makeConnection(fx, "loaded_chain_preset", function(value) {
                midi.sendShortMsg(0xB0, Qew.FX_PRESET + u, Math.max(0, Math.min(127, value + 1)));
            }));
            for (var sl = 0; sl < 3; sl++) {
                (function(sl) {
                    var slot = "[EffectRack1_EffectUnit" + (u + 1) + "_Effect" + (sl + 1) + "]";
                    var send = function() {
                        var v = !engine.getValue(slot, "loaded") ? 0 : engine.getValue(slot, "enabled") ? 127 : 64;
                        midi.sendShortMsg(0x90, Qew.FX_SLOT + 3 * u + sl, v);
                    };
                    c.push(engine.makeConnection(slot, "loaded", send));
                    c.push(engine.makeConnection(slot, "enabled", send));
                    c.push(engine.makeConnection(slot, "meta", function() {
                        var p = engine.getParameter(slot, "meta");
                        midi.sendShortMsg(0xB0, Qew.FX_EMETA + 3 * u + sl, Math.max(0, Math.min(127, Math.round(p * 127))));
                    }));
                })(sl);
            }
        })(u);
    }
    for (var m = 0; m < Qew.MASTER.length; m++) {
        (function(m) {
            c.push(engine.makeConnection("[Master]", Qew.MASTER[m], function() {
                var p = engine.getParameter("[Master]", Qew.MASTER[m]);
                midi.sendShortMsg(0xB0, Qew.MKNOB + m, Math.max(0, Math.min(127, Math.round(p * 127))));
            }));
        })(m);
    }
    c.push(engine.makeConnection("[Library]", "focused_widget", function(value) {
        midi.sendShortMsg(0xB0, Qew.LIB_FOCUS, Math.max(0, Math.min(127, value)));
    }));
    c.push(engine.makeConnection("[PreviewDeck1]", Qew.OPENDJ ? "play" : "play_indicator", function(value) {
        midi.sendShortMsg(0x90, Qew.LIB_PREVIEW, value > 0 ? 127 : 0);
    }));
    c.push(engine.makeConnection("[Master]", "crossfader", function() {
        midi.sendShortMsg(0xB0, Qew.XFADE, Qew.fromXfade(engine.getParameter("[Master]", "crossfader")));
    }));
    Qew.sendAll();
    engine.beginTimer(500, Qew.watch);
};

Qew.sendAll = function() {
    for (var i = 0; i < Qew.connections.length; i++) {
        // makeConnection returns nothing for a control Mixxx doesn't have
        if (Qew.connections[i]) Qew.connections[i].trigger();
    }
};

Qew.shutdown = function() {
    Qew.letGo();
    for (var d = 0; d < 2; d++) {
        if (!Qew.OPENDJ) engine.setValue(Qew.decks[d], "wheel", 0);
        for (var n = Qew.PLAY; n <= Qew.PFL; n++) {
            midi.sendShortMsg(0x90 | d, n, 0);
        }
        midi.sendShortMsg(0xB0 | d, Qew.VU, 0);
    }
};

// the PSP just connected: tell it everything
Qew.hello = function(channel, control, value, status, group) {
    // a nudge left on when the cable was pulled
    Qew.letGo();
    for (var d = 0; d < 2; d++) if (!Qew.OPENDJ) engine.setValue(Qew.decks[d], "wheel", 0);
    Qew.lastAlive = Date.now();
    Qew.sendAll();
};

// play, cue, sync, PFL: note on = down, note off = up
Qew.button = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0) return;
    var ch = Qew.decks[d];
    var down = (status & 0xF0) === 0x90 && value > 0;
    switch (control) {
    case Qew.PLAY:
        if (down) script.toggleControl(ch, "play");
        break;
    case Qew.CUE:
        Qew.hold(ch, "cue_default", down ? 1 : 0);
        break;
    case Qew.SYNC:
        if (down) script.toggleControl(ch, "sync_enabled");
        break;
    case Qew.PFL:
        if (down) script.toggleControl(ch, "pfl");
        break;
    }
};

// turn a knob: 1..63 up, 65..127 down
Qew.turn = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    var k = control - Qew.KNOB;
    if (d < 0 || k < 0 || k >= Qew.KNOBS) return;
    var gk = Qew.knob(d, k);
    var steps = value < 64 ? value : value - 128;
    var p = engine.getParameter(gk[0], gk[1]) + steps * Qew.STEP;
    engine.setParameter(gk[0], gk[1], Math.max(0, Math.min(1, p)));
};

// SELECT + Left/Right: back to the default (EQ/filter middle, volume full)
Qew.reset = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    var k = control - Qew.KNOB;
    if (d < 0 || k < 0 || k >= Qew.KNOBS || value === 0) return;
    var gk = Qew.knob(d, k);
    engine.reset(gk[0], gk[1]);
};

Qew.xfade = function(channel, control, value, status, group) {
    engine.setParameter("[Master]", "crossfader", Qew.toXfade(value));
};

// the stick's up/down: 64 = let go, 0..63 slower, 65..127 faster.
// "wheel" adds to the rate while it's set and doesn't spring back, so the PSP
// sends 64 when the stick returns.
Qew.nudge = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0) return;
    var s = Math.max(-1, Math.min(1, (value - 64) / 63));
    if (Qew.OPENDJ) { /* no "wheel": its temporary rate buttons, small ones for a small push */
        var keys = ["rate_temp_down", "rate_temp_down_small", "rate_temp_up_small", "rate_temp_up"];
        var want = s <= -0.5 ? 0 : s < -0.05 ? 1 : s > 0.5 ? 3 : s > 0.05 ? 2 : -1;
        for (var i = 0; i < keys.length; i++) {
            var on = i === want ? 1 : 0;
            if (on || Qew.held[Qew.decks[d] + "|" + keys[i]]) Qew.hold(Qew.decks[d], keys[i], on);
        }
        return;
    }
    Qew.hold(Qew.decks[d], "wheel", (s < 0 ? -1 : 1) * s * s * Qew.NUDGE_MAX);
};

// Vinyl page: L / R held = hand on the record. Off: it spins back up (ramp).
Qew.touch = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0) return;
    if ((status & 0xF0) === 0x90 && value > 0) {
        engine.scratchEnable(d + 1, Qew.PLATTER_REV, 33 + 1 / 3, Qew.SCRATCH_ALPHA, Qew.SCRATCH_BETA, true);
    } else if (engine.isScratching(d + 1)) {
        engine.scratchDisable(d + 1, true);
    }
};

// the stick turned round: 1..63 forward, 65..127 back, in 1/PLATTER_REV of a turn
Qew.platter = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0) return;
    var ticks = value < 64 ? value : value - 128;
    if (engine.isScratching(d + 1)) engine.scratchTick(d + 1, ticks);
    else engine.setValue(Qew.decks[d], "jog", ticks * Qew.JOG);
};

// hotcue n: held down = playing from it (or previewing it while paused);
// pressing where there is none sets one. SELECT + button deletes it.
Qew.hotcue = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    var n = control - Qew.HOTCUE;
    if (d < 0 || n < 0 || n >= Qew.HOTCUES) return;
    var down = (status & 0xF0) === 0x90 && value > 0;
    Qew.hold(Qew.decks[d], "hotcue_" + (n + 1) + "_activate", down ? 1 : 0);
};

Qew.hotcueClear = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    var n = control - Qew.HOTCUE_CLR;
    if (d < 0 || n < 0 || n >= Qew.HOTCUES || value === 0) return;
    engine.setValue(Qew.decks[d], "hotcue_" + (n + 1) + "_clear", 1);
};

// the D-pad on the Performance page
Qew.loop = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0 || value === 0) return;
    var ch = Qew.decks[d];
    if (control === Qew.LOOP) {
        // on: a loop of beatloop_size beats from here; off: leave the loop
        if (engine.getValue(ch, "loop_enabled")) script.triggerControl(ch, "reloop_toggle");
        else script.triggerControl(ch, "beatloop_activate");
        return;
    }
    var key = {};
    key[Qew.RELOOP] = "reloop_toggle";
    key[Qew.LOOP_DBL] = "loop_double";
    key[Qew.LOOP_HALF] = "loop_halve";
    key[Qew.JUMP_BACK] = "beatjump_backward";
    key[Qew.JUMP_FWD] = "beatjump_forward";
    if (key[control]) script.triggerControl(ch, key[control]);
};

// the Library page. Track names can't be read by scripts, so the PSP shows
// only where the focus is: browse with Mixxx's window in view.
Qew.library = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0 || value === 0) return;
    var ch = Qew.decks[d];
    if (Qew.OPENDJ && (control === Qew.LIB_SIDEBAR || control === Qew.LIB_BACK)) {
        // openDJ only reports focused_widget, writing it moves nothing. Its own
        // steps: back = tracks -> folders, closes an open folder, else -> the rail
        script.triggerControl("[Library]", "MoveFocusBackward");
        return;
    }
    if (Qew.OPENDJ && control === Qew.LIB_TRACKS) {
        // a step right, as the -> key: rail -> folders -> into the folder / its tracks
        engine.setValue("[Library]", "MoveFocus", 1);
        return;
    }
    switch (control) {
    case Qew.LIB_SIDEBAR:
        engine.setValue("[Library]", "focused_widget", Qew.FOCUS_SIDEBAR);
        break;
    case Qew.LIB_TRACKS:
        engine.setValue("[Library]", "focused_widget", Qew.FOCUS_TRACKS);
        break;
    case Qew.LIB_OK:
        // tracks: load to this deck (Mixxx won't replace a playing track unless
        // its preferences allow it); sidebar: open the folder or go to its tracks
        if (engine.getValue("[Library]", "focused_widget") === Qew.FOCUS_TRACKS) {
            script.triggerControl(ch, "LoadSelectedTrack");
        } else {
            script.triggerControl("[Library]", "GoToItem");
        }
        break;
    case Qew.LIB_BACK:
        engine.setValue("[Library]", "focused_widget", Qew.FOCUS_SIDEBAR);
        break;
    case Qew.LIB_PREVIEW:
        if (engine.getValue("[PreviewDeck1]", "play")) {
            engine.setValue("[PreviewDeck1]", "play", 0);
        } else if (!Qew.OPENDJ) { /* (openDJ can't load the preview deck from a mapping) */
            script.triggerControl("[PreviewDeck1]", "LoadSelectedTrackAndPlay");
        }
        break;
    case Qew.EJECT:
        script.triggerControl(ch, "eject");
        break;
    }
};

// up/down in the library: 1..63 down that many rows, 65..127 up
Qew.libraryMove = function(channel, control, value, status, group) {
    engine.setValue("[Library]", "MoveVertical", value < 64 ? value : value - 128);
};

// SELECT + stick up/down: a lasting tempo change, in 1/100 % steps
// (1..63 faster, 65..127 slower), kept inside the deck's tempo range
Qew.tempoMove = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0) return;
    var ch = Qew.decks[d];
    var steps = value < 64 ? value : value - 128;
    var range = engine.getValue(ch, "rateRange");
    var r = Qew.ratio(ch) + steps / 10000;
    Qew.setRatio(ch, Math.max(1 - range, Math.min(1 + range, r)));
};

// SELECT + START: tempo to 0 %; SELECT + triangle / circle (Mixer page): sync leader, key lock
Qew.deckToggle = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    if (d < 0 || value === 0) return;
    var ch = Qew.decks[d];
    if (control === Qew.TEMPO_ZERO) {
        if (Qew.OPENDJ) script.triggerControl(ch, "rate_set_zero");
        else engine.setValue(ch, "rate_ratio", 1);
    } else if (control === Qew.KEYLOCK) {
        script.toggleControl(ch, "keylock");
    } else if (control === Qew.LEADER) {
        // 1 = leader (2.5 makes it the soft leader and turns sync on), 0 = follow again
        engine.setValue(ch, "sync_leader", engine.getValue(ch, "sync_leader") > 0 ? 0 : 1);
    }
};

// master knobs: turn (CC, relative) and reset (note)
Qew.masterTurn = function(channel, control, value, status, group) {
    var key = Qew.MASTER[control - Qew.MKNOB];
    if (!key) return;
    var steps = value < 64 ? value : value - 128;
    var p = engine.getParameter("[Master]", key) + steps * Qew.STEP;
    engine.setParameter("[Master]", key, Math.max(0, Math.min(1, p)));
};

Qew.masterReset = function(channel, control, value, status, group) {
    var key = Qew.MASTER[control - Qew.MKNOB];
    if (key && value > 0) engine.reset("[Master]", key);
};

// the FX page
Qew.fxDeck = function(channel, control, value, status, group) {
    var d = Qew.deckOf(status);
    var fx = Qew.FX[control - Qew.FX_DECK];
    if (d < 0 || !fx || value === 0) return;
    script.toggleControl(fx, "group_" + Qew.decks[d] + "_enable");
};

Qew.fxTurn = function(channel, control, value, status, group) {
    var n = control - Qew.FX_KNOB, fx = Qew.FX[n >> 1];
    if (n < 0 || !fx) return;
    var key = Qew.FX_KEYS[n & 1];
    var steps = value < 64 ? value : value - 128;
    var p = engine.getParameter(fx, key) + steps * Qew.STEP;
    engine.setParameter(fx, key, Math.max(0, Math.min(1, p)));
};

Qew.fxReset = function(channel, control, value, status, group) {
    var n = control - Qew.FX_KNOB, fx = Qew.FX[n >> 1];
    if (n >= 0 && fx && value > 0) engine.reset(fx, Qew.FX_KEYS[n & 1]);
};

// unit on/off, next / previous chain preset
Qew.fxUnit = function(channel, control, value, status, group) {
    if (value === 0) return;
    if (control >= Qew.FX_PREV) script.triggerControl(Qew.FX[control - Qew.FX_PREV], "prev_chain_preset");
    else if (control >= Qew.FX_NEXT) script.triggerControl(Qew.FX[control - Qew.FX_NEXT], "next_chain_preset");
    else script.toggleControl(Qew.FX[control - Qew.FX_ON], "enabled");
};

// one effect in a unit: X turns it on/off, Left/Right loads the next / previous one there
Qew.fxSlot = function(n) {
    return "[EffectRack1_EffectUnit" + (Math.floor(n / 3) + 1) + "_Effect" + (n % 3 + 1) + "]";
};

Qew.fxEffect = function(channel, control, value, status, group) {
    var n = control - Qew.FX_EFF;
    if (n < 0 || n >= 6 || value === 0) return;
    script.toggleControl(Qew.fxSlot(n), "enabled");
};

Qew.fxChoose = function(channel, control, value, status, group) {
    var n = control - Qew.FX_CHOOSE;
    if (n < 0 || n >= 6) return;
    script.triggerControl(Qew.fxSlot(n), value < 64 ? "next_effect" : "prev_effect");
};

// an effect's own knob (the one next to its power button in Mixxx)
Qew.fxMeta = function(channel, control, value, status, group) {
    var n = control - Qew.FX_EMETA;
    if (n < 0 || n >= 6) return;
    var slot = Qew.fxSlot(n);
    var steps = value < 64 ? value : value - 128;
    var p = engine.getParameter(slot, "meta") + steps * Qew.STEP;
    engine.setParameter(slot, "meta", Math.max(0, Math.min(1, p)));
};

Qew.fxMetaReset = function(channel, control, value, status, group) {
    var n = control - Qew.FX_ERESET;
    if (n < 0 || n >= 6 || value === 0) return;
    engine.reset(Qew.fxSlot(n), "meta");
};
