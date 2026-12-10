/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The rows' pictures: covers and shows' and stations' pictures, cached, read in the background, previews meanwhile. */
#include "ui/ui_internal.h"
#include "core/thread.h"

struct covers *g_cov;
static unsigned char *g_tiny;   /* the covers' previews (library_tiny_load: mapped), kept until covers change */
static size_t g_tiny_len;

static uint16_t *cov_slot(int j) { return (uint16_t *)(void *)(g_cov->slot + (size_t)j * g_cov->slot_bytes); }

/* The pictures in lists have the theme's corners: rounded (COVER_RADIUS, with
 * the pill, the chip and Now Playing's cover) or square; or the layout's own
 * ([list] cover_radius: up to a disc). Rounded, each is
 * drawn through a mask of its own (no layer, nothing to clip: the corner
 * pixels are simply let through less); square, as plain pixels. */
#define COVER_RADIUS 5
void covers_shape(void)
{
    int n = cov_px() ? cov_px() : LIB_ART_SMALL;
    S.cov_size = cov_px();
    S.cov_radius = cov_radius();
    if (!g_cov) return;
    /* (made for rows of another size, or for fewer or more of them: taken again for these. A list of
     * 5 rows after one of 4 whose pictures were as large with other corners was shaped here for 7
     * slots where 6 were made: written past them, and a row not made yet asked to draw) */
    if (g_cov->n != n || g_cov->slots != SLOTS) { covers_free(); return; }
    /* (its pixels, then how much of each shows, packed one after the other in the slot, as
     * RGB565A8 wants them; the corners' radius grows and shrinks with it) */
    int own = S.cov_radius;
    int round = own < 0 ? T()->corner == THEME_CORNER_ROUND : own > 0, r = own < 0 ? COVER_RADIUS * n / LIB_ART_SMALL : own;
    if (r < 2) r = 2;
    if (r > n / 2) r = n / 2;                       /* (a disc at most) */
    uint8_t mask[LAYOUT_COVER_MAX * LAYOUT_COVER_MAX];
    memset(mask, 255, sizeof mask);
    for (int y = 0; round && y < r; y++)
        for (int x = 0; x < r; x++) {
            int in = 0;                            /* of 16 points in the pixel, those inside the corner's circle */
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    int dx = 8 * r - (8 * x + 2 * sx + 1), dy = 8 * r - (8 * y + 2 * sy + 1);   /* (in eighths of a pixel) */
                    in += dx * dx + dy * dy <= 64 * r * r;
                }
            uint8_t a = (uint8_t)(in * 255 / 16);
            mask[y * n + x] = mask[y * n + (n - 1 - x)] = mask[(n - 1 - y) * n + x] = mask[(n - 1 - y) * n + (n - 1 - x)] = a;
        }
    for (int j = 0; j < SLOTS; j++) {
        uint8_t *at = (uint8_t *)cov_slot(j) + (size_t)n * n * 2;
        memcpy(at, mask, (size_t)n * n);
        S.cov_dsc[j].header.cf = round ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565;
        S.cov_dsc[j].header.w = S.cov_dsc[j].header.h = (uint32_t)n;
        S.cov_dsc[j].header.stride = (uint32_t)n * 2;
        S.cov_dsc[j].data = (const uint8_t *)cov_slot(j);
        S.cov_dsc[j].data_size = (uint32_t)(n * n * (round ? 3 : 2));
        lv_image_cache_drop(&S.cov_dsc[j]);
        if (S.row_cov[j]) lv_obj_invalidate(S.row_cov[j]);
    }
}

int ui_test_cover_slots(void) { return g_cov ? g_cov->slots : 0; }

static void covers_give(void)
{
    free(g_cov->cache_px);
    free(g_cov->large);
    free(g_cov->slot);
    free(g_cov);
    g_cov = NULL;
}

/* The previews let go (covers changed: read again when a list takes covers) */
static void tiny_drop(void)
{
    library_tiny_free(g_tiny, g_tiny_len);
    g_tiny = NULL;
    g_tiny_len = 0;
}

