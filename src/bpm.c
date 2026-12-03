/* Qew - a track's tempo and beats (see bpm.h).
 *
 * The analysis: BPM_WINDOWS parts of the track (so one breakdown without drums
 * can't decide it), each an onset curve, 1 value per 128 frames: how much the
 * energy rose in the lows (kick drums, below ~150 Hz), twice, and in the highs
 * (hats, claps). Then a fold: for each tempo, each part's curve folded onto one
 * beat; the real tempo stacks its kicks in one place, a wrong one smears them.
 * One octave (87.5 .. 175) is searched in 0.1 steps; the best few peaks again
 * in 0.01 steps. A preference for ~125 BPM settles 4/3 of the real tempo (busy
 * hats in threes fold nearly as well). Then, for CBR, one grid over all the
 * parts pins it down in 0.002 steps; near a whole number (most dance music) it
 * is that number. Checked on a PC against full-track folds: 73 of 75 tracks
 * right (the old comb + autocorrelation got ~50). */
#include <pspkernel.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "bpm.h"

#define HOP 128
#define ON_MAX 4700 /* onsets per part: BPM_SECONDS at up to 48 kHz, and some */
#define FOLD_LO 87.5f   /* the octave searched: 87.5 .. 175 BPM */
#ifndef VBR_SNAP
#define VBR_SNAP 0.85f /* VBR: a whole number when it folds this well (no grid across parts to pin it down) */
#endif
#ifndef CANDS
#define CANDS 8         /* coarse peaks looked at closer */
#endif
#ifndef PRIOR_OCT
#define PRIOR_OCT 0.4f  /* the prior: halves 0.47 octave from 125 */
#endif

/* --------------------------------------------------------------- the tag */

static int syncsafe(const unsigned char *p) { return (p[0] & 0x7F) << 21 | (p[1] & 0x7F) << 14 | (p[2] & 0x7F) << 7 | (p[3] & 0x7F); }

static float parse_bpm(const unsigned char *t, int n)
{
    char s[16];
    int o = 0;
    for (int i = 0; i < n && o < 15; i++) /* any encoding: the digits and a point */
        if ((t[i] >= '0' && t[i] <= '9') || t[i] == '.' || t[i] == ',') s[o++] = t[i] == ',' ? '.' : (char)t[i];
    s[o] = 0;
    float v = 0;
    sscanf(s, "%f", &v);
    return v >= 40 && v <= 300 ? v : 0;
}

float bpm_tag(SceUID fd)
{
    unsigned char h[10];
    sceIoLseek32(fd, 0, PSP_SEEK_SET);
    if (sceIoRead(fd, h, 10) != 10 || memcmp(h, "ID3", 3)) return 0;
    int ver = h[3], end = 10 + syncsafe(h + 6);
    int at = 10;
    if (ver >= 3 && (h[5] & 0x40)) { /* an extended header */
        unsigned char e[4];
        if (sceIoRead(fd, e, 4) != 4) return 0;
        at += ver == 4 ? syncsafe(e) : (e[0] << 24 | e[1] << 16 | e[2] << 8 | e[3]) + 4;
    }
    for (int guard = 0; guard < 200 && at + 10 <= end; guard++) {
        unsigned char f[10];
        sceIoLseek32(fd, at, PSP_SEEK_SET);
        if (sceIoRead(fd, f, 10) != 10 || !f[0]) return 0;
        int hl = ver == 2 ? 6 : 10, size;
        if (ver == 2) size = f[3] << 16 | f[4] << 8 | f[5];
        else if (ver == 4) size = syncsafe(f + 4);
        else size = f[4] << 24 | f[5] << 16 | f[6] << 8 | f[7];
        if (size <= 0 || at + hl + size > end) return 0;
        if ((ver == 2 && !memcmp(f, "TBP", 3)) || (ver > 2 && !memcmp(f, "TBPM", 4))) {
            unsigned char t[32];
            int n = size < 32 ? size : 32;
            sceIoLseek32(fd, at + hl, PSP_SEEK_SET);
            if (sceIoRead(fd, t, n) != n) return 0;
            return parse_bpm(t + 1, n - 1); /* after the encoding byte */
        }
        at += hl + size;
    }
    return 0;
}

/* ----------------------------------------------------------- the analysis */

