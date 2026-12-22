/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The library's connections and scans (app/library/library.c): opening an
 * up-to-date database does no upgrade work, levelling's next track comes
 * from an index; a background scan lets the player's connection write
 * while it runs, writes nothing when nothing changed, keeps what it read
 * when stopped (and never drops music then), and notes a file it can't
 * read. */
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <signal.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#include <sqlite3.h>

#include "core/clock.h"
#include "library/library.h"
#include "library/tags.h"
#include "test_db.h"
#include "test_flac.h"
#include "test_util.h"

static int write_flac(const char *path, const char *title, const char *artist, const char *album, int track)
{
    char tr[8];
    snprintf(tr, sizeof tr, "%d", track);
    return t_write_flac(path, &(t_flac_t){.frames = 441, .tags = {{"TITLE", title}, {"ARTIST", artist}, {"ALBUM", album},
                                                                  {"TRACKNUMBER", tr}}});
}

/* Every tag that groups songs (empty: left out) */
static int write_flac_tags(const char *path, const char *title, const char *artist, const char *album_artist,
                           const char *album, const char *genre, const char *composer, int year, int track)
{
    char tr[8], yr[8];
    snprintf(tr, sizeof tr, "%d", track);
    snprintf(yr, sizeof yr, "%d", year);
    return t_write_flac(path, &(t_flac_t){.frames = 441, .tags = {
        {"TITLE", t_flac_some(title)}, {"ARTIST", t_flac_some(artist)}, {"ALBUMARTIST", t_flac_some(album_artist)},
        {"ALBUM", t_flac_some(album)}, {"GENRE", t_flac_some(genre)}, {"COMPOSER", t_flac_some(composer)},
        {"DATE", year ? yr : NULL}, {"TRACKNUMBER", tr}}});
}

/* The groups as they stand (albums, artists, credits, genres, composers,
 * folders, and each track's place in them), as text: covers and search
 * left out */
static char *groups_text(const char *db)
{
    static const char *const Q[] = {
        "SELECT id, album_id, artist_id, sort, genre_id, composer_id, folder_id FROM tracks ORDER BY id",
        "SELECT artist_id, track_id FROM credits ORDER BY 1, 2",
        "SELECT * FROM albums ORDER BY id", "SELECT * FROM artists ORDER BY id", "SELECT * FROM genres ORDER BY id",
        "SELECT * FROM composers ORDER BY id", "SELECT * FROM folders ORDER BY id",
    };
    sqlite3 *raw = NULL;
    sqlite3_str *out = NULL;
    if (sqlite3_open(db, &raw) == SQLITE_OK) out = sqlite3_str_new(raw);
    for (size_t i = 0; out && i < sizeof Q / sizeof *Q; i++) {
        sqlite3_stmt *q = NULL;
        if (sqlite3_prepare_v2(raw, Q[i], -1, &q, NULL) != SQLITE_OK) { sqlite3_str_appendf(out, "(%s?)", Q[i]); continue; }
        sqlite3_str_appendf(out, "%s\n", Q[i]);
        while (sqlite3_step(q) == SQLITE_ROW) {
            for (int c = 0; c < sqlite3_column_count(q); c++) {
                const char *n = sqlite3_column_name(q, c);
                if (!strcmp(n, "art") || !strcmp(n, "art_sig") || !strcmp(n, "search")) continue;
                const unsigned char *v = sqlite3_column_text(q, c);
                sqlite3_str_appendf(out, "%s=%s ", n, v ? (const char *)v : "NULL");
            }
            sqlite3_str_appendchar(out, 1, '\n');
        }
        sqlite3_finalize(q);
    }
    char *text = out ? sqlite3_str_finish(out) : NULL;
    sqlite3_close(raw);
    return text;
}

/* Opening: an up-to-date database isn't upgraded again (each connection,
 * the background scan's and levelling's too, re-read the whole tracks table
 * and took the write lock); levelling's next track by its index. */
static int up_calls, up_last_done, up_last_total;

static void up_seen(int done, int total, void *ctx)
{
    (void)ctx;
    up_calls++;
    up_last_done = done;
    up_last_total = total;
}

/* library_set_before_upgrade: each call's `from`, and the file's version as it was then */
static int before_calls, before_from = -1, before_seen_v = -1;
static char before_db[300];

static void before_seen(int from)
{
    before_calls++;
    before_from = from;
    before_seen_v = access(before_db, F_OK) == 0 ? (int)t_db_int(before_db, "PRAGMA user_version") : -2;
}

static void test_open_and_levelling(const char *dir)
{
    char music[300], path[700], db[300], art[300];
    snprintf(music, sizeof music, "%s/open", dir);
    mkdir(music, 0755);
    for (int i = 1; i <= 5; i++) {
        char t[16];
        snprintf(t, sizeof t, "Song %d", i);
        snprintf(path, sizeof path, "%s/%02d.flac", music, i);
        CHECK(write_flac(path, t, "Artist", "Album", i) == 0);
    }
    snprintf(db, sizeof db, "%s/open.db", dir);
    snprintf(art, sizeof art, "%s/open-art", dir);
    /* A new database is one made at this version: said before it's made (an
     * update's new player notes it, and the one before is then never put back) */
    snprintf(before_db, sizeof before_db, "%s", db);
    library_set_before_upgrade(before_seen);
    library_t *lib = library_open(db, art);
    CHECK(before_calls == 1 && before_from == 0);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 5);
    library_close(lib);
    CHECK(t_db_int(db, "PRAGMA user_version") == 17);

    /* a column an upgrade would fill, emptied: an open of an up-to-date
     * library leaves it (it doesn't look) */
    CHECK(t_db_exec(db, "UPDATE tracks SET sort=NULL WHERE title='Song 3'") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE sort IS NULL") == 1);
    CHECK(before_calls == 1);                        /* (up to date: nothing to say) */
    /* ...and one from before (user_version 4) is upgraded once, saying how far
     * it has got, to the last step; library_upgrade_needed() tells it's
     * coming (about how many songs) and that it's done */
    char none[320];
    snprintf(none, sizeof none, "%s/no-such.db", dir);
    CHECK(library_upgrade_needed(db) == 0 && library_upgrade_needed(none) == 0);
    CHECK(access(none, F_OK) != 0);                  /* (not made by looking) */
    CHECK(t_db_exec(db, "PRAGMA user_version=4") == SQLITE_OK);
    CHECK(library_upgrade_needed(db) == 5);
    up_calls = up_last_done = up_last_total = 0;
    library_set_upgrade_progress(up_seen, NULL);
    lib = library_open(db, art);
    library_set_upgrade_progress(NULL, NULL);
    CHECK(lib != NULL);
    CHECK(up_calls > 10 && up_last_done == up_last_total && up_calls == up_last_total);
    /* ...said once, before the first step: the file still at its old version then */
    CHECK(before_calls == 2 && before_from == 4 && before_seen_v == 4);
    library_set_before_upgrade(NULL);
    CHECK(library_upgrade_needed(db) == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE sort IS NULL") == 0);
    CHECK(t_db_int(db, "PRAGMA user_version") == 17);
    library_close(lib);
    /* ...and one from 0.16.0 (8: the search text every word in a row, no index
     * of it) gets its search keys (name|artist|album) and their index, and
     * finds its songs */
    CHECK(t_db_exec(db, "DROP INDEX tracks_search; UPDATE tracks SET search='song 3 an artist an artist an album';"
                      "UPDATE albums SET search='an album an artist'; UPDATE artists SET search='an artist';"
                      "PRAGMA user_version=8") == SQLITE_OK);
    CHECK(library_upgrade_needed(db) == 5);
    lib = library_open(db, art);
    CHECK(lib != NULL && library_upgrade_needed(db) == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE search LIKE '%|%|%'") == 5);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE search LIKE 'song 3|%'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE search NOT LIKE '%|%|'") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM artists WHERE search NOT LIKE '%||'") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='tracks_search'") == 1);
    {
        lib_search_t found;
        CHECK(library_search(lib, "song 3", &found) >= 1 && found.n_songs >= 1 && found.hits[0].tier == 1);
        library_search_free(&found);
    }

    /* levelling: the tracks left come from tracks_rg_todo, in id order */
    sqlite3 *raw = NULL;
    sqlite3_stmt *q = NULL;
    CHECK(sqlite3_open(db, &raw) == SQLITE_OK &&
          sqlite3_prepare_v2(raw, "EXPLAIN QUERY PLAN SELECT id, path FROM tracks WHERE rg_state=0 ORDER BY id LIMIT 1",
                             -1, &q, NULL) == SQLITE_OK);
    int indexed = 0;
    while (q && sqlite3_step(q) == SQLITE_ROW)
        indexed |= strstr((const char *)sqlite3_column_text(q, 3), "tracks_rg_todo") != NULL;
    CHECK(indexed);
    sqlite3_finalize(q);
    sqlite3_close(raw);

    /* every query a person waits on (lists, smart playlists, Shuffle all, the
     * start's checks) found from an index, not by reading the whole tracks
     * table: about 2 s for 50,000 songs on the H2 (library_check_plans) */
    CHECK(library_check_plans(lib, stderr) == 0);
    int64_t id, last = 0;
    char p[1024];
    int n = 0, done, total;
    while (library_rg_next(lib, &id, p, sizeof p) == 0 && n < 10) {
        CHECK(id > last && strstr(p, ".flac"));
        last = id;
        lib_rg_t rg = {2, -4.0f, 0.5f, 0, 0, 0};
        library_rg_store(lib, id, &rg);
        library_rg_progress(lib, &done, &total);
        CHECK(done == ++n && total == 5);
    }
    CHECK(n == 5);
    CHECK(library_rg_next(lib, &id, p, sizeof p) != 0);
    library_close(lib);
}

/* count files in folder `name` (made), track numbers from 1 */
static void make_album(const char *music, const char *name, int count)
{
    char path[700], t[64];
    snprintf(path, sizeof path, "%s/%s", music, name);
    mkdir(path, 0755);
    for (int i = 1; i <= count; i++) {
        snprintf(path, sizeof path, "%s/%s/%03d.flac", music, name, i);
        snprintf(t, sizeof t, "%s %d", name, i);
        if (write_flac(path, t, "Some Artist", name, i)) { fprintf(stderr, "cannot write %s\n", path); exit(1); }
    }
}

typedef struct {
    library_t *lib;
    const char *music;
    int result, cancel_after;
    _Atomic int calls;                 /* (read by the test as the job runs) */
    /* cancel_after: at that progress call (0: never) */
    const char *cancel_unless;         /* ...whose path doesn't have this in it */
    useconds_t nap;                    /* each progress call: slower files, as the H2's card */
    _Atomic int done;
    char where[160];                   /* the last progress call: a file, "covers" (for a slow write's report) */
} scan_job_t;

static void job_progress(int done, int total, const char *path, void *ctx)
{
    scan_job_t *j = ctx;
    (void)done;
    if (path && (!strcmp(path, "looking") || !strcmp(path, "checking") || !strcmp(path, "sorting") || !strcmp(path, "working"))) return;   /* (the folder being listed) */
    const char *base = path ? strrchr(path, '/') : NULL;
    snprintf(j->where, sizeof j->where, "%s", total < 0 ? "covers" : base ? base + 1 : path ? path : "?");
    if (total < 0) return;                         /* (covers) */
    j->calls++;
    if (j->nap) usleep(j->nap);
    if (j->cancel_after && j->calls >= j->cancel_after && (!j->cancel_unless || !strstr(path, j->cancel_unless)))
        library_scan_cancel(j->lib);
}

static void *job_run(void *arg)
{
    scan_job_t *j = arg;
    j->result = library_scan(j->lib, j->music, job_progress, j);
    j->done = 1;
    return NULL;
}

/* The music files under music, as the fast walk would see them, are all in
 * the library (tracks of their own, or in `cues`): one missing and the fast
 * walk's list never matched again. */
static int64_t files_in_library(const char *db)
{
    return t_db_int(db, "SELECT COUNT(*) FROM (SELECT path FROM tracks WHERE cue=0 UNION SELECT path FROM cues)");
}

static void test_scans(const char *dir)
{
    char music[300], path[700], db[300], art[300];
    snprintf(music, sizeof music, "%s/music", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/scan.db", dir);
    snprintf(art, sizeof art, "%s/scan-art", dir);
    char name[32];
    for (int a = 0; a < 2; a++) {
        snprintf(name, sizeof name, "Album %02d", a);
        make_album(music, name, 10);
    }
    library_t *player = library_open(db, art);    /* the player's connection, open throughout */
    CHECK(player && library_scan(player, music, NULL, NULL) == 20);
    lib_list_t songs;
    CHECK(library_list(player, LIB_SONGS, 0, &songs) == 20);
    int64_t tid = songs.n ? songs.ids[0] : 0;
    library_list_free(&songs);

    /* 1. Music added: a background scan of 600 new files (each slowed a
     * little, as on the card) while the player marks a favourite again and
     * again: each write waits a fraction of a second at most (the scan held
     * the write lock to the end: seconds, past 10 s on the H2 a failure) */
    for (int a = 2; a < 32; a++) {
        snprintf(name, sizeof name, "Album %02d", a);
        make_album(music, name, 20);
    }
    scan_job_t job = {.lib = library_open(db, art), .music = music, .nap = 80000};
    pthread_t th;
    CHECK(job.lib && pthread_create(&th, NULL, job_run, &job) == 0);
#ifdef __linux__
    /* the player's writes come from its UI thread, at normal priority; the
     * scan (as the player's) at nice 19, as the H2 run is (started first:
     * a thread starts at its maker's) */
    id_t me = (id_t)syscall(SYS_gettid);
    int was = getpriority(PRIO_PROCESS, me);
    setpriority(PRIO_PROCESS, me, 0);
#endif
    double worst = 0, t0 = clock_fsec();
    int writes = 0, kept = 1;
    while (!job.done) {
        double t = clock_fsec();
        library_set_favourite(player, tid, writes & 1);
        double w = clock_fsec() - t;
        if (w > worst) worst = w;
        if (w > 0.25)                             /* (where the scan was: what held the lock) */
            fprintf(stderr, "slow write: %.2f s, %.1f s in, the scan at %s (%d files)\n", w, t - t0, job.where, job.calls);
        kept &= library_favourite(player, tid) == (writes & 1);
        writes++;
        usleep(20000);
    }
    pthread_join(th, NULL);
#ifdef __linux__
    setpriority(PRIO_PROCESS, me, was);
#endif
    double took = clock_fsec() - t0;
    CHECK(job.result == 620);
    CHECK(took > 1.5 && writes > 20);             /* (long enough to tell) */
    /* On the H2 itself (tools/h2-tests.sh says so) the groups of the songs
     * that changed are written with the lock held, about 1 ms a song gone
     * over and 1,500 of them at most (GROUPS_INCR_AROUND): 1.4 s measured for
     * these 600, where the whole scan takes 7 s. */
    double most = getenv("FATHOM_TEST_ON_H2") ? 2.5 : 0.5;
    CHECK(worst < most);
    CHECK(kept);
    if (worst >= most) fprintf(stderr, "a write waited %.2f s (scan %.1f s)\n", worst, took);
    library_close(job.lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_id IS NULL") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums") == 32);

    /* 2. Nothing changed: the scan writes nothing at all (it rewrote every
     * track's row, twice) */
    sqlite3 *raw = NULL;
    CHECK(sqlite3_open(db, &raw) == SQLITE_OK);
    int64_t v0 = -1, v1 = -2;
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(raw, "PRAGMA data_version", -1, &q, NULL) == SQLITE_OK && sqlite3_step(q) == SQLITE_ROW)
        v0 = sqlite3_column_int64(q, 0);
    sqlite3_reset(q);
    library_t *bg = library_open(db, art);
    CHECK(bg && library_scan(bg, music, NULL, NULL) == 620 && library_scan_changes(bg) == 0);
    library_close(bg);
    if (q && sqlite3_step(q) == SQLITE_ROW) v1 = sqlite3_column_int64(q, 0);
    sqlite3_finalize(q);
    CHECK(v0 == v1);                              /* no other connection committed */

    /* 3. Files removed, and the scan stopped half way: nothing is dropped;
     * a whole scan drops them */
    for (int i = 1; i <= 5; i++) {
        snprintf(path, sizeof path, "%s/Album 05/%03d.flac", music, i);
        unlink(path);
    }
    /* (every file held by name, as scans did: with the library's files ticked
     * off as the folder is listed there's no file here to stop at;
     * test_known_files stops one that has new files to read) */
    library_test_known(0);
    scan_job_t stop = {.lib = library_open(db, art), .music = music, .cancel_after = 3};
    CHECK(stop.lib && library_scan(stop.lib, music, job_progress, &stop) == -1);
    library_close(stop.lib);
    library_test_known(1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks") == 620);
    CHECK(library_scan(player, music, NULL, NULL) == 615);

    /* 4. New music, the scan stopped after reading it: what it read is kept
     * (it was all rolled back), and the next scan, with nothing new to
     * read, makes their album */
    make_album(music, "Aa New", 20);              /* (first in path order) */
    stop = (scan_job_t){.lib = library_open(db, art), .music = music, .cancel_after = 2, .cancel_unless = "Aa New"};
    CHECK(stop.lib && library_scan(stop.lib, music, job_progress, &stop) == -1);
    library_close(stop.lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks") == 635);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album LIKE 'Aa New' AND album_id IS NULL") == 20);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album LIKE 'Aa New' AND sort IS NOT NULL") == 20);   /* (in Songs) */
    bg = library_open(db, art);
    CHECK(bg && library_scan(bg, music, NULL, NULL) == 635 && library_scan_changes(bg) > 0);
    library_close(bg);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_id IS NULL") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Aa New' AND ntracks=20") == 1);
    lib_search_t hits;
    CHECK(library_search(player, "aa new 7", &hits) > 0 && hits.n_songs == 1);
    library_search_free(&hits);
    CHECK(library_scan(player, music, NULL, NULL) == 635 && library_scan_changes(player) == 0);

    /* 5. A file that can't be read: noted in `cues`, so the library still
     * holds every file the walk lists, and it's not read again */
    snprintf(path, sizeof path, "%s/Album 00/bad.flac", music);
    FILE *f = fopen(path, "wb");
    if (f) { fputs("not a FLAC file at all", f); fclose(f); }
    CHECK(library_scan(player, music, NULL, NULL) == 635);
    CHECK(t_db_int(db, "SELECT kind FROM cues WHERE path LIKE '%/bad.flac'") == 3);
    CHECK(files_in_library(db) == 636);
    CHECK(library_scan(player, music, NULL, NULL) == 635 && library_scan_changes(player) == 0);
    /* ...until it changes: a track then, and the note goes */
    CHECK(write_flac(path, "Fixed", "Some Artist", "Album 00", 99) == 0);
    CHECK(library_scan(player, music, NULL, NULL) == 636);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues") == 0);
    CHECK(files_in_library(db) == 636);

    /* 6. Playlists made elsewhere: entries found by their last three path
     * components, or two, or the #EXTINF artist and title; more of them than
     * one pass looks for at once; and an .m3u in Windows' code page */
    snprintf(path, sizeof path, "%s/other.m3u8", music);
    f = fopen(path, "wb");
    if (f) {
        fputs("#EXTM3U\nAlbum 01/001.flac\nC:\\Users\\x\\music\\Album 01\\002.flac\nD:\\elsewhere\\Album 02\\003.flac\n"
              "#EXTINF:1,Some Artist - Album 03 4\nX:\\renamed\\zzz.flac\nmissing/nothing.flac\n", f);
        for (int a = 10; a < 25; a++)
            for (int i = 1; i <= 20; i++) fprintf(f, "E:\\pc\\music\\Album %02d\\%03d.flac\n", a, i);
        fclose(f);
    }
    make_album(music, "Caf\xC3\xA9", 3);
    snprintf(path, sizeof path, "%s/latin.m3u", music);
    f = fopen(path, "wb");
    if (f) { fputs("Caf\xE9/001.flac\r\nCaf\xE9/003.flac\r\n", f); fclose(f); }
    CHECK(library_scan(player, music, NULL, NULL) == 639);
    lib_list_t pls, items;
    CHECK(library_list(player, LIB_PLAYLISTS, 0, &pls) == 2);
    for (int p = 0; p < pls.n; p++) {
        char pname[128], meta[64];
        library_row(player, LIB_PLAYLISTS, pls.ids[p], pname, sizeof pname, meta, sizeof meta);
        int n = library_list(player, LIB_PLAYLIST_TRACKS, pls.ids[p], &items);
        if (!strcmp(pname, "other")) {
            CHECK(n == 304);
            CHECK(t_db_int(db, "SELECT nmissing FROM playlists WHERE name='other'") == 1);
            const char *want[5] = {"Album 01/001", "Album 01/002", "Album 02/003", "Album 03/004", "Album 10/001"};
            for (int k = 0; k < 5 && k < n; k++) {
                char sql[200];
                snprintf(sql, sizeof sql, "SELECT id FROM tracks WHERE path LIKE '%%/%s.flac'", want[k]);
                CHECK(items.ids[k] == t_db_int(db, sql));
            }
            if (n == 304) CHECK(items.ids[303] == t_db_int(db, "SELECT id FROM tracks WHERE path LIKE '%/Album 24/020.flac'"));
        } else {
            CHECK(!strcmp(pname, "latin") && n == 2);
        }
        library_list_free(&items);
    }
    library_list_free(&pls);

    /* 7. An unreadable file a .cue names: noted once, and later scans of
     * nothing new write nothing (it was claimed by the sheet each time,
     * and the groups made again) */
    snprintf(path, sizeof path, "%s/Album 01/whole.flac", music);
    f = fopen(path, "wb");
    if (f) { fputs("junk, not a FLAC", f); fclose(f); }
    snprintf(path, sizeof path, "%s/Album 01/whole.cue", music);
    f = fopen(path, "wb");
    if (f) { fputs("FILE \"whole.flac\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nINDEX 01 00:01:00\n", f); fclose(f); }
    CHECK(library_scan(player, music, NULL, NULL) == 639);
    CHECK(library_scan(player, music, NULL, NULL) == 639);
    q = NULL;
    v0 = -1, v1 = -2;
    if (sqlite3_prepare_v2(raw, "PRAGMA data_version", -1, &q, NULL) == SQLITE_OK && sqlite3_step(q) == SQLITE_ROW)
        v0 = sqlite3_column_int64(q, 0);
    sqlite3_reset(q);
    CHECK(library_scan(player, music, NULL, NULL) == 639 && library_scan_changes(player) == 0);
    if (q && sqlite3_step(q) == SQLITE_ROW) v1 = sqlite3_column_int64(q, 0);
    sqlite3_finalize(q);
    sqlite3_close(raw);
    bg = library_open(db, art);                   /* (data_version: another connection's commits) */
    CHECK(bg && library_scan(bg, music, NULL, NULL) == 639 && library_scan_changes(bg) == 0);
    library_close(bg);
    CHECK(v0 == v1 && t_db_int(db, "SELECT value FROM meta WHERE key='scan_pending'") == 0);

    /* 8. A file that can't be opened just now (here: no permission; on the
     * H2 a read error): not noted as unreadable, read at the next scan */
    snprintf(path, sizeof path, "%s/Album 01/later.flac", music);
    CHECK(write_flac(path, "Later", "Some Artist", "Album 01", 50) == 0);
    chmod(path, 0);
    if (access(path, R_OK) != 0) {                /* (as root it can be read anyway) */
        CHECK(library_scan(player, music, NULL, NULL) == 639);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE path LIKE '%/later.flac'") == 0);
    }
    chmod(path, 0644);
    CHECK(library_scan(player, music, NULL, NULL) == 640);

    /* 9. The groups a scan writes (only what changed, see shadow_apply) are
     * the ones a whole rebuild makes: after an album gone (its id given
     * to the next new one), a new one, songs moved to another album and
     * artist, and an artist's name respelled */
    for (int i = 1; i <= 20; i++) {
        snprintf(path, sizeof path, "%s/Album 03/%03d.flac", music, i);
        unlink(path);
    }
    make_album(music, "Zz Later", 3);
    snprintf(path, sizeof path, "%s/Album 04/%03d.flac", music, 1);
    unlink(path);
    snprintf(path, sizeof path, "%s/Album 04/moved.flac", music);
    CHECK(write_flac(path, "Moved", "Other Artist", "Album 06", 1) == 0);
    snprintf(path, sizeof path, "%s/Album 07/respelled.flac", music);
    CHECK(write_flac(path, "Respelled", "SOME artist", "Album 07", 21) == 0);
    bg = library_open(db, art);
    CHECK(bg && library_scan(bg, music, NULL, NULL) == 624 && library_scan_changes(bg) > 0);
    library_close(bg);
    library_close(player);
    char *aside = groups_text(db);
    CHECK(t_db_exec(db, "PRAGMA user_version=3") == SQLITE_OK);   /* (opened: groups made again, all at once) */
    player = library_open(db, art);
    library_close(player);
    char *whole = groups_text(db);
    CHECK(aside && whole && strlen(aside) > 1000 && !strcmp(aside, whole));
    if (aside && whole && strcmp(aside, whole)) {
        size_t k = 0;
        while (aside[k] && aside[k] == whole[k]) k++;
        while (k && aside[k - 1] != '\n') k--;
        fprintf(stderr, "groups differ from:\n  aside: %.200s\n  whole: %.200s\n", aside + k, whole + k);
    }
    sqlite3_free(aside);
    sqlite3_free(whole);

    /* 10. A song removed: its play log goes with it (its id is given to the
     * next new song, which would show in On repeat, never played) */
    snprintf(path, sizeof path, "%s/Album 06/020.flac", music);
    int64_t gone = t_db_int(db, "SELECT id FROM tracks WHERE path LIKE '%/Album 06/020.flac'");
    player = library_open(db, art);
    CHECK(player && gone > 0);
    if (player && gone > 0) {
        library_played(player, gone, 0, (int64_t)time(NULL) - 60);
        library_played(player, gone, 0, (int64_t)time(NULL));
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM plays") >= 2);
        unlink(path);
        CHECK(library_scan(player, music, NULL, NULL) == 623);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM plays WHERE track_id NOT IN (SELECT id FROM tracks)") == 0);
    }
    library_close(player);

    /* 11. A first scan cut short (the H2 switched off half way): the library
     * says so, so the next start finishes it in the background; once done,
     * it doesn't */
    char db2[400];
    snprintf(db2, sizeof db2, "%s/cut.db", dir);
    library_t *cut = library_open(db2, art);
    CHECK(cut != NULL);
    if (cut) {
        CHECK(!library_scan_unfinished(cut));
        scan_job_t j = {.lib = cut, .music = music, .cancel_after = 10};   /* (of about 26) */
        int r = library_scan(cut, music, job_progress, &j);
        if (r >= 0) fprintf(stderr, "cut scan: %d tracks, %d progress calls\n", r, j.calls);
        CHECK(r < 0);
        CHECK(t_db_int(db2, "SELECT COUNT(*) FROM tracks") > 0);
        CHECK(library_scan_unfinished(cut));
        CHECK(library_scan(cut, music, NULL, NULL) == 623);
        CHECK(!library_scan_unfinished(cut));
        CHECK(t_db_int(db2, "SELECT COUNT(*) FROM albums") > 0);
        library_close(cut);
    }
}

/* A playlist made on the player while a scan runs: its row goes in before
 * its file is written, and a scan checking in between took it for deleted
 * (and the songs being added to it with it) */
static void test_playlist_during_scan(const char *dir)
{
    char music[300], db[300], art[300], pl[300], sql[900];
    snprintf(music, sizeof music, "%s/plmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/pl.db", dir);
    snprintf(art, sizeof art, "%s/pl-art", dir);
    snprintf(pl, sizeof pl, "%s/plists", dir);
    mkdir(pl, 0755);
    char name[32];
    for (int a = 0; a < 5; a++) {
        snprintf(name, sizeof name, "Album %02d", a);
        make_album(music, name, 20);
    }
    library_t *player = library_open(db, art);
    library_set_playlist_dir(player, pl);
    CHECK(player && library_scan(player, music, NULL, NULL) == 100);
    for (int a = 5; a < 10; a++) {                 /* (something for the scan to read, slowly) */
        snprintf(name, sizeof name, "Album %02d", a);
        make_album(music, name, 20);
    }
    scan_job_t job = {.lib = library_open(db, art), .music = music, .nap = 150000};
    library_set_playlist_dir(job.lib, pl);
    pthread_t th;
    CHECK(job.lib && pthread_create(&th, NULL, job_run, &job) == 0);
    while (!job.done && job.calls < 1) usleep(2000);   /* walked, reading files */
    CHECK(!job.done);
    /* the player's row, its file not there yet */
    snprintf(sql, sizeof sql, "PRAGMA busy_timeout=5000; INSERT INTO playlists(path, name, sort, seen, writable)"
             " VALUES('%s/New one.m3u', 'New one', 'new one', 1, 1)", pl);
    CHECK(t_db_exec(db, sql) == SQLITE_OK);
    pthread_join(th, NULL);
    CHECK(job.result == 200);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM playlists WHERE name='New one'") == 1);
    library_close(job.lib);
    /* written by then; and if never, the next scan drops it */
    CHECK(library_scan(player, music, NULL, NULL) == 200);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM playlists WHERE name='New one'") == 0);
    library_close(player);
}

/* ---- the quick listing (fast walk): a FAT listing of the test's own ----
 * The real files, as the kernel has them, with what a wrong FAT reading would
 * do to them: miss a file, spell a name otherwise, read a date otherwise. */

static const char *fw_skip, *fw_rename, *fw_bump;   /* (substrings of a path) */
static int fw_calls;

