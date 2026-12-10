/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Over everything: the toast, the screens over the rest (update, Rescan, What's new, uninstall), the level bar. */
#include "ui/ui_internal.h"

/* ---------- toast: a short message over everything (volume, etc.) ---------- */

void toast_hide(lv_timer_t *t)
{
    /* put away by hand (t NULL): its timer goes too (left, it put away the next toast when it came:
     * "Setting theme..." left one of a minute). From a timer not the toast's own: nothing. */
    if (t && t != S.toast_timer) return;
    if (!t && S.toast_timer) lv_timer_delete(S.toast_timer);
    if (S.toast) lv_obj_add_flag(S.toast, LV_OBJ_FLAG_HIDDEN);
    S.toast_timer = NULL;
    S.toast_held = 0;
    S.help_shown = 0;       /* (a help gone by itself: the next <Menu> shows one, it doesn't put this one away) */
}

/* The pop-ups up when a theme changes, in its fonts: the one before's own sizes ([popup] font) are
 * freed next (ui_theme_applied), and "Setting theme..." is drawn again over the new theme. A toast
 * keeps its size of text (a help's is sub) and is measured again for the new font: wrapped in the
 * old one's room, its lines were cut or ran past the pop-up */
static const lv_font_t *popup_font(const lv_font_t *own);
static void toast_lay(const char *text, const lv_font_t *font);
/* (the toast's size of text: the theme's body, or sub, a help's: between the rows and the meta) */
static int g_toast_sub;
void popups_restyle(void)
{
    if (S.toast) toast_lay(lv_label_get_text(S.toast_lbl), g_toast_sub ? S.f->sub : S.f->body);
    if (S.lvl) popup_style(S.lvl, S.lvl_lbl, popup_font(S.f->meta));
}

const char *ui_test_toast(void)
{
    return S.toast && !lv_obj_has_flag(S.toast, LV_OBJ_FLAG_HIDDEN) ? lv_label_get_text(S.toast_lbl) : NULL;
}

/* ---------- screens over everything: what they share ----------
 * overlay_new: the whole screen in the theme's background, on the top layer
 * (its maker moves it behind the toasts and the volume bar once it is built).
 * overlay_close: it goes. overlay_column: what it says, a column centred in
 * the room over the hint at its foot. text_block: a text that wraps, centred
 * in w px. KEYS_PLAYERS (a switch's labels): the keys that stay the music's
 * and the screen's while one is up. */
lv_obj_t *overlay_new(void)
{
    lv_obj_t *o = box(lv_layer_top(), 0, 0, UI_W, UI_H);
    fill(o, T()->bg);
    return o;
}

void overlay_close(lv_obj_t **ov)
{
    if (!*ov) return;
    lv_obj_delete(*ov);
    *ov = NULL;
    ui_cover_changed();                    /* (what is under it moves again) */
}

static lv_obj_t *overlay_column(lv_obj_t *ov)
{
    lv_obj_t *col = box(ov, 0, 0, UI_W, UI_H - 36);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 12, 0);
    return col;
}

static lv_obj_t *text_block(lv_obj_t *parent, const lv_font_t *font, uint32_t colour, int w)
{
    lv_obj_t *l = lv_label_create(parent);
    style_label(l, font, colour);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}

/* A progress or level bar's look: the theme's corners, its track in `track`,
 * filled in the accent */
static void bar_style(lv_obj_t *bar, uint32_t track)
{
    const theme_t *t = T();
    int r = t->corner == THEME_CORNER_ROUND ? 6 : 0;
    lv_obj_set_style_radius(bar, r, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, r, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, C(track), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, C(t->signal), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);   /* (no theme to set it) */
}

/* What pops up for a moment (a toast, the level bar, the list's letter): its
 * look, the theme's as it is now (its surface and corners, a 2 px edge in the
 * accent, its text in `font`), and the one-shot timer that hides it, started
 * or started again */
/* A [popup] colour: Fathom's own, one of [color]'s by name, or the theme's #RRGGBB */
static uint32_t popup_rgb(int has, int role, uint32_t rgb, uint32_t own)
{
    return !has ? own : role >= 0 ? theme_color(T(), role) : rgb;
}

/* The pop-ups (toasts, helps, the volume and brightness bar, the fast-scroll letter): in the
 * theme's [popup] colours, border and corners, else surface, text and a signal border */
void popup_style(lv_obj_t *pop, lv_obj_t *lbl, const lv_font_t *font)
{
    const theme_t *t = T();
    lv_obj_set_style_bg_color(pop, C(popup_rgb(t->popup.has_bg, t->popup.role_bg, t->popup.bg, t->surface)), 0);
    lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(pop, t->popup.radius == THEME_POPUP_PILL ? LV_RADIUS_CIRCLE : t->popup.radius >= 0 ? t->popup.radius : t->radius, 0);
    lv_obj_set_style_border_color(pop, C(popup_rgb(t->popup.has_border_color, t->popup.role_border_color, t->popup.border_color, t->signal)), 0);
    lv_obj_set_style_border_width(pop, t->popup.border, 0);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, C(popup_rgb(t->popup.has_color, t->popup.role_color, t->popup.color, t->text)), 0);
}

/* A toast's or the level bar's text: [popup] font (px, in the theme's font or its extra), else `own` */
static const lv_font_t *popup_font(const lv_font_t *own)
{
    const theme_t *t = T();
    const lv_font_t *f = t->popup.font_px && S.hooks.font_px ? S.hooks.font_px(t, t->popup.font_px, t->popup.face ? LFACE_EXTRA : LFACE_MAIN) : NULL;
    return f ? f : own;
}

/* ...and where it goes: [popup] place, in the area beside the header (the lists') */
static void popup_place(lv_obj_t *o)
{
    int pl = T()->popup.place;
    if (pl == THEME_POPUP_MIDDLE) lv_obj_align(o, LV_ALIGN_CENTER, 0, AREA_DY);
    else if (pl == THEME_POPUP_TOP) lv_obj_align(o, LV_ALIGN_TOP_MID, 0, AREA_Y + 8);
    else lv_obj_align(o, LV_ALIGN_BOTTOM_MID, 0, AREA_Y + AREA_H - UI_H - 16);
}

