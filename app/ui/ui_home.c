/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Home: its items (which show, in what order, what it offers first) and Home as tiles. */
#include "ui/ui_internal.h"
#include "pixel_icons.h"   /* (for its grid: the icons themselves are drawn in ui.c) */

/* ---------- Home items ---------- */

/* A newer Fathom the update check found, not ignored: its tag ("v0.11.0"), or NULL. */
const char *update_offered(void)
{
    if (!S.hooks.update_do) return NULL;
    const char *found = settings_get("update.found", "");
    return found[0] && strcmp(found, settings_get("update.ignored", "")) ? found : NULL;
}

/* A pack the library's names call for that isn't there: among `ids`, a list
 * as packs.ignored keeps ("ja,ko")? */
int id_listed(const char *ids, const char *id)
{
    size_t n = strlen(id);
    for (const char *p = ids; n && (p = strstr(p, id)); p += n)
        if ((p == ids || p[-1] == ',') && (p[n] == ',' || !p[n])) return 1;
    return 0;
}

/* The packs Home offers: those the library has names for (songs), not there,
 * not put off. Their places among S.packs into at[] (UI_MAX_PACKS); how many. */
int g_packs_fresh;
int packs_offered(int *at)
{
    if (!S.hooks.packs_state || !S.hooks.packs_do) return 0;
    if (!g_packs_fresh) packs_look();     /* (as last told: ui_packs_changed looks again) */
    return packs_offered_now(at);
}

/* ...from the packs as last looked at (not asking the device again) */
int packs_offered_now(int *at)
{
    if (!S.hooks.packs_state || !S.hooks.packs_do) return 0;
    const char *ignored = settings_get("packs.ignored", "");
    int n = 0;
    for (int i = 0; i < S.npacks; i++)
        if (S.packs[i].songs > 0 && S.packs[i].state != UI_PACK_THERE && !id_listed(ignored, S.packs[i].id)) {
            if (at) at[n] = i;
            n++;
        }
    return n;
}

static void home_rebuild(void)
{
    S.home_n = 0;
    if (update_offered()) S.home[S.home_n++] = H_UPDATE;
    if (packs_offered(NULL)) S.home[S.home_n++] = H_PACKS;
    for (int i = 0; i < H_N; i++)
        if (!S.home_hidden[S.home_order[i]] || S.home_order[i] == H_SETTINGS) S.home[S.home_n++] = S.home_order[i];
}

/* home.items: ids in order, "-" before a hidden one; unknown ids are ignored
 * and items missing from it (new ones) are added, shown, before Settings
 * (Shuffle all albums after Shuffle all songs, hidden: the owner's choice, so an update adds no
 * line to anyone's Home; shown only to one who shuffled by albums in 0.25). */
void home_load(void)
{
    int n = 0, seen[H_N] = {0}, shown = 0;
    memset(S.home_hidden, 0, sizeof S.home_hidden);
    char buf[512];
    snprintf(buf, sizeof buf, "%s", settings_get("home.items", ""));
    for (char *save = NULL, *t = strtok_r(buf, ", ", &save); t; t = strtok_r(NULL, ", ", &save)) {
        int hidden = *t == '-';
        if (hidden) t++;
        for (int h = 0; h < H_N; h++)
            if (!strcmp(t, HOME_ID[h]) && !seen[h]) {
                seen[h] = 1;
                S.home_order[n++] = h;
                S.home_hidden[h] = hidden && h != H_SETTINGS;
            }
    }
    for (int h = 0; h < H_N; h++) {
        if (seen[h]) continue;
        int at = n;
        for (int i = 0; i < n; i++)
            if (S.home_order[i] == H_SETTINGS) at = i;
        for (int i = 0; i < n && h == H_SHUFFLE_ALBUMS; i++)   /* (Shuffle all albums: beside Shuffle all songs) */
            if (S.home_order[i] == H_SHUFFLE) at = i + 1;
        memmove(&S.home_order[at + 1], &S.home_order[at], (size_t)(n - at) * sizeof S.home_order[0]);
        S.home_order[at] = h;
        S.home_hidden[h] = home_hidden_by_default(h);
        if (h == H_SHUFFLE_ALBUMS && settings_get_int("shuffle.albums", 0) == 1)   /* (one who shuffled albums with */
            S.home_hidden[h] = 0, shown = 1;         /* 0.25's Shuffle by: shown, and kept, as the key goes after) */
        n++;
    }
    /* a fresh install's shorter Home, kept (from the next start it's no longer new) */
    if ((g_new_install && !settings_get("home.items", "")[0]) || shown) home_save();
    home_rebuild();
}

