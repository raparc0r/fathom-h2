/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Scrolling: the wheel's steps and the initial shown in a fast spin, long texts that scroll, and a wheel run timed. */
#include "ui/ui_internal.h"

/* ---------- a run of the wheel, timed (`touch /tmp/fathom-scroll`) ---------- */

struct scroll_timing g_scroll;

static void scroll_refr(lv_event_t *e)
{
    if (!g_scroll.on) return;
    long t = (long)clock_us();
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_REFR_START) { g_scroll.refr_t0 = t; return; }
    if (c != LV_EVENT_RENDER_READY || !g_scroll.refr_t0) return;
    long f = t - g_scroll.refr_t0;
    g_scroll.refr_t0 = 0;
    g_scroll.frame_sum += f;
    if (f > g_scroll.frame_max) g_scroll.frame_max = f;
    long g = g_scroll.last_frame ? t - g_scroll.last_frame : 0;
    /* (only while steps come: after the last, the letter of a fast spin hides 700 ms on, a
     * frame of its own that read as a half-second pause in every fast spin) */
    if (g > g_scroll.gap && g < 700000 && t - g_scroll.last_key < 200000) {
        g_scroll.gap = g;
        g_scroll.gap_at = g_scroll.frames;
    }
    g_scroll.last_frame = g_scroll.last = t;
    g_scroll.frames++;
}

static void scroll_report(void)
{
    lv_display_t *d = lv_display_get_default();
    if (d) {
        lv_display_remove_event_cb_with_user_data(d, scroll_refr, NULL);
    }
    if (g_scroll.watch) lv_timer_delete(g_scroll.watch);
    g_scroll.watch = NULL;
    g_scroll.on = 0;
    long span = (g_scroll.last - g_scroll.t0) / 1000;
    unsigned hits, asks;
    ui_font_pair_stats(&hits, &asks);
    fprintf(stderr, "scroll: %d steps, %d frames in %ld ms (%.1f a second); a frame made in %ld ms on average, "
                    "%ld at most; longest gap while turning %ld ms (before frame %d); a step's own work %ld ms on average, %ld at most; "
                    "longest on the UI's thread: %s %ld ms; a step's rows: %ld ms (their words %ld, pictures %ld); "
                    "rows filled %d times, moved %d; waited for the screen %ld ms, asleep %ld ms; "
                    "characters asked %u, %u %% of them kept\n",
            g_scroll.keys, g_scroll.frames, span, span > 0 ? g_scroll.frames * 1000.0 / span : 0.0,
            g_scroll.frames ? g_scroll.frame_sum / g_scroll.frames / 1000 : 0, g_scroll.frame_max / 1000,
            g_scroll.gap / 1000, g_scroll.gap_at, g_scroll.keys ? g_scroll.key_sum / g_scroll.keys / 1000 : 0, g_scroll.key_max / 1000,
            g_scroll.took_what ? g_scroll.took_what : "-", g_scroll.took_us / 1000,
            g_scroll.keys ? g_scroll.fill_us / g_scroll.keys / 1000 : 0, g_scroll.keys ? g_scroll.words_us / g_scroll.keys / 1000 : 0,
            g_scroll.keys ? g_scroll.pics_us / g_scroll.keys / 1000 : 0,
            g_scroll.refills, g_scroll.shifts, g_scroll.screen_us / 1000, g_scroll.sleep_us / 1000,
            asks - g_scroll.asks0, asks > g_scroll.asks0 ? (unsigned)((hits - g_scroll.hits0) * 100ull / (asks - g_scroll.asks0)) : 0);
}

void ui_waited(int what, long us)
{
    if (!g_scroll.on) return;
    if (what == UI_WAIT_SCREEN) g_scroll.screen_us += us;
    else g_scroll.sleep_us += us;
}

static void scroll_watch(lv_timer_t *tm)
{
    (void)tm;
    if ((long)clock_us() - g_scroll.last >= 700000) scroll_report();
}

/* A wheel step on a list (us: its own work), from ui_key */
void scroll_timing_key(long us)
{
    long t = (long)clock_us();
    if (g_scroll.on && t - us - g_scroll.last >= 700000) scroll_report();   /* (the watch didn't run meanwhile: the UI slept) */
    if (!g_scroll.on) {
        if (access("/tmp/fathom-scroll", F_OK) != 0) return;
        lv_display_t *d = lv_display_get_default();
        lv_timer_t *w = lv_timer_create(scroll_watch, 100, NULL);
        if (!d || !w) { if (w) lv_timer_delete(w); return; }
        memset(&g_scroll, 0, sizeof g_scroll);
        ui_font_pair_stats(&g_scroll.hits0, &g_scroll.asks0);
        g_scroll.on = 1;
        g_scroll.watch = w;
        g_scroll.t0 = t - us;
        lv_display_add_event_cb(d, scroll_refr, LV_EVENT_REFR_START, NULL);
        lv_display_add_event_cb(d, scroll_refr, LV_EVENT_RENDER_READY, NULL);
    }
    g_scroll.keys++;
    g_scroll.key_sum += us;
    if (us > g_scroll.key_max) g_scroll.key_max = us;
    g_scroll.last = g_scroll.last_key = t;
}

