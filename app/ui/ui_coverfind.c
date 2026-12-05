/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Find cover: an album's covers found online, its screen and its keys, and Find missing covers. */
#include "ui/ui_internal.h"

/* Find cover's picture: its pixels made the first time one shows (a
 * LIB_ART_LARGE square), and given back with the screen (pop_level). 0, -1. */
static int cf_px_make(void)
{
    if (!S.cf_px) S.cf_px = malloc((size_t)LIB_ART_LARGE * LIB_ART_LARGE * sizeof *S.cf_px);
    S.cf_dsc.data = (const uint8_t *)S.cf_px;
    return S.cf_px ? 0 : -1;
}

void cf_px_free(void)
{
    if (!S.cf_px) return;
    lv_image_cache_drop(&S.cf_dsc);
    show(S.cf_img, 0);                             /* (shown again by render_cf with its next picture) */
    free(S.cf_px);
    S.cf_px = NULL;
    S.cf_dsc.data = NULL;
}

/* Find cover's title in the theme's title font, or (a status, `small`) in its smaller one where
 * the title's can't hold it in the label's 64 px: Pixel Pastel's "Nothing found" is two lines of
 * its 3x pixel letters, taller than that, and read "Nothing fo..." (the other themes' statuses
 * fit on a line, as before) */
static void cf_title_font(const char *text, int small)
{
    const lv_font_t *f = S.f->title;
    if (small) {
        lv_point_t sz;
        lv_text_get_size(&sz, text, f, lv_obj_get_style_text_letter_space(S.cf_title, 0),
                         lv_obj_get_style_text_line_space(S.cf_title, 0), lv_obj_get_style_width(S.cf_title, 0),
                         LV_TEXT_FLAG_NONE);
        if (sz.y > lv_obj_get_style_height(S.cf_title, 0)) f = S.f->sub;
    }
    if (lv_obj_get_style_text_font(S.cf_title, 0) != f) lv_obj_set_style_text_font(S.cf_title, f, 0);
}

/* (the checks: Find cover's title, its text; *fits: all of it shown in its label, not cut;
 * *small: in a smaller font than the theme's title) */
const char *ui_test_cf_title(int *fits, int *small)
{
    const lv_font_t *f = lv_obj_get_style_text_font(S.cf_title, 0);
    const char *text = lv_label_get_text(S.cf_title);
    lv_point_t sz;
    lv_text_get_size(&sz, text, f, lv_obj_get_style_text_letter_space(S.cf_title, 0),
                     lv_obj_get_style_text_line_space(S.cf_title, 0), lv_obj_get_style_width(S.cf_title, 0),
                     LV_TEXT_FLAG_NONE);
    if (fits) *fits = sz.y <= lv_obj_get_style_height(S.cf_title, 0);
    if (small) *small = f != S.f->title;
    return text;
}

