/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Works for shuffle's "Keep works together" (library_shuffle_tracks): consecutive
 * tracks of an album whose titles share a prefix before ": ", two or more, form
 * one unit; a prefix on its own, or split by another track, doesn't. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "library/library.h"
#include "test_flac.h"
#include "test_util.h"

static const char *const TITLES[] = {
    "Suite in D: I. Prelude", "Suite in D: II. Air", "Suite in D: III. Gigue",   /* a work in three parts */
    "Interlude: Rain",                                                          /* a prefix on its own */
    "Song: Live", "Another Song", "Song: Live again",                           /* split: no work */
};
#define N ((int)(sizeof TITLES / sizeof TITLES[0]))

static int write_flac(const char *path, int track)
{
    char tr[64];
    snprintf(tr, sizeof tr, "%d", track);
    return t_write_flac(path, &(t_flac_t){.frames = 4410, .tags = {{"TITLE", TITLES[track - 1]}, {"ARTIST", "Some Ensemble"},
                                                                   {"ALBUM", "Suites"}, {"TRACKNUMBER", tr}}});
}

/* (one song: no track number when track is NULL) */
static void song(const char *music, const char *folder, const char *file, const char *title, const char *album,
                 const char *track, unsigned secs)
{
    char p[400];
    snprintf(p, sizeof p, "%s/%s", music, folder);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/%s/%s", music, folder, file);
    CHECK(t_write_flac(p, &(t_flac_t){.frames = 4410 * secs, .tags = {{"TITLE", title}, {"ARTIST", "Band"},
                                                                       {"ALBUM", album}, {"TRACKNUMBER", track}}}) == 0);
}

static const char *title_of(library_t *lib, int64_t id, char *buf, size_t cap)
{
    lib_track_t t;
    snprintf(buf, cap, "%s", library_track(lib, id, &t) ? "?" : t.title);
    return buf;
}

/* An album's songs that share a disc and track (no track numbers; one album
 * in two folders) come to the shuffle in the album view's order (by path),
 * their place there as their track: an album shuffle plays them so, and one
 * started on the album view's first song keeps every song. Found added out of
 * path order (ids not in path order), titles and lengths in another order
 * again. Many ties (the paths' index read) and few (each path looked up). */
