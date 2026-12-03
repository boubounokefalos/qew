/* Qew's MIDI messages. mixxx/Qew-scripts.js uses the same numbers: change both.
 *
 * Deck channel: 0 = deck A ([Channel1]), 1 = deck B ([Channel2]).
 *
 * PSP -> Mixxx
 *   note on/off, deck channel, P_PLAY..P_PFL   button down (127) / up (note off)
 *   CC, deck channel, P_NUDGE                  nudge (pitch bend), absolute: 64 = none, 0 slowest, 127 fastest
 *   CC, deck channel, P_TEMPO_MOVE             lasting tempo change in 1/100 %, relative like P_KNOB
 *   note on, deck channel, P_TEMPO_ZERO        tempo back to 0 %
 *   note on/off, deck channel, P_TOUCH         hand on / off the record (Vinyl page: L / R held):
 *                                              on = scratch, off = let it spin back up
 *   CC, deck channel, P_PLATTER                the record turned, relative like P_KNOB, in
 *                                              1/P_PLATTER_REV of a turn: scratch while touched,
 *                                              jog (bend while playing, seek while paused) if not
 *   note on, deck channel, P_KEYLOCK, P_LEADER key lock on/off, sync leader on/off
 *   note on/off, deck channel, P_HOTCUE + n    hotcue n (0..3) down / up (sets it if there is none)
 *   note on, deck channel, P_HOTCUE_CLR + n    delete hotcue n
 *   note on, deck channel, P_LOOP..P_JUMP_FWD  loop on/off, reloop, loop x2, loop /2, beat jump back/forward
 *   note on, deck channel, P_LIB_SIDEBAR..P_EJECT  library: focus the sidebar / the track list,
 *                                              OK (sidebar: open; tracks: load to this deck),
 *                                              back to the sidebar, preview on/off, eject this deck
 *   CC, channel 0, P_LIB_MOVE                  move the library selection, relative like P_KNOB
 *   CC, deck channel, P_KNOB + k               turn knob k: 1..63 = +n steps, 65..127 = -(128 - v)
 *   note on, deck channel, P_KNOB + k          reset knob k to its default
 *   CC, channel 0, P_XFADE                     crossfader, absolute 0..127
 *   CC, channel 0, P_MKNOB + m                 turn master knob m (M_CUEMIX..M_MAIN), relative like P_KNOB
 *   note on, channel 0, P_MKNOB + m            reset master knob m
 *   note on, deck channel, P_FX_DECK + u       effect unit u (0, 1) on/off for this deck
 *   CC, channel 0, P_FX_KNOB + 2u + k          turn unit u's knob k (FXK_MIX, FXK_META), relative like P_KNOB
 *   note on, channel 0, P_FX_KNOB + 2u + k     reset it
 *   note on, channel 0, P_FX_ON + u            unit u on/off (as a whole)
 *   note on, channel 0, P_FX_EFF + 3u + s      unit u's effect s (0..2) on/off
 *   CC, channel 0, P_FX_CHOOSE + 3u + s        load the next (1) / previous (127) effect there
 *   CC, channel 0, P_FX_EMETA + 3u + s         turn that effect's own knob (meta), relative like P_KNOB
 *   note on, channel 0, P_FX_ERESET + 3u + s   reset that knob
 *   note on, channel 0, P_FX_NEXT + u, P_FX_PREV + u   unit u's next / previous chain preset
 *   CC, channel 0, P_HELLO, 1                  just connected: send everything (feedback below);
 *                                              sent again every 2 s until Mixxx answers
 *   CC, channel 0, P_ALIVE, 1                  every 0.25 s while connected: if these stop for
 *                                              1.5 s, the script lets go of what the PSP held
 *
 * Mixxx -> PSP (feedback)
 *   note on, deck channel, P_PLAY..P_LEADER    lit (127) or not (0): play, cue, sync, PFL, beat,
 *                                              key lock, sync leader
 *   CC, deck channel, P_KNOB + k               knob k's position, 0..127
 *   CC, deck channel, P_VU                     level, 0..127
 *   CC, deck channel, P_BPM_HI then P_BPM_LO   BPM x 10 as 14 bits (the screen updates on LO)
 *   CC, deck channel, P_POS_HI then P_POS_LO   play position 0..16383 (start..end of the track)
 *   CC, deck channel, P_DUR_HI then P_DUR_LO   track length in seconds, 14 bits (0 = no track)
 *   CC, deck channel, P_TEMPO_HI then _LO      tempo in 1/100 %, 14 bits, 8192 = 0 % (8317 = +1.25 %)
 *   note on, deck channel, P_HOTCUE + n        hotcue n: 0 none, 64 set, 127 playing from it
 *   CC, deck channel, P_HC_COLOR + 4n + 0..2   hotcue n's colour: red, green, blue, each >> 1 (drawn on blue)
 *   CC, deck channel, P_HC_POS + 2n, + 2n + 1  hotcue n's place in the track, 14 bits like P_POS
 *   note on, deck channel, P_LOOP              lit (127) while a loop is on
 *   CC, deck channel, P_LOOP_HI then _LO       loop length in beats x 32, 14 bits (128 = 4 beats)
 *   CC, deck channel, P_JUMP_HI then _LO       beat jump length in beats x 32, 14 bits
 *   CC, channel 0, P_LIB_FOCUS                 library focus: Mixxx's focused_widget (2 sidebar, 3 tracks)
 *   note on, channel 0, P_LIB_PREVIEW          lit while the preview deck plays
 *   CC, channel 0, P_XFADE                     crossfader, 0..127
 *   CC, channel 0, P_MKNOB + m                 master knob m's position, 0..127
 *   note on, deck channel, P_FX_DECK + u       lit while unit u is on for this deck
 *   CC, channel 0, P_FX_KNOB + 2u + k          unit u's knob k, 0..127
 *   note on, channel 0, P_FX_ON + u            lit while unit u is on
 *   CC, channel 0, P_FX_PRESET + u             unit u's chain preset, 1.. (0 = not a saved preset)
 *   note on, channel 0, P_FX_SLOT + 3u + s     unit u's effect s (0..2): 0 empty, 64 loaded, 127 on
 *   CC, channel 0, P_FX_EMETA + 3u + s         that effect's own knob, 0..127
 *
 * Channel 0 is also deck A, so channel-0-only numbers must not be deck numbers. */
