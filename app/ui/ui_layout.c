/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * A screen drawn from a layout (ui/layout.h): its elements made once, when the
 * theme is applied (lay_build), and then only what changed set again
 * (lay_update: every render, once a second at least). The screen's own code
 * in ui.c says what each call and state is now; nothing here knows what a
 * song is.
 */
#include "ui/ui_internal.h"

#include <math.h>

const lv_font_t *lay_font(int role, int px, int face)
{
    switch (role) {
    case LFONT_META: return S.f->meta;
    case LFONT_SUB: return S.f->sub;
    case LFONT_TITLE: return S.f->title;
    case LFONT_HEAD: return S.f->head;
    case LFONT_VALUE: return VALUE_FONT;
    case LFONT_PX: {
        const lv_font_t *f = S.hooks.font_px ? S.hooks.font_px(T(), px, face) : NULL;
        if (f) return f;
        /* (no such size to be had: the theme's own nearest) */
        return px >= 21 ? S.f->title : px >= 18 ? S.f->body : S.f->meta;
    }
    default: return S.f->body;
    }
}

static const lv_font_t *font_of(const layout_elem_t *e, int role) { return lay_font(role, e->font_px, e->face); }

/* All square unless the theme's corners are round (its [shape] corner) */
int lay_radius(int radius)
{
    const theme_t *t = T();
    if (t->corner != THEME_CORNER_ROUND) return 0;
    if (radius == LAYOUT_RADIUS_THEME) return t->selection_bar ? 0 : t->radius;
    if (radius == LAYOUT_RADIUS_PILL) return LV_RADIUS_CIRCLE;
    return radius;
}

static int radius_of(const layout_elem_t *e) { return lay_radius(e->radius); }

static uint32_t rgb(layout_color_t c) { return layout_rgb(c, T()); }

/* a pixel's three colours apart (r 5 bits, g 6, b 5), and together again */
#define R5(p) ((p) >> 11)
#define G6(p) (((p) >> 5) & 63)
#define B5(p) ((p) & 31)

/* A fill of an element's that runs to `to` (not set: one colour), as its gradient says */
static void grad(lv_obj_t *o, layout_color_t to, int horizontal) { fill_to(o, to.set, to.set ? rgb(to) : 0, horizontal); }

/* k of n of the way from colour a to colour b (a bar's segment in a gradient: the colour at its place) */
static uint32_t mix(uint32_t a, uint32_t b, int k, int n)
{
    if (n <= 0) return a;
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        int ca = (int)(a >> sh & 255), cb = (int)(b >> sh & 255);
        out |= (uint32_t)(ca + (cb - ca) * k / n) << sh;
    }
    return out;
}

/* An element's border ("border = 2"): a box's at its edges; any other's drawn over
 * its edge, inside its box, what is in it left where it was (its padding less the
 * border's width, which LVGL adds to it) */
static void border_make(lv_obj_t *o, const layout_elem_t *e)
{
    if (!e->border) return;
    lv_obj_set_style_border_width(o, e->border, 0);
    lv_obj_set_style_border_color(o, C(rgb(e->border_color)), 0);
    if (e->kind == LK_BOX) return;
    lv_obj_set_style_border_post(o, true, 0);
    lv_obj_set_style_pad_all(o, -e->border, 0);
}

/* ...and its colour in the states that hold */
static void border_update(lv_obj_t *o, const layout_elem_t *e, layout_flags_t flags)
{
    if (e->border) set_border_color(o, rgb(layout_color_in(e, LP_BORDER_COLOR, flags, e->border_color)));
}

const lv_image_dsc_t *lay_picture(const layout_t *l, uint16_t at)
{
    return at && S.hooks.picture ? S.hooks.picture(T(), layout_str(l, at)) : NULL;
}

static lv_obj_t *image(lv_obj_t *parent, const lv_image_dsc_t *src)
{
    lv_obj_t *o = lv_image_create(parent);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    if (src) lv_image_set_src(o, src);
    return o;
}

/* Where a part was put, for what is placed by it and for lay_update */
static void part_at(lay_part_t *p, int x, int y, int w, int h)
{
    p->x = x;
    p->y = y;
    p->w = w;
    p->h = h;
}

/* The music's level an element shows (LSRC_LEVEL...: a bar's, a dial's, a strip's), or -1: none */
static int level_src(const layout_elem_t *e)
{
    int s = e->kind == LK_IMAGE ? e->follow - 1 : e->kind == LK_PROGRESS || e->kind == LK_DIAL ? e->source : -1;
    return s >= LSRC_LEVEL ? s : -1;
}

/* A value a bar or a dial shows (LSRC_*), at no less than none and no more than all of it: its max */
static int source_at(const lay_values_t *val, int src, int *at)
{
    int max = val->max[src];
    *at = val->num[src] > max ? max : val->num[src];
    if (*at < 0) *at = 0;
    return max;
}

/* A strip of frames showing its frame (and, with steps, its row: the value's) */
static void strip_show(const lay_part_t *p, const layout_elem_t *e)
{
    if (e->steps) lv_obj_set_pos(p->strip, -p->frame * p->frame_w, -p->step * p->frame_h);
    else lv_obj_set_pos(p->strip, -(p->frame % e->columns) * p->frame_w, -(p->frame / e->columns) * p->frame_h);
}

/* At x, y; or, as wide as its text and placed from the right, against that edge */
static void place(lv_obj_t *o, const layout_elem_t *e, int x, int y)
{
    if (e->x != LAYOUT_UNSET || e->w != LAYOUT_UNSET) lv_obj_set_pos(o, x, y);
    else lv_obj_align(o, LV_ALIGN_TOP_RIGHT, -e->right, y);
}

static int text_top(const lay_view_t *v, int i);

/* How tall a text of several lines is at most: that many lines, and the room between them */
static int lines_full_h(const layout_elem_t *e, const lv_font_t *f)
{
    return e->lines * lv_font_get_line_height(f) + (e->lines - 1) * e->line_space;
}

/* How tall a text is at most: its box as built (the lines it may take, or the
 * h it was given), or a line. (Built already: it is before what is placed
 * below it in the file.) */
static int text_full_h(const lay_view_t *v, int i)
{
    const layout_elem_t *e = &v->l->el[i];
    const lay_part_t *p = &v->part[i];
    if (p->obj && p->h > 0) return p->h;
    return e->kind == LK_TEXT ? lv_font_get_line_height(font_of(e, e->font)) : 0;
}

/* The top of an element placed below a text, before anything is said: under
 * the most that text can take (lay_update moves it up to what it takes) */
static int below_top(const lay_view_t *v, const layout_elem_t *e)
{
    const layout_elem_t *t = &v->l->el[e->below];
    int top = t->kind == LK_TEXT ? text_top(v, e->below) : v->part[e->below].y;   /* (a box's or picture's: as built) */
    return top + text_full_h(v, e->below) + e->below_gap;
}

/* Where a text's line starts down the screen (its box's top, for one with h in
 * px): worked out from the layout alone, so one text can be placed by others
 * that come after it in the file */
static int text_top(const lay_view_t *v, int i)
{
    const layout_t *l = v->l;
    const layout_elem_t *e = &l->el[i];
    const lv_font_t *f = font_of(e, e->font);
    int x, y, w, h, lh = lv_font_get_line_height(f);
    layout_place(e, v->W, v->H, -1, -1, &x, &y, &w, &h);
    if (e->y == LAYOUT_UNSET && e->bottom != LAYOUT_UNSET && h < 0)   /* from the bottom: one line, or the most it may take */
        y = v->H - e->bottom - (e->lines ? lines_full_h(e, f) : lh);
    if (e->below >= 0) y = below_top(v, e);
    if (e->between[0] >= 0) {
        /* half way between the first's baseline and the second's capitals
         * (neither is itself placed so: the reader refuses that) */
        const layout_elem_t *a = &l->el[e->between[0]], *b = &l->el[e->between[1]];
        const lv_font_t *fa = font_of(a, a->font), *fb = font_of(b, b->font);
        int ct, ch;
        cap_metrics(fb, &ct, &ch);
        int base = text_top(v, e->between[0]) + lv_font_get_line_height(fa) - fa->base_line;
        y = (base + text_top(v, e->between[1]) + ct) / 2 - h / 2 + 1;
    }
    if (e->h_font >= 0) {
        /* in a line of another size: on its foot, in its middle, or at its top */
        int room = lv_font_get_line_height(font_of(e, e->h_font));
        y += e->valign == LVALIGN_BOTTOM ? room - lh : e->valign == LVALIGN_MIDDLE ? (room - lh) / 2 : 0;
    }
    return y;
}

