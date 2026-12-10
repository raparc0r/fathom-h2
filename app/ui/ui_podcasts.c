/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Podcasts: what's on the card and the rows it makes, and what Play and Menu do on a show or an episode. */
#include "ui/ui_internal.h"

/* ---------- Podcasts: what's on the card, and the rows (Home > Podcasts) ---------- */

#define POD_STATES 400

const char *pod_dir(void) { return podsync_dir(); }

/* The subscriptions, and an OPML file to offer */
static void pod_read_shows(void)
{
    if (!S.pod_shows) S.pod_shows = calloc(POD_MAX_SHOWS, sizeof *S.pod_shows);
    S.pod_n = S.pod_shows && pod_dir()[0] ? pod_shows_load(pod_dir(), S.pod_shows, POD_MAX_SHOWS) : 0;
    S.pod_ci = -1;
    for (int i = 0; i < S.pod_n; i++)
        if (!strcmp(S.pod_shows[i].id, S.pod_cur)) S.pod_ci = i;
    S.pod_opml[0] = '\0';
    if (S.hooks.podcast_opml && S.hooks.podcast_opml(S.pod_opml, sizeof S.pod_opml) != 1) S.pod_opml[0] = '\0';
}

/* The open show's episodes, where each was left, and which are on the card */
void pod_read_episodes(void)
{
    /* the episode selected (and a menu's), by key: a refresh puts a new one
     * first, so the places move; found again whoever reads the list again
     * (a refresh, the place kept every 15 s, Mark played) */
    char sel_key[sizeof S.stack / sizeof S.stack[0]][13] = {{0}};
    for (int d = 0; d < S.depth && S.pod_eps; d++) {
        level_t *k = &S.stack[d];
        if (k->kind == L_POD_SHOW && k->sel >= 0 && k->sel < S.pod_ne)
            snprintf(sel_key[d], sizeof sel_key[d], "%s", S.pod_eps[k->sel].key);
    }
    S.pod_ne = S.pod_nst = 0;
    if (S.pod_ci >= 0) {
        if (!S.pod_eps) S.pod_eps = calloc(POD_MAX_EPISODES, sizeof *S.pod_eps);
        if (!S.pod_st) S.pod_st = calloc(POD_STATES, sizeof *S.pod_st);
    }
    if (S.pod_ci >= 0 && S.pod_eps && S.pod_st) {
        const char *id = S.pod_shows[S.pod_ci].id;
        S.pod_ne = pod_episodes_load(pod_dir(), id, S.pod_eps, POD_MAX_EPISODES);
        S.pod_nst = pod_state_load(pod_dir(), id, S.pod_st, POD_STATES);
        for (int i = 0; i < S.pod_ne; i++) S.pod_on_card[i] = (unsigned char)pod_downloaded(pod_dir(), id, &S.pod_eps[i]);
    }
    for (int d = 0; d < S.depth; d++)
        for (int i = 0; sel_key[d][0] && i < S.pod_ne; i++)
            if (!strcmp(S.pod_eps[i].key, sel_key[d])) S.stack[d].sel = i;
    if (S.pod_ctx_key[0]) {                       /* an episode's menu: where it is now, or gone (-1) */
        int at = -1;
        for (int i = 0; i < S.pod_ne; i++)
            if (!strcmp(S.pod_eps[i].key, S.pod_ctx_key)) at = i;
        S.pod_ctx = at;
    }
}

void pod_free(void)
{
    /* (a search still under way: its answer isn't taken. Taken after
     * Podcasts was closed under it, by the update question's Check for
     * updates closing every level, a list of its shows, 29 KB, was made
     * again and held until Podcasts was opened and left once more.) */
    if (S.pod_search == 0) S.pod_search = -1;
    free(S.pod_shows);
    free(S.pod_eps);
    free(S.pod_st);
    free(S.pod_found);
    free(S.pod_found2);
    S.pod_found2 = NULL;
    S.pod_kept = 0;
    S.pod_shows = NULL;
    S.pod_eps = NULL;
    S.pod_st = NULL;
    S.pod_found = NULL;
    S.pod_n = S.pod_ne = S.pod_nst = S.pod_nf = 0;
    S.pod_ci = -1;
    S.pod_cur[0] = '\0';
}

