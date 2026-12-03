/* Qew - Player mode's sound (see engine.h).
 *
 * Each deck is one MP3 on the PSP's own decoder (sceMp3, two handles, as XLT's
 * crossfades use them). The sound thread makes blocks of s_block frames at
 * 44.1 kHz and plays them through the SRC channel; per deck it reads the decoded
 * frames at the deck's speed (tempo + nudge, linear interpolation: the pitch
 * moves with the tempo, like a turntable; with key lock on, stretch.h keeps
 * the pitch), then gain, the 3-band EQ (low and
 * high bands split off with 2nd-order filters, mid = what's left, so all at the
 * middle gives back the track exactly), the filter knob and the volume.
 *
 * Main = A and B through the crossfader. With PFL on for a deck, the headphone
 * jack becomes a split cue: main in mono on the left ear, the cue (PFL decks,
 * CUE MIX blends main in) in mono on the right. PHONES sets the right side,
 * MAIN the left (and the whole output when nothing is on PFL).
 *
 * Threads, highest first:
 *  - sound: mixes from each deck's ring of decoded frames and plays the block. It
 *    never waits for the decoder or the stick, so its time is the mixing alone;
 *  - decode: keeps each ring about RING frames ahead (it waits for the decoder
 *    while the sound thread mixes) and does the seeks the sound thread asks for;
 *  - loader: opens tracks;
 *  - the UI: writes knob values and queues events.
 * Each deck has two locks: `lock` while its decoder is used (decode, loader) and
 * `play` while its ring is read (sound, loader). The sound and decode threads
 * only poll them, so a track being opened on one deck never stops the other.
 *
 * The MP3 reading (stream feeding, frame and Xing parsing, seeking) is XLT's
 * src/music.c, which adapts psp5 by 08Weber (https://github.com/08Weber/psp5,
 * GPL-3.0). */
#include <pspkernel.h>
#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "engine.h"
#include "proto.h"
#include "bpm.h"
#include "stretch.h"

#define OUT_RATE 44100
#define BLOCK_MAX 2048
#define RING 65536 /* decoded frames, per deck (~1.5 s): a power of 2 */
#define HIST 32768 /* of which kept behind where it plays (~0.74 s): to scratch back, and key lock's KL_BACK */
#define PREROLL 22050 /* a hand going back further: a seek this far before it, so there's history again */
#define RMASK (RING - 1)
#define MAX_SAMPLES 1152
#define MP3_END 0x80671402 /* sceMp3Decode: the stream is over */
#define ALREADY_LOADED 0x80020139
#define ALREADY_LOADED2 0x80111102
#define TEMPO_RANGE 800 /* +-8 % in 1/100 %, Mixxx's default */
#define NUDGE_MAX 0.08f
#define RAMP 220 /* frames (5 ms) to fade a deck in or out: no click on stops and jumps */
/* the Vinyl page: one turn of the record (P_PLATTER_REV ticks) is 1.8 s of the
 * track (33 1/3 rpm). Scratching follows the ticks through an alpha-beta filter
 * (smooths the UI's 60 Hz into the sound's blocks; ~0.1 s to follow); let go,
 * it spins back to its speed (or to a stop) in about 0.1 s */
#define SC_ALPHA 0.6f
#define SC_BETA 0.2f
#define SC_SPINUP 0.35f
#define JOG_BEND 0.004f /* not touched, playing: speed per tick a block, fading out */
/* the Perform page */
#define HOTCUES 4
#define LOOP_MIN 1     /* loop length, beats x 32: 1/32 */
#define LOOP_MAX 2048  /* .. 64 */
#define JUMP32 128     /* beat jump: 4 beats */
#define LOOP_SHORT (HIST - 8192) /* loops up to this long jump back in the ring; longer ones the decode thread splices in */
#define DIP 64         /* frames faded out and back in around a loop's jump (no click) */
#define REDO_AHEAD 4096 /* a loop changed: the ring is redone from this far ahead (~93 ms) */

/* the decode thread's time (microseconds, since the sound thread last took it):
 * reading the stick, waiting for the decoder */
static SceUID s_dec_thread = -1;
static volatile u32 s_t_read, s_t_dec;
static void spent(volatile u32 *acc, u32 t0)
{
    if (sceKernelGetThreadId() == s_dec_thread) *acc += sceKernelGetSystemTimeLow() - t0;
}

