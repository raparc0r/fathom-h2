/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Browsing the library: each view's query and its list of ids (or only how
 * many), a row's two texts, a song's details, the names of things, the files
 * not read, the songs as the shuffle wants them, and a song's favourite mark
 * and resume place. Out of library.c, as it was there. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "library/library_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "core/hash.h"
#include "core/lang.h"

/* ---------- queries ---------- */

/* A view's SQL (?1 its parent, ?2 the album of LIB_CREDIT_TRACKS and
 * LIB_COMPOSER_TRACKS: list_ids); *cut: a smart playlist's
 * "a while" (bound as ?1; 0 none). NULL: no such view. */
const char *list_sql(lib_view_t view, int64_t parent, int64_t *cut)
{
    const char *sql = NULL;
    int64_t smart_cut = 0;
    switch (view) {
    case LIB_ALBUMS: sql = "SELECT id FROM albums ORDER BY sort, year"; break;
    case LIB_ALBUM_ARTISTS: sql = "SELECT id FROM artists WHERE nalbums>0 ORDER BY sort"; break;
    case LIB_ARTISTS: sql = "SELECT id FROM artists WHERE ncredit_albums>0 ORDER BY sort"; break;
    case LIB_CREDIT_ALBUMS:
        sql = "SELECT id FROM albums WHERE id IN (SELECT t.album_id FROM credits c JOIN tracks t ON t.id=c.track_id"
              " WHERE c.artist_id=?1) ORDER BY year, sort";
        break;
    case LIB_CREDIT_TRACKS:   /* library_list_credit_tracks() */
        sql = "SELECT t.id FROM tracks t JOIN credits c ON c.track_id=t.id WHERE c.artist_id=?1 AND t.album_id=?2"
              " ORDER BY t.disc, t.track, t.path";
        break;
    case LIB_ARTIST_ALBUMS: sql = "SELECT id FROM albums WHERE artist_id=?1 ORDER BY year, sort"; break;
    case LIB_ALBUM_TRACKS: sql = "SELECT id FROM tracks WHERE album_id=?1 ORDER BY disc, track, path"; break;
    case LIB_SONGS: sql = "SELECT id FROM tracks ORDER BY sort, title COLLATE NOCASE"; break;
    case LIB_PLAYLISTS: sql = "SELECT id FROM playlists ORDER BY sort"; break;
    case LIB_PLAYLIST_TRACKS: sql = "SELECT track_id FROM playlist_items WHERE playlist_id=?1 ORDER BY pos"; break;
    case LIB_FAVOURITES: sql = "SELECT id FROM tracks WHERE favourite=1 ORDER BY sort, title COLLATE NOCASE"; break;
    case LIB_RECENT_PLAYED: sql = "SELECT id FROM tracks WHERE last_played>0 ORDER BY last_played DESC LIMIT 200"; break;
    case LIB_MOST_PLAYED:
        sql = "SELECT id FROM tracks WHERE play_count>0 ORDER BY play_count DESC, last_played DESC LIMIT 200";
        break;
    case LIB_RECENT_ADDED:
        sql = "SELECT album_id FROM tracks WHERE album_id IS NOT NULL GROUP BY album_id ORDER BY MAX(mtime) DESC LIMIT 100";
        break;
    case LIB_GENRES: sql = "SELECT id FROM genres ORDER BY sort"; break;
    case LIB_GENRE_ALBUMS:
        sql = "SELECT id FROM albums WHERE id IN (SELECT album_id FROM tracks WHERE genre_id=?1) ORDER BY sort, year";
        break;
    case LIB_COMPOSERS: sql = "SELECT id FROM composers ORDER BY sort"; break;
    case LIB_COMPOSER_ALBUMS:
        sql = "SELECT id FROM albums WHERE id IN (SELECT album_id FROM tracks WHERE composer_id=?1) ORDER BY year, sort";
        break;
    case LIB_COMPOSER_TRACKS:   /* library_list_composer_tracks() */
        sql = "SELECT id FROM tracks WHERE composer_id=?1 AND album_id=?2 ORDER BY disc, track, path";
        break;
    case LIB_YEARS: sql = "SELECT DISTINCT year FROM albums WHERE year>0 ORDER BY year DESC"; break;
    case LIB_YEAR_ALBUMS: sql = "SELECT id FROM albums WHERE year=?1 ORDER BY sort"; break;
    case LIB_SMART: {   /* ?1: the time before which counts as "a while" */
        int64_t now = (int64_t)time(NULL);
        switch ((int)parent) {
        case LIB_SMART_NEVER:
            /* (the albums in their order, each one's unplayed songs from tracks_unplayed:
             * both read from indexes, in order, nothing sorted. CROSS JOIN keeps the
             * albums outside; the other way round sorted every song: 2.5 s for 50,000) */
            sql = "SELECT t.id FROM albums a CROSS JOIN tracks t ON t.album_id=a.id"
                  " WHERE t.play_count=0 AND t.skip_count=0 ORDER BY a.sort, a.year, a.id, t.disc, t.track";
            break;
        case LIB_SMART_REPEAT:
            smart_cut = now - 30 * 86400;
            /* (the songs still there looked up only for those played twice or more: looked
             * up for every play of the month, 685 of them, it took 0.46-0.72 s of opening
             * Playlists on the H2 with 50,000 songs, 2026-12-06; MATERIALIZED, or SQLite
             * moves the lookup back in among the plays) */
            sql = "WITH r AS MATERIALIZED (SELECT track_id, COUNT(*) AS n, MAX(at) AS last FROM plays WHERE at>?1"
                  " GROUP BY track_id HAVING n>=2)"
                  " SELECT track_id FROM r WHERE track_id IN (SELECT id FROM tracks) ORDER BY n DESC, last DESC LIMIT 50";
            break;
        case LIB_SMART_NOT_HEARD:
            smart_cut = now - 90 * 86400;
            sql = "SELECT id FROM tracks WHERE play_count>0 AND last_played<?1 ORDER BY last_played LIMIT 200";
            break;
        case LIB_SMART_FORGOTTEN:
            smart_cut = now - 60 * 86400;
            sql = "SELECT id FROM tracks WHERE favourite=1 AND last_played<?1 ORDER BY last_played LIMIT 100";
            break;
        case LIB_SMART_SKIPPED:
            sql = "SELECT id FROM tracks WHERE skip_count>=2 ORDER BY skip_count DESC, sort LIMIT 100";
            break;
        default:
            return NULL;
        }
        break;
    }
    case LIB_FAV_ALBUMS:
        sql = "SELECT a.id FROM favs f JOIN albums a ON a.key=f.key WHERE f.kind=1 ORDER BY a.sort, a.year";
        break;
    case LIB_FAV_ARTISTS:
        sql = "SELECT a.id FROM favs f JOIN artists a ON a.key=f.key WHERE f.kind=2 ORDER BY a.sort";
        break;
    case LIB_FAV_PLAYLISTS:
        sql = "SELECT p.id FROM favs f JOIN playlists p ON p.path=f.key WHERE f.kind=3 ORDER BY p.sort";
        break;
    case LIB_FOLDER:   /* the subfolders (as -id), then the songs; 0: the top folder's */
        sql = "SELECT x FROM (SELECT -id AS x, 0 AS k, sort AS o FROM folders WHERE parent=?1"
              " UNION ALL SELECT id, 1, path FROM tracks WHERE folder_id=?1) ORDER BY k, o";
        break;
    }
    (void)parent;
    *cut = smart_cut;
    return sql;
}

/* A list read to its end (rc SQLITE_DONE): how many; else none (-1), not
 * the part read before a read error or want of memory: Shuffle all played
 * part of the library, a playlist was saved short. */
static int list_ended(lib_list_t *out, int rc, const char *what)
{
    if (rc == SQLITE_DONE) return out->n;
    fprintf(stderr, "library: %s not read to its end (%s): none\n", what, sqlite3_errstr(rc));
    lib_view_t v = out->view;
    library_list_free(out);
    out->view = v;
    return -1;
}