static void test_album_order(const char *dir)
{
    char music[300], db[300], art[300], b[100];
    snprintf(music, sizeof music, "%s/order-music", dir);
    snprintf(db, sizeof db, "%s/order.db", dir);
    snprintf(art, sizeof art, "%s/order-art", dir);
    mkdir(music, 0755);
    song(music, "u", "03.flac", "Bravo", "Untracked", NULL, 1);
    song(music, "u", "04.flac", "Alpha", "Untracked", NULL, 3);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    song(music, "u", "01.flac", "Delta", "Untracked", NULL, 2);
    song(music, "u", "02.flac", "Charlie", "Untracked", NULL, 4);
    song(music, "o", "01.flac", "Other", "Other", "1", 2);
    CHECK(library_scan(lib, music, NULL, NULL) == 5);
    static const char *const WANT[] = {"Delta", "Charlie", "Bravo", "Alpha"};   /* (the paths' order) */
    lib_list_t view, songs;
    int64_t album = 0;
    CHECK(library_list(lib, LIB_SONGS, 0, &songs) == 5);
    for (int i = 0; i < songs.n; i++)
        if (!strcmp(title_of(lib, songs.ids[i], b, sizeof b), "Alpha")) album = library_track_album(lib, songs.ids[i]);
    CHECK(library_list(lib, LIB_ALBUM_TRACKS, album, &view) == 4);
    for (int i = 0; i < view.n; i++) CHECK_STR(title_of(lib, view.ids[i], b, sizeof b), WANT[i]);
    /* Shuffle all's rows: the album's in the album view's order, places 1..4 */
    shuf_track_t *all = NULL;
    int na = library_shuffle_tracks(lib, &all), k = 0;
    CHECK(na == 5);
    for (int i = 0; i < na; i++) {
        if (all[i].album != (uint32_t)album) continue;
        CHECK(k < 4 && all[i].id == (uint32_t)view.ids[k] && all[i].track == k + 1 && all[i].disc == 0);
        k++;
    }
    CHECK(k == 4);
    /* the same by id, in Songs' order (by title: as the player's Shuffle all
     * albums asks), and an album shuffle from the album view's first song */
    shuf_track_t t[5];
    CHECK(library_shuffle_tracks_for(lib, songs.ids, songs.n, t) == 5);
    int first = -1;
    for (int i = 0; i < songs.n; i++) {
        if (songs.ids[i] == view.ids[0]) first = i;
        for (int j = 0; j < na; j++) if (all[j].id == t[i].id) CHECK(!memcmp(&all[j], &t[i], sizeof t[i]));
    }
    shuf_opts_t o;
    shuf_default_opts(&o, 1764700000);
    o.mode = SHUF_MODE_ALBUMS;
    o.first = first;
    uint32_t out[5];
    long c = shuf_build(t, 5, &o, 42, NULL, 0, out);
    CHECKF(c == 5, "an album shuffle from the album's first song: %ld of 5", c);
    k = 0;
    for (long i = 0; i < c; i++)
        if (t[out[i]].album == (uint32_t)album) CHECK(k < 4 && songs.ids[out[i]] == view.ids[k++]);
    CHECK(c == 5 && k == 4 && songs.ids[out[0]] == view.ids[0]);
    free(all);
    library_list_free(&view);
    library_list_free(&songs);
    library_close(lib);

    /* few ties among many songs: one album in two folders, its later folder
     * found first (the paths each looked up) */
    snprintf(music, sizeof music, "%s/few-music", dir);
    snprintf(db, sizeof db, "%s/few.db", dir);
    snprintf(art, sizeof art, "%s/few-art", dir);
    mkdir(music, 0755);
    song(music, "Echo (2015)", "01.flac", "Later", "Echo", "1", 1);
    for (int a = 0; a < 13; a++)
        for (int i = 1; i <= 10; i++) {
            char folder[16], file[16], title[32], tr[8];
            snprintf(folder, sizeof folder, "f%02d", a);
            snprintf(file, sizeof file, "%02d.flac", i);
            snprintf(title, sizeof title, "Filler %d %d", a, i);
            snprintf(tr, sizeof tr, "%d", i);
            song(music, folder, file, title, folder, tr, 1);
        }
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 131);
    song(music, "Echo (1999)", "01.flac", "Earlier", "Echo", "1", 1);
    CHECK(library_scan(lib, music, NULL, NULL) == 132);
    na = library_shuffle_tracks(lib, &all);
    CHECK(na == 132);
    int seen = 0;
    for (int i = 0; i < na; i++) {
        title_of(lib, all[i].id, b, sizeof b);
        if (!strcmp(b, "Earlier")) { CHECK(seen == 0 && all[i].track == 1 && i + 1 < na); seen++; }
        else if (!strcmp(b, "Later")) { CHECK(seen == 1 && all[i].track == 2 && all[i - 1].album == all[i].album); seen++; }
    }
    CHECK(seen == 2);
    int64_t two[2] = {0, 0};                         /* (asked for by id: Later, then Earlier) */
    for (int i = 0; i < na; i++) {
        title_of(lib, all[i].id, b, sizeof b);
        if (!strcmp(b, "Later")) two[0] = all[i].id;
        if (!strcmp(b, "Earlier")) two[1] = all[i].id;
    }
    shuf_track_t by[2];
    CHECK(library_shuffle_tracks_for(lib, two, 2, by) == 2 && by[0].track == 2 && by[1].track == 1);
    free(all);
    library_close(lib);
}

/* Spoken word, by genre (left out of shuffles when asked): audiobooks however
 * written and in other languages, any case; music isn't */