static void build_text(lay_view_t *v, int i)
{
    const layout_t *l = v->l;
    const layout_elem_t *e = &l->el[i];
    lay_part_t *p = &v->part[i];
    lv_obj_t *o = label(v->parent);
    p->obj = o;
    p->font = font_of(e, e->font);
    style_label(o, p->font, rgb(e->color));
    if (e->letter_space) lv_obj_set_style_text_letter_space(o, e->letter_space, 0);
    if (e->line_space) lv_obj_set_style_text_line_space(o, e->line_space, 0);
    int x, y, w, h, lh = lv_font_get_line_height(p->font);
    layout_place(e, v->W, v->H, -1, -1, &x, &y, &w, &h);
    y = text_top(v, i);
    if (e->h_font >= 0) h = -1;
    if (e->lines) h = lines_full_h(e, p->font);   /* (as tall as that many lines) */
    if (e->ends_before >= 0) w = v->W - x - 80;                /* (until the first update says where it ends) */
    border_make(o, e);
    int b = e->border;
    if (e->pad || b) lv_obj_set_style_pad_hor(o, e->pad - b, 0);
    if (e->wrap) {
        lv_obj_set_size(o, w, h);
        lv_label_set_long_mode(o, LV_LABEL_LONG_DOT);     /* after sizing: as many lines as fit, then "..." */
    } else {
        lv_obj_set_width(o, w > 0 ? w : LV_SIZE_CONTENT);
        if (e->overflow == LOVER_CLIP) lv_label_set_long_mode(o, LV_LABEL_LONG_CLIP);
        if (h > 0) {
            /* one line in a taller box: where in it */
            int ct, ch, top = 0;
            cap_metrics(p->font, &ct, &ch);
            if (e->valign == LVALIGN_CAPS) top = (h - ch + 1) / 2 - ct;   /* (rounded once: an odd px goes above, as many above as below) */
            else if (e->valign == LVALIGN_MIDDLE) top = h / 2 - lh / 2;   /* (as LVGL centres one thing in another) */
            else if (e->valign == LVALIGN_BOTTOM) top = h - lh;
            lv_obj_set_height(o, h);
            lv_obj_set_style_pad_top(o, top - b, 0);
            /* The line's whole height (its accents and descenders' room) inside, even
             * where the box is a little lower than the line: else the line didn't fit
             * the box's height, and scrolling (overflow = scroll) moved it up and down
             * though it fitted across (Side B's artist and album, between the label's
             * lines). The box itself, and a bg drawn in it, keep their height. */
            lv_obj_set_style_pad_bottom(o, LV_MIN(0, h - top - lh) - b, 0);
        }
    }
    if (e->align != LALIGN_LEFT)
        lv_obj_set_style_text_align(o, e->align == LALIGN_CENTER ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_RIGHT, 0);
    int has_bg = e->bg.set || e->border;           /* (a ground of its own, or only in a state, or a border: its corners either way) */
    for (int s = 0; s < e->n_state; s++) has_bg |= e->state[s].prop == LP_BG;
    if (e->bg.set) fill(o, rgb(e->bg));
    if (e->bg_to.set) grad(o, e->bg_to, e->grad_h);
    if (has_bg) lv_obj_set_style_radius(o, radius_of(e), 0);
    if (e->overflow == LOVER_SCROLL) marquee_calm(o);
    lv_label_set_text(o, "");
    part_at(p, x, y, w, h);
    place(o, e, x, y);
}

