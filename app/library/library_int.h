/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* What the library's own files share (library.c and the library_*.c cut out
 * of it): the library itself, and the small helpers they all use. Nothing
 * outside app/library includes this: library.h is the library's face. */
#ifndef FATHOM_LIBRARY_INT_H
#define FATHOM_LIBRARY_INT_H

#include <sqlite3.h>

#include "library/artdec.h"
#include "library/library.h"

struct library {
    sqlite3 *db;
    void *search_run;       /* the search under way (search_keep) */
    void *list_run;         /* the list being read in one step (list_put) */
    const unsigned *search_stop;   /* a search stops once *search_stop isn't search_gen (library_search_stop_on) */
    unsigned search_gen;
    int no_album_artists;   /* album rows show the year, not the artist (library_set_album_artists) */
    char art_dir[1024];
    sqlite3_stmt *row_album, *row_artist, *row_credited, *row_track, *track_full, *album_name, *artist_name;
    sqlite3_stmt *row_playlist, *row_pl_track, *row_plays, *track_album, *playlist_name;
    sqlite3_stmt *row_genre, *row_composer, *row_year, *row_folder, *genre_name, *composer_name, *folder_name;
    sqlite3_stmt *artist_counts, *album_info, *unread_at;   /* (asked per row drawn: not compiled each time) */
    char pl_dir[1024];      /* your own playlists ("" = none) */
    int scan_changes;       /* tracks the last scan added, changed or dropped */
    volatile int cancel;    /* library_scan_cancel(): stop the scan in progress */
    char fw_dev[64], fw_mount[256];   /* library_set_fast_walk(): the music folder's FAT partition */
    int art_fd[2];          /* the covers' store: large.pack, small.pack (-1: not open) */
    int art_legacy;         /* a cover file per album and size (before the store) may still be in art_dir */
    int tiny_fd;            /* covers' previews, 6x6 (tiny.pack; -1: not open) */
    int quick;              /* the last scan's listing was the fast walk's */
    int scan_held;          /* files whose names the last scan held in memory (library_scan_held) */
    long scan_peak;         /* the most its lists held, bytes (library_scan_peak) */
    int scan_rounds;        /* the listings it read its songs in, past the first (library_scan_rounds) */
    int plays_trimmed;      /* the play log's year-old entries removed since it was opened (library_played) */
    int fw_bad;             /* ...and named a new file that isn't there: the scan stops, and walks the folder instead */
    int bulk;               /* a first scan in progress with the tracks' indexes set aside (bulk_begin) */
    int defer_art;          /* library_scan_defer_art: the next scan leaves the covers to the one after */
    int art_later;          /* this scan left a cover unmade for want of memory: the next looks again */
    int retry_unread;       /* library_scan_retry_unread: the next scan reads again the files none could read */
    int groups_how;         /* library_scan_groups() */
    char db_path[1024];     /* the database's file, as opened (library_played_later opens it again) */
    int plays_conn;         /* this connection is the plays' own (PW.conn) */
    int reader;             /* a second connection, for reading on another thread (library_open_reader) */
};

/* user_version: what the database has been brought up to. 5: every column,
 * table and index below is there and the one-off upgrades are done, so
 * later opens (a background scan's, levelling's: each a connection of its
 * own) skip them; they read the tracks table three times over and took the
 * write lock, waiting behind a scan's. 6: the play log (plays). 7: an index for
 * each query a person waits on (the lists, smart playlists, Shuffle all), so
 * none reads the whole tracks table: about 2 s for 50,000 songs on the H2.
 * 8: an artist's songs found from an index (the groups rebuilt only where
 * songs changed). 9: the search keys (name|artist|album, where it was all
 * their words in a row) and the index a search reads the songs' from. 10, 11, 12:
 * see migrate() (12: songs of compilations split by artist read again). 13: favourite albums,
 * artists and playlists (favs, in SCHEMA). 14: the paths songs had before a scan
 * found them moved or renamed (moved, in SCHEMA: library_moves.c). 15: MP3s read again
 * (migrate()). 16: sheets over MP3s read again. 17: the compilation flag kept with the song
 * (tracks.comp), the songs under Various Artists read again (migrate()). */
#define LIB_SCHEMA_V 17
/* The log (WAL) cut back to 4 MB once it has been copied into the database:
 * a big write (a first scan's indexes, a full regrouping, an upgrade) left it
 * at its peak, tens of MB, on the card and in every connection's -shm index,
 * for as long as the player ran. 4 MB is about where SQLite copies the log
 * back by itself (1,000 pages of 4 KB), so the usual small writes never cut
 * and grow the file again; only what a big write left over goes. Every
 * connection's (the plays' own too): the one that starts the log over cuts it. */
