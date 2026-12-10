/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Search's shortcut (library_search: the closest songs from their keys'
 * ranges, and no full pass when they're enough) against the full pass, on a
 * library of 4,000 songs whose names start alike ("The", "the the", "T",
 * accents, apostrophes, digits): every 1- and 2-letter search and some
 * longer ones, with and without a space after them, give the same list in the
 * same order, item by item, and the shortcut is taken whenever it can be. A
 * search stopped anywhere (here, or from another thread) finds nothing or
 * all of it, never part.
 *
 * And the lists read in one step (Songs, Never played: list_sql_one) on the
 * same library, its sort names, albums, discs and plays chosen to tie: the
 * same ids in the same order as a row a step (and read in one step, not
 * fallen back).
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "library/library.h"
#include "test_db.h"
#include "test_util.h"

#define SONGS 4000

static const char *const WORDS[] = {
    "The", "the", "T", "Th", "Them", "There", "Theme", "A", "An", "Love", "Lov", "Lovely", "Night", "Nights",
    "Ñandú", "Café", "Don't", "AC/DC", "99", "9", "Live", "L", "x", "Xo", "Song", "So", "In", "On", "Of",
    "Ève", "eve", "Ô", "Hé", "He", "Her", "Here", "Sun", "Summer", "S", "Two", "Tw", "Ten", "Être",
};
#define NW (int)(sizeof WORDS / sizeof WORDS[0])

static unsigned g_seed = 12345;
static unsigned rnd(unsigned n) { g_seed = g_seed * 1103515245u + 12345u; return (g_seed >> 8) % n; }

static void name(char *out, size_t cap, int maxw)
{
    int n = 1 + (int)rnd((unsigned)maxw);
    size_t l = 0;
    out[0] = '\0';
    for (int i = 0; i < n && l + 1 < cap; i++)
        l += (size_t)snprintf(out + l, cap - l, "%s%s", i ? (rnd(8) ? " " : "  ") : (rnd(10) ? "" : " "), WORDS[rnd(NW)]);
}

static char *sql_q(const char *s)
{
    return sqlite3_mprintf("%Q", s);
}

static int same(const lib_search_t *a, const lib_search_t *b)
{
    if (a->n != b->n || a->n_artists != b->n_artists || a->n_albums != b->n_albums || a->n_songs != b->n_songs) return 0;
    for (int i = 0; i < a->n; i++)
        if (a->hits[i].kind != b->hits[i].kind || a->hits[i].id != b->hits[i].id || a->hits[i].tier != b->hits[i].tier)
            return 0;
    for (int i = 0; i < a->n_songs; i++)
        if (a->songs[i] != b->songs[i]) return 0;
    return 1;
}

static int g_full_close;   /* searches whose whole list was close (tiers 1-2): the shortcut's */

static void compare(library_t *lib, const char *q)
{
    lib_search_t a, b;
    library_test_search_ranges(0);
    library_search(lib, q, &a);
    library_test_search_ranges(1);
    library_search(lib, q, &b);
    CHECKF(same(&a, &b), "\"%s\": %d found (%d %d %d) by the full pass, %d (%d %d %d) with the ranges", q, a.n,
           a.n_artists, a.n_albums, a.n_songs, b.n, b.n_artists, b.n_albums, b.n_songs);
    int close = a.n == LIB_SEARCH_MAX;
    for (int i = 0; i < a.n && close; i++) close = a.hits[i].tier <= 2;
    g_full_close += close;
    library_search_free(&a);
    library_search_free(&b);
}

/* A search on its own thread and reader, as the Search worker runs one,
 * stopped from this thread part way (or not, if it's quicker) */
typedef struct { library_t *rd; unsigned now, gen; int n, done; lib_search_t r; } stop_job_t;

