/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Wi-Fi for the player: a worker thread runs fathom-wifi (on, off, scan,
 * connect, forget) so nothing slow happens on the UI thread, and polls its
 * status (state, network, address, signal) while Wi-Fi is on: the script's
 * while anything is changing, wpa_supplicant's own (over its control socket)
 * once connected. The UI thread reads a snapshot (wifi_ui_*) and asks for
 * things (wifi_ui_do). Like bt.c.
 * Network names are their real text both ways (fathom-wifi undoes wpa_cli's
 * escapes). */
#include "wifi.h"
#include "shell.h"
#include "core/lang.h"
#include "core/wifitxt.h"
#include "core/wifiwhy.h"
#include "core/wifictry.h"
#include "core/fsafe.h"
#include "core/lat.h"
#include "core/clock.h"
#include "core/thread.h"
#include "net/dnscache.h"
#include "net/portal.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define FATHOM_WIFI "/usr/sbin/fathom-wifi"
#define MAX_NET 24
/* Status every 2 s while it's joining, every 10 s once connected; while it's
 * on but not joined (nothing saved in range) 2 s, then twice as long after
 * each look that brings nothing new, up to 30 s. Each look runs a shell and
 * wpa_cli two or three times, which costs the H2's 23 MB more than the news
 * is worth when nothing is happening; a network that comes in range is
 * joined by wpa_supplicant all the same, only shown a little later. Once
 * connected, the look is a question to wpa_supplicant itself (poll_quick), and
 * the script's only once a minute. */
#define POLL_MS 2000
#define POLL_IDLE_MAX_MS 30000
#define POLL_CONNECTED_MS 10000
#define SCRIPT_EVERY_MS 60000
/* Just after Wi-Fi starts, a saved network in range is being joined within a
 * second (status "connecting"), and its address comes once status sees the
 * join (fathom-wifi status wakes DHCP then): every 0.5 s while it's joining,
 * for up to 15 s.
 *
 * The list of networks in range is only looked for when Settings > Wi-Fi asks
 * for it (the screen opened, or its Search row). A look takes 4.5 to 6.5 s
 * with the radio off the network's channel and the worker busy, so nothing
 * wakes DHCP meanwhile: one made by itself 2.5 s after every start, as it was,
 * could hold the address back that long at every boot, for a list nobody was
 * looking at. A list asked for while Wi-Fi was off or starting (the screen
 * open, Wi-Fi then turned on from it) is remembered (W.list_wanted) and looked
 * for once the start allows: connected, and 5 s more (a station resumed is
 * filling its buffer then); or nothing being joined 2.5 s after the start
 * (nothing saved in range: the list is what's wanted), at once. A list
 * asked for more than 3 minutes before the start isn't waited on any more. */
#define POLL_JOIN_MS 500
#define JOIN_WINDOW_MS 15000
#define JOIN_SEEN_MS 2500
#define SCAN_AFTER_JOIN_MS 5000
#define LIST_WISH_MS 180000
/* Joined, and no address comes (a router whose DHCP is off or has none left
 * to give, a hotspot that lets the H2 in and then ignores it): the status
 * said "connecting" and was asked every 2 s for as long as that lasted, a
 * shell and three programs from the card each time, with "Connecting" on the
 * screen for ever. Once it has lasted 20 s with the link up, it's said
 * ("Joined %s, but it gave no address", once for that network; "No address"
 * where Settings > Wi-Fi shows what Wi-Fi is doing), and the status is asked
 * less often: after 4 s, then 8, 16, and every 30. Meanwhile the wait goes
 * 2 s at a time, looking at the link and the interface themselves (a file
 * read and a question to the kernel): an address come, or the link gone, and
 * the status is asked at once. udhcpc goes on asking by itself throughout. */
#define NOADDR_MS 20000

/* Searching while nothing saved is in range (out of the house with Wi-Fi
 * on): wpa_supplicant looks every 5 s, the radio off for half a second each
 * time (battery, and a likely gap in Bluetooth audio). It looks less often
 * the longer nothing turns up: 5 s, then 10, 20, 40, and every 60 s. Back
 * to 5 s, with a look at once, when there's a reason to expect a network:
 * the screen waking, Settings > Wi-Fi opened, Wi-Fi turned on, or a network
 * just left. */
#define PACE_MIN_S 5
#define PACE_MAX_S 60
#define WAKE_LOOK_MS 10000   /* a screen woken again within this: no new look */
enum { CMD_NONE, CMD_START, CMD_STOP, CMD_SCAN, CMD_CONNECT, CMD_FORGET, CMD_WAKE };
#define AWAY_LOOK_MS 2000

/* wlan0 has a link (joined a network): the kernel's own word, a file read */
static int link_up(void)
{
    FILE *f = fopen("/sys/class/net/wlan0/carrier", "re");
    int c = f ? fgetc(f) : 0;
    if (f) fclose(f);
    return c == '1';
}

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int cmd;
    char cmd_ssid[33], cmd_pass[65];   /* (a password: up to 63 characters, or a key of 64 hex digits) */
    /* what the UI sees */
    int on;
    char busy[32];
    ui_wifi_status_t st;
    ui_wifi_net_t net[MAX_NET];
    int n_net;
    char msg[160];
    char msg_name[33];   /* a network's name for msg's %s ("Wi-Fi: %s"), "" if none */
    char msg_more[16];   /* ...and its second %s (a channel, a code), "" if none */
    unsigned seq;
    char import[256];    /* wifi_import's file, once Wi-Fi is on ("" none) */
    int screen;          /* the screen is on (wifi_screen): the signal is worth asking for */
    char note[32];       /* shown where busy is while nothing's being done: "No address" (see NOADDR_MS) */
    int list_wanted;     /* Settings > Wi-Fi asked for the networks and hasn't had them (see LIST_WISH_MS) */
    unsigned portal_gen; /* the network joined's check for a sign-in (see portal_start): the one current */
    char portal_ssid[33];/* the network found to need a sign-in, "" none: "Needs a sign-in" while joined to it */
    uint32_t list_wanted_at;
} W = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .screen = 1};

static void changed_locked(void) { W.seq++; }

/* (the worker's own) a start's joining window: since and until (monotonic ms,
 * join_until 0 = none); a list of networks still to look for (scan_due), and
 * from when it may be (scan_at, 0: not yet: a join is under way) */
static uint32_t join_since, join_until, scan_at;
static int scan_due;
static int early_shown;   /* (the worker's own) the list wanted shown from what was heard, before our scan */
static uint32_t early_at;  /* ...last tried (none heard yet: tried again EARLY_EVERY_MS on) */
#define EARLY_EVERY_MS 2000
/* (the worker's own) the search interval wpa_supplicant has (s), and when it
 * goes up next (0: not backing off: connected, joining or off) */
static int pace_s = PACE_MIN_S;
static uint32_t pace_next;
/* (the worker's own) when fathom-wifi status last ran (0: not yet) */
static uint32_t script_at;
/* (the worker's own; see NOADDR_MS) the network it has been "connecting" to
 * and since when (0: it isn't); the pace of its looks once that has lasted
 * (0: not yet); the network it was last said of */