/* ---------- fast scrolling ----------
 * Wheel steps less than 80 ms apart build up speed in long lists: 1 row, then
 * 3, 8 and 20 per step. While it goes fast through an alphabetical list, the
 * initial of where you are shows in the middle of the screen. */

int wheel_step(int n)
{
    uint32_t now = lv_tick_get();
    S.wheel_streak = now - S.wheel_last < 80 ? S.wheel_streak + 1 : 0;
    S.wheel_last = now;
    if (n <= 40) return 1;
    return S.wheel_streak < 6 ? 1 : S.wheel_streak < 16 ? 3 : S.wheel_streak < 30 ? 8 : 20;
}

/* A list that goes round (display.wrap): the library's own lists as Home opens them */
int wraps(const level_t *l)
{
    if (!settings_get_int("display.wrap", UI_WRAP_DEFAULT) || S.depth != 2 || l != &S.stack[1] || S.stack[0].kind != L_HOME)
        return 0;
    switch (l->kind) {
    case L_ALBUMS: case L_ARTISTS: case L_ALBUM_ARTISTS: case L_SONGS: case L_PLAYLISTS: case L_GENRES:
    case L_COMPOSERS: case L_YEARS: case L_FOLDER: case L_FAVOURITES: case L_RECENT_ADDED:
        return 1;
    default:
        return 0;
    }
}

static int alphabetical(list_kind_t k)
{
    return k == L_ALBUMS || k == L_ARTISTS || k == L_ALBUM_ARTISTS || k == L_SONGS || k == L_PLAYLISTS ||
           k == L_FAVOURITES || k == L_GENRES || k == L_COMPOSERS;
}

static void initial_hide(lv_timer_t *t)
{
    (void)t;
    if (S.letter) lv_obj_add_flag(S.letter, LV_OBJ_FLAG_HIDDEN);
    S.letter_timer = NULL;
}

/* The letter row i sorts under ("The Beatles" under B, digits under #): 1 to
 * 26 for A to Z, 0 for "#". */
int row_initial(const level_t *l, int i)
{
    char main[256], meta[32];
    int playing;
    list_item(l, i, main, sizeof main, meta, sizeof meta, &playing);
    /* as the library sorts it (punctuation, "the " but for songs, accents: Łona under L), so the
     * letter agrees with the order and the rows under one letter are together */
    char key[16];
    library_sort_key(main, l->kind != L_SONGS && l->kind != L_FAVOURITES, key, sizeof key);
    return key[0] >= 'a' && key[0] <= 'z' ? key[0] - 'a' + 1 : 0;
}

/* The first row of the letter row i is under, and the first of the next
 * letter (the last row, if there is none): the rows under a letter are
 * together, so a few rows are looked at, not all of them. */
int letter_first(const level_t *l, int i)
{
    int a = row_initial(l, i), lo = i, hi, step = 1;
    while ((hi = lo - step) >= 0 && row_initial(l, hi) == a) { lo = hi; step *= 2; }
    if (hi < -1) hi = -1;
    while (lo - hi > 1) {
        int mid = (lo + hi) / 2;
        if (row_initial(l, mid) == a) lo = mid; else hi = mid;
    }
    return lo;
}

int letter_next(const level_t *l, int i)
{
    int n = list_count(l), a = row_initial(l, i), lo = i, hi, step = 1;
    while ((hi = lo + step) < n && row_initial(l, hi) == a) { lo = hi; step *= 2; }
    if (hi > n) hi = n;
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (row_initial(l, mid) == a) lo = mid; else hi = mid;
    }
    return hi < n ? hi : n - 1;
}

/* The letter the selected row sorts under, shown for a moment over the list. */
void show_initial(const level_t *l)
{
    if (!alphabetical(l->kind) || l->sel >= list_count(l)) return;
    int a = row_initial(l, l->sel);
    char letter[4] = "#";
    if (a) { letter[0] = (char)('A' + a - 1); letter[1] = 0; }

    /* (at every turn of the wheel: styled, placed and its letter laid out only when
     * one of them changes, each of those having LVGL lay it out and draw it again) */
    static int styled;                     /* the theme it is in (S.theme_gen + 1; 0: none yet) */
    if (!S.letter) {
        S.letter = box(lv_layer_top(), 0, 0, 72, 72);
        S.letter_lbl = lv_label_create(S.letter);
        lv_obj_center(S.letter_lbl);
        styled = 0;
    }
    int restyle = styled != S.theme_gen + 1;
    if (restyle) {
        lv_obj_align(S.letter, LV_ALIGN_CENTER, 0, AREA_DY - 4);   /* (the list's middle, a little higher: 10 px under the screen's) */
        popup_style(S.letter, S.letter_lbl, S.f->title);
        styled = S.theme_gen + 1;
    }
    if (restyle || !text_is(S.letter_lbl, letter)) {
        set_text(S.letter_lbl, letter);
        lv_obj_center(S.letter_lbl);
    }
    show(S.letter, 1);
    popup_arm(&S.letter_timer, initial_hide, 700);
}

