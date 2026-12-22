/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE   /* strcasestr (glibc, musl) */
#include "library.h"
#include "core/thread.h"
#include "library/library_int.h"
#include "core/fsafe.h"
#include "core/clock.h"
#include "core/hash.h"
#include "core/mem.h"
#include "core/path.h"
#include "core/rng.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#include <sqlite3.h>

#include "core/lang.h"
#include "library/artdec.h"
#include "library/cue.h"
#include "library/fatwalk.h"
#include "library/keys.h"
#include "library/scripts.h"
#include "library/playlist.h"
#include "library/reader.h"
#include "library/tags.h"

#ifndef FATHOM_SQLITE_CACHE
#define FATHOM_SQLITE_CACHE "-2000"   /* KiB; the H2 build uses less */
#endif

/* Every connection's own settings. */
static const char *PRAGMAS =
    "PRAGMA journal_mode=WAL;"
    /* WAL with NORMAL: no flush to the card at every commit (a play count, a
     * favourite); a power cut can lose the last commits, never the database */
    "PRAGMA synchronous=NORMAL;"
    LIB_WAL_LIMIT_PRAGMA
    "PRAGMA cache_size=" FATHOM_SQLITE_CACHE ";";

/* The first schema; what came later is added by migrate(). */
static const char *SCHEMA =
    "CREATE TABLE IF NOT EXISTS tracks("
    " id INTEGER PRIMARY KEY, path TEXT UNIQUE NOT NULL, mtime INTEGER, size INTEGER,"
    " title TEXT, artist TEXT, album_artist TEXT, album TEXT, genre TEXT,"
    " year INTEGER, disc INTEGER, track INTEGER, codec TEXT, rate INTEGER, bits INTEGER,"
    " channels INTEGER, duration_ms INTEGER, has_pic INTEGER,"
    " album_id INTEGER, artist_id INTEGER,"
    " last_played INTEGER DEFAULT 0, play_count INTEGER DEFAULT 0, skip_count INTEGER DEFAULT 0,"
    " seen INTEGER DEFAULT 1, favourite INTEGER DEFAULT 0, resume_ms INTEGER DEFAULT 0);"
    "CREATE TABLE IF NOT EXISTS albums("
    " id INTEGER PRIMARY KEY, key TEXT UNIQUE NOT NULL, title TEXT, sort TEXT,"
    " artist_id INTEGER, year INTEGER, dir TEXT, first_track INTEGER, ntracks INTEGER,"
    " art INTEGER DEFAULT 0);"
    "CREATE TABLE IF NOT EXISTS artists("
    " id INTEGER PRIMARY KEY, key TEXT UNIQUE NOT NULL, name TEXT, sort TEXT, nalbums INTEGER DEFAULT 0);"
    "CREATE TABLE IF NOT EXISTS credits("
    " artist_id INTEGER NOT NULL, track_id INTEGER NOT NULL, PRIMARY KEY(artist_id, track_id));"
    "CREATE INDEX IF NOT EXISTS credits_track ON credits(track_id);"
    "CREATE TABLE IF NOT EXISTS playlists("
    " id INTEGER PRIMARY KEY, path TEXT UNIQUE NOT NULL, name TEXT, sort TEXT,"
    " ntracks INTEGER DEFAULT 0, nmissing INTEGER DEFAULT 0, seen INTEGER DEFAULT 1);"
    "CREATE TABLE IF NOT EXISTS playlist_items("
    " playlist_id INTEGER NOT NULL, pos INTEGER NOT NULL, track_id INTEGER NOT NULL,"
    " PRIMARY KEY(playlist_id, pos));"
    /* favourite albums, artists and playlists (lib_fav_t), by what stays across rescans: an
     * album's key, an artist's key, a playlist's path; and when (songs: tracks.favourite) */
    "CREATE TABLE IF NOT EXISTS favs(kind INTEGER NOT NULL, key TEXT NOT NULL, added INTEGER,"
    " PRIMARY KEY(kind, key)) WITHOUT ROWID;"
    /* a playlist's entries not in the library when it was read: written back with it, not lost */
    "CREATE TABLE IF NOT EXISTS playlist_missing("
    " playlist_id INTEGER NOT NULL, pos INTEGER NOT NULL, path TEXT NOT NULL, info TEXT, secs INTEGER,"
    " PRIMARY KEY(playlist_id, pos));"
    /* the paths a song had before a scan found it moved or renamed (library_moves.c): a
     * playlist file naming one finds it, and the saved queue's check of its songs */
    "CREATE TABLE IF NOT EXISTS moved(path TEXT PRIMARY KEY, id INTEGER NOT NULL) WITHOUT ROWID;"
    "CREATE INDEX IF NOT EXISTS moved_id ON moved(id);"
    "CREATE INDEX IF NOT EXISTS tracks_album ON tracks(album_id, disc, track);"
    "CREATE INDEX IF NOT EXISTS tracks_title ON tracks(title COLLATE NOCASE);"

    "CREATE INDEX IF NOT EXISTS albums_artist ON albums(artist_id, year);";

static void meta_set(sqlite3 *db, const char *key, int v);
static int bulk_end(library_t *lib);

sqlite3_stmt *prep(sqlite3 *db, const char *sql)
{
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &s, NULL) != SQLITE_OK) {
        fprintf(stderr, "library: %s\n  in: %s\n", sqlite3_errmsg(db), sql);
        return NULL;
    }
    return s;
}

/* A query's one number (its first row's first column), ?1 bound to `bind` if
 * it has one: `otherwise` when it gives no row or can't be run (said by prep). */
int64_t db_int(sqlite3 *db, const char *sql, int64_t bind, int64_t otherwise)
{
    sqlite3_stmt *s = prep(db, sql);
    if (!s) return otherwise;
    sqlite3_bind_int64(s, 1, bind);
    int64_t v = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : otherwise;
    sqlite3_finalize(s);
    return v;
}

int64_t get_int_col(library_t *lib, const char *sql, int64_t id) { return db_int(lib->db, sql, id, 0); }

/* A query's one text (its first row's first column, ?1 = id) into out: 0, or
 * -1 with out "" when it gives no row, an empty text, or can't be run. */
int db_text(sqlite3 *db, const char *sql, int64_t id, char *out, size_t cap)
{
    sqlite3_stmt *s = prep(db, sql);
    out[0] = '\0';
    if (!s) return -1;
    sqlite3_bind_int64(s, 1, id);
    if (sqlite3_step(s) == SQLITE_ROW) copy_col(s, 0, out, cap);
    sqlite3_finalize(s);
    return out[0] ? 0 : -1;
}

/* A statement run once with ?1 = v and ?2 = id (0, or -1: it couldn't be run or didn't end well) */
int set_int_col(library_t *lib, const char *sql, int64_t id, int64_t v)
{
    sqlite3_stmt *s = prep(lib->db, sql);
    if (!s) return -1;
    sqlite3_bind_int64(s, 1, v);
    sqlite3_bind_int64(s, 2, id);
    int rc = sqlite3_step(s) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(s);
    return rc;
}

/* ...and one with ?1 = id alone */
int db_run_id(sqlite3 *db, const char *sql, int64_t id)
{
    sqlite3_stmt *s = prep(db, sql);
    if (!s) return -1;
    sqlite3_bind_int64(s, 1, id);
    int rc = sqlite3_step(s) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(s);
    return rc;
}

void copy_col(sqlite3_stmt *s, int col, char *out, size_t cap)
{
    const unsigned char *t = sqlite3_column_text(s, col);
    snprintf(out, cap, "%s", t ? (const char *)t : "");
}

/* Room for one more item in an array of n (room for *cap, each `size` bytes;
 * doubled when full, `first` to begin with). The array, which may have moved:
 * NULL when there is no memory for it, and it is then as it was. */
void *vec_room(void *v, int n, int *cap, int first, size_t size)
{
    if (n < *cap) return v;
    int nc = *cap ? *cap * 2 : first;
    void *nv = realloc(v, (size_t)nc * size);
    if (nv) *cap = nc;
    return nv;
}

/* An id onto the end of an array of *n ids (room as vec_room keeps it: *cap,
 * `first`): 0, or -1 without memory, the array then as it was (what follows
 * from that is each caller's own). */
int ids_push(int64_t **v, int *n, int *cap, int first, int64_t id)
{
    int64_t *nv = vec_room(*v, *n, cap, first, sizeof **v);
    if (!nv) return -1;
    *v = nv;
    nv[(*n)++] = id;
    return 0;
}

/* The folder a file is in, from its path (NULL: ""), into dir: 1, or 0 for a
 * path with no '/' in it (dir is then the path). */
int dir_of(const char *path, char *dir, size_t cap)
{
    snprintf(dir, cap, "%s", path ? path : "");
    char *slash = strrchr(dir, '/');
    if (slash) *slash = '\0';
    return slash != NULL;
}

int g_no_comp_merge;

/* Bring a database from `version` up to LIB_SCHEMA_V. */
/* How far an upgrade has got (library_set_upgrade_progress) */
static void (*g_up_cb)(int done, int total, void *ctx);
static void *g_up_ctx;
static int g_up_done, g_up_total;

void library_set_upgrade_progress(void (*cb)(int done, int total, void *ctx), void *ctx)
{
    g_up_cb = cb;
    g_up_ctx = ctx;
}

static void (*g_before_upgrade)(int from);

void library_set_before_upgrade(void (*fn)(int from)) { g_before_upgrade = fn; }

static void up_tick(void)
{
    if (g_up_cb) g_up_cb(++g_up_done, g_up_total, g_up_ctx);
}

/* 16's index: what a list's rows show of a song (INDEXES_7_8, library_open) */
#define TRACKS_ROW_SQL "CREATE INDEX IF NOT EXISTS tracks_row ON tracks(id, title, duration_ms, album_id, artist)"

/* 7: what each list, smart playlist and Shuffle all reads, found from an
 * index (most covering: the table's rows, ~640 bytes each, not read at all);
 * library_check_plans() and test_scan keep it so. (No ANALYZE: its statistics
 * would make the plans depend on the library's data.) 8: an artist's songs
 * (the groups rebuilt only where songs changed). One at a time: each a step
 * of the upgrade's progress. */
static const char *const INDEXES_7_8[] = {
    "CREATE INDEX IF NOT EXISTS tracks_order ON tracks(sort, title COLLATE NOCASE)",
    "CREATE INDEX IF NOT EXISTS tracks_fav_order ON tracks(sort, title COLLATE NOCASE) WHERE favourite=1",
    "CREATE INDEX IF NOT EXISTS tracks_fav_last ON tracks(last_played) WHERE favourite=1",
    "CREATE INDEX IF NOT EXISTS tracks_last ON tracks(last_played)",
    "CREATE INDEX IF NOT EXISTS tracks_played ON tracks(last_played) WHERE play_count>0",
    "CREATE INDEX IF NOT EXISTS tracks_most ON tracks(play_count DESC, last_played DESC) WHERE play_count>0",
    "CREATE INDEX IF NOT EXISTS tracks_skipped ON tracks(skip_count DESC, sort) WHERE skip_count>=2",
    "CREATE INDEX IF NOT EXISTS tracks_unplayed ON tracks(album_id, disc, track) WHERE play_count=0 AND skip_count=0",
    "CREATE INDEX IF NOT EXISTS tracks_added ON tracks(album_id, mtime)",
    "CREATE INDEX IF NOT EXISTS tracks_tags_v ON tracks(tags_v)",
    "CREATE INDEX IF NOT EXISTS tracks_shuffle ON tracks(album_id, disc, track, artist_id, duration_ms, last_played, play_count, skip_count, genre, title)",
    "DROP INDEX IF EXISTS tracks_genre",
    "CREATE INDEX IF NOT EXISTS tracks_genre_album ON tracks(genre_id, album_id)",
    "DROP INDEX IF EXISTS tracks_composer",
    "CREATE INDEX IF NOT EXISTS tracks_composer_album ON tracks(composer_id, album_id)",
    "DROP INDEX IF EXISTS albums_sort",
    "CREATE INDEX IF NOT EXISTS albums_order ON albums(sort, year)",
    "CREATE INDEX IF NOT EXISTS tracks_artist ON tracks(artist_id)",
    "CREATE INDEX IF NOT EXISTS tracks_search ON tracks(search)",       /* (9: what a search reads) */
    /* (16: what a list's rows show of a song, read by id as the wheel turns, from an index of
     * ~60 bytes a song instead of the table's ~640-byte rows: with 50,000 songs the table is
     * 32 MB, so each row looked up was a page read from the card; INDEXED BY in library_open,
     * as SQLite looks a row up by its id in the table itself) */
    TRACKS_ROW_SQL,
};

