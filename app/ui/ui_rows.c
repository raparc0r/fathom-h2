/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The lists' rows: two sets kept, the other made ahead, each row filled, rows moved with what they show. */
#include "ui/ui_internal.h"

/* ---------- two sets of rows kept ----------
 * A theme with a Home of its own (Hifi system, Nocturne, Shell, Side B) or a list's
 * own layout has rows of another shape there: every move between Home and a list made
 * every row again (35-150 ms on the H2 in a cassette theme, 2026-12-01). The set made last for
 * the other layout is kept, hidden (its rows' box and selection, every per-slot object
 * and value): going back to it shows it again. Two at most (~100 KB of objects); a
 * theme applied makes them afresh. */
#define RS_FIELDS(X) SLOT_FIELDS(X) X(cov_dsc) X(pill_notch) X(pill_cursor) X(pill_edge) X(pill_img) X(rows_box) X(pill)
struct row_set {
    const layout_t *look;     /* made for (NULL: none) */
    int theme_gen;
    int slots;
#define RS_FIELD(f) __typeof__(S.f) f;
    RS_FIELDS(RS_FIELD)
#undef RS_FIELD
};
static struct row_set g_kept;                    /* the other set, hidden */
static const layout_t *g_rows_look;              /* the set shown: made for */
static int g_rows_gen;
static int g_rows_slots;
int g_rows_reused;                        /* (tests: sets shown again, not made) */
int ui_test_rows_reused(void) { return g_rows_reused; }
static int g_rows_made;                          /* (tests: sets made) */
int ui_test_rows_made(void) { return g_rows_made; }

static void row_set_save(struct row_set *rs)
{
#define RS_SAVE(f) memcpy(&rs->f, &S.f, sizeof S.f);
    RS_FIELDS(RS_SAVE)
#undef RS_SAVE
    rs->look = g_rows_look;
    rs->theme_gen = g_rows_gen;
    rs->slots = g_rows_slots;
}

static void row_set_load(const struct row_set *rs)
{
#define RS_LOAD(f) memcpy(&S.f, &rs->f, sizeof S.f);
    RS_FIELDS(RS_LOAD)
#undef RS_LOAD
    g_rows_look = rs->look;
    g_rows_gen = rs->theme_gen;
    g_rows_slots = rs->slots;
}

static void row_set_drop(struct row_set *rs)
{
    if (rs->rows_box) lv_obj_delete(rs->rows_box);
    if (rs->pill) lv_obj_delete(rs->pill);
    memset(rs, 0, sizeof *rs);
}

/* What every set needs when it is shown: the list's colour or picture, the fonts, the
 * selection's place and style, the window, the rows' place (rows_build's end) */
static void rows_set_shown(void);

