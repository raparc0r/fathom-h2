/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * device/input.c on the host: its events come from a pipe instead of
 * /dev/input (tests/fake holds the Linux headers it needs). A headphone jack
 * change is never lost, however full the queue is. Power wakes the screen as
 * it goes down, and turns it off as it comes back up (unless the screen went
 * off by itself meanwhile).
 */
#include "../device/input.c"

#include <fcntl.h>

#include "test_util.h"

static int wfd;

static void send_ev(int type, int code, int value)
{
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = (uint16_t)type;
    e.code = (uint16_t)code;
    e.value = value;
    if (write(wfd, &e, sizeof e) != (ssize_t)sizeof e) t_fails++;
}

/* Everything input_next() gives now: the headphones' states it told, in order. */
static int drain(int *hp, int cap, int *wheel)
{
    input_event_t ev;
    int n = 0;
    *wheel = 0;
    while (input_next(&ev, 0)) {
        if (ev.kind == IN_JACKS && n < cap) hp[n++] = ev.hp;
        if (ev.kind == IN_UI) (*wheel)++;
    }
    return n;
}

/* What Power says at `now`: how many IN_POWER (switch the screen) and IN_POWER_OFF. */
static void power_at(uint32_t now, int *sw, int *off)
{
    input_event_t ev;
    *sw = *off = 0;
    while (input_next(&ev, now)) {
        if (ev.kind == IN_POWER) (*sw)++;
        if (ev.kind == IN_POWER_OFF) (*off)++;
    }
}

/* Power going down (1) or coming up (0) at `now`. */
static void power_key(int down, uint32_t now, int *sw, int *off)
{
    send_ev(EV_KEY, KEY_POWER, down);
    power_at(now, sw, off);
}

static void test_power(void)
{
    int sw, off;

    /* the screen on (as at the start): nothing on the press, off on the release */
    power_key(1, 1000, &sw, &off);
    CHECK(sw == 0 && off == 0);
    CHECK(input_timeout(1000) == POWER_OFF_MS);
    power_key(0, 1120, &sw, &off);
    CHECK(sw == 1 && off == 0);
    CHECK(input_timeout(1120) == -1);

    /* the screen off: on at once, on the press; its release says nothing more */
    input_set_screen(0);
    power_key(1, 5000, &sw, &off);
    CHECK(sw == 1 && off == 0);
    input_set_screen(1);                 /* (the caller woke the screen) */
    power_key(0, 5150, &sw, &off);
    CHECK(sw == 0 && off == 0);
    /* ...and the next press is an ordinary one: off on its release */
    power_key(1, 6000, &sw, &off);
    CHECK(sw == 0 && off == 0);
    power_key(0, 6100, &sw, &off);
    CHECK(sw == 1 && off == 0);

    /* the screen on, Power held 2 s: power-off, the screen never switched */
    power_key(1, 10000, &sw, &off);
    power_at(11999, &sw, &off);
    CHECK(sw == 0 && off == 0);
    power_at(12000, &sw, &off);
    CHECK(sw == 0 && off == 1);
    power_at(12500, &sw, &off);          /* (once) */
    CHECK(sw == 0 && off == 0);
    power_key(0, 13000, &sw, &off);
    CHECK(sw == 0 && off == 0);

    /* the screen off, Power held 2 s: on at the press, then power-off, nothing on the release */
    input_set_screen(0);
    power_key(1, 20000, &sw, &off);
    CHECK(sw == 1 && off == 0);
    input_set_screen(1);
    power_at(22000, &sw, &off);
    CHECK(sw == 0 && off == 1);
    power_key(0, 22300, &sw, &off);
    CHECK(sw == 0 && off == 0);

    /* the screen off, and the caller doesn't wake it (it had something else to
     * do with the key: charging mode): still only one event for the press */
    input_set_screen(0);
    power_key(1, 30000, &sw, &off);
    CHECK(sw == 1);
    power_key(0, 30100, &sw, &off);
    CHECK(sw == 0);
    power_key(1, 31000, &sw, &off);      /* still off: the next press says so again */
    CHECK(sw == 1);
    power_key(0, 31100, &sw, &off);
    CHECK(sw == 0);

    /* pressed with the screen on, which then goes off by itself (its timeout)
     * before the release: the release says nothing, the screen is off as the
     * press wanted it (it switched it, which turned the screen back on) */
    input_set_screen(1);
    power_key(1, 40000, &sw, &off);
    CHECK(sw == 0);
    input_set_screen(0);
    power_key(0, 40500, &sw, &off);
    CHECK(sw == 0 && off == 0);
    /* ...and the next press, the screen off, wakes it as ever */
    power_key(1, 41000, &sw, &off);
    CHECK(sw == 1 && off == 0);
    input_set_screen(1);
    power_key(0, 41100, &sw, &off);
    CHECK(sw == 0 && off == 0);
    /* the same, Power held on for its 2 s: power-off all the same */
    power_key(1, 45000, &sw, &off);
    CHECK(sw == 0);
    input_set_screen(0);
    power_at(47000, &sw, &off);
    CHECK(sw == 0 && off == 1);
    power_key(0, 47200, &sw, &off);
    CHECK(sw == 0 && off == 0);
    input_set_screen(1);

    /* a release with no press before it (the key was down as the player started): nothing */
    power_key(0, 50000, &sw, &off);
    CHECK(sw == 0 && off == 0);
}