static void migrate(library_t *lib, int version)
{
    g_up_done = 0;
    g_up_total = 4 + (int)(sizeof INDEXES_7_8 / sizeof *INDEXES_7_8) + (version < 10);   /* (10: the sort keys again) */
    /* columns added after the first release of the schema (errors: already there) */
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN favourite INTEGER DEFAULT 0", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN resume_ms INTEGER DEFAULT 0", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE playlists ADD COLUMN writable INTEGER DEFAULT 0", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE playlists ADD COLUMN mtime INTEGER", NULL, NULL, NULL);   /* (its file's, when read) */
    sqlite3_exec(lib->db, "ALTER TABLE playlists ADD COLUMN size INTEGER", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN search TEXT", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE albums ADD COLUMN search TEXT", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE albums ADD COLUMN art_sig INTEGER DEFAULT 0", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE artists ADD COLUMN search TEXT", NULL, NULL, NULL);
    /* volume levelling: rg_state 0 = not done yet, 1 = from tags, 2 = measured, 3 = couldn't */
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN rg_state INTEGER DEFAULT 0", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN rg_track REAL", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN rg_track_peak REAL", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN rg_album REAL", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN rg_album_peak REAL", NULL, NULL, NULL);
    /* albums each artist is credited on (Artists); 0 = an album artist only */
    int had_credits = sqlite3_exec(lib->db, "ALTER TABLE artists ADD COLUMN ncredit_albums INTEGER DEFAULT 0",
                                   NULL, NULL, NULL) != SQLITE_OK;
    /* Songs sort by songkey(title) (leading punctuation skipped): a column, filled
     * here for libraries from before it and after each scan that changes tracks.
     * Albums from before punctuation was skipped get their new sort too. */
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN sort TEXT", NULL, NULL, NULL);
    sqlite3_exec(lib->db,
        "UPDATE tracks SET sort=songkey(COALESCE(title,'')) WHERE sort IS NULL;"
        "UPDATE albums SET sort=sortkey(COALESCE(title,'')) WHERE sort IS NOT sortkey(COALESCE(title,''));",
        NULL, NULL, NULL);
    up_tick();
    /* Genres, Composers, Years, Folders: their groups, rebuilt with the others */
    sqlite3_exec(lib->db,
        "CREATE TABLE IF NOT EXISTS genres(id INTEGER PRIMARY KEY, name TEXT UNIQUE COLLATE NOCASE, sort TEXT,"
        " nalbums INTEGER DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS composers(id INTEGER PRIMARY KEY, name TEXT UNIQUE COLLATE NOCASE, sort TEXT,"
        " nalbums INTEGER DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS folders(id INTEGER PRIMARY KEY, path TEXT UNIQUE NOT NULL, parent INTEGER,"
        " name TEXT, sort TEXT, ntracks INTEGER DEFAULT 0, seen INTEGER DEFAULT 1);"
        "CREATE INDEX IF NOT EXISTS folders_parent ON folders(parent, sort);",
        NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN genre_id INTEGER", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN composer_id INTEGER", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN folder_id INTEGER", NULL, NULL, NULL);
    sqlite3_exec(lib->db, "CREATE INDEX IF NOT EXISTS tracks_folder ON tracks(folder_id)", NULL, NULL, NULL);

    /* tags_v: which of the tags read later than the first schema a track has
     * (1: the composer; 2: and a CUE sheet looked for in them, which only
     * FLAC, WavPack and APE files are read again for); the next scan reads
     * them from the files that lack them, changing nothing else (not the
     * measured volume levelling) */
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN tags_v INTEGER DEFAULT 0", NULL, NULL, NULL);
    /* CUE sheets (cue.h): a track's number in its file's sheet (0: a file of
     * its own); `cues` holds the files that aren't tracks themselves, so a
     * scan can tell nothing changed without reading them: every .cue found
     * (kind 0; nfiles: how many of its files it splits), and each music file
     * split into tracks by a .cue (kind 1, `sheet` its path) or by the sheet
     * in its own tags (kind 2); and a music file whose tags can't be read
     * (kind 3: not read again while it's the same, and the fast walk still
     * finds everything it lists in the library). */
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN cue INTEGER DEFAULT 0", NULL, NULL, NULL);
    sqlite3_exec(lib->db,
        "CREATE TABLE IF NOT EXISTS cues(path TEXT PRIMARY KEY, mtime INTEGER, size INTEGER, kind INTEGER,"
        " sheet TEXT, nfiles INTEGER DEFAULT 0, seen INTEGER DEFAULT 1);"
        "CREATE INDEX IF NOT EXISTS cues_sheet ON cues(sheet);",
        NULL, NULL, NULL);
    int had_composer = sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN composer TEXT", NULL, NULL, NULL) != SQLITE_OK;
    sqlite3_exec(lib->db, "ALTER TABLE tracks ADD COLUMN comp INTEGER DEFAULT 0", NULL, NULL, NULL);   /* (17: below) */
    /* Groups worked out again once (no rescan) for a library from before
     * Genres, Folders... (no composer column), before credits, or before
     * album keys took the album artist's key (user_version 2: "X feat. Y" and
     * "The X" no longer split an album), or before names followed their tags'
     * spelling (4) */
    int regroup = 0;                             /* (1: it stopped part way: none of it kept, the next scan's to do) */
    if (!had_composer || !had_credits || version < 4) {   /* (4: names spelled as tagged now) */
        sqlite3_exec(lib->db, "BEGIN", NULL, NULL, NULL);
        regroup = rebuild_groups(lib) != 0;
        sqlite3_exec(lib->db, regroup ? "ROLLBACK" : "PRAGMA user_version=4; COMMIT", NULL, NULL, NULL);
    }
    /* 3: covers' signatures cover found covers too, and images' dates: noted
     * afresh at the next scan (a found cover kept as it is) */
    if (version < 3) sqlite3_exec(lib->db, "UPDATE albums SET art_sig=0", NULL, NULL, NULL);
    up_tick();
    index_search(lib, version < 9 ? 0 : 1);      /* (9: every key written afresh, as it is now) */
    up_tick();
    /* 5: levelling's next track found by an index (a pass over the library
     * re-read every track measured so far, for each one), and a scan's note
     * of work it left (meta: library_scan) */
    sqlite3_exec(lib->db,
        "CREATE INDEX IF NOT EXISTS tracks_rg_todo ON tracks(id) WHERE rg_state=0;"
        "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value INTEGER);",
        NULL, NULL, NULL);
    if (regroup) meta_set(lib->db, "scan_pending", 2);
    /* the play log: when each song was played (On repeat), a year of it */
    sqlite3_exec(lib->db,
        "CREATE TABLE IF NOT EXISTS plays(track_id INTEGER NOT NULL, at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS plays_at ON plays(at);",
        NULL, NULL, NULL);
    up_tick();
    for (size_t i = 0; i < sizeof INDEXES_7_8 / sizeof *INDEXES_7_8; i++) {
        sqlite3_exec(lib->db, INDEXES_7_8[i], NULL, NULL, NULL);
        up_tick();
    }
    /* 10: names sort with accents off their Latin letters (É among the E's, not after Z):
     * every sort key written again, once; the rows whose key is the same left as they are */
    if (version < 10) {
        sqlite3_exec(lib->db,
            "BEGIN;"
            "UPDATE tracks SET sort=songkey(COALESCE(title,'')) WHERE sort IS NOT songkey(COALESCE(title,''));"
            "UPDATE albums SET sort=sortkey(COALESCE(title,'')) WHERE sort IS NOT sortkey(COALESCE(title,''));"
            "UPDATE artists SET sort=sortkey(sort) WHERE sort IS NOT sortkey(sort);"
            "UPDATE folders SET sort=sortkey(COALESCE(name,'')) WHERE sort IS NOT sortkey(COALESCE(name,''));",
            NULL, NULL, NULL);
        sqlite3_stmt *q = prep(lib->db, "SELECT id, path FROM playlists");
        sqlite3_stmt *u = prep(lib->db, "UPDATE playlists SET sort=?1 WHERE id=?2 AND sort IS NOT ?1");
        while (q && u && sqlite3_step(q) == SQLITE_ROW) {
            char sort[300];
            const char *path = (const char *)sqlite3_column_text(q, 1);
            playlist_sort_key(path ? path : "", sort, sizeof sort);
            sqlite3_reset(u);
            sqlite3_bind_text(u, 1, sort, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(u, 2, sqlite3_column_int64(q, 0));
            sqlite3_step(u);
        }
        sqlite3_finalize(q);
        sqlite3_finalize(u);
        sqlite3_exec(lib->db, "COMMIT", NULL, NULL, NULL);
        up_tick();
    }
    /* 11: a playlist's entries not in the library kept (playlist_missing, in SCHEMA): its file read
     * again at the next scan to note them (until then, the player doesn't write over one that has some) */
    if (version < 11) sqlite3_exec(lib->db, "UPDATE playlists SET mtime=0 WHERE nmissing>0", NULL, NULL, NULL);
    /* 12: the compilation flag read (tags.h: a compilation's songs one album, "Various Artists"): the
     * songs that may be one split by artist (no album artist of their own, or their artist's name
     * there, on an album whose title another album has too) read again at the next scan, which
     * the listing being as it was no longer settles. Not the whole library: with 50,000 songs,
     * minutes of reading. A library 0.24.1 has had (its meta comp_read, at schema 10) has been read
     * again already: not twice. */
    if (version < 12 && db_int(lib->db, "SELECT value FROM meta WHERE key='comp_read'", 0, 0) != 1)
        sqlite3_exec(lib->db,
            "UPDATE tracks SET mtime=0 WHERE cue=0"
            " AND (COALESCE(album_artist,'')='' OR album_artist=artist COLLATE NOCASE)"
            " AND album_id IN (SELECT id FROM albums WHERE title COLLATE NOCASE IN"
            " (SELECT title FROM albums WHERE COALESCE(title,'')<>'' GROUP BY title COLLATE NOCASE HAVING COUNT(*)>1));"
            "DELETE FROM meta WHERE key='scan_sig'",
            NULL, NULL, NULL);
    /* 15: MP3s read again, once: their tags are read better now (ReplayGain and the compilation
     * flag from TXXX frames in UTF-16, Mp3tag's and Picard's; compressed or encrypted frames
     * skipped, not read as text; long names cut at a character's start), which reached only files
     * that changed. Each MP3 is taken as changed (its date 0: read whole, as a changed file is, its
     * plays, favourite and measured levelling kept) and as read before composers (tags_v 0: the
     * next start reads them in the background, library_needs_tags); an MP3 a .cue splits too (its
     * row in cues). Not the other formats: the tags of 50,000 songs are minutes of reading.
     * And a gain tagged past ±24 dB (RG_GAIN_MAX, tags.h), kept from before, dropped as a scan
     * drops it now: the song's own measured instead (rg_state 0), the album's from its songs. */
    if (version < 15)
        sqlite3_exec(lib->db,
            "UPDATE tracks SET mtime=0, tags_v=0 WHERE cue=0 AND path LIKE '%.mp3';"
            "UPDATE cues SET mtime=0 WHERE kind=1 AND path LIKE '%.mp3';"
            "DELETE FROM meta WHERE key='scan_sig';"
            "UPDATE tracks SET rg_state=0, rg_track=NULL, rg_track_peak=NULL"
            " WHERE rg_state=1 AND NOT rg_track BETWEEN -24 AND 24;"
            "UPDATE tracks SET rg_album=NULL, rg_album_peak=NULL WHERE NOT rg_album BETWEEN -24 AND 24",
            NULL, NULL, NULL);
    /* 16: a CUE sheet over an MP3 whose length is a guess (tags.h: duration_guess) splits it where
     * the sheet says, past the guess too, which reached only albums scanned since: one read before
     * stayed one long song (the guess ended before the sheet's second track), or lost its last
     * tracks, as a sheet and a file as they were aren't read again. Read again at the next scan,
     * once: the MP3s a sheet splits, and every sheet that names a file it doesn't split (a sheet
     * taken as changed claims its files anew). A few files in most libraries. */
    if (version < 16)
        sqlite3_exec(lib->db,
            "UPDATE cues SET mtime=0 WHERE kind=1 AND path LIKE '%.mp3';"
            "UPDATE cues SET mtime=0 WHERE kind=0"
            " AND nfiles>(SELECT COUNT(*) FROM cues f WHERE f.kind=1 AND f.sheet=cues.path);"
            "DELETE FROM meta WHERE key='scan_sig'",
            NULL, NULL, NULL);
    /* 17: the compilation flag kept with the song (tracks.comp) and judged by the scan, with
     * the album's other songs: a compilation only with two artists at least (comp_merge). Until
     * now the tag reader wrote "Various Artists" for every flagged song with no album artist of
     * its own, and the file's album artist was gone from the library. The songs under Various
     * Artists are read again at the next scan, once, to have what their files say (those tagged
     * so stay; a sheet's tracks are left: the sheet names their album). A favourite album that
     * was one artist's all along keeps its mark under that artist. With any such song, the
     * start after the update scans for it (comp_merged gone: library_comps_pending, as 12's
     * did; without it they waited for a rescan); a library with none starts as ever. */
    if (version < 17)
        sqlite3_exec(lib->db,
            "INSERT OR IGNORE INTO favs(kind, key, added)"
            " SELECT 1, albumkey(t.artist, '', t.album), f.added FROM favs f"
            " JOIN albums a ON a.key=f.key JOIN tracks t ON t.album_id=a.id"
            " WHERE f.kind=1 AND t.cue=0 AND t.album_artist='Various Artists' AND"
            "  (SELECT COUNT(DISTINCT artistkey(x.artist)) FROM tracks x WHERE x.album_id=a.id)=1;"
            "UPDATE tracks SET mtime=0 WHERE cue=0 AND album_artist='Various Artists';"
            "DELETE FROM meta WHERE key IN ('scan_sig', 'comp_merged') AND changes()>0",
            NULL, NULL, NULL);
    sqlite3_exec(lib->db, "PRAGMA user_version=" LIB_STR(LIB_SCHEMA_V), NULL, NULL, NULL);
}

/* FATHOM_SQL_SLOW_MS=N: every statement slower than N ms, with its time, to
 * stderr (finding what makes something slow on a big library, on the H2 too) */
#ifndef FATHOM_SQLITE_NO_TRACE
static int sql_slow(unsigned type, void *ctx, void *p, void *x)
{
    (void)ctx;
    static int64_t min_ns = -1;
    if (min_ns < 0) min_ns = (int64_t)atoi(getenv("FATHOM_SQL_SLOW_MS")) * 1000000;
    if (type != SQLITE_TRACE_PROFILE) return 0;
    int64_t ns = *(sqlite3_int64 *)x;
    if (ns < min_ns) return 0;
    char *sql = sqlite3_expanded_sql((sqlite3_stmt *)p);
    fprintf(stderr, "sql: %6.1f ms  %.300s\n", ns / 1e6, sql ? sql : sqlite3_sql((sqlite3_stmt *)p));
    sqlite3_free(sql);
    return 0;
}
#endif

/* A statement reading a song's row by id, from tracks_row (sql's %s: the
 * INDEXED BY): the table itself if that index can't be had (a card too full
 * to build it), as before it */
static sqlite3_stmt *prep_row(sqlite3 *db, const char *sql)
{
    char *q = sqlite3_mprintf(sql, "INDEXED BY tracks_row ");
    sqlite3_stmt *s = NULL;
    if (q && sqlite3_prepare_v2(db, q, -1, &s, NULL) != SQLITE_OK) s = NULL;
    sqlite3_free(q);
    if (s) return s;
    q = sqlite3_mprintf(sql, "");
    s = q ? prep(db, q) : NULL;
    sqlite3_free(q);
    return s;
}

library_t *library_open(const char *db_path, const char *art_dir)
{
    library_t *lib = calloc(1, sizeof *lib);
    if (!lib) return NULL;
    snprintf(lib->art_dir, sizeof lib->art_dir, "%s", art_dir);
    snprintf(lib->db_path, sizeof lib->db_path, "%s", db_path);
    mkdir(art_dir, 0755);
    art_open(lib);
    char *err = NULL;
    int rc = sqlite3_open(db_path, &lib->db);
    /* another connection (a background scan) may be writing: wait for it */
    if (rc == SQLITE_OK) sqlite3_busy_timeout(lib->db, 10000);
#ifndef FATHOM_SQLITE_NO_TRACE   /* (the player's SQLite on the H2 has no tracing: external.mk) */
    if (rc == SQLITE_OK && getenv("FATHOM_SQL_SLOW_MS"))   /* (diagnostics: slow statements to stderr) */
        sqlite3_trace_v2(lib->db, SQLITE_TRACE_PROFILE, sql_slow, NULL);
#endif
    if (rc != SQLITE_OK || sqlite3_exec(lib->db, PRAGMAS, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "library: cannot open %s: %s\n", db_path, err ? err : sqlite3_errmsg(lib->db));
        sqlite3_free(err);
        library_close(lib);
        return NULL;
    }
    search_register(lib);
    browse_register(lib);
    scrobble_register(lib->db);                    /* (a play written on this connection: library_played) */
    /* how names sort: albums (without "the"), and songs (as titled) */
    static int strip_the = 1;
    sqlite3_create_function(lib->db, "sortkey", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, &strip_the, sql_sortkey, NULL, NULL);
    sqlite3_create_function(lib->db, "songkey", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, sql_sortkey, NULL, NULL);
    sqlite3_create_function(lib->db, "various", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, sql_various, NULL, NULL);
    sqlite3_create_function(lib->db, "artistkey", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, sql_artistkey, NULL, NULL);
    sqlite3_create_function(lib->db, "albumkey", 3, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, sql_albumkey, NULL, NULL);
    int version = (int)db_int(lib->db, "PRAGMA user_version", 0, 0);
    if (version < LIB_SCHEMA_V) {
        if (g_before_upgrade) g_before_upgrade(version);   /* (before anything of it is written) */
        if (sqlite3_exec(lib->db, SCHEMA, NULL, NULL, &err) != SQLITE_OK) {
            fprintf(stderr, "library: cannot open %s: %s\n", db_path, err ? err : sqlite3_errmsg(lib->db));
            sqlite3_free(err);
            library_close(lib);
            return NULL;
        }
        migrate(lib, version);
        if (version == 0) library_identity(lib);   /* (a new database: its identity with it) */
    }
    bulk_end(lib);                                 /* (a first scan cut short left its indexes to build: before any list is asked for) */
    /* (16's index, if the upgrade couldn't build it, a card too full say: tried again at each
     * start until it's there; prep_row reads the table meanwhile) */
    sqlite3_exec(lib->db, TRACKS_ROW_SQL, NULL, NULL, NULL);
    /* the plays waiting for ListenBrainz and Libre.fm (library_plays.c: scrobbling), at every
     * open: no upgrade of its own, a table nobody had before */
    sqlite3_exec(lib->db,
        "CREATE TABLE IF NOT EXISTS scrobbles(id INTEGER PRIMARY KEY, at INTEGER, sure INTEGER, boot TEXT,"
        " mono INTEGER, artist TEXT, title TEXT, album TEXT, album_artist TEXT, track INTEGER, duration INTEGER,"
        " todo INTEGER NOT NULL);",
        NULL, NULL, NULL);
    lib->row_album = prep(lib->db, "SELECT al.title, al.year, ar.name FROM albums al"
                                    " LEFT JOIN artists ar ON ar.id=al.artist_id WHERE al.id=?");
    lib->row_artist = prep(lib->db, "SELECT name, nalbums FROM artists WHERE id=?");
    lib->row_credited = prep(lib->db, "SELECT name, ncredit_albums FROM artists WHERE id=?");
    lib->row_track = prep_row(lib->db, "SELECT title, duration_ms FROM tracks %sWHERE id=?");
    lib->track_full = prep(lib->db,
        "SELECT t.path, t.title, t.artist, al.title, t.album_id, t.artist_id, t.disc, t.track, t.year,"
        " t.codec, t.rate, t.bits, t.channels, t.duration_ms"
        " FROM tracks t LEFT JOIN albums al ON al.id=t.album_id WHERE t.id=?");
    lib->album_name = prep(lib->db, "SELECT title FROM albums WHERE id=?");
    lib->artist_name = prep(lib->db, "SELECT name FROM artists WHERE id=?");
    lib->row_playlist = prep(lib->db, "SELECT name, ntracks FROM playlists WHERE id=?");
    lib->row_pl_track = prep_row(lib->db, "SELECT title, duration_ms, artist FROM tracks %sWHERE id=?");
    lib->row_plays = prep(lib->db, "SELECT title, play_count, artist FROM tracks WHERE id=?");   /* (Most played) */
    lib->track_album = prep_row(lib->db, "SELECT album_id FROM tracks %sWHERE id=?");
    lib->playlist_name = prep(lib->db, "SELECT name FROM playlists WHERE id=?");
    lib->row_genre = prep(lib->db, "SELECT name, nalbums FROM genres WHERE id=?");
    lib->row_composer = prep(lib->db, "SELECT name, nalbums FROM composers WHERE id=?");
    lib->row_year = prep(lib->db, "SELECT ?1, COUNT(*) FROM albums WHERE year=?1");
    lib->row_folder = prep(lib->db, "SELECT name, ntracks FROM folders WHERE id=?");
    lib->genre_name = prep(lib->db, "SELECT name FROM genres WHERE id=?");
    lib->composer_name = prep(lib->db, "SELECT name FROM composers WHERE id=?");
    lib->folder_name = prep(lib->db, "SELECT name FROM folders WHERE id=?");
    lib->artist_counts = prep(lib->db, "SELECT nalbums, ncredit_albums FROM artists WHERE id=?");
    lib->album_info = prep(lib->db, ALBUM_INFO_SQL " WHERE al.id=?");
    lib->unread_at = prep(lib->db, "SELECT path FROM cues WHERE kind=3 ORDER BY path LIMIT 1 OFFSET ?");
    if (!lib->artist_counts || !lib->album_info || !lib->unread_at || !lib->row_playlist || !lib->row_pl_track || !lib->row_plays || !lib->track_album || !lib->playlist_name ||
        !lib->row_album || !lib->row_artist || !lib->row_credited || !lib->row_track || !lib->track_full ||
        !lib->album_name || !lib->artist_name || !lib->row_genre || !lib->row_composer || !lib->row_year ||
        !lib->row_folder || !lib->genre_name || !lib->composer_name || !lib->folder_name) {
        library_close(lib);
        return NULL;
    }
    return lib;
}

library_t *library_open_reader(const library_t *of)
{
    library_t *lib = calloc(1, sizeof *lib);
    if (!lib) return NULL;
    lib->reader = 1;
    lib->art_fd[0] = lib->art_fd[1] = lib->tiny_fd = -1;
    snprintf(lib->db_path, sizeof lib->db_path, "%s", of->db_path);
    snprintf(lib->art_dir, sizeof lib->art_dir, "%s", of->art_dir);
    /* NOMUTEX: a reader belongs to one thread at a time (Search's, opened and
     * closed on it; Shuffle all's worker, handed it at its start), so its
     * connection takes no lock at each step and each column: Shuffle all's rows
     * on 50,000 songs read in 0.29 s, not 0.70 (on the H2). The main connection
     * keeps its lock: the covers' thread uses it too. */
    if (sqlite3_open_v2(lib->db_path, &lib->db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, NULL) != SQLITE_OK) {
        library_close(lib);
        return NULL;
    }
    LIB_SIDE_LOOKASIDE(lib->db);
    sqlite3_busy_timeout(lib->db, 10000);
    /* (a small cache: it reads its tables through once, and its memory comes on top
     * of the main connection's while a big Shuffle all's order is made) */
    sqlite3_exec(lib->db, "PRAGMA cache_size=-64;", NULL, NULL, NULL);
    static int strip_the = 1;                      /* (as library_open: in case a statement sorts by them) */
    sqlite3_create_function(lib->db, "sortkey", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, &strip_the, sql_sortkey, NULL, NULL);
    sqlite3_create_function(lib->db, "songkey", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, NULL, sql_sortkey, NULL, NULL);
    search_register(lib);                          /* (Search's own thread searches through one: library_search) */
    browse_register(lib);
    return lib;
}

void library_release_memory(library_t *lib)
{
    if (lib) sqlite3_db_release_memory(lib->db);
}

void library_close(library_t *lib)
{
    if (!lib) return;
    if (!lib->plays_conn && !lib->reader) plays_release(lib);   /* (the plays given for later are in; their connection to this file goes) */
    for (int i = 0; i < 2; i++)
        if (lib->art_fd[i] >= 0) close(lib->art_fd[i]);
    if (lib->tiny_fd >= 0) close(lib->tiny_fd);
    sqlite3_finalize(lib->row_album);
    sqlite3_finalize(lib->row_artist);
    sqlite3_finalize(lib->row_genre);
    sqlite3_finalize(lib->row_composer);
    sqlite3_finalize(lib->row_year);
    sqlite3_finalize(lib->row_folder);
    sqlite3_finalize(lib->genre_name);
    sqlite3_finalize(lib->composer_name);
    sqlite3_finalize(lib->folder_name);
    sqlite3_finalize(lib->row_credited);
    sqlite3_finalize(lib->row_track);
    sqlite3_finalize(lib->track_full);
    sqlite3_finalize(lib->album_name);
    sqlite3_finalize(lib->artist_name);
    sqlite3_finalize(lib->row_playlist);
    sqlite3_finalize(lib->row_pl_track);
    sqlite3_finalize(lib->row_plays);
    sqlite3_finalize(lib->track_album);
    sqlite3_finalize(lib->playlist_name);
    sqlite3_finalize(lib->artist_counts);
    sqlite3_finalize(lib->album_info);
    sqlite3_finalize(lib->unread_at);
    sqlite3_close(lib->db);
    free(lib);
}

/* ---------- scanning ---------- */

/* (an entry a file: 32 bytes on the H2, library_int.h says why; the H2's build checks) */
_Static_assert(sizeof(void *) != 4 || sizeof(pent_t) == 32, "a listing's entry is 32 bytes on a 32-bit system");

/* tags_v: 1 = the composer read; 2 = and the tags looked at for a CUE sheet */
#define TAGS_V 2
enum { ST_NEW, ST_SAME, ST_LOOK, ST_CHANGED };   /* not in it; as it is, nothing to do (tid); in it, look again; other date or size */

/* The names of a list's files, in blocks of 128 KB (each a mapping of its
 * own, handed back to the system when the last name in it is dropped). One
 * malloc a name cost 16 bytes more each, and freed, the C library kept them:
 * a first scan that let its names go as the songs came in still held all
 * 5 MB of them to the end (measured on the H2, 50,000 songs). Names are made
 * in the order the folder is listed and dropped in path order, nearly the
 * same, so a block empties soon after the scan has passed its folders. */
#define PA_CHUNK (128 * 1024)
typedef struct pa_chunk { struct pa_chunk *next, *prev; int live; size_t used; } pa_chunk_t;

static char *pa_dup(pathvec_t *pv, const char *p)
{
    size_t n = strlen(p) + 1;
    if (n > PA_CHUNK - sizeof(pa_chunk_t)) return NULL;
    pa_chunk_t *c = pv->names;
    if (!c || c->used + n > PA_CHUNK) {
        void *m = NULL;
        if (posix_memalign(&m, PA_CHUNK, PA_CHUNK)) return NULL;
        c = m;
        c->prev = NULL;
        c->next = pv->names;
        if (pv->names) pv->names->prev = c;
        c->live = 0;
        c->used = sizeof *c;
        pv->names = c;
    }
    char *out = (char *)c + c->used;
    memcpy(out, p, n);
    c->used += n;
    c->live++;
    return out;
}

/* A name no longer needed (its entry's p is cleared): its block goes when it was the last in it */
static void held_sub(pathvec_t *pv, size_t n);

static void pa_drop(pathvec_t *pv, pent_t *e)
{
    if (!e->p) return;
    held_sub(pv, strlen(e->p) + 1);
    pa_chunk_t *c = (pa_chunk_t *)((uintptr_t)e->p & ~(uintptr_t)(PA_CHUNK - 1));
    e->p = NULL;
    if (--c->live > 0 || c == pv->names) return;     /* (the one being filled stays) */
    if (c->prev) c->prev->next = c->next;
    if (c->next) c->next->prev = c->prev;
    free(c);
}

static int known_same(struct known *k, const char *p, const struct stat *st);

/* What a scan's lists hold now and the most they held (bytes: each entry,
 * its name, and the known table below): library_scan_peak. Counted as they
 * grow, not asked of the allocator: the same on the Mac as on the H2 (but
 * for an entry's size), and what's measured is what the lists keep, not how
 * the C library lays it out. */
static _Thread_local struct { size_t now, most; } t_held;

static void held_add(pathvec_t *pv, size_t n)
{
    if (pv) pv->bytes += n;
    t_held.now += n;
    if (t_held.now > t_held.most) t_held.most = t_held.now;
}

static void held_sub(pathvec_t *pv, size_t n)
{
    if (pv) pv->bytes -= n;
    t_held.now = t_held.now > n ? t_held.now - n : 0;
}

/* ---------- a listing held to a size ----------
 * A scan held every new file's entry and name from the listing until its
 * songs were read: on a first scan, every file on the card. Measured on the
 * H2, 50,000 songs with short names: the player's high-water mark 11.4 MB,
 * reached at the end of the listing, with 1.8 MB of the system's left; a
 * card of real rips (names three times as long, covers, scans, sheets) needs
 * 60 % more (tools/fathom-scan, make_big.py --long), and the player was
 * killed for want of memory, before anything was written: at every start
 * again, listing the whole card each time.
 * So the lists may hold `budget` bytes, less the library's table of songs
 * (known_build: 21 bytes a song, those of the rounds before included; half
 * the budget at least is the lists'). Past it, the music is sorted and the
 * files that come last in path order are let go: the scan keeps the first
 * ones, up to three quarters of it, and files listed after that one (the
 * cut) are left for later. The scan reads and writes the songs it kept (a
 * round), then lists the folder again: those are in the library now, ticked
 * off by the table without their names, and the next ones are kept, up to
 * the next cut. A round with nothing left is the scan as it always was, and
 * does what needs the whole listing (what's gone, the groups, playlists,
 * covers). Rounds come in path order, as a first scan's songs must to be
 * grouped as they're added (direct_track).
 * Images are only wanted for the covers, made in the last round: no names,
 * a number for each folder that has any (imgnotes_t, 16 bytes), counted in
 * the budget; every round makes them, the last one's are used.
 * Files from before the round's start (lo) that aren't the library's tracks
 * (unreadable, or split by a sheet) are held by name in every round (the
 * last one's sheets and what's gone need them), not read again (kept_before
 * in scan_once); the music after them is a quarter of the budget at least,
 * so the rounds always move on. */
#define LIB_PATH_MAX 1023                  /* (the longest path the library holds: path_too_long says why) */

typedef struct listcut {
    size_t budget;              /* bytes the lists may hold, with the table (0: no limit) */
    size_t first;               /* the budget the scan started with (listcut_short: back up to it) */
    size_t table;               /* of it, the known table's this round */
    pathvec_t *music, *images;
    char lo[LIB_PATH_MAX + 1];  /* the round before's cut: files up to it were read then ("": the first round) */
    char cut[LIB_PATH_MAX + 1]; /* this round's ("": none so far): files after it are the next round's, and a round
                                 * with one isn't the last */
    int left;                   /* music files left for the next round */
    size_t look_at;             /* (the music's bytes at which it's looked at again: no cut was possible) */
    int told;                   /* (files from before held said in the log, this round) */
    int pushes;                 /* (files listed: memory looked at every LIST_LOOK_EVERY) */
} listcut_t;

/* The first entry of a sorted list after `p` */
static int pv_upper(const pathvec_t *pv, const char *p)
{
    int lo = 0, hi = pv->n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (strcmp(pv->v[mid].p, p) <= 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* Entry e let go: its name, and its place's size (the caller closes the gap) */
static void pv_drop(pathvec_t *pv, pent_t *e)
{
    pa_drop(pv, e);
    held_sub(pv, sizeof *e);
}

/* What the lists may hold this round: the budget less the table, half of it at least */
static size_t listcut_room(const listcut_t *lc)
{
    return lc->table < lc->budget / 2 ? lc->budget - lc->table : lc->budget / 2;
}

/* A listing begins (a round's, or the slow walk's after the quick one gave
 * way): nothing cut yet */
static void listcut_begin(listcut_t *lc, pathvec_t *pv, pathvec_t *iv, size_t table)
{
    lc->music = pv;
    lc->images = iv;
    lc->cut[0] = '\0';
    lc->left = lc->told = 0;
    lc->look_at = 0;
    lc->table = table;
    pv->cut = iv->cut = lc;
}

/* The lists over the budget: the music sorted, those after the cut let go */
static void listcut_trim(listcut_t *lc)
{
    pathvec_t *m = lc->music, *im = lc->images;
    size_t room = listcut_room(lc);
    if (!lc->budget || m->bytes + (im ? im->bytes : 0) <= room) return;
    /* (little music: this can be the last round, its images held all the same) */
    if (m->bytes <= room / 4 || m->bytes < lc->look_at) return;
    qsort(m->v, (size_t)m->n, sizeof *m->v, cmp_pent);
    int least = lc->lo[0] ? pv_upper(m, lc->lo) : 0;   /* (from before the round: held) */
    size_t sum = 0;
    for (int i = 0; i < least; i++) sum += sizeof *m->v + strlen(m->v[i].p) + 1;
    if (sum > room / 2 && !lc->told) {
        lc->told = 1;
        fprintf(stderr, "library: the listing holds %d files from before by name (unreadable, or split by a sheet): %zu KB\n",
                least, sum / 1024);
    }
    /* the music after them: up to three quarters of the room with them, a quarter at least */
    size_t room_new = sum + room / 4 < room / 4 * 3 ? room / 4 * 3 - sum : room / 4, got = 0;
    int k = least;
    while (k < m->n && (k == least || got + sizeof *m->v + strlen(m->v[k].p) + 1 <= room_new))
        got += sizeof *m->v + strlen(m->v[k++].p) + 1;
    if (k >= m->n) {                    /* (none to leave: this may be the last round) */
        lc->look_at = m->bytes + room / 8;
        return;
    }
    snprintf(lc->cut, sizeof lc->cut, "%s", m->v[k - 1].p);
    lc->left += m->n - k;
    for (int i = k; i < m->n; i++) pv_drop(m, &m->v[i]);
    m->n = k;
}

/* What a listing may hold (struct listcut), in bytes: the memory the system
 * has available as the scan starts less 3 MB, 4 MB at most, 256 KB at least.
 * Measured on the H2 (44,000 long names, 0.29.0): with under 1 MB available
 * the kernel wasn't killing the player but taking back its code's pages and
 * reading them again from the card, 160 times a second, for as long as it
 * listed (13 minutes and not done): the screen still, the player not even
 * answering. So the listing keeps the system 3 MB (LIST_RESERVE_KB): it
 * looks at what's available every 256 files (110 us a look on the H2), and
 * under that halves its budget, again each time, down to the least, and
 * doubles it back with that much to spare again (listcut_short). And half what the last listing was let hold if the
 * player stopped during it (killed: the note "list" left in RAM,
 * library_trying), again each time, down to the least. */
#define LIST_MAX_KB 4096
#define LIST_LEAST_KB 256
#define LIST_RESERVE_KB 3072
#define LIST_LOOK_EVERY 256
#define LIST_NOTE "the music folder's listing, held to "
static long g_test_list_kb;
static long (*g_test_avail)(void);
static int g_test_cancel_round;
void library_test_cancel_round(int round) { g_test_cancel_round = round; }
static int g_test_stop_after_comp;                 /* (tests: a stop just after compilations are merged) */
void library_test_stop_after_comp(int on) { g_test_stop_after_comp = on; }
static int g_tags_reads;                           /* (tests: the files whose tags the last scan read) */
int library_test_tags_reads(void) { return g_tags_reads; }
static char g_test_push_fail[256];                 /* (tests: files a round's listing fails to note) */
static int g_test_push_round, g_list_round;
void library_test_push_fail(const char *part, int round)
{
    snprintf(g_test_push_fail, sizeof g_test_push_fail, "%s", part ? part : "");
    g_test_push_round = round;
}

void library_test_list_budget(long kb) { g_test_list_kb = kb; }
void library_test_mem_available(long (*fn)(void)) { g_test_avail = fn; }

static long list_avail(void) { return g_test_avail ? g_test_avail() : mem_available_kb(); }

/* (tests: a few files a round) */
static long list_least(void) { return g_test_list_kb > 0 ? 1 : LIST_LEAST_KB; }

static size_t list_budget(void)
{
    long kb = g_test_list_kb, least = list_least();
    if (kb <= 0) {
        long avail = list_avail();
        kb = avail > 0 ? avail - LIST_RESERVE_KB : LIST_MAX_KB;
        if (kb > LIST_MAX_KB) kb = LIST_MAX_KB;
    }
    char was[256];
    const char *at;
    if (trying_left("list", was, sizeof was) && (at = strstr(was, LIST_NOTE))) {
        long died = atol(at + strlen(LIST_NOTE));
        if (died > 0 && died / 2 < kb) kb = died / 2;
        if (kb < least) kb = least;
        fprintf(stderr, "library: the player stopped during the last listing (held to %ld KB): this one is held to %ld KB\n",
                died, kb);
    }
    if (kb < least) kb = least;
    return (size_t)kb * 1024;
}

/* Every LIST_LOOK_EVERY files listed: the system short of memory (under
 * LIST_RESERVE_KB available), the budget halved from here (this round's and
 * the next ones'), again at each look, down to the least; with the budget's
 * worth to spare over the line again, doubled, again at each look, up to
 * what the scan started with. (Halved to half what was held, one low
 * reading early in a first scan left the whole scan at the least: rounds of
 * a few hundred songs, each listing the whole card.) */
static void listcut_short(listcut_t *lc)
{
    long avail = list_avail();
    if (avail < 0 || !lc->budget) return;
    size_t to = lc->budget, least = (size_t)list_least() * 1024;
    if (avail < LIST_RESERVE_KB) to = lc->budget / 2 > least ? lc->budget / 2 : least;
    else if ((size_t)(avail - LIST_RESERVE_KB) * 1024 >= lc->budget && lc->budget < lc->first)
        to = lc->budget * 2 < lc->first ? lc->budget * 2 : lc->first;
    if (to == lc->budget) return;
    fprintf(stderr, "library: %ld KB of memory available while listing: the listing held to %zu KB from here\n", avail,
            to / 1024);
    lc->budget = to;
    lc->look_at = 0;
}

static int imgnotes_add(pathvec_t *pv, const char *p, const struct stat *st);

static int pv_push(pathvec_t *pv, const char *p, const struct stat *st)
{
    listcut_t *lc = pv->cut;
    if (pv->notes) {                                 /* (an image: no name kept) */
        if (lc && ++lc->pushes % LIST_LOOK_EVERY == 0) listcut_short(lc);
        return imgnotes_add(pv, p, st);
    }
    /* (in the library as it is: noted there, its name not kept) */
    if (pv->known && st && known_same(pv->known, p, st)) return 0;
    if (g_test_push_fail[0] && g_list_round == g_test_push_round && strstr(p, g_test_push_fail)) {
        pv->failed = 1;                              /* (tests: as out of memory) */
        return -1;
    }
    if (lc && lc->cut[0] && strcmp(p, lc->cut) > 0) {   /* (the next round's) */
        lc->left++;
        return 0;
    }
    pent_t *nv = vec_room(pv->v, pv->n, &pv->cap, 1024, sizeof *nv);
    if (!nv) { pv->failed = 1; return -1; }
    pv->v = nv;
    pent_t *e = &pv->v[pv->n];
    memset(e, 0, sizeof *e);
    e->p = pa_dup(pv, p);
    e->mtime = st ? (int64_t)st->st_mtime : 0;
    e->size = st ? (int64_t)st->st_size : 0;
    e->cue = -1;
    if (!e->p) { pv->failed = 1; return -1; }
    pv->n++;
    held_add(pv, sizeof *e + strlen(e->p) + 1);
    if (lc) {
        if (++lc->pushes % LIST_LOOK_EVERY == 0) listcut_short(lc);
        listcut_trim(lc);
    }
    return 0;
}

/* A cover image beside the music (the walk notes them: build_art) */
static int art_image(const char *path)
{
    const char *slash = strrchr(path, '/'), *e = path_ext(path);
    if ((slash ? slash[1] : path[0]) == '.') return 0;   /* (a hidden file) */
    return !strcasecmp(e, "jpg") || !strcasecmp(e, "jpeg") || !strcasecmp(e, "png");
}

/* What the listing takes a file for, by its name: music first, as always
 * (the walk and the fast walk asked the same four questions, each its own way) */
enum { FILE_OTHER, FILE_MUSIC, FILE_LIST, FILE_SHEET, FILE_IMAGE };

static int file_kind(const char *path)
{
    if (tags_supported(path)) return FILE_MUSIC;
    if (m3u_supported(path)) return FILE_LIST;
    if (cue_supported(path)) return FILE_SHEET;
    if (art_image(path)) return FILE_IMAGE;
    return FILE_OTHER;
}

static void pv_free(pathvec_t *pv)
{
    held_sub(NULL, pv->bytes);
    for (pa_chunk_t *c = pv->names, *next; c; c = next) {
        next = c->next;
        free(c);
    }
    free(pv->v);
    memset(pv, 0, sizeof *pv);
}

static void imgnotes_reset(struct imgnotes *in);

/* A scan's four lists (music, playlists, sheets, images) freed (the images'
 * notes emptied, and no longer the list's) */
static void lists_free(pathvec_t *pv, pathvec_t *plv, pathvec_t *cv, pathvec_t *iv)
{
    if (iv->notes) imgnotes_reset(iv->notes);
    pv_free(pv);
    pv_free(plv);
    pv_free(cv);
    pv_free(iv);
}

void idset_add(idset_t *s, int64_t id)
{
    if (id <= 0) return;
    size_t byte = (size_t)(id >> 3);
    if (byte >= s->cap) {
        size_t cap = byte + byte / 2 + 256;
        unsigned char *nb = realloc(s->bits, cap);
        if (!nb) { s->failed = 1; return; }   /* (then nothing is taken for gone) */
        memset(nb + s->cap, 0, cap - s->cap);
        s->bits = nb;
        s->cap = cap;
    }
    s->bits[byte] |= (unsigned char)(1u << (id & 7));
}

int idset_has(const idset_t *s, int64_t id)
{
    size_t byte = (size_t)(id >> 3);
    return id > 0 && byte < s->cap && (s->bits[byte] >> (id & 7)) & 1;
}

static void idset_del(idset_t *s, int64_t id)
{
    size_t byte = (size_t)(id >> 3);
    if (id > 0 && byte < s->cap) s->bits[byte] &= (unsigned char)~(1u << (id & 7));
}

/* Every id of `from` added to `into` (no memory for them: into->failed, and
 * then nothing is taken for gone) */
static void idset_merge(idset_t *into, const idset_t *from)
{
    if (from->failed) into->failed = 1;
    size_t last = from->cap;
    while (last && !from->bits[last - 1]) last--;
    if (into->cap < last) {
        unsigned char *nb = realloc(into->bits, last);
        if (!nb) { into->failed = 1; return; }
        memset(nb + into->cap, 0, last - into->cap);
        into->bits = nb;
        into->cap = last;
    }
    for (size_t k = 0; k < last; k++) into->bits[k] |= from->bits[k];
}

/* A prepared statement run again with ?1 = id: the step's result (no caller
 * looks at it today), the statement left as the step left it */
int stmt_run_id(sqlite3_stmt *s, int64_t id)
{
    sqlite3_reset(s);
    sqlite3_bind_int64(s, 1, id);
    return sqlite3_step(s);
}

/* A set's ids each run through ins (an INSERT of ?1 into a temp table: what
 * load_idset reads back); nothing when ins couldn't be made */
static void idset_store(sqlite3_stmt *ins, const idset_t *set)
{
    for (size_t k = 0; ins && k < set->cap * 8; k++)
        if (idset_has(set, (int64_t)k)) stmt_run_id(ins, (int64_t)k);
}

/* ---------- the files the library has, in 20 bytes each ----------
 * A scan held every music file's path until its songs were read: 7 MB for
 * 50,000 songs, on a player with 25 MB in all (a rescan with the player up
 * left 1.5 MB). Nearly all of them are files the library has already, as
 * they are. So before the folder is listed, the library's tracks are read
 * once into a table of (the path's hash, date, size, id), 1 MB for 50,000;
 * a file the listing gives that's there with the same date and size is
 * ticked off by its id and its name is never kept. Only the others (new,
 * changed, or to be looked at again) go into the scan's lists, as before.
 *
 * CUE sheets: a file split by one, or set aside as unreadable, has a row in
 * `cues` and no track of its own path, so it is never ticked off: it's held
 * by name, as a sheet's files must be to be found (cue_claim). Only a sheet
 * that is new or changed can make a song that was a track of its own a split
 * one: the songs in its folder that were ticked off are put back in the list
 * by name (known_sheets). (The table was not made at all for a library with
 * any sheet, split file or unreadable file, and given up when the listing
 * turned up a sheet: a rescan of 90 GB of rips with their .cue files held
 * every name again, as much as a first scan.)
 * A file is taken for one the library has only if the 64-bit hash of its
 * whole path, its date and its size all match a track's: a new or changed
 * file can't be missed short of that. Two tracks with the same hash: neither
 * is in the table. */
typedef struct __attribute__((packed)) { uint64_t h; uint32_t id, mtime, size; } kent_t;

typedef struct known {
    kent_t *v;
    int n;
    int rows;               /* the library's tracks when it was made */
    idset_t same;           /* found as they are: their ids */
    int n_same;
    uint64_t sum, count;    /* ...and their part of the listing's signature (listing_sig) */
    size_t bytes;           /* what it takes (t_held) */
    int sheets_failed;      /* known_sheets couldn't look: the folder is listed again the old way */
} known_t;

static int g_known = 1;

void library_test_known(int on) { g_known = on; }

static int cue_in_tags(const char *path);
#define SIG_SEED FNV64_START
#define SIG_MIX 0x9E3779B97F4A7C15ULL

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* ---------- the images, as the covers need them (imgnotes_t) ---------- */
static int cmp_imgcur(const void *a, const void *b)
{
    return strcmp(((const struct imgcur *)a)->name, ((const struct imgcur *)b)->name);
}

static int cmp_imgnote(const void *a, const void *b)
{
    uint64_t x = ((const imgnote_t *)a)->dir, y = ((const imgnote_t *)b)->dir;
    return x < y ? -1 : x > y;
}

static uint64_t imgnotes_dir(const char *dir) { return fnv64(FNV64_START, dir, strlen(dir)); }

/* The folder whose images came in: its number, made as images_sig made it
 * from the names (in name order, only those right in the folder) */
static void imgnotes_close(pathvec_t *pv)
{
    imgnotes_t *in = pv->notes;
    if (!in->ncur) return;
    qsort(in->cur, (size_t)in->ncur, sizeof *in->cur, cmp_imgcur);
    uint64_t sig = 0;
    for (int i = 0; i < in->ncur; i++) {
        const struct imgcur *c = &in->cur[i];
        sig = fnv64(sig ^ FNV64_START, c->name, strlen(c->name));
        sig = fnv64(sig, &c->size, sizeof c->size);
        sig = fnv64(sig, &c->mtime, sizeof c->mtime);
        held_sub(pv, sizeof *c + strlen(c->name) + 1);
        free(c->name);
    }
    in->ncur = 0;
    imgnote_t *nv = vec_room(in->v, in->n, &in->cap, 64, sizeof *nv);
    if (!nv) { in->failed = pv->failed = 1; return; }
    in->v = nv;
    in->v[in->n++] = (imgnote_t){imgnotes_dir(in->dir), sig};
    held_add(pv, sizeof *nv);
}

static int imgnotes_add(pathvec_t *pv, const char *p, const struct stat *st)
{
    imgnotes_t *in = pv->notes;
    int64_t mtime = st ? (int64_t)st->st_mtime : 0, size = st ? (int64_t)st->st_size : 0;
    /* (its share of the listing's signature, as listing_sig counted it from the list: the third) */
    uint64_t h = fnv64(SIG_SEED + 2, p, strlen(p));
    h = fnv64(h, &mtime, sizeof mtime);
    h = fnv64(h, &size, sizeof size);
    in->sum += h * SIG_MIX;
    in->count++;
    const char *slash = strrchr(p, '/');
    size_t dl = slash ? (size_t)(slash - p) : 0;
    if (dl >= sizeof in->dir) { in->failed = pv->failed = 1; return -1; }
    if (in->ncur && (strlen(in->dir) != dl || strncmp(in->dir, p, dl))) imgnotes_close(pv);
    if (!in->ncur) {
        memcpy(in->dir, p, dl);
        in->dir[dl] = '\0';
    }
    struct imgcur *nc = vec_room(in->cur, in->ncur, &in->ccur, 16, sizeof *nc);
    if (!nc) { in->failed = pv->failed = 1; return -1; }
    in->cur = nc;
    const char *name = slash ? slash + 1 : p;
    char *nm = strdup(name);
    if (!nm) { in->failed = pv->failed = 1; return -1; }
    in->cur[in->ncur++] = (struct imgcur){nm, size, mtime};
    held_add(pv, sizeof *nc + strlen(name) + 1);
    return 0;
}

/* The listing ended: the last folder's number, and the numbers in order. A
 * folder whose images came in two parts (not expected of any walk) has the
 * two numbers made one: its cover is only looked at again. */
static void imgnotes_end(pathvec_t *pv)
{
    imgnotes_t *in = pv->notes;
    if (!in) return;
    imgnotes_close(pv);
    qsort(in->v, (size_t)in->n, sizeof *in->v, cmp_imgnote);
    int w = 0;
    for (int i = 0; i < in->n; i++) {
        if (w && in->v[w - 1].dir == in->v[i].dir) in->v[w - 1].sig = fnv64(in->v[w - 1].sig, &in->v[i].sig, 8);
        else in->v[w++] = in->v[i];
    }
    in->n = w;
}

uint64_t imgnotes_sig(const imgnotes_t *in, const char *dir)
{
    if (!in || !in->n) return 0;
    imgnote_t key = {imgnotes_dir(dir), 0};
    const imgnote_t *at = bsearch(&key, in->v, (size_t)in->n, sizeof *in->v, cmp_imgnote);
    return at ? at->sig : 0;
}

/* Emptied for the next listing (its memory counted in the images' list's) */
static void imgnotes_reset(struct imgnotes *in)
{
    for (int i = 0; i < in->ncur; i++) free(in->cur[i].name);
    free(in->cur);
    free(in->v);
    memset(in, 0, sizeof *in);
}

static int cmp_kent(const void *a, const void *b)
{
    uint64_t x = ((const kent_t *)a)->h, y = ((const kent_t *)b)->h;
    return x < y ? -1 : x > y;
}

static void known_free(known_t *k)
{
    if (!k) return;
    held_sub(NULL, k->bytes);
    free(k->v);
    free(k->same.bits);
    free(k);
}

/* (the listing is made again, another way: nothing is ticked off yet) */
static void known_reset(known_t *k)
{
    if (!k) return;
    if (k->same.bits) memset(k->same.bits, 0, k->same.cap);
    k->same.failed = 0;
    k->n_same = 0;
    k->sum = k->count = 0;
}

/* The table, or NULL: an empty library, one with sheets, no memory (the scan
 * then goes the old way) */
static known_t *known_build(sqlite3 *db)
{
    if (!g_known) return NULL;
    sqlite3_stmt *q = NULL;
    int64_t rows = -1;
    /* (a sheet's tracks, path "file::NN@...", are no file the listing gives) */
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM tracks WHERE cue=0", -1, &q, NULL) == SQLITE_OK &&
        sqlite3_step(q) == SQLITE_ROW)
        rows = sqlite3_column_int64(q, 0);
    sqlite3_finalize(q);
    if (rows <= 0 || rows > 4000000) return NULL;
    known_t *k = calloc(1, sizeof *k);
    if (!k || !(k->v = malloc((size_t)rows * sizeof *k->v))) { free(k); return NULL; }
    /* A file with a row in `cues` (split by a sheet, or unreadable) is never
     * one of the table's, even with a track of its own path: it has both for
     * a while when a sheet splits it (its old track goes at the scan's end;
     * a scan stopped before, or a round before the last, struct listcut, left
     * it so), and ticked off, it was missing from the list its sheet looks in,
     * and its row was dropped as gone. Their paths' hashes, sorted. */
    uint64_t *other = NULL;
    int nother = 0, capother = 0;
    if (sqlite3_prepare_v2(db, "SELECT path FROM cues WHERE kind<>0", -1, &q, NULL) != SQLITE_OK) {
        known_free(k);
        return NULL;
    }
    while (sqlite3_step(q) == SQLITE_ROW) {
        const char *p = (const char *)sqlite3_column_text(q, 0);
        uint64_t *nv = vec_room(other, nother, &capother, 64, sizeof *other);
        if (!nv) { nother = -1; break; }
        other = nv;
        if (p) other[nother++] = fnv64(SIG_SEED, p, strlen(p));
    }
    sqlite3_finalize(q);
    q = NULL;
    if (nother < 0) {
        free(other);
        known_free(k);
        return NULL;
    }
    qsort(other, (size_t)nother, sizeof *other, cmp_u64);
    int got = 0;
    if (sqlite3_prepare_v2(db, "SELECT path, mtime, size, id, tags_v FROM tracks WHERE cue=0", -1, &q, NULL) != SQLITE_OK) {
        free(other);
        known_free(k);
        return NULL;
    }
    while (sqlite3_step(q) == SQLITE_ROW) {
        got++;
        const char *p = (const char *)sqlite3_column_text(q, 0);
        int64_t mt = sqlite3_column_int64(q, 1), sz = sqlite3_column_int64(q, 2), id = sqlite3_column_int64(q, 3);
        int v = sqlite3_column_int(q, 4);
        /* (as against_library takes a file for done; dates and sizes that
         * don't fit 32 bits go the old way) */
        if (!p || id <= 0 || id > UINT32_MAX || mt < 0 || mt > UINT32_MAX || sz < 0 || sz > UINT32_MAX) continue;
        if (!(v >= TAGS_V || (v >= 1 && !cue_in_tags(p))) || k->n >= rows) continue;
        uint64_t h = fnv64(SIG_SEED, p, strlen(p));
        if (nother && bsearch(&h, other, (size_t)nother, sizeof *other, cmp_u64)) continue;
        k->v[k->n++] = (kent_t){h, (uint32_t)id, (uint32_t)mt, (uint32_t)sz};
    }
    free(other);
    sqlite3_finalize(q);
    k->rows = got;
    qsort(k->v, (size_t)k->n, sizeof *k->v, cmp_kent);
    int w = 0;                                  /* two tracks, one hash: neither */
    for (int i = 0; i < k->n;) {
        int j = i + 1;
        while (j < k->n && k->v[j].h == k->v[i].h) j++;
        if (j == i + 1) k->v[w++] = k->v[i];
        i = j;
    }
    k->n = w;
    k->bytes = (size_t)rows * sizeof *k->v + (size_t)rows / 8;   /* (the table, and the ids ticked off) */
    held_add(NULL, k->bytes);
    return k;
}

/* A file's part of the listing's signature (as listing_sig adds it up) */
static uint64_t known_sig(const char *p, int64_t mt, int64_t sz)
{
    uint64_t h = fnv64(SIG_SEED, p, strlen(p));
    h = fnv64(h, &mt, sizeof mt);
    h = fnv64(h, &sz, sizeof sz);
    return h * SIG_MIX;
}

/* The music file p as the listing gives it: 1 if the library has it so
 * (ticked off; its part of the listing's signature added) */
static int known_same(known_t *k, const char *p, const struct stat *st)
{
    int64_t mt = (int64_t)st->st_mtime, sz = (int64_t)st->st_size;
    if (!tags_supported(p)) return 0;           /* (only music: playlists and images are listed whole) */
    uint64_t h = fnv64(SIG_SEED, p, strlen(p));
    int lo = 0, hi = k->n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (k->v[mid].h < h) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= k->n || k->v[lo].h != h || (int64_t)k->v[lo].mtime != mt || (int64_t)k->v[lo].size != sz) return 0;
    uint32_t id = k->v[lo].id;
    if (idset_has(&k->same, id)) return 0;      /* (listed twice?: the second the old way) */
    idset_add(&k->same, id);
    if (!idset_has(&k->same, id)) return 0;     /* (no memory to note it: the old way) */
    k->sum += known_sig(p, mt, sz);
    k->count++;
    k->n_same++;
    return 1;
}

/* The listing's new and changed sheets (in cv, a sheet the library has with
 * another date or size, or not at all): the songs in each one's folder and
 * below that the listing ticked off as tracks of their own are put in pv by
 * name, as a listing without the table would have them, so that the sheet
 * finds them (cue_claim: a song it splits stops being a track of its own).
 * Their date and size are the library's, which the listing's matched. 0, or
 * -1 if the library couldn't be looked at (k->sheets_failed: the folder is
 * listed again the old way). */
/* The library's tracks under `dir` ticked off by the table put back by name
 * (known_sheets): how many, or -1 */
static int known_put_back(sqlite3_stmt *under, known_t *k, pathvec_t *pv, const char *dir, const char *lo)
{
    int put = 0, step;
    sqlite3_bind_text(under, 1, dir, -1, SQLITE_TRANSIENT);
    while ((step = sqlite3_step(under)) == SQLITE_ROW) {
        const char *p = (const char *)sqlite3_column_text(under, 0);
        int64_t id = sqlite3_column_int64(under, 3);
        if (!p || !idset_has(&k->same, id)) continue;   /* (not ticked off: listed by name already, or gone) */
        if (lo[0] && strcmp(p, lo) <= 0) continue;
        struct stat st = {0};
        st.st_mtime = (time_t)sqlite3_column_int64(under, 1);
        st.st_size = (off_t)sqlite3_column_int64(under, 2);
        if (pv_push(pv, p, &st)) { put = -1; break; }
        idset_del(&k->same, id);
        k->sum -= known_sig(p, (int64_t)st.st_mtime, (int64_t)st.st_size);
        k->count--;
        k->n_same--;
        put++;
    }
    if (step != SQLITE_DONE && step != SQLITE_ROW) put = -1;
    sqlite3_reset(under);
    return put;
}

/* The folders a new or changed sheet's FILE lines name outside its own
 * (cue_resolve: a name with "../" in it), each put back (known_put_back):
 * its files stayed ticked off, never split by it. Returns how many, or -1 */
static int known_sheet_away(sqlite3_stmt *under, known_t *k, pathvec_t *pv, const char *sheet, const char *dir,
                            const char *lo, cue_sheet_t **buf)
{
    if (!*buf && !(*buf = malloc(sizeof **buf))) return -1;   /* (65 KB, for the scan's few changed sheets) */
    if (cue_read(sheet, *buf) <= 0) return 0;  /* (not a sheet: it splits nothing) */
    int put = 0;
    size_t dl = strlen(dir);
    for (int f = 0; f < (*buf)->nfiles && put >= 0; f++) {
        char want[300], at[LIB_PATH_MAX + 1];
        snprintf(want, sizeof want, "%s", (*buf)->files[f]);
        for (char *c = want; *c; c++)
            if (*c == '\\') *c = '/';
        char *slash = strrchr(want, '/');
        if (want[0] == '/' || (want[0] && want[1] == ':') || !slash || !strstr(want, "..")) continue;   /* (its own folder, or below it) */
        *slash = '\0';
        if ((size_t)snprintf(at, sizeof at, "%s/%s", dir, want) >= sizeof at) continue;
        path_normalize(at);
        if (!strncmp(at, dir, dl) && (at[dl] == '/' || !at[dl])) continue;   /* (below it: put back already) */
        int got = known_put_back(under, k, pv, at, lo);
        put = got < 0 ? -1 : put + got;
    }
    return put;
}

static int known_sheets(sqlite3 *db, known_t *k, pathvec_t *pv, const pathvec_t *cv)
{
    if (!k || !cv->n) return 0;
    /* (a round before this one, struct listcut, read the songs up to lo with
     * the sheet in its listing: those are as the sheet has them) */
    const char *lo = pv->cut ? pv->cut->lo : "";
    sqlite3_stmt *sheet = prep(db, "SELECT 1 FROM cues WHERE path=?1 AND kind=0 AND mtime=?2 AND size=?3");
    /* (the paths under "dir/": from "dir/" up to "dir0", '0' being the character after '/') */
    sqlite3_stmt *under = prep(db, "SELECT path, mtime, size, id FROM tracks WHERE cue=0 AND path>=?1||'/' AND path<?1||'0'");
    int rc = sheet && under ? 0 : -1, put = 0;
    cue_sheet_t *buf = NULL;
    pv->known = NULL;                           /* (pv_push: these by name, not ticked off again) */
    for (int i = 0; !rc && i < cv->n; i++) {
        const pent_t *e = &cv->v[i];
        sqlite3_reset(sheet);
        sqlite3_bind_text(sheet, 1, e->p, -1, SQLITE_STATIC);
        sqlite3_bind_int64(sheet, 2, e->mtime);
        sqlite3_bind_int64(sheet, 3, e->size);
        int step = sqlite3_step(sheet);
        sqlite3_reset(sheet);
        if (step == SQLITE_ROW) continue;       /* (as it was: what it splits isn't a track of its own) */
        if (step != SQLITE_DONE) { rc = -1; break; }
        char dir[LIB_PATH_MAX + 1];
        if (!dir_of(e->p, dir, sizeof dir)) continue;   /* (a path with no folder: none) */
        /* (its folder's, and those its FILE lines name above it: "../") */
        int got = known_put_back(under, k, pv, dir, lo);
        int away = got < 0 ? -1 : known_sheet_away(under, k, pv, e->p, dir, lo, &buf);
        if (got < 0 || away < 0) rc = -1;
        else put += got + away;
    }
    free(buf);
    pv->known = k;
    sqlite3_finalize(sheet);
    sqlite3_finalize(under);
    if (put) fprintf(stderr, "library: a new or changed CUE sheet: %d songs in its folder looked at again\n", put);
    if (rc) k->sheets_failed = 1;
    return rc;
}

/* While a write holds the lock, the thread runs at normal priority: a scan
 * or the levelling runs at nice 19, and with another such thread busy (the
 * levelling of a big library) a hold stretched to over half a second, which
 * the UI's and the player's writes waited out. Returns the nice to put back
 * (or NO_NICE: nothing changed). */
#define NO_NICE (-1000)
int lock_boost(void)
{
#ifdef __linux__
    id_t tid = (id_t)syscall(SYS_gettid);
    errno = 0;
    int n = getpriority(PRIO_PROCESS, tid);
    if (errno == 0 && n > 0 && setpriority(PRIO_PROCESS, tid, 0) == 0) return n;
#endif
    return NO_NICE;
}

void lock_unboost(int n)
{
#ifdef __linux__
    if (n != NO_NICE) setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), n);
