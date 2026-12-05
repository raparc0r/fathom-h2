/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "input.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <unistd.h>

#include "ui/ui.h"
#include "core/lat.h"
#include <sys/time.h>

#define LONG_PRESS_MS 600
#define POWER_OFF_MS 2000         /* hold Power this long to power off */
#define REPEAT_DELAY_MS 400       /* volume keys: first repeat */
#define REPEAT_MS 120             /* then every 120 ms */
#define SEEK_HOLD_MS 500          /* Prev/Next held this long: seek instead of skip */
#define SEEK_MS 200               /* then a seek step every 200 ms */
#define VOL_HOLD_MAX_MS 20000     /* a volume key held this long stops repeating (all the way up is ~15 s) */
#define QUEUE 16

static int fds[INPUT_MAX_FDS], nfds;
static char fd_path[INPUT_MAX_FDS][24];   /* /dev/input/eventN */
static int fd_remote[INPUT_MAX_FDS];      /* headphones' buttons (AVRCP), not the player's keys */
static int fd_dropped[INPUT_MAX_FDS];     /* events lost (SYN_DROPPED): passed over until the next report */
static int watch_fd = -1;                 /* inotify on /dev/input: devices that come later */
static input_event_t queue[QUEUE];
static int q_head, q_tail;
static int back_down;            /* Back held: long-press pending */
static uint32_t back_since;
static int back_long_fired;
static int power_down, power_off_fired;
static int screen_on = 1;        /* as the caller last said (input_set_screen) */
static int power_woke;           /* Power went down with the screen off: said on the press, not the release */
static int power_screen;         /* the screen as Power went down */
static int menu_down, menu_long_fired, menu_chord;   /* Menu held; quick settings sent; wheel turned */
static uint32_t menu_since;
static int track_key;             /* Prev/Next held: UI_KEY_PREV or UI_KEY_NEXT, -1 if none */
static int track_seeking;         /* held past SEEK_HOLD_MS */
static uint32_t track_since, track_next;
static uint32_t power_since;
static int vol_held;              /* +1, -1 or 0 */
static uint32_t vol_next;         /* next repeat time */
static uint32_t vol_since;        /* held since */

/* The devices' state, asked (EVIOCGKEY, EVIOCGSW). (tests: their own) */
static int ev_ioctl_sys(int fd, unsigned long req, void *arg) { return ioctl(fd, req, arg); }
static int (*ev_ioctl)(int fd, unsigned long req, void *arg) = ev_ioctl_sys;

static int jack_hp, jack_lo;
/* A jack change that found the queue full (a fast turn of the wheel fills it)
 * waits here, and goes in ahead of anything newer, with the latest state:
 * never dropped (headphones out pause playback). An unplug is always told,
 * even if they're back in since. */
static int jack_late, jack_late_out;
static int putting_remote;                /* a volume step from the headphones' buttons going in (push_remote_volume) */

static int put(input_kind_t kind, int key, int hp, int lo)
{
    int next = (q_tail + 1) % QUEUE;
    if (next == q_head) return -1;
    queue[q_tail] = (input_event_t){kind, key, hp, lo, kind == IN_VOLUME && putting_remote};
    q_tail = next;
    return 0;
}

int input_dark_locked(const input_event_t *ev, unsigned on)
{
    if (ev->kind == IN_VOLUME) return !ev->remote && !(on & UI_DARK_VOLUME);
    if (ev->kind != IN_UI) return 0;
    switch (ev->ui_key) {
    case UI_KEY_OK: case UI_KEY_PLAY: return !(on & UI_DARK_PLAY);
    case UI_KEY_PREV: case UI_KEY_NEXT: case UI_KEY_SEEK_BACK: case UI_KEY_SEEK_FWD: return !(on & UI_DARK_TRACK);
    default: return 0;                        /* (the wheel, Menu, Back: nothing with the screen off anyway) */
    }
}

/* The jack change that waits, if there's room for it now. */
static int put_late_jacks(void)
{
    if (!jack_late) return 0;
    if (jack_late_out && jack_hp) {           /* out and back in: the out first */
        if (put(IN_JACKS, 0, 0, jack_lo)) return -1;
        jack_late_out = 0;
    }
    if (put(IN_JACKS, 0, jack_hp, jack_lo)) return -1;
    jack_late = jack_late_out = 0;
    return 0;
}

