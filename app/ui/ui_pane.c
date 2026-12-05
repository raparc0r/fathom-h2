/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Home's pane (home.layout's [pane]): a picture beside Home's rows, as an iPod classic's. The cover of what
 * plays (read once a song, at the pane's size), or the selected item's icon: the layout's own picture for it
 * ([icon_images]) or Fathom's, large; a line under it with the item's name, or the song's. */
#include "ui/ui_internal.h"
#include "pixel_icons.h"   /* (its grid: Fathom's pixel icons drawn larger by whole pixels) */

#define PANE_GAP 4                 /* between the picture and its name */

static struct {
    lv_obj_t *box;                 /* the pane's place (nothing of its own: what it holds is drawn) */
    lv_obj_t *frame;               /* ...its bg, border and corners */
    lv_obj_t *img, *icon, *name;   /* the picture (a cover, a picture of the layout's, a pixel icon), a glyph icon, the name */
    uint16_t *px;                  /* the cover at the pane's size (RGB565, then its corners' A8 when they are round) */
    lv_image_dsc_t dsc;
    int size, round;               /* the picture's px, and whether its corners are round */
    int top, name_h;               /* the picture's top in the pane; its name's line and the gap over it (0: none) */
    int cover, hid;                /* it shows the cover of what plays (1), or item hid's icon */
    const layout_t *look;          /* the layout and theme it was made for */
    int gen;
    char key[560];                 /* what it shows: "a<album>", "p<episode>", "r<station>" (a cover), "i<icon>" */
} P = {.gen = -1, .hid = -1};

/* ([pane] radius: as the corners of everything else, square unless the theme's are round) */
static int pane_radius(const layout_t *l, int w, int h)
{
    int r = lay_radius(l->pane.radius), half = (w < h ? w : h) / 2;
    return r > half ? half : r;
}

/* The cover's corners, round as the pane's: how much of each pixel shows (A8 after its pixels), made with it */
void cover_corners(uint8_t *a, int size, int r)
{
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            /* (the nearest point of the square less its corners: a pixel there is whole) */
            int cx = x < r ? r : x >= size - r ? size - 1 - r : x, cy = y < r ? r : y >= size - r ? size - 1 - r : y;
            if (cx == x || cy == y) { a[y * size + x] = 255; continue; }
            int in = 0;                    /* (of 16 points in the pixel, those inside the corner's circle) */
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    int dx = 8 * (x - cx) + 2 * sx - 3, dy = 8 * (y - cy) + 2 * sy - 3;   /* (eighths of a pixel) */
                    in += dx * dx + dy * dy <= 64 * r * r;
                }
            a[y * size + x] = (uint8_t)(in * 255 / 16);
        }
}

static void pane_free(void)
{
    free(P.px);
    P.px = NULL;
    P.key[0] = '\0';
    P.cover = 0;
    P.hid = -1;
}

void pane_forget(char kind)
{
    if (kind && P.key[0] != kind) return;
    P.key[0] = '\0';                               /* (read again at the next drawing: its memory kept) */
    P.hid = -1;
}

