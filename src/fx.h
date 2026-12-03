/* Qew - Player mode effects (the FX page), included by engine.c.
 *
 * Two units as in Mixxx: FX 1 and FX 2, each with three effect slots, a MIX
 * knob (dry / processed) and a META knob that moves all three effects' own
 * knobs together. A deck goes through a unit when that unit is on for it
 * (square / circle on the FX page); FX 1 first, then FX 2. Each deck has its
 * own copy of each unit's effect state, so both decks can share a unit.
 *
 * Every effect has one knob (its meta, 0..1). Beat-timed ones (echo, gate, the
 * sweeps) follow the deck's beat grid and tempo, 120 BPM without a grid.
 *
 * The UI thread changes the settings (fx_midi), the sound thread reads them and
 * keeps the state (fx_block). No doubles per frame (the PSP's FPU is single). */

enum { FX_NONE, FX_ECHO, FX_REVERB, FX_FLANGER, FX_PHASER, FX_FILTER, FX_CRUSH, FX_GATE, FX_TYPES };
static const char *const FX_NAME[FX_TYPES] = {"Empty", "Echo", "Reverb", "Flanger", "Phaser", "Filter", "Bitcrusher", "Trance gate"};
static const char *const FX_SHORT[FX_TYPES] = {"---", "ECHO", "VERB", "FLNG", "PHAS", "FILT", "CRSH", "GATE"};
static const float FX_DEFAULT[FX_TYPES] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.75f};

/* chain presets: triangle / SELECT + triangle walk them */
#define FX_PRESETS 4
static const unsigned char FX_PRESET[FX_PRESETS][3] = {
    {FX_ECHO, FX_REVERB, FX_FLANGER},
    {FX_FILTER, FX_PHASER, FX_CRUSH},
    {FX_GATE, FX_ECHO, FX_REVERB},
    {FX_FLANGER, FX_PHASER, FX_ECHO},
};

#define ECHO_MAX 24576 /* frames (0.56 s: half a beat down to 54 BPM) */
#define FLANGE_MAX 1024
static const int COMB_LEN[4] = {1116, 1188, 1277, 1356}, AP_LEN[2] = {556, 441};
#define VERB_SPREAD 23

typedef struct {
    float buf[ECHO_MAX * 2];
    int w;
    float d, lp[2];
} Echo;
typedef struct {
    float comb[2][4][1356 + VERB_SPREAD], ap[2][2][556 + VERB_SPREAD];
    int ci[2][4], ai[2][2];
    float damp[2][4];
} Verb;
typedef struct {
    float buf[FLANGE_MAX * 2];
    int w;
    float fb[2];
} Flange;
typedef struct {
    float x1[2][4], y1[2][4], last[2];
} Phase;
typedef struct {
    float b0, b1, b2, a1, a2, z1[2], z2[2], p;
    int mode;
} Filt;
typedef struct {
    float hold[2];
    int cnt;
} Crush;

/* one effect slot of one unit, for one deck */
typedef struct {
    int type, on; /* what's running (the sound thread's copy) */
    union { Echo echo; Verb verb; Flange fl; Phase ph; Filt filt; Crush cr; } s;
} FxSlot;

/* the settings (UI thread writes) */
static volatile int s_fx_type[2][3], s_fx_eon[2][3], s_fx_on[2] = {1, 1}, s_fx_deck[2][2], s_fx_preset[2];
static volatile float s_fx_emeta[2][3], s_fx_mix[2] = {1, 1}, s_fx_meta[2] = {0.5f, 0.5f};
/* the state: [unit][deck][slot] */
static FxSlot s_fx[2][2][3];
static float s_fx_dry[BLOCK_MAX * 2];

static void fx_preset(int u, int p)
{
    p = (p % FX_PRESETS + FX_PRESETS) % FX_PRESETS;
    for (int s = 0; s < 3; s++) {
        s_fx_type[u][s] = FX_PRESET[p][s];
        s_fx_emeta[u][s] = FX_DEFAULT[FX_PRESET[p][s]];
        s_fx_eon[u][s] = s == 0; /* the first one on: FX 1 on a deck is heard at once */
    }
    s_fx_preset[u] = p + 1;
}

static void fx_init(void)
{
    memset(s_fx, 0, sizeof(s_fx));
    fx_preset(0, 0);
    fx_preset(1, 1);
}

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

