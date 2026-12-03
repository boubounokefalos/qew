/* Qew - the PSP as a USB-MIDI controller for Mixxx (transport + mixer).
 *
 * The PSP shows up on the PC as a standard MIDI device (prx/usbmidi), so no
 * program is needed there; Mixxx gets the mapping in mixxx/. Messages:
 * src/proto.h. Drawing: src/gfx.c (sceGu, atlas baked by tools/bake_atlas.py).
 *
 * The screen: the two decks outside, the mixer in the
 * middle. Each deck's buttons are laid out like the PSP's face buttons; each
 * channel strip lists its knobs top to bottom, so the D-pad walks it as drawn.
 *
 * Controls
 *   L / R           work on deck A / deck B
 *   START           switch page: Mixer / Performance / Library / FX / Vinyl
 *  Mixer page
 *   triangle square circle cross   sync, cue, PFL, play of that deck
 *   Up / Down       choose in the channel strip: gain, high, mid, low, filter, volume;
 *                   then the shared ones under the crossfader: cue mix, phones, main
 *   Left / Right    turn it (hold to keep turning)
 *   SELECT + Left/Right   reset it (EQ/filter to the middle, volume to full)
 *   SELECT + triangle / circle   sync leader / key lock on or off
 *  Performance page
 *   triangle circle cross square   hotcues 1-4 (clockwise from the top);
 *                   SELECT + button deletes one
 *   Left / Right    loop on/off, reloop      Up / Down   loop x2, loop /2
 *   SELECT + Left/Right   beat jump back / forward
 *  Library page (Mixxx's window shows the names: scripts can't read them)
 *   Up / Down       move (hold to keep moving; SELECT: 10 at a time)
 *   Left / Right    the sidebar / the track list
 *   cross           sidebar: open; tracks: load to the deck
 *   circle          back to the sidebar   square  preview on/off   triangle  eject the deck
 *  FX page (effect units 1 and 2; which effects is Mixxx's choice)
 *   L / R           also pick the unit: FX 1 (deck A's side) / FX 2 (deck B's)
 *   square / circle FX 1 / FX 2 on or off for the deck
 *   Up / Down       choose in that unit: mix, meta, effects 1-3
 *                   (SELECT on an effect: load the next / previous effect there)
 *   Left / Right    turn the knob, or the effect's own knob (SELECT: reset it)
 *   cross           effect: on/off;  SELECT + cross: the whole unit on/off
 *   triangle        that unit's next chain preset (SELECT: previous)
 *  Vinyl page (the decks as records; face buttons as on the Mixer page)
 *   stick round in circles   turn the focused deck's record (clockwise = forward):
 *                   bend it while it plays, seek while paused
 *   hold L / R      hand on deck A's / B's record: the stick scratches it;
 *                   let go and it spins back up      SELECT: 4x faster (seek)
 *   Left / Right    crossfader cut: only A / only B while held
 *   Up / Down       beat jump forward / back
 *  All pages (the stick only on the others)
 *   SELECT + stick up/down   lasting tempo change (faster the further it's pushed)
 *   SELECT + START  tempo back to 0 %
 *   analog stick    left/right: moves the crossfader (stays where it's left; a short
 *                   stop in the middle); up/down: nudge the deck (faster/slower, as
 *                   far as it's pushed; springs back)
 *   SELECT + stick left/right  crossfader back to the middle
 *   HOME            the PSP's own menu (quit from there)
 *
 * Needs ARK (kubridge + systemctrl), like XLT. */
#include <pspkernel.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <psppower.h>
#include <pspusb.h>
#include <kubridge.h>
#include <systemctrl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <stdlib.h>
#include "usbmidi.h"
#include "proto.h"
#include "gfx.h"
#include "engine.h"

