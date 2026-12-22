/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * fathom-usbrole: which role the H2's USB-C port offers, through the TCS1421's
 * CFG1:CFG0 pins (PB30, PD5): 00 = sink only, 11 = dual role (DRP).
 *
 * DRP is what finds a USB DAC: the chip then also offers to be the source, and
 * dwc2 becomes the host when a sink is attached. But a
 * computer's port is dual-role too, and two DRP ports pick their roles at
 * random: half the time the H2 would be the host, powering the computer. So:
 *
 *   - sink while someone else supplies VBUS (computer, charger), and at boot;
 *   - DRP once nobody has supplied VBUS for 2 s (cable out, or a DAC in);
 *     6 s after a computer or charger, so a quick replug finds us a sink and
 *     the computer the host at once (in DRP it's a coin toss);
 *   - host with a USB device on the port but no audio interface: it's a
 *     computer (decided as soon as the device's interfaces are all there,
 *     or after 4 s if it can't be placed, e.g. a hub). A Mac takes 1-2 s
 *     to show up as a device, and as long again to supply VBUS once we're a
 *     sink: we wait 8 s for it before trying DRP again. Back to sink, where it becomes the source and we the
 *     device, and stay there until the cable comes out;
 *   - host with nothing on the bus after 10 s (something that takes power
 *     but never shows up as a device: a broken DAC, a lamp, a charging
 *     case): VBUS off, back to sink, and DRP again only after 30 s, then
 *     60 s, then every 2 min while it stays that way (a battery drained
 *     into it otherwise).
 *
 * Inputs: the PMIC's VBUS-present bit (battery "online") and our own VBUS
 * regulator's state, so our own 5 V never counts as someone else's. Neither
 * tells anyone when it changes, so they're read once a second, and four
 * times a second while a device on the port is being placed.
 *
 * The microSD card taken out and put back (since review-system.md P3): the
 * kernel's uevents are read here too, from a NETLINK_KOBJECT_UEVENT socket
 * that sleeps until one comes, and /usr/libexec/fathom-sdcard is run for the
 * card's disk's (SUBSYSTEM=block, DEVTYPE=disk) only, one at a time, in order,
 * with the environment busybox's uevent gave it (ours plus the event's
 * fields). busybox's uevent did it in a process of its own, and ran a shell
 * for every event: dozens at each Wi-Fi or Bluetooth start, each to find on
 * its first line that it wasn't the card's. While fathom-sdcard runs (it
 * stops or starts everything that runs from the card: seconds), the port's
 * role is looked after as usual; card events that come meanwhile wait their
 * turn here.
 *
 * The USB audio driver (snd-usb-audio and what it needs) is a module on the
 * card, loaded here when an audio interface shows up on the port and unloaded
 * when the port goes back to sink (the review's decision 6, 2026-12-01): 290 KB
 * not held while no DAC is in use. A module in use (the player has the DAC
 * open) stays: unloading it is tried again at the next change.
 *
 * Messages go to syslog ("usbrole"; to stderr too when run from a terminal).
 */
#define _GNU_SOURCE                     /* (ppoll) */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/netlink.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include "core/clock.h"
#include "gpio_line.h"
#include "sysfile.h"
#include "uevent_msg.h"

#define TICK_MS       250       /* while placing a device as the host */
#define IDLE_MS       1000      /* otherwise: nothing here needs to be quicker */
#define NO_VBUS_MS    2000      /* sink -> DRP */
#define AFTER_PC_MS   6000      /* the same, after a computer: a quick replug finds us a sink */
#define HANDOVER_MS   8000      /* after handing a computer the host role: time to supply VBUS */
#define NOT_AUDIO_MS  4000      /* host without an audio interface -> sink */
#define NO_DEVICE_MS  10000     /* host with nothing on the bus -> sink */
#define RETRY_MS      30000     /* ...and DRP again after this long, twice as long each time */
#define RETRY_MAX_MS  120000

static int g_cfg1 = -1, g_cfg0 = -1;
static int g_sink_only;         /* no CFG0 (hw2): the port stays a sink */
static char g_vbus_state[300];   /* /sys/class/regulator/regulator.N/state of "usb-vbus" */
static volatile sig_atomic_t g_quit;

/* (with the time since boot: the clock may not be set yet) */
static void say(const char *fmt, const char *a)
{
    char msg[300];
    snprintf(msg, sizeof msg, fmt, a);
    long t = (long)clock_ms();
    syslog(LOG_INFO, "[%ld.%02ld] %s", t / 1000, t % 1000 / 10, msg);
}

static void find_vbus_regulator(void)
{
    DIR *d = opendir("/sys/class/regulator");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char path[300], name[32];
        snprintf(path, sizeof path, "/sys/class/regulator/%s/name", e->d_name);
        if (sysfile_line(path, name, sizeof name) == 0 && !strncmp(name, "usb-vbus", 8))
            snprintf(g_vbus_state, sizeof g_vbus_state, "/sys/class/regulator/%s/state", e->d_name);
    }
    if (d) closedir(d);
}

/* We are the host: our own VBUS is on. */
static int we_source(void)
{
    char s[16];
    return g_vbus_state[0] && sysfile_line(g_vbus_state, s, sizeof s) == 0 && !strncmp(s, "enabled", 7);
}

/* Someone else supplies VBUS (the PMIC sees it while ours is off). */
static int other_source(void)
{
    char s[8];
    return !we_source() && sysfile_line("/sys/class/power_supply/battery/online", s, sizeof s) == 0 && s[0] == '1';
}

/* What is on the bus: 0 nothing (yet), 1 a device we can't place yet, 2 an
 * audio interface, 3 a device whose interfaces are all there, none of them
 * audio or a hub: not a DAC, so the other end is (most likely) a computer. */
static int bus_contents(void)
{
    DIR *d = opendir("/sys/bus/usb/devices");
    struct dirent *e;
    int devices = 0, want = 0, have = 0, audio = 0, hub = 0;
    char seen[200] = "";             /* for the log: ids and interface classes */
    size_t sl = 0;
    while (d && (e = readdir(d))) {
        if (!strncmp(e->d_name, "usb", 3) || e->d_name[0] == '.') continue;   /* root hubs */
        if (strstr(e->d_name, "-0:")) continue;                                /* and their interfaces */
        char path[300], v[8] = "";       /* (empty unless read: a device not configured yet has no count) */
        if (!strchr(e->d_name, ':')) {                                          /* a device */
            devices++;
            snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/bNumInterfaces", e->d_name);
            if (sysfile_line(path, v, sizeof v) == 0) want += atoi(v);   /* blank until configured */
            char vid[8] = "?", pid[8] = "?";
            snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/idVendor", e->d_name);
            sysfile_line(path, vid, sizeof vid);
            snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/idProduct", e->d_name);
            sysfile_line(path, pid, sizeof pid);
            vid[strcspn(vid, "\n")] = pid[strcspn(pid, "\n")] = '\0';
            if (sl < sizeof seen) sl += (size_t)snprintf(seen + sl, sizeof seen - sl, " %s:%s(%d)", vid, pid, atoi(v));
            continue;
        }
        have++;
        snprintf(path, sizeof path, "/sys/bus/usb/devices/%s/bInterfaceClass", e->d_name);
        if (sysfile_line(path, v, sizeof v) == 0) {
            if (!strncmp(v, "01", 2)) audio = 1;
            if (!strncmp(v, "09", 2)) hub = 1;
            if (sl < sizeof seen) sl += (size_t)snprintf(seen + sl, sizeof seen - sl, " if%.2s", v);
        }
    }
    if (d) closedir(d);
    static char last[200];
    if (strcmp(seen, last)) {        /* when each device and interface shows up */
        snprintf(last, sizeof last, "%s", seen);
        say("bus:%s", seen[0] ? seen : " empty");
    }
    if (audio) return 2;
    if (!devices) return 0;
    return !hub && want > 0 && have >= want ? 3 : 1;
}

/* The USB audio driver: loaded when a DAC shows up, unloaded when the port
 * goes back to sink. In order (each needs those before it); a file that isn't
 * there is passed over (a kernel with that part built in). The kernel takes no
 * module option from its command line by itself: lowlatency=0 is given here
 * (the cards' timing as before; linux_cmdline.txt had it). */
#define MODULES "/mnt/sd/fathom/wifi/modules"
static const char *const AUDIO_MODS[][2] = {
    {"snd-hwdep", ""}, {"snd-rawmidi", ""}, {"snd-usbmidi-lib", ""}, {"snd-usb-audio", "lowlatency=0"},
};
#define N_AUDIO_MODS ((int)(sizeof AUDIO_MODS / sizeof AUDIO_MODS[0]))
static int g_audio_loaded;      /* 1 once loaded here (or found loaded) */
static int g_audio_failed;      /* said once until it loads */

static void audio_driver_load(void)
{
    if (g_audio_loaded) return;
    long t0 = (long)clock_ms();
    for (int i = 0; i < N_AUDIO_MODS; i++) {
        char path[160];
        snprintf(path, sizeof path, "%s/%s.ko", MODULES, AUDIO_MODS[i][0]);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            if (errno == ENOENT && i < N_AUDIO_MODS - 1) continue;   /* (built in) */
            if (!g_audio_failed) syslog(LOG_ERR, "USB audio driver: %s: %m", path);
            g_audio_failed = 1;
            return;
        }
        int r = (int)syscall(SYS_finit_module, fd, AUDIO_MODS[i][1], 0);
        int err = errno;
        close(fd);
        if (r != 0 && err != EEXIST) {
            errno = err;
            if (!g_audio_failed) syslog(LOG_ERR, "USB audio driver: loading %s: %m", AUDIO_MODS[i][0]);
            g_audio_failed = 1;
            return;
        }
    }
    g_audio_loaded = 1;
    g_audio_failed = 0;
    char ms[16];
    snprintf(ms, sizeof ms, "%ld", (long)clock_ms() - t0);
    say("USB audio driver loaded (%s ms)", ms);
}