int covers_take(void)
{
    if (g_cov) return 1;
    if (!(g_cov = calloc(1, sizeof *g_cov))) return 0;
    int n = cov_px() ? cov_px() : LIB_ART_SMALL, big = n > LIB_ART_SMALL;
    g_cov->n = n;
    g_cov->e = big ? n : LIB_ART_SMALL;
    g_cov->n_cache = big && SLOTS + 4 < COV_CACHE ? SLOTS + 4 : COV_CACHE;
    g_cov->slot_bytes = ((size_t)n * n * 3 + 3) & ~(size_t)3;   /* (each slot's pixels on a word) */
    g_cov->cache_px = malloc((size_t)g_cov->n_cache * g_cov->e * g_cov->e * 2);
    g_cov->slots = SLOTS;
    g_cov->slot = calloc((size_t)g_cov->slots, g_cov->slot_bytes);
    if (big) g_cov->large = malloc(sizeof(uint16_t) * LIB_ART_LARGE * LIB_ART_LARGE);
    if (!g_cov->cache_px || !g_cov->slot || (big && !g_cov->large)) { covers_give(); return 0; }
    for (int k = 0; k < g_cov->n_cache; k++) g_cov->cache[k].px = g_cov->cache_px + (size_t)k * g_cov->e * g_cov->e;
    for (int j = 0; j < SLOTS; j++) S.cov_id[j] = -1;
    covers_shape();
    if (!g_tiny) rd_tiny_want();           /* (the previews, for a spin: mapped meanwhile, once) */
    return 1;
}

/* Albums' covers a few rows past the screen, both ways, asked of the card ahead
 * (library_art_ahead: the kernel reads them meanwhile), so the next turn of the
 * wheel finds them read: each new row's cover was a read from the card on the
 * UI's thread, ~10 ms of a step's 22 on the H2 with 4,000 albums (2026-11-30).
 * Those in the cache, and those asked for lately, aren't asked again. */
#define COV_AHEAD 6
void covers_ahead(const level_t *l, int n)
{
    if (!g_cov || !S.lib || !is_album_list(l->kind) || !l->items.ids) return;
    static int64_t asked[4 * COV_AHEAD];
    static int at;
    int size = g_cov->e == LIB_ART_SMALL ? LIB_ART_SMALL : LIB_ART_LARGE;   /* (what cover_fetch reads first) */
    int from[2] = {l->top + SLOTS - 1, l->top - COV_AHEAD};
    for (int side = 0; side < 2; side++)
        for (int i = from[side]; i < from[side] + COV_AHEAD; i++) {
            if (i < 0 || i >= n) continue;
            int64_t id = l->items.ids[i];
            int known = 0;
            for (int k = 0; k < g_cov->n_cache && !known; k++) known = g_cov->cache[k].used && g_cov->cache[k].id == id;
            for (int k = 0; k < 4 * COV_AHEAD && !known; k++) known = asked[k] == id;
            if (known) continue;
            library_art_ahead(S.lib, id, size);
            asked[at] = id;
            at = (at + 1) % (4 * COV_AHEAD);
        }
}

void covers_free(void)
{
    if (!g_cov) return;
    rd_forget();
    for (int j = 0; j < SLOTS_MAX; j++) {
        if (S.row_cov[j]) show(S.row_cov[j], 0);
        lv_image_cache_drop(&S.cov_dsc[j]);
        S.cov_dsc[j].data = NULL;
        S.cov_id[j] = -1;
    }
    covers_give();
    memset(&S.fill_sig, 0, sizeof S.fill_sig);   /* (the rows filled again when they're shown) */
}

/* A show's or a station's picture for the list (2.3 KB read from the card; size
 * LIB_ART_LARGE: the large one, 37 KB): 1 if it has one */
