/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Covers: the store they are kept in (large.pack, small.pack) and their
 * previews (tiny.pack), a cover found for an album and made by a scan
 * (build_art), and covers found online. Out of library.c, as it was there. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "library/library_int.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "core/clock.h"
#include "core/fsafe.h"
#include "core/hash.h"
#include "core/path.h"
#include "library/cue.h"
#include "library/reader.h"
#include "library/tags.h"

/* ---------- cover art ---------- */

/* Find a cover image file in an album folder: preferred names first, then any
 * image. Returns the match's rank (lower is better) or -1. */
static int find_cover_file(const char *dir, char *out, size_t cap)
{
    static const char *const names[] = {"cover", "folder", "front", "album", "albumart"};
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    int best = 99;
    out[0] = '\0';
    while ((e = readdir(d))) {
        const char *dot = strrchr(e->d_name, '.');
        if (e->d_name[0] == '.' || !dot) continue;
        if (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg") && strcasecmp(dot, ".png")) continue;
        int rank = 50;
        for (int i = 0; i < 5; i++)
            if (!strncasecmp(e->d_name, names[i], strlen(names[i])) && e->d_name + strlen(names[i]) == dot) rank = i;
        if (rank < best) {
            best = rank;
            snprintf(out, cap, "%s/%s", dir, e->d_name);
        }
    }
    closedir(d);
    return out[0] ? best : -1;   /* 0-4: named like a cover; 50: just some image */
}

/* ---- the covers' store ----
 * Two files in the art folder, large.pack and small.pack: each album's cover
 * at its id's place (a slot: 8 bytes, then the pixels), read with one pread.
 * Before, a file per album and size ("12-136.rgb565") in one folder: on the
 * card's FAT a folder is searched from its start for every open and every new
 * file, so 4,200 albums' 8,400 files cost ~15 ms a cover to open (a list of
 * them, the whole first scan's cover step half as long again) and 32 KB of
 * card each. A slot says it's whole (a sum of its pixels): one a power cut
 * left half written reads as no cover, and the album is looked at again.
 * Those older files are still read where the store has none, and moved into
 * it by the next scan (art_migrate). */
#define ART_MAGIC 0x31634146u                      /* "FAc1" */
#define ART_MAX_BYTES 0xFFF00000ull                /* (a file on FAT32: under 4 GB) */

static int art_idx(int size) { return size == LIB_ART_LARGE ? 0 : size == LIB_ART_SMALL ? 1 : -1; }
static size_t art_pixels(int size) { return (size_t)size * (size_t)size * 2; }
static size_t art_slot(int size) { return 8 + art_pixels(size); }

static uint32_t art_sum(const void *px, size_t n) { return fnv32(FNV32_START, px, n); }

static void art_legacy_path(const library_t *lib, int64_t album_id, int size, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%lld-%d.rgb565", lib->art_dir, (long long)album_id, size);
}

/* Whether any of the older cover files is left in the art folder */
static int art_legacy_any(const library_t *lib)
{
    DIR *d = opendir(lib->art_dir);
    if (!d) return 0;
    struct dirent *e;
    int any = 0;
    while (!any && (e = readdir(d))) {
        const char *dot = strrchr(e->d_name, '.');
        any = dot && !strcmp(dot, ".rgb565");
    }
    closedir(d);
    return any;
}

void art_open(library_t *lib)
{
    static const char *const NAME[2] = {"large.pack", "small.pack"};
    for (int i = 0; i < 2; i++) {
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", lib->art_dir, NAME[i]);
        lib->art_fd[i] = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    }
    char path[1200];
    snprintf(path, sizeof path, "%s/tiny.pack", lib->art_dir);
    lib->tiny_fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    lib->art_legacy = art_legacy_any(lib);
}

static int art_get_stored(library_t *lib, int64_t album_id, int size, uint16_t *px);

/* ---------- covers' previews (tiny.pack) ----------
 * Each album's list cover at 6x6 (LIB_TINY), in a file like the covers' own: a
 * slot per album id, LIB_TINY_SLOT bytes (a head: TINY_MAGIC and a sum of the
 * pixels, then the pixels). A list keeps the whole file in memory while it
 * shows covers, and draws an album's preview, enlarged, while the wheel spins
 * too fast for its cover to be read from the card. Written with each list
 * cover (art_put), emptied with it (art_del); slot 0 says every cover the
 * store had when it was made has one (library_tiny_build). */
#define TINY_MAGIC 0x5459u                          /* "TY" */
#define TINY_DONE  0x544E4401u                      /* slot 0: built from every cover there was */

static uint16_t tiny_sum(const uint16_t *px)
{
    uint32_t h = fnv32(FNV32_START, px, LIB_TINY * LIB_TINY * 2);
    return (uint16_t)(h ^ (h >> 16));
}

/* A 34 px cover to 6x6: each cell the mean of the pixels it covers */
static void tiny_of(const uint16_t *small, uint16_t *t)
{
    for (int cy = 0; cy < LIB_TINY; cy++)
        for (int cx = 0; cx < LIB_TINY; cx++) {
            int x0 = cx * LIB_ART_SMALL / LIB_TINY, x1 = (cx + 1) * LIB_ART_SMALL / LIB_TINY;
            int y0 = cy * LIB_ART_SMALL / LIB_TINY, y1 = (cy + 1) * LIB_ART_SMALL / LIB_TINY;
            uint32_t r = 0, g = 0, b = 0, n = 0;
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++) {
                    uint16_t p = small[y * LIB_ART_SMALL + x];
                    r += p >> 11; g += (p >> 5) & 63; b += p & 31; n++;
                }
            t[cy * LIB_TINY + cx] = (uint16_t)(((r / n) << 11) | ((g / n) << 5) | (b / n));
        }
}