/* What Podcasts holds in memory, in bytes (tests: none once it's left) */
size_t ui_test_pod_held(void)
{
    return (S.pod_shows ? POD_MAX_SHOWS * sizeof *S.pod_shows : 0) + (S.pod_eps ? POD_MAX_EPISODES * sizeof *S.pod_eps : 0) +
           (S.pod_st ? POD_STATES * sizeof *S.pod_st : 0) + (S.pod_found ? POD_SEARCH_MAX * sizeof *S.pod_found : 0) +
           (S.pod_found2 ? POD_SEARCH_MAX * sizeof *S.pod_found2 : 0);
}

/* "1.25x" */
void pod_speed_text(int pct, char *out, size_t cap)
{
    if (pct % 100 == 0) snprintf(out, cap, "%d\xC3\x97", pct / 100);
    else if (pct % 10 == 0) snprintf(out, cap, "%d.%d\xC3\x97", pct / 100, pct % 100 / 10);
    else snprintf(out, cap, "%d.%02d\xC3\x97", pct / 100, pct % 100);
}

/* The chapter of the episode playing at ms (-1: none) */
int pod_chapter_at(uint32_t ms)
{
    int c = -1;
    for (int i = 0; i < S.pod_nch; i++)
        if (S.pod_ch[i].start_ms <= ms) c = i;
    return c;
}

int pod_subscribed(const char *url)
{
    for (int i = 0; i < S.pod_n; i++)
        if (!strcmp(S.pod_shows[i].url, url)) return 1;
    return 0;
}

void pod_shows_row(int i, char *main, size_t mn, char *meta, size_t tn, int *playing)
{
    if (i == 0) {
        podsync_status_t st;
        podsync_status(&st);
        snprintf(main, mn, "%s", tr("Find podcasts"));
        if (st.refreshing) snprintf(meta, tn, "%s", tr("Checking"));
        return;
    }
    i--;
    if (!S.pod_n && !S.pod_opml[0]) {            /* none yet: how to add some */
        snprintf(main, mn, "%s", tr("Or an OPML file on the card"));
        return;
    }
    if (i < S.pod_n) {
        const pod_show_t *s = &S.pod_shows[i];
        snprintf(main, mn, "%s", s->title);
        if (s->latest > s->seen) snprintf(meta, tn, "%s", tr("New"));
        *playing = S.now.podcast && !strcmp(S.pod_play.id, s->id);
        return;
    }
    const char *b = strrchr(S.pod_opml, '/');
    tr_fill(main, mn, "Import %s", b ? b + 1 : S.pod_opml, NULL);
}

/* An episode: its title; how it stands (downloading, played, time left, new, its length) */
void pod_episode_row(int i, char *main, size_t mn, char *meta, size_t tn, int *playing)
{
    if (S.pod_ci < 0) return;
    const pod_show_t *s = &S.pod_shows[S.pod_ci];
    if (!S.pod_ne) {                      /* none: why */
        podsync_status_t st;
        podsync_status(&st);
        snprintf(main, mn, "%s", tr(st.refreshing ? "Reading its episodes\xE2\x80\xA6"
                                    : s->refreshed ? "No episodes" : "<Menu>: Check for new episodes"));
        return;
    }
    const pod_episode_t *e = &S.pod_eps[i];
    snprintf(main, mn, "%s", e->title);
    pod_state_t st;
    pod_state_find(S.pod_st, S.pod_nst, e->key, &st);
    int dl = podsync_download_state(s->id, e->key);
    uint32_t len = st.len_ms ? st.len_ms : (uint32_t)e->dur_s * 1000;
    if (dl == 0) snprintf(meta, tn, "%s", tr("Waiting"));
    else if (dl > 0) snprintf(meta, tn, "%d%%", dl);
    else if (st.played) snprintf(meta, tn, "%s", tr("Played"));
    else if (st.pos_ms && len > st.pos_ms) tr_num(meta, tn, "%s min left", (long)((len - st.pos_ms + 59999) / 60000));
    else if (e->date > S.pod_seen) snprintf(meta, tn, "%s", tr("New"));
    else if (len) tr_num(meta, tn, "%s min", (long)((len + 59999) / 60000));
    *playing = S.now.podcast && !strcmp(S.pod_play.id, s->id) && !strcmp(S.pod_play.key, e->key);
}