static int thumb_read(int64_t key, int size, uint16_t *px)
{
    char id[13], p[800];
    snprintf(id, sizeof id, "%012llx", (unsigned long long)(key & COV_KEY_BITS));
    if (key & COV_RADIO) return ricon_read(id, size, px);
    if (!(key & COV_POD) || !podsync_dir()[0]) return 0;
    if (size == LIB_ART_SMALL) pod_thumb_path(podsync_dir(), id, p, sizeof p);
    else pod_cover_path(podsync_dir(), id, p, sizeof p);
    FILE *f = fopen(p, "rbe");
    size_t want = sizeof(uint16_t) * size * size;
    int ok = f && fread(px, 1, want, f) == want;
    if (f) fclose(f);
    return ok;
}

/* The picture a row of Podcasts or Radio shows: its key, or -1 for a row that
 * isn't a show or a station, or a station with no icon */
int64_t thumb_key(const level_t *l, int i)
{
    if (l->kind == L_RADIO) return i >= 1 && i - 1 < S.radio_n ? S.radio_key[i - 1] : -1;
    if (l->kind == L_PODCASTS && i >= 1 && i - 1 < S.pod_n)
        return COV_POD | (int64_t)(strtoull(S.pod_shows[i - 1].id, NULL, 16) & COV_KEY_BITS);
    return -1;
}

/* A theme's colour as one pixel of a picture (theme_rgb565 isn't that: it is
 * still 24 bits, rounded to what the screen can show) */
uint16_t rgb565_of(uint32_t rgb)
{
    return (uint16_t)(((rgb >> 19) & 31) << 11 | ((rgb >> 10) & 63) << 5 | ((rgb >> 3) & 31));
}

/* An album's, a show's or a station's picture, at a size the library keeps: 1 if it has one */
static int cover_read(int64_t id, int size, uint16_t *px)
{
    return id >= COV_POD ? thumb_read(id, size, px) : S.lib && library_art(S.lib, id, size, px) == 0;
}

/* ...at the cache's size: the small one as it is; for covers over 34 px, the large one
 * scaled to them, once (one without a large one: its small one, made larger) */
static int cover_fetch(int64_t id, uint16_t *px)
{
    if (g_cov->e == LIB_ART_SMALL) return cover_read(id, LIB_ART_SMALL, px);
    int sn = cover_read(id, LIB_ART_LARGE, g_cov->large) ? LIB_ART_LARGE
           : cover_read(id, LIB_ART_SMALL, g_cov->large) ? LIB_ART_SMALL : 0;
    if (sn) lay_scale_565(g_cov->large, sn, px, g_cov->e);
    return sn != 0;
}

/* In the cache already (read, with a picture or none): no card read to show it */
int cover_cached(int64_t id)
{
    for (int k = 0; k < g_cov->n_cache; k++)
        if (g_cov->cache[k].used && g_cov->cache[k].id == id) return 1;
    return 0;
}

const uint16_t *cover_px(int64_t id)
{
    struct cov *e = &g_cov->cache[0];
    for (int k = 0; k < g_cov->n_cache; k++) {
        struct cov *c = &g_cov->cache[k];
        if (c->used && c->id == id) { c->used = ++g_cov->tick; return c->ok ? c->px : NULL; }
        if (c->used < e->used) e = c;              /* (the least recently used, or an empty one) */
    }
    e->id = id;
    e->used = ++g_cov->tick;
    e->ok = cover_fetch(id, e->px);
    return e->ok ? e->px : NULL;
}

/* Shows' or stations' pictures changed on the card (tag: COV_POD, COV_RADIO): read again, the albums' left as they are */
void thumbs_reset(int64_t tag)
{
    for (int j = 0; j < SLOTS; j++)
        if (S.cov_id[j] >= 0 && (S.cov_id[j] & tag)) S.cov_id[j] = -1;
    for (int k = 0; g_cov && k < g_cov->n_cache; k++)
        if (g_cov->cache[k].id >= 0 && (g_cov->cache[k].id & tag)) g_cov->cache[k].used = 0;
    pane_forget(tag == COV_POD ? 'p' : tag == COV_RADIO ? 'r' : 0);   /* (Home's pane, if it shows one of them) */
}