static u32 be32(const unsigned char *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* ------------------------------------------------------------ one MP3 */

typedef struct {
    int slot;
    SceUID fd;
    int handle;
    char path[256];
    u32 size, start, audio_at, audio_end, first_hdr;
    int spf, has_toc, eof, seek_grace, ended;
    int vbr;                   /* a Xing / VBRI header: frames of any size */
    int silence;               /* frames of silence put in after a seek (the log) */
    double cbr_bytes;          /* otherwise the average frame's bytes: a byte offset is an exact time */
    unsigned char toc[100];
    int duration_ms, rate, channels;
} Dec;

static unsigned char s_mp3buf[2][32 * 1024] __attribute__((aligned(64)));
static unsigned char s_pcmbuf[2][MAX_SAMPLES * 2 * 2 * 2] __attribute__((aligned(64)));
static int16_t s_ring[2][RING * 2] __attribute__((aligned(64)));

static int feed(Dec *d)
{
    unsigned char *dst;
    SceInt32 towrite, srcpos;
    if (d->eof)
        return 0;
    if (sceMp3GetInfoToAddStreamData(d->handle, &dst, &towrite, &srcpos) < 0)
        return -1;
    if (towrite <= 0)
        return 0;
    int got = -1;
    u32 t0 = sceKernelGetSystemTimeLow();
    if (sceIoLseek32(d->fd, srcpos, PSP_SEEK_SET) >= 0)
        got = sceIoRead(d->fd, dst, towrite);
    if (got < 0) { /* sleep closes files: open it again once */
        sceIoClose(d->fd);
        d->fd = sceIoOpen(d->path, PSP_O_RDONLY, 0777);
        if (d->fd >= 0 && sceIoLseek32(d->fd, srcpos, PSP_SEEK_SET) >= 0)
            got = sceIoRead(d->fd, dst, towrite);
    }
    spent(&s_t_read, t0);
    if (got < 0)
        return -1;
    if (got == 0) {
        d->eof = 1;
        return 0;
    }
    return sceMp3NotifyAddStreamData(d->handle, got) < 0 ? -1 : 0;
}

static const int MP3_RATES[4][3] = {{11025, 12000, 8000}, {0, 0, 0}, {22050, 24000, 16000}, {44100, 48000, 32000}};

static int frame_len(u32 h)
{
    static const short kbps1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const short kbps2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    int ver = (h >> 19) & 3, layer = (h >> 17) & 3, bi = (h >> 12) & 15, ri = (h >> 10) & 3;
    if ((h & 0xFFE00000) != 0xFFE00000 || ver == 1 || layer != 1 || ri == 3)
        return 0;
    int kbps = ver == 3 ? kbps1[bi] : kbps2[bi], rate = MP3_RATES[ver][ri];
    if (!kbps)
        return 0;
    return (ver == 3 ? 144 : 72) * kbps * 1000 / rate + ((h >> 9) & 1);
}

static u32 id3v2_size(SceUID fd)
{
    unsigned char h[10];
    sceIoLseek32(fd, 0, PSP_SEEK_SET);
    if (sceIoRead(fd, h, 10) != 10 || memcmp(h, "ID3", 3))
        return 0;
    u32 n = (h[6] & 0x7F) << 21 | (h[7] & 0x7F) << 14 | (h[8] & 0x7F) << 7 | (h[9] & 0x7F);
    return 10 + n + ((h[5] & 0x10) ? 10 : 0);
}

/* the length from a Xing/Info or VBRI header (0 if none), and the Xing seek table */
static int parse_first_frame(Dec *d)
{
    unsigned char b[256];
    d->first_hdr = 0;
    d->has_toc = 0;
    d->audio_at = d->start;
    sceIoLseek32(d->fd, d->start, PSP_SEEK_SET);
    if (sceIoRead(d->fd, b, sizeof(b)) != sizeof(b))
        return 0;
    u32 h = be32(b);
    int len = frame_len(h);
    if (!len)
        return 0;
    d->first_hdr = h;
    int ver = (h >> 19) & 3, ri = (h >> 10) & 3, mono = ((h >> 6) & 3) == 3;
    int rate = MP3_RATES[ver][ri], spf = ver == 3 ? 1152 : 576;
    d->spf = spf;
    int off = ver == 3 ? (mono ? 21 : 36) : (mono ? 13 : 21);
    u32 frames = 0;
    d->vbr = !memcmp(b + off, "Xing", 4) || !memcmp(b + 36, "VBRI", 4); /* "Info" is LAME's CBR */
    if (!memcmp(b + off, "Xing", 4) || !memcmp(b + off, "Info", 4)) {
        u32 flags = be32(b + off + 4);
        int p = off + 8;
        if (flags & 1) { frames = be32(b + p); p += 4; }
        if (flags & 2) p += 4;
        if ((flags & 4) && p + 100 <= (int)sizeof(b)) {
            memcpy(d->toc, b + p, 100);
            d->has_toc = 1;
        }
        d->audio_at = d->start + (u32)len;
    } else if (!memcmp(b + 36, "VBRI", 4)) {
        frames = be32(b + 36 + 14);
        d->audio_at = d->start + (u32)len;
    }
    return frames && rate ? (int)((unsigned long long)frames * spf * 1000 / rate) : 0;
}

static int start_decoder(Dec *d, u32 offset)
{
    if (d->handle >= 0) {
        sceMp3ReleaseMp3Handle(d->handle);
        d->handle = -1;
    }
    SceMp3InitArg args;
    memset(&args, 0, sizeof(args));
    args.mp3StreamStart = offset;
    args.mp3StreamEnd = d->audio_end;
    args.mp3Buf = s_mp3buf[d->slot];
    args.mp3BufSize = sizeof(s_mp3buf[0]);
    args.pcmBuf = s_pcmbuf[d->slot];
    args.pcmBufSize = sizeof(s_pcmbuf[0]);
    d->handle = sceMp3ReserveMp3Handle(&args);
    if (d->handle < 0)
        return -1;
    d->eof = 0;
    if (feed(d) < 0 || sceMp3Init(d->handle) < 0) {
        sceMp3ReleaseMp3Handle(d->handle);
        d->handle = -1;
        return -1;
    }
    sceMp3SetLoopNum(d->handle, 0);
    return 0;
}

/* where the frames end: ID3v1 / APEv2 tags at the end left out */
static u32 mp3_end(Dec *d)
{
    u32 end = d->size;
    unsigned char t[32];
    if (end >= 128 + d->start && sceIoLseek32(d->fd, end - 128, PSP_SEEK_SET) >= 0 && sceIoRead(d->fd, t, 3) == 3 &&
        !memcmp(t, "TAG", 3))
        end -= 128;
    if (end >= 32 + d->start && sceIoLseek32(d->fd, end - 32, PSP_SEEK_SET) >= 0 && sceIoRead(d->fd, t, 32) == 32 &&
        !memcmp(t, "APETAGEX", 8)) {
        u32 n = t[12] | t[13] << 8 | t[14] << 16 | (u32)t[15] << 24;
        if (t[23] & 0x80) n += 32;
        if (n < end - d->start) end -= n;
    }
    return end;
}

static void dec_close(Dec *d)
{
    if (d->handle >= 0) sceMp3ReleaseMp3Handle(d->handle);
    if (d->fd >= 0) sceIoClose(d->fd);
    d->handle = -1;
    d->fd = -1;
    d->duration_ms = 0;
}

static int dec_open(Dec *d, const char *path)
{
    dec_close(d);
    int slot = d->slot;
    memset(d, 0, sizeof(*d));
    d->slot = slot;
    d->handle = -1;
    snprintf(d->path, sizeof(d->path), "%s", path);
    d->fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (d->fd < 0)
        return -1;
    d->size = sceIoLseek32(d->fd, 0, PSP_SEEK_END);
    d->start = id3v2_size(d->fd);
    if (d->start >= d->size)
        d->start = 0;
    d->audio_end = mp3_end(d);
    int dur = parse_first_frame(d);
    if (start_decoder(d, d->audio_at) < 0) {
        dec_close(d);
        return -1;
    }
    d->rate = sceMp3GetSamplingRate(d->handle);
    d->channels = sceMp3GetMp3ChannelNum(d->handle);
    if (d->rate <= 0 || d->channels < 1 || d->channels > 2) {
        dec_close(d);
        return -1;
    }
    int kbps = sceMp3GetBitRate(d->handle);
    if (dur <= 0) /* CBR: from the bitrate */
        dur = kbps > 0 ? (int)((unsigned long long)(d->audio_end - d->start) * 8 / kbps) : 0;
    d->cbr_bytes = !d->vbr && kbps > 0 && d->spf ? d->spf / 8.0 * kbps * 1000 / d->rate : 0;
    d->duration_ms = dur;
    return 0;
}

/* one frame onto the ring at *w (the caller made room for MAX_SAMPLES):
 * the number of frames added (0 is fine just after a seek), -1 the end or an error */
static int dec_unit(Dec *d, int16_t *ring, int *w)
{
    if (sceMp3CheckStreamDataNeeded(d->handle) > 0 && feed(d) < 0)
        return -1;
    SceShort16 *pcm;
    u32 t0 = sceKernelGetSystemTimeLow();
    int bytes = sceMp3Decode(d->handle, &pcm);
    spent(&s_t_dec, t0);
    if (bytes <= 0 && d->seek_grace > 0) { /* just after a seek: frames missing the one before */
        d->seek_grace--;
        if (!d->spf) return 0;
        for (int i = 0; i < d->spf; i++) { /* as silence, so the time stays right */
            int16_t *o = ring + ((*w + i) & RMASK) * 2;
            o[0] = o[1] = 0;
        }
        *w += d->spf;
        d->silence += d->spf;
        return d->spf;
    }
    if (bytes <= 0)
        return -1; /* MP3_END, or an error */
    int out_ch = d->channels; /* the decoder may hand mono back as stereo */
    if (d->spf && bytes == d->spf * 4) out_ch = 2;
    else if (d->spf && bytes == d->spf * 2) out_ch = 1;
    else if (bytes / (2 * out_ch) > MAX_SAMPLES) out_ch = 2;
    int samples = bytes / (2 * out_ch);
    if (samples <= 0 || samples > MAX_SAMPLES)
        return -1;
    int at = *w;
    for (int i = 0; i < samples; i++) {
        int16_t *o = ring + ((at + i) & RMASK) * 2;
        if (out_ch == 1) o[0] = o[1] = pcm[i];
        else o[0] = pcm[i * 2], o[1] = pcm[i * 2 + 1];
    }
    *w = at + samples; /* after the frames are there: the sound thread may read them now */
    if (d->seek_grace > 0) d->seek_grace--;
    return samples;
}

/* first frame at or after pos like the track's first one (and followed by one) */
static u32 find_frame(Dec *d, u32 pos)
{
    static unsigned char b[4096];
    u32 t0 = sceKernelGetSystemTimeLow();
    sceIoLseek32(d->fd, pos, PSP_SEEK_SET);
    int n = sceIoRead(d->fd, b, sizeof(b));
    spent(&s_t_read, t0);
    const u32 same = 0x001E0C00;
    for (int i = 0; i + 4 <= n; i++) {
        u32 h = be32(b + i);
        int len = frame_len(h);
        if (!len || (d->first_hdr && ((h ^ d->first_hdr) & same)))
            continue;
        if (i + len + 4 <= n) {
            u32 next = be32(b + i + len);
            if (!frame_len(next) || ((next ^ h) & same))
                continue;
        }
        return pos + i;
    }
    return pos;
}

/* the decoder restarted near ms; returns where it is (frames of the track):
 * exact for CBR (the frame's number from its byte offset), near for VBR */
static double dec_seek(Dec *d, int ms)
{
    if (ms < 0 || d->duration_ms <= 0) ms = 0;
    if (ms > d->duration_ms) ms = d->duration_ms;
    d->ended = 0;
    u32 span = d->audio_end - d->start, pos;
    if (d->has_toc) {
        int pct10 = (int)((long long)ms * 1000 / (d->duration_ms ? d->duration_ms : 1));
        int i = pct10 / 10 < 99 ? pct10 / 10 : 99, frac = pct10 % 10;
        int a = d->toc[i], b = i < 99 ? d->toc[i + 1] : 256;
        pos = d->start + (u32)(((long long)(a * 10 + (b - a) * frac) * span) / 2560);
    } else {
        pos = d->start + (u32)((long long)ms * span / (d->duration_ms ? d->duration_ms : 1));
    }
    u32 frame = ms > 0 ? find_frame(d, pos) : d->audio_at;
    if (frame < d->audio_at) frame = d->audio_at;
    if (start_decoder(d, frame) < 0) {
        if (start_decoder(d, d->audio_at) < 0) {
            d->ended = 1;
            return 0;
        }
        frame = d->audio_at;
    }
    d->seek_grace = frame == d->audio_at ? 0 : 8;
    if (frame == d->audio_at) return 0;
    if (d->cbr_bytes > 0) return floor((frame - d->audio_at) / d->cbr_bytes + 0.5) * d->spf;
    return (double)ms * d->rate / 1000;
}

/* ------------------------------------------------------------- filters */

typedef struct { float b0, b1, b2, a1, a2, z1[2], z2[2]; } Bq;

/* RBJ's cookbook low / high pass, Q 0.707 */
static void bq_set(Bq *b, int hp, float f)
{
    float w = 2 * (float)M_PI * f / OUT_RATE, c = cosf(w), al = sinf(w) / (2 * 0.7071f), a0 = 1 + al;
    b->b1 = (hp ? -(1 + c) : 1 - c) / a0;
    b->b0 = b->b2 = (hp ? (1 + c) / 2 : (1 - c) / 2) / a0;
    b->a1 = -2 * c / a0;
    b->a2 = (1 - al) / a0;
}

static void bq_clear(Bq *b) { b->z1[0] = b->z1[1] = b->z2[0] = b->z2[1] = 0; }

static inline float bq_run(Bq *b, int c, float x)
{
    float y = b->b0 * x + b->z1[c];
    b->z1[c] = b->b1 * x - b->a1 * y + b->z2[c];
    b->z2[c] = b->b2 * x - b->a2 * y;
    return y;
}

/* ------------------------------------------------------------- the decks */

enum { EV_PLAY, EV_CUE_DOWN, EV_CUE_UP, EV_SYNC, EV_HC_DOWN, EV_HC_UP = EV_HC_DOWN + HOTCUES,
       EV_HC_CLR = EV_HC_UP + HOTCUES, EV_LOOP = EV_HC_CLR + HOTCUES, EV_RELOOP, EV_LOOP_DBL, EV_LOOP_HALF,
       EV_JUMP_BACK, EV_JUMP_FWD, EV_AM_PREP };
/* after a fade out: stop; stop and back to the cue point; go on from jump_to */
enum { PEND_NONE, PEND_STOP, PEND_STOP_CUE, PEND_JUMP, PEND_STOP_AT };

typedef struct {
    Dec dec;
    SceUID lock, play;       /* the decoder's; the ring's reader's (see the top) */
    volatile int state;      /* ENG_* */
    volatile int playing, cue_hold, pfl;
    volatile float knob[K_COUNT]; /* 0..1, Mixxx's parameter */
    volatile int tempo;      /* 1/100 % */
    volatile float nudge;    /* added to the speed while the stick is pushed */
    /* the ring of decoded frames: the decode thread writes at w, the sound thread
     * reads at r (both only grow; RMASK wraps them). Empty while seeking. */
    int16_t *ring;
    volatile int w, r;
    volatile int ended;      /* the decoder has nothing more after w */
    /* seeks: the sound thread asks (seek_to, seek_gen), the decode thread does it
     * and answers with where it landed (seek_pos, seek_done) */
    volatile double seek_to, seek_pos;
    volatile int seek_gen, seek_done;
    int idle;                /* the decode thread's: frames in a row that added nothing */
    /* the sound thread's */
    double pos;              /* frames of the track (its own rate) from the start */
    float frac;
    double cue;
    float ramp;              /* the deck's fade: 0 silent .. 1 full */
    int pend;                /* PEND_*: done once the fade out is over */
    double jump_to;
    /* the beat grid (bpm.h): 0 bpm = none */
    volatile float bpm;
    double first, period;    /* frames */
    /* sync: on, since when (the first one on leads), the leader button; this
     * block's speed (tempo, or the leader's matched), the follower's beats per
     * leader beat (1, 2 or 1/2), the phase it keeps after a nudge */
    volatile int sync, sync_t, leader;
    volatile float speed;
    float mult, phase_off;
    int was_nudging;
    volatile int beat_lit;
    /* key lock (stretch.h): on; the grain playing (where it reads now), the one
     * before (its continuation, for the cross-fade), output frames into the grain;
     * it was running last block; the first ring index there since the last seek */
    volatile int keylock;
    /* the Vinyl page: the hand on the record (UI), the ticks it turned it by (the
     * UI counts up ticks_in, the sound thread takes them: ticks_done). The sound
     * thread's: scratching (the hand has it, or it's spinning back up), its
     * filter (x, v: track frames, per block) and the speed that makes; the jog's bend */
    volatile int touch, ticks_in;
    int ticks_done, scratching;
    float sc_x, sc_v, sc_meas, sc_speed, jog_bend;
    /* a seek with history (PREROLL): once there, skip on to here */
    double skip_to;
    /* hotcues (track frames, -1 none), the buttons held, what a preview plays
     * for (0 CUE, 1 + n hotcue n); changed since saved (the UI saves them) */
    double hc[HOTCUES];
    int hc_held, hold_src;
    volatile int hc_dirty;
    /* the loop: on, its length for the next one (beats x 32), where it is (track
     * frames; lp_e > lp_s = there is one). A short one the sound thread plays by
     * jumping back in the ring; a long one the decode thread writes into the ring
     * over and over (dl_*), with a splice where it jumps back: the ring index from
     * which the track is delta further on. sp: the decode thread adds at head,
     * the sound thread takes at tail */
    volatile int loop_on, loop32;
    int lp_s, lp_e;
    struct { int idx, delta; } sp[8];
    volatile int sp_head, sp_tail;
    int sp_last;             /* the last splice passed (for the fade around it) */
    volatile int dl_on, dl_s, dl_e;
    /* the ring redone from rw_idx on, the track being at rw_pos there (a loop changed) */
    volatile int rw_gen, rw_done, rw_idx, rw_pos, rw_fail;
    int wpos, drop;          /* the decode thread's: the track frame at w; frames still to drop after a seek */
    int since;               /* frames since a short loop jumped back */
    /* Automix: where the music starts and ends (track frames, from the loader
     * when Automix is on; -1 not looked for) */
    volatile double intro, outro;
    KlPos kl_a, kl_p;
    int kl_t, kl_was, r_min;
    /* for the sync log (engine_log): the ring's w and the track frame where the
     * last seek/load started, the decoder's own count since, silence put in for
     * frames it couldn't make, blocks the ring ran dry */
    volatile int w_base, dec_sum, silence, underruns;
    volatile double pos_base;
    float vu_peak;
    Bq lo, hi, flt;
    int eq_on;               /* the EQ isn't flat: lo / hi run */
    int flt_mode;            /* 0 off, 1 low pass, 2 high pass */
    float flt_f;
    /* read by the UI */
    volatile int pos14, dur_s, vu, cue_lit;
    char title[96];
    char path[256];          /* the track's (for its hotcues) */
    /* the loader's */
    char want[256];
    volatile int want_seq, done_seq, want_eject;
} Deck;

static Deck s_deck[2];
static volatile float s_xfade = 0.5f, s_master[M_COUNT] = {0.5f, 0.5f, 0.5f};
static volatile int s_quit, s_cpu_peak, s_cpu_mix, s_cpu_dec, s_cpu_read;
static int s_block;
static SceUID s_snd_thread = -1, s_load_thread = -1, s_load_sema = -1;
static int s_started;

/* events from the UI to the sound thread: one ring, the UI writes the head */
static volatile unsigned s_ev[64];
static volatile int s_ev_head, s_ev_tail;
static void post(int d, int ev)
{
    int n = (s_ev_head + 1) & 63;
    if (n == s_ev_tail) return; /* full: dropped (64 presses in one block) */
    s_ev[s_ev_head] = (unsigned)d | (unsigned)ev << 4;
    s_ev_head = n;
}

static float knob_curve(float p) /* 0 -> 0, middle -> 1, top -> 4 (+12 dB) */
{
    return p <= 0.5f ? 4 * p * p : powf(4, (p - 0.5f) * 2);
}

static int seeking(Deck *k) { return k->seek_done != k->seek_gen; }

static int loop_len(Deck *k) { return k->lp_e - k->lp_s; }
static int loop_long(Deck *k) { return k->loop_on && loop_len(k) > LOOP_SHORT; }
static int has_splices(Deck *k) { return k->sp_tail != k->sp_head; }

/* going to `frames`, outside the loop: the loop is left (as Mixxx does) */
static void leave_loop_if_out(Deck *k, double frames)
{
    if (k->loop_on && (frames < k->lp_s - 1 || frames >= k->lp_e)) k->loop_on = 0;
}

static void seek_raw(Deck *k, double frames)
{
    k->dl_s = k->lp_s, k->dl_e = k->lp_e;
    k->dl_on = loop_long(k); /* the decode thread loops from where it lands */
    k->seek_to = frames;
    k->skip_to = -1;
    k->pos = frames;
    k->frac = 0;
    k->ramp = 0; /* fades in from where it lands */
    k->seek_gen++;
}

/* asks the decode thread to go to frame `frames`; until it has, the deck is
 * silent and stays where it was asked to go */
static void deck_seek(Deck *k, double frames)
{
    leave_loop_if_out(k, frames);
    seek_raw(k, frames);
}

/* the hand moved it to `frames`: as deck_seek, but from PREROLL before (so it
 * can go on back from there) */
static void hand_seek(Deck *k, double frames)
{
    /* not past the track (else it waits for frames that never come: silence) */
    double end = (double)k->dec.duration_ms * k->dec.rate / 1000 - k->dec.rate;
    if (k->dec.duration_ms > 0 && frames > end) frames = end;
    if (frames < 0) frames = 0;
    double pre = frames < PREROLL ? frames : PREROLL;
    leave_loop_if_out(k, frames);
    seek_raw(k, frames - pre);
    k->skip_to = frames;
    k->pos = frames;
}

static int ring_lo(Deck *k);

/* to `frames` at once: in the ring if it's there (no gap), else a seek */
static void deck_jump(Deck *k, double frames)
{
    if (frames < 0) frames = 0;
    leave_loop_if_out(k, frames);
    if (!has_splices(k) && !loop_long(k) && !seeking(k)) {
        int by = (int)floor(frames - k->pos), x = k->r + by;
        if (x >= ring_lo(k) && x + 2 < k->w) {
            k->r = x;
            k->pos += by;
            k->frac = (float)(frames - k->pos);
            k->kl_was = 0; /* key lock: grains from here */
            k->ramp = 0;
            return;
        }
    }
    seek_raw(k, frames);
}

static void apply_pend(Deck *k)
{
    int p = k->pend;
    k->pend = PEND_NONE;
    if (p == PEND_NONE) return;
    if (p == PEND_JUMP) {
        deck_jump(k, k->jump_to < 0 ? k->jump_to + k->period * ceil(-k->jump_to / k->period) : k->jump_to);
        return;
    }
    k->playing = k->cue_hold = 0;
    if (p == PEND_STOP_CUE) deck_jump(k, k->cue);
    if (p == PEND_STOP_AT) deck_jump(k, k->jump_to);
}

/* stops (and maybe jumps) after a fade out, if it's playing; at once if not */
static void stop_later(Deck *k, int pend)
{
    k->pend = pend;
    if (!k->playing || seeking(k)) apply_pend(k);
}

static void start(Deck *k)
{
    k->playing = 1;
    k->ramp = 0;
}

static int near_cue(Deck *k) { return fabs(k->pos - k->cue) < k->dec.rate * 0.05; }

static double beats(Deck *k) { return (k->pos + k->frac - k->first) / k->period; }
static double wrap(double x) { return x - floor(x + 0.5); } /* to -0.5 .. 0.5 */

/* the deck f follows, or -1: the other one, when f's sync is on and the other
 * isn't following f (it leads with its button, isn't on sync, or was on first) */
static int leader_for(int f)
{
    Deck *F = &s_deck[f], *L = &s_deck[!f];
    if (!F->sync || F->leader || F->bpm <= 0 || L->state != ENG_READY || L->bpm <= 0) return -1;
    if (L->leader || !L->sync || L->sync_t < F->sync_t) return !f;
    return -1;
}

static int s_sync_count;

/* where f must be to be on the leader's beat: how far (in its beats), 0 if it can't be */
static double phase_gap(int f, int with_off)
{
    int l = leader_for(f);
    if (l < 0) return 0;
    Deck *F = &s_deck[f], *L = &s_deck[l];
    double target = beats(L) * F->mult;
    return wrap(target - beats(F) - (with_off ? F->phase_off : 0));
}

static int at_end(Deck *k) { return !seeking(k) && k->ended && k->w - k->r < 2; }

/* ------------------------------------------------ hotcues and loops */

/* the track position at ring index x (ahead of r): past any splices on the way */
static double pos_at(Deck *k, int x)
{
    double p = k->pos + (x - k->r);
    for (int t = k->sp_tail; t != k->sp_head; t = (t + 1) & 7)
        if (k->sp[t].idx <= x) p += k->sp[t].delta;
    return p;
}

/* the loop changed while the ring has (or now needs) the decode thread's
 * looping in it: the ring is redone from a little ahead, with the loop as it is now */
static void redo_ahead(Deck *k)
{
    int x = k->r + REDO_AHEAD;
    double p = pos_at(k, x);
    int len = loop_len(k);
    if (k->loop_on && len > 0 && p >= k->lp_e) p = k->lp_s + fmod(p - k->lp_s, len);
    k->dl_s = k->lp_s, k->dl_e = k->lp_e;
    k->dl_on = loop_long(k);
    k->rw_idx = x;
    k->rw_pos = (int)p;
    k->rw_gen++;
}

static void loop_changed(Deck *k)
{
    if (loop_long(k) || has_splices(k) || k->dl_on) redo_ahead(k);
}

/* where to jump so the deck keeps its beat (synced and playing): to = the place
 * wanted, moved by the deck's phase against it */
static double keep_phase(Deck *k, double to)
{
    if (!k->sync || !k->playing || k->bpm <= 0) return to;
    double now = (k->pos + k->frac - k->first) / k->period, there = (to - k->first) / k->period;
    return to + wrap(now - there) * k->period;
}

static void perform_event(Deck *k, int ev)
{
    if (ev < EV_HC_UP) { /* a hotcue down: set it, or play from it (previewed while paused) */
        int n = ev - EV_HC_DOWN;
        k->hc_held |= 1 << n;
        if (k->hc[n] < 0) {
            k->hc[n] = k->pos + k->frac;
            k->hc_dirty = 1;
        } else if (k->playing && !k->cue_hold) {
            k->jump_to = keep_phase(k, k->hc[n]);
            if (k->jump_to < 0) k->jump_to = k->hc[n];
            k->pend = PEND_JUMP;
        } else {
            if (k->playing) { /* previewing: on to this one */
                k->jump_to = k->hc[n];
                k->pend = PEND_JUMP;
            } else {
                deck_jump(k, k->hc[n]);
                start(k);
            }
            k->cue_hold = 1;
            k->hold_src = 1 + n;
        }
        return;
    }
    if (ev < EV_HC_CLR) { /* up: a preview from it stops, back on it */
        int n = ev - EV_HC_UP;
        k->hc_held &= ~(1 << n);
        if (k->cue_hold && k->hold_src == 1 + n) {
            k->jump_to = k->hc[n];
            stop_later(k, PEND_STOP_AT);
        }
        return;
    }
    if (ev < EV_LOOP) {
        k->hc[ev - EV_HC_CLR] = -1;
        k->hc_dirty = 1;
        return;
    }
    if (k->bpm <= 0) return; /* loops and jumps go by the beat grid */
    double beat = k->period, here = k->pos + k->frac;
    if (ev == EV_LOOP && !k->loop_on) { /* a loop of loop32 beats from the nearest beat */
        double b = floor((here - k->first) / beat + 0.5);
        double st = k->first + b * beat;
        if (st < 0) st += beat;
        k->lp_s = (int)st;
        k->lp_e = (int)(st + k->loop32 * beat / 32);
        k->loop_on = 1;
        loop_changed(k);
    } else if (ev == EV_LOOP || (ev == EV_RELOOP && k->loop_on)) { /* off: plays on */
        k->loop_on = 0;
        loop_changed(k);
    } else if (ev == EV_RELOOP) { /* the last loop again: from its start if past it */
        if (loop_len(k) <= 0) return;
        k->loop_on = 1;
        if (here >= k->lp_e) {
            k->jump_to = k->lp_s;
            if (k->playing) k->pend = PEND_JUMP;
            else deck_jump(k, k->lp_s);
        }
        loop_changed(k);
    } else if (ev == EV_LOOP_DBL || ev == EV_LOOP_HALF) {
        int l = ev == EV_LOOP_DBL ? k->loop32 * 2 : k->loop32 / 2;
        k->loop32 = l < LOOP_MIN ? LOOP_MIN : l > LOOP_MAX ? LOOP_MAX : l;
        if (k->loop_on) {
            k->lp_e = k->lp_s + (int)(k->loop32 * beat / 32);
            loop_changed(k);
        }
    } else if (ev == EV_JUMP_BACK || ev == EV_JUMP_FWD) { /* with the loop, if one is on */
        double by = (ev == EV_JUMP_FWD ? 1 : -1) * JUMP32 * beat / 32;
        if (here + by < 0) by += beat * ceil(-(here + by) / beat);
        if (k->loop_on) {
            k->lp_s += (int)by, k->lp_e += (int)by;
            k->dl_on = 0; /* (the seek or the jump below sets the decode thread's loop again) */
        }
        k->jump_to = here + by;
        if (k->playing) k->pend = PEND_JUMP;
        else deck_jump(k, k->jump_to);
        if (k->loop_on && !k->playing) loop_changed(k);
    }
}

static void deck_event(Deck *k, int ev)
{
    if (k->state != ENG_READY) return;
    apply_pend(k); /* a fade still going: what it was for happens now */
    int f = k == &s_deck[1], l = leader_for(f);
    if (ev == EV_SYNC) {
        k->sync = !k->sync;
        if (k->sync) {
            k->sync_t = ++s_sync_count;
            k->phase_off = 0;
            l = leader_for(f);
            /* both playing: jump onto the leader's beat now */
            if (l >= 0 && k->playing && s_deck[l].playing) {
                double gap = phase_gap(f, 0);
                if (fabs(gap) > 0.01) {
                    k->jump_to = k->pos + gap * k->period;
                    k->pend = PEND_JUMP;
                }
            }
        }
        return;
    }
    if (ev == EV_AM_PREP) { /* Automix: stopped on the cue point, ready to come in */
        k->pend = PEND_NONE;
        k->playing = k->cue_hold = 0;
        deck_seek(k, k->cue);
        return;
    }
    if (ev >= EV_HC_DOWN) {
        perform_event(k, ev);
        return;
    }
    /* starting a synced deck while its leader plays: from where its beat lines up */
    if (ev == EV_PLAY && !k->playing && !k->cue_hold && l >= 0 && s_deck[l].playing && !at_end(k)) {
        k->phase_off = 0;
        double gap = phase_gap(f, 0), to = k->pos + gap * k->period;
        if (to < 0) to += k->period;
        if (fabs(gap) > 0.01) deck_seek(k, to);
    }
    if (ev == EV_PLAY) {
        if (k->cue_hold) {
            k->cue_hold = 0; /* play while previewing the cue: keep playing */
        } else if (k->playing) {
            stop_later(k, PEND_STOP);
        } else {
            if (at_end(k))
                deck_seek(k, k->cue); /* at the end: from the cue point again */
            start(k);
        }
    } else if (ev == EV_CUE_DOWN) {
        k->hold_src = 0;
        if (k->playing) { /* back to the cue point, stopped */
            stop_later(k, PEND_STOP_CUE);
        } else if (near_cue(k)) { /* paused on it: play while held */
            k->cue_hold = 1;
            start(k);
        } else { /* paused elsewhere: the cue point is here now */
            k->cue = k->pos;
        }
    } else if (ev == EV_CUE_UP && k->cue_hold && k->hold_src == 0) {
        stop_later(k, PEND_STOP_CUE);
    }
}

/* the oldest ring index the deck may read: since the last seek, not yet written over */
static int ring_lo(Deck *k) { return k->r_min > k->w - RING + 1 ? k->r_min : k->w - RING + 1; }

/* a seek that landed: the deck is there; a hand's seek then goes on to where
 * the hand is once decoded that far (or as far as it can: the track ended, or
 * the decoder landed further back than the ring holds ahead). 0 = still waiting */
static int settle(Deck *k)
{
    if (seeking(k)) return 0;
    if (k->seek_pos >= 0) {
        k->pos = k->seek_pos;
        k->seek_pos = -1;
        k->r_min = k->r; /* nothing before it in the ring */
        k->kl_was = 0;
    }
    if (k->skip_to >= 0) {
        int by = (int)(k->skip_to - k->pos), have = k->w - k->r - 2;
        if (by > 0 && have < by) {
            if (!k->ended && have < RING - HIST - 2 * MAX_SAMPLES) return 0;
            by = have > 0 ? have : 0;
        }
        if (by > 0) k->r += by, k->pos += by;
        k->skip_to = -1;
    }
    return 1;
}

/* the Vinyl page, once a block (n frames): the hand's ticks into a scratch speed,
 * a bend, or (paused) a move */
static void deck_hand(Deck *k, int n)
{
    int t = k->ticks_in - k->ticks_done;
    k->ticks_done += t;
    if (k->state != ENG_READY) {
        k->scratching = 0;
        return;
    }
    Dec *d = &k->dec;
    float fpt = d->rate * (60.0f / (100.0f / 3)) / P_PLATTER_REV;  /* track frames per tick */
    float nominal = (float)n * d->rate / OUT_RATE;                  /* track frames per block at speed 1 */
    float own = k->playing ? (k->speed + k->nudge) * nominal : 0;   /* what it does without a hand */
    if (k->touch && !k->scratching) { /* the hand comes down: from how it moves now */
        k->scratching = 1;
        k->sc_x = k->sc_meas = 0;
        k->sc_v = own;
    }
    if (k->scratching) {
        if (k->touch) {
            k->sc_meas += t * fpt;
            float pred = k->sc_x + k->sc_v, res = k->sc_meas - pred;
            k->sc_x = pred + SC_ALPHA * res;
            k->sc_v += SC_BETA * res;
        } else { /* let go: back to its own speed */
            k->sc_v += (own - k->sc_v) * SC_SPINUP;
            if (fabsf(k->sc_v - own) < nominal * 0.01f) k->scratching = 0;
        }
        k->sc_speed = k->sc_v / nominal;
        k->jog_bend = 0;
        return;
    }
    k->jog_bend *= 0.8f;
    if (fabsf(k->jog_bend) < 1e-4f) k->jog_bend = 0;
    if (!t) return;
    if (k->playing) {
        k->jog_bend += t * JOG_BEND; /* turning the rim of a playing record: a bend */
        k->jog_bend = k->jog_bend < -0.5f ? -0.5f : k->jog_bend > 0.5f ? 0.5f : k->jog_bend;
    } else if (settle(k)) { /* paused: the record moves, silently */
        int by = (int)lrintf(t * fpt);
        if (k->pos + by < 0) by = -(int)k->pos;
        int r = k->r + by;
        if (r >= ring_lo(k) && r + 2 < k->w) {
            k->r = r;
            k->pos += by;
            k->frac = 0;
        } else {
            hand_seek(k, k->pos + by);
        }
    }
}

/* the deck's sound for one block, before its volume (for the cue) into pre */
static int deck_render(Deck *k, float *pre, int n)
{
    Dec *d = &k->dec;
    if (k->state != ENG_READY || (!k->playing && !k->scratching))
        return 0;
    if (seeking(k)) {
        apply_pend(k);
        return 0; /* a moment of silence while the decode thread gets there */
    }
    if (!settle(k)) return 0;
    float speed = k->scratching ? k->sc_speed : k->speed + k->nudge + k->jog_bend;
    float step = (float)d->rate / OUT_RATE * speed;
    float gain = knob_curve(k->knob[K_GAIN]);
    float gl = knob_curve(k->knob[K_LOW]), gm = knob_curve(k->knob[K_MID]), gh = knob_curve(k->knob[K_HIGH]);
    /* the EQ only runs when a band isn't in the middle (all three there = the track as it is) */
    int eq = gl != 1 || gm != 1 || gh != 1;
    if (eq && !k->eq_on) {
        bq_clear(&k->lo);
        bq_clear(&k->hi);
    }
    k->eq_on = eq;
    /* the filter knob: middle off, left a low pass down to 100 Hz, right a high pass up to 8 kHz */
    float fp = k->knob[K_FILTER] - 0.5f;
    int mode = fp < -0.02f ? 1 : fp > 0.02f ? 2 : 0;
    float f = mode == 1 ? 20000 * powf(100.0f / 20000, -fp * 2) : mode == 2 ? 20 * powf(8000.0f / 20, fp * 2) : 0;
    if (mode != k->flt_mode) bq_clear(&k->flt);
    if (mode && (mode != k->flt_mode || f != k->flt_f)) bq_set(&k->flt, mode == 2, f);
    k->flt_mode = mode;
    k->flt_f = f;
    const float s = gain / 32768.0f;
    const int16_t *ring = k->ring;
    int r = k->r, w = k->w, i = 0, lo = ring_lo(k);
    if (k->rw_fail) { /* a loop's redo came too late: a seek to where it should be */
        k->rw_fail = 0;
        seek_raw(k, k->pos);
        return 0;
    }
    /* the loop: a short one jumps back at end (a ring index) by len; a long
     * one's splices move the track position on; a fade (DIP) around both */
    int len = loop_len(k);
    int short_loop = k->loop_on && len > 0 && !loop_long(k) && !has_splices(k) && k->pos < k->lp_e + len;
    int end = short_loop ? r + (int)(k->lp_e - k->pos) : 0x7FFFFFFF;
    int tail = k->sp_tail, head = k->sp_head, pdelta = 0, since = k->since;
    float fr = k->frac, g = k->ramp;
    /* key lock: the grains play at the normal pitch (rr), the deck moves at step */
    int kl = k->keylock && !k->scratching && speed > 0; /* (a scratch is a record's sound) */
    float rr = (float)d->rate / OUT_RATE;
    KlView v = {ring, RMASK, w, lo};
    /* the grain starts centred so that over it the sound is on the deck's position on average */
    int lead = (int)((speed - 1) * rr * (KL_SEQ / 2));
    int still = fabsf(speed - 1) < 1e-5f;
    KlPos ga = k->kl_a, gp = k->kl_p;
    int gt = k->kl_t;
    if (kl && !k->kl_was) { /* (again) from here: a grain on the deck's position, no fade from one before */
        ga.i = r, ga.f = fr;
        gt = KL_OV;
    }
    k->kl_was = kl;
    for (; i < n; i++) {
        if (k->pend) {
            g -= 1.0f / RAMP;
            if (g <= 0) { /* faded out: now the stop (or jump) */
                g = 0;
                break;
            }
        } else if (g < 1) {
            g += 1.0f / RAMP;
            if (g > 1) g = 1;
        }
        if (w - r < 2) {
            w = k->w; /* more may have come in */
            if (w - r < 2) break;
        }
        if (r < lo) break; /* back past what the ring still has (see below) */
        if (r >= end) { /* the loop's end: back by its length */
            int back = len + (r - end) / len * len;
            r -= back;
            ga.i -= back, gp.i -= back;
            since = 0;
            if (r < lo) break;
        }
        while (tail != head && k->sp[tail].idx <= r) { /* a long loop's jump back: the track moves on */
            pdelta += k->sp[tail].delta;
            k->sp_last = k->sp[tail].idx;
            tail = (tail + 1) & 7;
        }
        float x[2];
        if (kl) {
            v.w = w;
            if (gt >= KL_SEQ) { /* the next grain */
                gp = ga;
                if (still) ga.i = r, ga.f = fr;
                else ga = kl_search(&v, gp, r + lead, rr);
                gt = 0;
            }
            kl_get(&v, ga, x);
            if (gt < KL_OV) {
                float o[2], t = gt * (1.0f / KL_OV);
                kl_get(&v, gp, o);
                x[0] = o[0] + (x[0] - o[0]) * t;
                x[1] = o[1] + (x[1] - o[1]) * t;
            }
            x[0] *= s, x[1] *= s;
            kl_step(&ga, rr), kl_step(&gp, rr), gt++;
        } else {
            const int16_t *p0 = ring + (r & RMASK) * 2, *p1 = ring + ((r + 1) & RMASK) * 2;
            x[0] = (p0[0] + (p1[0] - p0[0]) * fr) * s;
            x[1] = (p0[1] + (p1[1] - p0[1]) * fr) * s;
        }
        if (k->loop_on || tail != head || since < DIP) { /* the fade around a loop's jump */
            int at = kl ? ga.i : r, near = since;
            int db = (short_loop ? end : tail != head ? k->sp[tail].idx : 0x7FFFFFFF) - at;
            if (db >= 0 && db < near) near = db;
            int da = at - k->sp_last;
            if (da >= 0 && da < near) near = da;
            if (da < 0 && -da < near) near = -da;
            if (near < DIP) {
                float dip = near * (1.0f / DIP);
                x[0] *= dip, x[1] *= dip;
            }
        }
        if (since < DIP) since++;
        for (int c = 0; c < 2; c++) {
            float y = x[c];
            if (eq) {
                float lo = bq_run(&k->lo, c, y), hi = bq_run(&k->hi, c, y);
                y = gl * lo + gm * (y - lo - hi) + gh * hi;
            }
            if (mode) y = bq_run(&k->flt, c, y);
            pre[i * 2 + c] = y * g;
        }
        fr += step;
        int adv = (int)floorf(fr); /* (backwards too: scratching) */
        fr -= adv;
        r += adv;
    }
    k->pos += r - k->r + pdelta; /* (once: a double per frame is slow here) */
    k->sp_tail = tail;
    k->since = since;
    k->frac = fr;
    k->r = r;
    k->kl_a = ga, k->kl_p = gp, k->kl_t = gt;
    k->ramp = g;
    for (int j = i; j < n; j++) pre[j * 2] = pre[j * 2 + 1] = 0;
    if (r < lo) { /* a hand back past the ring's history: from PREROLL before it again */
        if (k->pos > 0) hand_seek(k, k->pos);
        else k->r = lo, k->frac = 0; /* (or at the very start: it stays there) */
        return 1;
    }
    if (k->pend && (g <= 0 || i < n)) { /* faded out (or nothing left to fade) */
        apply_pend(k);
        return 1;
    }
    if (i < n && k->ended && k->w - k->r < 2) /* the end of the track: stopped there */
        k->playing = k->cue_hold = 0;
    if (i < n && !k->scratching) k->underruns++;
    return 1; /* (short of frames without the end: the decoder fell behind, a gap) */
}

/* each deck's speed for this block: its tempo, or matched to its leader's
 * (halved or doubled if that's closer) and pulled onto the leader's beat */
static void sync_block(void)
{
    for (int i = 0; i < 2; i++)
        if (leader_for(i) < 0) s_deck[i].speed = 1 + s_deck[i].tempo / 10000.0f;
    for (int f = 0; f < 2; f++) {
        int l = leader_for(f);
        if (l < 0) continue;
        Deck *F = &s_deck[f], *L = &s_deck[l];
        float ratio = L->bpm * L->speed / F->bpm, mult = 1;
        while (ratio > 1.4142f) ratio /= 2, mult *= 0.5f;
        while (ratio < 0.7071f) ratio *= 2, mult *= 2;
        F->mult = mult;
        F->tempo = (int)lrintf((ratio - 1) * 10000);
        float sp = ratio;
        if (F->playing && L->playing && !seeking(F) && !seeking(L) && !F->pend) {
            if (F->nudge != 0 || F->scratching || F->jog_bend != 0) {
                F->was_nudging = 1; /* the stick moves it off the beat on purpose */
            } else if (F->was_nudging) {
                F->was_nudging = 0; /* and it stays where the stick left it */
                F->phase_off = (float)wrap(beats(L) * mult - beats(F));
            } else {
                /* a gap of g beats closes in about a second */
                float c = (float)(phase_gap(f, 1) * 60.0 / (F->bpm * ratio));
                sp *= 1 + (c < -0.04f ? -0.04f : c > 0.04f ? 0.04f : c);
            }
        }
        F->speed = sp;
    }
}

static float turn(float p, unsigned v);
static void put(int ch, int cc, int d1, int v);
#include "fx.h"

static float soft(float x) /* clean to 0.8, then rounded off below 1 */
{
    float a = fabsf(x);
    if (a <= 0.8f) return x;
    float y = 0.8f + 0.2f * tanhf((a - 0.8f) / 0.2f);
    return x < 0 ? -y : y;
}

static float s_pre[2][BLOCK_MAX * 2];
static int16_t s_out[2][BLOCK_MAX * 2] __attribute__((aligned(64)));

static int sound_thread(SceSize args, void *argp)
{
    int bi = 0, cpu_max = 0, blocks = 0;
    u32 sum_all = 0, sum_len = 0;
    while (!s_quit) {
        int n = s_block;
        u32 t0 = sceKernelGetSystemTimeLow();
        int live[2] = {0, 0};
        sync_block();
        for (int i = 0; i < 2; i++) {
            Deck *k = &s_deck[i];
            if (sceKernelPollSema(k->play, 1) < 0) continue; /* being loaded */
            while (s_ev_tail != s_ev_head && (int)(s_ev[s_ev_tail] & 15) == i) {
                deck_event(k, (int)(s_ev[s_ev_tail] >> 4));
                s_ev_tail = (s_ev_tail + 1) & 63;
            }
            deck_hand(k, n);
            live[i] = deck_render(k, s_pre[i], n);
            {   /* its effects (fx.h): while it plays, and 4 s after so echoes ring out */
                static int tail[2];
                static float fph[2];
                int routed = (s_fx_on[0] && s_fx_deck[0][i]) || (s_fx_on[1] && s_fx_deck[1][i]);
                if (live[i]) tail[i] = OUT_RATE * 4;
                int run = routed && (live[i] || tail[i] > 0);
                float bpm = k->state == ENG_READY && k->bpm > 0 ? k->bpm : 120;
                float sp = k->playing ? k->speed + k->nudge : 1;
                if (sp < 0.25f) sp = 0.25f;
                float beat = OUT_RATE * 60 / (bpm * sp), ph = fph[i];
                if (k->state == ENG_READY && k->bpm > 0 && k->playing) {
                    double b = beats(k);
                    ph = (float)(b - 4 * floor(b / 4));
                }
                fph[i] = ph + n / beat;
                if (fph[i] >= 4) fph[i] -= 4;
                if (run && !live[i]) {
                    memset(s_pre[i], 0, (size_t)n * 8);
                    tail[i] -= n;
                }
                if (fx_block(i, s_pre[i], n, beat, ph, run)) live[i] = 1;
            }
            if (k->state == ENG_READY && k->dec.rate > 0) {
                double total = (double)k->dec.duration_ms * k->dec.rate / 1000;
                int p = total > 0 ? (int)(k->pos / total * 16383) : 0;
                k->pos14 = p < 0 ? 0 : p > 16383 ? 16383 : p;
                k->cue_lit = k->cue_hold || (!k->playing && near_cue(k));
                double b = k->bpm > 0 ? beats(k) : 0, ph = b - floor(b);
                k->beat_lit = k->playing && k->bpm > 0 && (ph < 0.12 || ph > 0.97);
            }
            sceKernelSignalSema(k->play, 1);
        }
        /* events left (for deck B behind one for A, or a deck being loaded: dropped) */
        while (s_ev_tail != s_ev_head) {
            int i = (int)(s_ev[s_ev_tail] & 15);
            if (i < 2 && s_deck[i].state == ENG_READY && sceKernelPollSema(s_deck[i].play, 1) >= 0) {
                deck_event(&s_deck[i], (int)(s_ev[s_ev_tail] >> 4));
                sceKernelSignalSema(s_deck[i].play, 1);
            }
            s_ev_tail = (s_ev_tail + 1) & 63;
        }
        /* the mix */
        float x = s_xfade;
        float ga = x <= 0.5f ? 1 : cosf((x - 0.5f) * (float)M_PI), gb = x >= 0.5f ? 1 : cosf((0.5f - x) * (float)M_PI);
        float va = s_deck[0].knob[K_VOL], vb = s_deck[1].knob[K_VOL];
        float ma = live[0] ? va * va * ga : 0, mb = live[1] ? vb * vb * gb : 0;
        float pa = live[0] && s_deck[0].pfl, pb = live[1] && s_deck[1].pfl;
        int split = s_deck[0].pfl || s_deck[1].pfl;
        float mg = knob_curve(s_master[M_MAIN]), hg = knob_curve(s_master[M_PHONES]);
        float cm = s_master[M_CUEMIX], cue_w = fminf(1, 2 * (1 - cm)), main_w = fminf(1, 2 * cm);
        float peak[2] = {0, 0};
        int16_t *out = s_out[bi];
        bi ^= 1;
        for (int j = 0; j < n; j++) {
            float al = live[0] ? s_pre[0][j * 2] : 0, ar = live[0] ? s_pre[0][j * 2 + 1] : 0;
            float bl = live[1] ? s_pre[1][j * 2] : 0, br = live[1] ? s_pre[1][j * 2 + 1] : 0;
            float pk = fmaxf(fabsf(al), fabsf(ar)) * va * va;
            if (pk > peak[0]) peak[0] = pk;
            pk = fmaxf(fabsf(bl), fabsf(br)) * vb * vb;
            if (pk > peak[1]) peak[1] = pk;
            float ml = al * ma + bl * mb, mr = ar * ma + br * mb, L, R;
            if (split) {
                float mono = (ml + mr) * 0.5f;
                float cue = ((al + ar) * pa + (bl + br) * pb) * 0.5f;
                L = mono * mg;
                R = (cue * cue_w + mono * main_w) * hg;
            } else {
                L = ml * mg;
                R = mr * mg;
            }
            out[j * 2] = (int16_t)(soft(L) * 32767);
            out[j * 2 + 1] = (int16_t)(soft(R) * 32767);
        }
        for (int i = 0; i < 2; i++) {
            Deck *k = &s_deck[i];
            k->vu_peak = peak[i] > k->vu_peak ? peak[i] : k->vu_peak * 0.85f;
            int v = (int)(sqrtf(fminf(1, k->vu_peak)) * 127);
            k->vu = v;
        }
        /* the CPU: this thread's time is the mixing; the decode thread's waits are
         * counted by it, and taken here once a second */
        u32 used = sceKernelGetSystemTimeLow() - t0, block_us = (u32)n * 1000000u / OUT_RATE;
        int pct = (int)(used * 100 / block_us);
        if (pct > cpu_max) cpu_max = pct;
        sum_all += used;
        sum_len += block_us;
        if (++blocks >= OUT_RATE / n) { /* about a second: the averages, and the busiest block */
            u32 dec = s_t_dec, rd = s_t_read;
            s_t_dec = s_t_read = 0;
            s_cpu_peak = cpu_max;
            s_cpu_dec = (int)(dec * 100ull / sum_len);
            s_cpu_read = (int)(rd * 100ull / sum_len);
            s_cpu_mix = (int)(sum_all * 100ull / sum_len);
            cpu_max = blocks = 0;
            sum_all = sum_len = 0;
        }
        sceKernelDcacheWritebackRange(out, (size_t)n * 4);
        sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, out);
    }
    return 0;
}