static int fake_list(const char *dir, int (*cb)(const char *, int64_t, int64_t, void *), void *ctx)
{
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    char path[1024];
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) { fake_list(path, cb, ctx); continue; }
        if (fw_skip && strstr(path, fw_skip)) continue;
        int64_t mtime = (int64_t)st.st_mtime;
        if (fw_bump && strstr(path, fw_bump)) mtime += 2;
        char *r = fw_rename ? strstr(path, fw_rename) : NULL;
        if (r) r[strlen(fw_rename) - 1] = 'Z';      /* ("002.flac" listed as "00Z.flac") */
        if (cb(path, mtime, (int64_t)st.st_size, ctx)) break;
    }
    closedir(d);
    return 0;
}

static int fake_fatwalk(const char *dev, const char *mount, const char *rel,
                        int (*cb)(const char *, int64_t, int64_t, void *), void *ctx)
{
    (void)dev;
    char root[700];
    snprintf(root, sizeof root, "%s/%s", mount, rel);
    fw_calls++;
    return fake_list(root, cb, ctx);
}

static void fw_set(const char *skip, const char *rename, const char *bump)
{
    fw_skip = skip;
    fw_rename = rename;
    fw_bump = bump;
}

static void test_quick_listing(const char *dir)
{
    char music[300], db[300], art[300], path[700];
    snprintf(music, sizeof music, "%s/qmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/quick.db", dir);
    snprintf(art, sizeof art, "%s/quick-art", dir);
    make_album(music, "Album A", 5);
    make_album(music, "Album B", 5);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 10 && !library_scan_quick(lib));   /* (no FAT set up) */
    library_test_fatwalk(fake_fatwalk);
    library_set_fast_walk(lib, "fake", dir);

    /* nothing changed: the listing alone */
    fw_set(NULL, NULL, NULL);
    CHECK(library_scan(lib, music, NULL, NULL) == 10 && library_scan_quick(lib) && library_scan_changes(lib) == 0);

    /* an album added (USB drive mode): the listing, the new files checked */
    make_album(music, "Album C", 5);
    fw_set(NULL, NULL, "Album C");                   /* (its dates misread: the kernel's are kept) */
    CHECK(library_scan(lib, music, NULL, NULL) == 15 && library_scan_quick(lib) && library_scan_changes(lib) == 5);
    fw_set(NULL, NULL, NULL);
    CHECK(library_scan(lib, music, NULL, NULL) == 15 && library_scan_quick(lib) && library_scan_changes(lib) == 0);

    /* a file the FAT reading misses: the slow walk, and it stays */
    fw_set("Album A/003", NULL, NULL);
    CHECK(library_scan(lib, music, NULL, NULL) == 15 && !library_scan_quick(lib) && library_scan_changes(lib) == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%Album A/003.flac'") == 1);

    /* a name it spells otherwise: the slow walk, and no song under that name */
    fw_set(NULL, "Album B/002", NULL);
    CHECK(library_scan(lib, music, NULL, NULL) == 15 && !library_scan_quick(lib) && library_scan_changes(lib) == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%00Z.flac'") == 0);

    /* a date it reads otherwise, the file unchanged: the slow walk */
    fw_set(NULL, NULL, "Album A/001");
    CHECK(library_scan(lib, music, NULL, NULL) == 15 && !library_scan_quick(lib) && library_scan_changes(lib) == 0);

    /* a file deleted, another changed: the listing, both checked */
    fw_set(NULL, NULL, NULL);
    snprintf(path, sizeof path, "%s/Album C/005.flac", music);
    CHECK(remove(path) == 0);
    snprintf(path, sizeof path, "%s/Album B/001.flac", music);
    CHECK(write_flac(path, "Retitled", "Some Artist", "Album B", 1) == 0);
    struct timeval tv[2] = {{time(NULL) + 60, 0}, {time(NULL) + 60, 0}};
    CHECK(utimes(path, tv) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 14 && library_scan_quick(lib) && library_scan_changes(lib) == 2);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Retitled'") == 1);
    CHECK(fw_calls == 7);

    /* many new files at once (a first copy: not looked up one by one), one of
     * them under a name the FAT reading spells otherwise: found when its tags
     * are read, the folder walked instead, every file in and none under the
     * wrong name */
    make_album(music, "Album D", 300);
    fw_set(NULL, "Album D/150", NULL);
    CHECK(library_scan(lib, music, NULL, NULL) == 314 && !library_scan_quick(lib) && library_scan_changes(lib) > 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%Album D/%'") == 300);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%15Z.flac'") == 0);
    /* ...and all read right: the listing alone from then on (the same as the
     * last finished scan's: nothing looked up, nothing written) */
    fw_set(NULL, NULL, NULL);
    CHECK(library_scan(lib, music, NULL, NULL) == 314 && library_scan_quick(lib) && library_scan_changes(lib) == 0);
    char wal[320];
    struct stat w0, w1;
    snprintf(wal, sizeof wal, "%s-wal", db);
    CHECK(stat(wal, &w0) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 314 && library_scan_changes(lib) == 0 && library_scan_groups(lib) == 0);
    CHECK(stat(wal, &w1) == 0 && w0.st_size == w1.st_size && w0.st_mtime == w1.st_mtime);   /* (its log untouched) */
    /* many new files, all read right: the listing stands, none looked up twice */
    make_album(music, "Album E", 300);
    CHECK(library_scan(lib, music, NULL, NULL) == 614 && library_scan_quick(lib) && library_scan_changes(lib) == 300);
    CHECK(library_scan(lib, music, NULL, NULL) == 614 && library_scan_quick(lib) && library_scan_changes(lib) == 0);

    /* the FAT reading misses a folder's file, and the check of its list against
     * the library stops at a failed step: not "checked" (the folders are
     * walked, and the file stays; taken as checked, it was dropped as gone) */
    fw_set("Album A/003", NULL, NULL);
    library_test_against_fails(2);
    CHECK(library_scan(lib, music, NULL, NULL) == 614 && !library_scan_quick(lib));
    library_test_against_fails(0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%Album A/003.flac'") == 1);
    fw_set(NULL, NULL, NULL);

    library_test_fatwalk(NULL);
    library_close(lib);
}

/* ---- the groups rebuilt only where songs changed ----
 * A library of songs whose tags overlap every way grouping cares about
 * (artists spelt differently, "The", guests, album artists and Various
 * Artists, genres and composers in two cases, years, folders in folders),
 * changed at random over many rescans: after each, a full rebuild on top
 * changes nothing (the same albums, artists, credits, genres, composers and
 * folders, ids and all). */

static unsigned rnd_state = 12345;
static unsigned rnd(unsigned n) { rnd_state = rnd_state * 1103515245u + 12345u; return (rnd_state >> 16) % n; }

#define GW_MAX 400
static char gw_path[GW_MAX][400];
static int gw_n;

static void gw_write(const char *music, int i, int fresh)
{
    static const char *const artists[] = {"Alpha", "The Beta", "beta", "Gamma feat. Delta", "Delta", "", "Ëpsilon", "Zeta & Eta"};
    static const char *const aas[] = {"", "", "Alpha", "Various Artists", "VA", "Beta", "Delta"};
    static const char *const albums[] = {"One", "Two", "two", "Three", "", "Ünder"};
    static const char *const genres[] = {"Rock", "rock", "Jazz", "", "Pop"};
    static const char *const composers[] = {"Bach", "bach", "", "", "Ravel"};
    static const int years[] = {0, 1999, 2001, 1987, 0};
    static const char *const dirs[] = {"A", "A/B", "C", "C/D/E", "F", "A/B/G"};
    if (fresh) {
        snprintf(gw_path[i], sizeof gw_path[i], "%s/%s/%03d %u.flac", music, dirs[rnd(6)], i, rnd(1000));
        char d[400];
        snprintf(d, sizeof d, "%s", gw_path[i]);
        for (char *p = d + strlen(music) + 1; (p = strchr(p, '/')); p++) { *p = '\0'; mkdir(d, 0755); *p = '/'; }
    }
    char title[64];
    snprintf(title, sizeof title, "Song %d%s", i, rnd(5) == 0 ? " (feat. Theta)" : "");
    if (write_flac_tags(gw_path[i], title, artists[rnd(8)], aas[rnd(7)], albums[rnd(6)], genres[rnd(5)],
                        composers[rnd(5)], years[rnd(5)], 1 + (int)rnd(12))) {
        fprintf(stderr, "cannot write %s\n", gw_path[i]);
        exit(1);
    }
    struct timeval tv[2] = {{time(NULL) + 100 + i + (long)rnd(100000), 0}, {time(NULL) + 100 + i + (long)rnd(100000), 0}};
    utimes(gw_path[i], tv);                          /* (a change shows even within the second) */
}

static void test_groups_where_changed(const char *dir)
{
    char music[300], db[300], art[300];
    snprintf(music, sizeof music, "%s/gmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/groups.db", dir);
    snprintf(art, sizeof art, "%s/groups-art", dir);
    if (getenv("GW_SEED")) rnd_state = (unsigned)atoi(getenv("GW_SEED"));   /* (more libraries: GW_SEED=n) */
    for (gw_n = 0; gw_n < 80; gw_n++) gw_write(music, gw_n, 1);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == gw_n && library_scan_groups(lib) == 2);   /* (the first: all) */
    int incremental = 0, rounds = 40;
    for (int r = 0; r < rounds; r++) {
        int ops = 1 + (int)rnd(r % 7 == 6 ? 25 : 5);
        for (int k = 0; k < ops; k++) {
            int what = (int)rnd(10), i = (int)rnd((unsigned)gw_n);
            if (what < 3 && gw_n < GW_MAX) { gw_write(music, gw_n, 1); gw_n++; }        /* added */
            else if (what < 5 && gw_n > 10) {                                          /* removed */
                remove(gw_path[i]);
                memcpy(gw_path[i], gw_path[gw_n - 1], sizeof gw_path[i]);
                gw_n--;
            } else if (what < 9) gw_write(music, i, 0);                                /* retagged */
            else {                                                                     /* moved */
                char old[400];
                snprintf(old, sizeof old, "%s", gw_path[i]);
                gw_write(music, i, 1);
                remove(gw_path[i]);
                CHECK(rename(old, gw_path[i]) == 0);
            }
        }
        CHECK(library_scan(lib, music, NULL, NULL) == gw_n);
        incremental += library_scan_groups(lib) == 1;
        CHECK(t_db_int(db, "SELECT (SELECT COUNT(*) FROM tracks WHERE search IS NULL) + (SELECT COUNT(*) FROM albums"
                         " WHERE search IS NULL) + (SELECT COUNT(*) FROM artists WHERE search IS NULL)") == 0);   /* (all findable) */
        char *before = groups_text(db);
        library_test_rebuild_groups(lib);
        char *after = groups_text(db);
        int same = before && after && !strcmp(before, after);
        CHECK(same);
        /* ...and the rebuild's shortcuts (what the track before has written
         * isn't written again) change nothing: the same with every statement run */
        library_test_groups_plain(1);
        library_test_rebuild_groups(lib);
        library_test_groups_plain(0);
        char *plain = groups_text(db);
        int same_plain = plain && after && !strcmp(plain, after);
        CHECK(same_plain);
        if (!same_plain && plain && after) {
            const char *a = after, *b = plain;
            while (*a && *a == *b) { a++; b++; }
            while (a > after && a[-1] != '\n') { a--; b--; }
            fprintf(stderr, "round %d: shortcuts: %.200s\n  plain: %.200s\n", r, a, b);
        }
        sqlite3_free(plain);
        same = same && same_plain;
        if (!same && before && after) {                /* the first line that differs */
            const char *a = before, *b = after;
            while (*a && *a == *b) { a++; b++; }
            while (a > before && a[-1] != '\n') { a--; b--; }
            fprintf(stderr, "round %d: where changed: %.200s\n  all: %.200s\n", r, a, b);
        }
        sqlite3_free(before);
        sqlite3_free(after);
        if (!same) break;
    }
    CHECK(incremental >= rounds / 2);                  /* (most rounds took the quick way) */
    printf("groups where changed: %d of %d rounds\n", incremental, rounds);
    library_close(lib);
}

/* ---- a first scan loads in bulk: the tracks' indexes set aside, built at the end ----
 * The same library as one scanned the slow way; and cut short mid-scan, the
 * next open builds the indexes before anything else. */
/* (the tracks' indexes a first scan sets aside: all but tracks_row, which it
 * keeps -- songs go in in id order, so that one is only added to at its end,
 * and the rows of a list opened meanwhile read through it) */
static int64_t track_indexes(const char *db)
{
    return t_db_int(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND tbl_name='tracks' AND sql IS NOT NULL"
                        " AND name<>'tracks_row'");
}

static void test_bulk_load(const char *dir)
{
    char music[300], db[300], db2[300], art[300], name[32];
    snprintf(music, sizeof music, "%s/bmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/bulk.db", dir);
    snprintf(db2, sizeof db2, "%s/plain.db", dir);
    snprintf(art, sizeof art, "%s/bulk-art", dir);
    for (int a = 0; a < 6; a++) {
        snprintf(name, sizeof name, "Bulk %02d", a);
        make_album(music, name, 10);
    }
    /* the usual way (too few files for bulk) */
    library_t *lib = library_open(db2, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 60);
    library_close(lib);
    int64_t want = track_indexes(db2);
    CHECK(want >= 15);
    char *plain = groups_text(db2);
    /* in bulk */
    library_test_bulk_min(20);
    lib = library_open(db, art);
    CHECK(lib && track_indexes(db) == want);
    CHECK(library_scan(lib, music, NULL, NULL) == 60);
    CHECK(track_indexes(db) == want);                                /* all back */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM sqlite_master WHERE name='bulk_idx'") == 0);
    CHECK(library_check_plans(lib, NULL) == 0 && library_upgrade_needed(db) == 0);
    library_close(lib);
    char *bulk = groups_text(db);
    CHECK(plain && bulk && !strcmp(plain, bulk));                    /* the same library */
    sqlite3_free(plain);
    sqlite3_free(bulk);
    /* a second scan isn't a first one */
    lib = library_open(db, art);
    snprintf(name, sizeof name, "Bulk %02d", 7);
    make_album(music, name, 30);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 90 && track_indexes(db) == want);
    library_close(lib);
    /* cut short while the indexes are aside (switched off mid-scan): the next
     * open builds them, and says beforehand that it has work to do */
    char db3[300];
    snprintf(db3, sizeof db3, "%s/bulk-cut.db", dir);
    scan_job_t job = {.lib = library_open(db3, art), .music = music, .cancel_after = 2};
    CHECK(job.lib != NULL);
    job_run(&job);
    CHECK(job.result == -1);
    CHECK(track_indexes(db3) == 0 && t_db_int(db3, "SELECT COUNT(*) FROM bulk_idx") == want);
    CHECK(t_db_int(db3, "SELECT COUNT(*) FROM sqlite_master WHERE name='tracks_row'") == 1);   /* (kept) */
    /* a song ends while that first scan is still going: its play is written by
     * the library's own thread, whose connection leaves the indexes aside (as
     * a whole library opened there, it built them over the half-filled table,
     * and the rest of the scan paid for every one) */
    library_played_later(job.lib, t_db_int(db3, "SELECT COALESCE(MIN(id), 1) FROM tracks"), 0, 1795000000);
    library_plays_wait();
    CHECK(track_indexes(db3) == 0 && t_db_int(db3, "SELECT COUNT(*) FROM bulk_idx") == want);
    library_close(job.lib);
    CHECK(library_upgrade_needed(db3) > 0);
    up_calls = 0;
    library_set_upgrade_progress(up_seen, NULL);
    lib = library_open(db3, art);
    library_set_upgrade_progress(NULL, NULL);
    CHECK(lib && track_indexes(db3) == want && up_calls == (int)want);
    CHECK(t_db_int(db3, "SELECT COUNT(*) FROM sqlite_master WHERE name='bulk_idx'") == 0);
    CHECK(library_upgrade_needed(db3) == 0 && library_scan_unfinished(lib));
    CHECK(library_scan(lib, music, NULL, NULL) == 90 && library_check_plans(lib, NULL) == 0);   /* finished, not in bulk */
    library_close(lib);
    /* tracks_row not there (16's upgrade couldn't build it: a card too full): the next open builds it */
    CHECK(t_db_exec(db3, "DROP INDEX tracks_row") == SQLITE_OK);
    CHECK(t_db_int(db3, "SELECT COUNT(*) FROM sqlite_master WHERE name='tracks_row'") == 0);
    lib = library_open(db3, art);
    CHECK(lib && t_db_int(db3, "SELECT COUNT(*) FROM sqlite_master WHERE name='tracks_row'") == 1);
    CHECK(lib && library_check_plans(lib, NULL) == 0);
    library_close(lib);
    /* an index that can't be made at that open (the card full; here, one that
     * names no table): the list of what is still to build is kept, the others
     * are built, and the next open, with nothing in the way, finishes and drops it */
    char db5[300];
    snprintf(db5, sizeof db5, "%s/bulk-cut2.db", dir);
    scan_job_t job2 = {.lib = library_open(db5, art), .music = music, .cancel_after = 2};
    CHECK(job2.lib != NULL);
    job_run(&job2);
    library_close(job2.lib);
    CHECK(t_db_int(db5, "SELECT COUNT(*) FROM bulk_idx") == want);
    CHECK(t_db_exec(db5, "INSERT INTO bulk_idx(name, sql) VALUES('nope', 'CREATE INDEX nope ON no_such_table(x)')") == SQLITE_OK);
    lib = library_open(db5, art);
    CHECK(lib && track_indexes(db5) == want);
    CHECK(t_db_int(db5, "SELECT COUNT(*) FROM sqlite_master WHERE name='bulk_idx'") == 1 && library_upgrade_needed(db5) > 0);
    library_close(lib);
    CHECK(t_db_exec(db5, "DELETE FROM bulk_idx WHERE name='nope'") == SQLITE_OK);
    lib = library_open(db5, art);
    CHECK(lib && track_indexes(db5) == want);
    CHECK(t_db_int(db5, "SELECT COUNT(*) FROM sqlite_master WHERE name='bulk_idx'") == 0 && library_upgrade_needed(db5) == 0);
    library_close(lib);
    library_test_bulk_min(0);
}

/* ---- a first scan groups each song as it's added ----
 * The same library as the full pass over every track makes (a rebuild after
 * it changes nothing; names and counts as a library scanned the old way);
 * and with a file split by a CUE sheet, the old way is what runs. */
static char *names_text(const char *db)
{
    static const char *const Q[] = {
        "SELECT t.path, al.title, al.year, al.ntracks, ar.name, aa.name, g.name, c.name, f.path, t.sort, t.search"
        " FROM tracks t LEFT JOIN albums al ON al.id=t.album_id LEFT JOIN artists ar ON ar.id=t.artist_id"
        " LEFT JOIN artists aa ON aa.id=al.artist_id LEFT JOIN genres g ON g.id=t.genre_id"
        " LEFT JOIN composers c ON c.id=t.composer_id LEFT JOIN folders f ON f.id=t.folder_id ORDER BY t.path",
        "SELECT name, sort, nalbums, ncredit_albums, search FROM artists ORDER BY sort, name COLLATE BINARY",
        ("SELECT a.title, a.sort, a.year, a.ntracks, a.dir, a.search, t.path FROM albums a LEFT JOIN tracks t"
         " ON t.id=a.first_track ORDER BY a.dir, a.sort, a.title COLLATE BINARY"),
        "SELECT name, sort, nalbums FROM genres ORDER BY name COLLATE BINARY",
        "SELECT name, sort, nalbums FROM composers ORDER BY name COLLATE BINARY",
        "SELECT f.path, f.name, f.sort, f.ntracks, p.path FROM folders f LEFT JOIN folders p ON p.id=f.parent ORDER BY f.path",
        "SELECT a.name, t.path FROM credits c JOIN artists a ON a.id=c.artist_id JOIN tracks t ON t.id=c.track_id ORDER BY 1, 2",
    };
    sqlite3 *raw = NULL;
    sqlite3_str *out = NULL;
    if (sqlite3_open(db, &raw) == SQLITE_OK) out = sqlite3_str_new(raw);
    for (size_t i = 0; out && i < sizeof Q / sizeof *Q; i++) {
        sqlite3_stmt *q = NULL;
        if (sqlite3_prepare_v2(raw, Q[i], -1, &q, NULL) != SQLITE_OK) { sqlite3_str_appendf(out, "(%s: %s)", Q[i], sqlite3_errmsg(raw)); continue; }
        sqlite3_str_appendf(out, "-- %d\n", (int)i);
        while (sqlite3_step(q) == SQLITE_ROW) {
            for (int c = 0; c < sqlite3_column_count(q); c++) {
                const unsigned char *v = sqlite3_column_text(q, c);
                sqlite3_str_appendf(out, "%s | ", v ? (const char *)v : "NULL");
            }
            sqlite3_str_appendchar(out, 1, '\n');
        }
        sqlite3_finalize(q);
    }
    char *text = out ? sqlite3_str_finish(out) : NULL;
    sqlite3_close(raw);
    return text;
}

static void first_diff(const char *what, const char *a0, const char *b0)
{
    const char *a = a0, *b = b0;
    while (*a && *a == *b) { a++; b++; }
    while (a > a0 && a[-1] != '\n') { a--; b--; }
    fprintf(stderr, "%s: %.300s\n  against: %.300s\n", what, a, b);
}

static void test_groups_as_added(const char *dir)
{
    char music[300], db[300], db2[300], db3[300], art[300], path[420];
    snprintf(music, sizeof music, "%s/amusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/direct.db", dir);
    snprintf(db2, sizeof db2, "%s/direct-old.db", dir);
    snprintf(db3, sizeof db3, "%s/direct-cue.db", dir);
    snprintf(art, sizeof art, "%s/direct-art", dir);
    for (gw_n = 0; gw_n < 160; gw_n++) gw_write(music, gw_n, 1);
    /* (a file that can't be read among them: noted, by name, to the end of
     * the scan, while the others' names are freed as their songs come in) */
    snprintf(path, sizeof path, "%s/C/junk.flac", music);
    FILE *junk = fopen(path, "wb");
    if (junk) { fputs("junk, not a FLAC", junk); fclose(junk); }
    library_test_bulk_min(20);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == gw_n && library_scan_groups(lib) == 3);   /* (3: as added) */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE path LIKE '%/C/junk.flac'") == 1);
    CHECK(t_db_int(db, "SELECT (SELECT COUNT(*) FROM tracks WHERE search IS NULL) + (SELECT COUNT(*) FROM albums"
                     " WHERE search IS NULL) + (SELECT COUNT(*) FROM artists WHERE search IS NULL)") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_id IS NULL OR artist_id IS NULL OR folder_id IS NULL") == 0);
    CHECK(t_db_int(db, "SELECT value FROM meta WHERE key='scan_pending'") == 0);
    CHECK(library_check_plans(lib, NULL) == 0 && track_indexes(db) >= 15);
    char *added = groups_text(db), *added_names = names_text(db);
    library_test_groups_plain(1);
    library_test_rebuild_groups(lib);              /* every track again, every statement run */
    library_test_groups_plain(0);
    char *all = groups_text(db);
    int same = added && all && !strcmp(added, all);
    CHECK(same);
    if (!same && added && all) first_diff("as added", added, all);
    /* a second scan: nothing to do (the unreadable file still noted, not read again) */
    CHECK(library_scan(lib, music, NULL, NULL) == gw_n && library_scan_changes(lib) == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE path LIKE '%/C/junk.flac'") == 1);
    library_close(lib);
    /* the same music scanned the way it was before */
    library_test_groups_direct(0);
    lib = library_open(db2, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == gw_n && library_scan_groups(lib) == 2);
    library_close(lib);
    library_test_groups_direct(1);
    char *old_names = names_text(db2);
    same = added_names && old_names && !strcmp(added_names, old_names);
    CHECK(same);
    if (!same && added_names && old_names) first_diff("as added", added_names, old_names);
    sqlite3_free(added);
    sqlite3_free(all);
    sqlite3_free(added_names);
    sqlite3_free(old_names);
    /* a file split by a CUE sheet: its tracks don't come one by one, so the
     * groups are all made afterwards, and come out as a rebuild makes them */
    snprintf(path, sizeof path, "%s/A/whole.flac", music);
    CHECK(write_flac(path, "Whole", "Alpha", "Sheet", 1) == 0);
    snprintf(path, sizeof path, "%s/A/whole.cue", music);
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs("PERFORMER \"Alpha\"\nTITLE \"Sheet\"\nFILE \"whole.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"First\"\n"
              "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:00:01\n", f);
        fclose(f);
    }
    lib = library_open(db3, art);
    int n = lib ? library_scan(lib, music, NULL, NULL) : -1;
    CHECK(n >= gw_n + 1 && library_scan_groups(lib) == 2);
    printf("groups as added: with a sheet, %d tracks (%lld from sheets)\n", n, (long long)t_db_int(db3, "SELECT COUNT(*) FROM tracks WHERE cue<>0"));
    CHECK(t_db_int(db3, "SELECT COUNT(*) FROM tracks WHERE cue<>0") >= 2);
    char *cue = groups_text(db3);
    library_test_rebuild_groups(lib);
    char *cue_all = groups_text(db3);
    same = cue && cue_all && !strcmp(cue, cue_all);
    CHECK(same);
    if (!same && cue && cue_all) first_diff("with a sheet", cue, cue_all);
    sqlite3_free(cue);
    sqlite3_free(cue_all);
    library_close(lib);
    library_test_bulk_min(0);
}

/* ---- a rescan holds by name only the files that are new or changed ----
 * The rest are ticked off against a table of the library's files as the
 * folder is listed. The same result as holding every name (the two ways run
 * side by side over the same changes), through both listings. */
static void test_known_files(const char *dir)
{
    char music[300], db[300], db2[300], art[300], path[420];
    snprintf(music, sizeof music, "%s/kmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/known.db", dir);
    snprintf(db2, sizeof db2, "%s/known-old.db", dir);
    snprintf(art, sizeof art, "%s/known-art", dir);
    for (gw_n = 0; gw_n < 150; gw_n++) gw_write(music, gw_n, 1);
    library_t *lib = library_open(db, art), *old = library_open(db2, art);
    CHECK(lib && old);
    CHECK(library_scan(lib, music, NULL, NULL) == gw_n && library_scan_held(lib) == gw_n);   /* (a first scan: all) */
    long first_peak = library_scan_peak(lib);
    CHECKF(first_peak > (long)(gw_n * strlen(music)), "a first scan's listing held %ld bytes", first_peak);
    library_test_known(0);
    CHECK(library_scan(old, music, NULL, NULL) == gw_n);
    library_test_known(1);
    /* nothing changed: no name held, nothing written (the table's 20 bytes a file, not the names) */
    CHECK(library_scan(lib, music, NULL, NULL) == gw_n && library_scan_held(lib) == 0 && library_scan_changes(lib) == 0);
    CHECKF(library_scan_peak(lib) < first_peak / 3, "a rescan's listing held %ld bytes (the first %ld)", library_scan_peak(lib), first_peak);
    for (int r = 0; r < 12; r++) {
        int added = 0, touched = 0;
        int ops = 1 + (int)rnd(6);
        for (int k = 0; k < ops; k++) {
            int what = (int)rnd(10), i = (int)rnd((unsigned)gw_n);
            if (what < 3 && gw_n < GW_MAX) { gw_write(music, gw_n, 1); gw_n++; added++; }
            else if (what < 5 && gw_n > 10) {
                remove(gw_path[i]);
                memcpy(gw_path[i], gw_path[gw_n - 1], sizeof gw_path[i]);
                gw_n--;
            } else if (what < 9) { gw_write(music, i, 0); touched++; }
            else {
                char was[400];
                snprintf(was, sizeof was, "%s", gw_path[i]);
                gw_write(music, i, 1);
                remove(gw_path[i]);
                CHECK(rename(was, gw_path[i]) == 0);
                added++;
            }
        }
        /* (odd rounds: the fast listing, here the test's own reading of the folder) */
        if (r & 1) {
            fw_set(NULL, NULL, NULL);
            library_test_fatwalk(fake_fatwalk);
            library_set_fast_walk(lib, "fake", dir);
            library_set_fast_walk(old, "fake", dir);
        }
        CHECK(library_scan(lib, music, NULL, NULL) == gw_n);
        int held = library_scan_held(lib), changes = library_scan_changes(lib);
        CHECK(held <= added + touched);                           /* (only what's new or changed, by name) */
        CHECK(!(r & 1) || library_scan_quick(lib));
        library_test_known(0);
        CHECK(library_scan(old, music, NULL, NULL) == gw_n && library_scan_held(old) == gw_n);
        library_test_known(1);
        CHECK(library_scan_changes(old) == changes);
        if (r & 1) { library_set_fast_walk(lib, NULL, NULL); library_set_fast_walk(old, NULL, NULL); library_test_fatwalk(NULL); }
        char *a = names_text(db), *b = names_text(db2);
        int same = a && b && !strcmp(a, b);
        CHECK(same);
        if (!same && a && b) first_diff("names ticked off", a, b);
        sqlite3_free(a);
        sqlite3_free(b);
        CHECK(t_db_int(db, "SELECT value FROM meta WHERE key='scan_sig'") == t_db_int(db2, "SELECT value FROM meta WHERE key='scan_sig'"));
        if (!same) break;
    }
    /* stopped while reading new files, others removed: nothing dropped; the next scan drops them */
    int before = gw_n;
    for (int k = 0; k < 6; k++) { gw_write(music, gw_n, 1); gw_n++; }
    remove(gw_path[0]);
    remove(gw_path[1]);
    scan_job_t stop = {.lib = lib, .music = music, .cancel_after = 2};
    CHECK(library_scan(lib, music, job_progress, &stop) == -1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks") >= before);
    CHECK(library_scan(lib, music, NULL, NULL) == gw_n - 2);
    /* a CUE sheet turns up: the files in its folder by name again (the sheet's file is looked for among them) */
    int in_a = 0;
    char under_a[400];
    snprintf(under_a, sizeof under_a, "%s/A/", music);
    for (int i = 0; i < gw_n; i++) in_a += !strncmp(gw_path[i], under_a, strlen(under_a)) && access(gw_path[i], F_OK) == 0;
    snprintf(path, sizeof path, "%s/A/whole.flac", music);
    CHECK(write_flac(path, "Whole", "Alpha", "Sheet", 1) == 0);
    snprintf(path, sizeof path, "%s/A/whole.cue", music);
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs("PERFORMER \"Alpha\"\nTITLE \"Sheet\"\nFILE \"whole.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"First\"\n"
              "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:00:01\n", f);
        fclose(f);
    }
    int n = library_scan(lib, music, NULL, NULL);
    CHECKF(n == gw_n - 2 + 2 && library_scan_held(lib) == in_a + 1, "%d songs, %d names held (%d under A, of %d)", n,
           library_scan_held(lib), in_a, gw_n - 2);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0") == 2);
    CHECK(library_scan(lib, music, NULL, NULL) == n && library_scan_changes(lib) == 0);
    library_close(lib);
    library_close(old);
}

/* ---- the same, with CUE sheets and files that can't be read ----
 * The table was made only for a library with neither, and given up when a
 * sheet turned up: a rescan of rips kept with their .cue files held every
 * name, as a first scan does. Now a file split by a sheet or set aside as
 * unreadable is held by name (it isn't a track of its own path), and a new or
 * changed sheet's folder is put back by name. The two ways side by side over
 * random changes, sheets new, changed and removed among them: the same
 * library, sheets' rows and signature each time, through both listings. */
static char *rows_text(const char *db, const char *sql)
{
    sqlite3 *raw = NULL;
    sqlite3_str *out = NULL;
    sqlite3_stmt *q = NULL;
    if (sqlite3_open(db, &raw) == SQLITE_OK) out = sqlite3_str_new(raw);
    if (out && sqlite3_prepare_v2(raw, sql, -1, &q, NULL) == SQLITE_OK)
        while (sqlite3_step(q) == SQLITE_ROW) {
            for (int c = 0; c < sqlite3_column_count(q); c++) {
                const unsigned char *v = sqlite3_column_text(q, c);
                sqlite3_str_appendf(out, "%s | ", v ? (const char *)v : "NULL");
            }
            sqlite3_str_appendchar(out, 1, '\n');
        }
    sqlite3_finalize(q);
    char *text = out ? sqlite3_str_finish(out) : NULL;
    sqlite3_close(raw);
    return text;
}

/* A sheet beside gw file i, splitting it in two (`title` its first track's) */
static void sheet_write(int i, const char *title)
{
    char p[420];
    const char *base = strrchr(gw_path[i], '/') + 1;
    snprintf(p, sizeof p, "%.*s.cue", (int)(strlen(gw_path[i]) - 5), gw_path[i]);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "PERFORMER \"Alpha\"\nTITLE \"Sheet %d\"\nFILE \"%s\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"%s\"\n"
               "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:00:01\n", i, base, title);
    fclose(f);
    struct timeval tv[2] = {{time(NULL) + 300000 + (long)rnd(100000), 0}, {time(NULL) + 300000 + (long)rnd(100000), 0}};
    utimes(p, tv);
}