/* (the theme changed, or the library: each row's cover drawn again; a new
 * library's covers read again, and the cover flow's where it had none; forget
 * = 2: the cover flow's every one, an album's that had one too) */
void covers_reset(int forget)
{
    rd_forget();                           /* (what the reader was asked: for covers as they were) */
    if (forget) {                          /* covers changed: their previews mapped again, and the rows */
        tiny_drop();                       /* filled again (rows the wheel moves kept their squares: U1) */
        memset(&S.fill_sig, 0, sizeof S.fill_sig);
        if (g_cov) rd_tiny_want();
    }
    for (int j = 0; j < SLOTS; j++) S.cov_id[j] = -1;
    if (forget && g_cov) for (int k = 0; k < g_cov->n_cache; k++) g_cov->cache[k].used = 0;
    if (forget) flow_forget(forget > 1);
    if (forget) grid_covers_forget();      /* (the albums' grid's: read again as they show) */
    if (forget) pane_forget(0);            /* (Home's pane's too: it showed the old one until the song changed) */
}

/* ---------- covers read in the background while the wheel spins ----------
 * A cover not read yet, met while the wheel spins (steps under SPIN_MS apart),
 * is a plain square at first, and asked of a reader on a thread of its own: it
 * comes in a moment after its row, as the wheel turns on. Each was a read from
 * the card on the UI's thread, 7-17 ms of a fast step's work (2026-11-30). The
 * newest asked for are read first (the rows on the screen now), at most RD_REQ
 * waiting (the oldest let go); what comes back goes into the covers' cache and
 * into the rows that still want it (covers_in_poll). Without the thread (the
 * simulator: its pictures the same each time) the same queue is read on the
 * UI's thread, one a poll. */
#define COV_IS_LATER(v)  ((v) <= -2)
#define COV_LATER_MS 150        /* after the last step: covers still wanted asked again (one let go) */
#define RD_REQ 16
#define RD_RES 6
#define RD_POLL_MS 20
#define RD_SLOW_MS 200          /* ...while the screen is off and the reader's thread only makes the previews */
int g_spinning;          /* the step being handled came within SPIN_MS of the one before */
int g_wheel_step;        /* a step of the wheel is being handled (ui_key): what it shows changes, not what rows say */
uint32_t g_last_step_ms;   /* (LVGL's tick: the simulator's own time too) */
static lv_timer_t *g_cov_later;
static int g_previews_drawn;    /* (tests: rows that showed a preview) */
static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int on, stop, busy;           /* the thread is up; told to stop; reading now */
    struct rd_req { int64_t id; int e; unsigned gen; int grid; } req[RD_REQ];   /* (grid: the albums' grid's, at its size) */
    int nreq;                     /* (newest last) */
    struct rd_res { int64_t id; int e; unsigned gen; int grid; int ok; uint16_t *px; } res[RD_RES];
    int nres;
    unsigned gen;                 /* covers_reset: what was asked before it is let go */
    int tiny_want, tiny_building; /* the previews' file to be read; previews being made from the covers stored */
    int tiny_made;                /* (made once this run: not again, whatever the file says) */
    int64_t tiny_next;            /* (...from this album on) */
    unsigned char *tiny_buf;      /* the file read, for the UI to take (covers_in_poll) */
    size_t tiny_len;
    library_t *lib;
    uint16_t *large;              /* (the reader's own large picture, scaled from) */
    lv_timer_t *poll;
} g_rd = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};

/* An album's cover at e px: as cover_fetch, with the reader's own buffer (1: it has one) */
static int rd_fetch(library_t *lib, int64_t id, int e, uint16_t *px, uint16_t **large)
{
    if (!lib) return 0;
    if (e == LIB_ART_SMALL) return library_art(lib, id, LIB_ART_SMALL, px) == 0;
    if (!*large && !(*large = malloc(sizeof(uint16_t) * LIB_ART_LARGE * LIB_ART_LARGE))) return 0;
    int sn = library_art(lib, id, LIB_ART_LARGE, *large) == 0 ? LIB_ART_LARGE
           : library_art(lib, id, LIB_ART_SMALL, *large) == 0 ? LIB_ART_SMALL : 0;
    if (sn) lay_scale_565(*large, sn, px, e);
    return sn != 0;
}

