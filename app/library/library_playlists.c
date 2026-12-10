/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Your own playlists: made, added to, reordered, renamed and removed on the
 * player, each change written to the playlist's file as well as its rows.
 * (How a scan reads playlists' files is still in library.c, with the scan.)
 * Out of library.c, as it was there. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "library/library_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/fsafe.h"

/* ---------- your own playlists ---------- */

void library_set_playlist_dir(library_t *lib, const char *dir)
{
    snprintf(lib->pl_dir, sizeof lib->pl_dir, "%s", dir ? dir : "");
    if (lib->pl_dir[0]) mkdir(lib->pl_dir, 0755);
}

int library_playlist_writable(library_t *lib, int64_t id)
{
    return (int)get_int_col(lib, "SELECT writable FROM playlists WHERE id=?1", id);
}

int library_playlist_missing(library_t *lib, int64_t id)
{
    return (int)get_int_col(lib, "SELECT nmissing FROM playlists WHERE id=?1", id);
}

int library_playlist_count_writable(library_t *lib)
{
    return (int)get_int_col(lib, "SELECT COUNT(*) FROM playlists WHERE writable=1", 0);
}

void library_playlist_new_name(library_t *lib, char *out, size_t cap)
{
    /* the first "Playlist N" no playlist is called (after a delete, the count's number may be one's still) */
    sqlite3_stmt *s = prep(lib->db, "SELECT 1 FROM playlists WHERE name=?1 COLLATE NOCASE LIMIT 1");
    for (int n = library_playlist_count_writable(lib) + 1; n < 100000; n++) {
        snprintf(out, cap, "Playlist %d", n);
        if (!s) return;
        sqlite3_reset(s);
        sqlite3_bind_text(s, 1, out, -1, SQLITE_STATIC);
        if (sqlite3_step(s) != SQLITE_ROW) break;
    }
    if (s) sqlite3_finalize(s);
}

/* `to` relative to the folder `from_dir` (both absolute): "../../Music/A/B/c.flac". */
static void rel_path(const char *from_dir, const char *to, char *out, size_t cap)
{
    size_t i = 0, common = 0;             /* longest common prefix, ending at a '/' */
    while (from_dir[i] && to[i] && from_dir[i] == to[i]) {
        i++;
        if (to[i - 1] == '/') common = i;
    }
    if (!from_dir[i] && to[i] == '/') common = i + 1;   /* `to` is inside from_dir */
    int ups = 0;                          /* folders of from_dir below the common part */
    const char *rest = from_dir + common;
    if (*rest) {
        ups = 1;
        for (const char *c = rest; *c; c++) ups += *c == '/';
    }
    size_t w = 0;
    for (int k = 0; k < ups && w + 4 < cap; k++, w += 3) memcpy(out + w, "../", 3);
    snprintf(out + w, cap - w, "%s", to + common);
}

/* Write a playlist's file from its rows (atomically), and the entries that weren't in the
 * library when it was read after them (playlist_missing): a song moved, or its folder not
 * scanned yet, stays in the file. One whose missing entries the library hasn't noted (read
 * before it kept them: the next scan does) isn't written: they would go. */
/* Its file couldn't be written (write_playlist): entries not in the library
 * that the library hasn't noted yet. An edit is refused before it changes
 * the rows: made, it went at the next scan, which reads the file again. */
static int playlist_unnoted(library_t *lib, int64_t id)
{
    return get_int_col(lib, "SELECT nmissing > (SELECT COUNT(*) FROM playlist_missing WHERE playlist_id=?1)"
                            " FROM playlists WHERE id=?1", id) > 0;
}

/* Text on one of the file's lines: a line break in it (a row read before the
 * tags' control characters were cleaned, tags.c) as a space. Kept, it split
 * the line, and its second half came back as an entry not in the library. */
static void put_text(FILE *f, const char *s)
{
    for (; s && *s; s++) fputc(*s == '\n' || *s == '\r' ? ' ' : *s, f);
}

static int write_playlist(library_t *lib, int64_t id)
{
    sqlite3_stmt *q = prep(lib->db, "SELECT path, name, nmissing,"
                                    " (SELECT COUNT(*) FROM playlist_missing WHERE playlist_id=?1) FROM playlists WHERE id=?1 AND writable=1");
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, id);
    char path[1100], name[256], dir[1100];
    if (sqlite3_step(q) != SQLITE_ROW) { sqlite3_finalize(q); return -1; }
    copy_col(q, 0, path, sizeof path);
    copy_col(q, 1, name, sizeof name);
    int unknown = sqlite3_column_int(q, 2) > sqlite3_column_int(q, 3);
    sqlite3_finalize(q);
    if (unknown) {
        fprintf(stderr, "playlist %s: entries not in the library, not noted yet: not written (the next scan notes them)\n", name);
        return -1;
    }
    dir_of(path, dir, sizeof dir);

    char tmp[1200];
    if (file_tmp_name(tmp, sizeof tmp, path)) return -1;
    FILE *f = fopen(tmp, "we");
    if (!f) return -1;
    fputs("#EXTM3U\n#PLAYLIST:", f);
    put_text(f, name);
    fputc('\n', f);
    sqlite3_stmt *it = prep(lib->db,
        "SELECT t.path, t.artist, t.title, t.duration_ms FROM playlist_items i JOIN tracks t ON t.id=i.track_id"
        " WHERE i.playlist_id=? ORDER BY i.pos");
    /* Whole, or not at all: a query that couldn't be made, or stopped before
     * its end (no memory, a read error), is not the list's end. The file went
     * over the playlist with what had come, the header alone if nothing had,
     * and the next scan read it and dropped the songs from the library too. */
    int whole = 0;
    if (it) {
        sqlite3_bind_int64(it, 1, id);
        int rc;
        while ((rc = sqlite3_step(it)) == SQLITE_ROW) {
            char rel[1200];
            const char *tp = (const char *)sqlite3_column_text(it, 0);
            if (!tp) { rc = SQLITE_NOMEM; break; }
            rel_path(dir, tp, rel, sizeof rel);
            const unsigned char *a = sqlite3_column_text(it, 1), *ti = sqlite3_column_text(it, 2);
            fprintf(f, "#EXTINF:%lld,", (long long)(sqlite3_column_int64(it, 3) / 1000));
            put_text(f, (const char *)a);
            fputs(" - ", f);
            put_text(f, (const char *)ti);
            fprintf(f, "\n%s\n", rel);
        }
        whole = rc == SQLITE_DONE;
        sqlite3_finalize(it);
    }
    /* ...then those not in the library, as they were (after a line other players pass over) */
    sqlite3_stmt *mi = whole ? prep(lib->db, "SELECT path, info, secs FROM playlist_missing WHERE playlist_id=? ORDER BY pos") : NULL;
    if (mi) {
        sqlite3_bind_int64(mi, 1, id);
        int rc, first = 1;
        while ((rc = sqlite3_step(mi)) == SQLITE_ROW) {
            char rel[1200];
            const char *mp = (const char *)sqlite3_column_text(mi, 0), *info = (const char *)sqlite3_column_text(mi, 1);
            if (!mp) continue;
            if (first) fprintf(f, "# not in the library when this list was last saved on the player:\n");
            first = 0;
            rel_path(dir, mp, rel, sizeof rel);
            if (info || sqlite3_column_int(mi, 2) >= 0) {
                fprintf(f, "#EXTINF:%d,", sqlite3_column_int(mi, 2));
                put_text(f, info);
                fputc('\n', f);
            }
            fprintf(f, "%s\n", rel);
        }
        whole = rc == SQLITE_DONE;
        sqlite3_finalize(mi);
    } else if (whole) {
        whole = 0;
    }
    if (file_commit(f, whole, tmp, path)) return -1;
    return 0;
}