static char noaddr_ssid[33], noaddr_said[33];
static uint32_t noaddr_since;
static int noaddr_ms;

static void set_busy(const char *b)
{
    pthread_mutex_lock(&W.mu);
    snprintf(W.busy, sizeof W.busy, "%s", b);
    changed_locked();
    pthread_mutex_unlock(&W.mu);
}

/* A toast for the UI: text with a %s for name (translated when taken), or plain */
static void say_name_more(const char *text, const char *name, const char *more)
{
    pthread_mutex_lock(&W.mu);
    snprintf(W.msg, sizeof W.msg, "%s", text);
    snprintf(W.msg_name, sizeof W.msg_name, "%s", name);
    snprintf(W.msg_more, sizeof W.msg_more, "%s", more);
    changed_locked();
    pthread_mutex_unlock(&W.mu);
}

static void say_name(const char *text, const char *name) { say_name_more(text, name, ""); }

static void say(const char *m) { say_name(m, ""); }

/* The last n '|'-separated fields of line into f[1..n], what comes before
 * them into f[0]: a network's name may hold a '|' of its own. 0 if there are
 * fewer fields. */
static int split_right(char *line, char **f, int n)
{
    for (int i = n; i >= 1; i--) {
        char *bar = strrchr(line, '|');
        if (!bar) return 0;
        *bar = '\0';
        f[i] = bar + 1;
    }
    f[0] = line;
    return 1;
}

/* fathom-wifi status, read. Returns 1 if anything the UI shows changed. */
static void learn_country(void);

/* A network that needs a sign-in in a browser (a captive portal, net/portal.h),
 * looked for once a network is joined with an address: said once (a toast),
 * and "Needs a sign-in" on the Wi-Fi row while joined to it. A check whose
 * network has gone meanwhile (another join, Wi-Fi off) says nothing: each
 * has its generation. No answer at all (no internet yet, or none) is asked
 * again once, 10 s later: it says nothing about a portal. */
#define PORTAL_TIMEOUT_MS 6000
#define PORTAL_AGAIN_MS 10000
static void *portal_run(void *arg)
{
    unsigned gen = (unsigned)(uintptr_t)arg;
    thread_nice(10);
    for (int i = 0; i < 2; i++) {
        if (i) usleep(PORTAL_AGAIN_MS * 1000);
        pthread_mutex_lock(&W.mu);
        int current = gen == W.portal_gen && W.st.state == UI_WIFI_CONNECTED;
        pthread_mutex_unlock(&W.mu);
        if (!current) return NULL;
        portal_t v = portal_check(PORTAL_TIMEOUT_MS);
        if (v == PORTAL_UNKNOWN) continue;
        char ssid[33] = "";
        pthread_mutex_lock(&W.mu);
        if (gen == W.portal_gen && W.st.state == UI_WIFI_CONNECTED && v == PORTAL_SIGNIN) {
            snprintf(W.portal_ssid, sizeof W.portal_ssid, "%s", W.st.ssid);
            snprintf(ssid, sizeof ssid, "%s", W.st.ssid);
            changed_locked();
        }
        pthread_mutex_unlock(&W.mu);
        if (v == PORTAL_OPEN) LAT("wifi: the internet answers (no sign-in)");
        if (ssid[0]) {
            fprintf(stderr, "wifi: this network needs a sign-in in a browser (a captive portal)\n");
            say_name("%s needs a sign-in in a web browser, which the H2 doesn't have. A phone's hotspot works", ssid);
        }
        return NULL;
    }
    LAT("wifi: no answer from the internet (sign-in check)");
    return NULL;
}

/* A network joined (or a new address): what was known of the last one's
 * sign-in forgotten, and this one's looked for */
static void portal_start(void)
{
    pthread_mutex_lock(&W.mu);
    unsigned gen = ++W.portal_gen;
    if (W.portal_ssid[0]) {
        W.portal_ssid[0] = '\0';
        changed_locked();
    }
    pthread_mutex_unlock(&W.mu);
    thread_detached(portal_run, (void *)(uintptr_t)gen, 64 * 1024);
}

/* Joined a network, another one, or given another address (a new lease): the
 * names looked up on the last one are forgotten (dnscache_flush, which says
 * why). was: the snapshot so far. (under W.mu) */
static int new_network(const ui_wifi_status_t *was, const ui_wifi_status_t *now)
{
    return now->state == UI_WIFI_CONNECTED && now->ip[0] &&
           (was->state != UI_WIFI_CONNECTED || strcmp(was->ssid, now->ssid) || strcmp(was->ip, now->ip));
}

static int poll_status(void)
{
    char out[256];
    script_at = clock_ms32();
    if (!script_at) script_at = 1;
    if (sh_run(FATHOM_WIFI " status 2>/dev/null", out, sizeof out) != 0) return 0;
    ui_wifi_status_t st;
    memset(&st, 0, sizeof st);                           /* (every byte: compared whole below, and in poll_quick) */
    char *f[3];
    out[strcspn(out, "\n")] = '\0';
    if (!split_right(out, f, 2)) return 0;               /* STATE|SSID, IP, SIGNAL */
    char *ssid = strchr(f[0], '|');
    if (ssid) *ssid++ = '\0';
    const char *state = f[0];
    st.state = !strcmp(state, "connected") ? UI_WIFI_CONNECTED : !strcmp(state, "connecting") ? UI_WIFI_CONNECTING
             : !strcmp(state, "off") ? UI_WIFI_OFF : UI_WIFI_ON;
    snprintf(st.ssid, sizeof st.ssid, "%s", ssid ? ssid : "");
    snprintf(st.ip, sizeof st.ip, "%s", f[1]);
    st.dbm = *f[2] ? atoi(f[2]) : 0;
    pthread_mutex_lock(&W.mu);
    int changed = memcmp(&st, &W.st, sizeof st) != 0, learn = 0;
    int flush = new_network(&W.st, &st);
    if (st.state != W.st.state) LAT("wifi: status %s", state);
    if (changed) {
        if (st.state == UI_WIFI_CONNECTED && W.st.state != UI_WIFI_CONNECTED) {
            snprintf(W.msg, sizeof W.msg, "%s", "Wi-Fi: %s");
            snprintf(W.msg_name, sizeof W.msg_name, "%s", st.ssid);
            fprintf(stderr, "wifi: connected (%s)\n", st.ip);   /* (not its name: logs go into reports) */
            learn = 1;
        }
        W.st = st;
        for (int i = 0; i < W.n_net; i++) W.net[i].connected = st.state == UI_WIFI_CONNECTED && !strcmp(W.net[i].ssid, st.ssid);
        changed_locked();
    }
    pthread_mutex_unlock(&W.mu);
    if (flush) dnscache_flush();
    if (flush) portal_start();
    if (learn) learn_country();
    return changed;
}

/* A socket to wpa_supplicant's control socket, from the address `me` (made
 * afresh), 2 s at most each way: a wpa_supplicant that's stuck doesn't hold
 * the worker, sending included, as its queue fills. -1, nothing left behind,
 * if it can't be had. */