/* One request read (the newest), its result kept; with g_rd.m held, which it lets go while reading */
static void rd_serve(void)
{
    struct rd_req r = g_rd.req[--g_rd.nreq];
    g_rd.busy = 1;
    pthread_mutex_unlock(&g_rd.m);
    uint16_t *px = malloc(sizeof(uint16_t) * (size_t)r.e * r.e);
    int ok = px && rd_fetch(g_rd.lib, r.id, r.e, px, &g_rd.large);
    pthread_mutex_lock(&g_rd.m);
    g_rd.busy = 0;
    if (px && g_rd.nres < RD_RES && r.gen == g_rd.gen)
        g_rd.res[g_rd.nres++] = (struct rd_res){r.id, r.e, r.gen, r.grid, ok, px};
    else
        free(px);
    pthread_cond_broadcast(&g_rd.c);
}

static int rd_has_work(void)
{
    return (g_rd.nreq && g_rd.nres < RD_RES) || (g_rd.tiny_want && !g_rd.tiny_buf) || g_rd.tiny_building;
}

/* One piece of the reader's work, covers first (with g_rd.m held, let go meanwhile): a
 * cover; the previews' file read; or the next albums' previews made from their covers */
static void rd_step(void)
{
    if (g_rd.nreq && g_rd.nres < RD_RES) { rd_serve(); return; }
    if (g_rd.tiny_want && !g_rd.tiny_buf) {
        g_rd.tiny_want = 0;
        g_rd.busy = 1;
        pthread_mutex_unlock(&g_rd.m);
        unsigned char *b = NULL;
        size_t n = 0;
        int got = library_tiny_load(g_rd.lib, &b, &n);
        int built = library_tiny_built(b, n);
        pthread_mutex_lock(&g_rd.m);
        g_rd.busy = 0;
        /* none made, or made before the store had them all: made from the covers, once a run
         * (a file that can't be read isn't made again and again: a whole pass over the covers
         * at every try) */
        if (got >= 0 && !built && !g_rd.tiny_building && !g_rd.tiny_made) {
            g_rd.tiny_building = 1;
            g_rd.tiny_made = 1;
            g_rd.tiny_next = 0;
        }
        if (b && !g_rd.tiny_buf) { g_rd.tiny_buf = b; g_rd.tiny_len = n; }
        else library_tiny_free(b, n);
        return;
    }
    if (g_rd.tiny_building) {
        int64_t next = g_rd.tiny_next;
        g_rd.busy = 1;
        pthread_mutex_unlock(&g_rd.m);
        int r = library_tiny_build(g_rd.lib, &next, 64);
        pthread_mutex_lock(&g_rd.m);
        g_rd.busy = 0;
        g_rd.tiny_next = next;
        if (r != 0) {                             /* all made (or no store): read again, whole */
            g_rd.tiny_building = 0;
            g_rd.tiny_want = r == 1;
        }
    }
}

static void *rd_thread(void *arg)
{
    (void)arg;
    thread_nice(5);                               /* (behind the music and the screen) */
    pthread_mutex_lock(&g_rd.m);
    for (;;) {
        while (!g_rd.stop && !rd_has_work()) pthread_cond_wait(&g_rd.c, &g_rd.m);
        if (g_rd.stop) break;
        rd_step();
    }
    free(g_rd.large);
    g_rd.large = NULL;
    g_rd.on = 0;
    pthread_cond_broadcast(&g_rd.c);
    pthread_mutex_unlock(&g_rd.m);
    return NULL;
}