/* library_list, with the album LIB_CREDIT_TRACKS and LIB_COMPOSER_TRACKS
 * list the songs of (?2). (A variable of the file's once, set around the
 * call: two threads listing at once, each on its own connection, could have
 * one list the other's album.) */
/* Songs and Never played, the lists as long as the library, read in one
 * step: each id handed to list_put() as the query reaches it, in the list's
 * order, and no row coming out (on the H2, a step costs about 5 us a row
 * besides the row itself: a quarter of a second for 50,000 songs). The order
 * is the index's, so it's right only if SQLite sorts nothing (the plan check,
 * library_check_plans, and a count of sorts afterwards: one there, and the
 * list is read again a row a step). NULL: the view has none. */
const char *list_sql_one(lib_view_t view, int64_t parent)
{
    if (view == LIB_SONGS) return "SELECT 1 FROM tracks WHERE list_put(id)=0 ORDER BY sort, title COLLATE NOCASE";
    if (view == LIB_SMART && parent == LIB_SMART_NEVER)
        /* (list_put only for the rows the list has, whatever order SQLite tries the terms in) */
        return "SELECT 1 FROM albums a CROSS JOIN tracks t ON t.album_id=a.id"
               " WHERE t.play_count=0 AND t.skip_count=0"
               " AND CASE WHEN t.play_count=0 AND t.skip_count=0 THEN list_put(t.id)=0 ELSE 0 END"
               " ORDER BY a.sort, a.year, a.id, t.disc, t.track";
    return NULL;
}

typedef struct { lib_list_t *out; int cap, nomem; } list_run_t;

/* SQL list_put(id): the id onto the list being read; 1 (so no row comes out) */
static void sql_list_put(sqlite3_context *ctx, int argc, sqlite3_value **argv)
{
    (void)argc;
    list_run_t *r = *(list_run_t **)sqlite3_user_data(ctx);
    if (!r) { sqlite3_result_error(ctx, "no list", -1); return; }
    int64_t *ni = vec_room(r->out->ids, r->out->n, &r->cap, 256, sizeof *ni);
    if (!ni) { r->nomem = 1; sqlite3_result_error_nomem(ctx); return; }
    r->out->ids = ni;
    r->out->ids[r->out->n++] = sqlite3_value_int64(argv[0]);
    sqlite3_result_int(ctx, 1);
}

void browse_register(library_t *lib)
{
    sqlite3_create_function(lib->db, "list_put", 1, SQLITE_UTF8, &lib->list_run, sql_list_put, NULL, NULL);
}

static int g_list_one = 1, g_lists_one;
int library_test_list_one(int on)
{
    g_list_one = on;
    return __atomic_load_n(&g_lists_one, __ATOMIC_RELAXED);
}

/* list_ids in one step (list_sql_one): 1 read, 0 not (nothing kept: read it a row a step) */
static int list_one(library_t *lib, lib_view_t view, int64_t parent, lib_list_t *out)
{
    const char *sql = g_list_one ? list_sql_one(view, parent) : NULL;
    sqlite3_stmt *s = sql ? prep(lib->db, sql) : NULL;
    if (!s) return 0;
    if (view == LIB_SMART) {
        int64_t cut;
        (void)list_sql(view, parent, &cut);
        if (cut) sqlite3_bind_int64(s, 1, cut);
    }
    list_run_t r = {.out = out};
    lib->list_run = &r;
    int rc = sqlite3_step(s);
    lib->list_run = NULL;
    int sorted = sqlite3_stmt_status(s, SQLITE_STMTSTATUS_SORT, 0) > 0;
    sqlite3_finalize(s);
    if (rc == SQLITE_DONE && !sorted && !r.nomem) {
        __atomic_fetch_add(&g_lists_one, 1, __ATOMIC_RELAXED);
        return 1;
    }
    if (sorted) fprintf(stderr, "library: %s sorted in one step: read again a row a step\n", view == LIB_SONGS ? "Songs" : "a list");
    free(out->ids);
    out->ids = NULL;
    out->n = 0;
    return 0;
}

static int list_ids(library_t *lib, lib_view_t view, int64_t parent, int64_t album, lib_list_t *out)
{
    int64_t smart_cut = 0;
    const char *sql = list_sql(view, parent, &smart_cut);
    if (!sql) {
        memset(out, 0, sizeof *out);
        return -1;
    }
    if (view == LIB_FOLDER && parent == 0)     /* (0: the top folder's) */
        parent = db_int(lib->db, "SELECT id FROM folders WHERE parent=0 ORDER BY length(path) LIMIT 1", 0, 0);
    memset(out, 0, sizeof *out);
    out->view = view;
    if (list_one(lib, view, parent, out)) return out->n;
    sqlite3_stmt *s = prep(lib->db, sql);
    if (!s) return -1;
    if (view == LIB_ARTIST_ALBUMS || view == LIB_ALBUM_TRACKS || view == LIB_PLAYLIST_TRACKS ||
        view == LIB_CREDIT_ALBUMS || view == LIB_CREDIT_TRACKS || view == LIB_GENRE_ALBUMS ||
        view == LIB_COMPOSER_ALBUMS || view == LIB_COMPOSER_TRACKS || view == LIB_YEAR_ALBUMS || view == LIB_FOLDER)
        sqlite3_bind_int64(s, 1, parent);
    if (view == LIB_CREDIT_TRACKS || view == LIB_COMPOSER_TRACKS) sqlite3_bind_int64(s, 2, album);
    if (view == LIB_SMART && smart_cut) sqlite3_bind_int64(s, 1, smart_cut);
    int cap = 0, rc;
    while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
        int64_t *ni = vec_room(out->ids, out->n, &cap, 256, sizeof *ni);
        if (!ni) { rc = SQLITE_NOMEM; break; }
        out->ids = ni;
        out->ids[out->n++] = sqlite3_column_int64(s, 0);
    }
    sqlite3_finalize(s);
    return list_ended(out, rc, "a list");
}

const char *library_smart_name(int which)
{
    /* (N_: listed for translators by tools/lang/strings.py; the UI translates the name it's given) */
    static const char *const N[LIB_SMART_N] = {"", N_("Never played"), N_("On repeat"), N_("Not heard in a while"),
                                               N_("Forgotten favourites"), N_("Often skipped")};
    return which > 0 && which < LIB_SMART_N ? N[which] : "";
}

int library_list(library_t *lib, lib_view_t view, int64_t parent, lib_list_t *out)
{
    return list_ids(lib, view, parent, 0, out);
}

/* A view of one album's songs (LIB_CREDIT_TRACKS, LIB_COMPOSER_TRACKS): parent's, on album_id */
static int list_on_album(library_t *lib, lib_view_t view, int64_t parent, int64_t album_id, lib_list_t *out)
{
    return list_ids(lib, view, parent, album_id, out);
}

int library_list_credit_tracks(library_t *lib, int64_t artist_id, int64_t album_id, lib_list_t *out)
{
    return list_on_album(lib, LIB_CREDIT_TRACKS, artist_id, album_id, out);
}

int library_artist_tracks(library_t *lib, int64_t artist_id, int credited, lib_list_t *out)
{
    memset(out, 0, sizeof *out);
    lib_list_t albums;
    if (library_list(lib, credited ? LIB_CREDIT_ALBUMS : LIB_ARTIST_ALBUMS, artist_id, &albums) < 0) return -1;
    int rc = SQLITE_DONE;
    for (int i = 0; rc == SQLITE_DONE && i < albums.n; i++) {
        lib_list_t t;
        int n = credited ? library_list_credit_tracks(lib, artist_id, albums.ids[i], &t)
                         : library_list(lib, LIB_ALBUM_TRACKS, albums.ids[i], &t);
        if (n < 0) rc = SQLITE_ERROR;
        else if (n > 0) {
            int64_t *ni = realloc(out->ids, (size_t)(out->n + t.n) * sizeof *ni);
            if (ni) {
                out->ids = ni;
                memcpy(out->ids + out->n, t.ids, (size_t)t.n * sizeof *ni);
                out->n += t.n;
            } else rc = SQLITE_NOMEM;
        }
        library_list_free(&t);
    }
    library_list_free(&albums);
    out->view = credited ? LIB_CREDIT_TRACKS : LIB_ALBUM_TRACKS;
    return list_ended(out, rc, "an artist's songs");
}