#define LIB_WAL_LIMIT_PRAGMA "PRAGMA journal_size_limit=4194304;"
/* A side connection's lookaside (the reader's, the plays'): 10 slots of 1200
 * bytes (12 KB) where SQLite's default sets aside 40 (48 KB, every slot written
 * at the open, so in RAM while the connection lives). On the H2, a 42 MB
 * library's Shuffle all rows, a search and the albums' list took the same time
 * with either (0.22, 0.15, 0.16 s); with none, the albums' list was 12 % slower.
 * Before the connection's first statement (afterwards SQLite refuses it). */
#define LIB_SIDE_LOOKASIDE(db) sqlite3_db_config((db), SQLITE_DBCONFIG_LOOKASIDE, NULL, 1200, 10)

#define LIB_STR_(x) #x
#define LIB_STR(x) LIB_STR_(x)

/* Queries a person waits on, kept here once: what runs is what
 * library_check_plans checks the plan of. */
#define SHUF_COLS "id, artist_id, album_id, disc, track, duration_ms, last_played, play_count, skip_count, genre, title"
#define SHUFFLE_ALL_SQL "SELECT " SHUF_COLS " FROM tracks ORDER BY album_id, disc, track"
/* (every song in path order, from the paths' index: the album view's order
 * where songs share an album, disc and track, for many of them at once) */
#define SHUFFLE_PATHS_SQL "SELECT id FROM tracks ORDER BY path"
#define NEVER_PLAYED_COUNT_SQL "SELECT COUNT(*) FROM tracks WHERE play_count=0 AND skip_count=0"
/* (tags_v<2 first: its index finds the few, or none, at once) */
#define NEEDS_TAGS_SQL "SELECT EXISTS(SELECT 1 FROM tracks WHERE tags_v<2 AND (tags_v<1 OR (cue=0 AND" \
                       " (path LIKE '%.flac' OR path LIKE '%.wv' OR path LIKE '%.ape'))))"
#define NO_SONGS_SQL "SELECT NOT EXISTS(SELECT 1 FROM tracks)"

/* A song's five levelling columns in an UPDATE's SET, each kept (KEPT's
 * value: "" the row's own, "o." another row's) while KEEP holds and taken
 * from NEW ("excluded.", "tracks.") otherwise: the upserts of a file's and a
 * sheet's songs, and a moved song's (library_moves.c). What KEEP is differs
 * at each. No comma after the last. */
#define RG_KEEP_SET_SQL(KEEP, KEPT, NEW) \
    " rg_state=CASE WHEN " KEEP " THEN " KEPT "rg_state ELSE " NEW "rg_state END," \
    " rg_track=CASE WHEN " KEEP " THEN " KEPT "rg_track ELSE " NEW "rg_track END," \
    " rg_track_peak=CASE WHEN " KEEP " THEN " KEPT "rg_track_peak ELSE " NEW "rg_track_peak END," \
    " rg_album=CASE WHEN " KEEP " THEN " KEPT "rg_album ELSE " NEW "rg_album END," \
    " rg_album_peak=CASE WHEN " KEEP " THEN " KEPT "rg_album_peak ELSE " NEW "rg_album_peak END"

/* ---- library.c: statements and small things ---- */
sqlite3_stmt *prep(sqlite3 *db, const char *sql);
/* Scrobbling (library_plays.c): scrobble_counts(duration_ms, heard_ms) on a connection that writes plays */
void scrobble_register(sqlite3 *db);
#define LIB_SCROBBLE_KEEP 10000   /* plays kept for the services at most: the newest */
int64_t db_int(sqlite3 *db, const char *sql, int64_t bind, int64_t otherwise);
int db_text(sqlite3 *db, const char *sql, int64_t id, char *out, size_t cap);
int64_t get_int_col(library_t *lib, const char *sql, int64_t id);
int set_int_col(library_t *lib, const char *sql, int64_t id, int64_t v);
int db_run_id(sqlite3 *db, const char *sql, int64_t id);
void copy_col(sqlite3_stmt *s, int col, char *out, size_t cap);
void *vec_room(void *v, int n, int *cap, int first, size_t size);
int ids_push(int64_t **v, int *n, int *cap, int first, int64_t id);
int dir_of(const char *path, char *dir, size_t cap);
int db_commit(sqlite3 *db);
void reset_all(sqlite3 *db);                   /* (every statement reset: only where none is being stepped) */
void sort_key(const char *in, char *out, size_t cap);              /* (how names sort) */
void playlist_sort_key(const char *path, char *sort, size_t cap);
int lock_boost(void);                          /* (while a write holds the lock: normal priority) */
void lock_unboost(int n);