/* A step of the wheel (it alone sends these) */
static int is_step(input_kind_t kind, int key)
{
    return kind == IN_UI && (key == UI_KEY_UP || key == UI_KEY_DOWN || key == UI_KEY_DIMMER || key == UI_KEY_BRIGHTER);
}

/* The newest step of the wheel still waiting, taken out; -1 if there's none */
static int drop_newest_step(void)
{
    if (q_head == q_tail) return -1;
    for (int i = (q_tail + QUEUE - 1) % QUEUE; ; i = (i + QUEUE - 1) % QUEUE) {
        if (is_step(queue[i].kind, queue[i].ui_key)) {
            for (int j = i; (j + 1) % QUEUE != q_tail; j = (j + 1) % QUEUE) queue[j] = queue[(j + 1) % QUEUE];
            q_tail = (q_tail + QUEUE - 1) % QUEUE;
            return 0;
        }
        if (i == q_head) return -1;
    }
}

/* A key finds the queue full of the wheel's steps (a fast spin keeps it full
 * while each step is drawn): the newest steps make room for it and for a
 * jack change waiting, one step fewer in the spin, never seen. A key was
 * dropped there: Back pressed as a fast spin ended did nothing. A step that
 * finds it full is dropped, as before. */
static void push(input_kind_t kind, int key)
{
    if (!is_step(kind, key)) {
        int need = 1 + (jack_late ? 1 + (jack_late_out && jack_hp) : 0);
        while ((q_tail - q_head + QUEUE) % QUEUE > QUEUE - 1 - need && !drop_newest_step()) {}
    }
    if (put_late_jacks()) return;             /* full: a key (or the wheel) is dropped */
    put(kind, key, jack_hp, jack_lo);
}

static void push_jacks(int out)
{
    if (!jack_late && !put(IN_JACKS, 0, jack_hp, jack_lo)) return;
    jack_late = 1;
    jack_late_out |= out;
}

/* Read the switch state of every device (gpio-keys carries the jack detects). */
static void read_switches(void)
{
    for (int i = 0; i < nfds; i++) {
        unsigned long sw[(SW_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = {0};
        if (ev_ioctl(fds[i], EVIOCGSW(sizeof sw), sw) < 0) continue;
        const int bpl = 8 * sizeof(long);
        jack_hp |= !!(sw[SW_HEADPHONE_INSERT / bpl] & (1ul << (SW_HEADPHONE_INSERT % bpl)));
        jack_lo |= !!(sw[SW_LINEOUT_INSERT / bpl] & (1ul << (SW_LINEOUT_INSERT % bpl)));
    }
}

void input_jacks(int *hp, int *lo)
{
    *hp = jack_hp;
    *lo = jack_lo;
}

void input_set_screen(int on) { screen_on = on; }

/* Opens /dev/input/<node> unless it's open already. BlueZ makes one device per
 * pair of headphones, "<name> (AVRCP)", for the buttons on them. */
static void add_device(const char *node)
{
    if (strncmp(node, "event", 5) || nfds >= INPUT_MAX_FDS) return;
    char path[24], name[64] = "";
    snprintf(path, sizeof path, "/dev/input/%.10s", node);
    for (int i = 0; i < nfds; i++)
        if (!strcmp(fd_path[i], path)) return;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    ioctl(fd, EVIOCGNAME(sizeof name), name);
    size_t len = strlen(name);
    int remote = len > 8 && !strcmp(name + len - 8, " (AVRCP)");
    fprintf(stderr, "input: %s (%s)%s\n", path, name, remote ? ": headphone buttons" : "");
    snprintf(fd_path[nfds], sizeof fd_path[nfds], "%s", path);
    fd_remote[nfds] = remote;
    fd_dropped[nfds] = 0;
    fds[nfds++] = fd;
}

static void drop_device(int i)
{
    fprintf(stderr, "input: %s gone\n", fd_path[i]);
    close(fds[i]);
    nfds--;
    fds[i] = fds[nfds];
    fd_remote[i] = fd_remote[nfds];
    fd_dropped[i] = fd_dropped[nfds];
    memcpy(fd_path[i], fd_path[nfds], sizeof fd_path[i]);
}

static void watch_devices(void)
{
    char buf[1024] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n;
    while ((n = read(watch_fd, buf, sizeof buf)) > 0)
        for (char *p = buf; p < buf + n; p += sizeof(struct inotify_event) + ((struct inotify_event *)p)->len) {
            const struct inotify_event *e = (const struct inotify_event *)p;
            if (e->len && (e->mask & (IN_CREATE | IN_ATTRIB))) add_device(e->name);
        }
}

int input_open(void)
{
    track_key = -1;
    watch_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watch_fd >= 0 && inotify_add_watch(watch_fd, "/dev/input", IN_CREATE | IN_ATTRIB) < 0) {
        close(watch_fd);
        watch_fd = -1;
    }
    DIR *d = opendir("/dev/input");
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) add_device(e->d_name);
    closedir(d);
    read_switches();
    return nfds;
}

