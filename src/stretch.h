/* Qew - Player mode's key lock: the tempo changes, the pitch doesn't (WSOLA, the
 * way SoundTouch does it, which Mixxx uses for its key lock by default).
 *
 * The deck still advances through the track at its speed, but what it plays is a
 * chain of 60 ms grains, each read at the normal pitch. Every grain starts where
 * the deck is in the track, give or take 12 ms: the place whose waveform best
 * continues the grain before (found by cross-correlation, coarse then fine), and
 * the first 8 ms of it are cross-faded into the old grain's continuation. So the
 * sound never gets more than a grain behind or ahead of the deck's position,
 * and on average it is on it: the beat grid and sync keep working as without.
 *
 * Header only: engine.c and the PC test both use it. */
#ifndef STRETCH_H
#define STRETCH_H

#include <math.h>
#include <stdint.h>

#define KL_SEQ 2646  /* a grain, output frames (60 ms) */
#define KL_OV 352    /* its cross-fade (8 ms) */
#define KL_WIN 529   /* where it may start: +-12 ms */
/* (engine.c keeps HIST frames behind the read position in the ring: enough for this) */
#define KL_OV_MAX 512

/* the ring as the sound thread sees it: frames lo .. w - 1 (ring indexes) are
 * there. Everything here is ring indexes plus a float fraction: the PSP's FPU
 * has no doubles (they're done in software, far too slow per frame). */
typedef struct {
    const int16_t *ring;
    int mask, w, lo;
} KlView;

/* a place in the ring: index + fraction (0..1) */
typedef struct {
    int i;
    float f;
} KlPos;

static inline void kl_step(KlPos *p, float by)
{
    p->f += by;
    int a = (int)p->f;
    p->i += a;
    p->f -= a;
}

/* the frame at p, 0 if it isn't in the ring */
static inline void kl_get(const KlView *v, KlPos p, float x[2])
{
    if (p.i < v->lo || p.i + 1 >= v->w) {
        x[0] = x[1] = 0;
        return;
    }
    const int16_t *a = v->ring + (p.i & v->mask) * 2, *b = v->ring + ((p.i + 1) & v->mask) * 2;
    x[0] = a[0] + (b[0] - a[0]) * p.f;
    x[1] = a[1] + (b[1] - a[1]) * p.f;
}

static inline float kl_mono(const KlView *v, int idx)
{
    const int16_t *a = v->ring + (idx & v->mask) * 2;
    return (float)(a[0] + a[1]);
}

/* where the next grain starts: near ring index `centre`, the best continuation of
 * the old grain, which would go on from `from`. rr: track frames per output frame
 * at the normal pitch (the track's rate / 44100) */
static inline KlPos kl_search(const KlView *v, KlPos from, int centre, float rr)
{
    static float ref[KL_OV_MAX], cand[2 * KL_WIN + 8 + KL_OV_MAX];
    KlPos out = {centre, from.f};
    int len = (int)(KL_OV * rr);
    if (len > KL_OV_MAX) len = KL_OV_MAX;
    if (len < 16) return out;
    int f0 = from.i;
    if (f0 < v->lo || f0 + len >= v->w) return out;
    /* the candidates: starts c0 .. c1, all of them in the ring */
    int c0 = centre - KL_WIN, c1 = centre + KL_WIN;
    if (c0 < v->lo) c0 = v->lo;
    if (c1 + len >= v->w) c1 = v->w - len - 1;
    if (c1 < c0) return out;
    for (int j = 0; j < len; j++) ref[j] = kl_mono(v, f0 + j);
    int n = c1 - c0 + len;
    for (int j = 0; j < n; j++) cand[j] = kl_mono(v, c0 + j);
    /* coarse: every 4th start, every 2nd frame; then the 7 starts around the best */
    int best = 0;
    float best_s = -1e30f;
    for (int o = 0; o <= c1 - c0; o += 4) {
        const float *p = cand + o;
        float cr = 0, nr = 1;
        for (int j = 0; j < len; j += 2) {
            cr += ref[j] * p[j];
            nr += p[j] * p[j];
        }
        float s = cr * fabsf(cr) / nr; /* corr / sqrt(energy), squared with its sign */
        if (s > best_s) best_s = s, best = o;
    }
    int lo = best - 3 < 0 ? 0 : best - 3, hi = best + 3 > c1 - c0 ? c1 - c0 : best + 3;
    best_s = -1e30f;
    int fine = best;
    for (int o = lo; o <= hi; o++) {
        const float *p = cand + o;
        float cr = 0, nr = 1;
        for (int j = 0; j < len; j++) {
            cr += ref[j] * p[j];
            nr += p[j] * p[j];
        }
        float s = cr * fabsf(cr) / nr;
        if (s > best_s) best_s = s, fine = o;
    }
    out.i = c0 + fine; /* with the old grain's fraction: the same between-frames phase */
    return out;
}

#endif