static void test_spoken(const char *dir)
{
    static const struct { const char *genre; int spoken; } G[] = {
        {"Audiobook", 1}, {"Audio Book", 1}, {"Audiobooks", 1}, {"AUDIO BOOK", 1}, {"H\xC3\xB6rbuch", 1},
        {"H\xC3\x96RBUCH", 1}, {"H\xC3\xB6rb\xC3\xBC" "cher", 1}, {"Livre audio", 1}, {"Audiolibro", 1},
        {"Spoken Word", 1}, {"Podcast", 1}, {"Rock", 0}, {"Hip-Hop", 0}, {"Bookcore", 0},
    };
    enum { NG = sizeof G / sizeof G[0] };
    char music[300], db[300], art[300], p[400];
    snprintf(music, sizeof music, "%s/spoken-music", dir);
    snprintf(db, sizeof db, "%s/spoken.db", dir);
    snprintf(art, sizeof art, "%s/spoken-art", dir);
    mkdir(music, 0755);
    for (int i = 0; i < NG; i++) {
        char title[16];
        snprintf(title, sizeof title, "G%02d", i);
        snprintf(p, sizeof p, "%s/%02d.flac", music, i);
        CHECK(t_write_flac(p, &(t_flac_t){.frames = 4410, .tags = {{"TITLE", title}, {"ARTIST", "Reader"}, {"ALBUM", title},
                                                                   {"GENRE", G[i].genre}}}) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == NG);
    shuf_track_t *t = NULL;
    int n = library_shuffle_tracks(lib, &t);
    CHECK(n == NG);
    for (int i = 0; i < n; i++) {
        lib_track_t tr;
        int g = library_track(lib, t[i].id, &tr) == 0 ? atoi(tr.title + 1) : -1;
        CHECKF(g >= 0 && g < NG && !!(t[i].flags & SHUF_F_SPOKEN) == G[g].spoken, "genre %s: spoken %d",
               g >= 0 && g < NG ? G[g].genre : "?", !!(t[i].flags & SHUF_F_SPOKEN));
    }
    free(t);
    library_close(lib);
}

/* The row of song `id` as shuffle_order found it before library_shuffle_in_order
 * (a second array of the context's rows, each looked up among all of them) */
static shuf_track_t row_of(const shuf_track_t *all, int na, int64_t id)
{
    for (int k = 0; id > 0 && k < na; k++)
        if (all[k].id == id) return all[k];
    shuf_track_t t;
    memset(&t, 0, sizeof t);
    t.id = (uint32_t)id;
    t.album = t.artist = 0x80000000u | t.id;
    return t;
}

static uint64_t rnd(uint64_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

/* Shuffle all's rows put in its songs' order in the array they were read
 * into (no second copy of them all: 1.6 MB with 50,000 songs): the same rows
 * as looked up one by one, so the same shuffle for the same seed. Songs named
 * twice, songs not in the library (or not songs: 0, below 0), a few songs of
 * many, more named than there are; ids close together (looked up through a
 * table) and far apart (by sorting). */
static void test_in_order(library_t *lib)
{
    uint64_t s = 0x9e3779b97f4a7c15ull;
    for (int trial = 0; trial < 400; trial++) {
        int na = (int)(rnd(&s) % 300), n = (int)(rnd(&s) % 400), sparse = trial % 3 == 0;
        int room = (na > n ? na : n) + (int)(rnd(&s) % 3);
        shuf_track_t *rows = malloc((size_t)(room + 1) * sizeof *rows), *all = malloc((size_t)(na + 1) * sizeof *all);
        int64_t *ids = malloc((size_t)(room + 1) * sizeof *ids);   /* (room: for na too) */
        uint32_t next = 1;
        for (int k = 0; k < na; k++) {
            uint32_t w[8];
            for (int j = 0; j < 8; j++) w[j] = (uint32_t)rnd(&s);
            memcpy(&all[k], w, sizeof all[k]);
            next += sparse ? 1 + (uint32_t)(rnd(&s) % 5000000) : 1 + (uint32_t)(rnd(&s) % 3);
            all[k].id = next;
        }
        for (int k = na - 1; k > 0; k--) {           /* (in any order, as albums put them) */
            int j = (int)(rnd(&s) % (uint64_t)(k + 1));
            shuf_track_t x = all[k];
            all[k] = all[j];
            all[j] = x;
        }
        for (int i = 0; i < n; i++) {
            uint64_t r = rnd(&s) % 20;
            if (r < 15 && na > 0) ids[i] = all[rnd(&s) % (uint64_t)na].id;   /* (some named twice) */
            else if (r < 18) ids[i] = (int64_t)next + 1 + (int64_t)(rnd(&s) % 1000);   /* not in the library */
            else if (r < 19) ids[i] = (trial & 1) ? 0 : -(int64_t)(rnd(&s) % 100);
            else ids[i] = (int64_t)(rnd(&s) % (next + 2));                  /* (between theirs, or theirs) */
        }
        if (trial % 7 == 1 && na > 0) {              /* Shuffle all: every song once, in another order */
            n = na;
            for (int i = 0; i < n; i++) ids[i] = all[(i * 7 + 3) % na].id;
            if (na % 7 == 0) n = 0;
        }
        memcpy(rows, all, (size_t)na * sizeof *rows);
        CHECK(library_shuffle_in_order(rows, na, room, ids, n) == n);
        int same = 1;
        for (int i = 0; i < n; i++) {
            shuf_track_t want = row_of(all, na, ids[i]);
            same &= !memcmp(&rows[i], &want, sizeof want);
        }
        CHECKF(same, "trial %d: %d of %d rows (ids %s) put in order", trial, n, na, sparse ? "far apart" : "close");
        if (na > 0 && n > na) CHECK(library_shuffle_in_order(rows, na, n - 1, ids, n) == -1);   /* (no room: refused) */
        free(rows);
        free(all);
        free(ids);
    }

    /* a library's: the same rows, and the same order from the same seed */
    lib_list_t songs;
    CHECK(library_list(lib, LIB_SONGS, 0, &songs) == N);
    int64_t ctx[N + 2];
    for (int i = 0; i < N; i++) ctx[i] = songs.ids[N - 1 - i];
    ctx[N] = songs.ids[2];                           /* (Play next of one it has) */
    ctx[N + 1] = 99999;                              /* (gone since) */
    shuf_track_t *all = NULL, *t = NULL, want[N + 2];
    int na = library_shuffle_tracks(lib, &all), room = N + 2;
    CHECK(na == N);
    for (int i = 0; i < N + 2; i++) want[i] = row_of(all, na, ctx[i]);
    CHECK(library_shuffle_tracks_room(lib, &t, &room) == N && room >= N + 2);
    CHECK(t && library_shuffle_in_order(t, N, room, ctx, N + 2) == N + 2 && !memcmp(t, want, sizeof want));
    shuf_opts_t o;
    shuf_default_opts(&o, 1800000000);
    o.skip_interludes = 0;
    uint32_t a[N + 2], b[N + 2];
    long ca = shuf_build(want, N + 2, &o, 12345, NULL, 0, a), cb = shuf_build(t, N + 2, &o, 12345, NULL, 0, b);
    CHECK(ca == N + 2 && ca == cb && !memcmp(a, b, sizeof a));
    free(all);
    free(t);
    library_list_free(&songs);
}

int main(void)
{
    char dir[200];
    t_mkdtemp(dir, sizeof dir, "fathom-test-works");
    char path[300], music[300], db[300], art[300];
    snprintf(music, sizeof music, "%s/music", dir);
    mkdir(music, 0755);
    for (int i = 1; i <= N; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i);
        if (write_flac(path, i)) { fprintf(stderr, "cannot write %s\n", path); return 1; }
    }
    snprintf(db, sizeof db, "%s/lib.db", dir);
    snprintf(art, sizeof art, "%s/art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == N);

    shuf_track_t *t = NULL;
    int n = library_shuffle_tracks(lib, &t);
    CHECK(n == N);
    uint32_t unit[N + 1] = {0};
    for (int i = 0; i < n; i++) if (t[i].track >= 1 && t[i].track <= N) unit[t[i].track] = t[i].unit;
    CHECK(unit[1] && unit[1] == unit[2] && unit[2] == unit[3]);   /* the suite, together */
    CHECK(unit[4] == 0);                                          /* a lone prefix */
    CHECK(unit[5] == 0 && unit[6] == 0 && unit[7] == 0);          /* split by another track */
    /* the same songs asked for by id, in another order (a playlist shuffled
     * without reading the whole library): the same rows, the same works; one
     * that's gone comes back as its id alone */
    int64_t ids[N + 1];
    shuf_track_t by[N + 1];
    for (int i = 0; i < n; i++) ids[i] = t[n - 1 - i].id;
    ids[n] = 99999;
    CHECK(library_shuffle_tracks_for(lib, ids, n + 1, by) == n + 1);
    for (int i = 0; i < n; i++) CHECK(!memcmp(&by[i], &t[n - 1 - i], sizeof by[i]));
    CHECK(by[n].id == 99999 && by[n].album == 0 && by[n].duration_ms == 0 && by[n].unit == 0);
    /* a few of them only: works among those asked for (two parts of the suite still go together) */
    int64_t two[2] = {0, 0};
    for (int i = 0; i < n; i++) {
        if (t[i].track == 1) two[0] = t[i].id;
        if (t[i].track == 3) two[1] = t[i].id;
    }
    CHECK(library_shuffle_tracks_for(lib, two, 2, by) == 2 && by[0].unit && by[0].unit == by[1].unit);
    /* and two with another song of the album between them aren't one (not one
     * in library_shuffle_tracks either): asked for without the song between */
    int64_t split[2] = {0, 0};
    for (int i = 0; i < n; i++) {
        if (t[i].track == 5) split[0] = t[i].id;
        if (t[i].track == 7) split[1] = t[i].id;
    }
    CHECK(library_shuffle_tracks_for(lib, split, 2, by) == 2 && by[0].unit == 0 && by[1].unit == 0);
    /* a song named twice (a playlist may): no work of one song, played twice
     * running; with another part, a work of the two and the second time on its own */
    int64_t twice[3] = {two[0], two[0], two[1]};
    CHECK(library_shuffle_tracks_for(lib, twice, 2, by) == 2 && by[0].unit == 0 && by[1].unit == 0);
    CHECK(library_shuffle_tracks_for(lib, twice, 3, by) == 3 && by[0].unit && by[0].unit == by[2].unit && by[1].unit == 0);
    CHECK(library_top_track(lib) >= N);
    free(t);
    test_in_order(lib);
    library_close(lib);

    test_album_order(dir);
    test_spoken(dir);
    return t_result();
}
