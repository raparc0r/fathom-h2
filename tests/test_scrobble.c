/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Scrobbling (net/scrobble.h, library_scrobble_*): Libre.fm's (Last.fm's)
 * signature and form against values worked out apart; JSON strings and
 * ListenBrainz tokens found in a file's text; which plays count; and the whole of
 * it against a stand-in for Libre.fm's web service: signing in by a token
 * (not allowed yet, then allowed), plays kept only while signed in, dated
 * again once the time is known, sent signed with their fields, and what
 * becomes of them when the service turns the key away, calls a batch
 * malformed, or can't be reached; signing out lets them go; the song now
 * playing told. Then ListenBrainz: a token turned away, one taken, the plays
 * sent as JSON with the token in the header, while Libre.fm has its own.
 */
#define _DEFAULT_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "library/library.h"
#include "net/scrobble.h"
#include "test_db.h"
#include "test_util.h"

/* ---------- the stand-in service ---------- */

enum { M_OK, M_NET, M_AUTH, M_BAD, M_LONG, M_ODD, M_DOWN };   /* (M_LONG: taken, its answer longer than the buffer: http_send's -2,
                                                                * 200; M_ODD: a 500 for any batch with "Bad" in it; M_DOWN: a 500) */
static int g_refused;                    /* scrobble requests answered 500 */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_up, g_sure;
static int g_mode, g_not_yet, g_sessions, g_sig_bad, g_np, g_reqs;
static int g_sent;                       /* plays accepted */
static char g_last_form[16384];
static char g_sent_names[64][64];        /* track[i] of the plays accepted, in order */
static long long g_sent_at[64];
static int g_lb_checks, g_lb_np;
static char g_lb_body[16384], g_lb_headers[256];
#define LB_TOKEN "0b1c2d3e-4f50-6172-8394-a5b6c7d8e9f0"

static int net_up(void) { return __atomic_load_n(&g_up, __ATOMIC_RELAXED); }
static int clock_sure(void) { return __atomic_load_n(&g_sure, __ATOMIC_RELAXED); }

static int unhex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c - 'a' + 10; }

/* The form's fields, decoded: names and values into kv (pairs), n of them */
static int form_parse(const char *form, char kv[][2][512], int max)
{
    int n = 0;
    const char *p = form;
    while (*p && n < max) {
        for (int k = 0; k < 2; k++) {
            char *o = kv[n][k];
            size_t len = 0;
            while (*p && *p != '&' && (k || *p != '=')) {
                int c = *p == '%' && p[1] && p[2] ? (unhex(p[1]) << 4 | unhex(p[2])) : *p == '+' ? ' ' : *p;
                p += *p == '%' ? 3 : 1;
                if (len + 1 < 512) o[len++] = (char)c;
            }
            o[len] = '\0';
            if (!k && *p == '=') p++;
        }
        n++;
        if (*p == '&') p++;
    }
    return n;
}

static const char *field(char kv[][2][512], int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(kv[i][0], name)) return kv[i][1];
    return NULL;
}

/* ListenBrainz's, stood in for: the token in the header checked, plays and now playing taken */
static long fake_lb(const char *url, const char *headers, const char *type, const char *body, char *buf, size_t cap, int *status)
{
    int ours = headers && !strcmp(headers, "Authorization: Token " LB_TOKEN "\r\n");
    *status = 200;
    if (strstr(url, "https://api.listenbrainz.org/1/validate-token") == url) {
        g_lb_checks++;
        if (body) { *status = 400; return -1; }    /* (a GET) */
        return ours ? snprintf(buf, cap, "{\"code\":200,\"message\":\"Token valid.\",\"valid\":true,\"user_name\":\"lbuser\"}")
                    : snprintf(buf, cap, "{\"code\":200,\"message\":\"Token invalid.\",\"valid\":false}");
    }
    if (strstr(url, "https://api.listenbrainz.org/1/submit-listens") == url) {
        if (!ours) { *status = 401; return -1; }
        if (!type || strcmp(type, "application/json") || !body) { *status = 400; return -1; }
        snprintf(g_lb_headers, sizeof g_lb_headers, "%s", headers);
        if (strstr(body, "\"playing_now\"")) {
            g_lb_np++;
        } else {
            snprintf(g_lb_body, sizeof g_lb_body, "%s", body);
            for (const char *p = body; (p = strstr(p, "\"listened_at\":")); p++) g_sent++;
        }
        return snprintf(buf, cap, "{\"status\":\"ok\"}");
    }
    *status = 404;
    return -1;
}