void ui_covers_reader_start(void)
{
    pthread_mutex_lock(&g_rd.m);
    int start = !g_rd.on && S.lib;
    if (start) { g_rd.lib = S.lib; g_rd.stop = 0; g_rd.on = 1; }
    pthread_mutex_unlock(&g_rd.m);
    if (start && thread_detached(rd_thread, NULL, 64 * 1024) != 0) {
        pthread_mutex_lock(&g_rd.m);
        g_rd.on = 0;
        pthread_mutex_unlock(&g_rd.m);
    }
}

void ui_covers_reader_stop(void)
{
    pthread_mutex_lock(&g_rd.m);
    g_rd.stop = 1;
    g_rd.nreq = 0;
    pthread_cond_broadcast(&g_rd.c);
    while (g_rd.on) pthread_cond_wait(&g_rd.c, &g_rd.m);   /* (a read under way finished: nothing reads the library after this) */
    for (int k = 0; k < g_rd.nres; k++) free(g_rd.res[k].px);
    g_rd.nres = 0;
    library_tiny_free(g_rd.tiny_buf, g_rd.tiny_len);
    g_rd.tiny_buf = NULL;
    g_rd.tiny_want = g_rd.tiny_building = 0;
    pthread_mutex_unlock(&g_rd.m);
}

static void covers_in_poll(lv_timer_t *t);

/* The poll that brings in what the reader read: running (made the first time) */
static void rd_poll_arm(void)
{
    if (!g_rd.poll) g_rd.poll = lv_timer_create(covers_in_poll, RD_POLL_MS, NULL);
    if (!g_rd.poll) return;
    lv_timer_set_period(g_rd.poll, RD_POLL_MS);   /* (a cover asked for: brought in at once) */
    lv_timer_resume(g_rd.poll);
}

/* An album's cover at e px asked of the reader, for the rows or the albums' grid (the same one waiting: left where
 * it is) */
static void rd_ask_cover(int64_t id, int e, int grid)
{
    pthread_mutex_lock(&g_rd.m);
    int k = 0;
    while (k < g_rd.nreq && (g_rd.req[k].id != id || g_rd.req[k].grid != grid || g_rd.req[k].e != e)) k++;
    if (k == g_rd.nreq && !g_rd.stop) {
        if (g_rd.nreq == RD_REQ) memmove(g_rd.req, g_rd.req + 1, sizeof g_rd.req[0] * (RD_REQ - 1)), g_rd.nreq--;   /* (the oldest let go) */
        g_rd.req[g_rd.nreq++] = (struct rd_req){id, e, g_rd.gen, grid};
        pthread_cond_signal(&g_rd.c);
    }
    pthread_mutex_unlock(&g_rd.m);
    rd_poll_arm();
}

/* An album's cover asked of the reader for the rows */
void rd_request(int64_t id)
{
    if (g_cov) rd_ask_cover(id, g_cov->e, 0);
}

/* ...for the albums' grid, at its covers' size: given to it when read (grid_cover_in). The newest asked are read
 * first: ask the tiles shown last. */
void rd_request_grid(int64_t id, int e)
{
    rd_ask_cover(id, e, 1);
}

/* Covers asked for before now let go (a reset, the covers' memory given back) */
void rd_forget(void)
{
    pthread_mutex_lock(&g_rd.m);
    g_rd.gen++;
    g_rd.nreq = 0;
    for (int k = 0; k < g_rd.nres; k++) free(g_rd.res[k].px);
    g_rd.nres = 0;
    pthread_cond_broadcast(&g_rd.c);
    pthread_mutex_unlock(&g_rd.m);
}

static int g_rd_applied;   /* (tests: covers the reader brought to rows) */
int ui_test_covers_read(void) { return g_rd_applied; }

/* The previews' file asked of the reader (a list with covers shown, or its covers changed) */
void rd_tiny_want(void)
{
    pthread_mutex_lock(&g_rd.m);
    if (!g_rd.stop) { g_rd.tiny_want = 1; pthread_cond_signal(&g_rd.c); }
    pthread_mutex_unlock(&g_rd.m);
    rd_poll_arm();
}