void popup_arm(lv_timer_t **timer, lv_timer_cb_t hide, uint32_t ms)
{
    if (*timer) lv_timer_reset(*timer);
    else {
        *timer = lv_timer_create(hide, ms, NULL);
        lv_timer_set_repeat_count(*timer, 1);
    }
}

lv_obj_t *ui_message_screen(const char *title, const char *body)
{
    const theme_t *t = T();
    lv_obj_t *o = overlay_new();
    lv_obj_t *a = lv_label_create(o);
    style_label(a, S.f->title, t->text);
    lv_label_set_text(a, tr(title));
    lv_obj_align(a, LV_ALIGN_TOP_MID, 0, 62);
    lv_obj_t *b = text_block(o, S.f->body, t->text_muted, UI_W - 40);
    lv_label_set_text(b, tr(body));
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 112);
    return o;
}

lv_obj_t *ui_dac_screen(void)
{
    const theme_t *t = T();
    lv_obj_t *o = ui_message_screen("USB DAC", "");          /* children 0 title, 1 hint */
    lv_obj_t *f = lv_label_create(o);                         /* 2: format */
    style_label(f, S.f->title, t->dark ? 0xCBB8FF : 0x5B3FB0);   /* lavender */
    lv_obj_align(f, LV_ALIGN_TOP_MID, 0, 108);
    lv_obj_t *n = lv_label_create(o);                         /* 3: note */
    style_label(n, S.f->body, t->text_muted);
    lv_obj_align(n, LV_ALIGN_TOP_MID, 0, 140);
    return o;
}

void ui_dac_screen_set(lv_obj_t *scr, const char *format, const char *note, int exact, const char *hint)
{
    const theme_t *t = T();
    lv_obj_t *h = lv_obj_get_child(scr, 1), *f = lv_obj_get_child(scr, 2), *n = lv_obj_get_child(scr, 3);
    lv_label_set_text(f, format);
    lv_label_set_text(n, tr(note));
    lv_obj_set_style_text_color(n, C(exact ? (t->dark ? 0xA8F0D1 : 0x1E7A55) : t->text_muted), 0);   /* mint */
    show(f, format[0] != '\0');
    show(n, note[0] != '\0');
    lv_label_set_text(h, tr(hint));
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, format[0] ? 186 : 112);
}

/* While an update downloads, unpacks or installs: a screen over everything,
 * with a bar. Back cancels until it installs (the music plays on: Play/Pause,
 * Prev and Next and the volume still work); when it's ready, Play installs. */
static void update_overlay_close(void) { overlay_close(&S.upd_ov); }

/* A translated text's "%s" filled in with a, then b: as text, never as a
 * printf format (a translation file could hold anything). */

static void update_overlay(void)
{
    const ui_update_t *u = &S.upd;
    if (u->state < UI_UPD_DOWNLOADING || u->state > UI_UPD_RESTARTING) { update_overlay_close(); return; }
    const theme_t *t = T();
    if (!S.upd_ov) {
        /* a centred column (a title or text that wraps, translated or in a
         * wide font, pushes the rest down), the hint at the foot */
        S.upd_ov = overlay_new();
        ui_cover_changed();                    /* (what is under it stops) */
        lv_obj_t *col = overlay_column(S.upd_ov);
        S.upd_title = text_block(col, S.f->title, t->text, UI_W - 32);
        S.upd_bar = lv_bar_create(col);
        lv_obj_set_size(S.upd_bar, UI_W - 64, 12);
        bar_style(S.upd_bar, t->surface);
        lv_bar_set_range(S.upd_bar, 0, 1000);
        S.upd_detail = text_block(col, S.f->body, t->text, UI_W - 32);
        S.upd_hint = text_block(S.upd_ov, S.f->body, t->text_muted, UI_W - 32);   /* (the lists' size: what to press, read at a glance) */
        lv_obj_align(S.upd_hint, LV_ALIGN_BOTTOM_MID, 0, -12);
        lv_obj_move_background(S.upd_ov);            /* toasts and the volume bar stay over it */
    }
    char title[96], detail[96], a[24], b[24];
    const char *hint = "<Back> cancels";
    int permille = u->total ? (int)(u->done * 1000 / u->total) : 0;
    detail[0] = '\0';
    fmt_mb(a, sizeof a, u->done);
    fmt_mb(b, sizeof b, u->total);
    switch (u->state) {
    case UI_UPD_DOWNLOADING:
        tr_fill(title, sizeof title, "Downloading %s", u->latest, NULL);
        if (u->total) tr_fill(detail, sizeof detail, "%s of %s", a, b);
        break;
    case UI_UPD_VERIFYING:
        snprintf(title, sizeof title, "%s", tr("Checking the download"));
        break;
    case UI_UPD_UNPACKING:
        tr_fill(title, sizeof title, "Unpacking %s", u->latest, NULL);
        if (u->total) tr_fill(detail, sizeof detail, "%s of %s", a, b);
        break;
    case UI_UPD_READY:
        tr_fill(title, sizeof title, "Ready to install %s", u->latest, NULL);
        snprintf(detail, sizeof detail, "%s", tr("The player restarts to finish. Your settings and music stay."));
        hint = "<Play> installs, <Back> cancels";
        permille = 1000;
        break;
    case UI_UPD_INSTALLING:
        tr_fill(title, sizeof title, "Installing %s", u->latest, NULL);
        snprintf(detail, sizeof detail, "%s", tr("Don't turn the player off"));
        hint = "";
        permille = 1000;
        break;
    default:   /* UI_UPD_RESTARTING */
        snprintf(title, sizeof title, "%s", tr("Restarting"));
        hint = "";
        permille = 1000;
        break;
    }
    lv_label_set_text(S.upd_title, title);
    lv_label_set_text(S.upd_detail, detail);
    show(S.upd_detail, detail[0] != '\0');
    lv_label_set_text(S.upd_hint, tr(hint));
    /* on one line: at the lists' size where it fits, else the smaller one (a
     * wide font: Pixel Pastel); the column centred in the room above it */
    lv_obj_set_style_text_font(S.upd_hint, S.f->body, 0);
    lv_obj_update_layout(S.upd_hint);
    if (lv_obj_get_height(S.upd_hint) > lv_font_get_line_height(S.f->body) * 3 / 2)
        lv_obj_set_style_text_font(S.upd_hint, S.f->meta, 0);
    lv_obj_update_layout(S.upd_hint);
    lv_obj_set_height(lv_obj_get_parent(S.upd_title), UI_H - 12 - lv_obj_get_height(S.upd_hint) - 4);
    lv_bar_set_value(S.upd_bar, permille, LV_ANIM_OFF);
}

