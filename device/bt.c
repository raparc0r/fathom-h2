/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Bluetooth for the player: a worker thread runs fathom-bt (start, scan,
 * pair, connect, ...) so nothing slow happens on the UI thread, and watches
 * bluez-alsa for a connected device's playback PCM. The UI thread reads a
 * snapshot (bt_ui_*, bt_pcm) and asks for things (bt_ui_do, bt_volume).
 *
 * The PCM is looked up when bluez-alsa says something changed (a
 * `bluealsa-cli monitor` kept running while Bluetooth is on), and every 5 s
 * only while that monitor isn't running (each look wakes bluez-alsa, whose
 * code, idle, is out of memory: a couple of hundred page faults). Asking every 2 s loaded a shell, bluealsa-cli and its libraries
 * from the card each time and woke bluez-alsa and D-Bus: in the H2's 23 MB,
 * with Wi-Fi on too, that kept pushing the player's own code out of memory
 * (radio stuttered). */
#define _GNU_SOURCE   /* pipe2 */
#include "core/lat.h"
#include "bt.h"
#include "hp_level.h"
#include "shell.h"
#include "core/clock.h"
#include "core/thread.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define FATHOM_BT "/usr/sbin/fathom-bt"
#define CLI "LD_LIBRARY_PATH=/mnt/sd/fathom/bt/usr/lib /mnt/sd/fathom/bt/usr/bin/bluealsa-cli"
#define MAX_DEV 16
#define POLL_MS 5000                /* only while the monitor isn't running */
/* While Bluetooth is on, `fathom-bt health` once a minute (its daemons' pids
 * and hci0 looked at: nothing is asked of them, so it wakes none), and at once
 * when the monitor ends as soon as it began. A daemon killed for memory or
 * crashed, or the chip gone, left Bluetooth "on" and silent until it was turned
 * off and on by hand. Something gone is looked at once more a few seconds
 * later, and if it still is, Bluetooth is stopped and started again (the
 * headphones of last time are connected again by the start): at most three
 * times, a minute apart, until it has then stayed well for five minutes. Only
 * the AVRCP helper gone, it alone is started again: the music isn't
 * interrupted for it. Nothing is ever done on anything but the script's own
 * "gone" (exit 3): an answer that didn't come is not a reason. */
#define HEALTH_MS 60000
#define HEALTH_AGAIN_MS 5000
#define BT_LIBS "/mnt/sd/fathom/bt/usr/lib"
#define BT_CLI "/mnt/sd/fathom/bt/usr/bin/bluealsa-cli"

enum { CMD_NONE, CMD_START, CMD_STOP, CMD_SCAN, CMD_PAIR, CMD_CONNECT, CMD_DISCONNECT, CMD_FORGET, CMD_VOLUME,
       CMD_RESTART };

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int cmd;
    char cmd_addr[18];
    int want_vol;                 /* volume to set (-1: none) */
    uint32_t vol_set_at;          /* when the player last set it (clock_ms32; the monitor's echoes wait) */
    /* what the UI sees */
    int on;
    char busy[32];
    ui_bt_dev_t dev[MAX_DEV];
    int n_dev;
    char pcm[200], pcm_addr[18], last[18];
    int vol;                      /* 0..127, -1 unknown */
    int max;                      /* the volume limit, 0..127 */
    char msg[96];                 /* a toast for the UI, once */
    unsigned seq;
    int pcm_dirty;                /* bluez-alsa said something changed: look again */
    int health_due;               /* the monitor ended at once: is everything still there? */
    pid_t mon_pid;                /* the bluealsa-cli monitor, 0 if none */
} B = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, .want_vol = -1, .vol = -1, .max = 127};

static int addr_ok(const char *a)
{
    if (!a || strlen(a) != 17) return 0;
    for (int i = 0; i < 17; i++)
        if (i % 3 == 2 ? a[i] != ':' : !strchr("0123456789ABCDEFabcdef", a[i])) return 0;
    return 1;
}

static void changed_locked(void) { B.seq++; }

static void set_busy(const char *b)
{
    pthread_mutex_lock(&B.mu);
    snprintf(B.busy, sizeof B.busy, "%s", b);
    changed_locked();
    pthread_mutex_unlock(&B.mu);
}

