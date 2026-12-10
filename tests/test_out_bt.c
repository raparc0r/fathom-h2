/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The Bluetooth output's own logic (app/audio/out_bt.c, compiled in here),
 * without bluez-alsa: a stream is a pipe for the audio and a socket for the
 * commands, answered by a thread that stands in for bluez-alsa (Drain takes
 * as long as the test says, as bluez-alsa's waits for its FIFO and then
 * 200 ms). Opening a real stream needs fathom-avrcp, which isn't here: that
 * open fails, as on an H2 whose headphones have gone.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#ifndef __linux__
/* (the Mac has none of these: what out_bt.c asks of them, near enough) */
static int pipe2_(int p[2], int flags)
{
    if (pipe(p)) return -1;
    if (flags & O_CLOEXEC) { fcntl(p[0], F_SETFD, FD_CLOEXEC); fcntl(p[1], F_SETFD, FD_CLOEXEC); }
    return 0;
}
#define pipe2 pipe2_
#define MSG_CMSG_CLOEXEC 0
#define SOCK_CLOEXEC 0
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#endif
#include "audio/out_bt.c"

#include <sys/stat.h>

#include "audio/engine.h"
#include "core/clock.h"
#include "test_flac.h"
#include "test_util.h"

#define WAIT(cond, ms) do { for (int w_ = 0; w_ < (ms) / 5 && !(cond); w_++) t_sleep_ms(5); } while (0)

/* ---- a stand-in for bluez-alsa: one stream ---- */

typedef struct {
    int fifo;                 /* the audio's read end */
    int ctrl;                 /* the commands' end */
    int drain_ms;             /* how long a Drain takes */
    pthread_t th;
    _Atomic int drains, drops;
} fake_t;

static void *fake_run(void *arg)
{
    fake_t *f = arg;
    char cmd[64];
    for (;;) {
        ssize_t n = read(f->ctrl, cmd, sizeof cmd - 1);
        if (n <= 0) break;                       /* the player closed the stream */
        cmd[n] = '\0';
        if (!strncmp(cmd, "Drain", 5)) {
            f->drains++;
            t_sleep_ms(f->drain_ms);
        } else if (!strncmp(cmd, "Drop", 4)) {
            char b[4096];
            f->drops++;
            while (read(f->fifo, b, sizeof b) > 0) {}
        }
        if (write(f->ctrl, "OK", 2) != 2) break;
    }
    return NULL;
}

/* A stream, as fathom-avrcp pcm-open would hand it over. */
static void fake_attach(out_bt_t *o, fake_t *f, int drain_ms)
{
    int p[2], sv[2];
    memset(f, 0, sizeof *f);
    CHECK(pipe(p) == 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    f->fifo = p[0];
    f->ctrl = sv[1];
    f->drain_ms = drain_ms;
    pthread_mutex_lock(&o->mu);
    o->fd = p[1];
    o->ctrl = sv[0];
    pthread_mutex_unlock(&o->mu);
    snprintf(o->codec, sizeof o->codec, "SBC");
    o->link_rate = 44100;
    pthread_create(&f->th, NULL, fake_run, f);
}

static void fake_done(fake_t *f)
{
    shutdown(f->ctrl, SHUT_RDWR);
    pthread_join(f->th, NULL);
    close(f->fifo);
    close(f->ctrl);
}

static const audio_format_t CD = {.rate = 44100, .channels = 2, .bits = 16};

/* ---- the H2's DAC and Bluetooth behind one output, as device/out_router.c ---- */

static audio_output_t A, B;
static int use_bt;
static audio_output_t *cur(void) { return use_bt ? &B : &A; }
static int r_open(void *c, const audio_format_t *f) { (void)c; return cur()->open(cur()->ctx, f); }
static long r_write(void *c, const int32_t *x, long n) { (void)c; return cur()->write(cur()->ctx, x, n); }
static long r_delay(void *c) { (void)c; return cur()->delay(cur()->ctx); }
static void r_drain(void *c) { (void)c; cur()->drain(cur()->ctx); }
static void r_flush(void *c) { (void)c; cur()->flush(cur()->ctx); }
static void r_pause(void *c, int on) { (void)c; cur()->pause(cur()->ctx, on); }
static void r_close(void *c) { (void)c; cur()->close(cur()->ctx); }
static void r_describe(void *c, char *o, int cap) { (void)c; cur()->describe(cur()->ctx, o, cap); }
static void to_bt(void *c, void *arg) { (void)c; (void)arg; use_bt = 1; }
static void to_h2(void *c, void *arg) { (void)c; (void)arg; use_bt = 0; }

static void ramp(FLAC__int32 *pcm, unsigned at, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        pcm[2 * i] = (FLAC__int32)((at + i) & 0x7fff);
        pcm[2 * i + 1] = 0;
    }
}