static void audio_driver_unload(void)
{
    if (!g_audio_loaded) return;
    for (int i = N_AUDIO_MODS - 1; i >= 0; i--) {
        char name[40];
        snprintf(name, sizeof name, "%s", AUDIO_MODS[i][0]);
        for (char *c = name; *c; c++) if (*c == '-') *c = '_';      /* (the kernel's name for it) */
        if (syscall(SYS_delete_module, name, O_NONBLOCK) != 0 && errno != ENOENT) {
            if (i == N_AUDIO_MODS - 1) { say("%s", "USB audio driver in use: kept"); return; }
        }
    }
    g_audio_loaded = 0;
    say("%s", "USB audio driver unloaded");
}

static void set_drp(int on)
{
    gpio_line_set(g_cfg1, on);
    gpio_line_set(g_cfg0, on);
    say("%s", on ? "dual role (looking for a USB DAC)" : "sink only");
    if (!on) audio_driver_unload();
}

static void on_signal(int s) { (void)s; g_quit = 1; }

/* ---- the card's uevents ---- */

#define SDCARD     "/usr/libexec/fathom-sdcard"
#define UEV_BUF    8192         /* one message: the kernel's are 2 KB at most */
#define UEV_QUEUE  16           /* card events waiting for the one before (a few at most) */
#define UEV_ENV    128          /* ours (about 10) and the event's (64 at most) */