int input_pollfds(struct pollfd *p, int max)
{
    int n = 0;
    for (int i = 0; i < nfds && n < max; i++) p[n++] = (struct pollfd){.fd = fds[i], .events = POLLIN};
    if (watch_fd >= 0 && n < max) p[n++] = (struct pollfd){.fd = watch_fd, .events = POLLIN};
    return n;
}

static void on_key(int code, int value, uint32_t now)
{
    if (value == 2) return;   /* autorepeat */
    int press = value == 1;
    switch (code) {
    case KEY_PLAYPAUSE: if (press) push(IN_UI, UI_KEY_OK); break;
    case KEY_MENU:      /* short: context menu; held: quick settings; held + wheel: brightness */
        if (press) { menu_down = 1; menu_since = now; menu_long_fired = 0; menu_chord = 0; }
        else if (menu_down) {
            menu_down = 0;
            if (!menu_long_fired && !menu_chord) push(IN_UI, UI_KEY_MENU);
        }
        break;
    case KEY_NEXTSONG:
    case KEY_PREVIOUSSONG: {   /* short: skip (on release); held: seek */
        int k = code == KEY_NEXTSONG ? UI_KEY_NEXT : UI_KEY_PREV;
        if (press) { track_key = k; track_since = now; track_seeking = 0; }
        else if (track_key == k) {
            if (!track_seeking) push(IN_UI, k);
            track_key = -1;
        }
        break;
    }
    case KEY_POWER:
        /* Short press: screen on/off; held 2 s: power off. Off is said on
         * the release, so that holding it for power-off doesn't blank the
         * screen first. On is said on the press: nothing to wait for with
         * the screen dark, and the release came 80 to 200 ms later, all of it
         * added to every wake. That press's release then says nothing. Nor
         * does a release that finds the screen gone off by itself since the
         * press (its timeout): "switch the screen" then turned it back on. */
        if (press) {
            power_down = 1; power_since = now; power_off_fired = 0;
            power_woke = !screen_on;
            power_screen = screen_on;
            if (power_woke) push(IN_POWER, 0);
        } else if (power_down) {
            power_down = 0;
            if (!power_off_fired && !power_woke && screen_on == power_screen) push(IN_POWER, 0);
            power_woke = 0;
        }
        break;
    case KEY_BACK:
        if (press) { back_down = 1; back_since = now; back_long_fired = 0; }
        else if (back_down) {
            back_down = 0;
            if (!back_long_fired) push(IN_UI, UI_KEY_BACK);
        }
        break;
    case KEY_VOLUMEUP:
    case KEY_VOLUMEDOWN: {
        int d = code == KEY_VOLUMEUP ? 1 : -1;
        if (press) { push(IN_VOLUME, d); vol_held = d; vol_next = now + REPEAT_DELAY_MS; vol_since = now; }
        else if (vol_held == d) vol_held = 0;
        break;
    }
    default: break;
    }
}

/* A volume step from the headphones' buttons, marked as theirs: the keys that
 * work with the screen off (input_dark_locked) are the player's own. */
static void push_remote_volume(int d)
{
    putting_remote = 1;
    push(IN_VOLUME, d);
    putting_remote = 0;
}

/* The headphones' buttons (AVRCP), on the press: from BlueZ's uinput device
 * (KEY_PLAYCD toggles: headphones that can't see the player's state send only
 * Play) or from fathom-avrcp, which tells them the state (KEY_PLAY only plays).
 * Pause and Stop only pause. */