static void tiny_put(library_t *lib, int64_t album_id, const uint16_t *small)
{
    if (lib->tiny_fd < 0 || album_id <= 0 || (uint64_t)(album_id + 1) * LIB_TINY_SLOT > LIB_TINY_MAX_BYTES) return;   /* (the slot's end within it) */
    unsigned char slot[LIB_TINY_SLOT];
    uint16_t t[LIB_TINY * LIB_TINY];
    tiny_of(small, t);
    uint32_t head = TINY_MAGIC << 16 | tiny_sum(t);
    memcpy(slot, &head, 4);
    memcpy(slot + 4, t, sizeof t);
    if (pwrite(lib->tiny_fd, slot, sizeof slot, (off_t)(album_id * LIB_TINY_SLOT)) != (ssize_t)sizeof slot) { /* (none: a plain square then) */ }
}

static void tiny_del(library_t *lib, int64_t album_id)
{
    static const unsigned char none[4];
    struct stat st;
    if (lib->tiny_fd >= 0 && album_id > 0 && fstat(lib->tiny_fd, &st) == 0 && st.st_size >= album_id * LIB_TINY_SLOT + 4)
        if (pwrite(lib->tiny_fd, none, 4, (off_t)(album_id * LIB_TINY_SLOT)) != 4) { /* (stays: a wrong preview at worst, until the cover is read) */ }
}

int library_tiny_load(library_t *lib, unsigned char **buf, size_t *len)
{
    *buf = NULL;
    *len = 0;
    struct stat st;
    if (!lib || lib->tiny_fd < 0 || fstat(lib->tiny_fd, &st) != 0) return -1;
    if (st.st_size <= 0) return 1;                   /* (none made yet) */
    /* (a file grown past the limit, as a slot's end once could: what fits, whole slots) */
    size_t n = (uint64_t)st.st_size > LIB_TINY_MAX_BYTES ? LIB_TINY_MAX_BYTES / LIB_TINY_SLOT * LIB_TINY_SLOT : (size_t)st.st_size;
    /* mapped, read only: no copy (up to 1 MiB), its pages the kernel's to drop and read
     * again under pressure, and what art_put writes later is seen through it */
    void *m = mmap(NULL, n, PROT_READ, MAP_SHARED, lib->tiny_fd, 0);
    if (m == MAP_FAILED) return -1;
    *buf = m;
    *len = n;
    return 0;
}

void library_tiny_free(unsigned char *buf, size_t len)
{
    if (buf && len) munmap(buf, len);
}

int library_tiny_get(const unsigned char *buf, size_t len, int64_t album_id, uint16_t *px)
{
    if (!buf || album_id <= 0 || (uint64_t)(album_id + 1) * LIB_TINY_SLOT > len) return -1;
    const unsigned char *s = buf + album_id * LIB_TINY_SLOT;
    uint32_t head;
    memcpy(&head, s, 4);
    if (head >> 16 != TINY_MAGIC) return -1;
    memcpy(px, s + 4, LIB_TINY * LIB_TINY * 2);
    return tiny_sum(px) == (head & 0xffff) ? 0 : -1;
}

int library_tiny_built(const unsigned char *buf, size_t len)
{
    uint32_t head;
    if (!buf || len < 4) return 0;
    memcpy(&head, buf, 4);
    return head == TINY_DONE;
}

int library_tiny_build(library_t *lib, int64_t *next, int count)
{
    if (!lib || lib->tiny_fd < 0 || lib->art_fd[1] < 0) return -1;
    struct stat st;
    if (fstat(lib->art_fd[1], &st) != 0) return -1;
    int64_t last = (int64_t)st.st_size / (int64_t)art_slot(LIB_ART_SMALL);   /* (the last slot the store has) */
    uint16_t *px = malloc(art_pixels(LIB_ART_SMALL));
    if (!px) return -1;
    int64_t id = *next < 1 ? 1 : *next;
    for (int k = 0; k < count && id <= last; k++, id++)
        if (art_get_stored(lib, id, LIB_ART_SMALL, px) == 0) tiny_put(lib, id, px);
    free(px);
    *next = id;
    if (id <= last) return 0;
    uint32_t done = TINY_DONE;
    if (pwrite(lib->tiny_fd, &done, 4, 0) != 4) return -1;
    return 1;
}

/* Where an album's slot is, or -1 (no such size, or past what a file can hold) */
static int64_t art_at(int64_t album_id, int size)
{
    if (album_id <= 0 || art_idx(size) < 0) return -1;
    uint64_t off = (uint64_t)album_id * art_slot(size);
    return off + art_slot(size) <= ART_MAX_BYTES ? (int64_t)off : -1;
}

