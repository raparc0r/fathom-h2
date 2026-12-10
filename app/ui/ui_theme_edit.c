/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The theme editor: its choices and colours, its preview over the list, and opening, saving and deleting a theme. */
#include "ui/ui_internal.h"

/* ---------- the theme editor's choices and its preview (Settings > Interface > Theme) ---------- */

/* Accents: the selection, progress, playing mark and icons in one colour */
const struct accent ACCENTS[] = {
    {"Mint", 158, 72}, {"Teal", 176, 60}, {"Sky", 199, 85}, {"Steel blue", 214, 41}, {"Blue", 217, 85},
    {"Indigo", 235, 70}, {"Violet", 262, 70}, {"Lavender", 270, 55}, {"Purple", 290, 65}, {"Plum", 305, 45},
    {"Pink", 330, 75}, {"Hot pink", 330, 100}, {"Red", 355, 80}, {"Tomato", 4, 100}, {"Coral", 14, 100},
    {"Orange", 28, 95}, {"Wheat", 39, 55}, {"Amber", 42, 95}, {"Lime", 84, 60}, {"Sea green", 120, 25},
    {"Emerald", 140, 60}, {"Grey", 210, 8},   /* (Grey last: the greys) */
};
#define N_ACCENTS ((int)(sizeof ACCENTS / sizeof ACCENTS[0]))

/* The colours as the editor names them (TC_*, at the top) */
static const struct { const char *name; size_t off; } THE_COL[TC_N] = {
    {"Background", offsetof(theme_t, bg)}, {"Panels", offsetof(theme_t, surface)},
    {"Text", offsetof(theme_t, text)}, {"Secondary text", offsetof(theme_t, text_muted)},
    {"Selection", offsetof(theme_t, select_bg)}, {"Text on selection", offsetof(theme_t, select_fg)},
    {"Progress, playing", offsetof(theme_t, signal)}, {"Icons", offsetof(theme_t, mode)},
    {"Format, output", offsetof(theme_t, info)}, {"Battery", offsetof(theme_t, battery)},
    {"Artist", offsetof(theme_t, artist)}, {"Album", offsetof(theme_t, album)},
    {"Format chip", offsetof(theme_t, chip_bg)}, {"Text on chip", offsetof(theme_t, chip_fg)},
    {"Warnings", offsetof(theme_t, warning)}, {"Errors", offsetof(theme_t, danger)},
};
/* theme_validate's rules: a colour on another, and the contrast it needs */
static const struct { int fg, bg; double min; } THE_PAIRS[] = {
    {TC_TEXT, TC_BG, 7}, {TC_MUTED, TC_BG, 4.5}, {TC_SELFG, TC_SELBG, 7}, {TC_TEXT, TC_SURFACE, 7},
    {TC_SIGNAL, TC_BG, 4.5}, {TC_INFO, TC_BG, 4.5}, {TC_MODE, TC_BG, 4.5}, {TC_BATTERY, TC_BG, 4.5},
    {TC_WARNING, TC_BG, 4.5}, {TC_DANGER, TC_BG, 4.5}, {TC_ARTIST, TC_BG, 4.5}, {TC_ALBUM, TC_BG, 4.5},
    {TC_CHIPFG, TC_CHIPBG, 4.5},
};
#define N_PAIRS ((int)(sizeof THE_PAIRS / sizeof THE_PAIRS[0]))

static const struct { const char *family, *name; } FONT_FAMILIES[] = {
    {"atkinson", "Atkinson"}, {"arkpixel", "Ark Pixel"}, {"galmuri", "Galmuri"}, {"vt323", "VT323"},
};
/* Text size Large: a step up from each family's sizes (Ark Pixel has only its own; Galmuri's
 * next crisp step, 3 and 4 screen pixels a font pixel) */
static const int SIZE_LARGE_ATKINSON[THEME_PX_N] = {16, 22, 20, 24, 17};
static const int SIZE_LARGE_VT323[THEME_PX_N] = {22, 28, 26, 32, 24};
static const int SIZE_LARGE_GALMURI[THEME_PX_N] = {24, 24, 24, 32, 24};

static uint32_t *the_col(theme_t *t, int r) { return (uint32_t *)((char *)t + THE_COL[r].off); }
uint32_t the_get(int r) { return *the_col(&S.the, r); }

static const int *the_large(const theme_t *t)
{
    if (t->font_file[0]) return NULL;
    return !strcmp(t->font, "atkinson") ? SIZE_LARGE_ATKINSON : !strcmp(t->font, "vt323") ? SIZE_LARGE_VT323
         : !strcmp(t->font, "galmuri") ? SIZE_LARGE_GALMURI : NULL;
}