extern char **environ;

static int g_uev = -1;          /* the socket; -1 none (logged: the card isn't watched) */
static pid_t g_sdcard;          /* fathom-sdcard running, 0 none */
struct uev { struct uev *next; size_t len; char msg[]; };
static struct uev *g_head, **g_tail = &g_head;
static int g_queued;
static sigset_t g_wait_mask;    /* the mask while waiting: TERM, INT and CHLD let in (blocked otherwise) */

static void on_child(int s) { (void)s; }   /* (only to end the wait) */

static void uev_open(void)
{
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    if (fd < 0) { syslog(LOG_ERR, "uevent socket: %m: the card's removal won't be seen"); return; }
    /* Room for a burst (a Wi-Fi or Bluetooth start: dozens), read as they come */
    int sz = 256 * 1024;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &sz, sizeof sz))
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
    struct sockaddr_nl a;
    memset(&a, 0, sizeof a);
    a.nl_family = AF_NETLINK;
    a.nl_groups = 1;            /* the kernel's own events */
    if (bind(fd, (struct sockaddr *)&a, sizeof a)) {
        syslog(LOG_ERR, "uevent socket: %m: the card's removal won't be seen");
        close(fd);
        return;
    }
    g_uev = fd;
}

/* Everything waiting on the socket: the card's disk's events queued, the rest dropped */
static void uev_read(void)
{
    char buf[UEV_BUF];
    for (;;) {
        struct sockaddr_nl from;
        struct iovec iov = {buf, sizeof buf - 1};
        struct msghdr m;
        memset(&m, 0, sizeof m);
        memset(&from, 0, sizeof from);
        m.msg_name = &from;
        m.msg_namelen = sizeof from;
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        ssize_t n = recvmsg(g_uev, &m, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == ENOBUFS) { say("%s", "uevents lost: the socket's buffer was full"); continue; }
            return;                                   /* (EAGAIN: nothing more) */
        }
        if (from.nl_pid != 0 || (m.msg_flags & MSG_TRUNC)) continue;   /* the kernel's, and whole */
        buf[n] = '\0';
        if (!uevent_is_block_disk(buf, (size_t)n)) continue;
        if (g_queued >= UEV_QUEUE) { say("%s", "too many card events waiting: one dropped"); continue; }
        struct uev *u = malloc(sizeof *u + (size_t)n + 1);
        if (!u) continue;
        u->next = NULL;
        u->len = (size_t)n;
        memcpy(u->msg, buf, (size_t)n + 1);
        *g_tail = u;
        g_tail = &u->next;
        g_queued++;
    }
}