/* Find cover: the match shown, its picture (or why there's none), and what OK does */
void render_cf(void)
{
    int n = 0, st = cf_find_state(&n);
    cf_match_t m;
    memset(&m, 0, sizeof m);
    if (S.cf_k >= n) S.cf_k = n ? n - 1 : 0;
    if (st == 1 && n) cf_px_make();
    int pic = st == 1 && n ? cf_find_show(S.cf_k, &m, S.cf_px) : -1;
    if (pic == 1 && !S.cf_px) pic = 0;             /* (no memory for its picture yet: as if on its way) */
    S.cf_drawn = (st + 2) | (n << 3) | ((pic + 2) << 8) | (S.cf_k << 11);
    char meta[32] = "", hint[96], head[136];
    snprintf(head, sizeof head, "\xe2\x80\xb9 %s", S.stack[S.depth - 1].title);   /* "‹ Album" */
    hdr_title(head);
    if (pic == 1) {
        lv_image_cache_drop(&S.cf_dsc);            /* same descriptor, new pixels */
        lv_image_set_src(S.cf_img, &S.cf_dsc);
        lv_obj_invalidate(S.cf_img);
    }
    show(S.cf_img, pic == 1);
    if (st == 1 && n) {
        cf_title_font(m.title, 0);
        set_text(S.cf_title, m.title);
        set_text(S.cf_artist, m.artist);
        if (m.year) snprintf(meta, sizeof meta, "%d", m.year);
        set_text(S.cf_meta, meta);
        char src[64];
        tr_fill(src, sizeof src, "Source: %s", m.source == CF_APPLE ? "Apple" : "MusicBrainz", NULL);
        set_text(S.cf_note, pic == -2 ? tr("Couldn't fetch it") : src);
        snprintf(hint, sizeof hint, "%d / %d  %s", S.cf_k + 1, n,
                 tr(pic == 1 ? "<Play>: use this cover" : pic == 0 ? "Fetching its picture\xE2\x80\xA6"
                    : pic == -2 ? "<Play> tries again" : "No picture"));
        set_text(S.cf_hint, hint);
    } else {
        const char *status = st == 0 ? tr("Looking\xE2\x80\xA6") : st == -2 ? tr("Couldn't look it up") : tr("Nothing found");
        cf_title_font(status, 1);
        set_text(S.cf_title, status);
        set_text(S.cf_artist, "");
        set_text(S.cf_meta, "");
        set_text(S.cf_note, st == -2 ? tr("No network, or no answer") : "");
        set_text(S.cf_hint, st == 0 ? "" : tr("<Back>: done"));
    }
}

/* ---------- covers found online (net/coverfind.h) ---------- */

/* Wi-Fi up (1); else asked to turn it on, or why not said (0) */
static int cover_net(int then) { return net_or_ask(then, "Finding covers needs Wi-Fi"); }

/* An album's cover changed: its rows and Now Playing drawn again (and the
 * cover flow's covers read again, one it had a cover for too: another found,
 * or removed; the flow drawn once: covers_reset(1) and then flow_forget(1)
 * drew it twice) */
void cover_changed(int64_t album)
{
    covers_reset(2);
    if (S.now.active && !S.now.radio && !S.now.podcast && S.now.track.album_id == album) load_art();
}

/* Context menu > Find cover: its matches, shown one at a time */
void cover_find_open(int64_t album, int from_np)
{
    lib_album_t a;
    if (!S.lib || library_album_info(S.lib, album, &a)) return;
    if (!a.title[0]) { ui_toast("It has no album name to look for", 2500); return; }
    if (stack_full() || !cover_net(WT_NONE)) return;
    if (cf_find(&a)) { ui_toast("Can't look covers up here", 2000); return; }
    S.cf_album = album;
    S.cf_k = 0;
    S.cf_drawn = -1;
    if (!push(L_COVER_FIND, a.title, 0)) { cf_find_close(); return; }   /* (titled with the album: what's looked for) */
    S.stack[S.depth - 1].back_to_np = from_np;
}

void cover_find_key(ui_key_t k)
{
    int n = 0, st = cf_find_state(&n);
    switch (k) {
    case UI_KEY_UP: if (S.cf_k > 0) S.cf_k--; break;
    case UI_KEY_DOWN: if (S.cf_k + 1 < n) S.cf_k++; break;
    case UI_KEY_OK: {
        if (st != 1 || !n) break;
        int pic = cf_find_show(S.cf_k, NULL, NULL);
        if (pic == -2) { cf_find_retry(S.cf_k); break; }   /* (couldn't be fetched: again) */
        if (pic != 1) break;
        uint16_t *small = malloc((size_t)LIB_ART_SMALL * LIB_ART_SMALL * sizeof *small);
        int bad = !small || cf_px_make() || cf_find_keep(S.cf_k, S.cf_px, small) ||
                  library_store_found_cover(S.lib, S.cf_album, S.cf_px, small);
        free(small);
        if (bad) {
            ui_toast("Couldn't save the cover", 2500);
            break;
        }
        int64_t album = S.cf_album;
        cf_find_close();
        pop();
        cover_changed(album);
        ui_toast("Cover saved", 1500);
        break;
    }
    default: break;
    }
}

