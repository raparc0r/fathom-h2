/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Music library: SQLite database of tracks, albums and artists, an incremental
 * scanner, and a cover-art cache (pre-scaled RGB565, the panel's native format).
 *
 * Built for 32 MiB of RAM: lists hold only row ids; text is fetched per visible
 * row. The music folder is only ever read.
 */
#ifndef FATHOM_LIBRARY_H
#define FATHOM_LIBRARY_H

#include <stddef.h>
#include <stdint.h>

#include "library/scripts.h"
#include <stdio.h>

#include "shuffle/shuffle.h"

#define LIB_ART_LARGE 136   /* Now Playing */
#define LIB_ART_SMALL 34    /* list thumbnails */

typedef struct library library_t;

typedef enum {
    LIB_ALBUMS,          /* all albums, by title */
    LIB_ALBUM_ARTISTS,   /* album artists (compilations: "Various Artists"), by name */
    LIB_ARTISTS,         /* everyone credited on a track (guests too), by name */
    LIB_ARTIST_ALBUMS,   /* parent = album artist id; their albums, by year */
    LIB_CREDIT_ALBUMS,   /* parent = artist id; albums they're credited on, by year */
    LIB_CREDIT_TRACKS,   /* library_list_credit_tracks(): their songs on one album */
    LIB_ALBUM_TRACKS,    /* parent = album id; by disc, track */
    LIB_SONGS,           /* all tracks, by title */
    LIB_PLAYLISTS,       /* M3U/M3U8 files found in the music folder, by file name */
    LIB_PLAYLIST_TRACKS, /* parent = playlist id; in playlist order (entries found in the library) */
    LIB_FAVOURITES,      /* tracks marked as favourites, by title */
    LIB_RECENT_PLAYED,   /* the last 200 tracks played, newest first */
    LIB_MOST_PLAYED,     /* the 200 tracks played most */
    LIB_RECENT_ADDED,    /* albums, newest files first (100) */
    LIB_GENRES,          /* genres (as tagged), by name */
    LIB_GENRE_ALBUMS,    /* parent = genre id; albums with a track in it, by title */
    LIB_COMPOSERS,       /* composers (COMPOSER tag), by name */
    LIB_COMPOSER_ALBUMS, /* parent = composer id; albums with their works, by year */
    LIB_COMPOSER_TRACKS, /* library_list_composer_tracks(): their tracks on one album */
    LIB_YEARS,           /* the years albums came out, newest first; ids are the years */
    LIB_YEAR_ALBUMS,     /* parent = a year; its albums, by title */
    LIB_FOLDER,          /* parent = folder id (0: the top); subfolders (as -id), then songs (ids) */
    LIB_SMART,           /* parent = LIB_SMART_*: a smart playlist's songs, worked out now */
    LIB_FAV_ALBUMS,      /* favourite albums (library_set_fav), by title */
    LIB_FAV_ARTISTS,     /* favourite artists, by name */
    LIB_FAV_PLAYLISTS,   /* favourite playlists, by name */
} lib_view_t;

typedef struct {
    lib_view_t view;
    int64_t   *ids;
    int        n;
} lib_list_t;

typedef struct {
    int64_t  id, album_id, artist_id;
    char     path[1024];   /* a CUE track's: its file's, and which part (library/cue.h) */
    char     title[256], artist[256], album[256];
    int      disc, track, year;
    char     codec[8];
    uint32_t sample_rate, duration_ms;
    uint8_t  bits, channels;
} lib_track_t;

/* A scan's progress. First, while the music folder is listed: path "looking",
 * done songs found so far (total 0), then perhaps path "checking", done files
 * looked up one by one (total 0); both a few times a second at most. Then
 * done of total songs read (path: the one now); path
 * "albums": the albums and artists being sorted; "sorting": done of total
 * songs gone through in that step; "working": the rest of it, done a number
 * that goes up while the database is at work (total 0); "indexes": a
 * first scan's indexes being built (no count); then, for covers,
 * total < 0: done albums looked at of -total - 1 (0: not known); path "done":
 * finished. */
typedef void (*lib_progress_cb)(int done, int total, const char *path, void *ctx);

library_t *library_open(const char *db_path, const char *art_dir);
/* A library from an older version, which library_open() brings up to date
 * (on a big one, a while: 50,000 songs, ~40 s on the H2): about how many songs
 * it has (its highest song id, read at once); 0 if it's up to date, new, or
 * not there. */
int64_t library_upgrade_needed(const char *db_path);
/* Called as an upgrade in library_open() goes (done of total steps; on the
 * thread that opens it). NULL: none. */
void library_set_upgrade_progress(void (*cb)(int done, int total, void *ctx), void *ctx);
/* Called by library_open() just before it changes a database's schema: an
 * upgrade from `from`, or 0 for a new database (made at this version). The
 * player's own (device/updates.c) notes it in an update's player-new mark:
 * once a new player has begun this, the player before it is never put back
 * (S90fathom), as it would open a library it can't read. NULL: none. */
void library_set_before_upgrade(void (*fn)(int from));
/* A second connection to an open library's file, for reading on another
 * thread (a big Shuffle all's order is built on one): read only, and
 * nothing upgraded, built or prepared, as a scan may be filling the file;
 * lists, Shuffle all's songs and searches (library_list,
 * library_shuffle_tracks, library_search) can be read through it. Used by
 * one thread at a time (it has no lock of its own: SQLITE_OPEN_NOMUTEX).
 * Closed with library_close. NULL if it can't open. */
library_t *library_open_reader(const library_t *of);
void       library_close(library_t *lib);
/* Hands back the database cache's memory (read again from the card as needed):
 * with the screen off, nothing browses for a while. */
void       library_release_memory(library_t *lib);

/* Scan `root` (read-only): add new/changed files, drop missing ones, rebuild albums,
 * artists, playlists and the art cache. Returns the number of tracks, or -1 on error.
 * Its writes go in short transactions: another connection's wait a fraction of
 * a second at most, and a scan that finds nothing new writes nothing. */
int library_scan(library_t *lib, const char *root, lib_progress_cb cb, void *ctx);
/* The music folder is on FAT32 partition `dev` mounted at `mount`: scans first
 * read its FAT directly to tell quickly that nothing changed (fatwalk.h). */
void library_set_fast_walk(library_t *lib, const char *dev, const char *mount);
/* The next scan (only) leaves the covers for the scan after it: a first scan
 * on its screen ends when the songs, albums and artists are in, and the
 * covers (its longest step) are found in the background while the library is
 * already in use (library_needs_art() says they're owed). */
void library_scan_defer_art(library_t *lib, int on);
/* Where what's being read is noted, so a file that kills the player isn't read
 * again at every start (a folder in RAM: /tmp on the H2; NULL or "": no notes).
 * A scan notes each song before its tags are read and each album before its
 * cover is made, and sets aside the one a note was left for. For work of the
 * player's own (levelling): library_trying(what, &fd, text) before each item
 * (fd -1 at first), library_trying_done after the run, and at the next run
 * library_trying_left(what, ...) gives the item it died on (1, and forgets it).
 * library_set_trying_keep names a folder on the card as well: a run ("tags",
 * "cover", "level") leaves a mark there while it lasts, so one the H2 itself
 * went down in (a reset: the RAM's notes lost) is known at the next start, and
 * that run notes each item on the card before reading it. */
void library_set_trying_dir(const char *dir);
void library_set_trying_keep(const char *dir);
void library_trying(const char *what, int *fd, const char *text);
void library_trying_done(const char *what, int *fd);
/* A pause in a run (a scan between two rounds of songs, its listing next):
 * no item is noted and the run's mark on the card goes (a stop now isn't an
 * item's), but a careful run (library_set_trying_keep) stays careful */
void library_trying_pause(const char *what, int *fd);
int  library_trying_left(const char *what, char *out, size_t cap);
/* The helper that reads files for a scan (library/reader.h: set with
 * reader_set_helper): the one request it serves, for the program that is the
 * helper when started with --reader (the player's, a test's) to give to
 * reader_serve. */
int library_reader_do(int op, const char *path, unsigned char **out, size_t *len);
/* (the library's own requests are numbered below this: a program that wraps
 * library_reader_do to add its own starts here) */
#define LIBRARY_READER_OPS_END 100
/* What a helper may take for one file now (kB over what it has; 0: no limit),
 * and whether that is too little to conclude anything from a failure (see
 * rd_budget in library.c) */
long library_reader_budget(int *is_short);
/* (tests: seconds between two reports of "looking", "checking", "sorting" and "working"; 0.25) */
void library_test_progress_every(double s);
/* (tests: the memory the helper is given for a file, in kB; -1: what the system has) */
void library_test_reader_budget(long kb);
/* Tracks the last scan added, changed or dropped (0: the library is as it was). */
int library_scan_changes(const library_t *lib);
/* The next scan reads again the files none could read (library_unread): a
 * scan otherwise leaves such a file alone until it changes. For a scan the
 * user asks for (Rescan). Those a reader stopped on are tried again only when
 * a helper does the reading (reader.h). */
void library_scan_retry_unread(library_t *lib, int on);
/* The music files the scans couldn't read (damaged ones, and those set aside
 * because the player stopped while reading them): how many, and the i-th's
 * path, in order (0; -1: no such one). */
int library_unread_count(library_t *lib);
int library_unread(library_t *lib, int i, char *path, size_t cap);
/* How the last scan listed the music folder: 1 the quick FAT listing, 0 the
 * slow walk through the kernel. */
int library_scan_quick(const library_t *lib);
/* How many music files' names the last scan held in memory: all of them on a
 * first scan, only the new and changed ones afterwards (the rest are ticked
 * off against a table of the library's files as the folder is listed). */
int library_scan_held(const library_t *lib);
/* The most the last scan's lists of files held at once, in bytes: the
 * entries, their names, and the table of the library's files they are ticked
 * off against (counted as they're made, the same way on the Mac as on the H2:
 * tools/fathom-scan prints it). Its largest moment is the end of the listing. */
long library_scan_peak(const library_t *lib);
/* The rounds the last scan read its songs in, past the first: its listing was
 * held to a size (library.c, struct listcut). 0: all at once. */
int library_scan_rounds(const library_t *lib);
/* (tests) the scan stopped (library_cancel) just as round `round` ends, its
 * songs written; 0: never */
void library_test_cancel_round(int round);
/* (tests) the files whose tags the last scan read */
int library_test_tags_reads(void);
/* (tests) round `round`'s listing fails to note the files whose path has
 * `part` (as if out of memory: the listing marked failed); NULL: none */
void library_test_push_fail(const char *part, int round);
/* (tests) a scan stopped just after it merged compilations (comp_merge) */
void library_test_stop_after_comp(int on);
/* (tests) 0: every file held by name, as scans did before */
void library_test_known(int on);
/* (tests) what a listing may hold, in kB, before the scan reads its songs in
 * rounds (library.c, struct listcut); 0: what the system has (the memory
 * available less 3 MB, 256 to 4096 kB: list_budget) */
void library_test_list_budget(long kb);
/* (tests) what the system has available, in kB, as the listing looks at it
 * (/proc/meminfo's MemAvailable: mem_available_kb); NULL: that */
void library_test_mem_available(long (*fn)(void));
/* How the last scan rebuilt albums, artists and folders: 0 not at all
 * (nothing changed), 1 only where songs changed, 2 all of them. */
int library_scan_groups(const library_t *lib);
/* tests: albums, artists and folders rebuilt from every song, as a scan's
 * full rebuild does */
void library_test_rebuild_groups(library_t *lib);
/* tests: the groups rebuilt a statement a track for everything, as before the
 * shortcuts that leave out what the track before has written (1), or with them (0) */
void library_test_groups_plain(int on);
/* Tests: compilations without the flag not looked for (a library from before they were). */
void library_test_no_comp_merge(int on);
/* (tests) 0: a first scan makes its groups afterwards, all at once, as it did before (1: as each song is added) */
void library_test_groups_direct(int on);
/* tests: what reads the FAT (NULL: fatwalk(), fatwalk.h) */
typedef int (*lib_fatwalk_fn)(const char *dev, const char *mount, const char *rel,
                              int (*cb)(const char *path, int64_t mtime, int64_t size, void *ctx), void *ctx);
void library_test_fatwalk(lib_fatwalk_fn fn);
/* tests: from how many files a scan of an empty library loads in bulk (0: the usual 1000) */
void library_test_bulk_min(int files);
/* Stop a scan running on this library (from another thread): it returns -1.
 * Nothing is dropped; the tracks it had read are kept, and the next scan
 * puts them in their albums, playlists and search. */
void library_scan_cancel(library_t *lib);

int  library_list(library_t *lib, lib_view_t view, int64_t parent, lib_list_t *out);
void library_list_free(lib_list_t *l);
/* Smart playlists (LIB_SMART's parent): lists Fathom keeps itself.
 *   Never played          never played nor skipped, by album
 *   On repeat             played 2 times or more in the last 30 days (the play log), the most first; 50
 *   Not heard in a while  played, but not in the last 90 days, longest ago first; 200
 *   Forgotten favourites  favourites not played in the last 60 days, longest ago first; 100
 *   Often skipped         skipped early 2 times or more, the most first; 100 */
enum { LIB_SMART_NEVER = 1, LIB_SMART_REPEAT, LIB_SMART_NOT_HEARD, LIB_SMART_FORGOTTEN, LIB_SMART_SKIPPED,
       LIB_SMART_N };
const char *library_smart_name(int which);

/* An artist's songs on one album (LIB_CREDIT_TRACKS), by disc and track. */
int  library_list_credit_tracks(library_t *lib, int64_t artist_id, int64_t album_id, lib_list_t *out);
/* An artist's songs, album by album: credited, every song they're credited on
 * (Artists); else every song on the albums they're the album artist of
 * (Album artists). Returns how many, or -1. */
int  library_artist_tracks(library_t *lib, int64_t artist_id, int credited, lib_list_t *out);
/* How many albums an artist has as album artist, and is credited on. */
void library_artist_counts(library_t *lib, int64_t artist_id, int *nalbums, int *ncredit_albums);
/* Album lists whose rows show the album artist on the right, not the year:
 * where the list isn't one artist's already, and the year isn't its order
 * (an artist's albums, the ones they're credited on, keep the year). */
static inline int library_row_shows_artist(lib_view_t v)
{
    return v == LIB_ALBUMS || v == LIB_RECENT_ADDED || v == LIB_GENRE_ALBUMS || v == LIB_YEAR_ALBUMS ||
           v == LIB_COMPOSER_ALBUMS || v == LIB_FAV_ALBUMS;
}
/* Whether those rows show the artist (on, by default) or the year. */
void library_set_album_artists(library_t *lib, int on);
/* Text for one row: main label and right-hand metadata (year, album artist,
 * duration, count). */
int  library_row(library_t *lib, lib_view_t view, int64_t id,
                 char *main, size_t main_cap, char *meta, size_t meta_cap);
/* ...and where its title ends in main (*title_len), when the row's artist follows it
 * there ("Title · Artist": a list of songs by several artists); 0 when none does */
int  library_row_split(library_t *lib, lib_view_t view, int64_t id,
                       char *main, size_t main_cap, char *meta, size_t meta_cap, size_t *title_len);
int  library_track(library_t *lib, int64_t id, lib_track_t *t);
/* What Now Playing may show of a song beyond lib_track_t: its album's artist, its
 * genre and composer, as the lists name them ("" when it has none), and its
 * file's size in bytes (0: not known). Asked once per song played, not per
 * frame. 0, or -1 (no such song; out is then empty). */
typedef struct {
    char album_artist[256], genre[128], composer[256];
    int64_t size;
} lib_track_more_t;
int  library_track_more(library_t *lib, int64_t id, lib_track_more_t *out);
/* A path track `id` had before a scan found it moved or renamed (it keeps its
 * id): the k-th (from 0) into path; 0, or -1 when there is no k-th. */
int  library_track_old_path(library_t *lib, int64_t id, int k, char *path, size_t cap);
int  library_album_name(library_t *lib, int64_t album_id, char *out, size_t cap);
int  library_artist_name(library_t *lib, int64_t artist_id, char *out, size_t cap);
/* Tracks read before tags added later (the composer, a CUE sheet in the
 * tags): a scan reads just those from them, once. 1 if there are any. */
int  library_needs_tags(library_t *lib);
/* Albums whose cover no scan has looked at: since covers could come from more
 * places (FLAC pictures of any type, other tracks, a disc's album folder, big
 * images), or at all (a scan's cover pass cut short by a stop or a restart,
 * which goes through albums in the order they were added: the last ones were
 * left without, until something else made a scan run). One background scan
 * finds theirs. */
int  library_needs_art(library_t *lib);
/* Cover files from before the covers' store (0.15.1 and older: a file per
 * album and size) are still in the art folder: one background scan moves them
 * into it. They're read from where they are meanwhile. */
int  library_art_legacy(library_t *lib);
/* The last scan stopped before it was done (the H2 switched off, USB drive
 * mode, a restart): tracks it had read may have no album, artist or search
 * entry yet, and files it hadn't reached are missing. One background scan
 * finishes it. */
int  library_scan_unfinished(library_t *lib);
/* This database's identity: a random number (1 to 2^62) made with it and kept in it,
 * the same for every connection and across restarts and scans, and another for a
 * database made again (deleted, or set aside as damaged and rebuilt). Track ids are
 * the database's own, so whatever keeps them outside it (the queue's file) can keep
 * this beside them and know whether they are still this library's ids. A database
 * from before it has one made the first time it's asked. 0: it can't be read or
 * made (a read-only connection on a database that has none yet). */
int64_t library_identity(library_t *lib);
/* A scan is due for compilations (an updated library's songs to read again for the
 * compilation flag, or its compilations without it to look for): once, after an update. */
int  library_comps_pending(library_t *lib);
/* After a stop that wasn't clean (a power cut): library_check() reads the
 * whole database through (SQLite's quick_check: seconds; a background
 * connection's job): 0 sound, -1 damaged. A check that couldn't be made (no
 * memory at that moment, the card not answering) is 0 too: it says nothing
 * about the file, and "damaged" sets the library aside and reads the whole
 * card again. library_scan_distrust() makes the
 * next scan compare every file again, not trust the last one's word that
 * nothing changed. library_import_counts() brings plays, skips, favourites,
 * resume places and the play log over from another library file (one set
 * aside as damaged), by path, as far as it can still be read: how many songs
 * got some, -1 if it can't be read at all. */
/* A library file that can't be used moved aside (PATH.bad, with its log), its
 * plays owed to the new one (a mark beside it, kept across restarts; an old
 * file still owed is not written over). library_import_owed(): after a scan
 * that finished, brings them over once (library_import_counts) and clears
 * the mark: how many songs got some, 0 if nothing is owed or not yet.
 * library_file_damaged(): 1 if the file is not a database any more, 0 if it
 * is or that can't be told just now. */
void library_set_aside(const char *db_path);
int  library_import_owed(library_t *lib);
int  library_file_damaged(const char *db_path);
int  library_check(library_t *lib);
void library_test_check_fails(int sqlite_rc);   /* (tests: the next check's own query ends with this) */
void library_test_against_fails(int at_row);        /* (tests: the fast walk's check against the library stops at this row; 0: not) */
void library_test_scan_lookups_fail(int on);    /* (tests: a scan's lookups in the library all fail, as on a card not answering) */
void library_test_groups_fail(int at_step);     /* (tests: the groups' passes over the songs fail from this step on, counted from now; -n: at step n only; 0: not) */
void library_test_playlists_fail(int at_step);  /* (tests: this step of a scan's matching and writing of playlists fails, counted from now; 0: none) */
void library_scan_distrust(library_t *lib);
int  library_import_counts(library_t *lib, const char *old_db);
/* No songs at all (a fresh install, or nothing copied yet). */
int  library_empty(library_t *lib);
/* Which writing the songs' names are in (library/scripts.h), counted over the
 * whole library: for offering the character packs that draw them. One pass
 * over the songs' titles, artists and albums (not for the thread that draws:
 * a second or two for 50,000 songs on the H2). 0; -1: it couldn't be read
 * through, and out says nothing. */
int  library_scripts(library_t *lib, lib_scripts_t *out);
/* How many songs a smart playlist has (what library_list(LIB_SMART, which)
 * would list), counted without listing them: Playlists' counts. */
int  library_smart_count(library_t *lib, int which);
/* As many as library_list(lib, view, parent) would give, without making the
 * list (-1: no such view, or it couldn't be counted). */
int  library_count(library_t *lib, lib_view_t view, int64_t parent);
/* VACUUM: the database rewritten tight (a first scan leaves it fragmented,
 * which makes reading it about half as fast). Takes the write lock. It needs
 * about twice the database free on the card (SQLite's temporary copy, in
 * SQLITE_TMPDIR, and the write-ahead log, emptied afterwards): 0 done, -2 not
 * enough room (nothing done), -1 failed. */
int  library_compact(library_t *lib);
/* Each query a person waits on (the lists, smart playlists, Shuffle all, the
 * start's checks), its plan looked at: how many read the whole tracks table or
 * sort its rows, beyond the few allowed; each one found (allowed ones too) to
 * report, if not NULL. test_scan keeps it at 0. */
int  library_check_plans(library_t *lib, FILE *report);
/* The songs under a row of LIB_GENRES, LIB_COMPOSERS or LIB_YEARS (id: as the
 * list has it), album by album; or of LIB_FOLDER (id: a folder's, 0 the top),
 * the folders in it too; or every song of a kind of favourite (LIB_FAVOURITES,
 * LIB_FAV_ALBUMS, LIB_FAV_ARTISTS, LIB_FAV_PLAYLISTS; id unused), in the order
 * their lists have them, each song once. How many, or -1. */
int  library_group_tracks(library_t *lib, lib_view_t view, int64_t id, lib_list_t *out);
/* A composer's tracks on one album (LIB_COMPOSER_TRACKS). */
int  library_list_composer_tracks(library_t *lib, int64_t composer_id, int64_t album_id, lib_list_t *out);
/* Names for screens' titles: 0, or -1 if there's no such one. A folder id of 0
 * is the top folder. */
int  library_genre_name(library_t *lib, int64_t id, char *out, size_t cap);
int  library_composer_name(library_t *lib, int64_t id, char *out, size_t cap);
int  library_folder_name(library_t *lib, int64_t id, char *out, size_t cap);
int  library_playlist_name(library_t *lib, int64_t playlist_id, char *out, size_t cap);
int64_t library_album_artist(library_t *lib, int64_t album_id);   /* 0 if unknown */

/* Covers' previews: each album's list cover at LIB_TINY x LIB_TINY (RGB565), for a
 * list to draw while the wheel spins too fast for covers to be read. The whole
 * file in memory (library_tiny_load: mapped read only, library_tiny_free lets it go; 0, 1: none made yet,
 * -1: it can't be read; at most LIB_TINY_MAX_BYTES), an album's preview from it (library_tiny_get: 0 if it
 * has one). Written with each cover; for covers made before, library_tiny_build
 * makes them from the covers stored, `count` albums a call from *next (1 when all
 * are done, and library_tiny_built says so of a file loaded after). Pure file
 * reads and writes: another thread may call them. */
#define LIB_TINY 6
#define LIB_TINY_SLOT (4 + LIB_TINY * LIB_TINY * 2)
#define LIB_TINY_MAX_BYTES (1u << 20)
int library_tiny_load(library_t *lib, unsigned char **buf, size_t *len);
void library_tiny_free(unsigned char *buf, size_t len);   /* (what library_tiny_load gave: mapped) */
int library_tiny_get(const unsigned char *buf, size_t len, int64_t album_id, uint16_t *px);
int library_tiny_built(const unsigned char *buf, size_t len);
int library_tiny_build(library_t *lib, int64_t *next, int count);

/* Cached cover art for an album as RGB565 (size*size*2 bytes). 0 if present. */
int library_art(library_t *lib, int64_t album_id, int size, uint16_t *pixels);
/* ...asked of the card ahead, without waiting (the kernel reads it into its
 * cache): the rows a list is about to show, so the wheel doesn't wait on the
 * card for each new one (~10 ms a row on the H2) */
void library_art_ahead(library_t *lib, int64_t album_id, int size);

/* Covers found online (net/coverfind.h), kept on the card in their own folder
 * (fathom/covers), never beside the music: an album's as KEYHASH.jpg, with
 * KEYHASH.over when it was picked over the album's own cover (it stays ahead
 * of it); KEYHASH.none when one that filled a gap was removed (not looked for
 * again unless asked). Set once, for every library handle. */
void library_set_found_covers(const char *dir);
/* Where album `key`'s is: ext "jpg", "over" or "none". 0, or -1 (no folder set). */
int  library_found_cover_path(const char *key, const char *ext, char *out, size_t cap);
/* Where an album's cover came from */
enum { LIB_COVER_UNKNOWN, LIB_COVER_OWN, LIB_COVER_NONE, LIB_COVER_FOUND, LIB_COVER_PICKED };
int  library_album_cover(library_t *lib, int64_t album_id);
/* An album as a cover search needs it */
typedef struct {
    int64_t id;
    char key[512];
    char title[256], artist[256];   /* its album artist ("Various Artists": a compilation) */
    int year;                       /* 0: unknown */
} lib_album_t;
int  library_album_info(library_t *lib, int64_t album_id, lib_album_t *out);
/* Every album no cover was found for (malloc'd into *out): how many, or -1. */
int  library_albums_without_cover(library_t *lib, lib_album_t **out);
/* A found cover (its file already in the folder) as the album's: its
 * thumbnails (LIB_ART_LARGE and LIB_ART_SMALL squares, RGB565) written. Over
 * a cover of its own (or one picked before): picked, ahead of its own from
 * now on; otherwise found, filling the gap. 0, -1. */
int  library_store_found_cover(library_t *lib, int64_t album_id, const uint16_t *large, const uint16_t *small);
/* The album's found cover removed: one picked over its own goes back to its
 * own; one that filled a gap leaves no cover (and is marked: KEYHASH.none). 0, -1. */
int  library_remove_found_cover(library_t *lib, int64_t album_id);
/* A track's album (its cover in Songs): the id, 0 if unknown. */
int64_t library_track_album(library_t *lib, int64_t track_id);
/* An image file's contents (JPEG, PNG) as a square cover, centre-cropped, as
 * RGB565 (size*size*2 bytes): a radio station's. 0 if decoded. */
int library_art_decode(const unsigned char *enc, size_t len, int size, uint16_t *pixels);
/* The same as a banner, w x h (RGB565), for a picture that isn't a cover (an
 * artist's): cut to that shape (a tall one from near its top, a wide one from
 * its middle), and from row fade_from down fading into bg (0xRRGGBB), which
 * its last row is (dithered as a cover is, less and less down the fade). 0, -1. */
int library_art_decode_banner(const unsigned char *enc, size_t len, int w, int h, int fade_from, uint32_t bg,
                              uint16_t *pixels);
/* A radio station's logo (JPEG, PNG) at both sizes, whole inside each square
 * with white around it and under its transparent parts, not cropped: small
 * (LIB_ART_SMALL) always, large (LIB_ART_LARGE) too unless it's NULL. A
 * picture under LIB_LOGO_SHARP_MIN on its short side (a favicon) isn't blown
 * up for the large one: it is drawn sharp in the middle, at a whole number of
 * times its size (up to half the square), on its own corners' colour.
 * *short_side (may be NULL): the picture's shorter side as decoded, which is
 * its own when that's under LIB_ART_LARGE * 3 / 2 (a bigger one is shrunk no
 * further than that), so the caller can tell one too small to show large.
 * Stricter limits than a cover's: 512 KB, 400,000 pixels decoded. 0 if decoded. */
#define LIB_LOGO_SHARP_MIN 68
int library_logo_decode(const unsigned char *enc, size_t len, uint16_t *large, uint16_t *small, int *short_side);
/* The same from pixels already decoded (w x h, 3 bytes each: red, green, blue;
 * 1,024 a side at most): an icon out of an .ico file (net/radioicon.c). 0, -1 */
int library_logo_rgb(const unsigned char *rgb, int w, int h, uint16_t *large, uint16_t *small);
/* The same from an image file, at both sizes (LIB_ART_LARGE and LIB_ART_SMALL
 * squares): read from where it is, a JPEG or a PNG of any size without its
 * encoded bytes held in memory (a podcast's cover). 0 if decoded. */
int library_art_decode_file(const char *path, uint16_t *large, uint16_t *small);

/* All tracks in shuffle form (ids in shuf_track_t.id). Caller frees *out.
 * An album's songs come in the album view's order (LIB_ALBUM_TRACKS: disc,
 * track, path), each one's place there as its track (from 1), disc 0. */
int library_shuffle_tracks(library_t *lib, shuf_track_t **out);
/* The same in an array with room for *room songs at least, and for every
 * song, made that size from the start (no copies of it as it grows); *room
 * set to the room it has: for library_shuffle_in_order, which needs room for
 * every song named. */
int library_shuffle_tracks_room(library_t *lib, shuf_track_t **out, int *room);
/* rows[0..na) (from library_shuffle_tracks; room for `room` >= n, na) put
 * in the order of ids[0..n), in place: rows[i] the row of ids[i], a song
 * named twice the same row twice, one not among them its id and an album
 * and an artist of its own. No second copy of every song's row (1.6 MB more
 * with 50,000 songs at Shuffle all's peak). n, or -1 (no memory: the rows
 * as they were). */
int library_shuffle_in_order(shuf_track_t *rows, int na, int room, const int64_t *ids, int n);
/* The n tracks ids[] in shuffle form, out[i] for ids[i] (one that's gone: its
 * id and nothing else): for shuffling an album or a playlist without reading
 * every song of the library. Works are found among these songs; a song's
 * track is its place among these songs of its album, in the album view's
 * order (disc 0). n, or -1. */
int library_shuffle_tracks_for(library_t *lib, const int64_t *ids, int n, shuf_track_t *out);
/* The highest track id (about how many songs there are, at no cost: no count). 0: none. */
int64_t library_top_track(library_t *lib);
/* The track with this id, or the next one there is after it (0: none): a song taken at random. */
int64_t library_track_from(library_t *lib, int64_t id);
/* Playback history for freshness and "most played". */
void library_played(library_t *lib, int64_t track_id, int skipped_early, int64_t now);
/* The same, written by a thread of the library's own through its own
 * connection to the file: the caller (the UI's thread, at a song's end) goes
 * on at once, and reads the play once it is in. library_plays_wait: until
 * every play given so far is written (library_close does it for its file). */
void library_played_later(library_t *lib, int64_t track_id, int skipped_early, int64_t now);
/* The same with what was heard of it (ms; -1: not known), for scrobbling: a
 * play that counts (library_scrobble_counts) is kept for the services that
 * want plays (library_scrobble_want) too. */
void library_played_heard(library_t *lib, int64_t track_id, int skipped_early, int64_t now, int64_t heard_ms);
void library_plays_wait(void);

/* ---- Scrobbling: plays kept for ListenBrainz and Libre.fm (net/scrobble.h) ----
 * services: a bit for each service signed in (0: none, nothing kept); from
 * then on a play that counts is kept for each of them, until it's taken.
 * clock_sure: 1 when the wall clock is known right (the network gave it
 * since the start), at each play; NULL: never. */
void library_scrobble_want(unsigned services, int (*clock_sure)(void));
/* Whether a play counts as a scrobble (Last.fm's rule): a song of 30 s or
 * more, heard for half of it or for 4 minutes. */
int library_scrobble_counts(int64_t duration_ms, int64_t heard_ms);
/* This start's id (the kernel's boot id) and the monotonic clock (s), which
 * plays kept are dated by until the time is known. */
const char *library_scrobble_boot(void);
int64_t library_scrobble_mono(void);
typedef struct {
    int64_t id, at;            /* at: when it started (UTC s) */
    char artist[256], title[256], album[256], album_artist[256];
    int track, duration_s;
} lib_scrobble_t;
/* The time is known now (UTC s, with the monotonic clock's reading): this
 * start's plays dated while it wasn't are dated again. How many, or -1. */
int library_scrobble_fix(library_t *lib, int64_t now, int64_t mono);
/* Up to max of the oldest plays the service hasn't taken yet: n, or -1. */
int library_scrobble_take(library_t *lib, unsigned service, lib_scrobble_t *out, int max);
/* The service has taken these (or turned them away for good). 0, -1. */
int library_scrobble_done(library_t *lib, unsigned service, const int64_t *ids, int n);
/* A connection of its own to the library's file, for the scrobbles' worker
 * (the plays and their queue only: library_scrobble_*; library_close). */
library_t *library_open_side(const char *db_path);
/* Every play kept for the service let go (signed out). 0, -1. */
int library_scrobble_forget(library_t *lib, unsigned service);
/* How many plays wait for the service, or -1. */
int library_scrobble_count(library_t *lib, unsigned service);

/* Your own playlists: M3U8 files in a folder of their own (fathom/playlists on
 * the card, never the music folder), scanned with the music and editable on the
 * player. Entries are written relative to the playlist, with #EXTINF lines. */
void    library_set_playlist_dir(library_t *lib, const char *dir);
int     library_playlist_writable(library_t *lib, int64_t playlist_id);
int64_t library_playlist_create(library_t *lib, const char *name);   /* 0 on failure */
int     library_playlist_add(library_t *lib, int64_t playlist_id, const int64_t *tracks, int n);
int     library_playlist_remove(library_t *lib, int64_t playlist_id, int pos);
/* The same, only if `track` is still at pos (a scan that read the file again
 * meanwhile can move the songs): 1 if it isn't, nothing removed. */
int     library_playlist_remove_track(library_t *lib, int64_t playlist_id, int pos, int64_t track);
int     library_playlist_move(library_t *lib, int64_t playlist_id, int pos, int dir);
/* A move of a song while it is being moved with the wheel: the rows only, the file
 * written by library_playlist_save when the move ends (OK, Back, the screen left).
 * Until then the playlist is noted as unsaved in the library, and any other edit
 * writes it first. library_playlist_save: 0, also when nothing waits; -1: it
 * couldn't be written (still noted). */
int     library_playlist_move_rows(library_t *lib, int64_t playlist_id, int pos, int dir);
int     library_playlist_save(library_t *lib);
int     library_playlist_delete(library_t *lib, int64_t playlist_id);
int     library_playlist_rename(library_t *lib, int64_t playlist_id, const char *name);   /* and its file */
int     library_playlist_count_writable(library_t *lib);
int     library_playlist_missing(library_t *lib, int64_t playlist_id);   /* its entries not in the library */
void    library_playlist_new_name(library_t *lib, char *out, size_t cap);   /* "Playlist N": one no playlist has */

/* Search: one list, the names closest to what was typed first, whatever they
 * are (case and accents ignored). A word followed by a space is a whole
 * word; the last one is still being typed, and may be the start of one.
 * How close, best first (library_search_tier):
 *   1  the name is what was typed ("exodus": Exodus)
 *   2  it starts with it ("in the": In the Night; a leading The passed over)
 *   3  it has it, the words together and in order (Compton's in the House)
 *   4  it has all the words, somewhere (The Beast in Me)
 * and, only when fewer than LIB_SEARCH_FEW names are that close, after them:
 *   5  its words only begin that way ("dav mat": Dave Matthews Band; "in the":
 *      ...and the Infinite Sadness)
 *   6  the words are split between its name and its artist's or album's, one
 *      of them at least in its own name and not its artist's ("marley
 *      exodus": the album and the songs called Exodus; an artist's name alone
 *      never lists their albums and songs)
 * Within one: artists, then albums, then songs, each in its list's order. Up
 * to LIB_SEARCH_MAX in all. */
#define LIB_SEARCH_MAX 40
#define LIB_SEARCH_FEW 5
enum { LIB_HIT_ARTIST, LIB_HIT_ALBUM, LIB_HIT_SONG };
typedef struct { int kind; int64_t id; int tier; } lib_hit_t;
typedef struct {
    lib_hit_t *hits;       /* in the order shown */
    int n;
    int64_t *songs;        /* the songs among them, in that order (what choosing one plays) */
    int n_artists, n_albums, n_songs;
    int failed;            /* the library couldn't be read (busy, short of memory) twice
                            * running: nothing given, rather than a list short of some */
} lib_search_t;
int  library_search(library_t *lib, const char *query, lib_search_t *out);   /* how many */
/* A search on lib stops, finding nothing, once *now isn't gen (a newer one
 * asked: read without a lock, from another thread). NULL: never. */
void library_search_stop_on(library_t *lib, const unsigned *now, unsigned gen);
/* (tests) 0: a search reads every song's key, as before; 1: the closest songs
 * from their key's range first, and no more when they're enough */
void library_test_search_ranges(int on);
void library_test_search_stop_after(int n);
void library_test_search_fail(int at, int times);
void library_test_search_counts(int *by_ranges, int *stopped_in_ranges);
/* (tests) 0: Songs and Never played read a row a step, as before; 1: their
 * ids collected in one step */
int library_test_list_one(int on);   /* (and the lists read in one step so far) */
void library_search_free(lib_search_t *r);
/* How close a name is to what was typed: 1..6 as above, 0 not at all. words:
 * folded (text_search_fold), n of them; last_whole: the last one is a whole
 * word too (a space was typed after it); artist, album: NULL for an artist
 * (found by the name alone), an album has no album. (Exposed for tests.) */
int  library_search_tier(const char *name, const char *artist, const char *album, const char *const *words, int n,
                         int last_whole);

/* Favourites. */
void library_set_favourite(library_t *lib, int64_t track_id, int on);
int  library_favourite(library_t *lib, int64_t track_id);
/* Favourite albums, artists and playlists, each its own list (Favourites > Albums,
 * Artists, Playlists; songs: library_set_favourite): kept by what stays across rescans
 * and a rebuilt library (an album's key, its album artist and title; an artist's key; a
 * playlist's file), so a favourite album found again by a rescan is still one. */
typedef enum { LIB_FAV_ALBUM = 1, LIB_FAV_ARTIST = 2, LIB_FAV_PLAYLIST = 3 } lib_fav_t;
/* Mark or unmark: 0, or -1 (no such album, artist or playlist; it couldn't be written). */
int  library_set_fav(library_t *lib, lib_fav_t kind, int64_t id, int on);
/* 1 if it's a favourite, 0 if not (or there's no such item). */
int  library_fav(library_t *lib, lib_fav_t kind, int64_t id);

/* Volume levelling (ReplayGain 2.0, -18 LUFS). Each track's gain comes from
 * its tags (at scan time) or is measured later (fathom-player, in the
 * background while charging): */
typedef struct {
    int   state;                  /* 1 = from tags, 2 = measured, 3 = couldn't */
    float track_gain, track_peak; /* dB; 0..1 of full scale */
    int   has_album;              /* album gain tagged */
    float album_gain, album_peak;
} lib_rg_t;
int   library_rg_next(library_t *lib, int64_t *id, char *path, size_t cap);   /* 0 if one is left */
void  library_rg_store(library_t *lib, int64_t id, const lib_rg_t *rg);
void  library_rg_progress(library_t *lib, int *done, int *total);
/* The linear factor to play a track at: its own gain, or with `album` its
 * album's; held below what would clip; 1.0 if not known yet. */
float library_rg_gain(library_t *lib, int64_t id, int album);

/* Where a long file was left (audiobooks, mixes): 0 = start. */
void     library_set_resume(library_t *lib, int64_t track_id, uint32_t ms);
uint32_t library_resume(library_t *lib, int64_t track_id);

/* How a name sorts in the library's lists (lower case, accents off Latin letters, leading
 * punctuation skipped; strip_the: a leading "the " too, as albums, artists and folders):
 * the fast-scroll letter is its first */
void library_sort_key(const char *name, int strip_the, char *out, size_t cap);

#endif