static int wpa_socket(const char *me_path)
{
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un me = {.sun_family = AF_UNIX}, it = {.sun_family = AF_UNIX};
    snprintf(me.sun_path, sizeof me.sun_path, "%s", me_path);
    snprintf(it.sun_path, sizeof it.sun_path, "/var/run/wpa_supplicant/wlan0");
    unlink(me.sun_path);
    struct timeval tv = {2, 0};
    if (bind(fd, (struct sockaddr *)&me, sizeof me) == 0) {
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        if (connect(fd, (struct sockaddr *)&it, sizeof it) == 0) return fd;
        unlink(me.sun_path);
    }
    close(fd);
    return -1;
}

/* A question to wpa_supplicant over its control socket: no shell, no wpa_cli.
 * Its answer into reply, as a string; returns its length, -1 if none came.
 * Each question from an address of its own, so an answer that comes late isn't
 * taken for the next one's. */
static int wpa_ask(const char *cmd, char *reply, size_t cap)
{
    static unsigned nth;
    char me[sizeof ((struct sockaddr_un *)0)->sun_path];
    snprintf(me, sizeof me, "/var/run/fathom-wifi/ctrl-%d-%u", (int)getpid(), nth++ & 0xffu);
    reply[0] = '\0';
    int fd = wpa_socket(me), len = -1;
    if (fd < 0) return -1;
    if (send(fd, cmd, strlen(cmd), 0) >= 0) {
        ssize_t n = recv(fd, reply, cap - 1, 0);
        if (n > 0) { reply[n] = '\0'; len = (int)n; }
    }
    unlink(me);
    close(fd);
    return len;
}

/* A listener on its control socket for the length of a join: what wpa_supplicant
 * says meanwhile (why a join failed) waits on it, read after (wpa_listened).
 * -1 if it couldn't be had: the join goes on without. */
static int wpa_listen(void)
{
    char me[sizeof ((struct sockaddr_un *)0)->sun_path], ok[16] = "";
    snprintf(me, sizeof me, "/var/run/fathom-wifi/listen-%d", (int)getpid());
    int fd = wpa_socket(me);
    if (fd < 0) return -1;
    if (send(fd, "ATTACH", 6, 0) == 6) {
        ssize_t n = recv(fd, ok, sizeof ok - 1, 0);
        if (n >= 2 && !strncmp(ok, "OK", 2)) return fd;
    }
    unlink(me);
    close(fd);
    return -1;
}

/* Read as it comes, for as long as the join takes (up to 20 s, 45 s once a router has said no): what isn't read
 * waits in wpa_supplicant's own buffer, and in a crowded place (many networks
 * coming and going) enough of it would make its replies to wpa_cli fail, the
 * join with them (the overnight review of 2026-11-30). A thread of its own,
 * the worker being in sh_run meanwhile; only it folds into w until it's
 * joined, then wpa_listened takes what's left. */
typedef struct {
    int fd;
    volatile int stop;
    wifiwhy_info_t *w;
    int final;           /* it said no for good: told to fathom-wifi (JOIN_FINAL) */
} listening_t;

/* A no that another try can't change (its security isn't the H2's, too many devices on it): fathom-wifi
 * connect, which tries a router that says no again for up to 45 s, says so at once when this is there */
#define JOIN_FINAL "/var/run/fathom-wifi/join-final"

static void *listen_run(void *arg)
{
    listening_t *l = arg;
    char m[512];
    while (!l->stop) {
        struct pollfd pf = {.fd = l->fd, .events = POLLIN};
        if (poll(&pf, 1, 200) <= 0) continue;
        ssize_t n;
        while ((n = recv(l->fd, m, sizeof m - 1, MSG_DONTWAIT)) > 0) {
            m[n] = '\0';
            wifiwhy_line(l->w, m);
        }
        if (!l->final && (l->w->why == WIFIWHY_SECURITY || l->w->why == WIFIWHY_FULL)) {
            int fd = open(JOIN_FINAL, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
            if (fd >= 0) close(fd);
            l->final = 1;
        }
    }
    return NULL;
}

/* ...and what it heard, folded into w; the listener put away */
static void wpa_listened(int fd, wifiwhy_info_t *w)
{
    char m[512];
    ssize_t n;
    while ((n = recv(fd, m, sizeof m - 1, MSG_DONTWAIT)) > 0) {
        m[n] = '\0';
        wifiwhy_line(w, m);
    }
    send(fd, "DETACH", 6, MSG_DONTWAIT);
    struct sockaddr_un me;
    socklen_t ml = sizeof me;
    if (getsockname(fd, (struct sockaddr *)&me, &ml) == 0 && me.sun_path[0]) unlink(me.sun_path);
    close(fd);
}

/* Why a join failed, said: what the network did, the channel when it didn't answer on 12 to 14 */
static void say_why(const char *ssid, const wifiwhy_info_t *w)
{
    char more[16];
    snprintf(more, sizeof more, "%d", w->why == WIFIWHY_NO_ANSWER ? w->channel : w->code);
    switch (w->why) {
    case WIFIWHY_NO_ANSWER:
        if (w->channel >= 12 && w->channel <= 14)
            say_name_more("Couldn't join %s: no answer on channel %s. The H2 may not use 12 and 13: try 1 to 11 on the router", ssid, more);
        else say_name("Couldn't join %s: it didn't answer (too far away?)", ssid);
        break;
    case WIFIWHY_NOT_FOUND: say_name("Couldn't join %s: not in range", ssid); break;
    case WIFIWHY_FULL: say_name("Couldn't join %s: too many devices on it", ssid); break;
    case WIFIWHY_SECURITY: say_name_more("Couldn't join %s: its security isn't one the H2 has (code %s)", ssid, more); break;
    case WIFIWHY_REFUSED:   /* (often a router that steers devices to 5 GHz: the H2's chip has 2.4 GHz alone) */
        /* (said after fathom-wifi has tried again for up to 45 s: a steering router lets
         * a 2.4 GHz-only device in after a while; this one didn't) */
        say_name_more("Couldn't join %s: the router said no (code %s), maybe to push devices to 5 GHz, "
                      "which the H2 lacks. Turn off band steering, or give 2.4 GHz its own name", ssid, more);
        break;
    case WIFIWHY_WRONG_KEY: say_name("Wrong password for %s", ssid); break;
    default: say_name("Couldn't join %s", ssid); break;
    }
}

/* A command to it ("OK" back). 0 if it answered OK. */
static int wpa_ctrl(const char *cmd)
{
    char reply[64];
    return wpa_ask(cmd, reply, sizeof reply) >= 2 && !strncmp(reply, "OK", 2) ? 0 : -1;
}

/* The country the networks around say they're in (core/wifictry.h), noted on
 * the card when it changes: fathom-wifi takes it at its next start when no time
 * zone says where the H2 is (channels 1 to 11 where routers say US, 1 to 13
 * elsewhere). Each network wpa_supplicant has heard, from its last scans, the
 * one joined counting for three. Asked after a join and after a look for
 * networks: a few dozen questions on its socket, no program run. */
#define WIFI_COUNTRY "/mnt/sd/fathom/wifi/country"
static void learn_country(void)
{
    static char reply[4096];                     /* (the worker's alone) */
    char joined[18] = "", cmd[48];
    if (wpa_ask("STATUS", reply, sizeof reply) > 0) {
        const char *b = !strncmp(reply, "bssid=", 6) ? reply : strstr(reply, "\nbssid=");   /* (its first line, as a rule) */
        if (b) sscanf(strchr(b, '=') + 1, "%17s", joined);
    }
    wifictry_t t;
    wifictry_init(&t);
    snprintf(cmd, sizeof cmd, "BSS FIRST MASK=0x403");          /* id, bssid, ie */
    for (int i = 0; i < 64 && wpa_ask(cmd, reply, sizeof reply) > 0; i++) {
        const char *id = strstr(reply, "id="), *bs = strstr(reply, "bssid="), *ie = strstr(reply, "ie=");
        if (!id || id != reply) break;                         /* (FAIL, or nothing: the end) */
        char cc[3];
        if (ie && wifictry_from_ies(ie + 3, cc))
            wifictry_vote(&t, cc, bs && joined[0] && !strncmp(bs + 6, joined, 17) ? 3 : 1);
        snprintf(cmd, sizeof cmd, "BSS NEXT-%d MASK=0x403", atoi(id + 3));
    }
    const char *pick = wifictry_pick(&t);
    if (!pick) return;
    char had[8] = "";
    FILE *f = fopen(WIFI_COUNTRY, "re");
    if (f) {
        if (fscanf(f, "%7s", had) != 1) had[0] = '\0';
        fclose(f);
    }
    if (!strcmp(had, pick)) return;
    char line[8];
    snprintf(line, sizeof line, "%s\n", pick);
    if (file_put_small(WIFI_COUNTRY, line, 1) == 0)
        fprintf(stderr, "wifi: the networks here say %s (was %s): its rules from the next start without a time zone\n",
                pick, had[0] ? had : "none");
}

/* While connected, fathom-wifi status counts its minute "without a
 * connection" (after which every saved network may be joined again) from the
 * last time it saw one: the same note from here, the kernel's uptime in
 * seconds as the script reads it. */
static void note_seen(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts)) return;
    FILE *f = fopen("/var/run/fathom-wifi/seen", "we");
    if (!f) return;
    fprintf(f, "%ld\n", (long)ts.tv_sec);
    fclose(f);
}