/* The keys and switches the device says are down now (EVIOCGKEY, EVIOCGSW):
 * what the test sets in fake_keys and fake_hp. */
static int fake_keys[4], fake_nkeys, fake_hp;

static int fake_ioctl(int fd, unsigned long req, void *arg)
{
    (void)fd;
    unsigned long len = (req >> 16) & 0x3fff, *bits = arg;
    const int bpl = 8 * sizeof(long);
    memset(arg, 0, len);
    if ((req & 0xffff) == (EVIOCGKEY(0) & 0xffff)) {
        for (int i = 0; i < fake_nkeys; i++) bits[fake_keys[i] / bpl] |= 1ul << (fake_keys[i] % bpl);
        return 0;
    }
    if ((req & 0xffff) == (EVIOCGSW(0) & 0xffff)) {
        if (fake_hp) bits[SW_HEADPHONE_INSERT / bpl] |= 1ul << (SW_HEADPHONE_INSERT % bpl);
        return 0;
    }
    return -1;
}

/* How many volume steps input_next gives at `now` */
static int volume_at(uint32_t now)
{
    input_event_t ev;
    int n = 0;
    while (input_next(&ev, now))
        if (ev.kind == IN_VOLUME) n++;
    return n;
}

/* The kernel dropped events (SYN_DROPPED: the device's buffer overflowed while
 * the player was busy), the release of a held volume key among them: the
 * state is read again, and the volume stops stepping. What came after the
 * drop up to the next report is passed over; a jack change lost with them is
 * told. A held key whose release never comes stops repeating after 20 s. */
static void test_dropped(void)
{
    int hp[8], wheel;
    ev_ioctl = fake_ioctl;
    fake_hp = 1;
    jack_hp = 1;
    send_ev(EV_KEY, KEY_VOLUMEUP, 1);
    CHECK(volume_at(100000) == 1);
    CHECK(volume_at(100000 + REPEAT_DELAY_MS) == 1);   /* (repeating) */
    send_ev(EV_SYN, SYN_DROPPED, 0);
    send_ev(EV_REL, 0, 3);                              /* (half a report: passed over) */
    send_ev(EV_SYN, SYN_REPORT, 0);
    fake_nkeys = 0;                                     /* nothing down now; the headphones out */
    fake_hp = 0;
    input_event_t ev;
    int vol = 0, ui = 0, jacks = 0, out = 0;
    while (input_next(&ev, 100000 + REPEAT_DELAY_MS + REPEAT_MS)) {
        vol += ev.kind == IN_VOLUME;
        ui += ev.kind == IN_UI;
        if (ev.kind == IN_JACKS) { jacks++; out = !ev.hp; }
    }
    CHECK(vol == 0 && ui == 0 && jacks == 1 && out);
    CHECK(volume_at(105000) == 0);
    /* a key still down after a drop keeps its state: held, it repeats */
    send_ev(EV_KEY, KEY_VOLUMEDOWN, 1);
    CHECK(volume_at(110000) == 1);
    send_ev(EV_SYN, SYN_DROPPED, 0);
    send_ev(EV_SYN, SYN_REPORT, 0);
    fake_keys[0] = KEY_VOLUMEDOWN;
    fake_nkeys = 1;
    CHECK(volume_at(110000 + REPEAT_DELAY_MS) == 1);
    /* ...for 20 s at most, its release never seen */
    CHECK(volume_at(110000 + 19900) == 1);
    CHECK(volume_at(110000 + 20100) == 0 && volume_at(112000 + 30000) == 0);
    send_ev(EV_KEY, KEY_VOLUMEDOWN, 0);
    fake_nkeys = 0;
    /* events after the report are taken as ever */
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 1);
    send_ev(EV_SYN, SYN_REPORT, 0);
    CHECK(drain(hp, 8, &wheel) == 1 && hp[0] == 1);
    ev_ioctl = ev_ioctl_sys;
}

