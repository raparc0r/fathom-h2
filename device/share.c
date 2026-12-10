/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The network drive: a worker thread runs fathom-share (lighttpd's WebDAV over
 * HTTPS, with the H2's own certificate from tlscert.c, and mdnsd, from the
 * card) while the drive is wanted and Wi-Fi is connected, and
 * stops it otherwise. While it runs, it reads lighttpd's access log (methods
 * and status codes only) to tell the player when music was added, moved or
 * deleted (for a rescan once it's quiet) and when files are being copied
 * (the H2 stays awake). Like wifi.c.
 *
 * The card's reserve (share_room.h): with under 64 MB free, the drive is
 * started again with what takes room on the card refused (fathom-share on
 * DIR full: an upload, a copy or a new folder gets 403 Forbidden, reading,
 * renaming and deleting go on), and again as before once there's 80 MB.
 * lighttpd has no free-space check of its own, and the H2's has no module
 * that could make one (no Lua for mod_magnet), so the free space is looked
 * at here, once a second while the drive is on. An upload under way as the
 * card passes the line is cut by the restart (a few MB past it at most: the
 * second before it's seen and lighttpd's 2 s to stop), and the computer
 * says the copy failed. */
#include "share.h"
#include "share_room.h"
#include "shell.h"
#include "tlscert.h"
#include "core/clock.h"
#include "core/thread.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define FATHOM_SHARE "/usr/sbin/fathom-share"
#define ACCESS_LOG   "/var/run/fathom-share/access.log"
#define LIGHTTPD_PID "/var/run/fathom-share/lighttpd.pid"   /* (the script's own "alive") */
#define HOST         "fathom-h2.local"
#define USER         "fathom"
#define CERT_KEY     "/mnt/sd/fathom/keys/drive.key"   /* (fathom-share reads them from there) */
#define CERT_CRT     "/mnt/sd/fathom/keys/drive.crt"
#define QUIET_MS     10000      /* no change for this long: the music folder is looked at again */
#define BUSY_MS      120000

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    char music[512];
    int want, wifi, restart;
    int down;                   /* share_shutdown: the player is going, nothing is started again */
    int tried;                  /* the worker has started lighttpd (or tried) this session */
    unsigned kick;              /* +1 with each of the above changed: the worker looks */
    char password[65];          /* (up to 64 bytes: one hand-written in settings.ini, not cut) */
    /* what the UI sees */
    int state;                  /* UI_SHARE_* */
    char ip[16];
    char cert[24];              /* the certificate's fingerprint, its start */
    unsigned seq;
    /* activity */
    uint32_t last_change, last_xfer;
    int changed;
} S = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};

static void set_state(int st)
{
    pthread_mutex_lock(&S.mu);
    if (S.state != st) { S.state = st; S.seq++; }
    pthread_mutex_unlock(&S.mu);
}

/* Bytes free on the card that holds dir; -1 if it can't be told. */
static int64_t card_free(const char *dir)
{
    struct statvfs v;
    if (statvfs(dir, &v)) return -1;
    return (int64_t)v.f_bavail * (int64_t)v.f_frsize;
}

/* Cleared through a volatile pointer: a plain memset of a buffer no longer
 * read can be dropped by the compiler (the password left on the stack). */
static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

/* What the script said on stderr with nothing gone wrong ("share: left up-X: it was being moved
 * into place when the power went"): to the player's log, a line each. It was kept only to say why
 * a start failed, and thrown away at off: the line reached no log. */