/* 0: the family's own sizes, 1: Large, 2: the theme file's own */
static int the_size(const theme_t *t)
{
    int none = 1;
    for (int r = 0; r < THEME_PX_N; r++) none &= !t->font_px[r];
    if (none) return 0;
    const int *large = the_large(t);
    return large && !memcmp(large, t->font_px, sizeof t->font_px) ? 1 : 2;
}

/* Of the rules colour r is in (r = -1: all of them), the one that reads worst
 * for what it needs; -1 if none. Its contrast goes in *c. */
static int the_worst(int r, double *c)
{
    int w = -1;
    double worst = 1e9;
    for (int i = 0; i < N_PAIRS; i++) {
        if (r >= 0 && THE_PAIRS[i].fg != r && THE_PAIRS[i].bg != r) continue;
        double x = theme_contrast(the_get(THE_PAIRS[i].fg), the_get(THE_PAIRS[i].bg));
        if (x / THE_PAIRS[i].min < worst) { worst = x / THE_PAIRS[i].min; w = i; *c = x; }
    }
    return w;
}

/* "Text: bad contrast" for a rule that fails (r: as for the_worst), else "" */
static void the_problem(int r, char *out, size_t cap)
{
    double c = 0;
    int w = the_worst(r, &c);
    out[0] = '\0';
    if (w < 0 || c >= THE_PAIRS[w].min) return;
    snprintf(out, cap, "%s: %s", tr(THE_COL[THE_PAIRS[w].fg].name), tr("bad contrast"));
}

/* The editor's rows: the theme's choices, then Save (and Delete, for one on the card) */
int the_rows(void) { return S.the_file[0] ? TE_N : TE_N - 1; }

void the_row(int i, char *main, size_t mn, char *meta, size_t tn)
{
    const theme_t *t = &S.the;
    int ed = S.editing && S.stack[S.depth - 1].sel == i;
    char v[64] = "";
    static const char *const corner[] = {"Round", "Stepped", "Square"};
    switch (i) {
    case TE_NAME: snprintf(main, mn, "Name"); snprintf(meta, tn, "%s", t->name); return;
    case TE_BASE: snprintf(main, mn, "Dark or light"); snprintf(v, sizeof v, "%s", tr(t->dark ? "Dark" : "Light")); break;
    case TE_ACCENT:
        snprintf(main, mn, "Accent");
        snprintf(v, sizeof v, "%s", tr(S.the_acc >= 0 ? ACCENTS[S.the_acc].name : "Its own"));
        break;
    case TE_COLOURS: {
        char p[96];
        snprintf(main, mn, "Colours");
        the_problem(-1, p, sizeof p);
        if (p[0]) snprintf(v, sizeof v, "%s", tr("Bad contrast"));
        break;
    }
    case TE_FONT:
        snprintf(main, mn, "Font");
        snprintf(v, sizeof v, "%s", tr("Its own"));
        for (size_t f = 0; f < sizeof FONT_FAMILIES / sizeof FONT_FAMILIES[0]; f++)
            if (!t->font_file[0] && !strcmp(t->font, FONT_FAMILIES[f].family)) snprintf(v, sizeof v, "%s", FONT_FAMILIES[f].name);
        break;
    case TE_SIZE: {
        int z = the_size(t);
        snprintf(main, mn, "Text size");
        snprintf(v, sizeof v, "%s", tr(z == 0 ? "Normal" : z == 1 ? "Large" : "Its own"));
        break;
    }
    case TE_SELECTION: snprintf(main, mn, "Selection"); snprintf(v, sizeof v, "%s", tr(t->selection_bar ? "Bar" : "Pill")); break;
    case TE_CORNERS: snprintf(main, mn, "Corners"); snprintf(v, sizeof v, "%s", tr(corner[t->corner <= 2 ? t->corner : 0])); break;
    case TE_RADIUS: snprintf(main, mn, "Corner radius"); snprintf(v, sizeof v, "%d px", t->radius); break;
    case TE_PROGRESS: snprintf(main, mn, "Progress bar"); snprintf(v, sizeof v, "%s", tr(t->progress_segments ? "Segments" : "Bar")); break;
    case TE_PLAYING: snprintf(main, mn, "Playing mark"); snprintf(v, sizeof v, "%s", tr(t->playing_equalizer ? "Equalizer" : "Dot")); break;
    case TE_CURSOR: snprintf(main, mn, "Cursor"); snprintf(v, sizeof v, "%s", tr(t->cursor_arrow ? "Arrow" : "None")); break;
    case TE_SHADOW: snprintf(main, mn, "Shadow"); snprintf(v, sizeof v, "%s", tr(t->shadow_hard ? "Hard" : "None")); break;
    case TE_MOTION: snprintf(main, mn, "Motion"); snprintf(v, sizeof v, "%s", tr(t->motion_stepped ? "Stepped" : "Smooth")); break;
    case TE_SAVE: snprintf(main, mn, "Save"); if (the_changed()) snprintf(v, sizeof v, "%s", tr("Not saved")); break;
    default: snprintf(main, mn, "Delete this theme"); return;
    }
    snprintf(meta, tn, ed ? "< %s >" : "%s", v);
}