static char s_cache_file[300];
static float s_onw[BPM_WINDOWS][ON_MAX];
static int s_nw[BPM_WINDOWS];
static double s_startw[BPM_WINDOWS];
static int s_nwin, s_rate;
/* the part being fed */
static float *s_on;
static int s_n, s_hop_at;
static float s_a, s_lp, s_xp, s_el, s_eh, s_pl, s_ph;

static int s_exact;

void bpm_begin(int rate, int exact)
{
    s_exact = exact;
    s_nwin = 0;
    s_rate = rate;
    s_a = 1 - expf(-2 * (float)M_PI * 150 / rate);
    s_on = NULL;
}

static void close_window(void)
{
    if (s_on) s_nw[s_nwin - 1] = s_n;
}

void bpm_window(double start)
{
    close_window();
    if (s_nwin >= BPM_WINDOWS) { s_on = NULL; return; }
    s_startw[s_nwin] = start;
    s_on = s_onw[s_nwin++];
    s_n = s_hop_at = 0;
    s_lp = s_xp = s_el = s_eh = 0;
    s_pl = s_ph = -1;
}

int bpm_frames_wanted(void)
{
    if (!s_on) return 0;
    int want = BPM_SECONDS * s_rate / HOP;
    if (want > ON_MAX) want = ON_MAX;
    return s_n >= want ? 0 : (want - s_n) * HOP;
}

void bpm_feed(const int16_t *st, int n)
{
    for (int i = 0; s_on && i < n && s_n < ON_MAX; i++) {
        float x = (st[i * 2] + st[i * 2 + 1]) * (0.5f / 32768);
        s_lp += s_a * (x - s_lp);
        float h = x - s_xp;
        s_xp = x;
        s_el += s_lp * s_lp;
        s_eh += h * h;
        if (++s_hop_at == HOP) {
            float l = log1pf(s_el * 100), f = log1pf(s_eh * 100);
            s_on[s_n++] = s_pl < 0 ? 0 : 2 * fmaxf(0, l - s_pl) + fmaxf(0, f - s_ph);
            s_pl = l;
            s_ph = f;
            s_el = s_eh = 0;
            s_hop_at = 0;
        }
    }
}

static inline float on_at(const float *on, float t)
{
    int i = (int)t;
    float fr = t - i;
    return on[i] + (on[i + 1] - on[i]) * fr;
}

/* how peaked part w's onsets are folded onto one beat at this tempo: the
 * busiest of FOLD_BINS phase bins over their average. The real tempo stacks
 * its kicks in one bin; a tempo a little off smears them over several. */
#define FOLD_BINS 48
static float fold1(int w, float bpm)
{
    const float *on = s_onw[w];
    int n = s_nw[w], bins = FOLD_BINS;
    float P = 60.0f * s_rate / HOP / bpm, h[FOLD_BINS] = {0}, sum = 0, mx = 0;
    float k = bins / P, t = 0;
    for (int i = 0; i < n; i++, t += 1) {
        if (t >= P) t -= P;
        int b = (int)(t * k);
        h[b < bins ? b : bins - 1] += on[i];
        sum += on[i];
    }
    for (int b = 0; b < bins; b++) if (h[b] > mx) mx = h[b];
    return sum > 0 ? mx * bins / sum : 0;
}

/* a preference for ~125 BPM: 4/3 of the real tempo (busy hats in threes) folds
 * nearly as well, and lands at 160-175 */
static float prior(float bpm)
{
    float o = log2f(bpm / 125) / PRIOR_OCT;
    return expf(-0.5f * o * o);
}

/* all parts (each folded on its own: a VBR part's start is only near), with the prior */
static float fold(float bpm)
{
    float s = 0;
    for (int w = 0; w < s_nwin; w++) if (s_nw[w] > 1) s += fold1(w, bpm);
    return s * prior(bpm);
}

/* the best fold from lo to hi in steps of step */
static float fold_best(float lo, float hi, float step, float *score)
{
    float best = -1, found = lo;
    for (float b = lo; b <= hi; b += step) {
        float sc = fold(b);
        if (sc > best) best = sc, found = b;
    }
    *score = best;
    return found;
}

/* one grid over every part (CBR: their starts are exact): the average onset on
 * it, and its best first beat (track frames). Over the ~2 minutes from the
 * first part to the last, a tempo 0.01 BPM off misses by a few ms: that's the
 * precision. */