/* the decoder restarted at track frame p, with frames before it dropped (for
 * the frames after a seek the decoder can't make yet: they're before p) */
static void restart_at(Deck *k, int p)
{
    Dec *d = &k->dec;
    int pre = p - 3 * (d->spf ? d->spf : 1152);
    if (pre < 0) pre = 0;
    double at = dec_seek(d, (int)((double)pre * 1000 / d->rate));
    k->drop = p - (int)at > 0 ? p - (int)at : 0;
    k->wpos = p;
    k->ended = d->ended;
    k->idle = 0;
}

/* the ring from rw_idx on is the track from rw_pos (the sound thread asked) */
static void redo(Deck *k)
{
    int g = k->rw_gen, x = k->rw_idx, p = k->rw_pos;
    if (x > k->w) p -= x - k->w, x = k->w; /* not decoded that far: from where it is */
    if (x < k->r + 2560) {
        k->rw_fail = 1; /* the sound thread is nearly there: it seeks instead */
    } else {
        int h = k->sp_tail; /* the splices before x stay */
        while (h != k->sp_head && k->sp[h].idx < x) h = (h + 1) & 7;
        k->sp_head = h;
        k->w = x;
        restart_at(k, p);
    }
    k->rw_done = g;
}

/* one more frame into the ring, looped (dl_*) and with frames dropped after a seek */
static int decode_more(Deck *k)
{
    int w0 = k->w, w = w0;
    int got = dec_unit(&k->dec, k->ring, &w);
    if (got > 0 && k->drop > 0) { /* before where it should start: out */
        int dd = k->drop < got ? k->drop : got;
        for (int j = 0; j < got - dd; j++) {
            int16_t *a = k->ring + ((w0 + j) & RMASK) * 2, *b = k->ring + ((w0 + dd + j) & RMASK) * 2;
            a[0] = b[0], a[1] = b[1];
        }
        w -= dd;
        k->drop -= dd;
        got -= dd;
    }
    /* a long loop: at its end, a splice, and the decoder back to its start
     * (the track's end before it, too) */
    int to_end = k->dl_e - k->wpos;
    if (k->dl_on && k->dl_e > k->dl_s && to_end >= 0 && (got >= to_end || got < 0)) {
        int keep = got < 0 ? 0 : to_end;
        w = w0 + keep;
        int h = k->sp_head, n = (h + 1) & 7;
        if (n != k->sp_tail) {
            k->sp[h].idx = w;
            k->sp[h].delta = k->dl_s - (k->wpos + keep);
            k->sp_head = n; /* before w moves on: the sound thread sees it in time */
        }
        k->w = w;
        restart_at(k, k->dl_s);
        return 1;
    }
    if (got > 0) k->wpos += got;
    k->w = w;
    return got;
}