static int art_put(library_t *lib, int64_t album_id, int size, const uint16_t *px)
{
    int64_t off = art_at(album_id, size);
    if (off < 0 || lib->art_fd[art_idx(size)] < 0) return -1;
    size_t n = art_pixels(size);
    unsigned char *slot = malloc(8 + n);
    if (!slot) return -1;
    uint32_t head[2] = {ART_MAGIC, art_sum(px, n)};
    memcpy(slot, head, 8);
    memcpy(slot + 8, px, n);
    ssize_t w = pwrite(lib->art_fd[art_idx(size)], slot, 8 + n, (off_t)off);   /* (one write: a reader sees all or none, a cut aside) */
    free(slot);
    if (w == (ssize_t)(8 + n) && size == LIB_ART_SMALL) tiny_put(lib, album_id, px);   /* (its preview with it) */
    return w == (ssize_t)(8 + n) ? 0 : -1;
}

/* What's been put, on the card (before the library says it's there: a row
 * that outlived its cover in a power cut would never be looked at again) */
static void art_sync(library_t *lib)
{
    for (int i = 0; i < 2; i++)
        if (lib->art_fd[i] >= 0) fdatasync(lib->art_fd[i]);
}

/* The store's own (0), or -1 */
static int art_get_stored(library_t *lib, int64_t album_id, int size, uint16_t *px)
{
    int64_t off = art_at(album_id, size);
    if (off < 0 || lib->art_fd[art_idx(size)] < 0) return -1;
    uint32_t head[2];
    size_t n = art_pixels(size);
    int fd = lib->art_fd[art_idx(size)];
    if (pread(fd, head, 8, (off_t)off) != 8 || head[0] != ART_MAGIC) return -1;
    if (pread(fd, px, n, (off_t)off + 8) != (ssize_t)n) return -1;
    return art_sum(px, n) == head[1] ? 0 : -1;
}

/* A cover's file from before the store (size x size pixels, nothing else)
 * read into px: 0, or -1 (not there, or not all of it) */
static int px_file_read(const char *path, uint16_t *px, int size)
{
    FILE *f = fopen(path, "rbe");
    if (!f) return -1;
    size_t n = fread(px, 2, (size_t)size * size, f);
    fclose(f);
    return n == (size_t)size * size ? 0 : -1;
}

int art_get(library_t *lib, int64_t album_id, int size, uint16_t *px)
{
    if (art_get_stored(lib, album_id, size, px) == 0) return 0;
    if (!lib->art_legacy) return -1;
    char path[1200];
    art_legacy_path(lib, album_id, size, path, sizeof path);
    return px_file_read(path, px, size);
}

/* An album's covers gone (the album is, or its cover): its slots emptied
 * (never growing the file for it), its older files removed */
void art_del(library_t *lib, int64_t album_id)
{
    static const int sizes[2] = {LIB_ART_LARGE, LIB_ART_SMALL};
    static const unsigned char none[8];
    /* (the covers first, its preview after: a preview made from a cover meanwhile doesn't
     * outlast it, library_tiny_build reading a cover not yet emptied) */
    for (int i = 0; i < 2; i++) {
        int64_t off = art_at(album_id, sizes[i]);
        struct stat st;
        if (off >= 0 && lib->art_fd[i] >= 0 && fstat(lib->art_fd[i], &st) == 0 && (int64_t)st.st_size >= off + 8)
            if (pwrite(lib->art_fd[i], none, 8, (off_t)off) != 8) { /* (stays: looked at again when it shows) */ }
        if (lib->art_legacy) {
            char path[1200];
            art_legacy_path(lib, album_id, sizes[i], path, sizeof path);
            unlink(path);
        }
    }
    tiny_del(lib, album_id);
}

/* The older cover files moved into the store (a scan's first step, while any
 * is left): each read, put in its slot unless the store has that cover
 * already, and removed. Stopped (lib->cancel): the rest next time. */
void art_migrate(library_t *lib)
{
    if (!lib->art_legacy) return;
    double t0 = clock_fsec();
    int moved = 0, left = 0;
    uint16_t *px = malloc(art_pixels(LIB_ART_LARGE));
    char (*names)[40] = malloc(256 * sizeof *names);
    while (px && names && !lib->cancel) {
        DIR *d = opendir(lib->art_dir);                   /* (a batch of names, then the folder closed: files go from it) */
        if (!d) break;
        struct dirent *e;
        int n = 0;
        while (n < 256 && (e = readdir(d))) {
            const char *dot = strrchr(e->d_name, '.');
            if (dot && !strcmp(dot, ".rgb565") && strlen(e->d_name) < sizeof *names) strcpy(names[n++], e->d_name);
        }
        closedir(d);
        if (!n) break;
        int done = 0;
        for (; done < n && !lib->cancel; done++) {
            char path[1200];
            long long id = 0;
            int size = 0;
            snprintf(path, sizeof path, "%s/%s", lib->art_dir, names[done]);
            if (sscanf(names[done], "%lld-%d.rgb565", &id, &size) == 2 && art_at(id, size) >= 0 &&
                art_get_stored(lib, id, size, px) != 0) {
                if (px_file_read(path, px, size) == 0 && art_put(lib, id, size, px) == 0) moved++;
            }
        }
        art_sync(lib);                                    /* in the store, on the card: then their files go */
        for (int i = 0; i < done; i++) {
            char path[1200];
            snprintf(path, sizeof path, "%s/%s", lib->art_dir, names[i]);
            if (unlink(path) != 0) left++;                /* (a card that can't be written: not for ever) */
        }
        if (left) break;
    }
    free(px);
    free(names);
    if (!lib->cancel && !left) lib->art_legacy = art_legacy_any(lib);
    fprintf(stderr, "library: covers: %d moved into the store in %.1f s%s\n", moved, clock_fsec() - t0,
            lib->art_legacy ? " (more next time)" : "");
}