/* A sheet that names its file in another folder ("../"): added to a
 * library that has the file as a track of its own, a rescan splits it, as
 * a first scan does. The library's table ticked the file off, and only the
 * sheet's own folder was looked at again (known_sheets). */
static void test_known_sheet_away(const char *dir)
{
    char music[300], db[300], db2[300], art[300], p[420];
    snprintf(music, sizeof music, "%s/kamusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/kaway.db", dir);
    snprintf(db2, sizeof db2, "%s/kaway-once.db", dir);
    snprintf(art, sizeof art, "%s/kaway-art", dir);
    snprintf(p, sizeof p, "%s/Rip", music);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Sheets", music);
    mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/Rip/Album.flac", music);
    CHECK(write_flac_tags(p, "Album", "Alpha", "", "Album", "Rock", "", 2001, 1) == 0);
    for (int k = 0; k < 3; k++) {              /* (others, so the table is used) */
        snprintf(p, sizeof p, "%s/Rip/%02d Other.flac", music, k);
        CHECK(write_flac_tags(p, "Other", "Alpha", "", "Other", "Rock", "", 2001, k + 1) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 4);
    snprintf(p, sizeof p, "%s/Sheets/Album.cue", music);
    FILE *f = fopen(p, "wb");
    if (f) {
        fprintf(f, "PERFORMER \"Alpha\"\nTITLE \"Album\"\nFILE \"..\\Rip\\Album.flac\" WAVE\n  TRACK 01 AUDIO\n"
                   "    TITLE \"One\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Two\"\n    INDEX 01 00:00:01\n");
        fclose(f);
    }
    char q[600];
    snprintf(q, sizeof q, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%s/Rip/Album.flac::%%'", music);
    library_t *once = library_open(db2, art);
    CHECK(once && library_scan(once, music, NULL, NULL) > 0);
    CHECKF(t_db_int(db2, q) == 2, "a first scan: the sheet in another folder split its file in %d", (int)t_db_int(db2, q));
    library_close(once);
    CHECK(library_scan(lib, music, NULL, NULL) > 0);
    CHECKF(t_db_int(db, q) == 2, "a sheet added in another folder (\"../\"): its file split in %d parts on a rescan",
           (int)t_db_int(db, q));
    library_close(lib);
}

static void test_known_sheets(const char *dir)
{
    char music[300], db[300], db2[300], art[300], bad[420];
    snprintf(music, sizeof music, "%s/ksmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/ksheets.db", dir);
    snprintf(db2, sizeof db2, "%s/ksheets-old.db", dir);
    snprintf(art, sizeof art, "%s/ksheets-art", dir);
    for (gw_n = 0; gw_n < 120; gw_n++) gw_write(music, gw_n, 1);
    int nbad = 0;
    for (; nbad < 3; nbad++) {                  /* (files that can't be read: a row in `cues` each) */
        snprintf(bad, sizeof bad, "%s/%s/bad %d.flac", music, nbad ? "C" : "A", nbad);
        FILE *f = fopen(bad, "wb");
        if (f) { fputs("not a FLAC file at all", f); fclose(f); }
    }
    sheet_write(5, "First");
    library_t *lib = library_open(db, art), *old = library_open(db2, art);
    CHECK(lib && old);
    int n = library_scan(lib, music, NULL, NULL);
    library_test_known(0);
    CHECK(n > 0 && library_scan(old, music, NULL, NULL) == n);
    library_test_known(1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0") == 2 && t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=3") == nbad);
    /* nothing changed: only the files that aren't tracks of their own by name (the split one, the unreadable ones) */
    CHECK(library_scan(lib, music, NULL, NULL) == n && library_scan_changes(lib) == 0);
    CHECKF(library_scan_held(lib) == 1 + nbad, "a rescan with a sheet and %d unreadable files held %d names", nbad,
           library_scan_held(lib));
    int sheets[GW_MAX], nsheets = 1;
    sheets[0] = 5;
    for (int r = 0; r < 16; r++) {
        int added = 0, touched = 0, sheet_ops = 0;
        int ops = 1 + (int)rnd(5);
        for (int k = 0; k < ops; k++) {
            int what = (int)rnd(12), i = 10 + (int)rnd((unsigned)gw_n - 10);   /* (the first ten stay: sheets beside them) */
            if (what < 2 && gw_n < GW_MAX) { gw_write(music, gw_n, 1); gw_n++; added++; }
            else if (what < 3 && gw_n > 30) {
                remove(gw_path[i]);
                memcpy(gw_path[i], gw_path[gw_n - 1], sizeof gw_path[i]);
                gw_n--;
            } else if (what < 6) { gw_write(music, i, 0); touched++; }
            else if (what < 8 && nsheets < 10) {    /* a new sheet beside a song the library has as one track */
                int j = (int)rnd(10);
                sheet_write(j, "New");
                sheets[nsheets++] = j;
                sheet_ops++;
            } else if (what < 10 && nsheets) {      /* a sheet edited */
                sheet_write(sheets[rnd((unsigned)nsheets)], rnd(2) ? "Edited" : "Again");
                sheet_ops++;
            } else if (nsheets) {                   /* a sheet removed: its song one track again */
                int k2 = (int)rnd((unsigned)nsheets), j = sheets[k2];
                char p[420];
                snprintf(p, sizeof p, "%.*s.cue", (int)(strlen(gw_path[j]) - 5), gw_path[j]);
                remove(p);
                sheets[k2] = sheets[--nsheets];
                sheet_ops++;
            }
        }
        if (r & 1) {
            fw_set(NULL, NULL, NULL);
            library_test_fatwalk(fake_fatwalk);
            library_set_fast_walk(lib, "fake", dir);
            library_set_fast_walk(old, "fake", dir);
        }
        n = library_scan(lib, music, NULL, NULL);
        int held = library_scan_held(lib), changes = library_scan_changes(lib);
        CHECK(!(r & 1) || library_scan_quick(lib));
        library_test_known(0);
        CHECK(library_scan(old, music, NULL, NULL) == n && n > 0);
        library_test_known(1);
        CHECKF(library_scan_changes(old) == changes, "round %d: %d changes, %d holding every name", r, changes,
               library_scan_changes(old));
        /* (by name: what changed, the split files and the unreadable ones; and a changed sheet's folder) */
        CHECKF(sheet_ops || held <= added + touched + nsheets + nbad, "round %d: %d names held (%d new, %d changed)", r, held,
               added, touched);
        if (r & 1) { library_set_fast_walk(lib, NULL, NULL); library_set_fast_walk(old, NULL, NULL); library_test_fatwalk(NULL); }
        char *a = names_text(db), *b = names_text(db2);
        int same = a && b && !strcmp(a, b);
        CHECKF(same, "round %d: the library differs from holding every name", r);
        if (!same && a && b) first_diff("names ticked off, with sheets", a, b);
        sqlite3_free(a);
        sqlite3_free(b);
        static const char cues_q[] = "SELECT path, mtime, size, kind, sheet, nfiles FROM cues ORDER BY path";
        a = rows_text(db, cues_q);
        b = rows_text(db2, cues_q);
        int same_cues = a && b && !strcmp(a, b);
        CHECKF(same_cues, "round %d: the sheets' rows differ", r);
        if (!same_cues && a && b) first_diff("cues, with sheets", a, b);
        sqlite3_free(a);
        sqlite3_free(b);
        CHECK(t_db_int(db, "SELECT value FROM meta WHERE key='scan_sig'") == t_db_int(db2, "SELECT value FROM meta WHERE key='scan_sig'"));
        if (!same || !same_cues) break;
    }
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=0") > 0 || nsheets == 0);
    library_close(lib);
    library_close(old);
}

/* tests/data/covers/cover.jpg: beside this file on the Mac; on the H2 (tools/h2-tests.sh)
 * the sources aren't there, and tests/data is copied beside the test instead */
static char *test_cover(char *path, size_t cap, size_t *len)
{
    snprintf(path, cap, "%.*sdata/covers/cover.jpg", (int)(strrchr(__FILE__, '/') + 1 - __FILE__), __FILE__);
    char *c = t_slurp(path, len);
    if (!c) {
        snprintf(path, cap, "tests/data/covers/cover.jpg");
        c = t_slurp(path, len);
    }
    return c;
}

/* ---- a listing held to a size: the songs read in rounds ----
 * A first scan held every file's entry and name until its songs were read:
 * on a big card more than the H2 has (the player killed, at every start, in
 * the listing). Held to a budget, the scan reads the first files in path
 * order, lists again, reads the next ones. The same library as with no limit
 * (side by side, through both listings: first scans, rescans with many files
 * new, CUE sheets and unreadable files among them), its groups made as the
 * songs were added, and the lists never past the budget by more than the
 * table of the library's files. */
static int count_lines(const char *text)
{
    int n = 0;
    for (const char *c = text; c && *c; c++) n += *c == '\n';
    return n;
}

static void rounds_same(const char *db, const char *db2, const char *what)
{
    char *a = names_text(db), *b = names_text(db2);
    int same = a && b && !strcmp(a, b);
    CHECKF(same, "%s: the library read in rounds differs from the one read at once", what);
    if (!same && a && b) first_diff(what, a, b);
    sqlite3_free(a);
    sqlite3_free(b);
    static const char cues_q[] = "SELECT path, mtime, size, kind, sheet, nfiles FROM cues ORDER BY path";
    a = rows_text(db, cues_q);
    b = rows_text(db2, cues_q);
    same = !strcmp(a ? a : "", b ? b : "");      /* (none: NULL) */
    CHECKF(same, "%s: the sheets' and unreadable files' rows differ (%d and %d)", what, count_lines(a), count_lines(b));
    if (!same && a && b) first_diff(what, a, b);
    sqlite3_free(a);
    sqlite3_free(b);
    static const char art_q[] = "SELECT key, dir, art FROM albums ORDER BY key";   /* (covers: found by the last round) */
    a = rows_text(db, art_q);
    b = rows_text(db2, art_q);
    same = a && b && !strcmp(a, b) && strstr(a, "| 1 | \n");
    CHECKF(same, "%s: the albums' covers differ", what);
    if (!same && a && b) first_diff(what, a, b);
    sqlite3_free(a);
    sqlite3_free(b);
    CHECKF(t_db_int(db, "SELECT value FROM meta WHERE key='scan_sig'") == t_db_int(db2, "SELECT value FROM meta WHERE key='scan_sig'") &&
           t_db_int(db, "SELECT value FROM meta WHERE key='scan_sig'") != 0, "%s: the listing's signature", what);
}

/* (the child's scan: killed by its own hand as its second listing begins, as
 * the OOM killer does: nothing tidied up) */
static int kill_fatwalk(const char *dev, const char *mount, const char *rel,
                        int (*cb)(const char *, int64_t, int64_t, void *), void *ctx)
{
    if (fw_calls == 1) raise(SIGKILL);
    return fake_fatwalk(dev, mount, rel, cb, ctx);
}

/* (the progress a scan gives: its songs' count never past the total, never back) */
typedef struct { int last, over, back, total; } prog_t;

static void prog_cb(int done, int total, const char *path, void *ctx)
{
    prog_t *g = ctx;
    if (!path || total <= 0 || !strcmp(path, "albums") || !strcmp(path, "done")) return;
    if (done > total) g->over++;
    if (done < g->last) g->back++;
    g->last = done;
    g->total = total;
}

static void test_list_rounds(const char *dir)
{
    char music[300], db[300], db2[300], art[300], bad[420], notes[300];
    snprintf(music, sizeof music, "%s/lmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/rounds.db", dir);
    snprintf(db2, sizeof db2, "%s/rounds-once.db", dir);
    snprintf(art, sizeof art, "%s/rounds-art", dir);
    for (gw_n = 0; gw_n < 300; gw_n++) gw_write(music, gw_n, 1);
    /* covers beside the songs (after them in path order: the round that cuts
     * an album's songs leaves its cover for the next) */
    size_t clen = 0;
    char cpath[600];                            /* (beside this file: the test runs in the build folder) */
    char *cover = test_cover(cpath, sizeof cpath, &clen);
    CHECK(cover != NULL);
    static const char *const cdirs[] = {"A", "A/B", "C", "C/D/E", "F", "A/B/G"};
    for (int k = 0; cover && k < 6; k++) {
        char cp[420];
        snprintf(cp, sizeof cp, "%s/%s/cover.jpg", music, cdirs[k]);
        FILE *cf = fopen(cp, "wb");
        if (cf) { fwrite(cover, 1, clen, cf); fclose(cf); }
    }
    free(cover);
    library_test_bulk_min(10);                  /* (a first scan's groups made as its songs come: across the rounds) */
    library_test_progress_every(0);
    const long kb = 16;                         /* (about 85 of these files a round: four rounds) */
    for (int fastl = 0; fastl < 2; fastl++) {
        remove(db);
        remove(db2);
        if (fastl) {
            fw_set(NULL, NULL, NULL);
            library_test_fatwalk(fake_fatwalk);
        }
        library_t *lib = library_open(db, art), *once = library_open(db2, art);
        CHECK(lib && once);
        if (fastl) { library_set_fast_walk(lib, "fake", dir); library_set_fast_walk(once, "fake", dir); }
        library_test_list_budget(kb);
        prog_t g = {0};
        int n = library_scan(lib, music, prog_cb, &g);
        long peak = library_scan_peak(lib);
        CHECKF(library_scan_rounds(lib) >= 2 && !g.over && !g.back && g.total == gw_n,
               "a first scan in %d rounds: the songs' count %d of %d (%d times past it, %d back)",
               library_scan_rounds(lib), g.last, g.total, g.over, g.back);
        int held = library_scan_held(lib), groups = library_scan_groups(lib);
        library_test_list_budget(0);
        CHECK(library_scan(once, music, NULL, NULL) == n && n == gw_n);
        CHECKF(held < gw_n / 2, "%s listing: a first scan in rounds held %d names at most, of %d", fastl ? "the quick" : "the slow", held, gw_n);
        /* (the budget counts the table of the songs read in the rounds before as well; 1 KB more: the sheets', playlists') */
        CHECKF(peak <= kb * 1024 + 1024, "%s listing: the lists held %ld bytes (a budget of %ld KB)",
               fastl ? "the quick" : "the slow", peak, kb);
        CHECKF(groups == 3 && library_scan_groups(once) == 3, "groups made as the songs came in: %d (once: %d)", groups,
               library_scan_groups(once));
        rounds_same(db, db2, fastl ? "a first scan, the quick listing" : "a first scan, the slow listing");
        /* nothing new: no round, nothing written */
        library_test_list_budget(kb);
        CHECK(library_scan(lib, music, NULL, NULL) == n && library_scan_changes(lib) == 0 && library_scan_held(lib) == 0);
        if (fastl) { library_set_fast_walk(lib, NULL, NULL); library_set_fast_walk(once, NULL, NULL); library_test_fatwalk(NULL); }
        library_close(lib);
        library_close(once);
        library_test_list_budget(0);
    }
    /* rescans with many new songs, changed ones, sheets and unreadable files (the two
     * libraries as the slow walk left them) */
    library_t *lib = library_open(db, art), *once = library_open(db2, art);
    CHECK(lib && once);
    int nbad = 0;
    for (int r = 0; r < 6; r++) {
        int fastl = r & 1;
        int add = r == 0 ? 90 : (int)rnd(40);
        for (int k = 0; k < add && gw_n < GW_MAX; k++, gw_n++) gw_write(music, gw_n, 1);
        for (int k = 0; k < 6; k++) gw_write(music, (int)rnd((unsigned)gw_n), 0);
        for (int k = 0; k < 4 && r; k++) {     /* (some gone: dropped at the last round's end) */
            int i = 20 + (int)rnd((unsigned)gw_n - 20);   /* (the sheets beside the first twenty stay) */
            remove(gw_path[i]);
            memcpy(gw_path[i], gw_path[gw_n - 1], sizeof gw_path[i]);
            gw_n--;
        }
        if (r == 1 || r == 4) sheet_write(10 + r, "In rounds");
        if (r == 2) {
            for (int k = 0; k < 3; k++, nbad++) {
                snprintf(bad, sizeof bad, "%s/%s/zz bad %d.flac", music, k ? "C/D/E" : "A", nbad);
                FILE *f = fopen(bad, "wb");
                if (f) { fputs("no FLAC here", f); fclose(f); }
            }
        }
        if (fastl) {
            fw_set(NULL, NULL, NULL);
            library_test_fatwalk(fake_fatwalk);
            library_set_fast_walk(lib, "fake", dir);
            library_set_fast_walk(once, "fake", dir);
        }
        library_test_list_budget(kb / 2);
        int n = library_scan(lib, music, NULL, NULL);
        int changes = library_scan_changes(lib);
        library_test_list_budget(0);
        CHECK(n > 0 && library_scan(once, music, NULL, NULL) == n);
        CHECKF(library_scan_changes(once) == changes,
               "rescan %d: %d changes in rounds, %d at once", r, changes, library_scan_changes(once));
        if (fastl) { library_set_fast_walk(lib, NULL, NULL); library_set_fast_walk(once, NULL, NULL); library_test_fatwalk(NULL); }
        char what[64];
        snprintf(what, sizeof what, "rescan %d (%d new)", r, add);
        fprintf(stderr, "-- %s done\n", what);
        rounds_same(db, db2, what);
    }
    library_close(lib);
    library_close(once);

    /* The player killed during a round's listing (as the OOM killer does: the
     * listing's note left in RAM): the songs read before are kept, and the
     * next start holds its listing to half what that one was let hold. */
    snprintf(notes, sizeof notes, "%s/rnotes", dir);
    mkdir(notes, 0755);
    char more[300];
    snprintf(more, sizeof more, "%s/lmusic2", dir);
    mkdir(more, 0755);
    int keep_n = gw_n;
    for (gw_n = 0; gw_n < 300; gw_n++) gw_write(more, gw_n, 1);
    snprintf(db, sizeof db, "%s/killed.db", dir);
    pid_t pid = fork();
    if (pid == 0) {
        library_set_trying_dir(notes);
        library_set_trying_keep(notes);         /* (the card's marks: here beside the RAM's notes) */
        library_test_list_budget(kb);
        fw_set(NULL, NULL, NULL);
        fw_calls = 0;
        library_test_fatwalk(kill_fatwalk);
        library_t *child = library_open(db, art);
        library_set_fast_walk(child, "fake", dir);
        library_scan(child, more, NULL, NULL);
        _exit(3);                               /* (not killed: the test fails below) */
    }
    int status = 0;
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
    CHECKF(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "the scan wasn't killed in its second listing (status %d)", status);
    char note[400], text[200] = "";
    snprintf(note, sizeof note, "%s/fathom-trying-list", notes);
    FILE *f = fopen(note, "rb");
    if (f) { text[fread(text, 1, sizeof text - 1, f)] = '\0'; fclose(f); }
    CHECKF(strstr(text, "held to 16 KB") != NULL, "the listing's note: \"%s\"", text);
    /* (killed listing, not reading a file: no mark on the card of a run reading
     * tags, which the next start took for the H2 going down, and read every
     * file with its name written to the card first: 40 minutes for 30,000) */
    char tags_mark[400];
    snprintf(tags_mark, sizeof tags_mark, "%s/scan-reading-tags", notes);
    CHECKF(access(tags_mark, F_OK) != 0, "killed during a later round's listing: the card's mark of a run reading tags left");
    int before = (int)t_db_int(db, "SELECT COUNT(*) FROM tracks");
    CHECKF(before > 0 && before < gw_n, "the first round's songs kept: %d of %d", before, gw_n);
    library_set_trying_dir(notes);
    library_test_list_budget(kb);
    lib = library_open(db, art);
    int n = lib ? library_scan(lib, more, NULL, NULL) : -1;
    CHECKF(n == gw_n, "after the player was killed listing: %d songs of %d", n, gw_n);
    /* (the table of the songs read before has half of it at most: the lists keep the other half) */
    CHECKF(library_scan_peak(lib) <= gw_n * 21 + kb / 4 * 1024 + 1024 && library_scan_peak(lib) < kb * 1024 * 3 / 4,
           "the next listing held %ld bytes (half of %ld KB wanted)",
           library_scan_peak(lib), kb);
    CHECK(access(note, F_OK) != 0);             /* (that listing ended: its note gone) */
    /* (a first scan carried on as one: its songs grouped as they were added,
     * as by one scan of it all; it was taken as a rescan, every song's
     * groups made again at the end) */
    CHECKF(library_scan_groups(lib) == 3, "a first scan carried on after the player was killed: groups made %d (3: as added)",
           library_scan_groups(lib));
    library_close(lib);
    {
        char db_once[300];
        snprintf(db_once, sizeof db_once, "%s/killed-once.db", dir);
        library_test_list_budget(0);
        library_t *once2 = library_open(db_once, art);
        CHECK(once2 && library_scan(once2, more, NULL, NULL) == gw_n);
        library_close(once2);
        char *a = names_text(db), *b = names_text(db_once);   /* (no covers in it: rounds_same wants one) */
        CHECKF(a && b && !strcmp(a, b), "a first scan carried on after the player was killed: differs from one read at once");
        if (a && b && strcmp(a, b)) first_diff("a first scan carried on", a, b);
        sqlite3_free(a);
        sqlite3_free(b);
    }
    library_set_trying_dir(NULL);
    library_test_list_budget(0);
    library_test_bulk_min(0);
    library_test_progress_every(0.25);
    gw_n = keep_n;
}

/* A scan stopped as a round that isn't the last ends (its songs being
 * written: the read loop looks for a stop only at its top) is stopped: it
 * never goes on to what needs the whole listing. What's gone was taken from
 * the rounds so far: the songs after the cut that changed, or that a sheet
 * splits (not in the library's table), were dropped, to come back with new
 * ids and without their plays. */
static void test_list_rounds_stopped(const char *dir)
{
    char music[300], db[300], art[300];
    snprintf(music, sizeof music, "%s/rsmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/stopped-rounds.db", dir);
    snprintf(art, sizeof art, "%s/stopped-art", dir);
    int keep_n = gw_n;
    for (gw_n = 0; gw_n < 200; gw_n++) gw_write(music, gw_n, 1);
    /* the files in path order: the last ones changed, the very last split by a sheet */
    int order[200];
    for (int i = 0; i < 200; i++) order[i] = i;
    for (int i = 1; i < 200; i++)
        for (int j = i; j > 0 && strcmp(gw_path[order[j - 1]], gw_path[order[j]]) > 0; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    sheet_write(order[199], "Split late");
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) > 0);
    static const char ids_q[] = "SELECT id, path FROM tracks ORDER BY id";
    static const char cues_q[] = "SELECT path, kind FROM cues ORDER BY path";
    char *ids0 = rows_text(db, ids_q), *cues0 = rows_text(db, cues_q);
    CHECK(ids0 && cues0 && strstr(ids0, "::"));   /* (the sheet's tracks there) */
    for (int k = 180; k < 199; k++) gw_write(music, order[k], 0);
    library_test_list_budget(2);               /* (the table of 200 songs has half of it: the 20 changed files, two rounds) */
    library_test_cancel_round(1);
    CHECK(library_scan(lib, music, NULL, NULL) < 0);
    library_test_cancel_round(0);
    char *ids1 = rows_text(db, ids_q), *cues1 = rows_text(db, cues_q);
    CHECKF(ids1 && !strcmp(ids0, ids1), "a scan stopped at a round's end: %d tracks of %d left as they were",
           count_lines(ids1), count_lines(ids0));
    if (ids1 && strcmp(ids0, ids1)) first_diff("stopped at a round's end", ids0, ids1);
    CHECKF(cues1 && !strcmp(cues0, cues1), "a scan stopped at a round's end: the sheets' rows (%d, %d)", count_lines(cues1),
           count_lines(cues0));
    sqlite3_free(ids1);
    sqlite3_free(cues1);
    /* and carried on: the same tracks, the changed ones read (some in the stopped scan's first round) */
    CHECK(library_scan(lib, music, NULL, NULL) > 0 && library_scan_rounds(lib) >= 1);
    CHECKF(library_scan_changes(lib) > 0 && library_scan_changes(lib) < 19, "the scan after it: %d changes (19 files changed)",
           library_scan_changes(lib));
    for (int k = 180; k < 199; k++) {
        struct stat st;
        char q[600];
        snprintf(q, sizeof q, "SELECT mtime FROM tracks WHERE path='%s'", gw_path[order[k]]);
        CHECKF(stat(gw_path[order[k]], &st) == 0 && t_db_int(db, q) == (int64_t)st.st_mtime, "a changed file read: %s",
               gw_path[order[k]]);
    }
    ids1 = rows_text(db, ids_q);
    CHECK(ids1 && !strcmp(ids0, ids1));
    sqlite3_free(ids0);
    sqlite3_free(ids1);
    sqlite3_free(cues0);
    library_close(lib);
    library_test_list_budget(0);
    gw_n = keep_n;
}

/* New sheets in a first scan in rounds: one whose files are all split in a
 * round is noted at that round's end. Noted only at the scan's end, each
 * round put its folder's songs back by name and read it again, and so did
 * every start after a stop (6,948 songs on the Mac's 44,000 at each). */
static void test_list_rounds_sheets(const char *dir)
{
    char music[300], db[300], db2[300], art[300];
    snprintf(music, sizeof music, "%s/rhmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/sheets-rounds.db", dir);
    snprintf(db2, sizeof db2, "%s/sheets-once.db", dir);
    snprintf(art, sizeof art, "%s/sheets-art", dir);
    int keep_n = gw_n;
    for (gw_n = 0; gw_n < 200; gw_n++) gw_write(music, gw_n, 1);
    int order[200];
    for (int i = 0; i < 200; i++) order[i] = i;
    for (int i = 1; i < 200; i++)
        for (int j = i; j > 0 && strcmp(gw_path[order[j - 1]], gw_path[order[j]]) > 0; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    sheet_write(order[3], "Early");            /* (split in round 1) */
    sheet_write(order[190], "Late");           /* (in the last round) */
    char cue[420];
    snprintf(cue, sizeof cue, "%.*s.cue", (int)(strlen(gw_path[order[3]]) - 5), gw_path[order[3]]);
    char q[600];
    snprintf(q, sizeof q, "SELECT COUNT(*) FROM cues WHERE kind=0 AND path='%s'", cue);
    library_test_list_budget(8);
    library_test_cancel_round(1);              /* (stopped as round 1 ends: what it wrote kept) */
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) < 0);
    library_test_cancel_round(0);
    CHECKF(t_db_int(db, q) == 1, "a new sheet split in round 1: its row there after the stop (%d)", (int)t_db_int(db, q));
    CHECK(library_scan(lib, music, NULL, NULL) > 0 && library_scan_rounds(lib) >= 1);
    library_test_list_budget(0);
    library_close(lib);
    library_t *once = library_open(db2, art);
    CHECK(once && library_scan(once, music, NULL, NULL) > 0);
    library_close(once);
    char *a = names_text(db), *b = names_text(db2);
    CHECKF(a && b && !strcmp(a, b), "new sheets in a scan in rounds, stopped and carried on: differs from one read at once");
    if (a && b && strcmp(a, b)) first_diff("new sheets in rounds", a, b);
    sqlite3_free(a);
    sqlite3_free(b);
    static const char cues_q[] = "SELECT path, mtime, size, kind, sheet, nfiles FROM cues ORDER BY path";
    a = rows_text(db, cues_q);
    b = rows_text(db2, cues_q);
    CHECKF(a && b && !strcmp(a, b), "new sheets in a scan in rounds: the sheets' rows differ (%d and %d)", count_lines(a),
           count_lines(b));
    sqlite3_free(a);
    sqlite3_free(b);
    gw_n = keep_n;
}