static void said(char *out)
{
    char *save = NULL;
    for (char *l = strtok_r(out, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
        if (*l) fprintf(stderr, "%s\n", l);
}

static void script_off(void)
{
    char out[600] = "";
    sh_run(FATHOM_SHARE " off 2>&1 >/dev/null", out, sizeof out);
    said(out);
}

/* full: what takes room on the card refused (share_room.h) */
static int start(const char *music, const char *password, int full)
{
    char qm[600], qp[4 * 64 + 3], c[1000], err[600] = "", fp[24];   /* (a password of 64 bytes, all quotes) */
    if (tlscert_ensure(CERT_KEY, CERT_CRT, HOST, fp, sizeof fp)) return -1;
    pthread_mutex_lock(&S.mu);
    snprintf(S.cert, sizeof S.cert, "%s", fp);
    pthread_mutex_unlock(&S.mu);
    if (sh_quote(music, qm, sizeof qm) || sh_quote(password, qp, sizeof qp)) {   /* (cut: another folder, another password) */
        fprintf(stderr, "share: the music folder's name or the password is too long\n");
        wipe(qp, sizeof qp);
        return -1;
    }
    snprintf(c, sizeof c, "printf '%%s\\n' %s | " FATHOM_SHARE " on %s%s 2>&1 >/dev/null", qp, qm, full ? " full" : "");
    int st = sh_run(c, err, sizeof err);
    wipe(qp, sizeof qp); wipe(c, sizeof c);           /* (the password in both, done with) */
    if (st) {
        /* (why: the script's last line. Its first was taken, which since the script says what an
         * upload left behind was "share: left up-X", and the reason after it reached no log) */
        size_t n = strlen(err);
        while (n && err[n - 1] == '\n') err[--n] = '\0';
        char *why = strrchr(err, '\n');
        if (why) { *why++ = '\0'; said(err); } else why = err;
        fprintf(stderr, "share: didn't start: %s\n", why);
        return -1;
    }
    said(err);
    if (full) fprintf(stderr, "share: on (https://" HOST "/, certificate %s), uploads refused: under %d MB free on the card\n",
                      fp, SHARE_RESERVE_MB);
    else fprintf(stderr, "share: on (https://" HOST "/, certificate %s)\n", fp);
    return 0;
}

static void stop(void)
{
    script_off();
    fprintf(stderr, "share: off\n");
}

/* New lines of the access log ("METHOD STATUS"): what happened. The log is
 * emptied once it's grown (lighttpd appends, so it carries on at the start). */
static long log_pos;

static void read_log(void)
{
    FILE *f = fopen(ACCESS_LOG, "re");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) == 0 && ftell(f) < log_pos) log_pos = 0;   /* emptied */
    fseek(f, log_pos, SEEK_SET);
    char line[128];
    int change = 0, xfer = 0;
    while (fgets(line, sizeof line, f)) {
        char m[16];
        int code = 0;
        if (sscanf(line, "%15s %d", m, &code) != 2 || code < 200 || code >= 300) continue;
        if (!strcmp(m, "PUT") || !strcmp(m, "DELETE") || !strcmp(m, "MOVE") || !strcmp(m, "COPY") ||
            !strcmp(m, "MKCOL")) change = 1;
        if (change || !strcmp(m, "GET")) xfer = 1;
    }
    log_pos = ftell(f);
    fclose(f);
    if (log_pos > 32768) {                   /* empty it */
        FILE *t = fopen(ACCESS_LOG, "we");
        if (t) fclose(t);
        log_pos = 0;
    }
    uint32_t now = clock_ms32();
    pthread_mutex_lock(&S.mu);
    if (change) { S.last_change = now; S.changed = 1; }
    if (xfer) S.last_xfer = now;
    pthread_mutex_unlock(&S.mu);
}

static void *worker(void *arg)
{
    (void)arg;
    int running = 0, failed = 0;
    int full = 0;                                /* started with uploads refused (share_room.h) */
    sh_revive_t again = {0};                     /* (see shell.h: lighttpd gone) */
    uint32_t looked_at = 0;
    unsigned seen = ~0u;
    sh_wait_home(3000);                          /* (Home first: shell.h) */
    /* One left from a player that crashed is stopped first. Here, not in
     * share_init: the script (a shell, seq, two rm, a sync of everything) was
     * 40 to 80 ms of the main thread before Home was drawn. Nothing can start
     * a drive before it's done: only this thread starts one, in the loop below,
     * whatever share_set() and share_set_wifi() ask for meanwhile. */
    script_off();
    for (;;) {
        pthread_mutex_lock(&S.mu);
        if (running) {                       /* its log, once a second */
            mono_cond_wait_ms(&S.cv, &S.mu, 1000);
        } else {                             /* off: nothing to look at until something changes */
            while (S.kick == seen) pthread_cond_wait(&S.cv, &S.mu);
        }
        seen = S.kick;
        int want = S.want, wifi = S.wifi, restart = S.restart;
        char pass[65], music[512];
        snprintf(pass, sizeof pass, "%s", S.password);
        snprintf(music, sizeof music, "%s", S.music);
        S.restart = 0;
        pthread_mutex_unlock(&S.mu);

        if (!want || !wifi) {                /* a new try when it's wanted again */
            failed = 0;
            again = (sh_revive_t){0};
        }
        if (running && (!want || !wifi || restart)) {
            stop();
            running = 0;
            log_pos = 0;
        }
        /* lighttpd gone (killed for memory): nothing looked, and the drive
         * stayed "On" with nothing behind it until it was turned off and on
         * by hand. Looked for once a minute; gone, what's left of the drive
         * is stopped and it is started again just below, three times in a
         * row at most, then left as one that couldn't be started. */
        if (running && clock_ms32() - looked_at >= SH_LOOK_MS) {
            looked_at = clock_ms32();
            int what = sh_revive(&again, sh_pid_alive(LIGHTTPD_PID), looked_at);
            pthread_mutex_lock(&S.mu);
            int down = S.down;
            pthread_mutex_unlock(&S.mu);
            if (down) {                      /* (stopped by share_shutdown, not gone) */
                memset(pass, 0, sizeof pass);
                break;
            }
            if (what != SH_WELL) {
                if (what == SH_REVIVE)
                    fprintf(stderr, "share: lighttpd is gone: starting the drive again (%d)\n", again.revived);
                else
                    fprintf(stderr, "share: lighttpd is gone again: started again three times already, left off\n");
                stop();
                running = 0;
                log_pos = 0;
                failed = what == SH_GIVE_UP;
            }
        }
        /* The card's reserve: passed one way or the other, the drive is
         * started again just below, the other way (an upload under way is
         * cut: see the top) */
        if (running && share_uploads_refused(card_free(music), full) != full) {
            fprintf(stderr, "share: %s\n", full ? "room on the card again: uploads taken" : "the card is nearly full: uploads refused");
            stop();
            running = 0;
            log_pos = 0;
        }
        pthread_mutex_lock(&S.mu);
        int go = want && wifi && !running && !failed && !S.down;   /* (going: not started now, share_shutdown is past its stop) */
        if (go) S.tried = 1;
        pthread_mutex_unlock(&S.mu);
        if (go) {
            set_state(UI_SHARE_STARTING);
            full = share_uploads_refused(card_free(music), full);
            if (start(music, pass, full) == 0) {
                running = 1;
                looked_at = clock_ms32();
                log_pos = 0;
                char ip[16];
                if_ip("wlan0", ip, sizeof ip);
                pthread_mutex_lock(&S.mu);
                snprintf(S.ip, sizeof S.ip, "%s", ip);
                S.seq++;
                pthread_mutex_unlock(&S.mu);
            } else {
                failed = 1;
            }
        }
        if (running) read_log();
        set_state(!want ? UI_SHARE_OFF : !wifi ? UI_SHARE_WAITING : running ? UI_SHARE_ON : UI_SHARE_FAILED);
        memset(pass, 0, sizeof pass);
    }
    return NULL;
}