PSP_MODULE_INFO("Qew", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(4096);

static volatile int s_quit, s_resumed;

/* Controller: the PSP drives Mixxx over USB. Player: the PSP plays and mixes
 * MP3s itself (src/engine.c) behind the same pages. Picked after the welcome. */
enum { MODE_NONE, MODE_CONTROLLER, MODE_PLAYER };
static int s_mode;

static int exit_cb(int a, int b, void *c)
{
    s_quit = 1;
    return 0;
}

/* sleep resets the USB port: the main loop starts the driver over (as XLT does) */
static int power_cb(int unknown, int flags, void *c)
{
    if (flags & PSP_POWER_CB_RESUME_COMPLETE)
        s_resumed = 1;
    return 0;
}

static int cb_thread(SceSize args, void *argp)
{
    int id = sceKernelCreateCallback("exit", exit_cb, NULL);
    sceKernelRegisterExitCallback(id);
    int pcb = sceKernelCreateCallback("power", power_cb, NULL);
    if (pcb >= 0)
        scePowerRegisterCallback(-1, pcb);
    sceKernelSleepThreadCB();
    return 0;
}

/* ------------------------------------------------------------- the PRX */

static void *s_fn_status, *s_fn_send, *s_fn_recv, *s_fn_buttons;

static int kcall(void *fn, unsigned a1, unsigned a2)
{
    KernelCallArg a;
    memset(&a, 0, sizeof(a));
    a.arg1 = a1;
    a.arg2 = a2;
    if (!fn || kuKernelCall(fn, &a) < 0)
        return -1;
    return (int)a.ret1;
}

/* a one-shot button: note on, then straight away note off. VirtualDJ (unlike Mixxx)
 * takes a button with no note off as still held and ignores its next press. */
static void midi(unsigned status, unsigned d1, unsigned d2);
static void tap(unsigned status, unsigned note)
{
    midi(status, note, 127);
    midi(0x80 | (status & 0x0F), note, 0);
}

static UmStatus s_st __attribute__((aligned(64)));

/* one MIDI message (cable 0): status, data 1, data 2 */
static void midi(unsigned status, unsigned d1, unsigned d2)
{
    if (s_mode == MODE_PLAYER) {
        engine_midi(status, d1, d2);
        return;
    }
    kcall(s_fn_send, (status >> 4) | status << 8 | d1 << 16 | d2 << 24, 0);
}

static int load(const char *path, const char *arg, char *err, int errn)
{
    SceUID mid = kuKernelLoadModule(path, 0, NULL);
    if (mid == (SceUID)0x80020139) /* already loaded */
        return 0;
    int st = 0, r = mid < 0 ? mid : sceKernelStartModule(mid, arg ? strlen(arg) + 1 : 0, (void *)arg, &st, NULL);
    if (mid < 0 || r < 0 || st != 0) {
        snprintf(err, errn, "%s: load %08x start %08x/%d", path, (unsigned)mid, (unsigned)r, st);
        return -1;
    }
    return 0;
}

static int usb_on(char *err, int errn)
{
    int r = sceUsbStart(PSP_USBBUS_DRIVERNAME, 0, 0);
    int r2 = sceUsbStart(UM_DRIVER, 0, 0);
    if (r2 < 0) {
        sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
        snprintf(err, errn, "USB start: bus %08x midi %08x", (unsigned)r, (unsigned)r2);
        return -1;
    }
    r = sceUsbActivate(UM_PID);
    if (r < 0) {
        sceUsbStop(UM_DRIVER, 0, 0);
        sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
        snprintf(err, errn, "USB activate: %08x", (unsigned)r);
        return -1;
    }
    return 0;
}

static void usb_off(void)
{
    sceUsbDeactivate(UM_PID);
    sceUsbStop(UM_DRIVER, 0, 0);
    sceUsbStop(PSP_USBBUS_DRIVERNAME, 0, 0);
}

static int setup(const char *argv0, char *err, int errn)
{
    char dir[256], prx[300], log[300];
    strncpy(dir, argv0, sizeof(dir) - 1);
    dir[sizeof(dir) - 1] = 0;
    char *slash = strrchr(dir, '/');
    if (slash) slash[1] = 0;
    snprintf(prx, sizeof(prx), "%susbmidi.prx", dir);
    snprintf(log, sizeof(log), "%susbmidi.log", dir);
    if (load("flash0:/kd/usb.prx", NULL, err, errn) < 0 || load(prx, log, err, errn) < 0)
        return -1;
    s_fn_status = (void *)sctrlHENFindFunction(UM_MODULE, UM_LIB, UM_NID_STATUS);
    s_fn_send = (void *)sctrlHENFindFunction(UM_MODULE, UM_LIB, UM_NID_SEND);
    s_fn_recv = (void *)sctrlHENFindFunction(UM_MODULE, UM_LIB, UM_NID_RECV);
    s_fn_buttons = (void *)sctrlHENFindFunction(UM_MODULE, UM_LIB, UM_NID_BUTTONS);
    if (!s_fn_status || !s_fn_send || !s_fn_recv || !s_fn_buttons) {
        snprintf(err, errn, "usbmidi.prx: functions not found");
        return -1;
    }
    /* PSP Go: ARK's USB charging can block the connection (XLT turns it off too) */
    if (kuKernelGetModel() == 4) {
        void *no_charge = (void *)sctrlHENFindFunction("scePower_Service", "scePower_driver",
                                                       0x90285886 /* scePowerBatteryDisableUsbCharging */);
        if (no_charge) kcall(no_charge, 0, 0);
    }
    return usb_on(err, errn);
}

/* ------------------------------------------------------- state (from Mixxx) */

typedef struct {
    int lit[8];        /* by P_PLAY..P_LEADER */
    int knob[K_COUNT]; /* 0..127 */
    int vu;
    int bpm_hi, bpm10;
    int pos_hi, pos;   /* 0..16383 */
    int dur_hi, dur;   /* seconds */
    int tempo_hi, tempo; /* 1/100 %, signed */
    int nudge;         /* we are nudging it (drawn, not from Mixxx) */
    int hc[4];         /* hotcue: 0 none, 1 set, 2 playing from it */
    u32 hc_col[4];
    int hc_r[4], hc_g[4], hc_pos_hi[4], hc_pos[4];
    int loop_on, loop_hi, loop32, jump_hi, jump32; /* lengths in beats x 32 */
    float hc_glow[4];
    int fx[2];         /* effect unit u is on for this deck */
    /* what is drawn: eases towards the values above */
    int tmove;         /* we are changing its tempo (drawn) */
    int touched;       /* Vinyl page: our hand is on the record */
    float spin;        /* the record's angle (radians), drawn */
    float turn_glow;   /* lit while the stick turns it */
    float knob_d[K_COUNT], vu_d, glow[8], pos_d;
} Deck;

static Deck s_deck[2];
static int s_master[M_COUNT] = {64, 64, 64}; /* 0..127 */
static float s_master_d[M_COUNT] = {64, 64, 64};
static int s_fx_knob[4] = {127, 0, 127, 0}; /* unit u knob k at 2u + k */
static float s_fx_knob_d[4] = {127, 0, 127, 0};
static int s_fx_on[2], s_fx_preset[2], s_fx_slot[6]; /* slot: 0 empty, 1 loaded, 2 on */
static int s_fx_emeta[6];   /* each effect's own knob, 0..127 */
static float s_fx_emeta_d[6];
static int s_lib_focus;   /* Mixxx's focused_widget: 2 sidebar, 3 tracks */
static int s_preview;     /* the preview deck plays */
static float s_preview_d;
static int s_xfade = 64;
static float s_xfade_d = 64;
static int s_heard; /* any message from Mixxx since the cable went in */

static void feedback(unsigned v)
{
    unsigned status = (v >> 8) & 0xFF, d1 = (v >> 16) & 0x7F, d2 = (v >> 24) & 0x7F;
    unsigned type = status & 0xF0, ch = status & 0x0F;
    s_heard = 1;
    if (ch == 0 && type == 0xB0 && d1 == P_LIB_FOCUS) s_lib_focus = d2;
    if (ch == 0 && type == 0xB0 && d1 >= P_MKNOB && d1 < P_MKNOB + M_COUNT) s_master[d1 - P_MKNOB] = d2;
    if (ch == 0 && type == 0xB0 && d1 >= P_FX_KNOB && d1 < P_FX_KNOB + 4) s_fx_knob[d1 - P_FX_KNOB] = d2;
    if (ch == 0 && type == 0xB0 && d1 >= P_FX_PRESET && d1 < P_FX_PRESET + 2) s_fx_preset[d1 - P_FX_PRESET] = d2;
    if (ch == 0 && type == 0xB0 && d1 >= P_FX_EMETA && d1 < P_FX_EMETA + 6) s_fx_emeta[d1 - P_FX_EMETA] = d2;
    if (ch == 0 && (type == 0x90 || type == 0x80)) {
        int on = type == 0x90 ? d2 : 0;
        if (d1 >= P_FX_ON && d1 < P_FX_ON + 2) s_fx_on[d1 - P_FX_ON] = on > 0;
        if (d1 >= P_FX_SLOT && d1 < P_FX_SLOT + 6) s_fx_slot[d1 - P_FX_SLOT] = on >= 127 ? 2 : on > 0;
    }
    if (ch == 0 && (type == 0x90 || type == 0x80) && d1 == P_LIB_PREVIEW) s_preview = type == 0x90 && d2 > 0;
    if (ch > 1)
        return;
    Deck *d = &s_deck[ch];
    if (type == 0x90 || type == 0x80) {
        if (d1 >= P_PLAY && d1 <= P_LEADER) {
            int on = type == 0x90 && d2 > 0;
            if (d1 == P_BEAT && on && !d->lit[d1]) d->glow[d1] = 1; /* flash, then fade */
            d->lit[d1] = on;
        } else if (d1 >= P_HOTCUE && d1 < P_HOTCUE + 4) {
            d->hc[d1 - P_HOTCUE] = type != 0x90 || d2 == 0 ? 0 : d2 >= 127 ? 2 : 1;
        } else if (d1 >= P_FX_DECK && d1 < P_FX_DECK + 2) {
            d->fx[d1 - P_FX_DECK] = type == 0x90 && d2 > 0;
        } else if (d1 == P_LOOP) {
            d->loop_on = type == 0x90 && d2 > 0;
        }
    } else if (type == 0xB0) {
        if (d1 >= P_KNOB && d1 < P_KNOB + K_COUNT) d->knob[d1 - P_KNOB] = d2;
        else if (d1 == P_VU) d->vu = d2;
        else if (d1 == P_BPM_HI) d->bpm_hi = d2;
        else if (d1 == P_BPM_LO) d->bpm10 = d->bpm_hi << 7 | d2;
        else if (d1 == P_POS_HI) d->pos_hi = d2;
        else if (d1 == P_POS_LO) d->pos = d->pos_hi << 7 | d2;
        else if (d1 == P_DUR_HI) d->dur_hi = d2;
        else if (d1 == P_DUR_LO) d->dur = d->dur_hi << 7 | d2;
        else if (d1 == P_TEMPO_HI) d->tempo_hi = d2;
        else if (d1 == P_TEMPO_LO) d->tempo = (d->tempo_hi << 7 | d2) - 8192;
        else if (d1 == P_XFADE && ch == 0) s_xfade = d2;
        else if (d1 == P_LOOP_HI) d->loop_hi = d2;
        else if (d1 == P_LOOP_LO) d->loop32 = d->loop_hi << 7 | d2;
        else if (d1 == P_JUMP_HI) d->jump_hi = d2;
        else if (d1 == P_JUMP_LO) d->jump32 = d->jump_hi << 7 | d2;
        else if (d1 >= P_HC_COLOR && d1 < P_HC_COLOR + 16) {
            int n = (d1 - P_HC_COLOR) / 4, c = (d1 - P_HC_COLOR) % 4;
            if (c == 0) d->hc_r[n] = d2 << 1;
            else if (c == 1) d->hc_g[n] = d2 << 1;
            else if (c == 2) d->hc_col[n] = RGB((unsigned)d->hc_r[n] << 16 | d->hc_g[n] << 8 | d2 << 1);
        } else if (d1 >= P_HC_POS && d1 < P_HC_POS + 8) {
            int n = (d1 - P_HC_POS) / 2;
            if (((d1 - P_HC_POS) & 1) == 0) d->hc_pos_hi[n] = d2;
            else d->hc_pos[n] = d->hc_pos_hi[n] << 7 | d2;
        }
    }
}

static float ease(float d, float target, float k)
{
    float n = d + (target - d) * k;
    return fabsf(n - target) < 0.01f ? target : n;
}

static void animate(void)
{
    for (int i = 0; i < 2; i++) {
        Deck *d = &s_deck[i];
        for (int k = 0; k < K_COUNT; k++) d->knob_d[k] = ease(d->knob_d[k], d->knob[k], 0.4f);
        d->vu_d = d->vu > d->vu_d ? d->vu : ease(d->vu_d, d->vu, 0.18f); /* fast up, slow down */
        for (int b = 1; b <= P_LEADER; b++)
            if (b != P_BEAT) d->glow[b] = ease(d->glow[b], d->lit[b] ? 1 : 0, 0.3f);
        d->glow[P_BEAT] = ease(d->glow[P_BEAT], 0, 0.12f);
        for (int n = 0; n < 4; n++) d->hc_glow[n] = ease(d->hc_glow[n], d->hc[n] == 2, 0.3f);
        float p = d->pos / 16383.0f;
        d->pos_d = fabsf(p - d->pos_d) > 0.05f ? p : ease(d->pos_d, p, 0.3f);
        /* 33 1/3 rpm at the deck's tempo, unless our hand holds it */
        if (d->lit[P_PLAY] && d->dur > 0 && !d->touched)
            d->spin += 2 * (float)M_PI * (100.0f / 3 / 60) / 60 * (1 + d->tempo / 10000.0f);
        if (d->spin > 2 * (float)M_PI) d->spin -= 2 * (float)M_PI;
        if (d->spin < 0) d->spin += 2 * (float)M_PI;
        d->turn_glow = ease(d->turn_glow, 0, 0.15f);
    }
    s_xfade_d = ease(s_xfade_d, s_xfade, 0.45f);
    s_preview_d = ease(s_preview_d, s_preview, 0.3f);
    for (int m = 0; m < M_COUNT; m++) s_master_d[m] = ease(s_master_d[m], s_master[m], 0.4f);
    for (int n = 0; n < 4; n++) s_fx_knob_d[n] = ease(s_fx_knob_d[n], s_fx_knob[n], 0.4f);
    for (int n = 0; n < 6; n++) s_fx_emeta_d[n] = ease(s_fx_emeta_d[n], s_fx_emeta[n], 0.4f);
}

/* ------------------------------------------------------------- the screen */

#define C_BG0 RGB(0x111518)
#define C_BG1 RGB(0x1A2024)
#define C_BG2 RGB(0x252D32)
#define C_BG3 RGB(0x36414A)
#define C_FG0 RGB(0xF2F5F7)
#define C_FG2 RGB(0xB4C0C7)
#define C_FG4 RGB(0x7D8B93)
#define C_WAIT RGB(0xE9C46A)
#define C_HOT RGB(0xFF5470)
static const u32 C_DECK[2] = {RGB(0x2EC4B6), RGB(0xFF8A5C)};

/* the channel strip, top to bottom */
#define NSTRIP 6
static const int STRIP[NSTRIP] = {K_GAIN, K_HIGH, K_MID, K_LOW, K_FILTER, K_VOL};
static const char *KNOB_NAME[K_COUNT] = {"VOL", "HIGH", "MID", "LOW", "FILTER", "GAIN"};
/* after the strip, Up/Down goes on to the master knobs: sel NSTRIP + m */
#define NSEL (NSTRIP + M_COUNT)
static const char *MASTER_NAME[M_COUNT] = {"CUE MIX", "PHONES", "MAIN"};

/* CONN_NOANSWER: no answer for a while; CONN_LOST: Mixxx answered before but not
 * since the cable came back (Mixxx 2.5 can't pick the PSP up again: restart it) */
enum { CONN_NONE, CONN_USB, CONN_MIXXX, CONN_NOANSWER, CONN_LOST };

enum { PAGE_MIXER, PAGE_PERFORM, PAGE_LIBRARY, PAGE_FX, PAGE_VINYL, PAGE_COUNT };
/* what the FX page's cursor can be on, per unit */
enum { FXI_MIX, FXI_META, FXI_EFF1, FXI_EFF2, FXI_EFF3, FXI_COUNT };
static const char *PAGE_NAME[PAGE_COUNT] = {"MIXER", "PERFORM", "LIBRARY", "FX", "VINYL"};
/* Player mode has the Mixer and the Library (the others need Mixxx for now) */
static int page_on(int p) { (void)p; return 1; }
static int next_page(int p)
{
    do p = (p + 1) % PAGE_COUNT; while (!page_on(p));
    return p;
}
#define FOCUS_SIDEBAR 2
#define FOCUS_TRACKS 3

/* hotcue n's button, clockwise from the top: triangle, circle, cross, square */
static const struct { int icon; float dx, dy; } HC_BTN[4] = {
    {ICON_TRIANGLE, 0, -25}, {ICON_CIRCLE, 31, 0}, {ICON_CROSS, 0, 25}, {ICON_SQUARE, -31, 0},
};

/* text that reads on top of colour c */
static u32 ink_on(u32 c)
{
    float l = 0.30f * (c & 0xFF) + 0.59f * ((c >> 8) & 0xFF) + 0.11f * ((c >> 16) & 0xFF);
    return l > 120 ? C_BG0 : C_FG0;
}

/* s cut to fit w (with "..."), into t */
static const char *fit(int font, const char *s, float w, char *t, int n)
{
    snprintf(t, n, "%s", s);
    if (gfx_text_width(font, t) <= w) return t;
    for (int len = (int)strlen(t); len > 0; len--) {
        t[len] = 0;
        char tmp[160];
        snprintf(tmp, sizeof(tmp), "%s...", t);
        if (gfx_text_width(font, tmp) <= w) {
            snprintf(t, n, "%s", tmp);
            return t;
        }
    }
    return t;
}

/* a length in beats x 32: "4", "1/4", "3/32" */
static void beats(char *t, int n, int v32)
{
    if (v32 <= 0) snprintf(t, n, "-");
    else if (v32 % 32 == 0) snprintf(t, n, "%d", v32 / 32);
    else if (32 % v32 == 0) snprintf(t, n, "1/%d", 32 / v32);
    else snprintf(t, n, "%d/32", v32);
}

typedef struct {
    int page;
    int shift;      /* SELECT is held */
    int fxsel;      /* FX page: item (FXI_*) in the unit of the focused deck's side */
    int focus, sel; /* deck 0/1; index into STRIP */
    int conn;
    const char *conn_text; /* instead of the connection's (Player mode) */
    int cut;        /* Vinyl page: crossfader cut held, -1 A only, 1 B only */
    int battery, charging;
    int frame;
    const char *err;
} View;

static void top_bar(const View *v)
{
    gfx_text(FONT_LOGO, 12, 6, "qew", C_FG0, AL_LEFT, AL_TOP);
    /* pages: START switches */
    float tx = 52, bw = gfx_text_width(FONT_TINY, "START") + 8;
    gfx_rrect(tx, 7, bw, 12, 4, C_BG2);
    gfx_text(FONT_TINY, tx + bw / 2, 13, "START", C_FG2, AL_CENTER, AL_MIDDLE);
    tx += bw + 4;
    if (v->shift) {
        gfx_text(FONT_TINY, tx + 2, 13, "with SELECT: tempo to 0 %", C_FG2, AL_LEFT, AL_MIDDLE);
        tx = -1;
    }
    /* connection pill */
    /* any DJ app (Mixxx, openDJ, VirtualDJ): the PSP can't tell which answered */
    static const char *const conn_text[] = {"Connect USB", "Waiting for DJ app", "Connected",
                                            "Start your DJ app", "Restart DJ app"};
    const char *what = v->conn_text ? v->conn_text : conn_text[v->conn];
    u32 dot = v->conn == CONN_MIXXX || v->conn_text ? C_DECK[0] : v->conn == CONN_LOST ? C_HOT
            : v->conn >= CONN_USB ? C_WAIT : C_FG4;
    if (v->err) { what = "Error"; dot = C_HOT; }
    /* the page tabs always (on the left); the pill gets the room left, its text
     * cut to fit (right, next to the battery) */
    float tw[PAGE_COUNT], all = 0;
    for (int p = 0; p < PAGE_COUNT; p++) all += tw[p] = page_on(p) ? gfx_text_width(FONT_TINY, PAGE_NAME[p]) + 14 : 0;
    float room = 438 - (tx >= 0 ? tx + all + 6 : 52) - 26;
    char cut[96];
    what = fit(FONT_SMALL, what, room, cut, sizeof(cut));
    float w = gfx_text_width(FONT_SMALL, what) + 26;
    float x = 438 - w;
    if (tx >= 0) gfx_rrect(tx, 6, all, 14, 7, C_BG1);
    for (int p = 0; p < PAGE_COUNT && tx >= 0; p++) {
        if (!page_on(p)) continue;
        if (p == v->page) gfx_rrect(tx, 6, tw[p], 14, 7, C_BG3);
        gfx_text(FONT_TINY, tx + tw[p] / 2, 13, PAGE_NAME[p], p == v->page ? C_FG0 : C_FG4, AL_CENTER, AL_MIDDLE);
        tx += tw[p];
    }
    gfx_rrect(x, 6, w, 14, 7, C_BG2);
    gfx_disc(x + 10, 13, 2.5f, dot);
    gfx_text(FONT_SMALL, x + 16, 13, what, C_FG2, AL_LEFT, AL_MIDDLE);
    /* battery */
    if (v->battery >= 0) {
        gfx_rrect(447, 8, 18, 10, 3, C_FG4);
        gfx_rrect(448, 9, 16, 8, 2, C_BG0);
        gfx_rrect(465, 11, 2, 4, 1, C_FG4);
        float fw = 14.0f * v->battery / 100;
        u32 fc = v->charging ? C_DECK[0] : v->battery <= 15 ? C_HOT : C_FG2;
        int blink = !v->charging && v->battery <= 10 && (v->frame / 30) % 2; /* nearly empty */
        if (fw > 1 && !blink) gfx_rrect(449, 10, fw, 6, 1.5f, fc);
    }
}

static void deck_card(int i, const View *v)
{
    Deck *d = &s_deck[i];
    u32 col = C_DECK[i];
    int focus = v->focus == i;
    float x = i ? 338 : 8, y = 28, w = 134, h = 192;
    if (focus) {
        gfx_rrect(x, y, w, h, 12, color_mix(col, C_BG1, 0.35f));
        gfx_rrect(x + 1, y + 1, w - 2, h - 2, 11, color_mix(C_BG1, col, 0.06f));
    } else {
        gfx_rrect(x, y, w, h, 12, C_BG1);
    }
    /* header: shoulder button, name, state */
    gfx_rrect(x + 10, y + 10, 18, 13, 5, focus ? col : C_BG3);
    gfx_text(FONT_BOLD, x + 19, y + 16.5f, i ? "R" : "L", focus ? C_BG0 : C_FG2, AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_BOLD, x + 34, y + 16.5f, i ? "DECK B" : "DECK A", C_FG0, AL_LEFT, AL_MIDDLE);
    /* beat light: flashes on each beat */
    float bg = d->glow[P_BEAT];
    if (bg > 0.02f) gfx_disc(x + w - 17, y + 16.5f, 7, ALPHA(color_mix(C_BG1, col, 0.5f), (int)(255 * bg)));
    gfx_disc(x + w - 17, y + 16.5f, 4, color_mix(C_BG3, col, bg));
    char t[24];
    int est = s_mode == MODE_PLAYER ? engine_state(i) : -1;
    if (s_mode == MODE_PLAYER) {
        /* Player mode: the track's name (no BPM yet), and the tempo under it */
        char name[100];
        const char *title = engine_title(i);
        u32 tc = est == ENG_READY ? C_FG0 : C_FG4;
        if (est == ENG_EMPTY) title = "Load from LIBRARY";
        else if (est == ENG_FAILED) title = "Can't play this file";
        else if (est == ENG_LOADING) title = "Loading...";
        else if (est == ENG_ANALYSING) title = "Finding the BPM...";
        gfx_text(FONT_BOLD, x + 10, y + 36, fit(FONT_BOLD, title, w - 20, name, sizeof(name)), tc, AL_LEFT, AL_MIDDLE);
        /* the BPM (with the tempo), then the tempo */
        if (d->bpm10 > 0) snprintf(t, sizeof(t), "%d.%d", d->bpm10 / 10, d->bpm10 % 10);
        else strcpy(t, "--.-");
        float tx2 = gfx_text(FONT_BOLD, x + 10, y + 51, t, d->bpm10 > 0 ? C_FG0 : C_FG4, AL_LEFT, AL_MIDDLE);
        tx2 = gfx_text(FONT_TINY, tx2 + 3, y + 52, "BPM", C_FG4, AL_LEFT, AL_MIDDLE);
        int tp = d->tempo < 0 ? -d->tempo : d->tempo;
        snprintf(t, sizeof(t), "%s%d.%02d%%", d->tempo < 0 ? "-" : d->tempo > 0 ? "+" : "", tp / 100, tp % 100);
        gfx_text(FONT_SMALL, tx2 + 8, y + 51, t, d->nudge || d->tmove ? col : d->tempo ? C_FG2 : C_FG4, AL_LEFT, AL_MIDDLE);
    } else {
    /* BPM */
    if (d->bpm10 > 0) snprintf(t, sizeof(t), "%d.%d", d->bpm10 / 10, d->bpm10 % 10);
    else strcpy(t, "--.-");
    float ex = gfx_text(FONT_BPM, x + 10, y + 30, t, d->bpm10 > 0 ? C_FG0 : C_FG4, AL_LEFT, AL_TOP);
    gfx_text(FONT_TINY, ex + 4, y + 45, "BPM", C_FG4, AL_LEFT, AL_BASELINE);
    /* tempo above the BPM label, as Mixxx shows it; in the deck's colour while nudging */
    int tp = d->tempo < 0 ? -d->tempo : d->tempo;
    snprintf(t, sizeof(t), "%s%d.%02d%%", d->tempo < 0 ? "-" : d->tempo > 0 ? "+" : "", tp / 100, tp % 100);
    gfx_text(FONT_SMALL, ex + 4, y + 35, t, d->nudge || d->tmove ? col : d->tempo ? C_FG2 : C_FG4, AL_LEFT, AL_BASELINE);
    }
    /* position and time left */
    gfx_rrect(x + 10, y + 62, w - 20, 4, 2, C_BG3);
    if (d->dur > 0 && d->pos_d > 0.005f) gfx_rrect(x + 10, y + 62, (w - 20) * d->pos_d, 4, 2, col);
    for (int n = 0; n < 4; n++)
        if (d->hc[n] && d->dur > 0)
            gfx_rect(x + 10 + (w - 21) * d->hc_pos[n] / 16383.0f, y + 59, 1.5f, 10, d->hc_col[n] ? d->hc_col[n] : C_FG0);
    /* under it: the state, and the time left */
    const char *state = est == ENG_LOADING || est == ENG_ANALYSING ? "LOADING" : d->dur <= 0 ? "NO TRACK" : d->lit[P_PLAY] ? "PLAYING" : "PAUSED";
    gfx_text(FONT_TINY, x + 10, y + 75, state, d->lit[P_PLAY] ? col : C_FG4, AL_LEFT, AL_MIDDLE);
    if (d->dur > 0) {
        int left = (int)(d->dur * (1.0f - d->pos / 16383.0f) + 0.5f);
        snprintf(t, sizeof(t), "-%d:%02d", left / 60, left % 60);
    } else {
        strcpy(t, "-:--");
    }
    gfx_text(FONT_SMALL, x + w - 10, y + 75, t, C_FG2, AL_RIGHT, AL_MIDDLE);
    /* the face buttons, where they are on the PSP */
    static const struct { int note, icon; float dx, dy; const char *name; } B[4] = {
        {P_SYNC, ICON_TRIANGLE, 0, -25, "SYNC"},
        {P_CUE, ICON_SQUARE, -31, 0, "CUE"},
        {P_PFL, ICON_CIRCLE, 31, 0, "PFL"},
        {P_PLAY, ICON_CROSS, 0, 25, "PLAY"},
    };
    float cx = x + w / 2, cy = y + 134;
    if (v->page == PAGE_PERFORM) {
        for (int n = 0; n < 4; n++) {
            float g = d->hc_glow[n], bx = cx + HC_BTN[n].dx, by = cy + HC_BTN[n].dy;
            u32 hc = d->hc_col[n] ? d->hc_col[n] : col;
            u32 fill = d->hc[n] ? color_mix(C_BG2, hc, 0.85f) : C_BG2;
            u32 ink = d->hc[n] ? ink_on(fill) : C_FG4;
            if (g > 0.02f) gfx_disc(bx, by, 19.5f + 1.5f * g, ALPHA(color_mix(C_BG1, hc, 0.5f), (int)(255 * g)));
            gfx_disc(bx, by, 17, fill);
            gfx_icon(HC_BTN[n].icon, bx, by - 4, 12, d->hc[n] ? ink : C_FG2);
            snprintf(t, sizeof(t), "%d", n + 1);
            gfx_text(FONT_BOLD, bx, by + 7.5f, t, ink, AL_CENTER, AL_MIDDLE);
        }
        gfx_text(FONT_TINY, cx, y + 185, "SEL + button: delete", C_FG4, AL_CENTER, AL_MIDDLE);
        return;
    }
    if (v->page == PAGE_FX) {
        static const struct { int icon; float dx, dy; } F[4] = {
            {ICON_TRIANGLE, 0, -25}, {ICON_SQUARE, -31, 0}, {ICON_CIRCLE, 31, 0}, {ICON_CROSS, 0, 25},
        };
        /* cross: the effect under the cursor (on this side's unit), lit while it's on */
        int eff = focus && v->fxsel >= FXI_EFF1 ? s_fx_slot[3 * i + v->fxsel - FXI_EFF1] : -1;
        const char *name[4] = {"NEXT", "FX 1", "FX 2", eff == 2 ? "ON" : eff >= 0 ? "OFF" : "ON/OFF"};
        for (int b = 0; b < 4; b++) {
            float g = b == 1 ? d->fx[0] : b == 2 ? d->fx[1] : b == 3 && eff == 2 ? 1 : 0;
            float bx = cx + F[b].dx, by = cy + F[b].dy;
            if (g > 0) gfx_disc(bx, by, 19.5f, color_mix(C_BG1, col, 0.35f));
            gfx_disc(bx, by, 17, color_mix(C_BG2, col, g));
            gfx_icon(F[b].icon, bx, by - 4, 12, color_mix(C_FG2, C_BG0, g));
            gfx_text(FONT_TINY, bx, by + 7, name[b], color_mix(C_FG4, C_BG0, g), AL_CENTER, AL_MIDDLE);
        }
        return;
    }
    if (v->page == PAGE_LIBRARY) {
        static const struct { int icon; float dx, dy; } L[4] = {
            {ICON_TRIANGLE, 0, -25}, {ICON_SQUARE, -31, 0}, {ICON_CIRCLE, 31, 0}, {ICON_CROSS, 0, 25},
        };
        const char *name[4] = {"EJECT", "LISTEN", "BACK", s_lib_focus == FOCUS_TRACKS ? "LOAD" : "OPEN"};
        int am = s_mode == MODE_PLAYER && engine_automix_on();
        if (s_mode == MODE_PLAYER) name[1] = am ? "STOP" : v->shift ? "SHUFFLE" : "AUTOMIX";
        for (int b = 0; b < 4; b++) {
            float g = b == 1 ? (s_mode == MODE_PLAYER ? (float)am : s_preview_d) : b == 3 && focus && s_lib_focus == FOCUS_TRACKS ? 0.35f : 0;
            float bx = cx + L[b].dx, by = cy + L[b].dy;
            gfx_disc(bx, by, 17, color_mix(C_BG2, col, g));
            gfx_icon(L[b].icon, bx, by - 4, 12, color_mix(C_FG2, C_BG0, g > 0.5f ? g : 0));
            gfx_text(FONT_TINY, bx, by + 7, name[b], color_mix(C_FG4, g > 0.5f ? C_BG0 : C_FG0, g), AL_CENTER, AL_MIDDLE);
        }
        return;
    }
    for (int b = 0; b < 4; b++) {
        float g = d->glow[B[b].note], bx = cx + B[b].dx, by = cy + B[b].dy;
        if (g > 0.02f) gfx_disc(bx, by, 19.5f, ALPHA(color_mix(C_BG1, col, 0.35f), (int)(255 * g)));
        gfx_disc(bx, by, 17, color_mix(C_BG2, col, g));
        gfx_icon(B[b].icon, bx, by - 4, 12, color_mix(C_FG2, C_BG0, g));
        gfx_text(FONT_TINY, bx, by + 7, B[b].name, color_mix(C_FG4, C_BG0, g), AL_CENTER, AL_MIDDLE);
    }
    /* SELECT + triangle / circle: sync leader, key lock (lit when on; outlined while SELECT is held) */
    static const struct { int note, icon; const char *name; } M[2] = {
        {P_LEADER, ICON_TRIANGLE, "LEADER"}, {P_KEYLOCK, ICON_CIRCLE, "KEY LOCK"},
    };
    float pw[2], px = 0;
    for (int m = 0; m < 2; m++) px += pw[m] = gfx_text_width(FONT_TINY, M[m].name) + 19;
    px = cx - (px + 4) / 2;
    for (int m = 0; m < 2; m++) {
        float g = d->glow[M[m].note];
        if (v->shift && focus) gfx_rrect(px - 1, y + 179, pw[m] + 2, 13, 6.5f, col);
        gfx_rrect(px, y + 180, pw[m], 11, 5.5f, color_mix(C_BG2, col, g));
        u32 ink = color_mix(C_FG4, C_BG0, g);
        gfx_icon(M[m].icon, px + 7, y + 185.5f, 7, ink);
        gfx_text(FONT_TINY, px + 12, y + 185.5f, M[m].name, ink, AL_LEFT, AL_MIDDLE);
        px += pw[m] + 4;
    }
}

/* the arc is lit from `from` (0.5: a centred knob; 0: one that starts at zero) to v */
static void knob_from(float cx, float cy, float v, float from, int here, u32 col)
{
    const int n = 21;
    const float rad = 11;
    for (int j = 0; j < n; j++) {
        float a = (135 + 270.0f * j / (n - 1)) * (float)M_PI / 180;
        float t = (float)j / (n - 1);
        int on = t >= fminf(from, v) - 0.001f && t <= fmaxf(from, v) + 0.001f;
        gfx_disc(cx + rad * cosf(a), cy + rad * sinf(a), on ? 1.25f : 0.9f, on ? (here ? col : C_FG2) : C_BG3);
    }
    if (here) gfx_disc(cx, cy, 8.5f, color_mix(col, C_BG1, 0.6f));
    gfx_disc(cx, cy, 7, here ? C_BG3 : C_BG2);
    float a = (135 + 270 * v) * (float)M_PI / 180;
    gfx_disc(cx + 4.2f * cosf(a), cy + 4.2f * sinf(a), 1.4f, C_FG0);
}

static void knob(float cx, float cy, float v, int here, u32 col)
{
    knob_from(cx, cy, v, 0.5f, here, col);
}

/* the FX page's middle: effect unit u. Up/Down walks it top to bottom: mix,
 * meta, then its three effects. */
static void fx_panel(int u, const View *v)
{
    float x = 148 + u * 94, y = 28, w = 90, h = 192, cx = x + w / 2;
    u32 acc = C_DECK[v->focus];
    char t[24];
    int mine = v->focus == u; /* L / R pick the unit as well as the deck */
    if (mine) {
        gfx_rrect(x, y, w, h, 12, color_mix(acc, C_BG1, 0.35f));
        gfx_rrect(x + 1, y + 1, w - 2, h - 2, 11, color_mix(C_BG1, acc, 0.06f));
    } else {
        gfx_rrect(x, y, w, h, 12, C_BG1);
    }
    gfx_text(FONT_BOLD, cx, y + 12, u ? "FX 2" : "FX 1", mine ? acc : C_FG0, AL_CENTER, AL_MIDDLE);
    /* which decks go through it */
    for (int dk = 0; dk < 2; dk++) {
        int on = s_deck[dk].fx[u];
        float px = cx - 31 + dk * 32;
        gfx_rrect(px, y + 25, 30, 14, 7, on ? C_DECK[dk] : C_BG2);
        gfx_text(FONT_TINY, px + 15, y + 32, dk ? "B" : "A", on ? C_BG0 : C_FG4, AL_CENTER, AL_MIDDLE);
    }
    static const char *const kname[2] = {"MIX", "META"};
    for (int k = 0; k < 2; k++) {
        int here = mine && v->fxsel == k;
        float ky = y + 64 + k * 37;
        knob_from(cx, ky, s_fx_knob_d[2 * u + k] / 127, 0, here, acc);
        gfx_text(FONT_TINY, cx, ky + 15, kname[k], here ? acc : C_FG4, AL_CENTER, AL_MIDDLE);
    }
    /* its three effects: empty, loaded (off), on (filled in the unit's colour, with
     * a glow); the arc around each is its own knob, a white ring the cursor */
    u32 ucol = C_DECK[u];
    gfx_text(FONT_TINY, cx, y + 134, "EFFECTS", C_FG4, AL_CENTER, AL_MIDDLE);
    for (int sl = 0; sl < 3; sl++) {
        int n = 3 * u + sl, st = s_fx_slot[n], here = mine && v->fxsel == FXI_EFF1 + sl;
        float sx = cx - 26 + sl * 26, sy = y + 152, val = s_fx_emeta_d[n] / 127;
        if (st) {
            const int dots = 15;
            for (int j = 0; j < dots; j++) {
                float tt = (float)j / (dots - 1), a = (135 + 270 * tt) * (float)M_PI / 180;
                int on = tt <= val + 0.001f;
                gfx_disc(sx + 11.5f * cosf(a), sy + 11.5f * sinf(a), on ? 1.1f : 0.8f,
                         on ? (st == 2 ? ucol : here ? C_FG0 : C_FG2) : C_BG3);
            }
        }
        if (st == 2) gfx_disc(sx, sy, 10, ALPHA(ucol, 90));
        if (here) {
            gfx_disc(sx, sy, 9.8f, C_FG0);
            gfx_disc(sx, sy, 8.8f, mine ? color_mix(C_BG1, acc, 0.06f) : C_BG1);
        }
        gfx_disc(sx, sy, 8, st == 2 ? ucol : st ? C_BG3 : C_BG2);
        snprintf(t, sizeof(t), "%d", sl + 1);
        gfx_text(FONT_SMALL, sx, sy, t, st == 2 ? C_BG0 : st ? C_FG2 : C_FG4, AL_CENTER, AL_MIDDLE);
        /* Player: what it is (on or off shows in its fill); Mixxx doesn't tell us names */
        const char *lab = s_mode == MODE_PLAYER ? engine_fx_name(u, sl, 1) : st == 2 ? "ON" : st ? "OFF" : "---";
        gfx_text(FONT_TINY, sx, sy + 19, lab, st == 2 ? ucol : here ? C_FG0 : C_FG4, AL_CENTER, AL_MIDDLE);
    }
    /* the chain preset, or a warning when the unit itself is off */
    if (!s_fx_on[u]) strcpy(t, "UNIT OFF: SEL + X");
    else if (s_mode == MODE_PLAYER && mine && v->fxsel >= FXI_EFF1) snprintf(t, sizeof(t), "%s", engine_fx_name(u, v->fxsel - FXI_EFF1, 0));
    else if (s_fx_preset[u] > 0) snprintf(t, sizeof(t), "PRESET %d", s_fx_preset[u]);
    else strcpy(t, "CUSTOM");
    gfx_text(FONT_TINY, cx, y + 184, t, s_fx_on[u] ? C_FG4 : C_HOT, AL_CENTER, AL_MIDDLE);
}

static void channel_strip(int i, const View *v)
{
    Deck *d = &s_deck[i];
    u32 col = C_DECK[i];
    float x = 148 + i * 94, y = 28, w = 90, h = 192;
    gfx_rrect(x, y, w, h, 12, C_BG1);
    gfx_text(FONT_BOLD, x + w / 2, y + 12, i ? "B" : "A", col, AL_CENTER, AL_MIDDLE);
    for (int s = 0; s < NSTRIP - 1; s++) {
        int k = STRIP[s];
        float kx = x + 26, ky = y + 34 + s * 32;
        int here = v->focus == i && v->sel == s;
        knob(kx, ky, d->knob_d[k] / 127, here, col);
        gfx_text(FONT_TINY, kx, ky + 15, KNOB_NAME[k], here ? col : C_FG4, AL_CENTER, AL_MIDDLE);
    }
    /* level meter and volume fader */
    float fx = x + 60, fy = y + 30, fh = 150;
    const int segs = 20;
    for (int s = 0; s < segs; s++) {
        int lit = s < d->vu_d * segs / 127;
        u32 c = lit ? (s >= segs - 3 ? C_HOT : col) : C_BG2;
        float sy = fy + fh - (s + 1) * fh / segs;
        gfx_rrect(fx - 10, sy + 1, 4, fh / segs - 2, 1, c);
    }
    int here = v->focus == i && v->sel == NSTRIP - 1;
    gfx_rrect(fx + 6, fy, 4, fh, 2, C_BG3);
    float hy = fy + fh * (1 - d->knob_d[K_VOL] / 127);
    if (here) gfx_rrect(fx - 2, hy - 8, 20, 16, 6, color_mix(col, C_BG1, 0.6f));
    gfx_rrect(fx, hy - 6, 16, 12, 4, here ? col : C_FG0);
    gfx_rrect(fx + 2, hy - 0.75f, 12, 1.5f, 1, here ? C_BG0 : C_BG3);
    gfx_text(FONT_TINY, fx + 8, y + 186, "VOL", here ? col : C_FG4, AL_CENTER, AL_MIDDLE);
}

/* the Performance page's middle: the deck's loop, and the D-pad that drives it */
static void loop_panel(int i, const View *v)
{
    Deck *d = &s_deck[i];
    u32 col = C_DECK[i];
    float x = 148 + i * 94, y = 28, w = 90, h = 192, cx = x + w / 2;
    char t[16];
    gfx_rrect(x, y, w, h, 12, C_BG1);
    gfx_text(FONT_BOLD, cx, y + 12, i ? "B" : "A", col, AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_TINY, cx, y + 30, "LOOP", C_FG4, AL_CENTER, AL_MIDDLE);
    beats(t, sizeof(t), d->loop32);
    gfx_text(FONT_BPM, cx, y + 51, t, d->loop_on ? col : C_FG0, AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_TINY, cx, y + 69, d->loop32 == 32 ? "BEAT" : "BEATS", C_FG4, AL_CENTER, AL_MIDDLE);
    gfx_rrect(cx - 20, y + 79, 40, 14, 7, d->loop_on ? col : C_BG2);
    gfx_text(FONT_TINY, cx, y + 86, d->loop_on ? "ON" : "OFF", d->loop_on ? C_BG0 : C_FG4, AL_CENTER, AL_MIDDLE);
    /* the D-pad, as on the PSP */
    float cy = y + 134;
    gfx_disc(cx, cy, 3, C_BG3);
    gfx_icon(ICON_UP, cx, cy - 31, 10, C_FG2);
    gfx_text(FONT_TINY, cx, cy - 21, "x2", C_FG2, AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_TINY, cx, cy + 21, "1/2", C_FG2, AL_CENTER, AL_MIDDLE);
    gfx_icon(ICON_DOWN, cx, cy + 31, 10, C_FG2);
    gfx_icon(ICON_LEFT, cx - 25, cy - 6, 10, C_FG2);
    gfx_text(FONT_TINY, cx - 25, cy + 5, d->loop_on ? "OFF" : "LOOP", C_FG2, AL_CENTER, AL_MIDDLE);
    gfx_icon(ICON_RIGHT, cx + 25, cy - 6, 10, C_FG2);
    gfx_text(FONT_TINY, cx + 25, cy + 5, "RELOOP", C_FG2, AL_CENTER, AL_MIDDLE);
    /* beat jump */
    beats(t, sizeof(t), d->jump32);
    char j[32];
    snprintf(j, sizeof(j), "JUMP %s", t);
    gfx_text(FONT_TINY, cx, y + 183, j, C_FG4, AL_CENTER, AL_MIDDLE);
}

/* the Vinyl page's middle: deck i's record, turning at 33 1/3 rpm while it plays
 * and following the stick while it's turned or held */
static void turntable(int i, const View *v)
{
    Deck *d = &s_deck[i];
    u32 col = C_DECK[i];
    int focus = v->focus == i;
    float x = 148 + i * 94, y = 28, w = 90, h = 192, cx = x + w / 2, cy = y + 78;
    if (focus) {
        gfx_rrect(x, y, w, h, 12, color_mix(col, C_BG1, 0.35f));
        gfx_rrect(x + 1, y + 1, w - 2, h - 2, 11, color_mix(C_BG1, col, 0.06f));
    } else {
        gfx_rrect(x, y, w, h, 12, C_BG1);
    }
    gfx_text(FONT_BOLD, cx, y + 12, i ? "B" : "A", col, AL_CENTER, AL_MIDDLE);
    /* the platter, then the record: grooves as rings, the label in the deck's colour */
    if (d->touched) gfx_disc(cx, cy, 44, ALPHA(col, 110));
    else if (d->turn_glow > 0.02f) gfx_disc(cx, cy, 44, ALPHA(col, (int)(90 * d->turn_glow)));
    gfx_disc(cx, cy, 42, C_BG3);
    gfx_disc(cx, cy, 40, RGB(0x0B0E10));
    for (int g = 0; g < 5; g++)
        gfx_disc(cx, cy, 37 - g * 4.5f, g & 1 ? RGB(0x0B0E10) : RGB(0x161B1F));
    /* a sheen across the grooves and a mark on the label: they show it turning */
    float a = d->spin, ca = cosf(a), sa = sinf(a);
    for (int j = 0; j < 9; j++) {
        float r = 16 + j * 2.7f;
        gfx_disc(cx + r * ca, cy + r * sa, 1.3f, ALPHA(C_FG2, 150 - j * 10));
        gfx_disc(cx - r * ca, cy - r * sa, 0.9f, ALPHA(C_FG4, 90));
    }
    gfx_disc(cx, cy, 13, d->dur > 0 ? col : C_BG3);
    gfx_disc(cx + 8 * ca, cy + 8 * sa, 2.6f, d->dur > 0 ? C_BG0 : C_FG4);
    gfx_disc(cx, cy, 2, C_FG0);
    /* where the hand is */
    const char *st = d->touched ? "SCRATCH" : d->turn_glow > 0.3f ? (d->lit[P_PLAY] ? "BEND" : "SEEK")
                   : d->lit[P_PLAY] ? "33 1/3" : "STOPPED";
    float pw = gfx_text_width(FONT_TINY, st) + 16;
    gfx_rrect(cx - pw / 2, y + 128, pw, 14, 7, d->touched ? col : C_BG2);
    gfx_text(FONT_TINY, cx, y + 135, st, d->touched ? C_BG0 : d->turn_glow > 0.3f ? col : C_FG4, AL_CENTER, AL_MIDDLE);
    char t[20];
    snprintf(t, sizeof(t), "HOLD %s", i ? "R" : "L");
    gfx_text(FONT_TINY, cx, y + 156, t, focus ? C_FG2 : C_FG4, AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_TINY, cx, y + 167, "TO SCRATCH", focus ? C_FG2 : C_FG4, AL_CENTER, AL_MIDDLE);
    /* the crossfader cut on this side */
    int cut = v->cut == (i ? 1 : -1);
    gfx_rrect(cx - 26, y + 178, 52, 11, 5.5f, cut ? col : C_BG2);
    gfx_text(FONT_TINY, cx, y + 183.5f, i ? "CUT B" : "CUT A", cut ? C_BG0 : C_FG4, AL_CENTER, AL_MIDDLE);
}

/* ------------------------------------------- Player mode: the music folder */

/* ms0:/MUSIC's folders and MP3s, one folder at a time: folders first, then by name */
#define MUSIC_ROOT "ms0:/MUSIC"
#define BR_MAX 512
typedef struct { char name[128]; int dir; } BrEntry;
static BrEntry s_br[BR_MAX];
static int s_br_n, s_br_sel, s_br_top;
static char s_br_dir[512] = MUSIC_ROOT;
static const char *s_br_note; /* instead of the list: why it's empty */

static int br_cmp(const void *a, const void *b)
{
    const BrEntry *x = a, *y = b;
    if (x->dir != y->dir) return y->dir - x->dir;
    return strcasecmp(x->name, y->name);
}

static int is_mp3(const char *n)
{
    size_t l = strlen(n);
    return l > 4 && !strcasecmp(n + l - 4, ".mp3");
}

static void br_read(const char *select)
{
    s_br_n = s_br_sel = s_br_top = 0;
    s_br_note = NULL;
    SceUID dd = sceIoDopen(s_br_dir);
    if (dd < 0) {
        s_br_note = "Put MP3s in the MUSIC folder";
        return;
    }
    SceIoDirent e;
    memset(&e, 0, sizeof(e));
    while (s_br_n < BR_MAX && sceIoDread(dd, &e) > 0) {
        int dir = FIO_S_ISDIR(e.d_stat.st_mode);
        if (e.d_name[0] == '.' || (!dir && !is_mp3(e.d_name))) continue;
        snprintf(s_br[s_br_n].name, sizeof(s_br[0].name), "%s", e.d_name);
        s_br[s_br_n++].dir = dir;
        memset(&e, 0, sizeof(e));
    }
    sceIoDclose(dd);
    qsort(s_br, s_br_n, sizeof(s_br[0]), br_cmp);
    if (!s_br_n) s_br_note = "No MP3s in this folder";
    for (int i = 0; select && i < s_br_n; i++)
        if (!strcmp(s_br[i].name, select)) s_br_sel = i;
}

static void br_focus(void) /* the cross button's word: OPEN on a folder, LOAD on a track */
{
    s_lib_focus = s_br_n && s_br[s_br_sel].dir ? FOCUS_SIDEBAR : FOCUS_TRACKS;
}

static void br_move(int by)
{
    if (!s_br_n) return;
    s_br_sel += by;
    if (s_br_sel < 0) s_br_sel = 0;
    if (s_br_sel >= s_br_n) s_br_sel = s_br_n - 1;
    br_focus();
}

static void br_back(void)
{
    if (!strcmp(s_br_dir, MUSIC_ROOT)) return;
    char *sl = strrchr(s_br_dir, '/');
    if (!sl) return;
    char was[128];
    snprintf(was, sizeof(was), "%s", sl + 1);
    *sl = 0;
    br_read(was);
    br_focus();
}

/* cross: a folder opens, a track loads onto deck d */
static void br_ok(int d)
{
    if (!s_br_n) return;
    BrEntry *e = &s_br[s_br_sel];
    size_t l = strlen(s_br_dir);
    if (e->dir) {
        if (l + 1 + strlen(e->name) >= sizeof(s_br_dir)) return;
        s_br_dir[l] = '/';
        strcpy(s_br_dir + l + 1, e->name);
        br_read(NULL);
        br_focus();
        return;
    }
    char path[700];
    snprintf(path, sizeof(path), "%s/%s", s_br_dir, e->name);
    engine_load(d, path);
}

/* Library page, square: Automix from the selected track, through the rest of the
 * folder in order (SELECT: the whole folder shuffled, the selected one first);
 * again: off */
static void br_automix(int shuffle)
{
    if (engine_automix_on()) {
        engine_automix(NULL, 0, 0);
        return;
    }
    if (!s_br_n || s_br[s_br_sel].dir) return;
    static char paths[BR_MAX][700];
    static const char *list[BR_MAX];
    int n = 0;
    for (int k = 0; k < s_br_n; k++) {
        int i = (s_br_sel + k) % s_br_n;
        if (s_br[i].dir || (!shuffle && i < s_br_sel)) continue;
        snprintf(paths[n], sizeof(paths[n]), "%s/%s", s_br_dir, s_br[i].name);
        list[n] = paths[n];
        n++;
    }
    engine_automix(list, n, shuffle);
}

/* ASCII only (the font's): a UTF-8 letter shows as "?" */
static void ascii(char *t, int n, const char *s)
{
    int o = 0;
    for (; *s && o < n - 1; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x80 && c < 0xC0) continue;
        t[o++] = c >= 32 && c < 127 ? (char)c : '?';
    }
    t[o] = 0;
}