int library_art_legacy(library_t *lib)
{
    if (lib->art_legacy) lib->art_legacy = art_legacy_any(lib);   /* (another connection's scan may have moved them) */
    return lib->art_legacy;
}

/* Done with a file read for its cover: out of the page cache, where a 20 MB
 * PNG would push out the player's own code (run from the card). */
static void art_done(FILE *f)
{
#ifdef POSIX_FADV_DONTNEED
    posix_fadvise(fileno(f), 0, 0, POSIX_FADV_DONTNEED);
#endif
    fclose(f);
}

/* g_art_later: a cover wasn't made, and not for anything the picture is: the
 * helper was short of memory for it (rd_art), or its file is there and
 * couldn't be read just now (art_unread). Nothing is concluded about the
 * album's cover then, and the next scan looks again. */
_Thread_local int g_art_later;

/* A picture's file gave no picture: f as it was opened and read (NULL: it
 * couldn't be opened, and errno says why). A file that is there and couldn't
 * be opened, or one whose read failed (the card not answering, no memory or
 * file handles), is not "this isn't a picture": g_art_later. (It was: the
 * album marked as having no cover, its thumbnails emptied, and not looked at
 * again until its files changed.) */
static void art_unread(FILE *f)
{
    struct stat st;
    if (f ? ferror(f) && fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) : errno != ENOENT && errno != ENOTDIR)
        g_art_later = 1;
}

/* An image file, decoded small (artdec.h). NULL if it isn't one we can read,
 * or couldn't be read just now (art_unread). */
unsigned char *art_from_file(const char *file, int *w, int *h)
{
    FILE *f = fopen(file, "rbe");
    unsigned char *img = NULL;
    if (f && art_decode(f, 0, -1, LIB_ART_LARGE * 3 / 2, &ART_LIMITS, &img, w, h)) img = NULL;
    if (!img) art_unread(f);
    if (f) art_done(f);
    return img;
}

int library_art_decode_file(const char *path, uint16_t *large, uint16_t *small)
{
    int w, h;
    unsigned char *img = art_from_file(path, &w, &h);
    if (!img) return -1;
    int r = art_square(img, w, h, LIB_ART_LARGE, large);
    if (r == 0) r = art_square(img, w, h, LIB_ART_SMALL, small);
    free(img);
    return r;
}

/* A track's embedded cover: a FLAC's read from where it is in the file
 * (any size), others' through memory (up to FATHOM_ART_MAX_FILE). */
unsigned char *art_from_track(const char *track, int *w, int *h)
{
    long off, len;
    unsigned char *img = NULL, *enc;
    size_t n;
    /* A track of an album in one file (its path the file's and then "::01@...",
     * cue.h): the picture is the file's. The tags' reader takes such a path;
     * the file was then opened by it here, which is no file's name, and an
     * album split by a sheet had no cover unless a picture lay beside it. */
    char file[1100];
    const char *of = cue_part_file(track, file, sizeof file);
    if (of) track = of;
    if (tags_picture_at(track, &off, &len) == 0) {
        FILE *f = fopen(track, "rbe");
        if (f && art_decode(f, off, len, LIB_ART_LARGE * 3 / 2, &ART_LIMITS, &img, w, h)) img = NULL;
        if (!img) art_unread(f);
        if (f) art_done(f);
    } else if (strcasecmp(path_ext(track), "flac") && tags_picture(track, &enc, &n) == 0) {
        /* (not asked of a FLAC: its picture is the one tags_picture_at has just looked for, and not found) */
        if (art_decode_mem(enc, n, LIB_ART_LARGE * 3 / 2, &ART_LIMITS, &img, w, h)) img = NULL;
        free(enc);
    } else {
        /* (no picture, the tags' reader says, and says the same of a song it
         * couldn't open or read: which, asked of the file's first bytes) */
        char b[16];
        FILE *f = fopen(track, "rbe");
        if (!f || fread(b, 1, sizeof b, f) < sizeof b) art_unread(f);
        if (f) fclose(f);
    }
    return img;
}

/* A cover decoded small (as art_from_file, art_from_track): NULL too when the
 * helper died on it, and the album's cover is looked for elsewhere.
 * g_art_later: one wasn't made while the helper was short of memory, or the
 * helper couldn't read its file just now. */
/* g_rd_nowait: this thread doesn't wait for a helper that's busy (the
 * screen's: library_remove_found_cover) */
static _Thread_local int g_rd_nowait;