/* A track's keys, as browsing groups it: its artist (the shuffle's spread:
 * tracks.artist_id's, artists.key), its album artist and its album (albums.key) */
typedef struct { char akey[600], aakey[600], albkey[1200]; const char *aa_name; int various; } tkeys_t;
void track_keys(const char *artist, const char *aa, const char *album, tkeys_t *k);

/* ---- library.c: a scan's lists and its writes ---- */
/* Files found by the walk, with the date and size it saw (one lookup each:
 * on the card's FAT, looking a file up again by path costs as much as the
 * whole walk). The date and size come first: after the name's pointer they
 * left 4 bytes of padding on the H2 (32-bit, 8-byte aligned), and an entry
 * was 40 bytes, not 32 (a first scan holds one a file: 350 KB for 44,000). */
typedef struct {
    int64_t mtime, size;
    char *p;
    int cue;   /* music: the .cue (its index in the sheets' list) splitting it, or -1;
                * a .cue: 1 if it changed since the last scan */
    union {
        int want;      /* a .cue: how many files it splits (cues.nfiles) */
        uint32_t tid;  /* music, st == ST_SAME: its track */
    };
    unsigned char kept;   /* music: its row in `cues` stays; a playlist: its rows stay */
    unsigned char put;    /* a .cue: its row in `cues` is written at the end (2: a new one, maybe at a round's end) */
    unsigned char st;     /* against the library (against_library): ST_... */
    unsigned char skip;   /* music: the player died reading it last time (trying_left): not read */
} pent_t;
/* failed: a file or folder the walk couldn't note (no memory, a folder that
 * can't be listed): the list isn't the whole folder, so nothing is taken
 * for deleted. bytes: what its entries and their names take (counted for
 * the listing's size at its largest: library_scan_peak); cut: the scan's
 * limit on it (struct listcut, library.c), or NULL; notes: the images'
 * list keeps no names, only what the covers need of them (imgnotes_t). */
struct known;
struct pa_chunk;
struct listcut;
struct imgnotes;
typedef struct {
    pent_t *v;
    int n, cap, failed;
    struct known *known;
    struct pa_chunk *names;
    size_t bytes;
    struct listcut *cut;
    struct imgnotes *notes;
} pathvec_t;
/* The images beside the music, as the covers need them: a number for each
 * folder that has any (its images' names, sizes and dates: images_sig in
 * library_covers.c, the same number it made from the names), 16 bytes, not
 * each image's name (a scan holding 40,000 of them, 7 MB, with rips that
 * keep their scans). Made as the listing goes: a folder's images come
 * together (the walks list a folder's files before its folders). sum, count:
 * the images' share of the listing's signature (listing_sig). */
typedef struct { uint64_t dir, sig; } imgnote_t;
typedef struct imgnotes {
    imgnote_t *v;
    int n, cap, failed;
    uint64_t sum, count;
    char dir[1024];                /* the folder whose images are coming in */
    struct imgcur { char *name; int64_t size, mtime; } *cur;
    int ncur, ccur;
} imgnotes_t;
uint64_t imgnotes_sig(const imgnotes_t *in, const char *dir);   /* (0: no images there) */
int cmp_pent(const void *a, const void *b);            /* (by path) */
int pv_find(const pathvec_t *pv, const char *p);       /* (where p is in a sorted list, or -1) */

/* A scan's writes, in short transactions: another connection's (the
 * player's play count when a track ends, a favourite, a playlist edit)
 * waits a fraction of a second at most, not the whole scan (minutes after
 * adding music: past its 10 s wait, it failed). Begun at a write; ended
 * before reading files again, or once BATCH_S old. */
#define BATCH_S 0.25

typedef struct { sqlite3 *db; double since; int open, nice; } batch_t;
void batch_write(batch_t *b);
int batch_end(batch_t *b);
void batch_undo(batch_t *b);

/* (what the scan's reader is asked for, library_reader_do's ops: the covers ask too) */
enum { RD_TAGS = 1, RD_SHEET, RD_ART_FILE, RD_ART_TRACK };
#define RD_UNREAD (-5)   /* a cover's answer: none, the file being there and not read just now (art_unread) */
long rd_budget(int *is_short);

