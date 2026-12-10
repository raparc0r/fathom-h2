/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A theme's gradients (bg_to, color_to) on the panel's 16 bits: LVGL draws them dithered
 * (patches/lvgl/0003), a 4 x 4 ordered pattern under one of the panel's steps, so a slow
 * fade reads as smooth instead of in bands. Drawn here as the player draws them, into
 * an RGB565 screen. */
#include "lvgl.h"
#include "test_util.h"

#define W 320
#define H 240
static uint16_t g_fb[W * H];
static const uint8_t BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) { (void)a; (void)px; lv_display_flush_ready(d); }

#define R5(p) ((p) >> 11)
#define G6(p) (((p) >> 5) & 63)
#define B5(p) ((p) & 31)
static uint16_t px(int x, int y) { return g_fb[y * W + x]; }

/* A fill from a to b, top to bottom or left to right, drawn alone on a black screen */
static lv_obj_t *fade(int x, int y, int w, int h, int radius, uint32_t a, uint32_t b, lv_grad_dir_t dir)
{
    lv_obj_clean(lv_screen_active());
    lv_obj_t *o = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(a), 0);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(b), 0);
    lv_obj_set_style_bg_grad_dir(o, dir, 0);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    return o;
}

/* A channel's level at k of n of the way from a to b (8 bits) */
static double at(int a, int b, int k, int n) { return a + (double)(b - a) * k / (n - 1); }

int main(void)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(d, flush);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);

    /* ---- the pattern itself: a "fade" of (4, 4, 4) is half a step of red and blue (each
     * 8 levels a step) and exactly one of green (4 a step): red and blue lit where the
     * pattern's threshold is 8 or more, green everywhere. Placed by the fill's corner, not
     * the screen's (here at 3, 5), down and across alike ---- */
    for (int dir = 0; dir < 2; dir++) {
        fade(3, 5, 16, 8, 0, 0x040404, 0x040404, dir ? LV_GRAD_DIR_HOR : LV_GRAD_DIR_VER);
        int ok = 1;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 16; x++) {
                uint16_t p = px(3 + x, 5 + y);
                unsigned want = BAYER[y & 3][x & 3] >= 8;
                ok = ok && R5(p) == want && B5(p) == want && G6(p) == 1;
            }
        CHECKF(ok, "(4, 4, 4) %s: red and blue in the 4 x 4 pattern, green flat", dir ? "across" : "down");
        CHECK(px(2, 5) == 0 && px(3, 4) == 0 && px(19, 12) == 0);   /* (nothing outside it) */
    }

    /* ---- a colour the panel shows exactly stays exactly that, every pixel of it: the ends
     * of a fade between two of them ---- */
    fade(0, 0, 40, 64, 0, 0xF87C00, 0x08F8F8, LV_GRAD_DIR_VER);
    int top = 1, foot = 1;
    for (int x = 0; x < 40; x++) {
        top = top && px(x, 0) == (31 << 11 | 31 << 5 | 0);
        foot = foot && px(x, 63) == (1 << 11 | 62 << 5 | 31);
    }
    CHECK(top && foot);

    /* ---- the owner's dark navy to purple-navy screen, down 200 px, in blocks of 4 rows (the
     * pattern's): each block's colour, on average, the 24-bit colour at its place (within 0.7
     * of 255: the pattern dithers colours worked out in sixteenths of 8 bits; from LVGL's
     * whole 8 bits it was 0.87 off, cut without the pattern up to a whole step), and no block
     * one flat colour where its colour falls between two of the panel's steps (a band) ---- */
    fade(0, 0, W, 200, 0, 0x2B1E4F, 0x07080F, LV_GRAD_DIR_VER);
    const int from[3] = {0x2B, 0x1E, 0x4F}, to[3] = {0x07, 0x08, 0x0F}, step[3] = {8, 4, 8};
    double worst = 0;
    int flat = 0, between = 0;
    for (int y0 = 0; y0 < 200; y0 += 4)
        for (int c = 0; c < 3; c++) {
            double sum = 0, want = 0;
            int lo = 255, hi = 0, mixed = 1;
            for (int y = y0; y < y0 + 4; y++) {
                for (int x = 0; x < 16; x++) {
                    uint16_t p = px(x, y);
                    int v = c == 0 ? R5(p) : c == 1 ? G6(p) : B5(p);
                    sum += v;
                    lo = v < lo ? v : lo, hi = v > hi ? v : hi;
                }
                /* (LVGL's colour is in whole levels, near this: a level's margin either side) */
                double v = at(from[c], to[c], y, 200) / step[c], frac = v - (int)v;
                want += at(from[c], to[c], y, 200);
                mixed = mixed && frac * step[c] > 1.2 && frac * step[c] < step[c] - 1.2 && (int)v == (int)(at(from[c], to[c], y0, 200) / step[c]);
            }
            double e = sum / 64 * step[c] - want / 4;
            if (e > worst || -e > worst) worst = e > 0 ? e : -e;
            between += mixed;
            flat += mixed && lo == hi;
        }
    CHECKF(worst <= 0.7, "blocks on average within 0.7 of 255 of their colour (worst %.2f)", worst);
    CHECKF(between > 20 && flat == 0, "%d of %d blocks between two steps in one flat colour", flat, between);

    /* ---- the coral to amber selection, a pill 300 x 38 across: its corners cut as before
     * (the screen's black outside the curve), its middle column by column on average the
     * colour at its place (within 0.8 of 255; from LVGL's 8 bits 0.99) ---- */
    fade(10, 20, 300, 38, LV_RADIUS_CIRCLE, 0xFF7A59, 0xFFC24B, LV_GRAD_DIR_HOR);
    CHECK(px(10, 20) == 0 && px(309, 20) == 0 && px(10, 57) == 0 && px(309, 57) == 0);
    CHECK(px(29, 20) != 0 && px(10, 39) != 0);                    /* (the curve's top and its left end) */
    double worst_h = 0;
    for (int x = 20; x + 4 <= 290; x += 4) {
        double sum = 0, want = 0;
        for (int yy = 24; yy < 28; yy++)
            for (int xx = x; xx < x + 4; xx++) sum += G6(px(10 + xx, 20 + yy)) * 4;
        for (int xx = x; xx < x + 4; xx++) want += at(0x7A, 0xC2, xx, 300);
        double e = sum / 16 - want / 4;
        if (e > worst_h || -e > worst_h) worst_h = e > 0 ? e : -e;
    }
    CHECKF(worst_h <= 0.8, "columns on average within 0.8 of 255 of their green (worst %.2f)", worst_h);
    return t_result();
}