/* home.items: Home's items in order, "-" before a hidden one */
void home_save(void)
{
    char buf[512] = "";
    size_t w = 0;
    for (int i = 0; i < H_N && w < sizeof buf; i++) {
        int h = S.home_order[i];
        w += (size_t)snprintf(buf + w, sizeof buf - w, "%s%s%s", i ? "," : "", S.home_hidden[h] ? "-" : "", HOME_ID[h]);
    }
    settings_set("home.items", buf);
}

/* Settings > Interface > Home screen items changed something: keep it, and keep Home's selection valid. */
void home_changed(void)
{
    int was = S.stack[0].sel < S.home_n ? S.home[S.stack[0].sel] : H_SETTINGS;
    home_save();
    home_rebuild();
    int sel = 0;
    for (int i = 0; i < S.home_n; i++)
        if (S.home[i] == was) sel = i;
    S.stack[0].sel = sel;
    if (S.stack[0].top > sel) S.stack[0].top = sel;
}

/* Menu > Hide from Home on item h: hidden, kept, and Home's selection where it was (on the
 * item that took its place; the last if it was the last) */
void home_hide(int h)
{
    if (h < 0 || h >= H_N || h == H_SETTINGS) return;
    int at = S.stack[0].sel;
    S.home_hidden[h] = 1;
    home_save();
    home_rebuild();
    S.stack[0].sel = at < S.home_n ? at : S.home_n - 1;
    if (S.stack[0].top > S.stack[0].sel) S.stack[0].top = S.stack[0].sel;
}

/* The update entry came or went (a check found one, it was installed or
 * ignored): Home again, its selection on the same item. */
void home_sync(void)
{
    int has = S.home_n > 0 && S.home[0] == H_UPDATE;
    int has_packs = (S.home_n > 0 && S.home[0] == H_PACKS) || (S.home_n > 1 && S.home[1] == H_PACKS);
    if (has == (update_offered() != NULL) && has_packs == (packs_offered(NULL) > 0)) return;
    level_t *h = &S.stack[0];
    int was = h->sel < S.home_n ? S.home[h->sel] : -1;
    home_rebuild();
    int sel = 0;
    for (int i = 0; i < S.home_n; i++)
        if (S.home[i] == was) sel = i;
    h->sel = sel;
    if (h->top > sel) h->top = sel;
}

/* Where item h is on Home (0 if it's hidden). */
int home_index(int h)
{
    for (int i = 0; i < S.home_n; i++)
        if (S.home[i] == h) return i;
    return 0;
}

/* ---------- Home as tiles ----------
 * A theme's home.layout with "[list] tiles = 2" (or 3): Home's items in a grid,
 * each its icon, larger, its name under it, and under that Now playing's song
 * in tiles with room for it. Made when the theme is applied, as many tiles as
 * a screen shows (12 at most), and kept: Home and a list switch by showing
 * one or the other (the rows stay made for the lists). The wheel goes in
 * reading order; the screen moves a row of tiles at a time. */
struct tiles g_tiles = {.colored = -1};

static void tiles_anim(void *var, int32_t v);

/* Back to rows: the tiles hidden, the rows' window shown again */
void tiles_leave(void)
{
    if (!g_tiles.on) return;
    g_tiles.on = 0;
    lv_anim_delete(g_tiles.sel, tiles_anim);
    show(g_tiles.box, 0);
    show(S.rows_win, 1);
}

