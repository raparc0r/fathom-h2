/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Updates over Wi-Fi (Settings > About > Check for updates), on a worker
 * thread at the lowest priority (nice 19: the audio thread is SCHED_FIFO and
 * the UI comes first too), one step at a time, each only when asked (the
 * check also by itself three times a day when Settings > About > Check automatically
 * is on, quietly: updater_check_quiet):
 *
 *   check     GitHub's latest release (pre-releases and drafts aren't
 *             "latest"); offered only if it's newer than this one
 *   start     the zip to the card (fathom/update/), its size and GitHub's
 *             SHA-256 checked, its sd/ unpacked beside it and every file
 *             checked against the zip's SHA256SUMS; streamed throughout
 *   install   the files renamed into place, the kernel last; then the
 *             player restarts the H2 (updater_installed)
 *
 * Back cancels anything before the install, and the stage goes. Space on the
 * card is checked before the download (an estimate) and after it (exactly).
 */
#include "updater.h"
#include "core/thread.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "core/lang.h"   /* N_(): a text the UI translates */
#include "net/http.h"
#include "net/netclock.h"
#include "net/update.h"
#include "sys/uninstall.h"

#define INSTALL_AGAIN N_("Couldn't install it: restart the player to try again")

static struct {
    pthread_mutex_t mu;
    char card[256], stage[300], zip[512], api[512];
    ui_update_t st;
    update_release_t rel;
    unsigned seq;
    volatile int abort;
    int running;                     /* a worker is out */
    int installed;
    int ready_kept;                  /* the install failed before anything moved: the stage is still ready */
    int quiet;                       /* the check out is the automatic one: nothing on the screen */
    int quiet_result;                /* its answer, until read: 1 answered, -1 none */
    char quiet_tag[32];              /* a newer release it found, or "" */
} U = {.mu = PTHREAD_MUTEX_INITIALIZER};

static void changed_locked(void) { U.seq++; }

/* The worker's next step (not once cancelled: the screen has gone). */
static void set_state(int state, uint64_t total)
{
    pthread_mutex_lock(&U.mu);
    if (!flag_get(&U.abort)) {
        U.st.state = state;
        U.st.done = 0;
        U.st.total = total;
        changed_locked();
    }
    pthread_mutex_unlock(&U.mu);
}

/* (with the lock) */
static void fail_locked(int err, const char *text)
{
    U.st.state = UI_UPD_FAILED;
    snprintf(U.st.message, sizeof U.st.message, "%s", text ? text : update_error_text(err));
    U.st.need_mb = 0;
    changed_locked();
}

static void progress(uint64_t done, uint64_t total, void *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&U.mu);
    U.st.done = done;
    U.st.total = total;
    changed_locked();
    pthread_mutex_unlock(&U.mu);
}

/* The download's: its total is the size GitHub gave (the server may not say). */
static void dl_progress(uint64_t done, uint64_t total, void *ctx)
{
    (void)total;
    progress(done, (uint64_t)U.rel.size, ctx);
}

/* What an install keeps beside the new files: the kernel's and the player's
 * copies (uImage.prev, fathom/bin/fathom-player.prev), their sizes now. */
static int64_t kept_size(void)
{
    static const char *const kept[] = {"uImage", "fathom/bin/fathom-player"};
    int64_t n = 0;
    for (size_t i = 0; i < sizeof kept / sizeof *kept; i++) {
        char p[300];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", U.card, kept[i]);
        if (stat(p, &st) == 0) n += (int64_t)st.st_size;
    }
    return n;
}

/* ---- the steps (each its own thread) ---- */

