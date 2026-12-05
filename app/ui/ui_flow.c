/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Albums as cover flow: the covers held, the picture drawn, its slide and the letters along its foot. */
#include "ui/ui_internal.h"

/* ---------- albums as cover flow ----------
 * Settings > Interface > Cover flow. A list of albums (Albums, an
 * artist's, a genre's, a year's...) shown by its covers: the selected one in
 * the middle, three at each side turned towards it, its name and artist
 * under it, and a line at the foot for where in the list it is. Everything
 * else is the list's: the wheel moves the selection, Play opens the album,
 * Menu is its menu, Back goes back. Only what is drawn differs (render_flow
 * in place of render_list), so the list's keys and levels know nothing of it.
 *
 * The covers are the library's large ones (136 pixels, 37 KB each, read from
 * the card's art cache as they come into view), ten held at most, with each
 * one's narrow copy for when it is turned: 0.6 MB with the picture, taken when
 * a cover flow is drawn and given back when it goes or the screen turns off. */
_Static_assert(FLOW_COVER == LIB_ART_LARGE && FLOW_W == UI_W, "the cover flow's sizes are the library's and the screen's");
#define DUR_FLOW 220            /* ms: from one album to the next */
struct flow_mem *g_flow;

/* Settings > Interface > Cover flow (display.album_flow): 1 every list of
 * albums; 2 only an artist's (an album artist's, an artist's by their credits,
 * a composer's), Albums and the rest staying lists. */
int flow_on(const level_t *l)
{
    if (!S.lib || !is_album_list(l->kind) || l->items.n <= 0 || S.moving) return 0;
    int v = settings_get_int("display.album_flow", UI_ALBUM_FLOW_DEFAULT);
    if (v == 2) return l->kind == L_ARTIST_ALBUMS || l->kind == L_CREDIT_ALBUMS || l->kind == L_COMPOSER_ALBUMS;
    return v == 1;
}

/* A cover flow of albums in the order of their names: the letters show along
 * its foot (a list no longer than what shows at once has no use for them) */
int flow_lettered(const level_t *l)
{
    return (l->kind == L_ALBUMS || l->kind == L_GENRE_ALBUMS || l->kind == L_YEAR_ALBUMS) && l->items.n > FLOW_N;
}

static void flow_anim_cb(void *var, int32_t v);

void flow_free(void)
{
    if (S.flow) {
        lv_anim_delete(S.flow_img, flow_anim_cb);
        show(S.flow, 0);
    }
    if (S.flow_more) { lv_timer_delete(S.flow_more); S.flow_more = NULL; }
    S.flow_shift = 0;
    S.flow_sel = -1;
    S.flow_ids = NULL;
    S.flow_named = -1;
    if (!g_flow) return;
    lv_image_cache_drop(&S.flow_dsc);
    S.flow_dsc.data = NULL;
    free(g_flow);
    g_flow = NULL;
}

static int g_flow_paints;                     /* (tests: how many times the picture was drawn) */
int ui_test_flow_paints(void) { return g_flow_paints; }
void ui_test_cover_changed(int64_t album) { cover_changed(album); }

int ui_test_flow_cover(int64_t album)
{
    for (int k = 0; g_flow && k < FLOW_HELD; k++)
        if (g_flow->e[k].used && g_flow->e[k].id == album) return g_flow->e[k].has;
    return -1;
}

/* An album's cover from those held; read from the card if it isn't and *budget
 * allows (NULL then: its place shows a plain tile until it is) */
static struct flow_ent *flow_cover(int64_t id, int *budget)
{
    struct flow_ent *old = &g_flow->e[0];
    for (int k = 0; k < FLOW_HELD; k++) {
        struct flow_ent *e = &g_flow->e[k];
        if (e->used && e->id == id) { e->used = ++g_flow->tick; return e; }
        if (e->used < old->used) old = e;
    }
    if (*budget <= 0) return NULL;
    (*budget)--;
    long t0 = g_flow->timed ? (long)clock_us() : 0;
    old->id = id;
    old->used = ++g_flow->tick;
    old->has = library_art(S.lib, id, LIB_ART_LARGE, old->full) == 0;
    if (old->has) flow_narrow(old->full, old->narrow);
    if (g_flow->timed) {
        g_flow->reads++;
        g_flow->read_us += (long)clock_us() - t0;
        ui_took("a cover read", (long)clock_us() - t0);
    }
    return old;
}