/* ---- library_covers.c ---- */
void art_open(library_t *lib);                         /* (the covers' store opened: library_open) */
void art_del(library_t *lib, int64_t album_id);        /* (an album's covers gone) */
int art_get(library_t *lib, int64_t album_id, int size, uint16_t *px);
void art_migrate(library_t *lib);                      /* (covers from before the store moved into it) */
void build_art(library_t *lib, const imgnotes_t *im, batch_t *b, lib_progress_cb cb, void *ctx);
unsigned char *art_from_file(const char *file, int *w, int *h);
unsigned char *art_from_track(const char *track, int *w, int *h);
extern _Thread_local int g_art_later;                  /* (a cover not made, and not for what the picture is) */
/* An album as covers are looked for: library_album_info, library_albums_without_cover */
#define ALBUM_INFO_SQL "SELECT al.id, al.key, al.title, al.year, ar.name FROM albums al" \
                       " LEFT JOIN artists ar ON ar.id=al.artist_id"

/* ---- library.c: what the groups use of the scan's ---- */
/* The tracks a scan found, by id (a bit each): those left out at the end
 * are gone. Kept here, not in a column: marking every row seen, then
 * unseen, rewrote the whole table at every scan. */
typedef struct { unsigned char *bits; size_t cap; int failed; } idset_t;
void idset_add(idset_t *s, int64_t id);
int idset_has(const idset_t *s, int64_t id);
int stmt_run_id(sqlite3_stmt *s, int64_t id);          /* (a prepared statement run again with ?1 = id) */
extern int g_no_comp_merge;                            /* (tests: compilations without the flag not looked for) */
extern double g_tell_every;                            /* (seconds between two reports of progress) */

/* ---- library_groups.c ---- */
/* A table's row for key (made if new): its id. The two statements are kept
 * for the whole rebuild (compiling them for every track was most of the
 * rebuild's work on the H2). */
typedef struct { sqlite3_stmt *ins, *get; } upsert_t;

/* What groups tracks into albums, artists and credits, one track at a time
 * (grp_track), in path order: the whole library (rebuild_groups), or only the
 * tracks around those that changed (rebuild_groups_where_changed), then only
 * the albums and artists in `albums` and `artists` written (NULL: all). */
typedef struct {
    sqlite3_stmt *ut, *ua, *ur, *ura, *uc;
    upsert_t u_art, u_alb;
    /* artists already named as an album artist: that spelling wins over a
     * track artist's or a guest's ("The Prodigy" over a soundtrack's
     * "Prodigy" earlier in path order) */
    unsigned char *aa_named;
    size_t aa_cap;
    const idset_t *albums, *artists;
    /* What a track would write that the tracks before it in this pass have
     * written already (they come in path order: an album's, one after another):
     * - an artist once named keeps the name (bit 2 of aa_named: named at all);
     * - an album's row takes the same title and artist from each of its tracks,
     *   and the earliest year: written again only when one of them differs
     *   (alb_year: the year its row has; al_*: the album last written);
     * - the same artist and album keys give the same ids (k_*: the last
     *   looked up).
     * Each was a statement a track: with 50,000 songs, most of the minute and
     * more this step took on the H2. g_grp_plain (tests): none of it. */
    int *alb_year;
    size_t alb_cap;
    int64_t al_id, al_artist;
    char al_title[256];
    char k_key[3][600];
    int64_t k_id[3];
    int no_ut;                     /* the track's row isn't written (it isn't there yet: the caller adds it) */
    int64_t out_album, out_artist; /* the last track's album and artist */
} grp_t;
int grp_open(grp_t *g, sqlite3 *db);
/* A pass carried on (a first scan stopped, grouping its songs as added):
 * what the tracks in the table told it, from the albums and artists they made */
int grp_resume(grp_t *g, sqlite3 *db);
void grp_track(grp_t *g, sqlite3_stmt *q);
void grp_close(grp_t *g);
void grp_watch(sqlite3 *db, lib_progress_cb cb, void *ctx);
void grp_unwatch(sqlite3 *db);
int rebuild_groups(library_t *lib);
int groups_counts(library_t *lib, double *t_folders, int as_added);
int rebuild_groups_aside(library_t *lib, batch_t *b);
#define GROUPS_INCR_CHANGED 2000   /* songs changed, at most */
void groups_incr_drop(sqlite3 *db);
int shadow_exec(sqlite3 *db, const char *sql);
int groups_note_old(sqlite3 *db);
int rebuild_groups_where_changed(library_t *lib, batch_t *b);
int comp_merge(sqlite3 *db, int dups, int unflagged);
void rebuild_composers(sqlite3 *db, int counts_only);
/* What folder_id runs (a folder's row found or made), and a song given its folder */
#define FOLDER_PUT_SQL "INSERT INTO folders(path, parent, name, sort, seen) VALUES(?,?,?,?,1)" \
                       " ON CONFLICT(path) DO UPDATE SET parent=excluded.parent, name=excluded.name," \
                       " sort=excluded.sort, seen=1"