int share_available(void)
{
    return !access(FATHOM_SHARE, X_OK) && !access("/mnt/sd/fathom/share/usr/sbin/lighttpd", X_OK);
}

void share_init(const char *music, int on, const char *password)
{
    if (!share_available()) return;
    pthread_mutex_lock(&S.mu);
    snprintf(S.music, sizeof S.music, "%s", music);
    snprintf(S.password, sizeof S.password, "%s", password ? password : "");
    S.want = on;
    S.state = on ? UI_SHARE_WAITING : UI_SHARE_OFF;
    pthread_mutex_unlock(&S.mu);
    mono_cond_init(&S.cv);              /* (the worker first stops a drive left from a player that crashed) */
    thread_detached(worker, NULL, 0);
}

void share_set_wifi(int connected)
{
    pthread_mutex_lock(&S.mu);
    if (S.wifi != connected) { S.wifi = connected; S.kick++; pthread_cond_signal(&S.cv); }
    pthread_mutex_unlock(&S.mu);
}

void share_set(int on, const char *password)
{
    pthread_mutex_lock(&S.mu);
    if (password && strcmp(password, S.password)) {
        snprintf(S.password, sizeof S.password, "%s", password);
        S.restart = 1;
    }
    S.want = on;
    S.seq++;
    S.kick++;
    pthread_cond_signal(&S.cv);
    pthread_mutex_unlock(&S.mu);
}

int share_ui_state(ui_share_t *st)
{
    pthread_mutex_lock(&S.mu);
    int on = S.want;
    if (st) {
        memset(st, 0, sizeof *st);
        st->state = S.state;
        snprintf(st->host, sizeof st->host, "%s", HOST);
        snprintf(st->ip, sizeof st->ip, "%s", S.ip);
        snprintf(st->user, sizeof st->user, "%s", USER);
        snprintf(st->password, sizeof st->password, "%s", S.password);
        snprintf(st->cert, sizeof st->cert, "%s", S.cert);
    }
    pthread_mutex_unlock(&S.mu);
    return on;
}

unsigned share_seq(void)
{
    pthread_mutex_lock(&S.mu);
    unsigned s = S.seq;
    pthread_mutex_unlock(&S.mu);
    return s;
}

int share_take_changes(void)
{
    pthread_mutex_lock(&S.mu);
    int take = S.changed && clock_ms32() - S.last_change >= QUIET_MS;
    if (take) S.changed = 0;
    pthread_mutex_unlock(&S.mu);
    return take;
}

int share_busy(void)
{
    pthread_mutex_lock(&S.mu);
    int busy = S.last_xfer && clock_ms32() - S.last_xfer < BUSY_MS;
    pthread_mutex_unlock(&S.mu);
    return busy;
}

void share_shutdown(void)
{
    if (!share_available()) return;
    pthread_mutex_lock(&S.mu);
    S.down = 1;                 /* (before it's stopped: the worker's look must not take it for gone) */
    int tried = S.tried;
    pthread_mutex_unlock(&S.mu);
    /* Never started this session (the drive off: nearly always): nothing to
     * stop. fathom-share off waits up to 3 s for lighttpd and syncs the card,
     * and the stop's saves came after it; S90fathom kills the player at 5 s.
     * (One left by a player that crashed was stopped by the worker's start.) */
    if (tried) stop();
}