/* A sheet's track times changed, a file not readable for now, a careful
 * run (the H2 went down during the last one), across a scan's rounds. A
 * part of a split file has its times in its path: a round wrote the new
 * parts, and the last round took the file again and kept all its parts,
 * the old ones (with their plays) beside the new for good. A file that
 * can't be read for now was read again in every round. And a careful run
 * noted each file on the card in its first round only. */
static library_t *mark_lib;
static int mark_round;                         /* (the last round a file was seen noted on the card in) */

static void mark_cb(int done, int total, const char *path, void *ctx)
{
    (void)done;
    (void)total;
    const char *mark = ctx;
    if (!path || !strstr(path, ".flac")) return;
    char text[600] = "";
    FILE *f = fopen(mark, "rb");
    if (f) { text[fread(text, 1, sizeof text - 1, f)] = '\0'; fclose(f); }
    if (text[0] && library_scan_rounds(mark_lib) > mark_round) mark_round = library_scan_rounds(mark_lib);
}

static void test_list_rounds_again(const char *dir)
{
    char music[300], db[300], art[300], p[420], notes[300];
    snprintf(music, sizeof music, "%s/ramusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/again-rounds.db", dir);
    snprintf(art, sizeof art, "%s/again-art", dir);
    snprintf(notes, sizeof notes, "%s/again-notes", dir);
    mkdir(notes, 0755);
    int keep_n = gw_n;
    for (gw_n = 0; gw_n < 200; gw_n++) gw_write(music, gw_n, 1);
    int order[200];
    for (int i = 0; i < 200; i++) order[i] = i;
    for (int i = 1; i < 200; i++)
        for (int j = i; j > 0 && strcmp(gw_path[order[j - 1]], gw_path[order[j]]) > 0; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    sheet_write(order[2], "Early");
    chmod(gw_path[order[4]], 0);               /* (one that can't be read for now, early: no row) */
    /* (root reads it whatever its mode, and a FAT or exFAT card keeps no modes: on the H2 it
     * is read like the others, and the rescan reads only the 60 changed) */
    int locked = access(gw_path[order[4]], R_OK) != 0;
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) > 0);
    char q[700];
    snprintf(q, sizeof q, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%s::%%'", gw_path[order[2]]);
    CHECK(t_db_int(db, q) == 2);
    /* the sheet's second track a second later: its parts' paths new */
    snprintf(p, sizeof p, "%.*s.cue", (int)(strlen(gw_path[order[2]]) - 5), gw_path[order[2]]);
    FILE *f = fopen(p, "wb");
    if (f) {
        fprintf(f, "PERFORMER \"Alpha\"\nTITLE \"Sheet\"\nFILE \"%s\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Early\"\n"
                   "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:00:02\n",
                strrchr(gw_path[order[2]], '/') + 1);
        fclose(f);
    }
    struct timeval tv[2] = {{time(NULL) + 900000, 0}, {time(NULL) + 900000, 0}};
    utimes(p, tv);
    /* many changed after it */
    for (int k = 140; k < 200; k++) gw_write(music, order[k], 0);
    /* a careful run: the H2 went down during the last one (its mark on the card, empty) */
    library_set_trying_dir(notes);
    library_set_trying_keep(notes);
    char mark[400];
    snprintf(mark, sizeof mark, "%s/scan-reading-tags", notes);
    f = fopen(mark, "wb");
    if (f) fclose(f);
    mark_lib = lib;
    mark_round = -1;
    library_test_list_budget(10);              /* (the table of 200 songs 4 KB: about 45 files a round) */
    CHECK(library_scan(lib, music, mark_cb, mark) > 0);
    int rounds = library_scan_rounds(lib), reads = library_test_tags_reads();
    library_test_list_budget(0);
    library_set_trying_keep(NULL);
    library_set_trying_dir(NULL);
    chmod(gw_path[order[4]], 0644);
    printf("library: a rescan in %d rounds: %d files read\n", rounds, reads);
    CHECKF(rounds >= 2 && t_db_int(db, q) == 2, "a sheet's new times, in %d rounds: %d parts (2)", rounds, (int)t_db_int(db, q));
    /* (the 60 changed, the one not readable for now: once each) */
    CHECKF(reads == 60 + locked, "a rescan in %d rounds read %d files (%d)", rounds, reads, 60 + locked);
    CHECKF(mark_round >= 1, "a careful run in %d rounds: files noted on the card up to its round %d only", rounds,
           mark_round + 1);
    library_close(lib);
    gw_n = keep_n;
}

/* A round's listing that failed (a folder not listed: out of memory, EIO),
 * and a stop as a later round lists. Files the failed round missed came
 * before its cut: the rounds after it took them as done, and the scan kept
 * its listing as the library's ("nothing changed" to the next scan, those
 * songs missing until some other file changed). And a stop during a later
 * round's listing left the card's mark of a scan reading tags: the next
 * start took it for the H2 going down, and scanned carefully. */
static library_t *g_stop_lib;

static int stop_fatwalk(const char *dev, const char *mount, const char *rel,
                        int (*cb)(const char *, int64_t, int64_t, void *), void *ctx)
{
    if (fw_calls == 1) library_scan_cancel(g_stop_lib);   /* (the second listing) */
    return fake_fatwalk(dev, mount, rel, cb, ctx);
}

static void test_list_rounds_failed(const char *dir)
{
    char music[300], db[300], art[300], p[420], notes[300];
    snprintf(music, sizeof music, "%s/rfmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/failed-rounds.db", dir);
    snprintf(art, sizeof art, "%s/failed-art", dir);
    snprintf(notes, sizeof notes, "%s/failed-notes", dir);
    mkdir(notes, 0755);
    int keep_n = gw_n;
    for (gw_n = 0; gw_n < 200; gw_n++) gw_write(music, gw_n, 1);
    int order[200];
    for (int i = 0; i < 200; i++) order[i] = i;
    for (int i = 1; i < 200; i++)
        for (int j = i; j > 0 && strcmp(gw_path[order[j - 1]], gw_path[order[j]]) > 0; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 200);
    /* three new songs early in path order, sixty changed late */
    snprintf(p, sizeof p, "%s/A/0new", music);
    mkdir(p, 0755);
    for (int k = 0; k < 3; k++) {
        snprintf(p, sizeof p, "%s/A/0new/%02d New.flac", music, k);
        CHECK(write_flac_tags(p, "New", "Alpha", "", "New", "Rock", "", 2001, k + 1) == 0);
    }
    for (int k = 140; k < 200; k++) gw_write(music, order[k], 0);
    static const char new_q[] = "SELECT COUNT(*) FROM tracks WHERE path LIKE '%/0new/%'";
    library_test_list_budget(10);
    library_test_push_fail("/0new/", 1);       /* (round 1's listing misses them) */
    CHECK(library_scan(lib, music, NULL, NULL) > 0);
    int rounds = library_scan_rounds(lib);
    library_test_push_fail(NULL, 0);
    library_test_list_budget(0);
    CHECK(rounds >= 1);
    /* the next scan, its listing the same: reads them */
    CHECK(library_scan(lib, music, NULL, NULL) > 0);
    CHECKF(t_db_int(db, new_q) == 3, "a round's listing failed, in %d rounds: the next scan found %d of the 3 songs it missed",
           rounds, (int)t_db_int(db, new_q));
    /* stopped as a later round lists: no mark left on the card */
    for (int k = 140; k < 200; k++) gw_write(music, order[k], 0);
    library_set_trying_dir(notes);
    library_set_trying_keep(notes);
    g_stop_lib = lib;
    fw_calls = 0;
    library_set_fast_walk(lib, "fake", dir);
    library_test_fatwalk(stop_fatwalk);
    library_test_list_budget(10);
    CHECK(library_scan(lib, music, NULL, NULL) < 0);
    int stopped_rounds = library_scan_rounds(lib);
    library_test_list_budget(0);
    library_test_fatwalk(NULL);
    library_set_fast_walk(lib, NULL, NULL);
    char mark[400];
    snprintf(mark, sizeof mark, "%s/scan-reading-tags", notes);
    CHECKF(stopped_rounds == 1 && access(mark, F_OK) != 0,
           "stopped as round %d lists: the card's mark %s", stopped_rounds + 1, access(mark, F_OK) == 0 ? "left" : "gone");
    library_set_trying_keep(NULL);
    library_set_trying_dir(NULL);
    library_close(lib);
    gw_n = keep_n;
}

/* (the memory the system has, as the listing sees it: plenty, then short from the call `short_from` on, up to `short_to`) */
static int avail_calls, short_from, short_to;

static long fake_avail(void)
{
    ++avail_calls;
    return avail_calls >= short_from && avail_calls <= short_to ? 900 : 100000;
}

/* Covers beside every album (a few images each, long names): no names held,
 * a number a folder (the last round held all their names). They were held
 * in every round and counted in the budget: a round kept one song at a time,
 * each listing the whole card, or held the whole card again. And the slow walk the quick
 * listing gives way to is held to the budget as well. */
static void test_list_rounds_covers(const char *dir)
{
    char music[300], db[300], db2[300], art[300], p[700], cpath[600];
    snprintf(music, sizeof music, "%s/rcmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/covers-rounds.db", dir);
    snprintf(db2, sizeof db2, "%s/covers-once.db", dir);
    snprintf(art, sizeof art, "%s/covers-art", dir);
    size_t clen = 0;
    char *cover = test_cover(cpath, sizeof cpath, &clen);
    CHECK(cover != NULL);
    static const char *const pics[] = {"cover.jpg", "Scans/Back cover of the original pressing.jpg",
                                       "Scans/Disc label of the original pressing.jpg", "Scans/Inlay and booklet pages.jpg"};
    long images = 0;
    int songs = 0;
    for (int a = 0; a < 60; a++) {
        char adir[400];
        snprintf(adir, sizeof adir, "%s/Long Named Artist Of The Test Library %02d", music, a / 3);
        mkdir(adir, 0755);
        snprintf(adir + strlen(adir), sizeof adir - strlen(adir), "/A Rather Long Album Title Of The Test Library %02d (Remastered Edition)", a);
        mkdir(adir, 0755);
        snprintf(p, sizeof p, "%s/Scans", adir);
        mkdir(p, 0755);
        for (int t = 1; t <= 5; t++, songs++) {
            char title[64], album[64];
            snprintf(p, sizeof p, "%s/%02d - A Song Title Long Enough To Be Real %02d.flac", adir, t, a);
            snprintf(title, sizeof title, "Song %d of %d", t, a);
            snprintf(album, sizeof album, "Album %02d", a);
            CHECK(write_flac_tags(p, title, "Artist", "", album, "Rock", "", 2001, t) == 0);
        }
        for (int k = 0; k < 4; k++) {
            snprintf(p, sizeof p, "%s/%s", adir, pics[k]);
            FILE *f = fopen(p, "wb");
            if (f) { fwrite(cover, 1, clen, f); fclose(f); }
            images += (long)(32 + strlen(p) + 1);
        }
    }
    free(cover);
    library_test_bulk_min(10);
    const long kb = 24;                         /* (the music alone about 60 KB, the images about 46) */
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {                             /* new songs in every album, the quick listing missing an artist */
            for (int a = 0; a < 60; a++) {
                snprintf(p, sizeof p, "%s/Long Named Artist Of The Test Library %02d/A Rather Long Album Title Of The Test Library"
                         " %02d (Remastered Edition)/06 - A Bonus Song Added Later %02d.flac", music, a / 3, a, a);
                CHECK(write_flac_tags(p, "Bonus", "Artist", "", "Bonus", "Rock", "", 2001, 6) == 0);
                songs++;
            }
            fw_set("Library 00", NULL, NULL);  /* (missed: the slow walk instead, in every round) */
            library_test_fatwalk(fake_fatwalk);
        }
        library_t *lib = library_open(db, art), *once = library_open(db2, art);
        CHECK(lib && once);
        if (pass) library_set_fast_walk(lib, "fake", dir);
        /* (the rescan at half: its 60 new names fit 24 KB on the H2, 32-bit with a shorter path) */
        library_test_list_budget(pass ? kb / 2 : kb);
        prog_t g = {0};
        int n = library_scan(lib, music, prog_cb, &g);
        int rounds = library_scan_rounds(lib), held = library_scan_held(lib);
        long peak = library_scan_peak(lib);
        library_test_list_budget(0);
        if (pass) { library_set_fast_walk(lib, NULL, NULL); library_test_fatwalk(NULL); fw_set(NULL, NULL, NULL); }
        CHECK(library_scan(once, music, NULL, NULL) == n && n == songs);
        printf("library: %d songs with %ld bytes of images' names, held to %ld KB: %d rounds, %ld bytes held at most, %d names\n",
               songs, images, pass ? kb / 2 : kb, rounds, peak, held);
        /* (the songs in three quarters of a budget at least each round: about 110 bytes of name and 32 of entry each) */
        CHECKF(rounds >= 1 && rounds <= 6, "%s: %d rounds", pass ? "a rescan, the slow walk" : "a first scan", rounds);
        CHECKF(!pass || held < 60, "a rescan through the slow walk: %d names held of the 60 new (the budget kept)", held);
        /* (the budget, and the table beside it; the images not by name, 16 bytes
         * a folder: the last round held all their names, 7 MB on a card whose
         * rips keep their scans) */
        CHECKF(peak <= kb * 1024 + songs * 21 + 60 * 16 * 2 + 1024 && peak < images,
               "%s: %ld bytes held (the images' names %ld)", pass ? "a rescan" : "a first scan", peak, images);
        CHECKF(!g.over && !g.back && g.total == (pass ? 60 : songs), "the songs' count %d of %d (%d times past it, %d back)",
               g.last, g.total, g.over, g.back);
        rounds_same(db, db2, pass ? "covers, a rescan through the slow walk" : "covers, a first scan");
        library_close(lib);
        library_close(once);
    }
    /* The system short of memory as it lists (on the H2 its code's pages
     * read again from the card, with the screen still, long before the
     * kernel kills anything): held to half what it holds from there on, in
     * rounds. With memory to spare: all at once. */
    /* (0: memory to spare; 1: short from the first look on; 2: short at the first
     * five looks, then to spare again: the budget comes back) */
    long peaks[3] = {0};
    int nrounds[3] = {0};
    for (int low = 0; low < 3; low++) {
        char db3[300];
        snprintf(db3, sizeof db3, "%s/covers-short-%d.db", dir, low);
        library_test_list_budget(256);          /* (no rounds by the budget: all of it is about 110 KB) */
        avail_calls = 0;
        short_from = low ? 1 : 1000000;
        short_to = low == 2 ? 5 : 1000000;
        library_test_mem_available(fake_avail);
        library_t *lib = library_open(db3, art);
        CHECK(lib && library_scan(lib, music, NULL, NULL) == songs);
        nrounds[low] = library_scan_rounds(lib);
        peaks[low] = library_scan_peak(lib);
        library_close(lib);
        library_test_mem_available(NULL);
        library_test_list_budget(0);
        printf("library: memory %s while listing: %d rounds, %ld bytes held at most, %d looks\n",
               low == 0 ? "to spare" : low == 1 ? "short" : "short, then back", nrounds[low], peaks[low], avail_calls);
        rounds_same(db3, db2, low == 0 ? "memory to spare" : low == 1 ? "memory short" : "memory short, then back");
    }
    CHECKF(nrounds[0] == 0, "memory to spare: %d rounds", nrounds[0]);
    CHECKF(nrounds[1] >= 2 && peaks[1] < peaks[0], "memory short: %d rounds, %ld bytes held (%ld with memory to spare)",
           nrounds[1], peaks[1], peaks[0]);
    /* (6 here; 9 when the budget stayed down at 8 KB) */
    CHECKF(nrounds[2] >= 1 && nrounds[2] <= 7, "memory short, then back: %d rounds (%d when short throughout)",
           nrounds[2], nrounds[1]);
    /* A first scan's songs grouped as they're added (its indexes set aside)
     * when all of them are many, however few its first round holds */
    {
        char db4[300];
        snprintf(db4, sizeof db4, "%s/covers-bulk.db", dir);
        library_test_bulk_min(100);
        library_test_list_budget(12);           /* (about 50 songs a round) */
        library_t *lib = library_open(db4, art);
        CHECK(lib && library_scan(lib, music, NULL, NULL) == songs);
        CHECKF(library_scan_rounds(lib) >= 2 && library_scan_groups(lib) == 3,
               "a first scan in %d rounds: its groups made %d (3: as its songs were added)", library_scan_rounds(lib),
               library_scan_groups(lib));
        library_close(lib);
        library_test_list_budget(0);
        rounds_same(db4, db2, "a first scan grouped as added, in rounds");
    }
    library_test_bulk_min(0);
}

/* ---- a file the player dies on ----
 * The note of what was being read, left in RAM by a run that died: once, the
 * file is tried again; twice running, it's set aside as unreadable and the
 * scan carries on with the rest. */
static void trying_write(const char *dir, const char *what, const char *text)
{
    char p[400];
    snprintf(p, sizeof p, "%s/fathom-trying-%s", dir, what);
    FILE *f = fopen(p, "wb");
    if (f) { fwrite(text, 1, strlen(text) + 1, f); fclose(f); }
}

static void test_died_on(const char *dir)
{
    char music[300], db[300], art[300], notes[300], bad[400], p[400];
    snprintf(music, sizeof music, "%s/dmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/died.db", dir);
    snprintf(art, sizeof art, "%s/died-art", dir);
    snprintf(notes, sizeof notes, "%s/notes", dir);
    mkdir(notes, 0755);
    make_album(music, "Died", 6);
    snprintf(bad, sizeof bad, "%s/Died/003.flac", music);
    library_set_trying_dir(notes);
    library_t *lib = library_open(db, art);
    /* once: tried again, and (it reads fine) it's in */
    trying_write(notes, "tags", bad);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 6);
    snprintf(p, sizeof p, "%s/fathom-trying-tags", notes);
    CHECK(access(p, F_OK) != 0);                                 /* (a finished scan leaves no note) */
    snprintf(p, sizeof p, "%s/fathom-trying-tags.1", notes);
    CHECK(access(p, F_OK) == 0);                                 /* (remembered) */
    library_close(lib);
    /* twice running, on a new library: set aside, the others in */
    char db2[300];
    snprintf(db2, sizeof db2, "%s/died2.db", dir);
    trying_write(notes, "tags", bad);
    lib = library_open(db2, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 5);
    CHECK(t_db_int(db2, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%Died/003.flac'") == 0);
    CHECK(t_db_int(db2, "SELECT COUNT(*) FROM cues WHERE path LIKE '%Died/003.flac' AND kind=3") == 1);
    CHECK(access(p, F_OK) != 0);
    /* ...and stays so while it's the same file, without being read again */
    CHECK(library_scan(lib, music, NULL, NULL) == 5 && library_scan_changes(lib) == 0);
    /* another file's death in between starts the count again */
    char other[400];
    snprintf(other, sizeof other, "%s/Died/005.flac", music);
    make_album(music, "Died More", 2);
    trying_write(notes, "tags", other);
    CHECK(library_scan(lib, music, NULL, NULL) == 7);            /* (once: nothing set aside) */
    library_close(lib);
    library_set_trying_dir(NULL);
}

/* ---- two files the player dies on, side by side ----
 * The first, set aside, is written down before anything else is read (the
 * player dying on the second would otherwise have it forgotten, and the two
 * tried in turn for ever: a user's MP3 album, 0.17.0); and the second, in the
 * folder of one already set aside, goes at its first death. */
typedef struct { const char *db; const char *sql; int seen, calls; } at_start_t;

static void at_start(int done, int total, const char *path, void *ctx)
{
    (void)total;
    at_start_t *a = ctx;
    if (path && (!strcmp(path, "looking") || !strcmp(path, "checking") || !strcmp(path, "sorting") || !strcmp(path, "working"))) return;
    if (done == 1 && !a->calls++) a->seen = t_db_int(a->db, a->sql);   /* (before the first file is read) */
}

static void test_died_side_by_side(const char *dir)
{
    char music[300], db[300], art[300], notes[300], a[400], b[400], c[400], p[400];
    snprintf(music, sizeof music, "%s/smusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/side.db", dir);
    snprintf(art, sizeof art, "%s/side-art", dir);
    snprintf(notes, sizeof notes, "%s/side-notes", dir);
    mkdir(notes, 0755);
    make_album(music, "Bad Album", 4);
    make_album(music, "Fine Album", 3);
    snprintf(a, sizeof a, "%s/Bad Album/002.flac", music);
    snprintf(b, sizeof b, "%s/Bad Album/005.flac", music);
    snprintf(c, sizeof c, "%s/Fine Album/004.flac", music);
    library_set_trying_dir(notes);
    library_t *lib = library_open(db, art);
    /* A, twice running: set aside, and in the library before the scan reads a file */
    trying_write(notes, "tags", a);
    trying_write(notes, "tags.1", a);
    at_start_t st = {db, "SELECT COUNT(*) FROM cues WHERE kind=3 AND sheet='stopped' AND path LIKE '%Bad Album/002.flac'", 0, 0};
    CHECK(lib && library_scan(lib, music, at_start, &st) == 6);
    CHECK(st.calls == 1 && st.seen == 1);
    /* B, new beside it, once: no second chance */
    if (write_flac(b, "Bad 5", "Some Artist", "Bad Album", 5)) exit(1);
    trying_write(notes, "tags", b);
    CHECK(library_scan(lib, music, NULL, NULL) == 6);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=3 AND sheet='stopped'") == 2);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%Bad Album/00_.flac'") == 3);
    /* a new file in another folder, once: tried again as ever (and it reads) */
    if (write_flac(c, "Fine 4", "Some Artist", "Fine Album", 4)) exit(1);
    trying_write(notes, "tags", c);
    CHECK(library_scan(lib, music, NULL, NULL) == 7);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=3") == 2);
    /* one named by a note but in the library as it is (the player stopped on
     * something else, after it): never set aside, here beside two that are */
    snprintf(p, sizeof p, "%s/Bad Album/001.flac", music);
    trying_write(notes, "tags", p);
    snprintf(p, sizeof p, "%s/Fine Album/005.flac", music);
    if (write_flac(p, "Fine 5", "Some Artist", "Fine Album", 5)) exit(1);
    CHECK(library_scan(lib, music, NULL, NULL) == 8);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=3") == 2);
    /* and both stay aside at later scans, unread, with nothing written */
    CHECK(library_scan(lib, music, NULL, NULL) == 8 && library_scan_changes(lib) == 0);
    /* a file that simply can't be read isn't one the player stopped on */
    snprintf(p, sizeof p, "%s/Fine Album/junk.flac", music);
    FILE *f = fopen(p, "wb");
    if (f) { fputs("not a flac at all", f); fclose(f); }
    CHECK(library_scan(lib, music, NULL, NULL) == 8);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=3 AND sheet IS NULL") == 1);
    CHECK(library_unread_count(lib) == 3);
    char got[400] = "";
    CHECK(library_unread(lib, 0, got, sizeof got) == 0 && !strcmp(got, a));
    CHECK(library_unread(lib, 1, got, sizeof got) == 0 && !strcmp(got, b));
    CHECK(library_unread(lib, 2, got, sizeof got) == 0 && !strcmp(got, p));
    CHECK(library_unread(lib, 3, got, sizeof got) != 0);
    library_close(lib);
    library_set_trying_dir(NULL);
}

/* ---- files that couldn't be read, tried again when a scan is asked to ----
 * A file left out stays out while it's the same file (its date and size):
 * an ordinary scan doesn't read it again. A scan asked to (Rescan) does: one
 * that reads now comes in. One a reader stopped on is tried again only when
 * a helper does the reading (not here: tests/test_reader.c). */
/* `from`'s bytes as `path`, dated `when` (a file replaced by one of the same size and date) */
static void same_size_file(const char *path, const char *from, time_t when)
{
    FILE *in = fopen(from, "rb"), *out = fopen(path, "wb");
    char b[65536];
    size_t n = in ? fread(b, 1, sizeof b, in) : 0;
    if (in) fclose(in);
    if (out) { fwrite(b, 1, n, out); fclose(out); }
    struct timeval tv[2] = {{when, 0}, {when, 0}};
    utimes(path, tv);
}