static void *stop_job(void *arg)
{
    stop_job_t *j = arg;
    library_search_stop_on(j->rd, &j->now, j->gen);
    j->n = library_search(j->rd, "a", &j->r);
    __atomic_store_n(&j->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

int main(void)
{
    char dir[200], db[300], art[300], buf[200];
    t_mkdtemp(dir, sizeof dir, "fathom-test-search");
    snprintf(db, sizeof db, "%s/lib.db", dir);
    snprintf(art, sizeof art, "%s/art", dir);
    library_t *lib = library_open(db, art);       /* (the tables) */
    CHECK(lib);
    library_close(lib);

    /* artists, albums and songs written straight in; their keys made as the library opens */
    sqlite3 *h = NULL;
    CHECK(sqlite3_open(db, &h) == SQLITE_OK);
    sqlite3_exec(h, "BEGIN", NULL, NULL, NULL);
    for (int i = 1; i <= 300; i++) {
        name(buf, sizeof buf, 3);
        char *n = sql_q(buf), *sql = sqlite3_mprintf("INSERT INTO artists(id, key, name, nalbums) VALUES(%d, 'ar%d', %s, %d)",
                                                    i, i, n, (int)rnd(3));
        CHECK(sqlite3_exec(h, sql, NULL, NULL, NULL) == SQLITE_OK);
        sqlite3_free(sql);
        sqlite3_free(n);
    }
    for (int i = 1; i <= 600; i++) {
        name(buf, sizeof buf, 3);
        char *n = sql_q(buf), *sql = sqlite3_mprintf("INSERT INTO albums(id, key, title, sort, year, artist_id)"
                                                    " VALUES(%d, 'al%d', %s, 's%d', %d, %d)", i, i, n, (int)rnd(40),
                                                    rnd(3) ? 1990 + (int)rnd(4) : 0, 1 + (int)rnd(300));
        CHECK(sqlite3_exec(h, sql, NULL, NULL, NULL) == SQLITE_OK);
        sqlite3_free(sql);
        sqlite3_free(n);
    }
    for (int i = 1; i <= SONGS; i++) {
        char t[200], ar[200], al[200];
        name(t, sizeof t, 4);
        name(ar, sizeof ar, 2);
        name(al, sizeof al, 3);
        char *qt = sql_q(t), *qa = sql_q(ar), *ql = sql_q(al);
        char *sql = sqlite3_mprintf("INSERT INTO tracks(path, title, sort, artist, album_artist, album, album_id, artist_id,"
                                    " disc, track, play_count, skip_count)"
                                    " VALUES('/m/%d.flac', %s, %s, %s, %s, %s, %d, %d, %d, %d, %d, %d)", i, qt,
                                    rnd(5) ? "NULL" : "'same'", qa, rnd(4) ? qa : "NULL", ql, 1 + (int)rnd(600),
                                    1 + (int)rnd(300), (int)rnd(3), (int)rnd(12), rnd(3) ? 0 : (int)rnd(5),
                                    rnd(4) ? 0 : (int)rnd(3));
        CHECK(sqlite3_exec(h, sql, NULL, NULL, NULL) == SQLITE_OK);
        sqlite3_free(sql);
        sqlite3_free(qt);
        sqlite3_free(qa);
        sqlite3_free(ql);
    }
    sqlite3_exec(h, "COMMIT", NULL, NULL, NULL);
    /* (as a library from before 9 is opened: every key written) */
    sqlite3_exec(h, "PRAGMA user_version=8", NULL, NULL, NULL);
    sqlite3_close(h);

    lib = library_open(db, art);
    CHECK(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE search IS NULL") == 0);
    CHECK(library_check_plans(lib, stdout) == 0);

    static const char ALNUM[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    int n = 0, by0, st0, by1, st1;
    library_test_search_counts(&by0, &st0);
    for (const char *c = ALNUM; *c; c++) {
        for (int sp = 0; sp < 2; sp++) {
            snprintf(buf, sizeof buf, "%c%s", *c, sp ? " " : "");
            compare(lib, buf);
            n++;
            for (const char *d = ALNUM; *d; d++) {
                snprintf(buf, sizeof buf, "%c%c%s", *c, *d, sp ? " " : "");
                compare(lib, buf);
                n++;
            }
        }
    }
    static const char *const MORE[] = {
        "the", "the ", "the t", "the th", "the the", "the the ", "the the t", "t", "th", "the them", "THE",
        "love n", "love ", "lov", "lovely night", "night the", "nandu", "ñandú", "cafe", "café ", "dont", "don't",
        "ac dc", "ac", "99", "9 ", "eve", "ève", "o", "o ", "he", "he ", "her", "so ", "song ", "s", "sun summer",
        "two ten", "tw", "etre", "  the  ", "the 9", "x xo", "a", "an ", "in the", "on the night", "of",
        "the the the", "the the the the", "t t", "t th", "a a a a a a a a a",
        "longwordlongwordlongwordlongwordlongwordlongwordlongwordlongwordlongword",
    };
    for (size_t i = 0; i < sizeof MORE / sizeof MORE[0]; i++, n++) compare(lib, MORE[i]);
    printf("%d searches, %d of them answered by the closest songs alone\n", n, g_full_close);
    CHECK(g_full_close >= 20);                     /* (the shortcut could be taken, and often) */
    library_test_search_counts(&by1, &st1);
    CHECKF(by1 - by0 == g_full_close, "%d answered by the closest songs alone, %d could have been", by1 - by0,
           g_full_close);                          /* (and was, each time) */

    /* stopped part way, wherever that is (the artists, the albums, the closest
     * songs' ranges, the full pass): nothing found, or all of it */
    {
        static const char *const Q[] = {"the", "t", "s", "love "};
        for (size_t i = 0; i < sizeof Q / sizeof Q[0]; i++) {
            lib_search_t whole, r;
            library_search(lib, Q[i], &whole);
            for (int at = 0;; at += 7) {
                library_test_search_stop_after(at);
                int got = library_search(lib, Q[i], &r);
                library_test_search_stop_after(-1);
                CHECKF(got == 0 ? r.n == 0 : same(&r, &whole), "\"%s\" stopped at name %d: %d found (%d whole)",
                       Q[i], at, got, whole.n);
                library_search_free(&r);
                if (got) break;                    /* (it ended before the stop) */
            }
            library_search_free(&whole);
        }
        int by2, st2;
        library_test_search_counts(&by2, &st2);
        CHECKF(st2 > st1, "stopped in the closest songs' ranges %d times", st2 - st1);
    }

    /* a pass that fails part way (busy, short of memory), wherever that is: tried
     * once more, so the whole list; failing again, nothing and "failed", never a
     * list short of some as if it were all */
    {
        static const char *const Q[] = {"the", "t", "s", "love "};
        int failed_twice = 0;
        for (size_t i = 0; i < sizeof Q / sizeof Q[0]; i++) {
            lib_search_t whole, r;
            library_search(lib, Q[i], &whole);
            CHECK(!whole.failed);
            for (int at = 0; at < 400; at += 13) {
                library_test_search_fail(at, 1);
                int got = library_search(lib, Q[i], &r);
                library_test_search_fail(-1, 0);
                CHECKF(!r.failed && got == whole.n && same(&r, &whole), "\"%s\" failed once at name %d: %d found (%d whole)",
                       Q[i], at, got, whole.n);
                library_search_free(&r);
                library_test_search_fail(at, 2);
                got = library_search(lib, Q[i], &r);
                library_test_search_fail(-1, 0);
                failed_twice += r.failed;
                CHECKF(got == 0 ? r.failed && r.n == 0 : !r.failed && same(&r, &whole),
                       "\"%s\" failed twice at name %d: %d found, failed %d", Q[i], at, got, r.failed);
                library_search_free(&r);
            }
            library_search_free(&whole);
        }
        CHECKF(failed_twice > 20, "failed twice: %d searches said so", failed_twice);
    }

    /* Songs and Never played in one step, and a row a step */
    {
        static const struct { lib_view_t v; int64_t parent; int min; } L[] = {{LIB_SONGS, 0, SONGS}, {LIB_SMART, LIB_SMART_NEVER, 100}};
        for (size_t i = 0; i < sizeof L / sizeof L[0]; i++) {
            lib_list_t a, b;
            library_test_list_one(0);
            int na = library_list(lib, L[i].v, L[i].parent, &a);
            int one = library_test_list_one(1);
            int nb = library_list(lib, L[i].v, L[i].parent, &b);
            CHECKF(library_test_list_one(1) == one + 1, "list %zu not read in one step", i);
            CHECKF(na >= L[i].min && na == nb && !memcmp(a.ids, b.ids, (size_t)na * sizeof *a.ids),
                   "list %zu: %d a row a step, %d in one step", i, na, nb);
            library_list_free(&a);
            library_list_free(&b);
        }
    }

    /* stopped from another thread while it runs: nothing found, or all of it */
    {
        library_t *rd = library_open_reader(lib);
        CHECK(rd);
        lib_search_t whole;
        library_test_search_ranges(0);             /* (the full pass: long enough to be stopped in) */
        double t0 = now_s();
        int want = library_search(lib, "a", &whole);
        double took = now_s() - t0;
        int stopped = 0, finished = 0;
        for (int k = 0; rd && k < 40; k++) {
            stop_job_t j = {.rd = rd, .now = 7, .gen = 7};
            pthread_t t;
            CHECK(pthread_create(&t, NULL, stop_job, &j) == 0);
            /* (from at once to twice as long as a whole search takes) */
            for (double end = now_s() + took * k / 20; now_s() < end && !__atomic_load_n(&j.done, __ATOMIC_ACQUIRE);)
                continue;
            __atomic_store_n(&j.now, 8, __ATOMIC_RELAXED);
            pthread_join(t, NULL);
            CHECKF(j.n == 0 ? j.r.n == 0 : same(&j.r, &whole), "stopped search: %d found (%d whole)", j.n, want);
            stopped += j.n == 0;
            finished += j.n == want;
            library_search_free(&j.r);
        }
        library_search_free(&whole);
        printf("stopped from another thread: %d stopped, %d finished first\n", stopped, finished);
        CHECK(stopped > 0 && finished > 0);
        library_test_search_ranges(1);
        library_close(rd);
    }

    /* told to stop: nothing found; told otherwise again, found */
    unsigned now = 2;
    lib_search_t r;
    library_search_stop_on(lib, &now, 1);
    CHECK(library_search(lib, "the", &r) == 0 && r.n == 0);
    library_search_free(&r);
    library_test_search_ranges(0);
    CHECK(library_search(lib, "the", &r) == 0 && r.n == 0);
    library_search_free(&r);
    library_test_search_ranges(1);
    library_search_stop_on(lib, &now, 2);
    CHECK(library_search(lib, "the", &r) > 0);
    library_search_free(&r);
    library_search_stop_on(lib, NULL, 0);
    CHECK(library_search(lib, "the", &r) > 0);
    library_search_free(&r);

    library_close(lib);
    t_rm_rf(dir);
    return t_result();
}