static void on_remote_key(int code, int value)
{
    if (value != 1) return;
    switch (code) {
    case KEY_PLAYCD: case KEY_PLAYPAUSE: push(IN_MEDIA, IN_MEDIA_TOGGLE); break;
    case KEY_PLAY: push(IN_MEDIA, IN_MEDIA_PLAY); break;   /* fathom-avrcp: BlueZ's Play */
    case KEY_PAUSECD: case KEY_PAUSE: case KEY_STOPCD: push(IN_MEDIA, IN_MEDIA_PAUSE); break;
    case KEY_NEXTSONG: push(IN_MEDIA, IN_MEDIA_NEXT); break;
    case KEY_PREVIOUSSONG: push(IN_MEDIA, IN_MEDIA_PREV); break;
    case KEY_VOLUMEUP: push_remote_volume(1); break;
    case KEY_VOLUMEDOWN: push_remote_volume(-1); break;
    default: break;
    }
}

/* Events were lost (SYN_DROPPED: a device's buffer overflowed while the main
 * thread was held up): the state asked of the devices instead. A key whose
 * release was among them stays "held" otherwise: a volume key kept stepping
 * every 120 ms until it was pressed again. Keys not down now are let go of
 * (with nothing said for them: their press may be long gone); a jack change
 * lost with them is told. */
static void resync(void)
{
    enum { WORDS = (KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long)) };
    const int bpl = 8 * sizeof(long);
    unsigned long down[WORDS] = {0};
    int asked = 0, hp = 0, lo = 0, sw_asked = 0;
    for (int i = 0; i < nfds; i++) {           /* (the keys may be on more than one device) */
        if (fd_remote[i]) continue;
        unsigned long k[WORDS], sw[(SW_MAX + 8 * sizeof(long)) / (8 * sizeof(long))];
        if (ev_ioctl(fds[i], EVIOCGKEY(sizeof k), k) >= 0) {
            asked = 1;
            for (int w = 0; w < WORDS; w++) down[w] |= k[w];
        }
        if (ev_ioctl(fds[i], EVIOCGSW(sizeof sw), sw) >= 0) {
            sw_asked = 1;
            hp |= !!(sw[SW_HEADPHONE_INSERT / bpl] & (1ul << (SW_HEADPHONE_INSERT % bpl)));
            lo |= !!(sw[SW_LINEOUT_INSERT / bpl] & (1ul << (SW_LINEOUT_INSERT % bpl)));
        }
    }
#define IS_DOWN(code) (!!(down[(code) / bpl] & (1ul << ((code) % bpl))))
    if (asked) {
        if (vol_held && !IS_DOWN(vol_held > 0 ? KEY_VOLUMEUP : KEY_VOLUMEDOWN)) vol_held = 0;
        if (track_key >= 0 && !IS_DOWN(track_key == UI_KEY_NEXT ? KEY_NEXTSONG : KEY_PREVIOUSSONG)) track_key = -1;
        if (back_down && !IS_DOWN(KEY_BACK)) back_down = 0;
        if (menu_down && !IS_DOWN(KEY_MENU)) menu_down = 0;
        if (power_down && !IS_DOWN(KEY_POWER)) power_down = power_woke = 0;
    }
#undef IS_DOWN
    fprintf(stderr, "input: events lost: the keys' state read again\n");
    if (sw_asked && (hp != jack_hp || lo != jack_lo)) {
        int out = jack_hp && !hp;
        jack_hp = hp;
        jack_lo = lo;
        push_jacks(out);
    }
}