static unsigned char *rd_art(int op, const char *path, int *w, int *h)
{
    if (reader_on()) {
        int st, is_short;
        unsigned char *b;
        size_t n;
        long budget = rd_budget(&is_short);
        int r = g_rd_nowait ? reader_call_nowait(op, path, budget, &st, &b, &n) : reader_call(op, path, budget, &st, &b, &n);
        if (r == READER_DIED || (r == 0 && st)) g_art_later |= is_short || (r == 0 && st == RD_UNREAD);
        if (r == READER_DIED) {
            fprintf(stderr, "library: the reader stopped on %s: no cover from it\n", path);
            return NULL;
        }
        if (r == 0) {
            int32_t wh[2] = {0, 0};
            if (st == 0 && n > 8) memcpy(wh, b, 8);
            if (wh[0] > 0 && wh[1] > 0 && wh[0] <= 8192 && wh[1] <= 8192 && (size_t)wh[0] * (size_t)wh[1] * 3 == n - 8) {
                *w = wh[0];
                *h = wh[1];
                memmove(b, b + 8, n - 8);
                return b;
            }
            free(b);
            return NULL;
        }
    }
    return op == RD_ART_FILE ? art_from_file(path, w, h) : art_from_track(path, w, h);
}

/* "CD1", "Disc 2", "disk 01 - Bonus": one disc of an album, whose cover is
 * often in the folder above. */
static int disc_folder(const char *dir)
{
    const char *b = strrchr(dir, '/');
    b = b ? b + 1 : dir;
    static const char *const pre[] = {"cd", "disc", "disk"};
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(pre[i]);
        if (strncasecmp(b, pre[i], n)) continue;
        const char *p = b + n;
        while (*p == ' ' || *p == '_' || *p == '-' || *p == '.') p++;
        if (isdigit((unsigned char)*p)) return 1;
    }
    return 0;
}

/* The folder above dir, into out: 0, or -1 if there's none. */
static int parent_dir(const char *dir, char *out, size_t cap)
{
    const char *slash = strrchr(dir, '/');
    if (!slash || slash == dir || (size_t)(slash - dir) >= cap) return -1;
    memcpy(out, dir, (size_t)(slash - dir));
    out[slash - dir] = '\0';
    return 0;
}

/* The album's cover, best first: one found online that you picked over its
 * own (Find another cover: KEYHASH.over beside it); an image named like a
 * cover in its folder (or, for a disc's folder, in the album's above it);
 * the first track's embedded one, then up to four other tracks' that have
 * one; one found online and kept (coverfind.h); any other image in the
 * folder (a scan or a booklet page loses to an embedded cover, and to a
 * found one). Each is tried until one decodes. 0: its own; 1: the found one;
 * 2: the one picked over its own; -1: none. */
static int make_art(library_t *lib, sqlite3_stmt *others, int64_t album_id, const char *dir, const char *first_track,
                    const char *key)
{
    char file[2048], up[2048], pfile[2048], found[1200], over[1200];
    int was_found = 0;
    int w = 0, h = 0;
    unsigned char *img = NULL;
    struct stat ost;
    if (key && library_found_cover_path(key, "over", over, sizeof over) == 0 && stat(over, &ost) == 0 &&
        library_found_cover_path(key, "jpg", found, sizeof found) == 0 && (img = rd_art(RD_ART_FILE, found, &w, &h)) != NULL)
        was_found = 2;
    int rank = img ? -1 : find_cover_file(dir, file, sizeof file);
    int prank = -1;
    if ((rank < 0 || rank > 4) && disc_folder(dir) && parent_dir(dir, up, sizeof up) == 0) {
        prank = find_cover_file(up, pfile, sizeof pfile);
        if (prank > 4) prank = -1;                   /* (only one named like a cover up there) */
    }
    if (rank >= 0 && rank <= 4) img = rd_art(RD_ART_FILE, file, &w, &h);
    if (!img && prank >= 0) img = rd_art(RD_ART_FILE, pfile, &w, &h);
    if (!img && first_track) img = rd_art(RD_ART_TRACK, first_track, &w, &h);
    if (!img && others) {
        sqlite3_reset(others);
        sqlite3_bind_int64(others, 1, album_id);
        sqlite3_bind_text(others, 2, first_track ? first_track : "", -1, SQLITE_STATIC);
        while (!img && sqlite3_step(others) == SQLITE_ROW)
            img = rd_art(RD_ART_TRACK, (const char *)sqlite3_column_text(others, 0), &w, &h);
        sqlite3_reset(others);
    }
    if (!img && key && library_found_cover_path(key, "jpg", found, sizeof found) == 0 &&
        (img = rd_art(RD_ART_FILE, found, &w, &h)) != NULL) was_found = 1;
    if (!img && rank > 4) img = rd_art(RD_ART_FILE, file, &w, &h);
    if (!img) return -1;
    const int sizes[2] = {LIB_ART_LARGE, LIB_ART_SMALL};
    int ok = 0;
    for (int i = 0; i < 2; i++) {
        int s = sizes[i];
        uint16_t *px = malloc((size_t)s * (size_t)s * 2);
        if (px && art_square(img, w, h, s, px) == 0) ok += art_put(lib, album_id, s, px) == 0;
        free(px);
    }
    free(img);
    return ok == 2 ? was_found : -1;
}