static void *check_thread(void *arg)
{
    (void)arg;
    thread_nice(19);
    char *buf = malloc(UPDATE_ANSWER_MAX);
    long n = buf ? http_get_retry(U.api, buf, UPDATE_ANSWER_MAX, &U.abort) : -1;
    int err = update_check_error(n);
    update_release_t r;
    int parsed = n > 0 ? update_parse_release(buf, (size_t)n, &r) : -1;
    if (n <= 0) memset(&r, 0, sizeof r);
    fprintf(stderr, "update: asked %s: %ld bytes, latest %s, %s\n", U.api, n, r.tag[0] ? r.tag : "-",
            parsed ? "no zip" : r.asset);
    free(buf);
    pthread_mutex_lock(&U.mu);
    if (U.quiet) {                   /* only a newer release shows, as if asked */
        int newer = n > 0 && !parsed && update_is_newer(r.tag, U.st.current);
        U.quiet = 0;
        /* (one too long was an answer too: asking again in an hour would get the same) */
        U.quiet_result = n > 0 || err == UPDATE_ERR_TOO_LONG ? 1 : -1;
        snprintf(U.quiet_tag, sizeof U.quiet_tag, "%s", newer ? r.tag : "");
        if (newer) {
            U.rel = r;
            U.st.size = r.size;
            snprintf(U.st.latest, sizeof U.st.latest, "%s", r.tag);
            U.st.state = UI_UPD_AVAILABLE;
        }
        U.running = 0;
        changed_locked();
        pthread_mutex_unlock(&U.mu);
        return NULL;
    }
    snprintf(U.st.latest, sizeof U.st.latest, "%s", r.tag);
    if (flag_get(&U.abort)) U.st.state = UI_UPD_IDLE;
    else if (err == UPDATE_ERR_NET) fail_locked(err, netclock_unset() ? netclock_why(NULL) : NULL);   /* (HTTPS needs the date: asked for) */
    else if (err) fail_locked(err, NULL);
    else if (r.tag[0] && !update_is_newer(r.tag, U.st.current)) U.st.state = UI_UPD_LATEST;
    else if (parsed) fail_locked(UPDATE_ERR_ANSWER, NULL);   /* newer, but nothing to install */
    else {
        U.rel = r;
        U.st.size = r.size;
        U.st.state = UI_UPD_AVAILABLE;
    }
    U.running = 0;
    changed_locked();
    pthread_mutex_unlock(&U.mu);
    return NULL;
}

/* Not enough room: says how much is needed, in MB (the UI puts the two
 * together in its language: a text made here would never translate). */
static void no_space_locked(int64_t need)
{
    fail_locked(UPDATE_ERR_SPACE, NULL);
    U.st.need_mb = (int)((need + (1 << 20) - 1) >> 20);
}

static void *download_thread(void *arg)
{
    (void)arg;
    thread_nice(19);
    const update_release_t *r = &U.rel;
    const char *why = NULL;             /* (said in place of err's own words) */
    int err = UPDATE_OK, nospace = 0;
    long cluster = 32768;
    /* An install that began and failed: its stage is what finishes it at the
     * next start, and mustn't go for a new download (updater_do doesn't let
     * one start; this is the same rule where the stage is removed). */
    if (update_install_begun(U.stage)) {
        pthread_mutex_lock(&U.mu);
        fail_locked(UPDATE_ERR_INSTALL, INSTALL_AGAIN);
        U.running = 0;
        pthread_mutex_unlock(&U.mu);
        return NULL;
    }
    int64_t free_now = update_free_space(U.card, &cluster);
    /* The zip, then its sd/ (about twice the zip) beside it, and the kernel's
     * copy: an estimate here, exact once the zip is in */
    int64_t need = r->size * 3 + (16 << 20);
    if (free_now >= 0 && free_now < need) { nospace = 1; goto out; }
    update_remove_tree(U.stage);
    if (mkdir(U.stage, 0755)) { err = UPDATE_ERR_WRITE; goto out; }
    snprintf(U.zip, sizeof U.zip, "%s/%s", U.stage, r->asset);
    set_state(UI_UPD_DOWNLOADING, (uint64_t)r->size);
    /* (no more than GitHub's size: it's exact, and a byte more is already damaged) */
    int64_t got = http_download_retry_cap(r->url, U.zip, (uint64_t)r->size, dl_progress, NULL, &U.abort);
    fprintf(stderr, "update: %s: %lld of %lld bytes\n", r->url, (long long)got, (long long)r->size);
    if (flag_get(&U.abort)) { err = UPDATE_ERR_CANCELLED; goto out; }
    /* the card, not the network (the room was reckoned before, but other things are written meanwhile) */
    if (got == HTTP_ERR_FULL) { err = UPDATE_ERR_SPACE; why = N_("The card is nearly full"); goto out; }
    if (got == HTTP_ERR_WRITE) { err = UPDATE_ERR_WRITE; goto out; }
    if (got == HTTP_ERR_TOO_BIG) { err = UPDATE_ERR_DAMAGED; goto out; }
    if (got < 0) { err = UPDATE_ERR_DOWNLOAD; goto out; }
    if (got != r->size) { err = UPDATE_ERR_DAMAGED; goto out; }
    if (r->sha256[0]) {
        char hex[65];
        set_state(UI_UPD_VERIFYING, (uint64_t)r->size);
        if (update_file_sha256(U.zip, hex, progress, NULL, &U.abort)) {
            err = flag_get(&U.abort) ? UPDATE_ERR_CANCELLED : UPDATE_ERR_WRITE;
            goto out;
        }
        if (strcmp(hex, r->sha256)) {
            fprintf(stderr, "update: SHA-256 %s, GitHub says %s\n", hex, r->sha256);
            err = UPDATE_ERR_DAMAGED;
            goto out;
        }
    }
    need = update_stage_needs(U.zip, cluster, kept_size());
    if (need < 0) { err = UPDATE_ERR_ZIP; goto out; }
    free_now = update_free_space(U.card, NULL);
    if (free_now >= 0 && free_now < need) { nospace = 1; goto out; }
    set_state(UI_UPD_UNPACKING, 0);
    err = update_stage(U.zip, U.stage, progress, NULL, &U.abort);
    unlink(U.zip);                   /* (its room is the kernel copy's at the install) */
    fprintf(stderr, "update: staged %s: %s\n", r->tag, err ? update_error_text(err) : "ok");
out:;
    /* (asked once: a cancel that came between two askings left the unpacked update on the card,
     * megabytes of it, and offered the update again as if it had been removed) */
    int cancelled = err == UPDATE_ERR_CANCELLED || flag_get(&U.abort);
    if (err != UPDATE_OK || nospace || cancelled) update_remove_tree(U.stage);
    pthread_mutex_lock(&U.mu);
    if (cancelled) U.st.state = UI_UPD_AVAILABLE;   /* (offered again) */
    else if (err) fail_locked(err, why);
    else if (nospace) no_space_locked(need);
    else U.st.state = UI_UPD_READY;
    U.st.done = U.st.total = 0;
    U.running = 0;
    changed_locked();
    pthread_mutex_unlock(&U.mu);
    return NULL;
}