static void say(const char *m)
{
    pthread_mutex_lock(&B.mu);
    snprintf(B.msg, sizeof B.msg, "%s", m);
    changed_locked();
    pthread_mutex_unlock(&B.mu);
}

/* ADDR|NAME|ICON|FLAG lines into devices (paired = 1 for the paired list).
 * The name is what's between the address and the last two fields: it may
 * hold a '|' of its own. */
static int parse_devices(char *text, ui_bt_dev_t *out, int max, int paired_list)
{
    int n = 0;
    char *save = NULL;   /* (strtok_r: the Wi-Fi worker parses at the same time) */
    for (char *line = strtok_r(text, "\n", &save); line && n < max; line = strtok_r(NULL, "\n", &save)) {
        if (strlen(line) < 18 || line[17] != '|') continue;
        line[17] = '\0';
        char *name = line + 18, *flag = strrchr(name, '|'), *icon;
        if (!addr_ok(line) || !flag) continue;
        *flag++ = '\0';
        if ((icon = strrchr(name, '|'))) *icon = '\0';
        ui_bt_dev_t *d = &out[n++];
        memset(d, 0, sizeof *d);
        snprintf(d->addr, sizeof d->addr, "%s", line);
        snprintf(d->name, sizeof d->name, "%s", name);
        int on = flag[0] == '1';
        d->paired = paired_list ? 1 : on;
        d->connected = paired_list ? on : 0;
    }
    return n;
}

/* Paired devices first; then those found by the last scan that aren't paired. */
static void refresh_paired(const ui_bt_dev_t *found, int n_found)
{
    char text[2048];
    ui_bt_dev_t list[MAX_DEV];
    int n = 0;
    if (sh_run(FATHOM_BT " paired 2>/dev/null", text, sizeof text) == 0) n = parse_devices(text, list, MAX_DEV, 1);
    for (int i = 0; i < n_found && n < MAX_DEV; i++) {
        int dup = 0;
        for (int j = 0; j < n; j++) dup |= !strcmp(list[j].addr, found[i].addr);
        if (!dup && !found[i].paired) list[n++] = found[i];
    }
    pthread_mutex_lock(&B.mu);
    memcpy(B.dev, list, sizeof list);
    B.n_dev = n;
    changed_locked();
    pthread_mutex_unlock(&B.mu);
}

/* The connected device's playback PCM, if any. */
static void poll_pcm(void)
{
    char out[256] = "", addr[18] = "";
    if (sh_run(FATHOM_BT " pcm 2>/dev/null", out, sizeof out) == 0) {
        out[strcspn(out, "\r\n")] = '\0';
        const char *d = strstr(out, "/dev_");
        if (d && strlen(d) >= 22) {
            for (int i = 0; i < 17; i++) addr[i] = d[5 + i] == '_' ? ':' : d[5 + i];
            addr[17] = '\0';
        }
    } else {
        out[0] = '\0';
    }
    int vol = -1;
    if (out[0] && strcmp(out, B.pcm)) {          /* a new link: its volume */
        char cmd[400], v[128] = "";
        snprintf(cmd, sizeof cmd, CLI " volume %s 2>/dev/null", out);
        if (sh_run(cmd, v, sizeof v) == 0) {
            const char *p = strpbrk(v, "0123456789");
            if (p) vol = atoi(p);
        }
    }
    pthread_mutex_lock(&B.mu);
    if (strcmp(out, B.pcm)) {
        snprintf(B.pcm, sizeof B.pcm, "%s", out);
        snprintf(B.pcm_addr, sizeof B.pcm_addr, "%s", addr);
        if (addr[0]) snprintf(B.last, sizeof B.last, "%s", addr);
        B.vol = vol;
        if (vol > B.max) {                       /* above the limit: down to it */
            B.vol = B.want_vol = B.max;
            pthread_cond_broadcast(&B.cv);   /* (the worker and the monitor wait on it) */
        }
        for (int i = 0; i < B.n_dev; i++) B.dev[i].connected = addr[0] && !strcmp(B.dev[i].addr, addr);
        changed_locked();
    }
    pthread_mutex_unlock(&B.mu);
}