static float comb_all(float bpm, double *first)
{
    double P = (double)s_rate * 60 / bpm, best_f = 0;
    float best = -1;
    for (int pass = 0; pass < 2; pass++) {
        double from = pass ? best_f - HOP : 0, to = pass ? best_f + HOP : P, step = pass ? HOP / 8.0 : HOP;
        for (double f = from; f < to; f += step) {
            float sum = 0;
            int k = 0;
            for (int w = 0; w < s_nwin; w++) {
                double t0 = s_startw[w] + HOP / 2.0;
                int n = s_nw[w];
                for (double T = f + ceil((t0 - f) / P) * P;; T += P) {
                    double idx = (T - t0) / HOP;
                    if (idx >= n - 1) break;
                    sum += on_at(s_onw[w], (float)idx);
                    k++;
                }
            }
            if (k && sum / k > best) best = sum / k, best_f = f;
        }
    }
    *first = fmod(best_f + 10 * P, P);
    return best;
}

/* part w's best first beat for this tempo (track frames): its fold's busiest bin */
static double first_in(int w, float bpm)
{
    const float *on = s_onw[w];
    int n = s_nw[w];
    float P = 60.0f * s_rate / HOP / bpm, h[FOLD_BINS] = {0}, k = FOLD_BINS / P, t = 0;
    for (int i = 0; i < n; i++, t += 1) {
        if (t >= P) t -= P;
        int b = (int)(t * k);
        h[b < FOLD_BINS ? b : FOLD_BINS - 1] += on[i];
    }
    int mb = 0;
    for (int b = 1; b < FOLD_BINS; b++) if (h[b] > h[mb]) mb = b;
    double period = (double)s_rate * 60 / bpm;
    return fmod(s_startw[w] + ((mb + 0.5) / k) * HOP + HOP / 2, period);
}

/* with a debug/ folder next to the cache: each analysis's onsets saved there
 * (rate, parts, then each part's start, count and values), to look at on a PC */
static void dump(void)
{
    char p[340];
    snprintf(p, sizeof(p), "%s", s_cache_file);
    char *sl = strrchr(p, '/');
    if (!sl) return;
    static int n;
    snprintf(sl + 1, sizeof(p) - (sl + 1 - p), "debug/onsets-%d-%u.bin", n++, (unsigned)sceKernelGetSystemTimeLow());
    SceUID fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return; /* no debug folder: nothing */
    sceIoWrite(fd, &s_rate, 4);
    sceIoWrite(fd, &s_nwin, 4);
    for (int w = 0; w < s_nwin; w++) {
        sceIoWrite(fd, &s_startw[w], 8);
        sceIoWrite(fd, &s_nw[w], 4);
        sceIoWrite(fd, s_onw[w], s_nw[w] * 4);
    }
    sceIoClose(fd);
}