/* What a statement gives, bound and run again for each `ids` (?1), after
 * what out has: SQLITE_DONE, or what stopped it (no statement: SQLITE_ERROR) */
static int append_each(sqlite3_stmt *s, const int64_t *ids, int n, int64_t two, lib_list_t *out, int *cap)
{
    int rc = s ? SQLITE_DONE : SQLITE_ERROR;
    for (int i = 0; rc == SQLITE_DONE && i < n; i++) {
        sqlite3_reset(s);
        sqlite3_bind_int64(s, 1, ids[i]);
        if (two) sqlite3_bind_int64(s, 2, two);
        while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
            int64_t *ni = vec_room(out->ids, out->n, &cap[0], 256, sizeof *ni);
            if (!ni) return SQLITE_NOMEM;
            out->ids = ni;
            out->ids[out->n++] = sqlite3_column_int64(s, 0);
        }
    }
    return rc;
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

/* Each id once, the first time it comes, in the order they came. */
static void keep_first(lib_list_t *l)
{
    if (l->n < 2) return;
    int64_t *sorted = malloc((size_t)l->n * sizeof *sorted);
    unsigned char *seen = calloc((size_t)l->n, 1);
    if (!sorted || !seen) { free(sorted); free(seen); return; }
    memcpy(sorted, l->ids, (size_t)l->n * sizeof *sorted);
    qsort(sorted, (size_t)l->n, sizeof *sorted, cmp_i64);
    int w = 0;
    for (int i = 0; i < l->n; i++) {
        int lo = 0, hi = l->n;                   /* the first of its kind in sorted */
        while (lo < hi) { int m = (lo + hi) / 2; if (sorted[m] < l->ids[i]) lo = m + 1; else hi = m; }
        if (seen[lo]) continue;
        seen[lo] = 1;
        l->ids[w++] = l->ids[i];
    }
    l->n = w;
    free(sorted);
    free(seen);
}

/* Every song of one kind of favourite: the songs as Favourites > Songs lists
 * them; the albums', the artists' (album by album) and the playlists' in their
 * lists' order; each song once. */
static int fav_tracks(library_t *lib, lib_view_t view, lib_list_t *out)
{
    lib_list_t favs;
    if (library_list(lib, view, 0, &favs) < 0) return -1;
    if (view == LIB_FAVOURITES) {
        *out = favs;
        out->view = LIB_ALBUM_TRACKS;
        return out->n;
    }
    int cap = 0, rc = SQLITE_DONE;
    for (int i = 0; rc == SQLITE_DONE && i < favs.n; i++) {
        lib_list_t t = {0};
        int r = view == LIB_FAV_ALBUMS ? library_list(lib, LIB_ALBUM_TRACKS, favs.ids[i], &t)
              : view == LIB_FAV_ARTISTS ? library_artist_tracks(lib, favs.ids[i], 1, &t)
                                        : library_list(lib, LIB_PLAYLIST_TRACKS, favs.ids[i], &t);
        if (r < 0) rc = SQLITE_ERROR;
        for (int j = 0; r > 0 && j < t.n; j++) {
            int64_t *ni = vec_room(out->ids, out->n, &cap, 256, sizeof *ni);
            if (!ni) { rc = SQLITE_NOMEM; break; }
            out->ids = ni;
            out->ids[out->n++] = t.ids[j];
        }
        library_list_free(&t);
    }
    library_list_free(&favs);
    keep_first(out);
    return list_ended(out, rc, "favourites' songs");
}

int library_group_tracks(library_t *lib, lib_view_t view, int64_t id, lib_list_t *out)
{
    memset(out, 0, sizeof *out);
    out->view = LIB_ALBUM_TRACKS;
    int cap = 0;
    if (view == LIB_FAVOURITES || view == LIB_FAV_ALBUMS || view == LIB_FAV_ARTISTS || view == LIB_FAV_PLAYLISTS)
        return fav_tracks(lib, view, out);
    if (view == LIB_FOLDER) {
        /* the folder and those in it, in their paths' order; each one's songs by path, as it lists them */
        if (id == 0) id = db_int(lib->db, "SELECT id FROM folders WHERE parent=0 ORDER BY length(path) LIMIT 1", 0, 0);
        sqlite3_stmt *f = prep(lib->db, "WITH RECURSIVE f(id) AS (SELECT ?1 UNION SELECT d.id FROM folders d JOIN f ON d.parent=f.id)"
                                        " SELECT f.id FROM f JOIN folders d ON d.id=f.id ORDER BY d.path");
        lib_list_t dirs = {0};
        int dcap = 0;
        int rc = append_each(f, &id, 1, 0, &dirs, &dcap);
        sqlite3_finalize(f);
        sqlite3_stmt *t = rc == SQLITE_DONE ? prep(lib->db, "SELECT id FROM tracks WHERE folder_id=?1 ORDER BY path") : NULL;
        if (rc == SQLITE_DONE) rc = append_each(t, dirs.ids, dirs.n, 0, out, &cap);
        sqlite3_finalize(t);
        library_list_free(&dirs);
        return list_ended(out, rc, "a folder's songs");
    }
    /* a genre's, a composer's, a year's: album by album, as their lists have the albums */
    lib_view_t of = view == LIB_GENRES ? LIB_GENRE_ALBUMS : view == LIB_COMPOSERS ? LIB_COMPOSER_ALBUMS : LIB_YEAR_ALBUMS;
    if (view != LIB_GENRES && view != LIB_COMPOSERS && view != LIB_YEARS) return -1;
    lib_list_t albums;
    if (library_list(lib, of, id, &albums) < 0) return -1;
    sqlite3_stmt *t = prep(lib->db, view == LIB_GENRES ? "SELECT id FROM tracks WHERE album_id=?1 AND genre_id=?2 ORDER BY disc, track, path"
                                    : view == LIB_COMPOSERS ? "SELECT id FROM tracks WHERE album_id=?1 AND composer_id=?2 ORDER BY disc, track, path"
                                                            : "SELECT id FROM tracks WHERE album_id=?1 ORDER BY disc, track, path");
    int rc = append_each(t, albums.ids, albums.n, view == LIB_YEARS ? 0 : id, out, &cap);
    sqlite3_finalize(t);
    library_list_free(&albums);
    return list_ended(out, rc, "a group's songs");
}

int library_needs_tags(library_t *lib)
{
    return get_int_col(lib, NEEDS_TAGS_SQL, 0) > 0;
}

int library_count(library_t *lib, lib_view_t view, int64_t parent)
{
    /* as many as library_list(view, parent) gives, without listing them */
    if (view == LIB_SMART && parent == LIB_SMART_NEVER)
        return (int)get_int_col(lib, NEVER_PLAYED_COUNT_SQL, 0);
    int64_t cut = 0;
    const char *sql = list_sql(view, parent, &cut);
    if (!sql) return -1;
    if (view == LIB_FOLDER && parent == 0)     /* (0: the top folder's, as library_list) */
        parent = db_int(lib->db, "SELECT id FROM folders WHERE parent=0 ORDER BY length(path) LIMIT 1", 0, 0);
    char *q = sqlite3_mprintf("SELECT COUNT(*) FROM (%s)", sql);
    sqlite3_stmt *s = q ? prep(lib->db, q) : NULL;
    sqlite3_free(q);
    if (!s) return -1;
    if (view == LIB_SMART) {
        if (cut) sqlite3_bind_int64(s, 1, cut);
    } else {
        sqlite3_bind_int64(s, 1, parent);      /* (a view with no parent has no ?1: nothing bound) */
        sqlite3_bind_int64(s, 2, 0);           /* (an album's songs: of no album here) */
    }
    int n = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int(s, 0) : -1;
    sqlite3_finalize(s);
    return n;
}

int library_smart_count(library_t *lib, int which) { return library_count(lib, LIB_SMART, which); }