/* Connected, and nothing happening: the look every 10 s asked of
 * wpa_supplicant itself (two questions on its socket, two file reads). It was
 * `fathom-wifi status` each time: the whole player forked, a shell reading a
 * 400-line script, wpa_cli from the card twice, for as long as Wi-Fi stayed
 * connected. Returns 1 if it's still joined to the same network, with a link
 * and an address (the snapshot brought up to date, *changed as poll_status
 * returns); 0 for anything else at all, no answer included: the script then
 * looks, as before, and does what only it does (waking DHCP, a new address
 * after moving to another network, noticing a daemon gone). */
static int poll_quick(int *changed)
{
    char reply[2048];
    wpa_status_t ws;
    ui_wifi_status_t st;
    memset(&st, 0, sizeof st);
    if (!link_up()) return 0;
    if (wpa_ask("STATUS", reply, sizeof reply) <= 0 || !wpa_status_parse(reply, &ws)) return 0;
    if (strcmp(ws.state, "COMPLETED")) return 0;
    st.state = UI_WIFI_CONNECTED;
    snprintf(st.ssid, sizeof st.ssid, "%s", ws.ssid);
    snprintf(st.ip, sizeof st.ip, "%s", ws.ip);
    if (!st.ip[0]) if_ip("wlan0", st.ip, sizeof st.ip);
    if (!st.ip[0]) return 0;
    pthread_mutex_lock(&W.mu);
    int same = W.st.state == UI_WIFI_CONNECTED && !strcmp(W.st.ssid, st.ssid);
    int screen = W.screen;
    st.dbm = W.st.dbm;
    pthread_mutex_unlock(&W.mu);
    if (!same) return 0;
    /* (the signal only matters to someone looking: asking makes the driver ask the chip) */
    if (screen && (wpa_ask("SIGNAL_POLL", reply, sizeof reply) <= 0 || !wpa_reply_int(reply, "RSSI", &st.dbm))) st.dbm = 0;
    note_seen();
    pthread_mutex_lock(&W.mu);
    *changed = memcmp(&st, &W.st, sizeof st) != 0;
    int flush = new_network(&W.st, &st);     /* (the same network: a new address only) */
    if (*changed) {
        W.st = st;
        changed_locked();
    }
    pthread_mutex_unlock(&W.mu);
    if (flush) dnscache_flush();
    if (flush) portal_start();
    return 1;
}

/* The worker's regular look: wpa_supplicant itself while connected; the script
 * for everything else, and once a minute whatever wpa_supplicant says (should
 * the two ever disagree, or udhcpc have died, it isn't for long). Returns 1 if
 * anything the UI shows changed. */
static int look(void)
{
    int changed = 0;
    if (script_at && clock_ms32() - script_at < SCRIPT_EVERY_MS && poll_quick(&changed)) return changed;
    return poll_status();
}

/* wpa_supplicant's search interval; look: one search now as well */
static void pace_set(int s, int look)
{
    char c[32];
    snprintf(c, sizeof c, "SCAN_INTERVAL %d", s);
    if (wpa_ctrl(c) == 0) {
        if (s != pace_s) fprintf(stderr, "wifi: with nothing joined, searching every %d s\n", s);   /* (also set back once joined, for the next time) */
        pace_s = s;
    }
    if (look) wpa_ctrl("SCAN");
    pace_next = 0;
}

/* After a status poll: back off while nothing is joined, start over once
 * something is (for the next time it's left) */
static void pace_follow(int state)
{
    uint32_t t = clock_ms32();
    if (join_until || state == UI_WIFI_CONNECTED || state == UI_WIFI_CONNECTING || state == UI_WIFI_OFF) {
        if (pace_s != PACE_MIN_S) pace_set(PACE_MIN_S, 0);
        pace_next = 0;
    } else if (!pace_next) {
        pace_next = t + (uint32_t)pace_s * 1000u;
        if (!pace_next) pace_next = 1;
    } else if ((int32_t)(pace_next - t) <= 0 && pace_s < PACE_MAX_S) {
        pace_set(pace_s * 2 > PACE_MAX_S ? PACE_MAX_S : pace_s * 2, 0);
        pace_next = t + (uint32_t)pace_s * 1000u;
        if (!pace_next) pace_next = 1;
    }
}

/* The networks as fathom-wifi lists them (scan, or results: what was heard already),
 * into W.net. early: while a join is under way: shown if there are any, "Searching"
 * left on and the list still wanted (the scan after the join brings the whole one);
 * 1 if it had some */