static long fake_post(const char *url, const char *headers, const char *type, const char *form, char *buf, size_t cap,
                      const volatile int *abort, int *status)
{
    (void)abort;
    static char kv[800][2][512];
    pthread_mutex_lock(&g_mu);
    g_reqs++;
    if (strstr(url, "listenbrainz")) {
        long r = fake_lb(url, headers, type, form, buf, cap, status);
        pthread_mutex_unlock(&g_mu);
        return r;
    }
    if (headers || type || !form || strcmp(url, "https://libre.fm/2.0/")) {   /* (Libre.fm: a plain form, to its address) */
        *status = 400;
        pthread_mutex_unlock(&g_mu);
        return -1;
    }
    snprintf(g_last_form, sizeof g_last_form, "%s", form);
    int n = form_parse(form, kv, 800);
    /* the signature, worked out again here: every field but api_sig and format, with Libre.fm's secret */
    const char *pairs[1600];
    int np = 0;
    for (int i = 0; i < n; i++)
        if (strcmp(kv[i][0], "api_sig") && strcmp(kv[i][0], "format")) pairs[2 * np] = kv[i][0], pairs[2 * np + 1] = kv[i][1], np++;
    char sig[33];
    scrob_sign(pairs, np, "fathom", sig);
    const char *got = field(kv, n, "api_sig");
    if (!got || strcmp(got, sig)) g_sig_bad++;
    const char *m = field(kv, n, "method");
    long r = -1;
    *status = 0;
    if (!m) {
        *status = 400;
    } else if (!strcmp(m, "auth.getToken")) {
        r = snprintf(buf, cap, "{\"token\":\"tok%d\"}", g_sessions + 1);
        *status = 200;
    } else if (!strcmp(m, "auth.getSession")) {
        if (g_not_yet > 0) {
            g_not_yet--;
            r = snprintf(buf, cap, "{\"error\":14,\"message\":\"This token has not yet been authorised\"}");
        } else {
            g_sessions++;
            r = snprintf(buf, cap, "{\"session\":{\"name\":\"tester\",\"key\":\"sk%d\",\"subscriber\":0}}", g_sessions);
        }
        *status = 200;
    } else if (!strcmp(m, "track.updateNowPlaying")) {
        g_np++;
        r = snprintf(buf, cap, "{\"nowplaying\":{}}");
        *status = 200;
    } else if (!strcmp(m, "track.scrobble")) {
        int plays = 0;
        while (plays < 64) {
            char name[32];
            snprintf(name, sizeof name, "track[%d]", plays);
            if (!field(kv, n, name)) break;
            plays++;
        }
        const char *a0 = field(kv, n, "artist[0]");
        if (g_mode == M_NET) {
            r = -1;
        } else if (g_mode == M_AUTH) {
            *status = 403;
        } else if (g_mode == M_BAD && (plays > 1 || (a0 && !strcmp(a0, "Bad")))) {
            *status = 400;
        } else if (g_mode == M_DOWN || (g_mode == M_ODD && (a0 && !strcmp(a0, "Bad")))) {
            *status = 500;
            g_refused++;
        } else {
            for (int i = 0; i < plays && g_sent < 64; i++) {
                char name[32];
                snprintf(name, sizeof name, "track[%d]", i);
                snprintf(g_sent_names[g_sent], sizeof g_sent_names[g_sent], "%s", field(kv, n, name));
                snprintf(name, sizeof name, "timestamp[%d]", i);
                const char *ts = field(kv, n, name);
                g_sent_at[g_sent] = ts ? atoll(ts) : -1;
                g_sent++;
            }
            r = snprintf(buf, cap, "{\"scrobbles\":{\"@attr\":{\"accepted\":%d,\"ignored\":0}}}", plays);
            if (g_mode == M_LONG) r = -2;
            *status = 200;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return r;
}

static int locked_int(const int *v)
{
    pthread_mutex_lock(&g_mu);
    int x = *v;
    pthread_mutex_unlock(&g_mu);
    return x;
}

static scrob_state_t state_of(scrob_service_t s)
{
    scrob_status_t st;
    scrob_status(s, &st);
    return st.state;
}
static scrob_state_t state(void) { return state_of(SCROB_LIBREFM); }

/* until cond holds, 3 s at most */
#define WAIT_FOR(cond) do { for (int w_ = 0; w_ < 300 && !(cond); w_++) t_sleep_ms(10); } while (0)

int main(void)
{
    /* the signature: sorted by name, name then value, the secret last; MD5 */
    {
        const char *kv[] = {"token", "xyz", "method", "auth.getSession", "api_key", "abc"};
        char sig[33];
        scrob_sign(kv, 3, "s3", sig);
        CHECK_STR(sig, "2bf5e8cda137b82ce43e74682588319d");
        const char *kv2[] = {"sk", "S", "artist[1]", "B", "artist[10]", "K", "artist[0]", "A"};
        scrob_sign(kv2, 4, "sec", sig);   /* (artist[10] before artist[1]: by bytes, as Last.fm sorts) */
        CHECK_STR(sig, "d231fa0c86272f13e5fe255ddfddfeaa");
        const char *kv3[] = {"artist", "Bj\xc3\xb6rk"};
        scrob_sign(kv3, 1, "x", sig);     /* (the bytes as they are: UTF-8, not encoded) */
        CHECK_STR(sig, "924d918bc254ca13b9557562a9201c3e");
    }
    /* the form */
    {
        char f[256] = "";
        size_t len = 0;
        scrob_form_add(f, sizeof f, &len, "artist[0]", "Sigur R\xc3\xb3s & co");
        scrob_form_add(f, sizeof f, &len, "track[0]", "a=b+c/d~e");
        CHECK_STR(f, "artist%5B0%5D=Sigur%20R%C3%B3s%20%26%20co&track%5B0%5D=a%3Db%2Bc%2Fd~e");
        char tiny[12] = "";
        len = 0;
        scrob_form_add(tiny, sizeof tiny, &len, "artist", "\xc3\xb3\xc3\xb3\xc3\xb3");   /* (cut, never past its end) */
        CHECK(len < sizeof tiny && strlen(tiny) == len);
    }
    /* JSON strings */
    {
        char j[64] = "";
        size_t len = 0;
        scrob_json_add(j, sizeof j, &len, "A \"B\" \\ C\n\x01 \xc3\xb3");
        CHECK_STR(j, "A \\\"B\\\" \\\\ C\\u000a\\u0001 \xc3\xb3");
        char tiny[8] = "";
        len = 0;
        scrob_json_add(tiny, sizeof tiny, &len, "\"\"\"\"\"\"");
        CHECK(len < sizeof tiny && strlen(tiny) == len);
    }
    /* a ListenBrainz token in a file's text */
    {
        char t[37];
        CHECK(scrob_token_find("  " LB_TOKEN "\r\n", t) == 0);
        CHECK_STR(t, LB_TOKEN);
        CHECK(scrob_token_find("token: " LB_TOKEN, t) == 0);
        CHECK_STR(t, LB_TOKEN);
        CHECK(scrob_token_find("my token is here\n", t) == -1);
        CHECK(scrob_token_find("0b1c2d3e-4f50-6172-8394\n", t) == -1);   /* (short) */
        CHECK(scrob_token_find("", t) == -1);
        CHECK(scrob_token_find(NULL, t) == -1);
    }
    /* which plays count */
    CHECK(library_scrobble_counts(200000, 100000));     /* half */
    CHECK(!library_scrobble_counts(200000, 99999));
    CHECK(library_scrobble_counts(600000, 240000));     /* four minutes of a long one */
    CHECK(!library_scrobble_counts(600000, 239999));
    CHECK(!library_scrobble_counts(29999, 29999));      /* under 30 s: never */
    CHECK(library_scrobble_counts(30000, 15000));
    CHECK(!library_scrobble_counts(200000, -1));        /* heard: not known */

    CHECK_STR(scrob_name(SCROB_LIBREFM), "Libre.fm");
    CHECK_STR(scrob_name(SCROB_LISTENBRAINZ), "ListenBrainz");

    char dir[512], db[600], art[600];
    if (!t_mkdtemp(dir, sizeof dir, "scrobble")) return 1;
    snprintf(db, sizeof db, "%s/library.db", dir);
    snprintf(art, sizeof art, "%s/art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib != NULL);
    if (!lib) return t_result();
    CHECK(t_db_exec(db,
        "INSERT INTO tracks(id, path, title, artist, album_artist, album, track, duration_ms) VALUES"
        " (1, '/m/1.flac', 'One', 'Artist A', 'Artist A', 'Album', 1, 200000),"
        " (2, '/m/2.flac', 'Two', 'Artist A', NULL, 'Album', 2, 200000),"
        " (3, '/m/3.flac', 'Short', 'Artist A', NULL, 'Album', 3, 20000),"
        " (4, '/m/4.flac', 'Long', 'Artist B', NULL, NULL, 0, 600000),"
        " (5, '/m/5.flac', 'Nameless', '', NULL, NULL, 0, 200000),"
        " (6, '/m/6.flac', 'Worse', 'Bad', NULL, NULL, 0, 200000);") == 0);

    scrob_set_post(fake_post);
    scrob_set_waits(100, 300, 30);
    CHECK(scrob_start(db, net_up, clock_sure) == 0);

    /* not signed in: nothing kept */
    int64_t now = (int64_t)time(NULL);
    library_played_heard(lib, 1, 0, now, 200000);
    library_plays_wait();
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);

    /* signing in: no network yet, then a token, not allowed twice, then allowed */
    pthread_mutex_lock(&g_mu);
    g_not_yet = 2;
    pthread_mutex_unlock(&g_mu);
    CHECK(scrob_sign_in(SCROB_LIBREFM, NULL) == 0);
    t_sleep_ms(1300);
    scrob_status_t st;
    scrob_status(SCROB_LIBREFM, &st);
    CHECK(st.state == SCROB_ASKING);
    CHECK_STR(st.problem, "Waiting for Wi-Fi");
    __atomic_store_n(&g_up, 1, __ATOMIC_RELAXED);
    WAIT_FOR(state() == SCROB_WAITING);
    scrob_status(SCROB_LIBREFM, &st);
    CHECK(st.state == SCROB_WAITING);
    CHECK(strstr(st.approve, "https://libre.fm/api/auth/?api_key=") == st.approve && strstr(st.approve, "&token=tok1"));
    WAIT_FOR(state() == SCROB_ON);
    scrob_status(SCROB_LIBREFM, &st);
    CHECK(st.state == SCROB_ON);
    CHECK_STR(st.user, "tester");
    scrob_service_t which;
    char user[64], key[64];
    CHECK(scrob_take_session(&which, user, sizeof user, key, sizeof key) == 1);
    CHECK(which == SCROB_LIBREFM);
    CHECK_STR(user, "tester");
    CHECK_STR(key, "sk1");
    CHECK(scrob_take_session(&which, user, sizeof user, key, sizeof key) == 0);   /* (once) */
    CHECK(locked_int(&g_not_yet) == 0);

    /* plays while offline, the time not known: those that count are kept, dated by guess */
    __atomic_store_n(&g_up, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_sure, 0, __ATOMIC_RELAXED);
    now = (int64_t)time(NULL);
    int64_t guess = now - 86400 * 3;                       /* (the clock days behind: the last shutdown's) */
    library_played_heard(lib, 1, 0, guess, 200000);        /* whole */
    library_played_heard(lib, 2, 0, guess, 10000);         /* 10 s of 200: no */
    library_played_heard(lib, 3, 0, guess, 20000);         /* 20 s long: no */
    library_played_heard(lib, 4, 0, guess, 250000);        /* 250 s of 600: yes */
    library_played_heard(lib, 5, 0, guess, 200000);        /* no artist: no */
    library_played_heard(lib, 2, 1, guess, 2000);          /* an early skip: no */
    library_played(lib, 2, 0, guess);                      /* heard not known: no */
    library_plays_wait();
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 2);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles WHERE sure = 0") == 2);
    CHECK(t_db_int(db, "SELECT at FROM scrobbles WHERE title = 'One'") == guess - 200);
    t_sleep_ms(300);
    scrob_status(SCROB_LIBREFM, &st);
    CHECKF(st.pending == 2, "pending %d", st.pending);
    CHECK(locked_int(&g_sent) == 0);

    /* the time known, the network back: dated again from this start's clock, and sent */
    __atomic_store_n(&g_sure, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_up, 1, __ATOMIC_RELAXED);
    scrob_send_now();
    WAIT_FOR(locked_int(&g_sent) == 2);
    CHECK(locked_int(&g_sent) == 2);
    pthread_mutex_lock(&g_mu);
    CHECK_STR(g_sent_names[0], "One");
    CHECK_STR(g_sent_names[1], "Long");
    CHECKF(g_sent_at[0] >= now - 200 - 3 && g_sent_at[0] <= now - 200 + 3, "One at %lld, want about %lld", g_sent_at[0], (long long)(now - 200));
    CHECKF(g_sent_at[1] >= now - 250 - 3 && g_sent_at[1] <= now - 250 + 3, "Long at %lld", g_sent_at[1]);
    {
        static char kv[400][2][512];
        int n = form_parse(g_last_form, kv, 400);
        CHECK_STR(field(kv, n, "sk") ? field(kv, n, "sk") : "", "sk1");
        CHECK_STR(field(kv, n, "artist[0]") ? field(kv, n, "artist[0]") : "", "Artist A");
        CHECK_STR(field(kv, n, "album[0]") ? field(kv, n, "album[0]") : "", "Album");
        CHECK_STR(field(kv, n, "albumArtist[0]") ? field(kv, n, "albumArtist[0]") : "", "Artist A");
        CHECK_STR(field(kv, n, "trackNumber[0]") ? field(kv, n, "trackNumber[0]") : "", "1");
        CHECK_STR(field(kv, n, "duration[0]") ? field(kv, n, "duration[0]") : "", "200");
        CHECK(field(kv, n, "album[1]") == NULL);          /* (none: left out) */
        CHECK(field(kv, n, "trackNumber[1]") == NULL);
        CHECK_STR(field(kv, n, "format") ? field(kv, n, "format") : "", "json");
    }
    CHECK(g_sig_bad == 0);
    pthread_mutex_unlock(&g_mu);
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    WAIT_FOR((scrob_status(SCROB_LIBREFM, &st), st.pending == 0 && st.sent_at > 0));
    CHECK(st.pending == 0 && st.sent_at > 0 && !st.problem[0]);

    /* the song now playing, told */
    scrob_now_playing("Artist A", "One", "Album", 200);
    WAIT_FOR(locked_int(&g_np) == 1);
    CHECK(locked_int(&g_np) == 1);

    /* taken, and its answer (every play echoed back) longer than there's room for: done, not sent again */
    pthread_mutex_lock(&g_mu);
    g_mode = M_LONG;
    int long_before = g_sent;
    pthread_mutex_unlock(&g_mu);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_plays_wait();
    scrob_send_now();
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    scrob_status(SCROB_LIBREFM, &st);
    CHECKF(!st.problem[0], "a long answer taken for no answer: \"%s\"", st.problem);
    scrob_send_now();
    library_plays_wait();
    CHECK(locked_int(&g_sent) == long_before + 1);

    /* sent, and the card won't keep that it was: not sent again at once, and said */
    pthread_mutex_lock(&g_mu);
    g_mode = M_OK;
    int unsaved_before = g_sent;
    pthread_mutex_unlock(&g_mu);
    /* (the trap first: the scrobbler, woken every 100 ms here, would send the play before it on the H2) */
    CHECK(t_db_exec(db, "CREATE TRIGGER no_done BEFORE UPDATE ON scrobbles BEGIN SELECT RAISE(FAIL, 'card'); END") == 0);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_plays_wait();
    scrob_send_now();
    WAIT_FOR((scrob_status(SCROB_LIBREFM, &st), !strcmp(st.problem, "Couldn't save on the card")));
    CHECK_STR(st.problem, "Couldn't save on the card");
    int unsaved_sent = locked_int(&g_sent);
    CHECK(unsaved_sent > unsaved_before);
    t_sleep_ms(500);                    /* (it took the same play again and again, at once, and at each round) */
    CHECKF(locked_int(&g_sent) == unsaved_sent, "sent %d more times", locked_int(&g_sent) - unsaved_sent);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 1);
    CHECK(t_db_exec(db, "DROP TRIGGER no_done") == 0);
    CHECK(t_db_exec(db, "DELETE FROM scrobbles") == 0);

    /* a play that can't be kept for scrobbling (here: no table for it) is counted and logged all the same */
    {
        int64_t count = t_db_int(db, "SELECT play_count FROM tracks WHERE id = 1");
        int64_t logged = t_db_int(db, "SELECT COUNT(*) FROM plays WHERE track_id = 1");
        CHECK(t_db_exec(db, "CREATE TRIGGER no_keep BEFORE INSERT ON scrobbles BEGIN SELECT RAISE(FAIL, 'full'); END") == 0);
        library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
        library_plays_wait();
        CHECKF(t_db_int(db, "SELECT play_count FROM tracks WHERE id = 1") == count + 1, "the play's count: %lld, was %lld",
               (long long)t_db_int(db, "SELECT play_count FROM tracks WHERE id = 1"), (long long)count);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM plays WHERE track_id = 1") == logged + 1);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
        CHECK(t_db_exec(db, "DROP TRIGGER no_keep") == 0);
    }

    /* the network gone: the play waits, and says why */
    pthread_mutex_lock(&g_mu);
    g_mode = M_NET;
    pthread_mutex_unlock(&g_mu);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_plays_wait();
    scrob_send_now();
    WAIT_FOR((scrob_status(SCROB_LIBREFM, &st), !strcmp(st.problem, "Couldn't connect")));
    CHECK_STR(st.problem, "Couldn't connect");
    CHECK(st.pending == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 1);

    /* the key turned away: sign in again, the plays still kept (and new ones too) */
    pthread_mutex_lock(&g_mu);
    g_mode = M_AUTH;
    pthread_mutex_unlock(&g_mu);
    scrob_send_now();
    WAIT_FOR(state() == SCROB_EXPIRED);
    scrob_status(SCROB_LIBREFM, &st);
    CHECK(st.state == SCROB_EXPIRED);
    CHECK_STR(st.problem, "Sign in again");
    library_played_heard(lib, 4, 0, (int64_t)time(NULL), 600000);
    library_plays_wait();
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 2);
    pthread_mutex_lock(&g_mu);
    g_mode = M_OK;
    int sent_before = g_sent;
    pthread_mutex_unlock(&g_mu);
    CHECK(scrob_sign_in(SCROB_LIBREFM, NULL) == 0);
    WAIT_FOR(state() == SCROB_ON && locked_int(&g_sent) == sent_before + 2);
    CHECK(state() == SCROB_ON);
    CHECK(locked_int(&g_sent) == sent_before + 2);
    CHECK(scrob_take_session(&which, user, sizeof user, key, sizeof key) == 1);
    CHECK_STR(key, "sk2");
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);

    /* a batch called malformed: one at a time, and the one it is let go */
    pthread_mutex_lock(&g_mu);
    g_mode = M_BAD;
    sent_before = g_sent;
    pthread_mutex_unlock(&g_mu);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_played_heard(lib, 6, 0, (int64_t)time(NULL), 200000);
    library_played_heard(lib, 4, 0, (int64_t)time(NULL), 600000);
    library_plays_wait();
    scrob_send_now();
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    pthread_mutex_lock(&g_mu);
    CHECK(g_sent == sent_before + 2);
    if (g_sent == sent_before + 2) {
        CHECK_STR(g_sent_names[sent_before], "One");
        CHECK_STR(g_sent_names[sent_before + 1], "Long");
    }
    g_mode = M_OK;
    pthread_mutex_unlock(&g_mu);

    /* A play refused "later" (a 500) every time, oldest of all: after three, the one after it goes alone and
     * is taken, the stuck one alone is refused again and let go, and the rest follow at once */
    pthread_mutex_lock(&g_mu);
    g_mode = M_ODD;
    sent_before = g_sent;
    int refused_before = g_refused;
    pthread_mutex_unlock(&g_mu);
    library_played_heard(lib, 6, 0, (int64_t)time(NULL), 200000);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_played_heard(lib, 4, 0, (int64_t)time(NULL), 600000);
    library_plays_wait();
    for (int i = 1; i <= 3; i++) {
        scrob_send_now();
        WAIT_FOR(locked_int(&g_refused) == refused_before + i);
        CHECKF(locked_int(&g_refused) == refused_before + i && locked_int(&g_sent) == sent_before, "refusal %d", i);
    }
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 3);
    scrob_send_now();
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    pthread_mutex_lock(&g_mu);
    CHECK(g_refused == refused_before + 4 && g_sent == sent_before + 2);
    if (g_sent == sent_before + 2) {
        CHECK_STR(g_sent_names[sent_before], "One");
        CHECK_STR(g_sent_names[sent_before + 1], "Long");
    }
    /* A service down for every play: nothing let go however many times; once it is back, all go */
    g_mode = M_DOWN;
    sent_before = g_sent, refused_before = g_refused;
    pthread_mutex_unlock(&g_mu);
    library_played_heard(lib, 6, 0, (int64_t)time(NULL), 200000);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_plays_wait();
    for (int i = 1; i <= 6; i++) {
        scrob_send_now();
        WAIT_FOR(locked_int(&g_refused) == refused_before + i);
    }
    t_sleep_ms(200);
    CHECK(locked_int(&g_refused) == refused_before + 6 && locked_int(&g_sent) == sent_before);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 2);
    pthread_mutex_lock(&g_mu);
    g_mode = M_OK;
    pthread_mutex_unlock(&g_mu);
    scrob_send_now();
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0 && locked_int(&g_sent) == sent_before + 2);

    /* ListenBrainz: no token, a wrong one, then the user's own; its plays go
     * as JSON with the token in the header, apart from Libre.fm's */
    CHECK(scrob_sign_in(SCROB_LISTENBRAINZ, NULL) == -1);
    CHECK(scrob_sign_in(SCROB_LISTENBRAINZ, "") == -1);
    CHECK(scrob_sign_in(SCROB_LISTENBRAINZ, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee") == 0);
    WAIT_FOR(state_of(SCROB_LISTENBRAINZ) == SCROB_OFF);
    scrob_status(SCROB_LISTENBRAINZ, &st);
    CHECK(st.state == SCROB_OFF);
    CHECK_STR(st.problem, "ListenBrainz didn't accept the token");
    CHECK(scrob_sign_in(SCROB_LISTENBRAINZ, LB_TOKEN) == 0);
    WAIT_FOR(state_of(SCROB_LISTENBRAINZ) == SCROB_ON);
    scrob_status(SCROB_LISTENBRAINZ, &st);
    CHECK(st.state == SCROB_ON);
    CHECK_STR(st.user, "lbuser");
    CHECK(!st.problem[0]);
    CHECK(locked_int(&g_lb_checks) == 2);
    CHECK(scrob_take_session(&which, user, sizeof user, key, sizeof key) == 1);
    CHECK(which == SCROB_LISTENBRAINZ);
    CHECK_STR(user, "lbuser");
    CHECK_STR(key, LB_TOKEN);
    pthread_mutex_lock(&g_mu);
    sent_before = g_sent;
    pthread_mutex_unlock(&g_mu);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_played_heard(lib, 4, 0, (int64_t)time(NULL), 600000);
    library_plays_wait();
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 2);
    scrob_send_now();
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);   /* (each sent to both) */
    pthread_mutex_lock(&g_mu);
    CHECKF(g_sent == sent_before + 4, "sent %d", g_sent - sent_before);
    CHECK(strstr(g_lb_body, "{\"listen_type\":\"import\",\"payload\":[{\"listened_at\":") == g_lb_body);
    CHECK(strstr(g_lb_body, "\"track_metadata\":{\"artist_name\":\"Artist A\",\"track_name\":\"One\",\"release_name\":\"Album\","
                            "\"additional_info\":{\"submission_client\":\"Fathom\",\"media_player\":\"Fathom\","
                            "\"release_artist_name\":\"Artist A\",\"tracknumber\":1,\"duration_ms\":200000}}") != NULL);
    CHECK(strstr(g_lb_body, "\"artist_name\":\"Artist B\",\"track_name\":\"Long\",\"additional_info\"") != NULL);   /* (no album) */
    CHECK(g_lb_body[strlen(g_lb_body) - 1] == '}' && strstr(g_lb_body, "]}") == g_lb_body + strlen(g_lb_body) - 2);
    pthread_mutex_unlock(&g_mu);
    scrob_now_playing("Artist A", "One", "Album", 200);
    WAIT_FOR(locked_int(&g_lb_np) == 1);
    CHECK(locked_int(&g_lb_np) == 1);
    scrob_sign_out(SCROB_LISTENBRAINZ);
    CHECK(state_of(SCROB_LISTENBRAINZ) == SCROB_OFF);

    /* signed out: what's kept for it let go, nothing more kept */
    __atomic_store_n(&g_up, 0, __ATOMIC_RELAXED);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_plays_wait();
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 1);
    scrob_sign_out(SCROB_LIBREFM);
    WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    CHECK(state() == SCROB_OFF);
    library_played_heard(lib, 1, 0, (int64_t)time(NULL), 200000);
    library_plays_wait();
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    /* plays still kept for a service signed out at a start that ended first (or whose letting go failed):
     * let go too, not sent to the next account signed in to */
    {
        char sql[256];
        snprintf(sql, sizeof sql, "INSERT INTO scrobbles(at, sure, boot, mono, artist, title, todo) VALUES (1, 1, 'b', 0, 'A', 'T', %u)",
                 SCROB_BIT(SCROB_LIBREFM));
        CHECK(t_db_exec(db, sql) == 0);
        scrob_send_now();
        WAIT_FOR(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM scrobbles") == 0);
    }

    CHECK(scrob_stop_wait(3000) == 1);
    library_close(lib);
    return t_result();
}