/* A line from bluealsa-cli monitor. The link's volume changed (PropertyChanged PATH
 * Volume 0xLLRR, left and right: mute bit, then 0-127): taken as it is, for the
 * volume keys to step from. It was read once, when the link came: bluez-alsa's
 * volume of its own (patch 0001) at first, the headphones' own when AVRCP came
 * after, and the first key press jumped from one to the other (the overnight
 * review of 2026-11-30). The player's own setting comes back too: for a second
 * after it, ignored (the key presses ahead of it would be undone). Anything
 * else is a reason to look at the link again. */
static void monitor_line(const char *line)
{
    const char *v = strstr(line, " Volume 0x");
    pthread_mutex_lock(&B.mu);
    if (v && !strncmp(line, "PropertyChanged ", 16)) {
        int vol = (int)(strtoul(v + 10, NULL, 16) >> 8) & 0x7f;
        int ours = B.pcm[0] && strstr(line, B.pcm) != NULL;
        if (ours && B.want_vol < 0 && clock_ms32() - B.vol_set_at > 1000 && vol != B.vol) {
            B.vol = vol;
            if (vol > B.max) B.vol = B.want_vol = B.max;   /* above the limit: down to it */
            changed_locked();
            pthread_cond_broadcast(&B.cv);
        }
    } else if (line[0]) {
        B.pcm_dirty = 1;
        pthread_cond_broadcast(&B.cv);
    }
    pthread_mutex_unlock(&B.mu);
}

/* A connect that failed this fast was refused, not left unanswered: right
 * after a start the controller can refuse the first try. One that took the
 * page timeout (about 5 s) found no headphones there. */
#define BT_REFUSED_MS 3000

/* The radio taken for a call or a search (bt.h: bt_radio_taken): how many are
 * under way (the worker's, so one), and when the last ended (clock_ms32_set;
 * 0: none yet) */
static atomic_int g_radio_n;
static _Atomic uint32_t g_radio_end;

static int radio_run(const char *cmd, char *out, size_t cap)
{
    atomic_fetch_add(&g_radio_n, 1);
    int r = sh_run(cmd, out, cap);
    atomic_store(&g_radio_end, clock_ms32_set());
    atomic_fetch_sub(&g_radio_n, 1);
    return r;
}

int bt_radio_taken(uint32_t since)
{
    if (atomic_load(&g_radio_n) > 0) return 2;
    uint32_t end = atomic_load(&g_radio_end);
    /* (ended since, and lately: a lookup is seconds long, and the 32-bit clock comes round, so a call
     * 25 days of uptime ago was "since" every lookup for the next 25) */
    return end && clock_ms32_set() - end < 60000 && (int32_t)(end - since) >= 0;
}