int bpm_finish(float tag, float *bpm, double *first)
{
    close_window();
    s_on = NULL;
    dump();
    float fps = (float)s_rate / HOP, sc;
    int total = 0;
    for (int w = 0; w < s_nwin; w++) total += s_nw[w];
    if (total < 6 * fps) return -1; /* too short */
    float found;
    if (tag > 0) {
        while (tag < BPM_MIN) tag *= 2;
        while (tag > BPM_MAX) tag /= 2;
        found = tag;
    } else {
        /* one octave (so no doubling or halving to tell apart) in 0.1 steps, then 0.01 */
        /* the peaks are narrow (a few hundredths of a BPM): the coarse steps can
         * land beside the real one, so its CANDS best local maxima each get looked at closer */
        float cand[CANDS], csc[CANDS], prev2 = 0, prev1 = 0;
        int nc = 0;
        for (float b = FOLD_LO; b <= 2 * FOLD_LO + 0.1f; b += 0.1f) {
            float f = fold(b);
            if (prev1 > prev2 && prev1 >= f) { /* b - 0.1 was a peak: keep it if it's among the best */
                int at = nc < CANDS ? nc++ : CANDS - 1;
                if (at == CANDS - 1 && nc == CANDS && prev1 <= csc[at]) at = -1;
                if (at >= 0) {
                    cand[at] = b - 0.1f, csc[at] = prev1;
                    for (; at > 0 && csc[at] > csc[at - 1]; at--) { /* sorted, best first */
                        float t = csc[at]; csc[at] = csc[at - 1]; csc[at - 1] = t;
                        t = cand[at]; cand[at] = cand[at - 1]; cand[at - 1] = t;
                    }
                }
            }
            prev2 = prev1, prev1 = f;
        }
        if (!nc) return -1;
        float best = -1;
        found = cand[0];
        for (int c = 0; c < nc; c++) {
            float b = fold_best(cand[c] - 0.1f, cand[c] + 0.1f, 0.01f, &sc);
            if (sc > best) best = sc, found = b;
        }
        if (best <= 0) return -1;
    }
    if (!s_exact) {
        /* VBR: where each part starts is only near, so no grid across them; a
         * whole number if it folds as well, the beat from the best part */
        float whole = roundf(found);
        if (fabsf(found - whole) < 0.15f && fold(whole) >= VBR_SNAP * fold(found)) found = whole;
        int bw = 0;
        float bs = -1;
        for (int w = 0; w < s_nwin; w++) {
            float f1 = s_nw[w] > 1 ? fold1(w, found) : 0;
            if (f1 > bs) bs = f1, bw = w;
        }
        *first = first_in(bw, found);
        *bpm = found;
        return 0;
    }
    /* pinned down with one grid over all the parts (a tag too: they're often rounded) */
    double f0;
    float best_all = comb_all(found, &f0), centre = found;
    *first = f0;
    for (float b = centre - 0.15f; b <= centre + 0.15f; b += 0.002f) {
        double f;
        float s2 = comb_all(b, &f);
        if (s2 > best_all) best_all = s2, found = b, *first = f;
    }
    /* a whole number when it's that close, or nearly as good (most dance music) */
    double fw;
    float whole = roundf(found);
    if (fabsf(found - whole) < 0.02f || (fabsf(found - whole) < 0.05f && comb_all(whole, &fw) >= 0.985f * best_all)) {
        found = whole;
        comb_all(whole, first);
    }
    *bpm = found;
    return 0;
}

/* --------------------------------------------------------------- the cache */

typedef struct { u32 hash, size; float bpm; double first; } Grid;
#define CACHE_MAX 2000
static Grid s_cache[CACHE_MAX];
static int s_cache_n;

static u32 fnv(const char *s)
{
    u32 h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

void bpm_cache_load(const char *file)
{
    snprintf(s_cache_file, sizeof(s_cache_file), "%s", file);
    s_cache_n = 0;
    SceUID fd = sceIoOpen(file, PSP_O_RDONLY, 0);
    if (fd < 0) return;
    static char buf[64 * 1024];
    int got = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (got <= 0) return;
    buf[got] = 0;
    for (char *line = buf; line && *line && s_cache_n < CACHE_MAX;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        unsigned size;
        float bpm;
        double first;
        int used = 0;
        /* size bpm first path */
        if (sscanf(line, "%u %f %lf %n", &size, &bpm, &first, &used) == 3 && used > 0 && bpm > 0) {
            Grid *g = &s_cache[s_cache_n++];
            g->hash = fnv(line + used);
            g->size = size;
            g->bpm = bpm;
            g->first = first;
        }
        line = nl ? nl + 1 : NULL;
    }
}

int bpm_cache_get(const char *path, u32 size, float *bpm, double *first)
{
    u32 h = fnv(path);
    for (int i = s_cache_n - 1; i >= 0; i--) /* the newest first */
        if (s_cache[i].hash == h && s_cache[i].size == size) {
            *bpm = s_cache[i].bpm;
            *first = s_cache[i].first;
            return 0;
        }
    return -1;
}

void bpm_cache_put(const char *path, u32 size, float bpm, double first)
{
    if (s_cache_n < CACHE_MAX) {
        Grid *g = &s_cache[s_cache_n++];
        g->hash = fnv(path);
        g->size = size;
        g->bpm = bpm;
        g->first = first;
    }
    if (!s_cache_file[0]) return;
    SceUID fd = sceIoOpen(s_cache_file, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd < 0) return;
    char line[400];
    int n = snprintf(line, sizeof(line), "%u %.2f %.1f %s\n", (unsigned)size, bpm, first, path);
    sceIoWrite(fd, line, n);
    sceIoClose(fd);
}