/* A key pressed while a fast spin keeps the queue full is never lost: the
 * newest wheel steps make room for it (and for a jack change waiting), and
 * it comes after the steps before it, in order. */
static void test_key_over_wheel(void)
{
    input_event_t ev;
    int steps = 0, back = 0, back_long = 0, jacks = 0, order_ok = 1;
    send_ev(EV_REL, 0, 40);                       /* (full: 15 steps, the rest dropped) */
    send_ev(EV_KEY, KEY_BACK, 1);
    send_ev(EV_KEY, KEY_BACK, 0);
    while (input_next(&ev, 200000)) {
        if (ev.kind == IN_UI && ev.ui_key == UI_KEY_DOWN) { steps++; if (back) order_ok = 0; }
        if (ev.kind == IN_UI && ev.ui_key == UI_KEY_BACK) back++;
    }
    CHECK(back == 1 && order_ok && steps == QUEUE - 2);

    /* full, the headphones out (waiting), then Back: the unplug, then Back */
    send_ev(EV_REL, 0, 40);
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 0);
    send_ev(EV_KEY, KEY_BACK, 1);
    send_ev(EV_KEY, KEY_BACK, 0);
    steps = back = 0;
    while (input_next(&ev, 200100)) {
        if (ev.kind == IN_UI && ev.ui_key == UI_KEY_DOWN) steps++;
        if (ev.kind == IN_JACKS) { jacks++; if (back || ev.hp) order_ok = 0; }
        if (ev.kind == IN_UI && ev.ui_key == UI_KEY_BACK) back++;
    }
    CHECK(back == 1 && jacks == 1 && order_ok && steps == QUEUE - 3);
    jack_hp = 1;

    /* a long press that comes due while it's full: told all the same, once */
    send_ev(EV_KEY, KEY_BACK, 1);
    CHECK(input_next(&ev, 300000) == 0);
    send_ev(EV_REL, 0, 40);
    steps = back = 0;
    while (input_next(&ev, 300000 + LONG_PRESS_MS)) {
        if (ev.kind == IN_UI && ev.ui_key == UI_KEY_DOWN) steps++;
        if (ev.kind == IN_UI && ev.ui_key == UI_KEY_BACK_LONG) back_long++;
        if (ev.kind == IN_UI && ev.ui_key == UI_KEY_BACK) back++;
    }
    send_ev(EV_KEY, KEY_BACK, 0);
    while (input_next(&ev, 301000)) back += ev.kind == IN_UI && ev.ui_key == UI_KEY_BACK;
    CHECK(back_long == 1 && back == 0 && steps == QUEUE - 2);   /* (its release says nothing more) */

    /* the wheel's steps alone never push each other out: the oldest stay */
    send_ev(EV_REL, 0, 40);
    steps = 0;
    while (input_next(&ev, 302000)) steps += ev.kind == IN_UI;
    CHECK(steps == QUEUE - 1);
}

/* Settings > Display > Keys with screen off: which events are the player's
 * keys turned off for the dark screen. Play (OK, and Play as the screen-off
 * path sends it), Prev and Next with their seeks, the volume keys: each by its
 * own bit. Power, the headphones' buttons (their volume too), the jacks and
 * the keys that do nothing with the screen off anyway: never. */