/* Paused on the headphones; they drop out (playback moves to the H2) and the
 * H2 is played; they come back while it plays. Their pause was the old
 * stream's: the output opens a stream for the music, and doesn't take every
 * write at once with nothing sent (the track raced to its end in seconds,
 * silent, and the ones after it). Here no stream can open (no fathom-avrcp):
 * the engine pauses as for headphones gone. */
static void test_pause_outlives_stream(const char *dir)
{
    char a[300];
    snprintf(a, sizeof a, "%s/long.flac", dir);
    CHECK(t_write_flac(a, &(t_flac_t){.frames = 44100 * 60, .fill = ramp}) == 0);
    out_clock_create(&A);
    CHECK(out_bt_create(&B, dir) == 0);
    out_bt_set_pcm(B.ctx, (void *)"/org/bluealsa/hci0/dev_00_11_22_33_44_55/a2dpsrc/sink");
    out_bt_t *o = B.ctx;

    /* first, the output alone: a pause, a close, an open */
    fake_t f;
    fake_attach(o, &f, 0);
    CHECK(B.open(o, &CD) == 0);
    B.pause(o, 1);                               /* the stream ends */
    fake_done(&f);
    B.close(o);
    int rc = B.open(o, &CD);
    CHECK(rc == -2);                             /* it tried to open a stream (none to be had here) */
    CHECKF(rc == -2 || !o->paused, "opened while still paused from the stream before");
    B.close(o);

    /* then through the engine, as main.c's bt_poll would switch it */
    audio_output_t R = {.open = r_open, .write = r_write, .delay = r_delay, .drain = r_drain, .flush = r_flush,
                        .pause = r_pause, .close = r_close, .describe = r_describe};
    engine_t *e = engine_new(&R);
    use_bt = 1;
    fake_attach(o, &f, 0);
    engine_play(e, a, 1);                        /* on the headphones */
    t_sleep_ms(100);
    engine_pause(e, 1);                          /* paused there: the stream ends */
    fake_done(&f);
    t_sleep_ms(200);
    engine_switch_output(e, to_h2, NULL);        /* they drop out, later */
    engine_pause(e, 0);                          /* played on the H2 */
    t_sleep_ms(500);
    eng_status_t st;
    engine_status(e, &st);
    uint32_t was = st.pos_ms;
    engine_switch_output(e, to_bt, NULL);        /* they come back */
    t_sleep_ms(1000);
    engine_status(e, &st);
    CHECKF(st.pos_ms < was + 1500 && !st.ended, "the track ran ahead with nothing sent: %u ms to %u ms in 1 s, ended %d",
           was, st.pos_ms, st.ended);
    CHECK(st.state == ENG_PAUSED && st.output_lost);   /* (no stream to be had: as headphones gone) */
    engine_free(e);
    use_bt = 0;
    unlink(a);
}

static void *drain_run(void *arg)
{
    audio_output_t *b = arg;
    b->drain(b->ctx);
    return NULL;
}

/* Paused, or stopped, while the end of the last track plays out (the Drain:
 * bluez-alsa answers once its FIFO is empty, and 200 ms later): the pause
 * or the stop is done at once, not after the Drain (the interface waited for
 * it, the engine's lock held), and the Drain gives up then too. */