int library_scripts(library_t *lib, lib_scripts_t *s)
{
    memset(s, 0, sizeof *s);
    if (!lib) return -1;
    sqlite3_stmt *st = prep(lib->db, "SELECT title, artist, album, album_artist FROM tracks");
    if (!st) return -1;
    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        const char *artist = (const char *)sqlite3_column_text(st, 1), *aa = (const char *)sqlite3_column_text(st, 3);
        char both[512];
        /* (the artist and the album's artist as one name: either may be the one in another writing) */
        snprintf(both, sizeof both, "%s %s", artist ? artist : "", aa && (!artist || strcmp(aa, artist)) ? aa : "");
        scripts_add(s, (const char *)sqlite3_column_text(st, 0), both, (const char *)sqlite3_column_text(st, 2));
    }
    sqlite3_finalize(st);
    /* a pass that stopped before its end is not the library's count */
    if (rc != SQLITE_DONE) { memset(s, 0, sizeof *s); return -1; }
    return 0;
}

int library_empty(library_t *lib)
{
    return get_int_col(lib, NO_SONGS_SQL, 1) != 0;
}

int library_needs_art(library_t *lib)
{
    /* (art=0: never looked at, a scan's cover pass cut short by a stop or a restart) */
    return get_int_col(lib, "SELECT EXISTS(SELECT 1 FROM albums WHERE art=0 OR (art=2 AND COALESCE(art_sig, 0)=0))", 0) > 0;
}

int library_list_composer_tracks(library_t *lib, int64_t composer_id, int64_t album_id, lib_list_t *out)
{
    return list_on_album(lib, LIB_COMPOSER_TRACKS, composer_id, album_id, out);
}

void library_artist_counts(library_t *lib, int64_t artist_id, int *nalbums, int *ncredit_albums)
{
    *nalbums = *ncredit_albums = 0;
    sqlite3_stmt *s = lib->artist_counts;
    sqlite3_reset(s);
    sqlite3_bind_int64(s, 1, artist_id);
    if (sqlite3_step(s) == SQLITE_ROW) {
        *nalbums = sqlite3_column_int(s, 0);
        *ncredit_albums = sqlite3_column_int(s, 1);
    }
    sqlite3_reset(s);   /* (not left on its row: see library_row) */
}

/* The music files a scan couldn't read: damaged ones, and those set aside
 * because the player stopped while reading them */
int library_unread_count(library_t *lib)
{
    return lib ? (int)get_int_col(lib, "SELECT COUNT(*) FROM cues WHERE kind=3", 0) : 0;
}

int library_unread(library_t *lib, int i, char *path, size_t cap)
{
    sqlite3_stmt *q = lib && i >= 0 ? lib->unread_at : NULL;
    int r = -1;
    if (!q) return -1;
    sqlite3_reset(q);
    sqlite3_bind_int(q, 1, i);
    if (sqlite3_step(q) == SQLITE_ROW && sqlite3_column_text(q, 0)) {
        snprintf(path, cap, "%s", (const char *)sqlite3_column_text(q, 0));
        r = 0;
    }
    sqlite3_reset(q);   /* (not left on its row: see library_row) */
    return r;
}

void library_list_free(lib_list_t *l)
{
    free(l->ids);
    memset(l, 0, sizeof *l);
}

int library_row(library_t *lib, lib_view_t view, int64_t id,
                char *main, size_t main_cap, char *meta, size_t meta_cap)
{
    return library_row_split(lib, view, id, main, main_cap, meta, meta_cap, NULL);
}

int library_row_split(library_t *lib, lib_view_t view, int64_t id,
                      char *main, size_t main_cap, char *meta, size_t meta_cap, size_t *title_len)
{
    if (title_len) *title_len = 0;
    if (view == LIB_FOLDER && id >= 0) view = LIB_SONGS;      /* a song in a folder */
    sqlite3_stmt *s = view == LIB_ALBUM_ARTISTS ? lib->row_artist
                    : (view == LIB_ARTISTS || view == LIB_FAV_ARTISTS) ? lib->row_credited
                    : view == LIB_GENRES ? lib->row_genre
                    : view == LIB_COMPOSERS ? lib->row_composer
                    : view == LIB_YEARS ? lib->row_year
                    : view == LIB_FOLDER ? lib->row_folder
                    : (view == LIB_ALBUM_TRACKS || view == LIB_SONGS || view == LIB_CREDIT_TRACKS ||
                       view == LIB_COMPOSER_TRACKS) ? lib->row_track
                    : (view == LIB_PLAYLISTS || view == LIB_FAV_PLAYLISTS) ? lib->row_playlist
                    : view == LIB_MOST_PLAYED ? lib->row_plays
                    : (view == LIB_PLAYLIST_TRACKS || view == LIB_FAVOURITES || view == LIB_RECENT_PLAYED ||
                       view == LIB_SMART) ? lib->row_pl_track
                    : lib->row_album;   /* albums, artist albums, recently added */
    sqlite3_reset(s);
    sqlite3_bind_int64(s, 1, view == LIB_FOLDER ? -id : id);
    main[0] = meta[0] = '\0';
    if (sqlite3_step(s) != SQLITE_ROW) { sqlite3_reset(s); return -1; }
    copy_col(s, 0, main, main_cap);
    int v = sqlite3_column_int(s, 1);
    int track_list = view == LIB_ALBUM_TRACKS || view == LIB_SONGS || view == LIB_PLAYLIST_TRACKS || view == LIB_CREDIT_TRACKS ||
                     view == LIB_FAVOURITES || view == LIB_RECENT_PLAYED || view == LIB_MOST_PLAYED ||
                     view == LIB_COMPOSER_TRACKS || view == LIB_SMART;
    if (view == LIB_ARTISTS || view == LIB_ALBUM_ARTISTS || view == LIB_PLAYLISTS || view == LIB_GENRES ||
        view == LIB_COMPOSERS || view == LIB_YEARS || view == LIB_FOLDER || view == LIB_FAV_ARTISTS ||
        view == LIB_FAV_PLAYLISTS)
        snprintf(meta, meta_cap, "%d", v);                                                   /* a count (a folder's: its songs) */
    else if (view == LIB_MOST_PLAYED) {                                                     /* (the UI's words) */
        char n[16];
        snprintf(n, sizeof n, "%d", v);
        tr_fill(meta, meta_cap, v == 1 ? "1 play" : "%s plays", n, NULL);
    }
    else if (track_list) snprintf(meta, meta_cap, "%d:%02d", v / 60000, (v / 1000) % 60);   /* length */
    else if (library_row_shows_artist(view) && !lib->no_album_artists && sqlite3_column_text(s, 2) &&
             *sqlite3_column_text(s, 2))
        copy_col(s, 2, meta, meta_cap);                                                      /* album artist */
    else if (v > 0) snprintf(meta, meta_cap, "%d", v);                                       /* album year */
    if (view == LIB_PLAYLIST_TRACKS || view == LIB_FAVOURITES || view == LIB_RECENT_PLAYED ||
        view == LIB_MOST_PLAYED || view == LIB_SMART) {   /* a mix of artists: "Title · Artist" */
        const unsigned char *a = sqlite3_column_text(s, 2);
        size_t l = strlen(main);
        if (a && *a && l + 4 < main_cap) {
            snprintf(main + l, main_cap - l, " \xC2\xB7 %s", (const char *)a);
            if (title_len) *title_len = l;
        }
    }
    /* Done with the row: reset now. A kept statement left on its row keeps
     * its read transaction open, which in WAL pins this connection to that
     * snapshot: another connection's commits (a scan, levelling) went unseen,
     * and this one's own writes failed with SQLITE_BUSY_SNAPSHOT (favourites,
     * play counts, playlists lost without a word). */
    sqlite3_reset(s);
    return 0;
}

void library_set_album_artists(library_t *lib, int on)
{
    if (lib) lib->no_album_artists = !on;
}

int64_t library_track_album(library_t *lib, int64_t track_id)
{
    sqlite3_stmt *s = lib->track_album;
    sqlite3_reset(s);
    sqlite3_bind_int64(s, 1, track_id);
    int64_t a = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
    sqlite3_reset(s);
    return a;
}

