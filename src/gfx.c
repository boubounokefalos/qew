/* Qew - sceGu drawing.
 *
 * VRAM (offsets from the start of eDRAM):
 *   0x000000  frame buffer 0 (512x272, 8888)
 *   0x088000  frame buffer 1
 *   0x110000  depth buffer (unused: depth test and writes are off)
 *   0x154000  atlas (512x256, T8: 8-bit alpha through a white palette)
 *
 * Sprites queue into one vertex buffer and go out in as few draw calls as
 * possible; gradients are triangle strips (per-vertex colours).
 * The set-up follows XLT's gfx.c (itself partly after psp5 by 08Weber, GPL-3.0). */
#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspgu.h>
#include <string.h>
#include "gfx.h"

#define BUF_W 512
#define FB_BYTES (BUF_W * SCREEN_H * 4)
#define DEPTH_OFFSET (FB_BYTES * 2)
#define ATLAS_OFFSET (DEPTH_OFFSET + BUF_W * SCREEN_H * 2)
_Static_assert(ATLAS_OFFSET + ATLAS_W * ATLAS_H <= 0x200000, "VRAM layout");

typedef struct {
    float u, v;
    u32 color;
    float x, y, z;
} Vtx;
#define VFMT (GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D)
#define MAX_VERTS 6144

static unsigned int __attribute__((aligned(16))) s_list[65536];
static Vtx __attribute__((aligned(16))) s_vb[MAX_VERTS];
static int s_start, s_count;
static u32 __attribute__((aligned(16))) s_clut[256];

static void flush(void)
{
    int n = s_count - s_start;
    if (n <= 0)
        return;
    sceKernelDcacheWritebackRange(&s_vb[s_start], n * sizeof(Vtx));
    sceGuDrawArray(GU_SPRITES, VFMT, n, 0, &s_vb[s_start]);
    s_start = s_count;
}

static void sprite(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, u32 c)
{
    if (x1 <= x0 || y1 <= y0 || !(c >> 24) || s_count + 2 > MAX_VERTS)
        return;
    Vtx *v = &s_vb[s_count];
    v[0] = (Vtx){u0, v0, c, x0, y0, 0};
    v[1] = (Vtx){u1, v1, c, x1, y1, 0};
    s_count += 2;
}

void gfx_init(void)
{
    void *atlas = (void *)((u32)sceGeEdramGetAddr() + ATLAS_OFFSET);
    memcpy((void *)((u32)atlas | 0x40000000u), atlas_pixels, sizeof(atlas_pixels));
    for (int i = 0; i < 256; i++)
        s_clut[i] = 0x00FFFFFFu | (u32)i << 24;
    sceKernelDcacheWritebackRange(s_clut, sizeof(s_clut));

    sceGuInit();
    sceGuStart(GU_DIRECT, s_list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_W);
    sceGuDispBuffer(SCREEN_W, SCREEN_H, (void *)FB_BYTES, BUF_W);
    sceGuDepthBuffer((void *)DEPTH_OFFSET, BUF_W);
    sceGuOffset(2048 - SCREEN_W / 2, 2048 - SCREEN_H / 2);
    sceGuViewport(2048, 2048, SCREEN_W, SCREEN_H);
    sceGuScissor(0, 0, SCREEN_W, SCREEN_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDepthMask(GU_TRUE);
    sceGuDisable(GU_CULL_FACE);
    sceGuShadeModel(GU_SMOOTH);
    sceGuAlphaFunc(GU_GREATER, 0, 0xFF);
    sceGuEnable(GU_ALPHA_TEST);
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
    sceGuClutLoad(256 / 8, s_clut);
    sceGuTexMode(GU_PSM_T8, 0, 0, GU_FALSE);
    sceGuTexImage(0, ATLAS_W, ATLAS_H, ATLAS_W, atlas);
    sceGuTexFunc(GU_TFX_MODULATE, GU_TCC_RGBA);
    sceGuTexFilter(GU_LINEAR, GU_LINEAR);
    sceGuTexWrap(GU_CLAMP, GU_CLAMP);
    sceGuTexScale(1.0f, 1.0f);
    sceGuTexOffset(0.0f, 0.0f);
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

void gfx_begin(u32 clear)
{
    s_start = s_count = 0;
    sceGuStart(GU_DIRECT, s_list);
    sceGuClearColor(clear);
    sceGuClear(GU_COLOR_BUFFER_BIT);
}

void gfx_end(void)
{
    flush();
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();
}

u32 color_mix(u32 a, u32 b, float t)
{
    if (t <= 0) return a;
    if (t >= 1) return b;
    u32 r = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        int ca = (a >> sh) & 0xFF, cb = (b >> sh) & 0xFF;
        r |= (u32)(ca + (int)((cb - ca) * t)) << sh;
    }
    return r;
}

/* ------------------------------------------------------------------ shapes */

#define SU ((float)ATLAS_SOLID_U)
#define SV ((float)ATLAS_SOLID_V)

void gfx_rect(float x, float y, float w, float h, u32 c)
{
    sprite(x, y, x + w, y + h, SU, SV, SU, SV, c);
}

void gfx_rrect(float x, float y, float w, float h, float r, u32 c)
{
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0.5f) {
        gfx_rect(x, y, w, h, c);
        return;
    }
    const float du = ATLAS_DISC_U, dv = ATLAS_DISC_V, q = ATLAS_DISC_SIZE / 2;
    float x1 = x + w, y1 = y + h;
    sprite(x, y, x + r, y + r, du, dv, du + q, dv + q, c);
    sprite(x1 - r, y, x1, y + r, du + q, dv, du + 2 * q, dv + q, c);
    sprite(x, y1 - r, x + r, y1, du, dv + q, du + q, dv + 2 * q, c);
    sprite(x1 - r, y1 - r, x1, y1, du + q, dv + q, du + 2 * q, dv + 2 * q, c);
    sprite(x + r, y, x1 - r, y1, SU, SV, SU, SV, c);
    sprite(x, y + r, x + r, y1 - r, SU, SV, SU, SV, c);
    sprite(x1 - r, y + r, x1, y1 - r, SU, SV, SU, SV, c);
}