/* ---------- Rescan's progress ----------
 * Settings > Library > Rescan the music folder: the scan (the player's
 * background one) shown as the first scan is, over everything: each step
 * named, how far, about how long it has left, the song it's reading. The
 * music plays on (Play, Prev, Next, the volume work); Back puts it away and
 * the scan carries on (the Rescan row says how far). It goes when the scan
 * ends ("Library updated", or that nothing changed). */

static void scan_overlay_close(void)
{
    if (S.scan_timer) lv_timer_delete(S.scan_timer);
    overlay_close(&S.scan_ov);
    S.scan_timer = NULL;
    S.scan_step = S.scan_count = S.scan_left = S.scan_file = NULL;
}

/* ---- a progress screen's parts (ui.h): this file's rescan overlay, and the
 * device's screens that come before the interface is up (the first scan, a
 * library brought up to date, a card that can't be used). They were written
 * out in both. ---- */

/* the column the rows stand in (a title that wraps pushes the rest down) */
lv_obj_t *ui_scan_column(lv_obj_t *parent)
{
    lv_obj_t *col = box(parent, 0, 0, UI_W, UI_H - 44);
    lv_obj_set_style_pad_hor(col, 16, 0);
    lv_obj_set_style_pad_top(col, 16, 0);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    return col;
}

/* a row of the column: one line (cut with "...", its place kept when empty),
 * or wrapped (the title) */