static void test_retry_unread(const char *dir)
{
    char music[300], db[300], art[300], good[400], later[400], stopped[400];
    snprintf(music, sizeof music, "%s/tmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/retry.db", dir);
    snprintf(art, sizeof art, "%s/retry-art", dir);
    make_album(music, "Retry", 3);
    snprintf(good, sizeof good, "%s/good.flac.tmp", dir);
    if (write_flac(good, "Late One", "Some Artist", "Retry", 9)) exit(1);
    snprintf(later, sizeof later, "%s/Retry/later.flac", music);
    snprintf(stopped, sizeof stopped, "%s/Retry/stopped.flac", music);
    const time_t when = 1700000000;
    struct stat sb;
    stat(good, &sb);
    char junk[65536];
    memset(junk, 'j', sizeof junk);
    for (int k = 0; k < 2; k++) {                                /* two files of junk, the good one's size */
        FILE *f = fopen(k ? stopped : later, "wb");
        if (f) { fwrite(junk, 1, (size_t)sb.st_size < sizeof junk ? (size_t)sb.st_size : sizeof junk, f); fclose(f); }
        struct timeval tv[2] = {{when, 0}, {when, 0}};
        utimes(k ? stopped : later, tv);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    CHECK(library_unread_count(lib) == 2);
    /* one of them as a file a reader stopped on */
    CHECK(t_db_exec(db, "UPDATE cues SET sheet='stopped' WHERE path LIKE '%stopped.flac'") == SQLITE_OK);
    /* both now good files, of the same date and size: an ordinary scan leaves them out still */
    same_size_file(later, good, when);
    same_size_file(stopped, good, when);
    CHECK(library_scan(lib, music, NULL, NULL) == 3 && library_scan_changes(lib) == 0);
    CHECK(library_unread_count(lib) == 2);
    /* asked to try again: the damaged one is read and comes in; the one a reader
     * stopped on stays out (no helper here to take its place) */
    library_scan_retry_unread(lib, 1);
    CHECK(library_scan(lib, music, NULL, NULL) == 4);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%Retry/later.flac' AND title='Late One'") == 1);
    CHECK(library_unread_count(lib) == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=3 AND sheet='stopped' AND path LIKE '%stopped.flac'") == 1);
    /* asked of that one scan only: the next is an ordinary one, and writes nothing */
    CHECK(library_scan(lib, music, NULL, NULL) == 4 && library_scan_changes(lib) == 0);
    /* and with nothing to try again, a scan asked to is as quick as any (nothing changed) */
    CHECK(t_db_exec(db, "DELETE FROM cues WHERE kind=3") == SQLITE_OK);
    unlink(stopped);
    CHECK(library_scan(lib, music, NULL, NULL) == 4);
    library_scan_retry_unread(lib, 1);
    CHECK(library_scan(lib, music, NULL, NULL) == 4 && library_scan_changes(lib) == 0);
    library_close(lib);
    unlink(good);
}

/* ---- a scan says how far it has got at every step ----
 * While it lists the folder: the songs found, going up to all of them. While
 * it sorts albums and artists: the songs gone through, of all of them, and
 * for the rest of that step a number that only goes up. (Sent a few times a
 * second; at every chance here.) */
typedef struct { int looking, look_last, look_down, look_max, sorting, sort_last, sort_total, sort_bad, working, work_last, work_down, order_bad, phase, mixed; } told_t;

static void told(int done, int total, const char *path, void *ctx)
{
    told_t *t = ctx;
    if (!path) return;
    if (!strcmp(path, "looking")) {
        t->looking++;
        if (done < t->look_last) t->look_down = 1;
        t->look_last = done;
        if (done > t->look_max) t->look_max = done;
        if (t->phase > 0) t->order_bad = 1;                      /* (before any song is read) */
    } else if (!strcmp(path, "sorting")) {
        t->sorting++;
        if (done < t->sort_last || done > total) t->sort_bad = 1;
        t->sort_last = done;
        t->sort_total = total;
        if (t->phase < 1) t->order_bad = 1;                      /* (after the songs) */
    } else if (!strcmp(path, "working")) {
        t->working++;
        if (t->sorting && t->sort_last < t->sort_total) t->mixed = 1;   /* (in the middle of the songs' count: the two took turns) */
        if (done <= t->work_last) t->work_down = 1;
        t->work_last = done;
    } else if (strcmp(path, "checking") && strcmp(path, "albums") && strcmp(path, "indexes") && strcmp(path, "done") && total > 0) {
        t->phase = 1;                                            /* a song being read */
    }
}

static void test_progress_told(const char *dir)
{
    char music[300], db[300], art[300], name[32];
    snprintf(music, sizeof music, "%s/pmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/told.db", dir);
    snprintf(art, sizeof art, "%s/told-art", dir);
    for (int a = 0; a < 4; a++) {
        snprintf(name, sizeof name, "Told %d", a);
        make_album(music, name, 10);
    }
    library_test_progress_every(0);
    library_t *lib = library_open(db, art);
    told_t t = {0};
    CHECK(lib && library_scan(lib, music, told, &t) == 40);
    CHECK(t.looking >= 40 && t.look_last == 40 && !t.look_down);
    CHECK(t.sorting >= 1 && t.sort_total == 40 && t.sort_last == 40 && !t.sort_bad);
    CHECK(!t.work_down && !t.order_bad && !t.mixed);
    /* nothing new: the folder is listed again (and says so), no step after it */
    told_t u = {0};
    CHECK(library_scan(lib, music, told, &u) == 40 && library_scan_changes(lib) == 0);
    CHECK(u.looking >= 40 && u.sorting == 0 && u.working == 0);
    /* the quick listing misses an album (a FAT read wrong): the folder is
     * walked instead, and its count starts again from nothing (it went on
     * from the first listing's: 70 songs found of 40) */
    fw_set("Told 2", NULL, NULL);
    library_test_fatwalk(fake_fatwalk);
    library_set_fast_walk(lib, "fake", dir);
    told_t w = {0};
    CHECK(library_scan(lib, music, told, &w) == 40 && !library_scan_quick(lib) && library_scan_changes(lib) == 0);
    CHECKF(w.look_max <= 40 && w.look_last == 40, "the listing said %d found at most (%d at the end) of 40", w.look_max, w.look_last);
    library_set_fast_walk(lib, NULL, NULL);
    library_test_fatwalk(NULL);
    fw_set(NULL, NULL, NULL);
    library_close(lib);
    library_test_progress_every(0.25);
}

/* ---- a file the H2 itself goes down on (a reset: the RAM's notes lost) ----
 * A run leaves an empty mark on the card while it reads; one found at the
 * next start makes that run note each item in it; and what such a run's mark
 * names is tried once more, then set aside. */
typedef struct { const char *mark; long size_at_25; int exists_at_25; } mark_look_t;

static void mark_look(int done, int total, const char *path, void *ctx)
{
    (void)total;
    mark_look_t *m = ctx;
    struct stat sb;
    if (path && (!strcmp(path, "looking") || !strcmp(path, "checking") || !strcmp(path, "sorting") || !strcmp(path, "working"))) return;
    if (done != 26) return;                                      /* (25 files read) */
    m->exists_at_25 = stat(m->mark, &sb) == 0;
    m->size_at_25 = m->exists_at_25 ? (long)sb.st_size : -1;
}

static void test_reset_on(const char *dir)
{
    char music[300], db[300], art[300], keep[300], mark[400], once[400], bad[400];
    snprintf(music, sizeof music, "%s/rmusic", dir);
    mkdir(music, 0755);
    snprintf(art, sizeof art, "%s/reset-art", dir);
    snprintf(keep, sizeof keep, "%s/reset-keep", dir);
    mkdir(keep, 0755);
    snprintf(mark, sizeof mark, "%s/scan-reading-tags", keep);
    snprintf(once, sizeof once, "%s/scan-reading-tags.1", keep);
    make_album(music, "Reset", 30);
    snprintf(bad, sizeof bad, "%s/Reset/007.flac", music);
    library_set_trying_keep(keep);
    /* an ordinary run: an empty mark while it reads, none after */
    snprintf(db, sizeof db, "%s/reset1.db", dir);
    library_t *lib = library_open(db, art);
    mark_look_t m = {mark, -1, 0};
    CHECK(lib && library_scan(lib, music, mark_look, &m) == 30);
    CHECK(m.exists_at_25 && m.size_at_25 == 0);
    CHECK(access(mark, F_OK) != 0);
    /* a scan that reads nothing leaves no mark at all */
    m = (mark_look_t){mark, -1, 0};
    CHECK(library_scan(lib, music, mark_look, &m) == 30 && !m.exists_at_25);
    library_close(lib);
    /* a mark left by a run the H2 went down in: this run names each file in it */
    snprintf(db, sizeof db, "%s/reset2.db", dir);
    trying_write(keep, "nothing", "");                           /* (some other file there: no matter) */
    FILE *f = fopen(mark, "wb");
    if (f) fclose(f);
    lib = library_open(db, art);
    m = (mark_look_t){mark, -1, 0};
    CHECK(lib && library_scan(lib, music, mark_look, &m) == 30);
    CHECK(m.exists_at_25 && m.size_at_25 > 10);
    CHECK(access(mark, F_OK) != 0 && access(once, F_OK) != 0);
    library_close(lib);
    /* such a run's mark names a file: once more (it reads: in), and the "once" goes with the run */
    snprintf(db, sizeof db, "%s/reset3.db", dir);
    f = fopen(mark, "wb");
    if (f) { fwrite(bad, 1, strlen(bad) + 1, f); fclose(f); }
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 30);
    CHECK(access(mark, F_OK) != 0 && access(once, F_OK) != 0);
    library_close(lib);
    /* twice running: set aside */
    snprintf(db, sizeof db, "%s/reset4.db", dir);
    f = fopen(mark, "wb");
    if (f) { fwrite(bad, 1, strlen(bad) + 1, f); fclose(f); }
    f = fopen(once, "wb");
    if (f) { fwrite(bad, 1, strlen(bad) + 1, f); fclose(f); }
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 29);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=3 AND sheet='stopped' AND path LIKE '%Reset/007.flac'") == 1);
    CHECK(access(mark, F_OK) != 0 && access(once, F_OK) != 0);
    library_close(lib);
    /* the player died (its note in RAM) with a careful run's mark on the card:
     * the RAM's note is the one believed, and the run isn't careful */
    char notes[300];
    snprintf(notes, sizeof notes, "%s/reset-notes", dir);
    mkdir(notes, 0755);
    library_set_trying_dir(notes);
    snprintf(db, sizeof db, "%s/reset5.db", dir);
    trying_write(notes, "tags", bad);
    f = fopen(mark, "wb");
    if (f) { fputs("/somewhere/else.flac", f); fclose(f); }
    lib = library_open(db, art);
    m = (mark_look_t){mark, -1, 0};
    CHECK(lib && library_scan(lib, music, mark_look, &m) == 30);
    CHECK(m.exists_at_25 && m.size_at_25 == 0);
    CHECK(access(mark, F_OK) != 0);
    library_close(lib);
    library_set_trying_dir(NULL);
    library_set_trying_keep(NULL);
}

/* ---- after a stop that wasn't clean: the library checked; a damaged one's
 * play counts brought over to the one rebuilt ---- */
static void test_check_and_import(const char *dir)
{
    char music[300], db[300], db2[300], art[300], hurt[300];
    snprintf(music, sizeof music, "%s/cmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/check.db", dir);
    snprintf(db2, sizeof db2, "%s/check-new.db", dir);
    snprintf(hurt, sizeof hurt, "%s/check-hurt.db", dir);
    snprintf(art, sizeof art, "%s/check-art", dir);
    for (int a = 0; a < 12; a++) {
        char name[32];
        snprintf(name, sizeof name, "Check %02d", a);
        make_album(music, name, 20);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 240 && library_check(lib) == 0);
    {   /* a check that couldn't be made (no memory for it at that moment) says
         * nothing about the file: not "damaged", which sets the library aside
         * and reads the whole card again at the next start */
        library_test_check_fails(SQLITE_NOMEM);
        CHECK(lib && library_check(lib) == 0);
        library_test_check_fails(SQLITE_CORRUPT);                /* (the file's own word that it is damaged: that is) */
        CHECK(lib && library_check(lib) == -1);
        CHECK(lib && library_check(lib) == 0);                   /* (and the real check again) */
    }
    library_close(lib);                                          /* (its log emptied into the file) */
    CHECK(t_db_exec(db, "UPDATE tracks SET play_count=7, last_played=1700000000, favourite=1 WHERE path LIKE '%Check 03/005.flac';"
                      "UPDATE tracks SET skip_count=2, resume_ms=61000 WHERE path LIKE '%Check 07/001.flac';"
                      "INSERT INTO plays(track_id, at) SELECT id, 1700000000 FROM tracks WHERE path LIKE '%Check 03/005.flac'") == SQLITE_OK);
    /* a new library of the same music: what was played comes over by path */
    lib = library_open(db2, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 240);
    CHECK(library_import_counts(lib, db) == 2);
    CHECK(t_db_int(db2, "SELECT play_count*1000 + favourite FROM tracks WHERE path LIKE '%Check 03/005.flac'") == 7001);
    CHECK(t_db_int(db2, "SELECT skip_count*100000 + resume_ms FROM tracks WHERE path LIKE '%Check 07/001.flac'") == 261000);
    CHECK(t_db_int(db2, "SELECT COUNT(*) FROM plays p JOIN tracks t ON t.id=p.track_id WHERE t.path LIKE '%Check 03/005.flac'") == 1);
    CHECK(t_db_int(db2, "SELECT COUNT(*) FROM tracks WHERE play_count>0 OR skip_count>0 OR favourite=1") == 2);
    CHECK(library_import_counts(lib, "/no/such/file.db") <= 0);  /* (nothing to bring: no harm) */
    library_close(lib);
    /* a file with a stretch of it overwritten (a card's bad write): found damaged */
    FILE *in = fopen(db, "rb"), *out = fopen(hurt, "wb");
    char blk[4096];
    size_t k;
    long at = 0;
    CHECK(in && out);
    while (in && out && (k = fread(blk, 1, sizeof blk, in)) > 0) {
        if (at >= 8 * 4096 && at < 20 * 4096) memset(blk, 0x5a, k);
        fwrite(blk, 1, k, out);
        at += (long)k;
    }
    if (in) fclose(in);
    if (out) fclose(out);
    CHECK(at > 24 * 4096);
    lib = library_open(hurt, art);
    CHECK(!lib || library_check(lib) != 0);
    if (lib) library_close(lib);
    /* one page of its songs lost (the page holding a song from the middle):
     * the plays of the songs on the other pages still come over */
    char one[300], db4[300];
    snprintf(one, sizeof one, "%s/check-one.db", dir);
    snprintf(db4, sizeof db4, "%s/check-new2.db", dir);
    CHECK(t_db_exec(db, "UPDATE tracks SET play_count=3") == SQLITE_OK);
    in = fopen(db, "rb");
    out = fopen(one, "wb");
    int hit = 0;
    CHECK(in && out);
    while (in && out && (k = fread(blk, 1, sizeof blk, in)) > 0) {
        int has = 0;
        for (size_t i = 0; k == sizeof blk && i + 17 <= k; i++) has |= !memcmp(blk + i, "Check 05/010.flac", 17);
        if (has && blk[0] == 0x0d && !hit) { memset(blk, 0x5a, k); hit = 1; }   /* (a leaf of a table) */
        fwrite(blk, 1, k, out);
    }
    if (in) fclose(in);
    if (out) fclose(out);
    CHECK(hit);
    lib = library_open(db4, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 240);
    int got = library_import_counts(lib, one);
    printf("check: plays brought over from a file with a page lost: %d of 240\n", got);
    CHECK(got >= 100 && got < 240);
    CHECK(t_db_int(db4, "SELECT COUNT(*) FROM tracks WHERE play_count=3") == got);
    library_close(lib);
    /* A library set aside: its plays are owed until a scan of the new one has
     * finished, across restarts. The first scan cut short, the player started
     * again: still owed, brought over once the music is all read, once. */
    char db5[300], bad5[320], mark5[320], bad2[320];
    snprintf(db5, sizeof db5, "%s/check-owed.db", dir);
    snprintf(bad5, sizeof bad5, "%s.bad", db5);
    snprintf(mark5, sizeof mark5, "%s.bad.owed", db5);
    snprintf(bad2, sizeof bad2, "%s.bad2", db5);
    lib = library_open(db5, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 240);
    library_close(lib);
    CHECK(t_db_exec(db5, "UPDATE tracks SET play_count=4, favourite=1 WHERE path LIKE '%Check 03/%'") == SQLITE_OK);
    {   /* (a file that is no database at all: damaged; one that is, or isn't there: not known to be) */
        char junk[300];
        snprintf(junk, sizeof junk, "%s/check-junk.db", dir);
        FILE *j = fopen(junk, "wb");
        if (j) { for (int i = 0; i < 4096; i++) fputc(0x5a, j); fclose(j); }
        CHECK(!library_file_damaged(db5) && library_file_damaged(junk) && !library_file_damaged("/no/such/file.db"));
        CHECK(library_file_damaged(hurt));                       /* (a database still, a stretch of it overwritten) */
    }
    library_set_aside(db5);
    CHECK(access(db5, F_OK) != 0 && access(bad5, F_OK) == 0 && access(mark5, F_OK) == 0);
    scan_job_t cut = {.lib = library_open(db5, art), .music = music, .cancel_after = 2};
    CHECK(cut.lib != NULL);
    job_run(&cut);
    CHECK(cut.result == -1 && library_import_owed(cut.lib) == 0 && access(mark5, F_OK) == 0);   /* (not all read: not yet) */
    library_close(cut.lib);
    lib = library_open(db5, art);                                /* (the next start) */
    CHECK(lib && library_import_owed(lib) == 0 && access(mark5, F_OK) == 0);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 240);
    CHECK(t_db_exec(db5, "UPDATE tracks SET play_count=1 WHERE path LIKE '%Check 03/001.flac'") == SQLITE_OK);   /* (played meanwhile) */
    CHECK(lib && library_import_owed(lib) == 20 && access(mark5, F_OK) != 0);
    CHECK(t_db_int(db5, "SELECT COUNT(*) FROM tracks WHERE play_count=4 AND favourite=1") == 19);
    CHECK(t_db_int(db5, "SELECT play_count FROM tracks WHERE path LIKE '%Check 03/001.flac'") == 5);
    CHECK(lib && library_import_owed(lib) == 0);                 /* (once) */
    CHECK(t_db_int(db5, "SELECT SUM(play_count) FROM tracks") == 19 * 4 + 5);
    {   /* the power cut between the commit and the mark's removal: still once */
        FILE *m = fopen(mark5, "wb");
        if (m) fclose(m);
        CHECK(m && library_import_owed(lib) == 0 && access(mark5, F_OK) != 0);
        CHECK(t_db_int(db5, "SELECT SUM(play_count) FROM tracks") == 19 * 4 + 5);
    }
    library_close(lib);
    /* set aside again while the first is still owed: the first is kept */
    library_set_aside(db5);                                      /* (not owed any more: this one becomes .bad) */
    CHECK(access(mark5, F_OK) == 0 && access(bad2, F_OK) != 0);
    lib = library_open(db5, art);
    library_close(lib);
    int64_t first = t_db_int(bad5, "SELECT SUM(play_count) FROM tracks");
    library_set_aside(db5);
    CHECK(access(bad2, F_OK) == 0 && t_db_int(bad5, "SELECT SUM(play_count) FROM tracks") == first && first == 19 * 4 + 5);
}

/* ---- a playlist whose file can't be read just now stays ----
 * As it was, under its number, until it reads again. (It went with the
 * playlists that are gone, and came back at the next scan as a new one.) */
static void test_playlist_unread(const char *dir)
{
    char music[300], db[300], art[300], list[400];
    snprintf(music, sizeof music, "%s/pumusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/pu.db", dir);
    snprintf(art, sizeof art, "%s/pu-art", dir);
    make_album(music, "One", 3);
    snprintf(list, sizeof list, "%s/mine.m3u8", music);
    FILE *f = fopen(list, "wb");
    if (f) { fputs("One/001.flac\nOne/003.flac\n", f); fclose(f); }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    int64_t id = t_db_int(db, "SELECT id FROM playlists WHERE name='mine'");
    CHECK(id > 0 && t_db_int(db, "SELECT COUNT(*) FROM playlist_items") == 2);
    if (geteuid() != 0) {                                        /* (root reads a file whatever its mode) */
        struct timeval tv[2] = {{1700000300, 0}, {1700000300, 0}};
        utimes(list, tv);
        chmod(list, 0);
        CHECK(library_scan(lib, music, NULL, NULL) == 3);
        CHECK(t_db_int(db, "SELECT id FROM playlists WHERE name='mine'") == id);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM playlist_items") == 2);
        chmod(list, 0644);
        CHECK(library_scan(lib, music, NULL, NULL) == 3);
        CHECK(t_db_int(db, "SELECT id FROM playlists WHERE name='mine'") == id);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM playlist_items") == 2);
    }
    library_close(lib);
}

/* ---- the folders' counts at a connection's second full rebuild ----
 * Written again each time: the first rebuild left its work table behind (a
 * statement of its own still open when it was dropped), the second couldn't
 * make it and stopped before the counts. */
static void test_folder_counts_again(const char *dir)
{
    char music[300], db[300], art[300];
    snprintf(music, sizeof music, "%s/fcmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/fc.db", dir);
    snprintf(art, sizeof art, "%s/fc-art", dir);
    make_album(music, "One", 4);
    make_album(music, "Two", 2);                     /* (two folders: with one, it is the tree's top itself) */
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 6);
    library_test_rebuild_groups(lib);
    CHECK(t_db_int(db, "SELECT ntracks FROM folders WHERE name='One'") == 4);
    make_album(music, "Three", 3);
    CHECK(library_scan(lib, music, NULL, NULL) == 9);
    CHECK(t_db_exec(db, "UPDATE folders SET ntracks=99") == SQLITE_OK);   /* (whatever they were: to be written) */
    library_test_rebuild_groups(lib);
    CHECK(t_db_int(db, "SELECT ntracks FROM folders WHERE name='One'") == 4);
    CHECK(t_db_int(db, "SELECT ntracks FROM folders WHERE name='Three'") == 3);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM folders WHERE ntracks=99") == 0);
    library_close(lib);
}

/* ---- what can't be read or looked up for a moment is not gone ----
 * An album in one file, split by its sheet, with plays. Its file changed and
 * can't be read just now; its sheet changed and can't be read just now; a
 * lookup in the library failing during a scan: each time the tracks stay, with
 * their plays, and are read again when they can be. (Each of the three dropped
 * them: the next scan made them again as new songs, or left the file as one
 * long track.) */
static void test_unread_is_not_gone(const char *dir)
{
    char music[300], db[300], art[300], whole[400], sheet[400], other[400];
    snprintf(music, sizeof music, "%s/umusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/unread.db", dir);
    snprintf(art, sizeof art, "%s/unread-art", dir);
    make_album(music, "Plain", 3);
    snprintf(other, sizeof other, "%s/Plain/001.flac", music);
    snprintf(whole, sizeof whole, "%s/Plain/whole.flac", music);
    CHECK(write_flac(whole, "Whole", "Alpha", "Sheet", 1) == 0);
    snprintf(sheet, sizeof sheet, "%s/Plain/whole.cue", music);
    FILE *f = fopen(sheet, "wb");
    if (f) {
        fputs("PERFORMER \"Alpha\"\nTITLE \"Sheet\"\nFILE \"whole.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"First\"\n"
              "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:00:01\n", f);
        fclose(f);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 5);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0") == 2);
    CHECK(t_db_exec(db, "UPDATE tracks SET play_count=5, favourite=1 WHERE cue<>0") == SQLITE_OK);
    const char *kept = "SELECT COUNT(*) FROM tracks WHERE cue<>0 AND play_count=5 AND favourite=1";
    int64_t ids = t_db_int(db, "SELECT SUM(id) FROM tracks WHERE cue<>0");
    if (geteuid() != 0) {                                        /* (root reads a file whatever its mode) */
        struct timeval tv[2] = {{1700000100, 0}, {1700000100, 0}};
        /* the music file: changed, and not to be read */
        utimes(whole, tv);
        chmod(whole, 0);
        CHECK(library_scan(lib, music, NULL, NULL) == 5);
        CHECK(t_db_int(db, kept) == 2 && t_db_int(db, "SELECT SUM(id) FROM tracks WHERE cue<>0") == ids);
        chmod(whole, 0644);
        CHECK(library_scan(lib, music, NULL, NULL) == 5);
        CHECK(t_db_int(db, kept) == 2 && t_db_int(db, "SELECT SUM(id) FROM tracks WHERE cue<>0") == ids);
        /* the sheet: changed, and not to be read */
        utimes(sheet, tv);
        chmod(sheet, 0);
        CHECK(library_scan(lib, music, NULL, NULL) == 5);
        CHECK(t_db_int(db, kept) == 2 && t_db_int(db, "SELECT SUM(id) FROM tracks WHERE cue<>0") == ids);
        CHECK(t_db_int(db, "SELECT mtime FROM cues WHERE kind=0") != 1700000100);   /* (not written down as read) */
        chmod(sheet, 0644);
        CHECK(library_scan(lib, music, NULL, NULL) == 5);
        CHECK(t_db_int(db, kept) == 2 && t_db_int(db, "SELECT SUM(id) FROM tracks WHERE cue<>0") == ids);
        CHECK(t_db_int(db, "SELECT mtime FROM cues WHERE kind=0") == 1700000100);
    }
    {   /* every lookup of a scan failing (a song changed, so there is one to run) */
        struct timeval tv[2] = {{1700000200, 0}, {1700000200, 0}};
        utimes(other, tv);
        library_test_scan_lookups_fail(1);
        library_scan(lib, music, NULL, NULL);
        library_test_scan_lookups_fail(0);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks") == 5 && t_db_int(db, kept) == 2);
        CHECK(t_db_int(db, "SELECT SUM(id) FROM tracks WHERE cue<>0") == ids);
        CHECK(library_scan(lib, music, NULL, NULL) == 5 && t_db_int(db, kept) == 2);   /* (and the scan after it, whole) */
    }
    library_close(lib);
}

/* ---- a groups' pass that stops before its end makes nothing ----
 * The passes over the songs that make albums, artists and folders, each
 * stopped at every step in turn (the card not answering, no memory): the
 * groups stay as they were, the scan is left unfinished, and the next one
 * makes them, as a full rebuild would. (A pass that stopped was taken for one
 * that ended: albums past that point without year or folder, their artists
 * without a name, folders deleted, and the scan noted as done.) */
static int gs_n;

static void gs_retag(const char *song, int n)
{
    char album[32], artist[32];
    snprintf(album, sizeof album, "Other %d", n);
    snprintf(artist, sizeof artist, "New %d feat. Guest %d", n, n % 3);
    CHECK(write_flac_tags(song, "Song", artist, n % 2 ? "Main" : "", album, n % 2 ? "Rock" : "Jazz", "Ravel", 1970 + n, 1) == 0);
    struct timeval tv[2] = {{1700002000 + gs_n, 0}, {1700002000 + gs_n, 0}};
    gs_n++;
    utimes(song, tv);
}

/* a full rebuild on top changes nothing */
static int gs_right(library_t *lib, const char *db)
{
    char *before = groups_text(db);
    library_test_rebuild_groups(lib);
    char *after = groups_text(db);
    int same = before && after && !strcmp(before, after);
    if (!same && before && after) first_diff("groups stopped", before, after);
    sqlite3_free(before);
    sqlite3_free(after);
    return same;
}

static void test_groups_stopped(const char *dir)
{
    static const char *const folders[] = {"K", "K/L", "M", "N", "N/O"};
    enum { N = 15 };
    char music[300], db[300], art[300], song[N][400];
    snprintf(music, sizeof music, "%s/gsmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/stopped.db", dir);
    snprintf(art, sizeof art, "%s/stopped-art", dir);
    for (int i = 0; i < N; i++) {
        char d[400], album[32];
        snprintf(d, sizeof d, "%s/%s", music, folders[i / 3]);
        mkdir(d, 0755);
        snprintf(song[i], sizeof song[i], "%s/%02d.flac", d, i);
        snprintf(album, sizeof album, "Album %d", i / 3);
        CHECK(write_flac_tags(song[i], "Song", i % 3 ? "Main" : "Main feat. Guest", "Main", album, "Rock", "Bach",
                              1990 + i / 3, i % 3 + 1) == 0);
    }
    const char *sig = "SELECT value FROM meta WHERE key='scan_sig'";
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == N && !library_scan_unfinished(lib) && t_db_int(db, sig) != 0);
    int at, bit = 0;
    /* where songs changed: every step from one on failing, so the full rebuild after it too */
    for (at = 1; at < 200; at++) {
        gs_retag(song[at % N], at);
        char *before = groups_text(db);
        library_test_groups_fail(at);
        CHECK(library_scan(lib, music, NULL, NULL) == N);
        library_test_groups_fail(0);
        if (!library_scan_unfinished(lib)) { sqlite3_free(before); break; }   /* (past the last step: a scan as any) */
        char *after = groups_text(db);
        int same = before && after && !strcmp(before, after);
        CHECK(same);
        if (!same && before && after) first_diff("stopped where changed", before, after);
        sqlite3_free(before);
        sqlite3_free(after);
        CHECK(t_db_int(db, sig) == 0);
        CHECK(library_scan(lib, music, NULL, NULL) == N && !library_scan_unfinished(lib) && t_db_int(db, sig) != 0);
        CHECK(gs_right(lib, db));
        if (!same) break;
        bit++;
    }
    CHECK(bit >= 5 && gs_right(lib, db));
    /* where songs changed: one step failing, and the full rebuild of the same scan puts it right */
    for (at = 1, bit = 0; at < 200; at++) {
        gs_retag(song[at % N], 300 + at);
        library_test_groups_fail(-at);
        CHECK(library_scan(lib, music, NULL, NULL) == N && !library_scan_unfinished(lib));
        library_test_groups_fail(0);
        int right = gs_right(lib, db);
        CHECK(right);
        if (library_scan_groups(lib) == 1 || !right) break;                   /* (1: past the last step) */
        bit++;
    }
    CHECK(bit >= 5);
    /* all of them (a scan before left them to do): made aside, then in place */
    for (at = 1, bit = 0; at < 200; at++) {
        CHECK(t_db_exec(db, "INSERT INTO meta(key, value) VALUES('scan_pending', 2)"
                          " ON CONFLICT(key) DO UPDATE SET value=2") == SQLITE_OK);
        char *before = groups_text(db);
        library_test_groups_fail(at);
        CHECK(library_scan(lib, music, NULL, NULL) == N);
        library_test_groups_fail(0);
        int unfinished = library_scan_unfinished(lib);
        char *after = groups_text(db);
        int same = before && after && !strcmp(before, after);
        CHECK(same);
        if (!same && before && after) first_diff("stopped, all of them", before, after);
        sqlite3_free(before);
        sqlite3_free(after);
        if (!unfinished || !same) break;
        CHECK(t_db_int(db, sig) == 0);
        CHECK(library_scan(lib, music, NULL, NULL) == N && !library_scan_unfinished(lib) && t_db_int(db, sig) != 0);
        bit++;
    }
    CHECK(bit >= 2 * N);                               /* (the songs' pass and the folders' pass, each step) */
    /* ...and in place, each step (the rebuild a scan falls back to) */
    for (at = 1; at <= 2 * N + 4; at++) {
        char *before = groups_text(db);
        library_test_groups_fail(at);
        library_test_rebuild_groups(lib);
        library_test_groups_fail(0);
        char *after = groups_text(db);
        int same = before && after && !strcmp(before, after);
        CHECK(same);
        if (!same && before && after) first_diff("stopped in place", before, after);
        sqlite3_free(before);
        sqlite3_free(after);
        if (!same) break;
    }
    library_close(lib);
    /* a library from before names were spelled as tagged, opened: its groups are made
     * again then. Stopped: as they were, and the next scan's to do */
    CHECK(t_db_exec(db, "PRAGMA user_version=3") == SQLITE_OK);
    char *before = groups_text(db);
    library_test_groups_fail(4);
    lib = library_open(db, art);
    library_test_groups_fail(0);
    char *after = groups_text(db);
    CHECK(lib && before && after && !strcmp(before, after));
    if (before && after && strcmp(before, after)) first_diff("stopped at an upgrade", before, after);
    CHECK(library_scan_unfinished(lib));
    CHECK(library_scan(lib, music, NULL, NULL) == N && !library_scan_unfinished(lib) && gs_right(lib, db));
    sqlite3_free(before);
    sqlite3_free(after);
    library_close(lib);
}

/* ---- a playlist whose matching or writing stops at a failed step is left as it was ----
 * One playlist, its entries found each way (by path, a split file's tracks,
 * the looser match, one not there), read again because its file changed, then
 * because a song did: each step of that failing in turn (the card not
 * answering, no memory), the playlist stays as it was, songs, date and all,
 * the scan is not finished, and the next one reads it. (A failed lookup was
 * "not in the library": the playlist written without the song, or cleared and
 * not all put back, under the file's new date, so it stayed that way.) */
static char *pl_text(const char *db, int dated)
{
    sqlite3 *raw = NULL;
    sqlite3_stmt *q = NULL;
    char *text = NULL;
    if (sqlite3_open(db, &raw) == SQLITE_OK && sqlite3_prepare_v2(raw,
            "SELECT CASE WHEN ?1 THEN p.mtime||' '||p.size||' ' ELSE '' END || p.id||' '||p.ntracks||' '||p.nmissing||':'"
            " || COALESCE((SELECT group_concat(track_id, ',') FROM (SELECT track_id FROM playlist_items"
            " WHERE playlist_id=p.id ORDER BY pos)), '') FROM playlists p WHERE p.name='mix'", -1, &q, NULL) == SQLITE_OK) {
        sqlite3_bind_int(q, 1, dated);
        if (sqlite3_step(q) == SQLITE_ROW) text = sqlite3_mprintf("%s", (const char *)sqlite3_column_text(q, 0));
    }
    sqlite3_finalize(q);
    sqlite3_close(raw);
    return text;
}

static void pl_write(const char *path, int variant, int n)
{
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(variant ? "#EXTM3U\nPA/004.flac\nPA/whole.flac\nD:\\away\\PA\\001.flac\n#EXTINF:1,Some Artist - PA 2\nZ:\\renamed\\zzz.flac\n"
                      : "#EXTM3U\nPA/001.flac\nPA/002.flac\nPA/whole.flac\nX:\\elsewhere\\PA\\003.flac\nmissing/none.flac\n", f);
        fclose(f);
    }
    struct timeval tv[2] = {{1700003000 + n, 0}, {1700003000 + n, 0}};
    utimes(path, tv);
}