/* The tile for an album with no cover: a record (its rim, its label's ring,
 * its hole) on the theme's surface colour. Drawn again when the theme changes. */
static void flow_none(void)
{
    const theme_t *t = T();
    uint16_t ground = rgb565_of(t->surface), line = rgb565_of(theme_fit(t->text_muted, t->surface, 2.0));
    const int c = FLOW_COVER / 2;
    for (int y = 0; y < FLOW_COVER; y++)
        for (int x = 0; x < FLOW_COVER; x++) {
            int d2 = (2 * x + 1 - 2 * c) * (2 * x + 1 - 2 * c) + (2 * y + 1 - 2 * c) * (2 * y + 1 - 2 * c);   /* (twice the distance, squared) */
            int on = (d2 >= 4 * 40 * 40 && d2 <= 4 * 43 * 43) || (d2 >= 4 * 14 * 14 && d2 <= 4 * 16 * 16) || d2 <= 4 * 4 * 4;
            g_flow->none_full[y * FLOW_COVER + x] = on ? line : ground;
        }
    flow_narrow(g_flow->none_full, g_flow->none_narrow);
    g_flow->none_theme = S.theme_gen;
}

static void flow_more_cb(lv_timer_t *t);

/* The picture, for the list's selection and the slide as it is now. A cover
 * not held yet is read here, `budget` of them at most (37 KB from the card
 * each, 2 to 16 ms on the H2): one for a key's own picture and for a frame of
 * a slide (a turn of the wheel, or a frame, mustn't wait for seven); three a
 * time once the wheel is still (flow_more_cb), until all are there. */
static void flow_paint(const level_t *l, int budget)
{
    if (!g_flow) return;
    flow_cover_t cov[FLOW_N];
    int missing = 0;
    long t0 = g_flow->timed ? (long)clock_us() : 0;
    if (g_flow->none_theme != S.theme_gen) flow_none();
    /* (the middle one first, then outwards: what is read first is what shows most) */
    static const int ORDER[FLOW_N] = {4, 3, 5, 2, 6, 1, 7, 0, 8};
    for (int o = 0; o < FLOW_N; o++) {
        int k = ORDER[o], i = l->sel + k - FLOW_REACH;
        cov[k] = (flow_cover_t){0, NULL, NULL};
        if (i < 0 || i >= l->items.n) continue;
        cov[k].there = 1;
        struct flow_ent *e = flow_cover(l->items.ids[i], &budget);
        if (!e) { missing++; continue; }
        if (e->has) { cov[k].full = e->full; cov[k].narrow = e->narrow; }
        else { cov[k].full = g_flow->none_full; cov[k].narrow = g_flow->none_narrow; }
    }
    const theme_t *t = T();
    int shift = S.flow_shift;
    if (t->motion_stepped) shift = shift / 64 * 64;         /* (a pixel theme's moves are steps) */
    flow_draw(g_flow->px, cov, shift, rgb565_of(t->bg), rgb565_of(t->surface), t->corner == THEME_CORNER_ROUND);
    g_flow_paints++;
    lv_image_cache_drop(&S.flow_dsc);
    lv_obj_invalidate(S.flow_img);
    if (g_flow->timed) {
        long us = (long)clock_us() - t0;
        g_flow->frames++;
        g_flow->paint_us += us;
        if (us > g_flow->paint_max) g_flow->paint_max = us;
    }
    if (missing && !S.flow_shift && !S.flow_more) {
        S.flow_more = lv_timer_create(flow_more_cb, 30, NULL);
        lv_timer_set_repeat_count(S.flow_more, 1);
    }
}

static void flow_more_cb(lv_timer_t *t)
{
    (void)t;
    S.flow_more = NULL;                         /* (a timer that has run its count deletes itself) */
    level_t *l = &S.stack[S.depth - 1];
    if (g_flow && !S.asleep && !S.now_playing_view && flow_on(l) && l->items.ids == S.flow_ids) flow_paint(l, 3);
}

/* Covers were made or changed while the cover flow holds some (a scan's cover
 * pass in the background, Find cover): they are read again, all of them or
 * only the albums held as having none, and the picture is drawn again. (An
 * album whose cover had come went on showing the record until the flow was
 * left and opened again: only the lists' thumbnails were forgotten.) */