#define BR_ROWS 10
static void browser_panel(const View *v)
{
    float x = 148, y = 28, w = 184, h = 192;
    u32 col = C_DECK[v->focus];
    gfx_rrect(x, y, w, h, 12, C_BG1);
    /* the folder's name, from MUSIC down */
    char t[160], u[160];
    const char *here = strcmp(s_br_dir, MUSIC_ROOT) ? strrchr(s_br_dir, '/') + 1 : "MUSIC";
    ascii(u, sizeof(u), here);
    gfx_text(FONT_BOLD, x + 12, y + 13, fit(FONT_BOLD, u, w - 60, t, sizeof(t)), C_FG0, AL_LEFT, AL_MIDDLE);
    if (s_br_n) {
        snprintf(t, sizeof(t), "%d/%d", s_br_sel + 1, s_br_n);
        gfx_text(FONT_TINY, x + w - 12, y + 13, t, C_FG4, AL_RIGHT, AL_MIDDLE);
    }
    if (s_br_note) {
        gfx_text(FONT_SMALL, x + w / 2, y + h / 2, s_br_note, C_FG4, AL_CENTER, AL_MIDDLE);
        return;
    }
    if (s_br_sel < s_br_top) s_br_top = s_br_sel;
    if (s_br_sel >= s_br_top + BR_ROWS) s_br_top = s_br_sel - BR_ROWS + 1;
    for (int r = 0; r < BR_ROWS && s_br_top + r < s_br_n; r++) {
        int i = s_br_top + r, on = i == s_br_sel;
        BrEntry *e = &s_br[i];
        float ry = y + 28 + r * 16;
        if (on) gfx_rrect(x + 6, ry, w - 12, 15, 7.5f, col);
        u32 ink = on ? C_BG0 : e->dir ? C_FG0 : C_FG2;
        ascii(u, sizeof(u), e->name);
        if (!e->dir && strlen(u) > 4) u[strlen(u) - 4] = 0; /* no ".mp3" */
        float tx = x + 14;
        if (e->dir) {
            gfx_icon(ICON_RIGHT, x + 15, ry + 7.5f, 8, on ? C_BG0 : col);
            tx = x + 23;
        }
        gfx_text(FONT_SMALL, tx, ry + 7.5f, fit(FONT_SMALL, u, x + w - 14 - tx, t, sizeof(t)), ink, AL_LEFT, AL_MIDDLE);
    }
    /* more above / below */
    if (s_br_top > 0) gfx_icon(ICON_UP, x + w - 12, y + 24, 7, C_FG4);
    if (s_br_top + BR_ROWS < s_br_n) gfx_icon(ICON_DOWN, x + w - 12, y + h - 4, 7, C_FG4);
}