/* Find podcasts: a show found, or a line saying how the search goes */
void pod_found_row(int i, char *main, size_t mn, char *meta, size_t tn, int *playing)
{
    (void)playing;                             /* (a show found never plays from here) */
    if (S.pod_nf <= 0) {
        snprintf(main, mn, "%s", tr(S.pod_search == 0 ? "Searching\xE2\x80\xA6"
                                    : S.pod_search == -2 ? netclock_why("Couldn't reach the directory") : "No podcasts found"));
        return;
    }
    if (i >= S.pod_nf) return;
    snprintf(main, mn, "%s", S.pod_found[i].title);
    if (pod_subscribed(S.pod_found[i].url))   /* ("Added" alone: the playing mark beside it read as the show playing) */
        snprintf(meta, tn, "%s", tr("Added"));
}

/* ---------- Podcasts: what Play and Menu do ---------- */

/* The network can be used now; else say why, offer to turn on Wi-Fi, or wait
 * for it to connect (then: what to do once it has, WT_*): 0 */
int pod_net(int then) { return net_or_ask(then, "Podcasts need Wi-Fi for this"); }

/* The episode playing: where it is, kept on the card now and then (every 15 s
 * of playing, on a pause, when another one starts or it's left), and played
 * when it ends (or is left within its last 30 s). */
void pod_save_play(int played)
{
    if (!S.pod_play.key[0] || !pod_dir()[0]) return;
    if (S.pod_play.marked && !played) {          /* marked played as it plays: the card has it so */
        S.pod_play.saved = S.pod_play.pos;
        return;
    }
    pod_state_t st = {0};
    snprintf(st.key, sizeof st.key, "%s", S.pod_play.key);
    st.len_ms = S.pod_play.len;
    if (played || (S.pod_play.len > 60000 && S.pod_play.pos + 30000 > S.pod_play.len)) {
        st.played = 1;
        st.played_at = (int64_t)time(NULL);
        st.pos_ms = 0;
    } else {
        st.pos_ms = S.pod_play.pos;
    }
    pod_state_put(pod_dir(), S.pod_play.id, &st);
    S.pod_play.saved = S.pod_play.pos;   /* (where it was kept from: a played one's 0 isn't, or its last 30 s saved every second) */
    if (S.pod_ci >= 0 && !strcmp(S.pod_shows[S.pod_ci].id, S.pod_play.id)) pod_read_episodes();
}

/* 1 if it has just played to its end (kept as played) */
int pod_track(void)
{
    if (!S.player) return 0;
    uint32_t pos = 0, len = 0;
    const player_episode_t *e = player_episode(S.player, &pos, &len);
    if (player_episode_ended(S.player)) {       /* played to its end (said once) */
        S.pod_play.pos = 0;
        pod_save_play(1);
        return 1;
    }
    if (S.pod_play.key[0] && (!e || strcmp(e->key, S.pod_play.key) || strcmp(e->id, S.pod_play.id))) {
        pod_save_play(0);                         /* left (or another one started) */
        S.pod_play.key[0] = '\0';
    }
    if (!e) return 0;
    if (!S.pod_play.key[0]) {
        snprintf(S.pod_play.id, sizeof S.pod_play.id, "%s", e->id);
        snprintf(S.pod_play.key, sizeof S.pod_play.key, "%s", e->key);
        S.pod_play.saved = pos;
        S.pod_play.marked = 0;
        S.pod_play.told = 0;
    }
    /* A streamed one asked to start where it was left (picked, or Play while
     * stopped), whose server couldn't jump there (the player says, and where
     * it was to start: each start its own): it plays from its start, and the
     * place kept stays there until it's played past it (it was put back to
     * 0:00 within 15 s, the place lost). Said once a start. */
    uint32_t from = player_episode_start_missed(S.player);
    if (!from) S.pod_play.told = 0;
    else {
        if (S.pod_play.told != from && from >= 60000) {     /* (a minute in or less: not worth a word) */
            char at[16], msg[96];
            fmt_time(at, sizeof at, (int)(from / 1000), 0);
            tr_fill(msg, sizeof msg, "From the start: download it to go on from %s", at, NULL);
            ui_toast(msg, 3000);
        }
        S.pod_play.told = from;
        if (pos <= from) {
            S.pod_play.pos = S.pod_play.saved = from;
            return 0;
        }
    }
    S.pod_play.pos = pos;
    if (len) S.pod_play.len = len;
    uint32_t d = pos > S.pod_play.saved ? pos - S.pod_play.saved : S.pod_play.saved - pos;
    if (d >= 15000 || (!S.now.playing && d >= 1000)) pod_save_play(0);
    return 0;
}