/* keeps both rings full, a frame at a time per deck in turn, and does the seeks */
static int decode_thread(SceSize args, void *argp)
{
    while (!s_quit) {
        int did = 0;
        for (int i = 0; i < 2; i++) {
            Deck *k = &s_deck[i];
            if (k->state != ENG_READY || sceKernelPollSema(k->lock, 1) < 0) continue;
            if (k->state == ENG_READY) {
                int gen = k->seek_gen;
                if (gen != k->seek_done) {
                    /* the sound thread doesn't read the ring while seeking: empty it */
                    double at = dec_seek(&k->dec, (int)(k->seek_to * 1000 / k->dec.rate));
                    k->w = k->r;
                    k->wpos = (int)at;
                    k->drop = 0;
                    k->sp_head = k->sp_tail; /* (the ring is empty: no splices in it) */
                    k->rw_done = k->rw_gen;  /* nor anything to redo */
                    k->ended = k->dec.ended;
                    k->idle = 0;
                    k->seek_pos = at;
                    k->w_base = k->w;
                    k->pos_base = at;
                    k->dec.silence = 0;
                    k->silence = 0;
                    k->dec_sum = 0;
                    k->seek_done = gen;
                    did = 1;
                } else if (k->rw_done != k->rw_gen) {
                    redo(k);
                    did = 1;
                } else if (!k->ended && RING - (k->w - k->r + HIST) >= MAX_SAMPLES) {
                    int got = decode_more(k);
                    k->dec_sum = sceMp3GetSumDecodedSample(k->dec.handle);
                    k->silence = k->dec.silence;
                    if (got < 0 || (got == 0 && ++k->idle > 64)) k->ended = 1; /* the end (or a broken file) */
                    if (got > 0) k->idle = 0;
                    did = 1;
                }
            }
            sceKernelSignalSema(k->lock, 1);
        }
        if (!did) sceKernelDelayThread(2000); /* both full: a frame plays in 26 ms */
    }
    return 0;
}

