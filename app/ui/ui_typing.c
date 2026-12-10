/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Typing with the wheel (Search, names, passwords): its row, the text kept, finished, and the searches it starts. */
#include "ui/ui_internal.h"
#include "core/thread.h"
#include "core/lat.h"

/* ---------- typing with the wheel ---------- */

/* Letters for the wheel: search (results last) and names (done last). */
const char SEARCH_CHARS[] = "abcdefghijklmnopqrstuvwxyz0123456789 ";
static const char NAME_CHARS[] = "abcdefghijklmnopqrstuvwxyz0123456789 -'&.,!?()";
/* an EQ's: its name is its file's on the card (no ?) */
static const char EQ_NAME_CHARS[] = "abcdefghijklmnopqrstuvwxyz0123456789 -'&.,!()";
/* passwords: every printable character, in groups Menu jumps between */
static const char PASS_CHARS[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
                                 " !\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";

const char *entry_letters(list_kind_t k)
{
    return k == L_SEARCH || k == L_RDIR_SEARCH || k == L_POD_SEARCH ? SEARCH_CHARS : k == L_WIFI_PASS ? PASS_CHARS
         : k == L_RENAME && S.rename_eq ? EQ_NAME_CHARS : NAME_CHARS;
}

static void entry_glyph(list_kind_t k, int i, char *out, size_t cap)
{
    const char *letters = entry_letters(k);
    int n = (int)strlen(letters);
    i = ((i % (n + 1)) + n + 1) % (n + 1);
    if (i == n) snprintf(out, cap, "%s", tr(k == L_SEARCH ? "Results" : k == L_RDIR_SEARCH || k == L_POD_SEARCH ? "Search"
                                           : k == L_WIFI_PASS ? "Join" : "Done"));
    else if (letters[i] == ' ') snprintf(out, cap, "%s", tr("space"));
    else if (k == L_WIFI_PASS) snprintf(out, cap, "%c", letters[i]);   /* exactly what's typed */
    else snprintf(out, cap, "%c", letters[i] >= 'a' && letters[i] <= 'z' ? letters[i] - 32 : letters[i]);
}

/* The typing row: what's typed so far, and the wheel's letter with its
 * neighbours ("d E f", the wheel's letter drawn larger). A word (Results,
 * Done, space) is shown alone, with no neighbours. */
/* Where the next letter goes in what's typed (its end, unless <Prev> moved it). */
int entry_cur(void)
{
    int len = (int)strlen(S.entry);
    if (S.entry_back > len) S.entry_back = len;
    if (S.entry_back < 0) S.entry_back = 0;
    return len - S.entry_back;
}

/* A name being changed can have letters of several bytes (the é of "Café"):
 * the cursor steps over a whole one, and <Back> deletes a whole one. Where
 * the letter before byte `i` starts, and where the one at `i` ends. */
int entry_before(const char *s, int i)
{
    if (i > 0) i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

int entry_after(const char *s, int i)
{
    if (s[i]) i++;
    while (((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

const char *ui_test_entry(int *cursor)
{
    if (cursor) *cursor = entry_cur();
    return S.entry;
}

void entry_row(list_kind_t k, char *main, size_t mn, char wheel[3][WHEEL_CAP])
{
    int cur = entry_cur();
    if ((k == L_SEARCH || k == L_RDIR_SEARCH || k == L_POD_SEARCH) && !S.entry[0]) snprintf(main, mn, "_");   /* (how to type is said under it) */
    else if (k == L_WIFI_PASS && !S.entry[0]) snprintf(main, mn, "%s", tr("Password"));
    else if (S.entry[cur]) snprintf(main, mn, "%.*s\xC2\xA6%s", cur, S.entry, S.entry + cur);   /* inside it: a broken bar, no letter of a password */
    else snprintf(main, mn, "%s_", S.entry);
    entry_glyph(k, S.entry_ch - 1, wheel[0], WHEEL_CAP);
    entry_glyph(k, S.entry_ch, wheel[1], WHEEL_CAP);
    entry_glyph(k, S.entry_ch + 1, wheel[2], WHEEL_CAP);
    /* the neighbours in lower case, so the letter OK adds stands out */
    for (int w = 0; w < 3; w += 2) {
        if (strlen(wheel[1]) > 1 || strlen(wheel[w]) > 1) wheel[w][0] = '\0';
        else if (k != L_WIFI_PASS && wheel[w][0] >= 'A' && wheel[w][0] <= 'Z') wheel[w][0] += 32;
    }
}

int is_typing_row(const level_t *l, int i)
{
    return (l->kind == L_SEARCH || l->kind == L_RENAME || l->kind == L_WIFI_PASS || l->kind == L_RDIR_SEARCH ||
            l->kind == L_POD_SEARCH) && i == 0;
}

/* The wheel is typing: the typing row is selected and hasn't been left. Once
 * the results under it were gone to (twice <Play>, or they came), the row is
 * one more row of the list: the wheel passes over it (an overshoot at the top
 * of the results no longer changed letters, with twice <Play> to get back),
 * what's typed shows without its cursor or the wheel's letters, and <Play> on
 * it types again (<Back> in the results goes up to it; <Back> on it leaves). */
int typing_on(level_t *l)
{
    if (!is_typing_row(l, 0)) return 0;
    if (l->sel != 0) l->typed = 1;
    return !l->typed;
}

int ui_test_typing(void) { return typing_on(&S.stack[S.depth - 1]); }
/* Search result r (the closest names first, whatever they are): 0 an artist,
 * 1 an album, 2 a song, and its id (-1: none). */
int search_kind(int r, int64_t *id)
{
    if (r < 0 || r >= S.found.n) { *id = -1; return 2; }
    *id = S.found.hits[r].id;
    return S.found.hits[r].kind == LIB_HIT_ARTIST ? 0 : S.found.hits[r].kind == LIB_HIT_ALBUM ? 1 : 2;
}

void search_row(int r, char *main, size_t mn, char *meta, size_t tn)
{
    int64_t id;
    int kind = search_kind(r, &id);
    if (!S.lib || id < 0) return;
    /* (what each is, its icon says: render(); at the right, as in its own
     * list: an artist's albums, an album's artist or year, a song's length.
     * A song's artist goes after its title, smaller: render()) */
    if (kind == 0) {
        library_row(S.lib, LIB_ARTISTS, id, main, mn, meta, tn);
        /* the albums opening it shows (push_artist): those it's credited on,
         * or its own where there are none (an album artist only: it said 0) */
        int own = 0, credited = 0;
        library_artist_counts(S.lib, id, &own, &credited);
        snprintf(meta, tn, "%d", credited > 0 ? credited : own);
    }
    else if (kind == 1) library_row(S.lib, LIB_ALBUMS, id, main, mn, meta, tn);
    else library_row(S.lib, LIB_SONGS, id, main, mn, meta, tn);
}

/* ---------- Search on a thread of its own ----------
 * A search through 50,000 songs takes 0.3-0.5 s on the H2 (every song's key
 * read and matched); on the UI's thread that froze the screen and the wheel
 * after each letter typed (measured 2026-12-06: 0.39-0.50 s a letter). With
 * the worker started (the H2: ui_search_worker_start), what's typed goes to a
 * thread with a read-only connection of its own (library_open_reader, open
 * while Search is), the newest text only: the list keeps the last results
 * until the new ones come in (search_poll), and the wheel turns meanwhile.
 * Without it (the simulator and its checks), here, as before. */
#define SW_POLL_MS 20
static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int on, stop;                 /* the thread is up; told to stop */
    library_t *of;                /* the UI's library, whose file the reader opens */
    library_t *lib;               /* the reader (opened at the first search, closed when Search is gone) */
    int close_lib;                /* asked to close it */
    char want[ENTRY_CAP + 1];     /* the newest text asked for */
    unsigned want_gen, done_gen;  /* asked; answered (equal: nothing under way) */
    unsigned taken_gen;           /* the answer in the list (S.found) is the one to this */
    lib_search_t res;             /* the answer to want_gen, for the UI to take */
    int have;                     /* ...there is one */
    int failed;                   /* no reader: the UI searches itself */
    lv_timer_t *poll;
} g_sw = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};

static void *sw_thread(void *arg)
{
    (void)arg;
    thread_nice(2);                               /* (behind the music and the screen, ahead of the covers) */
    pthread_mutex_lock(&g_sw.m);
    for (;;) {
        while (!g_sw.stop && g_sw.want_gen == g_sw.done_gen && !g_sw.close_lib) pthread_cond_wait(&g_sw.c, &g_sw.m);
        if (g_sw.stop) break;
        if (g_sw.want_gen == g_sw.done_gen) {      /* (only the close asked) */
            g_sw.close_lib = 0;
            library_t *old = g_sw.lib;
            g_sw.lib = NULL;
            pthread_mutex_unlock(&g_sw.m);
            library_close(old);
            pthread_mutex_lock(&g_sw.m);
            continue;
        }
        unsigned gen = g_sw.want_gen;
        char q[sizeof g_sw.want];
        memcpy(q, g_sw.want, sizeof q);
        g_sw.close_lib = 0;                        /* (searching again: kept) */
        library_t *lib = g_sw.lib;
        pthread_mutex_unlock(&g_sw.m);
        /* (opened with the lock let go: it reads the database's schema from the card,
         * and the UI's thread takes the lock at each letter and every 20 ms) */
        if (!lib) lib = library_open_reader(g_sw.of);
        lib_search_t r;
        memset(&r, 0, sizeof r);
        if (lib) library_search_stop_on(lib, &g_sw.want_gen, gen);   /* (a letter typed meanwhile ends it) */
        if (lib && q[0]) library_search(lib, q, &r);
        pthread_mutex_lock(&g_sw.m);
        g_sw.lib = lib;
        g_sw.done_gen = gen;
        g_sw.failed = !lib;                        /* (a reader opened after one that couldn't: the thread's again) */
        if (gen == g_sw.want_gen && lib) {         /* (typed on meanwhile: this one's let go) */
            library_search_free(&g_sw.res);
            g_sw.res = r;
            g_sw.have = 1;
        } else {
            library_search_free(&r);
        }
        pthread_cond_broadcast(&g_sw.c);
    }
    library_t *old = g_sw.lib;
    g_sw.lib = NULL;
    library_close(old);
    library_search_free(&g_sw.res);
    g_sw.have = 0;
    g_sw.on = 0;
    pthread_cond_broadcast(&g_sw.c);
    pthread_mutex_unlock(&g_sw.m);
    return NULL;
}

void ui_search_worker_start(void)
{
    pthread_mutex_lock(&g_sw.m);
    int start = !g_sw.on && S.lib;
    if (start) { g_sw.of = S.lib; g_sw.stop = 0; g_sw.failed = 0; g_sw.on = 1; }
    int asked = start && g_sw.done_gen != g_sw.want_gen;   /* (one the stop caught: run now) */
    pthread_mutex_unlock(&g_sw.m);
    if (asked && g_sw.poll) lv_timer_resume(g_sw.poll);
    if (start && thread_detached(sw_thread, NULL, 256 * 1024) != 0) {   /* (SQLite's steps: room) */
        pthread_mutex_lock(&g_sw.m);
        g_sw.on = 0;
        /* (one the stop caught, and no thread to run it: searched here at the next
         * poll, as when the worker has no reader, not left with the text before's list) */
        if (asked) { g_sw.done_gen = g_sw.want_gen; g_sw.failed = 1; }
        pthread_mutex_unlock(&g_sw.m);
    }
}

/* Before the library is closed: a search under way ends, and the reader is closed */
void ui_search_worker_stop(void)
{
    pthread_mutex_lock(&g_sw.m);
    g_sw.stop = 1;
    /* (a search under way stops at once: its answer was to be let go anyway) */
    unsigned asked = g_sw.want_gen;
    __atomic_store_n(&g_sw.want_gen, asked + 1, __ATOMIC_RELAXED);
    pthread_cond_broadcast(&g_sw.c);
    while (g_sw.on) pthread_cond_wait(&g_sw.c, &g_sw.m);
    /* (the list has the newest text's answer: nothing left asked; one not begun,
     * or caught under way, or answered but not yet taken: run again on start) */
    if (g_sw.taken_gen == asked) g_sw.done_gen = g_sw.taken_gen = g_sw.want_gen;   /* (...at the next stop too: the
                                                                                     * list's answer is still the newest) */
    else g_sw.done_gen = asked;
    pthread_mutex_unlock(&g_sw.m);
    if (g_sw.poll) lv_timer_pause(g_sw.poll);
}

int ui_test_search_asked(void)
{
    pthread_mutex_lock(&g_sw.m);
    int asked = g_sw.done_gen != g_sw.want_gen;
    pthread_mutex_unlock(&g_sw.m);
    return asked;
}

/* The newest answer into the list (with g_sw.m held); 1 if there was one */
static int sw_take(void)
{
    if (g_sw.have && g_sw.done_gen == g_sw.want_gen) {
        library_search_free(&S.found);
        S.found = g_sw.res;
        memset(&g_sw.res, 0, sizeof g_sw.res);
        g_sw.have = 0;
        g_sw.taken_gen = g_sw.done_gen;
        return 1;
    }
    return 0;
}

/* The worker couldn't open its reader: searched here, the old way (with g_sw.m held) */
static int sw_failed_here(void)
{
    if (!g_sw.failed || g_sw.done_gen != g_sw.want_gen) return 0;
    char q[sizeof g_sw.want];
    memcpy(q, g_sw.want, sizeof q);
    g_sw.failed = 0;
    library_search_free(&S.found);
    if (S.lib && q[0]) library_search(S.lib, q, &S.found);
    g_sw.taken_gen = g_sw.want_gen;
    return 1;
}

static void search_poll(lv_timer_t *t)
{
    pthread_mutex_lock(&g_sw.m);
    int got = sw_take() || sw_failed_here();
    int waiting = g_sw.on && g_sw.done_gen != g_sw.want_gen;
    pthread_mutex_unlock(&g_sw.m);
    if (got) LAT("search: answer in, %d found", S.found.n);
    if (!waiting) lv_timer_pause(t);
    if (got && S.depth > 0 && S.stack[S.depth - 1].kind == L_SEARCH) render(R_CONTENT);
}

/* What's being searched for answered, waiting for it if it's under way
 * (<Menu> to the results: they're those of all that's typed) */
void search_settle(void)
{
    pthread_mutex_lock(&g_sw.m);
    while (g_sw.on && g_sw.done_gen != g_sw.want_gen) pthread_cond_wait(&g_sw.c, &g_sw.m);
    if (!sw_take()) sw_failed_here();
    pthread_mutex_unlock(&g_sw.m);
}

/* Search gone from the screens: its reader closed (memory), the thread kept */
void search_idle(void)
{
    pthread_mutex_lock(&g_sw.m);
    if (g_sw.on && g_sw.lib && !g_sw.close_lib && g_sw.done_gen == g_sw.want_gen) {
        g_sw.close_lib = 1;
        pthread_cond_broadcast(&g_sw.c);
    }
    pthread_mutex_unlock(&g_sw.m);
}

void search_run(void)
{
    const char *text = S.entry_kept_on ? S.entry_kept : S.entry;   /* (a password being typed over Search: Search's own) */
    pthread_mutex_lock(&g_sw.m);
    int worker = g_sw.on;
    if (worker) {
        snprintf(g_sw.want, sizeof g_sw.want, "%s", text);
        __atomic_store_n(&g_sw.want_gen, g_sw.want_gen + 1, __ATOMIC_RELAXED);   /* (read unlocked by a search under way) */
        library_search_free(&g_sw.res);            /* (an answer not taken yet: to older text) */
        g_sw.have = 0;
        pthread_cond_broadcast(&g_sw.c);
    }
    pthread_mutex_unlock(&g_sw.m);
    if (worker) {
        LAT("search: asked");
        if (!text[0]) library_search_free(&S.found);   /* (nothing typed: no results, at once) */
        if (!g_sw.poll) g_sw.poll = lv_timer_create(search_poll, SW_POLL_MS, NULL);
        if (g_sw.poll) lv_timer_resume(g_sw.poll);
        return;
    }
    library_search_free(&S.found);
    if (S.lib && text[0]) library_search(S.lib, text, &S.found);
    /* (answered here: a search the worker's stop caught isn't run when it starts again) */
    pthread_mutex_lock(&g_sw.m);
    snprintf(g_sw.want, sizeof g_sw.want, "%s", text);
    __atomic_store_n(&g_sw.want_gen, g_sw.want_gen + 1, __ATOMIC_RELAXED);
    g_sw.done_gen = g_sw.taken_gen = g_sw.want_gen;
    pthread_mutex_unlock(&g_sw.m);
}

/* The typing text emptied, the cursor at its end and the wheel on its first
 * character: wiped whole (a password), or only cut short */
static void entry_wipe(void)
{
    memset(S.entry, 0, sizeof S.entry);
    S.entry_back = 0;
    S.entry_ch = 0;
}

void entry_empty(void)
{
    S.entry[0] = '\0';
    S.entry_back = 0;
    S.entry_ch = 0;
}

/* The lowest open level of a kind (its index in the stack), -1 if none is */
int level_find(list_kind_t kind)
{
    for (int d = 0; d < S.depth; d++)
        if (S.stack[d].kind == kind) return d;
    return -1;
}

/* The Wi-Fi password's screen opens: what another typing screen under it
 * holds is put aside (one text serves them all), and is back when the last
 * password screen closes. The password never stays in memory after it. */
void entry_keep(void)
{
    if (!S.entry_kept_on) {
        memcpy(S.entry_kept, S.entry, sizeof S.entry_kept);
        S.entry_kept_ch = S.entry_ch;
        S.entry_kept_back = S.entry_back;
        S.entry_kept_on = 1;
    }
    entry_wipe();
}

void entry_unkeep(void)
{
    entry_wipe();
    if (level_find(L_WIFI_PASS) >= 0) return;      /* (another under it: typed again there) */
    if (!S.entry_kept_on) return;
    memcpy(S.entry, S.entry_kept, sizeof S.entry);
    S.entry_ch = S.entry_kept_ch;
    S.entry_back = S.entry_kept_back;
    memset(S.entry_kept, 0, sizeof S.entry_kept);
    S.entry_kept_on = 0;
}

/* What was typed, without spaces at either end (a name of spaces alone: none) */
static void entry_trimmed(char *out, size_t cap)
{
    const char *s = S.entry;
    while (*s == ' ') s++;
    snprintf(out, cap, "%s", s);
    for (size_t n = strlen(out); n && out[n - 1] == ' '; n--) out[n - 1] = '\0';
}

/* Done on a playlist's name too long for the typing screen, with nothing
 * changed in the part it shows: no rename (it saved the cut name). */
static int rename_same(void)
{
    char typed[sizeof S.entry];
    memcpy(typed, S.entry, sizeof typed);
    int cut = rename_load(S.rename_id);
    int same = cut && !strcmp(typed, S.entry);
    memcpy(S.entry, typed, sizeof S.entry);
    return same;
}

/* ---------- typing: finished, and the searches that come by themselves ----------
 * Typing is finished with <Menu>, or the word at the wheel's end (Results,
 * Search, Join, Done); <Play> always types the wheel's letter. (Twice <Play>
 * quickly finished it before 2026-11-28: it took out the letter the first press
 * typed, so a doubled letter typed quickly, the "ss" of a password, was
 * lost, and the network was joined with the rest.) A password is finished
 * at the wheel's end only: <Menu> there goes through a, A, 0 and !. */

#define FIND_LIVE_MS 1000   /* Find stations, Find podcasts: searched this long after the last letter */

/* What the directory has for what's typed now: 0 nothing asked (or it
 * failed), 1 asked and still coming, 2 found some, 3 found none */
static int find_has(void)
{
    if (S.stack[S.depth - 1].kind == L_RDIR_SEARCH) {
        if (S.rd_q.by != RDIR_NAME || strcmp(S.rd_q.arg, S.entry)) return 0;
        if (S.rd_job == RD_JOB_LIST && S.rd_job_depth == S.depth) return 1;
        return S.rd_n > 0 ? 2 : S.rd_n == 0 && S.rd_state != RD_FAILED ? 3 : 0;
    }
    if (strcmp(S.pod_asked, S.entry) || S.pod_kept) return 0;   /* (kept: an earlier search's shows, asked again) */
    return S.pod_search == 0 ? 1 : S.pod_search == 1 ? (S.pod_nf > 0 ? 2 : 3) : 0;
}

/* Ask the directory for what's typed. jump: its answer takes the selection
 * to the first one found (asked for); else the typing stays where it is. */
static void find_ask(level_t *l, int jump)
{
    S.find_jump = jump;
    if (l->kind == L_RDIR_SEARCH) {                /* the stations come in later */
        S.rd_q = (rdir_query_t){.by = RDIR_NAME};
        snprintf(S.rd_q.arg, sizeof S.rd_q.arg, "%s", S.entry);
        rd_free_list();
        rd_ask(&S.rd_q);
        if (jump && S.rd_state == RD_FAILED) l->sel = 1;   /* (why, on the line below) */
    } else {
        S.pod_asked[0] = '\0';
        pod_search_run();
        if (S.pod_search == 0) snprintf(S.pod_asked, sizeof S.pod_asked, "%s", S.entry);
    }
}

static void find_live(lv_timer_t *t)
{
    (void)t;
    S.find_timer = NULL;                           /* (once: LVGL deletes it) */
    level_t *l = &S.stack[S.depth - 1];
    char why[96];
    /* only while typing, and only with Wi-Fi connected: never "Turn on Wi-Fi?" between two letters */
    if (S.now_playing_view || (l->kind != L_RDIR_SEARCH && l->kind != L_POD_SEARCH) || !typing_on(l) || !S.entry[0] ||
        find_has() || !rd_ready(why, sizeof why))
        return;
    find_ask(l, 0);
    render(R_CONTENT);
}

/* A letter typed or deleted: Find stations and Find podcasts search again a
 * moment after the last one (nothing typed: what was found goes) */
void find_soon(level_t *l)
{
    if (l->kind != L_RDIR_SEARCH && l->kind != L_POD_SEARCH) return;
    if (S.entry[0]) {
        popup_arm(&S.find_timer, find_live, FIND_LIVE_MS);
        return;
    }
    if (S.find_timer) lv_timer_delete(S.find_timer);
    S.find_timer = NULL;
    S.find_jump = 0;
    if (l->kind == L_RDIR_SEARCH) {
        rd_stop();
        rd_free_list();
    } else if (S.pod_search != -1) {
        S.pod_search = -1;                         /* (one under way: its answer isn't taken) */
        S.pod_nf = 0;
    }
    S.pod_kept = 0;
}

/* Typing finished: Search goes to its results, Find stations and Find
 * podcasts search (or go to what came while typing), a password joins, a
 * name is saved */
void entry_finish(level_t *l)
{
    if (S.find_timer) lv_timer_delete(S.find_timer);
    S.find_timer = NULL;
    if (l->kind == L_SEARCH) {
        search_settle();                           /* (the results of all that's typed, one on its way waited for) */
        if (list_count(l) > 1) l->sel = 1;
    } else if (l->kind == L_RDIR_SEARCH || l->kind == L_POD_SEARCH) {
        if (!S.entry[0]) { ui_toast("Type a name first", 1500); return; }
        int has = find_has();
        if (has == 2) l->sel = 1;                  /* (found while typing) */
        else if (has == 1) S.find_jump = 1;        /* (on its way: the selection goes to it when it comes) */
        else find_ask(l, 1);
    } else if (l->kind == L_WIFI_PASS) {
        if (strlen(S.entry) < 8) { ui_toast("At least 8 characters", 1500); return; }
        if (S.hooks.wifi_do) S.hooks.wifi_do(UI_WIFI_CONNECT, S.wifi_pass_ssid, S.entry);
        memset(S.entry, 0, sizeof S.entry);
        S.entry_back = 0;
        pop();
        ui_toast("Joining...", 1500);
    } else if (S.rename_eq) {                      /* an EQ's name: a new one's, or the one being edited */
        char name[64];
        const char *s = S.entry;
        while (*s == ' ') s++;
        snprintf(name, sizeof name, "%s", s);
        for (size_t n = strlen(name); n && (name[n - 1] == ' ' || name[n - 1] == '.'); n--) name[n - 1] = '\0';   /* (the card drops them) */
        const char *self = S.rename_eq == 2 ? S.rename_eq_from : NULL;
        if (!name[0] || name[0] == '.') { ui_toast(name[0] ? "A name can't start with a dot" : "Type a name first", 1500); return; }
        if (eq_taken(name, self)) { ui_toast("An EQ already has that name", 1800); return; }
        if (S.rename_eq == 1) {
            pop();                                 /* (the EQ list again: the editor opens over it) */
            S.rename_eq = 0;
            eqe_make(name);
        } else if (!strcmp(name, self)) {
            pop();                                 /* (unchanged) */
            S.rename_eq = 0;
        } else if (!S.hooks.eq_rename || S.hooks.eq_rename(self, name)) {
            ui_toast("Couldn't rename the EQ", 2000);
        } else {
            pop();
            S.rename_eq = 0;
            snprintf(S.eqe_name, sizeof S.eqe_name, "%s", name);
            level_t *up = &S.stack[S.depth - 1];   /* the editor's title, and the list under it */
            if (up->kind == L_EQ_EDIT) snprintf(up->title, sizeof up->title, "%s", name);
            S.eq_n = S.hooks.eq_list ? S.hooks.eq_list(S.eq_names, 64) : 0;
            ui_toast("EQ renamed", 1500);
        }
    } else if (S.rename_theme) {                   /* the theme editor's name */
        char name[sizeof S.entry];
        entry_trimmed(name, sizeof name);
        if (!name[0]) { ui_toast("Type a name first", 1500); return; }
        memset(S.the.name, 0, sizeof S.the.name);   /* (the_changed compares every byte: none of a longer name left) */
        snprintf(S.the.name, sizeof S.the.name, "%s", name);
        S.the_dirty = 1;
        pop();
        level_t *up = &S.stack[S.depth - 1];
        if (up->kind == L_THEME_EDIT) snprintf(up->title, sizeof up->title, "%s", S.the.name);
    } else if (rename_same()) {
        pop();                                     /* (a long name, not changed: it stays whole) */
    } else {
        char name[sizeof S.entry];
        entry_trimmed(name, sizeof name);
        if (name[0] && library_playlist_rename(S.lib, S.rename_id, name) == 0) {
            pop();
            playlists_changed();                   /* show the new name (in its place in the order) */
            ui_toast("Playlist renamed", 1500);
        } else {
            ui_toast(name[0] ? "Can't rename the playlist" : "Type a name first", 1500);
        }
    }
}