static void test_playlists_stopped(const char *dir)
{
    char music[300], db[300], art[300], whole[400], sheet[400], mix[400], song[400];
    snprintf(music, sizeof music, "%s/psmusic", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/plstopped.db", dir);
    snprintf(art, sizeof art, "%s/plstopped-art", dir);
    make_album(music, "PA", 4);
    snprintf(song, sizeof song, "%s/PA/003.flac", music);
    snprintf(whole, sizeof whole, "%s/PA/whole.flac", music);
    CHECK(write_flac(whole, "Whole", "Some Artist", "Sheet", 1) == 0);
    snprintf(sheet, sizeof sheet, "%s/PA/whole.cue", music);
    FILE *f = fopen(sheet, "wb");
    if (f) {
        fputs("PERFORMER \"Some Artist\"\nTITLE \"Sheet\"\nFILE \"whole.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"First\"\n"
              "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:00:01\n", f);
        fclose(f);
    }
    snprintf(mix, sizeof mix, "%s/mix.m3u8", music);
    const char *sig = "SELECT value FROM meta WHERE key='scan_sig'";
    library_t *lib = library_open(db, art);
    char *want[2] = {NULL, NULL};                      /* the playlist as each of its two files makes it */
    int n = 0;
    for (int v = 1; v >= 0; v--) {
        pl_write(mix, v, n++);
        CHECK(lib && library_scan(lib, music, NULL, NULL) == 6 && t_db_int(db, sig) != 0);
        want[v] = pl_text(db, 0);
    }
    CHECK(want[0] && want[1] && strcmp(want[0], want[1]));
    CHECK(t_db_int(db, "SELECT ntracks*10 + nmissing FROM playlists WHERE name='mix'") == 51);
    int at, bit = 0, v = 0;
    /* its file changed (more steps than there are: past the last, a scan as any) */
    for (at = 1; at <= 60; at++) {
        char *before = pl_text(db, 1);
        pl_write(mix, v = !v, n++);
        library_test_playlists_fail(at);
        CHECK(library_scan(lib, music, NULL, NULL) == 6);
        library_test_playlists_fail(0);
        char *after = pl_text(db, 1), *now = pl_text(db, 0);
        int left = before && after && !strcmp(before, after) && t_db_int(db, sig) == 0;
        int read = now && !strcmp(now, want[v]) && t_db_int(db, sig) != 0;
        CHECK(left || read);                           /* as it was and to be read again, or read whole */
        if (!left && !read) fprintf(stderr, "step %d: %s\n  was: %s\n  to be: %s\n", at, after, before, want[v]);
        CHECK(t_db_int(db, "SELECT COUNT(*) FROM playlists") == 1);
        CHECK(library_scan(lib, music, NULL, NULL) == 6 && t_db_int(db, sig) != 0);
        sqlite3_free(now);
        now = pl_text(db, 0);
        CHECK(now && !strcmp(now, want[v]));
        bit += left;
        sqlite3_free(before);
        sqlite3_free(after);
        sqlite3_free(now);
    }
    CHECK(bit >= 20 && bit < 60);                      /* (the lookups, the pass of the looser match, the writes) */
    /* a song changed: every playlist is matched again */
    for (at = 1, bit = 0; at <= 60; at++) {
        char *before = pl_text(db, 1);
        CHECK(write_flac(song, "PA 3", "Some Artist", "PA", 3 + at) == 0);
        /* (two seconds on each time: the H2's card is FAT, whose times go in twos. A
         * second on was no change there every other round, and nothing was matched) */
        struct timeval tv[2] = {{1700004000 + 2 * at, 0}, {1700004000 + 2 * at, 0}};
        utimes(song, tv);
        library_test_playlists_fail(at);
        CHECK(library_scan(lib, music, NULL, NULL) == 6);
        library_test_playlists_fail(0);
        char *after = pl_text(db, 1);
        CHECK(before && after && !strcmp(before, after));   /* (left as it was, or matched to the same) */
        if (before && after && strcmp(before, after)) fprintf(stderr, "step %d: %s\n  was: %s\n", at, after, before);
        sqlite3_free(before);
        sqlite3_free(after);
        int left = library_scan_unfinished(lib);
        CHECK(left ? t_db_int(db, sig) == 0 : t_db_int(db, sig) != 0);
        CHECK(library_scan(lib, music, NULL, NULL) == 6 && !library_scan_unfinished(lib) && t_db_int(db, sig) != 0);
        char *now = pl_text(db, 0);
        CHECK(now && !strcmp(now, want[v]));
        sqlite3_free(now);
        bit += left;
    }
    CHECK(bit >= 20 && bit < 60);
    sqlite3_free(want[0]);
    sqlite3_free(want[1]);
    library_close(lib);
}

/* A compilation kept in a folder per artist, as Swinsian and iTunes leave
 * it, and tagged with the compilation flag rather than an album artist: one
 * album, by "Various Artists". And a library scanned before the flag was
 * read: its upgrade reads those songs again (only those), keeping their
 * plays and favourites. */
static int write_comp(const char *path, const char *title, const char *artist, const char *album, int track,
                      const char *flag)
{
    char tr[8];
    snprintf(tr, sizeof tr, "%d", track);
    return t_write_flac(path, &(t_flac_t){.frames = 441, .tags = {{"TITLE", title}, {"ARTIST", artist},
                                                                  {"ALBUM", album}, {"TRACKNUMBER", tr},
                                                                  {"COMPILATION", flag}}});
}

/* An album in one MP3 with no Info frame, and a CUE sheet: read as the player reads a card's MP3s (its
 * length a guess from the first frame's bitrate, far off for VBR), the sheet's tracks are where the
 * sheet says, past the guess too. They were taken for "a sheet for another rip" beyond it: here the
 * guess (0.5 s, a 320 kb/s frame before 32 kb/s ones) ends before the second track, and the album
 * stayed one song. The last track's length isn't known then (the player finds it when it plays). */
static void test_cue_guessed_mp3(const char *dir)
{
    char music[300], path[700], db[300], art[300];
    snprintf(music, sizeof music, "%s/guess", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/album.mp3", music);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    unsigned char big[1044] = {0xFF, 0xFB, 0xE0, 0x00};   /* 320 kb/s */
    unsigned char small[104] = {0xFF, 0xFB, 0x10, 0x00};  /* 32 kb/s */
    fwrite(big, 1, sizeof big, f);
    for (int i = 0; i < 199; i++) fwrite(small, 1, sizeof small, f);   /* 200 frames: 5.2 s */
    CHECK(fclose(f) == 0);
    snprintf(path, sizeof path, "%s/album.cue", music);
    f = fopen(path, "wb");
    if (f) {
        fputs("PERFORMER \"Alpha\"\nTITLE \"Guessed\"\nFILE \"album.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"One\"\n"
              "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Two\"\n    INDEX 01 00:02:00\n"
              "  TRACK 03 AUDIO\n    TITLE \"Three\"\n    INDEX 01 00:04:00\n", f);
        fclose(f);
    }
    snprintf(db, sizeof db, "%s/guess.db", dir);
    snprintf(art, sizeof art, "%s/guess-art", dir);
    tags_set_exact_mp3_length(0);                  /* (as on the H2: no walk of every frame) */
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0 AND album='Guessed'") == 3);
    CHECK(t_db_int(db, "SELECT duration_ms FROM tracks WHERE title='One'") == 2000);
    CHECK(t_db_int(db, "SELECT duration_ms FROM tracks WHERE title='Two'") == 2000);
    CHECK(t_db_int(db, "SELECT duration_ms FROM tracks WHERE title='Three'") == 0);
    library_close(lib);
    /* with every frame walked (the Mac's way) the length is known: the last track's too */
    tags_set_exact_mp3_length(1);
    snprintf(db, sizeof db, "%s/guess2.db", dir);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    long long last = t_db_int(db, "SELECT duration_ms FROM tracks WHERE title='Three'");
    CHECKF(last > 1000 && last < 1400, "the last track: %lld ms, want about 1224", last);
    library_close(lib);

    /* A library from before that (0.26.0's: schema 15), the album in it as one long song: its
     * length taken as ending before the sheet's second track. (Made here with a file as large,
     * of the same date, that does end there: 20 frames, 0.52 s.) The sheet and the file as they
     * were aren't read again by a scan; opened by this version, they are, once. */
    struct stat st0;
    snprintf(path, sizeof path, "%s/album.mp3", music);
    CHECK(stat(path, &st0) == 0);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    unsigned char pad[860] = {0};
    for (int i = 0; i < 20; i++) fwrite(big, 1, sizeof big, f);
    fwrite(pad, 1, sizeof pad, f);
    CHECK(fclose(f) == 0);
    struct timeval tv[2] = {{st0.st_mtime, 0}, {st0.st_mtime, 0}};
    CHECK(utimes(path, tv) == 0);
    snprintf(db, sizeof db, "%s/guess3.db", dir);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 1);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0") == 0);
    f = fopen(path, "wb");                         /* the album itself, as large, of the same date */
    CHECK(f != NULL);
    if (!f) return;
    fwrite(big, 1, sizeof big, f);
    for (int i = 0; i < 199; i++) fwrite(small, 1, sizeof small, f);
    CHECK(fclose(f) == 0);
    CHECK(utimes(path, tv) == 0);
    tags_set_exact_mp3_length(0);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 1);     /* (as it was: not read again) */
    library_close(lib);
    CHECK(t_db_exec(db, "PRAGMA user_version=15") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0 AND album='Guessed'") == 3);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue=0") == 0);
    /* ...and one that lost its last track (the length taken as ending before the third: 3 s) */
    tags_set_exact_mp3_length(1);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    static unsigned char rest[21740 - 115 * 104];
    for (int i = 0; i < 115; i++) fwrite(small, 1, sizeof small, f);   /* 115 frames: 3.0 s */
    fwrite(rest, 1, sizeof rest, f);
    CHECK(fclose(f) == 0);
    CHECK(utimes(path, tv) == 0);
    snprintf(db, sizeof db, "%s/guess4.db", dir);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    library_close(lib);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    fwrite(big, 1, sizeof big, f);
    for (int i = 0; i < 199; i++) fwrite(small, 1, sizeof small, f);
    CHECK(fclose(f) == 0);
    CHECK(utimes(path, tv) == 0);
    tags_set_exact_mp3_length(0);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);     /* (as it was) */
    library_close(lib);
    CHECK(t_db_exec(db, "PRAGMA user_version=15") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0 AND album='Guessed'") == 3);
    tags_set_exact_mp3_length(1);
}

static void test_compilation(const char *dir)
{
    static const char *const ART[] = {"Alpha", "Beta", "Gamma"};
    char music[300], path[700], db[300], art[300];
    library_test_no_comp_merge(1);                 /* (the flag alone: without it, test_compilation_unflagged) */
    snprintf(music, sizeof music, "%s/comp", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", music, ART[i]);
        mkdir(path, 0755);
        snprintf(path, sizeof path, "%s/%s/%02d.flac", music, ART[i], i + 1);
        CHECK(write_comp(path, ART[i], ART[i], "Tapper 70", i + 1, NULL) == 0);
    }
    snprintf(path, sizeof path, "%s/Alpha/solo.flac", music);         /* an album of its own: not read again */
    CHECK(write_comp(path, "Solo", "Alpha", "Alpha Alone", 1, NULL) == 0);
    snprintf(db, sizeof db, "%s/comp.db", dir);
    snprintf(art, sizeof art, "%s/comp-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 4);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 70'") == 3);   /* (no flag: one per artist) */

    /* The flag added to the files, their dates as they were (as an old
     * scan saw them), the library from before (11); a play and a favourite */
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s/%02d.flac", music, ART[i], i + 1);
        struct stat st;
        CHECK(stat(path, &st) == 0);
        CHECK(write_comp(path, ART[i], ART[i], "Tapper 70", i + 1, "1") == 0);
        struct timeval tv[2] = {{st.st_mtime, 0}, {st.st_mtime, 0}};
        CHECK(utimes(path, tv) == 0);
    }
    CHECK(t_db_exec(db, "UPDATE tracks SET favourite=1, play_count=4 WHERE title='Beta';"
                        "PRAGMA user_version=11") == SQLITE_OK);
    CHECK(library_upgrade_needed(db) > 0);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 3);   /* (Solo: left) */
    CHECK(library_scan(lib, music, NULL, NULL) == 4);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 70'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(DISTINCT album_id) FROM tracks WHERE album='Tapper 70'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 70' AND album_artist='Various Artists'") == 3);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 0);
    CHECK(t_db_int(db, "SELECT favourite=1 AND play_count=4 FROM tracks WHERE title='Beta'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM artists WHERE name='Various Artists'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Alpha Alone'") == 1);
    /* the artists still have their songs (Artists: each one's own) */
    CHECK(t_db_int(db, "SELECT COUNT(DISTINCT artist_id) FROM tracks WHERE album='Tapper 70'") == 3);

    /* A library 0.24.1 has had (schema 10, its meta comp_read): those songs were
     * read again there already, so not a second time */
    CHECK(t_db_exec(db, "UPDATE tracks SET album_artist=NULL WHERE album='Tapper 70';"
                        "INSERT INTO albums(key, title) VALUES('dup', 'Tapper 70');"   /* (a title two albums have) */
                        "INSERT OR REPLACE INTO meta(key, value) VALUES('comp_read', 1);"
                        "PRAGMA user_version=10") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    CHECK(t_db_int(db, "PRAGMA user_version") == 17);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 0);
    library_close(lib);
    /* ...and the same library without it (from 0.24.0): read again once */
    CHECK(t_db_exec(db, "DELETE FROM meta WHERE key='comp_read';"
                        "PRAGMA user_version=10") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 3);
    CHECK(t_db_exec(db, "DELETE FROM albums WHERE key='dup'") == SQLITE_OK);
    CHECK(library_scan(lib, music, NULL, NULL) >= 0);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 70'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 70' AND album_artist='Various Artists'") == 3);

    /* A new library with the flag: one album from the start */
    snprintf(db, sizeof db, "%s/comp2.db", dir);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 4);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 70'") == 1);
    library_test_no_comp_merge(0);
}

/* The compilation flag is judged with the album's other songs: a compilation
 * only with two artists at least. Taggers leave it on one artist's albums (on a
 * few of their songs, even: found in a real library, 2026-12-10, whose album of
 * 16 came out as 13 and 3 under Various Artists), and one artist's album stays
 * that artist's, whole. A real one is merged though its track numbers clash
 * (the flag says so; the rule for those without it would refuse), also when
 * its second artist comes later, and a flagged song joins an album tagged
 * "Various Artists". A library from before, which has the flagged songs under
 * Various Artists whatever their album: read again once, their plays kept,
 * and a favourite album still one. */
static int write_flagged(const char *dir, const char *folder, const char *file, const char *artist,
                         const char *album_artist, const char *album, int track, const char *flag)
{
    char path[1400], tr[8];
    snprintf(path, sizeof path, "%s/%s", dir, folder);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/%s/%s", dir, folder, file);
    snprintf(tr, sizeof tr, "%d", track);
    return t_write_flac(path, &(t_flac_t){.frames = 441, .tags = {{"TITLE", file}, {"ARTIST", artist},
                                                                  {"ALBUMARTIST", album_artist}, {"ALBUM", album},
                                                                  {"TRACKNUMBER", tr}, {"COMPILATION", flag}}});
}

static int64_t first_id(library_t *lib, lib_view_t v, const char *title);

/* A first scan stopped as its round 1 ends, that round's songs all in one
 * folder below the music's: the folders it made were under that one. The
 * scan carried on took its own first round's folder, the music's, and only
 * counted the folders: that one stayed a folder of no name at the top, and
 * the others under it. */
static void test_folders_resumed(const char *dir)
{
    char music[300], db[300], db2[300], art[300], name[400], folder[700];
    snprintf(music, sizeof music, "%s/foldres", dir);
    mkdir(music, 0755);
    snprintf(name, sizeof name, "%s/Albums", music);
    mkdir(name, 0755);
    /* (Album B's names long, three of 200 characters: the room Album A leaves in round 1's
     * budget differs with the platform, 32-bit entries and a shorter scratch path on the H2
     * holding two more of short names, never one of these) */
    char longw[201];
    memset(longw, 'b', 200);
    longw[200] = '\0';
    snprintf(folder, sizeof folder, "%s/Albums/Album B %s", music, longw);
    mkdir(folder, 0755);
    for (int a = 0; a < 4; a++)
        for (int i = 1; i <= (a ? 8 : 7); i++) {   /* (Album A: round 1's, the whole of it) */
            if (a == 1) {
                snprintf(folder, sizeof folder, "Albums/Album B %s/Disc %s", longw, longw);
                snprintf(name, sizeof name, "%02d %s.flac", i, longw);
            } else {
                snprintf(folder, sizeof folder, "Albums/Album %c with a long enough name", 'A' + a);
                snprintf(name, sizeof name, "%02d A song title long enough.flac", i);
            }
            CHECK(write_flagged(music, folder, name, "Mono", "Mono", a == 1 ? "Album B" : folder, i, NULL) == 0);
        }
    for (int i = 1; i <= 8; i++) {
        snprintf(name, sizeof name, "%02d Late.flac", i);
        CHECK(write_flagged(music, "Zeta", name, "Late", "Late", "Zeta", i, NULL) == 0);
    }
    snprintf(db, sizeof db, "%s/foldres.db", dir);
    snprintf(db2, sizeof db2, "%s/foldres-once.db", dir);
    snprintf(art, sizeof art, "%s/foldres-art", dir);
    library_test_bulk_min(3);
    library_test_list_budget(2);
    library_test_cancel_round(1);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) < 0);
    library_test_cancel_round(0);
    int in = (int)t_db_int(db, "SELECT COUNT(*) FROM tracks"), below = (int)t_db_int(db,
        "SELECT COUNT(*) FROM tracks WHERE path LIKE '%/foldres/Albums/Album A %'");
    CHECKF(in == 7 && below == 7, "round 1: %d songs, %d of them Album A's (7: all of it, nothing else)", in, below);
    library_close(lib);                            /* (the player started again) */
    library_test_list_budget(0);                   /* (carried on in one round: to the last folder, the music's own) */
    lib = library_open(db, art);
    CHECK(library_scan(lib, music, NULL, NULL) == 39);
    int how = library_scan_groups(lib);
    library_close(lib);
    library_t *once = library_open(db2, art);
    CHECK(once && library_scan(once, music, NULL, NULL) == 39);
    library_close(once);
    library_test_bulk_min(0);
    char *a = names_text(db), *b = names_text(db2);
    CHECKF(how == 3 && a && b && !strcmp(a, b), "a first scan stopped as round 1 ended in one folder, carried on (groups %d):"
           " differs from one read at once", how);
    if (a && b && strcmp(a, b)) first_diff("folders, carried on", a, b);
    sqlite3_free(a);
    sqlite3_free(b);
}

/* A first scan stopped at its covers, its groups made: not a first scan to
 * carry on (its songs' groups were, needlessly, at the next scan's end) */
static void stop_at_covers(int done, int total, const char *path, void *ctx)
{
    (void)done;
    (void)total;
    if (path && !strcmp(path, "cover art")) library_scan_cancel(ctx);
}

static void test_first_stopped_covers(const char *dir)
{
    char music[300], db[300], art[300], name[32], album[32];
    snprintf(music, sizeof music, "%s/covstop", dir);
    mkdir(music, 0755);
    for (int a = 0; a < 30; a++) {
        snprintf(name, sizeof name, "Artist %02d", a);
        snprintf(album, sizeof album, "Album %02d", a);
        CHECK(write_flagged(music, name, "01.flac", name, name, album, 1, NULL) == 0);
    }
    snprintf(db, sizeof db, "%s/covstop.db", dir);
    snprintf(art, sizeof art, "%s/covstop-art", dir);
    library_test_bulk_min(3);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, stop_at_covers, lib) < 0);
    library_close(lib);
    library_test_bulk_min(0);
    CHECKF(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='first_scan' AND value=1") == 0,
           "a first scan stopped at its covers, its groups made: still a first scan to carry on");
}

/* A first scan that merged compilations, stopped before their groups were
 * made again: the next scan was taken as the first one carried on (every
 * song with an album), its groups only counted: the compilation stayed one
 * album an artist, its songs saying Various Artists, for good. */
static void test_compilation_resumed(const char *dir)
{
    char music[300], db[300], db2[300], art[300], name[32];
    snprintf(music, sizeof music, "%s/compres", dir);
    mkdir(music, 0755);
    CHECK(write_flagged(music, "A Dos", "d1.flac", "Dos", "Dos", "Tapper 90", 2, "1") == 0);
    CHECK(write_flagged(music, "A Uno", "u1.flac", "Uno", "Uno", "Tapper 90", 1, "1") == 0);
    for (int i = 1; i <= 4; i++) {
        snprintf(name, sizeof name, "m%d.flac", i);
        CHECK(write_flagged(music, "B Mono", name, "Mono", "Mono", "Tapper 91", i, NULL) == 0);
    }
    snprintf(db, sizeof db, "%s/compres.db", dir);
    snprintf(db2, sizeof db2, "%s/compres-once.db", dir);
    snprintf(art, sizeof art, "%s/compres-art", dir);
    library_test_bulk_min(3);
    library_test_stop_after_comp(1);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) < 0);
    library_test_stop_after_comp(0);
    library_close(lib);                            /* (the player started again) */
    lib = library_open(db, art);
    for (int i = 1; i <= 4; i++) {                 /* (more after them: a first scan's to carry on) */
        snprintf(name, sizeof name, "z%d.flac", i);
        CHECK(write_flagged(music, "Z Late", name, "Late", "Late", "Tapper 92", i, NULL) == 0);
    }
    CHECK(library_scan(lib, music, NULL, NULL) == 10);
    library_close(lib);
    library_t *once = library_open(db2, art);
    CHECK(once && library_scan(once, music, NULL, NULL) == 10);
    library_close(once);
    library_test_bulk_min(0);
    CHECKF(t_db_int(db, "SELECT COUNT(DISTINCT album_id) FROM tracks WHERE album='Tapper 90'") == 1,
           "a first scan stopped after it merged a compilation: %d albums of it after the next scan",
           (int)t_db_int(db, "SELECT COUNT(DISTINCT album_id) FROM tracks WHERE album='Tapper 90'"));
    char *a = names_text(db), *b = names_text(db2);
    CHECKF(a && b && !strcmp(a, b), "a first scan stopped after it merged a compilation: differs from one read at once");
    if (a && b && strcmp(a, b)) first_diff("compilation, stopped", a, b);
    sqlite3_free(a);
    sqlite3_free(b);
}

static void test_compilation_judged(const char *dir)
{
    char music[300], db[300], art[300], name[32];
    library_test_no_comp_merge(1);                 /* (the flag's rule alone) */
    snprintf(music, sizeof music, "%s/judged", dir);
    mkdir(music, 0755);
    for (int i = 1; i <= 5; i++) {                 /* one artist's, the flag on two songs beside their own album artist */
        snprintf(name, sizeof name, "m%d.flac", i);
        CHECK(write_flagged(music, "Mono", name, "Mono", "Mono", "Tapper 80", i, i >= 4 ? "1" : NULL) == 0);
    }
    for (int i = 1; i <= 3; i++) {                 /* one artist's, every song flagged, no album artist */
        snprintf(name, sizeof name, "s%d.flac", i);
        CHECK(write_flagged(music, "Solo", name, "Solo", NULL, "Tapper 81", i, "1") == 0);
    }
    CHECK(write_flagged(music, "Lead", "l1.flac", "Lead", NULL, "Tapper 82", 1, "1") == 0);   /* a guest: one artist's still */
    CHECK(write_flagged(music, "Lead", "l2.flac", "Lead feat. Guest", NULL, "Tapper 82", 2, "1") == 0);
    CHECK(write_flagged(music, "Uno", "u1.flac", "Uno", "Uno", "Tapper 83", 1, "1") == 0);    /* a real one, both track 1 */
    CHECK(write_flagged(music, "Dos", "d1.flac", "Dos", "Dos", "Tapper 83", 1, "1") == 0);
    snprintf(db, sizeof db, "%s/judged.db", dir);
    snprintf(art, sizeof art, "%s/judged-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 12);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE comp=1") == 9);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title IN ('Tapper 80','Tapper 81','Tapper 82','Tapper 83')") == 4);
    CHECK(t_db_int(db, "SELECT ntracks FROM albums WHERE title='Tapper 80'") == 5);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_artist='Various Artists'"
                       " AND album IN ('Tapper 80','Tapper 81','Tapper 82')") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums a JOIN artists r ON r.id=a.artist_id"
                       " WHERE (a.title='Tapper 81' AND r.name='Solo') OR (a.title='Tapper 82' AND r.name='Lead')") == 2);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 83' AND album_artist='Various Artists'") == 2);
    CHECK(t_db_int(db, "SELECT COUNT(DISTINCT album_id) FROM tracks WHERE album='Tapper 83'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM artists WHERE name='Various Artists'") == 1);

    /* Tapper 81's second artist comes: the compilation it was. And a flagged song joins
     * an album tagged Various Artists. */
    t_sleep_ms(1100);
    CHECK(write_flagged(music, "Other", "o4.flac", "Other", NULL, "Tapper 81", 4, "1") == 0);
    CHECK(write_flagged(music, "Ann", "a1.flac", "Ann", "Various Artists", "Tapper 84", 1, NULL) == 0);
    CHECK(write_flagged(music, "Bob", "b2.flac", "Bob", NULL, "Tapper 84", 2, "1") == 0);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 15);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 81' AND album_artist='Various Artists'") == 4);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 81'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(DISTINCT album_id) FROM tracks WHERE album='Tapper 84'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_artist='Various Artists' AND album='Tapper 80'") == 0);

    /* A library from before (16): Tapper 80's two flagged songs an album of their own under
     * Various Artists (made here as it had them), that album a favourite, the songs played */
    CHECK(t_db_exec(db,
        "INSERT INTO albums(key, title, artist_id, ntracks) VALUES('various artists' || char(31) || 'tapper 80',"
        " 'Tapper 80', (SELECT id FROM artists WHERE name='Various Artists'), 2);"
        "UPDATE tracks SET album_artist='Various Artists', play_count=3,"
        " album_id=(SELECT id FROM albums WHERE title='Tapper 80' AND ntracks=2) WHERE album='Tapper 80' AND comp=1;"
        "INSERT INTO favs(kind, key, added) VALUES(1, 'various artists' || char(31) || 'tapper 80', 777);"
        "INSERT OR REPLACE INTO meta(key, value) VALUES('comp_merged', 1);"
        "PRAGMA user_version=16") == SQLITE_OK);
    CHECK(library_upgrade_needed(db) > 0);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    CHECK(t_db_int(db, "PRAGMA user_version") == 17);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 10);   /* (every song under Various Artists) */
    /* ...and the start after the update scans for them (the H2 scans at a start only for a reason:
     * library_comps_pending; without one they waited for a rescan, found on the H2 2026-12-10) */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key IN ('comp_merged', 'scan_sig')") == 0);
    library_test_no_comp_merge(0);
    CHECK(library_comps_pending(lib));
    library_test_no_comp_merge(1);
    CHECK(library_scan(lib, music, NULL, NULL) == 15);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 80'") == 1);
    CHECK(t_db_int(db, "SELECT ntracks FROM albums WHERE title='Tapper 80'") == 5);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 80' AND album_artist='Mono'") == 5);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 80' AND play_count=3") == 2);
    int64_t alb = first_id(lib, LIB_ALBUMS, "Tapper 80");
    CHECK(alb > 0 && library_fav(lib, LIB_FAV_ALBUM, alb));
    CHECK(t_db_int(db, "SELECT added FROM favs WHERE key LIKE 'mono%'") == 777);
    /* the real ones as they were */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_artist='Various Artists'"
                       " AND album IN ('Tapper 81','Tapper 83','Tapper 84')") == 8);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title IN ('Tapper 81','Tapper 83','Tapper 84')") == 3);
    library_close(lib);
    library_test_no_comp_merge(0);
}

/* A flagged file with no album artist, split by a sheet that names no performer for
 * the album: its tracks' performers say whose it is. Two of them: Various Artists
 * (it was the file's own artist's unless flagged). One: that performer's. */
static void test_compilation_sheet(const char *dir)
{
    static const struct { const char *name, *album, *second; } S[] = {
        {"mixed", "Tapper 85", "Bob"}, {"same", "Tapper 86", "Ann"},
    };
    char music[300], path[700], db[300], art[300];
    snprintf(music, sizeof music, "%s/sheetcomp", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%s.flac", music, S[i].name);
        CHECK(t_write_flac(path, &(t_flac_t){.frames = 44100 * 3, .tags = {{"TITLE", "Whole"}, {"ARTIST", "File Artist"},
                                                                          {"COMPILATION", "1"}}}) == 0);
        snprintf(path, sizeof path, "%s/%s.cue", music, S[i].name);
        FILE *f = fopen(path, "wb");
        CHECK(f != NULL);
        if (!f) return;
        fprintf(f, "TITLE \"%s\"\nFILE \"%s.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"One\"\n    PERFORMER \"Ann\"\n"
                   "    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Two\"\n    PERFORMER \"%s\"\n"
                   "    INDEX 01 00:01:00\n", S[i].album, S[i].name, S[i].second);
        fclose(f);
    }
    snprintf(db, sizeof db, "%s/sheetcomp.db", dir);
    snprintf(art, sizeof art, "%s/sheetcomp-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 4);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE cue<>0 AND comp=1") == 4);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 85' AND album_artist='Various Artists'") == 2);
    CHECK(t_db_int(db, "SELECT COUNT(DISTINCT album_id) FROM tracks WHERE album='Tapper 85'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 86' AND COALESCE(album_artist,'')=''") == 2);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums a JOIN artists r ON r.id=a.artist_id"
                       " WHERE a.title='Tapper 86' AND r.name='Ann' AND a.ntracks=2") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM artists WHERE name='File Artist'") == 0);

    /* A library from before (16) with no song of a file under Various Artists (a sheet's
     * tracks are left): nothing to read again, and no scan asked of the next start */
    CHECK(t_db_exec(db, "INSERT OR REPLACE INTO meta(key, value) VALUES('comp_merged', 1);"
                        "PRAGMA user_version=16") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    CHECK(t_db_int(db, "PRAGMA user_version") == 17);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 0);
    CHECK(t_db_int(db, "SELECT value FROM meta WHERE key='comp_merged'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='scan_sig'") == 1);
    CHECK(!library_comps_pending(lib));
    library_close(lib);
}