/* hotcues kept per track: qew-cues.txt next to the grid cache, a line per track
 * "size hc1 hc2 hc3 hc4 path" (track frames, -1 none). The loader reads it, the
 * UI thread writes it when a deck's hotcues change. */
#define CUES_MAX 512
typedef struct { u32 size; int hc[HOTCUES]; char path[200]; } CueRec;
static CueRec s_cues[CUES_MAX];
static int s_ncues;
static char s_cue_file[300];
static SceUID s_cue_sema = -1;

static void cues_load(const char *grid_file)
{
    snprintf(s_cue_file, sizeof(s_cue_file), "%s", grid_file);
    char *sl = strrchr(s_cue_file, '/');
    strcpy(sl ? sl + 1 : s_cue_file, "qew-cues.txt");
    s_ncues = 0;
    SceUID fd = sceIoOpen(s_cue_file, PSP_O_RDONLY, 0);
    if (fd < 0) return;
    static char buf[64 * 1024];
    int n = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *l = buf; *l && s_ncues < CUES_MAX;) {
        char *e = strchr(l, '\n');
        if (e) *e = 0;
        CueRec *c = &s_cues[s_ncues];
        int used = 0;
        if (sscanf(l, "%u %d %d %d %d %n", (unsigned *)&c->size, &c->hc[0], &c->hc[1], &c->hc[2], &c->hc[3], &used) == 5 && used) {
            snprintf(c->path, sizeof(c->path), "%s", l + used);
            s_ncues++;
        }
        if (!e) break;
        l = e + 1;
    }
}