/* the Library page's middle (both strips' room): where the focus is in Mixxx's
 * library, and the D-pad that moves it. The names are only on the PC. */
static void library_panel(const View *v)
{
    float x = 148, y = 28, w = 184, h = 192, cx = x + w / 2;
    u32 col = C_DECK[v->focus];
    gfx_rrect(x, y, w, h, 12, C_BG1);
    gfx_text(FONT_BOLD, cx, y + 12, "LIBRARY", C_FG0, AL_CENTER, AL_MIDDLE);
    /* sidebar | tracks */
    static const char *const part[2] = {"SIDEBAR", "TRACKS"};
    float pw = 70;
    gfx_rrect(cx - pw, y + 26, 2 * pw, 16, 8, C_BG2);
    for (int p = 0; p < 2; p++) {
        int on = s_lib_focus == (p ? FOCUS_TRACKS : FOCUS_SIDEBAR);
        if (on) gfx_rrect(cx - pw + p * pw, y + 26, pw, 16, 8, col);
        gfx_text(FONT_TINY, cx - pw / 2 + p * pw, y + 34, part[p], on ? C_BG0 : C_FG4, AL_CENTER, AL_MIDDLE);
    }
    if (s_lib_focus != FOCUS_SIDEBAR && s_lib_focus != FOCUS_TRACKS)
        gfx_text(FONT_TINY, cx, y + 52, "press Left or Right to pick one", C_FG4, AL_CENTER, AL_MIDDLE);
    /* the D-pad */
    float cy = y + 104;
    gfx_disc(cx, cy, 3, C_BG3);
    gfx_icon(ICON_UP, cx, cy - 31, 10, C_FG2);
    gfx_text(FONT_TINY, cx, cy - 21, "UP", C_FG2, AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_TINY, cx, cy + 21, "DOWN", C_FG2, AL_CENTER, AL_MIDDLE);
    gfx_icon(ICON_DOWN, cx, cy + 31, 10, C_FG2);
    gfx_icon(ICON_LEFT, cx - 40, cy - 6, 10, C_FG2);
    gfx_text(FONT_TINY, cx - 40, cy + 5, "SIDEBAR", C_FG2, AL_CENTER, AL_MIDDLE);
    gfx_icon(ICON_RIGHT, cx + 40, cy - 6, 10, C_FG2);
    gfx_text(FONT_TINY, cx + 40, cy + 5, "TRACKS", C_FG2, AL_CENTER, AL_MIDDLE);
    /* preview */
    const char *pv = s_preview ? "LISTENING ON THE PREVIEW DECK" : "PREVIEW DECK OFF";
    float bw = gfx_text_width(FONT_TINY, pv) + 20;
    gfx_rrect(cx - bw / 2, y + 150, bw, 14, 7, color_mix(C_BG2, col, s_preview_d));
    gfx_text(FONT_TINY, cx, y + 157, pv, s_preview_d > 0.5f ? C_BG0 : C_FG4, AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_TINY, cx, y + 180, "Track names are on the DJ app's screen", C_FG4, AL_CENTER, AL_MIDDLE);
}