/* What an album's cover comes from (or could), as one number: the images in
 * its folder (and a disc's album folder) by name, size and date, as the walk
 * saw them (imgnotes_sig), and its tracks (how many, their times, how many
 * have a picture). The same next scan: nothing to look at again. */
static int64_t art_sig(const imgnotes_t *im, sqlite3_stmt *tracks, int64_t album_id, const char *dir)
{
    char up[2048];
    uint64_t sig = imgnotes_sig(im, dir);
    if (disc_folder(dir) && parent_dir(dir, up, sizeof up) == 0) sig = fnv64(sig, "^", 1) ^ imgnotes_sig(im, up);
    sqlite3_reset(tracks);
    sqlite3_bind_int64(tracks, 1, album_id);
    if (sqlite3_step(tracks) == SQLITE_ROW) {
        int64_t v[3] = {sqlite3_column_int64(tracks, 0), sqlite3_column_int64(tracks, 1), sqlite3_column_int64(tracks, 2)};
        sig = fnv64(sig, v, sizeof v);
    }
    sqlite3_reset(tracks);
    return (int64_t)(sig & 0x7fffffffffffffffULL) | 1;   /* (never 0: not looked yet) */
}

/* An album's cover state and signature written (u: build_art's UPDATE, left reset) */
static void art_mark(sqlite3_stmt *u, int state, int64_t sig, int64_t id)
{
    sqlite3_reset(u);
    sqlite3_bind_int(u, 1, state);
    sqlite3_bind_int64(u, 2, sig);
    sqlite3_bind_int64(u, 3, id);
    sqlite3_step(u);
    sqlite3_reset(u);
}

/* New albums' covers, and any album's again when what it comes from (or
 * could) has changed: an image added, replaced or removed, a track retagged.
 * A cover from before signatures covered found covers (art_sig 0) is kept as
 * it is, its signature noted. Albums are read a page at a time (none being
 * read while writing), and what's written is committed before the next
 * cover is made (decoding one can take a second on the H2: never with the
 * write lock held). */
#define ART_PAGE 32
/* (an album's other songs with a picture, up to four: ?1 the album, ?2 its first song's path) */
#define ART_OTHERS_SQL "SELECT path FROM tracks WHERE album_id=? AND has_pic=1 AND path<>? ORDER BY disc, track LIMIT 4"

void build_art(library_t *lib, const imgnotes_t *im, batch_t *b, lib_progress_cb cb, void *ctx)
{
    sqlite3_stmt *q = prep(lib->db,
        "SELECT al.id, al.dir, t.path, al.art, al.art_sig, al.key FROM albums al LEFT JOIN tracks t ON t.id=al.first_track"
        " WHERE al.id>? ORDER BY al.id LIMIT " LIB_STR(ART_PAGE));
    sqlite3_stmt *u = prep(lib->db, "UPDATE albums SET art=?, art_sig=? WHERE id=?");
    sqlite3_stmt *others = prep(lib->db, ART_OTHERS_SQL);
    sqlite3_stmt *tracks = prep(lib->db,
        "SELECT COUNT(*), TOTAL(mtime), TOTAL(has_pic) FROM tracks WHERE album_id=?");
    struct { int64_t id, was, sig; int art, now; char *dir, *first, *key; } page[ART_PAGE];   /* now: the state to write (-1: as it is) */
    int n = 0, retried = 0, found = 0, got;
    int64_t after = 0;
    if (!q || !u || !others || !tracks) goto out;
    /* (for the progress: the albums no scan has looked at, all of them the
     * first time; later ones look at a few more, whose files changed) */
    int todo = cb ? (int)get_int_col(lib, "SELECT COUNT(*) FROM albums WHERE art=0", 0) : 0;
    char died[32];
    int64_t poison = library_trying_left("cover", died, sizeof died) ? atoll(died) : 0;   /* the album the player died on */
    if (poison) fprintf(stderr, "library: the player stopped while making album %lld's cover: left without one\n", (long long)poison);
    int trying = -1;
    do {
        got = 0;
        sqlite3_reset(q);
        sqlite3_bind_int64(q, 1, after);
        while (got < ART_PAGE && sqlite3_step(q) == SQLITE_ROW) {
            const unsigned char *d = sqlite3_column_text(q, 1), *f = sqlite3_column_text(q, 2);
            page[got].id = sqlite3_column_int64(q, 0);
            page[got].dir = strdup(d ? (const char *)d : "");
            page[got].first = f ? strdup((const char *)f) : NULL;
            page[got].art = sqlite3_column_int(q, 3);
            page[got].was = sqlite3_column_int64(q, 4);
            page[got].now = -1;
            const unsigned char *ky = sqlite3_column_text(q, 5);
            page[got].key = ky ? strdup((const char *)ky) : NULL;
            after = page[got].id;
            got++;
        }
        sqlite3_reset(q);
        batch_end(b);
        /* The page's covers made (decoding one can take a second: never with
         * the write lock held), put on the card, and only then its rows
         * written: a power cut never leaves a row saying "has a cover" for
         * one that didn't reach the card. */
        int made = 0;
        for (int k = 0; k < got && !lib->cancel; k++) {   /* (stopped: the rest at the next scan) */
            int64_t id = page[k].id, was = page[k].was;
            int art = page[k].art;
            const char *dir = page[k].dir ? page[k].dir : "";
            int64_t sig = art_sig(im, tracks, id, dir);
            if (art != 0 && sig == was) continue;   /* nothing new to look at */
            int r = 0;
            if (!(art == 1 && was == 0)) {          /* (found before signatures: kept, its signature noted) */
                char note[32];
                snprintf(note, sizeof note, "%lld", (long long)id);
                library_trying("cover", &trying, note);
                g_art_later = 0;
                r = id == poison ? -1 : make_art(lib, others, id, dir, page[k].first, page[k].key);
                if (r < 0 && g_art_later) {         /* (not made with little memory to spare, or its file not read just now: as it was, looked for again next scan) */
                    lib->art_later = 1;             /* (...which mustn't settle for the listing being as it was) */
                    made++;
                    continue;
                }
                if (art != 0) retried++;
                if (r >= 0) found++;
                else art_del(lib, id);              /* none (its cover gone, or an album's id used again): no thumbnails left */
                made++;
                if (cb && (++n % 20) == 0) cb(n, -1 - todo, "cover art", ctx);
            }
            page[k].sig = sig;
            page[k].now = r == 0 ? LIB_COVER_OWN : r == 1 ? LIB_COVER_FOUND : r == 2 ? LIB_COVER_PICKED : LIB_COVER_NONE;
            if (id == poison && r < 0) {
                /* written now, not with its page: the player dying on the
                 * next album's cover would have this one forgotten, and
                 * the two of them tried in turn for ever (as the songs
                 * were: scan_once) */
                batch_write(b);
                if (b->open) {
                    art_mark(u, LIB_COVER_NONE, sig, id);
                    page[k].now = -1;
                }
                batch_end(b);
            }
        }
        if (made) art_sync(lib);
        batch_write(b);
        for (int k = 0; k < got && b->open; k++) {
            if (page[k].now < 0) continue;
            art_mark(u, page[k].now, page[k].sig, page[k].id);
        }
        batch_end(b);
        for (int k = 0; k < got; k++) {
            free(page[k].dir);
            free(page[k].first);
            free(page[k].key);
        }
    } while (got == ART_PAGE && !lib->cancel);
    batch_end(b);
    library_trying_done("cover", &trying);
    if (n) fprintf(stderr, "library: covers: %d looked for (%d again), %d found\n", n, retried, found);
out:
    sqlite3_finalize(q);
    sqlite3_finalize(u);
    sqlite3_finalize(others);
    sqlite3_finalize(tracks);
}

