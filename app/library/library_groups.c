/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The groups songs are browsed by: albums, artists and their credits,
 * genres, composers and folders, made from the songs' tags (for the whole
 * library, aside on copies, or only where songs changed), and the keys and
 * SQL functions they are made with. Out of library.c, as it was there. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "library/library_int.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/clock.h"
#include "library/keys.h"
#include "library/scripts.h"

static int upsert_prep(sqlite3 *db, const char *table, upsert_t *u)
{
    char sql[160];
    snprintf(sql, sizeof sql, "INSERT INTO %s(key) VALUES(?) ON CONFLICT(key) DO NOTHING", table);
    u->ins = prep(db, sql);
    snprintf(sql, sizeof sql, "SELECT id FROM %s WHERE key=?", table);
    u->get = prep(db, sql);
    return u->ins && u->get ? 0 : -1;
}

static void upsert_free(upsert_t *u)
{
    sqlite3_finalize(u->ins);
    sqlite3_finalize(u->get);
}

static int64_t upsert_key(upsert_t *u, const char *key)
{
    sqlite3_reset(u->get);
    sqlite3_bind_text(u->get, 1, key, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(u->get) == SQLITE_ROW) return sqlite3_column_int64(u->get, 0);   /* (most often) */
    sqlite3_reset(u->ins);
    sqlite3_bind_text(u->ins, 1, key, -1, SQLITE_TRANSIENT);
    sqlite3_step(u->ins);
    sqlite3_reset(u->get);
    sqlite3_bind_text(u->get, 1, key, -1, SQLITE_TRANSIENT);
    return sqlite3_step(u->get) == SQLITE_ROW ? sqlite3_column_int64(u->get, 0) : 0;
}

/* Punctuation a name may start with that sorting skips ("(What's the Story)..."
 * under W, as the fast-scroll letter says): its length in bytes, or 0. */
static size_t lead_punct(const unsigned char *p)
{
    if (*p < 0x80) return *p && *p != ' ' && !isalnum(*p) ? 1 : 0;
    static const char *const u[] = {"\xC2\xA1", "\xC2\xBF", "\xC2\xAB", "\xE2\x80\x9C", "\xE2\x80\x98",
                                    "\xE2\x80\x9E", "\xE2\x80\xA6"};   /* ¡ ¿ « “ ‘ „ … */
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++)
        if (!strncmp((const char *)p, u[i], strlen(u[i]))) return strlen(u[i]);
    return 0;
}

/* A Latin letter with an accent (or a stroke) as its plain one, for sorting: É as e,
 * Ł as l, Š as s, and the ligatures as two (Æ ae, Œ oe, ß ss, Þ th, Ĳ ij). U+00C0
 * to U+017F (Latin-1 and Latin Extended-A); '_' is no letter (× ÷). The letters
 * written in out (lower case), and how many bytes of p they were; 0: not one of them. */