int input_next(input_event_t *ev, uint32_t now)
{
    struct input_event ie;
    for (int i = 0; i < nfds; i++) {
        ssize_t r;
        while ((r = read(fds[i], &ie, sizeof ie)) == (ssize_t)sizeof ie) {
            if (ie.type == EV_SYN && ie.code == SYN_DROPPED) { fd_dropped[i] = 1; continue; }
            if (fd_dropped[i]) {             /* (up to the next report: part of what was lost) */
                if (ie.type == EV_SYN && ie.code == SYN_REPORT) {
                    fd_dropped[i] = 0;
                    if (!fd_remote[i]) resync();
                }
                continue;
            }
            if (fd_remote[i]) {
                if (ie.type == EV_KEY) on_remote_key(ie.code, ie.value);
                continue;
            }
#ifdef input_event_sec
            if (ie.type == EV_KEY && lat_on()) {
                struct timeval tv;
                gettimeofday(&tv, NULL);
                LAT("input: key %d %d, %ld ms after the kernel had it", ie.code, ie.value,
                    (long)((tv.tv_sec - ie.input_event_sec) * 1000 + (tv.tv_usec - ie.input_event_usec) / 1000));
            }
#endif
            if (ie.type == EV_KEY) on_key(ie.code, ie.value, now);
            else if (ie.type == EV_SW && (ie.code == SW_HEADPHONE_INSERT || ie.code == SW_LINEOUT_INSERT)) {
                if (ie.code == SW_HEADPHONE_INSERT) jack_hp = !!ie.value;
                else jack_lo = !!ie.value;
                push_jacks(ie.code == SW_HEADPHONE_INSERT && !ie.value);
            }
            else if (ie.type == EV_REL && ie.value) {
                /* clockwise = down the list; with Menu held: brighter */
                if (menu_down) menu_chord = 1;
                int up = menu_down ? UI_KEY_DIMMER : UI_KEY_UP, down = menu_down ? UI_KEY_BRIGHTER : UI_KEY_DOWN;
                for (int n = ie.value > 0 ? ie.value : -ie.value; n > 0; n--)
                    push(IN_UI, ie.value > 0 ? down : up);
            }
        }
        if (r < 0 && errno == ENODEV) drop_device(i--);   /* headphones gone */
    }
    if (watch_fd >= 0) watch_devices();   /* after: a node may come back under the same name */
    if (vol_held && now - vol_since >= VOL_HOLD_MAX_MS) vol_held = 0;   /* (its release lost some other way) */
    if (vol_held && (int32_t)(now - vol_next) >= 0) {
        push(IN_VOLUME, vol_held);
        vol_next = now + REPEAT_MS;
    }
    if (power_down && !power_off_fired && now - power_since >= POWER_OFF_MS) {
        power_off_fired = 1;
        push(IN_POWER_OFF, 0);
    }
    if (track_key >= 0) {
        if (!track_seeking && now - track_since >= SEEK_HOLD_MS) { track_seeking = 1; track_next = now; }
        if (track_seeking && (int32_t)(now - track_next) >= 0) {
            push(IN_UI, track_key == UI_KEY_NEXT ? UI_KEY_SEEK_FWD : UI_KEY_SEEK_BACK);
            track_next = now + SEEK_MS;
        }
    }
    if (menu_down && !menu_long_fired && !menu_chord && now - menu_since >= LONG_PRESS_MS) {
        menu_long_fired = 1;
        push(IN_UI, UI_KEY_MENU_LONG);
    }
    if (back_down && !back_long_fired && now - back_since >= LONG_PRESS_MS) {
        back_long_fired = 1;
        push(IN_UI, UI_KEY_BACK_LONG);
    }
    put_late_jacks();                         /* (room since the last call) */
    if (q_head == q_tail) return 0;
    *ev = queue[q_head];
    q_head = (q_head + 1) % QUEUE;
    return 1;
}

int input_pending(void) { return q_head != q_tail; }

int input_timeout(uint32_t now)
{
    int t = -1;
    if (back_down && !back_long_fired) {
        uint32_t el = now - back_since;
        t = el >= LONG_PRESS_MS ? 0 : (int)(LONG_PRESS_MS - el);
    }
    if (track_key >= 0) {
        int v = !track_seeking ? (now - track_since >= SEEK_HOLD_MS ? 0 : (int)(SEEK_HOLD_MS - (now - track_since)))
                               : ((int32_t)(track_next - now) <= 0 ? 0 : (int)(track_next - now));
        if (t < 0 || v < t) t = v;
    }
    if (menu_down && !menu_long_fired && !menu_chord) {
        uint32_t el = now - menu_since;
        int v = el >= LONG_PRESS_MS ? 0 : (int)(LONG_PRESS_MS - el);
        if (t < 0 || v < t) t = v;
    }
    if (vol_held) {
        int v = (int32_t)(vol_next - now) <= 0 ? 0 : (int)(vol_next - now);
        if (t < 0 || v < t) t = v;
    }
    if (power_down && !power_off_fired) {
        uint32_t el = now - power_since;
        int v = el >= POWER_OFF_MS ? 0 : (int)(POWER_OFF_MS - el);
        if (t < 0 || v < t) t = v;
    }
    return t;
}