#else
    (void)n;
#endif
}

/* Every statement reset (one left on a row keeps its read open, and a
 * write on that old snapshot fails): only where none is being stepped. */
void reset_all(sqlite3 *db)
{
    for (sqlite3_stmt *s = sqlite3_next_stmt(db, NULL); s; s = sqlite3_next_stmt(db, s))
        if (sqlite3_stmt_busy(s)) sqlite3_reset(s);
}

/* COMMIT: 0, or -1 (a full card), the transaction then rolled back if it is
 * still open: every later write would sit in it, never committed. */
int db_commit(sqlite3 *db)
{
    if (sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK) return 0;
    if (!sqlite3_get_autocommit(db)) sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}

/* 0, or -1: its commit failed (a full card), and it was rolled back */
int batch_end(batch_t *b)
{
    if (!b->open) return 0;
    reset_all(b->db);
    int rc = db_commit(b->db);
    b->open = 0;
    lock_unboost(b->nice);
    return rc;
}

/* The batch given up: nothing of it is kept. */
void batch_undo(batch_t *b)
{
    if (!b->open) return;
    reset_all(b->db);
    sqlite3_exec(b->db, "ROLLBACK", NULL, NULL, NULL);
    b->open = 0;
    lock_unboost(b->nice);
}

/* Before a write. IMMEDIATE: the write lock at once (waiting for another
 * connection's commit), on the newest snapshot. */