static int net_list(const char *how, int early)
{
    char cmd[64], out[4096] = "", *save = NULL;
    snprintf(cmd, sizeof cmd, FATHOM_WIFI " %s 2>/dev/null", how);
    sh_run(cmd, out, sizeof out);                /* (out stays empty if it can't start, or an older script says no) */
    ui_wifi_net_t net[MAX_NET];
    int n = 0;
    /* strtok_r: the Bluetooth worker parses its lists at the same time */
    for (char *line = strtok_r(out, "\n", &save); line && n < MAX_NET; line = strtok_r(NULL, "\n", &save)) {
        char *f[4];
        if (!split_right(line, f, 3)) continue;           /* SSID, DBM, SECURED, SAVED */
        memset(&net[n], 0, sizeof net[n]);
        snprintf(net[n].ssid, sizeof net[n].ssid, "%s", f[0]);
        net[n].dbm = atoi(f[1]);
        net[n].secured = atoi(f[2]);
        net[n].saved = atoi(f[3]);
        n++;
    }
    if (early && !n) return 0;
    pthread_mutex_lock(&W.mu);
    memcpy(W.net, net, (size_t)n * sizeof net[0]);
    W.n_net = n;
    for (int i = 0; i < n; i++) W.net[i].connected = W.st.state == UI_WIFI_CONNECTED && !strcmp(W.net[i].ssid, W.st.ssid);
    if (!early) {
        snprintf(W.busy, sizeof W.busy, "%s", "");
        W.list_wanted = 0;                       /* (it has its list) */
    }
    changed_locked();
    pthread_mutex_unlock(&W.mu);
    if (!early) learn_country();                 /* (what was just heard) */
    return n > 0;
}

static void scan(void)
{
    LAT("wifi: scan");
    set_busy("Searching");
    net_list("scan 4", 0);
}

/* Which of the networks listed are saved, asked again: after a connect or a
 * forget that is all that changed in the list. It was a whole new look for
 * networks (4.5 to 6.5 s of "Searching", every key press dropped meanwhile,
 * the radio off its channel), only to redraw those marks. */