int library_track(library_t *lib, int64_t id, lib_track_t *t)
{
    sqlite3_stmt *s = lib->track_full;
    sqlite3_reset(s);
    sqlite3_bind_int64(s, 1, id);
    memset(t, 0, sizeof *t);
    if (sqlite3_step(s) != SQLITE_ROW) return -1;
    t->id = id;
    copy_col(s, 0, t->path, sizeof t->path);
    copy_col(s, 1, t->title, sizeof t->title);
    copy_col(s, 2, t->artist, sizeof t->artist);
    copy_col(s, 3, t->album, sizeof t->album);
    t->album_id = sqlite3_column_int64(s, 4);
    t->artist_id = sqlite3_column_int64(s, 5);
    t->disc = sqlite3_column_int(s, 6);
    t->track = sqlite3_column_int(s, 7);
    t->year = sqlite3_column_int(s, 8);
    copy_col(s, 9, t->codec, sizeof t->codec);
    t->sample_rate = (uint32_t)sqlite3_column_int(s, 10);
    t->bits = (uint8_t)sqlite3_column_int(s, 11);
    t->channels = (uint8_t)sqlite3_column_int(s, 12);
    t->duration_ms = (uint32_t)sqlite3_column_int64(s, 13);
    sqlite3_reset(s);   /* (see library_row) */
    return 0;
}

int library_track_more(library_t *lib, int64_t id, lib_track_more_t *out)
{
    memset(out, 0, sizeof *out);
    /* (made each time: once per song played) */
    sqlite3_stmt *s = prep(lib->db, "SELECT t.size,"
                                    " (SELECT name FROM artists WHERE id=(SELECT artist_id FROM albums WHERE id=t.album_id)),"
                                    " (SELECT name FROM genres WHERE id=t.genre_id),"
                                    " (SELECT name FROM composers WHERE id=t.composer_id)"
                                    " FROM tracks t WHERE t.id=?1");
    if (!s) return -1;
    sqlite3_bind_int64(s, 1, id);
    int ok = sqlite3_step(s) == SQLITE_ROW;
    if (ok) {
        out->size = sqlite3_column_int64(s, 0);
        copy_col(s, 1, out->album_artist, sizeof out->album_artist);
        copy_col(s, 2, out->genre, sizeof out->genre);
        copy_col(s, 3, out->composer, sizeof out->composer);
    }
    sqlite3_finalize(s);
    return ok ? 0 : -1;
}

static int name_query(sqlite3_stmt *s, int64_t id, char *out, size_t cap);

int library_genre_name(library_t *lib, int64_t id, char *out, size_t cap) { return name_query(lib->genre_name, id, out, cap); }
int library_composer_name(library_t *lib, int64_t id, char *out, size_t cap) { return name_query(lib->composer_name, id, out, cap); }

int library_folder_name(library_t *lib, int64_t id, char *out, size_t cap)
{
    if (id == 0) { snprintf(out, cap, "Folders"); return 0; }
    return name_query(lib->folder_name, id, out, cap);
}

static int name_query(sqlite3_stmt *s, int64_t id, char *out, size_t cap)
{
    sqlite3_reset(s);
    sqlite3_bind_int64(s, 1, id);
    out[0] = '\0';
    int ok = sqlite3_step(s) == SQLITE_ROW;
    if (ok) copy_col(s, 0, out, cap);
    sqlite3_reset(s);   /* (a statement left on its row keeps a read open: see library_row) */
    return ok ? 0 : -1;
}

int library_album_name(library_t *lib, int64_t id, char *out, size_t cap) { return name_query(lib->album_name, id, out, cap); }
int library_artist_name(library_t *lib, int64_t id, char *out, size_t cap) { return name_query(lib->artist_name, id, out, cap); }
int library_playlist_name(library_t *lib, int64_t id, char *out, size_t cap) { return name_query(lib->playlist_name, id, out, cap); }

int64_t library_album_artist(library_t *lib, int64_t album_id)
{
    return get_int_col(lib, "SELECT artist_id FROM albums WHERE id=?", album_id);
}

/* A genre of spoken word (left out of shuffles when asked): audiobooks
 * however written, and in the languages the player speaks, podcasts, spoken
 * word, radio plays. Case aside, accented capitals too ("HÖRBUCH"). */
static int genre_spoken(const char *g)
{
    static const char *const WORDS[] = {
        "audiobook", "audio book", "audio-book", "spoken", "podcast",
        "h\xC3\xB6rbuch", "h\xC3\xB6rb\xC3\xBC" "cher", "hoerbuch", "hoerb\xC3\xBC" "cher", "h\xC3\xB6rspiel",   /* Hörbuch, Hörbücher, Hörspiel */
        "livre audio", "livres audio", "livre-audio", "audiolibro", "audiolibri", "audiolivro", "luisterboek",
        "ljudbok", "lydbok", "lydbog", "audiokniha",
    };
    if (!g || !*g) return 0;
    char low[160];
    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)g; *c && n + 2 < sizeof low; c++) {
        if (*c >= 'A' && *c <= 'Z') low[n++] = (char)(*c + 32);
        else if (*c == 0xC3 && c[1] >= 0x80 && c[1] <= 0x9E && c[1] != 0x97) {   /* (À..Þ: à..þ) */
            low[n++] = (char)0xC3;
            low[n++] = (char)(*++c + 0x20);
        } else low[n++] = (char)*c;
    }
    low[n] = '\0';
    for (size_t i = 0; i < sizeof WORDS / sizeof *WORDS; i++)
        if (strstr(low, WORDS[i])) return 1;
    return 0;
}

/* What reading songs in shuffle form needs besides their rows: for those not
 * yet in an album or under an artist (statements made when first needed) */
typedef struct {
    library_t *lib;
    sqlite3_stmt *text, *artist;
    /* genres looked at (a library has a few dozen, row after row the same):
     * each one's text and whether it is spoken word */
    struct { char g[40]; signed char spoken; } genre[32];
} shuf_read_t;

/* genre_spoken, through what r has seen: 50,000 songs' genres each looked
 * through were 0.5 s of Shuffle all on the H2 */
static int genre_spoken_seen(shuf_read_t *r, const char *g)
{
    if (!g || !*g) return 0;
    size_t n = strlen(g);
    if (n >= sizeof r->genre[0].g) return genre_spoken(g);
    unsigned k = fnv32(FNV32_START, g, n) % (sizeof r->genre / sizeof r->genre[0]);
    if (r->genre[k].spoken >= 0 && !strcmp(r->genre[k].g, g)) return r->genre[k].spoken;
    memcpy(r->genre[k].g, g, n + 1);
    r->genre[k].spoken = (signed char)genre_spoken(g);
    return r->genre[k].spoken;
}

/* Keys of songs not grouped yet (album_id, artist_id NULL: new songs a scan
 * hasn't grouped yet, or a card too full to write their groups), out of this
 * range of real ids: before, every such song was album 0 and artist 0, and an
 * album shuffle played them all as one album. */
#define SHUF_LOOSE 0x40000000u

/* t not yet in an album (album) or under an artist (artist): the album's key
 * made from its tags as a scan would (its songs together), the artist's id if
 * it has one already, else a key from its name; each its own if its tags
 * can't be read. */
static void shuf_loose(shuf_read_t *r, shuf_track_t *t, int album, int artist)
{
    tkeys_t k;
    int known = 0;
    if (!r->text) r->text = prep(r->lib->db, "SELECT artist, album_artist, album FROM tracks WHERE id=?1");
    if (r->text) {
        sqlite3_reset(r->text);
        sqlite3_bind_int64(r->text, 1, t->id);
        if (sqlite3_step(r->text) == SQLITE_ROW) {
            track_keys((const char *)sqlite3_column_text(r->text, 0), (const char *)sqlite3_column_text(r->text, 1),
                       (const char *)sqlite3_column_text(r->text, 2), &k);
            known = 1;
        }
        sqlite3_reset(r->text);
    }
    if (album) t->album = SHUF_LOOSE | ((known ? fnv32(FNV32_START, k.albkey, strlen(k.albkey)) : t->id) & (SHUF_LOOSE - 1));
    if (!artist) return;
    t->artist = SHUF_LOOSE | ((known ? fnv32(FNV32_START, k.akey, strlen(k.akey)) : t->id) & (SHUF_LOOSE - 1));
    if (!known) return;
    if (!r->artist) r->artist = prep(r->lib->db, "SELECT id FROM artists WHERE key=?1");
    if (r->artist) {
        sqlite3_reset(r->artist);
        sqlite3_bind_text(r->artist, 1, k.akey, -1, SQLITE_STATIC);
        if (sqlite3_step(r->artist) == SQLITE_ROW) t->artist = (uint32_t)sqlite3_column_int64(r->artist, 0);
        sqlite3_reset(r->artist);
    }
}

