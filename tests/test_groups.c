/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Genres, Composers, Years and Folders (app/library/library.c), on a small
 * generated library in nested folders. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

#include <sqlite3.h>

#include "library/library.h"
#include "test_flac.h"
#include "test_util.h"

typedef struct { const char *dir, *file, *title, *artist, *album, *genre, *composer, *year; int track; const char *album_artist; } spec_t;

static const spec_t SPECS[] = {
    {"Ana Ruiz/First Light", "01.flac", "Morning", "Ana Ruiz", "First Light", "Jazz", "", "2019", 1, NULL},
    {"Ana Ruiz/First Light", "02.flac", "Noon", "Ana Ruiz", "First Light", "Jazz", "", "2019", 2, NULL},
    {"Ana Ruiz/Second", "01.flac", "Evening", "Ana Ruiz", "Second", "jazz", "", "2022", 1, NULL},       /* same genre, other case */
    {"Bach Works/Suites", "01.flac", "Suite 1: Prelude", "Some Ensemble", "Suites", "Classical", "J. S. Bach", "2019", 1, NULL},
    {"Bach Works/Suites", "02.flac", "Suite 1: Air", "Some Ensemble", "Suites", "Classical", "J. S. Bach", "2019", 2, NULL},
    {"Bach Works/Suites", "03.flac", "Bonus", "Some Ensemble", "Suites", "Classical", "Anon", "2019", 3, NULL},
    {"", "loose.flac", "Loose Song", "Nobody", "Loose", "", "", "", 1, NULL},                             /* at the top */
};
#define N ((int)(sizeof SPECS / sizeof SPECS[0]))

/* (a tag that is empty is left out) */
static int write_flac(const char *path, const spec_t *sp)
{
    char tr[8];
    snprintf(tr, sizeof tr, "%d", sp->track);
    return t_write_flac(path, &(t_flac_t){.frames = 4410, .tags = {
        {"TITLE", t_flac_some(sp->title)}, {"ARTIST", t_flac_some(sp->artist)}, {"ALBUM", t_flac_some(sp->album)},
        {"ALBUMARTIST", t_flac_some(sp->album_artist)}, {"GENRE", t_flac_some(sp->genre)},
        {"COMPOSER", t_flac_some(sp->composer)}, {"DATE", t_flac_some(sp->year)}, {"TRACKNUMBER", tr}}});
}

static void mkdirs(const char *path)
{
    char p[600];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') { *s = '\0'; mkdir(p, 0755); *s = '/'; }
    mkdir(p, 0755);
}

/* main of row i of list l */
static const char *row(library_t *lib, const lib_list_t *l, int i, char *meta)
{
    static char main[256];
    char m[64];
    library_row(lib, l->view, l->ids[i], main, sizeof main, meta ? meta : m, 64);
    return main;
}

/* One thread's lists: an artist's songs on an album, over and over, on a
 * connection of its own; how many weren't that album's */
typedef struct { const char *db, *art; int64_t artist, album; int want, wrong; } list_job_t;

static void *list_job(void *arg)
{
    list_job_t *j = arg;
    library_t *l = library_open(j->db, j->art);
    for (int i = 0; l && i < 3000; i++) {
        lib_list_t t;
        int n = library_list_credit_tracks(l, j->artist, j->album, &t);
        for (int k = 0; k < t.n; k++) j->wrong += library_track_album(l, t.ids[k]) != j->album;
        j->wrong += n != j->want;
        library_list_free(&t);
    }
    if (!l) j->wrong = -1;
    library_close(l);
    return NULL;
}