static void saved_marks(void)
{
    char out[4096] = "", *save = NULL;
    pthread_mutex_lock(&W.mu);
    int n = W.n_net;
    pthread_mutex_unlock(&W.mu);
    if (!n) return;                              /* (no list shown: nothing to mark) */
    if (sh_run(FATHOM_WIFI " saved 2>/dev/null", out, sizeof out) != 0) {
        scan();                                  /* (it couldn't say: as before) */
        return;
    }
    pthread_mutex_lock(&W.mu);
    for (int i = 0; i < W.n_net; i++) W.net[i].saved = 0;
    for (char *line = strtok_r(out, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
        for (int i = 0; i < W.n_net; i++)
            if (!strcmp(W.net[i].ssid, line)) W.net[i].saved = 1;
    changed_locked();
    pthread_mutex_unlock(&W.mu);
}

/* The address just leased is from ssid, and it's on the interface: read from
 * what fathom-wifi-lease notes and the kernel (no program run). After a
 * connect, when to ask the script's status. */
static int lease_ready(const char *ssid)
{
    char line[80] = "", ip[16];
    FILE *f = fopen("/var/run/fathom-wifi/lease-ssid", "re");
    if (!f) return 0;
    if (!fgets(line, sizeof line, f)) line[0] = '\0';
    fclose(f);
    line[strcspn(line, "\n")] = '\0';
    if (strcmp(line, ssid) || !link_up()) return 0;
    if_ip("wlan0", ip, sizeof ip);
    return ip[0] != '\0';
}

static void noaddr_reset(void)
{
    noaddr_since = 0;
    noaddr_ms = 0;
    noaddr_ssid[0] = '\0';
    pthread_mutex_lock(&W.mu);
    if (W.note[0]) {
        W.note[0] = '\0';
        changed_locked();
    }
    pthread_mutex_unlock(&W.mu);
}

/* After a status look: see NOADDR_MS */
static void noaddr_follow(void)
{
    char ssid[33];
    pthread_mutex_lock(&W.mu);
    int state = W.st.state;
    snprintf(ssid, sizeof ssid, "%s", W.st.ssid);
    pthread_mutex_unlock(&W.mu);
    uint32_t t = clock_ms32();
    if (state == UI_WIFI_CONNECTED) noaddr_said[0] = '\0';   /* (it has one: worth saying again if it's lost) */
    if (state != UI_WIFI_CONNECTING || !ssid[0] || strcmp(ssid, noaddr_ssid)) {
        noaddr_reset();                          /* not that, or another network: from the start */
        if (state == UI_WIFI_CONNECTING && ssid[0]) {
            snprintf(noaddr_ssid, sizeof noaddr_ssid, "%s", ssid);
            noaddr_since = t ? t : 1;
        }
        return;
    }
    if (noaddr_ms) {                             /* said already: less and less often */
        noaddr_ms = noaddr_ms * 2 > POLL_IDLE_MAX_MS ? POLL_IDLE_MAX_MS : noaddr_ms * 2;
        return;
    }
    if (t - noaddr_since < NOADDR_MS || !link_up()) return;   /* (no link: still being let in, not this) */
    noaddr_ms = POLL_MS * 2;
    fprintf(stderr, "wifi: joined, but no address in %d s: asking less often\n", NOADDR_MS / 1000);
    pthread_mutex_lock(&W.mu);
    snprintf(W.note, sizeof W.note, "%s", "No address");
    changed_locked();
    pthread_mutex_unlock(&W.mu);
    if (strcmp(noaddr_said, ssid)) {
        snprintf(noaddr_said, sizeof noaddr_said, "%s", ssid);
        say_name("Joined %s, but it gave no address", ssid);
    }
}

/* wlan0 has an address (the kernel's word) */
static int has_ip(void)
{
    char ip[16];
    if_ip("wlan0", ip, sizeof ip);
    return ip[0] != '\0';
}

static int connect_st;   /* the last CMD_CONNECT's fathom-wifi exit (0: saved) */

/* Wi-Fi turned off (the switch pressed while it said Starting) while a start
 * is under way: waiting for it to end */
static int stop_waiting(void)
{
    pthread_mutex_lock(&W.mu);
    int stop = W.cmd == CMD_STOP;
    pthread_mutex_unlock(&W.mu);
    return stop;
}

/* A name and a password as shell words (sh_quote: each ' four bytes, the two
 * quotes round them and the end, and room it keeps): their longest, so
 * neither is ever cut short. A password of 63 characters with many 's in it
 * was, and the network was then joined with the wrong one. */
#define QUOTED(n) (4 * (n) + 3)

static void do_cmd(int cmd, const char *ssid, const char *pass)
{
    char c[64 + QUOTED(32) + QUOTED(64)], q[QUOTED(32)], qp[QUOTED(64)];
    switch (cmd) {
    case CMD_START: {
        set_busy("Starting");
        char err[200] = "";
        LAT("wifi: starting");
        scan_due = 0;                             /* (a list only if Settings > Wi-Fi wants one) */
        scan_at = 0;
        noaddr_reset();
        noaddr_said[0] = '\0';
        pthread_mutex_lock(&W.mu);
        if (W.list_wanted && clock_ms32() - W.list_wanted_at > LIST_WISH_MS) W.list_wanted = 0;
        pthread_mutex_unlock(&W.mu);
        int ok = sh_run(FATHOM_WIFI " on 2>&1 >/dev/null", err, sizeof err) == 0;
        /* A start that failed leaves the driver loaded and the chip powered
         * (over 1 MB, and current, with Wi-Fi shown off), and the next start
         * found them so and failed the same way. Put away, and once more: the
         * usual cause is memory too fragmented for the firmware's pieces, which
         * the first try's clean-up helps. (Not after "didn't start in 45 s":
         * the driver may still be starting, and unloading it then deadlocks.) */
        /* (Turned off meanwhile: put away, and not tried again.) */
        int stop = stop_waiting();
        if (!ok && !strstr(err, "firmware at") && !strstr(err, "45 s")) {
            fprintf(stderr, "wifi: didn't start (%.80s): put away%s\n", err, stop ? "" : ", once more");
            sh_run(FATHOM_WIFI " off >/dev/null 2>&1", NULL, 0);
            if (!stop) {
                sleep(2);
                err[0] = '\0';
                ok = sh_run(FATHOM_WIFI " on 2>&1 >/dev/null", err, sizeof err) == 0;
                if (!ok && !strstr(err, "45 s")) sh_run(FATHOM_WIFI " off >/dev/null 2>&1", NULL, 0);
            }
        }
        LAT("wifi: started (%d)", ok);
        pthread_mutex_lock(&W.mu);
        W.on = ok;
        /* Turned off while it started, and it didn't: off already, nothing to
         * stop (and the driver, after "didn't start in 45 s", may still be
         * starting: never put away then, as above) */
        if (!ok && W.cmd == CMD_STOP) W.cmd = CMD_NONE, stop = 1;
        changed_locked();
        pthread_mutex_unlock(&W.mu);
        set_busy("");
        if (!ok && stop) {
            fprintf(stderr, "wifi: turned off while it started\n");
            return;
        }
        if (!ok) {
            err[strcspn(err, "\n")] = '\0';
            fprintf(stderr, "wifi: didn't start: %s\n", err);
            say(strstr(err, "firmware") ? "Wi-Fi: no firmware on the card" : "Wi-Fi didn't start");
            return;
        }
        fprintf(stderr, "wifi: on\n");
        pace_s = PACE_MIN_S;                     /* (a new wpa_supplicant: its own 5 s) */
        pace_next = 0;
        poll_status();
        join_since = clock_ms32();                    /* (see POLL_JOIN_MS) */
        join_until = join_since + JOIN_WINDOW_MS;
        if (!join_until) join_until = 1;
        break;
    }
    case CMD_STOP:
        join_until = scan_at = 0;
        scan_due = 0;
        pace_s = PACE_MIN_S;
        pace_next = 0;
        noaddr_reset();
        noaddr_said[0] = '\0';
        set_busy("Stopping");
        sh_run(FATHOM_WIFI " off >/dev/null 2>&1", NULL, 0);
        pthread_mutex_lock(&W.mu);
        W.on = 0;
        memset(&W.st, 0, sizeof W.st);
        if (W.n_net) {                           /* its list was showing: wanted again if it's turned back on */
            W.list_wanted = 1;
            W.list_wanted_at = clock_ms32();
        }
        W.n_net = 0;
        changed_locked();
        pthread_mutex_unlock(&W.mu);
        set_busy("");
        fprintf(stderr, "wifi: off\n");
        break;
    case CMD_SCAN:
        if (pace_s != PACE_MIN_S) pace_set(PACE_MIN_S, 0);   /* (Settings > Wi-Fi open: a network may be wanted) */
        pace_next = 0;
        scan();
        scan_due = 0;
        break;
    case CMD_WAKE: {                             /* the screen on: nothing joined, look now */
        static uint32_t last;
        pthread_mutex_lock(&W.mu);
        int state = W.st.state;
        pthread_mutex_unlock(&W.mu);
        uint32_t t = clock_ms32();
        if (join_until || state != UI_WIFI_ON || (last && t - last < WAKE_LOOK_MS)) break;
        last = t ? t : 1;
        pace_set(PACE_MIN_S, 1);
        break;
    }
    case CMD_CONNECT: {
        join_until = scan_at = 0;
        scan_due = 0;
        set_busy("Connecting");
        sh_quote(ssid, q, sizeof q);
        sh_quote(pass, qp, sizeof qp);
        snprintf(c, sizeof c, FATHOM_WIFI " connect %s %s >/dev/null 2>&1", q, pass[0] ? qp : "");
        /* It waits for the join (up to 20 s, or 45 s once a router has said no, unless the no was for good:
         * JOIN_FINAL): joined, or why not. A network it couldn't join isn't kept, nor one whose password is wrong. */
        wifiwhy_info_t why;                      /* (what wpa_supplicant says meanwhile: why, if it fails) */
        wifiwhy_init(&why);
        unlink(JOIN_FINAL);                      /* (a join before this one's) */
        int lfd = wpa_listen();
        listening_t lis = {.fd = lfd, .stop = 0, .w = &why};
        pthread_t lt;
        int reading = lfd >= 0 && pthread_create(&lt, NULL, listen_run, &lis) == 0;
        int st = sh_run(c, NULL, 0);             /* (not logged: it has the password) */
        if (reading) {
            lis.stop = 1;
            pthread_join(lt, NULL);
        }
        if (lfd >= 0) wpa_listened(lfd, &why);
        unlink(JOIN_FINAL);
        connect_st = st;
        memset(c, 0, sizeof c);
        memset(qp, 0, sizeof qp);
        if (st) fprintf(stderr, "wifi: couldn't join (%d; why %d, code %d, channel %d)\n", st, (int)why.why, why.code, why.channel);
        if (st == 3) say("That password isn't valid: 8 to 63 characters");
        else if (st == 4) say_name("Wrong password for %s", ssid);
        else if (st == 6 && why.why == WIFIWHY_NO_ANSWER && why.channel >= 12 && why.channel <= 14)
            say_why(ssid, &why);                    /* (kept, but it may never answer there: the channel's hint) */
        else if (st == 6) say_name("Couldn't join %s yet", ssid);   /* (kept: joined when it answers) */
        else if (st) say_why(ssid, &why);           /* (what the network did, if wpa_supplicant said) */
        /* Joined: the address comes a moment later (fathom-wifi woke DHCP at
         * the join). Watched for every 250 ms by what costs nothing (the
         * lease's note of its network, the link, the interface's address),
         * and the status asked as soon as it's there; and asked every second
         * whatever those say, for 10 s, as before. It was a fixed second
         * before the first look and a second between looks. */
        if (st) poll_status();
        for (int i = 1, early = 0; !st && i <= 40; i++) {
            usleep(250 * 1000);
            int ready = !early && lease_ready(ssid);
            if (!ready && i % 4) continue;
            if (ready) early = 1;                /* (once: if the status disagrees, the second's pace) */
            poll_status();
            pthread_mutex_lock(&W.mu);
            int done = W.st.state == UI_WIFI_CONNECTED && !strcmp(W.st.ssid, ssid);
            pthread_mutex_unlock(&W.mu);
            if (done) break;
        }
        set_busy("");
        saved_marks();
        break;
    }
    case CMD_FORGET:
        join_until = scan_at = 0;
        scan_due = 0;
        set_busy("Forgetting");
        sh_quote(ssid, q, sizeof q);
        snprintf(c, sizeof c, FATHOM_WIFI " forget %s >/dev/null 2>&1", q);
        sh_run(c, NULL, 0);
        set_busy("");
        poll_status();                           /* (it may have been the one joined) */
        saved_marks();
        break;
    }
}

/* fathom/wifi.txt: its networks joined, and so saved, as if typed (one not in
 * range is saved all the same, joined when it is); the file gone first, its
 * passwords overwritten, so they're not left on the card whatever happens */
static void import_file(const char *path)
{
    char text[4096];
    int fd = open(path, O_RDWR);
    if (fd < 0) return;
    ssize_t n = read(fd, text, sizeof text);
    if (n > 0) {
        char zero[sizeof text] = {0};
        lseek(fd, 0, SEEK_SET);
        if (write(fd, zero, (size_t)n) != n) fprintf(stderr, "wifi: wifi.txt not overwritten\n");
        fsync(fd);
    }
    close(fd);
    unlink(path);
    if (n <= 0) return;
    static wifitxt_net_t nets[WIFITXT_MAX];
    int bad = 0, k = wifitxt_parse(text, (size_t)n, nets, WIFITXT_MAX, &bad);
    memset(text, 0, sizeof text);
    fprintf(stderr, "wifi: wifi.txt: %d network(s), %d line(s) not used\n", k, bad);
    if (!k) say(bad ? "wifi.txt: no network in it could be used" : "wifi.txt was empty");
    for (int i = 0; i < k; i++) {
        connect_st = -1;
        do_cmd(CMD_CONNECT, nets[i].ssid, nets[i].pass);
        if (!connect_st) say_name("Wi-Fi network %s saved", nets[i].ssid);
        if (!connect_st && i + 1 < k) sleep(3);  /* (each said in turn) */
    }
    memset(nets, 0, sizeof nets);
}

static void *worker(void *arg)
{
    (void)arg;
    int idle_ms = POLL_MS;                       /* on, not joined: grows while nothing changes */
    int away = 0, away_left = 0;                 /* (see AWAY_LOOK_MS) */
    int stuck = 0;                               /* (see NOADDR_MS) */
    int revived = 0;                             /* times in a row the daemon was started again */
    uint32_t revived_at = 0;
    sh_wait_home(3000);                          /* (Home first: shell.h) */
    for (;;) {
        away = stuck = 0;
        pthread_mutex_lock(&W.mu);
        if (!W.cmd && !W.on) {
            pthread_cond_wait(&W.cv, &W.mu);     /* off: nothing to poll until a command */
        } else if (!W.cmd) {
            int ms = join_until ? POLL_JOIN_MS
                   : W.st.state == UI_WIFI_CONNECTED ? POLL_CONNECTED_MS
                   : W.st.state == UI_WIFI_CONNECTING ? (noaddr_ms ? noaddr_ms : POLL_MS) : idle_ms;
            if (scan_due && scan_at) {           /* the first scan, when it's due */
                int32_t left = (int32_t)(scan_at - clock_ms32());
                if (left < ms) ms = left < 0 ? 0 : left;
            }
            if (pace_next && pace_s < PACE_MAX_S) {   /* searching less often, when due */
                int32_t left = (int32_t)(pace_next - clock_ms32());
                if (left < ms) ms = left < 0 ? 0 : left;
            }
            /* On, with no network joined: the status is asked less and less
             * often (idle_ms, up to 30 s: two or three programs from the card
             * each time). So a network coming back isn't missed for that
             * long, the wait goes 2 s at a time and looks at the link itself
             * (a file read): up, the status is asked at once. */
            away = !join_until && W.st.state == UI_WIFI_ON && ms == idle_ms && ms > AWAY_LOOK_MS;
            /* (joined with no address, asked less often: the same 2 s steps) */
            stuck = !join_until && W.st.state == UI_WIFI_CONNECTING && noaddr_ms && ms == noaddr_ms && ms > AWAY_LOOK_MS;
            if (away || stuck) {
                if (away_left <= 0) away_left = ms;
                ms = away_left < AWAY_LOOK_MS ? away_left : AWAY_LOOK_MS;
                away_left -= ms;
            } else away_left = 0;
            mono_cond_wait_ms(&W.cv, &W.mu, ms);
        }
        int cmd = W.cmd, on = W.on, wish = W.list_wanted;
        char ssid[33], pass[65];
        snprintf(ssid, sizeof ssid, "%s", W.cmd_ssid);
        snprintf(pass, sizeof pass, "%s", W.cmd_pass);
        W.cmd = CMD_NONE;
        memset(W.cmd_pass, 0, sizeof W.cmd_pass);
        pthread_mutex_unlock(&W.mu);
        if (cmd) {
            do_cmd(cmd, ssid, pass);
            idle_ms = POLL_MS;
            away_left = 0;
        } else if (on && away && away_left > 0 && !link_up()) {
            /* (not due yet, and no link: nothing to ask) */
        } else if (on && stuck && away_left > 0 && link_up() && !has_ip()) {
            /* (not due yet; still joined, still no address: nothing to ask) */
        } else if (on) {
            away_left = 0;
            int changed = look();
            noaddr_follow();
            /* wpa_supplicant gone (killed for memory, or the chip reset under
             * it): the status says off while Wi-Fi is on. Nothing noticed, and
             * it stayed "on, not connected" until turned off and on by hand.
             * Put away and started again: at once, then a minute apart, three
             * times in a row at most. */
            pthread_mutex_lock(&W.mu);
            int dead = W.on && W.st.state == UI_WIFI_OFF;
            if (W.st.state == UI_WIFI_CONNECTED) revived = 0;
            pthread_mutex_unlock(&W.mu);
            if (dead && revived < 3 && (!revived || clock_ms32() - revived_at >= 60000)) {
                revived++;
                revived_at = clock_ms32();
                fprintf(stderr, "wifi: its daemon is gone: starting it again (%d)\n", revived);
                sh_run(FATHOM_WIFI " off >/dev/null 2>&1", NULL, 0);
                do_cmd(CMD_START, "", "");
                idle_ms = POLL_MS;
                continue;
            }
            idle_ms = changed ? POLL_MS : idle_ms * 2 > POLL_IDLE_MAX_MS ? POLL_IDLE_MAX_MS : idle_ms * 2;
            if (join_until) {
                /* connected: a list that's wanted, a little later; nothing being
                 * joined (or the window over): now. Then the usual pace. */
                pthread_mutex_lock(&W.mu);
                int state = W.st.state;
                pthread_mutex_unlock(&W.mu);
                uint32_t t = clock_ms32();
                if (state == UI_WIFI_CONNECTED) {
                    join_until = 0;
                    scan_at = t + SCAN_AFTER_JOIN_MS;
                    if (!scan_at) scan_at = 1;
                } else if ((int32_t)(join_until - t) <= 0 ||
                           (state != UI_WIFI_CONNECTING && t - join_since >= JOIN_SEEN_MS)) {
                    join_until = 0;
                    scan_at = t ? t : 1;
                }
            }
            if (wish && !scan_due) {             /* Settings > Wi-Fi is waiting for its list */
                uint32_t t = clock_ms32();
                scan_due = 1;
                early_shown = 0;
                early_at = 0;
                /* (no join to wait for, or one whose 5 s are long over: now) */
                if (!join_until && (!scan_at || t - scan_at < 0x80000000u || scan_at - t > SCAN_AFTER_JOIN_MS))
                    scan_at = t ? t : 1;
            }
            /* ...and a join under way holds our scan back (up to 15 s, then 5 s more, then
             * the scan's 4: "Searching" for 20-30 s after Wi-Fi came on): what wpa_supplicant
             * heard looking for the saved network, shown meanwhile, once it has heard some */
            if (scan_due && !early_shown && (join_until || !scan_at || (int32_t)(scan_at - clock_ms32()) > 0) &&
                (!early_at || clock_ms32() - early_at >= EARLY_EVERY_MS)) {
                early_at = clock_ms32();
                early_shown = net_list("results", 1);   /* (none heard yet: again in 2 s) */
            }
            if (scan_due && scan_at && (int32_t)(scan_at - clock_ms32()) <= 0) {
                scan_due = 0;
                scan_at = 0;
                scan();
            }
            pthread_mutex_lock(&W.mu);
            int st_now = W.st.state;
            pthread_mutex_unlock(&W.mu);
            pace_follow(st_now);
        }
        memset(pass, 0, sizeof pass);
        pthread_mutex_lock(&W.mu);
        char imp[sizeof W.import] = "";
        if (W.import[0] && W.on && !W.cmd) {
            snprintf(imp, sizeof imp, "%s", W.import);
            W.import[0] = '\0';
        }
        pthread_mutex_unlock(&W.mu);
        if (imp[0]) import_file(imp);
    }
    return NULL;
}

int wifi_available(void)
{
    return !access(FATHOM_WIFI, X_OK) && !access("/mnt/sd/fathom/wifi/usr/sbin/wpa_supplicant", X_OK);
}

static void request(int cmd, const char *ssid, const char *pass)
{
    pthread_mutex_lock(&W.mu);
    W.cmd = cmd;
    snprintf(W.cmd_ssid, sizeof W.cmd_ssid, "%s", ssid ? ssid : "");
    snprintf(W.cmd_pass, sizeof W.cmd_pass, "%s", pass ? pass : "");
    pthread_cond_signal(&W.cv);
    pthread_mutex_unlock(&W.mu);
}

void wifi_init(int on)
{
    if (!wifi_available()) return;
    mono_cond_init(&W.cv);
    if (thread_detached(worker, NULL, 0)) return;
    if (on) {
        set_busy("Starting");                    /* (said from now: the worker lets Home be drawn first) */
        request(CMD_START, NULL, NULL);
    }
    W.seq++;
}

int wifi_ui_state(char *busy, size_t cap, ui_wifi_status_t *st)
{
    pthread_mutex_lock(&W.mu);
    int on = W.on;
    /* (the notes are only shown: they hold nothing up) */
    int signin = W.portal_ssid[0] && W.st.state == UI_WIFI_CONNECTED && !strcmp(W.portal_ssid, W.st.ssid);
    snprintf(busy, cap, "%s", W.busy[0] ? W.busy : W.note[0] ? W.note : signin ? "Needs a sign-in" : "");
    if (st) *st = W.st;
    pthread_mutex_unlock(&W.mu);
    return on;
}

int wifi_ui_networks(ui_wifi_net_t *out, int max)
{
    pthread_mutex_lock(&W.mu);
    int n = W.n_net < max ? W.n_net : max;
    memcpy(out, W.net, (size_t)n * sizeof *out);
    pthread_mutex_unlock(&W.mu);
    return n;
}

void wifi_ui_do(int what, const char *ssid, const char *password)
{
    pthread_mutex_lock(&W.mu);
    int on = W.on, busy = W.busy[0] != '\0';
    pthread_mutex_unlock(&W.mu);
    /* The list asked for while Wi-Fi is off or busy (Settings > Wi-Fi opened
     * before or during a start): remembered, and looked for when it can be */
    if (what == UI_WIFI_SCAN && (busy || !on)) {
        pthread_mutex_lock(&W.mu);
        W.list_wanted = 1;
        W.list_wanted_at = clock_ms32();
        pthread_mutex_unlock(&W.mu);
        return;
    }
    if (busy && what != UI_WIFI_TOGGLE) return;
    if (what == UI_WIFI_TOGGLE) {
        /* Pressed while it says Starting: Wi-Fi off, not a second start. A
         * start not yet begun is dropped; one under way can't be cut short
         * (fathom-wifi holds its lock until the driver and wpa_supplicant are
         * up, and a driver put away while it starts can hang), so it is
         * stopped as soon as it has started. */
        pthread_mutex_lock(&W.mu);
        int starting = !strcmp(W.busy, "Starting");
        if (starting && W.cmd == CMD_START) {
            W.cmd = CMD_NONE;
            W.busy[0] = '\0';
            changed_locked();
        } else if (starting) {
            W.cmd = CMD_STOP;
            pthread_cond_signal(&W.cv);
        }
        pthread_mutex_unlock(&W.mu);
        if (starting) return;
    }
    switch (what) {
    case UI_WIFI_TOGGLE: request(on ? CMD_STOP : CMD_START, NULL, NULL); break;
    case UI_WIFI_SCAN: request(CMD_SCAN, NULL, NULL); break;
    case UI_WIFI_CONNECT: if (on && ssid && *ssid) request(CMD_CONNECT, ssid, password); break;
    case UI_WIFI_FORGET: if (on && ssid && *ssid) request(CMD_FORGET, ssid, NULL); break;
    }
}

void wifi_import(const char *path)
{
    pthread_mutex_lock(&W.mu);
    snprintf(W.import, sizeof W.import, "%s", path);
    pthread_cond_signal(&W.cv);
    pthread_mutex_unlock(&W.mu);
}

void wifi_wake(void)
{
    pthread_mutex_lock(&W.mu);
    if (W.on && !W.cmd && W.st.state == UI_WIFI_ON) {   /* (a command waiting stays: it's the user's) */
        W.cmd = CMD_WAKE;
        pthread_cond_signal(&W.cv);
    }
    pthread_mutex_unlock(&W.mu);
}

void wifi_screen(int on)
{
    pthread_mutex_lock(&W.mu);
    W.screen = on;
    pthread_mutex_unlock(&W.mu);
}

unsigned wifi_seq(void)
{
    pthread_mutex_lock(&W.mu);
    unsigned s = W.seq;
    pthread_mutex_unlock(&W.mu);
    return s;
}

int wifi_on(void)
{
    pthread_mutex_lock(&W.mu);
    int on = W.on;
    pthread_mutex_unlock(&W.mu);
    return on;
}

int wifi_connected(void)
{
    pthread_mutex_lock(&W.mu);
    int c = W.st.state == UI_WIFI_CONNECTED;
    pthread_mutex_unlock(&W.mu);
    return c;
}

int wifi_take_message(char *out, size_t cap)
{
    pthread_mutex_lock(&W.mu);
    int have = W.msg[0] != '\0';
    if (have && W.msg_name[0]) tr_fill(out, cap, W.msg, W.msg_name, W.msg_more[0] ? W.msg_more : NULL);   /* (on the UI's thread: the language's) */
    else if (have) snprintf(out, cap, "%s", W.msg);
    W.msg[0] = W.msg_name[0] = W.msg_more[0] = '\0';
    pthread_mutex_unlock(&W.mu);
    return have;
}
