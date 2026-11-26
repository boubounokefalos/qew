/* Qew - sceGu drawing: one alpha atlas (build/atlas.h), everything tinted sprites.
 * Coordinates are floats (sub-pixel placement keeps small shapes smooth). */
#ifndef GFX_H
#define GFX_H

#include <psptypes.h>
#include "../build/atlas.h"

#define SCREEN_W 480
#define SCREEN_H 272

/* 0xRRGGBB -> GE colour (0xAABBGGRR), opaque; ALPHA sets the alpha (0..255) */
#define RGB(h) (0xFF000000u | (((h) & 0xFFu) << 16) | ((h) & 0xFF00u) | (((h) >> 16) & 0xFFu))
#define ALPHA(c, a) (((c) & 0x00FFFFFFu) | ((u32)(a) << 24))

enum { AL_LEFT, AL_CENTER, AL_RIGHT };  /* horizontal */
enum { AL_TOP, AL_MIDDLE, AL_BASELINE }; /* vertical */

void gfx_init(void);
void gfx_begin(u32 clear);
void gfx_end(void); /* draw, wait for vblank, show */

void gfx_rect(float x, float y, float w, float h, u32 c);
void gfx_rrect(float x, float y, float w, float h, float r, u32 c);
void gfx_disc(float cx, float cy, float r, u32 c);
/* top colour to bottom colour */
void gfx_vgradient(float x, float y, float w, float h, u32 top, u32 bottom);
/* left colour to right colour */
void gfx_hgradient(float x, float y, float w, float h, u32 left, u32 right);
/* an atlas icon (ICON_*), size x size, centred on (cx, cy) */
void gfx_icon(int id, float cx, float cy, float size, u32 c);

float gfx_text_width(int font, const char *s);
/* returns the x after the text */
float gfx_text(int font, float x, float y, const char *s, u32 c, int halign, int valign);

u32 color_mix(u32 a, u32 b, float t); /* a..b, t 0..1 */

#endif