static void build_cover(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    lay_cover_t *c = &v->cover;
    int x, y, w, h, size = e->w;
    layout_place(e, v->W, v->H, size, size, &x, &y, &w, &h);
    int hard = e->shadow == LSHADOW_HARD || (e->shadow == LSHADOW_THEME && T()->shadow_hard);
    c->size = size;
    c->shadow = box(v->parent, x + e->shadow_off, y + e->shadow_off, size, size);
    fill(c->shadow, rgb(e->shadow_color));
    show(c->shadow, hard);
    c->shadow_on = hard;
    c->art = box(v->parent, x, y, size, size);
    c->spin = e->spin;
    c->round = e->spin && e->radius == LAYOUT_RADIUS_PILL;
    /* (round and turning: the picture's own alpha makes it round, made once for the size;
     * clipping the corners took a layer drawn at every turn) */
    lv_obj_set_style_clip_corner(c->art, !c->round, 0);
    lv_obj_set_style_radius(c->art, radius_of(e), 0);
    fill(c->art, rgb(e->bg));
    border_make(c->art, e);
    c->img = lv_image_create(c->art);
    lv_obj_set_pos(c->img, 0, 0);
    if (c->spin) {
        lv_image_set_pivot(c->img, size / 2, size / 2);
        /* (turned, each pixel from one of the picture's, not four blended: half the
         * drawing, which was most of the 8 % a turning cover took on the H2) */
        lv_image_set_antialias(c->img, false);
    }
    show(c->img, 0);
    /* with no picture: an icon (the radio's, a podcast's), in the icon font or Pixel Pastel's own */
    c->icon = label(c->art);
    lv_label_set_text(c->icon, "");   /* (the icon font has no letters) */
    style_label(c->icon, S.f->icon_big ? S.f->icon_big : S.f->icon ? S.f->icon : S.f->title, rgb(e->color));
    lv_obj_set_style_transform_scale(c->icon, (S.f->icon_big ? 256 : 256 * 3) * size / 136, 0);
    lv_obj_set_style_transform_pivot_x(c->icon, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(c->icon, LV_PCT(50), 0);
    lv_obj_center(c->icon);
    show(c->icon, 0);
    c->icon_px = lv_image_create(c->art);
    lv_obj_set_style_image_recolor_opa(c->icon_px, LV_OPA_COVER, 0);
    lv_obj_set_style_image_recolor(c->icon_px, C(rgb(e->color)), 0);
    lv_obj_center(c->icon_px);
    show(c->icon_px, 0);
    /* paused: the cover dims and shows two bars (pause_color), or the theme's picture in its middle (pause_image) */
    c->pause = box(c->art, 0, 0, size, size);
    const lv_image_dsc_t *sign = lay_picture(v->l, e->file);
    if (sign) {
        lv_obj_center(image(c->pause, sign));
    } else {
        if (c->round) lv_obj_set_style_radius(c->pause, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(c->pause, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(c->pause, LV_OPA_50, 0);
        for (int i = 0; i < 2; i++) {
            lv_obj_t *bar = box(c->pause, (50 + i * 24) * size / 136, 44 * size / 136, 12 * size / 136, 48 * size / 136);
            lv_obj_set_style_bg_color(bar, e->marker_color.set ? C(rgb(e->marker_color)) : lv_color_white(), 0);
            lv_obj_set_style_bg_opa(bar, LV_OPA_90, 0);
        }
    }
    show(c->pause, 0);
    c->pause_on = e->pause;
    if (p) {
        p->obj = c->art;
        p->shadow = c->shadow;
        part_at(p, x, y, size, size);
    }
}

/* One UTF-8 character of s into out (5 bytes); s after it */
static const char *utf8_one(const char *s, char out[5])
{
    int n = 1;
    while (n < 4 && ((unsigned char)s[n] & 0xC0) == 0x80) n++;
    memcpy(out, s, (size_t)n);
    out[n] = '\0';
    return s + n;
}

static uint32_t utf8_cp(const char *s)
{
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] < 0x80) return u[0];
    if (u[0] < 0xE0) return (uint32_t)(u[0] & 0x1F) << 6 | (u[1] & 0x3F);
    if (u[0] < 0xF0) return (uint32_t)(u[0] & 0x0F) << 12 | (uint32_t)(u[1] & 0x3F) << 6 | (u[2] & 0x3F);
    return (uint32_t)(u[0] & 0x07) << 18 | (uint32_t)(u[1] & 0x3F) << 12 | (uint32_t)(u[2] & 0x3F) << 6 | (u[3] & 0x3F);
}

/* A bar written in characters ([progress] style = text): as many cells as w holds of
 * its font's wider character, the part done in its first (color), the rest in its
 * second (in bg, the colour of the track): "[########.......]" with the brackets
 * a text of the layout's. Two labels, set again only when a cell changes. */
static void build_progress_text(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    const lv_font_t *f = font_of(e, e->font);
    int x, y, w, h, lh = lv_font_get_line_height(f);
    layout_place(e, v->W, v->H, 0, lh, &x, &y, &w, &h);
    part_at(p, x, y, w, h);
    const char *c = e->chars ? layout_str(v->l, e->chars) : "#.";
    utf8_one(utf8_one(c, p->ch_done), p->ch_rest);
    int a = lv_font_get_glyph_width(f, utf8_cp(p->ch_done), 0), b = lv_font_get_glyph_width(f, utf8_cp(p->ch_rest), 0);
    p->cell_w = a > b ? a : b;
    if (p->cell_w < 1) p->cell_w = 1;
    p->cells = w / p->cell_w;
    p->obj = lv_label_create(v->parent);
    p->rest = lv_label_create(v->parent);
    for (int k = 0; k < 2; k++) {                     /* (each character in a cell of the wider's width) */
        lv_obj_t *o = k ? p->rest : p->obj;
        lv_obj_set_style_text_font(o, f, 0);
        lv_obj_set_style_text_letter_space(o, p->cell_w - (k ? b : a), 0);
        lv_label_set_long_mode(o, LV_LABEL_LONG_CLIP);
        lv_obj_set_pos(o, x, y + (h - lh) / 2);
        lv_label_set_text(o, "");
    }
    p->font = f;
    p->lit = -1;
}

static int bar_upright(const layout_elem_t *e) { return e->direction == LDIR_UP || e->direction == LDIR_DOWN; }

/* A bar of the music's level that holds its peak (peak = yes): a moment at the highest it has
 * been, then falling to the level, as a meter's peaks do */
static int bar_peak(const layout_elem_t *e) { return e->kind == LK_PROGRESS && e->peak && e->source >= LSRC_LEVEL; }

/* A bar's length: across, or down for one that fills up or down */
static int bar_len(const lay_part_t *p, const layout_elem_t *e) { return bar_upright(e) ? p->h : p->w; }

/* The point on a bar's middle line `d` px from the end it fills from (its knob's middle, its marker's place) */
static void bar_point(const lay_part_t *p, const layout_elem_t *e, int d, int *x, int *y)
{
    *x = p->x + (e->direction == LDIR_LEFT ? p->w - d : e->direction == LDIR_RIGHT ? d : p->w / 2);
    *y = p->y + (e->direction == LDIR_UP ? p->h - d : e->direction == LDIR_DOWN ? d : p->h / 2);
}

/* A bar's part done, `d` px of it from the end it fills from: its box in the bar, and its picture
 * kept where the bar is (cut where the bar has got to, not squeezed) */
static void bar_done(lay_part_t *p, const layout_elem_t *e, int d)
{
    int x = e->direction == LDIR_LEFT ? p->w - d : 0, y = e->direction == LDIR_UP ? p->h - d : 0;
    lv_obj_set_pos(p->fill, x, y);
    lv_obj_set_size(p->fill, bar_upright(e) ? p->w : d, bar_upright(e) ? d : p->h);
    if (p->done) lv_obj_set_pos(p->done, -x, -y);
}

static void build_progress(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    if (e->style == LSTYLE_TEXT) { build_progress_text(v, e, p); return; }
    int x, y, w, h;
    layout_place(e, v->W, v->H, 0, 0, &x, &y, &w, &h);
    part_at(p, x, y, w, h);
    const lv_image_dsc_t *track = lay_picture(v->l, e->bar_bg), *done = lay_picture(v->l, e->bar_image);
    /* (a bar of pictures is one bar, whatever the theme's progress) */
    p->segments = e->style == LSTYLE_SEGMENTS || (e->style == LSTYLE_THEME && T()->progress_segments && !e->bar_image && !e->bar_bg);
    p->obj = box(v->parent, x, y, w, h);
    if (track) {                                           /* (its track a picture, whole, under the part done) */
        lv_obj_set_pos(image(p->obj, track), 0, 0);
        p->bg_pic = 1;
    } else {
        fill(p->obj, rgb(e->bg));
        grad(p->obj, e->bg_to, e->grad_h);                 /* (the track, and the part done: each its own run) */
    }
    p->fill = box(p->obj, 0, 0, 0, 0);                     /* (children are cut at their parent's edges: the picture too) */
    if (done) p->done = image(p->fill, done);
    else {
        fill(p->fill, rgb(e->color));
        grad(p->fill, e->color_to, e->grad_h);
    }
    bar_done(p, e, 0);
    lv_obj_set_style_radius(p->obj, radius_of(e), 0);      /* (theme, pill or px; square unless corners are round) */
    lv_obj_set_style_radius(p->fill, radius_of(e), 0);
    border_make(p->obj, e);                                /* (over the bar and what is done of it) */
    show(p->obj, !p->segments);
    /* as segments: a pixel taller each way than the bar they stand for (wider, up or down), the first
     * at the end it fills from */
    int n = e->segments, up = bar_upright(e), seg = ((up ? h : w) - (n - 1) * e->gap) / n;
    if (seg < 1) seg = 1;
    p->seg = p->segments ? calloc((size_t)n, sizeof *p->seg) : NULL;
    for (int i = 0; p->seg && i < n; i++) {
        int j = e->direction == LDIR_LEFT || e->direction == LDIR_UP ? n - 1 - i : i;   /* (its place, from the left or the top) */
        p->seg[i] = up ? box(v->parent, x - 1, y + j * (seg + e->gap), w + 2, seg)
                       : box(v->parent, x + j * (seg + e->gap), y - 1, seg, h + 2);
        fill(p->seg[i], rgb(e->bg));
    }
    if (!p->seg) p->segments = 0;
    /* a picture that moves along it, its middle where the bar has got to */
    const lv_image_dsc_t *knob = lay_picture(v->l, e->file);
    if (knob) {
        p->knob = image(v->parent, knob);
        p->knob_w = (int)knob->header.w;
        p->knob_h = (int)knob->header.h;
        bar_point(p, e, 0, &p->knob_x, &p->knob_y);
        p->knob_x -= p->knob_w / 2;
        p->knob_y -= p->knob_h / 2;
        lv_obj_set_pos(p->knob, p->knob_x, p->knob_y);
    }
    /* seeking with the wheel: where <Play> would jump to (a line across the bar) */
    p->marker = up ? box(v->parent, x - 5, y, w + 10, 3) : box(v->parent, x, y - 5, 3, h + 10);
    if ((bar_peak(e) && !p->segments) || e->marker == LAYOUT_MARKER_SQUARE) {   /* (a level bar's peak, or a square seek
                                                                                     * marker: a square as thick as the bar) */
        lv_obj_set_size(p->marker, up ? w : h, up ? w : h);
        fill(p->marker, rgb(e->marker_color));
        lv_obj_set_style_radius(p->marker, radius_of(e), 0);
    }
    show(p->marker, 0);
    p->pk = 0;
    p->lit = p->fill_w = 0;
    p->marker_x = -1;
}

static void translate(lv_obj_t *o, int dx, int dy)
{
    lv_obj_set_style_translate_x(o, dx, 0);
    lv_obj_set_style_translate_y(o, dy, 0);
}

/* An element moved by its states ("x.playing = 40"): every object it is drawn with (a bar's
 * segments, knob and marker are beside it, the cover's shadow too), shifted as one */
static void shift_part(lay_part_t *p, const layout_elem_t *e, int dx, int dy)
{
    lv_obj_t *o[] = {p->obj, p->shadow, p->knob, p->marker, p->rest};
    for (size_t i = 0; i < sizeof o / sizeof o[0]; i++)
        if (o[i]) translate(o[i], dx, dy);
    for (int i = 0; p->seg && i < e->segments; i++) translate(p->seg[i], dx, dy);
    p->dx = dx;
    p->dy = dy;
}

/* ---------- what draws itself: a dial, a meter ---------- */

static void look_gone(lv_event_t *ev)
{
    lv_free(lv_obj_get_user_data(lv_event_get_current_target_obj(ev)));
}

/* The look of an object that draws itself with draw (a dial's, a meter's): size bytes, all 0,
 * kept in its user data and freed with it. NULL: no room (it draws nothing). */
static void *look_make(lv_obj_t *o, size_t size, lv_event_cb_t draw)
{
    void *look = lv_malloc(size);
    if (!look) return NULL;
    memset(look, 0, size);
    lv_obj_set_user_data(o, look);
    lv_obj_add_event_cb(o, draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(o, look_gone, LV_EVENT_DELETE, NULL);
    return look;
}

/* The look of a view's first element of a kind that draws itself (NULL: none) */
static void *elem_look(const lay_view_t *v, int kind)
{
    for (int i = 0; v->l && i < v->l->n; i++)
        if (v->l->el[i].kind == kind && v->part[i].obj) return lv_obj_get_user_data(v->part[i].obj);
    return NULL;
}

/* ---------- a dial ---------- */

/* A dial as drawn: its hand's angle (tenths of a degree, clockwise from 12
 * o'clock) and colour; one object, redrawn only when the hand moves */
typedef struct {
    const layout_elem_t *e;
    int tenths;
    lv_color_t ink;
} dial_look_t;

/* A dot's square with the hand at an angle (the dot inside the dial's square, which is where it is now) */
static void dial_dot(const lv_obj_t *o, const layout_elem_t *e, int tenths, lv_area_t *dot)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    float size = (float)lv_area_get_width(&a), cx = (float)a.x1 + size / 2.0f, cy = (float)a.y1 + size / 2.0f;
    float rad = (float)tenths * (float)M_PI / 1800.0f, sx = sinf(rad), sy = -cosf(rad), r = size / 2.0f - (float)e->dot / 2.0f;
    int x = (int)lroundf(cx + sx * r - (float)e->dot / 2.0f), y = (int)lroundf(cy + sy * r - (float)e->dot / 2.0f);
    *dot = (lv_area_t){x, y, x + e->dot - 1, y + e->dot - 1};
}

static void dial_draw(lv_event_t *ev)
{
    lv_obj_t *o = lv_event_get_current_target_obj(ev);
    const dial_look_t *d = lv_obj_get_user_data(o);
    if (!d) return;
    const layout_elem_t *e = d->e;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    float size = (float)lv_area_get_width(&a), cx = (float)a.x1 + size / 2.0f, cy = (float)a.y1 + size / 2.0f;
    float rad = (float)d->tenths * (float)M_PI / 1800.0f, sx = sinf(rad), sy = -cosf(rad);   /* (once a move: soft floats, a few) */
    lv_opa_t opa = lv_obj_get_style_opa_recursive(o, LV_PART_MAIN);
    if (e->hand == LHAND_NEEDLE) {
        lv_draw_line_dsc_t l;
        lv_draw_line_dsc_init(&l);
        l.color = d->ink;
        l.width = e->dot;
        l.opa = opa;
        l.round_start = l.round_end = 1;
        float r0 = (float)e->inner, r1 = size / 2.0f - (float)e->dot / 2.0f;
        l.p1.x = (lv_value_precise_t)(cx + sx * r0); l.p1.y = (lv_value_precise_t)(cy + sy * r0);
        l.p2.x = (lv_value_precise_t)(cx + sx * r1); l.p2.y = (lv_value_precise_t)(cy + sy * r1);
        lv_draw_line(lv_event_get_layer(ev), &l);
    } else {
        lv_area_t dot;
        dial_dot(o, e, d->tenths, &dot);
        lv_draw_rect_dsc_t r2;
        lv_draw_rect_dsc_init(&r2);
        r2.bg_color = d->ink;
        r2.bg_opa = opa;
        r2.radius = LV_RADIUS_CIRCLE;
        lv_draw_rect(lv_event_get_layer(ev), &r2, &dot);
    }
}

int lay_dial_tenths(const lay_view_t *v)
{
    const dial_look_t *d = elem_look(v, LK_DIAL);
    return d ? d->tenths : INT32_MIN;
}

static void build_dial(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    int x, y, w, h;
    layout_place(e, v->W, v->H, e->w, e->h, &x, &y, &w, &h);
    p->obj = box(v->parent, x, y, w, h);
    dial_look_t *d = look_make(p->obj, sizeof *d, dial_draw);
    if (d) {
        d->e = e;
        d->tenths = e->from * 10;
        d->ink = C(rgb(e->color));
    }
    part_at(p, x, y, w, h);
}

/* ---------- a spectrum meter ---------- */

/* A meter as drawn: its bars' levels and peaks (0..255, in 256ths: integers, the H2's
 * build has no floating point unit), the cells each draws (lit segments or px, and the
 * peak's), one object that draws them all (a box and a segment an object each was 300
 * objects for ten bars); drawn again only when a bar's cells change, not each time its
 * level does, and its colours with its states (color.playing, bg.paused, art ...) */
typedef struct {
    const layout_elem_t *e;
    lv_color_t on, off, peak;
    int has_off;
    int32_t lv[LAYOUT_METER_BARS_MAX], pk[LAYOUT_METER_BARS_MAX];
    uint32_t pk_at[LAYOUT_METER_BARS_MAX];
    int16_t lit[LAYOUT_METER_BARS_MAX], top[LAYOUT_METER_BARS_MAX];   /* as drawn: cells lit, the peak's (0: none) */
} meter_look_t;

#define METER_FALL      460        /* per second, of 255: a bar falls from the top in about half a second */
#define METER_PEAK_MS   700        /* a peak held before it falls */
#define METER_PEAK_FALL 200

/* A level of 255 (in 256ths) as cells of n, rounded */
static int meter_cells(int32_t lv, int n) { return (int)(((int64_t)lv * n + 255 * 128) / (255 * 256)); }

static void meter_draw(lv_event_t *ev)
{
    lv_obj_t *o = lv_event_get_current_target_obj(ev);
    meter_look_t *m = lv_obj_get_user_data(o);
    if (!m) return;
    const layout_elem_t *e = m->e;
    lv_layer_t *layer = lv_event_get_layer(ev);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int w = lv_area_get_width(&a), n = e->bars, gap = e->gap;
    int bw = (w - (n - 1) * gap) / n, x0 = a.x1 + (w - (bw * n + gap * (n - 1))) / 2;   /* (what's left over: either side) */
    int segs = e->segments, sh = segs ? (lv_area_get_height(&a) - (segs - 1)) / segs : 0;   /* (segments from the foot up; what's left: above) */
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = lv_obj_get_style_opa_recursive(o, LV_PART_MAIN);
    d.radius = e->radius == LAYOUT_RADIUS_THEME ? 0 : lay_radius(e->radius);   /* (square unless it says: round tops, LED bars) */
    for (int b = 0; b < n; b++) {
        lv_area_t r = {x0 + b * (bw + gap), a.y1, x0 + b * (bw + gap) + bw - 1, a.y2};
        int lit = m->lit[b], top = m->top[b];
        if (segs) {                                /* segments: lit to the level, the rest unlit (bg), a peak */
            for (int s = 0; s < segs; s++) {
                int on = s < lit, pk = top && s == top - 1;
                if (!on && !pk && !m->has_off) continue;
                r.y2 = a.y2 - s * (sh + 1);
                r.y1 = r.y2 - sh + 1;
                d.bg_color = pk ? m->peak : on ? m->on : m->off;
                lv_draw_rect(layer, &d, &r);
            }
        } else {                                   /* solid: the bar, its unlit rest, a 2 px peak */
            if (m->has_off && lit < lv_area_get_height(&a)) {
                r.y1 = a.y1; r.y2 = d.radius ? a.y2 : a.y2 - lit;   /* (rounded: the whole bar under the lit part, no notch between) */
                d.bg_color = m->off;
                lv_draw_rect(layer, &d, &r);
            }
            if (lit > 0) {
                r.y1 = a.y2 - lit + 1; r.y2 = a.y2;
                d.bg_color = m->on;
                lv_draw_rect(layer, &d, &r);
            }
            if (top) {
                r.y2 = a.y2 - top + 2; r.y1 = r.y2 - 1;
                d.bg_color = m->peak;
                lv_draw_rect(layer, &d, &r);
            }
        }
    }
}

static void build_meter(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    int x, y, w, h;
    layout_place(e, v->W, v->H, 0, 0, &x, &y, &w, &h);
    p->obj = box(v->parent, x, y, w, h);
    meter_look_t *m = look_make(p->obj, sizeof *m, meter_draw);
    if (m) {
        m->e = e;
        m->on = C(rgb(e->color));
        m->peak = C(rgb(e->marker_color));
        m->has_off = e->bg.set;
        if (m->has_off) m->off = C(rgb(e->bg));
    }
    part_at(p, x, y, w, h);
    v->n_meter++;
}

/* Its colours in the states that hold (and the cover's, which change with it): drawn again if they changed */
static void meter_colours(lv_obj_t *o, const layout_elem_t *e, layout_flags_t flags)
{
    meter_look_t *m = lv_obj_get_user_data(o);
    if (!m) return;
    lv_color_t on = C(rgb(layout_color_in(e, LP_COLOR, flags, e->color)));
    const layout_state_t *st = layout_state(e, LP_BG, flags);
    int has_off = st ? 1 : e->bg.set;
    lv_color_t off = has_off ? C(rgb(st ? st->color : e->bg)) : m->off;
    if (lv_color_eq(on, m->on) && has_off == m->has_off && (!has_off || lv_color_eq(off, m->off))) return;
    m->on = on;
    m->off = off;
    m->has_off = has_off;
    lv_obj_invalidate(o);
}

int lay_meter_level(const lay_view_t *v)
{
    int top = 0;
    for (int i = 0; v->l && i < v->l->n; i++) {
        if (v->l->el[i].kind != LK_METER || !v->part[i].obj) continue;
        const meter_look_t *m = lv_obj_get_user_data(v->part[i].obj);
        for (int b = 0; m && b < m->e->bars; b++) if (m->lv[b] >> 8 > top) top = m->lv[b] >> 8;
    }
    return top;
}

int lay_meter(lay_view_t *v, const uint8_t *bands, int n_bands, uint32_t ms)
{
    if (!v->l || !v->n_meter) return 0;
    int32_t dt = v->meter_ms && ms > v->meter_ms ? (int32_t)(ms - v->meter_ms) : 40;   /* ms */
    if (dt > 250) dt = 250;
    v->meter_ms = ms;
    int32_t fall = METER_FALL * 256 * dt / 1000, pk_fall = METER_PEAK_FALL * 256 * dt / 1000;
    int busy = 0;
    for (int i = 0; i < v->l->n; i++) {
        if (v->l->el[i].kind != LK_METER || !v->part[i].obj) continue;
        meter_look_t *m = lv_obj_get_user_data(v->part[i].obj);
        if (!m) continue;
        const layout_elem_t *e = m->e;
        int cells = e->segments ? e->segments : v->part[i].h, changed = 0;
        for (int b = 0; b < e->bars; b++) {
            int32_t want = 0;
            if (bands) {                           /* the bar: the loudest of its bands */
                int lo = b * n_bands / e->bars, hi = (b + 1) * n_bands / e->bars;
                for (int k = lo; k < hi || k == lo; k++) if (bands[k] << 8 > want) want = bands[k] << 8;
            }
            int32_t lv = want >= m->lv[b] ? want : m->lv[b] - fall;   /* up at once, down slowly */
            if (lv < want) lv = want;
            if (lv < 0) lv = 0;
            int32_t pk = m->pk[b];
            if (lv >= pk) { pk = lv; m->pk_at[b] = ms; }
            else if (ms - m->pk_at[b] > METER_PEAK_MS) { pk -= pk_fall; if (pk < lv) pk = lv; }
            m->lv[b] = lv;
            m->pk[b] = pk;
            busy |= lv > 0 || (e->peak && pk > 0);
            /* the cells drawn: a segment's peak above the lit ones, a solid bar's 2 px over it */
            int lit = meter_cells(lv, cells), p = e->peak ? meter_cells(pk, cells) : 0;
            int top = e->segments ? (p > lit ? p : 0) : (p > lit + 2 ? p : 0);
            if (lit != m->lit[b] || top != m->top[b]) {
                m->lit[b] = (int16_t)lit;
                m->top[b] = (int16_t)top;
                changed = 1;
            }
        }
        if (changed) lv_obj_invalidate(v->part[i].obj);
    }
    return busy;
}

static void build_box(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    int x, y, w, h;
    layout_place(e, v->W, v->H, 0, 0, &x, &y, &w, &h);
    if (e->below >= 0) y = below_top(v, e);
    p->obj = box(v->parent, x, y, w, h);
    if (e->bg.set) fill(p->obj, rgb(e->bg));
    grad(p->obj, e->bg_to, e->grad_h);
    lv_obj_set_style_radius(p->obj, radius_of(e), 0);
    border_make(p->obj, e);
    part_at(p, x, y, w, h);
}

/* The status icons: a row filled from its right end by the screen's code */
static void build_icons(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    int x, y, w, h;
    layout_place(e, v->W, v->H, 0, 0, &x, &y, &w, &h);
    p->obj = box(v->parent, x, y, w, h);
    lv_obj_set_flex_flow(p->obj, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p->obj, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(p->obj, e->gap, 0);
    part_at(p, x, y, w, h);
    if (!v->icons) v->icons = p->obj;
}

/* A picture's one colour (not set: its own colours), set only when it changes: its `color`, in the
 * states that hold, and the cover's, which changes with the song. */
static void image_ink(lay_part_t *p, layout_color_t c)
{
    uint32_t ink = c.set ? 0xFF000000u | rgb(c) : 0;
    if (ink == p->ink) return;
    p->ink = ink;
    lv_obj_t *o = p->strip ? p->strip : p->obj;
    lv_obj_set_style_image_recolor(o, C(ink & 0xFFFFFF), 0);
    lv_obj_set_style_image_recolor_opa(o, ink ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

static void build_image(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    const lv_image_dsc_t *src = lay_picture(v->l, e->file);
    int pw = src ? (int)src->header.w : 0, ph = src ? (int)src->header.h : 0;
    if (e->frames) {                           /* (a strip: a frame of it shows; with steps, its rows are those) */
        pw /= e->columns;
        ph /= e->steps ? e->steps : (e->frames + e->columns - 1) / e->columns;
    }
    int x, y, w, h;
    layout_place(e, v->W, v->H, pw, ph, &x, &y, &w, &h);
    if (e->below >= 0) y = below_top(v, e);
    if (e->level_with >= 0) {                  /* (where its text's first line is before anything is said: lay_update follows it) */
        int ct, ch;
        cap_metrics(v->part[e->level_with].font, &ct, &ch);
        y = text_top(v, e->level_with) + ct + ch / 2 - ph / 2;
    }
    if (e->frames) {
        /* a window a frame wide, the strip in it moved a frame at a time (lay_animate) */
        p->obj = box(v->parent, x, y, pw > 0 ? pw : 1, ph > 0 ? ph : 1);
        p->strip = image(p->obj, src);
        lv_obj_set_pos(p->strip, 0, 0);
        p->frame_w = pw;
        p->frame_h = ph;
        p->frame = 0;
        if (!e->follow || e->steps) v->n_anim++;   /* (one that follows a value moves in lay_update; with steps, both) */
    } else {
        p->obj = image(v->parent, src);
        lv_obj_set_pos(p->obj, x, y);
        lv_obj_set_style_radius(p->obj, radius_of(e), 0);   /* (its corners cut: a still picture's) */
    }
    image_ink(p, e->color);                    /* a picture in one colour, the theme's (a white heart in its accent) */
    border_make(p->obj, e);
    p->file = src ? e->file : 0;
    part_at(p, x, y, w, h);
}

/* A backdrop: a box of its bg (none: what is behind shows), the cover blurred in it while there is one */
static void build_backdrop(lay_view_t *v, const layout_elem_t *e, lay_part_t *p)
{
    int x, y, w, h;
    layout_place(e, v->W, v->H, 0, 0, &x, &y, &w, &h);
    p->obj = box(v->parent, x, y, w, h);
    if (e->bg.set) fill(p->obj, rgb(e->bg));
    lv_obj_set_style_radius(p->obj, radius_of(e), 0);
    v->bd_img = image(p->obj, NULL);
    lv_obj_set_pos(v->bd_img, 0, 0);
    lv_obj_set_style_radius(v->bd_img, radius_of(e), 0);   /* (its corners cut as its box's) */
    show(v->bd_img, 0);                                     /* (until it has pixels, and a cover shows) */
    v->bd = e;
    part_at(p, x, y, w, h);
}

/* Fathom draws a backdrop on a grid of BD_CELL px squares: the cover cropped to the box's shape
 * and averaged into it, darkened, blurred there (a box blur of `blur` squares, twice), and
 * smoothed back up to the box's pixels with an ordered dither (no bands in 16-bit colour) */
#define BD_CELL 4
_Static_assert(BD_CELL == 4, "lay_backdrop's smoothing counts in 8ths of a square: 2 per pixel");

/* One line of a channel blurred: each value the average of those r either side of it (the
 * line's ends repeated past them), step apart in v; tmp holds the line */
static void bd_blur_line(uint16_t *v, int n, int step, int r, uint16_t *tmp)
{
    for (int i = 0; i < n; i++) tmp[i] = v[i * step];
    int sum = 0;
    for (int j = -r; j <= r; j++) sum += tmp[j < 0 ? 0 : j >= n ? n - 1 : j];
    for (int i = 0; i < n; i++) {
        v[i * step] = (uint16_t)((sum + r) / (2 * r + 1));
        int in = i + r + 1, out = i - r;
        sum += tmp[in >= n ? n - 1 : in] - tmp[out < 0 ? 0 : out];
    }
}

void lay_backdrop(lay_view_t *v, const uint16_t *art, int n)
{
    if (!v->bd) return;
    const lay_part_t *p = &v->part[v->bd - v->l->el];
    int w = p->w, h = p->h;
    if (w < 1 || h < 1) return;
    if (!v->bd_px) {
        v->bd_px = malloc((size_t)w * h * 2);
        if (!v->bd_px) return;                 /* (no room: its bg alone) */
    }
    int gw = (w + BD_CELL - 1) / BD_CELL, gh = (h + BD_CELL - 1) / BD_CELL;
    uint16_t *g = malloc((size_t)gw * gh * 3 * 2 + (size_t)(gw > gh ? gw : gh) * 2);   /* r, g, b planes (0..255), a line */
    if (!g) return;
    uint16_t *tmp = g + (size_t)gw * gh * 3;
    /* the part of the cover the box shows: all of its longer side, centred */
    int m = w > h ? w : h, cw = n * w / m, ch = n * h / m, ox = (n - cw) / 2, oy = (n - ch) / 2;
    int keep = 100 - v->bd->dim;
    for (int gy = 0; gy < gh; gy++) {
        int y0 = oy + gy * BD_CELL * ch / h, y1 = oy + (gy + 1) * BD_CELL * ch / h;
        if (y1 > oy + ch) y1 = oy + ch;
        if (y1 <= y0) y1 = y0 + 1;
        if (y0 >= n) y0 = n - 1, y1 = n;
        for (int gx = 0; gx < gw; gx++) {
            int x0 = ox + gx * BD_CELL * cw / w, x1 = ox + (gx + 1) * BD_CELL * cw / w;
            if (x1 > ox + cw) x1 = ox + cw;
            if (x1 <= x0) x1 = x0 + 1;
            if (x0 >= n) x0 = n - 1, x1 = n;
            unsigned r = 0, gg = 0, b = 0, c = (unsigned)((y1 - y0) * (x1 - x0));
            for (int sy = y0; sy < y1; sy++)
                for (int sx = x0; sx < x1; sx++) {
                    uint16_t q = art[sy * n + sx];
                    r += R5(q) * 255 / 31; gg += G6(q) * 255 / 63; b += B5(q) * 255 / 31;
                }
            int at = gy * gw + gx;
            g[at] = (uint16_t)(r * keep / (c * 100));
            g[gw * gh + at] = (uint16_t)(gg * keep / (c * 100));
            g[2 * gw * gh + at] = (uint16_t)(b * keep / (c * 100));
        }
    }
    for (int k = 0; k < 3; k++) {              /* blurred: across, down, twice (near enough a Gaussian's softness) */
        uint16_t *pl = g + (size_t)k * gw * gh;
        for (int pass = 0; pass < 2; pass++) {
            for (int y = 0; y < gh; y++) bd_blur_line(pl + y * gw, gw, 1, v->bd->blur, tmp);
            for (int x = 0; x < gw; x++) bd_blur_line(pl + x, gh, gw, v->bd->blur, tmp);
        }
    }
    /* up to the box's pixels: each between the four squares' middles around it (in 8ths of a square),
     * in 64ths of a level, then cut to 5 and 6 bits at a 4 x 4 pattern of thresholds */
    static const uint8_t BAYER[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    for (int y = 0; y < h; y++) {
        int fy = 2 * y - (BD_CELL - 1), y0 = fy < 0 ? 0 : fy / 8, wy = fy < 0 ? 0 : fy & 7, y1 = y0 + 1 < gh ? y0 + 1 : y0;
        for (int x = 0; x < w; x++) {
            int fx = 2 * x - (BD_CELL - 1), x0 = fx < 0 ? 0 : fx / 8, wx = fx < 0 ? 0 : fx & 7, x1 = x0 + 1 < gw ? x0 + 1 : x0;
            int d = BAYER[(y & 3) * 4 + (x & 3)];
            unsigned c[3];
            for (int k = 0; k < 3; k++) {
                const uint16_t *pl = g + (size_t)k * gw * gh;
                c[k] = (unsigned)((pl[y0 * gw + x0] * (8 - wx) + pl[y0 * gw + x1] * wx) * (8 - wy) +
                                  (pl[y1 * gw + x0] * (8 - wx) + pl[y1 * gw + x1] * wx) * wy);   /* (0..255 * 64) */
            }
            unsigned r = (c[0] + d * 32 + 16) / 512, gg = (c[1] + d * 16 + 8) / 256, b = (c[2] + d * 32 + 16) / 512;
            v->bd_px[y * w + x] = (uint16_t)((r > 31 ? 31 : r) << 11 | (gg > 63 ? 63 : gg) << 5 | (b > 31 ? 31 : b));
        }
    }
    free(g);
    image_dsc(&v->bd_dsc, LV_COLOR_FORMAT_RGB565, w, h, v->bd_px, (size_t)w * h * 2);
    lv_image_cache_drop(&v->bd_dsc);           /* (same descriptor, new pixels) */
    if (lv_image_get_src(v->bd_img) != &v->bd_dsc) lv_image_set_src(v->bd_img, &v->bd_dsc);
    else lv_obj_invalidate(v->bd_img);
}

void lay_build(lay_view_t *v, lv_obj_t *parent, const layout_t *l)
{
    for (int i = 0; i < LAYOUT_MAX_ELEMS; i++) free(v->part[i].seg);
    if (v->bd_px) {                            /* (the last layout's backdrop: its pixels go) */
        lv_image_cache_drop(&v->bd_dsc);
        free(v->bd_px);
    }
    memset(v, 0, sizeof *v);
    lv_obj_clean(parent);
    v->l = l;
    v->parent = parent;
    layout_cell(l, &v->W, &v->H);                             /* (Now Playing's without the header: the whole screen) */
    if (l->bg.set) fill(parent, rgb(l->bg));
    else lv_obj_set_style_bg_opa(parent, LV_OPA_TRANSP, 0);   /* (the header: what is behind it shows) */
    grad(parent, l->bg_to, l->grad_h);                        /* (one colour again, if the last theme's ran to another) */
    const lv_image_dsc_t *back = lay_picture(l, l->image);
    if (back) lv_obj_set_pos(image(parent, back), 0, 0);     /* a picture behind everything */
    for (int i = 0; i < l->n; i++)                            /* ...and a backdrop over it, under the rest */
        if (l->el[i].kind == LK_BACKDROP && !v->bd) {
            v->part[i].opa = 100;
            build_backdrop(v, &l->el[i], &v->part[i]);
        }
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        p->opa = 100;
        switch (e->kind) {
        case LK_BOX: build_box(v, e, p); break;
        case LK_TEXT: build_text(v, i); break;
        case LK_COVER:
            if (!v->has_cover) build_cover(v, e, p);
            v->has_cover = 1;
            break;
        case LK_PROGRESS: build_progress(v, e, p); break;
        case LK_METER: build_meter(v, e, p); break;
        case LK_DIAL: build_dial(v, e, p); break;
        case LK_ICONS: build_icons(v, e, p); break;
        case LK_IMAGE: build_image(v, e, p); break;
        default: break;                        /* (a backdrop: made first) */
        }
        v->n_level += level_src(e) >= 0;
    }
    if (!v->has_cover) {
        /* a layout without the cover: its parts are there all the same, unseen, for the code that fills them */
        layout_elem_t none;
        memset(&none, 0, sizeof none);
        none.kind = LK_COVER;
        none.x = none.y = 0;
        none.w = none.h = 136;
        none.right = none.bottom = LAYOUT_UNSET;
        build_cover(v, &none, NULL);
        show(v->cover.art, 0);
        show(v->cover.shadow, 0);
        v->cover.shadow_on = 0;
    }
    /* Laid out now, its one-line texts a line high: a label cuts a long text
     * with "..." only if it has its height by the time the text is set */
    lv_obj_update_layout(parent);
}

const lay_cover_t *lay_cover(const lay_view_t *v) { return &v->cover; }

lv_obj_t *lay_text(const lay_view_t *v, const char *tmpl)
{
    for (int i = 0; v->l && i < v->l->n; i++)
        if (v->l->el[i].kind == LK_TEXT && v->part[i].obj && !strcmp(layout_str(v->l, v->l->el[i].text), tmpl)) return v->part[i].obj;
    return NULL;
}
int lay_has_cover(const lay_view_t *v) { return v->has_cover; }

/* Where a text's letters are across the screen now: from *a to *b */
static void text_span(const lay_view_t *v, int i, int *a, int *b)
{
    const layout_elem_t *e = &v->l->el[i];
    const lay_part_t *p = &v->part[i];
    int tw = p->empty ? 0 : p->tw;
    if (p->w > 0) {
        int room = p->w - 2 * e->pad;
        if (tw > room) tw = room;
        *a = p->x + e->pad + (e->align == LALIGN_CENTER ? (room - tw) / 2 : e->align == LALIGN_RIGHT ? room - tw : 0);
    } else if (e->x != LAYOUT_UNSET) {
        *a = p->x + e->pad;
    } else {
        *a = v->W - e->right - e->pad - tw;
    }
    *b = *a + tw;
}

/* Its texts with what their calls say now (on[i]: what shows, in its states, and a text only
 * with something to say) */
static void update_texts(lay_view_t *v, const lay_values_t *val, unsigned char *on)
{
    const layout_t *l = v->l;
    char buf[400];
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        on[i] = p->obj && layout_shown(e, val->flags);
        if (e->kind != LK_TEXT) continue;
        if (!on[i]) {                               /* (hidden by its when: nothing there, for what is placed by it) */
            p->empty = 1;
            continue;
        }
        layout_expand(layout_str(l, (uint16_t)layout_v_in(e, LP_TEXT, val->flags, e->text)), val->text, buf, sizeof buf);
        if (e->upper) layout_upper(buf);
        p->empty = !buf[0];
        on[i] = !p->empty;
        if (p->empty) continue;
        const char *had = lv_obj_get_user_data(p->obj);
        if (!had || strcmp(had, buf)) {
            set_text(p->obj, buf);
            p->tw = (int)lv_text_get_width(buf, (uint32_t)strlen(buf), p->font, e->letter_space);
            p->text_h = 0;                          /* (worked out below, if something is placed under it) */
            /* a new song or station title: its two passes, even after the last text's ended */
            if (v->marquee && e->overflow == LOVER_SCROLL && lv_label_get_long_mode(p->obj) != LV_LABEL_LONG_SCROLL)
                lv_label_set_long_mode(p->obj, LV_LABEL_LONG_SCROLL);
        }
    }
}

/* How tall a text's letters are now, for what is placed below it: the lines it takes (a
 * title on one line or two), worked out once each time it changes */
static int text_now_h(lay_view_t *v, int i)
{
    const layout_elem_t *et = &v->l->el[i];
    lay_part_t *pt = &v->part[i];
    if (pt->text_h) return pt->text_h;
    int lh = lv_font_get_line_height(pt->font);
    if (et->wrap) {
        lv_point_t sz;
        lv_text_get_size(&sz, lv_label_get_text(pt->obj), pt->font, lv_obj_get_style_text_letter_space(pt->obj, 0),
                         lv_obj_get_style_text_line_space(pt->obj, 0), pt->w - 2 * et->pad, LV_TEXT_FLAG_NONE);
        pt->text_h = pt->h > 0 && sz.y > pt->h ? pt->h : sz.y > 0 ? (int)sz.y : lh;
    } else {
        pt->text_h = pt->h > 0 ? pt->h : lh;
    }
    return pt->text_h;
}

/* What is placed by what other elements say now: the icons to the left of a text, a text
 * that ends before the icons or another text, one that gives way to another (hidden in on[]),
 * and what is below a text */
static void update_places(lay_view_t *v, const lay_values_t *val, unsigned char *on)
{
    const layout_t *l = v->l;
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj) continue;
        if (e->kind == LK_ICONS && e->left_of >= 0) {
            int a, b;
            text_span(v, e->left_of, &a, &b);
            int x = a - (on[e->left_of] ? e->space : 0) - p->w;
            if (x != p->x) { lv_obj_set_x(p->obj, x); p->x = x; }
        }
    }
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj || e->kind != LK_TEXT || e->ends_before < 0) continue;
        const lay_part_t *o = &v->part[e->ends_before];
        int a, b;
        if (l->el[e->ends_before].kind == LK_ICONS) a = o->x + o->w - val->icons_w;
        else text_span(v, e->ends_before, &a, &b);
        int w = a - e->space - p->x;
        if (w < 1) w = 1;
        if (w != p->w) { lv_obj_set_width(p->obj, w); p->w = w; p->text_h = 0; }   /* (narrower: a wrapped text's lines again) */
    }
    /* ...and one that gives way to another, not while their letters would touch */
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        if (e->kind != LK_TEXT || e->gives_way < 0 || !on[i] || !on[e->gives_way]) continue;
        int a0, a1, b0, b1;
        text_span(v, i, &a0, &a1);
        text_span(v, e->gives_way, &b0, &b1);
        if (a1 + 6 > b0 && b1 + 6 > a0) on[i] = 0;
    }
    /* a text of several lines placed from the bottom: its last line stays, the first is as high as it takes */
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj || e->kind != LK_TEXT || !e->lines || e->y != LAYOUT_UNSET || e->bottom == LAYOUT_UNSET || e->below >= 0)
            continue;
        int y = v->H - e->bottom - (on[i] ? text_now_h(v, i) : p->h);
        if (y != p->y) { place(p->obj, e, p->x, y); p->y = y; }
    }
    /* what is placed below a text: under the lines it takes now, or in its place when it
     * shows nothing. In the file's order: a text placed so may have another below it. */
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj || e->below < 0) continue;
        const lay_part_t *pt = &v->part[e->below];
        int y = pt->y;
        if (on[e->below] && l->el[e->below].kind != LK_TEXT) y = pt->y + (pt->h > 0 ? pt->h : 0) + e->below_gap;
        else if (on[e->below]) y = pt->y + text_now_h(v, e->below) + e->below_gap;
        if (y != p->y) {
            if (e->kind == LK_TEXT) place(p->obj, e, p->x, y);
            else lv_obj_set_y(p->obj, y);
            p->y = y;
        }
    }
    /* a picture right of a text: after its box (a pill's, its padding too), centred on it; after
     * the texts placed below others have moved (its text may be one: it followed a beat late) */
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj || e->right_of < 0) continue;
        const lay_part_t *t = &v->part[e->right_of];
        int a, b;
        text_span(v, e->right_of, &a, &b);
        int x = b + l->el[e->right_of].pad + e->right_of_gap;
        int th = t->h > 0 ? t->h : text_now_h(v, e->right_of);
        int y = t->y + (th - p->h) / 2;
        if (x != p->x || y != p->y) { lv_obj_set_pos(p->obj, x, y); p->x = x; p->y = y; }
    }
    /* a picture level with a text's first line: centred on its capitals, wherever that line is now */
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj || e->level_with < 0) continue;
        const lay_part_t *t = &v->part[e->level_with];
        int ct, ch;
        cap_metrics(t->font, &ct, &ch);
        int y = t->y + ct + ch / 2 - p->h / 2;
        if (y != p->y) { lv_obj_set_y(p->obj, y); p->y = y; }
    }
}