/* Positions 0..n-1 again, where they aren't (a move cut by a power cut before
 * its statements were one transaction left a song at -1), and the count: 0,
 * or -1. The rows were renumbered while a query walked them in the order of
 * the positions being changed: with a song at -1, the song after it could
 * not take 0, the next took 1 and came round again ahead of the walk, and
 * took 2, 3... for ever, a commit each: the UI stopped and the card filled.
 * Now the rowids are read first, all moved above every position there is,
 * then down to 0..n-1, so no two rows ever meet. */
static int renumber(library_t *lib, int64_t id)
{
    int ok = 1;
    if (get_int_col(lib, "SELECT COUNT(*) > 0 AND (MIN(pos) != 0 OR MAX(pos) != COUNT(*) - 1)"
                         " FROM playlist_items WHERE playlist_id=?1", id)) {
        int n = 0, cap = 0;
        int64_t *rows = NULL;
        sqlite3_stmt *q = prep(lib->db, "SELECT rowid FROM playlist_items WHERE playlist_id=? ORDER BY pos");
        ok = q != NULL;
        if (ok) {
            sqlite3_bind_int64(q, 1, id);
            int rc;
            while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
                int64_t *nr = vec_room(rows, n, &cap, 256, sizeof *rows);
                if (!nr) { rc = SQLITE_NOMEM; break; }
                rows = nr;
                rows[n++] = sqlite3_column_int64(q, 0);
            }
            ok = rc == SQLITE_DONE;
        }
        sqlite3_finalize(q);
        int64_t above = get_int_col(lib, "SELECT MAX(pos) + 1 FROM playlist_items WHERE playlist_id=?1", id);
        if (above < n) above = n;
        sqlite3_stmt *u = ok ? prep(lib->db, "UPDATE playlist_items SET pos=?1 WHERE rowid=?2") : NULL;
        ok = ok && u;
        for (int i = 0; ok && i < n; i++) {
            sqlite3_reset(u);
            sqlite3_bind_int64(u, 1, above + i);
            sqlite3_bind_int64(u, 2, rows[i]);
            ok = sqlite3_step(u) == SQLITE_DONE;
        }
        sqlite3_finalize(u);
        free(rows);
        if (ok) {
            sqlite3_stmt *d = prep(lib->db, "UPDATE playlist_items SET pos=pos-?2 WHERE playlist_id=?1");
            ok = d != NULL;
            if (ok) {
                sqlite3_bind_int64(d, 1, id);
                sqlite3_bind_int64(d, 2, above);
                ok = sqlite3_step(d) == SQLITE_DONE;
            }
            sqlite3_finalize(d);
        }
    }
    return ok && db_run_id(lib->db, "UPDATE playlists SET ntracks=(SELECT COUNT(*) FROM playlist_items"
                                    " WHERE playlist_id=?1) WHERE id=?1", id) == 0 ? 0 : -1;
}