int main(void)
{
    char dir[200];
    t_mkdtemp(dir, sizeof dir, "fathom-test-groups");
    char music[300], path[700], db[300], art[300], meta[64], name[128];
    snprintf(music, sizeof music, "%s/music", dir);
    for (int i = 0; i < N; i++) {
        snprintf(path, sizeof path, "%s/%s", music, SPECS[i].dir);
        mkdirs(path);
        snprintf(path, sizeof path, "%s/%s%s%s", music, SPECS[i].dir, *SPECS[i].dir ? "/" : "", SPECS[i].file);
        if (write_flac(path, &SPECS[i])) { fprintf(stderr, "cannot write %s\n", path); return 1; }
    }
    snprintf(db, sizeof db, "%s/lib.db", dir);
    snprintf(art, sizeof art, "%s/art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == N);
    lib_list_t l, a;

    /* Genres: Jazz and jazz are one; untagged tracks aren't a genre */
    CHECK(library_list(lib, LIB_GENRES, 0, &l) == 2);
    CHECK(!strcmp(row(lib, &l, 0, meta), "Classical") && !strcmp(meta, "1"));
    CHECK(!strcasecmp(row(lib, &l, 1, meta), "Jazz") && !strcmp(meta, "2"));          /* two albums */
    CHECK(library_list(lib, LIB_GENRE_ALBUMS, l.ids[1], &a) == 2);
    CHECK(!strcmp(row(lib, &a, 0, NULL), "First Light") && !strcmp(row(lib, &a, 1, NULL), "Second"));
    CHECK(library_genre_name(lib, l.ids[0], name, sizeof name) == 0 && !strcmp(name, "Classical"));
    library_list_free(&a);
    library_list_free(&l);

    /* Composers: Anon and J. S. Bach, each on the Suites album */
    CHECK(library_list(lib, LIB_COMPOSERS, 0, &l) == 2);
    CHECK(!strcmp(row(lib, &l, 0, NULL), "Anon") && !strcmp(row(lib, &l, 1, NULL), "J. S. Bach"));
    CHECK(library_list(lib, LIB_COMPOSER_ALBUMS, l.ids[1], &a) == 1 && !strcmp(row(lib, &a, 0, NULL), "Suites"));
    lib_list_t t;
    CHECK(library_list_composer_tracks(lib, l.ids[1], a.ids[0], &t) == 2);
    CHECK(!strcmp(row(lib, &t, 0, NULL), "Suite 1: Prelude") && !strcmp(row(lib, &t, 1, NULL), "Suite 1: Air"));
    /* ...and what Now Playing shows of a song beyond its title: its album's artist, genre,
     * composer and file's size (none of them: empty) */
    CHECK(library_list(lib, LIB_SONGS, 0, &t) == N);
    int seen = 0;
    for (int i = 0; i < t.n; i++) {
        lib_track_t tk;
        lib_track_more_t more;
        CHECK(library_track(lib, t.ids[i], &tk) == 0 && library_track_more(lib, t.ids[i], &more) == 0);
        struct stat fs;
        CHECK(stat(tk.path, &fs) == 0 && more.size == (int64_t)fs.st_size);
        if (!strcmp(tk.title, "Suite 1: Air")) {
            CHECK(!strcmp(more.album_artist, "Some Ensemble") && !strcmp(more.genre, "Classical") &&
                  !strcmp(more.composer, "J. S. Bach"));
            seen++;
        }
        if (!strcmp(tk.title, "Loose Song")) {
            CHECK(!strcmp(more.album_artist, "Nobody") && !more.genre[0] && !more.composer[0]);
            seen++;
        }
    }
    CHECK(seen == 2);
    lib_track_more_t none;
    CHECK(library_track_more(lib, 999999, &none) == -1 && !none.album_artist[0] && none.size == 0);
    library_list_free(&t);
    library_list_free(&a);
    library_list_free(&l);

    /* Years: newest first, untagged left out */
    CHECK(library_list(lib, LIB_YEARS, 0, &l) == 2);
    CHECK(l.ids[0] == 2022 && l.ids[1] == 2019);
    CHECK(!strcmp(row(lib, &l, 1, meta), "2019") && !strcmp(meta, "2"));             /* First Light, Suites */
    CHECK(library_list(lib, LIB_YEAR_ALBUMS, 2019, &a) == 2);
    /* (a year's albums show their artist, not the year again) */
    CHECK(!strcmp(row(lib, &a, 0, meta), "First Light") && !strcmp(meta, "Ana Ruiz"));
    CHECK(!strcmp(row(lib, &a, 1, meta), "Suites") && !strcmp(meta, "Some Ensemble"));
    library_list_free(&a);
    CHECK(library_list(lib, LIB_ALBUMS, 0, &a) > 0);   /* (so do all albums) */
    int found = 0;
    for (int i = 0; i < a.n; i++)
        if (!strcmp(row(lib, &a, i, meta), "First Light")) found = !strcmp(meta, "Ana Ruiz");
    CHECK(found);
    library_list_free(&a);
    library_list_free(&l);

    /* Folders: the top shows the two folders (as -id), then the loose song */
    CHECK(library_list(lib, LIB_FOLDER, 0, &l) == 3);
    CHECK(l.ids[0] < 0 && l.ids[1] < 0 && l.ids[2] > 0);
    CHECK(!strcmp(row(lib, &l, 0, meta), "Ana Ruiz") && !strcmp(meta, "3"));
    CHECK(!strcmp(row(lib, &l, 1, meta), "Bach Works") && !strcmp(meta, "3"));
    CHECK(!strcmp(row(lib, &l, 2, NULL), "Loose Song"));
    CHECK(library_folder_name(lib, -l.ids[0], name, sizeof name) == 0 && !strcmp(name, "Ana Ruiz"));
    CHECK(library_folder_name(lib, 0, name, sizeof name) == 0 && !strcmp(name, "Folders"));
    lib_list_t f;
    CHECK(library_list(lib, LIB_FOLDER, -l.ids[0], &f) == 2);                        /* its two album folders */
    CHECK(!strcmp(row(lib, &f, 0, NULL), "First Light") && !strcmp(row(lib, &f, 1, NULL), "Second"));
    lib_list_t g;
    CHECK(library_list(lib, LIB_FOLDER, -f.ids[0], &g) == 2 && g.ids[0] > 0 && !strcmp(row(lib, &g, 0, NULL), "Morning"));
    library_list_free(&g);
    library_list_free(&f);
    library_list_free(&l);

    /* Menu on a genre, a composer, a year, a folder: the songs under it, album
     * by album (a folder's: its folders' too) */
    {
        lib_list_t s;
        CHECK(library_list(lib, LIB_GENRES, 0, &l) == 2);
        CHECK(library_group_tracks(lib, LIB_GENRES, l.ids[1], &s) == 3);              /* Jazz: First Light, then Second */
        CHECK(!strcmp(row(lib, &s, 0, NULL), "Morning") && !strcmp(row(lib, &s, 1, NULL), "Noon") &&
              !strcmp(row(lib, &s, 2, NULL), "Evening"));
        library_list_free(&s);
        library_list_free(&l);
        CHECK(library_list(lib, LIB_COMPOSERS, 0, &l) == 2);
        CHECK(library_group_tracks(lib, LIB_COMPOSERS, l.ids[1], &s) == 2);           /* Bach's two, not Anon's */
        CHECK(!strcmp(row(lib, &s, 0, NULL), "Suite 1: Prelude"));
        library_list_free(&s);
        library_list_free(&l);
        CHECK(library_group_tracks(lib, LIB_YEARS, 2019, &s) == 5);                    /* First Light, Suites */
        CHECK(!strcmp(row(lib, &s, 0, NULL), "Morning") && !strcmp(row(lib, &s, 2, NULL), "Suite 1: Prelude"));
        library_list_free(&s);
        CHECK(library_list(lib, LIB_FOLDER, 0, &l) == 3);
        CHECK(library_group_tracks(lib, LIB_FOLDER, -l.ids[0], &s) == 3);             /* Ana Ruiz: both folders in it */
        CHECK(!strcmp(row(lib, &s, 0, NULL), "Morning") && !strcmp(row(lib, &s, 2, NULL), "Evening"));
        library_list_free(&s);
        CHECK(library_group_tracks(lib, LIB_FOLDER, 0, &s) == N);                      /* the top: everything */
        library_list_free(&s);
        library_list_free(&l);
        CHECK(library_group_tracks(lib, LIB_SONGS, 0, &s) == -1);
    }

    /* A rescan with nothing changed keeps the same ids (open lists stay right) */
    CHECK(library_list(lib, LIB_GENRES, 0, &l) == 2);
    int64_t before = l.ids[0];
    library_list_free(&l);
    CHECK(library_scan(lib, music, NULL, NULL) == N);
    CHECK(library_list(lib, LIB_GENRES, 0, &l) == 2 && l.ids[0] == before);
    library_list_free(&l);

    /* Retagged with another spelling (case only): the names follow, ids kept */
    for (int i = 0; i < 3; i++) {                 /* Ana Ruiz's three tracks */
        spec_t sp = SPECS[i];
        sp.artist = "ANA RUIZ";
        if (i < 2) sp.genre = "JAZZ";             /* (the third was "jazz" already) */
        snprintf(path, sizeof path, "%s/%s/%s", music, sp.dir, sp.file);
        CHECK(write_flac(path, &sp) == 0);
        struct utimbuf tb = {time(NULL) + 100, time(NULL) + 100};   /* (a new date, as a retag gives) */
        utime(path, &tb);
    }
    CHECK(library_scan(lib, music, NULL, NULL) == N);
    CHECK(library_list(lib, LIB_GENRES, 0, &l) == 2 && l.ids[0] == before && !strcmp(row(lib, &l, 1, NULL), "JAZZ"));   /* (Classical, JAZZ) */
    library_list_free(&l);
    CHECK(library_list(lib, LIB_ALBUM_ARTISTS, 0, &l) > 0 && !strcmp(row(lib, &l, 0, NULL), "ANA RUIZ"));
    library_list_free(&l);
    lib_search_t hits;
    CHECK(library_search(lib, "ana ruiz", &hits) > 0 && hits.n_artists == 1);
    library_search_free(&hits);

    /* A soundtrack earlier in path order spelling her "ana ruiz" as a track
     * artist: her albums' spelling stays */
    spec_t ost = {"A Soundtrack", "01.flac", "Theme", "ana ruiz", "Film Music", "", "", "", 1, "Film Orchestra"};
    snprintf(path, sizeof path, "%s/%s", music, ost.dir);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/%s/%s", music, ost.dir, ost.file);
    CHECK(write_flac(path, &ost) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == N + 1);
    CHECK(library_list(lib, LIB_ALBUM_ARTISTS, 0, &l) > 1 && !strcmp(row(lib, &l, 0, NULL), "ANA RUIZ"));
    library_list_free(&l);
    unlink(path);
    CHECK(library_scan(lib, music, NULL, NULL) == N);

    CHECK(!library_needs_tags(lib));
    library_close(lib);

    /* A library from before composers (tags_v 0), with levelling measured on
     * the H2: the next scan reads the composers back and nothing else */
    sqlite3 *raw = NULL;
    CHECK(sqlite3_open(db, &raw) == SQLITE_OK);
    CHECK(sqlite3_exec(raw, "UPDATE tracks SET tags_v=0, composer=NULL, composer_id=NULL, rg_state=2, rg_track=-3.5;"
                            "DELETE FROM composers;", NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(raw);
    lib = library_open(db, art);
    CHECK(lib && library_needs_tags(lib));
    CHECK(library_list(lib, LIB_COMPOSERS, 0, &l) == 0);
    library_list_free(&l);
    CHECK(library_scan(lib, music, NULL, NULL) == N);
    CHECK(!library_needs_tags(lib));
    CHECK(library_list(lib, LIB_COMPOSERS, 0, &l) == 2);
    library_list_free(&l);
    library_close(lib);
    CHECK(sqlite3_open(db, &raw) == SQLITE_OK);
    sqlite3_stmt *q = NULL;
    CHECK(sqlite3_prepare_v2(raw, "SELECT COUNT(*) FROM tracks WHERE rg_state=2 AND rg_track=-3.5", -1, &q, NULL) == SQLITE_OK);
    CHECK(sqlite3_step(q) == SQLITE_ROW && sqlite3_column_int(q, 0) == N);   /* the levelling kept */
    sqlite3_finalize(q);
    sqlite3_close(raw);

    /* Two connections, as the player's and a background scan's: a row read on
     * one mustn't pin it to an old snapshot (a statement left stepped keeps its
     * read open), or it misses the other's changes and its own writes fail. */
    {
        library_t *la = library_open(db, art), *lb = library_open(db, art);
        CHECK(la && lb);
        lib_list_t songs, fav;
        CHECK(library_list(la, LIB_SONGS, 0, &songs) == N);
        char m[64], t2[256];
        CHECK(library_row(la, LIB_SONGS, songs.ids[0], t2, sizeof t2, m, sizeof m) == 0);   /* a reads a row */
        lib_track_t tr;
        CHECK(library_track(la, songs.ids[1], &tr) == 0);
        library_set_favourite(lb, songs.ids[0], 1);                                       /* b writes */
        CHECK(library_list(la, LIB_FAVOURITES, 0, &fav) == 1);                            /* a sees it */
        library_list_free(&fav);
        library_set_favourite(la, songs.ids[1], 1);                                       /* a can write */
        CHECK(library_list(lb, LIB_FAVOURITES, 0, &fav) == 2);
        library_list_free(&fav);
        library_list_free(&songs);
        library_close(lb);
        library_close(la);
    }

    /* An artist's songs on an album, listed on two threads at once (each its
     * own connection): each its own album's (the album was a variable of the
     * library's file, set around the call) */
    {
        library_t *lt = library_open(db, art);
        lib_list_t songs;
        CHECK(lt && library_list(lt, LIB_SONGS, 0, &songs) == N);
        list_job_t jobs[2] = {{.db = db, .art = art}, {.db = db, .art = art}};
        for (int i = 0; i < songs.n; i++) {
            lib_track_t tr;
            if (library_track(lt, songs.ids[i], &tr)) continue;
            if (!strcmp(tr.title, "Morning")) jobs[0] = (list_job_t){db, art, tr.artist_id, tr.album_id, 2, 0};
            if (!strcmp(tr.title, "Evening")) jobs[1] = (list_job_t){db, art, tr.artist_id, tr.album_id, 1, 0};
        }
        library_list_free(&songs);
        library_close(lt);
        CHECK(jobs[0].album && jobs[1].album && jobs[0].album != jobs[1].album);
        pthread_t th[2];
        for (int i = 0; i < 2; i++) CHECK(pthread_create(&th[i], NULL, list_job, &jobs[i]) == 0);
        for (int i = 0; i < 2; i++) pthread_join(th[i], NULL);
        CHECKF(jobs[0].wrong == 0 && jobs[1].wrong == 0, "lists of another album: %d and %d", jobs[0].wrong, jobs[1].wrong);
    }

    /* Songs not grouped yet (album_id, artist_id NULL: new songs a scan hasn't
     * grouped yet, a card too full for the groups): in shuffle form each album's
     * songs share a key of their own, apart from other albums' (all were album 0,
     * and an album shuffle played them as one), and the artist's id it has */
    {
        library_t *lg = library_open(db, art);
        shuf_track_t *all = NULL;
        int na = library_shuffle_tracks(lg, &all);
        CHECK(na == N);
        uint32_t ana = 0, first_light = 0;
        for (int i = 0; i < na; i++) {
            lib_track_t tr;
            if (library_track(lg, all[i].id, &tr) == 0 && !strcmp(tr.title, "Morning")) {
                ana = all[i].artist;
                first_light = all[i].album;
            }
        }
        CHECK(ana && first_light);
        free(all);
        library_close(lg);
        sqlite3 *raw2 = NULL;
        CHECK(sqlite3_open(db, &raw2) == SQLITE_OK &&
              sqlite3_exec(raw2, "UPDATE tracks SET album_id=NULL, artist_id=NULL WHERE artist='Ana Ruiz' COLLATE NOCASE", NULL, NULL, NULL) == SQLITE_OK);
        sqlite3_close(raw2);
        lg = library_open(db, art);
        na = library_shuffle_tracks(lg, &all);
        CHECK(na == N);
        uint32_t al[3] = {0, 0, 0};
        int64_t ids[N];
        for (int i = 0; i < na; i++) {
            lib_track_t tr;
            ids[i] = all[i].id;
            if (library_track(lg, all[i].id, &tr)) continue;
            int k = !strcmp(tr.title, "Morning") ? 0 : !strcmp(tr.title, "Noon") ? 1 : !strcmp(tr.title, "Evening") ? 2 : -1;
            if (k < 0) {
                CHECK(all[i].album && all[i].album != first_light);
                continue;
            }
            al[k] = all[i].album;
            CHECKF(all[i].artist == ana, "a song not grouped yet: artist %u, not its artist's id %u", all[i].artist, ana);
            CHECK(all[i].track == (k == 1 ? 2 : 1) && all[i].disc == 0);    /* (its place in its album) */
            if (k == 1) CHECK(i > 0 && all[i - 1].album == al[0]);            /* (an album's songs together) */
        }
        CHECKF(al[0] && al[0] == al[1] && al[2] && al[2] != al[0], "albums not grouped yet: %u %u %u", al[0], al[1], al[2]);
        /* the same asked for by id */
        shuf_track_t by[N];
        CHECK(library_shuffle_tracks_for(lg, ids, na, by) == na);
        for (int i = 0; i < na; i++) CHECK(!memcmp(&by[i], &all[i], sizeof by[i]));
        /* an album shuffle: First Light's two songs one after the other */
        shuf_opts_t o;
        shuf_default_opts(&o, 1764700000);
        o.mode = SHUF_MODE_ALBUMS;
        uint32_t out[N];
        long c = shuf_build(all, (size_t)na, &o, 7, NULL, 0, out);
        CHECK(c == N);
        for (long i = 0; i + 1 < c; i++)
            if (all[out[i]].album == al[0]) { CHECK(all[out[i + 1]].album == al[0]); break; }
        free(all);
        library_close(lg);
    }

    /* A read error part of the way (here a damaged page of the indexes Songs
     * and Shuffle all read): no list at all, not the part read before it */
    {
        sqlite3 *raw3 = NULL;
        sqlite3_stmt *q3 = NULL;
        int pages[2] = {0, 0}, page_size = 0;
        CHECK(sqlite3_open(db, &raw3) == SQLITE_OK &&
              sqlite3_prepare_v2(raw3, "SELECT (SELECT rootpage FROM sqlite_master WHERE name='tracks_order'),"
                                       " (SELECT rootpage FROM sqlite_master WHERE name='tracks_shuffle'),"
                                       " (SELECT page_size FROM pragma_page_size)", -1, &q3, NULL) == SQLITE_OK &&
              sqlite3_step(q3) == SQLITE_ROW);
        pages[0] = sqlite3_column_int(q3, 0);
        pages[1] = sqlite3_column_int(q3, 1);
        page_size = sqlite3_column_int(q3, 2);
        sqlite3_finalize(q3);
        sqlite3_close(raw3);                         /* (the last connection: the log copied in) */
        CHECK(pages[0] > 1 && pages[1] > 1 && page_size >= 512);
        FILE *fd = fopen(db, "r+b");
        CHECK(fd != NULL);
        for (int i = 0; fd && i < 2; i++) {          /* (a page kind no b-tree page has) */
            CHECK(fseek(fd, (long)(pages[i] - 1) * page_size, SEEK_SET) == 0 && fputc(0x55, fd) == 0x55);
        }
        if (fd) fclose(fd);
        library_t *lb = library_open(db, art);
        CHECK(lb != NULL);
        lib_list_t songs;
        CHECKF(library_list(lb, LIB_SONGS, 0, &songs) == -1 && songs.n == 0 && !songs.ids,
               "a list that couldn't be read: %d songs", songs.n);
        library_list_free(&songs);
        shuf_track_t *all = (shuf_track_t *)&songs;
        CHECK(library_shuffle_tracks(lb, &all) == -1 && all == NULL);
        library_close(lb);
    }

    return t_result();
}