void batch_write(batch_t *b)
{
    if (b->open) return;
    reset_all(b->db);
    b->nice = lock_boost();   /* (before: once it has the lock, no moment at nice 19) */
    b->open = sqlite3_exec(b->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;   /* (else: one at a time) */
    if (!b->open) lock_unboost(b->nice);
    b->since = clock_fsec();
}

/* What a scan left to do, kept across scans (meta.scan_pending): batches
 * are committed as it goes, so one stopped half way (USB drive mode, a
 * shutdown) leaves tracks that albums, search and playlists don't show
 * yet. 1: composers to count again; 2: groups, playlists and search. */
static int64_t meta_get64(sqlite3 *db, const char *key)
{
    sqlite3_stmt *s = prep(db, "SELECT value FROM meta WHERE key=?");
    int64_t v = 0;
    if (s) {
        sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(s) == SQLITE_ROW) v = sqlite3_column_int64(s, 0);
    }
    sqlite3_finalize(s);
    return v;
}

static int meta_get(sqlite3 *db, const char *key) { return (int)meta_get64(db, key); }

static void meta_set64(sqlite3 *db, const char *key, int64_t v)
{
    sqlite3_stmt *s = prep(db, "INSERT INTO meta(key, value) VALUES(?, ?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    if (s) {
        sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_int64(s, 2, v);
        sqlite3_step(s);
    }
    sqlite3_finalize(s);
}

static void meta_set(sqlite3 *db, const char *key, int v) { meta_set64(db, key, v); }

/* A folder or file that's there but couldn't be looked at (the card's
 * reads failing, out of memory or file handles), not one that's gone. */
/* Listing the music folder says how far it has got, a few times a second:
 * cb(songs found so far, 0, "looking"), and for the files it then looks up
 * one by one (those the quick listing has otherwise than the library),
 * cb(files looked up, 0, "checking"). Without it the screen said "Looking
 * for music" and nothing more for as long as that took: 16 s on the owner's
 * library with every file to look up, minutes on a big one. */
double g_tell_every = 0.25;             /* (seconds between two reports; tests: 0) */
void library_test_progress_every(double s) { g_tell_every = s; }

static _Thread_local struct { lib_progress_cb cb; void *ctx; int found, checked; double at; } t_look;

static void look_tell(int checking)
{
    if (!t_look.cb) return;
    double now = clock_fsec();
    if (now - t_look.at < g_tell_every) return;
    t_look.at = now;
    if (checking) t_look.cb(t_look.checked, 0, "checking", t_look.ctx);
    else t_look.cb(t_look.found, 0, "looking", t_look.ctx);
}

/* A file's path the library can hold: 1,023 bytes (LIB_PATH_MAX). Each folder's name, a CUE
 * track's ("::NN@start-end" after it), a playlist's entry and a favourite's key
 * are kept in buffers that hold it, and each cut a longer one short without a
 * word (a CUE sheet's tracks folded into one row, a song in a folder above its
 * own, an entry gone from its playlist). Longer: left out, and said, the
 * first few of a walk. (The walks' own 2,048 bytes: a path cut there is over
 * this too.) */
static _Thread_local int t_too_long;

static int path_too_long(const char *path)
{
    size_t n = strlen(path);
    if (n <= LIB_PATH_MAX) return 0;
    if (t_too_long++ < 5) fprintf(stderr, "library: a path of %zu bytes (over %d) left out: %.80s...\n", n, LIB_PATH_MAX, path);
    return 1;
}

static int walk_error(int e)
{
    return e == EIO || e == ENOMEM || e == EMFILE || e == ENFILE;
}

static int cmp_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* A folder's own files first, then its folders in name order, as the quick
 * listings go (fatwalk, exfatwalk): near enough the order the scan sorts the
 * files in that names dropped in path order free whole blocks of them (pa_drop:
 * as a first scan's songs come in, and when a listing is held to a size,
 * struct listcut). In the card's own order a folder copied over last could
 * come anywhere, and its names were spread over every block. (The folder is
 * closed before its folders are gone into: one open at a time, not 16.) */
static void walk(const char *dir, pathvec_t *pv, pathvec_t *plv, pathvec_t *cv, pathvec_t *iv, int depth,
                 const volatile int *cancel)
{
    if (depth > 16 || flag_get(cancel)) return;
    DIR *d = opendir(dir);
    if (!d) {
        if (walk_error(errno)) pv->failed = 1;
        return;
    }
    struct dirent *e;
    char path[2048];
    char **sub = NULL;
    int nsub = 0, capsub = 0;
    for (;;) {
        errno = 0;
        if (!(e = readdir(d))) {
            if (errno) pv->failed = 1;         /* (the listing broke off: the rest isn't gone) */
            break;
        }
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (path_too_long(path)) continue;          /* (a folder: all in it longer still) */
        /* the listing says what's a folder: only music, playlists and CUE sheets are looked up */
        int kind = file_kind(path);
        if (kind == FILE_IMAGE && !iv) kind = FILE_OTHER;   /* (no images wanted from here) */
        if (e->d_type != DT_UNKNOWN && e->d_type != DT_DIR && kind == FILE_OTHER) continue;
        struct stat st;
        if (stat(path, &st)) {
            if (walk_error(errno)) pv->failed = 1;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            char **ns = vec_room(sub, nsub, &capsub, 16, sizeof *sub);
            if (ns) sub = ns;
            if (!ns || !(sub[nsub] = strdup(e->d_name))) pv->failed = 1;   /* (a folder not walked: the list isn't whole) */
            else nsub++;
        }
        else if (S_ISREG(st.st_mode) && kind == FILE_MUSIC) {
            pv_push(pv, path, &st);
            t_look.found++;
            look_tell(0);
        }
        else if (S_ISREG(st.st_mode) && kind == FILE_LIST) pv_push(plv, path, &st);
        else if (S_ISREG(st.st_mode) && kind == FILE_SHEET) pv_push(cv, path, &st);
        else if (S_ISREG(st.st_mode) && kind == FILE_IMAGE) pv_push(iv, path, &st);
    }
    closedir(d);
    if (nsub > 1) qsort(sub, (size_t)nsub, sizeof *sub, cmp_name);
    for (int i = 0; i < nsub; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, sub[i]);
        walk(path, pv, plv, cv, iv, depth + 1, cancel);
        free(sub[i]);
    }
    free(sub);
}

int cmp_pent(const void *a, const void *b) { return strcmp(((const pent_t *)a)->p, ((const pent_t *)b)->p); }

/* ---------- the fast walk ----------
 * Listing the music folder through the kernel costs ~20 s on the H2's card;
 * reading its FAT directly (fatwalk) a few. Its list is used when it's what
 * the library holds already (nothing changed: the usual case), or when every
 * difference checks out through the kernel (music added or removed): each
 * file it has that the library hasn't, or has with another date or size, is
 * looked up (stat), and its date and size taken from there; each one the
 * library has that it hasn't must be gone. Any that doesn't (a name the FAT
 * reading spells otherwise, a folder it missed) and the folder is walked as
 * usual: a mistake in the FAT reading can't drop music. */
typedef struct { pathvec_t *pv, *plv, *cv, *iv; const volatile int *cancel; } fw_ctx_t;

static int fw_file(const char *path, int64_t mtime, int64_t size, void *ctx)
{
    fw_ctx_t *c = ctx;
    if (path_too_long(path)) return flag_get(c->cancel);
    struct stat st = {0};
    st.st_mtime = (time_t)mtime;
    st.st_size = (off_t)size;
    int kind = file_kind(path);
    if (kind == FILE_MUSIC) {
        pv_push(c->pv, path, &st);
        t_look.found++;
        look_tell(0);
    }
    else if (kind == FILE_LIST) pv_push(c->plv, path, &st);
    else if (kind == FILE_SHEET) pv_push(c->cv, path, &st);
    else if (kind == FILE_IMAGE) pv_push(c->iv, path, &st);
    return flag_get(c->cancel);
}

/* The music files in `pv` and sheets in `cv` (both sorted) against the
 * library's files (its tracks', and those in `cues`), dates and sizes: each
 * entry marked (st: new, the same, changed; a track as it is with its id, so
 * the scan needn't look it up), and how many differ. The library's rows are
 * read as they lie (one pass over the table, ~1-2 s for 50,000 songs on the
 * H2) and each looked for in the lists (in memory); in path order they came
 * through the index, a seek a row: 10 s and more.
 *
 * verify (the lists are the FAT reading's, fatwalk): what differs is checked
 * through the kernel: a file with another date or size is looked up (stat)
 * and its date and size taken from there; one the library has that the lists
 * haven't must be gone. One that doesn't check out (logged: one that comes
 * back at every scan, a name the FAT reading spells otherwise than the
 * kernel, means the slow walk each time): -1. New files aren't looked up
 * when there are many (50,000 lookups on a first scan: two minutes): reading
 * their tags finds one that isn't there (library_scan then walks the folder
 * instead). */
#define FW_STAT_NEW 256
static int fw_differs(const char *what, const char *path)
{
    fprintf(stderr, "library: fast walk: %s %s: walking the folder\n", what, path);
    return -1;
}

/* A file the lists have with another date or size than the library: there,
 * as a file, and really changed; the kernel's date and size in e. 0, or -1 */
static int fw_check(pent_t *e, int64_t lib_mtime, int64_t lib_size)
{
    struct stat st;
    t_look.checked++;
    look_tell(1);
    if (stat(e->p, &st) || !S_ISREG(st.st_mode)) return fw_differs("not found by the kernel:", e->p);
    if ((int64_t)st.st_mtime == lib_mtime && (int64_t)st.st_size == lib_size)
        return fw_differs("date or size read otherwise:", e->p);   /* (it hasn't changed after all) */
    e->mtime = (int64_t)st.st_mtime;
    e->size = (int64_t)st.st_size;
    return 0;
}


static int g_test_against_fails;
void library_test_against_fails(int at_row) { g_test_against_fails = at_row; }

static int against_library(library_t *lib, pathvec_t *pv, pathvec_t *cv, int verify)
{
    int changed = 0, gone = 0, added = 0, bad = 0;
    /* (a round's listing, struct listcut: the music after its cut is the next round's) */
    const char *cut = pv->cut && pv->cut->cut[0] ? pv->cut->cut : NULL;
    for (int i = 0; i < pv->n; i++) pv->v[i].st = ST_NEW;
    for (int i = 0; i < cv->n; i++) cv->v[i].st = ST_NEW;
    for (int pass = 0; pass < 2 && !bad; pass++) {
        sqlite3_stmt *s = prep(lib->db, pass == 0 ? "SELECT path, mtime, size, id, tags_v FROM tracks WHERE cue=0"
                                                  : "SELECT path, mtime, size, 0, 0, kind FROM cues");
        if (!s) return -1;
        int rc = SQLITE_DONE, rows = 0;
        while (!bad && (rc = g_test_against_fails && ++rows == g_test_against_fails ? SQLITE_IOERR : sqlite3_step(s)) == SQLITE_ROW) {
            const char *p = (const char *)sqlite3_column_text(s, 0);
            if (!p) continue;
            if (cut && (pass == 0 || sqlite3_column_int(s, 5) != 0) && strcmp(p, cut) > 0) continue;
            pent_t *e = NULL;
            int j = pass == 1 && sqlite3_column_int(s, 5) == 0 ? -1 : pv_find(pv, p);   /* (kind 0: a .cue) */
            if (j >= 0) e = &pv->v[j];
            else if (pass == 1 && (j = pv_find(cv, p)) >= 0) e = &cv->v[j];
            if (!e && pass == 0 && pv->known && idset_has(&pv->known->same, sqlite3_column_int64(s, 3)))
                continue;                                /* (there, as it is: ticked off by the listing) */
            if (!e) {                                    /* only in the library: gone? */
                struct stat st;
                if (verify && (!stat(p, &st) || errno != ENOENT)) { bad = fw_differs("missed:", p); break; }
                gone++;
                continue;
            }
            int64_t mt = sqlite3_column_int64(s, 1), sz = sqlite3_column_int64(s, 2);
            if (mt != e->mtime || sz != e->size) {
                if (verify && fw_check(e, mt, sz)) { bad = 1; break; }
                if (e->st != ST_CHANGED) changed++;
                e->st = ST_CHANGED;
            } else if (e->st == ST_NEW) {
                int v = sqlite3_column_int(s, 4);
                uint64_t id = (uint64_t)sqlite3_column_int64(s, 3);
                int done = pass == 0 && id > 0 && id <= UINT32_MAX && (v >= TAGS_V || (v >= 1 && !cue_in_tags(p)));
                e->st = done ? ST_SAME : ST_LOOK;
                if (done) e->tid = (uint32_t)id;
            }
        }
        sqlite3_finalize(s);
        /* The fast walk's list is only as good as this check of it: one that
         * stopped at a failed step (the card not answering, no memory) has
         * checked nothing past that row. Ended there as at the table's end,
         * a list with a folder missing was taken, and that folder's songs
         * dropped as gone. */
        if (verify && !bad && rc != SQLITE_DONE) {
            fprintf(stderr, "library: fast walk: the check against the library stopped (%d): the folders walked\n", rc);
            bad = 1;
        }
    }
    if (bad) return -1;
    for (int i = 0; i < pv->n; i++) added += pv->v[i].st == ST_NEW;
    for (int i = 0; i < cv->n; i++) added += cv->v[i].st == ST_NEW;
    /* a few new files (an album or ten copied over): looked up as well, their
     * dates and sizes the kernel's, as the files' beside them */
    if (verify && added <= FW_STAT_NEW)
        for (int k = 0; k < 2; k++) {
            pathvec_t *v = k ? cv : pv;
            for (int i = 0; i < v->n; i++) {
                struct stat st;
                if (v->v[i].st != ST_NEW) continue;
                if (stat(v->v[i].p, &st) || !S_ISREG(st.st_mode)) return fw_differs("not found by the kernel:", v->v[i].p);
                v->v[i].mtime = (int64_t)st.st_mtime;
                v->v[i].size = (int64_t)st.st_size;
            }
        }
    if (verify && (added || changed || gone))
        fprintf(stderr, "library: fast walk: %d new, %d changed, %d gone (checked)\n", added, changed, gone);
    return added + changed + gone;
}

/* A walk's whole listing as one number (every music file, sheet, image and
 * playlist with its date and size, in any order): the same as the last
 * finished scan's (meta.scan_sig), the library is as that scan left it. */
static uint64_t listing_sig(const pathvec_t *const *v, int nv)
{
    /* (v[0]: the music; those ticked off as the library has them aren't in
     * it, and their part was added up as they were: known_same; the
     * images' part added up as they came: imgnotes_add) */
    uint64_t sum = v[0]->known ? v[0]->known->sum : 0, n = v[0]->known ? v[0]->known->count : 0;
    for (int k = 0; k < nv; k++)
        if (v[k]->notes) {
            sum += v[k]->notes->sum;
            n += v[k]->notes->count;
        }
    for (int k = 0; k < nv; k++)
        for (int i = 0; i < v[k]->n; i++, n++) {
            const pent_t *e = &v[k]->v[i];
            uint64_t h = fnv64(SIG_SEED + (uint64_t)k, e->p, strlen(e->p));
            h = fnv64(h, &e->mtime, sizeof e->mtime);
            h = fnv64(h, &e->size, sizeof e->size);
            sum += h * SIG_MIX;
        }
    sum ^= n * 0xC2B2AE3D27D4EB4FULL;
    return (sum & 0x7fffffffffffffffULL) | 1;            /* (never 0: none kept) */
}

static lib_fatwalk_fn g_fatwalk;

void library_test_fatwalk(lib_fatwalk_fn fn) { g_fatwalk = fn; }

void library_set_fast_walk(library_t *lib, const char *dev, const char *mount)
{
    snprintf(lib->fw_dev, sizeof lib->fw_dev, "%s", dev ? dev : "");
    snprintf(lib->fw_mount, sizeof lib->fw_mount, "%s", mount ? mount : "");
}

/* The fast walk of `root`, if it's set up and the result is the library as it
 * is, or differs only where the kernel agrees: 1 (pv, plv filled, sorted),
 * else 0 (and they're left empty). */
static int fast_walk(library_t *lib, const char *root, pathvec_t *pv, pathvec_t *plv, pathvec_t *cv, pathvec_t *iv)
{
    size_t ml = strlen(lib->fw_mount);
    if (!lib->fw_dev[0] || !ml || strncmp(root, lib->fw_mount, ml) || (root[ml] != '/' && root[ml] != '\0'))
        return 0;
    const char *rel = root[ml] == '/' ? root + ml + 1 : "";
    sync();   /* fatwalk reads the partition itself: nothing may wait in the cache */
    fw_ctx_t c = {pv, plv, cv, iv, &lib->cancel};
    known_t *known = pv->known;
    if ((g_fatwalk ? g_fatwalk : fatwalk)(lib->fw_dev, lib->fw_mount, rel, fw_file, &c) == 0 && !lib->cancel) {
        if (known_sheets(lib->db, known, pv, cv)) return 1;   /* (listed again the old way, by the scan) */
        qsort(pv->v, (size_t)pv->n, sizeof *pv->v, cmp_pent);
        qsort(cv->v, (size_t)cv->n, sizeof *cv->v, cmp_pent);
        /* every track ticked off and no other music file or sheet: the
         * library's files are the listing's (no second pass over the table) */
        if (known && !pv->n && !cv->n && !pv->failed && known->n_same == known->rows) return 1;
        if (against_library(lib, pv, cv, 1) >= 0) return 1;
    }
    struct listcut *lc = pv->cut;
    imgnotes_t *notes = iv->notes;
    lists_free(pv, plv, cv, iv);
    known_reset(known);
    pv->known = known;
    if (lc) listcut_begin(lc, pv, iv, lc->table);   /* (the slow walk held to the budget too) */
    iv->notes = notes;
    return 0;
}

/* The music folder listed: the fast walk if it may be used and will do (1),
 * else the folder walked (0). Each listing counts its songs from nothing (the
 * "looking" count): a fast walk that failed and the walk after it counted on
 * from one another, and the screen said twice the songs there are. */
static int list_music(library_t *lib, const char *root, int allow_fast, pathvec_t *pv, pathvec_t *plv, pathvec_t *cv,
                      pathvec_t *iv)
{
    t_look.found = 0;
    int fast = allow_fast ? fast_walk(lib, root, pv, plv, cv, iv) : 0;
    if (!fast) {
        t_look.found = 0;
        walk(root, pv, plv, cv, iv, 0, &lib->cancel);
        if (!lib->cancel) known_sheets(lib->db, pv->known, pv, cv);
    }
    return fast;
}