/* fathom-sdcard done: collected */
static void uev_reap(void)
{
    if (!g_sdcard) return;
    pid_t r = waitpid(g_sdcard, NULL, WNOHANG);
    if (r == g_sdcard || (r < 0 && errno == ECHILD)) g_sdcard = 0;
}

/* The next card event's fathom-sdcard started, if none is running */
static void uev_run(void)
{
    if (g_sdcard || !g_head) return;
    struct uev *u = g_head;
    g_head = u->next;
    if (!g_head) g_tail = &g_head;
    g_queued--;
    char *env[UEV_ENV];
    uevent_env(u->msg, u->len, environ, env, UEV_ENV);
    /* (its signals as a program started by a shell has them: none blocked, the defaults) */
    posix_spawnattr_t at;
    sigset_t none, dfl;
    sigemptyset(&none);
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGTERM);
    sigaddset(&dfl, SIGINT);
    sigaddset(&dfl, SIGCHLD);
    posix_spawnattr_init(&at);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &dfl);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    static char prog[] = SDCARD;
    char *argv[] = {prog, NULL};
    pid_t pid;
    int e = posix_spawn(&pid, SDCARD, NULL, &at, argv, env);
    posix_spawnattr_destroy(&at);
    if (e) syslog(LOG_ERR, SDCARD ": %s", strerror(e));
    else g_sdcard = pid;
    free(u);                    /* (env pointed into it: the program has its own copy now) */
}

/* ms milliseconds (or until asked to stop), the card's events seen to meanwhile */
static void sleep_ms(int ms)
{
    int64_t end = clock_ms() + ms;
    while (!g_quit) {
        uev_reap();
        uev_run();
        int64_t left = end - clock_ms();
        if (left <= 0) return;
        struct timespec ts = {(time_t)(left / 1000), (long)(left % 1000) * 1000000L};
        struct pollfd p = {g_uev, POLLIN, 0};
        /* (signals are let in only here: a child's end or a TERM can't come
         * between the look above and the wait, and be missed until the next tick) */
        if (ppoll(&p, g_uev >= 0 ? 1 : 0, &ts, &g_wait_mask) > 0 && (p.revents & POLLIN)) uev_read();
    }
}

