// OpenDSi UI assets (src/tools/mkui.py writes ui_gfx.c).
#pragma once
#include <nds/ndstypes.h>

typedef struct { u16 w, h; const u16 *c; const u8 *a; } ui_img_t;   // RGB555 | 0x8000, alpha 0..31
typedef struct { u16 off; u8 w, h; s8 x, y; u8 adv; } ui_glyph_t;
typedef struct { u8 h; const ui_glyph_t *g; const u8 *d; } ui_font_t;

// Logo layers in order: feather, open, dsi, spark (ui_logo_off: their place in the logo frame).
extern const ui_img_t ui_logo_feather, ui_logo_open, ui_logo_dsi, ui_logo_spark;
extern const s16 ui_logo_off[4][2];
extern const u16 ui_logo_h;
extern const ui_img_t ui_icon_nds, ui_icon_gba, ui_icon_sd, ui_gear, ui_wifi, ui_sdg, ui_lock, ui_check, ui_back, ui_shift, ui_up;   // masks: no colors (draw_tint)
extern const ui_img_t ui_star, ui_star_s;
extern const ui_font_t ui_font_tab, ui_font_xs, ui_font_s, ui_font_m;
extern const u32 ui_jingle_rate, ui_jingle_len;
extern const s8 ui_jingle[];