static void do_cmd(int cmd, const char *addr)
{
    char c[160], out[256];
    switch (cmd) {
    case CMD_RESTART:                            /* new audio settings: stop, start, reconnect */
        do_cmd(CMD_STOP, addr);
        do_cmd(CMD_START, addr);
        break;
    case CMD_START: {
        set_busy("Starting");
        LAT("bt: starting");
        int ok = sh_run(FATHOM_BT " start 2>/dev/null", out, sizeof out) == 0;
        LAT("bt: started (%d)", ok);
        pthread_mutex_lock(&B.mu);
        B.on = ok;
        pthread_cond_broadcast(&B.cv);          /* (the monitor waits for it) */
        char last[18];
        snprintf(last, sizeof last, "%s", B.last);
        changed_locked();
        pthread_mutex_unlock(&B.mu);
        if (!ok) { set_busy(""); say("Bluetooth didn't start"); return; }
        refresh_paired(NULL, 0);
        if (addr_ok(last)) {                     /* the headphones of last time, if they're on */
            set_busy("Connecting");
            snprintf(c, sizeof c, FATHOM_BT " connect %s 2>/dev/null", last);
            /* Right after a start the first try can fail at once where the
             * next works: tried again then, up to 3 times. A try that pages
             * the whole timeout found nobody (the headphones off or in their
             * case): no more, as paging takes the radio Wi-Fi shares (a station
             * took 5 s to start through 30 s of it). Headphones that come on
             * later connect by themselves. */
            for (int i = 0; i < 4; i++) {
                long t0 = (long)clock_ms();
                if (radio_run(c, NULL, 0) == 0) break;
                long took = (long)clock_ms() - t0;
                LAT("bt: connect %d failed after %ld ms", i, took);
                if (took >= BT_REFUSED_MS || i == 3) break;
                sleep(2);
            }
            LAT("bt: connect done");
        }
        break;
    }
    case CMD_STOP:
        set_busy("Stopping");
        sh_run(FATHOM_BT " stop 2>/dev/null", NULL, 0);
        pthread_mutex_lock(&B.mu);
        B.on = 0;
        if (B.mon_pid > 0) kill(B.mon_pid, SIGTERM);   /* its memory back too */
        B.n_dev = 0;
        B.pcm[0] = B.pcm_addr[0] = '\0';
        changed_locked();
        pthread_mutex_unlock(&B.mu);
        break;
    case CMD_SCAN: {
        set_busy("Searching");
        char text[2048] = "";
        ui_bt_dev_t found[MAX_DEV];
        int n = 0;
        if (radio_run(FATHOM_BT " scan 8 2>/dev/null", text, sizeof text) == 0) n = parse_devices(text, found, MAX_DEV, 0);
        refresh_paired(found, n);
        if (!n) say("No headphones found: are they in pairing mode?");
        break;
    }
    case CMD_PAIR: {
        set_busy("Pairing");
        snprintf(c, sizeof c, FATHOM_BT " pair %s 2>/dev/null", addr);
        int st = radio_run(c, NULL, 0);
        say(st == 0 ? "Paired and connected" : st == 2 ? "Paired: turn the headphones on to connect"
                                                       : "Pairing didn't work: try pairing mode again");
        refresh_paired(NULL, 0);
        break;
    }
    case CMD_CONNECT:
        set_busy("Connecting");
        snprintf(c, sizeof c, FATHOM_BT " connect %s 2>/dev/null", addr);
        if (radio_run(c, NULL, 0) != 0) say("Couldn't connect: are the headphones on?");
        break;
    case CMD_DISCONNECT:
        set_busy("Disconnecting");
        snprintf(c, sizeof c, FATHOM_BT " disconnect %s 2>/dev/null", addr);
        sh_run(c, NULL, 0);
        break;
    case CMD_FORGET:
        set_busy("Forgetting");
        snprintf(c, sizeof c, FATHOM_BT " forget %s 2>/dev/null", addr);
        sh_run(c, NULL, 0);
        pthread_mutex_lock(&B.mu);
        if (!strcmp(B.last, addr)) B.last[0] = '\0';
        pthread_mutex_unlock(&B.mu);
        refresh_paired(NULL, 0);
        break;
    }
    if (cmd != CMD_STOP) poll_pcm();
    set_busy("");
}

/* (the worker's) See HEALTH_MS. Returns how long until it's asked again (ms). */
static long health_check(void)
{
    static int suspect, revived, said;
    static long revived_at;
    char what[96] = "";
    int st = sh_run_for(FATHOM_BT " health 2>/dev/null", what, sizeof what, 20);
    long t = (long)clock_ms();
    if (st != 3) {                               /* well (or no answer: nothing is done on a guess) */
        suspect = 0;
        if (st == 0 && revived && t - revived_at >= 5 * 60000L) revived = said = 0;
        return HEALTH_MS;
    }
    what[strcspn(what, "\r\n")] = '\0';
    if (!suspect) {                              /* once more before anything is done about it */
        suspect = 1;
        fprintf(stderr, "bt: gone: %s (looking once more)\n", what);
        return HEALTH_AGAIN_MS;
    }
    suspect = 0;
    if (revived >= 3 || (revived && t - revived_at < 60000)) {
        if (revived >= 3 && !said) {
            said = 1;
            fprintf(stderr, "bt: still gone: %s: started again three times already, left as it is\n", what);
        }
        return HEALTH_MS;
    }
    revived++;
    revived_at = t;
    if (!strcmp(what, "avrcp")) {
        fprintf(stderr, "bt: its AVRCP helper is gone: started again (%d)\n", revived);
        sh_run_for(FATHOM_BT " avrcp 2>/dev/null", NULL, 0, 20);
        return HEALTH_MS;
    }
    fprintf(stderr, "bt: gone: %s: Bluetooth stopped and started again (%d)\n", what, revived);
    do_cmd(CMD_RESTART, "");
    pthread_mutex_lock(&B.mu);
    int on = B.on;
    pthread_mutex_unlock(&B.mu);
    if (on) say("Bluetooth restarted");          /* (not started: do_cmd has said so) */
    return HEALTH_MS;
}