static void test_dark_keys(void)
{
    static const struct { input_kind_t kind; int key; unsigned bit; } K[] = {
        {IN_UI, UI_KEY_OK, UI_DARK_PLAY},         {IN_UI, UI_KEY_PLAY, UI_DARK_PLAY},
        {IN_UI, UI_KEY_PREV, UI_DARK_TRACK},      {IN_UI, UI_KEY_NEXT, UI_DARK_TRACK},
        {IN_UI, UI_KEY_SEEK_BACK, UI_DARK_TRACK}, {IN_UI, UI_KEY_SEEK_FWD, UI_DARK_TRACK},
        {IN_VOLUME, 1, UI_DARK_VOLUME},           {IN_VOLUME, -1, UI_DARK_VOLUME},
        {IN_UI, UI_KEY_UP, 0}, {IN_UI, UI_KEY_DOWN, 0}, {IN_UI, UI_KEY_MENU, 0}, {IN_UI, UI_KEY_MENU_LONG, 0},
        {IN_UI, UI_KEY_BACK, 0}, {IN_UI, UI_KEY_BACK_LONG, 0}, {IN_UI, UI_KEY_DIMMER, 0}, {IN_UI, UI_KEY_BRIGHTER, 0},
        {IN_POWER, 0, 0}, {IN_POWER_OFF, 0, 0}, {IN_JACKS, 0, 0},
        {IN_MEDIA, IN_MEDIA_TOGGLE, 0}, {IN_MEDIA, IN_MEDIA_NEXT, 0}, {IN_MEDIA, IN_MEDIA_PREV, 0},
    };
    for (size_t i = 0; i < sizeof K / sizeof K[0]; i++)
        for (unsigned on = 0; on <= UI_DARK_ALL; on++) {
            input_event_t ev = {K[i].kind, K[i].key, 0, 0, 0};
            int want = K[i].bit && !(on & K[i].bit);
            if (input_dark_locked(&ev, on) != want) {
                fprintf(stderr, "dark keys: event %d/%d with %u: %d\n", K[i].kind, K[i].key, on, !want);
                t_fails++;
            }
        }

    /* the headphones' volume buttons are theirs, the player's are not: the
     * remote's step is never locked, also when it takes a wheel step's place
     * in a full queue */
    int p[2];
    if (pipe(p)) { t_fails++; return; }
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    fds[1] = p[0];
    fd_remote[1] = 1;
    fd_dropped[1] = 0;
    nfds = 2;
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = EV_KEY;
    e.code = KEY_VOLUMEUP;
    e.value = 1;
    input_event_t ev;
    int remote = 0, own = 0, locked = 0;
    if (write(p[1], &e, sizeof e) != (ssize_t)sizeof e) t_fails++;
    send_ev(EV_KEY, KEY_VOLUMEDOWN, 1);
    send_ev(EV_KEY, KEY_VOLUMEDOWN, 0);
    while (input_next(&ev, 400000)) {
        if (ev.kind != IN_VOLUME) continue;
        if (ev.remote) remote += ev.ui_key == 1; else own += ev.ui_key == -1;
        locked += input_dark_locked(&ev, 0);
    }
    CHECK(remote == 1 && own == 1 && locked == 1);

    send_ev(EV_REL, 0, 40);                       /* (full of the wheel's steps) */
    if (write(p[1], &e, sizeof e) != (ssize_t)sizeof e) t_fails++;
    remote = locked = 0;
    while (input_next(&ev, 401000)) {
        if (ev.kind == IN_VOLUME) remote += ev.remote;
        locked += input_dark_locked(&ev, 0);
    }
    CHECK(remote == 1 && locked == 0);

    nfds = 1;
    close(p[0]);
    close(p[1]);
}

int main(void)
{
    int p[2];
    if (pipe(p)) { perror("pipe"); return 1; }
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    fds[0] = p[0];
    nfds = 1;
    wfd = p[1];
    track_key = -1;
    jack_hp = 1;

    /* a fast turn of the wheel fills the queue; the headphones come out in it */
    int hp[8], wheel;
    send_ev(EV_REL, 0, 40);
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 0);
    int n = drain(hp, 8, &wheel);
    CHECK(n == 1 && hp[0] == 0);
    CHECK(wheel >= QUEUE - 1);

    /* out and back in while it's full: the unplug is still told, then the plug */
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 1);
    send_ev(EV_REL, 0, 40);
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 0);
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 1);
    n = drain(hp, 8, &wheel);
    CHECK(n == 3 && hp[0] == 1 && hp[1] == 0 && hp[2] == 1);

    /* with room, each change as it came */
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 0);
    send_ev(EV_SW, SW_HEADPHONE_INSERT, 1);
    n = drain(hp, 8, &wheel);
    CHECK(n == 2 && hp[0] == 0 && hp[1] == 1);

    test_power();
    test_dropped();
    test_key_over_wheel();
    test_dark_keys();

    return t_result();
}