void pod_play_episode(int i)
{
    if (!S.player || S.pod_ci < 0 || i < 0 || i >= S.pod_ne) return;
    const pod_show_t *s = &S.pod_shows[S.pod_ci];
    const pod_episode_t *e = &S.pod_eps[i];
    if (S.now.podcast && !strcmp(S.pod_play.id, s->id) && !strcmp(S.pod_play.key, e->key)) {
        if (!S.now.playing) player_pause(S.player, 0);   /* this one: go on with it */
        S.now_playing_view = 1;
        return;
    }
    pod_state_t st;
    pod_state_find(S.pod_st, S.pod_nst, e->key, &st);
    player_episode_t pe;
    memset(&pe, 0, sizeof pe);
    snprintf(pe.show, sizeof pe.show, "%s", s->title);
    snprintf(pe.title, sizeof pe.title, "%s", e->title);
    snprintf(pe.id, sizeof pe.id, "%s", s->id);
    snprintf(pe.key, sizeof pe.key, "%s", e->key);
    pe.len_ms = st.len_ms ? st.len_ms : (uint32_t)e->dur_s * 1000;
    pe.start_ms = st.played ? 0 : st.pos_ms;    /* (streamed too: from there, if its server can) */
    if (S.pod_on_card[i]) {
        pod_episode_path(pod_dir(), s->id, e, pe.path, sizeof pe.path);
    } else {
        if (!pod_net(WT_OK)) return;
        snprintf(pe.path, sizeof pe.path, "%s", e->url);
    }
    if (!pod_track() && S.pod_play.key[0])
        pod_save_play(0);                         /* the one playing: where it is now, not 15 s ago */
    S.pod_nch = S.pod_on_card[i] ? pod_chapters(pod_dir(), s->id, e, S.pod_ch, 64) : 0;
    snprintf(S.pod_ch_key, sizeof S.pod_ch_key, "%s", e->key);
    player_episode_play(S.player, &pe);
    snprintf(S.pod_play.id, sizeof S.pod_play.id, "%s", pe.id);
    snprintf(S.pod_play.key, sizeof S.pod_play.key, "%s", pe.key);
    S.pod_play.pos = S.pod_play.saved = pe.start_ms;
    S.pod_play.told = 0;
    S.pod_play.len = pe.len_ms;
    S.now_playing_view = 1;
}

void pod_open(void)
{
    pod_read_shows();
    push_ui(L_PODCASTS, "Podcasts", 0);
    S.stack[S.depth - 1].sel = S.pod_n ? 1 : 0;
    for (int i = 0; i < S.pod_n; i++)            /* the show playing selected */
        if (S.now.podcast && !strcmp(S.pod_shows[i].id, S.pod_play.id)) S.stack[S.depth - 1].sel = i + 1;
    /* the feeds last read over an hour ago: read again, with the network
     * already up. By the newest reading among them: by the oldest, one show
     * whose feed has died (its time never moves) had every feed read again
     * at each opening of Podcasts, as it had at every start (podsync_auto). */
    int64_t now = (int64_t)time(NULL), newest = 0;
    for (int i = 0; i < S.pod_n; i++)
        if (S.pod_shows[i].refreshed > newest) newest = S.pod_shows[i].refreshed;
    char why[96];
    /* (as the automatic round it is: a search or a Download asked for right
     * after opening Podcasts goes ahead of it, not behind every show) */
    if (S.pod_n && now - newest > 3600 && S.hooks.radio_ready && S.hooks.radio_ready(why, sizeof why) == 0)
        podsync_refresh_auto();
}