/* A bar written in characters at its value: seeking, the part done reaches the marker, in its colour */
static void update_progress_text(lay_part_t *p, const layout_elem_t *e, const lay_values_t *val, int on, int at, int max,
                                 uint32_t ink, uint32_t track, int opa_new, uint8_t opa)
{
    int mark = on && e->marker && e->source == LSRC_POSITION && val->marker >= 0 && max > 0;
    int lit = max > 0 ? (int)((int64_t)p->cells * (mark ? val->marker : at) / max) : 0;
    if (lit > p->cells) lit = p->cells;
    if (mark) ink = rgb(e->marker_color);
    if (lit != p->lit) {
        char s[4 * 160 + 1];
        int cells = p->cells < 160 ? p->cells : 160;   /* (320 px of cells 2 px wide at most) */
        size_t n = 0, d = strlen(p->ch_done), r = strlen(p->ch_rest);
        for (int k = 0; k < lit && k < cells; k++, n += d) memcpy(s + n, p->ch_done, d);
        s[n] = '\0';
        lv_label_set_text(p->obj, s);
        n = 0;
        for (int k = lit; k < cells; k++, n += r) memcpy(s + n, p->ch_rest, r);
        s[n] = '\0';
        lv_label_set_text(p->rest, s);
        lv_obj_set_x(p->rest, p->x + lit * p->cell_w);
        p->lit = lit;
    }
    set_text_color(p->obj, C(ink));
    set_text_color(p->rest, C(track));
    if (opa_new) {
        lv_opa_t lopa = (lv_opa_t)(255 * opa / 100);
        lv_obj_set_style_opa(p->obj, lopa, 0);
        lv_obj_set_style_opa(p->rest, lopa, 0);
        p->opa = opa;
    }
    show(p->obj, on);
    show(p->rest, on);
}