int ui_test_previews(void) { return g_previews_drawn; }

int ui_test_covers_pending(void)
{
    pthread_mutex_lock(&g_rd.m);
    int n = g_rd.nreq + g_rd.nres + g_rd.busy + g_rd.tiny_want + g_rd.tiny_building + (g_rd.tiny_buf != NULL);
    pthread_mutex_unlock(&g_rd.m);
    return n;
}

static void cache_put(int64_t id, int ok, const uint16_t *px);

/* Every RD_POLL_MS while covers are asked for: those read go into the cache and their rows.
 * With the screen off, while the reader's thread only makes the previews (minutes of it
 * on a large library), every RD_SLOW_MS: nothing is drawn meanwhile. */
static void covers_in_poll(lv_timer_t *t)
{
    pthread_mutex_lock(&g_rd.m);
    if (!g_rd.on && !g_rd.stop && rd_has_work()) {   /* (no thread: one piece here) */
        g_rd.lib = S.lib;
        rd_step();
    }
    struct rd_res got[RD_RES];
    int n = g_rd.nres, idle;
    memcpy(got, g_rd.res, sizeof got[0] * (size_t)n);
    g_rd.nres = 0;
    if (g_rd.tiny_buf) {                          /* the previews' file, mapped: kept until covers change */
        library_tiny_free(g_tiny, g_tiny_len);
        g_tiny = g_rd.tiny_buf;
        g_tiny_len = g_rd.tiny_len;
        g_rd.tiny_buf = NULL;
    }
    idle = !g_rd.nreq && !g_rd.busy && !g_rd.tiny_want && !g_rd.tiny_building;
    int slow = S.asleep && g_rd.on && !g_rd.nreq && !n;   /* (no thread: the poll does the work, RD_POLL_MS) */
    pthread_cond_broadcast(&g_rd.c);              /* (room for more) */
    unsigned gen = g_rd.gen;
    pthread_mutex_unlock(&g_rd.m);
    for (int k = 0; k < n; k++) {
        if (got[k].gen == gen && got[k].grid) grid_cover_in(got[k].id, got[k].e, got[k].ok, got[k].px);
        else if (got[k].gen == gen && g_cov && got[k].e == g_cov->e) {
            cache_put(got[k].id, got[k].ok, got[k].px);
            for (int j = 0; j < SLOTS; j++)
                if (S.cov_id[j] == COV_LATER_OF(got[k].id)) { slot_cover_show(j, got[k].id, got[k].ok ? got[k].px : NULL, 1); g_rd_applied++; }
        }
        free(got[k].px);
    }
    if (idle) lv_timer_pause(t);
    else lv_timer_set_period(t, slow ? RD_SLOW_MS : RD_POLL_MS);
}

/* The wheel at rest: the covers rows still want, asked again (one let go while it spun) */
static void covers_later_fire(lv_timer_t *t)
{
    if (lv_tick_elaps(g_last_step_ms) < COV_LATER_MS) return;   /* (still turning: wait on) */
    lv_timer_pause(t);
    for (int j = 0; g_cov && j < SLOTS; j++)
        if (COV_IS_LATER(S.cov_id[j]) && S.slot_shown[j]) rd_request(-2 - S.cov_id[j]);
}

void covers_later_arm(void)
{
    if (!g_cov_later) {
        g_cov_later = lv_timer_create(covers_later_fire, COV_LATER_MS / 3, NULL);
        if (!g_cov_later) return;
    }
    lv_timer_reset(g_cov_later);
    lv_timer_resume(g_cov_later);
}

/* Slot j's picture drawn again: its pixels changed (the same descriptor: LVGL's cache lets go of it) */
static void slot_cover_drawn(int j)
{
    lv_image_cache_drop(&S.cov_dsc[j]);
    lv_image_set_src(S.row_cov[j], &S.cov_dsc[j]);
    lv_obj_invalidate(S.row_cov[j]);
}