/* ---------- covers found online ---------- */

static char g_found_dir[512];

void library_set_found_covers(const char *dir)
{
    snprintf(g_found_dir, sizeof g_found_dir, "%s", dir ? dir : "");
    if (g_found_dir[0]) mkdir(g_found_dir, 0755);
}

int library_found_cover_path(const char *key, const char *ext, char *out, size_t cap)
{
    if (!g_found_dir[0] || !key) return -1;
    uint64_t h = fnv64(FNV64_START, key, strlen(key));
    snprintf(out, cap, "%s/%016llx.%s", g_found_dir, (unsigned long long)h, ext);
    return 0;
}

/* An album's cover state into *art: 0, or -1 if it couldn't be read (which
 * library_album_cover gives as LIB_COVER_UNKNOWN, an album not looked at yet). */
static int cover_state(library_t *lib, int64_t album_id, int *art)
{
    sqlite3_stmt *s = prep(lib->db, "SELECT art FROM albums WHERE id=?");
    if (!s) return -1;
    sqlite3_bind_int64(s, 1, album_id);
    int ok = sqlite3_step(s) == SQLITE_ROW;
    if (ok) *art = sqlite3_column_int(s, 0);
    sqlite3_finalize(s);
    return ok ? 0 : -1;
}

int library_album_cover(library_t *lib, int64_t album_id)
{
    int art;
    return cover_state(lib, album_id, &art) ? LIB_COVER_UNKNOWN : art;
}

static void album_info_row(sqlite3_stmt *s, lib_album_t *a)
{
    memset(a, 0, sizeof *a);
    a->id = sqlite3_column_int64(s, 0);
    copy_col(s, 1, a->key, sizeof a->key);
    copy_col(s, 2, a->title, sizeof a->title);
    a->year = sqlite3_column_int(s, 3);
    copy_col(s, 4, a->artist, sizeof a->artist);
}

int library_album_info(library_t *lib, int64_t album_id, lib_album_t *out)
{
    sqlite3_stmt *s = lib->album_info;
    sqlite3_reset(s);
    sqlite3_bind_int64(s, 1, album_id);
    int ok = sqlite3_step(s) == SQLITE_ROW;
    if (ok) album_info_row(s, out);
    sqlite3_reset(s);   /* (not left on its row: see library_row) */
    return ok ? 0 : -1;
}

int library_albums_without_cover(library_t *lib, lib_album_t **out)
{
    *out = NULL;
    sqlite3_stmt *s = prep(lib->db, ALBUM_INFO_SQL " WHERE al.art=2 ORDER BY al.sort"   /* (2: LIB_COVER_NONE) */);
    if (!s) return -1;
    int n = 0, cap = 0;
    lib_album_t *v = NULL;
    while (sqlite3_step(s) == SQLITE_ROW) {
        lib_album_t *nv = vec_room(v, n, &cap, 64, sizeof *v);
        if (!nv) { free(v); sqlite3_finalize(s); return -1; }
        v = nv;
        album_info_row(s, &v[n]);
        if (v[n].title[0]) n++;            /* (no album title: nothing to look for) */
    }
    sqlite3_finalize(s);
    *out = v;
    return n;
}