void pod_open_show(int i)
{
    if (i < 0 || i >= S.pod_n || stack_full()) return;
    pod_show_t *s = &S.pod_shows[i];
    snprintf(S.pod_cur, sizeof S.pod_cur, "%s", s->id);
    S.pod_ci = i;
    pod_read_episodes();
    S.pod_seen = s->seen;                         /* new while it's open; seen from now on */
    if (s->latest > s->seen) {
        s->seen = s->latest;
        pod_show_seen(pod_dir(), s->id, s->seen);
    }
    push(L_POD_SHOW, s->title, i);
    level_t *l = &S.stack[S.depth - 1];
    for (int e = 0; e < S.pod_ne; e++)            /* the episode playing selected */
        if (S.now.podcast && !strcmp(S.pod_play.id, s->id) && !strcmp(S.pod_play.key, S.pod_eps[e].key)) l->sel = e;
}

void pod_search_run(void)
{
    if (!S.entry[0]) { ui_toast("Type a name first", 1500); return; }
    if (!pod_net(WT_POD_SEARCH)) return;
    if (podsync_search(S.entry)) { S.pod_search = -2; return; }
    S.pod_search = 0;
    /* asked for (Menu, Search): the list waits for this answer. Searched by
     * itself while typing: what was found stays until something better comes */
    if (S.find_jump || S.pod_kept) S.pod_nf = 0;
    S.pod_kept = 0;
}

/* Something on the card changed (a feed read, a download): the lists again */
static void pod_reload(void)
{
    level_t *l = &S.stack[S.depth - 1];
    /* the shows selected (and a menu's), by feed: an unsubscribe takes a show
     * out, so the places move (the episodes': pod_read_episodes) */
    char sel_url[sizeof S.stack / sizeof S.stack[0]][512] = {{0}};
    for (int d = 0; d < S.depth; d++) {
        level_t *k = &S.stack[d];
        if (k->kind == L_PODCASTS && k->sel >= 1 && k->sel <= S.pod_n)
            snprintf(sel_url[d], sizeof sel_url[d], "%s", S.pod_shows[k->sel - 1].url);
    }
    pod_read_shows();
    if (S.pod_ci >= 0) pod_read_episodes();
    else if (l->kind == L_POD_SHOW) {             /* (unsubscribed meanwhile) */
        S.pod_ne = 0;
        if (S.pod_ctx_key[0]) S.pod_ctx = -1;
    }
    for (int d = 0; d < S.depth; d++) {
        level_t *k = &S.stack[d];
        if (k->kind != L_PODCASTS && k->kind != L_POD_SHOW) continue;
        for (int i = 0; sel_url[d][0] && i < S.pod_n; i++)
            if (!strcmp(S.pod_shows[i].url, sel_url[d])) k->sel = i + 1;
        int n = list_count(k);
        if (k->sel >= n) k->sel = n - 1;
        if (k->sel < 0) k->sel = 0;
    }
    if (S.pod_ctx_url[0]) {                       /* a show's menu: where it is now, or gone (-1) */
        int at = -1;
        for (int i = 0; i < S.pod_n; i++)
            if (!strcmp(S.pod_shows[i].url, S.pod_ctx_url)) at = i;
        S.pod_ctx = at;
    }
}