/* the settings from the FX page's messages (proto.h); 1 = it was one */
static int fx_midi(unsigned type, unsigned ch, unsigned d1, unsigned d2, int on)
{
    if (on && ch < 2 && d1 >= P_FX_DECK && d1 < P_FX_DECK + 2) {
        s_fx_deck[d1 - P_FX_DECK][ch] ^= 1;
        return 1;
    }
    if (ch) return 0;
    if (type == 0xB0) {
        if (d1 >= P_FX_KNOB && d1 < P_FX_KNOB + 4) {
            int u = (d1 - P_FX_KNOB) / 2;
            if ((d1 - P_FX_KNOB) & 1) s_fx_meta[u] = turn(s_fx_meta[u], d2);
            else s_fx_mix[u] = turn(s_fx_mix[u], d2);
            return 1;
        }
        if (d1 >= P_FX_CHOOSE && d1 < P_FX_CHOOSE + 6) { /* the next / previous effect there */
            int u = (d1 - P_FX_CHOOSE) / 3, s = (d1 - P_FX_CHOOSE) % 3;
            int t = (s_fx_type[u][s] + (d2 < 64 ? 1 : FX_TYPES - 1)) % FX_TYPES;
            s_fx_type[u][s] = t;
            s_fx_emeta[u][s] = FX_DEFAULT[t];
            s_fx_preset[u] = 0;
            return 1;
        }
        if (d1 >= P_FX_EMETA && d1 < P_FX_EMETA + 6) {
            int u = (d1 - P_FX_EMETA) / 3, s = (d1 - P_FX_EMETA) % 3;
            s_fx_emeta[u][s] = turn(s_fx_emeta[u][s], d2);
            return 1;
        }
        return 0;
    }
    if (!on) return 0;
    if (d1 >= P_FX_KNOB && d1 < P_FX_KNOB + 4) {
        int u = (d1 - P_FX_KNOB) / 2;
        if ((d1 - P_FX_KNOB) & 1) s_fx_meta[u] = 0.5f;
        else s_fx_mix[u] = 1;
        return 1;
    }
    if (d1 >= P_FX_ON && d1 < P_FX_ON + 2) { s_fx_on[d1 - P_FX_ON] ^= 1; return 1; }
    if (d1 >= P_FX_EFF && d1 < P_FX_EFF + 6) {
        int u = (d1 - P_FX_EFF) / 3, s = (d1 - P_FX_EFF) % 3;
        if (s_fx_type[u][s] != FX_NONE) s_fx_eon[u][s] ^= 1;
        return 1;
    }
    if (d1 >= P_FX_ERESET && d1 < P_FX_ERESET + 6) {
        int u = (d1 - P_FX_ERESET) / 3, s = (d1 - P_FX_ERESET) % 3;
        s_fx_emeta[u][s] = FX_DEFAULT[s_fx_type[u][s]];
        return 1;
    }
    if (d1 >= P_FX_NEXT && d1 < P_FX_NEXT + 2) {
        int u = d1 - P_FX_NEXT;
        fx_preset(u, s_fx_preset[u]); /* (preset n is index n - 1: the next one) */
        return 1;
    }
    if (d1 >= P_FX_PREV && d1 < P_FX_PREV + 2) {
        int u = d1 - P_FX_PREV;
        fx_preset(u, (s_fx_preset[u] ? s_fx_preset[u] : 1) - 2);
        return 1;
    }
    return 0;
}

static void fx_feedback(void)
{
    for (int u = 0; u < 2; u++) {
        for (int d = 0; d < 2; d++) put(d, 0, P_FX_DECK + u, s_fx_deck[u][d] ? 127 : 0);
        put(0, 1, P_FX_KNOB + 2 * u, (int)(s_fx_mix[u] * 127 + 0.5f));
        put(0, 1, P_FX_KNOB + 2 * u + 1, (int)(s_fx_meta[u] * 127 + 0.5f));
        put(0, 0, P_FX_ON + u, s_fx_on[u] ? 127 : 0);
        put(0, 1, P_FX_PRESET + u, s_fx_preset[u]);
        for (int s = 0; s < 3; s++) {
            int t = s_fx_type[u][s];
            put(0, 0, P_FX_SLOT + 3 * u + s, t == FX_NONE ? 0 : s_fx_eon[u][s] ? 127 : 64);
            put(0, 1, P_FX_EMETA + 3 * u + s, (int)(s_fx_emeta[u][s] * 127 + 0.5f));
        }
    }
}

/* for the page: unit u's effect s */
const char *engine_fx_name(int u, int s, int brief)
{
    if (u < 0 || u > 1 || s < 0 || s > 2) return "";
    int t = s_fx_type[u][s];
    return brief ? FX_SHORT[t] : FX_NAME[t];
}

/* ------------------------------------------------------------- the effects */