static void playlist_path(library_t *lib, const char *name, const char *keep, char *out, size_t cap);

int64_t library_playlist_create(library_t *lib, const char *name)
{
    if (!lib->pl_dir[0]) return 0;
    char path[1400], fname[256];
    playlist_path(lib, name, NULL, path, sizeof path);   /* never over another playlist's file */
    const char *slash = strrchr(path, '/');
    snprintf(fname, sizeof fname, "%.255s", slash ? slash + 1 : path);
    sqlite3_stmt *s = prep(lib->db, "INSERT INTO playlists(path, name, sort, ntracks, seen, writable) VALUES(?,?,?,0,1,1)");
    if (!s) return 0;
    char sort[256];
    sort_key(fname, sort, sizeof sort);   /* (its file's name cut to 255 bytes first: not playlist_sort_key, which a very long name starting with punctuation would sort a byte further) */
    sqlite3_bind_text(s, 1, path, -1, SQLITE_STATIC);
    sqlite3_bind_text(s, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(s, 3, sort, -1, SQLITE_STATIC);
    int ok = sqlite3_step(s) == SQLITE_DONE;
    sqlite3_finalize(s);
    if (!ok) return 0;
    int64_t id = sqlite3_last_insert_rowid(lib->db);
    if (write_playlist(lib, id)) { library_playlist_delete(lib, id); return 0; }
    return id;
}

/* A song being moved is moved in the rows at each step of the wheel, and the
 * file written once, when the move ends (library_playlist_save): it was
 * written and synced whole at every step, on the UI thread. Which playlist
 * waits to be written is kept in meta (playlist_unsaved), in the same commit
 * as the rows, so a power cut before the write leaves it noted, and the next
 * edit or save writes it. */
static int64_t unsaved(library_t *lib)
{
    return db_int(lib->db, "SELECT value FROM meta WHERE key='playlist_unsaved'", 0, 0);
}

/* The playlist's file written from its rows; then it no longer waits to be */
static int written(library_t *lib, int64_t id)
{
    if (write_playlist(lib, id)) return -1;
    db_run_id(lib->db, "DELETE FROM meta WHERE key='playlist_unsaved' AND value=?1", id);
    return 0;
}

int library_playlist_save(library_t *lib)
{
    int64_t id = unsaved(lib);
    if (!id) return 0;
    if (library_playlist_writable(lib, id)) return written(lib, id);
    db_run_id(lib->db, "DELETE FROM meta WHERE key='playlist_unsaved' AND value=?1", id);   /* (gone since: nothing to write) */
    return 0;
}

/* An edit's rows in one transaction: all or nothing, and one commit. (A
 * removal renumbered the rest of the list a commit a row: 2,000 commits for
 * a song out of a list of 2,001; a power cut between a move's three
 * statements left a song at position -1.) */
static int edit_begin(library_t *lib, int64_t id)
{
    int64_t u = unsaved(lib);
    if (u && u != id) library_playlist_save(lib);   /* (another left unwritten first: a move that didn't end, a power cut) */
    if (!library_playlist_writable(lib, id) || playlist_unnoted(lib, id)) return -1;
    if (sqlite3_exec(lib->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return -1;
    if (renumber(lib, id) == 0) return 0;          /* (positions 0..n-1 first: the edits below count on them) */
    sqlite3_exec(lib->db, "ROLLBACK", NULL, NULL, NULL);
    return -1;
}

static int edit_end(library_t *lib, int ok)
{
    if (!ok) {
        sqlite3_exec(lib->db, "ROLLBACK", NULL, NULL, NULL);
        return -1;
    }
    return db_commit(lib->db);
}

int library_playlist_add(library_t *lib, int64_t id, const int64_t *tracks, int n)
{
    if (edit_begin(lib, id)) return -1;
    int pos = (int)get_int_col(lib, "SELECT COUNT(*) FROM playlist_items WHERE playlist_id=?1", id);
    sqlite3_stmt *s = prep(lib->db, "INSERT INTO playlist_items(playlist_id, pos, track_id) VALUES(?,?,?)");
    int ok = s != NULL;
    for (int i = 0; ok && i < n; i++) {
        sqlite3_reset(s);
        sqlite3_bind_int64(s, 1, id);
        sqlite3_bind_int(s, 2, pos++);
        sqlite3_bind_int64(s, 3, tracks[i]);
        ok = sqlite3_step(s) == SQLITE_DONE;
    }
    sqlite3_finalize(s);
    ok = ok && renumber(lib, id) == 0;             /* (the count) */
    if (edit_end(lib, ok)) return -1;
    return written(lib, id);
}

int library_playlist_remove(library_t *lib, int64_t id, int pos)
{
    return library_playlist_remove_track(lib, id, pos, 0) < 0 ? -1 : 0;
}

int library_playlist_remove_track(library_t *lib, int64_t id, int pos, int64_t track)
{
    if (edit_begin(lib, id)) return -1;
    sqlite3_stmt *s = prep(lib->db, "DELETE FROM playlist_items WHERE playlist_id=? AND pos=? AND (?3 = 0 OR track_id=?3)");
    int ok = s != NULL;
    if (ok) {
        sqlite3_bind_int64(s, 1, id);
        sqlite3_bind_int(s, 2, pos);
        sqlite3_bind_int64(s, 3, track);
        ok = sqlite3_step(s) == SQLITE_DONE;
    }
    sqlite3_finalize(s);
    int gone = ok && sqlite3_changes(lib->db) == 0;
    /* the songs after it one place up: two statements for the whole list, through
     * negative positions (none of them taken), so no two rows meet on the way */
    if (ok && sqlite3_changes(lib->db) > 0) {
        sqlite3_stmt *u = prep(lib->db, "UPDATE playlist_items SET pos=CASE WHEN ?3 THEN -pos - 1 ELSE -pos END"
                                        " WHERE playlist_id=?1 AND CASE WHEN ?3 THEN pos < 0 ELSE pos > ?2 END");
        ok = u != NULL;
        for (int step = 0; ok && step < 2; step++) {
            sqlite3_reset(u);
            sqlite3_bind_int64(u, 1, id);
            sqlite3_bind_int(u, 2, pos);
            sqlite3_bind_int(u, 3, step);
            ok = sqlite3_step(u) == SQLITE_DONE;
        }
        sqlite3_finalize(u);
        ok = ok && db_run_id(lib->db, "UPDATE playlists SET ntracks=(SELECT COUNT(*) FROM playlist_items"
                                      " WHERE playlist_id=?1) WHERE id=?1", id) == 0;
    }
    if (edit_end(lib, ok)) return -1;
    if (written(lib, id)) return -1;
    return gone && track ? 1 : 0;
}

int library_playlist_move_rows(library_t *lib, int64_t id, int pos, int dir)
{
    if (edit_begin(lib, id)) return -1;
    int other = pos + dir, n = (int)get_int_col(lib, "SELECT COUNT(*) FROM playlist_items WHERE playlist_id=?1", id);
    int ok = !(pos < 0 || other < 0 || pos >= n || other >= n);
    /* swap the two positions through a temporary one */
    sqlite3_stmt *s = ok ? prep(lib->db, "UPDATE playlist_items SET pos=?3 WHERE playlist_id=?1 AND pos=?2") : NULL;
    ok = ok && s;
    int steps[3][2] = {{pos, -1}, {other, pos}, {-1, other}};
    for (int i = 0; ok && i < 3; i++) {
        sqlite3_reset(s);
        sqlite3_bind_int64(s, 1, id);
        sqlite3_bind_int(s, 2, steps[i][0]);
        sqlite3_bind_int(s, 3, steps[i][1]);
        ok = sqlite3_step(s) == SQLITE_DONE && sqlite3_changes(lib->db) == 1;
    }
    sqlite3_finalize(s);
    ok = ok && db_run_id(lib->db, "INSERT OR REPLACE INTO meta(key, value) VALUES('playlist_unsaved', ?1)", id) == 0;
    return edit_end(lib, ok);
}

int library_playlist_move(library_t *lib, int64_t id, int pos, int dir)
{
    if (library_playlist_move_rows(lib, id, pos, dir)) return -1;
    return library_playlist_save(lib);
}

/* A file name for a playlist name, in pl_dir; " 2", " 3"... if taken by another file. */
static void playlist_path(library_t *lib, const char *name, const char *keep, char *out, size_t cap)
{
    char fname[256];
    size_t w = 0;
    for (const char *c = name; *c && w + 1 < sizeof fname; c++)   /* (what the card's FAT refuses in a name: "?" can be typed) */
        fname[w++] = ((unsigned char)*c < ' ' || strchr("/\\:?*\"<>|", *c)) ? '-' : *c;
    fname[w] = '\0';
    struct stat ks;
    int have_keep = keep && stat(keep, &ks) == 0;
    for (int n = 1; n < 100; n++) {
        if (n == 1) snprintf(out, cap, "%s/%s.m3u8", lib->pl_dir, fname);
        else snprintf(out, cap, "%s/%s %d.m3u8", lib->pl_dir, fname, n);
        if ((keep && !strcmp(out, keep)) || access(out, F_OK) != 0) return;
        struct stat os;   /* (FAT's names don't mind case: "rock" to "Rock" finds the file itself) */
        if (have_keep && !strcasecmp(out, keep) && stat(out, &os) == 0 && os.st_ino == ks.st_ino && os.st_dev == ks.st_dev) return;
    }
}

int library_playlist_rename(library_t *lib, int64_t id, const char *name)
{
    library_playlist_save(lib);   /* (a move's file first, under its old name) */
    if (!library_playlist_writable(lib, id) || !name[0] || playlist_unnoted(lib, id)) return -1;
    sqlite3_stmt *q = prep(lib->db, "SELECT path FROM playlists WHERE id=?");
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, id);
    char old[1100] = "", path[1400];
    if (sqlite3_step(q) == SQLITE_ROW) copy_col(q, 0, old, sizeof old);
    sqlite3_finalize(q);
    if (!old[0]) return -1;
    playlist_path(lib, name, old, path, sizeof path);
    char sort[256];
    playlist_sort_key(path, sort, sizeof sort);
    /* The rows first, in one transaction, then the file: a write that fails
     * (a scan holding the lock) leaves the file as it was, not renamed with
     * the old name's row still pointing at it (a second playlist next scan). */
    if (sqlite3_exec(lib->db, "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) return -1;
    sqlite3_stmt *u = prep(lib->db, "UPDATE playlists SET path=?, name=?, sort=? WHERE id=?");
    int ok = u != NULL;
    if (u) {
        sqlite3_bind_text(u, 1, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(u, 2, name, -1, SQLITE_STATIC);
        sqlite3_bind_text(u, 3, sort, -1, SQLITE_STATIC);
        sqlite3_bind_int64(u, 4, id);
        ok = sqlite3_step(u) == SQLITE_DONE;
        sqlite3_finalize(u);
    }
    sqlite3_stmt *f = ok ? prep(lib->db, "UPDATE favs SET key=?1 WHERE kind=3 AND key=?2") : NULL;   /* (a favourite stays one) */
    if (f) {
        sqlite3_bind_text(f, 1, path, -1, SQLITE_STATIC);
        sqlite3_bind_text(f, 2, old, -1, SQLITE_STATIC);
        ok = sqlite3_step(f) == SQLITE_DONE;
        sqlite3_finalize(f);
    } else ok = 0;
    int moved = ok && strcmp(path, old);
    if (!ok || (moved && rename(old, path))) {
        sqlite3_exec(lib->db, "ROLLBACK", NULL, NULL, NULL);
        return -1;
    }
    if (db_commit(lib->db)) {
        if (moved) rename(path, old);   /* (back: the rows still say the old name) */
        return -1;
    }
    return written(lib, id);   /* #PLAYLIST: the new name */
}

int library_playlist_delete(library_t *lib, int64_t id)
{
    sqlite3_stmt *q = prep(lib->db, "SELECT path FROM playlists WHERE id=? AND writable=1");
    if (!q) return -1;
    sqlite3_bind_int64(q, 1, id);
    char path[1100] = "";
    if (sqlite3_step(q) == SQLITE_ROW) copy_col(q, 0, path, sizeof path);
    sqlite3_finalize(q);
    if (!path[0]) return -1;
    unlink(path);
    sqlite3_stmt *f = prep(lib->db, "DELETE FROM favs WHERE kind=3 AND key=?1");   /* (no longer a favourite) */
    if (f) {
        sqlite3_bind_text(f, 1, path, -1, SQLITE_STATIC);
        sqlite3_step(f);
        sqlite3_finalize(f);
    }
    db_run_id(lib->db, "DELETE FROM playlist_items WHERE playlist_id=?1", id);
    db_run_id(lib->db, "DELETE FROM playlist_missing WHERE playlist_id=?1", id);
    db_run_id(lib->db, "DELETE FROM playlists WHERE id=?1", id);
    return 0;
}