/* the shared knobs, under the crossfader (Mixer page): headphones' cue/main
 * mix, headphone level, main level */
static void master_row(const View *v)
{
    float y = 252;
    gfx_rrect(148, y, 184, 19, 9.5f, C_BG1);
    for (int m = 0; m < M_COUNT; m++) {
        float x = 152 + m * 60, w = 56, val = s_master_d[m] / 127;
        int here = v->sel == NSTRIP + m;
        if (here) gfx_rrect(x - 2, y + 1, w + 4, 17, 8.5f, C_BG3);
        gfx_text(FONT_TINY, x + w / 2, y + 6.5f, MASTER_NAME[m], here ? C_FG0 : C_FG4, AL_CENTER, AL_MIDDLE);
        float bx = x + 6, bw = w - 12, by = y + 13;
        gfx_rrect(bx, by, bw, 3, 1.5f, here ? C_BG1 : C_BG3);
        if (m == M_CUEMIX) {
            /* a balance: cue on the left, main on the right */
            gfx_disc(bx + bw * val, by + 1.5f, 2.5f, here ? C_FG0 : C_FG2);
        } else if (val > 0.01f) {
            gfx_rrect(bx, by, bw * val, 3, 1.5f, here ? C_FG0 : C_FG2);
        }
    }
}

static void crossfader(void)
{
    float y = 236;
    gfx_rrect(148, y - 12, 184, 24, 12, C_BG1);
    gfx_text(FONT_BOLD, 160, y, "A", C_DECK[0], AL_CENTER, AL_MIDDLE);
    gfx_text(FONT_BOLD, 320, y, "B", C_DECK[1], AL_CENTER, AL_MIDDLE);
    gfx_rrect(172, y - 2, 136, 4, 2, C_BG3);
    gfx_rect(239, y - 6, 2, 12, C_FG4);
    float hx = 172 + s_xfade_d / 127 * (136 - 24);
    gfx_rrect(hx, y - 7, 24, 14, 6, C_FG0);
    gfx_rect(hx + 11.25f, y - 4, 1.5f, 8, C_BG3);
}