/* A progress bar at its value, in the states that hold. 1: it is done (in characters, or as
 * segments, the bar itself unseen); 0: its track's opacity and showing are an element's, below. */
static int update_progress(lay_part_t *p, const layout_elem_t *e, const lay_values_t *val, int on)
{
    int at, max = source_at(val, e->source, &at);
    uint32_t ink = rgb(layout_color_in(e, LP_COLOR, val->flags, e->color));
    uint32_t track = rgb(layout_color_in(e, LP_BG, val->flags, e->bg));   /* (its track, or the segments not lit) */
    /* opacity: the segments, the knob and the marker are beside the bar, not in it */
    uint8_t opa = (uint8_t)layout_v_in(e, LP_OPACITY, val->flags, e->opacity);
    int opa_new = opa != p->opa;
    lv_opa_t lopa = (lv_opa_t)(255 * opa / 100);
    if (p->rest) {
        update_progress_text(p, e, val, on, at, max, ink, track, opa_new, opa);
        return 1;
    }
    if (p->segments) {
        int lit = max > 0 ? e->segments * at / max : 0, n = e->segments;
        /* (a gradient: across, each segment in the colour at its place; down, each runs top to bottom) */
        uint32_t ink_to = e->color_to.set ? rgb(e->color_to) : ink, track_to = e->bg_to.set ? rgb(e->bg_to) : track;
        int run = e->color_to.set || e->bg_to.set;
        for (int k = 0; k < n; k++) {
            uint32_t a = k < lit ? ink : track, b = k < lit ? ink_to : track_to;
            if (run && e->grad_h) fill(p->seg[k], mix(a, b, k, n - 1));
            else {
                fill(p->seg[k], a);
                if (run) fill_to(p->seg[k], a != b, b, 0);
            }
            if (opa_new) lv_obj_set_style_opa(p->seg[k], lopa, 0);
            show(p->seg[k], on);
        }
        if (bar_peak(e) && max > 0) {                  /* (the segment of its peak, above those lit) */
            int top = e->segments * (int)(p->pk >> 8) / max;
            if (top > n) top = n;
            if (top > lit) fill(p->seg[top - 1], rgb(e->marker_color));
        }
    } else {
        int fw = max > 0 ? bar_len(p, e) * at / max : 0;
        if (fw != p->fill_w) { bar_done(p, e, fw); p->fill_w = fw; }
        if (!p->done) {
            /* (its far end, where the song has got, in color_to: the gradient turned round on a
             * bar that fills to the left or up along it, as its segments are) */
            int back = e->color_to.set && (e->grad_h ? e->direction == LDIR_LEFT : e->direction == LDIR_UP);
            fill(p->fill, back ? rgb(e->color_to) : ink);
            fill_to(p->fill, e->color_to.set, back ? ink : e->color_to.set ? rgb(e->color_to) : 0, e->grad_h);   /* (set again only if it changed: the cover's colours) */
        }
        if (!p->bg_pic) {
            fill(p->obj, track);
            grad(p->obj, e->bg_to, e->grad_h);
        }
    }
    if (opa_new) {
        if (p->knob) lv_obj_set_style_opa(p->knob, lopa, 0);
        if (p->marker) lv_obj_set_style_opa(p->marker, lopa, 0);
        if (p->segments) p->opa = opa;               /* (the bar itself: below) */
    }
    if (p->knob) {
        int kx, ky;
        bar_point(p, e, max > 0 ? bar_len(p, e) * at / max : 0, &kx, &ky);
        kx -= p->knob_w / 2;
        ky -= p->knob_h / 2;
        if (kx != p->knob_x || ky != p->knob_y) { lv_obj_set_pos(p->knob, kx, ky); p->knob_x = kx; p->knob_y = ky; }
        show(p->knob, on);
    }
    if (bar_peak(e)) {                                /* (a solid bar's peak: its square, ending at the peak) */
        if (!p->segments) {
            int len = bar_len(p, e), d = max > 0 ? len * (int)(p->pk >> 8) / max : 0, side = bar_upright(e) ? p->w : p->h;
            int up = on && max > 0 && d > (len * at / max) + side / 2 && d >= side;
            show(p->marker, up);
            if (up) {
                int mx, my;
                bar_point(p, e, d, &mx, &my);
                if (bar_upright(e)) lv_obj_set_pos(p->marker, p->x, e->direction == LDIR_UP ? my : my - side);
                else lv_obj_set_pos(p->marker, e->direction == LDIR_LEFT ? mx : mx - side, p->y);
            }
        }
        return p->segments;
    }
    int mark = on && e->marker && e->source == LSRC_POSITION && val->marker >= 0 && max > 0;
    show(p->marker, mark);
    if (mark) {
        int mx, my, d = bar_len(p, e) * val->marker / max;
        bar_point(p, e, d, &mx, &my);
        fill(p->marker, rgb(e->marker_color));
        if (d != p->marker_x) {                         /* (its middle line on the point, across the bar; a square's middle) */
            if (e->marker == LAYOUT_MARKER_SQUARE) {
                if (bar_upright(e)) lv_obj_set_pos(p->marker, p->x, my - p->w / 2);
                else lv_obj_set_pos(p->marker, mx - p->h / 2, p->y);
            } else if (bar_upright(e)) lv_obj_set_pos(p->marker, p->x - 5, my - 1);
            else lv_obj_set_pos(p->marker, mx - 1, p->y - 5);
            p->marker_x = d;
        }
    }
    return p->segments;                               /* (the bar itself stays unseen) */
}