/* Settings > Library > Find missing covers (or, under way, stop) */
void covers_find_all(void)
{
    cf_batch_t b;
    cf_batch_status(&b);
    if (b.running) { cf_batch_stop(); ui_toast("Stopped", 1500); return; }
    if (!S.lib) return;
    lib_album_t *list = NULL;
    int n = library_albums_without_cover(S.lib, &list);
    if (n == 0) ui_toast("Every album has a cover", 2000);
    else if (n > 0 && cover_net(WT_OK)) {
        if (cf_batch(list, n)) ui_toast("Can't look covers up here", 2000);
        else {
            char msg[96];
            tr_num(msg, sizeof msg, n == 1 ? "Looking for %s cover" : "Looking for %s covers", n);
            ui_toast(msg, 2000);
        }
    }
    free(list);
}

/* Every 100 ms: a find's answers and pictures as they come; the batch's
 * covers stored, and how it went said when it's done. 1 while waiting. */
int cf_poll(void)
{
    int64_t album;
    int stored = 0, playing = 0;
    /* (the thumbnails' buffers only while there are some to take; without
     * memory for them, taken at a later poll) */
    uint16_t *large = NULL, *small = NULL;
    if (S.lib && cf_batch_pending()) {
        large = malloc((size_t)LIB_ART_LARGE * LIB_ART_LARGE * sizeof *large);
        small = malloc((size_t)LIB_ART_SMALL * LIB_ART_SMALL * sizeof *small);
    }
    while (S.lib && large && small && cf_batch_take(&album, large, small)) {
        /* (only over no cover: one of its own may have come with a rescan
         * while the batch ran, and a found one would then go ahead of it) */
        if (library_album_cover(S.lib, album) == LIB_COVER_NONE && library_store_found_cover(S.lib, album, large, small) == 0) {
            stored = 1;
            if (S.now.active && S.now.track.album_id == album) playing = 1;
        }
    }
    free(large);
    free(small);
    /* (the rows and the cover flow once for all those stored, Now Playing's if its album's is one:
     * cover_changed for it and then this, the flow was drawn three times over, its covers read again) */
    if (stored) covers_reset(1);
    if (playing && !S.now.radio && !S.now.podcast) load_art();
    cf_batch_t b;
    cf_batch_status(&b);
    if (b.seq != S.cf_batch_seq) {
        if (S.cf_batch_seq || b.seq > 1 || !b.running) {
            char msg[160];
            if (b.failed && !b.done) snprintf(msg, sizeof msg, "%s", tr(netclock_why("Couldn't reach MusicBrainz or Apple")));
            else if (b.total == 0) snprintf(msg, sizeof msg, "%s", tr("No covers to look for"));
            else {
                char f[48], u[48], z[48];
                tr_num(f, sizeof f, b.found == 1 ? "%s cover found" : "%s covers found", b.found);
                tr_num(u, sizeof u, "%s unsure", b.unsure);
                tr_num(z, sizeof z, "%s not found", b.none);
                snprintf(msg, sizeof msg, "%s, %s, %s", f, u, z);
            }
            ui_toast(msg, 4000);
        }
        S.cf_batch_seq = b.seq;
    }
    level_t *l = &S.stack[S.depth - 1];
    if (l->kind == L_LIBRARY && !S.now_playing_view && b.running) render(R_CONTENT);   /* (its count) */
    if (l->kind != L_COVER_FIND || S.now_playing_view) return b.running;
    int n = 0, st = cf_find_state(&n);
    int pic = st == 1 && n ? cf_find_show(S.cf_k, NULL, NULL) : -1;
    int k = S.cf_k >= n ? (n ? n - 1 : 0) : S.cf_k;
    int now = (st + 2) | (n << 3) | ((pic + 2) << 8) | (k << 11);
    if (now != S.cf_drawn) render(R_CONTENT);
    return st == 0 || pic == 0 || b.running;
}