/* a hint: badges (an icon or a word) then a label; returns the x after it */
enum { H_END = -1, H_UD = -2, H_LR = -3, H_STICK_LR = -4, H_STICK_UD = -5, H_STICK_ROUND = -6 };
static float hint(float x, float y, const int *badges, const char *const *words, const char *label)
{
    for (int i = 0; badges[i] != H_END; i++) {
        float bw = badges[i] == 0 ? gfx_text_width(FONT_TINY, words[i]) + 8 : badges[i] <= H_STICK_LR ? 19 : 13;
        gfx_rrect(x, y - 6, bw, 12, 4, C_BG2);
        if (badges[i] == H_UD) {
            gfx_icon(ICON_UP, x + 6.5f, y - 2.5f, 8, C_FG2);
            gfx_icon(ICON_DOWN, x + 6.5f, y + 2.5f, 8, C_FG2);
        } else if (badges[i] == H_LR) {
            gfx_icon(ICON_LEFT, x + 3.8f, y, 8, C_FG2);
            gfx_icon(ICON_RIGHT, x + 9.2f, y, 8, C_FG2);
        } else if (badges[i] == H_STICK_LR) {
            gfx_disc(x + 9.5f, y, 3, C_FG2);
            gfx_icon(ICON_LEFT, x + 3.5f, y, 6, C_FG2);
            gfx_icon(ICON_RIGHT, x + 15.5f, y, 6, C_FG2);
        } else if (badges[i] == H_STICK_ROUND) {
            for (int j = 0; j < 10; j++) {
                float a = j * 2 * (float)M_PI / 10;
                gfx_disc(x + 9.5f + 6 * cosf(a), y + 4.2f * sinf(a), j < 7 ? 0.8f : 0.5f, C_FG2);
            }
            gfx_disc(x + 9.5f, y, 2.2f, C_FG2);
        } else if (badges[i] == H_STICK_UD) {
            gfx_disc(x + 9.5f, y, 3, C_FG2);
            gfx_icon(ICON_UP, x + 9.5f, y - 4.5f, 5, C_FG2);
            gfx_icon(ICON_DOWN, x + 9.5f, y + 4.5f, 5, C_FG2);
        } else {
            gfx_text(FONT_TINY, x + bw / 2, y, words[i], C_FG2, AL_CENTER, AL_MIDDLE);
        }
        x += bw + 2;
    }
    return gfx_text(FONT_TINY, x + 2, y, label, C_FG4, AL_LEFT, AL_MIDDLE) + 9;
}

static void hints(const View *v)
{
    static const char *const none[] = {0, 0}, *const sel[] = {"SEL", 0}, *const home[] = {"HOME"};
    if (v->page == PAGE_LIBRARY) {
        float x = hint(10, 236, (const int[]){H_UD, H_END}, none, "move");
        hint(x, 236, (const int[]){H_LR, H_END}, none, s_mode == MODE_PLAYER ? "folder" : "panel");
        hint(10, 254, (const int[]){0, H_UD, H_END}, sel, "10 rows");
    } else if (v->page == PAGE_PERFORM) {
        float x = hint(10, 236, (const int[]){H_LR, H_END}, none, "loop");
        hint(x, 236, (const int[]){H_UD, H_END}, none, "length");
        hint(10, 254, (const int[]){0, H_LR, H_END}, sel, "beat jump");
    } else if (v->page == PAGE_VINYL) {
        float x = hint(10, 236, (const int[]){H_LR, H_END}, none, "x-fader cut");
        hint(10, 254, (const int[]){H_UD, H_END}, none, "beat jump");
        (void)x;
    } else if (v->page == PAGE_FX) {
        float x = hint(10, 236, (const int[]){H_UD, H_END}, none, "choose");
        hint(x, 236, (const int[]){H_LR, H_END}, none, "change");
        float x2 = hint(10, 254, (const int[]){0, H_LR, H_END}, sel, "reset");
        hint(x2 - 6, 254, (const int[]){H_UD, H_END}, none, "swap"); /* still with SELECT */
    } else {
        float x = hint(10, 236, (const int[]){H_UD, H_END}, none, "knob");
        hint(x, 236, (const int[]){H_LR, H_END}, none, "turn");
        hint(10, 254, (const int[]){0, H_LR, H_END}, sel, "reset");
    }
    (void)home; /* HOME is the PSP's own: no room left for its hint */
    if (v->page == PAGE_VINYL) {
        static const char *const lr[] = {"L/R", 0};
        float x = hint(342, 236, (const int[]){H_STICK_ROUND, H_END}, none, "turn");
        hint(x, 236, (const int[]){0, H_END}, lr, "grab");
        hint(342, 254, (const int[]){0, H_STICK_ROUND, H_END}, sel, "fast");
        return;
    }
    float x = hint(342, 236, (const int[]){H_STICK_LR, H_END}, none, "x-fader");
    hint(x, 236, (const int[]){H_STICK_UD, H_END}, none, "nudge");
    hint(342, 254, (const int[]){0, H_STICK_UD, H_END}, sel, "tempo");
}

static void draw(const View *v, float dark)
{
    gfx_begin(C_BG0);
    gfx_hgradient(0, 0, 170, SCREEN_H, color_mix(C_BG0, C_DECK[0], 0.07f), C_BG0);
    gfx_hgradient(310, 0, 170, SCREEN_H, C_BG0, color_mix(C_BG0, C_DECK[1], 0.06f));
    top_bar(v);
    deck_card(0, v);
    deck_card(1, v);
    if (v->page == PAGE_LIBRARY && s_mode == MODE_PLAYER) browser_panel(v);
    else if (v->page == PAGE_LIBRARY) library_panel(v);
    else for (int i = 0; i < 2; i++) {
        if (v->page == PAGE_PERFORM) loop_panel(i, v);
        else if (v->page == PAGE_VINYL) turntable(i, v);
        else if (v->page == PAGE_FX) fx_panel(i, v);
        else channel_strip(i, v);
    }
    crossfader();
    if (v->page == PAGE_MIXER) master_row(v);
    hints(v);
    if (v->err) {
        gfx_rect(0, 0, SCREEN_W, SCREEN_H, ALPHA(0x000000, 170));
        gfx_rrect(40, 96, 400, 80, 14, C_BG1);
        gfx_text(FONT_TITLE, 240, 116, "Qew couldn't start", C_HOT, AL_CENTER, AL_MIDDLE);
        gfx_text(FONT_SMALL, 240, 136, v->err, C_FG2, AL_CENTER, AL_MIDDLE);
        gfx_text(FONT_SMALL, 240, 154, s_mode == MODE_PLAYER ? "Press X to quit." : "It needs ARK. Press X to quit.", C_FG4, AL_CENTER, AL_MIDDLE);
    }
    if (dark > 0) gfx_rect(0, 0, SCREEN_W, SCREEN_H, ALPHA(C_BG0, (int)(255 * dark)));
    gfx_end();
}

/* ---------------------------------------------------------- the welcome */

/* Qew's XMB icon coming to life: the record spins up, the arm drops on it, a beat
 * pulses out and the name comes in; then it fades into the app. Any button skips. */
#define INTRO_FRAMES 150 /* 2.5 s: the welcome to 1.9 s, dark to 2.2 s, the app in by 2.5 s */
#define INTRO_OUT 114
#define INTRO_DARK 132

static float clamp01(float t) { return t < 0 ? 0 : t > 1 ? 1 : t; }
static float ease_out(float t) { t = clamp01(t); return 1 - (1 - t) * (1 - t) * (1 - t); }
static float ease_inout(float t) { t = clamp01(t); return t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; }

static void intro(int f)
{
    float t = f / 60.0f;
    const u32 teal = C_DECK[0], coral = C_DECK[1];
    gfx_begin(C_BG0);
    gfx_hgradient(0, 0, 200, SCREEN_H, color_mix(C_BG0, teal, 0.08f), C_BG0);
    gfx_hgradient(280, 0, 200, SCREEN_H, C_BG0, color_mix(C_BG0, coral, 0.07f));
    /* the record: grows in, then slides left to make room for the name */
    float in = ease_out(t / 0.5f), slide = ease_inout((t - 0.95f) / 0.5f);
    float cx = 240 - 66 * slide, cy = 136, R = 58 * (0.6f + 0.4f * in);
    int al = (int)(255 * in);
    /* beat pulses once the needle is down (133 BPM) */
    for (int b = 0; b < 3; b++) {
        float pt = (t - 0.8f - b * 0.45f) / 0.6f;
        if (pt > 0 && pt < 1)
            gfx_disc(cx, cy, R + 4 + 40 * ease_out(pt), ALPHA(teal, (int)(70 * (1 - pt))));
    }
    gfx_disc(cx, cy, R + 3, ALPHA(C_BG3, al));
    gfx_disc(cx, cy, R, ALPHA(RGB(0x0B0E10), al));
    for (int g = 0; g < 6; g++)
        gfx_disc(cx, cy, R * (0.92f - g * 0.08f), ALPHA(g & 1 ? RGB(0x0B0E10) : RGB(0x161B1F), al));
    /* it spins up to speed: the angle is the integral of a speed that eases in */
    float spd = 1.6f * 2 * (float)M_PI; /* turns a second, at full speed */
    float a = t < 0.6f ? spd * t * t / 1.2f : spd * (0.3f + (t - 0.6f));
    float ca = cosf(a), sa = sinf(a);
    for (int j = 0; j < 12; j++) {
        float r = R * (0.38f + j * 0.048f);
        gfx_disc(cx + r * ca, cy + r * sa, 1.6f, ALPHA(C_FG2, (int)(al * (150 - j * 9) / 255)));
        gfx_disc(cx - r * ca, cy - r * sa, 1.1f, ALPHA(C_FG4, (int)(al * 80 / 255)));
    }
    gfx_disc(cx, cy, R * 0.32f, ALPHA(teal, al));
    gfx_disc(cx + R * 0.19f * ca, cy + R * 0.19f * sa, R * 0.06f, ALPHA(coral, al));
    gfx_disc(cx, cy, 2.5f, ALPHA(C_FG0, al));
    /* the tonearm: from its rest beside the record onto the grooves */
    float arm = ease_inout((t - 0.35f) / 0.45f);
    float px = cx + R + 14, py = cy - R + 4, len = R * 1.3f;
    float th = (78 + 46 * arm) * (float)M_PI / 180;
    float tx = px + len * cosf(th), ty = py + len * sinf(th);
    int arm_al = (int)(255 * ease_out((t - 0.15f) / 0.3f));
    for (int j = 0; j <= 28; j++) {
        float k = j / 28.0f;
        gfx_disc(px + (tx - px) * k, py + (ty - py) * k, 1.5f, ALPHA(C_FG2, arm_al));
    }
    gfx_disc(px - 9 * cosf(th), py - 9 * sinf(th), 5, ALPHA(C_FG4, arm_al)); /* counterweight */
    gfx_disc(px, py, 7, ALPHA(C_BG3, arm_al));
    gfx_disc(px, py, 3.5f, ALPHA(C_FG2, arm_al));
    float hx = cosf(th + 0.38f), hy = sinf(th + 0.38f); /* the headshell, angled in */
    for (int j = 0; j < 5; j++)
        gfx_disc(tx + hx * j * 2.2f, ty + hy * j * 2.2f, 3.2f, ALPHA(coral, arm_al));
    /* the name, and what it is */
    float nt = ease_out((t - 1.1f) / 0.5f);
    if (nt > 0) {
        int na = (int)(255 * nt);
        float nx = 268 + 14 * (1 - nt);
        gfx_text(FONT_HERO, nx, cy + 2, "qew", ALPHA(C_FG0, na), AL_LEFT, AL_MIDDLE);
        float st = ease_out((t - 1.35f) / 0.4f);
        gfx_text(FONT_SMALL, nx + 3, cy + 30, "mix on the PSP, or control a DJ app", ALPHA(C_FG4, (int)(255 * st)), AL_LEFT, AL_MIDDLE);
    }
    /* out: to dark */
    if (f > INTRO_OUT) gfx_rect(0, 0, SCREEN_W, SCREEN_H, ALPHA(C_BG0, (int)(255 * clamp01((f - INTRO_OUT) / (float)(INTRO_DARK - INTRO_OUT)))));
    gfx_end();
}

/* ---------------------------------------------------------- the mode picker */

/* after the welcome: Controller (a DJ app over USB) or Player (on the PSP). The last
 * choice is remembered in mode.txt next to the EBOOT and picked to start with. */
