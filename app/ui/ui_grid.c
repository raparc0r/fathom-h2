/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The albums as a grid (albums.layout's "[list] tiles = 2, 3 or 4"): each album its cover, as large as its tile
 * holds, its name under it (tile_name = no: the covers alone, larger). Drawn as Home's tiles are (ui_home.c): the
 * same keys, the selection, the layout's boxes and pictures in each tile and its states; the wheel goes in reading
 * order and the screen moves a row of tiles at a time, a scroll bar at the right.
 *
 * Fast with thousands of albums: only the tiles a screen shows are made (16 at most), and only their covers are
 * read, at the tile's size, once: kept in a store of their own (the screen's tiles and two rows more, the least
 * recently shown let go). The next rows' covers are read ahead by the covers' reader on its own thread (ui_covers.c:
 * the row after the screen's both ways, two rows the way the wheel turns), so a row usually comes with its covers.
 * While the wheel spins, a cover not read yet is asked of that reader, its tile showing its preview meanwhile (the
 * colours of the album's cover, enlarged smoothly, as the rows' do) or a plain square without one; the reader brings
 * it a moment later, or it is read once the wheel rests. The store is given back when no list of albums is open. */
#include "ui/ui_internal.h"

#define GRID_MAX (LAYOUT_GRID_ACROSS_MAX * LAYOUT_TILE_ROWS_MAX)
#define GRID_HELD (GRID_MAX + 2 * LAYOUT_GRID_ACROSS_MAX)   /* covers kept: a screen's, and two rows more */
#define GRID_LATER_MS 150          /* after the wheel's last step: the covers it went past unread, read */
#define GRID_RADIUS 5              /* a cover's corners in a theme with round ones, at 34 px (as the rows' covers) */

struct gcov {
    int64_t id;
    uint32_t used;                 /* 0: free */
    int ok;                        /* the album has a cover (0: a plain square shows) */
    int preview;                   /* its pixels are the album's preview, while the wheel spins: read when it rests */
    uint16_t *px;                  /* its pixels at the grid's size (then its corners' A8, round) */
    lv_image_dsc_t dsc;
};

static struct {
    const layout_t *look;          /* the layout and theme it was made for (NULL: none made) */
    int gen;
    lv_obj_t *box, *sel, *sel_img, *notch[4], *dot, *mimg, *medge, *bar;
    lv_obj_t *tile[GRID_MAX], *back[GRID_MAX], *cov[GRID_MAX], *name[GRID_MAX];
    lv_obj_t *deco[GRID_MAX][LAYOUT_MAX_DECOR];
    uint16_t deco_file[GRID_MAX][LAYOUT_MAX_DECOR];
    unsigned char shown[GRID_MAX], playing[GRID_MAX], opens[GRID_MAX];
    int64_t id[GRID_MAX];          /* the album each tile shows */
    signed char has[GRID_MAX];     /* its cover shows (1), the plain square (0), it is to be read (-1), or its preview
                                    * shows until it is (-2) */
    int cols, rows, n, w, h, pitch_x, pitch_y, x0, y0, bottom;
    int cover, cover_x, cover_y, name_y, name_h, round;   /* inside a tile */
    int wrap;                      /* [list] tile_wrap: a name on two lines (it doesn't scroll) */
    int on, first, colored, from_x, from_y, to_x, to_y, from_k, to_k;
    layout_flags_t colored_common;
    lay_sliced_t sliced;           /* the selection's picture stretched to a tile ([selection] slice) */
    struct { const level_t *l; const int64_t *ids; int n, first, gen, active; unsigned lib_gen; int64_t album; } sig;   /* what was filled */
    /* the covers' store */
    struct gcov held[GRID_HELD];
    int n_held;
    uint32_t tick;
    uint8_t *mem;                  /* (the covers' pixels, one block) */
    uint16_t *large;               /* (a cover as the library keeps it, scaled from) */
    uint8_t *mask;                 /* (the corners, round: copied after each cover's pixels) */
    lv_timer_t *later;
    int last_first, ahead;         /* the first tile's album before the last fill; the way the wheel last went (1, -1) */
    int reads;                     /* (the checks: covers read from the library) */
    int read_in;                   /* (the checks: covers the reader brought) */
} G = {.colored = -1};

static void grid_anim(void *var, int32_t v);

/* The store given back (every cover read again when a grid shows again) */
static void store_free(void)
{
    for (int k = 0; k < GRID_HELD; k++) {
        if (G.held[k].px) lv_image_cache_drop(&G.held[k].dsc);
        G.held[k] = (struct gcov){0};
    }
    for (int k = 0; k < GRID_MAX; k++) {
        if (G.cov[k]) show(G.cov[k], 0);
        G.has[k] = -1;
    }
    free(G.mem);
    free(G.large);
    free(G.mask);
    G.mem = NULL;
    G.large = NULL;
    G.mask = NULL;
    G.n_held = 0;
    if (G.later) { lv_timer_delete(G.later); G.later = NULL; }
    memset(&G.sig, 0, sizeof G.sig);
}

/* The store taken: a screen's covers and two rows more, at the grid's size (1: it is there) */
static int store_take(void)
{
    if (G.mem) return 1;
    if (!G.cover) return 0;
    int s = G.cover, per = (s * s * (G.round ? 3 : 2) + 3) & ~3;   /* (each cover's pixels on a word) */
    G.n_held = G.n + 2 * G.cols;
    G.mem = malloc((size_t)G.n_held * per);
    G.large = malloc(sizeof(uint16_t) * LIB_ART_LARGE * LIB_ART_LARGE);
    G.mask = G.round ? malloc((size_t)s * s) : NULL;
    if (!G.mem || !G.large || (G.round && !G.mask)) { store_free(); return 0; }
    if (G.round) {
        int r = GRID_RADIUS * s / LIB_ART_SMALL;
        cover_corners(G.mask, s, r < 2 ? 2 : r);
    }
    for (int k = 0; k < G.n_held; k++) {
        struct gcov *e = &G.held[k];
        e->px = (uint16_t *)(void *)(G.mem + (size_t)k * per);
        image_dsc(&e->dsc, G.round ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565, s, s, e->px, (size_t)s * s * (G.round ? 3 : 2));
        e->dsc.header.stride = (uint32_t)s * 2;
    }
    cover_previews_want();         /* (the albums' previews, for a spin: mapped meanwhile, once) */
    return 1;
}

/* An album's cover at the grid's size into e (1: it has one): the library's large one scaled (its small one when the
 * grid's are no larger than it), or the other if that one isn't there */
static int cover_read_into(int64_t id, struct gcov *e)
{
    int s = G.cover, first = s > LIB_ART_SMALL ? LIB_ART_LARGE : LIB_ART_SMALL, sn = 0;
    G.reads++;
    if (!S.lib) return 0;
    if (library_art(S.lib, id, first, G.large) == 0) sn = first;
    else if (library_art(S.lib, id, first == LIB_ART_LARGE ? LIB_ART_SMALL : LIB_ART_LARGE, G.large) == 0)
        sn = first == LIB_ART_LARGE ? LIB_ART_SMALL : LIB_ART_LARGE;
    if (!sn) return 0;
    if (sn == s) memcpy(e->px, G.large, sizeof(uint16_t) * s * s);
    else lay_scale_565(G.large, sn, e->px, s);
    if (G.round) memcpy((uint8_t *)e->px + (size_t)s * s * 2, G.mask, (size_t)s * s);
    return 1;
}

/* Album id's entry in the store, if it has one: looked up only, nothing loaded or let go */
static struct gcov *held_find(int64_t id)
{
    for (int k = 0; k < G.n_held; k++)
        if (G.held[k].used && G.held[k].id == id) return &G.held[k];
    return NULL;
}

/* Album id's cover: 1 and *dsc (it has one), 0 (it has none), 2 and *dsc (its preview, the wheel spinning: read =
 * 0), -1 (not read, and no preview: read = 0) */
static int cover_of(int64_t id, int read, const lv_image_dsc_t **dsc)
{
    struct gcov *e = NULL, *old = &G.held[0];
    for (int k = 0; k < G.n_held && !e; k++) {
        if (G.held[k].used && G.held[k].id == id) e = &G.held[k];
        else if (G.held[k].used < old->used) old = &G.held[k];   /* (the least recently shown, or a free one) */
    }
    if (e && e->preview && read) {         /* its preview held: the cover read in its place */
        lv_image_cache_drop(&e->dsc);
        e->preview = 0;
        e->ok = cover_read_into(id, e);
    } else if (!e) {
        /* (never one this screen shows: the store holds two rows more than it) */
        if (!read) {                       /* spinning: its preview, if it has one, until the wheel rests */
            if (!cover_preview(id, old->px, G.cover)) return -1;
            if (old->used) lv_image_cache_drop(&old->dsc);
            if (G.round) memcpy((uint8_t *)old->px + (size_t)G.cover * G.cover * 2, G.mask, (size_t)G.cover * G.cover);
            e = old;
            e->id = id;
            e->ok = 1;
            e->preview = 1;
        } else {
            e = old;
            if (e->used) lv_image_cache_drop(&e->dsc);
            e->id = id;
            e->preview = 0;
            e->ok = cover_read_into(id, e);
        }
    }
    e->used = ++G.tick;
    *dsc = &e->dsc;
    return e->preview ? 2 : e->ok;
}

/* The grid's own made for layout l in the theme in use: its tiles, their parts, the selection, the marks */
static void grid_build(const layout_t *l)
{
    grid_drop();
    G.colored = -1;
    const theme_t *t = T();
    int cols = l->list.tiles, rows = l->list.rows, w, h;
    layout_tile(l, &w, &h);
    G.cols = cols;
    G.rows = rows;
    G.n = cols * rows;
    G.w = w;
    G.h = h;
    G.pitch_x = w + l->list.gap;
    G.pitch_y = (AREA_H - l->list.top - l->list.bottom) / rows;
    G.bottom = l->list.bottom;
    G.x0 = l->list.margin_l;
    G.y0 = l->list.top;
    /* inside a tile: the cover as large as the room the name leaves (all of it with tile_name = no), the two together
     * in the tile's middle below tile_top */
    const lv_font_t *nf = lay_font(l->list.font, l->list.font_px, l->list.face);
    int lh = lv_font_get_line_height(nf), tt = l->list.tile_top, ls = l->list.tile_line_space;
    G.name_h = l->grid_no_name ? 0 : l->list.tile_wrap ? 2 * lh + ls : lh;
    G.wrap = l->list.tile_wrap;
    int s = G.cover = layout_grid_cover(l, G.name_h);
    G.round = t->corner == THEME_CORNER_ROUND;
    int block = (s ? s : 0) + (s && G.name_h ? LAYOUT_TILE_SPACE : 0) + G.name_h;
    G.cover_y = tt + (h - tt - block) / 2;
    G.cover_x = (w - s) / 2;
    G.name_y = G.cover_y + (s ? s + LAYOUT_TILE_SPACE : 0);

    lv_obj_t *b = G.box = box(S.list, 0, 0, UI_W, AREA_H);
    fill(b, layout_rgb(l->bg, t));
    fill_to(b, l->bg_to.set, layout_rgb(l->bg_to, t), l->grad_h);   /* ([screen] bg_to, as the rows' and Home's tiles') */
    const lv_image_dsc_t *backdrop = lay_picture(l, l->image);
    if (backdrop) {
        lv_obj_t *o = lv_image_create(b);
        lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(o, backdrop);
    }
    /* the selection: the tile's size, behind the tiles (as Home's tiles') */
    int bar = sel_bar_of(l), line = sel_line(l);
    G.sel = box(b, G.x0, G.y0, w, h);
    G.sel_img = NULL;
    memset(G.notch, 0, sizeof G.notch);
    const lv_image_dsc_t *sel = lay_picture(l, l->list.sel_image);
    if (sel) {
        G.sel_img = lv_image_create(G.sel);
        lv_obj_remove_flag(G.sel_img, LV_OBJ_FLAG_CLICKABLE);
        if (l->list.sel_slice && lay_slice(&G.sliced, sel, w, h, l->list.sel_slice) == 0) sel = &G.sliced.dsc;
        lv_image_set_src(G.sel_img, sel);
    } else {
        fill(G.sel, layout_rgb(l->list.sel_bg, t));
        fill_to(G.sel, l->list.sel_bg_to.set && !line, layout_rgb(l->list.sel_bg_to, t), l->list.sel_grad_h);   /* ([selection] bg_to) */
        lv_obj_set_style_radius(G.sel, sel_radius(l, bar), 0);
        if (line) {
            lv_obj_set_style_border_width(G.sel, l->list.sel_line, 0);
            sel_line_style(G.sel, l);
        }
        for (int k = 0; k < 4 && t->corner == THEME_CORNER_STEPPED && !bar && !line; k++) {
            G.notch[k] = box(G.sel, k & 1 ? w - STEP : 0, k & 2 ? h - STEP : 0, STEP, STEP);
            fill(G.notch[k], layout_rgb(l->bg, t));
        }
    }
    if (l->list.sel_edge != LEDGE_NONE) {
        lv_obj_t *e = box(G.sel, l->list.sel_edge == LEDGE_RIGHT ? w - l->list.sel_edge_w : 0, 0, l->list.sel_edge_w, h);
        fill(e, layout_rgb(l->list.sel_edge_color, t));
    }
    int r = G.round ? GRID_RADIUS * s / LIB_ART_SMALL : 0;
    for (int k = 0; k < G.n; k++) {
        lv_obj_t *o = G.tile[k] = box(b, G.x0 + k % cols * G.pitch_x, G.y0 + k / cols * G.pitch_y, w, h);
        for (int j = 0; j < l->n && j < LAYOUT_MAX_DECOR; j++)
            G.deco[k][j] = lay_deco_make(o, l, &l->el[j], w, h, 0, &G.deco_file[k][j]);
        G.back[k] = G.cov[k] = NULL;
        if (s) {                                   /* the cover's place: a plain square until its cover shows over it */
            lv_obj_t *q = G.back[k] = box(o, G.cover_x, G.cover_y, s, s);
            fill(q, t->surface);
            if (r) lv_obj_set_style_radius(q, r < 2 ? 2 : r, 0);
            lv_obj_t *c = G.cov[k] = lv_image_create(o);
            lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_pos(c, G.cover_x, G.cover_y);
            show(c, 0);
        }
        G.has[k] = -1;
        G.id[k] = -1;
        lv_obj_t *nm = G.name[k] = label(o);
        style_label(nm, nf, layout_rgb(l->list.color, t));
        lv_obj_set_style_text_align(nm, LV_TEXT_ALIGN_CENTER, 0);
        int tp = l->list.tile_pad;
        set_pos_width(nm, tp, G.name_y, w - 2 * tp);
        lv_obj_set_height(nm, G.name_h ? G.name_h : 1);
        lv_obj_set_style_text_line_space(nm, ls, 0);
        marquee_calm(nm);
        show(nm, G.name_h > 0);
        show(o, 0);
    }
    /* what is playing: a dot in its tile's corner, or the layout's picture there, and a line at its edge */
    G.dot = box(b, 0, 0, 8, 8);
    lv_obj_set_style_radius(G.dot, LV_RADIUS_CIRCLE, 0);
    show(G.dot, 0);
    G.mimg = lv_image_create(b);
    lv_obj_remove_flag(G.mimg, LV_OBJ_FLAG_CLICKABLE);
    show(G.mimg, 0);
    G.medge = NULL;
    if (l->list.mark_edge) {
        G.medge = box(b, 0, 0, l->list.mark_edge_w, h);
        show(G.medge, 0);
    }
    G.bar = box(b, UI_W - POSBAR_W - 1, POSBAR_PAD, POSBAR_W, POSBAR_MIN);
    posbar_style(G.bar, l);
    show(G.bar, 0);
    show(b, 0);
    G.look = l;
    G.gen = S.theme_gen;
}

/* The tiles' colours, with tile sel_k selected, in their states (as Home's tiles': tiles_color) */
static void grid_color(int sel_k)
{
    const theme_t *t = T();
    const layout_t *l = G.look;
    layout_flags_t common = l->n || l->list.n_state ? states_now() : 0;
    if (sel_k == G.colored && common == G.colored_common) return;
    G.colored_common = common;
    uint32_t on = layout_rgb(l->list.selected_color, t);
    int dot = -1;
    for (int k = 0; k < G.n; k++) {
        if (!G.shown[k]) continue;
        int sel = k == sel_k;
        layout_flags_t flags = common | (sel ? LAYOUT_BIT(LF_selected) : 0) | (G.playing[k] ? LAYOUT_BIT(LF_current) : 0) |
                               ((G.first + k) & 1 ? LAYOUT_BIT(LF_odd) : 0) | (G.opens[k] ? LAYOUT_BIT(LF_opens_more) : 0);
        set_text_color(G.name[k], C(sel ? on : layout_rgb(layout_list_color(l, LLC_COLOR, flags), t)));
        if (G.playing[k]) {
            dot = k;
            uint32_t mark = sel ? on : layout_rgb(layout_list_color(l, LLC_MARK, flags), t);
            fill(G.dot, mark);
            if (G.medge) fill(G.medge, mark);
        }
        for (int j = 0; j < l->n && j < LAYOUT_MAX_DECOR; j++)
            lay_deco_apply(G.deco[k][j], l, &l->el[j], flags, &G.deco_file[k][j], 1);
    }
    int marked = dot >= 0 && !l->list.no_mark;
    const lv_image_dsc_t *mi = NULL;
    if (marked && l->list.mark_image) {
        if (!S.now.playing && l->list.mark_paused) mi = lay_picture(l, l->list.mark_paused);
        if (!mi) mi = lay_picture(l, l->list.mark_image);
    }
    show(G.dot, marked && !l->list.mark_image);
    show(G.mimg, mi != NULL);
    if (G.medge) show(G.medge, dot >= 0);
    if (dot >= 0) {
        int tx = G.x0 + dot % G.cols * G.pitch_x, ty = G.y0 + dot / G.cols * G.pitch_y;
        int x = tx + G.w - LAYOUT_TILE_PAD - 8, y = ty + LAYOUT_TILE_PAD;
        if (lv_obj_get_style_x(G.dot, 0) != x || lv_obj_get_style_y(G.dot, 0) != y) lv_obj_set_pos(G.dot, x, y);
        if (mi) {
            if (lv_image_get_src(G.mimg) != mi) lv_image_set_src(G.mimg, mi);
            lv_obj_set_pos(G.mimg, tx + G.w - LAYOUT_TILE_PAD - (int)mi->header.w, y);
        }
        if (G.medge) lv_obj_set_pos(G.medge, l->list.mark_edge == LEDGE_RIGHT ? tx + G.w - l->list.mark_edge_w : tx, ty);
    }
    G.colored = sel_k;
}

/* The shown tiles' covers: those shown already kept in the store first (the most recently shown: none of them let
 * go for a new one), then the others shown if read, or read now (read = 1), else their plain squares. 1 if some
 * are still to be read. */
static int grid_covers(int read)
{
    if (!G.cover || !store_take()) return 0;
    const lv_image_dsc_t *d = NULL;
    int later = 0;
    for (int k = 0; k < G.n; k++) {
        if (!G.shown[k] || G.has[k] == -1) continue;
        struct gcov *e = held_find(G.id[k]);
        if (!e || (G.has[k] != 0 && lv_image_get_src(G.cov[k]) != (const void *)&e->dsc)) {
            /* (gone from the store while its tile was hidden, at the end of a short list of
             * albums: its slot holds another album's cover now, read again below. Looked up,
             * not with cover_of: that would load its preview and say all is well) */
            G.has[k] = -1;
            show(G.cov[k], 0);
        }
    }
    for (int k = 0; k < G.n; k++) {
        if (!G.shown[k] || G.has[k] >= 0) continue;
        if (G.has[k] == -2 && !read) {             /* (its preview shows: the reader brings it, or it's read at rest) */
            rd_request_grid(G.id[k], G.cover);
            later = 1;
            continue;
        }
        int got = cover_of(G.id[k], read, &d);
        if (got < 0 || got == 2) {
            rd_request_grid(G.id[k], G.cover);
            later = 1;
        }
        if (got < 0) continue;
        G.has[k] = (signed char)(got == 2 ? -2 : got);
        if (got) {
            lv_image_set_src(G.cov[k], d);
            lv_obj_invalidate(G.cov[k]);
        }
        show(G.cov[k], got);
    }
    return later;
}

/* Whether album id's tile is shown, its cover or preview from the store (its entry not to be let go) */
static int id_shown(int64_t id)
{
    for (int k = 0; k < G.n; k++)
        if (G.shown[k] && G.id[k] == id && G.has[k] != -1) return 1;
    return 0;
}

/* A cover the reader read for the grid (ok: px, e x e): into the store, in place of its preview or as the least
 * recently shown entry (never a shown tile's), and into its tile if one shows it */
void grid_cover_in(int64_t id, int e, int ok, const uint16_t *px)
{
    if (!G.mem || e != G.cover) return;            /* (the store given back, or made again at another size) */
    struct gcov *h = NULL, *old = NULL;
    for (int k = 0; k < G.n_held && !h; k++) {
        struct gcov *c = &G.held[k];
        if (c->used && c->id == id) h = c;
        else if ((!old || c->used < old->used) && (!c->used || !id_shown(c->id))) old = c;
    }
    if (h && !h->preview) return;                  /* (read already) */
    if (!h && !(h = old)) return;
    if (h->used) lv_image_cache_drop(&h->dsc);
    int s = G.cover;
    h->id = id;
    h->preview = 0;
    h->ok = ok && px;
    if (h->ok) {
        memcpy(h->px, px, sizeof(uint16_t) * s * s);
        if (G.round) memcpy((uint8_t *)h->px + (size_t)s * s * 2, G.mask, (size_t)s * s);
    }
    h->used = ++G.tick;
    G.read_in++;
    for (int k = 0; G.on && k < G.n; k++) {
        if (!G.shown[k] || G.id[k] != id || G.has[k] >= 0) continue;
        G.has[k] = (signed char)h->ok;
        if (h->ok) {
            lv_image_set_src(G.cov[k], &h->dsc);
            lv_obj_invalidate(G.cov[k]);
        }
        show(G.cov[k], h->ok);
    }
}

/* Whether album id's cover is in the store, read (not its preview) */
static int held_read(int64_t id)
{
    for (int k = 0; k < G.n_held; k++)
        if (G.held[k].used && G.held[k].id == id) return !G.held[k].preview;
    return 0;
}

/* The rows next to the screen's asked of the reader ahead, the farthest first (the newest asked are read first):
 * the way the wheel turns, two rows (one at the list's top); at rest, one row each way */
static void grid_ahead(const level_t *l, int n)
{
    if (!S.lib || !G.cover || !G.mem) return;
    int c = G.cols, below = G.first + G.n, above = G.first - c;
    int rows_down = G.ahead > 0 ? 2 : G.ahead < 0 ? 0 : 1, rows_up = G.ahead < 0 ? 2 : G.ahead > 0 ? 0 : 1;
    for (int r = rows_down - 1; r >= 0; r--)
        for (int i = below + r * c; i < below + (r + 1) * c && i < n; i++)
            if (!held_read(l->items.ids[i])) rd_request_grid(l->items.ids[i], G.cover);
    for (int r = rows_up - 1; r >= 0; r--)
        for (int i = above - r * c; i < above - r * c + c; i++)
            if (i >= 0 && i < n && !held_read(l->items.ids[i])) rd_request_grid(l->items.ids[i], G.cover);
}

/* The wheel at rest: the covers it went past unread, read */
static void grid_later(lv_timer_t *tm)
{
    if (lv_tick_elaps(g_last_step_ms) < GRID_LATER_MS) return;   /* (still turning: wait on) */
    lv_timer_delete(tm);
    G.later = NULL;
    if (G.on) grid_covers(1);
}

/* What the tiles show: the albums from G.first, their covers (read now unless the wheel spins) */
static void grid_fill(const level_t *l, int n)
{
    int read = !(g_spinning && g_wheel_step);
    for (int k = 0; k < G.n; k++) {
        int i = G.first + k, visible = i < n;
        G.shown[k] = (unsigned char)visible;
        show(G.tile[k], visible);
        G.playing[k] = G.opens[k] = 0;
        if (!visible) continue;
        int64_t id = l->items.ids[i];
        char main[256], meta[128];
        int playing;
        list_item(l, i, main, sizeof main, meta, sizeof meta, &playing);
        if (g_row_title_len && g_row_title_len < sizeof main) main[g_row_title_len] = '\0';   /* (its name, not "· artist") */
        G.playing[k] = (unsigned char)playing;
        G.opens[k] = (unsigned char)row_opens_more(l, i);
        if (G.name_h) set_text(G.name[k], main);
        if (G.id[k] != id) {                       /* another album here: its cover, or its square until it is read */
            G.id[k] = id;
            G.has[k] = -1;
            if (G.cov[k]) show(G.cov[k], 0);
        }
    }
    /* the way the wheel went (the covers ahead that way); not moved, both ways */
    G.ahead = G.first != G.last_first ? (G.first > G.last_first ? 1 : -1) : 0;
    G.last_first = G.first;
    if (G.cover && store_take()) grid_ahead(l, n);   /* (asked first: the tiles shown, asked after, are read first) */
    if (grid_covers(read)) {                                   /* (spinning: the rest once the wheel rests) */
        if (!G.later) G.later = lv_timer_create(grid_later, GRID_LATER_MS / 3, NULL);
        else lv_timer_reset(G.later);
    }
    G.colored = -1;
}

static void grid_anim(void *var, int32_t v)
{
    (void)var;
    int x = quantize(G.from_x + (G.to_x - G.from_x) * v / 1024, G.to_x);
    int y = quantize(G.from_y + (G.to_y - G.from_y) * v / 1024, G.to_y);
    lv_obj_set_pos(G.sel, x, y);
    grid_color(v >= 512 ? G.to_k : G.from_k);
}

/* albums.layout's grid, if the theme's has one, for the list l (a list of albums with some) */
int grid_on(const level_t *l)
{
    return grid_layout() && S.lib && is_album_list(l->kind) && l->items.ids && list_count(l) > 0;
}

int grid_shown(void) { return G.on; }

/* Back to rows: the grid hidden, the rows shown; its covers given back once no list of albums is open */
void grid_leave(void)
{
    if (G.on) {
        G.on = 0;
        lv_anim_delete(G.sel, grid_anim);
        show(G.box, 0);
        show(S.rows_win, 1);
    }
    int albums = 0;
    for (int d = 0; d < S.depth && !albums; d++) albums = is_album_list(S.stack[d].kind);
    if (!albums && G.mem) store_free();
}

/* Covers changed (found, removed, the library read again): read again as they show */
void grid_covers_forget(void)
{
    store_free();
}

/* The theme changed: the grid made again for it when it shows (its layout may be gone), its covers given back */
void grid_drop(void)
{
    if (G.on) {
        lv_anim_delete(G.sel, grid_anim);
        show(S.rows_win, 1);
    }
    store_free();
    if (G.box) lv_obj_delete(G.box);
    lay_slice(&G.sliced, NULL, 0, 0, 0);
    G.box = NULL;
    G.look = NULL;
    G.on = 0;
    memset(G.tile, 0, sizeof G.tile);
    memset(G.cov, 0, sizeof G.cov);
}

/* The selected tile's name scrolls (on) if it is too long, or rests cut (two lines, tile_wrap: wrapped) */
void grid_marquee(int on)
{
    for (int k = 0; G.box && k < G.n; k++) {
        lv_label_long_mode_t m = on && G.on && k == G.to_k && G.name_h && !G.wrap ? LV_LABEL_LONG_SCROLL : LV_LABEL_LONG_DOT;
        if (lv_label_get_long_mode(G.name[k]) != m) lv_label_set_long_mode(G.name[k], m);
    }
}

/* A list of albums as the grid: render_list's work for it */
void render_grid(render_mode_t mode)
{
    level_t *l = &S.stack[S.depth - 1];
    const layout_t *look = grid_layout();
    if (G.look != look || G.gen != S.theme_gen || !G.box) grid_build(look);
    int n = list_count(l), cols = G.cols;
    if (!G.on) {                                   /* in place of the rows */
        G.on = 1;
        stop_list_anims();
        show(S.rows_win, 0);
        show(S.pill, 0);
        show(S.empty, 0);
        show(S.posbar, 0);
        show(G.box, 1);
        memset(&G.sig, 0, sizeof G.sig);
    }
    pane_render(l);                                /* (Home's pane: hidden, its memory given back) */
    if (l->sel >= n) l->sel = n ? n - 1 : 0;
    int row = l->sel / cols, top = l->top / cols;  /* a row of tiles at a time, as far as it takes to show the selected */
    if (row < top) top = row;
    if (row >= top + G.rows) top = row - G.rows + 1;
    l->top = top * cols;
    char head[136];
    level_head(l, head, sizeof head);
    hdr_title(head);
    int new_level = S.depth != S.last_depth || l->kind != S.last_kind || l->parent != S.last_parent;
    int scrolled = l->top != G.first, was = G.colored;
    G.first = l->top;
    /* (what the tiles say read again only when it changes: the screen is drawn every second) */
    if (G.sig.l != l || G.sig.ids != l->items.ids || G.sig.n != n || G.sig.first != G.first || G.sig.gen != S.theme_gen ||
        G.sig.lib_gen != S.lib_gen || G.sig.active != S.now.active || G.sig.album != S.now.track.album_id) {
        grid_fill(l, n);
        G.sig.l = l;
        G.sig.ids = l->items.ids;
        G.sig.n = n;
        G.sig.first = G.first;
        G.sig.gen = S.theme_gen;
        G.sig.lib_gen = S.lib_gen;
        G.sig.active = S.now.active;
        G.sig.album = S.now.track.album_id;
    }
    show(G.sel, n > 0);
    int k = l->sel - l->top;
    int tx = G.x0 + k % cols * G.pitch_x, ty = G.y0 + k / cols * G.pitch_y;
    int moving = lv_anim_get(G.sel, grid_anim) != NULL;
    if (mode == R_SNAP || new_level || scrolled || (mode == R_CONTENT && k != G.to_k)) {
        lv_anim_delete(G.sel, grid_anim);
        lv_obj_set_pos(G.sel, tx, ty);
        G.from_k = G.to_k = k;
        G.to_x = tx;
        G.to_y = ty;
        grid_color(k);
    } else if (k != G.to_k) {                      /* the selection slides there from wherever it is */
        lv_anim_delete(G.sel, grid_anim);
        G.from_x = lv_obj_get_style_x(G.sel, 0);
        G.from_y = lv_obj_get_style_y(G.sel, 0);
        G.from_k = was;
        G.to_x = tx;
        G.to_y = ty;
        G.to_k = k;
        anim_run(G.sel, grid_anim, 0, 1024, DUR_SELECT);
    } else {
        grid_color(moving ? was : k);
    }
    int all = (n + cols - 1) / cols;
    int long_list = all > G.rows && !look->list.sb_hide;
    show(G.bar, long_list);
    if (long_list) posbar_place(G.bar, look, G.rows, all, row, G.bottom);
    if (mode == R_ANIMATE && new_level) start_transition(S.depth >= S.last_depth ? TR_FORWARD : TR_BACK);
    S.last_depth = S.depth;
    S.last_top = l->top;
    S.last_kind = l->kind;
    S.last_parent = l->parent;
}

int ui_test_grid_gradients(void)
{
    if (!G.box || !G.sel) return 0;
    return (lv_obj_get_style_bg_grad_dir(G.box, 0) != LV_GRAD_DIR_NONE) | (lv_obj_get_style_bg_grad_dir(G.sel, 0) != LV_GRAD_DIR_NONE) << 1;
}

/* (the checks) the grid showing: its tiles across, the selection's place, the selected album's name, the covers
 * shown, the covers read so far and the store's bytes; 0 when it isn't showing */
int ui_test_grid(int *x, int *y, const char **name, int *covers, int *reads, long *bytes)
{
    if (bytes) *bytes = G.mem ? (long)G.n_held * ((G.cover * G.cover * (G.round ? 3 : 2) + 3) & ~3) : 0;
    if (reads) *reads = G.reads;
    if (!G.on || S.now_playing_view) return 0;
    int sx = lv_obj_get_style_x(G.sel, 0), sy = lv_obj_get_style_y(G.sel, 0);
    int k = (sy - G.y0) / G.pitch_y * G.cols + (sx - G.x0) / G.pitch_x;
    if (x) *x = sx;
    if (y) *y = sy;
    if (name) *name = k >= 0 && k < G.n && G.shown[k] && G.name_h ? lv_obj_get_user_data(G.name[k]) : NULL;
    if (covers) {
        *covers = 0;
        for (int j = 0; j < G.n; j++) *covers += G.shown[j] && G.has[j] == 1;
    }
    return G.cols;
}

int ui_test_grid_read_in(void) { return G.read_in; }

int ui_test_grid_previews(void)
{
    int n = 0;
    for (int j = 0; G.on && j < G.n; j++) n += G.shown[j] && G.has[j] == -2;
    return n;
}