static void shuf_read_done(shuf_read_t *r)
{
    sqlite3_finalize(r->text);
    sqlite3_finalize(r->artist);
}

/* s's row (SHUF_COLS) in shuffle form; a work's title prefix hashed into unit for shuf_works */
static void shuf_row(sqlite3_stmt *s, shuf_track_t *t, shuf_read_t *r)
{
    memset(t, 0, sizeof *t);
    t->id = (uint32_t)sqlite3_column_int64(s, 0);
    t->artist = (uint32_t)sqlite3_column_int64(s, 1);
    t->album = (uint32_t)sqlite3_column_int64(s, 2);
    int no_artist = sqlite3_column_type(s, 1) == SQLITE_NULL, no_album = sqlite3_column_type(s, 2) == SQLITE_NULL;
    int disc = sqlite3_column_int(s, 3);
    t->disc = (uint8_t)(disc < 0 ? 0 : disc > 255 ? 255 : disc);
    t->track = (uint16_t)sqlite3_column_int(s, 4);
    t->duration_ms = (uint32_t)sqlite3_column_int64(s, 5);
    int64_t lp = sqlite3_column_int64(s, 6);
    t->last_played = (uint32_t)(lp < 0 ? 0 : lp > UINT32_MAX ? UINT32_MAX : lp);
    t->play_count = (uint16_t)sqlite3_column_int(s, 7);
    t->skip_count = (uint16_t)sqlite3_column_int(s, 8);
    if (genre_spoken_seen(r, (const char *)sqlite3_column_text(s, 9))) t->flags |= SHUF_F_SPOKEN;
    /* A work in several parts ("Symphony No. 5 in C minor: I. Allegro"): the
     * title before ": ", for shuf_works (kept in unit for now) */
    const char *ti = (const char *)sqlite3_column_text(s, 10);
    const char *c = ti ? strstr(ti, ": ") : NULL;
    if (c && c - ti >= 4) {
        uint32_t h = fnv32(FNV32_START, ti, (size_t)(c - ti));
        t->unit = h ? h : 1;
    }
    if (no_album || no_artist) shuf_loose(r, t, no_album, no_artist);
}

/* Works: consecutive tracks of an album with the same title prefix, two or
 * more of them, share a unit (shuffle keeps them together when asked to);
 * a prefix on its own is no work. t is in album, disc, track order. A song
 * named twice (a playlist may) is one part, its second time on its own: it
 * was a work of two, the song played twice running. */
/* Songs a and b (a before b in their album) with none of the album between
 * them but parts of their work (titles with the same prefix), as the album
 * view has its songs (disc, track, path). *q made when first needed; anything
 * not known: next to each other. */
static int works_next(library_t *lib, sqlite3_stmt **q, uint32_t a, uint32_t b)
{
#define WORKS_AT(t) "(COALESCE(" t ".disc,-1), COALESCE(" t ".track,-1), " t ".path)"
    if (a == b) return 1;
    if (!*q) *q = prep(lib->db, "SELECT EXISTS(SELECT 1 FROM tracks a JOIN tracks b ON b.id=?2 JOIN tracks m ON m.album_id=a.album_id"
                                " WHERE a.id=?1 AND m.id<>a.id AND m.id<>b.id AND " WORKS_AT("m") ">" WORKS_AT("a")
                                " AND " WORKS_AT("m") "<" WORKS_AT("b") " AND substr(m.title, 1, instr(a.title, ': ') + 1)"
                                " IS NOT substr(a.title, 1, instr(a.title, ': ') + 1))");
#undef WORKS_AT
    if (!*q) return 1;
    sqlite3_reset(*q);
    sqlite3_bind_int64(*q, 1, a);
    sqlite3_bind_int64(*q, 2, b);
    int between = sqlite3_step(*q) == SQLITE_ROW && sqlite3_column_int(*q, 0);
    sqlite3_reset(*q);
    return !between;
}

/* (lib: songs asked for by id, not every song of their albums: two parts
 * with others of their album between them aren't consecutive) */
static void shuf_works(shuf_track_t *first, size_t stride, int n, library_t *lib)
{
#define SHUF_AT(i) ((shuf_track_t *)((char *)first + (size_t)(i) * stride))   /* (each inside a larger item, or not) */
    sqlite3_stmt *q = NULL;
    for (int i = 0; i < n;) {
        int j = i + 1, parts = 1;
        for (; j < n && SHUF_AT(i)->unit && SHUF_AT(j)->unit == SHUF_AT(i)->unit && SHUF_AT(j)->album == SHUF_AT(i)->album &&
               (!lib || works_next(lib, &q, SHUF_AT(j - 1)->id, SHUF_AT(j)->id));
             j++)
            parts += SHUF_AT(j)->id != SHUF_AT(j - 1)->id;
        uint32_t u = parts >= 2 ? (SHUF_AT(i)->id ? SHUF_AT(i)->id : 1) : 0;   /* the first part's id: unique */
        for (int k = i; k < j; k++) SHUF_AT(k)->unit = k > i && SHUF_AT(k)->id == SHUF_AT(k - 1)->id ? 0 : u;
        i = j;
    }
    sqlite3_finalize(q);
#undef SHUF_AT
}