/* The colours a colour can be, picked with the wheel on Colours: greys, then
 * each accent's hue in six tones, from pale (for text on dark) to night (for
 * dark backgrounds) */
static const struct { const char *name; int l; } GREYS[] = {
    {"White", 100}, {"Paper", 95}, {"Light grey", 80}, {"Grey", 60}, {"Dark grey", 36}, {"Charcoal", 18},
    {"Ink", 8}, {"Black", 0},
};
static const struct { const char *fmt; int sat, l; } TONES[] = {   /* sat: of the accent's own, in % */
    {"Pale %s", 70, 90}, {"Light %s", 90, 76}, {"%s", 100, 62}, {"Dark %s", 90, 44}, {"Deep %s", 50, 22},
    {"Night %s", 35, 9},
};
#define N_GREYS ((int)(sizeof GREYS / sizeof GREYS[0]))
#define N_TONES ((int)(sizeof TONES / sizeof TONES[0]))
#define N_PAL (N_GREYS + (N_ACCENTS - 1) * N_TONES)   /* (the accents' Grey is the greys) */

uint32_t the_pal_at(int i, char *name, size_t cap)
{
    if (i < N_GREYS) {
        if (name) snprintf(name, cap, "%s", tr(GREYS[i].name));
        return theme_from_hsl(0, 0, GREYS[i].l);
    }
    i -= N_GREYS;
    int h = i / N_TONES, t = i % N_TONES;
    if (name) tr_fill(name, cap, TONES[t].fmt, tr(ACCENTS[h].name), NULL);
    return theme_from_hsl(ACCENTS[h].hue, ACCENTS[h].sat * TONES[t].sat / 100, TONES[t].l);
}

/* The named colour c is (-1: none), and the nearest one */
static int the_pal_find(uint32_t c)
{
    for (int i = 0; i < N_PAL; i++)
        if (the_pal_at(i, NULL, 0) == (c & 0xFFFFFF)) return i;
    return -1;
}

static int the_pal_nearest(uint32_t c)
{
    int best = 0;
    long bd = -1;
    for (int i = 0; i < N_PAL; i++) {
        uint32_t p = the_pal_at(i, NULL, 0);
        long dr = (long)((p >> 16) & 0xff) - (long)((c >> 16) & 0xff), dg = (long)((p >> 8) & 0xff) - (long)((c >> 8) & 0xff),
             db = (long)(p & 0xff) - (long)(c & 0xff), d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
        if (bd < 0 || d < bd) { bd = d; best = i; }
    }
    return best;
}

/* Colours: each one, and how its text reads ("bad contrast" under the rule) */
void the_colour_row(int i, char *main, size_t mn, char *meta, size_t tn)
{
    if (i < 0 || i >= TC_N) return;
    snprintf(main, mn, "%s", THE_COL[i].name);
    if (S.editing && S.stack[S.depth - 1].sel == i) {   /* being picked: its name */
        char name[48];
        if (S.the_pal >= 0) the_pal_at(S.the_pal, name, sizeof name);
        else snprintf(name, sizeof name, "%s", tr("Its own"));
        snprintf(meta, tn, "< %s >", name);
        return;
    }
    double c = 0;
    int w = the_worst(i, &c), fg = 0;
    if (w < 0) return;
    for (int p = 0; p < N_PAIRS; p++) fg |= THE_PAIRS[p].fg == i;
    if (c < THE_PAIRS[w].min) snprintf(meta, tn, "%s", tr("Bad contrast"));   /* (the strip says which text) */
    /* a word, not the ratio: Low passes, but by less than half again over the rule's least */
    else if (fg) snprintf(meta, tn, "%s", tr(c < THE_PAIRS[w].min * 1.5 ? "Low contrast" : "Good contrast"));   /* (a background: its text's, on their rows) */
}

int is_theme_page(list_kind_t k) { return k == L_THEME_EDIT || k == L_THEME_COLOURS; }

/* The preview: a header, a selected row, a playing one and a progress bar, in
 * the theme being made; the editor's own page stays in the theme in use. */
#define THP_W (UI_W - 12)

/* What the preview is drawn from: drawn again only when one of these changes.
 * (It was set again, and drawn whole, at every render: once a second at
 * rest, 29,120 pixels sent to the screen each time for nothing.) */
struct thp_from {
    uint32_t col[TC_N], ubg, usurface, uwarning;
    int corner, radius, bar, cursor, equalizer, segments;
    const lv_font_t *meta;
    char problem[96];
};
static struct thp_from g_thp_drawn;
static int g_thp_have;            /* g_thp_drawn is what shows (0: the preview made anew) */