static CueRec *cue_find(const char *path, u32 size)
{
    for (int i = 0; i < s_ncues; i++)
        if (s_cues[i].size == size && !strncmp(s_cues[i].path, path, sizeof(s_cues[i].path) - 1)) return &s_cues[i];
    return NULL;
}

static void cues_get(const char *path, u32 size, double *hc)
{
    sceKernelWaitSema(s_cue_sema, 1, NULL);
    CueRec *c = cue_find(path, size);
    for (int n = 0; n < HOTCUES; n++) hc[n] = c && c->hc[n] >= 0 ? c->hc[n] : -1;
    sceKernelSignalSema(s_cue_sema, 1);
}

/* (the UI thread) the deck's hotcues into the table and the file */
static void cues_put(const char *path, u32 size, const double *hc)
{
    sceKernelWaitSema(s_cue_sema, 1, NULL);
    CueRec *c = cue_find(path, size);
    if (!c) {
        if (s_ncues == CUES_MAX) memmove(s_cues, s_cues + 1, sizeof(s_cues[0]) * --s_ncues); /* the oldest goes */
        c = &s_cues[s_ncues++];
        c->size = size;
        snprintf(c->path, sizeof(c->path), "%s", path);
    }
    for (int n = 0; n < HOTCUES; n++) c->hc[n] = hc[n] >= 0 ? (int)hc[n] : -1;
    SceUID fd = sceIoOpen(s_cue_file, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd >= 0) {
        char l[300];
        for (int i = 0; i < s_ncues; i++) {
            int len = snprintf(l, sizeof(l), "%u %d %d %d %d %s\n", (unsigned)s_cues[i].size, s_cues[i].hc[0], s_cues[i].hc[1],
                               s_cues[i].hc[2], s_cues[i].hc[3], s_cues[i].path);
            sceIoWrite(fd, l, len);
        }
        sceIoClose(fd);
    }
    sceKernelSignalSema(s_cue_sema, 1);
}

static void title_of(char *t, int n, const char *path)
{
    const char *s = strrchr(path, '/');
    s = s ? s + 1 : path;
    const char *dot = strrchr(s, '.');
    int o = 0;
    for (; *s && s != dot && o < n - 1; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x80 && c < 0xC0) continue; /* the rest of a UTF-8 letter */
        t[o++] = c >= 32 && c < 127 ? (char)c : '?'; /* the font is ASCII */
    }
    t[o] = 0;
}

/* the deck's beat grid: from the cache, or worked out from ~20 s of the middle
 * (the deck's own decoder, before it plays; then back to the start) */
static void find_grid(Deck *k, const char *path, int seq)
{
    Dec *d = &k->dec;
    float bpm = 0;
    double first = 0;
    if (bpm_cache_get(path, d->size, &bpm, &first) != 0) {
        k->state = ENG_ANALYSING;
        float tag = bpm_tag(d->fd);
        bpm_begin(d->rate, d->cbr_bytes > 0);
        for (int part = 0; part < BPM_WINDOWS && k->want_seq == seq; part++) {
            /* at 20 %, 45 % and 70 % of the track; a short one just from the start */
            int long_one = d->duration_ms > 60000;
            if (part && !long_one) break;
            bpm_window(dec_seek(d, long_one ? (int)(d->duration_ms * (0.2 + 0.25 * part)) : 0));
            int w, idle = 0;
            /* (another track asked for on this deck meanwhile: stop, it's not wanted) */
            while (bpm_frames_wanted() > 0 && !s_quit && k->want_seq == seq && idle < 64) {
                w = 0;
                int got = dec_unit(d, k->ring, &w); /* into the (still unused) ring's start */
                if (got < 0) break;
                if (got == 0) idle++;
                else idle = 0, bpm_feed(k->ring, got);
            }
        }
        if (k->want_seq == seq && bpm_finish(tag, &bpm, &first) == 0) bpm_cache_put(path, d->size, bpm, first);
        else bpm = 0;
        dec_seek(d, 0);
    }
    k->first = first;
    k->period = bpm > 0 ? (double)d->rate * 60 / bpm : 1;
    k->bpm = bpm;
}

static volatile int s_am_on;

/* Automix: where the music starts and ends. The first and last 15 s are decoded
 * (the deck's own decoder, before it plays); in 1024-frame pieces, the first and
 * the last one at least a tenth of the loudest there (-20 dB): leading
 * silence, and a fade out or silence at the end, are left out. */
static double edge(Deck *k, int from_ms, int last, int seq)
{
    Dec *d = &k->dec;
    double at = dec_seek(d, from_ms);
    static int peak[1024]; /* per piece: 15 s at 48 kHz is ~700 */
    int pieces = 0, frames = 0, idle = 0, cur = 0, in = 0;
    while (pieces < 1024 && !s_quit && k->want_seq == seq && idle < 64 && frames < d->rate * 15) {
        int w = 0;
        int got = dec_unit(d, k->ring, &w);
        if (got < 0) break;
        if (got == 0) { idle++; continue; }
        idle = 0;
        for (int i = 0; i < got && pieces < 1024; i++) {
            int a = abs(k->ring[i * 2]), b = abs(k->ring[i * 2 + 1]);
            if (a > cur) cur = a;
            if (b > cur) cur = b;
            if (++in == 1024) peak[pieces++] = cur, cur = in = 0;
        }
        frames += got;
    }
    if (in) peak[pieces++] = cur;
    int top = 0;
    for (int i = 0; i < pieces; i++) if (peak[i] > top) top = peak[i];
    if (top < 300) return -1; /* (silent all through: nothing to go by) */
    int i = last ? pieces - 1 : 0;
    while (i >= 0 && i < pieces && peak[i] * 10 < top) i += last ? -1 : 1;
    return at + (double)(i + (last ? 1 : 0)) * 1024;
}

static void find_edges(Deck *k, int seq)
{
    Dec *d = &k->dec;
    k->intro = k->outro = -1;
    if (d->duration_ms < 40000) return; /* short: the whole track */
    k->outro = edge(k, d->duration_ms - 15000, 1, seq);
    k->intro = edge(k, 0, 0, seq);
    dec_seek(d, 0);
}

static int load_thread(SceSize args, void *argp)
{
    while (!s_quit) {
        sceKernelWaitSema(s_load_sema, 1, NULL);
        for (int i = 0; i < 2 && !s_quit; i++) {
            Deck *k = &s_deck[i];
            int seq = k->want_seq;
            if (seq == k->done_seq) continue;
            char path[256];
            snprintf(path, sizeof(path), "%s", k->want);
            int eject = k->want_eject;
            k->state = eject ? ENG_EMPTY : ENG_LOADING;
            sceKernelWaitSema(k->lock, 1, NULL); /* the decode thread is off it */
            sceKernelWaitSema(k->play, 1, NULL); /* and the sound thread */
            k->playing = k->cue_hold = 0;
            dec_close(&k->dec);
            k->w = k->r = k->r_min = 0;
            k->kl_was = 0;
            k->scratching = k->touch = 0;
            k->jog_bend = 0;
            k->skip_to = -1;
            for (int n = 0; n < HOTCUES; n++) k->hc[n] = -1;
            k->hc_held = k->hold_src = 0;
            k->loop_on = 0;
            k->lp_s = k->lp_e = 0;
            k->sp_head = k->sp_tail = k->sp_last = 0;
            k->dl_on = 0;
            k->rw_done = k->rw_gen;
            k->rw_fail = 0;
            k->wpos = k->drop = 0;
            k->since = DIP;
            k->ended = 0;
            k->idle = 0;
            k->seek_done = k->seek_gen;
            k->seek_pos = -1;
            k->eq_on = 0;
            k->w_base = 0;
            k->pos_base = 0;
            k->dec_sum = k->silence = k->underruns = 0;
            k->pend = PEND_NONE;
            k->ramp = 0;
            k->title[0] = 0;
            k->bpm = 0;
            k->first = 0;
            k->period = 1;
            k->mult = 1;
            k->phase_off = 0;
            k->was_nudging = 0;
            k->beat_lit = 0;
            k->pos = k->cue = 0;
            k->frac = 0;
            k->pos14 = 0;
            k->dur_s = 0;
            k->cue_lit = 0;
            bq_clear(&k->lo);
            bq_clear(&k->hi);
            bq_clear(&k->flt);
            int st = ENG_EMPTY;
            if (!eject) {
                title_of(k->title, sizeof(k->title), path);
                snprintf(k->path, sizeof(k->path), "%s", path);
                if (dec_open(&k->dec, path) == 0) {
                    k->dur_s = k->dec.duration_ms / 1000;
                    k->cue_lit = 1;
                    find_grid(k, path, seq);
                    k->intro = k->outro = -1;
                    if (s_am_on) find_edges(k, seq);
                    cues_get(path, k->dec.size, k->hc);
                    st = ENG_READY;
                } else {
                    st = ENG_FAILED;
                }
            }
            k->state = st;
            sceKernelSignalSema(k->play, 1);
            sceKernelSignalSema(k->lock, 1);
            k->done_seq = seq;
        }
    }
    return 0;
}

/* ------------------------------------------------------------- outside */