int main(void)
{
    openlog("usbrole", isatty(2) ? LOG_PERROR : 0, LOG_DAEMON);
    /* TERM, INT and a child's end: blocked but while waiting (sleep_ms), and handled there */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_child;
    sa.sa_flags = SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGCHLD);
    sigprocmask(SIG_BLOCK, &block, &g_wait_mask);
    sigdelset(&g_wait_mask, SIGTERM);
    sigdelset(&g_wait_mask, SIGINT);
    sigdelset(&g_wait_mask, SIGCHLD);
    uev_open();                 /* first: the card's events from as early as can be */
    /* Start as the bootloader leaves the chip: sink. */
    g_cfg1 = gpio_line_request("GPIOB", 30, 0, "tcs1421-cfg1");
    g_cfg0 = gpio_line_request("GPIOD", 5, 0, "tcs1421-cfg0");
    if (g_cfg1 < 0) {
        /* (the card is still looked after: that's not the pins' business) */
        syslog(LOG_ERR, "CFG pins: %m: the port's role is left as it is");
        while (!g_quit) sleep_ms(60000);
        return 1;
    }
    if (g_cfg0 < 0) {
        /* hw2 (stock V1.4-V1.6): PD5 is the Back key; the TCS1421 has only
         * CFG1 there, so the port is a sink. Keep watching the card. */
        g_sink_only = 1;
        say("%s", "no TCS1421 CFG0 (hw2): sink only");
    }
    find_vbus_regulator();
    if (!g_vbus_state[0]) say("%s", "no usb-vbus regulator: host detection off");
    if (g_sink_only) {
        while (!g_quit) sleep_ms(60000);
        return 0;
    }

    int drp = 0, no_vbus_ms = 0, host_ms = 0;
    int wait_ms = NO_VBUS_MS;        /* how long without VBUS before DRP */
    int pc_seen = 0;                 /* in DRP, someone else supplied VBUS */
    int retry_ms = RETRY_MS;         /* DRP again after a device that never showed up */
    say("%s", "sink only");
    long last = (long)clock_ms();
    int tick = IDLE_MS;
    while (!g_quit) {
        sleep_ms(tick);
        if (g_quit) break;
        long t = (long)clock_ms();
        int dt = (int)(t - last);      /* (timers count what really went by) */
        last = t;
        tick = IDLE_MS;
        if (!drp) {
            if (other_source()) {        /* a computer or charger supplies VBUS */
                if (no_vbus_ms || wait_ms != AFTER_PC_MS) say("%s", "VBUS from the other side");
                no_vbus_ms = 0;
                wait_ms = AFTER_PC_MS;
                retry_ms = RETRY_MS;
                continue;
            }
            no_vbus_ms += dt;
            if (no_vbus_ms >= wait_ms) { set_drp(1); drp = 1; host_ms = 0; wait_ms = NO_VBUS_MS; }
            continue;
        }
        if (!we_source()) {
            host_ms = 0;
            if (other_source()) { if (!pc_seen) say("%s", "VBUS from the other side"); pc_seen = 1; }
            else if (pc_seen) {          /* that computer or charger is gone: sink, as after one */
                set_drp(0);
                drp = 0;
                no_vbus_ms = 0;
                wait_ms = AFTER_PC_MS;
                pc_seen = 0;
            }
            continue;
        }
        host_ms += dt;
        int bus = bus_contents();
        if (bus == 2) {                                      /* a DAC: stay the host */
            audio_driver_load();
            host_ms = 0;
            retry_ms = RETRY_MS;
            continue;
        }
        tick = TICK_MS;
        if (bus == 3 || (bus == 1 && host_ms >= NOT_AUDIO_MS)) { /* a computer, most likely */
            say("%s", "host, but no audio interface on the port: a computer?");
            set_drp(0);
            drp = 0;
            no_vbus_ms = 0;
            wait_ms = HANDOVER_MS;
            retry_ms = RETRY_MS;
        } else if (bus == 0 && host_ms >= NO_DEVICE_MS) {        /* powered, but nothing answers */
            char in[16];
            snprintf(in, sizeof in, "%d s", retry_ms / 1000);
            say("host, but no device on the port: VBUS off, dual role again in %s", in);
            set_drp(0);
            drp = 0;
            no_vbus_ms = 0;
            wait_ms = retry_ms;
            retry_ms = retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : retry_ms * 2;
        }
    }
    /* Leave the port as a sink: safe with anything plugged in. */
    set_drp(0);
    return 0;
}