void the_preview(void)
{
    if (!S.thp) return;
    const theme_t *t = &S.the, *u = T();
    char p[96];
    level_t *l = &S.stack[S.depth - 1];
    the_problem(l->kind == L_THEME_COLOURS ? l->sel : -1, p, sizeof p);   /* (a rule that fails: the colour's own on its page, else the first) */
    struct thp_from now;
    memset(&now, 0, sizeof now);
    for (int r = 0; r < TC_N; r++) now.col[r] = the_get(r);
    now.ubg = u->bg, now.usurface = u->surface, now.uwarning = u->warning;
    now.corner = t->corner, now.radius = t->radius, now.bar = t->selection_bar, now.cursor = t->cursor_arrow;
    now.equalizer = t->playing_equalizer, now.segments = t->progress_segments;
    now.meta = S.f->meta;
    snprintf(now.problem, sizeof now.problem, "%s", p);
    if (g_thp_have && !memcmp(&now, &g_thp_drawn, sizeof now)) return;
    g_thp_drawn = now;
    g_thp_have = 1;
    int round = t->corner == THEME_CORNER_ROUND, bar = t->selection_bar;
    fill(S.thp, u->bg);
    fill(S.thp_in, t->bg);
    lv_obj_set_style_border_color(S.thp_in, C(u->surface), 0);
    /* (one small font: the theme's own can be too tall for the strip, and the colours are the point) */
    const lv_font_t *pf = &lv_font_montserrat_14;
    style_label(S.thp_hd, pf, t->text);
    style_label(S.thp_bat, pf, t->battery);
    for (int i = 0; i < 2; i++) fill(S.thp_mode[i], t->mode);
    /* the selection: a pill (or stepped) or a full-width bar */
    int sx = bar ? 0 : 4, sw = bar ? THP_W - 2 : THP_W - 10;
    lv_obj_set_pos(S.thp_sel, sx, 22);
    lv_obj_set_width(S.thp_sel, sw);
    lv_obj_set_style_radius(S.thp_sel, round && !bar ? (t->radius < 13 ? t->radius : 13) : 0, 0);
    fill(S.thp_sel, t->select_bg);
    for (int k = 0; k < 4; k++) {
        fill(S.thp_notch[k], t->bg);
        lv_obj_set_x(S.thp_notch[k], k & 1 ? sw - STEP : 0);
        show(S.thp_notch[k], t->corner == THEME_CORNER_STEPPED && !bar);
    }
    show(S.thp_cur, t->cursor_arrow);
    style_label(S.thp_cur, &lv_font_montserrat_14, t->select_fg);
    style_label(S.thp_sel_t, pf, t->select_fg);
    lv_obj_align(S.thp_sel_t, LV_ALIGN_LEFT_MID, t->cursor_arrow ? 24 : 10, 0);
    style_label(S.thp_sel_m, pf, t->select_fg);
    /* the playing row: a dot or an equalizer */
    lv_obj_set_style_radius(S.thp_dot, round ? LV_RADIUS_CIRCLE : 0, 0);
    fill(S.thp_dot, t->signal);
    show(S.thp_dot, !t->playing_equalizer);
    for (int i = 0; i < 3; i++) { fill(S.thp_eq[i], t->signal); show(S.thp_eq[i], t->playing_equalizer); }
    style_label(S.thp_row_t, pf, t->text);
    style_label(S.thp_row_m, pf, t->text_muted);
    /* progress: a bar or segments */
    int seg = t->progress_segments;
    show(S.thp_track, !seg);
    fill(S.thp_track, t->surface);
    fill(S.thp_fill, t->signal);
    lv_obj_set_style_radius(S.thp_track, round ? 3 : 0, 0);
    lv_obj_set_style_radius(S.thp_fill, round ? 3 : 0, 0);
    for (int i = 0; i < 10; i++) { fill(S.thp_seg[i], i < 6 ? t->signal : t->surface); show(S.thp_seg[i], seg); }
    style_label(S.thp_warn, S.f->meta, u->warning);
    lv_obj_set_style_bg_color(S.thp_warn, C(u->bg), 0);
    set_text(S.thp_warn, p);
    show(S.thp_warn, p[0] != '\0');
    lv_obj_invalidate(S.thp);
}

uint32_t ui_test_theme_preview(void)
{
    if (!S.thp || lv_obj_has_flag(S.thp, LV_OBJ_FLAG_HIDDEN)) return 0;
    return lv_color_to_u32(lv_obj_get_style_bg_color(S.thp_sel, 0)) & 0xFFFFFF;
}