static const char FOLD_C0[] = "aaaaaa_ceeeeiiiidnooooo_ouuuuy__aaaaaa_ceeeeiiiidnooooo_ouuuuy_y";
static const char FOLD_100[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllll"
                               "nnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
static size_t fold_latin(const unsigned char *p, char out[3])
{
    if (!((p[0] == 0xC3 || p[0] == 0xC4 || p[0] == 0xC5) && (p[1] & 0xC0) == 0x80)) return 0;
    unsigned cp = (unsigned)(p[0] & 0x1F) << 6 | (p[1] & 0x3F);
    if (cp < 0xC0) return 0;
    static const struct { unsigned cp; const char *s; } TWO[] = {
        {0xC6, "ae"}, {0xE6, "ae"}, {0xDE, "th"}, {0xFE, "th"}, {0xDF, "ss"}, {0x132, "ij"}, {0x133, "ij"},
        {0x152, "oe"}, {0x153, "oe"},
    };
    for (size_t i = 0; i < sizeof TWO / sizeof TWO[0]; i++)
        if (TWO[i].cp == cp) { memcpy(out, TWO[i].s, 3); return 2; }
    char c = cp < 0x100 ? FOLD_C0[cp - 0xC0] : FOLD_100[cp - 0x100];
    if (c == '_') return 0;
    out[0] = c;
    out[1] = '\0';
    return 2;
}

/* How names sort: lower case, accents taken off Latin letters (É as E: among the
 * E's, not after Z, as the fast-scroll letter has it), leading punctuation skipped
 * (unless that's all there is), and for albums, artists and folders a leading "the " too. */
static void sort_key_ex(const char *in, char *out, size_t cap, int strip_the)
{
    const unsigned char *p = (const unsigned char *)in;
    for (size_t k; (k = lead_punct(p)); ) {
        p += k;
        while (*p == ' ') p++;
    }
    if (!*p) p = (const unsigned char *)in;
    size_t w = 0;
    while (*p && w + 1 < cap) {
        char f[3];
        size_t k = fold_latin(p, f);
        if (k) {
            for (const char *c = f; *c && w + 1 < cap; c++) out[w++] = *c;
            p += k;
        } else {
            out[w++] = (char)((*p >= 'A' && *p <= 'Z') ? *p + 32 : *p);
            p++;
        }
    }
    out[w] = '\0';
    if (strip_the && !strncmp(out, "the ", 4)) memmove(out, out + 4, strlen(out + 4) + 1);
}

void sort_key(const char *in, char *out, size_t cap) { sort_key_ex(in, out, cap, 1); }
void library_sort_key(const char *name, int strip_the, char *out, size_t cap) { sort_key_ex(name, out, cap, strip_the); }

/* various(album_artist): 1 if it marks a compilation ("Various Artists", "VA"...: keys.h) */
void sql_various(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
    (void)argc;
    const unsigned char *s = sqlite3_value_text(argv[0]);
    sqlite3_result_int(ctx, s && *s && key_is_various((const char *)s));
}

/* artistkey(artist): the key the groups take an artist by ("The X feat. Y": "x") */
void sql_artistkey(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
    (void)argc;
    const unsigned char *s = sqlite3_value_text(argv[0]);
    char k[600];
    key_artist(s ? (const char *)s : "", NULL, k, sizeof k);
    sqlite3_result_text(ctx, k, -1, SQLITE_TRANSIENT);
}

/* albumkey(artist, album_artist, album): the key the groups take an album by (keys.h) */
void sql_albumkey(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
    (void)argc;
    const unsigned char *a = sqlite3_value_text(argv[0]), *aa = sqlite3_value_text(argv[1]),
                        *t = sqlite3_value_text(argv[2]);
    char k[1200];
    key_album(a ? (const char *)a : "", aa ? (const char *)aa : "", t ? (const char *)t : "", k, sizeof k);
    sqlite3_result_text(ctx, k, -1, SQLITE_TRANSIENT);
}

/* Compilations among the songs: their songs' album artist becomes "Various
 * Artists", one album for all its artists (as Swinsian and iTunes show it).
 *
 * With the compilation flag (tracks.comp, from the file: tags.h), on a song whose
 * album artist is none or its own artist: when the songs like it of the same album
 * title, with those already under Various Artists, are by two artists at least. The
 * flag alone doesn't make one: taggers leave it on albums by one artist, on a few
 * of their songs even, and taken at its word (as it was until 0.27.0) it moved
 * those songs to an album of their own under Various Artists. A compilation of
 * which only one artist's songs are here stays that artist's until another's come.
 *
 * Without the flag (`unflagged`; not in tests of the flag alone), its files kept
 * in a folder per artist (as Swinsian and iTunes leave them): each song's album
 * artist was its own artist, so one album per artist. Songs whose album artist
 * is none, or their own artist (or already Various Artists), on albums of the
 * same title, are one compilation when they're by two artists at least (as
 * the groups tell artists: "X feat. Y" is X), every
 * one has a track number and no disc and track number comes twice, and they
 * have one year at most: their album artist becomes "Various Artists", as the
 * flag makes it. Two albums of one title by different artists ("Greatest
 * Hits", each from track 1) number their tracks over each other, and stay
 * apart. Run before the groups are made from the songs; returns the songs
 * changed (their search written again with the groups), or -1. An album marked
 * as a favourite while split by artist stays one once merged (the review's
 * decision 2, 2026-12-01): the compilation's key is marked too, with the date
 * the first was; the old mark stays (an orphan unless the album splits again,
 * when it's that album's again). */
/* Only songs that can be part of one are looked at (with 50,000 songs, every
 * one was 7 s on the H2): those in temp.comp_ids (the scan's songs just
 * written, grouped or not yet) and the albums of their titles; with `dups`,
 * once for a library from before, also those of albums whose title another
 * album has too (a compilation split by artist: 2.8 s on the H2 for a made-up
 * 50,000 songs with 242 such titles, in the scan's thread). */
int comp_merge(sqlite3 *db, int dups, int unflagged)
{
    sqlite3_exec(db, "CREATE TEMP TABLE IF NOT EXISTS comp_ids(id INTEGER PRIMARY KEY)", NULL, NULL, NULL);
    char *sql = sqlite3_mprintf(
        "DROP TABLE IF EXISTS temp.comp_t;"
        "CREATE TEMP TABLE comp_t(t TEXT PRIMARY KEY COLLATE NOCASE);"
        "%s"
        "INSERT OR IGNORE INTO temp.comp_t SELECT album FROM tracks WHERE id IN (SELECT id FROM temp.comp_ids)"
        " AND COALESCE(album,'')<>'';"
        "DROP TABLE IF EXISTS temp.comp_s;"
        "CREATE TEMP TABLE comp_s AS SELECT id, album, artistkey(artist) AS ak, album_artist AS aa,"
        " MAX(COALESCE(disc,0),1)*100000+COALESCE(track,0) AS n, COALESCE(track,0) AS track, year,"
        " COALESCE(comp,0) AS comp FROM tracks"
        " WHERE (album_id IN (SELECT id FROM albums WHERE title COLLATE NOCASE IN (SELECT t FROM temp.comp_t))"
        "  OR id IN (SELECT id FROM temp.comp_ids)) AND album COLLATE NOCASE IN (SELECT t FROM temp.comp_t);"
        "DELETE FROM temp.comp_s WHERE NOT (COALESCE(aa,'')='' OR artistkey(aa)=ak OR various(aa));",
        dups ? "INSERT OR IGNORE INTO temp.comp_t SELECT title FROM albums WHERE COALESCE(title,'')<>''"
               " GROUP BY title COLLATE NOCASE HAVING COUNT(*)>1;" : "");
    int rc = sql ? sqlite3_exec(db, sql, NULL, NULL, NULL) : SQLITE_NOMEM;
    sqlite3_free(sql);
    if (rc == SQLITE_OK)
        rc = sqlite3_exec(db,
            "DROP TABLE IF EXISTS temp.comp_m;"
            "CREATE TEMP TABLE comp_m(id INTEGER PRIMARY KEY);"
            /* (with the flag: two artists among the flagged and those under Various Artists already) */
            "INSERT INTO temp.comp_m SELECT id FROM temp.comp_s WHERE comp<>0 AND NOT various(COALESCE(aa,''))"
            " AND album COLLATE NOCASE IN"
            " (SELECT album FROM temp.comp_s WHERE comp<>0 OR various(COALESCE(aa,''))"
            "  GROUP BY album COLLATE NOCASE HAVING COUNT(DISTINCT ak)>=2);",
            NULL, NULL, NULL);
    if (rc == SQLITE_OK && unflagged)
        rc = sqlite3_exec(db,
            "INSERT OR IGNORE INTO temp.comp_m SELECT id FROM temp.comp_s WHERE NOT various(COALESCE(aa,''))"
            " AND album COLLATE NOCASE IN"
            " (SELECT album FROM temp.comp_s GROUP BY album COLLATE NOCASE"
            "  HAVING COUNT(DISTINCT ak)>=2 AND MIN(track)>0 AND COUNT(*)=COUNT(DISTINCT n)"
            "  AND COUNT(DISTINCT CASE WHEN year>0 THEN year END)<=1);",
            NULL, NULL, NULL);
    if (rc == SQLITE_OK)
        rc = sqlite3_exec(db,
            /* (the favourite albums among the songs' albums as they were: the compilation's key marked too) */
            "INSERT OR IGNORE INTO favs(kind, key, added)"
            " SELECT 1, albumkey('', 'Various Artists', m.album), MIN(f.added) FROM favs f JOIN"
            "  (SELECT DISTINCT albumkey(artist, album_artist, album) AS k, album FROM tracks"
            "   WHERE id IN (SELECT id FROM temp.comp_m)) m ON f.kind=1 AND f.key=m.k"
            " GROUP BY albumkey('', 'Various Artists', m.album);"
            "UPDATE tracks SET album_artist='Various Artists', search=NULL WHERE id IN (SELECT id FROM temp.comp_m)",
            NULL, NULL, NULL);
    int n = rc == SQLITE_OK ? sqlite3_changes(db) : -1;
    sqlite3_exec(db, "DROP TABLE IF EXISTS temp.comp_t; DROP TABLE IF EXISTS temp.comp_s; DROP TABLE IF EXISTS temp.comp_m;"
                 " DELETE FROM temp.comp_ids;", NULL, NULL, NULL);
    return n;
}

void sql_sortkey(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
    (void)argc;
    const unsigned char *in = sqlite3_value_text(argv[0]);
    char out[600];
    sort_key_ex(in ? (const char *)in : "", out, sizeof out, sqlite3_user_data(ctx) != NULL);
    sqlite3_result_text(ctx, out, -1, SQLITE_TRANSIENT);
}

/* sql's statements run one by one, as sqlite3_exec does (each one's errors
 * passed over); any that takes over a second said, with how long: on the H2,
 * with tens of thousands of songs, that's where the groups' time goes. */
static void exec_said(sqlite3 *db, const char *sql)
{
    while (sql && *sql) {
        sqlite3_stmt *q = NULL;
        const char *tail = NULL;
        if (sqlite3_prepare_v2(db, sql, -1, &q, &tail) != SQLITE_OK) {
            fprintf(stderr, "library: groups: %s\n  in: %.120s\n", sqlite3_errmsg(db), sql);
            return;
        }
        if (q) {
            double t0 = clock_fsec();
            while (sqlite3_step(q) == SQLITE_ROW) { }
            sqlite3_finalize(q);
            if (clock_fsec() - t0 >= 1.0) fprintf(stderr, "library: groups: %.1f s: %.90s\n", clock_fsec() - t0, sql);
        }
        sql = tail;
    }
}

/* A step of one of the groups' passes over the songs. A pass has its end at
 * SQLITE_DONE only: one that stopped at a failed step (a read the card didn't
 * answer, no memory, busy) has grouped the songs up to there, and nothing of
 * what it made is kept. (Taken for the end, it left the albums past that point
 * without year or folder, their artists without a name, their folders deleted,
 * and the scan noted the groups as done: so they stayed until those songs
 * changed.) */
static int g_test_groups_fail, g_test_groups_steps;
void library_test_groups_fail(int at_step) { g_test_groups_fail = at_step; g_test_groups_steps = 0; }

static int grp_step(sqlite3_stmt *q)
{
    if (g_test_groups_fail) {
        int n = ++g_test_groups_steps;
        if (g_test_groups_fail > 0 ? n >= g_test_groups_fail : n == -g_test_groups_fail) return SQLITE_IOERR;
    }
    return sqlite3_step(q);
}

/* Rebuild album/artist links from track tags (keys from library/keys.c). */
/* The folder at dir (and its parents, up to root): its id. */
static int64_t folder_id(sqlite3 *db, sqlite3_stmt *up, sqlite3_stmt *get, const char *dir, const char *root)
{
    size_t rl = strlen(root);
    int64_t parent = 0;
    if (strlen(dir) > rl) {
        char up_dir[1024];
        size_t dl = strlen(dir);
        if (dl >= sizeof up_dir) dl = sizeof up_dir - 1;
        memcpy(up_dir, dir, dl);
        up_dir[dl] = '\0';
        char *slash = strrchr(up_dir, '/');
        if (slash && (size_t)(slash - up_dir) >= rl) { *slash = '\0'; parent = folder_id(db, up, get, up_dir, root); }
        else parent = folder_id(db, up, get, root, root);
    }
    const char *name = strlen(dir) > rl ? strrchr(dir, '/') + 1 : "";
    char sort[300];
    sort_key(name, sort, sizeof sort);
    sqlite3_reset(up);
    sqlite3_bind_text(up, 1, dir, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(up, 2, parent);
    sqlite3_bind_text(up, 3, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(up, 4, sort, -1, SQLITE_TRANSIENT);
    sqlite3_step(up);
    sqlite3_reset(get);
    sqlite3_bind_text(get, 1, dir, -1, SQLITE_TRANSIENT);
    int64_t id = sqlite3_step(get) == SQLITE_ROW ? sqlite3_column_int64(get, 0) : 0;
    /* (not left on its row: a statement still reading made the counts'
     * "DROP TABLE temp.fcount" fail, unsaid; the table stayed, and at this
     * connection's next full rebuild its making failed and the folders'
     * counts weren't written: songs added since showed as 0 in Folders) */
    sqlite3_reset(get);
    return id;
}

/* The folder at dir, which is root or below it (a dir shorter than root: root's own): its id */
int64_t folder_under(sqlite3 *db, sqlite3_stmt *up, sqlite3_stmt *get, const char *dir, const char *root)
{
    return folder_id(db, up, get, strlen(dir) >= strlen(root) ? dir : root, root);
}

typedef struct { sqlite3_stmt *up, *get, *ut; } folder_stmts_t;

static int folder_stmts_prep(sqlite3 *db, folder_stmts_t *f)
{
    f->up = prep(db, FOLDER_PUT_SQL);
    f->get = prep(db, FOLDER_GET_SQL);
    f->ut = prep(db, "UPDATE tracks SET folder_id=? WHERE id=?");
    return f->up && f->get && f->ut ? 0 : -1;
}

static void folder_stmts_free(folder_stmts_t *f)
{
    sqlite3_finalize(f->up);
    sqlite3_finalize(f->get);
    sqlite3_finalize(f->ut);
}

/* The song of q's row (its id, path, folder_id) put in folder fid, if it isn't there */
static void folder_put_track(folder_stmts_t *f, sqlite3_stmt *q, int64_t fid)
{
    if (sqlite3_column_type(q, 2) == SQLITE_NULL || sqlite3_column_int64(q, 2) != fid) {
        sqlite3_reset(f->ut);
        sqlite3_bind_int64(f->ut, 1, fid);
        sqlite3_bind_int64(f->ut, 2, sqlite3_column_int64(q, 0));
        sqlite3_step(f->ut);
    }
}

/* What the paths a and b share, up to its last '/', into out ("" if nothing; b may be NULL) */
void common_dir(const char *a, const char *b, char *out, size_t cap)
{
    size_t n = 0, cut = 0;
    while (a[n] && b && a[n] == b[n]) { if (a[n] == '/') cut = n; n++; }
    if (cut >= cap) cut = cap - 1;
    memcpy(out, a, cut);
    out[cut] = '\0';
}

/* The folder all the tracks share (up to its last '/'): "" if none */
void folders_root(sqlite3 *db, char *root, size_t cap)
{
    root[0] = '\0';
    sqlite3_stmt *ends = prep(db, "SELECT MIN(path), MAX(path) FROM tracks");
    if (ends && sqlite3_step(ends) == SQLITE_ROW && sqlite3_column_text(ends, 0))
        common_dir((const char *)sqlite3_column_text(ends, 0), (const char *)sqlite3_column_text(ends, 1), root, cap);
    sqlite3_finalize(ends);
}

/* Folders: the tree of the tracks' folders, from the folder they all share.
 * counts_only: every song has its folder already (a first scan that set it
 * as the song was added, from the same root); only the counts are left.
 * 0, or -1: the pass over the songs didn't reach its end (the caller keeps
 * nothing of it). */
static int rebuild_folders(sqlite3 *db, int counts_only)
{
    char root[1024];
    folders_root(db, root, sizeof root);
    sqlite3_stmt *q = prep(db, "SELECT id, path, folder_id FROM tracks ORDER BY path");
    folder_stmts_t f;
    int rc = folder_stmts_prep(db, &f) == 0 && q ? SQLITE_DONE : SQLITE_NOMEM;
    if (rc == SQLITE_DONE) {
        double t0 = clock_fsec();
        if (!counts_only) sqlite3_exec(db, "UPDATE folders SET seen=0", NULL, NULL, NULL);
        char dir[1024], last[1024] = "";
        int64_t fid = 0;
        while (!counts_only && (rc = grp_step(q)) == SQLITE_ROW) {
            dir_of((const char *)sqlite3_column_text(q, 1), dir, sizeof dir);
            if (strcmp(dir, last)) {
                fid = folder_under(db, f.up, f.get, dir, root);
                snprintf(last, sizeof last, "%s", dir);
            }
            folder_put_track(&f, q, fid);
        }
        if (clock_fsec() - t0 >= 1.0) fprintf(stderr, "library: groups: %.1f s: each song's folder\n", clock_fsec() - t0);
        /* Songs in each folder and those below it: every track counted once
         * for its folder and each folder above (one walk up the tree per
         * track, not a pass over all tracks per folder: that re-read the
         * table from the card for minutes on the H2). (Not after a pass that
         * stopped: the folders it didn't come to would go as unseen.) */
        if (rc == SQLITE_DONE) exec_said(db,
            "DELETE FROM folders WHERE seen=0;"
            "DROP TABLE IF EXISTS temp.fcount;"
            /* (keyed: the UPDATE below read the whole of it for every folder,
             * 17 s on the H2 with 5,600 folders) */
            "CREATE TEMP TABLE fcount(id INTEGER PRIMARY KEY, n INTEGER);"
            /* (each folder's own songs counted from the index, then carried
             * up: a row a folder and level, not a row a song and level) */
            "INSERT INTO temp.fcount WITH RECURSIVE up(id, n) AS ("
            " SELECT folder_id, COUNT(*) FROM tracks WHERE folder_id IS NOT NULL GROUP BY folder_id"
            " UNION ALL SELECT f.parent, up.n FROM up JOIN folders f ON f.id=up.id WHERE f.parent<>0)"
            " SELECT id, SUM(n) FROM up WHERE id IS NOT NULL GROUP BY id;"
            "UPDATE folders SET ntracks=COALESCE((SELECT n FROM temp.fcount c WHERE c.id=folders.id), 0);"
            "DROP TABLE temp.fcount;");
    }
    sqlite3_finalize(q);
    folder_stmts_free(&f);
    return rc == SQLITE_DONE ? 0 : -1;
}

/* Genres and Composers are made the same way: by name as tagged, ids kept
 * from scan to scan. Their SQL, for table T ("genres") of the tracks' column
 * C ("genre", whose id is C_id):
 * NAMED_NEW_SQL: the names not there yet made, and each song given its own;
 * NAMED_COUNT_SQL: their albums counted, the empty ones removed;
 * NAMED_SPELL_SQL: the spelling as tagged now (names match ignoring case: a
 *   retag from "j. s. bach" to "J. S. Bach" was the same row, kept as first
 *   seen; compared exactly, or the column's NOCASE took them as equal);
 * NAMED_CHANGED_SQL: all three for the changed songs only (temp.g_c, and what
 *   they belonged to, temp.g_old), their names old and new noted in temp.G;
 * NAMED_PUT_SQL, NAMED_GET_SQL: one name (?1) made if new, and its id.
 * Each of the three is written once, NAMED_*_IN_SQL, for both: P is "" for
 * the whole library (it has to stay unprefixed: rebuild_groups_aside runs it
 * on TEMP tables of the same names) or "main." for the changed songs, with
 * what narrows it to them as it stands in the statement (ONLY: "... AND "
 * before a WHERE's own condition; WHERE_IN and AND_IN: a whole " WHERE ..."
 * and the same as " AND ..."). */
#define NAMED_NEW_IN_SQL(P, T, C, ONLY) \
    "INSERT OR IGNORE INTO " P T "(name) SELECT DISTINCT TRIM(" C ") FROM " P "tracks" \
    " WHERE " ONLY "TRIM(COALESCE(" C ",''))<>'';" \
    "UPDATE " P "tracks SET " C "_id=(SELECT id FROM " P T " WHERE name=TRIM(tracks." C "))" \
    " WHERE " ONLY C "_id IS NOT (SELECT id FROM " P T " WHERE name=TRIM(tracks." C "));"
#define NAMED_COUNT_IN_SQL(P, T, C, WHERE_IN, AND_IN) \
    "UPDATE " P T " SET nalbums=(SELECT COUNT(DISTINCT album_id) FROM " P "tracks WHERE " C "_id=" T ".id)," \
    " sort=COALESCE(sort, fold(name))" WHERE_IN ";" \
    "DELETE FROM " P T " WHERE nalbums=0" AND_IN ";"
#define NAMED_SPELL_IN_SQL(P, T, C, ONLY) \
    "UPDATE " P T " SET name=(SELECT TRIM(" C ") FROM " P "tracks WHERE " C "_id=" T ".id ORDER BY path LIMIT 1)" \
    " WHERE " ONLY "name COLLATE BINARY IS NOT" \
    " (SELECT TRIM(" C ") FROM " P "tracks WHERE " C "_id=" T ".id ORDER BY path LIMIT 1);"
#define NAMED_NEW_SQL(T, C) NAMED_NEW_IN_SQL("", T, C, "")
#define NAMED_COUNT_SQL(T, C) NAMED_COUNT_IN_SQL("", T, C, "", "")
#define NAMED_SPELL_SQL(T, C) NAMED_SPELL_IN_SQL("", T, C, "")
#define NAMED_CHANGED_SQL(T, C, G) \
    NAMED_NEW_IN_SQL("main.", T, C, "id IN (SELECT id FROM temp.g_c) AND ") \
    "CREATE TEMP TABLE " G " AS SELECT " C "_id AS id FROM temp.g_old WHERE " C "_id IS NOT NULL" \
    " UNION SELECT " C "_id FROM main.tracks WHERE id IN (SELECT id FROM temp.g_c) AND " C "_id IS NOT NULL;" \
    NAMED_COUNT_IN_SQL("main.", T, C, " WHERE id IN (SELECT id FROM temp." G ")", " AND id IN (SELECT id FROM temp." G ")") \
    NAMED_SPELL_IN_SQL("main.", T, C, "id IN (SELECT id FROM temp." G ") AND ")
/* The songs a pass over them reads for grp_track, in path order, and an
 * album's count of songs: the same two ways (WHERE, IN: a whole " WHERE ...", or "") */
#define GRP_TRACKS_SQL(P, WHERE) \
    "SELECT id, artist, album_artist, album, year, path, title, album_id, artist_id" \
    " FROM " P "tracks" WHERE " ORDER BY path"
#define ALBUM_COUNT_SQL(P, IN) \
    "UPDATE " P "albums SET ntracks=(SELECT COUNT(*) FROM " P "tracks WHERE album_id=albums.id)" IN
/* A whole table of them (the three statements above, in order); counts_only:
 * every song has its name's id already, spelled as its first song spells it. */
static void named_groups(sqlite3 *db, const char *fresh, const char *count, const char *spell, int counts_only)
{
    if (!counts_only) exec_said(db, fresh);
    exec_said(db, count);
    if (!counts_only) exec_said(db, spell);
}

static void rebuild_genres(sqlite3 *db, int counts_only)
{
    named_groups(db, NAMED_NEW_SQL("genres", "genre"), NAMED_COUNT_SQL("genres", "genre"), NAMED_SPELL_SQL("genres", "genre"),
                 counts_only);
}

/* (On its own when only composers were read: an upgraded library's first scan.) */
void rebuild_composers(sqlite3 *db, int counts_only)
{
    named_groups(db, NAMED_NEW_SQL("composers", "composer"), NAMED_COUNT_SQL("composers", "composer"),
                 NAMED_SPELL_SQL("composers", "composer"), counts_only);
}

/* A track's keys, as browsing groups it: its artist (the shuffle's spread),
 * its album artist (browsing) and its album (whose key starts with the album
 * artist's: every track of an album has the album's artist). */
void track_keys(const char *artist, const char *aa, const char *album, tkeys_t *k)
{
    if (!artist) artist = "";
    if (!aa) aa = "";
    if (!album || !*album) album = "Unknown album";
    key_artist(artist, aa, k->akey, sizeof k->akey);
    k->aa_name = *aa ? aa : (*artist ? artist : "Unknown artist");
    key_artist(k->aa_name, NULL, k->aakey, sizeof k->aakey);
    k->various = key_is_various(aa);
    if (k->various) snprintf(k->aakey, sizeof k->aakey, "various artists");
    if (!*k->akey) snprintf(k->akey, sizeof k->akey, "unknown artist");
    if (!*k->aakey) snprintf(k->aakey, sizeof k->aakey, "unknown artist");
    key_album(artist, aa, album, k->albkey, sizeof k->albkey);
}

static int g_grp_plain;
void library_test_no_comp_merge(int on) { g_no_comp_merge = on; }

void library_test_groups_plain(int on) { g_grp_plain = on; }

#define GRP_MINE(set, id) (!(set) || idset_has((set), (id)))

void grp_close(grp_t *g)
{
    sqlite3_finalize(g->ut);
    sqlite3_finalize(g->ua);
    sqlite3_finalize(g->ur);
    sqlite3_finalize(g->ura);
    sqlite3_finalize(g->uc);
    free(g->aa_named);
    free(g->alb_year);
    upsert_free(&g->u_art);
    upsert_free(&g->u_alb);
    memset(g, 0, sizeof *g);
}

int grp_open(grp_t *g, sqlite3 *db)
{
    memset(g, 0, sizeof *g);
    g->ut = prep(db, "UPDATE tracks SET album_id=?, artist_id=? WHERE id=?");
    g->ua = prep(db,
        "UPDATE albums SET search=CASE WHEN title IS ?1 AND artist_id IS ?3 THEN search END, title=?1, sort=?2, artist_id=?3,"
        " year=CASE WHEN year IS NULL OR year=0 OR (?4>0 AND ?5<year)"
        " THEN ?6 ELSE year END, dir=COALESCE(dir, ?7), first_track=COALESCE(first_track, ?8) WHERE id=?9");
    g->ur = prep(db, "UPDATE artists SET name=COALESCE(name, ?), sort=? WHERE id=?");
    g->ura = prep(db, "UPDATE artists SET name=?, sort=? WHERE id=?");
    g->uc = prep(db, "INSERT OR IGNORE INTO credits(artist_id, track_id) VALUES(?, ?)");
    if (!g->ut || !g->ua || !g->ur || !g->ura || !g->uc || upsert_prep(db, "artists", &g->u_art) ||
        upsert_prep(db, "albums", &g->u_alb)) {
        grp_close(g);
        return -1;
    }
    return 0;
}

static int grp_mark(grp_t *g, int64_t artist, unsigned char bit);
#define GRP_AA 1      /* seen as an album artist (its first spelling there wins) */
#define GRP_NAMED 2   /* has a name from this pass */

int grp_resume(grp_t *g, sqlite3 *db)
{
    /* every artist there was named by the pass; an album's artist was seen as
     * one; an album's year is the one the pass wrote (0: none yet) */
    sqlite3_stmt *a = prep(db, "SELECT id FROM artists WHERE name IS NOT NULL");
    sqlite3_stmt *b = prep(db, "SELECT id, artist_id, COALESCE(year, 0) FROM albums");
    int rc = a && b ? 0 : -1;
    /* (a mark not made, short of memory: that artist named again, unlike the
     * pass: not carried on) */
#define GRP_MARKED(id) ((id) <= 0 || (size_t)(id) < g->aa_cap)
    while (!rc && sqlite3_step(a) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(a, 0);
        grp_mark(g, id, GRP_NAMED);
        if (!GRP_MARKED(id)) rc = -1;
    }
    while (!rc && sqlite3_step(b) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(b, 0), artist = sqlite3_column_int64(b, 1);
        grp_mark(g, artist, GRP_AA);
        if (!GRP_MARKED(artist)) { rc = -1; break; }
        if (id <= 0) continue;
        if ((size_t)id >= g->alb_cap) {
            size_t cap = (size_t)id * 2 + 64;
            int *grown = realloc(g->alb_year, cap * sizeof *grown);
            if (!grown) { rc = -1; break; }
            for (size_t i = g->alb_cap; i < cap; i++) grown[i] = -1;
            g->alb_year = grown;
            g->alb_cap = cap;
        }
        g->alb_year[id] = sqlite3_column_int(b, 2);
    }
    sqlite3_finalize(a);
    sqlite3_finalize(b);
    return rc;
#undef GRP_MARKED
}

/* upsert_key, the last one asked in `slot` remembered */
static int64_t grp_key(grp_t *g, int slot, upsert_t *u, const char *key)
{
    if (!g_grp_plain && g->k_id[slot] > 0 && !strcmp(g->k_key[slot], key)) return g->k_id[slot];
    int64_t id = upsert_key(u, key);
    if (strlen(key) < sizeof g->k_key[slot]) {
        strcpy(g->k_key[slot], key);
        g->k_id[slot] = id;
    } else g->k_id[slot] = 0;
    return id;
}

/* Marks for an artist (aa_named, grown as needed): `bit` set now; whether it was before */
static int grp_mark(grp_t *g, int64_t artist, unsigned char bit)
{
    if (artist <= 0) return 0;
    if ((size_t)artist >= g->aa_cap) {
        size_t cap = (size_t)artist * 2 + 64;
        unsigned char *grown = realloc(g->aa_named, cap);
        if (!grown) return 0;                       /* (no memory: as if never seen, which only costs a statement) */
        memset(grown + g->aa_cap, 0, cap - g->aa_cap);
        g->aa_named = grown;
        g->aa_cap = cap;
    }
    int was = (g->aa_named[artist] & bit) != 0;
    g->aa_named[artist] |= bit;
    return was;
}

/* An artist's row given its name and key (un: g->ur, which keeps a name it has,
 * or g->ura, which takes this one); it sorts by its key with accents off (sort_key) */
static void grp_name(sqlite3_stmt *un, const char *name, const char *key, int64_t artist)
{
    char sort[600];
    sort_key(key, sort, sizeof sort);
    sqlite3_reset(un);
    sqlite3_bind_text(un, 1, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(un, 2, sort, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(un, 3, artist);
    sqlite3_step(un);
}

/* The row of q: id, artist, album_artist, album, year, path, title, album_id, artist_id */
void grp_track(grp_t *g, sqlite3_stmt *q)
{
    int64_t tid = sqlite3_column_int64(q, 0);
    const char *artist = (const char *)sqlite3_column_text(q, 1);
    const char *aa = (const char *)sqlite3_column_text(q, 2);
    const char *album = (const char *)sqlite3_column_text(q, 3);
    int year = sqlite3_column_int(q, 4);
    const char *path = (const char *)sqlite3_column_text(q, 5);
    const char *title = (const char *)sqlite3_column_text(q, 6);
    if (!artist) artist = "";
    if (!aa) aa = "";
    if (!album || !*album) album = "Unknown album";
    tkeys_t k;
    track_keys(artist, aa, album, &k);
    const char *album_artist_name = k.aa_name;

    int64_t track_artist = grp_key(g, 0, &g->u_art, k.akey);
    int64_t album_artist = grp_key(g, 1, &g->u_art, k.aakey);
    int64_t album_id = grp_key(g, 2, &g->u_alb, k.albkey);

    int first_aa = !grp_mark(g, album_artist, GRP_AA);
    if (GRP_MINE(g->artists, album_artist)) {
        /* (named already, and not for the first time as an album artist: the
         * statement would keep the name it has) */
        int named = grp_mark(g, album_artist, GRP_NAMED);
        if (first_aa || !named || g_grp_plain)
            grp_name(first_aa ? g->ura : g->ur, k.various ? "Various Artists" : album_artist_name, k.aakey, album_artist);
    }
    if (track_artist != album_artist && GRP_MINE(g->artists, track_artist) &&
        (!grp_mark(g, track_artist, GRP_NAMED) || g_grp_plain))
        grp_name(g->ur, *artist ? artist : "Unknown artist", k.akey, track_artist);

    /* The album's row: as the track before left it (the same album, title and
     * artist, and no earlier year): nothing to write */
    int album_same = 0;
    if (album_id > 0 && !g_grp_plain) {
        if ((size_t)album_id >= g->alb_cap) {
            size_t cap = (size_t)album_id * 2 + 64;
            int *grown = realloc(g->alb_year, cap * sizeof *grown);
            if (grown) {
                for (size_t i = g->alb_cap; i < cap; i++) grown[i] = -1;   /* (-1: not written in this pass) */
                g->alb_year = grown;
                g->alb_cap = cap;
            }
        }
        if ((size_t)album_id < g->alb_cap) {
            int had = g->alb_year[album_id];
            album_same = had >= 0 && g->al_id == album_id && g->al_artist == album_artist && !strcmp(g->al_title, album) &&
                         !(had == 0 ? year != 0 : (year > 0 && year < had));
            if (!album_same) {
                int before = had < 0 ? 0 : had;             /* (its year was set to 0 before the pass) */
                g->alb_year[album_id] = before == 0 || (year > 0 && year < before) ? (year < 0 ? 0 : year) : before;
                g->al_id = strlen(album) < sizeof g->al_title ? album_id : 0;
                g->al_artist = album_artist;
                snprintf(g->al_title, sizeof g->al_title, "%s", album);
            }
        }
    }
    if (GRP_MINE(g->albums, album_id) && !album_same) {
        char dir[1024], sort[300];
        dir_of(path, dir, sizeof dir);
        sort_key(album, sort, sizeof sort);
        sqlite3_reset(g->ua);
        sqlite3_bind_text(g->ua, 1, album, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(g->ua, 2, sort, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(g->ua, 3, album_artist);
        sqlite3_bind_int(g->ua, 4, year);
        sqlite3_bind_int(g->ua, 5, year);
        sqlite3_bind_int(g->ua, 6, year);
        sqlite3_bind_text(g->ua, 7, dir, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(g->ua, 8, tid);
        sqlite3_bind_int64(g->ua, 9, album_id);
        sqlite3_step(g->ua);
    }

    /* everyone credited on it (Artists): the main artists and guests */
    char names[KEY_CREDIT_MAX][KEY_CREDIT_LEN], ckey[600];
    int nn = key_credits(artist, title, names);
    for (int i = 0; i < nn; i++) {
        key_artist(names[i], NULL, ckey, sizeof ckey);
        if (!*ckey) continue;
        int64_t cid = !g_grp_plain && g->k_id[0] > 0 && !strcmp(g->k_key[0], ckey) ? g->k_id[0]
                    : !g_grp_plain && g->k_id[1] > 0 && !strcmp(g->k_key[1], ckey) ? g->k_id[1]
                    : upsert_key(&g->u_art, ckey);
        if (GRP_MINE(g->artists, cid) && (!grp_mark(g, cid, GRP_NAMED) || g_grp_plain)) grp_name(g->ur, names[i], ckey, cid);
        sqlite3_reset(g->uc);
        sqlite3_bind_int64(g->uc, 1, cid);
        sqlite3_bind_int64(g->uc, 2, tid);
        sqlite3_step(g->uc);
    }

    g->out_album = album_id;
    g->out_artist = track_artist;
    if (g->no_ut) return;
    /* written only when it changed: a rebuild used to rewrite every track */
    if (sqlite3_column_int64(q, 7) != album_id || sqlite3_column_int64(q, 8) != track_artist ||
        sqlite3_column_type(q, 7) == SQLITE_NULL) {
        sqlite3_reset(g->ut);
        sqlite3_bind_int64(g->ut, 1, album_id);
        sqlite3_bind_int64(g->ut, 2, track_artist);
        sqlite3_bind_int64(g->ut, 3, tid);
        sqlite3_step(g->ut);
    }
}


/* The albums-and-artists step says it is at work, a few times a second:
 * cb(done, total, "sorting") while it goes through the songs one by one
 * (rebuild_groups), and for the rest, which is the database's own work on
 * whole tables, cb(a number that goes up, 0, "working"), from SQLite's
 * progress handler: sent only while statements are really running. The
 * step's screen said "Sorting albums and artists" and nothing more: 3 s on
 * 2,400 songs, four minutes on 50,000. */
static _Thread_local struct { lib_progress_cb cb; void *ctx; int tick; double at; int counting; } t_grp;

static void grp_tell(int done, int total)
{
    if (!t_grp.cb) return;
    double now = clock_fsec();
    if (now - t_grp.at < g_tell_every) return;
    t_grp.at = now;
    if (total > 0) t_grp.cb(done, total, "sorting", t_grp.ctx);
    else t_grp.cb(++t_grp.tick, 0, "working", t_grp.ctx);
}

static int grp_busy(void *arg)
{
    (void)arg;
    /* (not while the songs are counted off: the two took turns on the screen,
     * "1,200 of 2,400 songs" then "Working.." and back) */
    if (!t_grp.counting) grp_tell(0, 0);
    return 0;
}

void grp_watch(sqlite3 *db, lib_progress_cb cb, void *ctx)
{
    if (!cb || t_grp.cb) return;
    t_grp.cb = cb;
    t_grp.ctx = ctx;
    t_grp.tick = 0;
    t_grp.at = clock_fsec();
    sqlite3_progress_handler(db, 20000, grp_busy, NULL);
}

void grp_unwatch(sqlite3 *db)
{
    if (!t_grp.cb) return;
    sqlite3_progress_handler(db, 0, NULL, NULL);
    t_grp.cb = NULL;
}

/* 0, or -1: one of its passes didn't reach its end, and the groups are half
 * made: the caller rolls back what it runs in. */
int rebuild_groups(library_t *lib)
{
    sqlite3 *db = lib->db;
    double t0 = clock_fsec(), t1 = t0, t2 = t0;
    sqlite3_stmt *q = prep(db, GRP_TRACKS_SQL("", ""));
    grp_t g;
    if (!q || grp_open(&g, db)) { sqlite3_finalize(q); return -1; }

    sqlite3_exec(db, "UPDATE albums SET year=0, dir=NULL, first_track=NULL;"
                     "UPDATE tracks SET sort=songkey(COALESCE(title,'')) WHERE sort IS NOT songkey(COALESCE(title,''));",
                 NULL, NULL, NULL);
    sqlite3_exec(db, "DELETE FROM credits", NULL, NULL, NULL);
    /* names taken afresh from the tags (an album artist's first spelling in
     * path order, else the first track or credit to name them, as a new
     * library would): a retag from "the beatles" to "The Beatles" kept the
     * old spelling while any track matched */
    sqlite3_exec(db, "UPDATE artists SET name=NULL", NULL, NULL, NULL);
    int total = t_grp.cb ? (int)get_int_col(lib, "SELECT COUNT(*) FROM tracks", 0) : 0, at = 0;
    t_grp.counting = total > 0;
    int rc;
    while ((rc = grp_step(q)) == SQLITE_ROW) {
        grp_track(&g, q);
        if (total > 0) grp_tell(++at, total);
    }
    t_grp.counting = 0;
    t1 = clock_fsec();
    sqlite3_finalize(q);
    grp_close(&g);
    if (rc != SQLITE_DONE) {
        fprintf(stderr, "library: groups: the pass over the songs stopped (%d): none of it kept\n", rc);
        return -1;
    }
    if (groups_counts(lib, &t2, 0)) return -1;
    fprintf(stderr, "library: groups: tracks %.2f s, counts %.2f s, folders %.2f s\n", t1 - t0, t2 - t1, clock_fsec() - t2);
    return 0;
}

/* What follows the tracks' pass: each album's and artist's counts, the ones
 * left empty removed, genres, composers and folders. Also on its own, after
 * a first scan that grouped each song as it was added (direct_track):
 * as_added, 1: each song has its genre and composer already, their names as
 * the first song in path order spells them (what the statements left out
 * here would find, reading every song again: 15 s on the H2 with 50,000);
 * 2: its folder as well. 0, or -1: a pass didn't reach its end (the caller
 * rolls back). */
int groups_counts(library_t *lib, double *t_folders, int as_added)
{
    sqlite3 *db = lib->db;
    exec_said(db, ALBUM_COUNT_SQL("", ""));
    /* Albums gone: their covers too. SQLite gives the next new album the
     * highest id again, and a coverless one showed the old album's cover. */
    sqlite3_stmt *gone = prep(db, "SELECT id FROM albums WHERE ntracks=0");
    int rc = SQLITE_NOMEM;
    while (gone && (rc = grp_step(gone)) == SQLITE_ROW) art_del(lib, sqlite3_column_int64(gone, 0));
    sqlite3_finalize(gone);
    if (rc != SQLITE_DONE) return -1;          /* (an album gone with its covers left: not removed without them) */
    exec_said(db,
        "DELETE FROM albums WHERE ntracks=0;"
        "UPDATE artists SET nalbums=(SELECT COUNT(*) FROM albums WHERE artist_id=artists.id);"
        "UPDATE artists SET ncredit_albums=(SELECT COUNT(DISTINCT t.album_id) FROM credits c"
        " JOIN tracks t ON t.id=c.track_id WHERE c.artist_id=artists.id);"
        "DELETE FROM artists WHERE nalbums=0 AND ncredit_albums=0 AND id NOT IN (SELECT DISTINCT artist_id FROM tracks);");
    /* Genres and Composers: by name as tagged, ids kept from scan to scan */
    rebuild_genres(db, as_added > 0);
    exec_said(db,
        /* search: what a changed name is found by (albums show their artist's) */
        "UPDATE artists SET search=NULL WHERE search IS NOT " SKEY_ARTIST ";"
        "UPDATE albums SET search=NULL WHERE artist_id IN (SELECT id FROM artists WHERE search IS NULL);");
    rebuild_composers(db, as_added > 0);
    if (t_folders) *t_folders = clock_fsec();
    return rebuild_folders(db, as_added > 1);
}

/* ---------- the groups, without holding the write lock ----------
 * rebuild_groups() goes over every track: on the H2 about a millisecond a
 * track, all under the write lock (2,400 tracks: a favourite or a play count
 * waited 2-3 s). Done instead on private copies of the tables it uses (TEMP
 * tables of the same names: SQLite looks in temp first, so the same code runs
 * on them, and only reads the library), then what differs is written back in
 * one short batch. Only scans write these tables and columns; the player's own
 * writes (plays, favourites, covers: albums.art) are left as they are. */

static const char *const SHADOWED[] = {"albums", "artists", "credits", "genres", "composers", "folders"};

static void shadow_drop(sqlite3 *db)
{
    sqlite3_exec(db, "DROP TABLE IF EXISTS temp.tracks; DROP TABLE IF EXISTS temp.d_tracks;", NULL, NULL, NULL);
    for (size_t i = 0; i < sizeof SHADOWED / sizeof *SHADOWED; i++) {
        char *sql = sqlite3_mprintf("DROP TABLE IF EXISTS temp.%s; DROP TABLE IF EXISTS temp.dg_%s;"
                                    " DROP TABLE IF EXISTS temp.dc_%s; DROP TABLE IF EXISTS temp.dn_%s;",
                                    SHADOWED[i], SHADOWED[i], SHADOWED[i], SHADOWED[i]);
        if (sql) sqlite3_exec(db, sql, NULL, NULL, NULL);
        sqlite3_free(sql);
    }
}

/* run sql; 0, or -1 (said) */
int shadow_exec(sqlite3 *db, const char *sql)
{
    char *err = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &err) == SQLITE_OK) return 0;
    fprintf(stderr, "library: groups: %s\n  in: %.200s\n", err ? err : "?", sql);
    sqlite3_free(err);
    return -1;
}

/* A table's copy in temp, its indexes too (the rebuild's lookups need them) */
static int shadow_copy(sqlite3 *db, const char *table)
{
    sqlite3_stmt *q = prep(db, "SELECT type, sql FROM main.sqlite_master WHERE tbl_name=?1 AND sql IS NOT NULL"
                               " ORDER BY type='index'");
    if (!q) return -1;
    sqlite3_bind_text(q, 1, table, -1, SQLITE_STATIC);
    int rc = 0, tables = 0;
    while (!rc && sqlite3_step(q) == SQLITE_ROW) {
        const char *type = (const char *)sqlite3_column_text(q, 0), *sql = (const char *)sqlite3_column_text(q, 1);
        const char *at = strstr(sql, !strcmp(type, "table") ? "TABLE " : "INDEX ");
        if (!at) { rc = -1; break; }
        at += 6;
        char *s = sqlite3_mprintf(!strcmp(type, "table") ? "CREATE TEMP TABLE %s" : "CREATE INDEX temp.%s", at);
        rc = s ? shadow_exec(db, s) : -1;
        sqlite3_free(s);
        tables += !strcmp(type, "table");
    }
    sqlite3_finalize(q);
    if (rc || tables != 1) return -1;
    char *s = sqlite3_mprintf("INSERT INTO temp.%s SELECT * FROM main.%s", table, table);
    rc = s ? shadow_exec(db, s) : -1;
    sqlite3_free(s);
    return rc;
}

/* main.table made as temp.table: rows gone deleted, new ones added, changed
 * ones updated (compared exactly: a NOCASE name respelled is a change).
 * albums keep their cover state (written by the cover step and the player),
 * unless the id now holds another album (SQLite gives a removed album's id
 * to the next new one). In two steps: which rows (dg_, dc_, dn_: gone,
 * changed, new), found before the write lock, reading only (only scans
 * write these tables: they stay right till the write); then, holding it,
 * those rows written. */
static int shadow_apply(sqlite3 *db, const char *table, int write)
{
    char *pragma = sqlite3_mprintf("PRAGMA main.table_info(%s)", table);
    sqlite3_stmt *ti = pragma ? prep(db, pragma) : NULL;
    sqlite3_free(pragma);
    if (!ti) return -1;
    int albums = !strcmp(table, "albums");
    sqlite3_str *set = sqlite3_str_new(db), *cmp = sqlite3_str_new(db), *cols = sqlite3_str_new(db);
    while (sqlite3_step(ti) == SQLITE_ROW) {
        const char *c = (const char *)sqlite3_column_text(ti, 1);
        if (!strcmp(c, "id") || (albums && (!strcmp(c, "art") || !strcmp(c, "art_sig")))) continue;
        sqlite3_str_appendf(set, "%s\"%w\"=t.\"%w\"", sqlite3_str_length(set) ? ", " : "", c, c);
        sqlite3_str_appendf(cmp, "%sm.\"%w\" IS NOT t.\"%w\" COLLATE BINARY", sqlite3_str_length(cmp) ? " OR " : "", c, c);
        sqlite3_str_appendf(cols, ", \"%w\"", c);
    }
    sqlite3_finalize(ti);
    if (albums)
        sqlite3_str_appendall(set, ", art=CASE WHEN m.key IS t.key THEN m.art ELSE 0 END,"
                                   " art_sig=CASE WHEN m.key IS t.key THEN m.art_sig ELSE 0 END");
    char *s_set = sqlite3_str_finish(set), *s_cmp = sqlite3_str_finish(cmp), *s_cols = sqlite3_str_finish(cols);
    char *sql = !(s_set && s_cmp && s_cols && *s_cmp) ? NULL : !write ? sqlite3_mprintf(
        "CREATE TEMP TABLE dg_%s AS SELECT id FROM main.%s WHERE id NOT IN (SELECT id FROM temp.%s);"
        "CREATE TEMP TABLE dc_%s AS SELECT t.id FROM temp.%s AS t JOIN main.%s AS m ON m.id=t.id WHERE %s;"
        "CREATE TEMP TABLE dn_%s AS SELECT id FROM temp.%s AS t"
        " WHERE NOT EXISTS (SELECT 1 FROM main.%s AS m WHERE m.id=t.id);",
        table, table, table, table, table, table, s_cmp, table, table, table) : sqlite3_mprintf(
        "DELETE FROM main.%s WHERE id IN (SELECT id FROM temp.dg_%s);"
        "UPDATE main.%s AS m SET %s FROM temp.%s AS t WHERE t.id=m.id AND m.id IN (SELECT id FROM temp.dc_%s);"
        "INSERT INTO main.%s(id%s) SELECT id%s FROM temp.%s WHERE id IN (SELECT id FROM temp.dn_%s);",
        table, table, table, s_set, table, table, table, s_cols, s_cols, table, table);
    int rc = sql ? shadow_exec(db, sql) : -1;
    sqlite3_free(sql);
    sqlite3_free(s_set);
    sqlite3_free(s_cmp);
    sqlite3_free(s_cols);
    return rc;
}

/* The groups as rebuild_groups() makes them, the write lock held only to put
 * in what changed (and the search columns that then need filling). 0, or -1:
 * nothing written (do it the old way). Called outside any batch. */
int rebuild_groups_aside(library_t *lib, batch_t *b)
{
    sqlite3 *db = lib->db;
    double t0 = clock_fsec();
    shadow_drop(db);
    /* (on the H2 the temp store spills to the card, not RAM: SQLITE_TMPDIR,
     * and its cache stays small. 3 MB for a first scan was tried: with 50,000
     * songs the H2 was left under 400 KB of free memory and the writing back
     * took three times as long.) */
    int rc = shadow_exec(db, "PRAGMA temp.cache_size=-256; BEGIN;");
    rc = rc ? rc : shadow_exec(db,
        "CREATE TEMP TABLE tracks(id INTEGER PRIMARY KEY, path TEXT UNIQUE NOT NULL, title TEXT, artist TEXT,"
        " album_artist TEXT, album TEXT, genre TEXT, year INTEGER, composer TEXT, album_id INTEGER,"
        " artist_id INTEGER, sort TEXT, genre_id INTEGER, composer_id INTEGER, folder_id INTEGER);"
        "INSERT INTO temp.tracks SELECT id, path, title, artist, album_artist, album, genre, year, composer,"
        " album_id, artist_id, sort, genre_id, composer_id, folder_id FROM main.tracks;"
        "CREATE INDEX temp.tracks_album ON tracks(album_id);"
        "CREATE INDEX temp.tracks_genre ON tracks(genre_id);"
        "CREATE INDEX temp.tracks_composer ON tracks(composer_id);"
        "CREATE INDEX temp.tracks_folder ON tracks(folder_id);");
    for (size_t i = 0; !rc && i < sizeof SHADOWED / sizeof *SHADOWED; i++) rc = shadow_copy(db, SHADOWED[i]);
    if (!rc) rc = rebuild_groups(lib);         /* (on the copies: temp comes first; half made: not put in) */
    if (rc || shadow_exec(db, "COMMIT") != 0) {
        if (!sqlite3_get_autocommit(db)) sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
        shadow_drop(db);
        return -1;
    }
    /* what differs, found reading only (see shadow_apply) */
    rc = shadow_exec(db,
        "CREATE TEMP TABLE d_tracks AS SELECT t.id FROM temp.tracks AS t JOIN main.tracks AS m ON m.id=t.id WHERE"
        " m.album_id IS NOT t.album_id OR m.artist_id IS NOT t.artist_id OR m.sort IS NOT t.sort COLLATE BINARY"
        " OR m.genre_id IS NOT t.genre_id OR m.composer_id IS NOT t.composer_id OR m.folder_id IS NOT t.folder_id;"
        "CREATE TEMP TABLE dg_credits AS SELECT m.rowid AS r FROM main.credits AS m WHERE NOT EXISTS"
        " (SELECT 1 FROM temp.credits AS t WHERE t.artist_id=m.artist_id AND t.track_id=m.track_id);"
        "CREATE TEMP TABLE dn_credits AS SELECT artist_id, track_id FROM temp.credits"
        " EXCEPT SELECT artist_id, track_id FROM main.credits;");
    for (size_t i = 0; !rc && i < sizeof SHADOWED / sizeof *SHADOWED; i++)
        if (strcmp(SHADOWED[i], "credits")) rc = shadow_apply(db, SHADOWED[i], 0);
    if (rc) { shadow_drop(db); return -1; }
    double t1 = clock_fsec();
    batch_write(b);
    if (!b->open) { shadow_drop(db); return -1; }
    rc = shadow_exec(db,
        "UPDATE main.tracks AS m SET album_id=t.album_id, artist_id=t.artist_id, sort=t.sort, genre_id=t.genre_id,"
        " composer_id=t.composer_id, folder_id=t.folder_id FROM temp.tracks AS t WHERE t.id=m.id"
        " AND m.id IN (SELECT id FROM temp.d_tracks);"
        "DELETE FROM main.credits WHERE rowid IN (SELECT r FROM temp.dg_credits);"
        "INSERT OR IGNORE INTO main.credits(artist_id, track_id) SELECT artist_id, track_id FROM temp.dn_credits;");
    for (size_t i = 0; !rc && i < sizeof SHADOWED / sizeof *SHADOWED; i++)
        if (strcmp(SHADOWED[i], "credits")) rc = shadow_apply(db, SHADOWED[i], 1);
    if (rc) {                                  /* (nothing of it kept) */
        batch_undo(b);
        shadow_drop(db);
        return -1;
    }
    batch_end(b);
    double t2 = clock_fsec();
    shadow_drop(db);                           /* (temp only: no need of the lock) */
    sqlite3_exec(db, "PRAGMA temp.cache_size=-256", NULL, NULL, NULL);
    sqlite3_db_release_memory(db);             /* (the copies' pages) */
    /* changed tracks (their search cleared), new albums and artists: a hold
     * of its own (they turn up in Search a moment after the lists) */
    batch_write(b);
    index_search(lib, 1);
    batch_end(b);
    fprintf(stderr, "library: groups aside %.2f s, written in %.2f s\n", t1 - t0, t2 - t1);
    return 0;
}

/* ---------- the groups, only where songs changed ----------
 * After a scan that added, changed or removed a few songs (USB drive mode,
 * the network drive), rebuild_groups() went over all of them: on the H2,
 * 50,000 songs, about 2 minutes for one album. Instead: the albums and
 * artists those songs belonged to and now belong to (A, R), every song of
 * those albums and every song naming those artists (S: as artist, album
 * artist or guest), in path order, through the same grp_track(), writing
 * only A's and R's rows; then A's and R's counts, the genres, composers and
 * folders of the changed songs. As rebuild_groups() would leave it (test_scan
 * checks: a full rebuild after it changes nothing). Too many songs around
 * them (Various Artists, say) and the full rebuild, as before.
 *
 * The scan notes which songs it wrote (temp.g_c: their ids, removed ones too)
 * and, before removing any, what they belonged to (groups_note_old). */

#define GROUPS_INCR_AROUND 1500    /* songs gone over, at most (~1 ms each on the H2, the write lock held) */

void groups_incr_drop(sqlite3 *db)
{
    sqlite3_exec(db, "DROP TABLE IF EXISTS temp.g_c; DROP TABLE IF EXISTS temp.g_old; DROP TABLE IF EXISTS temp.g_cred;"
                     "DROP TABLE IF EXISTS temp.g_alb; DROP TABLE IF EXISTS temp.g_art; DROP TABLE IF EXISTS temp.g_s;"
                     "DROP TABLE IF EXISTS temp.g_newkey; DROP TABLE IF EXISTS temp.g_gen; DROP TABLE IF EXISTS temp.g_comp;"
                     "DROP TABLE IF EXISTS temp.g_fd; DROP TABLE IF EXISTS temp.g_fsum;", NULL, NULL, NULL);
}

/* The songs in temp.g_c (filled by the scan): what they belong to now,
 * before they're changed in the groups or removed. 0, or -1 */
int groups_note_old(sqlite3 *db)
{
    return shadow_exec(db,
        "CREATE TEMP TABLE g_old AS SELECT id AS track_id, album_id, artist_id, genre_id, composer_id, folder_id"
        " FROM main.tracks WHERE id IN (SELECT id FROM temp.g_c);"
        "CREATE TEMP TABLE g_cred AS SELECT DISTINCT artist_id FROM main.credits"
        " WHERE track_id IN (SELECT id FROM temp.g_c);");
}

static int load_idset(sqlite3 *db, const char *sql, idset_t *set)
{
    sqlite3_stmt *q = prep(db, sql);
    if (!q) return -1;
    int rc;
    while ((rc = grp_step(q)) == SQLITE_ROW) idset_add(set, sqlite3_column_int64(q, 0));
    sqlite3_finalize(q);
    return set->failed || rc != SQLITE_DONE ? -1 : 0;
}

/* Folders of the changed songs: theirs found or made, and each folder's count
 * (its songs and those below) moved by what left it and what came in. 0, or
 * -1 (rebuild_folders() then) */
static int folders_where_changed(sqlite3 *db, const char *root)
{
    sqlite3_stmt *q = prep(db, "SELECT id, path, folder_id FROM main.tracks WHERE id IN (SELECT id FROM temp.g_c)"
                               " ORDER BY path");
    folder_stmts_t f;
    int rc = folder_stmts_prep(db, &f) == 0 && q ? 0 : -1, st = SQLITE_DONE;
    while (!rc && (st = grp_step(q)) == SQLITE_ROW) {
        char dir[1024];
        dir_of((const char *)sqlite3_column_text(q, 1), dir, sizeof dir);
        int64_t fid = folder_under(db, f.up, f.get, dir, root);
        if (!fid) { rc = -1; break; }
        folder_put_track(&f, q, fid);
    }
    if (!rc && st != SQLITE_DONE) rc = -1;     /* (stopped: the songs past there keep the folder they had) */
    sqlite3_finalize(q);
    folder_stmts_free(&f);
    /* -1 for each song's old folder and those above, +1 for its new one's */
    return rc ? rc : shadow_exec(db,
        "CREATE TEMP TABLE g_fd(folder INTEGER, d INTEGER);"
        "INSERT INTO g_fd SELECT folder_id, -1 FROM temp.g_old WHERE folder_id IS NOT NULL;"
        "INSERT INTO g_fd SELECT folder_id, 1 FROM main.tracks WHERE id IN (SELECT id FROM temp.g_c)"
        " AND folder_id IS NOT NULL;"
        "CREATE TEMP TABLE g_fsum AS WITH RECURSIVE up(id, d) AS (SELECT folder, d FROM temp.g_fd"
        " UNION ALL SELECT f.parent, up.d FROM up JOIN main.folders f ON f.id=up.id WHERE f.parent<>0)"
        " SELECT id, SUM(d) AS d FROM up GROUP BY id;"
        "UPDATE main.folders SET ntracks=ntracks+(SELECT d FROM temp.g_fsum s WHERE s.id=folders.id)"
        " WHERE id IN (SELECT id FROM temp.g_fsum);"
        "DELETE FROM main.folders WHERE id IN (SELECT id FROM temp.g_fsum) AND ntracks<=0;");
}

/* 0: done; 1: not here (too many songs around them, folders' root moved:
 * nothing written, the full rebuild); -1: failed part way, a pass that
 * stopped before its end too (the caller rolls the batch back, and the full
 * rebuild follows). Holds the write lock (b). temp.g_c and g_old filled. */
int rebuild_groups_where_changed(library_t *lib, batch_t *b)
{
    sqlite3 *db = lib->db;
    double t0 = clock_fsec();
    char root[1024], had[1024] = "";
    folders_root(db, root, sizeof root);
    sqlite3_stmt *rq = prep(db, "SELECT path, (SELECT COUNT(*) FROM folders WHERE parent=0) FROM folders WHERE parent=0");
    int roots = 0;
    if (rq && sqlite3_step(rq) == SQLITE_ROW) {
        snprintf(had, sizeof had, "%s", (const char *)sqlite3_column_text(rq, 0) ? (const char *)sqlite3_column_text(rq, 0) : "");
        roots = sqlite3_column_int(rq, 1);
    }
    sqlite3_finalize(rq);
    if (roots != 1 || strcmp(root, had)) {
        fprintf(stderr, "library: groups: the music's top folder moved: all of them\n");
        return 1;
    }

    /* A and R: what the changed songs belonged to; then what they belong to
     * now (new names noted, made only once it's known this goes ahead) */
    if (shadow_exec(db,
            "CREATE TEMP TABLE g_alb(id INTEGER PRIMARY KEY); CREATE TEMP TABLE g_art(id INTEGER PRIMARY KEY);"
            "CREATE TEMP TABLE g_s(id INTEGER PRIMARY KEY); CREATE TEMP TABLE g_newkey(kind INTEGER, key TEXT, PRIMARY KEY(kind, key));"
            "INSERT OR IGNORE INTO g_alb SELECT album_id FROM temp.g_old WHERE album_id IS NOT NULL;"
            "INSERT OR IGNORE INTO g_art SELECT artist_id FROM temp.g_old WHERE artist_id IS NOT NULL;"
            "INSERT OR IGNORE INTO g_art SELECT artist_id FROM temp.g_cred;"
            "INSERT OR IGNORE INTO g_art SELECT artist_id FROM main.albums WHERE id IN (SELECT id FROM temp.g_alb)"
            " AND artist_id IS NOT NULL;"))
        return 1;
    sqlite3_stmt *nq = prep(db, "SELECT artist, album_artist, album, title FROM main.tracks WHERE id IN (SELECT id FROM temp.g_c)");
    sqlite3_stmt *fa = prep(db, "SELECT id FROM main.artists WHERE key=?");
    sqlite3_stmt *fb = prep(db, "SELECT id FROM main.albums WHERE key=?");
    sqlite3_stmt *ia = prep(db, "INSERT OR IGNORE INTO temp.g_art VALUES(?)");
    sqlite3_stmt *ib = prep(db, "INSERT OR IGNORE INTO temp.g_alb VALUES(?)");
    sqlite3_stmt *nk = prep(db, "INSERT OR IGNORE INTO temp.g_newkey VALUES(?, ?)");
    int rc = nq && fa && fb && ia && ib && nk ? 0 : 1, st = SQLITE_DONE;
    while (!rc && (st = grp_step(nq)) == SQLITE_ROW) {
        const char *artist = (const char *)sqlite3_column_text(nq, 0), *title = (const char *)sqlite3_column_text(nq, 3);
        tkeys_t k;
        track_keys(artist, (const char *)sqlite3_column_text(nq, 1), (const char *)sqlite3_column_text(nq, 2), &k);
        char names[KEY_CREDIT_MAX][KEY_CREDIT_LEN], ckey[KEY_CREDIT_MAX][600];
        int nn = key_credits(artist ? artist : "", title, names);
        const char *akeys[2 + KEY_CREDIT_MAX] = {k.akey, k.aakey};
        int na = 2;
        for (int i = 0; i < nn; i++) {
            key_artist(names[i], NULL, ckey[i], sizeof ckey[i]);
            if (*ckey[i]) akeys[na++] = ckey[i];
        }
        for (int i = 0; i <= na; i++) {
            int album = i == na;
            const char *key = album ? k.albkey : akeys[i];
            sqlite3_stmt *f = album ? fb : fa;
            sqlite3_reset(f);
            sqlite3_bind_text(f, 1, key, -1, SQLITE_TRANSIENT);
            sqlite3_stmt *ins = f == fb ? ib : ia;
            if (sqlite3_step(f) == SQLITE_ROW) {
                stmt_run_id(ins, sqlite3_column_int64(f, 0));
            } else {
                sqlite3_reset(nk);
                sqlite3_bind_int(nk, 1, album);
                sqlite3_bind_text(nk, 2, key, -1, SQLITE_TRANSIENT);
                sqlite3_step(nk);
            }
            sqlite3_reset(f);
        }
    }
    if (!rc && st != SQLITE_DONE) rc = 1;      /* (not every changed song's album and artists known) */
    sqlite3_finalize(nq);
    sqlite3_finalize(fa);
    sqlite3_finalize(fb);
    sqlite3_finalize(ia);
    sqlite3_finalize(ib);
    sqlite3_finalize(nk);
    /* S: the changed songs, every song of A's albums, every song naming one of R */
    rc = rc ? rc : shadow_exec(db,
        "INSERT OR IGNORE INTO g_s SELECT id FROM main.tracks WHERE id IN (SELECT id FROM temp.g_c);"
        "INSERT OR IGNORE INTO g_s SELECT id FROM main.tracks WHERE album_id IN (SELECT id FROM temp.g_alb);"
        "INSERT OR IGNORE INTO g_s SELECT id FROM main.tracks WHERE artist_id IN (SELECT id FROM temp.g_art);"
        "INSERT OR IGNORE INTO g_s SELECT t.id FROM main.albums a JOIN main.tracks t ON t.album_id=a.id"
        " WHERE a.artist_id IN (SELECT id FROM temp.g_art);"
        "INSERT OR IGNORE INTO g_s SELECT track_id FROM main.credits WHERE artist_id IN (SELECT id FROM temp.g_art);") ? 1 : 0;
    int64_t around = rc ? 0 : get_int_col(lib, "SELECT COUNT(*) FROM temp.g_s", 0);
    if (!rc && around > GROUPS_INCR_AROUND) {
        fprintf(stderr, "library: groups: %lld songs around those changed: all of them\n", (long long)around);
        rc = 1;
    }
    if (rc) return 1;

    /* from here on it writes */
    double t_found = clock_fsec();
    batch_write(b);
    if (!b->open) return 1;
    double t_locked = clock_fsec();
    idset_t A = {0}, R = {0};
    grp_t g;
    sqlite3_stmt *mk = prep(db, "SELECT kind, key FROM temp.g_newkey");
    rc = mk && grp_open(&g, db) == 0 ? 0 : -1;
    if (rc) { sqlite3_finalize(mk); return 1; }
    /* (compiled once: with a statement made and run for each new key, an
     * album of new artists compiled it a dozen times, the write lock held) */
    sqlite3_stmt *note[2] = {prep(db, "INSERT OR IGNORE INTO temp.g_art VALUES(?)"),
                             prep(db, "INSERT OR IGNORE INTO temp.g_alb VALUES(?)")};
    while ((st = grp_step(mk)) == SQLITE_ROW) {
        int album = sqlite3_column_int(mk, 0);
        int64_t id = upsert_key(album ? &g.u_alb : &g.u_art, (const char *)sqlite3_column_text(mk, 1));
        sqlite3_stmt *ins = note[album != 0];
        if (!ins) continue;
        stmt_run_id(ins, id);
        sqlite3_reset(ins);
    }
    sqlite3_finalize(note[0]);
    sqlite3_finalize(note[1]);
    sqlite3_finalize(mk);
    rc = st != SQLITE_DONE || load_idset(db, "SELECT id FROM temp.g_alb", &A) || load_idset(db, "SELECT id FROM temp.g_art", &R) ? -1 : 0;
    rc = rc ? rc : shadow_exec(db,
        "UPDATE main.albums SET year=0, dir=NULL, first_track=NULL WHERE id IN (SELECT id FROM temp.g_alb);"
        "UPDATE main.tracks SET sort=songkey(COALESCE(title,'')) WHERE id IN (SELECT id FROM temp.g_c)"
        " AND sort IS NOT songkey(COALESCE(title,''));"
        "DELETE FROM main.credits WHERE track_id IN (SELECT id FROM temp.g_c);"
        "UPDATE main.artists SET name=NULL WHERE id IN (SELECT id FROM temp.g_art);");
    sqlite3_stmt *q = rc ? NULL : prep(db, GRP_TRACKS_SQL("main.", " WHERE id IN (SELECT id FROM temp.g_s)"));
    if (!rc && !q) rc = -1;
    g.albums = &A;
    g.artists = &R;
    st = SQLITE_DONE;
    while (!rc && (st = grp_step(q)) == SQLITE_ROW) grp_track(&g, q);
    if (!rc && st != SQLITE_DONE) rc = -1;
    sqlite3_finalize(q);
    grp_close(&g);
    double t1 = clock_fsec();

    /* A's and R's counts; the empty ones gone (an album's covers with it) */
    rc = rc ? rc : shadow_exec(db, ALBUM_COUNT_SQL("main.", " WHERE id IN (SELECT id FROM temp.g_alb)") ";");
    sqlite3_stmt *gone = rc ? NULL : prep(db, "SELECT id FROM main.albums WHERE ntracks=0 AND id IN (SELECT id FROM temp.g_alb)");
    if (!rc && !gone) rc = -1;
    while (gone && (st = grp_step(gone)) == SQLITE_ROW) art_del(lib, sqlite3_column_int64(gone, 0));
    if (!rc && st != SQLITE_DONE) rc = -1;
    sqlite3_finalize(gone);
    rc = rc ? rc : shadow_exec(db,
        "DELETE FROM main.albums WHERE ntracks=0 AND id IN (SELECT id FROM temp.g_alb);"
        "UPDATE main.artists SET nalbums=(SELECT COUNT(*) FROM main.albums WHERE artist_id=artists.id),"
        " ncredit_albums=(SELECT COUNT(DISTINCT t.album_id) FROM main.credits c JOIN main.tracks t ON t.id=c.track_id"
        " WHERE c.artist_id=artists.id) WHERE id IN (SELECT id FROM temp.g_art);"
        "DELETE FROM main.artists WHERE id IN (SELECT id FROM temp.g_art) AND nalbums=0 AND ncredit_albums=0"
        " AND NOT EXISTS (SELECT 1 FROM main.tracks WHERE artist_id=artists.id);"
        /* genres and composers of the changed songs, old and new */
        NAMED_CHANGED_SQL("genres", "genre", "g_gen")
        NAMED_CHANGED_SQL("composers", "composer", "g_comp")
        /* search: what a changed name is found by (albums show their artist's) */
        "UPDATE main.artists SET search=NULL WHERE search IS NOT " SKEY_ARTIST ";"
        "UPDATE main.albums SET search=NULL WHERE artist_id IN (SELECT id FROM main.artists WHERE search IS NULL);");
    double t2 = clock_fsec();
    rc = rc ? rc : folders_where_changed(db, root);
    free(A.bits);
    free(R.bits);
    fprintf(stderr, "library: groups where songs changed: %lld songs, %s in %.2f s (found %.2f, lock waited %.2f,"
            " tracks %.2f, counts %.2f, folders %.2f: the lock held %.2f s so far)\n", (long long)around,
            rc ? "failed" : "done", clock_fsec() - t0, t_found - t0, t_locked - t_found, t1 - t_locked, t2 - t1, clock_fsec() - t2,
            clock_fsec() - t_locked);
    return rc ? -1 : 0;
}