/* (album, disc, track, id order) */
static int cmp_shuf_track(const void *a, const void *b)
{
    const shuf_track_t *x = a, *y = b;
    if (x->album != y->album) return x->album < y->album ? -1 : 1;
    if (x->disc != y->disc) return x->disc < y->disc ? -1 : 1;
    if (x->track != y->track) return x->track < y->track ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* (a song that shares its album, disc and track with another: where its
 * path comes among the library's) */
typedef struct { uint32_t id, rank; } shuf_tie_t;
typedef struct { char *path; uint32_t at; } shuf_path_t;

static int cmp_tie_id(const void *a, const void *b)
{
    uint32_t x = ((const shuf_tie_t *)a)->id, y = ((const shuf_tie_t *)b)->id;
    return x < y ? -1 : x > y;
}

static int cmp_tie_rank(const void *a, const void *b)
{
    const shuf_tie_t *x = a, *y = b;
    if (x->rank != y->rank) return x->rank < y->rank ? -1 : 1;
    return x->id < y->id ? -1 : x->id > y->id;
}

static int cmp_path(const void *a, const void *b)
{
    const shuf_path_t *x = a, *y = b;
    return strcmp(x->path ? x->path : "", y->path ? y->path : "");
}

/* Each of the songs tie[0..n) (sorted by id, each once) its rank in path
 * order (UINT32_MAX: no path known). A few: each one's path read by its id;
 * many (an untagged library, every song a tie: 50,000 lookups were half a
 * minute on the H2): the paths' own index read in order, once. 0, or -1. */
static int tie_ranks(library_t *lib, shuf_tie_t *tie, int n, int64_t songs)
{
    for (int i = 0; i < n; i++) tie[i].rank = UINT32_MAX;
    if ((int64_t)n * 64 > songs) {                   /* (about where a lookup costs what 64 rows read in order do) */
        sqlite3_stmt *s = prep(lib->db, SHUFFLE_PATHS_SQL);
        if (!s) return -1;
        uint32_t r = 0;
        int left = n;
        while (left > 0 && sqlite3_step(s) == SQLITE_ROW) {
            shuf_tie_t key = {.id = (uint32_t)sqlite3_column_int64(s, 0)}, *hit = bsearch(&key, tie, (size_t)n, sizeof *tie, cmp_tie_id);
            if (hit) { hit->rank = r; left--; }
            r++;
        }
        sqlite3_finalize(s);
        return 0;
    }
    sqlite3_stmt *s = prep(lib->db, "SELECT path FROM tracks WHERE id=?1");
    shuf_path_t *p = calloc((size_t)n, sizeof *p);
    int rc = s && p ? 0 : -1;
    for (int i = 0; rc == 0 && i < n; i++) {
        p[i].at = (uint32_t)i;
        sqlite3_reset(s);
        sqlite3_bind_int64(s, 1, tie[i].id);
        if (sqlite3_step(s) == SQLITE_ROW && sqlite3_column_text(s, 0) &&
            !(p[i].path = strdup((const char *)sqlite3_column_text(s, 0))))
            rc = -1;
    }
    sqlite3_finalize(s);
    if (rc == 0) {
        qsort(p, (size_t)n, sizeof *p, cmp_path);
        for (int i = 0; i < n; i++)
            if (p[i].path) tie[p[i].at].rank = (uint32_t)i;
    }
    for (int i = 0; p && i < n; i++) free(p[i].path);
    free(p);
    return rc;
}

/* Songs in album, disc, track order (items `stride` apart, each inside a
 * larger one or not), put as the album view has them: those that share a
 * disc and track (no track numbers, a two-CD set without disc tags, two
 * folders of one album) in their paths' order, as LIB_ALBUM_TRACKS lists
 * them. Then each song's place among its album's here is its track (from 1)
 * and its disc 0: the shuffle puts an album's songs in disc and track order,
 * and its ties went by where they were in its list (an untagged album played
 * by title; one started on the album view's first song left out the songs it
 * had before it). Album 0 (a song gone) is left as it is. `songs`: about how
 * many the library has. 0, or -1 (no memory: ties left as they came). */
static int shuf_places(library_t *lib, void *first, size_t stride, int n, int64_t songs)
{
#define SHUF_AT(i) ((shuf_track_t *)((char *)first + (size_t)(i) * stride))
#define SHUF_TIED(i, j) (SHUF_AT(j)->album == SHUF_AT(i)->album && SHUF_AT(j)->disc == SHUF_AT(i)->disc && \
                         SHUF_AT(j)->track == SHUF_AT(i)->track)
    int nt = 0, most = 0, r = 0;
    for (int i = 0; i < n;) {
        int j = i + 1;
        while (j < n && SHUF_TIED(i, j)) j++;
        if (j - i >= 2 && SHUF_AT(i)->album) {
            nt += j - i;
            if (j - i > most) most = j - i;
        }
        i = j;
    }
    if (nt) {
        shuf_tie_t *tie = malloc((size_t)nt * sizeof *tie), *run = malloc((size_t)most * sizeof *run);
        char *tmp = malloc((size_t)most * stride);
        int k = 0;
        for (int i = 0; tie && i < n;) {
            int j = i + 1;
            while (j < n && SHUF_TIED(i, j)) j++;
            for (int m = i; j - i >= 2 && SHUF_AT(i)->album && m < j; m++) tie[k++].id = SHUF_AT(m)->id;
            i = j;
        }
        int nu = 0;                                  /* (each once: a playlist may name a song twice) */
        if (tie) {
            qsort(tie, (size_t)nt, sizeof *tie, cmp_tie_id);
            for (int i = 0; i < nt; i++)
                if (nu == 0 || tie[i].id != tie[nu - 1].id) tie[nu++] = tie[i];
        }
        if (!tie || !run || !tmp || tie_ranks(lib, tie, nu, songs)) r = -1;
        for (int i = 0; r == 0 && i < n;) {
            int j = i + 1;
            while (j < n && SHUF_TIED(i, j)) j++;
            if (j - i >= 2 && SHUF_AT(i)->album) {
                for (int m = i; m < j; m++) {
                    shuf_tie_t key = {.id = SHUF_AT(m)->id}, *hit = bsearch(&key, tie, (size_t)nu, sizeof *tie, cmp_tie_id);
                    run[m - i] = (shuf_tie_t){.id = (uint32_t)(m - i), .rank = hit ? hit->rank : UINT32_MAX};
                }
                /* (by rank, then where each was: the id field holds that here) */
                qsort(run, (size_t)(j - i), sizeof *run, cmp_tie_rank);
                for (int m = 0; m < j - i; m++) memcpy(tmp + (size_t)m * stride, SHUF_AT(i + (int)run[m].id), stride);
                memcpy(SHUF_AT(i), tmp, (size_t)(j - i) * stride);
            }
            i = j;
        }
        free(tie);
        free(run);
        free(tmp);
    }
    for (int i = 0; i < n;) {
        int j = i;
        for (; j < n && SHUF_AT(j)->album == SHUF_AT(i)->album; j++) {
            if (!SHUF_AT(i)->album) continue;
            SHUF_AT(j)->disc = 0;
            SHUF_AT(j)->track = (uint16_t)(j - i + 1 > UINT16_MAX ? UINT16_MAX : j - i + 1);
        }
        i = j;
    }
    return r;
#undef SHUF_TIED
#undef SHUF_AT
}

int library_shuffle_tracks(library_t *lib, shuf_track_t **out) { return library_shuffle_tracks_room(lib, out, NULL); }

int library_shuffle_tracks_room(library_t *lib, shuf_track_t **out, int *room)
{
    sqlite3_stmt *s = prep(lib->db, SHUFFLE_ALL_SQL);
    *out = NULL;
    if (!s) return -1;
    int n = 0, cap = 0, loose = 0, rc;
    /* room for them all from the start (and for as many as asked): no array
     * of 32,768 songs copied into one of 65,536 on the way (3 MB held at
     * once with 50,000 songs, 1 MB of it for nothing) */
    if (room) {
        int64_t all = get_int_col(lib, "SELECT COUNT(*) FROM tracks", 0);
        int want = all > *room && all < INT32_MAX ? (int)all : *room;
        if (want > 0 && (*out = malloc((size_t)want * sizeof **out))) cap = want;
    }
    shuf_read_t r = {.lib = lib};
    for (size_t i = 0; i < sizeof r.genre / sizeof r.genre[0]; i++) r.genre[i].spoken = -1;
    while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
        shuf_track_t *nt = vec_room(*out, n, &cap, 1024, sizeof *nt);
        if (!nt) { rc = SQLITE_NOMEM; break; }
        *out = nt;
        shuf_row(s, &(*out)[n++], &r);
        if (sqlite3_column_type(s, 2) == SQLITE_NULL) loose = n;   /* (they come first) */
    }
    sqlite3_finalize(s);
    shuf_read_done(&r);
    if (rc != SQLITE_DONE) {                         /* (not part of the library: none) */
        fprintf(stderr, "library: Shuffle all's songs not read to their end (%s)\n", sqlite3_errstr(rc));
        free(*out);
        *out = NULL;
        return -1;
    }
    /* songs not in an album yet, each album's together (their keys aren't the order they came in) */
    if (loose > 1) qsort(*out, (size_t)loose, sizeof **out, cmp_shuf_track);
    shuf_places(lib, *out, sizeof **out, n, n);
    shuf_works(*out, sizeof **out, n, NULL);
    if (room) *room = cap;
    return n;
}

static int cmp_shuf_id(const void *a, const void *b)
{
    uint32_t x = ((const shuf_track_t *)a)->id, y = ((const shuf_track_t *)b)->id;
    return x < y ? -1 : (x > y);
}

