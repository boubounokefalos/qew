/* Qew - Player mode: two decks of MP3s from the Memory Stick, mixed on the PSP.
 *
 * The engine takes the same messages (src/proto.h) the PSP sends Mixxx in
 * Controller mode, and answers with the same feedback, so the pages don't care
 * which one is behind them. */
#ifndef ENGINE_H
#define ENGINE_H

/* loads the PSP's MP3 decoder and starts the sound; 0 = running. bpm_file: the
 * beat grid cache (bpm.h) */
int engine_start(const char *bpm_file, char *err, int errn);
void engine_stop(void);

/* a message as midi() would send it to Mixxx */
void engine_midi(unsigned status, unsigned d1, unsigned d2);
/* hands every changed piece of state to fb, packed like the USB driver's
 * messages: status << 8 | d1 << 16 | d2 << 24 */
void engine_feedback(void (*fb)(unsigned v));

/* opens a track on deck d (0 A, 1 B) in the background; path NULL = eject */
void engine_load(int d, const char *path);
/* the deck's track name ("" = none), its state */
const char *engine_title(int d);
enum { ENG_EMPTY, ENG_LOADING, ENG_READY, ENG_FAILED, ENG_ANALYSING };
int engine_state(int d);
/* the sound thread's time over the last second, in % of the sound's playing
 * time: the mixing itself (the CPU), waiting for the decoder, reading the stick;
 * and the busiest single block (all three) */
void engine_cpu(int *mix, int *dec, int *read, int *peak);
/* Automix (like Mixxx's Auto DJ): plays paths[0], then each next one mixed in
 * on the beat (shuffled after the first). n 0: off. Loading a track, the
 * crossfader, play, cue, a hotcue or a jump by hand also turn it off. */
void engine_automix(const char *const *paths, int n, int shuffle);
int engine_automix_on(void);
const char *engine_automix_text(void); /* NULL when off */
/* the FX page: unit u's (0, 1) effect s (0..2), its name or (brief) 4 letters */
const char *engine_fx_name(int u, int s, int brief);
/* call once a frame: with a debug/ folder in dir (ends in /), logs sync to it */
void engine_log(const char *dir);

#endif