void gfx_disc(float cx, float cy, float r, u32 c)
{
    const float du = ATLAS_DISC_U, dv = ATLAS_DISC_V;
    sprite(cx - r, cy - r, cx + r, cy + r, du, dv, du + ATLAS_DISC_SIZE, dv + ATLAS_DISC_SIZE, c);
}

static void quad4(float x, float y, float w, float h, u32 c00, u32 c10, u32 c01, u32 c11)
{
    flush();
    if (s_count + 4 > MAX_VERTS)
        return;
    Vtx *v = &s_vb[s_count];
    v[0] = (Vtx){SU, SV, c00, x, y, 0};
    v[1] = (Vtx){SU, SV, c10, x + w, y, 0};
    v[2] = (Vtx){SU, SV, c01, x, y + h, 0};
    v[3] = (Vtx){SU, SV, c11, x + w, y + h, 0};
    sceKernelDcacheWritebackRange(v, 4 * sizeof(Vtx));
    sceGuDrawArray(GU_TRIANGLE_STRIP, VFMT, 4, 0, v);
    s_count += 4;
    s_start = s_count;
}

void gfx_vgradient(float x, float y, float w, float h, u32 top, u32 bottom)
{
    quad4(x, y, w, h, top, top, bottom, bottom);
}

void gfx_hgradient(float x, float y, float w, float h, u32 left, u32 right)
{
    quad4(x, y, w, h, left, right, left, right);
}

void gfx_icon(int id, float cx, float cy, float size, u32 c)
{
    float u = atlas_icons[id][0], v = atlas_icons[id][1], s = ATLAS_ICON_SIZE;
    sprite(cx - size / 2, cy - size / 2, cx + size / 2, cy + size / 2, u, v, u + s, v + s, c);
}

/* -------------------------------------------------------------------- text */

static const Glyph *glyph(const Font *f, char ch)
{
    unsigned i = (unsigned char)ch - f->first;
    return i < f->count ? &f->g[i] : NULL;
}

float gfx_text_width(int font, const char *s)
{
    const Font *f = &atlas_fonts[font];
    float w = 0;
    for (; *s; s++) {
        const Glyph *g = glyph(f, *s);
        if (g) w += g->adv;
    }
    return w;
}

float gfx_text(int font, float x, float y, const char *s, u32 c, int halign, int valign)
{
    const Font *f = &atlas_fonts[font];
    if (halign != AL_LEFT) {
        float w = gfx_text_width(font, s);
        x -= halign == AL_CENTER ? w / 2 : w;
    }
    if (valign == AL_MIDDLE) y -= f->line_h / 2.0f;
    else if (valign == AL_BASELINE) y -= f->ascent;
    /* whole pixels: the glyphs were rendered for the pixel grid */
    y = (float)(int)(y + 0.5f);
    for (; *s; s++) {
        const Glyph *g = glyph(f, *s);
        if (!g)
            continue;
        if (g->w) {
            float gx = (float)(int)(x + 0.5f) + g->ox, gy = y + g->oy;
            sprite(gx, gy, gx + g->w, gy + g->h, g->x, g->y, g->x + g->w, g->y + g->h, c);
        }
        x += g->adv;
    }
    return x;
}