#ifndef PROTO_H
#define PROTO_H

#define P_PLAY 0x01
#define P_CUE 0x02
#define P_SYNC 0x03
#define P_PFL 0x04
#define P_BEAT 0x05 /* feedback only */
#define P_KEYLOCK 0x06
#define P_LEADER 0x07

#define P_HOTCUE 0x08     /* + 0..3 */
#define P_HOTCUE_CLR 0x0C /* + 0..3 */
#define P_FX_DECK 0x18    /* + unit */

#define P_KNOB 0x10 /* + K_VOL .. K_GAIN */
enum { K_VOL, K_HIGH, K_MID, K_LOW, K_FILTER, K_GAIN, K_COUNT };

#define P_XFADE 0x20
#define P_NUDGE 0x21
#define P_LIB_MOVE 0x22
#define P_TEMPO_MOVE 0x23
#define P_PLATTER 0x24
#define P_PLATTER_REV 256 /* ticks in one turn of the record (33 1/3 rpm) */
#define P_MKNOB 0x28 /* + M_CUEMIX .. M_MAIN */
enum { M_CUEMIX, M_PHONES, M_MAIN, M_COUNT };
#define P_FX_KNOB 0x2C   /* + 2 unit + FXK_* */
enum { FXK_MIX, FXK_META };
#define P_FX_ON 0x31     /* note, + unit */
#define P_FX_PRESET 0x31 /* CC, + unit */
#define P_FX_SLOT 0x33   /* note, + 3 unit + slot */
#define P_FX_CHOOSE 0x33 /* CC, + 3 unit + slot */
#define P_FX_EFF 0x40    /* note, + 3 unit + slot */
#define P_FX_EMETA 0x39  /* CC, + 3 unit + slot */
#define P_FX_ERESET 0x46 /* note, + 3 unit + slot */
#define P_FX_NEXT 0x39   /* + unit */
#define P_FX_PREV 0x3B   /* + unit */
#define P_VU 0x30
#define P_BPM_HI 0x40
#define P_BPM_LO 0x41
#define P_POS_HI 0x42
#define P_POS_LO 0x43
#define P_DUR_HI 0x44
#define P_DUR_LO 0x45
#define P_TEMPO_HI 0x46
#define P_TEMPO_LO 0x47
#define P_LOOP_HI 0x48
#define P_LOOP_LO 0x49
#define P_JUMP_HI 0x4A
#define P_JUMP_LO 0x4B
#define P_LIB_FOCUS 0x4C

#define P_LOOP 0x50
#define P_RELOOP 0x51
#define P_LOOP_DBL 0x52
#define P_LOOP_HALF 0x53
#define P_JUMP_BACK 0x54
#define P_JUMP_FWD 0x55

#define P_LIB_SIDEBAR 0x58
#define P_LIB_TRACKS 0x59
#define P_LIB_OK 0x5A
#define P_LIB_BACK 0x5B
#define P_LIB_PREVIEW 0x5C
#define P_EJECT 0x5D
#define P_TEMPO_ZERO 0x5E
#define P_TOUCH 0x5F

#define P_HC_COLOR 0x60 /* + 4n + 0..2 */
#define P_HC_POS 0x70   /* + 2n (high), + 2n + 1 (low) */
#define P_ALIVE 0x7E
#define P_HELLO 0x7F

#endif
