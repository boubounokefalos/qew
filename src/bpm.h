/* Qew - Player mode: a track's tempo and where its beats are.
 *
 * The beat grid is constant: beat n is at first + n * rate * 60 / bpm (frames of
 * the track at its own rate). It comes from, in order: the cache (qew-tempo.txt
 * next to the EBOOT), or an analysis of three 12 s parts of the track (the
 * tempo from the ID3 TBPM tag if it has one, so only the beats are looked for). */
#ifndef BPM_H
#define BPM_H

#include <psptypes.h>
#include <pspiofilemgr.h>

#define BPM_WINDOWS 3      /* parts of the track analysed */
#define BPM_SECONDS 12     /* each */
#define BPM_MIN 70.0f      /* what it may find */
#define BPM_MAX 180.0f

/* the ID3v2 TBPM tag, 0 if none (fd: the open file) */
float bpm_tag(SceUID fd);

/* the analysis: begin (exact: the parts' starts are exact, CBR); for each part,
 * a window from `start` (track frames) fed with the decoded frames until it
 * wants no more; finish. 0 = found. */
void bpm_begin(int rate, int exact);
void bpm_window(double start);
void bpm_feed(const int16_t *stereo, int n);
int bpm_frames_wanted(void); /* how many more frames it would like (0 = enough) */
int bpm_finish(float tag, float *bpm, double *first);

/* the cache: a path and size to a grid */
void bpm_cache_load(const char *file);
int bpm_cache_get(const char *path, u32 size, float *bpm, double *first);
void bpm_cache_put(const char *path, u32 size, float bpm, double first);

#endif