/* The pane made (once) and styled for the layout l and the theme: its place, its box, its name's font */
static void pane_make(const layout_t *l)
{
    const theme_t *t = T();
    if (!P.box) {
        P.box = box(S.list, 0, 0, 1, 1);            /* (made after the rows: over them) */
        P.frame = box(P.box, 0, 0, 1, 1);
        P.img = lv_image_create(P.box);
        lv_obj_remove_flag(P.img, LV_OBJ_FLAG_CLICKABLE);
        P.icon = label(P.box);
        P.name = label(P.box);
        lv_obj_set_style_text_align(P.name, LV_TEXT_ALIGN_CENTER, 0);
    }
    pane_free();                                     /* (another size, other corners: the cover read again) */
    int w = l->pane.w, h = l->pane.h, r = pane_radius(l, w, h);
    lv_obj_set_pos(P.box, l->pane.x, l->pane.y);
    lv_obj_set_size(P.box, w, h);
    lv_obj_set_size(P.frame, w, h);
    lv_obj_set_style_radius(P.frame, r, 0);
    lv_obj_set_style_bg_color(P.frame, C(layout_rgb(l->pane.bg, t)), 0);
    lv_obj_set_style_bg_opa(P.frame, l->pane.bg.set ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(P.frame, l->pane.border, 0);
    lv_obj_set_style_border_color(P.frame, C(layout_rgb(l->pane.border_color, t)), 0);
    lv_obj_set_style_border_opa(P.frame, LV_OPA_COVER, 0);
    const lv_font_t *nf = lay_font(l->pane.font, l->pane.font_px, l->list.face);
    style_label(P.name, nf, layout_rgb(l->pane.color, t));
    P.name_h = l->pane.name ? lv_font_get_line_height(nf) + PANE_GAP : 0;
    P.size = layout_pane_size(l, P.name_h);
    if (P.size < 1) P.size = 1;
    P.round = r > 0;
    P.top = (h - P.size - P.name_h) / 2;           /* (the picture and its name together, in the pane's middle) */
    int in = LAYOUT_PANE_INSET + l->pane.border;
    lv_obj_set_pos(P.name, in, P.top + P.size + PANE_GAP);
    lv_obj_set_size(P.name, w - 2 * in, lv_font_get_line_height(nf));
    show(P.name, l->pane.name);
    /* Fathom's large icon in the picture's place: the radio's sign's font, as large as a cover of this size
     * shows it on Now Playing (ui_layout.c's cover) */
    style_label(P.icon, S.f->icon_big ? S.f->icon_big : S.f->icon ? S.f->icon : S.f->title, layout_rgb(l->list.icon_color, t));
    lv_obj_set_style_transform_scale(P.icon, (S.f->icon_big ? 256 : 256 * 3) * P.size / LIB_ART_LARGE, 0);
    lv_obj_set_style_image_recolor(P.img, C(layout_rgb(l->list.icon_color, t)), 0);
    P.look = l;
    P.gen = S.theme_gen;
}

/* The cover of what plays, at the pane's size, into P.px (1), or nothing to show (0): a song's album's, an
 * episode's show's, a station's logo. Read once a song (the library's file of it, 37 KB, for a moment) and scaled. */
static int pane_cover(void)
{
    const size_t big_n = (size_t)LIB_ART_LARGE * LIB_ART_LARGE * 2;
    uint16_t *big = malloc(big_n);
    int ok = 0;
    if (!big) return 0;
    if (S.now.podcast) {
        const player_episode_t *e = S.player ? player_episode(S.player, NULL, NULL) : NULL;
        char p[800];
        FILE *f = NULL;
        if (e && pod_dir()[0]) {
            pod_cover_path(pod_dir(), e->id, p, sizeof p);
            f = fopen(p, "rbe");
        }
        ok = f && fread(big, 1, big_n, f) == big_n;
        if (f) fclose(f);
    } else if (S.now.radio) {
        const radio_station_t *st = S.player ? player_radio_station(S.player) : NULL;
        char id[13] = "";
        if (st) ricon_station_id(st, id);
        ok = id[0] && ricon_read(id, LIB_ART_LARGE, big);
    } else {
        ok = S.lib && library_art(S.lib, S.now.track.album_id, LIB_ART_LARGE, big) == 0;
    }
    if (ok) {
        int n = P.size;
        size_t bytes = (size_t)n * n * (P.round ? 3 : 2);
        if (!P.px) P.px = malloc(bytes);
        ok = P.px != NULL;
        if (ok) {
            if (n == LIB_ART_LARGE) memcpy(P.px, big, big_n);
            else lay_scale_565(big, LIB_ART_LARGE, P.px, n);
            if (P.round) cover_corners((uint8_t *)P.px + (size_t)n * n * 2, n, pane_radius(P.look, n, n));
            image_dsc(&P.dsc, P.round ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565, n, n, P.px, bytes);
            lv_image_cache_drop(&P.dsc);           /* (the same descriptor, new pixels) */
        }
    }
    free(big);
    return ok;
}

/* ...or Home's item hid's icon: the layout's own picture for it ([icon_images], tinted as the rows' with tint = yes)
 * where it fits the picture's place, else Fathom's, large */
static void pane_icon(const layout_t *l, int hid)
{
    int cx = l->pane.w / 2, cy = P.top + P.size / 2;
    const lv_image_dsc_t *own = icon_picture(l, hid);
    if (own && ((int)own->header.w > P.size || (int)own->header.h > P.size)) own = NULL;
    show(P.icon, !own && !T()->icons_pixel && S.f->icon);
    show(P.img, own || T()->icons_pixel);
    if (own) {                                     /* (a whole number of times its size, up to two thirds of the room) */
        int w = (int)own->header.w, h = (int)own->header.h, k = P.size * 2 / 3 / (w > h ? w : h);
        if (k < 1) k = 1;
        lv_image_set_src(P.img, own);
        lv_image_set_antialias(P.img, true);
        lv_image_set_pivot(P.img, 0, 0);
        lv_image_set_scale(P.img, (uint32_t)(256 * k));
        lv_obj_set_style_image_recolor_opa(P.img, l->icon_tint ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_pos(P.img, cx - w * k / 2, cy - h * k / 2);
    } else if (T()->icons_pixel) {                 /* (whole pixels a cell, about two thirds of the room: its edges stay sharp) */
        int cell = P.size * 2 / 3 / PIXEL_ICON_GRID;
        if (cell < PIXEL_ICON_SCALE) cell = PIXEL_ICON_SCALE;
        int side = PIXEL_ICON_GRID * cell;
        lv_image_set_src(P.img, pixel_icon(hid));
        lv_image_set_antialias(P.img, false);
        lv_image_set_pivot(P.img, 0, 0);
        lv_image_set_scale(P.img, (uint32_t)(256 * cell / PIXEL_ICON_SCALE));
        lv_obj_set_style_image_recolor_opa(P.img, LV_OPA_COVER, 0);
        lv_obj_set_pos(P.img, cx - side / 2, cy - side / 2);
    } else if (S.f->icon) {
        char g[5];
        utf8_of(hid == H_UPDATE ? UPDATE_ICON : HOME_ICON[hid], g);
        set_text(P.icon, g);
        lv_obj_update_layout(P.icon);
        int iw = lv_obj_get_width(P.icon), ih = lv_obj_get_height(P.icon);
        lv_obj_set_style_transform_pivot_x(P.icon, iw / 2, 0);
        lv_obj_set_style_transform_pivot_y(P.icon, ih / 2, 0);
        lv_obj_set_pos(P.icon, cx - iw / 2, cy - ih / 2);
    }
}

void pane_render(const level_t *l)
{
    const layout_t *look = g_look;
    int on = l->kind == L_HOME && look == &g_home_layout && look->pane.on && S.home_n > 0;
    if (!on) {
        if (P.box) show(P.box, 0);
        if (P.px || P.key[0]) pane_free();         /* (its memory back while Home doesn't show) */
        return;
    }
    if (P.look != look || P.gen != S.theme_gen || !P.box) pane_make(look);
    show(P.box, 1);
    /* what it shows: the cover of what plays (show = playing), or the selected item's icon */
    int sel = l->sel < S.home_n ? l->sel : S.home_n - 1, hid = S.home[sel];
    if (hid == H_PACKS) hid = H_UPDATE;            /* (the offer of packs: the update's icon) */
    char key[sizeof P.key];
    if (look->pane.show == LPANE_PLAYING && S.now.active) {
        const radio_station_t *st = S.now.radio && S.player ? player_radio_station(S.player) : NULL;
        const player_episode_t *e = S.now.podcast && S.player ? player_episode(S.player, NULL, NULL) : NULL;
        if (S.now.radio) snprintf(key, sizeof key, "r%s", st ? st->url : "");
        else if (S.now.podcast) snprintf(key, sizeof key, "p%s", e ? e->id : "");
        else snprintf(key, sizeof key, "a%lld", (long long)S.now.track.album_id);
    } else {
        snprintf(key, sizeof key, "i");
    }
    if (strcmp(key, P.key)) {                      /* (Home is drawn every second: anything only when it changes) */
        snprintf(P.key, sizeof P.key, "%s", key);
        P.cover = key[0] != 'i' && pane_cover();   /* (no cover to be had: the item's icon until the song changes) */
        P.hid = -1;
        if (P.cover) {
            show(P.icon, 0);
            show(P.img, 1);
            lv_image_set_src(P.img, &P.dsc);
            lv_image_set_scale(P.img, LV_SCALE_NONE);
            lv_image_set_antialias(P.img, true);
            lv_obj_set_style_image_recolor_opa(P.img, LV_OPA_TRANSP, 0);
            lv_obj_set_pos(P.img, (look->pane.w - P.size) / 2, P.top);
        }
    }
    if (!P.cover && hid != P.hid) {                /* (the selected item's, as the selection moves) */
        pane_icon(look, hid);
        P.hid = hid;
    }
    if (look->pane.name) {                         /* the song's title under its cover, else the item's name */
        char main[256] = "", meta[128];
        int playing;
        if (P.cover) snprintf(main, sizeof main, "%s", S.now.track.title);
        else row_words(l, sel, main, sizeof main, meta, sizeof meta, &playing, 1);
        if (!text_is(P.name, main)) set_text(P.name, main);
    }
}

int ui_test_pane(const char **key, int *cover, unsigned *middle)
{
    if (!P.box || lv_obj_has_flag(P.box, LV_OBJ_FLAG_HIDDEN)) return 0;
    if (key) *key = P.key;
    if (cover) *cover = P.cover;
    if (middle) *middle = P.cover && P.px ? P.px[(size_t)(P.size / 2) * P.size + P.size / 2] : 0;
    return 1;
}

/* A bar selection beside the pane, not under it: [x, x + w) of the screen's width */
void pane_bar_span(const layout_t *l, int *x, int *w)
{
    if (!l->pane.on || l->screen != LAYOUT_HOME) return;
    if (l->pane.x >= UI_W - l->list.margin_r) *w = l->pane.x - *x;           /* (the pane at the right) */
    else if (l->pane.x + l->pane.w <= l->list.margin_l) {                     /* (...at the left) */
        *w -= l->pane.x + l->pane.w - *x;
        *x = l->pane.x + l->pane.w;
    }
}

/* The scroll bar's x: at the screen's right, or left of a pane at the right */
int pane_posbar_x(const layout_t *l)
{
    int right = l->pane.on && l->screen == LAYOUT_HOME && l->pane.x >= UI_W - l->list.margin_r ? l->pane.x : UI_W;
    return right - l->list.sb_w - l->list.sb_right;
}