/* The preview over the top of the theme editor's pages (graphs_place moves the list down) */
int the_place(list_kind_t k)
{
    int on = is_theme_page(k);
    if (on && !S.thp) {
        S.thp = box(S.list, 0, 0, UI_W, BAT_GRAPH_H);
        S.thp_in = box(S.thp, 6, 2, THP_W, BAT_GRAPH_H - 6);
        lv_obj_set_style_border_width(S.thp_in, 1, 0);
        lv_obj_set_style_radius(S.thp_in, 6, 0);
        lv_obj_set_style_clip_corner(S.thp_in, true, 0);
        S.thp_hd = label(S.thp_in);
        lv_obj_set_pos(S.thp_hd, 8, 2);
        lv_label_set_text_fmt(S.thp_hd, LV_SYMBOL_LEFT " %s", tr("Albums"));   /* (the UI's word: translated) */
        S.thp_bat = label(S.thp_in);
        lv_obj_align(S.thp_bat, LV_ALIGN_TOP_RIGHT, -8, 2);
        lv_label_set_text(S.thp_bat, "86%");
        for (int i = 0; i < 2; i++) S.thp_mode[i] = box(S.thp_in, THP_W - 66 + 5 * i, 6, 3, 10);
        S.thp_sel = box(S.thp_in, 4, 22, THP_W - 10, 26);
        for (int q = 0; q < 4; q++) S.thp_notch[q] = box(S.thp_sel, 0, q < 2 ? 0 : 26 - STEP, STEP, STEP);
        S.thp_cur = label(S.thp_sel);
        lv_label_set_text(S.thp_cur, LV_SYMBOL_PLAY);
        lv_obj_align(S.thp_cur, LV_ALIGN_LEFT_MID, 8, 0);
        S.thp_sel_t = label(S.thp_sel);
        lv_label_set_text(S.thp_sel_t, "Kind of Blue");
        S.thp_sel_m = label(S.thp_sel);
        lv_label_set_text(S.thp_sel_m, "1959");
        lv_obj_align(S.thp_sel_m, LV_ALIGN_RIGHT_MID, -10, 0);
        S.thp_dot = box(S.thp_in, 12, 58, 6, 6);
        static const int eq_h[3] = {8, 12, 6};
        for (int i = 0; i < 3; i++) S.thp_eq[i] = box(S.thp_in, 10 + 4 * i, 68 - eq_h[i], 3, eq_h[i]);
        S.thp_row_t = label(S.thp_in);
        lv_obj_set_pos(S.thp_row_t, 26, 53);
        lv_label_set_text(S.thp_row_t, "Blue Train");
        S.thp_row_m = label(S.thp_in);
        lv_obj_align(S.thp_row_m, LV_ALIGN_TOP_RIGHT, -14, 53);
        lv_label_set_text(S.thp_row_m, "1957");
        S.thp_track = box(S.thp_in, 8, 75, THP_W - 18, 5);
        S.thp_fill = box(S.thp_track, 0, 0, (THP_W - 18) * 6 / 10, 5);
        int segw = (THP_W - 18 - 9 * 3) / 10;
        for (int i = 0; i < 10; i++) S.thp_seg[i] = box(S.thp_in, 8 + i * (segw + 3), 75, segw, 5);
        S.thp_warn = label(S.thp);
        lv_obj_set_style_bg_opa(S.thp_warn, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(S.thp_warn, 3, 0);
        lv_obj_align(S.thp_warn, LV_ALIGN_TOP_RIGHT, -10, 3);
        g_thp_have = 0;
    }
    if (S.thp) {
        show(S.thp, on);
        if (on) { lv_obj_move_foreground(S.thp); the_preview(); }
    }
    return on;
}

/* ---------- the theme editor: opening, saving, the choices ---------- */

/* Another theme already has this name (themes are kept, and picked, by name) */
static int the_taken(const char *name)
{
    for (int i = 0; i < S.n_themes; i++)
        if (!strcasecmp(S.themes[i].name, name) && (!S.the_file[0] || strcmp(S.themes[i].file, S.the_file))) return 1;
    return 0;
}

static void the_unique(const char *base, char *out, size_t cap)
{
    snprintf(out, cap, "%s", base);
    for (int k = 2; k < 100 && the_taken(out); k++) snprintf(out, cap, "%.40s %d", base, k);
}

/* The accent nearest a colour (Grey for one with little colour) */
static int the_nearest_accent(uint32_t c)
{
    int h, s, l, best = 0, bd = 999;
    theme_to_hsl(c, &h, &s, &l);
    if (s < 15) return N_ACCENTS - 1;
    for (int i = 0; i < N_ACCENTS - 1; i++) {   /* by hue, then how strong (Pink or Hot pink) */
        int d = abs(ACCENTS[i].hue - h);
        if (d > 180) d = 360 - d;
        d = 4 * d + abs(ACCENTS[i].sat - s);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

/* Open the editor: on theme i (a built-in one as a copy), or (i < 0) on a new
 * one with the current theme's shapes and font and colours from an accent */
void the_open(int i)
{
    if (!S.hooks.theme_save || stack_full()) return;
    const theme_t *src = i >= 0 && i < S.n_themes ? &S.themes[i] : T();
    if (src->status == THEME_ERROR) { ui_toast(src->note, 4000); return; }
    S.the = *src;
    S.the_acc = -1;
    S.the_dirty = 0;
    S.the_back_armed = S.the_del_armed = 0;
    snprintf(S.the_file, sizeof S.the_file, "%s", i >= 0 ? src->file : "");
    if (!S.the_file[0]) {                     /* new, or a copy: a theme of the owner's own */
        char name[48];
        if (i < 0) {
            S.the_acc = the_nearest_accent(src->select_bg);
            theme_make(&S.the, src->dark, ACCENTS[S.the_acc].hue, ACCENTS[S.the_acc].sat);
            the_unique(tr("My theme"), name, sizeof name);
        } else {
            char base[48];
            tr_fill(base, sizeof base, "%s copy", src->name, NULL);
            the_unique(base, name, sizeof name);
            ui_toast("A copy: the built-in themes stay as they are", 2500);
        }
        snprintf(S.the.name, sizeof S.the.name, "%s", name);
        S.the.author[0] = S.the.licence[0] = S.the.file[0] = '\0';
        S.the.preview[0] = '\0';                /* (the theme copied's picture isn't the copy's) */
        if (S.the.builtin && S.the.dir[0]) {   /* (one of Fathom's own folders, Side B: its colours and shapes,
                                                * not its font, icons, layouts or pictures, which stay there) */
            S.the.dir[0] = S.the.font_file[0] = S.the.font_file_title[0] = S.the.font_file_extra[0] = '\0';
            for (int k = 0; k < THEME_ICON_N; k++) S.the.icon[k][0] = '\0';
        }
        S.the.builtin = 0;
        S.the_dirty = 1;
    }
    memcpy(&S.the_saved, &S.the, sizeof S.the);
    push(L_THEME_EDIT, S.the.name, 0);
}

/* Changed since it was opened or saved: a new theme or a copy until it's saved; one
 * changed and changed back (Selection: Bar, Pill, Bar) isn't (it asked to be left unsaved) */
int the_changed(void)
{
    return S.the_dirty && (!S.the_file[0] || memcmp(&S.the, &S.the_saved, sizeof S.the));
}

/* The themes' folders read again (Settings > Interface > Theme opened): a theme copied to the card
 * since is listed, one taken off it isn't, each as it now is. The one in use stays in use as it
 * was read (T(), a copy: nothing is set up again), marked where it still is in the list, which says
 * what it now is ("can't load", if it broke meanwhile: picking it again then keeps it as it is). */
void themes_rescan(void)
{
    if (!S.hooks.themes_reload) return;
    long t0 = (long)clock_us();
    int n = S.hooks.themes_reload();
    if (n > 0) S.n_themes = n;                 /* (none of Fathom's own readable: the card gone. Kept, as the_reload) */
    const theme_t *in_use = T();
    S.cur_theme = -1;                          /* (taken off the card: in none of the rows) */
    for (int i = 0; i < S.n_themes && S.cur_theme < 0; i++)
        if (!strcmp(S.themes[i].dir, in_use->dir) && !strcmp(S.themes[i].file, in_use->file) && !strcmp(S.themes[i].own, in_use->own))
            S.cur_theme = i;
    long us = (long)clock_us() - t0;
    fprintf(stderr, "themes: read again: %d in %ld.%ld ms\n", S.n_themes, us / 1000, us / 100 % 10);
}

/* The catalogue read again (a theme saved or deleted): use_file is used, or
 * ("") the theme in use stays, by name (the default if it's gone) */
static void the_reload(const char *use_file)
{
    char cur[48];
    snprintf(cur, sizeof cur, "%s", T()->name);
    int n = S.hooks.themes_reload ? S.hooks.themes_reload() : S.n_themes;
    if (n > 0) S.n_themes = n;
    int idx = -1;
    for (int i = 0; i < S.n_themes && use_file[0]; i++)
        if (!strcmp(S.themes[i].file, use_file)) idx = i;
    for (int i = 0; i < S.n_themes && idx < 0; i++)
        if (!strcmp(S.themes[i].name, cur)) idx = i;
    if (idx < 0) idx = 0;
    S.cur_theme = idx;
    for (int d = 0; d < S.depth; d++)
        if (S.stack[d].kind == L_THEMES) S.stack[d].sel = idx;
    ui_set_theme(idx);
}

static void the_save(void)
{
    char p[96], err[512], saved[128];
    if (!S.the.name[0]) { ui_toast("Give it a name first", 2000); return; }
    if (the_taken(S.the.name)) { ui_toast("Another theme has this name", 2500); return; }
    the_problem(-1, p, sizeof p);
    if (!p[0] && theme_validate(&S.the, err, sizeof err)) {   /* (a rule the editor doesn't name) */
        char *nl = strchr(err, '\n');
        if (nl) *nl = '\0';
        snprintf(p, sizeof p, "%s", err);
    }
    if (p[0]) { ui_toast(p, 3500); return; }
    if (S.hooks.theme_save(&S.the, S.the_file, saved, sizeof saved)) { ui_toast("Couldn't save the theme", 2500); return; }
    snprintf(S.the_file, sizeof S.the_file, "%s", saved);
    S.the_dirty = 0;
    memcpy(&S.the_saved, &S.the, sizeof S.the);
    the_reload(saved);
    ui_toast("Saved, and in use", 1500);
}

static void the_delete(void)
{
    if (!S.hooks.theme_remove || !S.the_file[0]) return;
    if (!press_twice(&S.the_del_armed, "Press again to delete this theme")) return;
    if (S.hooks.theme_remove(S.the_file)) {
        ui_toast("Couldn't delete it", 3000);
        return;
    }
    S.the_dirty = 0;
    pop();
    the_reload("");
    ui_toast("Theme deleted", 1500);
}

/* The wheel on a value: the accent, the radius, a colour */
void the_adjust(const level_t *l, int d)
{
    if (l->kind == L_THEME_EDIT && l->sel == TE_ACCENT) {
        S.the_acc = ((S.the_acc < 0 ? 0 : S.the_acc) + d + N_ACCENTS) % N_ACCENTS;
        theme_accent(&S.the, ACCENTS[S.the_acc].hue, ACCENTS[S.the_acc].sat);
    } else if (l->kind == L_THEME_EDIT && l->sel == TE_RADIUS) {
        int r = S.the.radius + d;
        S.the.radius = r < 0 ? 0 : r > 20 ? 20 : r;
    } else if (l->kind == L_THEME_COLOURS && l->sel >= 0 && l->sel < TC_N) {
        int r = l->sel, step = wheel_step(1000);   /* faster as it turns faster */
        if (S.the_pal < 0) S.the_pal = the_pal_nearest(the_get(r));   /* its own colour: the nearest first */
        else S.the_pal = ((S.the_pal + d * step) % N_PAL + N_PAL) % N_PAL;
        *the_col(&S.the, r) = the_pal_at(S.the_pal, NULL, 0);
        if (r == TC_SELBG || r == TC_SELFG || r == TC_SIGNAL || r == TC_MODE) S.the_acc = -1;
    } else {
        return;
    }
    S.the_dirty = 1;
}

/* Play on a row of the editor's pages */
void the_ok(level_t *l)
{
    theme_t *t = &S.the;
    if (l->kind == L_THEME_COLOURS) {             /* pick another with the wheel */
        if (l->sel < 0 || l->sel >= TC_N) return;
        S.the_pal = the_pal_find(the_get(l->sel));
        S.editing = 1;
        return;
    }
    switch (l->sel) {
    case TE_NAME:
        if (stack_full()) return;
        S.rename_theme = 1;
        S.rename_eq = 0;
        snprintf(S.entry, sizeof S.entry, "%s", t->name);
        S.entry_back = 0;
        S.entry_ch = 0;
        push_ui(L_RENAME, "Theme name", 0);
        return;
    case TE_BASE: {                               /* every colour made again for it */
        int h, s, lg;
        if (S.the_acc >= 0) { h = ACCENTS[S.the_acc].hue; s = ACCENTS[S.the_acc].sat; }
        else theme_to_hsl(t->select_bg, &h, &s, &lg);
        theme_make(t, !t->dark, h, s);
        break;
    }
    case TE_ACCENT:
        if (S.the_acc < 0) {                      /* from its own colours: the nearest accent */
            S.the_acc = the_nearest_accent(t->select_bg);
            theme_accent(t, ACCENTS[S.the_acc].hue, ACCENTS[S.the_acc].sat);
            S.the_dirty = 1;
        }
        S.editing = 1;
        return;
    case TE_COLOURS: push_ui(L_THEME_COLOURS, "Colours", 0); return;
    case TE_FONT: {
        if (t->font_file[0]) { ui_toast("Its own font: change it on a computer", 2500); return; }
        int n = (int)(sizeof FONT_FAMILIES / sizeof FONT_FAMILIES[0]), f = 0;
        while (f < n && strcmp(t->font, FONT_FAMILIES[f].family)) f++;
        snprintf(t->font, sizeof t->font, "%s", FONT_FAMILIES[(f + 1) % n].family);
        memset(t->font_px, 0, sizeof t->font_px);
        t->icons_pixel = theme_pixel_family(t->font);
        break;
    }
    case TE_SIZE: {
        const int *large = the_large(t);
        if (!large) {
            ui_toast(t->font_file[0] ? "Its own font: change it on a computer" : "Ark Pixel comes in one size", 2500);
            return;
        }
        if (the_size(t) == 0) memcpy(t->font_px, large, sizeof t->font_px);
        else memset(t->font_px, 0, sizeof t->font_px);
        ui_toast("The new size shows once it's saved", 2000);
        break;
    }
    case TE_SELECTION: t->selection_bar = !t->selection_bar; break;
    case TE_CORNERS: t->corner = (theme_corner_t)((t->corner + 1) % 3); break;
    case TE_RADIUS: S.editing = 1; return;
    case TE_PROGRESS: t->progress_segments = !t->progress_segments; break;
    case TE_PLAYING: t->playing_equalizer = !t->playing_equalizer; break;
    case TE_CURSOR: t->cursor_arrow = !t->cursor_arrow; break;
    case TE_SHADOW: t->shadow_hard = !t->shadow_hard; break;
    case TE_MOTION: t->motion_stepped = !t->motion_stepped; break;
    case TE_SAVE: the_save(); return;
    case TE_DELETE: the_delete(); return;
    default: return;
    }
    S.the_dirty = 1;
}

/* ---------- the theme list's preview of a theme (Settings > Interface > Theme, [theme] preview) ---------- */

/* A theme with a preview of its own (a PNG of at most 160 x 120 in its folder): shown at the right of the
 * list, in a frame, while its row is selected: at the bottom when the row is in the list's top half, at the
 * top when it's in the bottom half. Read when its row is selected, let go when the selection moves to a
 * theme without one or the list is left. Themes without one (Fathom's own): the list as it always was. */
#define TLP_PAD 3
static struct {
    lv_obj_t *box, *img;
    const lv_image_dsc_t *dsc;   /* what shows (NULL: nothing) */
    char key[400];               /* whose: its theme's folder and file (the hook's picture is always in one place) */
    int gen;                     /* the theme the frame's colours are of (S.theme_gen) */
} TLP;

static void tlp_hide(void)
{
    if (TLP.box) show(TLP.box, 0);
    if (TLP.dsc) {                                 /* (the image hidden: set again before it shows) */
        TLP.dsc = NULL;
        TLP.key[0] = '\0';
        S.hooks.preview(NULL);                     /* (its memory back) */
    }
}

void themes_preview_render(const level_t *l)
{
    if (l->kind != L_THEMES || !S.hooks.preview || l->sel >= S.n_themes) { tlp_hide(); return; }
    const lv_image_dsc_t *d = S.hooks.preview(&S.themes[l->sel]);
    if (!d) { tlp_hide(); return; }
    if (!TLP.box) {
        TLP.box = box(S.list, 0, 0, 1, 1);         /* (made after the rows: over them) */
        TLP.img = lv_image_create(TLP.box);
        lv_obj_remove_flag(TLP.img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(TLP.img, TLP_PAD + 1, TLP_PAD + 1);
        TLP.gen = -1;
    }
    if (TLP.gen != S.theme_gen) {                  /* the frame in the theme in use */
        const theme_t *t = T();
        lv_obj_set_style_bg_color(TLP.box, C(t->bg), 0);
        lv_obj_set_style_bg_opa(TLP.box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(TLP.box, C(t->text_muted), 0);
        lv_obj_set_style_border_width(TLP.box, 1, 0);
        lv_obj_set_style_border_opa(TLP.box, LV_OPA_COVER, 0);
        TLP.gen = S.theme_gen;
    }
    char key[sizeof TLP.key];
    snprintf(key, sizeof key, "%s/%s", S.themes[l->sel].dir, S.themes[l->sel].preview);
    if (d != TLP.dsc || strcmp(key, TLP.key)) {   /* (another theme's picture where the last one was: its size read anew) */
        lv_image_set_src(TLP.img, d);
        TLP.dsc = d;
        snprintf(TLP.key, sizeof TLP.key, "%s", key);
    }
    int bw = (int)d->header.w + 2 * (TLP_PAD + 1), bh = (int)d->header.h + 2 * (TLP_PAD + 1);
    int list_h = AREA_H, edge = 6;
    int row_mid = S.list_y0 + (l->sel - l->top) * ROW_PITCH + ROW_PITCH / 2;
    int y = row_mid < list_h / 2 ? list_h - S.geo.bottom - bh - edge : S.list_y0 + edge;
    if (y < 0) y = 0;
    lv_obj_set_size(TLP.box, bw, bh);
    lv_obj_set_pos(TLP.box, UI_W - bw - edge, y);
    lv_obj_move_foreground(TLP.box);
    show(TLP.box, 1);
}

int ui_test_theme_list_preview(int *x, int *y, int *w, int *h)
{
    if (!TLP.box || !TLP.dsc || lv_obj_has_flag(TLP.box, LV_OBJ_FLAG_HIDDEN)) return 0;
    if (x) *x = lv_obj_get_x(TLP.box);
    if (y) *y = lv_obj_get_y(TLP.box);
    if (w) *w = (int)TLP.dsc->header.w;
    if (h) *h = (int)TLP.dsc->header.h;
    return 1;
}