static void picker(int choice, float in, float out)
{
    gfx_begin(C_BG0);
    gfx_hgradient(0, 0, 200, SCREEN_H, color_mix(C_BG0, C_DECK[0], 0.07f), C_BG0);
    gfx_hgradient(280, 0, 200, SCREEN_H, C_BG0, color_mix(C_BG0, C_DECK[1], 0.06f));
    gfx_text(FONT_LOGO, 12, 6, "qew", C_FG0, AL_LEFT, AL_TOP);
    gfx_text(FONT_TITLE, 240, 42, "How do you want to play?", C_FG0, AL_CENTER, AL_MIDDLE);
    static const char *const title[2] = {"CONTROLLER", "PLAYER"};
    static const char *const l1[2] = {"Control a DJ app", "Mix on the PSP itself"};
    static const char *const l2[2] = {"on a computer, over USB", "MP3s from the MUSIC folder"};
    for (int c = 0; c < 2; c++) {
        int on = choice == c;
        u32 col = C_DECK[c];
        float w = 186, h = 158, x = c ? 254 : 40, y = 64 - (on ? 3 : 0);
        if (on) {
            gfx_rrect(x - 3, y - 3, w + 6, h + 6, 15, color_mix(C_BG0, col, 0.5f));
            gfx_rrect(x, y, w, h, 12, color_mix(C_BG1, col, 0.08f));
        } else {
            gfx_rrect(x, y, w, h, 12, C_BG1);
        }
        float cx = x + w / 2, cy = y + 52;
        u32 ink = on ? C_FG2 : C_FG4, acc = on ? col : C_BG3;
        if (c == 0) {
            /* a PSP, the cable, a computer */
            gfx_rrect(cx - 66, cy - 12, 52, 24, 12, C_BG3);
            gfx_rrect(cx - 54, cy - 8, 28, 16, 2, on ? color_mix(C_BG0, col, 0.4f) : C_BG2);
            gfx_disc(cx - 59, cy, 2, ink);
            gfx_disc(cx - 21, cy, 2, ink);
            for (int j = 0; j < 9; j++) gfx_disc(cx - 10 + j * 4, cy, 1.2f, acc);
            gfx_rrect(cx + 28, cy - 22, 44, 32, 4, C_BG3);
            gfx_rrect(cx + 31, cy - 19, 38, 26, 2, on ? color_mix(C_BG0, col, 0.4f) : C_BG2);
            gfx_rect(cx + 47, cy + 10, 6, 7, C_BG3);
            gfx_rrect(cx + 38, cy + 16, 24, 4, 2, C_BG3);
        } else {
            /* two records */
            for (int r = 0; r < 2; r++) {
                float rx = cx + (r ? 26 : -26);
                u32 lab = on ? C_DECK[r] : C_BG3;
                gfx_disc(rx, cy, 25, C_BG3);
                gfx_disc(rx, cy, 23, RGB(0x0B0E10));
                for (int g = 0; g < 3; g++) gfx_disc(rx, cy, 20 - g * 4, g & 1 ? RGB(0x0B0E10) : RGB(0x161B1F));
                gfx_disc(rx, cy, 8, lab);
                gfx_disc(rx, cy, 1.5f, C_FG0);
            }
        }
        gfx_text(FONT_TITLE, cx, y + 102, title[c], on ? C_FG0 : C_FG2, AL_CENTER, AL_MIDDLE);
        gfx_text(FONT_SMALL, cx, y + 122, l1[c], on ? C_FG2 : C_FG4, AL_CENTER, AL_MIDDLE);
        gfx_text(FONT_SMALL, cx, y + 136, l2[c], C_FG4, AL_CENTER, AL_MIDDLE);
    }
    /* how */
    static const char *const none[] = {0, 0};
    float x = hint(176, 252, (const int[]){H_LR, H_END}, none, "choose");
    gfx_rrect(x, 246, 13, 12, 4, C_BG2);
    gfx_icon(ICON_CROSS, x + 6.5f, 252, 8, C_FG2);
    gfx_text(FONT_TINY, x + 17, 252, "start", C_FG4, AL_LEFT, AL_MIDDLE);
    float dark = fmaxf(1 - in, out);
    if (dark > 0) gfx_rect(0, 0, SCREEN_W, SCREEN_H, ALPHA(C_BG0, (int)(255 * dark)));
    gfx_end();
}

static void mode_path(char *p, int n, const char *argv0)
{
    snprintf(p, n, "%s", argv0);
    char *sl = strrchr(p, '/');
    if (sl) snprintf(sl + 1, n - (sl + 1 - p), "mode.txt");
    else snprintf(p, n, "mode.txt");
}

static int mode_read(const char *argv0)
{
    char p[300], b[16] = {0};
    mode_path(p, sizeof(p), argv0);
    SceUID fd = sceIoOpen(p, PSP_O_RDONLY, 0);
    if (fd < 0) return MODE_CONTROLLER;
    sceIoRead(fd, b, sizeof(b) - 1);
    sceIoClose(fd);
    return !strncmp(b, "player", 6) ? MODE_PLAYER : MODE_CONTROLLER;
}