static void echo_run(Echo *e, float *x, int n, float p, float beat)
{
    float want = beat * 0.5f; /* half a beat, ping-pong */
    if (want > ECHO_MAX - 2) want = ECHO_MAX - 2;
    if (want < 64) want = 64;
    if (e->d <= 0) e->d = want;
    e->d += (want - e->d) * 0.2f; /* (a tempo change: no jump) */
    int d = (int)e->d, w = e->w;
    float send = 0.3f + 0.7f * p, fb = 0.2f + 0.55f * p, wet = 0.35f + 0.45f * p;
    float l0 = e->lp[0], l1 = e->lp[1];
    for (int j = 0; j < n; j++) {
        int r = w - d;
        if (r < 0) r += ECHO_MAX;
        float dl = e->buf[r * 2], dr = e->buf[r * 2 + 1];
        l0 += (dl - l0) * 0.45f; /* each repeat a little darker */
        l1 += (dr - l1) * 0.45f;
        float xl = x[j * 2], xr = x[j * 2 + 1];
        e->buf[w * 2] = (xl + xr) * 0.5f * send + l1 * fb; /* left takes the right's repeat */
        e->buf[w * 2 + 1] = l0 * fb;
        x[j * 2] = xl + dl * wet;
        x[j * 2 + 1] = xr + dr * wet;
        if (++w == ECHO_MAX) w = 0;
    }
    e->w = w;
    e->lp[0] = l0, e->lp[1] = l1;
}

static void verb_run(Verb *v, float *x, int n, float p)
{
    float room = 0.72f + 0.24f * p, wet = 0.12f + 0.5f * p, dmp = 0.3f;
    for (int j = 0; j < n; j++) {
        float in = (x[j * 2] + x[j * 2 + 1]) * 0.03f;
        for (int c = 0; c < 2; c++) {
            int sp = c ? VERB_SPREAD : 0;
            float o = 0;
            for (int m = 0; m < 4; m++) {
                int len = COMB_LEN[m] + sp, i = v->ci[c][m];
                float y = v->comb[c][m][i];
                v->damp[c][m] = y * (1 - dmp) + v->damp[c][m] * dmp;
                v->comb[c][m][i] = in + v->damp[c][m] * room;
                v->ci[c][m] = i + 1 == len ? 0 : i + 1;
                o += y;
            }
            for (int a = 0; a < 2; a++) {
                int len = AP_LEN[a] + sp, i = v->ai[c][a];
                float b = v->ap[c][a][i];
                v->ap[c][a][i] = o + b * 0.5f;
                o = b - o;
                v->ai[c][a] = i + 1 == len ? 0 : i + 1;
            }
            x[j * 2 + c] += o * wet;
        }
    }
}

/* a sine-ish LFO from a phase 0..1 (a parabola per half: cheap, smooth enough) */
static float lfo(float ph)
{
    ph -= (int)ph;
    float t = ph < 0.5f ? ph * 4 - 1 : 3 - ph * 4; /* triangle -1..1 */
    return t * (1.5f - 0.5f * t * t);              /* rounded at the ends */
}

static void flange_run(Flange *f, float *x, int n, float p, float ph, float dph)
{
    float depth = 0.25f + 0.75f * p, fbk = 0.15f + 0.55f * p;
    int w = f->w;
    for (int j = 0; j < n; j++) {
        float m = 0.5f + 0.5f * lfo(ph);
        ph += dph;
        float dly = 44 + depth * 300 * m; /* 1 .. 8 ms */
        int di = (int)dly;
        float fr = dly - di;
        for (int c = 0; c < 2; c++) {
            int r0 = (w - di) & (FLANGE_MAX - 1), r1 = (r0 - 1) & (FLANGE_MAX - 1);
            float d = f->buf[r0 * 2 + c] * (1 - fr) + f->buf[r1 * 2 + c] * fr;
            float in = x[j * 2 + c];
            f->buf[w * 2 + c] = in + d * fbk;
            x[j * 2 + c] = (in + d) * 0.7f;
        }
        w = (w + 1) & (FLANGE_MAX - 1);
    }
    f->w = w;
}

static void phase_run(Phase *s, float *x, int n, float p, float ph, float dph)
{
    float fbk = 0.15f + 0.35f * p, depth = 0.4f + 0.6f * p, a = 0;
    for (int j = 0; j < n; j++) {
        if (!(j & 31)) { /* the sweep's coefficient every 32 frames: 250 Hz .. 3.5 kHz */
            float m = 0.5f + 0.5f * lfo(ph + j * dph);
            float f = 250 * powf(14, m), t = tanf((float)M_PI * f / OUT_RATE);
            a = (t - 1) / (t + 1);
        }
        for (int c = 0; c < 2; c++) {
            float in = x[j * 2 + c], y = in + s->last[c] * fbk;
            for (int k = 0; k < 4; k++) { /* first-order all-passes */
                float o = a * y + s->x1[c][k] - a * s->y1[c][k];
                s->x1[c][k] = y;
                s->y1[c][k] = o;
                y = o;
            }
            s->last[c] = y;
            x[j * 2 + c] = (in + y * depth) * 0.6f;
        }
    }
}

