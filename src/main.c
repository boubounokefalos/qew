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
 *   START           switch page: Mixer / Performance / Library / FX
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
 *  All pages
 *   SELECT + stick up/down   lasting tempo change (faster the further it's pushed)
 *   SELECT + START  tempo back to 0 %
 *   analog stick    left/right: crossfader; up/down: nudge the deck (faster/slower,
 *                   as far as it's pushed; springs back)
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
#include <math.h>
#include <stdlib.h>
#include "usbmidi.h"
#include "proto.h"
#include "gfx.h"

PSP_MODULE_INFO("Qew", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(4096);

static volatile int s_quit, s_resumed;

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

static UmStatus s_st __attribute__((aligned(64)));

/* one MIDI message (cable 0): status, data 1, data 2 */
static void midi(unsigned status, unsigned d1, unsigned d2)
{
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

enum { PAGE_MIXER, PAGE_PERFORM, PAGE_LIBRARY, PAGE_FX, PAGE_COUNT };
/* what the FX page's cursor can be on, per unit */
enum { FXI_MIX, FXI_META, FXI_EFF1, FXI_EFF2, FXI_EFF3, FXI_COUNT };
static const char *PAGE_NAME[PAGE_COUNT] = {"MIXER", "PERFORM", "LIBRARY", "FX"};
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
    float tw[PAGE_COUNT], all = 0;
    for (int p = 0; p < PAGE_COUNT; p++) all += tw[p] = gfx_text_width(FONT_TINY, PAGE_NAME[p]) + 14;
    if (tx >= 0) gfx_rrect(tx, 6, all, 14, 7, C_BG1);
    for (int p = 0; p < PAGE_COUNT && tx >= 0; p++) {
        if (p == v->page) gfx_rrect(tx, 6, tw[p], 14, 7, C_BG3);
        gfx_text(FONT_TINY, tx + tw[p] / 2, 13, PAGE_NAME[p], p == v->page ? C_FG0 : C_FG4, AL_CENTER, AL_MIDDLE);
        tx += tw[p];
    }
    /* connection pill */
    static const char *const conn_text[] = {"Connect USB", "Waiting for Mixxx", "Mixxx",
                                            "Start or restart Mixxx", "Restart Mixxx to reconnect"};
    const char *what = conn_text[v->conn];
    u32 dot = v->conn == CONN_MIXXX ? C_DECK[0] : v->conn == CONN_LOST ? C_HOT
            : v->conn >= CONN_USB ? C_WAIT : C_FG4;
    if (v->err) { what = "Error"; dot = C_HOT; }
    float w = gfx_text_width(FONT_SMALL, what) + 26;
    float x = 438 - w; /* right, next to the battery: the page tabs are on the left */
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
    /* BPM */
    char t[24];
    if (d->bpm10 > 0) snprintf(t, sizeof(t), "%d.%d", d->bpm10 / 10, d->bpm10 % 10);
    else strcpy(t, "--.-");
    float ex = gfx_text(FONT_BPM, x + 10, y + 30, t, d->bpm10 > 0 ? C_FG0 : C_FG4, AL_LEFT, AL_TOP);
    gfx_text(FONT_TINY, ex + 4, y + 45, "BPM", C_FG4, AL_LEFT, AL_BASELINE);
    /* tempo above the BPM label, as Mixxx shows it; in the deck's colour while nudging */
    int tp = d->tempo < 0 ? -d->tempo : d->tempo;
    snprintf(t, sizeof(t), "%s%d.%02d%%", d->tempo < 0 ? "-" : d->tempo > 0 ? "+" : "", tp / 100, tp % 100);
    gfx_text(FONT_SMALL, ex + 4, y + 35, t, d->nudge || d->tmove ? col : d->tempo ? C_FG2 : C_FG4, AL_LEFT, AL_BASELINE);
    /* position and time left */
    gfx_rrect(x + 10, y + 62, w - 20, 4, 2, C_BG3);
    if (d->dur > 0 && d->pos_d > 0.005f) gfx_rrect(x + 10, y + 62, (w - 20) * d->pos_d, 4, 2, col);
    for (int n = 0; n < 4; n++)
        if (d->hc[n] && d->dur > 0)
            gfx_rect(x + 10 + (w - 21) * d->hc_pos[n] / 16383.0f, y + 59, 1.5f, 10, d->hc_col[n] ? d->hc_col[n] : C_FG0);
    /* under it: the state, and the time left */
    const char *state = d->dur <= 0 ? "NO TRACK" : d->lit[P_PLAY] ? "PLAYING" : "PAUSED";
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
        for (int b = 0; b < 4; b++) {
            float g = b == 1 ? s_preview_d : b == 3 && focus && s_lib_focus == FOCUS_TRACKS ? 0.35f : 0;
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
        gfx_text(FONT_TINY, sx, sy + 19, st == 2 ? "ON" : st ? "OFF" : "---", st == 2 ? ucol : C_FG4,
                 AL_CENTER, AL_MIDDLE);
    }
    /* the chain preset, or a warning when the unit itself is off */
    if (!s_fx_on[u]) strcpy(t, "UNIT OFF: SEL + X");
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
    gfx_text(FONT_TINY, cx, y + 180, "Track names are on Mixxx's screen", C_FG4, AL_CENTER, AL_MIDDLE);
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
enum { H_END = -1, H_UD = -2, H_LR = -3, H_STICK_LR = -4, H_STICK_UD = -5 };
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
        hint(x, 236, (const int[]){H_LR, H_END}, none, "panel");
        hint(10, 254, (const int[]){0, H_UD, H_END}, sel, "10 rows");
    } else if (v->page == PAGE_PERFORM) {
        float x = hint(10, 236, (const int[]){H_LR, H_END}, none, "loop");
        hint(x, 236, (const int[]){H_UD, H_END}, none, "length");
        hint(10, 254, (const int[]){0, H_LR, H_END}, sel, "beat jump");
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
    float x = hint(342, 236, (const int[]){H_STICK_LR, H_END}, none, "x-fader");
    hint(x, 236, (const int[]){H_STICK_UD, H_END}, none, "nudge");
    hint(342, 254, (const int[]){0, H_STICK_UD, H_END}, sel, "tempo");
}

static void draw(const View *v)
{
    gfx_begin(C_BG0);
    gfx_hgradient(0, 0, 170, SCREEN_H, color_mix(C_BG0, C_DECK[0], 0.07f), C_BG0);
    gfx_hgradient(310, 0, 170, SCREEN_H, C_BG0, color_mix(C_BG0, C_DECK[1], 0.06f));
    top_bar(v);
    deck_card(0, v);
    deck_card(1, v);
    if (v->page == PAGE_LIBRARY) library_panel(v);
    else for (int i = 0; i < 2; i++) {
        if (v->page == PAGE_PERFORM) loop_panel(i, v);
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
        gfx_text(FONT_SMALL, 240, 154, "It needs ARK. Press X to quit.", C_FG4, AL_CENTER, AL_MIDDLE);
    }
    gfx_end();
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
    SceUID t = sceKernelCreateThread("cb", cb_thread, 0x11, 0xFA0, 0, NULL);
    if (t >= 0) sceKernelStartThread(t, 0, NULL);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    gfx_init();

    static char err[160];
    int ok = setup(argc > 0 ? argv[0] : "ms0:/PSP/GAME/QEW/EBOOT.PBP", err, sizeof(err)) == 0;

    View v = {PAGE_MIXER, 0, 0, 0, 0, CONN_NONE, -1, 0, 0, ok ? NULL : err};
    for (int i = 0; i < 2; i++) {
        s_deck[i].knob[K_VOL] = 127;
        for (int k = 1; k < K_COUNT; k++) s_deck[i].knob[k] = 64;
        for (int k = 0; k < K_COUNT; k++) s_deck[i].knob_d[k] = s_deck[i].knob[k];
        s_deck[i].loop32 = s_deck[i].jump32 = 4 * 32;
    }
    unsigned old = 0;
    int attached = 0, repeat = 0, last_x = -1, frame = 0, nudge_ch = -1, last_ny = 64;
    int sent[4] = {0}, sent_ch[4], vrepeat = 0;
    float tempo_acc = 0;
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
        if (ok && s_resumed) { /* back from sleep: the USB port was reset, start over */
            s_resumed = 0;
            usb_off();
            if (usb_on(err, sizeof(err)) < 0) {
                ok = 0;
                v.err = err;
            }
        }

        if (!ok && (press & PSP_CTRL_CROSS))
            break;

        if (ok) {
            kcall(s_fn_status, (unsigned)&s_st, 0);
            static unsigned rx[64] __attribute__((aligned(64)));
            int n;
            while ((n = kcall(s_fn_recv, (unsigned)rx, 64)) > 0)
                for (int i = 0; i < n; i++) feedback(rx[i]);
            if (s_st.speed && !attached) {
                attached = 1;
                s_heard = 0;
                since = 0;
                last_x = -1;
            } else if (!s_st.speed && attached) {
                attached = 0;
                s_deck[0].nudge = s_deck[1].nudge = 0;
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

        if (ok) {
            if (press & PSP_CTRL_LTRIGGER) v.focus = 0;
            if (press & PSP_CTRL_RTRIGGER) v.focus = 1;
            int shift = (now & PSP_CTRL_SELECT) != 0;
            unsigned ch = v.focus;
            v.shift = shift;
            if (press & PSP_CTRL_START) {
                if (!shift) v.page = (v.page + 1) % PAGE_COUNT;
                else if (attached) midi(0x90 | ch, P_TEMPO_ZERO, 127);
            }
            int perform = v.page == PAGE_PERFORM, library = v.page == PAGE_LIBRARY, fxp = v.page == PAGE_FX;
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
                else if (vrepeat++ == 0 || (vrepeat > 18 && vrepeat % 3 == 0))
                    if (attached) midi(0xB0, P_LIB_MOVE, (vdir * (shift ? 10 : 1)) & 0x7F);
                if (attached && (press & PSP_CTRL_LEFT)) midi(0x90 | ch, P_LIB_SIDEBAR, 127);
                if (attached && (press & PSP_CTRL_RIGHT)) midi(0x90 | ch, P_LIB_TRACKS, 127);
            } else if (fxp && shift && v.fxsel >= FXI_EFF1) {
                /* SELECT + Up/Down on an effect: load the next / previous effect there */
                int n = 3 * v.focus + v.fxsel - FXI_EFF1;
                if (attached && (press & PSP_CTRL_DOWN)) midi(0xB0, P_FX_CHOOSE + n, 1);
                if (attached && (press & PSP_CTRL_UP)) midi(0xB0, P_FX_CHOOSE + n, 127);
            } else if (fxp) {
                if (press & PSP_CTRL_UP) v.fxsel = (v.fxsel + FXI_COUNT - 1) % FXI_COUNT;
                if (press & PSP_CTRL_DOWN) v.fxsel = (v.fxsel + 1) % FXI_COUNT;
            } else if (!perform) {
                if (press & PSP_CTRL_UP) v.sel = (v.sel + NSEL - 1) % NSEL;
                if (press & PSP_CTRL_DOWN) v.sel = (v.sel + 1) % NSEL;
            } else if (attached) {
                if (press & PSP_CTRL_UP) midi(0x90 | ch, P_LOOP_DBL, 127);
                if (press & PSP_CTRL_DOWN) midi(0x90 | ch, P_LOOP_HALF, 127);
                if (press & PSP_CTRL_LEFT) midi(0x90 | ch, shift ? P_JUMP_BACK : P_LOOP, 127);
                if (press & PSP_CTRL_RIGHT) midi(0x90 | ch, shift ? P_JUMP_FWD : P_RELOOP, 127);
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
                        if (library) {
                            midi(0x90 | ch, lib[b], 127);
                        } else if (fxp) {
                            /* square / circle: FX 1 / 2 on this deck; triangle: next (SELECT:
                             * previous) preset, cross: on/off, both for the chosen unit */
                            if (face[b] == PSP_CTRL_SQUARE) midi(0x90 | ch, P_FX_DECK, 127);
                            if (face[b] == PSP_CTRL_CIRCLE) midi(0x90 | ch, P_FX_DECK + 1, 127);
                            if (face[b] == PSP_CTRL_TRIANGLE) midi(0x90, (shift ? P_FX_PREV : P_FX_NEXT) + fxu, 127);
                            if (face[b] == PSP_CTRL_CROSS) {
                                if (shift) midi(0x90, P_FX_ON + fxu, 127);       /* the whole unit */
                                else if (fxeff >= 0) midi(0x90, P_FX_EFF + fxeff, 127);
                            }
                        } else if (perform && shift) {
                            midi(0x90 | ch, P_HOTCUE_CLR + hotcue[b], 127);
                        } else if (shift) {
                            /* Mixer: SELECT + triangle / circle = sync leader / key lock */
                            if (face[b] == PSP_CTRL_TRIANGLE) midi(0x90 | ch, P_LEADER, 127);
                            if (face[b] == PSP_CTRL_CIRCLE) midi(0x90 | ch, P_KEYLOCK, 127);
                        } else {
                            sent[b] = perform ? P_HOTCUE + hotcue[b] : P_PLAY + b;
                            sent_ch[b] = ch;
                            midi(0x90 | ch, sent[b], 127);
                        }
                    }
                }
            }
            if (fxeff >= 0 && shift && (press & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) && attached)
                midi(0x90, P_FX_ERESET + fxeff, 127); /* SELECT + Left/Right: reset its knob */
            int dir = perform || library ? 0 : (now & PSP_CTRL_RIGHT) ? 1 : (now & PSP_CTRL_LEFT) ? -1 : 0;
            if (!dir) {
                repeat = 0;
            } else if (now & PSP_CTRL_SELECT) {
                if (fxeff < 0 && attached && (press & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT))) midi(0x90 | kst, knum, 127);
            } else {
                /* a step at once, then after 0.25 s one every 2 frames */
                if (attached && (repeat == 0 || (repeat >= 15 && (repeat & 1) == 0)))
                    midi(0xB0 | kst, knum, dir > 0 ? 1 : 127);
                repeat++;
            }
            /* stick: dead zone in the middle, so letting go centres the crossfader */
            int lx = pad.Lx, x;
            if (lx > 110 && lx < 146) x = 64;
            else if (lx <= 110) x = lx * 63 / 110;
            else x = 65 + (lx - 146) * 62 / 109;
            if (!attached || last_x < 0) {
                last_x = x; /* no jump when the cable goes in */
            } else if (x != last_x) {
                midi(0xB0, P_XFADE, x);
                s_xfade = x;
                last_x = x;
            }
            /* up/down: nudge the selected deck, only while the stick is more up/down
             * than sideways (moving the crossfader shouldn't nudge). Up = faster. */
            int dx = lx - 128, dy = 128 - pad.Ly, ny = 64;
            int vert = (dy > 18 || dy < -18) && abs(dy) > abs(dx);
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
        }
        old = now;
        animate();
        draw(&v);
    }
    if (ok) usb_off();
    sceKernelExitGame();
    return 0;
}