int updater_keep_update(const char *card, const char *stage)
{
    char incoming[600], kept[64];
    snprintf(incoming, sizeof incoming, "%s/sd/update.upt", stage);
    int r = uninstall_keep_update(card, incoming, kept, sizeof kept);
    if (r > 0) fprintf(stderr, "update: update.upt isn't Fathom's: set aside as %s\n", kept);
    else if (r < 0) fprintf(stderr, "update: update.upt isn't Fathom's and can't be set aside\n");
    return r;
}

static void *install_thread(void *arg)
{
    (void)arg;
    int err;
    /* Uninstall Fathom has made HiBy's file ready as update.upt, for the
     * restart into HiBy's recovery: the update's own update.upt (Fathom's
     * installer) would replace it. Refused, nothing moved (the update stays
     * ready: Install again once the uninstall is done or cancelled). Any
     * other update.upt that isn't Fathom's is set aside first. */
    if (uninstall_pending(U.card)) err = UPDATE_ERR_UNINSTALL;
    else if (updater_keep_update(U.card, U.stage) < 0) err = UPDATE_ERR_WRITE;
    else err = update_install(U.card, U.stage);
    int begun = err && update_install_begun(U.stage);
    int64_t need = 0;
    if (err == UPDATE_ERR_SPACE)         /* the old kernel's and player's copies, and the modules' beside them */
        need = kept_size() + (2 << 20);
    fprintf(stderr, "update: install %s: %s\n", U.rel.tag, !err ? "done" : begun ? "failed, begun" : "failed, nothing moved");
    pthread_mutex_lock(&U.mu);
    /* A failed install that had begun keeps its marker: the next start tries
     * again (and nothing here may remove the stage meanwhile). One that
     * failed before anything moved leaves the update ready: Install again,
     * once there's room. */
    if (err && begun) fail_locked(err, INSTALL_AGAIN);
    else if (err) {
        if (err == UPDATE_ERR_SPACE) no_space_locked(need);
        else fail_locked(err, NULL);
        U.ready_kept = 1;
    }
    else { U.st.state = UI_UPD_RESTARTING; U.installed = 1; }
    U.running = 0;
    changed_locked();
    pthread_mutex_unlock(&U.mu);
    return NULL;
}

static void *discard_thread(void *arg)
{
    (void)arg;
    thread_nice(19);
    update_remove_tree(U.stage);
    pthread_mutex_lock(&U.mu);
    U.running = 0;
    changed_locked();
    pthread_mutex_unlock(&U.mu);
    return NULL;
}

/* (with the lock) A step on its thread; 0 if one is already out. */
static int run_locked(void *(*fn)(void *))
{
    if (U.running) return 0;
    U.running = 1;
    flag_set(&U.abort, 0);
    if (thread_detached(fn, NULL, 0)) { U.running = 0; return 0; }
    return 1;
}

/* ---- the platform's side ---- */

void updater_init(const char *card, const char *version, const char *api)
{
    pthread_mutex_lock(&U.mu);
    snprintf(U.card, sizeof U.card, "%s", card);
    snprintf(U.stage, sizeof U.stage, "%s/fathom/update", card);
    snprintf(U.api, sizeof U.api, "%s", api && api[0] ? api : UPDATE_API);
    snprintf(U.st.current, sizeof U.st.current, "%s", version);
    U.st.state = UI_UPD_IDLE;
    pthread_mutex_unlock(&U.mu);
}