static void filt_run(Filt *f, float *x, int n, float p)
{
    int mode = p < 0.48f ? 1 : p > 0.52f ? 2 : 0; /* the middle: off */
    if (mode != f->mode) f->z1[0] = f->z1[1] = f->z2[0] = f->z2[1] = 0;
    f->mode = mode;
    if (!mode) return;
    if (p != f->p) { /* resonant (Q 2) low pass down to 80 Hz, or high pass up to 9 kHz */
        f->p = p;
        float fc = mode == 1 ? 20000 * powf(80.0f / 20000, (0.5f - p) * 2) : 20 * powf(9000.0f / 20, (p - 0.5f) * 2);
        float w = 2 * (float)M_PI * fc / OUT_RATE, c = cosf(w), al = sinf(w) / (2 * 2.0f), a0 = 1 + al;
        f->b1 = (mode == 2 ? -(1 + c) : 1 - c) / a0;
        f->b0 = f->b2 = (mode == 2 ? (1 + c) / 2 : (1 - c) / 2) / a0;
        f->a1 = -2 * c / a0;
        f->a2 = (1 - al) / a0;
    }
    for (int j = 0; j < n; j++)
        for (int c = 0; c < 2; c++) {
            float in = x[j * 2 + c], y = f->b0 * in + f->z1[c];
            f->z1[c] = f->b1 * in - f->a1 * y + f->z2[c];
            f->z2[c] = f->b2 * in - f->a2 * y;
            x[j * 2 + c] = y * 0.8f;
        }
}

static void crush_run(Crush *s, float *x, int n, float p)
{
    float steps = powf(2, 15 - 11 * p); /* 16 bits down to 4 */
    int hold = 1 + (int)(15 * p * p);   /* and a sample rate down to 1/16 */
    for (int j = 0; j < n; j++) {
        if (++s->cnt >= hold) {
            s->cnt = 0;
            for (int c = 0; c < 2; c++) s->hold[c] = floorf(x[j * 2 + c] * steps + 0.5f) / steps;
        }
        x[j * 2] = s->hold[0];
        x[j * 2 + 1] = s->hold[1];
    }
}

static void gate_run(float *x, int n, float p, float ph, float dph)
{
    /* sixteenths (ph counts beats): open for the first half of each, 3 ms edges */
    float edge = 132 * dph * 4; /* 3 ms in sixteenths */
    for (int j = 0; j < n; j++) {
        float s = ph * 4;
        s -= (int)s;
        float e = s < edge ? s / edge : s < 0.5f ? 1 : s < 0.5f + edge ? 1 - (s - 0.5f) / edge : 0;
        float g = 1 - p * (1 - e);
        x[j * 2] *= g;
        x[j * 2 + 1] *= g;
        ph += dph;
    }
}

/* deck d's block (n frames of x, post EQ / filter, pre fader) through the units
 * that are on for it. beat: output frames per beat; ph: beats into the bar at
 * the block's start (0..4); active 0: nothing runs (their state is let go).
 * 1 = something ran. */
static int fx_block(int d, float *x, int n, float beat, float ph, int active)
{
    int any = 0;
    float dph = 1 / beat;
    for (int u = 0; u < 2; u++) {
        int live = active && s_fx_on[u] && s_fx_deck[u][d];
        float mix = s_fx_mix[u], meta = s_fx_meta[u] - 0.5f;
        int used = 0;
        for (int s = 0; s < 3; s++) {
            FxSlot *f = &s_fx[u][d][s];
            int t = s_fx_type[u][s], on = live && t != FX_NONE && s_fx_eon[u][s];
            if (t != f->type || (on && !f->on)) { /* a new effect, or on again: from silence */
                memset(&f->s, 0, sizeof(f->s));
                f->type = t;
            }
            f->on = on;
            if (!on) continue;
            if (!used && mix < 0.999f) memcpy(s_fx_dry, x, (size_t)n * 8);
            used = 1;
            float p = clamp01(s_fx_emeta[u][s] + meta);
            switch (t) {
            case FX_ECHO: echo_run(&f->s.echo, x, n, p, beat); break;
            case FX_REVERB: verb_run(&f->s.verb, x, n, p); break;
            case FX_FLANGER: flange_run(&f->s.fl, x, n, p, ph * 0.25f, dph * 0.25f); break;   /* a sweep per bar */
            case FX_PHASER: phase_run(&f->s.ph, x, n, p, ph * 0.125f, dph * 0.125f); break;   /* per two bars */
            case FX_FILTER: filt_run(&f->s.filt, x, n, p); break;
            case FX_CRUSH: crush_run(&f->s.cr, x, n, p); break;
            case FX_GATE: gate_run(x, n, p, ph, dph); break;
            }
        }
        if (used && mix < 0.999f)
            for (int j = 0; j < n * 2; j++) x[j] = s_fx_dry[j] + (x[j] - s_fx_dry[j]) * mix;
        any |= used;
    }
    return any;
}