/* Compilations without the flag, as Swinsian can leave them: no album artist, a
 * folder per artist. One album by Various Artists when the songs share a title,
 * are by two artists at least, have track numbers that don't come twice and one
 * year at most; two albums that happen to share a title (each from track 1, or
 * of different years) stay apart, and an album with a guest ("feat.") stays its
 * artist's. A song added later joins; a library from before is put right once. */
static int write_song(const char *dir, const char *folder, const char *file, const char *artist, const char *album,
                      int track, int year)
{
    char path[700], tr[8], yr[8];
    snprintf(path, sizeof path, "%s/%s", dir, folder);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/%s/%s", dir, folder, file);
    snprintf(tr, sizeof tr, "%d", track);
    snprintf(yr, sizeof yr, "%d", year);
    return t_write_flac(path, &(t_flac_t){.frames = 441, .tags = {{"TITLE", file}, {"ARTIST", artist},
                                                                  {"ALBUM", album}, {"TRACKNUMBER", tr},
                                                                  {"DATE", year ? yr : NULL}}});
}

/* An MP3: an ID3v2.3 tag (title, artist, album in Latin-1; with `gain`, a
 * REPLAYGAIN_TRACK_GAIN TXXX frame in UTF-16, as Mp3tag writes it) and 40
 * silent MPEG-1 Layer III frames (about a second). */
static void id3_frame(unsigned char *b, size_t *n, const char *id, const unsigned char *body, size_t len)
{
    memcpy(b + *n, id, 4);
    for (int i = 0; i < 4; i++) b[*n + 4 + i] = (unsigned char)(len >> (8 * (3 - i)));
    b[*n + 8] = b[*n + 9] = 0;
    memcpy(b + *n + 10, body, len);
    *n += 10 + len;
}
static void id3_text(unsigned char *b, size_t *n, const char *id, const char *s)
{
    unsigned char body[256];
    body[0] = 0;
    memcpy(body + 1, s, strlen(s));
    id3_frame(b, n, id, body, strlen(s) + 1);
}
static int write_mp3(const char *path, const char *title, const char *gain)
{
    unsigned char tag[1024];
    size_t n = 10;
    id3_text(tag, &n, "TIT2", title);
    id3_text(tag, &n, "TPE1", "Mia");
    id3_text(tag, &n, "TALB", "Read Again");
    if (gain) {
        unsigned char body[256];
        size_t k = 0;
        body[k++] = 1;                                        /* UTF-16, each text with its byte-order mark */
        for (int part = 0; part < 2; part++) {
            const char *s = part ? gain : "REPLAYGAIN_TRACK_GAIN";
            body[k++] = 0xFF;
            body[k++] = 0xFE;
            for (size_t i = 0; i <= strlen(s) - (size_t)part; i++) {   /* (the description's NUL too) */
                body[k++] = (unsigned char)s[i];
                body[k++] = 0;
            }
        }
        id3_frame(tag, &n, "TXXX", body, k);
    }
    size_t size = n - 10 + 64;                                /* (and some padding) */
    memcpy(tag, "ID3\x03\x00\x00", 6);
    for (int i = 0; i < 4; i++) tag[6 + i] = (unsigned char)((size >> (7 * (3 - i))) & 0x7f);
    memset(tag + n, 0, 64);
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fwrite(tag, 1, n + 64, f);
    static unsigned char mp3[417] = {0xFF, 0xFB, 0x90, 0x00};   /* 128 kb/s, 44.1 kHz */
    for (int i = 0; i < 40; i++) fwrite(mp3, 1, sizeof mp3, f);
    return fclose(f);
}

/* A library from before MP3 tags were read better (UTF-16 TXXX gains, long
 * names, compressed frames; schema 14) reads its MP3s again once, at the next
 * scan (one the next start makes: library_needs_tags), as changed files: their
 * tags as they are now, their plays, favourite and measured levelling kept, the
 * same ids; an MP3 a .cue splits too. Not its FLACs. Then nothing more. */
static void test_mp3_read_again(const char *dir)
{
    char music[300], db[300], art[300], path[400];
    snprintf(music, sizeof music, "%s/mp3again", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/a.mp3", music);
    CHECK(write_mp3(path, "Wide Gains", "-6.50 dB") == 0);
    snprintf(path, sizeof path, "%s/b.MP3", music);
    CHECK(write_mp3(path, "Plain", NULL) == 0);
    snprintf(path, sizeof path, "%s/c.flac", music);
    CHECK(write_flac(path, "Flac Song", "Mia", "Read Again", 3) == 0);
    snprintf(path, sizeof path, "%s/e.flac", music);
    CHECK(write_flac(path, "Flac Two", "Mia", "Read Again", 4) == 0);
    snprintf(path, sizeof path, "%s/d.mp3", music);
    CHECK(write_mp3(path, "Mix", NULL) == 0);
    snprintf(path, sizeof path, "%s/d.cue", music);
    CHECK(t_write_text(path, "FILE \"d.mp3\" MP3\nTRACK 01 AUDIO\nTITLE \"Part One\"\nINDEX 01 00:00:00\n"
                             "TRACK 02 AUDIO\nTITLE \"Part Two\"\nINDEX 01 00:00:40\n") == 0);
    snprintf(db, sizeof db, "%s/mp3again.db", dir);
    snprintf(art, sizeof art, "%s/mp3again-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 6);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Wide Gains' AND rg_state=1 AND rg_track=-6.5") == 1);
    library_close(lib);
    int64_t plain = t_db_int(db, "SELECT id FROM tracks WHERE title='Plain'");

    /* As the reader before left them: the UTF-16 gain not read (measured instead),
     * names cut; a play, a favourite and a measured gain on one */
    CHECK(t_db_exec(db, "UPDATE tracks SET title='Wide', rg_state=2, rg_track=-5.5, rg_album=NULL WHERE title='Wide Gains';"
                        "UPDATE tracks SET title='Plai', play_count=3, favourite=1, rg_state=2, rg_track=-4,"
                        " rg_track_peak=0.5 WHERE title='Plain';"
                        "UPDATE tracks SET title='Flac Cut' WHERE title='Flac Song';"
                        /* (and gains past ±24 dB it kept: dropped, the sound one beside each kept) */
                        "UPDATE tracks SET rg_state=1, rg_track=1000, rg_track_peak=0.9, rg_album=-3 WHERE title='Flac Cut';"
                        "UPDATE tracks SET rg_state=1, rg_track=-2, rg_album=-500, rg_album_peak=0.9 WHERE title='Flac Two';"
                        "UPDATE tracks SET title='Part Cut' WHERE title='Part One';"
                        "PRAGMA user_version=14") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0") == 2);           /* (a.mp3, b.MP3) */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE kind=1 AND mtime=0") == 1);   /* (d.mp3) */
    CHECK(library_needs_tags(lib));
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Flac Cut' AND rg_state=0 AND rg_track IS NULL"
                       " AND rg_track_peak IS NULL AND rg_album=-3") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Flac Two' AND rg_state=1 AND rg_track=-2"
                       " AND rg_album IS NULL AND rg_album_peak IS NULL") == 1);
    CHECK(library_scan(lib, music, NULL, NULL) == 6);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Wide Gains' AND rg_state=1 AND rg_track=-6.5") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Plain' AND play_count=3 AND favourite=1"
                       " AND rg_state=2 AND rg_track=-4 AND rg_track_peak=0.5") == 1);
    CHECK(t_db_int(db, "SELECT id FROM tracks WHERE title='Plain'") == plain);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Flac Cut'") == 1);   /* (not read again) */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Part One'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE mtime=0 OR title IN ('Wide', 'Plai', 'Part Cut')") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM cues WHERE mtime=0") == 0);
    CHECK(!library_needs_tags(lib));
    /* once: the next scan finds nothing to do */
    CHECK(library_scan(lib, music, NULL, NULL) == 6 && library_scan_changes(lib) == 0);
    library_close(lib);
}

/* An artist's name longer than 127 bytes (a classical recording's soloists,
 * orchestra and conductor in one tag): one artist in Artists, under its whole
 * name, the same one the song's own artist is (it was cut there, half a
 * character at its end, and listed as another artist); a guest's long name
 * whole as well */
static void test_long_artist(const char *dir)
{
    char music[300], db[300], art[300], longname[300], guest[300], artist[600];
    snprintf(music, sizeof music, "%s/longart", dir);
    mkdir(music, 0755);
    snprintf(longname, sizeof longname, "%s",
             "Wiener Philharmoniker, Karl B\xC3\xB6hm, Christa Ludwig, Walter Berry, Gundula Janowitz, Fritz Wunderlich, "
             "Wiener Singverein, Fr\xC3\xA9" "d\xC3\xA9ric Ch\xC3\xA2telain");
    CHECK(strlen(longname) > 127 && strlen(longname) < 200);
    CHECK(write_song(music, "Long", "01.flac", longname, "Long Album", 1, 1970) == 0);
    /* a guest's name of 130 bytes, its 128th a character's second byte */
    memset(guest, 'g', 126);
    snprintf(guest + 126, sizeof guest - 126, "\xC3\xA9xyz");
    snprintf(artist, sizeof artist, "Host feat. %s", guest);
    CHECK(write_song(music, "Long", "02.flac", artist, "Long Album", 2, 1970) == 0);
    snprintf(db, sizeof db, "%s/longart.db", dir);
    snprintf(art, sizeof art, "%s/longart-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    library_close(lib);
    char sql[800];
    snprintf(sql, sizeof sql, "SELECT COUNT(*) FROM tracks t JOIN artists a ON a.id=t.artist_id WHERE a.name='%s'"
                              " AND a.ncredit_albums>0", longname);
    CHECK(t_db_int(db, sql) == 1);                     /* (the song's artist is the one listed) */
    int64_t n = t_db_int(db, "SELECT COUNT(*) FROM artists WHERE ncredit_albums>0 AND name LIKE 'Wiener%'");
    CHECKF(n == 1, "artists named Wiener...: %lld", (long long)n);
    snprintf(sql, sizeof sql, "SELECT COUNT(*) FROM artists WHERE ncredit_albums>0 AND name='%s'", guest);
    CHECK(t_db_int(db, sql) == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM artists WHERE ncredit_albums>0") == 3);   /* (and Host) */
}

static void test_compilation_unflagged(const char *dir)
{
    char music[300], db[300], art[300];
    snprintf(music, sizeof music, "%s/compu", dir);
    mkdir(music, 0755);
    CHECK(write_song(music, "Alpha", "a.flac", "Alpha", "Tapper 71", 1, 2020) == 0);
    CHECK(write_song(music, "Beta", "b.flac", "Beta", "Tapper 71", 2, 2020) == 0);
    CHECK(write_song(music, "Gamma", "c.flac", "The Gamma", "Tapper 71", 3, 0) == 0);
    CHECK(write_song(music, "Queen", "q1.flac", "Queen", "Greatest Hits", 1, 1981) == 0);
    CHECK(write_song(music, "Queen", "q2.flac", "Queen", "Greatest Hits", 2, 1981) == 0);
    CHECK(write_song(music, "Abba", "a1.flac", "ABBA", "Greatest Hits", 1, 1975) == 0);
    CHECK(write_song(music, "Abba", "a2.flac", "ABBA", "Greatest Hits", 3, 1975) == 0);
    CHECK(write_song(music, "Kay", "k.flac", "Kay", "Live", 1, 1990) == 0);
    CHECK(write_song(music, "Elle", "l.flac", "Elle", "Live", 2, 2001) == 0);
    CHECK(write_song(music, "Mo", "m1.flac", "Mo", "Thriller", 1, 1982) == 0);
    CHECK(write_song(music, "Mo", "m2.flac", "Mo feat. Paul", "Thriller", 2, 1982) == 0);
    snprintf(db, sizeof db, "%s/compu.db", dir);
    snprintf(art, sizeof art, "%s/compu-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 11);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 71'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 71' AND album_artist='Various Artists'") == 3);
    CHECK(t_db_int(db, "SELECT COUNT(DISTINCT artist_id) FROM tracks WHERE album='Tapper 71'") == 3);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Greatest Hits'") == 2);   /* (both have a track 1) */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Live'") == 2);            /* (1990 and 2001) */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Thriller'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_artist='Various Artists' AND album<>'Tapper 71'") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE search IS NULL") == 0);

    /* a song of it added later joins it (a scan of what changed) */
    t_sleep_ms(1100);
    CHECK(write_song(music, "Delta", "d.flac", "Delta", "Tapper 71", 4, 2020) == 0);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 12);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 71'") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album='Tapper 71' AND album_artist='Various Artists'") == 4);
    CHECK(t_db_int(db, "SELECT ntracks FROM albums WHERE title='Tapper 71'") == 4);

    /* a library from before: split by artist, put right once when it's opened, and
     * the groups made again at the next scan */
    snprintf(db, sizeof db, "%s/compu-old.db", dir);
    library_test_no_comp_merge(1);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 12);
    library_close(lib);
    library_test_no_comp_merge(0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 71'") == 4);
    lib = library_open(db, art);
    CHECK(lib != NULL);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='comp_merged'") == 0);   /* (not at the open: the scan) */
    CHECK(library_comps_pending(lib) == 1);                                          /* (the player starts one for it) */
    CHECK(library_scan(lib, music, NULL, NULL) == 12);                               /* (no file changed) */
    library_close(lib);
    CHECK(t_db_int(db, "SELECT value FROM meta WHERE key='comp_merged'") == 1);
    lib = library_open(db, art);
    CHECK(lib && library_comps_pending(lib) == 0);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 71'") == 1);
    CHECK(t_db_int(db, "SELECT ntracks FROM albums WHERE title='Tapper 71'") == 4);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Greatest Hits'") == 2);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE search IS NULL") == 0);
    /* ...and only once: a scan with nothing changed looks no more */
    CHECK(t_db_exec(db, "UPDATE tracks SET album_artist='' WHERE title='a.flac'") == SQLITE_OK);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 12);
    library_close(lib);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE album_artist=''  AND title='a.flac'") == 1);
}

/* Favourite albums, artists and playlists: each its own list, kept by what stays across rescans
 * (an album found again by a full regroup is still a favourite), a playlist's renamed with it
 * and dropped with it, and all brought over into a library made again (library_import_counts). */
static int64_t first_id(library_t *lib, lib_view_t v, const char *title)
{
    lib_list_t l;
    int64_t id = 0;
    if (library_list(lib, v, 0, &l) < 0) return 0;
    for (int i = 0; i < l.n && !id; i++) {
        char m[300], meta[64];
        if (library_row(lib, v, l.ids[i], m, sizeof m, meta, sizeof meta) == 0 && !strcmp(m, title)) id = l.ids[i];
    }
    library_list_free(&l);
    return id;
}

/* A favourite album split by artist stays a favourite once a scan merges it into
 * a compilation (the review's decision 2): a song by another artist, same title,
 * added later; and a merge that didn't touch a favourite marks nothing. */
static void test_fav_comp_merge(const char *dir)
{
    char music[300], db[300], art[300];
    snprintf(music, sizeof music, "%s/favcomp", dir);
    mkdir(music, 0755);
    CHECK(write_song(music, "Solo", "s.flac", "Solo", "Tapper 72", 1, 2021) == 0);
    CHECK(write_song(music, "Uno", "u1.flac", "Uno", "Tapper 73", 1, 2021) == 0);
    snprintf(db, sizeof db, "%s/favcomp.db", dir);
    snprintf(art, sizeof art, "%s/favcomp-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    int64_t alb = first_id(lib, LIB_ALBUMS, "Tapper 72");
    CHECK(alb > 0 && library_set_fav(lib, LIB_FAV_ALBUM, alb, 1) == 0);
    library_close(lib);
    CHECK(t_db_exec(db, "UPDATE favs SET added=12345") == SQLITE_OK);
    t_sleep_ms(1100);
    CHECK(write_song(music, "Duo", "d.flac", "Duo", "Tapper 72", 2, 2021) == 0);
    CHECK(write_song(music, "Dos", "u2.flac", "Dos", "Tapper 73", 2, 2021) == 0);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 4);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE title='Tapper 72'") == 1);
    alb = first_id(lib, LIB_ALBUMS, "Tapper 72");
    CHECK(alb > 0 && library_fav(lib, LIB_FAV_ALBUM, alb));
    CHECK(library_count(lib, LIB_FAV_ALBUMS, 0) == 1);
    int64_t other = first_id(lib, LIB_ALBUMS, "Tapper 73");                  /* (merged, never a favourite) */
    CHECK(other > 0 && !library_fav(lib, LIB_FAV_ALBUM, other));
    library_close(lib);
    CHECK(t_db_int(db, "SELECT added FROM favs WHERE key LIKE 'various artists%'") == 12345);   /* (when it was marked) */
}

static void test_favs(const char *dir)
{
    char music[300], db[300], art[300], pldir[300];
    snprintf(music, sizeof music, "%s/favs", dir);
    mkdir(music, 0755);
    CHECK(write_song(music, "One", "1.flac", "Ann", "First Light", 1, 2001) == 0);
    CHECK(write_song(music, "One", "2.flac", "Ann", "First Light", 2, 2001) == 0);
    CHECK(write_song(music, "Two", "1.flac", "Bob", "Second Wind", 1, 2002) == 0);
    snprintf(db, sizeof db, "%s/favs.db", dir);
    snprintf(art, sizeof art, "%s/favs-art", dir);
    snprintf(pldir, sizeof pldir, "%s/favs-pl", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    library_set_playlist_dir(lib, pldir);
    int64_t alb = first_id(lib, LIB_ALBUMS, "Second Wind"), ann = first_id(lib, LIB_ARTISTS, "Ann");
    int64_t pl = library_playlist_create(lib, "Road");
    CHECK(alb > 0 && ann > 0 && pl > 0);
    CHECK(library_count(lib, LIB_FAV_ALBUMS, 0) == 0 && !library_fav(lib, LIB_FAV_ALBUM, alb));
    CHECK(library_set_fav(lib, LIB_FAV_ALBUM, alb, 1) == 0 && library_set_fav(lib, LIB_FAV_ARTIST, ann, 1) == 0 &&
          library_set_fav(lib, LIB_FAV_PLAYLIST, pl, 1) == 0);
    CHECK(library_set_fav(lib, LIB_FAV_ALBUM, alb, 1) == 0);                          /* (twice: still one) */
    CHECK(library_set_fav(lib, LIB_FAV_ALBUM, 999999, 1) == -1);                      /* (no such album) */
    CHECK(library_fav(lib, LIB_FAV_ALBUM, alb) && library_fav(lib, LIB_FAV_ARTIST, ann) &&
          library_fav(lib, LIB_FAV_PLAYLIST, pl));
    CHECK(!library_fav(lib, LIB_FAV_ARTIST, first_id(lib, LIB_ARTISTS, "Bob")));
    /* each kind its own list: no song becomes a favourite song, no album an artist's */
    CHECK(library_count(lib, LIB_FAV_ALBUMS, 0) == 1 && library_count(lib, LIB_FAV_ARTISTS, 0) == 1 &&
          library_count(lib, LIB_FAV_PLAYLISTS, 0) == 1 && library_count(lib, LIB_FAVOURITES, 0) == 0);
    lib_list_t l;
    CHECK(library_list(lib, LIB_FAV_ALBUMS, 0, &l) == 1 && l.n == 1 && l.ids[0] == alb);
    library_list_free(&l);
    char m[300], meta[64];
    CHECK(library_row(lib, LIB_FAV_ALBUMS, alb, m, sizeof m, meta, sizeof meta) == 0 && !strcmp(m, "Second Wind") &&
          !strcmp(meta, "Bob"));
    CHECK(library_row(lib, LIB_FAV_ARTISTS, ann, m, sizeof m, meta, sizeof meta) == 0 && !strcmp(m, "Ann"));
    CHECK(library_row(lib, LIB_FAV_PLAYLISTS, pl, m, sizeof m, meta, sizeof meta) == 0 && !strcmp(m, "Road"));
    /* every song of a kind (Menu on Home > Favourites' rows: Play all, Shuffle all...): the
     * albums' and artists' in order, the playlists' each once, the songs as listed */
    {
        lib_list_t ann_t, bob_t, all;
        CHECK(library_list(lib, LIB_ALBUM_TRACKS, first_id(lib, LIB_ALBUMS, "First Light"), &ann_t) == 2);
        CHECK(library_list(lib, LIB_ALBUM_TRACKS, alb, &bob_t) == 1);
        CHECK(library_group_tracks(lib, LIB_FAV_ALBUMS, 0, &all) == 1 && all.ids[0] == bob_t.ids[0]);
        library_list_free(&all);
        CHECK(library_group_tracks(lib, LIB_FAV_ARTISTS, 0, &all) == 2 && all.ids[0] == ann_t.ids[0] &&
              all.ids[1] == ann_t.ids[1]);
        library_list_free(&all);
        CHECK(library_set_fav(lib, LIB_FAV_ARTIST, first_id(lib, LIB_ARTISTS, "Bob"), 1) == 0);
        CHECK(library_group_tracks(lib, LIB_FAV_ARTISTS, 0, &all) == 3 && all.ids[2] == bob_t.ids[0]);   /* (by name) */
        library_list_free(&all);
        CHECK(library_set_fav(lib, LIB_FAV_ARTIST, first_id(lib, LIB_ARTISTS, "Bob"), 0) == 0);
        int64_t road[] = {bob_t.ids[0], ann_t.ids[1], bob_t.ids[0]};             /* (one song twice) */
        CHECK(library_playlist_add(lib, pl, road, 3) >= 0);
        int64_t other = library_playlist_create(lib, "Other");
        int64_t more[] = {ann_t.ids[1], ann_t.ids[0]};
        CHECK(other > 0 && library_playlist_add(lib, other, more, 2) >= 0 && library_set_fav(lib, LIB_FAV_PLAYLIST, other, 1) == 0);
        CHECK(library_group_tracks(lib, LIB_FAV_PLAYLISTS, 0, &all) == 3);        /* "Other" then "Road" (by name): each song once */
        CHECK(all.n == 3 && all.ids[0] == ann_t.ids[1] && all.ids[1] == ann_t.ids[0] && all.ids[2] == bob_t.ids[0]);
        library_list_free(&all);
        CHECK(library_set_fav(lib, LIB_FAV_PLAYLIST, other, 0) == 0 && library_playlist_delete(lib, other) == 0);
        CHECK(library_group_tracks(lib, LIB_FAVOURITES, 0, &all) == 0);           /* (no favourite songs yet) */
        library_list_free(&all);
        library_set_favourite(lib, ann_t.ids[0], 1);
        library_set_favourite(lib, bob_t.ids[0], 1);
        CHECK(library_group_tracks(lib, LIB_FAVOURITES, 0, &all) == 2);
        library_list_free(&all);
        library_set_favourite(lib, ann_t.ids[0], 0);
        library_set_favourite(lib, bob_t.ids[0], 0);
        library_list_free(&ann_t);
        library_list_free(&bob_t);
    }
    /* all the groups made again (new ids): the favourites are found again by their keys */
    CHECK(t_db_exec(db, "DELETE FROM albums; DELETE FROM artists; INSERT OR REPLACE INTO meta VALUES('scan_pending', 2)")
          == SQLITE_OK);
    CHECK(library_scan(lib, music, NULL, NULL) == 3);
    alb = first_id(lib, LIB_ALBUMS, "Second Wind");
    CHECK(alb > 0 && library_fav(lib, LIB_FAV_ALBUM, alb) && library_count(lib, LIB_FAV_ALBUMS, 0) == 1);
    CHECK(library_fav(lib, LIB_FAV_ARTIST, first_id(lib, LIB_ARTISTS, "Ann")));
    /* a playlist renamed stays a favourite; deleted, it's gone from them */
    CHECK(library_playlist_rename(lib, pl, "Long Road") == 0 && library_fav(lib, LIB_FAV_PLAYLIST, pl));
    library_close(lib);
    /* a library made again: the favourites brought over */
    char db2[300];
    snprintf(db2, sizeof db2, "%s/favs2.db", dir);
    lib = library_open(db2, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    CHECK(library_import_counts(lib, db) >= 0);
    CHECK(library_count(lib, LIB_FAV_ALBUMS, 0) == 1 && library_count(lib, LIB_FAV_ARTISTS, 0) == 1);
    CHECK(t_db_int(db2, "SELECT COUNT(*) FROM favs WHERE kind=3") == 1);
    library_close(lib);
    lib = library_open(db, art);
    library_set_playlist_dir(lib, pldir);
    CHECK(lib && library_playlist_delete(lib, pl) == 0 && library_count(lib, LIB_FAV_PLAYLISTS, 0) == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM favs WHERE kind=3") == 0);
    /* unmarked */
    CHECK(library_set_fav(lib, LIB_FAV_ALBUM, alb, 0) == 0 && !library_fav(lib, LIB_FAV_ALBUM, alb));
    library_close(lib);
}

/* Line breaks (and other control characters) in tags: a title "Part one\nPart two" was
 * written into your playlist's file as two lines, and "Part two" read back as an entry not
 * in the library, one more at each edit and scan (review-full-library.md F2). Tags are
 * cleaned as they are read; a row from before that is cleaned as the file is written. */
static void test_playlist_line_breaks(const char *dir)
{
    char music[300], db[300], art[300], pldir[300], path[700];
    snprintf(music, sizeof music, "%s/breaks", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/01.flac", music);
    CHECK(write_flac(path, "Part one\nPart two", "Ann\r\nBee", "Broken\tLines", 1) == 0);
    snprintf(path, sizeof path, "%s/02.flac", music);
    CHECK(write_flac(path, "Plain", "Ann", "Broken\tLines", 2) == 0);
    snprintf(db, sizeof db, "%s/breaks.db", dir);
    snprintf(art, sizeof art, "%s/breaks-art", dir);
    snprintf(pldir, sizeof pldir, "%s/breaks-pl", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    library_set_playlist_dir(lib, pldir);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Part one Part two' AND artist='Ann Bee'"
                       " AND album='Broken Lines'") == 1);
    lib_list_t songs;
    CHECK(library_list(lib, LIB_SONGS, 0, &songs) == 2);
    int64_t pl = library_playlist_create(lib, "Breaks");
    CHECK(pl > 0 && library_playlist_add(lib, pl, songs.ids, songs.n) == 0);
    library_list_free(&songs);
    /* a row from before the tags were cleaned: cleaned in the file */
    CHECK(t_db_exec(db, "UPDATE tracks SET title='Old'||char(10)||'row'||char(13) WHERE title='Plain'") == SQLITE_OK);
    for (int round = 0; round < 3; round++) {
        CHECK(library_playlist_move(lib, pl, 0, +1) == 0);
        CHECK(library_scan(lib, music, NULL, NULL) == 2);
    }
    CHECK(t_db_int(db, "SELECT nmissing FROM playlists WHERE name='Breaks'") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM playlist_missing") == 0);
    snprintf(path, sizeof path, "%s/Breaks.m3u8", pldir);
    char *text = t_slurp(path, NULL);
    CHECK(text != NULL);
    int lines = 0;
    for (char *c = text; c && *c; c++) lines += *c == '\n';
    CHECKF(lines == 6, "%d lines:\n%s", lines, text ? text : "");    /* #EXTM3U, #PLAYLIST, and two lines a song */
    CHECK(text && !strchr(text, '\r') && strstr(text, "Old row "));
    free(text);
    library_close(lib);
}

/* The songs of a playlist in order, as text ("3 1 2": their tracks' numbers), and the
 * positions' check: 0 to n-1, none left out or twice */
static void pl_order(const char *db, int64_t pl, char *out, size_t cap)
{
    char sql[300];
    snprintf(sql, sizeof sql, "SELECT COUNT(*) = MAX(pos) + 1 AND MIN(pos) = 0 FROM playlist_items WHERE playlist_id=%lld",
             (long long)pl);
    CHECK(t_db_int(db, sql) == 1);
    sqlite3 *d = NULL;
    sqlite3_stmt *s = NULL;
    size_t w = 0;
    out[0] = '\0';
    snprintf(sql, sizeof sql, "SELECT t.track FROM playlist_items i JOIN tracks t ON t.id=i.track_id"
             " WHERE i.playlist_id=%lld ORDER BY i.pos", (long long)pl);
    if (sqlite3_open(db, &d) == SQLITE_OK && sqlite3_prepare_v2(d, sql, -1, &s, NULL) == SQLITE_OK)
        while (sqlite3_step(s) == SQLITE_ROW && w + 8 < cap)
            w += (size_t)snprintf(out + w, cap - w, "%s%d", w ? " " : "", sqlite3_column_int(s, 0));
    sqlite3_finalize(s);
    sqlite3_close(d);
}

/* Playlist edits: each one transaction, all or nothing (a move cut between its
 * statements left a song at position -1; a removal renumbered the list a commit a row);
 * a song moved with the wheel has its file written once, when the move ends
 * (review-full-library.md F4). */
static void test_playlist_edits(const char *dir)
{
    char music[300], db[300], art[300], pldir[300], file[400], order[200];
    snprintf(music, sizeof music, "%s/edits", dir);
    mkdir(music, 0755);
    make_album(music, "Five", 5);
    snprintf(db, sizeof db, "%s/edits.db", dir);
    snprintf(art, sizeof art, "%s/edits-art", dir);
    snprintf(pldir, sizeof pldir, "%s/edits-pl", dir);
    snprintf(file, sizeof file, "%s/Edits.m3u8", pldir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 5);
    library_set_playlist_dir(lib, pldir);
    lib_list_t songs;
    CHECK(library_list(lib, LIB_SONGS, 0, &songs) == 5);
    int64_t pl = library_playlist_create(lib, "Edits");
    CHECK(pl > 0 && library_playlist_add(lib, pl, songs.ids, songs.n) == 0);
    library_list_free(&songs);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "1 2 3 4 5");

    /* a move whose last statement fails: nothing moved, no song at -1 */
    CHECK(t_db_exec(db, "CREATE TRIGGER cut BEFORE UPDATE OF pos ON playlist_items WHEN NEW.pos=1"
                        " BEGIN SELECT RAISE(ABORT, 'cut'); END") == SQLITE_OK);
    CHECK(library_playlist_move(lib, pl, 0, +1) == -1);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "1 2 3 4 5");
    /* a removal whose renumbering fails: the song stays */
    CHECK(t_db_exec(db, "DROP TRIGGER cut; CREATE TRIGGER cut BEFORE UPDATE OF pos ON playlist_items"
                        " BEGIN SELECT RAISE(ABORT, 'cut'); END") == SQLITE_OK);
    CHECK(library_playlist_remove(lib, pl, 1) == -1);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "1 2 3 4 5");
    CHECK(t_db_exec(db, "DROP TRIGGER cut") == SQLITE_OK);
    CHECK(library_playlist_remove(lib, pl, 1) == 0);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "1 3 4 5");
    CHECK(t_db_int(db, "SELECT ntracks FROM playlists WHERE name='Edits'") == 4);
    CHECK(library_playlist_remove(lib, pl, 3) == 0 && library_playlist_remove(lib, pl, 0) == 0);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "3 4");
    CHECK(library_playlist_remove(lib, pl, 7) == 0);                   /* (no such place: nothing changes) */
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "3 4");
    int64_t back[] = {0, 0, 0};
    lib_list_t again;
    CHECK(library_list(lib, LIB_SONGS, 0, &again) == 5);
    if (again.n == 5) { back[0] = again.ids[0]; back[1] = again.ids[1]; back[2] = again.ids[4]; }
    library_list_free(&again);
    CHECK(library_playlist_add(lib, pl, back, 3) == 0);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "3 4 1 2 5");

    /* moved with the wheel: the rows at each step, the file once at the end */
    char *before = t_slurp(file, NULL);
    CHECK(library_playlist_move_rows(lib, pl, 4, -1) == 0 && library_playlist_move_rows(lib, pl, 3, -1) == 0 &&
          library_playlist_move_rows(lib, pl, 2, -1) == 0);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "3 5 4 1 2");
    char *during = t_slurp(file, NULL);
    CHECK(before && during && !strcmp(before, during));
    CHECK(t_db_int(db, "SELECT value FROM meta WHERE key='playlist_unsaved'") == pl);
    CHECK(library_playlist_save(lib) == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='playlist_unsaved'") == 0);
    char *after = t_slurp(file, NULL);
    CHECK(after && strstr(after, "Five 5\n") && strstr(after, "Five 3\n") < strstr(after, "Five 5\n") &&
          strstr(after, "Five 5\n") < strstr(after, "Five 4\n"));
    CHECK(library_playlist_save(lib) == 0);                            /* (nothing waiting: nothing done) */
    free(before);
    free(during);
    free(after);
    /* a move left unsaved (the player off before it ended): the next edit writes it first */
    CHECK(library_playlist_move_rows(lib, pl, 0, +1) == 0);
    library_close(lib);
    lib = library_open(db, art);
    library_set_playlist_dir(lib, pldir);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 5);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "5 3 4 1 2");                                     /* (the file not read over the rows) */
    int64_t other = library_playlist_create(lib, "Other");
    CHECK(other > 0 && library_playlist_add(lib, other, back, 1) == 0);
    after = t_slurp(file, NULL);
    CHECK(after && strstr(after, "Five 5\n") < strstr(after, "Five 3\n"));
    free(after);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='playlist_unsaved'") == 0);
    /* positions with a song at -1 and a gap (a move cut in the middle, before its
     * statements were one transaction): the next edit renumbered them for ever,
     * a commit each, as the song after -1 came round again ahead of the walk. Now
     * they are made 0..n-1 first. (The alarm ends the test where it would hang.) */
    alarm(30);
    char sql[200];
    snprintf(sql, sizeof sql, "UPDATE playlist_items SET pos=CASE pos WHEN 0 THEN -1 WHEN 4 THEN 9 ELSE pos END"
             " WHERE playlist_id=%lld", (long long)pl);
    CHECK(t_db_exec(db, sql) == SQLITE_OK);
    CHECK(library_playlist_remove(lib, pl, 1) == 0);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "5 4 1 2");
    CHECK(t_db_exec(db, sql) == SQLITE_OK);                            /* (-1 and a gap again: 3 to 9) */
    CHECK(library_playlist_add(lib, pl, back, 1) == 0 && library_playlist_move_rows(lib, pl, 0, +1) == 0);
    pl_order(db, pl, order, sizeof order);
    CHECK_STR(order, "4 5 1 2 1");
    alarm(0);
    library_close(lib);
}