int engine_start(const char *bpm_file, char *err, int errn)
{
    if (s_started) return 0;
    bpm_cache_load(bpm_file);
    fx_init();
    if (s_cue_sema < 0) s_cue_sema = sceKernelCreateSema("qew_cues", 0, 1, 1, NULL);
    cues_load(bpm_file);
    if (sceKernelGetCompiledSdkVersion() == 0)
        sceKernelSetCompiledSdkVersion(0x06060010); /* or sceMp3 only takes 44.1 kHz */
    int r = sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    if (r < 0 && (u32)r != ALREADY_LOADED && (u32)r != ALREADY_LOADED2) {
        snprintf(err, errn, "MP3 decoder: avcodec %08x", (unsigned)r);
        return -1;
    }
    r = sceUtilityLoadModule(PSP_MODULE_AV_MP3);
    if (r < 0 && (u32)r != ALREADY_LOADED && (u32)r != ALREADY_LOADED2) {
        snprintf(err, errn, "MP3 decoder: mp3 %08x", (unsigned)r);
        return -1;
    }
    if ((r = sceMp3InitResource()) < 0) {
        snprintf(err, errn, "MP3 decoder: init %08x", (unsigned)r);
        return -1;
    }
    static const int sizes[] = {1024, 2048};
    s_block = 0;
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]) && !s_block; i++)
        if (sceAudioSRCChReserve(sizes[i], OUT_RATE, 2) >= 0) s_block = sizes[i];
    if (!s_block) {
        snprintf(err, errn, "sound output: no channel");
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        Deck *k = &s_deck[i];
        memset(k, 0, sizeof(*k));
        k->dec.slot = i;
        k->dec.fd = k->dec.handle = -1;
        k->ring = s_ring[i];
        k->seek_pos = -1;
        k->skip_to = -1;
        for (int n = 0; n < HOTCUES; n++) k->hc[n] = -1;
        k->loop32 = 4 * 32;
        k->since = DIP;
        for (int n = 0; n < K_COUNT; n++) k->knob[n] = 0.5f;
        k->knob[K_VOL] = 1;
        bq_set(&k->lo, 0, 250);
        bq_set(&k->hi, 1, 2500);
        k->lock = sceKernelCreateSema(i ? "qew_dec_b" : "qew_dec_a", 0, 1, 1, NULL);
        k->play = sceKernelCreateSema(i ? "qew_play_b" : "qew_play_a", 0, 1, 1, NULL);
    }
    s_quit = 0;
    s_load_sema = sceKernelCreateSema("qew_load", 0, 0, 8, NULL);
    /* sound, then decode, then the loader, all above the UI (0x20) */
    s_snd_thread = sceKernelCreateThread("qew_sound", sound_thread, 0x12, 0x8000, PSP_THREAD_ATTR_USER, NULL);
    s_dec_thread = sceKernelCreateThread("qew_decode", decode_thread, 0x14, 0x8000, PSP_THREAD_ATTR_USER, NULL);
    s_load_thread = sceKernelCreateThread("qew_load", load_thread, 0x18, 0x8000, PSP_THREAD_ATTR_USER, NULL);
    if (s_snd_thread < 0 || s_dec_thread < 0 || s_load_thread < 0) {
        snprintf(err, errn, "threads: %08x %08x %08x", (unsigned)s_snd_thread, (unsigned)s_dec_thread, (unsigned)s_load_thread);
        return -1;
    }
    sceKernelStartThread(s_snd_thread, 0, NULL);
    sceKernelStartThread(s_dec_thread, 0, NULL);
    sceKernelStartThread(s_load_thread, 0, NULL);
    s_started = 1;
    return 0;
}

void engine_stop(void)
{
    if (!s_started) return;
    s_quit = 1;
    sceKernelSignalSema(s_load_sema, 1);
    SceUInt timeout = 500000;
    sceKernelWaitThreadEnd(s_snd_thread, &timeout);
    timeout = 500000;
    sceKernelWaitThreadEnd(s_dec_thread, &timeout);
    timeout = 2000000;
    sceKernelWaitThreadEnd(s_load_thread, &timeout);
    for (int i = 0; i < 2; i++) dec_close(&s_deck[i].dec);
    for (int i = 0; i < 100 && sceAudioSRCChRelease() < 0; i++) sceKernelDelayThread(10000);
    sceMp3TermResource();
    s_started = 0;
}

static void am_off(void);

static void deck_load(int d, const char *path)
{
    if (d < 0 || d > 1 || !s_started) return;
    Deck *k = &s_deck[d];
    k->want_eject = path == NULL;
    snprintf(k->want, sizeof(k->want), "%s", path ? path : "");
    k->want_seq++;
    sceKernelSignalSema(s_load_sema, 1);
}

void engine_load(int d, const char *path)
{
    am_off(); /* a track loaded by hand: Automix lets go */
    deck_load(d, path);
}

const char *engine_title(int d) { return d >= 0 && d < 2 ? s_deck[d].title : ""; }
int engine_state(int d) { return d >= 0 && d < 2 ? s_deck[d].state : ENG_EMPTY; }
void engine_cpu(int *mix, int *dec, int *read, int *peak)
{
    *mix = s_cpu_mix;
    *dec = s_cpu_dec;
    *read = s_cpu_read;
    *peak = s_cpu_peak;
}

static float turn(float p, unsigned v) /* a relative knob step: 1/64 of the way per step */
{
    int steps = v < 64 ? (int)v : (int)v - 128;
    p += steps / 64.0f;
    return p < 0 ? 0 : p > 1 ? 1 : p;
}

void engine_midi(unsigned status, unsigned d1, unsigned d2)
{
    unsigned type = status & 0xF0, ch = status & 0x0F;
    int on = type == 0x90 && d2 > 0, off = type == 0x80 || (type == 0x90 && d2 == 0);
    /* the crossfader, play, cue, a hotcue or a jump by hand: Automix lets go */
    if ((ch == 0 && type == 0xB0 && d1 == P_XFADE) ||
        (on && ch < 2 && (d1 == P_PLAY || d1 == P_CUE || (d1 >= P_HOTCUE && d1 < P_HOTCUE + HOTCUES) ||
                          d1 == P_JUMP_BACK || d1 == P_JUMP_FWD || d1 == P_RELOOP || d1 == P_EJECT)))
        am_off();
    if (ch == 0 && type == 0xB0) {
        if (d1 == P_XFADE) { s_xfade = d2 / 127.0f; return; }
        if (d1 >= P_MKNOB && d1 < P_MKNOB + M_COUNT) { s_master[d1 - P_MKNOB] = turn(s_master[d1 - P_MKNOB], d2); return; }
    }
    if (ch == 0 && on && d1 >= P_MKNOB && d1 < P_MKNOB + M_COUNT) { s_master[d1 - P_MKNOB] = 0.5f; return; }
    if (fx_midi(type, ch, d1, d2, on)) return;
    if (ch > 1) return;
    Deck *k = &s_deck[ch];
    if (type == 0xB0) {
        if (d1 >= P_KNOB && d1 < P_KNOB + K_COUNT) k->knob[d1 - P_KNOB] = turn(k->knob[d1 - P_KNOB], d2);
        else if (d1 == P_NUDGE) {
            float s = ((int)d2 - 64) / 63.0f;
            s = s < -1 ? -1 : s > 1 ? 1 : s;
            k->nudge = (s < 0 ? -1 : 1) * s * s * NUDGE_MAX;
        } else if (d1 == P_PLATTER) {
            k->ticks_in += d2 < 64 ? (int)d2 : (int)d2 - 128;
        } else if (d1 == P_TEMPO_MOVE) {
            int l = leader_for(ch); /* a follower's tempo is its leader's: that one moves */
            Deck *t = l >= 0 ? &s_deck[l] : k;
            int v = t->tempo + (d2 < 64 ? (int)d2 : (int)d2 - 128);
            int range = abs(t->tempo) > TEMPO_RANGE ? abs(t->tempo) : TEMPO_RANGE; /* sync may have gone further */
            t->tempo = v < -range ? -range : v > range ? range : v;
        }
        return;
    }
    if (on && d1 >= P_KNOB && d1 < P_KNOB + K_COUNT) {
        k->knob[d1 - P_KNOB] = d1 - P_KNOB == K_VOL ? 1 : 0.5f;
        return;
    }
    if (on && d1 == P_SYNC) post(ch, EV_SYNC);
    else if (on && d1 == P_LEADER) {
        k->leader = !k->leader;
        if (k->leader) s_deck[!ch].leader = 0;
    } else if (on && d1 == P_PLAY) post(ch, EV_PLAY);
    else if (on && d1 == P_CUE) post(ch, EV_CUE_DOWN);
    else if (off && d1 == P_CUE) post(ch, EV_CUE_UP);
    else if (on && d1 == P_PFL) k->pfl = !k->pfl;
    else if (on && d1 == P_KEYLOCK) k->keylock = !k->keylock;
    else if (d1 == P_TOUCH && (on || off)) k->touch = on;
    else if (on && d1 == P_TEMPO_ZERO) {
        int l = leader_for(ch);
        s_deck[l >= 0 ? l : (int)ch].tempo = 0; /* a follower's tempo is its leader's */
    }
    else if (on && d1 == P_EJECT) engine_load(ch, NULL);
    else if (d1 >= P_HOTCUE && d1 < P_HOTCUE + HOTCUES && (on || off)) post(ch, (on ? EV_HC_DOWN : EV_HC_UP) + d1 - P_HOTCUE);
    else if (on && d1 >= P_HOTCUE_CLR && d1 < P_HOTCUE_CLR + HOTCUES) post(ch, EV_HC_CLR + d1 - P_HOTCUE_CLR);
    else if (on && d1 >= P_LOOP && d1 <= P_JUMP_FWD) post(ch, EV_LOOP + d1 - P_LOOP);
}

/* ------------------------------------------------------------- Automix */

/* Like Mixxx's Auto DJ: a list of tracks, each played into the next. The next
 * one is loaded on the other deck (its BPM and where its music starts and ends
 * found meanwhile), cued on its first beat and synced to the playing one; MIX
 * beats before the playing one's music ends it comes in and the crossfader
 * goes over to it; then the old one stops, and the new one glides back to its
 * own tempo. Tracks whose tempos are too far apart, or without a beat grid,
 * get a plain crossfade (PLAIN_S). Runs in the UI thread (engine_feedback). */
#define AM_MAX 512
#define AM_MIX 16       /* beats */
#define AM_PLAIN_S 8    /* s */
#define AM_GLIDE 32     /* beats to get back to its own tempo */
#define AM_FAR 0.10f    /* tempos further apart than this: a plain crossfade */
enum { AM_OFF, AM_FIRST, AM_LOAD, AM_WAIT, AM_READY, AM_MIX_ON, AM_LAST };
static char s_am_list[AM_MAX][256];
static int s_am_n, s_am_next, s_am_phase, s_am_cur;
static double s_am_start, s_am_len; /* the mix: from the playing deck's frame, for this many of its frames */
static int s_am_beat;               /* the mix goes by the beat (synced) */
static float s_am_x0;               /* the crossfader when the mix began */
static int s_am_glide = -1;         /* the deck gliding back to its own tempo */
static float s_am_glide_v, s_am_glide_step; /* its tempo (1/100 %) as it glides, per UI frame */

static void am_off(void)
{
    s_am_on = 0;
    s_am_phase = AM_OFF;
    s_am_glide = -1;
}

void engine_automix(const char *const *paths, int n, int shuffle)
{
    am_off();
    if (!s_started || n <= 0 || !paths) return;
    s_am_n = n > AM_MAX ? AM_MAX : n;
    for (int i = 0; i < s_am_n; i++) snprintf(s_am_list[i], sizeof(s_am_list[i]), "%s", paths[i]);
    if (shuffle) { /* the first stays first */
        srand(sceKernelGetSystemTimeLow());
        static char t[256];
        for (int i = s_am_n - 1; i > 1; i--) {
            int j = 1 + rand() % i;
            memcpy(t, s_am_list[i], 256), memcpy(s_am_list[i], s_am_list[j], 256), memcpy(s_am_list[j], t, 256);
        }
    }
    s_am_next = 0;
    s_am_on = 1;
    /* a deck playing (and the other not): it goes on, the list comes after it */
    int a = s_deck[0].playing && s_deck[0].state == ENG_READY, b = s_deck[1].playing && s_deck[1].state == ENG_READY;
    if (a != b) {
        s_am_cur = a ? 0 : 1;
        s_am_phase = AM_LOAD;
    } else {
        s_am_cur = 0;
        s_am_phase = AM_FIRST;
        deck_load(0, s_am_list[s_am_next++]);
    }
}

int engine_automix_on(void) { return s_am_on; }

static double am_total(Deck *k) { return (double)k->dec.duration_ms * k->dec.rate / 1000; }
static double am_outro(Deck *k) { return k->outro > 0 ? k->outro : am_total(k); }

/* the deck's first beat of music (or where the music starts) */
static double am_intro(Deck *k)
{
    double in = k->intro > 0 ? k->intro : 0;
    if (k->bpm <= 0) return in;
    double b = k->first + floor((in - k->first) / k->period) * k->period;
    return b < 0 ? b + k->period : b;
}