/* A dial's hand at its value, in its colour now: drawn again if it moved or changed colour */
static void update_dial(lay_part_t *p, const layout_elem_t *e, const lay_values_t *val)
{
    dial_look_t *d = lv_obj_get_user_data(p->obj);
    int at, max = source_at(val, e->source, &at);
    /* (seeking: the song's place is the marker's, as the times are and a bar's marker is) */
    if (e->source == LSRC_POSITION && val->marker >= 0 && max > 0) at = val->marker > max ? max : val->marker;
    lv_color_t ink = C(rgb(layout_color_in(e, LP_COLOR, val->flags, e->color)));
    int tenths = e->from * 10 + (max > 0 ? (int)((int64_t)(e->to - e->from) * 10 * at / max) : 0);
    if (d && (tenths != d->tenths || !lv_color_eq(ink, d->ink))) {   /* (moved: drawn again; not, not) */
        /* a dot that only moved: where it was and where it is, not the whole square (a dial about
         * a cover had the cover drawn again with every second of the song) */
        int moved = e->hand != LHAND_NEEDLE && lv_color_eq(ink, d->ink);
        lv_area_t dot;
        if (moved) { dial_dot(p->obj, e, d->tenths, &dot); lv_obj_invalidate_area(p->obj, &dot); }
        d->tenths = tenths;
        d->ink = ink;
        if (moved) { dial_dot(p->obj, e, tenths, &dot); lv_obj_invalidate_area(p->obj, &dot); }
        else lv_obj_invalidate(p->obj);
    }
}