/* ui_tick: the search's answer. 1 while waiting for one */
int pod_poll(void)
{
    if (S.pod_search != 0) return 0;
    if (!S.pod_found2) S.pod_found2 = calloc(POD_SEARCH_MAX, sizeof *S.pod_found2);
    if (!S.pod_found2) return 0;
    int n = 0, r = podsync_search_result(S.pod_found2, POD_SEARCH_MAX, &n);
    if (r == 0) return 1;
    S.pod_search = r;
    /* Searched by itself while typing and nothing matched (a word not
     * finished: "encr"), or the directory not reached: what the last search
     * found stays (the owner's ask), until Menu asks for what's typed */
    if (!S.find_jump && S.pod_nf > 0 && (r != 1 || n == 0)) {
        S.pod_search = 1;
        S.pod_kept = 1;
        return 0;
    }
    pod_show_t *was = S.pod_found;
    S.pod_found = S.pod_found2;
    S.pod_found2 = was;
    S.pod_nf = r == 1 ? n : 0;
    S.pod_kept = 0;
    level_t *l = &S.stack[S.depth - 1];
    if (l->kind == L_POD_SEARCH && S.find_jump && l->sel == 0 && S.pod_nf > 0) l->sel = 1;   /* (asked for: not while typing) */
    if (l->kind == L_POD_SEARCH) S.find_jump = 0;
    if (l->kind == L_POD_SEARCH) render(R_ANIMATE);
    return 0;
}

/* Once a second: the episode playing kept; the card's changes shown; now and
 * then, the automatic part (feeds read, new episodes downloaded while charging) */
void pod_second(void)
{
    if (!pod_dir()[0]) return;
    pod_track();
    podsync_status_t st;
    podsync_status(&st);
    if (st.failed_seq != S.pod_failed) {         /* a feed or a download that failed: said once */
        /* (each one, the first too: it was passed over, the count going from
         * 0 to 1 with nothing said, and the row just stopped showing progress.
         * The card nearly full is its own sentence, not something that
         * couldn't be got: podsync.c's download()) */
        char msg[128];
        if (!strcmp(st.failed_what, "The card is nearly full")) snprintf(msg, sizeof msg, "%s", tr("The card is nearly full"));
        else tr_fill(msg, sizeof msg, "Couldn't get %s", st.failed_what, NULL);
        ui_toast(msg, 3000);
        S.pod_failed = st.failed_seq;
    }
    if (st.import_seq != S.pod_imported) {       /* an import finished: how it went */
        if (st.import_seq > 0 && S.pod_imported != st.import_seq) {
            char msg[96];
            if (st.imported < 0) snprintf(msg, sizeof msg, "%s", tr("Couldn't read the OPML file"));
            else if (st.imported == 0) snprintf(msg, sizeof msg, "%s", tr("No new shows in it"));
            else tr_num(msg, sizeof msg, st.imported == 1 ? "%s show added" : "%s shows added", st.imported);
            ui_toast(msg, 2500);
        }
        S.pod_imported = st.import_seq;
    }
    if (st.changed != S.pod_changed) {
        S.pod_changed = st.changed;
        thumbs_reset(COV_POD);                    /* a show's picture may have arrived: the list's read again */
        if (S.now.podcast && !S.pod_cover) load_art();   /* ...and the one playing's */
        list_kind_t k = S.stack[S.depth - 1].kind;
        if (S.pod_shows && (k == L_PODCASTS || k == L_POD_SHOW || k == L_POD_SEARCH || S.pod_ci >= 0)) pod_reload();
    }
    uint32_t now = lv_tick_get();
    if (!S.pod_auto_at) S.pod_auto_at = now - 7 * 60 * 1000 + 1;   /* first 3 minutes in (the network up by then) */
    if (now - S.pod_auto_at >= 10 * 60 * 1000) {                    /* then every 10 minutes */
        S.pod_auto_at = now;
        char why[96];
        int net = S.hooks.radio_ready && S.hooks.radio_ready(why, sizeof why) == 0;
        if (settings_get_int("podcasts.auto", 1))
            podsync_auto((int64_t)time(NULL), net, S.charging, 6 * 3600, settings_get_int("podcasts.keep", 2),
                         settings_get_int("podcasts.clean_days", 7));
    }
}