static void *worker(void *arg)
{
    (void)arg;
    long health_at = 0;                          /* when fathom-bt health is next asked (0: Bluetooth is off) */
    sh_wait_home(3000);                          /* (Home first: shell.h) */
    for (;;) {
        pthread_mutex_lock(&B.mu);
        if (!B.cmd && B.want_vol < 0 && !B.pcm_dirty && !B.health_due) {
            if (!B.on) {
                pthread_cond_wait(&B.cv, &B.mu);    /* off: only a command wakes us */
            } else {
                /* the monitor, a command or a volume wakes us; with no monitor, the look every 5 s;
                 * and the health look when it's due */
                long ms = B.mon_pid > 0 ? HEALTH_MS : POLL_MS;
                long left = health_at - (long)clock_ms();
                if (health_at && left < ms) ms = left < 0 ? 0 : left;
                mono_cond_wait_ms(&B.cv, &B.mu, (int)ms);
            }
        }
        int cmd = B.cmd, vol = B.want_vol, on = B.on, look = B.pcm_dirty || B.mon_pid <= 0;
        int health = B.health_due;
        B.pcm_dirty = 0;
        B.health_due = 0;
        char addr[18], pcm[200];
        snprintf(addr, sizeof addr, "%s", B.cmd_addr);
        snprintf(pcm, sizeof pcm, "%s", B.pcm);
        B.cmd = CMD_NONE;
        B.want_vol = -1;
        pthread_mutex_unlock(&B.mu);
        if (vol >= 0 && pcm[0]) {
            char c[400];
            snprintf(c, sizeof c, CLI " volume %s %d 2>/dev/null", pcm, vol);
            sh_run(c, NULL, 0);
        }
        if (cmd) do_cmd(cmd, addr);
        else if (on && look) poll_pcm();
        pthread_mutex_lock(&B.mu);
        on = B.on;
        pthread_mutex_unlock(&B.mu);
        long t = (long)clock_ms();
        if (!on) health_at = 0;
        else if (cmd || !health_at) health_at = t + HEALTH_MS;   /* (just started, or busy for the user: in a minute) */
        else if (health || t >= health_at) health_at = t + health_check();
    }
    return NULL;
}

/* While Bluetooth is on: `bluealsa-cli monitor`, each line it prints (a PCM
 * added or removed, the service starting or stopping) a reason to look again. */