int library_shuffle_in_order(shuf_track_t *rows, int na, int room, const int64_t *ids, int n)
{
    if (n < 0 || na < 0 || room < n || room < na) return -1;
    /* each song's row by its id: through a table by id (ids are small
     * numbers), else by sorting and searching */
    uint32_t top = 0;
    for (int i = 0; i < na; i++)
        if (rows[i].id > top) top = rows[i].id;
    int32_t *at = na > 0 && top < (uint32_t)na * 8 + 4096 ? malloc(((size_t)top + 1) * sizeof *at) : NULL;
    /* dest[k]: where row k goes (-1: nowhere); src[i]: where place i's row
     * comes from: i itself (its row is put there), the place of the same song
     * named before it (a copy of that), or -1 (nothing known of it) */
    int32_t *dest = malloc(((size_t)room + 1) * sizeof *dest), *src = malloc(((size_t)n + 1) * sizeof *src);
    if (!dest || !src) { free(at); free(dest); free(src); return -1; }
    if (at) {
        memset(at, 0xff, ((size_t)top + 1) * sizeof *at);        /* (-1: none) */
        for (int k = 0; k < na; k++) at[rows[k].id] = k;
    } else if (na > 0) qsort(rows, (size_t)na, sizeof *rows, cmp_shuf_id);
    memset(dest, 0xff, (size_t)room * sizeof *dest);
    for (int i = 0; i < n; i++) {
        int k = -1;
        if (ids[i] > 0 && ids[i] <= (int64_t)top) {
            if (at) k = at[ids[i]];
            else {
                shuf_track_t key = {.id = (uint32_t)ids[i]}, *hit = bsearch(&key, rows, (size_t)na, sizeof *rows, cmp_shuf_id);
                k = hit ? (int)(hit - rows) : -1;
            }
        }
        if (k < 0) src[i] = -1;
        else if (dest[k] < 0) dest[k] = src[i] = i;
        else src[i] = dest[k];
    }
    free(at);
    /* the rows to their places, in place: each swap puts one where it goes
     * for good; the places left (songs named again, songs nothing is known
     * of) get the rows no one wants, then their own */
    if (room > na) memset(rows + na, 0, (size_t)(room - na) * sizeof *rows);
    for (int k = 0; k < room; k++)
        while (dest[k] >= 0 && dest[k] != k) {
            int d = dest[k];
            shuf_track_t tr = rows[d];
            rows[d] = rows[k];
            rows[k] = tr;
            dest[k] = dest[d];
            dest[d] = d;
        }
    for (int i = 0; i < n; i++) {
        if (src[i] == i) continue;
        if (src[i] >= 0) rows[i] = rows[src[i]];
        else {
            /* nothing known of it (gone from the library, or the songs
             * couldn't be read: a damaged card): an album and an artist of
             * its own. As album 0 and artist 0 they were all one album,
             * played in the order given by an album shuffle. */
            memset(&rows[i], 0, sizeof rows[i]);
            rows[i].id = (uint32_t)ids[i];
            rows[i].album = rows[i].artist = 0x80000000u | rows[i].id;
        }
    }
    free(dest);
    free(src);
    return n;
}

int64_t library_top_track(library_t *lib) { return get_int_col(lib, "SELECT COALESCE(MAX(id), 0) FROM tracks", 0); }
int64_t library_track_from(library_t *lib, int64_t id)
{
    return get_int_col(lib, "SELECT id FROM tracks WHERE id>=? ORDER BY id LIMIT 1", id);
}

typedef struct { shuf_track_t t; int at; } shuf_at_t;

static int cmp_shuf_album(const void *a, const void *b)
{
    const shuf_at_t *x = a, *y = b;
    int c = cmp_shuf_track(&x->t, &y->t);
    return c ? c : x->at < y->at ? -1 : x->at > y->at;   /* (a song named twice: as it was named) */
}

int library_shuffle_tracks_for(library_t *lib, const int64_t *ids, int n, shuf_track_t *out)
{
    sqlite3_stmt *s = prep(lib->db, "SELECT " SHUF_COLS " FROM tracks WHERE id=?");
    shuf_at_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (!s || !w) { sqlite3_finalize(s); free(w); return -1; }
    shuf_read_t r = {.lib = lib};
    for (size_t i = 0; i < sizeof r.genre / sizeof r.genre[0]; i++) r.genre[i].spoken = -1;
    int rc = SQLITE_DONE;
    for (int i = 0; rc == SQLITE_DONE && i < n; i++) {
        sqlite3_reset(s);
        sqlite3_bind_int64(s, 1, ids[i]);
        int st = sqlite3_step(s);
        if (st != SQLITE_ROW && st != SQLITE_DONE) rc = st;   /* (a read error: not gone) */
        if (st == SQLITE_ROW) shuf_row(s, &w[i].t, &r);
        else { memset(&w[i].t, 0, sizeof w[i].t); w[i].t.id = (uint32_t)ids[i]; }   /* (gone: as a song nothing is known of) */
        w[i].at = i;
    }
    sqlite3_finalize(s);
    shuf_read_done(&r);
    if (rc != SQLITE_DONE) {
        free(w);
        return -1;
    }
    /* works, as library_shuffle_tracks finds them: among these songs, in album order */
    qsort(w, (size_t)n, sizeof *w, cmp_shuf_album);
    shuf_places(lib, w, sizeof *w, n, library_top_track(lib));
    shuf_works(&w[0].t, sizeof *w, n, lib);
    for (int i = 0; i < n; i++) out[w[i].at] = w[i].t;
    free(w);
    return n;
}

void library_set_favourite(library_t *lib, int64_t id, int on)
{
    set_int_col(lib, "UPDATE tracks SET favourite=?1 WHERE id=?2", id, on ? 1 : 0);
}

int library_favourite(library_t *lib, int64_t id)
{
    return (int)get_int_col(lib, "SELECT favourite FROM tracks WHERE id=?1", id);
}

/* The key a favourite of `kind` is kept by (an album's or artist's key, a playlist's path), or -1 */
static int fav_key(library_t *lib, lib_fav_t kind, int64_t id, char *key, size_t cap)
{
    const char *sql = kind == LIB_FAV_ALBUM ? "SELECT key FROM albums WHERE id=?1"
                    : kind == LIB_FAV_ARTIST ? "SELECT key FROM artists WHERE id=?1"
                    : kind == LIB_FAV_PLAYLIST ? "SELECT path FROM playlists WHERE id=?1" : NULL;
    sqlite3_stmt *q = sql ? prep(lib->db, sql) : NULL;
    key[0] = '\0';
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, id);
    if (sqlite3_step(q) == SQLITE_ROW) copy_col(q, 0, key, cap);
    sqlite3_finalize(q);
    return key[0] ? 0 : -1;
}

int library_set_fav(library_t *lib, lib_fav_t kind, int64_t id, int on)
{
    char key[1200];
    if (fav_key(lib, kind, id, key, sizeof key)) return -1;
    sqlite3_stmt *u = prep(lib->db, on ? "INSERT OR IGNORE INTO favs(kind, key, added) VALUES(?1, ?2, ?3)"
                                       : "DELETE FROM favs WHERE kind=?1 AND key=?2");
    if (!u) return -1;
    sqlite3_bind_int(u, 1, (int)kind);
    sqlite3_bind_text(u, 2, key, -1, SQLITE_STATIC);
    if (on) sqlite3_bind_int64(u, 3, (int64_t)time(NULL));
    int rc = sqlite3_step(u);
    sqlite3_finalize(u);
    return rc == SQLITE_DONE ? 0 : -1;
}

int library_fav(library_t *lib, lib_fav_t kind, int64_t id)
{
    char key[1200];
    if (fav_key(lib, kind, id, key, sizeof key)) return 0;
    sqlite3_stmt *q = prep(lib->db, "SELECT 1 FROM favs WHERE kind=?1 AND key=?2");
    if (!q) return 0;
    sqlite3_bind_int(q, 1, (int)kind);
    sqlite3_bind_text(q, 2, key, -1, SQLITE_STATIC);
    int on = sqlite3_step(q) == SQLITE_ROW;
    sqlite3_finalize(q);
    return on;
}

void library_set_resume(library_t *lib, int64_t id, uint32_t ms)
{
    set_int_col(lib, "UPDATE tracks SET resume_ms=?1 WHERE id=?2", id, ms);
}

uint32_t library_resume(library_t *lib, int64_t id)
{
    return (uint32_t)get_int_col(lib, "SELECT resume_ms FROM tracks WHERE id=?1", id);
}