void rows_build(void)
{
    stop_list_anims();
    words_forget();                              /* (other objects in the slots now) */
    covers_free();                              /* (their pictures are the old rows') */
    if (g_kept.theme_gen != S.theme_gen) row_set_drop(&g_kept);   /* (another theme's) */
    int keep_current = g_rows_look && g_rows_look != g_look && g_rows_gen == S.theme_gen && S.rows_box;
    if (g_kept.look == g_look && g_kept.slots == SLOTS && keep_current) {
        /* the set made for this layout before: shown again, the one shown kept */
        struct row_set cur;
        row_set_save(&cur);
        int at = lv_obj_get_index(cur.pill);
        row_set_load(&g_kept);
        g_kept = cur;
        show(g_kept.rows_box, 0);
        show(g_kept.pill, 0);
        show(S.rows_box, 1);
        show(S.pill, 1);
        lv_obj_move_to_index(S.pill, at);       /* (the selection behind the rows, where the other was) */
        g_rows_reused++;
        rows_set_shown();
        return;
    }
    if (keep_current) {                          /* the set shown kept for later, a new one made */
        row_set_drop(&g_kept);
        row_set_save(&g_kept);
        int at = lv_obj_get_index(S.pill);
        show(S.rows_box, 0);
        show(S.pill, 0);
        S.pill = box(S.list, ROW_MARGIN, 0, ROW_W, ROW_H);
        lv_obj_move_to_index(S.pill, at);
        S.rows_box = box(S.rows_win, 0, -ROW_PITCH, UI_W, SLOTS * ROW_PITCH);
        memset(S.pill_notch, 0, sizeof S.pill_notch);
        S.pill_cursor = S.pill_edge = S.pill_img = NULL;
    } else {
        lv_obj_clean(S.pill);
        lv_obj_clean(S.rows_box);
    }
    /* (gone: a slot past this list's rows has none, and no pointer outlives its object) */
#define RS_CLEAR(f) memset(&S.f, 0, sizeof S.f);
    SLOT_OBJS(RS_CLEAR)
#undef RS_CLEAR
    rows_fonts_bg();
    /* the selection as a picture, in the pill's place */
    const lv_image_dsc_t *sel = lay_picture(g_look, g_look->list.sel_image);
    S.pill_img = NULL;
    if (sel) {
        S.pill_img = lv_image_create(S.pill);
        lv_obj_remove_flag(S.pill_img, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(S.pill_img, sel);
        lv_obj_set_pos(S.pill_img, 0, 0);
    }
    int pw = ROW_W;
    lv_obj_set_pos(S.pill, ROW_MARGIN, lv_obj_get_style_y(S.pill, 0));
    lv_obj_set_size(S.pill, pw, ROW_H);
    S.pill_notch[0] = box(S.pill, 0, 0, STEP, STEP);
    S.pill_notch[1] = box(S.pill, pw - STEP, 0, STEP, STEP);
    S.pill_notch[2] = box(S.pill, 0, ROW_H - STEP, STEP, STEP);
    S.pill_notch[3] = box(S.pill, pw - STEP, ROW_H - STEP, STEP, STEP);
    S.pill_cursor = label(S.pill);
    lv_label_set_text(S.pill_cursor, LV_SYMBOL_PLAY);
    lv_obj_align(S.pill_cursor, LV_ALIGN_LEFT_MID, 8, 0);
    S.pill_edge = box(S.pill, 0, 0, 1, ROW_H);
    show(S.pill_edge, 0);

    lv_obj_set_size(S.rows_box, UI_W, SLOTS * ROW_PITCH);
    for (int j = 0; j < SLOTS; j++) {
        /* the layout's boxes and pictures, in the row's cell and under what the row says */
        for (int k = 0; k < g_look->n && k < LAYOUT_MAX_DECOR; k++) {
            const layout_elem_t *e = &g_look->el[k];
            lv_obj_t *o = lay_deco_make(S.rows_box, g_look, e, UI_W, ROW_PITCH, j * ROW_PITCH, &S.deco_file[j][k]);
            if (off_when_selected(e)) {
                lv_obj_add_event_cb(o, deco_draw_cb, LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS, NULL);
                lv_obj_add_event_cb(o, deco_cover_cb, LV_EVENT_COVER_CHECK, NULL);
            }
            show(o, 0);
            S.row_deco[j][k] = o;
        }
        lv_obj_t *row = box(S.rows_box, ROW_MARGIN, j * ROW_PITCH, pw, ROW_H);
        S.row[j] = row;
        S.row_medge[j] = box(row, 0, 0, 1, ROW_H);
        show(S.row_medge[j], 0);
        S.row_dot[j] = box(row, 10, (ROW_H - 8) / 2, 8, 8);
        S.row_mimg[j] = lv_image_create(row);
        lv_obj_remove_flag(S.row_mimg[j], LV_OBJ_FLAG_CLICKABLE);
        show(S.row_mimg[j], 0);
        /* (the three bars on one foot, the tallest's middle the row's: centred in it; they sat
         * 3 px low, on the text's baseline: the owner's ask) */
        S.row_eq[j][0] = box(row, 10, ROW_Y0 + 19, 3, 6);
        S.row_eq[j][1] = box(row, 14, ROW_Y0 + 13, 3, 12);
        S.row_eq[j][2] = box(row, 18, ROW_Y0 + 17, 3, 8);
        S.row_icon[j] = lv_label_create(row);
        lv_label_set_text(S.row_icon[j], "");   /* not LVGL's "Text": the icon font has only icons */
        lv_obj_remove_flag(S.row_icon[j], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_width(S.row_icon[j], ICON_W);
        lv_obj_set_style_text_align(S.row_icon[j], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(S.row_icon[j], LV_ALIGN_LEFT_MID, 10, 0);
        show(S.row_icon[j], 0);
        int sh = ROW_H >= SWATCH_H + 4 ? SWATCH_H : ROW_H - 4;   /* (lower in a layout's low rows) */
        S.row_sw[j] = box(row, 10, (ROW_H - sh) / 2, SWATCH_W, sh);
        lv_obj_set_style_border_width(S.row_sw[j], 1, 0);
        lv_obj_set_style_border_opa(S.row_sw[j], LV_OPA_50, 0);
        S.row_sw_part[j][0] = box(S.row_sw[j], 3, sh * 3 / 20, SWATCH_W - 8, sh * 7 / 20 > 2 ? sh * 7 / 20 : 2);       /* the selection bar */
        S.row_sw_part[j][1] = box(S.row_sw[j], 3, sh - sh * 8 / 20, 14, sh * 3 / 20 > 1 ? sh * 3 / 20 : 1);     /* a line of text */
        S.row_sw_part[j][2] = box(S.row_sw[j], 20, sh - sh * 8 / 20, SWATCH_W - 25, sh * 3 / 20 > 1 ? sh * 3 / 20 : 1);   /* the accent */
        show(S.row_sw[j], 0);
        S.row_cov[j] = lv_image_create(row);
        lv_obj_remove_flag(S.row_cov[j], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(S.row_cov[j], 10, (ROW_H - cov_px()) / 2);
        image_dsc(&S.cov_dsc[j], LV_COLOR_FORMAT_RGB565, LIB_ART_SMALL, LIB_ART_SMALL, NULL, 0);   /* (its pixels: when a cover is shown) */
        S.cov_id[j] = -1;
        show(S.row_cov[j], 0);
        S.row_picon[j] = lv_image_create(row);
        lv_obj_remove_flag(S.row_picon[j], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(S.row_picon[j], LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_set_style_image_recolor_opa(S.row_picon[j], LV_OPA_COVER, 0);
        show(S.row_picon[j], 0);
        S.row_mark[j] = lv_image_create(row);
        lv_obj_remove_flag(S.row_mark[j], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(S.row_mark[j], 0, (ROW_H - MARK_PX) / 2);
        lv_obj_set_style_image_recolor_opa(S.row_mark[j], LV_OPA_COVER, 0);
        show(S.row_mark[j], 0);
        S.row_lbl[j] = label(row);
        lv_obj_align(S.row_lbl[j], LV_ALIGN_LEFT_MID, 10, 0);
        S.row_meta[j] = label(row);
        lv_obj_set_width(S.row_meta[j], LV_SIZE_CONTENT);
        lv_obj_align(S.row_meta[j], LV_ALIGN_RIGHT_MID, -10, 0);
        S.row_line[j] = box(row, 10, 0, 10, ROW_H);   /* (cuts what it holds at its edges) */
        lv_obj_set_user_data(S.row_line[j], (void *)(intptr_t)j);
        S.row_lt[j] = label(S.row_line[j]);
        S.row_la[j] = label(S.row_line[j]);
        show(S.row_line[j], 0);
        S.row_wheel[j] = box(row, 0, 0, WHEEL_W, ROW_H);
        lv_obj_set_flex_flow(S.row_wheel[j], LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(S.row_wheel[j], LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(S.row_wheel[j], 2, 0);
        /* ([list] text_right: clear of it too; never past the row's edge: -9 and -10 put it 1 and 2 px over) */
        lv_obj_align(S.row_wheel[j], LV_ALIGN_RIGHT_MID, g_look->list.text_right > -8 ? -8 - g_look->list.text_right : 0, 0);
        for (int w = 0; w < 3; w++) {
            S.row_ch[j][w] = lv_label_create(S.row_wheel[j]);
            lv_obj_set_style_text_align(S.row_ch[j][w], LV_TEXT_ALIGN_CENTER, 0);
        }
        show(S.row_wheel[j], 0);
        if (g_look->list.number) {                 /* the row's number, right-aligned in a column of its own */
            S.row_num[j] = label(row);
            lv_label_set_long_mode(S.row_num[j], LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(S.row_num[j], LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_align(S.row_num[j], LV_ALIGN_LEFT_MID, 10, 0);
            show(S.row_num[j], 0);
        }
    }
    for (int r = 0; r < SLOTS; r++) marquee_calm(S.row_lbl[r]);
    g_rows_made++;
    g_rows_look = g_look;
    g_rows_gen = S.theme_gen;
    g_rows_slots = SLOTS;
    rows_set_shown();
}

/* ---------- the other set made ahead ----------
 * The first move from Home to a list (or back) in such a theme still made its
 * set: ~200 ms on the H2 (a cassette theme), the first time after a start or a theme. Once
 * nothing has been pressed for ROWS_AHEAD_MS, the set for the other layout (the
 * lists' from Home, Home's from a list) is made and kept hidden: made as a move
 * there would, then the shown one shown again, all between two frames. */
#define ROWS_AHEAD_MS 1500
static lv_timer_t *g_rows_ahead;
uint32_t g_last_key_ms;          /* (any key: ui_key) */
static int g_rows_made_ahead;           /* (tests) */
int ui_test_rows_made_ahead(void) { return g_rows_made_ahead; }
static int g_rows_ahead_slept;          /* the screen went off before they were made: made once it's back */

static void rows_ahead_fire(lv_timer_t *t)
{
    if (S.asleep) {                       /* (not every 500 ms while the screen is off) */
        lv_timer_pause(t);
        g_rows_ahead_slept = 1;
        return;
    }
    if (lv_tick_elaps(g_last_key_ms) < ROWS_AHEAD_MS || S.tr != TR_NONE || S.depth < 1) return;
    lv_timer_pause(t);
    const layout_t *was = g_look;
    const layout_t *other = was == look_of(L_HOME) ? look_of(L_ALBUMS) : look_of(L_HOME);
    if (other == was || (g_kept.look == other && g_kept.theme_gen == S.theme_gen)) return;
    long t0 = capture_check() ? (long)clock_us() : 0;
    look_set(other);
    rows_build();                         /* (the shown set kept, one made for the other) */
    look_set(was);
    rows_build();                         /* (...and the shown one shown again: the new one kept) */
    render(R_SNAP);
    g_rows_made_ahead++;
    if (t0) fprintf(stderr, "rows: made ahead for another layout in %ld us\n", (long)clock_us() - t0);
}

/* (after a theme is applied: its Home and its lists have rows of their own shape) */
void rows_ahead_arm(void)
{
    if (look_of(L_HOME) == look_of(L_ALBUMS)) {
        if (g_rows_ahead) lv_timer_pause(g_rows_ahead);
        return;
    }
    if (!g_rows_ahead) g_rows_ahead = lv_timer_create(rows_ahead_fire, 500, NULL);
    if (g_rows_ahead) { lv_timer_reset(g_rows_ahead); lv_timer_resume(g_rows_ahead); }
}

/* The screen back on: the other set made ahead, if the screen went off before it was */
void rows_ahead_awake(void)
{
    if (!g_rows_ahead_slept) return;
    g_rows_ahead_slept = 0;
    rows_ahead_arm();
}

static void rows_set_shown(void)
{
    rows_fonts_bg();                             /* (a set shown again: its layout's; cheap) */
    lv_obj_set_pos(S.pill, ROW_MARGIN, 0);
    lv_obj_set_size(S.pill, ROW_W, ROW_H);
    S.colored_slot = -1;
    S.pill_y = S.pill_target = S.rows_off = 0;
    memset(&S.fill_sig, 0, sizeof S.fill_sig);
    rows_style();
    rows_win_place(S.stack[S.depth > 0 ? S.depth - 1 : 0].kind);
    rows_box_place();
    /* Laid out now, a line high each: a label cuts a long text with "..." only
     * if it has its height by the time the text is set (a label just made has
     * none yet, and wrapped the text onto two lines instead) */
    lv_obj_update_layout(S.rows_box);
}

/* ---------- album rows: title and artist on one line ----------
 * The title, then the album artist in the smaller muted font, on one
 * baseline, in a box that cuts them at the row's end ("..." on whichever
 * is cut; an artist with no room left goes). On the selected row, once the
 * marquee starts, the two scroll together as one line, as a long title does. */

#define LINE_GAP 8   /* between the title and the artist */

static int line_width(int j) { return lv_obj_get_style_width(S.row_line[j], 0) - lv_obj_get_style_pad_left(S.row_line[j], 0); }

/* A list layout's "detail = below": what follows a row's name on a line of
 * its own under it, in rows high enough for both lines */
int two_lines(void)
{
    return g_look->list.detail_below &&
           ROW_H >= lv_font_get_line_height(ROW_FONT) + lv_font_get_line_height(ROW_VFONT);
}

static void set_width_if(lv_obj_t *o, int w)
{
    if (lv_obj_get_style_width(o, 0) != w) lv_obj_set_width(o, w);
}

void set_x_if(lv_obj_t *o, int x)
{
    if (lv_obj_get_style_x(o, 0) != x) lv_obj_set_x(o, x);
}

/* Both at rest: as much as fits, from the start. */
static void line_layout(int j)
{
    int bw = line_width(j), tw = S.line_tw[j], aw = S.line_aw[j];
    int min_a = lv_font_get_line_height(ROW_VFONT) * 2;   /* less room than this: no artist */
    set_x_if(S.row_lt[j], 0);
    if (two_lines()) {                                       /* one under the other, each cut at the row's end */
        set_width_if(S.row_lt[j], tw < bw ? tw : bw);
        set_width_if(S.row_la[j], aw < bw ? aw : bw);
        show(S.row_la[j], aw > 0);
        set_x_if(S.row_la[j], 0);
        return;
    }
    if (tw + LINE_GAP + aw <= bw) {                          /* both in full */
        set_width_if(S.row_lt[j], tw);
        set_width_if(S.row_la[j], aw);
        show(S.row_la[j], aw > 0);
    } else if (tw + LINE_GAP + min_a > bw) {                 /* the title alone, cut */
        set_width_if(S.row_lt[j], tw < bw ? tw : bw);
        show(S.row_la[j], 0);
    } else {                                                 /* the title, the artist cut */
        set_width_if(S.row_lt[j], tw);
        set_width_if(S.row_la[j], bw - tw - LINE_GAP);
        show(S.row_la[j], 1);
    }
    set_x_if(S.row_la[j], tw + LINE_GAP);
}

/* A scroll in steps of 2 px, at the same speed (as LVGL's own label scroll,
 * patches/lvgl): each step is a whole frame sent to the panel */
static int32_t scroll_path(const lv_anim_t *a)
{
    if (a->act_time >= a->duration) return a->end_value;
    int32_t v = lv_anim_path_linear(a);
    return a->start_value + (v - a->start_value) / 2 * 2;
}

/* A one-line row's title and what follows it, placed for the title's font f: on one baseline (or
 * one under the other, "detail = below") in the row's middle, as rows_style does for the list's */
static void line_place(int j, const lv_font_t *f)
{
    int lt = lv_font_get_line_height(f), la = lv_font_get_line_height(ROW_VFONT);
    lv_obj_set_height(S.row_lt[j], lt);
    if (two_lines()) {
        int yt = (ROW_H - lt - la) / 2;
        lv_obj_set_y(S.row_lt[j], yt);
        lv_obj_set_y(S.row_la[j], yt + lt);
    } else {
        int yt = (ROW_H - lt) / 2, base = yt + lt - f->base_line;
        lv_obj_set_y(S.row_lt[j], yt);
        lv_obj_set_y(S.row_la[j], base - (la - ROW_VFONT->base_line));
    }
}

static int g_words_again;   /* row_sel_look's fill: the words its slot was filled with may do (slot_words) */

/* [selection] bold, size and indent: the selected row's name in its own font, its words moved right
 * (inside the room they have, so a name cut with "..." is cut sooner, not pushed past its
 * value); the others as the list has them. Changed only where they differ. */
void row_sel_look(int j, int sel)
{
    int pad = sel ? g_look->list.sel_indent : 0;
    const lv_font_t *f = sel && g_row_bfont ? g_row_bfont : ROW_FONT;
    int again = 0;
    /* (a row of one name: its room laid out again too, in the font it now draws: fill_slot keeps a
     * narrower room the name fitted, measured in the other font, and a bold name was cut in it) */
    if (lv_obj_get_style_pad_left(S.row_lbl[j], 0) != pad) { lv_obj_set_style_pad_left(S.row_lbl[j], pad, 0); again = 1; }
    if (lv_obj_get_style_text_font(S.row_lbl[j], 0) != f) { lv_obj_set_style_text_font(S.row_lbl[j], f, 0); again = 1; }
    if (lv_obj_get_style_pad_left(S.row_line[j], 0) != pad) { lv_obj_set_style_pad_left(S.row_line[j], pad, 0); again = 1; }
    if (lv_obj_get_style_text_font(S.row_lt[j], 0) != f) {
        lv_obj_set_style_text_font(S.row_lt[j], f, 0);
        line_place(j, f);                         /* (another size: placed again in the row) */
        again = 1;
    }
    if (again && S.slot_shown[j] && S.depth > 0) {
        /* (laid out again from the row's words: the label's own text may be cut short with "..."
         * already, and measured so it would shrink each time) */
        const level_t *l = &S.stack[S.depth - 1];
        int n = list_count(l);
        struct page_ctx c;
        page_ctx_of(l, n, &c);
        g_words_again = 1;                      /* (its words as the fill read them: no read again) */
        fill_slot(l, n, j, &c);
        g_words_again = 0;
    }
}

void line_scroll_cb(void *var, int32_t v)
{
    int j = (int)(intptr_t)lv_obj_get_user_data(var);
    lv_obj_set_x(S.row_lt[j], -v);
    lv_obj_set_x(S.row_la[j], S.line_tw[j] + LINE_GAP - v);
}

/* Its passes done: at rest, as before it scrolled (LVGL has taken the animation off its list) */
static void line_scroll_done(lv_anim_t *a)
{
    line_layout((int)(intptr_t)lv_obj_get_user_data(a->var));
}

/* The selected row's line scrolls (on) or rests (off). */
void line_scroll(int j, int on)
{
    int bw = line_width(j), all = S.line_tw[j] + LINE_GAP + S.line_aw[j];
    int running = lv_anim_get(S.row_line[j], line_scroll_cb) != NULL;
    if (on && S.line_aw[j] > 0 && all > bw && !two_lines()) {   /* (on two lines: cut, each) */
        if (running) return;
        set_width_if(S.row_lt[j], S.line_tw[j]);    /* in full: the box cuts them */
        set_width_if(S.row_la[j], S.line_aw[j]);
        show(S.row_la[j], 1);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, S.row_line[j]);
        lv_anim_set_exec_cb(&a, line_scroll_cb);
        lv_anim_set_path_cb(&a, scroll_path);
        lv_anim_set_values(&a, 0, all - bw);
        lv_anim_set_duration(&a, lv_anim_speed_clamped(40, 300, 10000));   /* (a label's own speed) */
        lv_anim_set_playback_duration(&a, a.duration);
        lv_anim_set_playback_delay(&a, MARQUEE_REST_MS);
        lv_anim_set_repeat_delay(&a, MARQUEE_REST_MS);
        lv_anim_set_repeat_count(&a, MARQUEE_PASSES);
        lv_anim_set_completed_cb(&a, line_scroll_done);
        lv_anim_start(&a);
        return;
    }
    if (running) lv_anim_delete(S.row_line[j], line_scroll_cb);
    line_layout(j);
}

/* How wide a row's text is, as last measured: measuring lays the text out
 * glyph by glyph, each glyph's kerning against the next looked up in the
 * font, and the rows asked it of every row at each turn of the wheel (an
 * album's title and artist, a row's value), though a step of the wheel moves
 * the rows by one and brings one new. The last TW_KEPT kept, by font and
 * text, the oldest going first. Only texts of characters below U+2000: a
 * language pack draws none of those (fonts.c), so what packs there are
 * changes nothing kept; the fonts' own go only when a theme is applied
 * (ui_theme_applied), when this is emptied (text_w_forget). */
#define TW_KEPT 32
static struct { const lv_font_t *font; int w, len; char s[124]; } g_tw[TW_KEPT];
static int g_tw_next;

void text_w_forget(void)
{
    memset(g_tw, 0, sizeof g_tw);
    g_tw_next = 0;
}

int text_w_kept(const char *s, const lv_font_t *font)
{
    size_t n = 0;
    for (; s[n]; n++)
        if ((unsigned char)s[n] >= 0xE2 || n + 1 >= sizeof g_tw[0].s) return text_w(s, font);   /* (U+2000 and up; too long) */
    for (int k = 0; k < TW_KEPT; k++)
        if (g_tw[k].font == font && g_tw[k].len == (int)n && !memcmp(g_tw[k].s, s, n)) return g_tw[k].w;
    int w = text_w(s, font);
    g_tw[g_tw_next].font = font;
    g_tw[g_tw_next].w = w;
    g_tw[g_tw_next].len = (int)n;
    memcpy(g_tw[g_tw_next].s, s, n);
    g_tw_next = (g_tw_next + 1) % TW_KEPT;
    return w;
}

/* The copy set_text() keeps: whether a label already says s. */
int text_is(lv_obj_t *l, const char *s)
{
    const char *had = lv_obj_get_user_data(l);
    return had && !strcmp(had, s);
}

/* A row's words (list_item), translated where they are the UI's own (translate: a
 * list of them, ui_text_list; Home's tiles). Only when there is a translation:
 * copying a string onto itself is undefined, and the H2's C library leaves it empty. */
void row_words(const level_t *l, int i, char *main, size_t mn, char *meta, size_t tn, int *playing, int translate)
{
    list_item(l, i, main, mn, meta, tn, playing);
    if (!translate) return;
    const char *tm = tr(main), *tt = tr(meta);
    if (tm != main) snprintf(main, mn, "%s", tm);
    if (tt != meta) snprintf(meta, tn, "%s", tt);
}

/* A row's picture, in the column after its number: Albums' (and with Covers in
 * lists, Songs') album cover, read into the slot's pixels when the row shows another
 * one (none: a plain square), or Podcasts' and Radio's show's or station's (thumbs).
 * *x moves past it. 1 if the row is one of theirs with no picture: an icon in its
 * place (slot_icon). */
static int slot_picture(const level_t *l, int i, int j, int thumbs, int cover, int *x)
{
    int64_t id = -1;
    if (thumbs) {
        id = thumb_key(l, i);
    } else if (cover) {
        int64_t tid = l->kind == L_QUEUE ? (S.player ? player_queue_at(S.player, i) : -1)   /* (the queue: the player's) */
                    : l->items.ids[i];
        id = is_album_list(l->kind) ? tid : tid >= 0 ? library_track_album(S.lib, tid) : -1;
    }
    int blank = thumbs;                        /* a row of theirs with no picture: an icon in its place, below */
    if (cover || (thumbs && id >= 0)) {
        /* the wheel spinning: a cover not read yet a plain square for now, asked of the reader */
        if (cover && g_spinning && id >= 0 && S.cov_id[j] != id && !cover_cached(id)) {
            if (S.cov_id[j] != COV_LATER_OF(id) && !slot_preview(j, id)) slot_cover_show(j, -1, NULL, 1);   /* (its preview, or a plain square) */
            S.cov_id[j] = COV_LATER_OF(id);
            rd_request(id);
            covers_later_arm();
        } else if (S.cov_id[j] != id) {
            slot_cover_show(j, id, cover_px(id), cover);
        }
        if (thumbs) blank = !S.cov_has[j];
    }
    show(S.row_cov[j], cover || (thumbs && !blank));
    if (cover || (thumbs && !blank)) {
        set_x_if(S.row_cov[j], *x);
        *x += S.cov_size + ICON_GAP;
    }
    return blank;
}

/* Settings > Interface > Theme: a little picture of each theme's colours; the theme
 * editor's Colours: each colour of the theme being made. *x moves past it. */
static void slot_swatch(const level_t *l, int i, int j, int *x)
{
    int swatch = (l->kind == L_THEMES && i < S.n_themes) || l->kind == L_THEME_COLOURS;
    show(S.row_sw[j], swatch);
    if (!swatch) return;
    if (l->kind == L_THEME_COLOURS) {          /* a colour of the theme being made */
        uint32_t c = the_get(i);
        fill(S.row_sw[j], c);
        set_border_color(S.row_sw[j], T()->text_muted);
        set_radius(S.row_sw[j], T()->corner == THEME_CORNER_ROUND ? 4 : 0);
        for (int q = 0; q < 3; q++) fill(S.row_sw_part[j][q], c);
    } else {                                   /* the theme's colours, in miniature */
        const theme_t *th = &S.themes[i];
        fill(S.row_sw[j], th->bg);
        set_border_color(S.row_sw[j], T()->text_muted);
        set_radius(S.row_sw[j], th->corner == THEME_CORNER_ROUND ? 4 : 0);
        fill(S.row_sw_part[j][0], th->select_bg);
        set_radius(S.row_sw_part[j][0], th->corner == THEME_CORNER_ROUND ? 2 : 0);
        fill(S.row_sw_part[j][1], th->text);
        fill(S.row_sw_part[j][2], th->signal);
    }
    set_x_if(S.row_sw[j], *x);
    *x += SWATCH_W + ICON_GAP;
}

int g_rows_full;   /* (tests: every row filled at every step, as before rows_move) */
int g_rows_moved;  /* (tests: how many fills moved the rows rather than filling them all) */
void ui_test_rows_full(int on) { g_rows_full = on; memset(&S.fill_sig, 0, sizeof S.fill_sig); words_forget(); }
int ui_test_rows_moved(void) { return g_rows_moved; }

/* Each slot's state, as text: what rows_move must carry with a row (tests compare
 * it with every row filled again) */
static const char *lbl_text(lv_obj_t *o)       /* (hidden: what it says doesn't show) */
{
    if (!o) return "-";
    for (lv_obj_t *p = o; p && p != S.rows_box; p = lv_obj_get_parent(p))
        if (lv_obj_has_flag(p, LV_OBJ_FLAG_HIDDEN)) return "~";
    return lv_label_get_text(o);
}
void ui_test_rows_dump(char *out, size_t cap)
{
    size_t k = 0;
    out[0] = '\0';
    for (int j = 0; j < SLOTS && k + 1 < cap; j++) {
        if (!S.slot_shown[j]) { k += (size_t)snprintf(out + k, cap - k, "%d:-\n", j); continue; }
        k += (size_t)snprintf(out + k, cap - k, "%d: y%d cov%lld/%d/%d play%d acc%d mark%d line%d/%d/%d [%s|%s|%s|%s] deco",
                              j, (int)lv_obj_get_style_y(S.row[j], 0), (long long)S.cov_id[j], S.cov_has[j],
                              lv_obj_has_flag(S.row_cov[j], LV_OBJ_FLAG_HIDDEN), S.slot_playing[j], S.slot_accent[j],
                              S.slot_mark[j], S.line_on[j], S.line_tw[j], S.line_aw[j], lbl_text(S.row_lbl[j]),
                              lbl_text(S.row_meta[j]), lbl_text(S.row_lt[j]), lbl_text(S.row_la[j]));
        for (int e = 0; e < g_look->n && e < LAYOUT_MAX_DECOR && k + 1 < cap; e++)
            k += (size_t)snprintf(out + k, cap - k, " %d@%d", S.deco_file[j][e],
                                  S.row_deco[j][e] ? (int)lv_obj_get_style_y(S.row_deco[j][e], 0) - j * ROW_PITCH : -1);
        if (k + 1 < cap) k += (size_t)snprintf(out + k, cap - k, " u%d\n", (int)(intptr_t)lv_obj_get_user_data(S.row_line[j]));
        if (k >= cap) k = cap - 1;
    }
}

/* The icon of the row on show that says `text`: *cp its glyph's code point and *ink whether
 * the icon font has a drawing for it (0, 0: none shown), *pic its picture (a pixel theme's;
 * NULL: none shown). 0: no such row (tests) */
int ui_test_row_icon(const char *text, uint32_t *cp, int *ink, const void **pic)
{
    for (int j = 0; j < SLOTS; j++) {
        if (!S.slot_shown[j] || strcmp(lbl_text(S.row_lbl[j]), text)) continue;
        *cp = 0;
        *ink = 0;
        *pic = NULL;
        if (S.row_icon[j] && strcmp(lbl_text(S.row_icon[j]), "~")) {
            const unsigned char *u = (const unsigned char *)lv_label_get_text(S.row_icon[j]);
            lv_font_glyph_dsc_t g;
            *cp = u[0] < 0x80 ? u[0] : u[0] < 0xe0 ? (uint32_t)(u[0] & 0x1f) << 6 | (u[1] & 0x3f)
                : u[0] < 0xf0 ? (uint32_t)(u[0] & 0x0f) << 12 | (uint32_t)(u[1] & 0x3f) << 6 | (u[2] & 0x3f)
                : (uint32_t)(u[0] & 0x07) << 18 | (uint32_t)(u[1] & 0x3f) << 12 | (uint32_t)(u[2] & 0x3f) << 6 | (u[3] & 0x3f);
            *ink = lv_font_get_glyph_dsc(lv_obj_get_style_text_font(S.row_icon[j], 0), &g, *cp, 0) && g.box_w > 0;
        }
        if (S.row_picon[j] && !lv_obj_has_flag(S.row_picon[j], LV_OBJ_FLAG_HIDDEN)) *pic = lv_image_get_src(S.row_picon[j]);
        return 1;
    }
    return 0;
}

int ui_test_row_opa(const char *text)
{
    for (int j = 0; j < SLOTS; j++)
        if (S.slot_shown[j] && !strcmp(lbl_text(S.row_lbl[j]), text)) return lv_obj_get_style_opa(S.row[j], 0);
    return -1;
}

int ui_test_row_ink(const char *text, uint32_t *rgb)
{
    for (int j = 0; j < SLOTS; j++) {
        if (!S.slot_shown[j]) continue;
        lv_obj_t *o = !strcmp(lbl_text(S.row_lbl[j]), text) ? S.row_lbl[j] : !strcmp(lbl_text(S.row_lt[j]), text) ? S.row_lt[j] : NULL;
        if (o) {
            *rgb = lv_color_to_u32(lv_obj_get_style_text_color(o, 0)) & 0xffffff;
            return 1;
        }
    }
    return 0;
}

void page_ctx_of(const level_t *l, int n, struct page_ctx *c)
{
    memset(c, 0, sizeof *c);
    if (arrow_page(l, n)) c->arrow_w = text_w(" \xE2\x80\xBA", ROW_VFONT);   /* the arrow's column on this page (0: none) */
    /* (the same for every row: asked of the settings once a draw, not once a row) */
    c->page_thumbs = thumbs_in(l->kind);
    c->page_covers = covers_in(l->kind);
    c->artists_on = album_artists_on();
    c->num_w = num_col(l, n);                      /* the rows' numbers' column (0: none) */
}

/* ---------- the words each slot was filled with ----------
 * [selection] bold (Side A, Side B, Nocturne, Hifi system): at each turn of the wheel the
 * row that leaves the pill and the one that comes under it change font and are laid out
 * again (row_sel_look), and that was a fill: each one's words read from the library again,
 * two reads a step. Their words as they were read are kept with their slot (turned with the
 * rows by rows_move) and taken again while the rows show the same fill of the same list
 * (fill_sig but for top and sel: what rows_move goes by to keep a row's words). */
static struct kept_words {
    int i, playing;                /* (i: -1, nothing kept) */
    size_t title_len;
    struct fill_sig sig;
    char main[256], meta[128];
} g_kw[SLOTS_MAX];
static unsigned char g_kw_of[SLOTS_MAX];          /* slot -> its entry in g_kw */
const struct fill_sig *g_words_sig;              /* the fill render_list is making (NULL: none) */
static unsigned g_words_kept_n;                  /* (tests: how many fills took kept words) */
unsigned ui_test_words_kept(void) { return g_words_kept_n; }

static int sig_same_rows(const struct fill_sig *a, const struct fill_sig *b)
{
    return a->l == b->l && a->kind == b->kind && a->parent == b->parent && a->parent2 == b->parent2 &&
           a->track == b->track && a->album == b->album && a->ids == b->ids && a->n == b->n &&
           a->active == b->active && a->moving == b->moving && a->theme_gen == b->theme_gen &&
           a->lib_gen == b->lib_gen;
}

void words_forget(void)
{
    for (int j = 0; j < SLOTS_MAX; j++) { g_kw_of[j] = (unsigned char)j; g_kw[j].i = -1; }
}

static void slot_words(const level_t *l, int i, int j, char *main, size_t mn, char *meta, size_t tn, int *playing)
{
    struct kept_words *k = &g_kw[g_kw_of[j]];
    if (g_words_again && k->i == i && library_backed(l->kind) && S.fill_sig.l == l &&
        sig_same_rows(&k->sig, &S.fill_sig)) {
        snprintf(main, mn, "%s", k->main);
        snprintf(meta, tn, "%s", k->meta);
        *playing = k->playing;
        g_row_title_len = k->title_len;
        g_words_kept_n++;
        return;
    }
    row_words(l, i, main, mn, meta, tn, playing, ui_text_list(l->kind));
    k->i = -1;
    /* (kept only from render_list's fills of the library's lists: their rows say only what the
     * library says, and the fill's sig is what they were read under) */
    if (!g_words_sig || !library_backed(l->kind) || strlen(main) >= sizeof k->main || strlen(meta) >= sizeof k->meta) return;
    memcpy(k->main, main, strlen(main) + 1);
    memcpy(k->meta, meta, strlen(meta) + 1);
    k->playing = *playing;
    k->title_len = g_row_title_len;
    k->sig = *g_words_sig;
    k->i = i;
}

/* Slot j's row: what row l->top + j - 1 of the list says, its picture, its marks */
void fill_slot(const level_t *l, int n, int j, const struct page_ctx *c)
{
    int arrow_w = c->arrow_w, page_thumbs = c->page_thumbs, page_covers = c->page_covers, artists_on = c->artists_on, num_w = c->num_w;
    int i = l->top + j - 1;
    int visible = i >= 0 && i < n;
    S.slot_playing[j] = 0;
    S.slot_accent[j] = visible && l->kind == L_HOME && (S.home[i] == H_UPDATE || S.home[i] == H_PACKS);
    S.slot_mark[j] = visible && l->kind == L_POD_SHOW && i < S.pod_ne && S.pod_on_card[i];
    S.slot_opens[j] = (unsigned char)(visible && row_opens_more(l, i));
    show(S.row[j], visible);
    S.slot_shown[j] = (unsigned char)visible;
    show(S.row_mark[j], 0);
    if (!visible) return;
    /* Home screen items: the item being moved stands out, the others dimmed */
    lv_opa_t opa = S.moving && l->kind == L_HOME_EDIT && i != l->sel ? LV_OPA_50 : LV_OPA_COVER;
    if (lv_obj_get_style_opa(S.row[j], 0) != opa) lv_obj_set_style_opa(S.row[j], opa, 0);
    char main[256], meta[128];
    int playing;
    long tw = g_scroll.on ? (long)clock_us() : 0;
    slot_words(l, i, j, main, sizeof main, meta, sizeof meta, &playing);
    size_t title_len = g_row_title_len;      /* (a song by one of several artists: its artist after the title) */
    if (title_len >= strlen(main) || strncmp(main + title_len, " \xC2\xB7 ", 4)) title_len = 0;
    if (tw) g_scroll.words_us += (long)clock_us() - tw;
    S.slot_playing[j] = playing;
    int opens = row_opens(l, i);
    if (opens) {                               /* "Studio Mint >", or the arrow alone */
        size_t k = strlen(meta);
        snprintf(meta + k, sizeof meta - k, "%s\xE2\x80\xBA", k ? " " : "");
    }
    int meta_in = arrow_w && !opens ? arrow_w : 0;   /* a value on a page with arrows: clear of their column */

    int x = S.text_x0;
    /* the row's number first, right-aligned in its column (an album's songs: the album's order) */
    if (S.row_num[j]) show(S.row_num[j], num_w > 0);
    if (num_w) {
        char nb[12];
        snprintf(nb, sizeof nb, "%d", i + 1);
        set_text(S.row_num[j], nb);
        set_pos_width(S.row_num[j], x, 0, num_w);
        x += num_w + NUM_GAP;
    }
    /* then its picture, its icon (or the playing mark), a theme's colours */
    int thumbs = page_thumbs && covers_take();                  /* Podcasts, Radio: the show's or station's picture in that column */
    int cover = !thumbs && page_covers && S.lib && covers_take();   /* Albums: the album's cover (none: a plain square) */
    long tp = g_scroll.on ? (long)clock_us() : 0;
    int blank = slot_picture(l, i, j, thumbs, cover, &x);
    if (tp) g_scroll.pics_us += (long)clock_us() - tp;
    slot_icon(l, i, j, playing, blank, &x);
    slot_swatch(l, i, j, &x);
    /* ([list] plain_left: a row with nothing before its words, in a list whose pictures stand at the row's edge) */
    if (x == S.text_x0 && g_look->list.plain_left != LAYOUT_TEXT_LEFT_STD) x = g_look->list.plain_left;

    int typing = is_typing_row(l, i), live = typing && typing_on(&S.stack[S.depth - 1]);
    show(S.row_wheel[j], live);
    if (typing && !live) {                     /* left for the results: what was typed, as it is */
        snprintf(main, sizeof main, "%s", S.entry);
        meta[0] = '\0';
    }
    if (live) {
        char wheel[3][WHEEL_CAP];
        entry_row(l->kind, main, sizeof main, wheel);
        for (int w = 0; w < 3; w++) {
            set_text(S.row_ch[j][w], wheel[w]);
            /* a letter in a fixed-width cell, so the row doesn't shift as the wheel turns */
            int word = strlen(wheel[1]) > 1;   /* Results, Done, space: alone, small */
            const lv_font_t *f = wheel_font(w == 1 && !word);
            if (lv_obj_get_style_text_font(S.row_ch[j][w], 0) != f) lv_obj_set_style_text_font(S.row_ch[j][w], f, 0);
            int cw = word ? (w == 1 ? LV_SIZE_CONTENT : 0) : lv_font_get_line_height(f) * 3 / 4;
            if (lv_obj_get_style_width(S.row_ch[j][w], 0) != cw) lv_obj_set_width(S.row_ch[j][w], cw);
        }
        meta[0] = '\0';
    }
    /* room for the meta: only what it takes. (A column 70 px wide was
     * kept on every row, whatever the meta: a name was cut short beside a
     * count of one digit, a setting's name beside "Off".) */
    int meta_w = 0;
    lv_point_t sz = {0, 0};
    if (S.slot_mark[j] && !typing && meta[0]) {   /* on the card: "⤓ · 40 min left" (it read as the download's time) */
        char was[sizeof meta];
        snprintf(was, sizeof was, "%s", meta);
        snprintf(meta, sizeof meta, "\xC2\xB7 %s", was);
    }
    if (meta[0] && !typing) {
        sz.x = text_w_kept(meta, ROW_VFONT);
        if (sz.x + 18 + meta_in > meta_w) meta_w = sz.x + 18 + meta_in;
    }
    int tr = g_look->list.text_right;          /* ([list] text_right: the row's words and value end that much sooner) */
    if (lv_obj_get_style_translate_x(S.row_meta[j], 0) != -meta_in - tr) lv_obj_set_style_translate_x(S.row_meta[j], -meta_in - tr, 0);
    if (S.slot_mark[j] && !typing) {          /* on the card: the mark, just before the meta */
        int mx = ROW_W - 10 - tr - (meta[0] ? sz.x + MARK_GAP : 0) - MARK_PX;
        if (lv_image_get_src(S.row_mark[j]) != on_card_mark()) lv_image_set_src(S.row_mark[j], on_card_mark());
        set_x_if(S.row_mark[j], mx);
        show(S.row_mark[j], 1);
        if (meta[0]) { if (sz.x + 18 + MARK_PX + MARK_GAP > meta_w) meta_w = sz.x + 18 + MARK_PX + MARK_GAP; }
        else meta_w = MARK_PX + 18;
    }
    if (meta_w) meta_w += tr;
    int line = !typing && library_backed(l->kind) && library_row_shows_artist(lview(l)) &&
               artists_on;
    /* Search: an album found is drawn as in Albums; a song has its artist
     * after its title the same way, and keeps its length at the right */
    char by[160] = "";
    const char *after = meta;                  /* what follows the title on the line */
    int keep_meta = 0;
    if (l->kind == L_SEARCH && i > 0 && !typing) {
        int64_t rid;
        int kind = search_kind(i - 1, &rid);
        lib_track_t st;
        if (kind == 1) line = meta[0] && artists_on;
        else if (kind == 2 && S.lib && rid >= 0 && library_track(S.lib, rid, &st) == 0 && st.artist[0]) {
            snprintf(by, sizeof by, "%s", st.artist);
            after = by;
            keep_meta = meta[0] != '\0';
            line = 1;
        }
    }
    /* a list of songs by several artists (a playlist, the queue, favourites ...): the
     * same, the artist after the title in the smaller size and the artist's colour */
    if (title_len && !typing) {
        snprintf(by, sizeof by, "%s", main + title_len + 4);
        main[title_len] = '\0';
        after = by;
        keep_meta = meta[0] != '\0';
        line = 1;
    }
    int is_artist = line;                      /* (an album's artist or a song's, so far: not Home's song, nor About's value) */
    /* Home: the song (station, episode) that's on after "Now playing" */
    if (l->kind == L_HOME && S.home[i] == H_NOWPLAYING && S.now.active && S.now.track.title[0]) {
        snprintf(by, sizeof by, "%s", S.now.track.title);
        after = by;
        line = 1;
    }
    /* About: a value that leaves the row's name no room (a wide font:
     * Pixel Pastel showed "Ve..." beside a version, "..." beside the
     * clock). The name in full and the value after it on one line, cut
     * at its end; the selected row scrolls, as an album's does. */
    if (!line && !typing && l->kind == L_ABOUT && meta[0] && !S.slot_mark[j]) {
        if (text_w_kept(main, ROW_FONT) > ROW_W - x - (meta_w ? meta_w : 10 + tr)) line = 1;
    }
    S.line_on[j] = line;
    S.la_artist[j] = is_artist;
    show(S.row_line[j], line);
    show(S.row_lbl[j], !line);
    show(S.row_meta[j], !line || keep_meta);
    if (line) {   /* an album: its title and artist on one line */
        int lw = ROW_W - x - (keep_meta ? meta_w : 10 + tr);
        int same = text_is(S.row_lt[j], main) && text_is(S.row_la[j], after) &&
                   lv_obj_get_style_x(S.row_line[j], 0) == x && lv_obj_get_style_width(S.row_line[j], 0) == lw;   /* (its box's, as set
                                             below: line_width is the room inside an indent, never lw with one) */
        if (keep_meta) set_text(S.row_meta[j], meta);
        if (!same || !lv_anim_get(S.row_line[j], line_scroll_cb)) {   /* (a scrolling one left to scroll) */
            S.line_tw[j] = text_w_kept(main, lv_obj_get_style_text_font(S.row_lt[j], 0));   /* (the selected row's may be bold) */
            S.line_aw[j] = after[0] ? text_w_kept(after, ROW_VFONT) : 0;
            set_pos_width(S.row_line[j], x, 0, lw);
            set_text(S.row_lt[j], main);
            set_text(S.row_la[j], after);
            lv_anim_delete(S.row_line[j], line_scroll_cb);
            line_layout(j);
        }
        return;
    }
    lv_anim_delete(S.row_line[j], line_scroll_cb);   /* (one that scrolled, now hidden) */
    /* The name's room: changed only where its text needs it. A label's width set
     * lays its text out at once and again when the screen is laid out (LVGL), as
     * well as for the text itself: every row of Songs, its room changing with the
     * width of its length, laid its title out three times at each turn of the
     * wheel. A text narrower than the room it has and the room it would have is
     * drawn the same in either (left-aligned, on one line), and keeps its room. */
    int lw = ROW_W - x - (typing ? WHEEL_W + 10 + tr : meta[0] ? meta_w : 10 + tr), had = lv_obj_get_style_width(S.row_lbl[j], 0);
    /* (measured as the label draws it: the selected row's may be bold, bigger or indented, [selection]) */
    if (had != lw && had > 0 &&
        text_w_kept(main, lv_obj_get_style_text_font(S.row_lbl[j], 0)) + lv_obj_get_style_pad_left(S.row_lbl[j], 0) < LV_MIN(had, lw))
        lw = had;
    set_pos_width(S.row_lbl[j], x, 0, lw);
    set_text(S.row_lbl[j], main);
    set_text(S.row_meta[j], meta);
}

/* ---------- rows moved with what they show ----------
 * A turn of the wheel that scrolls a list moves every row by one and brings
 * one new: the rows were all filled again (each one's words from the library,
 * its picture, its labels laid out), 25-34 ms a step on the H2 with 50,000
 * songs, more than a fast spin's 30 ms between steps (2026-11-30). Now the
 * rows still shown keep what they show: their objects change places (every
 * per-slot array turned by the same count, each row moved to its new place)
 * and only the slots that come in are filled. Only where nothing else about
 * the list changed (fill_sig the same but for top and sel), in the library's
 * lists, whose rows say only what the library says (their words, the playing
 * mark: fill_sig has the song and the library's generation). */
static void rot_slots(void *arr, size_t elem, int d)
{
    unsigned char tmp[SLOTS_MAX * sizeof(lv_obj_t *) * LAYOUT_MAX_DECOR];   /* (the largest: a slot's decorations) */
    unsigned char *a = arr;
    int n = SLOTS;
    for (int j = 0; j < n; j++) memcpy(tmp + (size_t)j * elem, a + (size_t)(((j + d) % n + n) % n) * elem, elem);
    memcpy(a, tmp, (size_t)n * elem);
}

int rows_move(int d)
{
    int n = SLOTS, ad = d < 0 ? -d : d;
    if (d == 0 || ad >= n) return 0;
#define FITS(f) _Static_assert(sizeof S.f[0] <= sizeof(lv_obj_t *) * LAYOUT_MAX_DECOR && \
                           sizeof S.f / sizeof S.f[0] == SLOTS_MAX, "rot_slots' room");
    SLOT_FIELDS(FITS)
#undef FITS
    /* the covers' pixels go with their rows (each image shows its own slot's: &S.cov_dsc[j], cov_slot(j)) */
    if (g_cov) {
        size_t sb = g_cov->slot_bytes;
        unsigned char *t = malloc((size_t)ad * sb);
        if (!t) return 0;
        if (d > 0) {                               /* up: slot j takes slot j + d's */
            memcpy(t, g_cov->slot, (size_t)ad * sb);
            memmove(g_cov->slot, g_cov->slot + (size_t)ad * sb, (size_t)(n - ad) * sb);
            memcpy(g_cov->slot + (size_t)(n - ad) * sb, t, (size_t)ad * sb);
        } else {
            memcpy(t, g_cov->slot + (size_t)(n - ad) * sb, (size_t)ad * sb);
            memmove(g_cov->slot + (size_t)ad * sb, g_cov->slot, (size_t)(n - ad) * sb);
            memcpy(g_cov->slot, t, (size_t)ad * sb);
        }
        free(t);
    }
#define ROT(f) rot_slots(S.f, sizeof S.f[0], d);
    SLOT_FIELDS(ROT)
#undef ROT
    rot_slots(g_kw_of, sizeof g_kw_of[0], d);      /* (the words each row was filled with go with it) */
    for (int j = 0; j < n; j++) {
        int from = ((j + d) % n + n) % n, dy = (j - from) * ROW_PITCH;
        lv_obj_set_y(S.row[j], j * ROW_PITCH);
        for (int k = 0; k < g_look->n && k < LAYOUT_MAX_DECOR; k++)
            if (S.row_deco[j][k]) lv_obj_set_y(S.row_deco[j][k], lv_obj_get_style_y(S.row_deco[j][k], 0) + dy);
        lv_obj_set_user_data(S.row_line[j], (void *)(intptr_t)j);   /* (line_scroll_cb's slot) */
        if (g_cov && S.row_cov[j]) {
            lv_image_cache_drop(&S.cov_dsc[j]);
            if (lv_image_get_src(S.row_cov[j]) != &S.cov_dsc[j] && S.cov_dsc[j].data) lv_image_set_src(S.row_cov[j], &S.cov_dsc[j]);
        }
    }
    return 1;
}

void fill_slots(const level_t *l, int n)
{
    struct page_ctx c;
    page_ctx_of(l, n, &c);
    for (int j = 0; j < SLOTS; j++) fill_slot(l, n, j, &c);
    S.colored_slot = -1;  /* force recolouring: contents changed */
}