/* ---------- the scan's reads, done by the helper (reader.h) ----------
 * A file's tags, the CUE sheet in them, and a cover decoded small from an
 * image file or from a song's own picture: what a scan runs on files it has
 * never seen. library_reader_do is the helper's side. */

int library_reader_do(int op, const char *path, unsigned char **out, size_t *len)
{
    switch (op) {
    case RD_TAGS: {
        tags_t *t = malloc(sizeof *t);
        if (!t) return -1;
        int r = tags_read(path, t);
        *out = (unsigned char *)t;
        *len = sizeof *t;
        return r ? -1 : 0;
    }
    case RD_SHEET: {
        char *text = NULL;
        size_t n = 0;
        if (tags_cuesheet(path, &text, &n)) return -1;
        *out = (unsigned char *)text;
        *len = n;
        return 0;
    }
    case RD_ART_FILE:
    case RD_ART_TRACK: {
        int w = 0, h = 0;
        g_art_later = 0;
        unsigned char *img = op == RD_ART_FILE ? art_from_file(path, &w, &h) : art_from_track(path, &w, &h);
        if (!img || w <= 0 || h <= 0) { free(img); return g_art_later ? RD_UNREAD : -1; }
        size_t n = (size_t)w * (size_t)h * 3;
        unsigned char *b = malloc(8 + n);          /* its width and height, then the pixels */
        if (b) {
            int32_t wh[2] = {w, h};
            memcpy(b, wh, 8);
            memcpy(b + 8, img, n);
            *out = b;
            *len = 8 + n;
        }
        free(img);
        return b ? 0 : -1;
    }
    default: return -1;
    }
}

/* What the helper may take for one file: the memory available now less a
 * reserve for everything else (the player, the music it is playing), and at
 * least RD_LEAST_KB. Under RD_FULL_KB it is "short": a file that fails then
 * may only have wanted more than there was at that moment (a song playing,
 * Wi-Fi and Bluetooth on), so nothing is concluded about it and a later scan
 * reads it again. With RD_FULL_KB or more a failure is the file's own. 0
 * where the system doesn't say what is available (not the H2): no limit. */
#define RD_RESERVE_KB 2048
#define RD_LEAST_KB   1024
#define RD_FULL_KB    4096
static long g_test_budget = -1;

void library_test_reader_budget(long kb) { g_test_budget = kb; }

long library_reader_budget(int *is_short) { return rd_budget(is_short); }

long rd_budget(int *is_short)
{
    long avail = 0;
    if (g_test_budget >= 0) avail = g_test_budget + RD_RESERVE_KB;
    else {
        /* Read again after 100 ms: /proc/meminfo costs 110 us a read on the H2,
         * ~5.5 s of a 50,000-song first scan when read for every file (a song's
         * tags take ~7 ms, so about one read in 15 now). Only a figure with
         * room to spare is used again: one near "short" could be gone in
         * those 100 ms (Shuffle all taking 8 MB while a scan runs), and a
         * cap set on it could get the helper, or the player, killed. A read
         * that failed isn't kept (0 would be no cap at all). */
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
        static double at = -1;
        static long had;
        double now = clock_fsec();
        pthread_mutex_lock(&mu);
        if (at >= 0 && now - at < 0.1 && now >= at && had >= RD_RESERVE_KB + 4 * RD_FULL_KB) avail = had;
        else {
            avail = mem_available_kb();
            had = avail;
            at = avail > 0 ? now : -1;
        }
        pthread_mutex_unlock(&mu);
    }
    *is_short = 0;
    if (avail <= 0) return 0;
    long b = avail - RD_RESERVE_KB;
    *is_short = b < RD_FULL_KB;
    return b < RD_LEAST_KB ? RD_LEAST_KB : b;
}

/* A file's tags: 0, -1 (not read: t emptied), or READER_DIED (the helper
 * died on it twice running, or hung). *later (if given): it wasn't read, and
 * the helper was short of memory for it (rd_budget): again at a later scan. */
static int rd_tags(const char *path, tags_t *t, int *later)
{
    if (later) *later = 0;
    if (reader_on()) {
        int st, is_short;
        unsigned char *b;
        size_t n;
        long budget = rd_budget(&is_short);
        int r = reader_call(RD_TAGS, path, budget, &st, &b, &n);
        if (r == 0) {
            if (st == 0 && n == sizeof *t) memcpy(t, b, n);
            else { memset(t, 0, sizeof *t); st = -1; }
            free(b);
            if (st && later) *later = is_short;
            return st;
        }
        if (r == READER_DIED) {
            memset(t, 0, sizeof *t);
            if (later) *later = is_short;
            return r;
        }
    }
    return tags_read(path, t) ? -1 : 0;
}

/* The sheet in a file's tags (as tags_cuesheet) */
static int rd_sheet(const char *path, char **text, size_t *len)
{
    if (reader_on()) {
        int st, is_short;
        unsigned char *b;
        size_t n;
        int r = reader_call(RD_SHEET, path, rd_budget(&is_short), &st, &b, &n);
        if (r == READER_DIED) return -1;
        if (r == 0) {
            char *t = st == 0 && b ? realloc(b, n + 1) : NULL;
            if (!t) { free(b); return -1; }
            t[n] = '\0';
            *text = t;
            *len = n;
            return 0;
        }
    }
    return tags_cuesheet(path, text, len);
}

/* ---------- CUE sheets ---------- */

/* The tag reader's version, noted with a file it couldn't read (cues kind 3,
 * nfiles): raised when it reads more (2: ID3v2.2, extended headers, ID3v1),
 * those files are tried again. */
#define TAGS_READER 2

/* A file tags_read() failed on that is there and can be read: its format
 * then (noted, not read again), not the card or the memory (tried again
 * at the next scan). */
static int readable(const char *path)
{
    FILE *f = fopen(path, "rbe");
    char b[16];
    int ok = f && fread(b, 1, sizeof b, f) > 0;
    if (f) fclose(f);
    return ok;
}

/* Formats whose tags can hold a CUE sheet: files read before tags_v 2 are
 * read again for it, once. */
static int cue_in_tags(const char *path)
{
    const char *e = path_ext(path);
    return !strcasecmp(e, "flac") || !strcasecmp(e, "wv") || !strcasecmp(e, "ape");
}

int pv_find(const pathvec_t *pv, const char *p)
{
    pent_t k = {.p = (char *)p, .cue = -1};
    const pent_t *hit = pv->n ? bsearch(&k, pv->v, (size_t)pv->n, sizeof *pv->v, cmp_pent) : NULL;
    return hit ? (int)(hit - pv->v) : -1;
}