/* A picture: its own, or another while a state holds, and a strip's frame or row for a value.
 * 0: it has none to show (one that can't be had: nothing) */
static int update_image(const layout_t *l, lay_part_t *p, const layout_elem_t *e, const lay_values_t *val)
{
    image_ink(p, layout_color_in(e, LP_COLOR, val->flags, e->color));   /* (`color.paused`: it stayed as built) */
    uint16_t at = (uint16_t)layout_v_in(e, LP_FILE, val->flags, e->file);
    if (at != p->file) {
        const lv_image_dsc_t *src = lay_picture(l, at);
        if (src) lv_image_set_src(p->strip ? p->strip : p->obj, src);
        p->file = src ? at : 0;
    }
    if (p->strip && e->follow && e->steps) {   /* a row for the value, its frames turning (lay_animate) */
        int r = layout_follow_frame(e->steps, val->num[e->follow - 1], val->max[e->follow - 1]);
        if (r != p->step) {
            p->step = r;
            strip_show(p, e);
        }
    } else if (p->strip && e->follow) {        /* a frame for the value: tape wound, a candle burnt down */
        int k = layout_follow_frame(e->frames, val->num[e->follow - 1], val->max[e->follow - 1]);
        if (k != p->frame) {
            p->frame = k;
            strip_show(p, e);
        }
    }
    return p->file != 0;
}

void lay_update(lay_view_t *v, const lay_values_t *val)
{
    const layout_t *l = v->l;
    if (l->bg.set && LCOL_IS_ART(l->bg.role)) fill(v->parent, rgb(l->bg));   /* (the cover's colour: it changes) */
    if (l->bg_to.set && LCOL_IS_ART(l->bg_to.role)) grad(v->parent, l->bg_to, l->grad_h);
    unsigned char on[LAYOUT_MAX_ELEMS];
    update_texts(v, val, on);
    update_places(v, val, on);
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj) continue;
        int dx, dy;
        layout_shift(e, val->flags, &dx, &dy);
        if (dx != p->dx || dy != p->dy) shift_part(p, e, dx, dy);   /* (moved only when its state changes) */
        if (e->kind == LK_TEXT && on[i]) set_text_color(p->obj, C(rgb(layout_color_in(e, LP_COLOR, val->flags, e->color))));
        else if (e->kind == LK_PROGRESS && update_progress(p, e, val, on[i])) continue;
        else if (e->kind == LK_METER) meter_colours(p->obj, e, val->flags);   /* (its states', the cover's: drawn again if they changed) */
        else if (e->kind == LK_DIAL) update_dial(p, e, val);
        else if (e->kind == LK_COVER) show(p->shadow, on[i] && v->cover.shadow_on);
        else if (e->kind == LK_IMAGE && !update_image(l, p, e, val)) on[i] = 0;
        else if (e->kind == LK_BACKDROP && v->bd == e)   /* (the cover blurred while the cover shows; else its bg) */
            show(v->bd_img, v->bd_px && (val->flags & LAYOUT_BIT(LF_cover)));
        if (e->kind == LK_BOX || e->kind == LK_TEXT || e->kind == LK_BACKDROP) {
            const layout_state_t *st = layout_state(e, LP_BG, val->flags);
            if (st || e->bg.set) {
                fill(p->obj, rgb(st ? st->color : e->bg));
                if (e->bg_to.set) grad(p->obj, e->bg_to, e->grad_h);   /* (the cover's colours: they change) */
            } else if (lv_obj_get_style_bg_opa(p->obj, 0) != LV_OPA_TRANSP)
                lv_obj_set_style_bg_opa(p->obj, LV_OPA_TRANSP, 0);   /* (a state's ground over: none again) */
        }
        border_update(p->obj, e, val->flags);
        uint8_t opa = (uint8_t)layout_v_in(e, LP_OPACITY, val->flags, e->opacity);
        if (opa != p->opa) {
            lv_opa_t lopa = (lv_opa_t)(255 * opa / 100);
            lv_obj_set_style_opa(p->obj, lopa, 0);
            if (p->shadow) lv_obj_set_style_opa(p->shadow, lopa, 0);   /* (a cover's: with it) */
            p->opa = opa;
        }
        show(p->obj, on[i]);
    }
    /* its strips that move, shown now (one hidden by its when: no timer for it) */
    int n = 0;
    for (int i = 0; i < l->n; i++)
        n += on[i] && v->part[i].strip && l->el[i].frames && (!l->el[i].follow || l->el[i].steps);
    v->n_anim_on = n;
    if (v->n_level) {                              /* (for lay_levels, between these) */
        v->vals = *val;
        memcpy(v->on, on, sizeof v->on);
    }
}

#define LEVEL_PEAK_MS   700        /* a level bar's peak held before it falls (as a meter's) */
#define LEVEL_PEAK_FALL 60         /* ...then falling so much of 100 a second */