static void *monitor(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&B.mu);
        int on = B.on;
        pthread_mutex_unlock(&B.mu);
        if (!on) {                               /* until Bluetooth is on (no wakeups meanwhile) */
            pthread_mutex_lock(&B.mu);
            while (!B.on) pthread_cond_wait(&B.cv, &B.mu);
            pthread_mutex_unlock(&B.mu);
            continue;
        }
        int fd[2];   /* (close-on-exec: programs started meanwhile mustn't hold it) */
        if (pipe2(fd, O_CLOEXEC)) { sleep(5); continue; }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
        posix_spawn_file_actions_addclose(&fa, fd[0]);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        char *argv[] = {(char *)BT_CLI, (char *)"monitor", (char *)"--properties=Volume", NULL};
        char *envp[] = {(char *)"LD_LIBRARY_PATH=" BT_LIBS, NULL};
        pid_t pid = 0;
        int r = posix_spawn(&pid, BT_CLI, &fa, NULL, argv, envp);
        posix_spawn_file_actions_destroy(&fa);
        close(fd[1]);
        if (r) { close(fd[0]); sleep(5); continue; }
        pthread_mutex_lock(&B.mu);
        B.mon_pid = pid;
        pthread_mutex_unlock(&B.mu);
        time_t began = time(NULL);
        /* read(), not stdio: a FILE blocked in fgets() holds its lock, and the
         * C library's exit() takes every FILE's lock to flush it, so the
         * player would hang on its way out. Any output is a reason to look. */
        char buf[256], line[320];
        size_t ln = 0;
        ssize_t n;
        while ((n = read(fd[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR)) {
            for (ssize_t i = 0; i < n; i++) {
                if (buf[i] != '\n') {
                    if (ln + 1 < sizeof line) line[ln++] = buf[i];
                    continue;
                }
                line[ln] = '\0';
                ln = 0;
                monitor_line(line);
            }
        }
        close(fd[0]);
        pthread_mutex_lock(&B.mu);
        B.mon_pid = 0;
        B.pcm_dirty = 1;                         /* (the worker, waiting on us, polls again) */
        pthread_cond_broadcast(&B.cv);
        pthread_mutex_unlock(&B.mu);
        waitpid(pid, NULL, 0);
        /* bluez-alsa restarting, or Bluetooth off: again in 2 s. Its bus gone
         * for good (a daemon died), it would exit at once each time: a program
         * from the card and a look at the link every 2 s for ever (the load
         * that once made the radio stutter). So longer each time it ends
         * within a few seconds of starting, up to a minute. */
        static int quick;
        quick = time(NULL) - began < 5 ? quick + 1 : 0;
        if (quick) {                             /* is everything still there? (the worker asks: HEALTH_MS) */
            pthread_mutex_lock(&B.mu);
            if (B.on) {
                B.health_due = 1;
                pthread_cond_broadcast(&B.cv);
            }
            pthread_mutex_unlock(&B.mu);
        }
        sleep(quick > 5 ? 60 : quick > 2 ? 10 : 2);
    }
    return NULL;
}

/* The monitor is a separate process: stopped when the player exits, and any
 * left by a player that crashed are stopped when the next one starts. */
static void monitor_kill(void)
{
    if (B.mon_pid > 0) kill(B.mon_pid, SIGTERM);
}

static void monitor_kill_strays(void)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        int pid = atoi(e->d_name);
        if (pid <= 1) continue;
        char path[64], cmd[128] = "";
        snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        size_t n = fread(cmd, 1, sizeof cmd - 1, f);
        fclose(f);
        for (size_t i = 0; i < n; i++) if (!cmd[i]) cmd[i] = ' ';
        if (strstr(cmd, "bluealsa-cli monitor")) kill(pid, SIGTERM);
    }
    if (d) closedir(d);
}

static void bt_request(int cmd, const char *addr)
{
    pthread_mutex_lock(&B.mu);
    B.cmd = cmd;
    snprintf(B.cmd_addr, sizeof B.cmd_addr, "%s", addr && addr_ok(addr) ? addr : "");
    pthread_cond_broadcast(&B.cv);   /* (the worker and the monitor wait on it) */
    pthread_mutex_unlock(&B.mu);
}

void bt_init(int on, const char *last)
{
    if (access(FATHOM_BT, X_OK) || access("/mnt/sd/fathom/bt", F_OK)) return;
    if (addr_ok(last)) snprintf(B.last, sizeof B.last, "%s", last);
    mono_cond_init(&B.cv);
    if (thread_detached(worker, NULL, 0)) return;
    monitor_kill_strays();
    atexit(monitor_kill);
    thread_detached(monitor, NULL, 0);
    if (on) bt_request(CMD_START, NULL);
    B.seq++;
}

int bt_available(void) { return !access(FATHOM_BT, X_OK) && !access("/mnt/sd/fathom/bt", F_OK); }

int bt_ui_state(char *busy, size_t cap)
{
    pthread_mutex_lock(&B.mu);
    int on = B.on;
    snprintf(busy, cap, "%s", B.busy);
    pthread_mutex_unlock(&B.mu);
    return on;
}

int bt_ui_devices(ui_bt_dev_t *out, int max)
{
    pthread_mutex_lock(&B.mu);
    int n = B.n_dev < max ? B.n_dev : max;
    memcpy(out, B.dev, (size_t)n * sizeof *out);
    pthread_mutex_unlock(&B.mu);
    return n;
}