/* Slot j shows picture px of id (NULL: none: a cover's place a plain square) */
void slot_cover_show(int j, int64_t id, const uint16_t *px, int cover)
{
    uint16_t *to = cov_slot(j);
    int cs = S.cov_size;
    if (px && cs == g_cov->e) memcpy(to, px, sizeof(uint16_t) * cs * cs);
    else if (px) lay_scale_565(px, g_cov->e, to, cs);   /* (a lower row's: shrunk to it) */
    else if (cover) {
        uint16_t c = rgb565_of(T()->surface);
        for (int k = 0; k < cs * cs; k++) to[k] = c;
    }
    S.cov_id[j] = id;
    S.cov_has[j] = px != NULL;
    if (px || cover) slot_cover_drawn(j);
}

/* Album id's preview (g_tiny), enlarged smoothly to cs x cs RGB565 into to: 1 if it has one.
 * While the wheel spins, until its cover is read (a row's, a grid's tile). */
int cover_preview(int64_t id, uint16_t *to, int cs)
{
    uint16_t t[LIB_TINY * LIB_TINY];
    if (!g_tiny || library_tiny_get(g_tiny, g_tiny_len, id, t) != 0) return 0;
    for (int y = 0; y < cs; y++) {
        int fy = ((2 * y + 1) * LIB_TINY * 128) / cs - 128;   /* (in 256ths of a cell, from the first cell's middle) */
        if (fy < 0) fy = 0;
        int y0 = fy >> 8, wy = fy & 255, y1 = y0 + 1 < LIB_TINY ? y0 + 1 : y0;
        for (int x = 0; x < cs; x++) {
            int fx = ((2 * x + 1) * LIB_TINY * 128) / cs - 128;
            if (fx < 0) fx = 0;
            int x0 = fx >> 8, wx = fx & 255, x1 = x0 + 1 < LIB_TINY ? x0 + 1 : x0;
            uint16_t a = t[y0 * LIB_TINY + x0], b = t[y0 * LIB_TINY + x1], c = t[y1 * LIB_TINY + x0], d = t[y1 * LIB_TINY + x1];
            int ch[3];
            static const int SH[3] = {11, 5, 0}, MK[3] = {31, 63, 31};
            for (int k = 0; k < 3; k++) {
                int pa = (a >> SH[k]) & MK[k], pb = (b >> SH[k]) & MK[k], pc = (c >> SH[k]) & MK[k], pd = (d >> SH[k]) & MK[k];
                int top = pa * (256 - wx) + pb * wx, bot = pc * (256 - wx) + pd * wx;
                ch[k] = (top * (256 - wy) + bot * wy + 32768) >> 16;
            }
            to[y * cs + x] = (uint16_t)(ch[0] << 11 | ch[1] << 5 | ch[2]);
        }
    }
    g_previews_drawn++;
    return 1;
}

/* The previews asked of the reader if they aren't here yet (a grid of covers shown: for a spin) */
void cover_previews_want(void)
{
    if (!g_tiny) rd_tiny_want();
}

/* Slot j shows album id's preview, enlarged smoothly to the row's cover: 1 if it has one */
int slot_preview(int j, int64_t id)
{
    if (!cover_preview(id, cov_slot(j), S.cov_size)) return 0;
    S.cov_has[j] = 1;
    slot_cover_drawn(j);
    return 1;
}

/* A cover read by the reader, into the cache (the least recently used place) */
static void cache_put(int64_t id, int ok, const uint16_t *px)
{
    struct cov *e = &g_cov->cache[0];
    for (int k = 0; k < g_cov->n_cache; k++) {
        struct cov *c = &g_cov->cache[k];
        if (c->used && c->id == id) { e = c; break; }
        if (c->used < e->used) e = c;
    }
    e->id = id;
    e->used = ++g_cov->tick;
    e->ok = ok;
    if (ok) memcpy(e->px, px, sizeof(uint16_t) * g_cov->e * g_cov->e);
}