static void mode_write(const char *argv0, int mode)
{
    char p[300];
    mode_path(p, sizeof(p), argv0);
    SceUID fd = sceIoOpen(p, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return;
    const char *t = mode == MODE_PLAYER ? "player\n" : "controller\n";
    sceIoWrite(fd, t, strlen(t));
    sceIoClose(fd);
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
    SceUID t = sceKernelCreateThread("cb", cb_thread, 0x11, 0xFA0, 0, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    gfx_init();

    static char err[160], cpu_text[64];
    const char *argv0 = argc > 0 ? argv[0] : "ms0:/PSP/GAME/QEW/EBOOT.PBP";
    int ok = 0; /* the chosen mode is running */
    /* the mode picker: its choice (0 Controller, 1 Player), frames shown, frames since X */
    int choice = mode_read(argv0) == MODE_PLAYER, pick_f = 0, pick_out = 0;

    View v = {.page = PAGE_MIXER, .conn = CONN_NONE, .battery = -1};
    for (int i = 0; i < 2; i++) {
        s_deck[i].knob[K_VOL] = 127;
        for (int k = 1; k < K_COUNT; k++) s_deck[i].knob[k] = 64;
        for (int k = 0; k < K_COUNT; k++) s_deck[i].knob_d[k] = s_deck[i].knob[k];
        s_deck[i].loop32 = s_deck[i].jump32 = 4 * 32;
    }
    unsigned old = 0;
    int attached = 0, repeat = 0, frame = 0, nudge_ch = -1, last_ny = 64;
    int sent[4] = {0}, sent_ch[4], vrepeat = 0;
    float tempo_acc = 0;
    /* Vinyl page: which deck our hand is on, the stick's last angle, ticks not sent
     * yet, and the crossfader to go back to after a cut */
    int touch_ch = -1, stick_ok = 0, cut_back = 64;
    float stick_a = 0, tick_acc = 0;
    int intro_f = 0; /* the welcome's frame; INTRO_FRAMES once it's over */
    int since = 0, ever_heard = 0; /* frames since the cable went in; Mixxx answered this run */ /* a face button's note that still needs its note off */

    while (!s_quit) {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned now = pad.Buttons, press = now & ~old, rel = old & ~now;

        v.frame = frame;
        if (frame++ % 60 == 0) {
            v.battery = scePowerIsBatteryExist() ? scePowerGetBatteryLifePercent() : -1;
            v.charging = scePowerIsBatteryCharging();
            scePowerTick(PSP_POWER_TICK_ALL); /* no auto-sleep and no dimming in the middle of a set */
        }
        if (s_resumed && s_mode != MODE_CONTROLLER) s_resumed = 0; /* the player reopens its files itself */
        if (ok && s_resumed) { /* back from sleep: the USB port was reset, start over */
            s_resumed = 0;
            usb_off();
            if (usb_on(err, sizeof(err)) < 0) {
                ok = 0;
                v.err = err;
            }
        }

        /* the welcome: any button skips to the app's fade-in. The USB side above
         * and below keeps going; the controls wait until it's over */
        if (intro_f < INTRO_DARK) {
            if (press && intro_f < INTRO_OUT) intro_f = INTRO_OUT; /* fade out from here */
            else intro_f++;
            press = 0;
        } else if (s_mode == MODE_NONE) {
            /* the picker fades in, X fades it out, then the mode starts and the app fades in */
            pick_f++;
            if (pick_out) {
                if (++pick_out > 10) {
                    s_mode = choice ? MODE_PLAYER : MODE_CONTROLLER;
                    mode_write(argv0, s_mode);
                    if (s_mode == MODE_CONTROLLER) {
                        ok = setup(argv0, err, sizeof(err)) == 0;
                    } else {
                        char bpm_file[300];
                        mode_path(bpm_file, sizeof(bpm_file), argv0);
                        strcpy(strrchr(bpm_file, '/') ? strrchr(bpm_file, '/') + 1 : bpm_file, "qew-tempo.txt");
                        ok = engine_start(bpm_file, err, sizeof(err)) == 0;
                        scePowerSetClockFrequency(333, 333, 166); /* the sound needs all of it */
                        br_read(NULL);
                        br_focus();
                    }
                    v.err = ok ? NULL : err;
                }
            } else if (pick_f > 8) {
                if (press & (PSP_CTRL_LEFT | PSP_CTRL_LTRIGGER | PSP_CTRL_UP)) choice = 0;
                if (press & (PSP_CTRL_RIGHT | PSP_CTRL_RTRIGGER | PSP_CTRL_DOWN)) choice = 1;
                if (press & PSP_CTRL_CROSS) pick_out = 1;
            }
            press = 0;
        } else if (intro_f < INTRO_FRAMES) {
            intro_f++;
            press = 0;
        }

        if (s_mode != MODE_NONE && !ok && (press & PSP_CTRL_CROSS))
            break;

        if (ok && s_mode == MODE_PLAYER) {
            static char dir[300];
            if (!dir[0]) {
                snprintf(dir, sizeof(dir), "%s", argv0);
                char *sl = strrchr(dir, '/');
                if (sl) sl[1] = 0;
            }
            engine_log(dir);
            engine_feedback(feedback);
            attached = 1;
            v.conn = CONN_MIXXX;
            int mix, dec, rd, peak;
            engine_cpu(&mix, &dec, &rd, &peak);
            (void)mix, (void)dec, (void)rd;
            snprintf(cpu_text, sizeof(cpu_text), "CPU %d%%", peak); /* the busiest moment */
            v.conn_text = engine_automix_text() ? engine_automix_text() : cpu_text;
        } else if (ok) {
            kcall(s_fn_status, (unsigned)&s_st, 0);
            static unsigned rx[64] __attribute__((aligned(64)));
            int n;
            while ((n = kcall(s_fn_recv, (unsigned)rx, 64)) > 0)
                for (int i = 0; i < n; i++) feedback(rx[i]);
            if (s_st.speed && !attached) {
                attached = 1;
                s_heard = 0;
                since = 0;
            } else if (!s_st.speed && attached) {
                attached = 0;
                s_deck[0].nudge = s_deck[1].nudge = 0;
                s_deck[0].touched = s_deck[1].touched = 0;
                touch_ch = -1;
                v.cut = 0;
                memset(sent, 0, sizeof(sent));
            }
            if (attached) {
                /* hello until Mixxx answers (its script then sends every deck's state);
                 * then a heartbeat, so the script can tell when the cable is gone */
                if (!s_heard && since % 120 == 0) midi(0xB0, P_HELLO, 1);
                if (s_heard && since % 15 == 0) midi(0xB0, P_ALIVE, 1);
                since++;
                if (s_heard) ever_heard = 1;
            }
            v.conn = !attached ? CONN_NONE : s_heard ? CONN_MIXXX
                   : since < 240 ? CONN_USB : ever_heard ? CONN_LOST : CONN_NOANSWER;
        }

        if (ok && intro_f >= INTRO_FRAMES) {
            if (press & PSP_CTRL_LTRIGGER) v.focus = 0;
            if (press & PSP_CTRL_RTRIGGER) v.focus = 1;
            int shift = (now & PSP_CTRL_SELECT) != 0;
            unsigned ch = v.focus;
            v.shift = shift;
            if (press & PSP_CTRL_START) {
                if (!shift) v.page = next_page(v.page);
                else if (attached) tap(0x90 | ch, P_TEMPO_ZERO);
            }
            int perform = v.page == PAGE_PERFORM, library = v.page == PAGE_LIBRARY, fxp = v.page == PAGE_FX;
            int vinyl = v.page == PAGE_VINYL;
            int mk = v.sel >= NSTRIP ? v.sel - NSTRIP : -1; /* a master knob */
            int k = mk < 0 ? STRIP[v.sel] : 0;
            unsigned kst = mk < 0 ? ch : 0, knum = mk < 0 ? P_KNOB + k : P_MKNOB + mk;
            int fxu = v.focus, fxi = v.fxsel;
            int fxeff = fxp && fxi >= FXI_EFF1 ? 3 * fxu + fxi - FXI_EFF1 : -1; /* an effect, not a knob */
            if (fxp) kst = 0, knum = fxeff >= 0 ? P_FX_EMETA + fxeff : P_FX_KNOB + 2 * fxu + fxi;
            if (library) {
                int vdir = (now & PSP_CTRL_DOWN) ? 1 : (now & PSP_CTRL_UP) ? -1 : 0;
                /* a row at once, then after 0.3 s one every 3 frames */
                if (!vdir) vrepeat = 0;
                else if (vrepeat++ == 0 || (vrepeat > 18 && vrepeat % 3 == 0)) {
                    if (s_mode == MODE_PLAYER) br_move(vdir * (shift ? 10 : 1));
                    else if (attached) midi(0xB0, P_LIB_MOVE, (vdir * (shift ? 10 : 1)) & 0x7F);
                }
                if (s_mode == MODE_PLAYER) {
                    /* Left: up a folder; Right: into the folder */
                    if (press & PSP_CTRL_LEFT) br_back();
                    if ((press & PSP_CTRL_RIGHT) && s_br_n && s_br[s_br_sel].dir) br_ok(ch);
                } else {
                    if (attached && (press & PSP_CTRL_LEFT)) tap(0x90 | ch, P_LIB_SIDEBAR);
                    if (attached && (press & PSP_CTRL_RIGHT)) tap(0x90 | ch, P_LIB_TRACKS);
                }
            } else if (fxp && shift && v.fxsel >= FXI_EFF1) {
                /* SELECT + Up/Down on an effect: load the next / previous effect there */
                int n = 3 * v.focus + v.fxsel - FXI_EFF1;
                if (attached && (press & PSP_CTRL_DOWN)) midi(0xB0, P_FX_CHOOSE + n, 1);
                if (attached && (press & PSP_CTRL_UP)) midi(0xB0, P_FX_CHOOSE + n, 127);
            } else if (fxp) {
                if (press & PSP_CTRL_UP) v.fxsel = (v.fxsel + FXI_COUNT - 1) % FXI_COUNT;
                if (press & PSP_CTRL_DOWN) v.fxsel = (v.fxsel + 1) % FXI_COUNT;
            } else if (vinyl) {
                if (attached && (press & PSP_CTRL_UP)) tap(0x90 | ch, P_JUMP_FWD);
                if (attached && (press & PSP_CTRL_DOWN)) tap(0x90 | ch, P_JUMP_BACK);
            } else if (!perform) {
                if (press & PSP_CTRL_UP) v.sel = (v.sel + NSEL - 1) % NSEL;
                if (press & PSP_CTRL_DOWN) v.sel = (v.sel + 1) % NSEL;
            } else if (attached) {
                if (press & PSP_CTRL_UP) tap(0x90 | ch, P_LOOP_DBL);
                if (press & PSP_CTRL_DOWN) tap(0x90 | ch, P_LOOP_HALF);
                if (press & PSP_CTRL_LEFT) tap(0x90 | ch, shift ? P_JUMP_BACK : P_LOOP);
                if (press & PSP_CTRL_RIGHT) tap(0x90 | ch, shift ? P_JUMP_FWD : P_RELOOP);
            }
            if (attached) {
                /* Mixer: play, cue, sync, PFL. Performance: hotcues (SELECT: delete). */
                static const unsigned face[4] = {PSP_CTRL_CROSS, PSP_CTRL_SQUARE, PSP_CTRL_TRIANGLE, PSP_CTRL_CIRCLE};
                static const int hotcue[4] = {2, 3, 0, 1}; /* see HC_BTN */
                static const int lib[4] = {P_LIB_OK, P_LIB_PREVIEW, P_EJECT, P_LIB_BACK};
                for (int b = 0; b < 4; b++) {
                    if (rel & face[b] && sent[b]) {
                        midi(0x80 | sent_ch[b], sent[b], 0);
                        sent[b] = 0;
                    }
                    if (press & face[b]) {
                        if (library && s_mode == MODE_PLAYER) {
                            if (lib[b] == P_LIB_OK) br_ok(ch);
                            else if (lib[b] == P_LIB_BACK) br_back();
                            else if (lib[b] == P_EJECT) engine_load(ch, NULL);
                            else if (lib[b] == P_LIB_PREVIEW) br_automix(shift);
                        } else if (library) {
                            tap(0x90 | ch, lib[b]);
                        } else if (fxp) {
                            /* square / circle: FX 1 / 2 on this deck; triangle: next (SELECT:
                             * previous) preset, cross: on/off, both for the chosen unit */
                            if (face[b] == PSP_CTRL_SQUARE) tap(0x90 | ch, P_FX_DECK);
                            if (face[b] == PSP_CTRL_CIRCLE) tap(0x90 | ch, P_FX_DECK + 1);
                            if (face[b] == PSP_CTRL_TRIANGLE) tap(0x90, (shift ? P_FX_PREV : P_FX_NEXT) + fxu);
                            if (face[b] == PSP_CTRL_CROSS) {
                                if (shift) tap(0x90, P_FX_ON + fxu);       /* the whole unit */
                                else if (fxeff >= 0) tap(0x90, P_FX_EFF + fxeff);
                            }
                        } else if (perform && shift) {
                            tap(0x90 | ch, P_HOTCUE_CLR + hotcue[b]);
                        } else if (shift) {
                            /* Mixer: SELECT + triangle / circle = sync leader / key lock */
                            if (face[b] == PSP_CTRL_TRIANGLE) tap(0x90 | ch, P_LEADER);
                            if (face[b] == PSP_CTRL_CIRCLE) tap(0x90 | ch, P_KEYLOCK);
                        } else {
                            sent[b] = perform ? P_HOTCUE + hotcue[b] : P_PLAY + b;
                            sent_ch[b] = ch;
                            midi(0x90 | ch, sent[b], 127);
                        }
                    }
                }
            }
            if (fxeff >= 0 && shift && (press & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) && attached)
                tap(0x90, P_FX_ERESET + fxeff); /* SELECT + Left/Right: reset its knob */
            int dir = perform || library || vinyl ? 0 : (now & PSP_CTRL_RIGHT) ? 1 : (now & PSP_CTRL_LEFT) ? -1 : 0;
            if (!dir) {
                repeat = 0;
            } else if (now & PSP_CTRL_SELECT) {
                if (fxeff < 0 && attached && (press & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT))) tap(0x90 | kst, knum);
            } else {
                /* a step at once, then after 0.25 s one every 2 frames */
                if (attached && (repeat == 0 || (repeat >= 15 && (repeat & 1) == 0)))
                    midi(0xB0 | kst, knum, dir > 0 ? 1 : 127);
                repeat++;
            }
            /* stick sideways: moves the crossfader, faster the further it's pushed,
             * and it stays where it's left (a short stop in the middle, to find it).
             * SELECT + sideways: back to the middle. Not on the Vinyl page (the
             * stick is the record there). */
            {
                static float xf;
                static int xf_hold, xf_done;
                int sdx = pad.Lx - 128, sdy = 128 - pad.Ly;
                int side = !vinyl && attached && abs(sdx) > 24 && abs(sdx) >= abs(sdy);
                if (!side) {
                    xf = s_xfade; /* (Mixxx or Automix may move it meanwhile) */
                    xf_hold = xf_done = 0;
                } else if (shift) {
                    if (!xf_done && s_xfade != 64) {
                        midi(0xB0, P_XFADE, 64);
                        s_xfade = 64;
                    }
                    xf = 64;
                    xf_done = 1;
                } else if (xf_hold > 0) {
                    xf_hold--;
                } else {
                    float m = (abs(sdx) - 24) / 100.0f;
                    m = m > 1 ? 1 : m;
                    float nx = xf + (0.3f + 5.7f * m * m) * (sdx > 0 ? 1 : -1); /* all the way across: ~0.4 s pushed fully */
                    if ((xf < 64 && nx >= 64) || (xf > 64 && nx <= 64)) nx = 64, xf_hold = 15;
                    xf = nx < 0 ? 0 : nx > 127 ? 127 : nx;
                    int xv = (int)lrintf(xf);
                    if (xv != s_xfade) {
                        midi(0xB0, P_XFADE, xv);
                        s_xfade = xv;
                    }
                }
            }
            /* up/down: nudge the selected deck, only while the stick is more up/down
             * than sideways (moving the crossfader shouldn't nudge). Up = faster. */
            int dx = pad.Lx - 128, dy = 128 - pad.Ly, ny = 64;
            int vert = !vinyl && (dy > 18 || dy < -18) && abs(dy) > abs(dx);
            if (vert && !shift) {
                int m = (abs(dy) - 18) * 63 / 110;
                ny = 64 + (dy > 0 ? (m > 63 ? 63 : m) : -(m > 64 ? 64 : m));
            }
            /* with SELECT: a lasting tempo change, from 0.06 %/s (just pushed) to 1.8 %/s */
            s_deck[0].tmove = s_deck[1].tmove = 0;
            if (vert && shift && attached) {
                float f = fminf(1, (abs(dy) - 18) / 110.0f), u = 0.1f + 2.9f * f * f;
                tempo_acc += dy > 0 ? u : -u;
                int steps = (int)tempo_acc;
                if (steps > 63) steps = 63;
                if (steps < -63) steps = -63;
                if (steps) {
                    midi(0xB0 | ch, P_TEMPO_MOVE, steps & 0x7F);
                    tempo_acc -= steps;
                }
                s_deck[ch].tmove = 1;
            } else {
                tempo_acc = 0;
            }
            if (!attached) {
                nudge_ch = -1;
            } else {
                if (nudge_ch >= 0 && (nudge_ch != (int)ch || ny == 64)) {
                    midi(0xB0 | nudge_ch, P_NUDGE, 64); /* let go of the old deck */
                    s_deck[nudge_ch].nudge = 0;
                    nudge_ch = -1;
                    last_ny = 64;
                }
                if (ny != 64 && ny != last_ny) {
                    midi(0xB0 | ch, P_NUDGE, ny);
                    nudge_ch = ch;
                    s_deck[ch].nudge = 1;
                }
                last_ny = ny;
            }

            /* Vinyl page: the hand is on the focused deck's record while its shoulder
             * button is held (another deck, or another page, lets go) */
            unsigned trig = v.focus ? PSP_CTRL_RTRIGGER : PSP_CTRL_LTRIGGER;
            int touch = vinyl && attached && (now & trig) ? v.focus : -1;
            if (touch != touch_ch) {
                if (touch_ch >= 0) {
                    if (attached) midi(0x80 | touch_ch, P_TOUCH, 0);
                    s_deck[touch_ch].touched = 0;
                }
                if (touch >= 0) {
                    midi(0x90 | touch, P_TOUCH, 127);
                    s_deck[touch].touched = 1;
                }
                touch_ch = touch;
            }
            /* the stick round in circles turns the record: clockwise = forward. Only
             * near the rim, where the angle means something; one stick turn is one
             * turn of the record (SELECT: four) */
            float sx = pad.Lx - 128.0f, sy = pad.Ly - 128.0f;
            if (vinyl && sx * sx + sy * sy > 70 * 70) {
                float a = atan2f(sy, sx);
                if (stick_ok) {
                    float da = a - stick_a;
                    if (da > (float)M_PI) da -= 2 * (float)M_PI;
                    if (da < -(float)M_PI) da += 2 * (float)M_PI;
                    tick_acc += da * P_PLATTER_REV / (2 * (float)M_PI) * (shift ? 4 : 1);
                }
                stick_a = a;
                stick_ok = 1;
            } else {
                stick_ok = 0;
                tick_acc = 0;
            }
            int ticks = (int)tick_acc;
            if (ticks > 63) ticks = 63;
            if (ticks < -63) ticks = -63;
            if (ticks && attached) {
                midi(0xB0 | ch, P_PLATTER, ticks & 0x7F);
                s_deck[ch].spin += ticks * 2 * (float)M_PI / P_PLATTER_REV;
                if (!s_deck[ch].touched) s_deck[ch].turn_glow = 1;
            }
            tick_acc -= ticks;
            /* D-pad Left / Right on the Vinyl page: crossfader all the way to A / B
             * while held, then back where it was */
            int cut = vinyl && attached ? (now & PSP_CTRL_LEFT) ? -1 : (now & PSP_CTRL_RIGHT) ? 1 : 0 : 0;
            if (cut != v.cut) {
                if (v.cut == 0) cut_back = s_xfade;
                int xv = cut < 0 ? 0 : cut > 0 ? 127 : cut_back;
                if (attached) {
                    midi(0xB0, P_XFADE, xv);
                    s_xfade = xv;
                }
                v.cut = cut;
            }
        }
        old = now;
        animate();
        if (intro_f < INTRO_DARK) intro(intro_f);
        else if (s_mode == MODE_NONE) picker(choice, pick_f / 8.0f, pick_out / 10.0f);
        else draw(&v, 1 - (intro_f - INTRO_DARK) / (float)(INTRO_FRAMES - INTRO_DARK));
    }
    if (ok && s_mode == MODE_CONTROLLER) usb_off();
    if (ok && s_mode == MODE_PLAYER) engine_stop();
    sceKernelExitGame();
    return 0;
}