lv_obj_t *ui_scan_label(lv_obj_t *col, const lv_font_t *f, uint32_t colour, int wrap)
{
    lv_obj_t *l = lv_label_create(col);
    style_label(l, f, colour);
    lv_obj_set_width(l, UI_W - 32);
    lv_label_set_long_mode(l, wrap ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
    if (!wrap) lv_obj_set_height(l, lv_font_get_line_height(f));   /* (one line, kept when empty) */
    lv_label_set_text(l, "");
    return l;
}

/* the note at the foot */
lv_obj_t *ui_scan_note(lv_obj_t *parent, const lv_font_t *f, uint32_t colour)
{
    lv_obj_t *l = lv_label_create(parent);
    style_label(l, f, colour);
    lv_obj_set_width(l, UI_W - 32);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_align(l, LV_ALIGN_BOTTOM_LEFT, 16, -14);
    return l;
}

/* The column down to the note (rows that don't fit are cut, not drawn over
 * it: a big font's title and note on two lines each). Once the note's text
 * is set. */
void ui_scan_fit(lv_obj_t *col, lv_obj_t *note)
{
    lv_obj_update_layout(note);
    lv_obj_set_height(col, UI_H - 14 - lv_obj_get_height(note) - 6);
    lv_obj_update_layout(col);
    for (uint32_t i = 0; i < lv_obj_get_child_count(col); i++) {   /* (whole rows only) */
        lv_obj_t *r = lv_obj_get_child(col, (int32_t)i);
        if (lv_obj_get_y(r) + lv_obj_get_height(r) > lv_obj_get_height(col)) lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
    }
}

/* "Less than a minute left"...: the background scan's screen here, and the
 * device's own first-scan screen (ui.h) */
void ui_left_words(uint32_t left_s, char *t, size_t n)
{
    char m[16];
    if (left_s < 45) snprintf(t, n, "%s", tr("Less than a minute left"));
    else if (left_s < 90) snprintf(t, n, "%s", tr("About a minute left"));
    else {
        snprintf(m, sizeof m, "%u", (left_s + 30) / 60);
        tr_fill(t, n, "About %s minutes left", m, NULL);
    }
}

static void scan_overlay_update(void)
{
    ui_scan_t p;
    if (!S.scan_ov) return;
    if (!S.hooks.scan_progress || !S.hooks.scan_progress(&p)) { scan_overlay_close(); return; }
    uint32_t now = lv_tick_get();
    if (p.step != S.scan_was) {                      /* the next step: its own clock */
        S.scan_was = p.step;
        S.scan_t0 = now;
        S.scan_left_at = 0;
        static const char *const SCAN_STEP[] = {"Looking for music", "Reading songs", "Sorting albums and artists", "Finding covers"};
        set_text(S.scan_step, tr(SCAN_STEP[p.step >= 0 && p.step <= UI_SCAN_COVERS ? p.step : 0]));
        set_text(S.scan_left, "");
    }
    char a[16], b[16], t[64] = "";
    snprintf(a, sizeof a, "%d", p.done);
    snprintf(b, sizeof b, "%d", p.total);
    int counted = (p.step == UI_SCAN_SONGS || p.step == UI_SCAN_COVERS) && p.total > 0 && p.done <= p.total;
    if (counted) tr_fill(t, sizeof t, p.step == UI_SCAN_COVERS ? "%s of %s albums" : "%s of %s songs", a, b);
    /* albums and artists: the songs it goes through, then the database's own work (a word, its dots moving) */
    else if (p.step == UI_SCAN_ALBUMS && p.total > 0 && p.done <= p.total) tr_fill(t, sizeof t, "%s of %s songs", a, b);
    else if (p.step == UI_SCAN_ALBUMS && p.total < 0) snprintf(t, sizeof t, "%s%s", tr("Working"), &"..."[2 - p.done % 3]);
    /* the folder being listed: how many so far (then, for files it looks up one by one, how many of those) */
    else if (p.step == UI_SCAN_LOOKING && p.done > 0) tr_fill(t, sizeof t, p.total < 0 ? "%s songs checked" : "%s songs found", a, NULL);
    set_text(S.scan_count, t);
    /* about how long this step has left, once it can tell (10 s in, 2 % done) */
    uint32_t el = now - S.scan_t0;
    if (!counted || p.done <= 0 || el < 10000 || p.done * 50 < p.total) set_text(S.scan_left, "");
    else if (!S.scan_left_at || now - S.scan_left_at >= 2000) {   /* (steadier: every 2 s) */
        S.scan_left_at = now;
        ui_left_words((uint32_t)((uint64_t)el * (uint32_t)(p.total - p.done) / (uint32_t)p.done / 1000), t, sizeof t);
        set_text(S.scan_left, t);
    }
    set_text(S.scan_file, p.step == UI_SCAN_SONGS ? p.file : "");
}

static void scan_overlay_tick(lv_timer_t *t)
{
    (void)t;
    scan_overlay_update();
}

void ui_show_scan(void)
{
    ui_scan_t p;
    if (!S.hooks.scan_progress || !S.hooks.scan_progress(&p)) { scan_overlay_close(); return; }
    if (S.scan_ov) { scan_overlay_update(); return; }
    const theme_t *t = T();
    S.scan_ov = overlay_new();
    ui_cover_changed();                    /* (what is under it stops) */
    /* as the first scan's screen */
    lv_obj_t *col = ui_scan_column(S.scan_ov);
    lv_label_set_text(ui_scan_label(col, S.f->title, t->text, 1), tr("Reading your library"));
    S.scan_step = ui_scan_label(col, S.f->body, t->text, 0);
    S.scan_count = ui_scan_label(col, S.f->body, t->signal, 0);
    S.scan_left = ui_scan_label(col, S.f->sub, t->text_muted, 0);
    S.scan_file = ui_scan_label(col, S.f->sub, t->text_muted, 0);
    lv_obj_t *hint = ui_scan_note(S.scan_ov, S.f->sub, t->text_muted);
    lv_label_set_text(hint, tr("<Back> hides this"));   /* (and says the scan carries on) */
    ui_scan_fit(col, hint);
    lv_obj_move_background(S.scan_ov);             /* toasts and the volume bar stay over it */
    S.scan_was = -1;
    S.scan_timer = lv_timer_create(scan_overlay_tick, 250, NULL);
    scan_overlay_update();
}

int scan_overlay_key(ui_key_t k)
{
    switch (k) {
    case KEYS_PLAYERS:
        return 0;                                   /* the music's and the screen's, as anywhere */
    case UI_KEY_BACK:
        scan_overlay_close();
        ui_toast("The rescan carries on", 1500);
        return 1;
    default:
        return 1;
    }
}

/* ---------- What's new ----------
 * After an update, once: the release's points (ui_set_whats_new), each with
 * a dot in the theme's accent (drawn: the theme fonts share almost no
 * symbols), under a title. When they don't all fit, the wheel moves through
 * them a whole point at a time, and only points that fit entirely are drawn
 * (no line cut at an edge); Play or Back puts it away. Settings > About >
 * What's new shows it again. */

static void whats_new_close(void)
{
    overlay_close(&S.wn_ov);
    S.wn_body = S.wn_hint = NULL;
    S.wn_n = 0;
}

/* The points from wn_first on that fit whole (at least one), and the hint:
 * "Turn for more" while some are left below, then how to put it away */
static void whats_new_show(void)
{
    if (!S.wn_body || !S.wn_n) return;
    int room = lv_obj_get_content_height(S.wn_body), gap = lv_obj_get_style_pad_row(S.wn_body, 0), used = 0;
    S.wn_last = S.wn_first;
    for (int i = 0; i < S.wn_n; i++) {
        int on = i >= S.wn_first && (i == S.wn_first || used + gap + S.wn_h[i] <= room);
        if (on) { used += (i > S.wn_first ? gap : 0) + S.wn_h[i]; S.wn_last = i; }
        else if (i > S.wn_first) used = room + 1;    /* (none after one that doesn't fit) */
        show(S.wn_row[i], on);
    }
    if (S.wn_hint)
        lv_label_set_text(S.wn_hint, tr(S.wn_last < S.wn_n - 1 ? "Turn for more, <Play>: done" : "<Play> or <Back>: done"));
}

/* The welcome, once after a fresh install's first scan (ui_show_welcome) and
 * from Settings > About > Tips: the keys nobody would guess, one per point */
static const char WELCOME[] =
    "Hold <Back>: Now playing, and back\n"
    "Hold <Menu>: quick settings, like brightness and EQ\n"
    "<Menu> on a song, album or artist: what you can do with it\n"
    "<Menu> on a setting: what it does\n"
    "Screen off: <Play>, <Prev>, <Next> and volume still work";

void whats_new_open(void) { points_open(0); }

void points_open(int welcome)
{
    const char *text = welcome ? WELCOME : S.wn_text;
    if (!text[0]) return;
    whats_new_close();
    const theme_t *t = T();
    S.wn_ov = overlay_new();
    ui_cover_changed();                    /* (what is under it stops) */
    lv_obj_t *col = box(S.wn_ov, 0, 0, UI_W, UI_H);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(col, 16, 0);
    lv_obj_set_style_pad_top(col, 14, 0);
    lv_obj_set_style_pad_bottom(col, 10, 0);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_t *title = lv_label_create(col);       /* (the lists' size, as the points) */
    style_label(title, S.f->body, t->text);
    lv_obj_set_width(title, LV_PCT(100));
    lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    char tt[96];
    if (welcome) snprintf(tt, sizeof tt, "%s", tr("Welcome to Fathom"));
    else tr_fill(tt, sizeof tt, "What's new in %s", S.wn_ver, NULL);
    lv_label_set_text(title, tt);
    S.wn_body = box(col, 0, 0, LV_PCT(100), 10);
    lv_obj_set_flex_grow(S.wn_body, 1);
    lv_obj_set_flex_flow(S.wn_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(S.wn_body, 8, 0);
    S.wn_n = S.wn_first = 0;
    const lv_font_t *pf = S.f->body;              /* (the lists' 20 px: easy to read; the wheel scrolls the rest) */
    int lh = lv_font_get_line_height(pf), dot = 7;
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[300];
        snprintf(line, sizeof line, "%.*s", (int)(n < sizeof line ? n : sizeof line - 1), p);
        p += n + (e != NULL);
        if (!line[0] || S.wn_n == (int)(sizeof S.wn_row / sizeof S.wn_row[0])) continue;
        lv_obj_t *row = box(S.wn_body, 0, 0, LV_PCT(100), LV_SIZE_CONTENT);
        S.wn_row[S.wn_n++] = row;
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_column(row, 10, 0);
        /* a line that starts with spaces: a point under the one before it
         * ("Improved:", then what was), set in under its text, its dot quieter */
        int sub = line[0] == ' ';
        const char *words = line + strspn(line, " ");
        if (sub) lv_obj_set_style_pad_left(row, dot + 10, 0);
        lv_obj_t *d = box(row, 0, 0, dot, dot);
        fill(d, sub ? t->text_muted : t->signal);
        lv_obj_set_style_radius(d, t->corner == THEME_CORNER_ROUND ? LV_RADIUS_CIRCLE : 0, 0);
        lv_obj_set_style_margin_top(d, (lh - dot) / 2, 0);
        lv_obj_t *l = lv_label_create(row);
        style_label(l, pf, t->text);
        lv_obj_set_flex_grow(l, 1);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_label_set_text(l, tr(words));
    }
    S.wn_hint = lv_label_create(col);
    style_label(S.wn_hint, S.f->meta, t->text_muted);
    lv_obj_set_width(S.wn_hint, LV_PCT(100));
    lv_obj_set_style_text_align(S.wn_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_move_background(S.wn_ov);            /* (toasts and the volume bar stay over it) */
    lv_obj_update_layout(S.wn_ov);               /* each point's height, all of them shown */
    for (int i = 0; i < S.wn_n; i++) S.wn_h[i] = lv_obj_get_height(S.wn_row[i]);
    whats_new_show();
}

/* A key while it's up: 1 if it was its (the wheel scrolls; Play, Back, Menu
 * put it away; the media keys and the volume are the player's as ever) */
int whats_new_key(ui_key_t k)
{
    switch (k) {
    case UI_KEY_UP: case UI_KEY_DOWN:
        if (k == UI_KEY_DOWN && S.wn_last < S.wn_n - 1) S.wn_first++;
        if (k == UI_KEY_UP && S.wn_first > 0) S.wn_first--;
        whats_new_show();
        return 1;
    case UI_KEY_OK: case UI_KEY_BACK: case UI_KEY_BACK_LONG: case UI_KEY_MENU:
        whats_new_close();
        return 1;
    case UI_KEY_MENU_LONG:
        return 1;                                   /* (quick settings would open under it, unseen) */
    default:
        return 0;                                   /* the music's and the screen's, as anywhere */
    }
}

void ui_show_welcome(void) { points_open(1); }

void ui_set_whats_new(const char *version, const char *text, int show)
{
    snprintf(S.wn_ver, sizeof S.wn_ver, "%s", version ? version : "");
    snprintf(S.wn_text, sizeof S.wn_text, "%s", text ? text : "");
    if (show) whats_new_open();
}

/* A key while the progress screen is up: 1 if it was the screen's. */
int update_overlay_key(ui_key_t k)
{
    switch (k) {
    case KEYS_PLAYERS:
        return 0;                                   /* the music's and the screen's, as anywhere */
    case UI_KEY_BACK:
        if (S.upd.state < UI_UPD_INSTALLING && S.hooks.update_do) {
            S.hooks.update_do(UI_UPD_CANCEL);
            ui_toast("Update cancelled", 1500);
            ui_update_changed();
        }
        return 1;
    case UI_KEY_OK:
        if (S.upd.state == UI_UPD_READY && S.hooks.update_do) {
            S.hooks.update_do(UI_UPD_INSTALL);
            ui_update_changed();
        }
        return 1;
    default:
        return 1;
    }
}

void update_ok(int sel)
{
    if (!S.hooks.update_do) return;
    update_look();
    int st = S.upd.state;
    if (st == UI_UPD_AVAILABLE && sel == 0) S.hooks.update_do(UI_UPD_START);
    else if (st == UI_UPD_FAILED && sel == 0) failure_toast(S.upd.need_mb, S.upd.message);   /* (whole, if the row cuts it) */
    else if (st == UI_UPD_IDLE || st == UI_UPD_LATEST || st == UI_UPD_FAILED) {
        /* (an update already on the card: Try again fetches nothing, so Wi-Fi isn't asked for) */
        if ((st == UI_UPD_FAILED && S.upd.no_net) || !wifi_ask_if_off(WT_OK)) S.hooks.update_do(UI_UPD_CHECK);
    }
    ui_update_changed();
}

/* Uninstall Fathom, over everything:
 *   made ready: what happens next, until the H2 restarts into HiBy's recovery
 *   (OK) or it's cancelled (Back);
 *   no update file on the card: where to get one (OK looks again, Back goes back). */
static int uni_ov_pending;      /* which of the two is up */

void uninstall_overlay_close(void) { overlay_close(&S.uni_ov); }

static void uninstall_overlay(void);

/* Back on Uninstall's page (a question that came over it answered): its screen again, if it had one */
void uninstall_overlay_again(void) { uninstall_overlay(); }

static void uninstall_overlay(void)
{
    level_t *l = &S.stack[S.depth - 1];
    int pending = S.uni.state == UI_UNI_PENDING, none = S.uni.state == UI_UNI_FAILED && S.uni.no_file;
    if ((!pending && !none) || l->kind != L_UNINSTALL) { uninstall_overlay_close(); return; }
    if (S.uni_ov && uni_ov_pending == pending) return;
    uninstall_overlay_close();
    uni_ov_pending = pending;
    const theme_t *t = T();
    S.uni_ov = overlay_new();
    ui_cover_changed();                    /* (what is under it stops) */
    lv_obj_t *col = overlay_column(S.uni_ov);
    lv_obj_t *title = text_block(col, S.f->title, t->text, UI_W - 32);
    lv_label_set_text(title, tr(pending ? "Ready to uninstall" : "No update file"));
    lv_obj_t *body = text_block(col, S.f->body, t->text, UI_W - 32);
    /* (each text on one line: tools/lang/strings.py reads them so) */
    static const char *const ready = "The player restarts into HiBy's recovery, which puts HiBy's firmware back. Don't turn it off meanwhile.";
    static const char *const where = "Get the firmware (.upt) from the maker's website, your version or newer, and put it at the top of the card (not in Music).";
    lv_label_set_text(body, tr(pending ? ready : where));
    lv_obj_t *hint = text_block(S.uni_ov, S.f->meta, t->text_muted, UI_W - 32);
    lv_label_set_text(hint, tr(pending ? "<Play> restarts, <Back> cancels" : "<Play> looks again"));
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -12);
    /* the text centred in the room above the hint (two lines of it in a wide font) */
    lv_obj_update_layout(hint);
    lv_obj_set_height(col, UI_H - 12 - lv_obj_get_height(hint) - 8);
    lv_obj_set_style_pad_row(col, 8, 0);
    lv_obj_move_background(S.uni_ov);                /* toasts and the volume bar stay over it */
}

/* A key while that screen is up: 1 if it was the screen's. */
int uninstall_overlay_key(ui_key_t k)
{
    switch (k) {
    case KEYS_PLAYERS:
        return 0;                                   /* the music's and the screen's, as anywhere */
    case UI_KEY_BACK: case UI_KEY_BACK_LONG:
        if (uni_ov_pending) S.hooks.uninstall_do(UI_UNI_CANCEL);
        uninstall_overlay_close();
        pop();
        if (uni_ov_pending) ui_toast("Uninstall cancelled", 2000);
        render(R_ANIMATE);
        return 1;
    case UI_KEY_OK:
        S.hooks.uninstall_do(uni_ov_pending ? UI_UNI_RESTART : UI_UNI_CHECK);
        ui_uninstall_changed();
        return 1;
    default:
        return 1;
    }
}

/* "Press again to ...": what can't be undone takes two presses within 3 s.
 * pressed_again: this press at `now` is the second (1, and the first is
 * forgotten). press_arm: it is the first, remembered at `at`, and what a
 * second will do is said. press_twice: the two together, 1 on the second. */
int pressed_again(uint32_t *armed, uint32_t now)
{
    if (!(*armed && now - *armed < 3000)) return 0;
    *armed = 0;
    return 1;
}

void press_arm(uint32_t *armed, uint32_t at, const char *again)
{
    *armed = at;
    ui_toast(again, 3000);
}

int press_twice(uint32_t *armed, const char *again)
{
    uint32_t now = lv_tick_get();
    if (pressed_again(armed, now)) return 1;
    press_arm(armed, now, again);
    return 0;
}

void uninstall_ok(int sel)
{
    if (!S.hooks.uninstall_do) return;
    uninstall_look();
    switch (uninstall_row(sel)) {
    case UR_LOOK: S.hooks.uninstall_do(UI_UNI_CHECK); break;
    case UR_GO:                                     /* press twice */
        if (press_twice(&S.uni_armed, "Press again to uninstall Fathom")) S.hooks.uninstall_do(UI_UNI_APPLY);
        break;
    case UR_STATUS:
        if (S.uni.state == UI_UNI_FAILED) failure_toast(S.uni.need_mb, S.uni.message);   /* (whole, if the row cuts it) */
        break;
    default: break;
    }
    ui_uninstall_changed();
}

/* "Needed by your library": the next pack it needs that isn't there is asked
 * for (one is fetched at a time); none left, or one failed: that's all. */
static void packs_all_next(void)
{
    int at[UI_MAX_PACKS], n = packs_needed(at);
    for (int j = 0; j < n && S.packs_all; j++) {
        if (S.packs[at[j]].state == UI_PACK_GETTING) return;            /* (one under way) */
        if (S.packs[at[j]].state == UI_PACK_FAILED) S.packs_all = 0;
    }
    for (int j = 0; j < n && S.packs_all; j++)
        if (S.packs[at[j]].state == UI_PACK_ABSENT) { S.hooks.packs_do(at[j], UI_PACK_GET); return; }
    S.packs_all = 0;
}

/* Language packs, OK on a row. A pack: download it; cancel the download; or,
 * twice within 3 s, remove it. */
void packs_ok(int sel)
{
    if (!S.hooks.packs_do) return;
    pack_row_t r[PACK_ROWS];
    int n = packs_rows(r);
    if (sel < 0 || sel >= n) return;
    switch (r[sel].kind) {
    case PR_NEEDED: {                              /* everything the library needs; again: the one under way cancelled */
        int at[UI_MAX_PACKS], k = packs_needed(at), getting = packs_getting();
        if (getting >= 0) {
            S.packs_all = 0;
            S.hooks.packs_do(getting, UI_PACK_CANCEL);
            return;
        }
        for (int j = 0; j < k; j++)                /* (one that failed is tried again) */
            if (S.packs[at[j]].state == UI_PACK_FAILED) { S.packs_all = 1; S.hooks.packs_do(at[j], UI_PACK_GET); return; }
        S.packs_all = 1;
        packs_all_next();
        return;
    }
    case PR_SHARED: {                              /* the next pack that has them */
        int now = packs_first(), next = now;
        do next = (next + 1) % S.npacks;
        while (next != now && !(S.packs[next].han && S.packs[next].state == UI_PACK_THERE));
        if (next != now) S.hooks.packs_do(next, UI_PACK_FIRST);
        return;
    }
    case PR_HIDE: {                                /* the packs offered now aren't offered again; one the library comes to need later is */
        int at[UI_MAX_PACKS], k = packs_offered(at);
        char ids[UI_MAX_PACKS * 13] = "";
        snprintf(ids, sizeof ids, "%s", settings_get("packs.ignored", ""));
        for (int j = 0; j < k; j++) {
            const char *pack = S.packs[at[j]].id;
            if (!pack[0] || id_listed(ids, pack)) continue;
            size_t len = strlen(ids);
            snprintf(ids + len, sizeof ids - len, "%s%s", len ? "," : "", pack);
        }
        settings_set("packs.ignored", ids);
        settings_save();
        ui_packs_changed(0);                       /* (the row goes, and Home's with it) */
        ui_toast("Still in Settings > Interface > Language packs", 3000);
        return;
    }
    default: break;
    }
    int pack = r[sel].pack;
    switch (S.packs[pack].state) {
    case UI_PACK_GETTING:
        S.packs_all = 0;                           /* (cancelled by hand: the rest aren't fetched either) */
        S.hooks.packs_do(pack, UI_PACK_CANCEL);
        break;
    case UI_PACK_THERE: {
        uint32_t now = lv_tick_get();
        if (S.pack_armed_i == pack && pressed_again(&S.pack_armed, now)) {    /* (the same pack, twice) */
            S.hooks.packs_do(pack, UI_PACK_REMOVE);
            ui_toast("Removed", 1500);            /* (in place of "Press again...", still up: seen on the H2) */
        } else {
            S.pack_armed_i = pack;
            press_arm(&S.pack_armed, now ? now : 1, "Press again to remove it");   /* (armed at tick 0 too) */
        }
        break;
    }
    default: S.hooks.packs_do(pack, UI_PACK_GET); break;
    }
}

void ui_packs_changed(int drawn)
{
    /* the page's selected row, as it is before anything changes (below) */
    level_t *top = &S.stack[S.depth - 1];
    pack_row_t on = {-1, -1};
    if (top->kind == L_PACKS) {
        pack_row_t r[PACK_ROWS];
        int n = packs_rows_now(r);
        if (top->sel >= 0 && top->sel < n) on = r[top->sel];
    }
    /* a download that has just failed: why, once */
    ui_pack_t was[UI_MAX_PACKS];
    int nwas = S.npacks;
    memcpy(was, S.packs, sizeof was);
    packs_look();
    for (int i = 0; i < S.npacks; i++)
        if (S.packs[i].state == UI_PACK_FAILED && S.packs[i].message[0] &&
            (i >= nwas || was[i].state != UI_PACK_FAILED || strcmp(was[i].message, S.packs[i].message)))
            ui_toast(S.packs[i].message, 3500);
    if (S.packs_all) packs_all_next();            /* (one has come: the next the library needs) */
    if (drawn) {
        lv_obj_invalidate(lv_screen_active());
        lv_obj_invalidate(lv_layer_top());
    }
    home_sync();                                  /* (a pack came, or the library's names changed: Home's offer with it) */
    level_t *l = &S.stack[S.depth - 1];
    if (S.now_playing_view) return;
    if (l->kind == L_PACKS) {
        /* A row came or went (what the library needs, Hide): the highlight stays
         * on the row it was on, wherever that is now; on the last, if it's gone. */
        pack_row_t r[PACK_ROWS];
        int n = packs_rows(r), sel = l->sel;
        for (int i = 0; i < n; i++)
            if (r[i].kind == on.kind && r[i].pack == on.pack) l->sel = i;
        if (l->sel >= n) l->sel = n - 1;
        if (l->sel < 0) l->sel = 0;
        render(l->sel != sel ? R_SNAP : R_CONTENT);
    } else if (l->kind == L_INTERFACE || l->kind == L_HOME || drawn) {
        render(R_CONTENT);
    }
}

void page_changed(list_kind_t kind, int how)
{
    level_t *l = &S.stack[S.depth - 1];
    if ((l->kind != kind && !((how & PC_QUICK) && l->kind == L_QUICK)) || S.now_playing_view) return;
    int n = list_count(l), sel = l->sel;      /* (list_count reads the page's state again) */
    if (l->sel >= n) l->sel = n - 1;
    if ((how & PC_FLOOR) && l->sel < 0) l->sel = 0;
    render((how & PC_SNAP) && l->sel != sel ? R_SNAP : R_CONTENT);
}

void ui_uninstall_changed(void)
{
    uninstall_look();
    uninstall_overlay();
    page_changed(L_UNINSTALL, PC_SNAP | PC_FLOOR);   /* (the list got shorter under the selection: it moves) */
}

void ui_update_changed(void)
{
    update_look();
    update_overlay();
    page_changed(L_UPDATE, PC_SNAP);   /* (Try again: the list got shorter under the selection) */
}

void ui_set_radio_art(const uint16_t *px)
{
    if (px) {
        memcpy(S.art_px, px, sizeof S.art_px);
        np_art_fresh();
    }
    S.radio_art = px != NULL;
    logo_forget();                         /* (art_px holds the song's cover, or did: the station's logo read again when it's its turn) */
    if (S.now_playing_view && S.now.radio) render(R_CONTENT);
    else hdr_art_refresh();                /* (a header in the cover's colours, over a list) */
}

/* The toast with its text (translated already) in font, in the theme's look and place: its room
 * measured for that font */
static void toast_lay(const char *text, const lv_font_t *font)
{
    int pad = T()->popup.pad;                     /* (at the sides; above and below, 4/7 of it: 14 and 8) */
    lv_obj_set_style_pad_hor(S.toast, pad, 0);
    lv_obj_set_style_pad_ver(S.toast, pad * 4 / 7, 0);
    font = popup_font(font);
    popup_style(S.toast, S.toast_lbl, font);
    /* One line when it fits the screen (with its margins), else wrapped and
     * centred on as many lines as it takes. */
    int32_t maxw = lv_obj_get_width(lv_layer_top()) - 2 * 12 - 2 * pad;
    lv_point_t sz;
    lv_text_get_size(&sz, text, font, lv_obj_get_style_text_letter_space(S.toast_lbl, 0), 0, LV_COORD_MAX,
                     LV_TEXT_FLAG_NONE);
    lv_label_set_long_mode(S.toast_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(S.toast_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(S.toast_lbl, sz.x > maxw ? maxw : LV_SIZE_CONTENT);
    if (text != lv_label_get_text(S.toast_lbl)) lv_label_set_text(S.toast_lbl, text);
    popup_place(S.toast);
}

void toast_show(const char *text, int ms, const lv_font_t *font)
{
    text = tr(text);
    if (!S.toast) {
        S.toast = box(lv_layer_top(), 0, 0, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        S.toast_lbl = lv_label_create(S.toast);
    }
    g_toast_sub = font == S.f->sub;
    toast_lay(text, font);
    lv_obj_remove_flag(S.toast, LV_OBJ_FLAG_HIDDEN);
    /* (over the update's screen, which is on the same layer and made after it:
     * "Charge the player to 15 %" at Install was drawn underneath) */
    if (S.upd_ov) lv_obj_move_foreground(S.toast);
    /* ms 0: held until <Back> (key_do), for what takes a while to read */
    S.toast_held = ms <= 0;
    if (S.toast_held) {
        if (S.toast_timer) lv_timer_delete(S.toast_timer);
        S.toast_timer = NULL;
    } else {
        popup_arm(&S.toast_timer, toast_hide, (uint32_t)ms);
        if (S.toast_timer) lv_timer_set_period(S.toast_timer, (uint32_t)ms);
    }
    S.help_shown = 0;
}

void ui_toast(const char *text, int ms) { toast_show(text, ms, S.f->body); }

/* ---------- level bar: a labelled bar over everything (brightness) ---------- */

static void level_hide(lv_timer_t *t)
{
    (void)t;
    if (S.lvl) lv_obj_add_flag(S.lvl, LV_OBJ_FLAG_HIDDEN);
    S.lvl_timer = NULL;
}

void ui_level(const char *text, int value, int max, const char *value_text)
{
    const theme_t *t = T();
    if (!S.lvl) {
        S.lvl = box(lv_layer_top(), 0, 0, 220, 64);
        S.lvl_lbl = lv_label_create(S.lvl);
        S.lvl_bar = lv_bar_create(S.lvl);
        lv_obj_set_size(S.lvl_bar, 188, 12);
        lv_obj_align(S.lvl_lbl, LV_ALIGN_TOP_LEFT, 16, 8);
        lv_obj_align(S.lvl_bar, LV_ALIGN_BOTTOM_LEFT, 16, -12);
    }
    popup_style(S.lvl, S.lvl_lbl, popup_font(S.f->meta));
    /* (its track and its lit part: the theme's [popup] bar_bg and bar_color, else the background and the accent) */
    bar_style(S.lvl_bar, popup_rgb(t->popup.has_bar_bg, t->popup.role_bar_bg, t->popup.bar_bg, t->bg));
    lv_obj_set_style_bg_color(S.lvl_bar, C(popup_rgb(t->popup.has_bar_color, t->popup.role_bar_color, t->popup.bar_color, t->signal)), LV_PART_INDICATOR);
    lv_bar_set_range(S.lvl_bar, 0, max);
    lv_bar_set_value(S.lvl_bar, value, LV_ANIM_OFF);
    if (value_text) lv_label_set_text_fmt(S.lvl_lbl, "%s  %s", tr(text), value_text);
    else lv_label_set_text_fmt(S.lvl_lbl, "%s  %d / %d", tr(text), value, max);
    lv_obj_remove_flag(S.lvl, LV_OBJ_FLAG_HIDDEN);
    popup_place(S.lvl);
    /* one overlay at a time: the toast put away, with its timer and its hold (only hidden, one
     * held until <Back> took the next <Back> for itself, with nothing on the screen to put away;
     * a help it hid: the next Menu isn't "put it away") */
    if (S.toast && !lv_obj_has_flag(S.toast, LV_OBJ_FLAG_HIDDEN)) toast_hide(NULL);
    S.help_shown = 0;
    popup_arm(&S.lvl_timer, level_hide, 1200);
}

void ui_volume(int value, int max, int cdb, const char *text, int shown)
{
    int same = value == S.vol_value && max == S.vol_max && cdb == S.vol_cdb;
    S.vol_cdb = value < 0 ? UI_VOLUME_NO_DB : cdb;
    S.vol_value = value < 0 || max <= 0 ? -1 : value > max ? max : value;
    S.vol_max = max;
    if (!same) {                              /* (a {volume}, a knob turned, a bar) */
        if (S.header) render_header_status();
        if (S.now_playing_view) render_np();
        else foot_refresh();                  /* (under a list: it lagged until the next second) */
    }
    /* turned by the user: Fathom's pop-up says so, but not over a Now Playing that
     * shows the volume itself ([screen] volume = layout) */
    if (shown && !(S.now_playing_view && g_np_layout.own_volume))
        ui_level("Volume", value < 0 ? 0 : value, max, text);
}

int ui_test_level_shown(void) { return S.lvl && !lv_obj_has_flag(S.lvl, LV_OBJ_FLAG_HIDDEN); }
int ui_test_uninstall_screen(void) { return S.uni_ov != NULL; }