static void tiles_free(void)
{
    tiles_leave();
    if (g_tiles.box) lv_obj_delete(g_tiles.box);
    memset(&g_tiles, 0, sizeof g_tiles);
    g_tiles.colored = -1;
}

/* Made for the theme in use, if its Home is tiled (after rows_build: the fonts are the theme's) */
void tiles_build(void)
{
    tiles_free();
    const layout_t *l = &g_home_layout;
    if (!g_home_own || !l->list.tiles) return;
    const theme_t *t = T();
    int cols = l->list.tiles, rows = l->list.rows, w, h;
    layout_tile(l, &w, &h);
    g_tiles.cols = cols;
    g_tiles.rows = rows;
    g_tiles.n = cols * rows;
    g_tiles.w = w;
    g_tiles.h = h;
    g_tiles.pitch_x = w + l->list.gap;
    g_tiles.pitch_y = (AREA_H - l->list.top - l->list.bottom) / rows;
    g_tiles.bottom = l->list.bottom;
    g_tiles.x0 = l->list.margin_l;
    g_tiles.y0 = l->list.top;
    /* inside a tile: the icon as large as the room left by the name (and the
     * song, if the icons keep LAYOUT_TILE_DETAIL_ICON px with it), the three
     * together in the tile's middle */
    const lv_font_t *nf = lay_font(l->list.font, l->list.font_px, l->list.face), *vf = lay_font(l->list.value_font, l->list.value_font_px, l->list.face);
    int lh = lv_font_get_line_height(nf), vlh = lv_font_get_line_height(vf);
    int tt = l->list.tile_top;                    /* ([list] tile_top: kept free above all of it) */
    int ls = l->list.tile_line_space;             /* ([list] tile_line_space: between its lines) */
    g_tiles.name_h = l->list.tile_wrap ? 2 * lh + ls : lh;   /* ([list] tile_wrap: a name on two lines) */
    g_tiles.line_step = lh + ls;
    g_tiles.name_font = nf;
    int room = h - tt - 2 * LAYOUT_TILE_PAD - LAYOUT_TILE_SPACE - g_tiles.name_h;
    g_tiles.detail_on = room - vlh - ls >= LAYOUT_TILE_DETAIL_ICON;
    int s = g_tiles.detail_on ? room - vlh - ls : room;
    if (s > w - 2 * LAYOUT_TILE_PAD) s = w - 2 * LAYOUT_TILE_PAD;
    if (s > LAYOUT_TILE_ICON_MAX) s = LAYOUT_TILE_ICON_MAX;
    if (l->list.tile_icon && s > l->list.tile_icon) s = l->list.tile_icon;   /* ([list] tile_icon: no larger) */
    if (s < LAYOUT_TILE_ICON_MIN || (!t->icons_pixel && !S.f->icon)) s = 0;
    if (t->icons_pixel) s = s / PIXEL_ICON_GRID * PIXEL_ICON_GRID;   /* (whole screen pixels to a pixel of its grid: sharp) */
    g_tiles.icon_px = s;
    g_tiles.icon_base = t->icons_pixel ? PIXEL_ICON_GRID * PIXEL_ICON_SCALE
                      : S.f->icon_big ? LAYOUT_TILE_ICON_MAX : S.f->icon ? lv_font_get_line_height(S.f->icon) : 0;
    int block = (s ? s + LAYOUT_TILE_SPACE : 0) + g_tiles.name_h + (g_tiles.detail_on ? ls + vlh : 0);
    g_tiles.icon_y = tt + (h - tt - block) / 2;
    g_tiles.name_y = g_tiles.icon_y + (s ? s + LAYOUT_TILE_SPACE : 0);

    lv_obj_t *b = g_tiles.box = box(S.list, 0, 0, UI_W, AREA_H);
    fill(b, layout_rgb(l->bg, t));
    fill_to(b, l->bg_to.set, layout_rgb(l->bg_to, t), l->grad_h);   /* ([screen] bg_to) */
    const lv_image_dsc_t *back = lay_picture(l, l->image);
    if (back) {
        lv_obj_t *o = lv_image_create(b);
        lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(o, back);
    }
    /* the selection: the tile's size, behind the tiles */
    int bar = sel_bar_of(l), line = sel_line(l);
    g_tiles.sel = box(b, g_tiles.x0, g_tiles.y0, w, h);
    const lv_image_dsc_t *sel = lay_picture(l, l->list.sel_image);
    if (sel) {
        g_tiles.sel_img = lv_image_create(g_tiles.sel);
        lv_obj_remove_flag(g_tiles.sel_img, LV_OBJ_FLAG_CLICKABLE);
        if (l->list.sel_slice && lay_slice(&g_tile_sliced, sel, w, h, l->list.sel_slice) == 0) sel = &g_tile_sliced.dsc;
        lv_image_set_src(g_tiles.sel_img, sel);
    } else {
        fill(g_tiles.sel, layout_rgb(l->list.sel_bg, t));
        fill_to(g_tiles.sel, l->list.sel_bg_to.set && !line, layout_rgb(l->list.sel_bg_to, t), l->list.sel_grad_h);
        lv_obj_set_style_radius(g_tiles.sel, sel_radius(l, bar), 0);
        if (line) {                                /* a line round the tile, or under it */
            lv_obj_set_style_border_width(g_tiles.sel, l->list.sel_line, 0);
            sel_line_style(g_tiles.sel, l);
        }
        for (int k = 0; k < 4 && t->corner == THEME_CORNER_STEPPED && !bar && !line; k++) {
            g_tiles.notch[k] = box(g_tiles.sel, k & 1 ? w - STEP : 0, k & 2 ? h - STEP : 0, STEP, STEP);
            fill(g_tiles.notch[k], layout_rgb(l->bg, t));
        }
    }
    if (l->list.sel_edge != LEDGE_NONE) {          /* a line at the tile's left or right edge */
        lv_obj_t *e = box(g_tiles.sel, l->list.sel_edge == LEDGE_RIGHT ? w - l->list.sel_edge_w : 0, 0, l->list.sel_edge_w, h);
        fill(e, layout_rgb(l->list.sel_edge_color, t));
    }
    for (int k = 0; k < g_tiles.n; k++) {
        lv_obj_t *o = g_tiles.tile[k] = box(b, g_tiles.x0 + k % cols * g_tiles.pitch_x, g_tiles.y0 + k / cols * g_tiles.pitch_y, w, h);
        /* the layout's boxes and pictures, in the tile's cell and under what it says */
        for (int j = 0; j < l->n && j < LAYOUT_MAX_DECOR; j++)
            g_tiles.deco[k][j] = lay_deco_make(o, l, &l->el[j], w, h, 0, &g_tiles.deco_file[k][j]);
        if (s && t->icons_pixel) {                 /* Pixel Pastel's own, at whole pixels a cell */
            lv_obj_t *ic = g_tiles.icon[k] = lv_image_create(o);
            lv_obj_remove_flag(ic, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_pos(ic, w / 2 - g_tiles.icon_base / 2, g_tiles.icon_y + s / 2 - g_tiles.icon_base / 2);
            lv_obj_set_size(ic, g_tiles.icon_base, g_tiles.icon_base);
            lv_image_set_scale(ic, (uint32_t)(256 * s / g_tiles.icon_base));
            lv_image_set_antialias(ic, false);
            lv_obj_set_style_image_recolor_opa(ic, LV_OPA_COVER, 0);
        } else if (s) {                            /* the icon font's, at 72 px, made smaller if the tile is */
            const lv_font_t *f = S.f->icon_big ? S.f->icon_big : S.f->icon;
            int fh = lv_font_get_line_height(f);
            lv_obj_t *ic = g_tiles.icon[k] = label(o);
            lv_label_set_text(ic, "");             /* (the icon font has no letters) */
            style_label(ic, f, layout_rgb(l->list.icon_color, t));
            lv_obj_set_size(ic, g_tiles.icon_base, fh);
            lv_obj_set_style_text_align(ic, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_pos(ic, w / 2 - g_tiles.icon_base / 2, g_tiles.icon_y + s / 2 - fh / 2);
            if (s != g_tiles.icon_base) {
                lv_obj_set_style_transform_scale(ic, 256 * s / g_tiles.icon_base, 0);
                lv_obj_set_style_transform_pivot_x(ic, LV_PCT(50), 0);
                lv_obj_set_style_transform_pivot_y(ic, LV_PCT(50), 0);
            }
        }
        if (s) {                                   /* ([icon_images]: the layout's own picture, in the icon's place) */
            lv_obj_t *pc = g_tiles.pic[k] = lv_image_create(o);
            lv_obj_remove_flag(pc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_style_image_recolor_opa(pc, l->icon_tint ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            show(pc, 0);
        }
        lv_obj_t *nm = g_tiles.name[k] = label(o);
        style_label(nm, nf, layout_rgb(l->list.color, t));
        lv_obj_set_style_text_align(nm, LV_TEXT_ALIGN_CENTER, 0);
        int tp = l->list.tile_pad;                 /* ([list] tile_pad: room at its sides) */
        set_pos_width(nm, tp, g_tiles.name_y, w - 2 * tp);
        lv_obj_set_height(nm, g_tiles.name_h);     /* (a line, or two with tile_wrap: cut with "...") */
        lv_obj_set_style_text_line_space(nm, ls, 0);
        marquee_calm(nm);
        lv_obj_t *dt = g_tiles.detail[k] = label(o);
        style_label(dt, vf, layout_rgb(l->list.value_color, t));
        lv_obj_set_style_text_align(dt, LV_TEXT_ALIGN_CENTER, 0);
        set_pos_width(dt, tp, g_tiles.name_y + g_tiles.name_h + ls, w - 2 * tp);
        lv_obj_set_height(dt, vlh);
        show(dt, 0);
        show(o, 0);
    }
    /* what is playing: a dot in its tile's corner, or the layout's picture there, and a line
     * at its edge if the layout has one (as the rows' marks; mark = no: no dot nor picture) */
    g_tiles.dot = box(b, 0, 0, 8, 8);
    lv_obj_set_style_radius(g_tiles.dot, LV_RADIUS_CIRCLE, 0);
    show(g_tiles.dot, 0);
    g_tiles.mimg = lv_image_create(b);
    lv_obj_remove_flag(g_tiles.mimg, LV_OBJ_FLAG_CLICKABLE);
    show(g_tiles.mimg, 0);
    if (l->list.mark_edge) {
        g_tiles.medge = box(b, 0, 0, l->list.mark_edge_w, h);
        show(g_tiles.medge, 0);
    }
    g_tiles.bar = box(b, UI_W - POSBAR_W - 1, POSBAR_PAD, POSBAR_W, POSBAR_MIN);   /* (as the lists' S.posbar) */
    posbar_style(g_tiles.bar, l);
    show(g_tiles.bar, 0);
    show(b, 0);
}

/* The tiles' colours, with tile k selected (-1: none), in their states */
static void tiles_color(int sel_k)
{
    const theme_t *t = T();
    const layout_t *l = &g_home_layout;
    layout_flags_t common = l->n || l->list.n_state ? states_now() : 0;
    if (sel_k == g_tiles.colored && common == g_tiles.colored_common) return;   /* (as color_slots: a state changed too) */
    g_tiles.colored_common = common;
    uint32_t on = layout_rgb(l->list.selected_color, t);
    int dot = -1;
    for (int k = 0; k < g_tiles.n; k++) {
        if (!g_tiles.shown[k]) continue;
        int sel = k == sel_k, acc = g_tiles.accent[k];
        layout_flags_t flags = common | (sel ? LAYOUT_BIT(LF_selected) : 0) | (g_tiles.playing[k] ? LAYOUT_BIT(LF_current) : 0) |
                               ((g_tiles.first + k) & 1 ? LAYOUT_BIT(LF_odd) : 0) | (g_tiles.opens[k] ? LAYOUT_BIT(LF_opens_more) : 0);
        uint32_t ink = layout_rgb(layout_list_color(l, LLC_COLOR, flags), t), val = layout_rgb(layout_list_color(l, LLC_VALUE, flags), t),
                 ico = layout_rgb(layout_list_color(l, LLC_ICON, flags), t);
        set_text_color(g_tiles.name[k], C(sel ? on : acc ? t->signal : ink));
        set_text_color(g_tiles.detail[k], C(sel ? on : val));
        lv_obj_t *ic = g_tiles.icon[k];
        lv_color_t icc = C(sel ? on : acc ? t->signal : ico);
        if (ic && t->icons_pixel && !lv_color_eq(lv_obj_get_style_image_recolor(ic, 0), icc)) lv_obj_set_style_image_recolor(ic, icc, 0);
        else if (ic && !t->icons_pixel) set_text_color(ic, icc);
        lv_obj_t *pc = g_tiles.pic[k];             /* (a picture of the layout's: tinted with tint = yes) */
        if (pc && l->icon_tint && !lv_color_eq(lv_obj_get_style_image_recolor(pc, 0), icc)) lv_obj_set_style_image_recolor(pc, icc, 0);
        if (g_tiles.playing[k]) {
            dot = k;
            uint32_t mark = sel ? on : layout_rgb(layout_list_color(l, LLC_MARK, flags), t);
            fill(g_tiles.dot, mark);
            if (g_tiles.medge) fill(g_tiles.medge, mark);
        }
        for (int j = 0; j < l->n && j < LAYOUT_MAX_DECOR; j++)   /* the layout's boxes and pictures: shown in their states */
            lay_deco_apply(g_tiles.deco[k][j], l, &l->el[j], flags, &g_tiles.deco_file[k][j], 1);
    }
    /* the mark: the dot, or the layout's picture (paused, the other if it has one), or none */
    int marked = dot >= 0 && !l->list.no_mark;
    const lv_image_dsc_t *mi = NULL;
    if (marked && l->list.mark_image) {
        if (!S.now.playing && l->list.mark_paused) mi = lay_picture(l, l->list.mark_paused);
        if (!mi) mi = lay_picture(l, l->list.mark_image);
    }
    show(g_tiles.dot, marked && !l->list.mark_image);
    show(g_tiles.mimg, mi != NULL);
    if (g_tiles.medge) show(g_tiles.medge, dot >= 0);
    if (dot >= 0) {
        int tx = g_tiles.x0 + dot % g_tiles.cols * g_tiles.pitch_x, ty = g_tiles.y0 + dot / g_tiles.cols * g_tiles.pitch_y;
        int x = tx + g_tiles.w - LAYOUT_TILE_PAD - 8, y = ty + LAYOUT_TILE_PAD;
        if (lv_obj_get_style_x(g_tiles.dot, 0) != x || lv_obj_get_style_y(g_tiles.dot, 0) != y) lv_obj_set_pos(g_tiles.dot, x, y);
        if (mi) {                                  /* (in the dot's corner) */
            if (lv_image_get_src(g_tiles.mimg) != mi) lv_image_set_src(g_tiles.mimg, mi);
            lv_obj_set_pos(g_tiles.mimg, tx + g_tiles.w - LAYOUT_TILE_PAD - (int)mi->header.w, y);
        }
        if (g_tiles.medge) lv_obj_set_pos(g_tiles.medge, l->list.mark_edge == LEDGE_RIGHT ? tx + g_tiles.w - l->list.mark_edge_w : tx, ty);
    }
    g_tiles.colored = sel_k;
}

/* What the tiles show: Home's items from g_tiles.first */
static void tiles_fill(const level_t *l, int n)
{
    for (int k = 0; k < g_tiles.n; k++) {
        int i = g_tiles.first + k, visible = i < n;
        g_tiles.shown[k] = (unsigned char)visible;
        show(g_tiles.tile[k], visible);
        g_tiles.playing[k] = g_tiles.accent[k] = g_tiles.opens[k] = 0;
        if (!visible) continue;
        char main[256], meta[128];
        int playing;
        row_words(l, i, main, sizeof main, meta, sizeof meta, &playing, 1);   /* (Home's words: translated) */
        int hid = S.home[i];
        g_tiles.playing[k] = (unsigned char)playing;
        g_tiles.accent[k] = hid == H_UPDATE || hid == H_PACKS;
        g_tiles.opens[k] = (unsigned char)row_opens_more(l, i);
        if (hid == H_PACKS) hid = H_UPDATE;        /* (the offer of packs: the update's icon) */
        /* the layout's own picture for it ([icon_images]) where it fits the icon's place: at its own size, in the
         * middle of it, Fathom's icon hidden; a larger one is left out (Fathom's shows) */
        const lv_image_dsc_t *own = g_tiles.pic[k] ? icon_picture(&g_home_layout, hid) : NULL;
        if (own && ((int)own->header.w > g_tiles.icon_px || (int)own->header.h > g_tiles.icon_px)) own = NULL;
        if (g_tiles.pic[k]) {
            show(g_tiles.pic[k], own != NULL);
            if (own && lv_image_get_src(g_tiles.pic[k]) != own) {
                lv_image_set_src(g_tiles.pic[k], own);
                lv_obj_set_pos(g_tiles.pic[k], g_tiles.w / 2 - (int)own->header.w / 2,
                               g_tiles.icon_y + g_tiles.icon_px / 2 - (int)own->header.h / 2);
            }
        }
        if (g_tiles.icon[k]) show(g_tiles.icon[k], !own);
        if (g_tiles.icon[k] && T()->icons_pixel) {
            const lv_image_dsc_t *img = pixel_icon(hid);
            if (lv_image_get_src(g_tiles.icon[k]) != img) lv_image_set_src(g_tiles.icon[k], img);
        } else if (g_tiles.icon[k]) {
            char u[5];
            utf8_of(hid == H_UPDATE ? UPDATE_ICON : HOME_ICON[hid], u);
            set_text(g_tiles.icon[k], u);
        }
        int same = text_is(g_tiles.name[k], main);
        set_text(g_tiles.name[k], main);
        /* tile_wrap: every tile's icon and name where the others' are (in line across a row); a
         * name on one line has the song (Now playing's) a line up, right under it. (Measured
         * when the name changes: Home is drawn again every second.) */
        if (g_home_layout.list.tile_wrap && !same) {
            lv_point_t sz;
            const lv_obj_t *nm = g_tiles.name[k];
            lv_text_get_size(&sz, main, g_tiles.name_font, lv_obj_get_style_text_letter_space(nm, 0), lv_obj_get_style_text_line_space(nm, 0),
                             lv_obj_get_width(g_tiles.name[k]), LV_TEXT_FLAG_NONE);
            int up = sz.y > lv_font_get_line_height(g_tiles.name_font) ? 0 : -g_tiles.line_step;   /* (more than a line high: two) */
            if (lv_obj_get_style_translate_y(g_tiles.detail[k], 0) != up) lv_obj_set_style_translate_y(g_tiles.detail[k], up, 0);
        }
        /* under the name: the song (station, episode) on, after Now playing; the update's version */
        const char *d = S.home[i] == H_NOWPLAYING && S.now.active && S.now.track.title[0] ? S.now.track.title : meta;
        show(g_tiles.detail[k], g_tiles.detail_on && d[0]);
        if (g_tiles.detail_on && d[0]) set_text(g_tiles.detail[k], d);
    }
    g_tiles.colored = -1;                          /* (recoloured: what they show changed) */
}

static void tiles_anim(void *var, int32_t v)
{
    (void)var;
    int x = quantize(g_tiles.from_x + (g_tiles.to_x - g_tiles.from_x) * v / 1024, g_tiles.to_x);
    int y = quantize(g_tiles.from_y + (g_tiles.to_y - g_tiles.from_y) * v / 1024, g_tiles.to_y);
    lv_obj_set_pos(g_tiles.sel, x, y);
    tiles_color(v >= 512 ? g_tiles.to_k : g_tiles.from_k);   /* (the text turns as the selection gets there) */
}

/* The selected tile's name scrolls (on) if it is too long, or rests cut */
void tiles_marquee(int on)
{
    for (int k = 0; k < g_tiles.n; k++) {
        /* (two lines, tile_wrap: a long name wraps instead, and rests cut) */
        lv_label_long_mode_t m = on && g_tiles.on && k == g_tiles.to_k && !g_home_layout.list.tile_wrap ? LV_LABEL_LONG_SCROLL : LV_LABEL_LONG_DOT;
        if (lv_label_get_long_mode(g_tiles.name[k]) != m) lv_label_set_long_mode(g_tiles.name[k], m);
    }
}

/* Home, tiled: render_list's work for it */
void render_tiles(render_mode_t mode)
{
    level_t *l = &S.stack[S.depth - 1];
    int n = list_count(l), cols = g_tiles.cols;
    if (!g_tiles.on) {                             /* in place of the rows */
        g_tiles.on = 1;
        stop_list_anims();
        show(S.rows_win, 0);
        show(S.pill, 0);
        show(S.empty, 0);
        show(g_tiles.box, 1);
    }
    if (l->sel >= n) l->sel = n ? n - 1 : 0;
    /* the screen moves a row of tiles at a time, as far as it takes to show the selected one */
    int row = l->sel / cols, top = l->top / cols;
    if (row < top) top = row;
    if (row >= top + g_tiles.rows) top = row - g_tiles.rows + 1;
    l->top = top * cols;
    char head[136];
    level_head(l, head, sizeof head);
    hdr_title(head);
    int new_level = S.depth != S.last_depth || l->kind != S.last_kind || l->parent != S.last_parent;
    int scrolled = l->top != g_tiles.first, was = g_tiles.colored;
    g_tiles.first = l->top;
    tiles_fill(l, n);
    show(g_tiles.sel, n > 0);
    int k = l->sel - l->top;
    int tx = g_tiles.x0 + k % cols * g_tiles.pitch_x, ty = g_tiles.y0 + k / cols * g_tiles.pitch_y;
    int moving = lv_anim_get(g_tiles.sel, tiles_anim) != NULL;
    if (mode == R_SNAP || new_level || scrolled || (mode == R_CONTENT && k != g_tiles.to_k)) {
        lv_anim_delete(g_tiles.sel, tiles_anim);
        lv_obj_set_pos(g_tiles.sel, tx, ty);
        g_tiles.from_k = g_tiles.to_k = k;
        g_tiles.to_x = tx;
        g_tiles.to_y = ty;
        tiles_color(k);
    } else if (k != g_tiles.to_k) {                /* the selection slides there from wherever it is */
        lv_anim_delete(g_tiles.sel, tiles_anim);
        g_tiles.from_x = lv_obj_get_style_x(g_tiles.sel, 0);
        g_tiles.from_y = lv_obj_get_style_y(g_tiles.sel, 0);
        g_tiles.from_k = was;
        g_tiles.to_x = tx;
        g_tiles.to_y = ty;
        g_tiles.to_k = k;
        anim_run(g_tiles.sel, tiles_anim, 0, 1024, DUR_SELECT);
    } else {
        tiles_color(moving ? was : k);           /* (sliding: as the slide has them) */
    }
    /* more rows of tiles than a screen shows: a bar at the right, as a list's, for where the selection is */
    int all = (n + cols - 1) / cols;
    show(S.posbar, 0);
    int long_list = all > g_tiles.rows && !g_home_layout.list.sb_hide;
    show(g_tiles.bar, long_list);
    if (long_list) posbar_place(g_tiles.bar, &g_home_layout, g_tiles.rows, all, row, g_tiles.bottom);
    if (mode == R_ANIMATE && new_level) start_transition(S.depth >= S.last_depth ? TR_FORWARD : TR_BACK);
    S.last_depth = S.depth;
    S.last_top = l->top;
    S.last_kind = l->kind;
    S.last_parent = l->parent;
}