#define FOLDER_GET_SQL "SELECT id FROM folders WHERE path=?"
int64_t folder_under(sqlite3 *db, sqlite3_stmt *up, sqlite3_stmt *get, const char *dir, const char *root);
void common_dir(const char *a, const char *b, char *out, size_t cap);
void folders_root(sqlite3 *db, char *root, size_t cap);
/* (one name (?1) of table T made if new, and its id: the NAMED_* statements, library_groups.c) */
#define NAMED_PUT_SQL(T) "INSERT OR IGNORE INTO " T "(name) SELECT TRIM(?1) WHERE TRIM(COALESCE(?1,''))<>''"
#define NAMED_GET_SQL(T) "SELECT id FROM " T " WHERE name=TRIM(?1)"
/* (the SQL functions library_open registers: various, artistkey, albumkey, sortkey and songkey) */
void sql_various(sqlite3_context *ctx, int argc, sqlite3_value **argv);
void sql_artistkey(sqlite3_context *ctx, int argc, sqlite3_value **argv);
void sql_albumkey(sqlite3_context *ctx, int argc, sqlite3_value **argv);
void sql_sortkey(sqlite3_context *ctx, int argc, sqlite3_value **argv);

/* ---- library_scan_playlists.c ---- */
int scan_playlists(library_t *lib, pathvec_t *plv, int tracks_changed, batch_t *b, int64_t pl_before);

/* ---- library_browse.c ---- */
const char *list_sql(lib_view_t view, int64_t parent, int64_t *cut);   /* (a view's query) */

/* ---- library_pixels.c ---- */
extern const art_limits_t ART_LIMITS;          /* what a cover is decoded within */
int art_square(const unsigned char *img, int w, int h, int size, uint16_t *pixels);

/* ---- library_moves.c ---- */
/* Songs gone (gone[0..ngone)) matched one to one to songs added (ids >= new_from):
 * how many, each pair (old id, new id) in *pairs (freed by the caller); 0, or -1
 * (couldn't look: none) */
int moves_find(sqlite3 *db, const int64_t *gone, int ngone, int64_t new_from, int64_t **pairs);
/* Each new song of the pairs takes its old one's id and what it had; the old rows
 * go. In the caller's batch, all or nothing: 0, or -1 (nothing carried over) */
int moves_apply(sqlite3 *db, const int64_t *pairs, int n);

/* ---- library_playlists.c ---- */
void playlist_rows_drop(sqlite3 *db, int64_t id);   /* (a playlist's rows gone; its file and favourite stay) */

/* ---- library_plays.c ---- */
void plays_release(const library_t *lib);      /* (a library being closed: its plays are in first) */

/* ---- library_search.c ---- */
/* A song's key and an artist's, as SQL (an album's: index_search). A song's
 * artist: its own and its album's, if that's another. */
#define SKEY_TRACK(title, artist, album_artist, album) \
    "skey(" title ", coalesce(" artist ",'')||CASE WHEN " album_artist " IS " artist " THEN '' ELSE ' '||coalesce(" \
    album_artist ",'') END, " album ")"
#define SKEY_ARTIST "skey(name, NULL, NULL)"
void search_register(library_t *lib);
void index_search(library_t *lib, int only_missing);
/* The SQL functions browsing reads lists through, on a connection (library_open, library_open_reader) */
void browse_register(library_t *lib);
const char *list_sql_one(lib_view_t view, int64_t parent);   /* (library_browse.c) */
const char *search_sql(const char *table, const char *where, char *sql, size_t cap);
/* The songs whose keys begin with ?1 (?2: it with its last byte one higher), from tracks_search in its order */
#define SEARCH_RANGE_SQL "SELECT count(search_keep(id, search)) FROM tracks WHERE search >= ?1 AND search < ?2"

/* ---- library_trying.c ---- */
int trying_left(const char *what, char *out, size_t cap);

#endif