void flow_forget(int all)
{
    if (!g_flow) return;
    for (int k = 0; k < FLOW_HELD; k++)
        if (all || !g_flow->e[k].has) g_flow->e[k].used = 0;
    level_t *l = &S.stack[S.depth - 1];
    /* (at rest: a slide's next frame reads them anyway) */
    if (!S.asleep && !S.now_playing_view && !S.flow_shift && flow_on(l) && l->items.ids == S.flow_ids) flow_paint(l, 1);
}

static void flow_anim_cb(void *var, int32_t v)
{
    (void)var;
    level_t *l = &S.stack[S.depth - 1];
    S.flow_shift = (int)v;
    if (g_flow && g_flow->timed) {
        long now = (long)clock_us();
        if (g_flow->frame_at && now - g_flow->frame_at > 80000)
            fprintf(stderr, "flow: %ld ms between two frames; the longest thing meanwhile: %s, %ld ms\n",
                    (now - g_flow->frame_at) / 1000, g_flow->took_what ? g_flow->took_what : "nothing timed", g_flow->took_us / 1000);
        g_flow->frame_at = now;
        g_flow->took_what = NULL;
        g_flow->took_us = 0;
    }
    if (g_flow && flow_on(l) && l->items.ids == S.flow_ids) flow_paint(l, 1);
    if (g_flow && g_flow->timed && v == 0 && g_flow->frames) {       /* the slide's end */
        long ms = (long)clock_us() / 1000 - g_flow->began_ms;
        fprintf(stderr, "flow: a slide of %ld ms in %d frames; drawing %ld us a frame, %ld at most; %d covers read, %ld us each\n",
                ms, g_flow->frames, g_flow->paint_us / g_flow->frames, g_flow->paint_max, g_flow->reads,
                g_flow->reads ? g_flow->read_us / g_flow->reads : 0);
    }
}