/* The first entry not before `p` (sorted). */
static int pv_lower(const pathvec_t *pv, const char *p)
{
    int lo = 0, hi = pv->n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (strcmp(pv->v[mid].p, p) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* The music file a sheet's FILE line names, among the walk's (sorted): its
 * index, or -1. The name as written; else the same name with another
 * extension (a sheet made for the WAV rip, kept with the FLAC); else, for a
 * sheet of one file, the file named like the sheet. Case ignored, as FAT does;
 * a Windows path's folders (C:\Rips\...) are not ours: just its name. */
static int cue_resolve(const pathvec_t *pv, const char *sheet, const char *name, int single)
{
    char want[300], dir[1400];
    snprintf(want, sizeof want, "%s", name);
    for (char *c = want; *c; c++)
        if (*c == '\\') *c = '/';
    const char *sl = strrchr(sheet, '/');
    int dl = sl ? (int)(sl - sheet) : 0;
    char *slash = strrchr(want, '/');
    const char *base = slash ? slash + 1 : want;
    if (want[0] == '/' || (want[0] && want[1] == ':')) {
        if (!slash && want[1] == ':') base = want + 2;
        snprintf(dir, sizeof dir, "%.*s", dl, sheet);
    } else if (slash) {
        *slash = '\0';                               /* a folder below the sheet's */
        snprintf(dir, sizeof dir, "%.*s/%s", dl, sheet, want);
        path_normalize(dir);
    } else {
        snprintf(dir, sizeof dir, "%.*s", dl, sheet);
    }
    size_t pl = strlen(dir);
    if (pl + 2 >= sizeof dir || !*base) return -1;
    dir[pl++] = '/';
    dir[pl] = '\0';
    const char *bdot = strrchr(base, '.');
    size_t stem = bdot ? (size_t)(bdot - base) : strlen(base);
    const char *cname = sl ? sl + 1 : sheet, *cdot = strrchr(cname, '.');
    size_t cstem = cdot ? (size_t)(cdot - cname) : strlen(cname);
    int best = -1, rank = 9;
    for (int j = pv_lower(pv, dir); j < pv->n && !strncmp(pv->v[j].p, dir, pl); j++) {
        const char *f = pv->v[j].p + pl;
        if (strchr(f, '/')) continue;                /* in a folder further down */
        if (!strcasecmp(f, base)) return j;
        const char *dot = strrchr(f, '.');
        size_t fl = dot ? (size_t)(dot - f) : strlen(f);
        if (rank > 1 && fl == stem && !strncasecmp(f, base, fl)) { best = j; rank = 1; }
        else if (single && rank > 2 && fl == cstem && !strncasecmp(f, cname, fl)) { best = j; rank = 2; }
    }
    return best;
}

/* The tracks table's upserts (a file's: scan_once; a sheet's track: cue_stmts_prep;
 * a first scan's: direct_open) start alike: the columns bind_tags fills (?1 to
 * ?24) with seen and tags_v, their values, and what a row there already takes
 * from the file again. */
#define TRACK_COLS "path, mtime, size, title, artist, album_artist, album, genre, year, disc, track," \
                   " codec, rate, bits, channels, duration_ms, has_pic, seen," \
                   " rg_state, rg_track, rg_track_peak, rg_album, rg_album_peak, composer, tags_v, comp"
#define TRACK_VALS "?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,1,?,?,?,?,?,?,2,?"
#define TRACK_SET_TAGS "mtime=excluded.mtime, size=excluded.size, title=excluded.title," \
                       " artist=excluded.artist, album_artist=excluded.album_artist, album=excluded.album," \
                       " genre=excluded.genre, year=excluded.year, disc=excluded.disc, track=excluded.track," \
                       " codec=excluded.codec, rate=excluded.rate, bits=excluded.bits, channels=excluded.channels," \
                       " duration_ms=excluded.duration_ms, has_pic=excluded.has_pic, comp=excluded.comp"

/* The scan's statements for CUE sheets. */
typedef struct {
    sqlite3_stmt *known, *split, *put_sheet, *plain;   /* the .cue files */
    sqlite3_stmt *look, *parts;                /* a split music file, unchanged */
    sqlite3_stmt *put_file, *up, *id;          /* ...or written again */
    idset_t *seen;                             /* the tracks found (library_scan) */
    int retry;                                 /* files that couldn't be read are read again (library_scan_retry_unread):
                                                * 1 the damaged ones, 2 those the reader stopped on as well */
    int db_failed;                             /* a lookup in the library failed (scan_row): nothing is dropped as gone */
    int unread;                                /* sheets that changed and couldn't be read just now: as they were, tried again */
} cue_stmts_t;

/* A step of one of the scan's lookups: 1 a row, 0 none. A step that failed
 * (a read the card didn't answer, no memory, busy) is neither, and says so:
 * taken for "not in the library", the song wasn't ticked off as found, and
 * the scan's end dropped its row as gone, with its plays, its favourite and
 * its place in playlists. A scan with any such failure drops nothing. */
static int g_test_lookups_fail;
void library_test_scan_lookups_fail(int on) { g_test_lookups_fail = on; }

static int scan_row(sqlite3_stmt *s, int *failed)
{
    int rc = g_test_lookups_fail ? SQLITE_IOERR : sqlite3_step(s);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) *failed = 1;
    return rc == SQLITE_ROW;
}

static int cue_stmts_prep(sqlite3 *db, cue_stmts_t *c)
{
    c->known = prep(db, "SELECT mtime, size, nfiles FROM cues WHERE path=? AND kind=0");
    c->split = prep(db, "SELECT path FROM cues WHERE kind=1 AND sheet=?");
    c->plain = prep(db, "SELECT 1 FROM tracks WHERE path=?1 AND cue=0 AND mtime=?2 AND size=?3"
                        " UNION ALL SELECT 1 FROM cues WHERE path=?1 AND kind=3 AND mtime=?2 AND size=?3");
    c->put_sheet = prep(db,
        "INSERT INTO cues(path, mtime, size, kind, sheet, nfiles, seen) VALUES(?,?,?,0,NULL,?,1)"
        " ON CONFLICT(path) DO UPDATE SET mtime=excluded.mtime, size=excluded.size, kind=0, sheet=NULL,"
        " nfiles=excluded.nfiles, seen=1");
    c->look = prep(db, "SELECT mtime, size, kind, sheet, nfiles FROM cues WHERE path=?");
    /* a file's tracks: their paths are the file's and then "::" (cue.h) */
    c->parts = prep(db, "SELECT id FROM tracks WHERE path>=?1||'::' AND path<?1||':;' AND cue>0");
    c->id = prep(db, "SELECT id FROM tracks WHERE path=?");
    c->put_file = prep(db,
        "INSERT INTO cues(path, mtime, size, kind, sheet, nfiles, seen) VALUES(?,?,?,?,?,?,1)"
        " ON CONFLICT(path) DO UPDATE SET mtime=excluded.mtime, size=excluded.size, kind=excluded.kind,"
        " sheet=excluded.sheet, nfiles=excluded.nfiles, seen=1");
    /* As a file's upsert, but a measured gain stays while it's the same part
     * of the same file (the path says the part; date and size are the file's)
     * and the sheet doesn't give one now: an edited title costs nothing. */
#define CUE_KEEP_RG "(tracks.mtime IS excluded.mtime AND tracks.size IS excluded.size AND tracks.rg_state IN (2,3)" \
                    " AND excluded.rg_state=0)"
    c->up = prep(db,
        "INSERT INTO tracks(" TRACK_COLS ", cue, sort)"
        " VALUES(" TRACK_VALS ",?,songkey(?4))"
        " ON CONFLICT(path) DO UPDATE SET " TRACK_SET_TAGS ", seen=1,"
        RG_KEEP_SET_SQL(CUE_KEEP_RG, "", "excluded.") ","
        " composer=excluded.composer, tags_v=2, cue=excluded.cue, sort=excluded.sort, search=NULL");
#undef CUE_KEEP_RG
    return c->known && c->split && c->put_sheet && c->plain && c->look && c->parts && c->put_file && c->up && c->id ? 0 : -1;
}

static void cue_stmts_free(cue_stmts_t *c)
{
    sqlite3_finalize(c->known); sqlite3_finalize(c->split); sqlite3_finalize(c->put_sheet); sqlite3_finalize(c->plain);
    sqlite3_finalize(c->look); sqlite3_finalize(c->parts); sqlite3_finalize(c->id);
    sqlite3_finalize(c->put_file); sqlite3_finalize(c->up);
}

/* The sheet's buffer, made the first time one is read (65 KB: not on a thread's stack). */
static cue_sheet_t *sheet_buf(cue_sheet_t **s)
{
    if (!*s) *s = malloc(sizeof **s);
    return *s;
}

/* Which music files the .cue files split into tracks: each one's `cue` (in
 * pv) is the sheet's index in cv; a sheet's own `cue` says whether it changed.
 * A sheet as it was isn't read again: what it split is in `cues` (read again
 * only if fewer files than it names are there: one may have arrived since;
 * one there before, as it was, that stayed a track of its own, stays so).
 * Nothing is written here: a sheet's row is, at the end (cue_put_sheets),
 * once the files it splits are, or a scan stopped half way would leave a
 * changed sheet noted as it is, its tracks as they were. */
static void cue_claim(cue_stmts_t *c, pathvec_t *pv, pathvec_t *cv, cue_sheet_t **sheet)
{
    for (int k = 0; k < cv->n; k++) {
        pent_t *e = &cv->v[k];
        int same = 0, want = 0, got = 0, had = -1;
        sqlite3_reset(c->known);
        sqlite3_bind_text(c->known, 1, e->p, -1, SQLITE_STATIC);
        int there = scan_row(c->known, &c->db_failed);
        if (there) had = sqlite3_column_int(c->known, 2);
        same = there && sqlite3_column_int64(c->known, 0) == e->mtime && sqlite3_column_int64(c->known, 1) == e->size;
        sqlite3_reset(c->known);
        /* A sheet that changed and can't be read just now (the card not
         * answering, no memory for it): as it was at the last scan, and read
         * at the next. (It claimed nothing and was written down as read, with
         * no files: its album's songs were dropped, the file became one long
         * track, and the sheet wasn't read again until something touched it.) */
        int read_ok = !same && sheet_buf(sheet) && cue_read(e->p, *sheet) > 0;
        /* (an empty file is read, and says nothing: not this) */
        int unread = !same && !read_ok && e->size > 0 && (!*sheet || !readable(e->p));
        if (unread) c->unread++;
        if (unread && there) same = 1;
        if (same) {
            want = had;
            sqlite3_reset(c->split);
            sqlite3_bind_text(c->split, 1, e->p, -1, SQLITE_STATIC);
            while (scan_row(c->split, &c->db_failed)) {
                int j = pv_find(pv, (const char *)sqlite3_column_text(c->split, 0));
                if (j >= 0 && pv->v[j].cue < 0) { pv->v[j].cue = k; got++; }
            }
            sqlite3_reset(c->split);
            read_ok = got < want && sheet_buf(sheet) && cue_read(e->p, *sheet) > 0;
        }
        if (read_ok) {
            cue_sheet_t *s = *sheet;
            want = 0;
            for (int f = 0; f < s->nfiles; f++) {
                if (cue_file_tracks(s, f) < 2) continue;   /* a sheet for one track per file: they're tracks already */
                want++;
                int j = cue_resolve(pv, e->p, s->files[f], s->nfiles == 1);
                if (j < 0 || pv->v[j].cue >= 0) continue;
                if (same) {
                    sqlite3_reset(c->plain);
                    sqlite3_bind_text(c->plain, 1, pv->v[j].p, -1, SQLITE_STATIC);
                    sqlite3_bind_int64(c->plain, 2, pv->v[j].mtime);
                    sqlite3_bind_int64(c->plain, 3, pv->v[j].size);
                    int plain = scan_row(c->plain, &c->db_failed);
                    sqlite3_reset(c->plain);
                    if (plain) continue;
                }
                pv->v[j].cue = k;
            }
        }
        e->cue = !same;
        e->want = want;
        e->put = (!same || want != had) && !(unread && !there);   /* (a new one not read: not noted as read) */
        if (e->put && !there) e->put = 2;          /* (new: cue_put_round may write it before the end) */
    }
}

/* The sheets' rows that changed (cue_claim), in the scan's last batch. */
static void cue_put_sheets(cue_stmts_t *c, const pathvec_t *cv)
{
    for (int k = 0; k < cv->n; k++) {
        const pent_t *e = &cv->v[k];
        if (!e->put) continue;
        sqlite3_reset(c->put_sheet);
        sqlite3_bind_text(c->put_sheet, 1, e->p, -1, SQLITE_STATIC);
        sqlite3_bind_int64(c->put_sheet, 2, e->mtime);
        sqlite3_bind_int64(c->put_sheet, 3, e->size);
        sqlite3_bind_int(c->put_sheet, 4, e->want);
        sqlite3_step(c->put_sheet);
        sqlite3_reset(c->put_sheet);
    }
}

/* A round with a cut ends (struct listcut): the rows of the new sheets whose
 * files are all split now (this round's, or before), written at once, not
 * at the scan's end. Each round lists the card again: a new sheet's folder
 * is put back by name for it every time (known_sheets), and every new sheet
 * read again (cue_claim), for every round, and at every start after a
 * stop: 6,948 songs looked at again in each round on the Mac's 44,000-song
 * library. A new sheet only: a changed one's old tracks go at the scan's
 * end, and noted as it is before, a stop would leave them for good. */
static void cue_put_round(cue_stmts_t *c, pathvec_t *pv, pathvec_t *cv)
{
    int *claimed = calloc((size_t)cv->n + 1, sizeof *claimed);
    if (!claimed) return;                          /* (no memory: at the end, as before) */
    for (int i = 0; i < pv->n; i++)
        if (pv->v[i].cue >= 0 && pv->v[i].cue < cv->n) claimed[pv->v[i].cue]++;
    for (int k = 0; k < cv->n; k++) {
        pent_t *e = &cv->v[k];
        if (e->put != 2 || claimed[k] != e->want) continue;
        sqlite3_reset(c->put_sheet);
        sqlite3_bind_text(c->put_sheet, 1, e->p, -1, SQLITE_STATIC);
        sqlite3_bind_int64(c->put_sheet, 2, e->mtime);
        sqlite3_bind_int64(c->put_sheet, 3, e->size);
        sqlite3_bind_int(c->put_sheet, 4, e->want);
        sqlite3_step(c->put_sheet);
        sqlite3_reset(c->put_sheet);
    }
    free(claimed);
}

/* Track `path`, just written: found. */
static void cue_found(cue_stmts_t *c, const char *path)
{
    sqlite3_reset(c->id);
    sqlite3_bind_text(c->id, 1, path, -1, SQLITE_TRANSIENT);
    if (scan_row(c->id, &c->db_failed)) idset_add(c->seen, sqlite3_column_int64(c->id, 0));
    sqlite3_reset(c->id);
}

/* File f's row in `cues` stays, and the tracks it is split into are found. */
static void cue_keep(cue_stmts_t *c, pent_t *f)
{
    f->kept = 1;
    sqlite3_reset(c->parts);
    sqlite3_bind_text(c->parts, 1, f->p, -1, SQLITE_STATIC);
    while (scan_row(c->parts, &c->db_failed)) idset_add(c->seen, sqlite3_column_int64(c->parts, 0));
    sqlite3_reset(c->parts);
}

/* A file with a row of its own in `cues` that couldn't be read just now for
 * want of memory or of the card: it stays as it was. One set aside as
 * unreadable (kind 3) stays set aside. (Tried again because a Rescan asked,
 * it had its row dropped as "no longer true": gone from Files not read, and
 * read again at every scan.) One split into its sheet's tracks keeps them:
 * they are found. (None was, and a changed album that couldn't be read at
 * that moment lost every track, with their plays; the next scan made them
 * again as new songs.) */
static void cue_keep_unread(cue_stmts_t *c, pent_t *f)
{
    sqlite3_reset(c->look);
    sqlite3_bind_text(c->look, 1, f->p, -1, SQLITE_STATIC);
    int there = scan_row(c->look, &c->db_failed);
    sqlite3_reset(c->look);
    if (!there) return;
    cue_keep(c, f);
}

/* A split music file (or one that can't be read: kind 3) as it was at the
 * last scan (`kind` and `sheet` as then): its tracks and its row are kept,
 * nothing written. 1 if so. */
static int cue_unchanged(cue_stmts_t *c, pent_t *f, int kind, const char *sheet)
{
    sqlite3_reset(c->look);
    sqlite3_bind_text(c->look, 1, f->p, -1, SQLITE_STATIC);
    int same = scan_row(c->look, &c->db_failed) && sqlite3_column_int64(c->look, 0) == f->mtime &&
               sqlite3_column_int64(c->look, 1) == f->size && sqlite3_column_int(c->look, 2) == kind;
    if (same) {
        const char *was = (const char *)sqlite3_column_text(c->look, 3);
        same = kind == 3 ? 1 : sheet ? was && !strcmp(was, sheet) : was == NULL;   /* (kind 3: `sheet` is why) */
        if (kind == 3 && sqlite3_column_int(c->look, 4) < TAGS_READER) same = 0;   /* (a newer reader may manage) */
        if (kind == 3 && c->retry && (c->retry == 2 || !was)) same = 0;           /* (asked to try again) */
    }
    sqlite3_reset(c->look);
    if (!same) return 0;
    cue_keep(c, f);
    return 1;
}

/* File f's row in `cues` written (kind 1 or 2: split into tracks, `sheet` the
 * .cue or NULL; kind 3: not readable, `sheet` why): it stays. */
static void cue_put_file(cue_stmts_t *c, pent_t *f, int kind, const char *sheet, int nfiles)
{
    sqlite3_reset(c->put_file);
    sqlite3_bind_text(c->put_file, 1, f->p, -1, SQLITE_STATIC);
    sqlite3_bind_int64(c->put_file, 2, f->mtime);
    sqlite3_bind_int64(c->put_file, 3, f->size);
    sqlite3_bind_int(c->put_file, 4, kind);
    if (sheet) sqlite3_bind_text(c->put_file, 5, sheet, -1, SQLITE_STATIC);
    else sqlite3_bind_null(c->put_file, 5);
    sqlite3_bind_int(c->put_file, 6, nfiles);
    sqlite3_step(c->put_file);
    sqlite3_reset(c->put_file);
    f->kept = 1;
}

/* A music file whose tags can't be read (a damaged or half-copied file):
 * noted, so it's not read again while it's the same, and the fast walk's
 * list still matches the library (that never matched again: one such file
 * meant the slow walk at every scan). `why`: NULL, or UNREAD_STOPPED for one
 * the player stopped on (kept in the row's `sheet`). */
#define UNREAD_STOPPED "stopped"

static void cue_unreadable(cue_stmts_t *c, pent_t *f, const char *why)
{
    if (!why) fprintf(stderr, "library: can't read %s\n", f->p);
    cue_put_file(c, f, 3, why, TAGS_READER);
}

static void bind_tags(sqlite3_stmt *up, const char *path, const pent_t *f, const tags_t *t);

/* The tracks of file `fi` of the sheet, as parts of the music file f (its
 * tags in t: the format, the length, and what the sheet doesn't say). The
 * number written, or -1 if fewer than two can be played: then the file stays
 * one track. */
static int cue_write(cue_stmts_t *c, pent_t *f, const cue_sheet_t *s, int fi, const tags_t *t,
                     int kind, const char *sheet)
{
    int idx[CUE_MAX_TRACKS], n = 0;
    /* the file's length, in CD frames (0: unknown; a guessed one is: an MP3 with no Info frame, whose guess
     * from its first frame can end before the sheet's second track, and the album stayed one song) */
    uint64_t len = t->duration_guess ? 0 : (uint64_t)t->duration_ms * CUE_FPS / 1000;
    for (int i = 0; i < s->n; i++) {
        const cue_track_t *ct = &s->tracks[i];
        if (ct->file != fi || (len && ct->start >= len)) continue;   /* past the end: a sheet for another rip */
        if (n && ct->start <= s->tracks[idx[n - 1]].start) continue;
        idx[n++] = i;
    }
    if (n < 2) return -1;
    /* One album: the sheet's performer, else the file's, else (tracks by
     * different performers) a compilation. (A file with the compilation flag and no
     * album artist isn't its own artist's for that: its tracks' performers say.) */
    const char *aa = s->performer[0] ? s->performer : t->album_artist[0] ? t->album_artist :
                     t->compilation ? "" : t->artist;
    int mixed = 0;
    for (int k = 1; k < n && !*aa; k++) mixed |= strcmp(s->tracks[idx[k]].performer, s->tracks[idx[0]].performer) != 0;
    if (!*aa && mixed) aa = "Various Artists";
    tags_t tt;
    char path[1400];
    for (int k = 0; k < n; k++) {
        const cue_track_t *ct = &s->tracks[idx[k]];
        uint32_t end = k + 1 < n ? s->tracks[idx[k + 1]].start : 0;
        uint64_t from_ms = (uint64_t)ct->start * 1000 / CUE_FPS;
        tt = *t;
        if (ct->title[0]) snprintf(tt.title, sizeof tt.title, "%s", ct->title);
        else snprintf(tt.title, sizeof tt.title, "Track %d", ct->number);
        snprintf(tt.artist, sizeof tt.artist, "%s", ct->performer[0] ? ct->performer : s->performer[0] ? s->performer : t->artist);
        snprintf(tt.album_artist, sizeof tt.album_artist, "%s", aa);
        if (s->title[0]) snprintf(tt.album, sizeof tt.album, "%s", s->title);
        if (s->genre[0]) snprintf(tt.genre, sizeof tt.genre, "%s", s->genre);
        if (ct->songwriter[0] || s->songwriter[0])
            snprintf(tt.composer, sizeof tt.composer, "%s", ct->songwriter[0] ? ct->songwriter : s->songwriter);
        if (s->year) tt.year = s->year;
        if (s->disc) tt.disc = s->disc;
        tt.track = ct->number;
        tt.duration_ms = end ? (uint32_t)(((uint64_t)end - ct->start) * 1000 / CUE_FPS)
                             : t->duration_ms > from_ms ? (uint32_t)(t->duration_ms - from_ms) : 0;
        /* the track's gain from the sheet (or measured later); the album's
         * from the sheet, else the file's own: the whole file is the album */
        tt.has_rg_track = ct->has_rg;
        tt.rg_track_gain = ct->rg_gain;
        tt.rg_track_peak = ct->rg_peak;
        if (s->has_rg_album) {
            tt.has_rg_album = 1;
            tt.rg_album_gain = s->rg_album_gain;
            tt.rg_album_peak = s->rg_album_peak;
        } else if (!t->has_rg_album && t->has_rg_track) {
            tt.has_rg_album = 1;
            tt.rg_album_gain = t->rg_track_gain;
            tt.rg_album_peak = t->rg_track_peak;
        }
        cue_part_path(path, sizeof path, f->p, ct->number, ct->start, end);
        sqlite3_reset(c->up);
        bind_tags(c->up, path, f, &tt);
        sqlite3_bind_int(c->up, 25, ct->number);
        sqlite3_step(c->up);
        sqlite3_reset(c->up);
        cue_found(c, path);
    }
    cue_put_file(c, f, kind, sheet, 0);
    return n;
}

/* A music file split by the sheet in its own tags: its tracks (> 0), or -1. */
static int cue_embedded(cue_stmts_t *c, pent_t *f, const tags_t *t, cue_sheet_t **sheet)
{
    char *text;
    size_t len;
    if (!sheet_buf(sheet) || rd_sheet(f->p, &text, &len)) return -1;
    int r = cue_parse(text, len, *sheet);
    free(text);
    if (r < 2) return -1;
    for (int i = 0; i < (*sheet)->n; i++) (*sheet)->tracks[i].file = 0;   /* whatever its FILE says: this one */
    return cue_write(c, f, *sheet, 0, t, 2, NULL);
}

/* A music file split by a .cue next to it (sheet `e`): its tracks (> 0), or -1. */
static int cue_external(cue_stmts_t *c, pathvec_t *pv, int i, const pent_t *e, cue_sheet_t **sheet)
{
    cue_sheet_t *s = sheet_buf(sheet);
    if (!s || cue_read(e->p, s) <= 0) return -1;
    for (int fi = 0; fi < s->nfiles; fi++) {
        tags_t t;
        if (cue_file_tracks(s, fi) >= 2 && cue_resolve(pv, e->p, s->files[fi], s->nfiles == 1) == i)
            return rd_tags(pv->v[i].p, &t, NULL) ? -1 : cue_write(c, &pv->v[i], s, fi, &t, 1, e->p);
    }
    return -1;
}

/* A track's columns 1-24 of the tracks upserts, from its tags. */
static void bind_tags(sqlite3_stmt *up, const char *path, const pent_t *f, const tags_t *t)
{
    sqlite3_bind_text(up, 1, path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(up, 2, f->mtime);
    sqlite3_bind_int64(up, 3, f->size);
    sqlite3_bind_text(up, 4, t->title, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(up, 5, t->artist, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(up, 6, t->album_artist, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(up, 7, t->album, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(up, 8, t->genre, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(up, 9, t->year);
    sqlite3_bind_int(up, 10, t->disc);
    sqlite3_bind_int(up, 11, t->track);
    sqlite3_bind_text(up, 12, t->codec, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(up, 13, (int)t->sample_rate);
    sqlite3_bind_int(up, 14, t->bits);
    sqlite3_bind_int(up, 15, t->channels);
    sqlite3_bind_int64(up, 16, t->duration_ms);
    sqlite3_bind_int(up, 17, t->has_picture);
    /* tagged gains now; the rest are measured later (rg_state 0) */
    sqlite3_bind_int(up, 18, t->has_rg_track ? 1 : 0);
    if (t->has_rg_track) sqlite3_bind_double(up, 19, t->rg_track_gain); else sqlite3_bind_null(up, 19);
    if (t->has_rg_track && t->rg_track_peak > 0) sqlite3_bind_double(up, 20, t->rg_track_peak); else sqlite3_bind_null(up, 20);
    if (t->has_rg_album) sqlite3_bind_double(up, 21, t->rg_album_gain); else sqlite3_bind_null(up, 21);
    if (t->has_rg_album && t->rg_album_peak > 0) sqlite3_bind_double(up, 22, t->rg_album_peak); else sqlite3_bind_null(up, 22);
    sqlite3_bind_text(up, 23, t->composer, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(up, 24, t->compilation ? 1 : 0);
}

/* The files a scan reads tags from, read before their batch begins (no lock
 * held while reading the card) and written together. */
#define PEND_MAX 32
#define FIRST_BATCH_S 2.0

enum { PEND_NEW, PEND_LATER, PEND_BAD };

typedef struct {
    int i, kind;   /* the file (in pv); a new or changed track, an old one's later tags, or unreadable */
    int64_t id;    /* PEND_LATER: its track */
    tags_t t;
} pend_t;

typedef struct {
    sqlite3 *db;
    batch_t b;
    idset_t seen;
    cue_stmts_t cs;
    sqlite3_stmt *up, *later;
    pend_t *pend;
    int npend;
    double pend_since;
    int pending, marked;   /* meta.scan_pending at the start; the most this scan noted */
    idset_t wrote;         /* tracks this scan wrote (the update hook): the groups follow only them */
    int dropped;           /* tracks it removed itself (a CUE sheet's): then all the groups */
    int retry;             /* files it couldn't read for now (the card's reads failing, no memory): again next scan */
    int64_t new_from;      /* the first id a song this scan adds gets (songs moved: library_moves.c) */
    /* a first scan: each song's groups as it's added (direct_track) */
    int direct;            /* 1: so far; -1: given up (the groups all made afterwards, as before) */
    int d_n;               /* songs grouped so */
    grp_t d_g;
    sqlite3_stmt *d_row, *d_ins, *d_genre, *d_gget, *d_comp, *d_cget, *d_fup, *d_fget;
    const char *d_last;    /* the last one's path (they must come in path order) */
    char d_lastbuf[2048];
    int d_free;            /* each file's name freed once its song is in (no sheet will look for it) */
    char d_root[1024], d_dir[1024], d_gname[256], d_cname[256];
    int64_t d_fid, d_gid, d_cid, d_next;   /* the last folder, genre and composer; the next song's id */
} scan_t;

/* ---- a first scan groups each song as it's added ----
 * The groups used to follow the songs: every track read again in path order,
 * on copies of the tables (so nothing else waited), then each one's album,
 * artist, genre, composer, folder and search text written back: every row of
 * the tracks table rewritten several times. Measured on the H2, 50,000 songs:
 * 290 s, a third of the scan, and under 1 MB of memory left. A first scan
 * starts from nothing, with nobody reading, and adds the songs in path order
 * (the order the groups depend on: an album artist's first spelling, an
 * album's first track). So each song goes through the same grp_track() just
 * before its row is added, and the row goes in once, with its album, artist,
 * genre, composer, folder and search text; afterwards only the indexes and
 * the counts are left (groups_counts).
 * As rebuild_groups() would leave it (test_scan checks: a full rebuild after
 * it changes nothing). Given up, and the groups made the old way, if a song
 * comes out of order or the tracks table ends with rows that didn't come
 * through here (a file split by a CUE sheet). */
static int g_grp_direct = 1;

void library_test_groups_direct(int on) { g_grp_direct = on; }

static void direct_close(scan_t *sc)
{
    if (!sc->d_row && !sc->d_ins) return;
    grp_close(&sc->d_g);
    sqlite3_stmt **all[] = {&sc->d_row, &sc->d_ins, &sc->d_genre, &sc->d_gget, &sc->d_comp, &sc->d_cget, &sc->d_fup, &sc->d_fget};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) {
        sqlite3_finalize(*all[i]);
        *all[i] = NULL;
    }
}

/* A first scan stopped (the player killed, the H2 switched off) and carried
 * on: its songs so far were all grouped as they were added (none without an
 * album: the old way leaves that to the end) and nothing ended it since
 * (meta first_scan, set as it set its indexes aside). Carried on as a first
 * scan, its songs grouped as added from where it was: it used to be taken
 * as a rescan, every song's groups made again at the end (on the H2, 30,000
 * songs: 12 minutes of the 40 that start took). */
static int first_resumes(library_t *lib)
{
    return meta_get(lib->db, "first_scan") == 1 && !library_empty(lib) &&
           !db_int(lib->db, "SELECT EXISTS(SELECT 1 FROM tracks WHERE album_id IS NULL)", 0, 1);
}

static void direct_open(scan_t *sc, const pathvec_t *pv, int resume)
{
    sqlite3 *db = sc->db;
    if (!g_grp_direct || pv->n < 1 || grp_open(&sc->d_g, db)) return;
    sc->d_g.no_ut = 1;
    /* (bound as the row's INSERT is, by bind_tags: grp_track's columns of a
     * song that isn't in the table yet; ?25 the id it will have) */
    sc->d_row = prep(db, "SELECT ?25, ?5, ?6, ?7, ?9, ?1, ?4, NULL, NULL");
    /* (as scan_once's INSERT, with what rebuild_groups, rebuild_composers,
     * rebuild_folders and index_search would write afterwards) */
    sc->d_ins = prep(db,
        "INSERT INTO tracks(" TRACK_COLS ", sort,"
        " id, album_id, artist_id, genre_id, composer_id, folder_id, search)"
        " VALUES(" TRACK_VALS ",songkey(?4),"
        " ?25, ?26, ?27, ?28, ?29, ?30,"
        " " SKEY_TRACK("?4", "?5", "?6", "?7") ")");
    sc->d_genre = prep(db, NAMED_PUT_SQL("genres"));
    sc->d_gget = prep(db, NAMED_GET_SQL("genres"));
    sc->d_comp = prep(db, NAMED_PUT_SQL("composers"));
    sc->d_cget = prep(db, NAMED_GET_SQL("composers"));
    sc->d_fup = prep(db, FOLDER_PUT_SQL);
    sc->d_fget = prep(db, FOLDER_GET_SQL);
    sc->d_next = db_int(db, "SELECT COALESCE(MAX(id), 0) + 1 FROM tracks", 0, 0);
    if (!sc->d_row || !sc->d_ins || !sc->d_genre || !sc->d_gget || !sc->d_comp || !sc->d_cget || !sc->d_fup ||
        !sc->d_fget || (sc->d_next != 1 && !resume) || (resume && grp_resume(&sc->d_g, db))) {
        direct_close(sc);
        return;
    }
    /* the folder every file is under (as folders_root: the first and last
     * paths' common part; a file that turns out unreadable can move it, and
     * rebuild_folders, run afterwards, puts that right) */
    common_dir(pv->v[0].p, pv->v[pv->n - 1].p, sc->d_root, sizeof sc->d_root);
    sc->d_dir[0] = '\0';
    sc->d_gname[0] = sc->d_cname[0] = '\1';       /* (no name yet: the first one is looked up) */
    sc->d_gname[1] = sc->d_cname[1] = '\0';
    sc->d_fid = sc->d_gid = sc->d_cid = 0;
    sc->d_last = NULL;
    sc->d_n = 0;
    if (resume) {                                  /* (after the songs there: in path order, counted) */
        db_text(db, "SELECT MAX(path) FROM tracks", 0, sc->d_lastbuf, sizeof sc->d_lastbuf);
        sc->d_last = sc->d_lastbuf;
        sc->d_n = (int)db_int(db, "SELECT COUNT(*) FROM tracks", 0, 0);
        fprintf(stderr, "library: a first scan stopped, carried on: %d songs in, grouped as they were added\n", sc->d_n);
    }
    sc->direct = 1;
}

/* name's row in genres or composers (made if new): its id, 0 for none */
static int64_t direct_named(sqlite3_stmt *put, sqlite3_stmt *get, const char *name)
{
    sqlite3_reset(put);
    sqlite3_bind_text(put, 1, name, -1, SQLITE_STATIC);
    sqlite3_step(put);
    sqlite3_reset(put);
    sqlite3_reset(get);
    sqlite3_bind_text(get, 1, name, -1, SQLITE_STATIC);
    int64_t id = sqlite3_step(get) == SQLITE_ROW ? sqlite3_column_int64(get, 0) : 0;
    sqlite3_reset(get);
    return id;
}

/* direct_named, the last name asked remembered (in `last`, cap bytes: one too
 * long for it is looked up each time) */
static void direct_cached(sqlite3_stmt *put, sqlite3_stmt *get, const char *name, char *last, size_t cap, int64_t *id)
{
    if (!strcmp(name, last)) return;
    *id = direct_named(put, get, name);
    snprintf(last, cap, "%s", name);
    if (strcmp(name, last)) last[0] = '\1';
}

/* The song of file f, tags t: added with its groups (in the batch that's
 * open). 0, or -1: not added, and no more this way (sc->direct is -1). */
static int direct_track(scan_t *sc, const pent_t *f, const tags_t *t)
{
    const char *path = f->p;
    if (sc->d_last && strcmp(path, sc->d_last) <= 0) { sc->direct = -1; return -1; }
    int64_t id = sc->d_next;
    /* its album and artists (their rows made or named; who's credited on it) */
    sqlite3_reset(sc->d_row);
    bind_tags(sc->d_row, path, f, t);
    sqlite3_bind_int64(sc->d_row, 25, id);
    if (sqlite3_step(sc->d_row) != SQLITE_ROW) { sqlite3_reset(sc->d_row); sc->direct = -1; return -1; }
    grp_track(&sc->d_g, sc->d_row);
    sqlite3_reset(sc->d_row);
    direct_cached(sc->d_genre, sc->d_gget, t->genre, sc->d_gname, sizeof sc->d_gname, &sc->d_gid);
    direct_cached(sc->d_comp, sc->d_cget, t->composer, sc->d_cname, sizeof sc->d_cname, &sc->d_cid);
    char dir[1024];
    dir_of(path, dir, sizeof dir);
    if (!sc->d_fid || strcmp(dir, sc->d_dir)) {
        sc->d_fid = folder_under(sc->db, sc->d_fup, sc->d_fget, dir, sc->d_root);
        snprintf(sc->d_dir, sizeof sc->d_dir, "%s", dir);
    }
    sqlite3_stmt *in = sc->d_ins;
    sqlite3_reset(in);
    bind_tags(in, path, f, t);
    sqlite3_bind_int64(in, 25, id);
    sqlite3_bind_int64(in, 26, sc->d_g.out_album);
    sqlite3_bind_int64(in, 27, sc->d_g.out_artist);
    if (sc->d_gid) sqlite3_bind_int64(in, 28, sc->d_gid); else sqlite3_bind_null(in, 28);
    if (sc->d_cid) sqlite3_bind_int64(in, 29, sc->d_cid); else sqlite3_bind_null(in, 29);
    if (sc->d_fid) sqlite3_bind_int64(in, 30, sc->d_fid); else sqlite3_bind_null(in, 30);
    int rc = sqlite3_step(in);
    sqlite3_reset(in);
    if (rc != SQLITE_DONE) { sc->direct = -1; return -1; }       /* (its path or id taken: the usual way, and the groups afterwards) */
    snprintf(sc->d_lastbuf, sizeof sc->d_lastbuf, "%s", path);   /* (a copy: the name itself may be freed) */
    sc->d_last = sc->d_lastbuf;
    sc->d_next = id + 1;
    sc->d_n++;
    return 0;
}

/* (sqlite3_update_hook, while the scan writes tracks) */
static void scan_wrote(void *ctx, int op, const char *dbn, const char *table, sqlite3_int64 rowid)
{
    scan_t *sc = ctx;
    if (strcmp(dbn, "main") || strcmp(table, "tracks")) return;
    if (op == SQLITE_DELETE) sc->dropped++;
    idset_add(&sc->wrote, rowid);
}

/* About to change tracks (level 2) or only composers (1): noted first, in
 * the same batch, for a scan that doesn't get to the end. */
static void scan_dirty(scan_t *sc, int level)
{
    batch_write(&sc->b);
    if (level > sc->marked && level > sc->pending) meta_set(sc->db, "scan_pending", level);
    /* where this scan's new songs begin, kept until a scan has got to the end (its songs
     * gone looked for among them): one stopped before it leaves its own for the next */
    if (level == 2 && sc->marked < 2 && sc->new_from > 0) {
        sqlite3_stmt *s = prep(sc->db, "INSERT OR IGNORE INTO meta(key, value) VALUES('scan_new_from', ?)");
        if (s) sqlite3_bind_int64(s, 1, sc->new_from), sqlite3_step(s);
        sqlite3_finalize(s);
    }
    if (level > sc->marked) sc->marked = level;
}

/* A file the player stopped on is already set aside in `path`'s folder: 1 */
static int stopped_beside(sqlite3 *db, const char *path)
{
    const char *sl = strrchr(path, '/');
    if (!sl) return 0;
    size_t n = (size_t)(sl - path) + 1;
    sqlite3_stmt *q = prep(db, "SELECT path FROM cues WHERE kind=3 AND sheet='" UNREAD_STOPPED "'");
    int r = 0;
    while (q && !r && sqlite3_step(q) == SQLITE_ROW) {
        const char *p = (const char *)sqlite3_column_text(q, 0);
        r = p && !strncmp(p, path, n) && !strchr(p + n, '/');
    }
    sqlite3_finalize(q);
    return r;
}

/* Track `id`, as it was: the tags read later than its row (its composer), noted. */
static void scan_later(scan_t *sc, int64_t id, const char *composer)
{
    sqlite3_reset(sc->later);
    sqlite3_bind_int64(sc->later, 1, id);
    sqlite3_bind_text(sc->later, 2, composer, -1, SQLITE_TRANSIENT);
    sqlite3_step(sc->later);
    sqlite3_reset(sc->later);
}

static void scan_flush(scan_t *sc, pathvec_t *pv)
{
    if (!sc->npend) return;
    int level = 0;   /* (unreadable files change no group) */
    for (int k = 0; k < sc->npend; k++) {
        if (sc->pend[k].kind == PEND_NEW) level = 2;
        else if (sc->pend[k].kind == PEND_LATER && level < 1) level = 1;
    }
    batch_write(&sc->b);
    if (level) scan_dirty(sc, level);
    for (int k = 0; k < sc->npend; k++) {
        pend_t *e = &sc->pend[k];
        pent_t *f = &pv->v[e->i];
        if (e->kind == PEND_BAD) {
            cue_unreadable(&sc->cs, f, f->skip ? UNREAD_STOPPED : NULL);
        } else if (e->kind == PEND_LATER) {
            scan_later(sc, e->id, e->t.composer);
        } else {
            int added = sc->direct == 1 && direct_track(sc, f, &e->t) == 0;
            if (!added) {
                sqlite3_reset(sc->up);
                bind_tags(sc->up, f->p, f, &e->t);
                sqlite3_step(sc->up);
                sqlite3_reset(sc->up);
            }
            cue_found(&sc->cs, f->p);
            /* A first scan's names go as its songs come in: 50,000 of them
             * are 5 MB, and the scan was at its tightest (under 2 MB
             * available on the H2) two thirds of the way through, with all
             * of them still held. (scan_once drops the emptied entries;
             * pa_drop hands the memory back a block at a time.) */
            if (added && sc->d_free) pa_drop(pv, f);
        }
    }
    sc->npend = 0;
    /* a first scan (nobody else is waiting to write): a commit every couple
     * of seconds, not every 32 songs. Each one writes again the pages every
     * song touches (albums, artists, the names' index): measured on the H2,
     * 50,000 songs, over a minute of the scan. */
    if (sc->direct == 1 && clock_fsec() - sc->b.since < FIRST_BATCH_S) return;
    batch_end(&sc->b);
}

/* A slot for file i's tags (the queue written first when full, or once it
 * has waited BATCH_S). */
static pend_t *scan_queue(scan_t *sc, pathvec_t *pv, int i, int kind)
{
    if (sc->npend == PEND_MAX || (sc->npend && clock_fsec() - sc->pend_since >= BATCH_S)) scan_flush(sc, pv);
    if (!sc->npend) sc->pend_since = clock_fsec();
    pend_t *e = &sc->pend[sc->npend++];
    e->i = i;
    e->kind = kind;
    e->id = 0;
    return e;
}

/* What can't wait in the queue (a file split by a CUE sheet): written now,
 * in a batch of its own. */
static void scan_now(scan_t *sc, pathvec_t *pv)
{
    scan_flush(sc, pv);
    scan_dirty(sc, 2);
}

/* A scan's statements and what it noted, freed (its batch is ended by then) */
static void scan_state_free(scan_t *sc)
{
    sqlite3_finalize(sc->later);
    sqlite3_finalize(sc->up);
    cue_stmts_free(&sc->cs);
    free(sc->pend);
    free(sc->seen.bits);
    free(sc->wrote.bits);
}

/* ---- a first scan loads in bulk ----
 * Every song inserted moves an entry in each of the tracks table's indexes
 * (17 by schema 8, for the lists to open at once); with a cache of 512 KB and
 * tens of thousands of songs each is a page read back from the card and
 * written out again. Measured on the H2, 50,000 songs: the scan's reading
 * step took over twice as long as before those indexes. So a scan that
 * starts from an empty library sets them aside (their definitions kept in
 * the table bulk_idx, in the same transaction as dropping them), inserts and
 * groups the songs, and builds them once at the end, each from one sorted
 * pass. Cut short (the H2 switched off mid-scan): library_open finds
 * bulk_idx and builds them before anything else (bulk_end). */
#define BULK_MIN_FILES 1000
static int g_bulk_min = BULK_MIN_FILES;

void library_test_bulk_min(int files) { g_bulk_min = files > 0 ? files : BULK_MIN_FILES; }

static void bulk_begin(library_t *lib)
{
    sqlite3 *db = lib->db;
    if (sqlite3_exec(db, "BEGIN IMMEDIATE;"
                         "CREATE TABLE IF NOT EXISTS bulk_idx(name TEXT, sql TEXT);"
                         "INSERT INTO bulk_idx SELECT name, sql FROM sqlite_master"
                         " WHERE type='index' AND tbl_name='tracks' AND sql IS NOT NULL AND name<>'tracks_row';"
                         /* (a first scan until one ends: one stopped is carried on as one, first_resumes) */
                         "INSERT OR REPLACE INTO meta(key, value) VALUES('first_scan', 1);", NULL, NULL, NULL) != SQLITE_OK) {
        fprintf(stderr, "library: indexes not set aside: %s\n", sqlite3_errmsg(db));
        sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        return;
    }
    sqlite3_stmt *q = prep(db, "SELECT name FROM bulk_idx");
    char *drops = NULL;
    while (q && sqlite3_step(q) == SQLITE_ROW) {
        char *more = sqlite3_mprintf("%z DROP INDEX IF EXISTS \"%w\";", drops, (const char *)sqlite3_column_text(q, 0));
        drops = more;
    }
    sqlite3_finalize(q);
    int ok = drops && sqlite3_exec(db, drops, NULL, NULL, NULL) == SQLITE_OK &&
             sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
    sqlite3_free(drops);
    if (!ok) {
        fprintf(stderr, "library: indexes not set aside: %s\n", sqlite3_errmsg(db));
        sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        return;
    }
    lib->bulk = 1;
    fprintf(stderr, "library: a first scan: the tracks' indexes set aside until the songs are in\n");
}

/* The indexes bulk_begin set aside, built (each said to the upgrade's
 * progress, if one is watching). 0 if none were waiting. */
static int bulk_end(library_t *lib)
{
    sqlite3 *db = lib->db;
    sqlite3_stmt *q = NULL;
    if (sqlite3_prepare_v2(db, "SELECT sql FROM bulk_idx", -1, &q, NULL) != SQLITE_OK) { lib->bulk = 0; return 0; }   /* (no such table: none) */
    char **sql = NULL;
    int n = 0, cap = 0, rc, short_of = 0;
    while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
        char **grown = vec_room(sql, n, &cap, 32, sizeof *sql);
        if (!grown) { short_of = 1; break; }
        sql = grown;
        const char *t = (const char *)sqlite3_column_text(q, 0);
        if (t && (sql[n] = strdup(t))) n++;
        else short_of = 1;
    }
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) short_of = 1;
    sqlite3_finalize(q);
    double t0 = clock_fsec();
    g_up_done = 0;
    g_up_total = n;
    for (int i = 0; i < n; i++) {
        char *err = NULL;
        if (sqlite3_exec(db, sql[i], NULL, NULL, &err) != SQLITE_OK && !(err && strstr(err, "already exists"))) {
            fprintf(stderr, "library: %s\n  in: %s\n", err ? err : "?", sql[i]);
            short_of = 1;
        }
        sqlite3_free(err);
        free(sql[i]);
        up_tick();
    }
    free(sql);
    /* The list of what is still to build goes only once all of it is built.
     * (It went whatever had happened: a list read short, or an index that
     * couldn't be made on a card that filled during the first scan, and
     * the songs stayed without those indexes, every list reading the whole
     * table, with nothing left to say which were missing.) Kept, the next
     * open builds what's missing: those made already say so and are passed. */
    if (short_of) fprintf(stderr, "library: not every index could be built: the rest at the next start\n");
    else sqlite3_exec(db, "DROP TABLE IF EXISTS bulk_idx", NULL, NULL, NULL);
    lib->bulk = 0;
    if (n) fprintf(stderr, "library: %d indexes built in %.1f s\n", n, clock_fsec() - t0);
    return n;
}

void library_scan_defer_art(library_t *lib, int on) { lib->defer_art = !!on; }
void library_scan_retry_unread(library_t *lib, int on) { lib->retry_unread = !!on; }

static int scan_once(library_t *lib, const char *root, lib_progress_cb cb, void *ctx, int allow_fast);

int library_scan(library_t *lib, const char *root, lib_progress_cb cb, void *ctx)
{
    lib->fw_bad = 0;
    t_held.now = t_held.most = 0;
    int n = scan_once(lib, root, cb, ctx, 1);
    if (lib->fw_bad && !lib->cancel) {             /* the FAT reading named a file that isn't there */
        fprintf(stderr, "library: fast walk: a new file it listed isn't there: walking the folder\n");
        lib->fw_bad = 0;
        n = scan_once(lib, root, cb, ctx, 0);
    }
    t_look.cb = NULL;                              /* (however the listing ended: nothing of this scan's is called later) */
    lib->scan_peak = (long)t_held.most;
    grp_unwatch(lib->db);
    lib->retry_unread = 0;                         /* (asked of one scan) */
    /* (stopped before its indexes were built, and carrying on: now. On the
     * way out, library_open does it at the next start.) */
    if (lib->bulk && !lib->cancel) bulk_end(lib);
    lib->defer_art = 0;
    reader_close();                                /* (the helper's memory back until the next scan) */
    return n;
}

/* Gone song `id` is one of the pairs' old songs (moves_find: in id order) */
static int moved_from(const int64_t *pairs, int n, int64_t id)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (pairs[2 * mid] < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && pairs[2 * lo] == id;
}

static int scan_once(library_t *lib, const char *root, lib_progress_cb cb, void *ctx, int allow_fast)
{
    double t0 = clock_fsec(), t_walk, t_files, t_groups, t_pl, t_art, t_tags = 0, tt;
    double t_lists = 0;                            /* (the listings' time, every round's: the log's "walk") */
    pathvec_t pv = {0}, plv = {0}, cv = {0}, iv = {0}, none = {0}, nocue = {0};
    /* No music folder (renamed, or the card's away): every track would look
     * deleted, with its play counts. The library stays as it is instead. */
    struct stat rst;
    if (stat(root, &rst) != 0 || !S_ISDIR(rst.st_mode)) return -1;
    lib->cancel = 0;
    lib->scan_rounds = 0;
    g_tags_reads = 0;
    art_migrate(lib);                              /* (covers from before the store, once) */
    /* playlists made from here on are kept */
    int64_t pl_before = db_int(lib->db, "SELECT COALESCE(MAX(id), 0) FROM playlists", 0, INT64_MAX);
    lib->groups_how = 0;
    t_look.cb = cb;                                /* (the listing's own count: look_tell) */
    t_look.ctx = ctx;
    t_look.found = t_look.checked = 0;
    t_too_long = 0;
    t_look.at = clock_fsec();
    sqlite3 *db = lib->db;
    /* The listing held to a size: the songs read in rounds (struct listcut).
     * What the rounds share is made before the first: the scan's state and
     * statements (sc, look: set up in the first round), the songs read so
     * far (base), the changes. */
    listcut_t *lc = calloc(1, sizeof *lc);
    if (lc) lc->budget = lc->first = list_budget();
    char list_note[128];
    int list_fd = -1, rounds = 0, base = 0;
    scan_t sc = {.db = db, .b = {.db = db}};
    sqlite3_stmt *look = NULL;
    cue_sheet_t *sheet = NULL;
    int ok = 1, first = 0, first_resumed = 0, retry_unread = 0, n_listed = 0, trying = -1;
    int changed = 0;   /* tracks added, changed or gone */
    int extra = 0;     /* unchanged tracks that got a tag read later (a composer) */
    char died[2048];
    int died_times = -1;                           /* (the file the player died reading: not asked yet) */
    char round_lo[LIB_PATH_MAX + 1] = "";          /* (the last round's cut: files up to it were read this scan) */
    /* Files of the rounds before held again by name (split by a sheet,
     * unreadable, or not read for now): done in their round, never again
     * (a sheet's new parts made there, the old ones going at the end: kept
     * again, they stayed beside the new ones for good; and a slow file read
     * again at every round). Whether each kept its row in `cues` is kept
     * here, by its name's hash (8 bytes, not its name), for the last round's
     * look at what's gone. And a round whose listing failed: nothing is
     * gone at the end. */
    imgnotes_t notes = {0};                        /* (the images: iv's, each round) */
    uint64_t *kept_before = NULL;
    int nkept_before = 0, ckept_before = 0, list_failed = 0;
    known_t *known;
    int fast;
next_round:
    g_list_round = rounds + 1;
    /* the library's files as they are aren't held by name (known_build) */
    known = known_build(db);
    pv.known = known;
    iv.notes = &notes;
    if (lc) listcut_begin(lc, &pv, &iv, known ? known->bytes : 0);
    double t_list = clock_fsec();
    /* (noted in RAM while it lists: the player killed now, the next start
     * holds the listing to half this) */
    snprintf(list_note, sizeof list_note, LIST_NOTE "%zu KB", lc ? lc->budget / 1024 : 0);
    library_trying("list", &list_fd, list_note);
    fast = list_music(lib, root, allow_fast, &pv, &plv, &cv, &iv);
    if (known && known->sheets_failed && !lib->cancel) {   /* (the sheets' folders couldn't be looked at: every file by name) */
        lists_free(&pv, &plv, &cv, &iv);
        known_free(known);
        known = NULL;
        if (lc) listcut_begin(lc, &pv, &iv, 0);
        iv.notes = &notes;
        fast = list_music(lib, root, allow_fast, &pv, &plv, &cv, &iv);
    }
    imgnotes_end(&iv);
    library_trying_done("list", &list_fd);
    /* files left past the cut: this is a round, and the folder is listed again after it */
    int cut_round = lc && lc->cut[0];
    pv.cut = iv.cut = NULL;
    if (!cut_round) {
        free(lc);
        lc = NULL;
    }
    lib->quick = fast;
    if (pv.n > lib->scan_held || !rounds) lib->scan_held = pv.n;
    if (lib->pl_dir[0]) walk(lib->pl_dir, &none, &plv, &nocue, NULL, 0, &lib->cancel);   /* your own playlists (no music in there) */
    plv.failed |= pv.failed | cv.failed | none.failed;   /* (playlists: none dropped then) */
    pv_free(&none);
    pv_free(&nocue);
    if (lib->cancel) {
        lists_free(&pv, &plv, &cv, &iv);
        known_free(known);
        free(lc);
        if (rounds) {                              /* (stopped between two rounds: what they wrote is kept) */
            library_trying_done("tags", &trying);  /* (paused at the round's end: the run is over) */
            direct_close(&sc);
            sqlite3_update_hook(db, NULL, NULL);
            free(sheet);
            sqlite3_finalize(look);
            scan_state_free(&sc);
        }
        free(kept_before);
        return -1;
    }
    pv.known = known;                              /* (pv_free forgets it) */
    qsort(iv.v, (size_t)iv.n, sizeof *iv.v, cmp_pent);
    qsort(pv.v, (size_t)pv.n, sizeof *pv.v, cmp_pent);
    qsort(cv.v, (size_t)cv.n, sizeof *cv.v, cmp_pent);
    /* (the files from before this round, read in one before it: held again
     * only for the last round's sheets and what's gone; not counted, and
     * an unreadable one not tried again) */
    int nold = round_lo[0] ? pv_upper(&pv, round_lo) : 0;
    list_failed |= pv.failed | cv.failed;
    /* The whole listing as the last finished scan saw it, and nothing left to
     * do from before (a scan cut short, tags or covers a newer version reads):
     * the library is as it should be. Nothing more is read (with 50,000 songs,
     * 15 s of looking every file up and every album's cover over). (A round
     * is a part of it; and after one, there's the rest to do.) */
    const pathvec_t *const lists[4] = {&pv, &cv, &iv, &plv};
    /* (none either after a round whose listing failed: files it missed before
     * its cut count as done in the rounds after it, and the next scan, its
     * listing the same, would never read them) */
    uint64_t sig = cut_round || list_failed || iv.failed || plv.failed ? 0 : listing_sig(lists, 4);
    /* A scan asked to try the unread files again (library_scan_retry_unread:
     * Rescan): those that are simply damaged, and, when a helper does the
     * reading (reader.h), those a reader stopped on as well: one that dies
     * again costs a helper, where it used to cost the player. With any to
     * try, the listing being as it was settles nothing. */
    if (!rounds) {
        retry_unread = !lib->retry_unread ? 0 : reader_on() ? 2 : 1;
        if (retry_unread && !get_int_col(lib, retry_unread == 2 ? "SELECT EXISTS(SELECT 1 FROM cues WHERE kind=3)"
                                                                : "SELECT EXISTS(SELECT 1 FROM cues WHERE kind=3 AND sheet IS NULL)", 0))
            retry_unread = 0;
        if (retry_unread) fprintf(stderr, "library: reading again the files that couldn't be read\n");
    }
    if (sig && !rounds && !retry_unread && (int64_t)sig == meta_get64(lib->db, "scan_sig") && !meta_get(lib->db, "scan_pending") &&
        !library_needs_tags(lib) && !library_needs_art(lib) &&
        (g_no_comp_merge || meta_get(lib->db, "comp_merged") == 1) &&   /* (compilations looked for once: comp_merge) */
        !get_int_col(lib, "SELECT EXISTS(SELECT 1 FROM albums WHERE art_sig=0)", 0) &&   /* (every cover's source noted) */
        get_int_col(lib, "SELECT COUNT(*) FROM playlists", 0) == plv.n) {   /* (none of the player's left without its file) */
        fprintf(stderr, "library: scan %.1f s: nothing changed (%s%d files)\n", clock_fsec() - t0, fast ? "fast walk, " : "",
                pv.n + (known ? known->n_same : 0));
        known_free(known);
        lists_free(&pv, &plv, &cv, &iv);
        lib->scan_changes = 0;
        int count = (int)db_int(lib->db, "SELECT COUNT(*) FROM tracks", 0, -1);
        if (cb) cb(count, count, "done", ctx);
        return count;
    }
    /* (the fast walk's lists are marked already; with every file ticked off
     * there's none to mark: what's gone is what wasn't found, at the end) */
    if (!fast && (pv.n || cv.n)) against_library(lib, &pv, &cv, 0);
    if (known) {                                   /* the tracks ticked off by the listing: found */
        if (!rounds) {
            sc.seen = known->same;
            memset(&known->same, 0, sizeof known->same);
        } else idset_merge(&sc.seen, &known->same);
        known_free(known);                         /* (the table's megabyte back before the songs are read) */
        known = NULL;
        pv.known = NULL;
    }
    t_look.cb = NULL;                              /* (listed: the songs' own count from here) */
    /* a first scan, its indexes set aside just now (and kept so through its rounds) */
    /* (with rounds: all the songs to read, not the first round's alone) */
    if (!rounds && !lib->bulk && pv.n + (cut_round ? lc->left : 0) >= g_bulk_min &&
        (library_empty(lib) || (first_resumed = first_resumes(lib)))) {
        bulk_begin(lib);
        first = lib->bulk;
    }
    t_walk = clock_fsec();
    t_lists += t_walk - t_list;

    /* Nothing is written for a file as it was (the usual case: a scan that
     * finds nothing new writes nothing at all); tracks found are noted in
     * memory, and those not found are dropped only at the end, after a
     * whole walk: a scan stopped half way keeps what it has written, and
     * never drops music. */
    if (!rounds) {                                 /* (the scan's state and statements: once) */
        sc.pending = meta_get(db, "scan_pending");
        sc.new_from = db_int(db, "SELECT COALESCE(MAX(id), 0) + 1 FROM tracks", 0, 0);
        sc.cs.seen = &sc.seen;
        sc.pend = malloc(PEND_MAX * sizeof *sc.pend);
        look = prep(db, "SELECT id, mtime, size, tags_v FROM tracks WHERE path=? AND cue=0");
        sc.later = prep(db, "UPDATE tracks SET composer=?2, tags_v=2 WHERE id=?1");
        /* A file read again keeps its measured levelling while its sound is the same as far
         * as can be told (the same length, rate, channels and codec) and its tags give no
         * gains now: a retagged song (a title corrected on the computer), or one the schema
         * 12 upgrade read again, was measured again, minutes of CPU an album. */
#define FILE_KEEP_RG "(tracks.rg_state=2 AND excluded.rg_state=0 AND tracks.duration_ms IS excluded.duration_ms" \
                     " AND tracks.rate IS excluded.rate AND tracks.channels IS excluded.channels" \
                     " AND tracks.codec IS excluded.codec)"
        sc.up = prep(db,
            "INSERT INTO tracks(" TRACK_COLS ", sort)"
            " VALUES(" TRACK_VALS ",songkey(?4))"
            " ON CONFLICT(path) DO UPDATE SET " TRACK_SET_TAGS ","
            RG_KEEP_SET_SQL(FILE_KEEP_RG, "", "excluded.") ","
            " composer=excluded.composer, tags_v=2, sort=excluded.sort, search=NULL");
        ok = look && sc.later && sc.up && sc.pend && cue_stmts_prep(db, &sc.cs) == 0;
        sc.cs.retry = retry_unread;
        if (ok && first) direct_open(&sc, &pv, first_resumed);   /* (each song's groups as it's added) */
        sqlite3_update_hook(db, scan_wrote, &sc);
    }
    sc.d_free = sc.direct == 1 && !cv.n;           /* (with sheets, files are looked for by name to the end) */
    n_listed = base + pv.n - nold;
    if (ok) cue_claim(&sc.cs, &pv, &cv, &sheet);

    {   /* The file the player died reading, last time: not read again. It's
         * written down now, in a batch of its own: left to go with the next
         * songs', it was lost when the player died on the very next file (the
         * rest of an album made the same way), which was then the one set
         * aside, and forgotten in its turn: two such files side by side, and
         * the scan never got past them. And after one in a folder, the others
         * there get no second chance: an album of twelve is twelve starts,
         * not twenty-four. */
        if (died_times < 0) died_times = trying_left("tags", died, sizeof died);
        int times = died_times;
        int j = ok && times ? pv_find(&pv, died) : -1;   /* (in a round of its own: struct listcut) */
        if (j >= 0) died_times = 0;
        if (j >= 0) {                              /* (in the library as it is: it was read, and something else stopped the player) */
            sqlite3_bind_text(look, 1, died, -1, SQLITE_STATIC);
            if (sqlite3_step(look) == SQLITE_ROW && sqlite3_column_int64(look, 1) == pv.v[j].mtime &&
                sqlite3_column_int64(look, 2) == pv.v[j].size) j = -1;
            sqlite3_reset(look);
        }
        if (j >= 0 && times == 1 && stopped_beside(db, died)) times = 2;
        if (j >= 0 && times == 2) {
            pv.v[j].skip = 1;
            fprintf(stderr, "library: the player stopped while reading %s: set aside as unreadable\n", died);
            batch_write(&sc.b);
            cue_unreadable(&sc.cs, &pv.v[j], UNREAD_STOPPED);
            batch_end(&sc.b);
        }
    }
    for (int i = 0; ok && i < pv.n; i++) {
        if (lib->cancel) { ok = 0; break; }
        pent_t *f = &pv.v[i];
        const char *path = f->p;
        int n;
        /* (of all to read: those of the rounds before, and the ones left for after this one) */
        if (cb && (i % 25) == 0) cb(base + (i > nold ? i - nold : 0) + 1, base + pv.n - nold + (lc ? lc->left : 0), path, ctx);
        if (i < nold) {                        /* (done in a round before this one: see kept_before) */
            uint64_t h = fnv64(SIG_SEED, path, strlen(path));
            f->kept = nkept_before && bsearch(&h, kept_before, (size_t)nkept_before, sizeof h, cmp_u64);
            continue;
        }
        if (f->cue >= 0) {                     /* split by a .cue */
            const pent_t *e = &cv.v[f->cue];
            if (!e->cue && cue_unchanged(&sc.cs, f, 1, e->p)) continue;
            scan_now(&sc, &pv);
            n = cue_external(&sc.cs, &pv, i, e, &sheet);
            batch_end(&sc.b);
            if (n > 0) { changed += n; continue; }
            /* (not after all: one track, as any file) */
        }
        if (f->st == ST_SAME && f->cue < 0) {  /* as it was (against_library): nothing to look up or write */
            idset_add(&sc.seen, (int64_t)f->tid);
            continue;
        }
        sqlite3_reset(look);
        sqlite3_bind_text(look, 1, path, -1, SQLITE_STATIC);
        int row = scan_row(look, &sc.cs.db_failed);
        int64_t id = row ? sqlite3_column_int64(look, 0) : 0;
        int same = row && sqlite3_column_int64(look, 1) == f->mtime && sqlite3_column_int64(look, 2) == f->size;
        int v = row ? sqlite3_column_int(look, 3) : 0;
        sqlite3_reset(look);
        if (same && (v >= TAGS_V || (v >= 1 && !cue_in_tags(path)))) {
            idset_add(&sc.seen, id);           /* as it was: nothing to write */
            continue;
        }
        if (same) {
            /* unchanged, but read before composers or CUE sheets in tags: those, once */
            pend_t *e = scan_queue(&sc, &pv, i, PEND_LATER);
            e->id = id;
            tt = clock_fsec();
            library_trying("tags", &trying, path);
            int got = !f->skip && rd_tags(path, &e->t, NULL) == 0;
            t_tags += clock_fsec() - tt;
            if (!got) memset(&e->t, 0, sizeof e->t);
            if (got && e->t.has_cuesheet) {
                tags_t t = e->t;
                sc.npend--;                    /* (written now instead) */
                scan_now(&sc, &pv);
                n = cue_embedded(&sc.cs, f, &t, &sheet);
                if (n > 0) {
                    batch_end(&sc.b);
                    changed += n;              /* (and its old row goes) */
                    continue;
                }
                scan_later(&sc, id, t.composer);
                batch_end(&sc.b);
                idset_add(&sc.seen, id);
                if (t.composer[0] && v < 1) extra++;
                continue;
            }
            idset_add(&sc.seen, id);
            if (got && e->t.composer[0] && v < 1) extra++;
            continue;
        }
        if (!row && (cue_unchanged(&sc.cs, f, 2, NULL) || cue_unchanged(&sc.cs, f, 3, NULL)))
            continue;                          /* split by its own sheet, or unreadable, as it was */
        pend_t *e = scan_queue(&sc, &pv, i, PEND_NEW);
        tt = clock_fsec();
        library_trying("tags", &trying, path);
        int later = 0;
        g_tags_reads++;
        int rr = f->skip ? -1 : rd_tags(path, &e->t, &later);
        if (rr == READER_DIED && !later) {         /* (the helper, not the player: the scan carries on) */
            f->skip = 1;
            fprintf(stderr, "library: the reader stopped on %s: set aside as unreadable\n", path);
        }
        if (rr && later) fprintf(stderr, "library: %s not read with little memory to spare: again at the next scan\n", path);
        int unread = rr != 0;
        t_tags += clock_fsec() - tt;
        if (unread) {
            if (!later && (f->skip || readable(path))) { e->kind = PEND_BAD; continue; }
            sc.npend--;                        /* can't be read now (EIO, no memory): next time */
            if (fast && !row && access(path, F_OK) != 0 && errno == ENOENT) {
                lib->fw_bad = 1;               /* (never there: the FAT reading's mistake) */
                ok = 0;
                break;
            }
            sc.retry++;
            idset_add(&sc.seen, id);           /* (a track's row stays as it was) */
            if (!row) cue_keep_unread(&sc.cs, f);
            continue;
        }
        if (e->t.has_cuesheet) {
            tags_t t = e->t;
            sc.npend--;
            scan_now(&sc, &pv);
            n = cue_embedded(&sc.cs, f, &t, &sheet);
            batch_end(&sc.b);
            if (n > 0) { changed += n; continue; }
            e = scan_queue(&sc, &pv, i, PEND_NEW);
            e->t = t;
        }
        changed++;
    }
    /* (between two rounds the note is cleared, the run still careful if it was) */
    if (cut_round && ok && !lib->cancel) library_trying_pause("tags", &trying);
    else library_trying_done("tags", &trying);
    if (sc.pend) scan_flush(&sc, &pv);         /* (stopped too: what's read is kept) */
    batch_end(&sc.b);
    if (cut_round && ok && !lib->cancel && !sc.cs.db_failed) {   /* (the new sheets done with: noted) */
        batch_write(&sc.b);
        if (sc.b.open) cue_put_round(&sc.cs, &pv, &cv);
        batch_end(&sc.b);
    }
    if (cut_round) {                           /* (this round's files that kept their row in `cues`) */
        for (int i = nold; i < pv.n; i++) {
            if (!pv.v[i].kept) continue;
            uint64_t *nk = vec_room(kept_before, nkept_before, &ckept_before, 64, sizeof *nk);
            if (!nk) { list_failed = 1; break; }   /* (none dropped as gone, then) */
            kept_before = nk;
            kept_before[nkept_before++] = fnv64(SIG_SEED, pv.v[i].p, strlen(pv.v[i].p));
        }
        qsort(kept_before, (size_t)nkept_before, sizeof *kept_before, cmp_u64);
    }
    if (cut_round && g_test_cancel_round == rounds + 1) lib->cancel = 1;   /* (tests: a stop as the round's songs are written) */
    /* A round that isn't the last, stopped (here, or reading its songs: the
     * loop looks only at its top) is the scan stopped: nothing of the last
     * round's work. What's gone needs the whole listing: taken from the
     * rounds so far, the songs after the cut, changed or split by a sheet,
     * were dropped, and came back with new ids, without their plays. */
    if (cut_round && (!ok || lib->cancel)) {
        library_trying_done("tags", &trying);   /* (stopped after its pause: the run is over) */
        ok = 0;
    }
    else if (cut_round) {                      /* a round: the folder listed again, from its cut on */
        fprintf(stderr, "library: the listing held to %zu KB: round %d listed in %.1f s, read %d files, %d left after %.60s\n",
                lc->budget / 1024, rounds + 1, t_walk - t_list, pv.n - nold, lc->left, lc->cut);
        base += pv.n - nold;
        rounds++;
        lib->scan_rounds = rounds;
        snprintf(lc->lo, sizeof lc->lo, "%s", lc->cut);
        snprintf(round_lo, sizeof round_lo, "%s", lc->cut);
        /* (while it lists again, the songs read so far of those known: not
         * the listing's count, which would climb to the whole card again at
         * each round) */
        if (cb) cb(base, base + lc->left, lc->cut, ctx);
        lists_free(&pv, &plv, &cv, &iv);
        goto next_round;
    }
    free(lc);
    lc = NULL;
    free(kept_before);
    kept_before = NULL;
    direct_close(&sc);
    /* compilations among the songs (with the flag, and without it), before any group is
     * made from them (the songs it changes noted as written, as the scan's own); grouped
     * as they were added, those were grouped by artist: all made afterwards */
    int comp_once = !g_no_comp_merge && meta_get(db, "comp_merged") != 1;   /* (a library from before: its albums too) */
    if (ok && (changed || comp_once) && !lib->cancel) {
        batch_write(&sc.b);
        int n = -1;
        if (sc.b.open && sqlite3_exec(db, "CREATE TEMP TABLE IF NOT EXISTS comp_ids(id INTEGER PRIMARY KEY)",
                                      NULL, NULL, NULL) == SQLITE_OK) {
            sqlite3_stmt *ins = prep(db, "INSERT OR IGNORE INTO temp.comp_ids VALUES(?)");
            idset_store(ins, &sc.wrote);
            sqlite3_finalize(ins);
            n = comp_merge(db, comp_once, !g_no_comp_merge);
            /* (looked for once; a pass that keeps failing is given up after three, said: else every
             * start began a scan for it, and a whole one: the quick path wants comp_merged) */
            int fails = n < 0 && comp_once ? (int)meta_get(db, "comp_fails") + 1 : 0;
            if (fails) meta_set(db, "comp_fails", fails);
            if (fails >= 3) fprintf(stderr, "library: compilations without the flag couldn't be looked for (3 tries): given up\n");
            if ((n >= 0 || fails >= 3) && comp_once) meta_set(db, "comp_merged", 1);
            /* (songs moved to a compilation's album: a first scan's groups as
             * added no longer what the songs say, all made again below; a stop
             * before that isn't carried on as one, first_resumes) */
            if (n > 0) meta_set(db, "first_scan", 0);
        }
        batch_end(&sc.b);
        if (n > 0 && g_test_stop_after_comp) lib->cancel = 1;
        if (n > 0) {
            fprintf(stderr, "library: %d songs of compilations: one album each\n", n);
            if (sc.direct == 1) sc.direct = -1;
            changed += n;                      /* (their groups follow, as the scan's own songs') */
        }
    }
    if (sc.d_free) {                           /* the names freed as their songs came in: those entries out of the list */
        int w = 0;
        for (int i = 0; i < pv.n; i++)
            if (pv.v[i].p) pv.v[w++] = pv.v[i];
        held_sub(&pv, (size_t)(pv.n - w) * sizeof *pv.v);
        pv.n = w;
    }
    sqlite3_update_hook(db, NULL, NULL);
    free(sheet);
    sqlite3_finalize(look);
    if (!ok) {   /* stopped (or the database can't be read): nothing dropped */
        if (sc.marked) fprintf(stderr, "library: scan stopped, %d tracks written, the rest next time\n", changed);
        scan_state_free(&sc);
        lists_free(&pv, &plv, &cv, &iv);
        return -1;
    }

    /* Tracks not found, and `cues` rows no longer true (a whole walk only) */
    int64_t *gone = NULL;
    int ngone = 0, gcap = 0;
    char **cgone = NULL;
    int ncgone = 0, ccap = 0, listed = 0;
    if (sc.cs.db_failed) fprintf(stderr, "library: a lookup failed during the scan: nothing dropped as gone this time\n");
    if (!pv.failed && !cv.failed && !list_failed && !sc.seen.failed && !sc.cs.db_failed) {
        sqlite3_stmt *all = prep(db, "SELECT id FROM tracks");
        while (all && sqlite3_step(all) == SQLITE_ROW) {
            int64_t id = sqlite3_column_int64(all, 0);
            if (idset_has(&sc.seen, id)) continue;
            if (ids_push(&gone, &ngone, &gcap, 64, id)) { ngone = -1; break; }
        }
        sqlite3_finalize(all);
        all = prep(db, "SELECT path, kind FROM cues");
        while (ngone >= 0 && all && sqlite3_step(all) == SQLITE_ROW) {
            const char *p = (const char *)sqlite3_column_text(all, 0);
            int j = p ? pv_find(sqlite3_column_int(all, 1) == 0 ? &cv : &pv, p) : -1;
            if (j >= 0 && (sqlite3_column_int(all, 1) == 0 || pv.v[j].kept)) continue;
            char **ng = vec_room(cgone, ncgone, &ccap, 16, sizeof *cgone);
            if (!ng) break;
            cgone = ng;
            if ((cgone[ncgone] = strdup(p ? p : ""))) ncgone++;
        }
        sqlite3_finalize(all);
        if (ngone < 0) ngone = 0;              /* (out of memory: none dropped this time) */
        else listed = 1;
    }
    int sheets = 0;
    for (int k = 0; k < cv.n; k++) sheets |= cv.v[k].put;
    changed += ngone;
    /* albums, artists, credits, search and covers only follow the tracks:
     * nothing to do if no track changed (the usual case), or a scan before
     * this one wrote some and stopped */
    int groups = changed || sc.pending >= 2 || sc.marked >= 2;
    int composers = !groups && (extra || sc.pending == 1);
    int groups_ok = 1;                         /* (0: they were needed and couldn't be written) */
    /* the groups only where songs changed: if no earlier scan left them to
     * do, this one removed none itself, there are groups to start from, and
     * not too many changed */
    int nwrote = 0;
    for (size_t k = 0; k < sc.wrote.cap; k++) nwrote += __builtin_popcount(sc.wrote.bits[k]);
    int where_changed = groups && sc.pending < 2 && !sc.dropped && !sc.wrote.failed && !sc.direct &&
                        nwrote + ngone <= GROUPS_INCR_CHANGED && get_int_col(lib, "SELECT EXISTS(SELECT 1 FROM albums)", 0);
    t_files = clock_fsec();
    /* The files' names aren't needed from here (what's gone is listed, the
     * sheets have their own list): with 50,000 songs, 7 MB handed back before
     * the groups and the covers, the steps that most need the room. */
    int n_files = n_listed;
    pv_free(&pv);
    /* Songs gone that were moved or renamed (one to one with songs added): they keep
     * their ids, plays, favourites and levelling (library_moves.c). Looked for with
     * the names' memory back: a whole library's folder renamed is 50,000 of each. */
    int64_t *moves = NULL;
    int nmoves = 0;
    if (listed && ngone && !lib->cancel) {
        int64_t from = sc.new_from, m = meta_get64(db, "scan_new_from");
        if (m > 0 && m < from) from = m;
        nmoves = moves_find(db, gone, ngone, from, &moves);
        if (nmoves < 0) nmoves = 0;
    }
    /* (the next step: albums and artists, no count; not after a first scan
     * that grouped each song as it was added: its indexes are next) */
    if (cb && groups && sc.direct != 1) cb(n_files, n_files, "albums", ctx);
    if (ngone || ncgone || sheets || groups || composers) {
        grp_watch(db, cb, ctx);                /* (the step says it is at work: grp_tell) */
        sqlite3_stmt *del = prep(db, "DELETE FROM tracks WHERE id=?");
        sqlite3_stmt *delc = prep(db, "DELETE FROM cues WHERE path=?");
        batch_write(&sc.b);                    /* one batch: the groups end as the tracks are */
        if (!sc.b.open) {                      /* (the lock not had in 10 s: all of it next time) */
            fprintf(stderr, "library: scan: can't write, the rest next time\n");
            lib->cancel = 1;                   /* (returns -1, as stopped) */
            ngone = ncgone = groups = composers = nmoves = listed = 0;
            for (int k = 0; k < cv.n; k++) cv.v[k].put = 0;
        }
        if (groups) scan_dirty(&sc, 2);        /* (noted first: playlists, after this batch, follow) */
        if (where_changed) {                   /* which songs, and what they belonged to, before any goes */
            groups_incr_drop(db);
            sqlite3_stmt *ins = shadow_exec(db, "CREATE TEMP TABLE g_c(id INTEGER PRIMARY KEY)") ? NULL
                              : prep(db, "INSERT OR IGNORE INTO temp.g_c VALUES(?)");
            idset_store(ins, &sc.wrote);
            for (int k = 0; ins && k < ngone; k++) stmt_run_id(ins, gone[k]);
            where_changed = ins && groups_note_old(db) == 0;
            sqlite3_finalize(ins);
        }
        if (nmoves) {
            double tm = clock_fsec();
            if (moves_apply(db, moves, nmoves)) nmoves = 0;   /* (none carried over: those gone go, as before) */
            else fprintf(stderr, "library: %d songs moved or renamed: their plays, favourites and levelling kept (%.0f ms)\n",
                         nmoves, (clock_fsec() - tm) * 1e3);
        }
        for (int k = 0; del && k < ngone; k++) {
            if (moved_from(moves, nmoves, gone[k])) continue;   /* (its id is the moved song's now) */
            stmt_run_id(del, gone[k]);
        }
        for (int k = 0; delc && k < ncgone; k++) {
            sqlite3_reset(delc);
            sqlite3_bind_text(delc, 1, cgone[k], -1, SQLITE_STATIC);
            sqlite3_step(delc);
        }
        sqlite3_finalize(del);
        sqlite3_finalize(delc);
        cue_put_sheets(&sc.cs, &cv);
        /* the play log of songs gone: their ids are given to new ones (the
         * highest first), which would show in On repeat, never played */
        if (ngone || sheets)
            sqlite3_exec(db, "DELETE FROM plays WHERE track_id NOT IN (SELECT id FROM tracks);"
                             "DELETE FROM moved WHERE id NOT IN (SELECT id FROM tracks)", NULL, NULL, NULL);
        /* (this scan's new songs, and any a scan stopped before left, looked at) */
        if (listed) sqlite3_exec(db, "DELETE FROM meta WHERE key='scan_new_from'", NULL, NULL, NULL);
        if (!groups && composers) rebuild_composers(db, 0);
        batch_end(&sc.b);
        /* the groups follow (scan_pending says so until then): made aside,
         * the lock held only to put them in; else in one batch, as before.
         * Meanwhile a new track can show in Songs before its album, and a
         * removed album for a moment with no songs. */
        int done = 1;                          /* (1: not done yet) */
        groups_ok = !groups;
        lib->groups_how = groups ? 2 : 0;
        pv_free(&cv);                          /* (the card's list: not needed from here) */
        /* a first scan that grouped every song as it was added: the indexes
         * (the counts read through them), then the counts */
        if (groups && !lib->cancel && sc.direct == 1 && lib->bulk &&
            get_int_col(lib, "SELECT COUNT(*) FROM tracks", 0) == sc.d_n) {
            double tg = clock_fsec(), ti;
            if (cb) cb(n_files, n_files, "indexes", ctx);
            bulk_end(lib);
            ti = clock_fsec();
            batch_write(&sc.b);
            int had = sc.b.open;
            if (had) {
                char under[1024];              /* (the folder every song is under: as the songs' folders took it?) */
                folders_root(db, under, sizeof under);
                /* (carried on: the folders the stopped scan made were under its
                 * own first round's folder, which this one doesn't know: made again) */
                if (groups_counts(lib, NULL, first_resumed || strcmp(under, sc.d_root) ? 1 : 2)) {
                    batch_undo(&sc.b);         /* (a pass that stopped: none of it kept; all made now, below) */
                    had = 0;
                } else index_search(lib, 1);   /* (albums and artists: the songs' was set as they were added) */
            }
            if (batch_end(&sc.b) == 0 && had) {
                groups_ok = 1;
                done = 0;
                lib->groups_how = 3;
                fprintf(stderr, "library: groups as the songs were added (%d): indexes %.2f s, counts %.2f s\n",
                        sc.d_n, ti - tg, clock_fsec() - ti);
            }
        } else if (groups && sc.direct) {
            fprintf(stderr, "library: groups: not as the songs were added (%d of them so): all made now\n", sc.d_n);
            if (cb && sc.direct == 1) cb(n_files, n_files, "albums", ctx);
        }
        if (groups && !lib->cancel && where_changed) {
            done = rebuild_groups_where_changed(lib, &sc.b);
            if (done < 0) batch_undo(&sc.b);   /* (stopped part way: none of it kept; all of them, below) */
            if (!done) lib->groups_how = 1;
            double ts = clock_fsec();
            if (!done) index_search(lib, 2);   /* changed tracks (their search cleared), new albums and artists */
            int committed = batch_end(&sc.b) == 0;
            if (!done) fprintf(stderr, "library: groups: search and commit %.2f s\n", clock_fsec() - ts);
            if (!done && committed) groups_ok = 1;
            else if (!done) done = 1;          /* (not kept: all of them, below) */
        }
        groups_incr_drop(db);
        if (groups && !lib->cancel && done) {
            if (rebuild_groups_aside(lib, &sc.b) == 0) groups_ok = 1;
            else {
                batch_write(&sc.b);
                int had = sc.b.open;
                if (had && rebuild_groups(lib)) {
                    batch_undo(&sc.b);         /* (half made: none of it kept, and the groups stay to do) */
                    had = 0;
                }
                if (had) index_search(lib, 1); /* changed tracks (their search cleared), new albums and artists */
                groups_ok = batch_end(&sc.b) == 0 && had;
            }
        }
        /* (a card too full for them, or a pass over the songs that stopped
         * at a failed read: the songs are in without albums or artists;
         * scan_pending stays, and the next scan tries again) */
        if (groups && !groups_ok && !lib->cancel) fprintf(stderr, "library: the groups couldn't be written: again next scan\n");
    }
    free(gone);
    free(moves);
    for (int k = 0; k < ncgone; k++) free(cgone[k]);
    free(cgone);
    lib->scan_changes = changed + extra + (sc.pending > 0);
    scan_state_free(&sc);
    pv_free(&cv);
    if (lib->bulk && !lib->cancel) {               /* the songs and their groups are in: the indexes, once */
        if (cb) cb(n_files, n_files, "indexes", ctx);
        grp_watch(db, cb, ctx);
        bulk_end(lib);
    }
    /* (the groups in: a first scan's done with what it carries on; stopped
     * now, at its playlists or covers, the next isn't carried on as one) */
    if (groups_ok && !lib->cancel && meta_get(db, "first_scan")) {
        batch_write(&sc.b);
        if (sc.b.open) meta_set(db, "first_scan", 0);
        batch_end(&sc.b);
    }
    grp_unwatch(db);
    t_groups = clock_fsec();
    int pl_left = scan_playlists(lib, &plv, groups, &sc.b, pl_before);   /* (playlists left as they were: again next time) */
    pv_free(&plv);
    if ((sc.pending || sc.marked) && !lib->cancel && groups_ok && !pl_left) {   /* all done (stopped: playlists again next time) */
        batch_write(&sc.b);
        meta_set(db, "scan_pending", 0);
        batch_end(&sc.b);
    }
    t_pl = clock_fsec();

    /* every scan: new albums, and any whose folder's images or tracks changed
     * (an image added or replaced doesn't change any track) */
    lib->art_later = 0;
    if (!lib->cancel && !lib->defer_art) build_art(lib, &notes, &sc.b, cb, ctx);
    imgnotes_reset(&notes);
    pv_free(&iv);
    t_art = clock_fsec();
    /* (with rounds: walk, every round's listing; files, the rest up to the groups, every round's songs) */
    fprintf(stderr, "library: scan %.1f s, %d changes: %swalk %.1f, files %.1f (tags %.1f), groups %.1f, playlists %.1f, art %.1f\n",
            t_art - t0, changed, fast ? "fast " : "", t_lists, t_files - t0 - t_lists, t_tags, t_groups - t_files,
            t_pl - t_groups, t_art - t_pl);
    /* the listing this scan made the library match (none: files still to be read) */
    if (!lib->cancel) {
        int64_t keep = sc.retry || sc.cs.db_failed || sc.cs.unread || lib->defer_art || lib->art_later || !groups_ok || pl_left ? 0 : (int64_t)sig;   /* (covers, groups or playlists still to make: not as it should be yet) */
        if (keep != meta_get64(db, "scan_sig")) {
            batch_write(&sc.b);
            if (sc.b.open) meta_set64(db, "scan_sig", keep);
            batch_end(&sc.b);
        }
    }

    pv_free(&pv);

    if (lib->cancel) return -1;                /* (stopped while making playlists or covers) */
    int n = (int)db_int(db, "SELECT COUNT(*) FROM tracks", 0, -1);
    if (cb) cb(n, n, "done", ctx);
    return n;
}

/* A random number in meta (library_id), made once: with the database (library_open)
 * or, for one made before it, the first time it's asked for. Two connections asking
 * at once agree: the first one's is kept, and both read it back. */
int64_t library_identity(library_t *lib)
{
    int64_t id = meta_get64(lib->db, "library_id");
    if (id > 0) return id;
    rng_t r;
    rng_seed(&r, rng_os_seed(), (uint64_t)(uintptr_t)lib);
    uint64_t hi = rng_u32(&r), lo = rng_u32(&r);
    int64_t mine = (int64_t)(((hi << 32) | lo) >> 2) + 1;      /* (1 to 2^62: never 0, never negative) */
    sqlite3_stmt *s = prep(lib->db, "INSERT OR IGNORE INTO meta(key, value) VALUES('library_id', ?1)");
    if (s) {
        sqlite3_bind_int64(s, 1, mine);
        sqlite3_step(s);
    }
    sqlite3_finalize(s);
    id = meta_get64(lib->db, "library_id");
    return id > 0 ? id : 0;
}

int library_scan_unfinished(library_t *lib)
{
    return meta_get(lib->db, "scan_pending") > 0;
}

int library_comps_pending(library_t *lib)
{
    /* (a library from before them that no scan has seen since: that scan reads again the
     * songs marked for the flag and looks for compilations without it, then notes it done;
     * one stopped part way is finished as any: library_scan_unfinished) */
    return !g_no_comp_merge && meta_get(lib->db, "comp_merged") != 1;
}

int library_scan_changes(const library_t *lib) { return lib->scan_changes; }

int library_scan_quick(const library_t *lib) { return lib ? lib->quick : 0; }
int library_scan_held(const library_t *lib) { return lib ? lib->scan_held : 0; }
long library_scan_peak(const library_t *lib) { return lib ? lib->scan_peak : 0; }
int library_scan_rounds(const library_t *lib) { return lib ? lib->scan_rounds : 0; }

int library_scan_groups(const library_t *lib) { return lib ? lib->groups_how : 0; }

void library_test_rebuild_groups(library_t *lib)
{
    sqlite3_exec(lib->db, "BEGIN IMMEDIATE", NULL, NULL, NULL);
    sqlite3_exec(lib->db, rebuild_groups(lib) ? "ROLLBACK" : "COMMIT", NULL, NULL, NULL);
}

void library_scan_cancel(library_t *lib) { lib->cancel = 1; }