/* the mix: when the playing deck c hands over to n, how long, by the beat or not */
static void am_plan(Deck *c, Deck *n)
{
    double end = am_outro(c), here = c->pos + c->frac;
    float ratio = c->bpm > 0 && n->bpm > 0 ? c->bpm * c->speed / n->bpm : 0;
    while (ratio > 1.4142f) ratio /= 2;
    while (ratio > 0 && ratio < 0.7071f) ratio *= 2;
    s_am_beat = ratio > 0 && fabsf(ratio - 1) <= AM_FAR;
    if (s_am_beat) {
        double last = c->first + floor((end - c->first) / c->period) * c->period; /* the last beat of its music */
        s_am_len = AM_MIX * c->period;
        s_am_start = last - s_am_len;
    } else {
        s_am_len = AM_PLAIN_S * c->dec.rate;
        s_am_start = end - s_am_len;
    }
    if (s_am_start < here) { /* (short, or ready late: from now, to where its music ends) */
        s_am_start = here;
        s_am_len = end - here > c->dec.rate ? end - here : c->dec.rate;
    }
}

static void am_tick(void)
{
    if (!s_am_on) return;
    int c = s_am_cur, o = !c;
    Deck *C = &s_deck[c], *O = &s_deck[o];
    /* the last mix's new deck: back to its own tempo, a little each frame */
    if (s_am_glide >= 0) {
        Deck *G = &s_deck[s_am_glide];
        float v = s_am_glide_v;
        v = v > 0 ? fmaxf(0, v - s_am_glide_step) : fminf(0, v + s_am_glide_step);
        s_am_glide_v = v;
        G->tempo = (int)lrintf(v);
        if (v == 0) s_am_glide = -1;
    }
    switch (s_am_phase) {
    case AM_FIRST: /* the first track: on deck A, from its first beat, all A */
        if (C->want_seq != C->done_seq) return;
        if (C->state != ENG_READY) { /* (it didn't open: the next one) */
            if (C->state == ENG_LOADING || C->state == ENG_ANALYSING) return;
            if (s_am_next >= s_am_n) { am_off(); return; }
            deck_load(c, s_am_list[s_am_next++]);
            return;
        }
        C->sync = 0;
        C->tempo = 0;
        C->cue = am_intro(C);
        post(c, EV_AM_PREP);
        post(c, EV_PLAY);
        s_xfade = c ? 1 : 0;
        s_am_phase = AM_LOAD;
        return;
    case AM_LOAD: /* the next track onto the other deck */
        if (s_am_next >= s_am_n) { s_am_phase = AM_LAST; return; }
        deck_load(o, s_am_list[s_am_next++]);
        s_am_phase = AM_WAIT;
        return;
    case AM_WAIT:
        if (O->want_seq != O->done_seq) return;
        if (O->state == ENG_FAILED || O->state == ENG_EMPTY) { s_am_phase = AM_LOAD; return; } /* (on to the one after) */
        if (O->state != ENG_READY) return;
        O->cue = am_intro(O);
        post(o, EV_AM_PREP);
        O->tempo = 0;
        O->leader = C->leader = 0;
        C->sync = 0;
        am_plan(C, O);
        if (s_am_beat) { /* it follows the playing one */
            O->sync = 1;
            O->sync_t = ++s_sync_count;
        } else {
            O->sync = 0;
        }
        s_am_phase = AM_READY;
        return;
    case AM_READY:
        if (C->pos + C->frac >= s_am_start || !C->playing) {
            post(o, EV_PLAY); /* (synced: onto the playing one's beat) */
            s_am_x0 = s_xfade;
            if (!C->playing) s_am_len = 1; /* it ended early: straight over */
            s_am_phase = AM_MIX_ON;
        }
        return;
    case AM_MIX_ON: {
        float t = C->playing ? (float)((C->pos + C->frac - s_am_start) / s_am_len) : 1;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        float to = o ? 1 : 0;
        s_xfade = s_am_x0 + (to - s_am_x0) * t;
        if (t < 1) return;
        if (C->playing) post(c, EV_PLAY); /* the old one stops (with its fade) */
        if (O->sync) { /* on its own now: from the tempo it has, back to its own */
            O->sync = 0;
            s_am_glide = o;
            s_am_glide_v = (float)O->tempo;
            float frames = O->bpm > 0 ? AM_GLIDE * 60.0f / O->bpm * 60 : 60; /* (UI frames, 60 a second) */
            s_am_glide_step = fabsf(s_am_glide_v) / frames;
        }
        s_am_cur = o;
        s_am_phase = AM_LOAD;
        return;
    }
    case AM_LAST: /* nothing more: done when the last one stops */
        if (!C->playing) am_off();
        return;
    }
}

/* for the top bar: what Automix is doing */
const char *engine_automix_text(void)
{
    static char t[96];
    if (!s_am_on) return NULL;
    Deck *C = &s_deck[s_am_cur], *O = &s_deck[!s_am_cur];
    char name[24]; /* (the top bar has room for about this much) */
    snprintf(name, sizeof(name), "%.23s", O->title);
    if (s_am_phase == AM_READY) {
        double left = (s_am_start - C->pos - C->frac) / (C->dec.rate * (C->speed > 0.1f ? C->speed : 1));
        int sec = left > 0 ? (int)left : 0;
        snprintf(t, sizeof(t), "Automix  %d:%02d  %s", sec / 60, sec % 60, name);
    } else if (s_am_phase == AM_MIX_ON) {
        snprintf(t, sizeof(t), "Automix  into %s", name);
    } else if (s_am_phase == AM_LAST) {
        snprintf(t, sizeof(t), "Automix  last track");
    } else {
        snprintf(t, sizeof(t), "Automix  getting the next one");
    }
    return t;
}

/* ------------------------------------------------------------- feedback */

static int s_last[2][2][128]; /* [channel][note 0 / CC 1][number], sent + 1 (0 = never) */
static void (*s_fb)(unsigned);

static void put(int ch, int cc, int d1, int v)
{
    if (s_last[ch][cc][d1] == v + 1) return;
    s_last[ch][cc][d1] = v + 1;
    s_fb((unsigned)((cc ? 0xB0 : 0x90) | ch) << 8 | (unsigned)d1 << 16 | (unsigned)(v & 0x7F) << 24);
}

static void put14(int ch, int hi, int lo, int v)
{
    if (s_last[ch][1][lo] == v + 1) return;
    s_last[ch][1][lo] = v + 1;
    s_last[ch][1][hi] = 0;
    s_fb((unsigned)(0xB0 | ch) << 8 | (unsigned)hi << 16 | (unsigned)((v >> 7) & 0x7F) << 24);
    s_fb((unsigned)(0xB0 | ch) << 8 | (unsigned)lo << 16 | (unsigned)(v & 0x7F) << 24);
}

/* the sync log: with a debug/ folder in dir, 4 lines a second of what each deck
 * is doing, to debug/sync.log (written from the UI thread, every 2 s) */
void engine_log(const char *dir)
{
    static char buf[8192];
    static int len, frames, off;
    static float t;
    if (off) return;
    t += 1 / 60.0f;
    if (++frames % 15) return;
    char *o = buf + len;
    int room = (int)sizeof(buf) - len;
    int n = snprintf(o, room, "%7.2f", t);
    for (int i = 0; i < 2 && n < room; i++) {
        Deck *k = &s_deck[i];
        double b = k->bpm > 0 ? beats(k) : 0;
        int l = leader_for(i);
        int mis = (k->w - k->w_base) - k->silence - k->dec_sum;
        n += snprintf(o + n, room - n, " | %c %s bpm %.2f sp %.5f pos %.0f ph %.3f fill %d mis %d sil %d dry %d sync %d%s gap %+.3f off %+.3f kl %d %+.0f",
                      'A' + i, k->playing ? "PLAY" : "stop", k->bpm, k->speed + k->nudge, k->pos, b - floor(b),
                      k->w - k->r, mis, k->silence, k->underruns, k->sync, l >= 0 ? "(follows)" : "",
                      l >= 0 ? phase_gap(i, 0) : 0.0, k->phase_off, k->keylock, k->keylock ? k->kl_a.i + k->kl_a.f - k->r - k->frac : 0.0f);
    }
    if (n < room) n += snprintf(o + n, room - n, "\n");
    len += n < room ? n : room - 1;
    if (frames % 120 && len < (int)sizeof(buf) - 600) return;
    char p[320];
    snprintf(p, sizeof(p), "%sdebug/sync.log", dir);
    SceUID fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd < 0) { off = 1; return; } /* no debug folder: no log */
    sceIoWrite(fd, buf, len);
    sceIoClose(fd);
    len = 0;
}

void engine_feedback(void (*fb)(unsigned v))
{
    s_fb = fb;
    am_tick();
    for (int ch = 0; ch < 2; ch++) {
        Deck *k = &s_deck[ch];
        int ready = k->state == ENG_READY;
        put(ch, 0, P_PLAY, k->playing && ready ? 127 : 0);
        put(ch, 0, P_CUE, k->cue_lit && ready ? 127 : 0);
        put(ch, 0, P_PFL, k->pfl ? 127 : 0);
        put(ch, 0, P_SYNC, k->sync ? 127 : 0);
        put(ch, 0, P_LEADER, k->leader ? 127 : 0);
        put(ch, 0, P_KEYLOCK, k->keylock ? 127 : 0);
        put(ch, 0, P_LOOP, ready && k->loop_on ? 127 : 0);
        put14(ch, P_LOOP_HI, P_LOOP_LO, k->loop32);
        put14(ch, P_JUMP_HI, P_JUMP_LO, JUMP32);
        /* hotcues: Mixxx's default colours (red, green, blue, yellow) */
        static const u32 HC_RGB[HOTCUES] = {0xC50A08, 0x32BE44, 0x0044FF, 0xF8D200};
        double total = k->dec.rate > 0 ? (double)k->dec.duration_ms * k->dec.rate / 1000 : 0;
        for (int n = 0; n < HOTCUES; n++) {
            int set = ready && k->hc[n] >= 0;
            put(ch, 0, P_HOTCUE + n, !set ? 0 : (k->hc_held >> n & 1) ? 127 : 64);
            put(ch, 1, P_HC_COLOR + 4 * n, HC_RGB[n] >> 17 & 0x7F);
            put(ch, 1, P_HC_COLOR + 4 * n + 1, HC_RGB[n] >> 9 & 0x7F);
            put(ch, 1, P_HC_COLOR + 4 * n + 2, HC_RGB[n] >> 1 & 0x7F);
            int hp = set && total > 0 ? (int)(k->hc[n] / total * 16383) : 0;
            put14(ch, P_HC_POS + 2 * n, P_HC_POS + 2 * n + 1, hp < 0 ? 0 : hp > 16383 ? 16383 : hp);
        }
        if (k->hc_dirty && ready) { /* saved for next time */
            k->hc_dirty = 0;
            cues_put(k->path, k->dec.size, k->hc);
        }
        put(ch, 0, P_BEAT, ready && k->beat_lit ? 127 : 0);
        for (int n = 0; n < K_COUNT; n++) put(ch, 1, P_KNOB + n, (int)(k->knob[n] * 127 + 0.5f));
        put(ch, 1, P_VU, ready ? k->vu : 0);
        put14(ch, P_POS_HI, P_POS_LO, ready ? k->pos14 : 0);
        put14(ch, P_DUR_HI, P_DUR_LO, ready ? k->dur_s : 0);
        put14(ch, P_TEMPO_HI, P_TEMPO_LO, k->tempo + 8192);
        int b10 = ready && k->bpm > 0 ? (int)lrintf(k->bpm * (1 + k->tempo / 10000.0f) * 10) : 0;
        put14(ch, P_BPM_HI, P_BPM_LO, b10 > 16383 ? 16383 : b10);
    }
    put(0, 1, P_XFADE, (int)(s_xfade * 127 + 0.5f));
    for (int m = 0; m < M_COUNT; m++) put(0, 1, P_MKNOB + m, (int)(s_master[m] * 127 + 0.5f));
    fx_feedback();
}