/* The top level as a cover flow: 1 if it is one (and drawn), 0 for the list. */
int render_flow(render_mode_t mode)
{
    level_t *l = &S.stack[S.depth - 1];
    if (!flow_on(l)) { flow_free(); return 0; }
    if (!g_flow) {
        if (!(g_flow = calloc(1, sizeof *g_flow))) return 0;      /* (no memory for it: the list) */
        image_dsc(&S.flow_dsc, LV_COLOR_FORMAT_RGB565, FLOW_W, FLOW_H, g_flow->px, sizeof g_flow->px);
        lv_image_set_src(S.flow_img, &S.flow_dsc);
        S.flow_sel = -1;
        g_flow->none_theme = -1;
        g_flow->timed = access("/tmp/fathom-flow", F_OK) == 0;
        if (g_flow->timed) fprintf(stderr, "flow: %zu bytes held while it shows\n", sizeof *g_flow);
    }
    int n = l->items.n;
    if (l->sel < 0) l->sel = 0;
    if (l->sel >= n) l->sel = n - 1;
    char head[136];
    level_head(l, head, sizeof head);
    hdr_title(head);
    S.last_depth = S.depth;
    S.last_kind = l->kind;
    S.last_parent = l->parent;
    S.last_top = l->top;

    /* the same list as last drawn, one album on: the row slides there. Anything
     * else (another list, a jump, the library or the theme changed): at rest. */
    int same = S.flow_ids == l->items.ids && S.flow_gen == S.lib_gen && S.flow_sel >= 0;
    if (S.flow_gen != S.lib_gen || S.flow_theme != S.theme_gen)
        for (int k = 0; k < FLOW_HELD; k++) g_flow->e[k].used = 0;          /* (covers may have changed: read again) */
    int by = same ? l->sel - S.flow_sel : 0;
    int changed = !same || by || S.flow_theme != S.theme_gen || !lv_obj_is_visible(S.flow);
    if (same && (by == 1 || by == -1) && mode == R_ANIMATE) {
        if (g_flow->timed) {
            g_flow->frames = g_flow->reads = 0;
            g_flow->paint_us = g_flow->paint_max = g_flow->read_us = 0;
            g_flow->began_ms = (long)clock_us() / 1000;
            if (!lv_anim_get(S.flow_img, flow_anim_cb)) g_flow->frame_at = 0;   /* (a new slide: no frame before its first) */
        }
        /* (a slide under way: on from where it is, up to a place and a half
         * away. Held to one place, a turn made before the last slide was
         * over threw the rest of it away: the row jumped.) */
        int from = S.flow_shift + by * FLOW_STEP;
        if (from > FLOW_SHIFT_MAX) from = FLOW_SHIFT_MAX;
        if (from < -FLOW_SHIFT_MAX) from = -FLOW_SHIFT_MAX;
        S.flow_shift = from;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, S.flow_img);
        lv_anim_set_exec_cb(&a, flow_anim_cb);
        lv_anim_set_values(&a, from, 0);
        lv_anim_set_duration(&a, DUR_FLOW);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);                              /* (takes the place of one already running on it) */
        changed = 2;                                    /* (its first frame is drawn as it starts: not again below) */
    } else if (changed) {
        lv_anim_delete(S.flow_img, flow_anim_cb);
        S.flow_shift = 0;
    }
    S.flow_ids = l->items.ids;
    S.flow_sel = l->sel;
    S.flow_gen = S.lib_gen;
    S.flow_theme = S.theme_gen;
    show(S.flow, 1);
    lv_obj_move_foreground(S.flow);
    long tp0 = g_flow->timed ? (long)clock_us() : 0;
    if (changed == 1) flow_paint(l, 1);
    long tp1 = g_flow->timed ? (long)clock_us() : 0, ti1 = tp1, tl0 = tp1;

    /* its name, and who it is by; the one that's playing in the signal's colour */
    int64_t id = l->items.ids[l->sel];
    if (changed || id != S.flow_named) {
        lib_album_t al;
        memset(&al, 0, sizeof al);
        library_album_info(S.lib, id, &al);
        char line[300];
        if (al.artist[0] && al.year) snprintf(line, sizeof line, "%s \xC2\xB7 %d", al.artist, al.year);
        else if (al.year) snprintf(line, sizeof line, "%d", al.year);
        else snprintf(line, sizeof line, "%s", al.artist);
        set_text(S.flow_title, al.title[0] ? al.title : tr("Unknown album"));
        set_text(S.flow_by, line);
        S.flow_named = id;
        if (g_flow->timed) ti1 = (long)clock_us();
    }
    set_text_color(S.flow_title, C(S.now.active && S.now.track.album_id == id && !S.now.radio ? T()->signal : T()->text));
    /* where in the list: the letters, the album's lit (a list by name), or a line */
    if (g_flow->timed) tl0 = (long)clock_us();
    int az = flow_lettered(l), pill = az && T()->corner == THEME_CORNER_ROUND;
    show(S.flow_track, !az);
    show(S.flow_az_pill, pill);
    if (az) {
        int on = row_initial(l, l->sel), every = S.flow_az_every;
        uint32_t lit = pill ? T()->select_fg : T()->signal;
        for (int i = 0; i < 27; i++) {
            /* (every other one: the one that's on always, its neighbours making room for it) */
            int there = every == 1 || i == on || (i % 2 == 0 && abs(i - on) != 1);
            show(S.flow_az[i], there);
            if (i == on || i == S.flow_az_on) set_text_color(S.flow_az[i], C(i == on ? lit : T()->text_muted));
        }
        S.flow_az_on = on;
        /* (its letter's place is 11 wide in a label of 23: the pill, 15, about its middle) */
        int px = 8 + on * (UI_W - 16) / 27 - 6 + ((UI_W - 16) / 27 + 12) / 2 - ((UI_W - 16) / 27 + 4) / 2;
        if (pill && lv_obj_get_style_x(S.flow_az_pill, 0) != px) lv_obj_set_x(S.flow_az_pill, px);
    } else {
        for (int i = 0; i < 27; i++) show(S.flow_az[i], 0);
        int tw = UI_W - 24, w = n > 1 ? tw / n : tw;
        if (w < 16) w = 16;
        int x = n > 1 ? (int)((long)(tw - w) * l->sel / (n - 1)) : 0;
        if (lv_obj_get_style_width(S.flow_thumb, 0) != w) lv_obj_set_width(S.flow_thumb, w);
        if (lv_obj_get_style_x(S.flow_thumb, 0) != x) lv_obj_set_x(S.flow_thumb, x);
    }
    if (g_flow->timed && changed)
        fprintf(stderr, "flow: drawn for a key: the player and the header %ld us, the picture %ld us, the album's name %ld us, its letter %ld us\n",
                g_render_head_us, tp1 - tp0, ti1 - tp1, (long)clock_us() - tl0);
    return 1;
}