static void test_pause_during_drain(const char *dir)
{
    audio_output_t b;
    CHECK(out_bt_create(&b, dir) == 0);
    out_bt_set_pcm(b.ctx, (void *)"/org/bluealsa/hci0/dev_00_11_22_33_44_55/a2dpsrc/sink");
    out_bt_t *o = b.ctx;
    for (int stop = 0; stop < 2; stop++) {
        fake_t f;
        fake_attach(o, &f, 1500);
        CHECK(b.open(o, &CD) == 0);
        pthread_t th;
        double t0 = clock_fsec();
        pthread_create(&th, NULL, drain_run, &b);
        WAIT(f.drains > 0, 1000);
        t_sleep_ms(50);
        double t1 = clock_fsec();
        if (stop) b.flush(o);                    /* engine_stop */
        else b.pause(o, 1);                      /* engine_pause */
        double took = clock_fsec() - t1;
        pthread_join(th, NULL);
        double drained = clock_fsec() - t0;
        CHECKF(took < 0.1, "a %s during the Drain took %.0f ms", stop ? "stop" : "pause", took * 1000);
        CHECKF(drained < 0.5, "the Drain went on %.0f ms after a %s", (drained - (t1 - t0)) * 1000, stop ? "stop" : "pause");
        CHECK(o->fd < 0 && o->ctrl < 0);         /* (the stream ended: what was queued went) */
        fake_done(&f);
        b.close(o);
    }
}

/* The link (its codec and rate) is asked of bluealsa-cli (a program started:
 * 0.3 to 0.4 s on the H2, the engine's lock held) for new headphones, not at
 * each track of another format after a pause (no stream open then). A stream
 * open for another format is kept (only the converter changes). */
static void test_link_asked_once(const char *dir)
{
    char bin[300], cli_path[340], calls[340];
    snprintf(bin, sizeof bin, "%s/usr", dir);
    mkdir(bin, 0755);
    snprintf(bin, sizeof bin, "%s/usr/bin", dir);
    mkdir(bin, 0755);
    snprintf(cli_path, sizeof cli_path, "%s/bluealsa-cli", bin);
    snprintf(calls, sizeof calls, "%s/calls", bin);
    FILE *f = fopen(cli_path, "w");
    CHECK(f != NULL);
    if (!f) return;
    fprintf(f, "#!/bin/sh\necho x >> \"%s\"\nprintf 'Selected codec: SBC:ffff\\nSampling: 44100 Hz\\n'\n", calls);
    fclose(f);
    chmod(cli_path, 0755);
    audio_output_t b;
    CHECK(out_bt_create(&b, dir) == 0);
    out_bt_set_pcm(b.ctx, (void *)"/org/bluealsa/hci0/dev_00_11_22_33_44_55/a2dpsrc/sink");
    out_bt_t *o = b.ctx;
    CHECK(b.open(o, &CD) == -2);                 /* asked; no stream to be had here */
    CHECK(!strcmp(o->codec, "SBC") && o->link_rate == 44100);
    fake_t fk;
    fake_attach(o, &fk, 0);
    CHECK(b.open(o, &CD) == 0);
    CHECK(b.open_keeps && b.open_keeps(o));
    b.pause(o, 1);                               /* paused: the stream ends */
    fake_done(&fk);
    struct stat before, after;
    CHECK(stat(calls, &before) == 0);
    const audio_format_t hi = {.rate = 96000, .channels = 2, .bits = 24};
    CHECK(b.open(o, &hi) == 0);                  /* the next track, another format (still paused) */
    CHECK(stat(calls, &after) == 0);
    CHECKF(after.st_size == before.st_size, "bluealsa-cli ran again for a track of another format after a pause");
    b.close(o);
    unlink(calls);
    unlink(cli_path);
    rmdir(bin);
    snprintf(bin, sizeof bin, "%s/usr", dir);
    rmdir(bin);
}

int main(void)
{
    char dir[200];
    t_mkdtemp(dir, sizeof dir, "fathom-test-out-bt");
    test_pause_outlives_stream(dir);
    test_pause_during_drain(dir);
    test_link_asked_once(dir);
    rmdir(dir);
    return t_result();
}