/* (UI thread) */
void bt_ui_do(int what, const char *addr)
{
    pthread_mutex_lock(&B.mu);
    int on = B.on, busy = B.busy[0] != '\0';
    ui_bt_dev_t d = {0};
    for (int i = 0; addr && i < B.n_dev; i++)
        if (!strcmp(B.dev[i].addr, addr)) d = B.dev[i];
    pthread_mutex_unlock(&B.mu);
    /* one thing at a time; but the toggle always goes through (it waits its
     * turn): dropped while "Connecting" or "Searching", the setting was saved
     * as off with Bluetooth still on, and it stayed off at the next start */
    if (busy && what != UI_BT_TOGGLE) return;
    switch (what) {
    case UI_BT_TOGGLE: bt_request(on ? CMD_STOP : CMD_START, NULL); break;
    case UI_BT_SCAN: bt_request(CMD_SCAN, NULL); break;
    case UI_BT_RANGE: if (on) bt_request(CMD_RESTART, NULL); break;   /* (off: used at the next start) */
    case UI_BT_PRESS:
        if (!d.addr[0]) break;
        bt_request(!d.paired ? CMD_PAIR : d.connected ? CMD_DISCONNECT : CMD_CONNECT, d.addr);
        break;
    case UI_BT_FORGET: if (d.addr[0]) bt_request(CMD_FORGET, d.addr); break;
    }
}

unsigned bt_seq(void)
{
    pthread_mutex_lock(&B.mu);
    unsigned s = B.seq;
    pthread_mutex_unlock(&B.mu);
    return s;
}

int bt_pcm(char *pcm, size_t cap, char *name, size_t ncap)
{
    pthread_mutex_lock(&B.mu);
    snprintf(pcm, cap, "%s", B.pcm);
    if (name) {
        snprintf(name, ncap, "Bluetooth");
        for (int i = 0; i < B.n_dev; i++)
            if (!strcmp(B.dev[i].addr, B.pcm_addr) && B.dev[i].name[0]) snprintf(name, ncap, "%s", B.dev[i].name);
    }
    int n = B.pcm[0] != '\0';
    pthread_mutex_unlock(&B.mu);
    return n;
}

int bt_on(void)
{
    pthread_mutex_lock(&B.mu);
    int on = B.on;
    pthread_mutex_unlock(&B.mu);
    return on;
}

int bt_last(char *addr, size_t cap)
{
    pthread_mutex_lock(&B.mu);
    snprintf(addr, cap, "%s", B.last);
    pthread_mutex_unlock(&B.mu);
    return addr[0] != '\0';
}

int bt_take_message(char *out, size_t cap)
{
    pthread_mutex_lock(&B.mu);
    int any = B.msg[0] != '\0';
    snprintf(out, cap, "%s", B.msg);
    B.msg[0] = '\0';
    pthread_mutex_unlock(&B.mu);
    return any;
}

void bt_set(int on) { bt_request(on ? CMD_START : CMD_STOP, NULL); }

int bt_volume_step(int dir)
{
    pthread_mutex_lock(&B.mu);
    int v = bt_step_level(B.vol, dir, 4, B.max);   /* (not known yet: from 30 %) */
    B.vol = v;
    B.want_vol = v;
    B.vol_set_at = clock_ms32();
    pthread_cond_broadcast(&B.cv);   /* (the worker and the monitor wait on it) */
    pthread_mutex_unlock(&B.mu);
    return v;
}

int bt_volume_now(void)
{
    pthread_mutex_lock(&B.mu);
    int v = B.vol;
    pthread_mutex_unlock(&B.mu);
    return v;
}

void bt_volume_limit(int max)
{
    pthread_mutex_lock(&B.mu);
    B.max = max < 0 ? 0 : max > 127 ? 127 : max;
    if (B.vol > B.max) {
        B.vol = B.want_vol = B.max;
        B.vol_set_at = clock_ms32();
        pthread_cond_broadcast(&B.cv);   /* (the worker and the monitor wait on it) */
    }
    pthread_mutex_unlock(&B.mu);
}