int lay_levels(lay_view_t *v, const int level[3], uint32_t ms)
{
    if (!v->l || !v->n_level) return 0;
    int32_t dt = v->level_ms && ms > v->level_ms ? (int32_t)(ms - v->level_ms) : 40;
    if (dt > 250) dt = 250;
    v->level_ms = ms;
    int32_t fall = LEVEL_PEAK_FALL * 256 * dt / 1000;
    int busy = 0;
    for (int k = 0; k < 3; k++) {
        v->vals.num[LSRC_LEVEL + k] = level[k];
        v->vals.max[LSRC_LEVEL + k] = 100;
    }
    for (int i = 0; i < v->l->n; i++) {
        const layout_elem_t *e = &v->l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->obj || level_src(e) < 0) continue;
        if (bar_peak(e)) {                         /* up with the level at once; held, then falling to it */
            int32_t want = level[e->source - LSRC_LEVEL] << 8;
            if (want >= p->pk) { p->pk = want; p->pk_at = ms; }
            else if (ms - p->pk_at > LEVEL_PEAK_MS) { p->pk -= fall; if (p->pk < want) p->pk = want; }
            busy |= p->pk > want;
        }
        if (!v->on[i]) continue;
        if (e->kind == LK_PROGRESS) update_progress(p, e, &v->vals, 1);
        else if (e->kind == LK_DIAL) update_dial(p, e, &v->vals);
        else if (e->kind == LK_IMAGE) update_image(v->l, p, e, &v->vals);
    }
    return busy;
}

/* A box or picture drawn in each list row or tile, made in parent: placed in its cell (W x H,
 * dy down in parent), hidden until lay_deco_apply shows it; *file: its picture as drawn */
lv_obj_t *lay_deco_make(lv_obj_t *parent, const layout_t *l, const layout_elem_t *e, int W, int H, int dy, uint16_t *file)
{
    const lv_image_dsc_t *src = e->kind == LK_IMAGE ? lay_picture(l, e->file) : NULL;
    int x, y, w, h;
    layout_place(e, W, H, src ? (int)src->header.w : 0, src ? (int)src->header.h : 0, &x, &y, &w, &h);
    lv_obj_t *o;
    if (e->kind == LK_IMAGE) {
        o = image(parent, src);
        lv_obj_set_pos(o, x, dy + y);
        *file = src ? e->file : 0;
    } else {
        o = box(parent, x, dy + y, w, h);
        if (e->bg.set) fill(o, rgb(e->bg));
        grad(o, e->bg_to, e->grad_h);
    }
    lv_obj_set_style_radius(o, radius_of(e), 0);
    border_make(o, e);
    show(o, 0);
    return o;
}

/* A box or picture drawn in each list row or tile (a list's layout): in the states that
 * hold, its picture (file, kept in *file as drawn), ground and opacity; shown if `shown` and
 * its when holds (and a picture could be had) */
void lay_deco_apply(lv_obj_t *o, const layout_t *l, const layout_elem_t *e, layout_flags_t flags, uint16_t *file, int shown)
{
    shown = shown && layout_shown(e, flags);
    if (e->kind == LK_IMAGE) {
        uint16_t at = (uint16_t)layout_v_in(e, LP_FILE, flags, e->file);
        if (at != *file) {
            const lv_image_dsc_t *src = lay_picture(l, at);
            if (src) lv_image_set_src(o, src);
            *file = src ? at : 0;
        }
        shown = shown && *file;
    } else {
        const layout_state_t *bg = layout_state(e, LP_BG, flags);
        if (e->bg.set || bg) fill(o, rgb(bg ? bg->color : e->bg));
    }
    border_update(o, e, flags);
    int dx, dy;                                      /* (moved in a row's state: "x.selected = 8") */
    layout_shift(e, flags, &dx, &dy);
    if (lv_obj_get_style_translate_x(o, 0) != dx) lv_obj_set_style_translate_x(o, dx, 0);
    if (lv_obj_get_style_translate_y(o, 0) != dy) lv_obj_set_style_translate_y(o, dy, 0);
    lv_opa_t opa = (lv_opa_t)(255 * layout_v_in(e, LP_OPACITY, flags, e->opacity) / 100);
    if (lv_obj_get_style_opa(o, 0) != opa) lv_obj_set_style_opa(o, opa, 0);
    show(o, shown);
}

void lay_animate(lay_view_t *v, uint32_t ms)
{
    if (!v->l || !v->n_anim) return;
    for (int i = 0; i < v->l->n; i++) {
        const layout_elem_t *e = &v->l->el[i];
        lay_part_t *p = &v->part[i];
        if (!p->strip || !e->frames || (e->follow && !e->steps) || lv_obj_has_flag(p->obj, LV_OBJ_FLAG_HIDDEN)) continue;
        /* (ms * fps / 1000 frames in, in 32 bits: the seconds' and the rest's apart, the same
         * frame without the H2's library call for a 64-bit division, each frame of each strip) */
        uint32_t fps = e->fps;
        int k = (int)(((ms / 1000) * fps + (ms % 1000) * fps / 1000) % e->frames);
        if (k == p->frame) continue;
        p->frame = k;
        strip_show(p, e);                           /* (with steps, in its row: the value's) */
    }
}

void lay_marquee(lay_view_t *v, int on)
{
    lv_label_long_mode_t m = on ? LV_LABEL_LONG_SCROLL : LV_LABEL_LONG_DOT;
    v->marquee = on;
    for (int i = 0; i < v->l->n; i++) {
        const layout_elem_t *e = &v->l->el[i];
        if (e->kind != LK_TEXT || e->overflow != LOVER_SCROLL || !v->part[i].obj) continue;
        if (lv_label_get_long_mode(v->part[i].obj) != m) lv_label_set_long_mode(v->part[i].obj, m);
    }
}

/* ---------- the cover at a layout's size ---------- */

void lay_scale_565(const uint16_t *src, int sn, uint16_t *dst, int dn)
{
    if (dn < sn) {
        /* smaller: each pixel the average of the square of the source it covers */
        for (int y = 0; y < dn; y++) {
            int y0 = y * sn / dn, y1 = (y + 1) * sn / dn;
            if (y1 <= y0) y1 = y0 + 1;
            for (int x = 0; x < dn; x++) {
                int x0 = x * sn / dn, x1 = (x + 1) * sn / dn;
                if (x1 <= x0) x1 = x0 + 1;
                unsigned r = 0, g = 0, b = 0, n = (unsigned)((y1 - y0) * (x1 - x0));
                for (int sy = y0; sy < y1; sy++)
                    for (int sx = x0; sx < x1; sx++) {
                        uint16_t p = src[sy * sn + sx];
                        r += R5(p); g += G6(p); b += B5(p);
                    }
                dst[y * dn + x] = (uint16_t)(((r + n / 2) / n) << 11 | ((g + n / 2) / n) << 5 | (b + n / 2) / n);
            }
        }
        return;
    }
    /* larger: between the four source pixels around it, by how near each is (in 256ths) */
    for (int y = 0; y < dn; y++) {
        int fy = dn > 1 ? y * (sn - 1) * 256 / (dn - 1) : 0, y0 = fy >> 8, wy = fy & 255, y1 = y0 + 1 < sn ? y0 + 1 : y0;
        for (int x = 0; x < dn; x++) {
            int fx = dn > 1 ? x * (sn - 1) * 256 / (dn - 1) : 0, x0 = fx >> 8, wx = fx & 255, x1 = x0 + 1 < sn ? x0 + 1 : x0;
            uint16_t a = src[y0 * sn + x0], b = src[y0 * sn + x1], c = src[y1 * sn + x0], d = src[y1 * sn + x1];
#define MIX(F) (unsigned)(((F(a) * (256 - wx) + F(b) * wx) * (256 - wy) + (F(c) * (256 - wx) + F(d) * wx) * wy + 32768) >> 16)
            dst[y * dn + x] = (uint16_t)(MIX(R5) << 11 | MIX(G6) << 5 | MIX(B5));
#undef MIX
        }
    }
}

/* Where pixel d of a side n long comes from, in a side sn long, k kept at each end */
static int slice_from(int d, int n, int sn, int k)
{
    if (d < k) return d;
    if (d >= n - k) return sn - (n - d);
    return k + (int)((int64_t)(d - k) * (sn - 2 * k) / (n - 2 * k));
}

int lay_slice(lay_sliced_t *out, const lv_image_dsc_t *src, int w, int h, int k)
{
    free(out->px);
    out->px = NULL;
    memset(&out->dsc, 0, sizeof out->dsc);
    if (w <= 0 || h <= 0 || !src || !src->data) return -1;
    int sw = (int)src->header.w, sh = (int)src->header.h;
    int alpha = src->header.cf == LV_COLOR_FORMAT_RGB565A8;
    if ((!alpha && src->header.cf != LV_COLOR_FORMAT_RGB565) || sw <= 0 || sh <= 0) return -1;
    /* (k no more than half of either side, the picture's or the size's: a middle left to stretch) */
    int kx = k, ky = k;
    if (kx > (sw - 1) / 2) kx = (sw - 1) / 2;
    if (kx > (w - 1) / 2) kx = (w - 1) / 2;
    if (ky > (sh - 1) / 2) ky = (sh - 1) / 2;
    if (ky > (h - 1) / 2) ky = (h - 1) / 2;
    uint8_t *px = malloc((size_t)w * h * (alpha ? 3 : 2));
    if (!px) return -1;
    const uint16_t *sc = (const uint16_t *)(const void *)src->data;
    const uint8_t *sa = src->data + (size_t)sw * sh * 2;
    uint16_t *c = (uint16_t *)(void *)px;
    uint8_t *a = px + (size_t)w * h * 2;
    for (int y = 0; y < h; y++) {
        int fy = slice_from(y, h, sh, ky);
        for (int x = 0; x < w; x++) {
            size_t from = (size_t)fy * sw + slice_from(x, w, sw, kx), to = (size_t)y * w + x;
            c[to] = sc[from];
            if (alpha) a[to] = sa[from];
        }
    }
    out->px = px;
    out->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    out->dsc.header.cf = src->header.cf;
    out->dsc.header.w = (uint32_t)w;
    out->dsc.header.h = (uint32_t)h;
    out->dsc.header.stride = (uint32_t)w * 2;
    out->dsc.data_size = (uint32_t)((size_t)w * h * (alpha ? 3 : 2));
    out->dsc.data = px;
    lv_image_cache_drop(&out->dsc);
    return 0;
}