/* ---------- scrolling long text ----------
 * After a 1 s pause, the selected row, the header title and Now Playing's
 * artist and album lines scroll back and forth if they don't fit, resting
 * 2 s at each end, twice; then they rest cut with "..." (scrolling on, the
 * screen was redrawn 40 times a second for as long as it stayed lit). Any
 * key puts them back (ellipsis) and restarts the wait; a text of a layout
 * that changes meanwhile (a new song) has its two passes too. */

/* Its passes done: cut with "..." again (LVGL has taken the animation off its list) */
static void marquee_done(lv_anim_t *a)
{
    lv_label_set_long_mode(a->var, LV_LABEL_LONG_DOT);
}

/* LVGL takes the delays at each end of a long-mode scroll, its repeats and
 * what to do at its end from the label's "anim" style: a template animation. */
void marquee_calm(lv_obj_t *l)
{
    static lv_anim_t tmpl;
    static int ready;
    if (!ready) {
        lv_anim_init(&tmpl);
        lv_anim_set_repeat_count(&tmpl, MARQUEE_PASSES);
        lv_anim_set_completed_cb(&tmpl, marquee_done);
        lv_anim_set_playback_delay(&tmpl, MARQUEE_REST_MS);   /* at the end of the text */
        lv_anim_set_repeat_delay(&tmpl, MARQUEE_REST_MS);     /* back at the start */
        ready = 1;
    }
    lv_obj_set_style_anim(l, &tmpl, 0);
}

void marquee_set(int on)
{
    if (ui_covered()) on = 0;              /* (a screen over everything: what is under it rests) */
    for (int r = 0; r < SLOTS; r++)
        if (lv_label_get_long_mode(S.row_lbl[r]) != LV_LABEL_LONG_DOT) lv_label_set_long_mode(S.row_lbl[r], LV_LABEL_LONG_DOT);
    lay_marquee(&S.hdr_view, on && !S.hdr_off);   /* (hidden: Now Playing has the whole screen) */
    /* Now Playing's lines only while it shows: hidden, they'd scroll on unseen, 60 times a second */
    lay_marquee(&S.np_view, on && S.now_playing_view);
    lay_marquee(&S.foot_view, on && S.foot_on && !S.now_playing_view);   /* (the footer's, under a list) */
    /* (no row under a cover flow: they are another list's, covered: one scrolled on there unseen) */
    const level_t *top = &S.stack[S.depth - 1];
    int slot = on && !S.now_playing_view && !flow_on(top) && !g_tiles.on && !grid_shown() && list_count(top) > 0 ? slot_under_pill() : -1;
    tiles_marquee(on && !S.now_playing_view);   /* (Home's tiles: the selected one's name) */
    grid_marquee(on && !S.now_playing_view);    /* (the albums' grid: the selected album's) */
    if (slot >= 0 && slot < SLOTS && !S.line_on[slot]) lv_label_set_long_mode(S.row_lbl[slot], LV_LABEL_LONG_SCROLL);
    for (int r = 0; r < SLOTS; r++)   /* album rows: title and artist as one line */
        if (S.line_on[r]) line_scroll(r, r == slot);
}

int ui_test_row_scrolls(void)
{
    for (int r = 0; r < SLOTS; r++)
        if (lv_label_get_long_mode(S.row_lbl[r]) == LV_LABEL_LONG_SCROLL || lv_anim_get(S.row_line[r], line_scroll_cb)) return 1;
    return 0;
}

static void marquee_fire(lv_timer_t *t)
{
    if (!S.asleep) marquee_set(1);   /* (the screen off: nothing scrolls unseen) */
    lv_timer_pause(t);      /* once per pause: re-armed by the next key */
}

void marquee_arm(void)
{
    marquee_set(0);
    if (!S.marquee_timer) {
        S.marquee_timer = lv_timer_create(marquee_fire, 1000, NULL);
        lv_timer_set_repeat_count(S.marquee_timer, -1);
    }
    lv_timer_reset(S.marquee_timer);
    lv_timer_resume(S.marquee_timer);
}