void updater_ui_state(ui_update_t *st)
{
    pthread_mutex_lock(&U.mu);
    *st = U.st;
    /* (what updater_do's check does without the network: see there) */
    st->no_net = U.st.state == UI_UPD_FAILED && !U.running && (U.ready_kept || update_install_begun(U.stage));
    pthread_mutex_unlock(&U.mu);
}

void updater_do(int what)
{
    pthread_mutex_lock(&U.mu);
    int s = U.st.state;
    switch (what) {
    case UI_UPD_CHECK:
        if (U.running && U.quiet) {      /* asked during the automatic check: it answers here */
            U.quiet = 0;
            U.st.state = UI_UPD_CHECKING;
            U.st.message[0] = '\0';
        } else if (s == UI_UPD_FAILED && !U.running && update_install_begun(U.stage)) {
            /* An install that began: only the restart finishes it. A check
             * here led to a new download, which removed its stage: the new
             * player left with the old kernel, and "up to date". */
            fail_locked(UPDATE_ERR_INSTALL, INSTALL_AGAIN);
        } else if (s == UI_UPD_FAILED && !U.running && U.ready_kept) {
            U.ready_kept = 0;            /* nothing moved, the stage as it was: ready again */
            U.st.state = UI_UPD_READY;
            U.st.message[0] = '\0';
            U.st.need_mb = 0;
        } else if (s <= UI_UPD_AVAILABLE || s == UI_UPD_FAILED) {
            if (run_locked(check_thread)) { U.st.state = UI_UPD_CHECKING; U.st.message[0] = '\0'; }
        }
        break;
    case UI_UPD_START:
        if (s == UI_UPD_AVAILABLE && run_locked(download_thread)) {
            U.st.state = UI_UPD_DOWNLOADING;
            U.st.done = 0;
            U.st.total = (uint64_t)U.rel.size;
        }
        break;
    case UI_UPD_CANCEL:
        if (s >= UI_UPD_DOWNLOADING && s <= UI_UPD_UNPACKING) {
            flag_set(&U.abort, 1);                                 /* the worker cleans up */
            U.st.state = UI_UPD_AVAILABLE;
        } else if (s == UI_UPD_READY) {
            U.st.state = UI_UPD_AVAILABLE;
            run_locked(discard_thread);
        } else if (s == UI_UPD_CHECKING) {
            flag_set(&U.abort, 1);
        }
        break;
    case UI_UPD_INSTALL:
        if (s == UI_UPD_READY && run_locked(install_thread)) U.st.state = UI_UPD_INSTALLING;
        break;
    }
    changed_locked();
    pthread_mutex_unlock(&U.mu);
}

int updater_check_quiet(void)
{
    pthread_mutex_lock(&U.mu);
    int s = U.st.state, ok = 0;
    /* (not over a failed install: its stage waits for the restart, or for Try again) */
    int waits = s == UI_UPD_FAILED && (U.ready_kept || update_install_begun(U.stage));
    if (!waits && (s == UI_UPD_IDLE || s == UI_UPD_LATEST || s == UI_UPD_FAILED)) {
        U.quiet = 1;                     /* (the worker reads it under the lock, after this) */
        ok = run_locked(check_thread);
        if (!ok) U.quiet = 0;
    }
    pthread_mutex_unlock(&U.mu);
    return ok;
}

int updater_quiet_result(char *tag, size_t cap)
{
    pthread_mutex_lock(&U.mu);
    int r = U.quiet_result;
    U.quiet_result = 0;
    snprintf(tag, cap, "%s", U.quiet_tag);
    pthread_mutex_unlock(&U.mu);
    return r;
}

void updater_refuse(const char *why)
{
    pthread_mutex_lock(&U.mu);
    if (!U.running && U.st.state < UI_UPD_DOWNLOADING) fail_locked(UPDATE_ERR_NET, why);
    pthread_mutex_unlock(&U.mu);
}

unsigned updater_seq(void)
{
    pthread_mutex_lock(&U.mu);
    unsigned s = U.seq;
    pthread_mutex_unlock(&U.mu);
    return s;
}

int updater_busy(void)
{
    pthread_mutex_lock(&U.mu);
    int b = U.st.state >= UI_UPD_DOWNLOADING && U.st.state <= UI_UPD_RESTARTING;
    pthread_mutex_unlock(&U.mu);
    return b;
}

int updater_installed(void)
{
    pthread_mutex_lock(&U.mu);
    int i = U.installed;
    U.installed = 0;
    pthread_mutex_unlock(&U.mu);
    return i;
}