/* A retagged song keeps its measured levelling: its sound is the same. A song
 * measured and then retagged (a title corrected on the computer) was measured
 * again, minutes of CPU an album; so were the songs the schema 12 upgrade read
 * again (review-full-library.md F6). Not when the sound may have changed (a
 * new length), nor over gains the file now has in its tags. */
static void test_retag_keeps_levelling(const char *dir)
{
    char music[300], db[300], art[300], a[400], b[400], c[400];
    snprintf(music, sizeof music, "%s/retag", dir);
    mkdir(music, 0755);
    snprintf(a, sizeof a, "%s/a.flac", music);
    snprintf(b, sizeof b, "%s/b.flac", music);
    snprintf(c, sizeof c, "%s/c.flac", music);
    CHECK(write_flac(a, "Ay", "Ann", "Retag", 1) == 0 && write_flac(b, "Bee", "Ann", "Retag", 2) == 0 &&
          write_flac(c, "Sea", "Ann", "Retag", 3) == 0);
    snprintf(db, sizeof db, "%s/retag.db", dir);
    snprintf(art, sizeof art, "%s/retag-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    int64_t id;
    char path[700];
    lib_rg_t rg = {.state = 2, .track_gain = -5.5f, .track_peak = 0.75f};
    for (int i = 0; i < 3 && library_rg_next(lib, &id, path, sizeof path) == 0; i++) library_rg_store(lib, id, &rg);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE rg_state=2 AND rg_track=-5.5") == 3);
    /* a: a new title; b: a new title and a new length; c: a new title and gains in its tags */
    struct timeval tv[2] = {{time(NULL) + 60, 0}, {time(NULL) + 60, 0}};
    CHECK(write_flac(a, "Ay Corrected", "Ann", "Retag", 1) == 0 && utimes(a, tv) == 0);
    CHECK(t_write_flac(b, &(t_flac_t){.frames = 4410, .tags = {{"TITLE", "Bee Longer"}, {"ARTIST", "Ann"},
                                                                {"ALBUM", "Retag"}, {"TRACKNUMBER", "2"}}}) == 0 &&
          utimes(b, tv) == 0);
    CHECK(t_write_flac(c, &(t_flac_t){.frames = 441, .tags = {{"TITLE", "Sea Tagged"}, {"ARTIST", "Ann"},
                                                               {"ALBUM", "Retag"}, {"TRACKNUMBER", "3"},
                                                               {"REPLAYGAIN_TRACK_GAIN", "-3.00 dB"}}}) == 0 &&
          utimes(c, tv) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 3);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Ay Corrected' AND rg_state=2 AND rg_track=-5.5"
                       " AND rg_track_peak=0.75") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Bee Longer' AND rg_state=0 AND rg_track IS NULL") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE title='Sea Tagged' AND rg_state=1 AND rg_track=-3") == 1);
    library_close(lib);
}

/* The log (WAL) made small again: after a big write (a first scan's indexes, a
 * migration) it stayed at its peak on the card for as long as the player ran
 * (review-full-library.md F9). Here the big write is another connection's, and
 * the library's next write, once the log has been copied back, cuts it. */
static void test_wal_kept_small(const char *dir)
{
    char music[300], db[300], art[300], wal[320], path[400];
    snprintf(music, sizeof music, "%s/walmusic", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/one.flac", music);
    CHECK(write_flac(path, "One", "Ann", "Wal", 1) == 0);
    snprintf(db, sizeof db, "%s/wal.db", dir);
    snprintf(wal, sizeof wal, "%s-wal", db);
    snprintf(art, sizeof art, "%s/wal-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 1);
    CHECK(t_db_exec(db, "PRAGMA journal_size_limit=-1;"   /* (the SQLite's own default: no limit; Apple's builds cut to 32 KB) */
                        "CREATE TABLE big(b BLOB); INSERT INTO big SELECT zeroblob(1048576) FROM"
                        " (WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 12) SELECT i FROM n);"
                        " DROP TABLE big; PRAGMA wal_checkpoint(RESTART);") == SQLITE_OK);
    long peak = t_file_size(wal);
    CHECKF(peak > 12L << 20, "the log at %ld bytes", peak);
    lib_list_t songs;
    CHECK(library_list(lib, LIB_SONGS, 0, &songs) == 1);
    if (songs.n == 1) library_set_resume(lib, songs.ids[0], 12345);
    library_list_free(&songs);
    /* cut to the library's own limit, 4 MB: not left at 12 MB (the H2's SQLite has no limit of
     * its own), nor cut to 32 KB (the Mac's, which would hide a library that sets none) */
    long after = t_file_size(wal);
    CHECKF(after > 64L << 10 && after <= 4L << 20, "the log at %ld bytes after the next write", after);
    library_close(lib);
}

/* The library's identity (library_identity): made with the database, the same for every
 * connection and after a reopen and a scan, another for another database; one from
 * before it gets one the first time it's asked. (Track ids are a database's own: a
 * queue kept with them can keep this beside them.) */
static void test_identity(const char *dir)
{
    char music[300], db[300], db2[300], art[300], path[400], sql[200];
    snprintf(music, sizeof music, "%s/idmusic", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/one.flac", music);
    CHECK(write_flac(path, "One", "Ann", "Ident", 1) == 0);
    snprintf(db, sizeof db, "%s/id.db", dir);
    snprintf(db2, sizeof db2, "%s/id2.db", dir);
    snprintf(art, sizeof art, "%s/id-art", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib != NULL);
    int64_t id = lib ? library_identity(lib) : 0;
    CHECK(id > 0 && t_db_int(db, "SELECT value FROM meta WHERE key='library_id'") == id);   /* (made with it) */
    library_t *other = library_open(db, art), *reader = lib ? library_open_reader(lib) : NULL;
    CHECK(other && library_identity(other) == id && reader && library_identity(reader) == id);
    library_close(other);
    library_close(reader);
    CHECK(library_scan(lib, music, NULL, NULL) == 1 && library_identity(lib) == id);
    library_close(lib);
    lib = library_open(db, art);
    CHECK(lib && library_identity(lib) == id);
    library_close(lib);
    lib = library_open(db2, art);                                      /* another library */
    int64_t id2 = lib ? library_identity(lib) : 0;
    CHECK(id2 > 0 && id2 != id);
    library_close(lib);
    /* a library from before it: one made when first asked, then kept */
    CHECK(t_db_exec(db, "DELETE FROM meta WHERE key='library_id'") == SQLITE_OK);
    lib = library_open(db, art);
    int64_t id3 = lib ? library_identity(lib) : 0;
    CHECK(id3 > 0 && id3 != id && lib && library_identity(lib) == id3);
    snprintf(sql, sizeof sql, "SELECT COUNT(*) FROM meta WHERE key='library_id' AND value=%lld", (long long)id3);
    CHECK(t_db_int(db, sql) == 1);
    library_close(lib);
}

/* ---- songs moved or renamed keep what was known of them (the review's decision 16) ----
 * A song is known by its path: a folder renamed on a computer lost its songs'
 * plays, skips, favourite, resume place, measured levelling and play log
 * (review-full-library.md F3). A scan matches each song gone to one it added, one
 * to one (the same size, length, codec and file name; or the same title, artist,
 * album and length), and the new song takes the old one's id and all of that.
 * Never when unsure: two copies of a file get nothing. */

/* The id of the song whose path ends in `end` (0: none, or more than one) */
static int64_t mv_id(const char *db, const char *end)
{
    char sql[600];
    snprintf(sql, sizeof sql, "SELECT CASE WHEN COUNT(*)=1 THEN MAX(id) ELSE 0 END FROM tracks WHERE path LIKE '%%/%s'", end);
    return t_db_int(db, sql);
}

/* A column of song id */
static int64_t mv_col(const char *db, int64_t id, const char *col)
{
    char sql[300];
    snprintf(sql, sizeof sql, "SELECT %s FROM tracks WHERE id=%lld", col, (long long)id);
    return t_db_int(db, sql);
}

static int64_t mv_plays(const char *db, int64_t id)
{
    char sql[200];
    snprintf(sql, sizeof sql, "SELECT COUNT(*) FROM plays WHERE track_id=%lld", (long long)id);
    return t_db_int(db, sql);
}

/* A full rebuild of the groups after the scan's changes nothing */
static int mv_groups_right(library_t *lib, const char *db)
{
    char *before = groups_text(db);
    library_test_rebuild_groups(lib);
    char *after = groups_text(db);
    int same = before && after && !strcmp(before, after);
    if (!same && before && after) first_diff("songs moved: groups", before, after);
    sqlite3_free(before);
    sqlite3_free(after);
    return same;
}

static void mv_rename(const char *music, const char *from, const char *to)
{
    char a[700], b[700];
    snprintf(a, sizeof a, "%s/%s", music, from);
    snprintf(b, sizeof b, "%s/%s", music, to);
    CHECKF(rename(a, b) == 0, "%s to %s", from, to);
}

static void mv_remove(const char *music, const char *file)
{
    char a[700];
    snprintf(a, sizeof a, "%s/%s", music, file);
    CHECK(remove(a) == 0);
}

static int mv_stop_at;
static void mv_stop(int done, int total, const char *path, void *ctx)
{
    (void)path;
    if (total > 0 && done >= mv_stop_at) library_scan_cancel(ctx);
}

static void test_moved_songs(const char *dir)
{
    char music[300], db[300], art[300], pldir[300], m3u[400], path[1100];
    snprintf(music, sizeof music, "%s/moved", dir);
    mkdir(music, 0755);
    snprintf(db, sizeof db, "%s/moved.db", dir);
    snprintf(art, sizeof art, "%s/moved-art", dir);
    snprintf(pldir, sizeof pldir, "%s/moved-pl", dir);
    for (int i = 1; i <= 3; i++) {
        char f[16];
        snprintf(f, sizeof f, "%02d.flac", i);
        CHECK(write_song(music, "Abbey Road (1969)", f, "Ann", "Abbey Road", i, 1969) == 0);
    }
    /* a playlist file from a computer, naming a song by the path it has now */
    snprintf(m3u, sizeof m3u, "%s/road.m3u", music);
    FILE *f = fopen(m3u, "wb");
    if (f) {
        fputs("Abbey Road (1969)/03.flac\n", f);
        fclose(f);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    library_set_playlist_dir(lib, pldir);
    int64_t one = mv_id(db, "Abbey Road (1969)/01.flac"), two = mv_id(db, "Abbey Road (1969)/02.flac");
    int64_t three = mv_id(db, "Abbey Road (1969)/03.flac");
    CHECK(one > 0 && two > 0 && three > 0);
    int64_t now = (int64_t)time(NULL);
    library_played(lib, one, 0, now - 100);
    library_played(lib, one, 0, now - 50);
    library_played(lib, two, 1, now - 40);                 /* (a skip) */
    library_set_favourite(lib, one, 1);
    library_set_resume(lib, three, 54321);
    lib_rg_t rg = {.state = 2, .track_gain = -4.5f, .track_peak = 0.5f};
    library_rg_store(lib, one, &rg);
    int64_t pl = library_playlist_create(lib, "Keep");     /* (your own: its file names the songs' paths) */
    int64_t both[2] = {two, one};
    CHECK(pl > 0 && library_playlist_add(lib, pl, both, 2) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 3);       /* (your playlist's file read: nothing changes) */
    {
        lib_list_t l;
        CHECK(library_list(lib, LIB_PLAYLIST_TRACKS, pl, &l) == 2 && l.ids[0] == two && l.ids[1] == one);
        library_list_free(&l);
    }

    /* 1. the folder renamed: the same ids, and all they had */
    mv_rename(music, "Abbey Road (1969)", "Abbey Road");
    CHECK(library_scan(lib, music, NULL, NULL) == 3);
    CHECK(mv_id(db, "Abbey Road/01.flac") == one && mv_id(db, "Abbey Road/02.flac") == two &&
          mv_id(db, "Abbey Road/03.flac") == three);
    CHECK(mv_col(db, one, "play_count") == 2 && mv_col(db, one, "favourite") == 1 && mv_col(db, one, "last_played") == now - 50);
    CHECK(mv_col(db, one, "rg_state") == 2 && t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE rg_track=-4.5") == 1);
    CHECK(mv_col(db, two, "skip_count") == 1 && mv_col(db, three, "resume_ms") == 54321);
    CHECK(mv_plays(db, one) == 2);                         /* (the play log: On repeat) */
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM moved") == 3);
    CHECK(library_count(lib, LIB_FAVOURITES, 0) == 1);
    CHECK(library_track_old_path(lib, three, 0, path, sizeof path) == 0 && strstr(path, "Abbey Road (1969)/03.flac") &&
          library_track_old_path(lib, three, 1, path, sizeof path) == -1);
    {
        lib_list_t l;                                       /* your playlist, its file naming the old paths */
        CHECK(library_list(lib, LIB_PLAYLIST_TRACKS, pl, &l) == 2 && l.ids[0] == two && l.ids[1] == one);
        library_list_free(&l);
    }
    /* the computer's playlist names the old path: the song found by it */
    CHECK(t_db_int(db, "SELECT ntracks*10+nmissing FROM playlists WHERE name='road'") == 10);
    snprintf(path, sizeof path, "SELECT track_id FROM playlist_items WHERE playlist_id=(SELECT id FROM playlists WHERE name='road')");
    CHECK(t_db_int(db, path) == three);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='scan_new_from'") == 0);
    CHECK(mv_groups_right(lib, db));
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM albums WHERE ntracks>0") == 1);

    /* 2. a file renamed: found by its tags */
    mv_rename(music, "Abbey Road/02.flac", "Abbey Road/Something.flac");
    CHECK(library_scan(lib, music, NULL, NULL) == 3);
    CHECK(mv_id(db, "Abbey Road/Something.flac") == two && mv_col(db, two, "skip_count") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM moved") == 4);
    CHECK(mv_groups_right(lib, db));
    /* and back where it was: its path no longer an old one */
    mv_rename(music, "Abbey Road/Something.flac", "Abbey Road/02.flac");
    CHECK(library_scan(lib, music, NULL, NULL) == 3);
    CHECK(mv_id(db, "Abbey Road/02.flac") == two && mv_col(db, two, "skip_count") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM moved WHERE path LIKE '%/Abbey Road/02.flac'") == 0);
    {
        lib_list_t l;                                       /* (your playlist still has it, a scan of changes later) */
        CHECK(library_list(lib, LIB_PLAYLIST_TRACKS, pl, &l) == 2 && l.ids[0] == two && l.ids[1] == one);
        library_list_free(&l);
    }
    CHECK(t_db_int(db, "SELECT ntracks*10+nmissing FROM playlists WHERE name='road'") == 10);

    /* 3. two copies of a song where there was one: neither is sure to be it, nothing moves */
    CHECK(write_song(music, "Twin", "t.flac", "Bea", "Pairs", 1, 0) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 4);
    int64_t twin = mv_id(db, "Twin/t.flac");
    library_played(lib, twin, 0, now - 30);
    mv_remove(music, "Twin/t.flac");
    CHECK(write_song(music, "Copy A", "t.flac", "Bea", "Pairs", 1, 0) == 0 &&
          write_song(music, "Copy B", "t.flac", "Bea", "Pairs", 1, 0) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 5);
    int64_t ca = mv_id(db, "Copy A/t.flac"), cb = mv_id(db, "Copy B/t.flac");
    CHECK(ca > 0 && cb > 0 && ca != twin && cb != twin);
    CHECK(mv_col(db, ca, "play_count") + mv_col(db, cb, "play_count") == 0 && mv_plays(db, twin) == 0);
    /* ...nor one where there were two */
    library_played(lib, ca, 0, now - 20);
    library_played(lib, cb, 0, now - 10);
    mv_remove(music, "Copy A/t.flac");
    mv_remove(music, "Copy B/t.flac");
    CHECK(write_song(music, "Copy C", "t.flac", "Bea", "Pairs", 1, 0) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 4);
    int64_t cc = mv_id(db, "Copy C/t.flac");
    CHECK(cc > 0 && cc != ca && cc != cb && mv_col(db, cc, "play_count") == 0);
    CHECK(mv_groups_right(lib, db));

    /* 4. moved to another folder and its tags edited (another size): by its title, artist,
     * album and length; edited where those are (a new title), it is another song */
    snprintf(path, sizeof path, "%s/Edit", music);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/Edit/e.flac", music);
    CHECK(write_flac_tags(path, "Elsewhere", "Cy", NULL, "Edits", NULL, NULL, 2001, 1) == 0);
    snprintf(path, sizeof path, "%s/Edit/f.flac", music);
    CHECK(write_flac_tags(path, "Fixed", "Cy", NULL, "Edits", NULL, NULL, 2001, 2) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 6);
    int64_t e = mv_id(db, "Edit/e.flac"), fx = mv_id(db, "Edit/f.flac");
    library_played(lib, e, 0, now - 5);
    library_played(lib, e, 0, now - 4);
    library_played(lib, fx, 0, now - 3);
    library_set_favourite(lib, fx, 1);
    int64_t size_e = mv_col(db, e, "size");
    mv_remove(music, "Edit/e.flac");
    mv_remove(music, "Edit/f.flac");
    snprintf(path, sizeof path, "%s/Edited", music);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/Edited/e.flac", music);
    CHECK(write_flac_tags(path, "Elsewhere", "Cy", NULL, "Edits", "Ambient", "Dee", 2002, 1) == 0);
    snprintf(path, sizeof path, "%s/Edited/f.flac", music);
    CHECK(write_flac_tags(path, "Fixed (Remastered)", "Cy", NULL, "Edits", NULL, NULL, 2001, 2) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 6);
    CHECK(mv_id(db, "Edited/e.flac") == e && mv_col(db, e, "play_count") == 2 && mv_col(db, e, "size") != size_e);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE genre='Ambient' AND year=2002") == 1);   /* (its new tags) */
    int64_t fy = mv_id(db, "Edited/f.flac");
    CHECK(fy > 0 && fy != fx && mv_col(db, fy, "play_count") == 0 && mv_col(db, fy, "favourite") == 0);
    CHECK(mv_plays(db, fx) == 0);
    CHECK(mv_groups_right(lib, db));

    /* 5. a scan stopped part way through the songs of a folder renamed, a new one played
     * meanwhile: the next scan finds them all, the new one's play added to the old's */
    for (int i = 1; i <= 40; i++) {
        char fn[16];
        snprintf(fn, sizeof fn, "%02d.flac", i);
        CHECK(write_song(music, "Many", fn, "Dot", "Lots", i, 0) == 0);
    }
    CHECK(library_scan(lib, music, NULL, NULL) == 46);
    int64_t first = mv_id(db, "Many/01.flac"), last = mv_id(db, "Many/40.flac");
    library_played(lib, first, 0, now - 2);
    library_played(lib, last, 0, now - 2);
    mv_rename(music, "Many", "Many More");
    mv_stop_at = 20;                                       /* (told every 25 files: stopped after the 26th) */
    CHECK(library_scan(lib, music, mv_stop, lib) == -1);
    int64_t early = mv_id(db, "Many More/01.flac");
    CHECKF(early > 0 && early != first && t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='scan_new_from'") == 1,
           "stopped: new %lld", (long long)early);
    library_played(lib, early, 0, now - 1);
    CHECK(library_scan(lib, music, NULL, NULL) == 46);
    CHECK(mv_id(db, "Many More/01.flac") == first && mv_col(db, first, "play_count") == 2 && mv_plays(db, first) == 2);
    CHECK(mv_id(db, "Many More/40.flac") == last && mv_col(db, last, "play_count") == 1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%/Many More/%'") == 40 &&
          t_db_int(db, "SELECT COUNT(*) FROM tracks WHERE path LIKE '%/Many/%'") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM plays WHERE track_id NOT IN (SELECT id FROM tracks)") == 0);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM meta WHERE key='scan_new_from'") == 0);
    CHECK(mv_groups_right(lib, db));

    /* the old paths of songs that are gone go with them */
    mv_remove(music, "Abbey Road/03.flac");
    CHECK(library_scan(lib, music, NULL, NULL) == 45);
    CHECK(library_track_old_path(lib, three, 0, path, sizeof path) == -1);
    CHECK(t_db_int(db, "SELECT COUNT(*) FROM moved WHERE id NOT IN (SELECT id FROM tracks)") == 0);
    library_close(lib);
}

/* A play while the clock isn't set yet (no clock of its own until Wi-Fi gives
 * the time: 1970 and the time since it started): counted, its song's last
 * play left as it was (it was 1970), nothing in the log at a time it wasn't */
static void test_played_unset_clock(const char *dir)
{
    char music[300], db[300], art[300];
    snprintf(music, sizeof music, "%s/clock-music", dir);
    snprintf(db, sizeof db, "%s/clock.db", dir);
    snprintf(art, sizeof art, "%s/clock-art", dir);
    mkdir(music, 0755);
    CHECK(write_song(music, "Clock", "01.flac", "Ann", "Clock", 1, 2001) == 0);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 1);
    int64_t id = mv_id(db, "Clock/01.flac"), now = (int64_t)time(NULL);
    library_played(lib, id, 0, now - 100);
    CHECK(mv_col(db, id, "play_count") == 1 && mv_col(db, id, "last_played") == now - 100 && mv_plays(db, id) == 1);
    library_played(lib, id, 0, 1000);                      /* (1970: 17 minutes after it started) */
    library_played(lib, id, 0, 0);
    CHECKF(mv_col(db, id, "play_count") == 3 && mv_col(db, id, "last_played") == now - 100 && mv_plays(db, id) == 1,
           "plays while the clock wasn't set: %lld plays, last %lld, %lld logged", (long long)mv_col(db, id, "play_count"),
           (long long)mv_col(db, id, "last_played"), (long long)mv_plays(db, id));
    library_played(lib, id, 1, 1000);                      /* (a skip: counted as before) */
    CHECK(mv_col(db, id, "skip_count") == 1);

    /* A play that can't be written (here its log's table gone; a full or
     * read-only card the same): none of it, and said in the log, once */
    CHECK(t_db_exec(db, "DROP TABLE plays") == SQLITE_OK);
    char said[300];
    snprintf(said, sizeof said, "%s/clock-said.txt", dir);
    fflush(stderr);
    int keep = dup(2), fd = open(said, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(keep >= 0 && fd >= 0 && dup2(fd, 2) == 2);
    close(fd);
    library_played(lib, id, 0, now - 10);
    library_played(lib, id, 0, now - 5);
    fflush(stderr);
    dup2(keep, 2);
    close(keep);
    CHECKF(mv_col(db, id, "play_count") == 3 && mv_col(db, id, "last_played") == now - 100,
           "a play not written: %lld plays, last %lld", (long long)mv_col(db, id, "play_count"),
           (long long)mv_col(db, id, "last_played"));
    char text[2000] = "";
    FILE *f = fopen(said, "r");
    if (f) { text[fread(text, 1, sizeof text - 1, f)] = '\0'; fclose(f); }
    const char *one = strstr(text, "not written");
    CHECKF(one && !strstr(one + 1, "not written"), "the log said: %s", text);
    library_close(lib);
}

int main(void)
{
    char dir[200];
    t_mkdtemp(dir, sizeof dir, "fathom-test-scan");
    test_played_unset_clock(dir);
    test_moved_songs(dir);
    test_playlist_edits(dir);
    test_retag_keeps_levelling(dir);
    test_wal_kept_small(dir);
    test_identity(dir);
    test_playlist_line_breaks(dir);
    test_open_and_levelling(dir);
    test_scans(dir);
    test_playlist_during_scan(dir);
    test_quick_listing(dir);
    test_groups_where_changed(dir);
    test_bulk_load(dir);
    test_groups_as_added(dir);
    test_known_files(dir);
    test_known_sheets(dir);
    test_known_sheet_away(dir);
    test_list_rounds(dir);
    test_list_rounds_stopped(dir);
    test_list_rounds_again(dir);
    test_list_rounds_failed(dir);
    test_list_rounds_sheets(dir);
    test_list_rounds_covers(dir);
    test_died_on(dir);
    test_died_side_by_side(dir);
    test_retry_unread(dir);
    test_progress_told(dir);
    test_reset_on(dir);
    test_playlist_unread(dir);
    test_folder_counts_again(dir);
    test_unread_is_not_gone(dir);
    test_groups_stopped(dir);
    test_playlists_stopped(dir);
    test_check_and_import(dir);
    test_compilation(dir);
    test_compilation_resumed(dir);
    test_first_stopped_covers(dir);
    test_folders_resumed(dir);
    test_compilation_judged(dir);
    test_compilation_sheet(dir);
    test_cue_guessed_mp3(dir);
    test_compilation_unflagged(dir);
    test_mp3_read_again(dir);
    test_long_artist(dir);
    test_favs(dir);
    test_fav_comp_merge(dir);
    if (!t_fails) t_rm_rf(dir);                    /* (kept when something failed, to look at) */
    return t_result();
}