static int set_cover_state(library_t *lib, int64_t album_id, int art)
{
    return set_int_col(lib, "UPDATE albums SET art=? WHERE id=?", album_id, art);
}

int library_store_found_cover(library_t *lib, int64_t album_id, const uint16_t *large, const uint16_t *small)
{
    lib_album_t a;
    char over[1200];
    if (library_album_info(lib, album_id, &a) || library_found_cover_path(a.key, "over", over, sizeof over)) return -1;
    /* (its state not read: nothing done. Taken for "no cover of its own", the
     * found one went over its own without the mark that keeps it ahead, and
     * Remove cover then left the album with none.) */
    int cur;
    if (cover_state(lib, album_id, &cur)) return -1;
    int picked = cur == LIB_COVER_OWN || cur == LIB_COVER_PICKED;   /* over a cover of its own: it stays ahead of it */
    if (picked) {
        FILE *f = fopen(over, "we");
        if (!f) return -1;
        fclose(f);
    } else {
        remove(over);
    }
    if (art_put(lib, album_id, LIB_ART_LARGE, large) || art_put(lib, album_id, LIB_ART_SMALL, small)) return -1;
    art_sync(lib);
    return set_cover_state(lib, album_id, picked ? LIB_COVER_PICKED : LIB_COVER_FOUND);
}

int library_remove_found_cover(library_t *lib, int64_t album_id)
{
    lib_album_t a;
    char path[1200];
    int cur;
    /* (its state not read: nothing removed. Taken for "not picked over its
     * own", the album was marked as having no cover, its own never made again.) */
    if (library_album_info(lib, album_id, &a) || cover_state(lib, album_id, &cur)) return -1;
    int picked = cur == LIB_COVER_PICKED;
    if (library_found_cover_path(a.key, "jpg", path, sizeof path) == 0) remove(path);
    if (library_found_cover_path(a.key, "over", path, sizeof path) == 0) remove(path);
    if (picked) {                                    /* back to its own cover, made again from where it is */
        sqlite3_stmt *q = prep(lib->db, "SELECT al.dir, t.path FROM albums al LEFT JOIN tracks t ON t.id=al.first_track"
                                        " WHERE al.id=?");
        sqlite3_stmt *others = prep(lib->db, ART_OTHERS_SQL);
        char dir[1024] = "", first[1024] = "";
        int have = 0, asked = 0;                     /* (asked: where its own cover is, read) */
        if (q) {
            sqlite3_bind_int64(q, 1, album_id);
            if (sqlite3_step(q) == SQLITE_ROW) {
                asked = 1;
                copy_col(q, 0, dir, sizeof dir);
                have = sqlite3_column_type(q, 1) != SQLITE_NULL;
                copy_col(q, 1, first, sizeof first);
            }
            sqlite3_finalize(q);
        }
        /* (on the screen's thread: not behind a helper that is measuring a
         * song for the levelling, which is minutes, and which this thread's
         * own timer would have to stop) */
        g_rd_nowait = 1;
        g_art_later = 0;
        int r = make_art(lib, others, album_id, dir, have ? first : NULL, a.key);
        int later = r < 0 && (g_art_later || !asked);
        g_rd_nowait = 0;
        reader_close_nowait();                     /* (one album's: no helper left waiting; a scan under way starts its own again) */
        sqlite3_finalize(others);
        if (r >= 0) return set_cover_state(lib, album_id, r == 0 ? LIB_COVER_OWN : LIB_COVER_FOUND);
        if (later) {
            /* Its own couldn't be made just now, with little memory to
             * spare, or its file (or where it is) not to be read at that
             * moment: not "it has none" (marked so, no scan looked again).
             * No cover for now, and the next scan makes it. */
            art_del(lib, album_id);
            return db_run_id(lib->db, "UPDATE albums SET art=0, art_sig=0 WHERE id=?", album_id);
        }
        /* (its own is gone meanwhile: no cover, as below) */
    }
    if (library_found_cover_path(a.key, "none", path, sizeof path) == 0) {
        FILE *f = fopen(path, "we");
        if (f) fclose(f);
    }
    art_del(lib, album_id);
    return set_cover_state(lib, album_id, LIB_COVER_NONE);
}

/* ---- the covers, for the interface ---- */

int library_art(library_t *lib, int64_t album_id, int size, uint16_t *pixels)
{
    return art_get(lib, album_id, size, pixels);
}

void library_art_ahead(library_t *lib, int64_t album_id, int size)
{
#ifdef POSIX_FADV_WILLNEED
    int64_t off = art_at(album_id, size);
    if (off >= 0 && lib->art_fd[art_idx(size)] >= 0)
        posix_fadvise(lib->art_fd[art_idx(size)], (off_t)off, (off_t)art_slot(size), POSIX_FADV_WILLNEED);
#else
    (void)lib; (void)album_id; (void)size;
#endif
}
