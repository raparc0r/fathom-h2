/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Downloads (net/http.h) at the same time: the podcasts' worker and the
 * covers' each download in their own thread. Needs FFmpeg: the files come
 * from a small HTTP server of the test's own on 127.0.0.1 (FFmpeg's file:
 * ends a read with EIO under the read timeout http.c sets). */
#include <stdio.h>
#include <stdlib.h>

#include "core/clock.h"
#include "net/http.h"
#include "test_util.h"

/* ---- tries (http_get_retry, http_download_retry): fake single tries ---- */

static int t_failing, t_calls, t_abort_after;
static long t_last;                                  /* what a try returns once it stops failing */
static volatile int t_abort;

static long fake_get(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)url; (void)buf; (void)cap; (void)abort;
    t_calls++;
    if (t_abort_after && t_calls >= t_abort_after) t_abort = 1;
    return t_calls <= t_failing ? -1 : t_last;
}

static int64_t fake_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                             const volatile int *abort)
{
    (void)url; (void)path; (void)progress; (void)ctx; (void)abort;
    t_calls++;
    if (t_abort_after && t_calls >= t_abort_after) t_abort = 1;
    return t_calls <= t_failing ? -1 : t_last;
}

static void t_set(int failing, long last, int abort_after)
{
    t_failing = failing;
    t_last = last;
    t_calls = 0;
    t_abort = 0;
    t_abort_after = abort_after;
}

static void test_tries(void)
{
    char buf[16];
    http_test_tries(fake_get, fake_download, 1, 1);
    t_set(0, 5, 0);
    CHECKF(http_get_retry("u", buf, sizeof buf, &t_abort) == 5 && t_calls == 1, "first try: %d calls", t_calls);
    t_set(1, 5, 0);                                  /* a lookup that failed once */
    CHECKF(http_get_retry("u", buf, sizeof buf, &t_abort) == 5 && t_calls == 2, "second try: %d calls", t_calls);
    t_set(2, 5, 0);
    CHECKF(http_get_retry("u", buf, sizeof buf, NULL) == 5 && t_calls == 3, "third try: %d calls", t_calls);
    t_set(9, 5, 0);                                  /* no network: three tries, then -1 */
    CHECKF(http_get_retry("u", buf, sizeof buf, &t_abort) == -1 && t_calls == 3, "gave up after %d", t_calls);
    t_set(9, 5, 1);                                  /* cancelled during the first: no more */
    CHECKF(http_get_retry("u", buf, sizeof buf, &t_abort) == -1 && t_calls == 1, "after abort: %d calls", t_calls);
    t_set(0, -3, 0);                                 /* not there: the server answered */
    CHECKF(http_get_retry("u", buf, sizeof buf, &t_abort) == -3 && t_calls == 1, "-3 tried %d times", t_calls);
    t_set(0, -2, 0);                                 /* too long: the same next time */
    CHECKF(http_get_retry("u", buf, sizeof buf, &t_abort) == -2 && t_calls == 1, "-2 tried %d times", t_calls);
    t_set(2, 14831595, 0);                           /* the update's download */
    CHECKF(http_download_retry("u", "p", NULL, NULL, &t_abort) == 14831595 && t_calls == 3,
           "download: %d calls", t_calls);
    t_set(9, 7, 2);
    CHECKF(http_download_retry("u", "p", NULL, NULL, &t_abort) == -1 && t_calls == 2,
           "download cancelled: %d calls", t_calls);
    t_set(0, -3, 0);
    CHECKF(http_download_retry("u", "p", NULL, NULL, &t_abort) == -3 && t_calls == 1,
           "download -3 tried %d times", t_calls);
    t_set(0, HTTP_ERR_FULL, 0);                      /* the card nearly full: the same next time */
    CHECKF(http_download_retry("u", "p", NULL, NULL, &t_abort) == HTTP_ERR_FULL && t_calls == 1,
           "card full tried %d times", t_calls);
    t_set(0, HTTP_ERR_WRITE, 0);
    CHECKF(http_download_retry("u", "p", NULL, NULL, &t_abort) == HTTP_ERR_WRITE && t_calls == 1,
           "card not written tried %d times", t_calls);
    t_set(1, HTTP_ERR_FULL, 0);                      /* (after a try the network failed) */
    CHECKF(http_download_retry("u", "p", NULL, NULL, &t_abort) == HTTP_ERR_FULL && t_calls == 2,
           "card full after a failed try: %d calls", t_calls);
    t_set(0, HTTP_ERR_TOO_BIG, 0);                   /* over its cap: the same next time */
    CHECKF(http_download_retry_cap("u", "p", 100, NULL, NULL, &t_abort) == HTTP_ERR_TOO_BIG && t_calls == 1,
           "too big tried %d times", t_calls);
    t_set(1, 99, 0);
    CHECKF(http_download_retry_cap("u", "p", 100, NULL, NULL, &t_abort) == 99 && t_calls == 2, "capped: %d calls", t_calls);
    /* the cap: bytes come, or the length the server gives */
    CHECK(!http_over_cap(100, 100, 100) && http_over_cap(101, 0, 100) && http_over_cap(0, 101, 100));
    CHECK(!http_over_cap(1ULL << 40, 1LL << 40, 0) && !http_over_cap(50, -1, 100) && !http_over_cap(0, 0, 100));
    CHECKF(HTTP_ERR_TOO_BIG < 0 && HTTP_ERR_TOO_BIG != HTTP_ERR_FULL && HTTP_ERR_TOO_BIG != HTTP_ERR_WRITE &&
           HTTP_ERR_TOO_BIG != -1 && HTTP_ERR_TOO_BIG != -2 && HTTP_ERR_TOO_BIG != -3, "too big: its own code");
    CHECKF(HTTP_ERR_FULL < 0 && HTTP_ERR_WRITE < 0 && HTTP_ERR_FULL != -1 && HTTP_ERR_WRITE != -1 &&
           HTTP_ERR_FULL != -3 && HTTP_ERR_WRITE != -3 && HTTP_ERR_FULL != HTTP_ERR_WRITE, "their own codes");
    http_test_tries(NULL, NULL, 2000, 5000);

    /* what a body read comes to (http_get): an answer cut short isn't a whole one */
    CHECKF(http_get_result(5000, 5000, 0, 0, 0) == 5000, "whole");
    CHECKF(http_get_result(5000, 0, 0, 0, 0) == 5000 && http_get_result(5000, -38, 0, 0, 0) == 5000, "no length given");
    CHECKF(http_get_result(1460, 5000, 0, 1, 0) == -1, "cut short after its first bytes");
    CHECKF(http_get_result(1460, 5000, 0, 0, 0) == -1, "cut short, the server just hanging up");
    CHECKF(http_get_result(5000, 5000, 0, 1, 0) == 5000, "all of it, then an error (an untidy hang-up)");
    CHECKF(http_get_result(0, 5000, 0, 1, 0) == -1 && http_get_result(0, 0, 0, 1, 0) == -1, "nothing");
    CHECKF(http_get_result(0, 0, 0, 0, 0) == 0, "an empty answer");
    CHECKF(http_get_result(4095, 9000, 1, 0, 0) == -2 && http_get_result(4095, 0, 1, 0, 0) == -2, "longer than the buffer");
    CHECKF(http_get_result(5000, 5000, 0, 0, 1) == -1, "cancelled");
    CHECKF(http_get_result(1460, 0, 0, 1, 0) == 1460, "no length and an error after some: as before");

    /* A download's least speed (http_too_slow): given up once it has averaged
     * under 2 KB/s over a minute. A download here reports its progress once a
     * second, at a speed of its own. */
    {
        http_slow_t w = {0, 0};
        uint64_t done = 0;
        int64_t t = 0;
        int gave = 0;
        while (!gave && t < 1500 * 1000) {           /* 1 KB/s: a feed's server that held the worker 25 minutes */
            t += 1000;
            done += 1024;
            gave = http_too_slow(&w, done, t);
        }
        CHECKF(gave && t == HTTP_SLOW_MS, "1 KB/s: given up after a minute (%d, %lld s)", gave, (long long)t / 1000);
        w = (http_slow_t){0, 0};
        for (t = 1000, done = 0, gave = 0; t <= 3600 * 1000; t += 1000) gave |= http_too_slow(&w, done += 3 * 1024, t);
        CHECKF(!gave, "3 KB/s for an hour: carried on");
        w = (http_slow_t){0, 0};
        for (t = 1000, done = 0, gave = 0; t <= 3600 * 1000; t += 1000) gave |= http_too_slow(&w, done += HTTP_SLOW_BPS, t);
        CHECKF(!gave, "2 KB/s exactly: carried on");
        /* fast for a minute and a half, then nothing more: not given up while
         * it comes, and within two minutes of its stopping */
        w = (http_slow_t){0, 0};
        int64_t gave_at = 0;
        for (t = 1000, done = 0; t <= 600 * 1000 && !gave_at; t += 1000) {
            if (t <= 90 * 1000) done += 1024 * 1024;
            if (http_too_slow(&w, done, t)) gave_at = t;
        }
        CHECKF(gave_at > 90 * 1000 && gave_at <= (90 + 120) * 1000, "stalled after 90 s: given up at %lld s", (long long)gave_at / 1000);
        /* it comes in pieces of 32 KB, one every 20 s (1.6 KB/s) */
        w = (http_slow_t){5000, 0};
        for (t = 25000, done = 0, gave_at = 0; t <= 600 * 1000 && !gave_at; t += 20000)
            if (http_too_slow(&w, done += 32768, t)) gave_at = t;
        CHECKF(gave_at == 65000, "32 KB every 20 s: given up a minute after its start (%lld s)", (long long)gave_at / 1000);
        CHECKF(HTTP_GET_MS == 60000, "an answer's whole time: a minute");
    }
}

/* ---- fetches meant to stay public (http_get_public, http_download_public):
 * where their redirects ended, after an https address ---- */
static void test_downgraded(void)
{
    /* sent on from https to plain http: refused */
    /* a failed request's host for the log: no login, port, path or key */
    {
        char h[32];
        http_host("https://Feeds.Example.org:8443/show.xml?key=abc", h, sizeof h);
        CHECK(!strcmp(h, "feeds.example.org"));
        http_host("https://me:secret@example.org/a@b", h, sizeof h);
        CHECK(!strcmp(h, "example.org"));
        http_host("http://[::1]:8080/x", h, sizeof h);
        CHECK(!strcmp(h, "[::1]"));
        http_host("example.org/x", h, sizeof h);
        CHECK(!strcmp(h, "example.org"));
        http_host("http://example.org?x=1", h, sizeof h);
        CHECK(!strcmp(h, "example.org"));
        http_host("https://a-host-with-a-name-longer-than-the-buffer.example.org/", h, 8);
        CHECK(!strcmp(h, "a-host-"));
        http_host(NULL, h, sizeof h);
        CHECK(!h[0]);
        http_host("https:///x", h, sizeof h);
        CHECK(!h[0]);
    }
    CHECK(http_downgraded("https://coverartarchive.org/release/x/front", "http://ia800.us.archive.org/x.jpg"));
    CHECK(http_downgraded("HTTPS://example.com/a.png", "HTTP://example.com/a.png"));
    CHECK(http_downgraded("https://radio.example/favicon.ico", "http://192.168.1.20/favicon.ico"));
    CHECK(http_downgraded("https://example.com/a", "ftp://example.com/a"));   /* (anything not https) */
    /* https to https, a home-network one included: as before */
    CHECK(!http_downgraded("https://coverartarchive.org/release/x/front", "https://ia800.us.archive.org/x.jpg"));
    CHECK(!http_downgraded("https://example.com/a.png", "HTTPS://cdn.example.com/a.png"));
    CHECK(!http_downgraded("https://example.com/a.png", "https://192.168.1.20/a.png"));
    /* asked over plain http to begin with: wherever it goes */
    CHECK(!http_downgraded("http://example.com/a.png", "http://other.example/a.png"));
    CHECK(!http_downgraded("http://example.com/a.png", "https://example.com/a.png"));
    CHECK(!http_downgraded("http://192.168.1.20/icon.png", "http://192.168.1.21/icon.png"));
    /* where it ended not known: nothing to refuse */
    CHECK(!http_downgraded("https://example.com/a.png", NULL));
    CHECK(!http_downgraded("https://example.com/a.png", ""));
    CHECK(!http_downgraded(NULL, "http://example.com/a.png"));
    /* not a prefix that only looks like it */
    CHECK(http_downgraded("https://example.com/a", "http://https.example.com/a"));
    CHECK(!http_downgraded("httpsx://example.com/a", "http://example.com/a"));
}

#ifndef FATHOM_HAVE_FFMPEG
int main(void)
{
    test_downgraded();
    test_tries();
    printf("http: downloads skipped (no FFmpeg in this build)\n");
    return t_result();
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define SIZE (3 * 1024 * 1024 + 123)

/* the files' contents: each byte from its own seed, so a mixed-up chunk shows */
static unsigned char byte_at(int seed, long i) { return (unsigned char)((i * 31 + seed * 7 + (i >> 13)) ^ seed); }

/* One request: GET /0 or /1, the file with its length, in pieces */
static void *serve(void *arg)
{
    int c = (int)(long)arg;
    char req[1024];
    size_t n = 0;
    while (n < sizeof req - 1) {
        ssize_t k = read(c, req + n, sizeof req - 1 - n);
        if (k <= 0) break;
        n += (size_t)k;
        req[n] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[n] = '\0';
    if (strstr(req, "GET /r ")) {                    /* sent on to /0 (http to http) */
        static const char moved[] = "HTTP/1.1 302 Found\r\nLocation: /0\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        if (write(c, moved, sizeof moved - 1) < 0) {}
        close(c);
        return NULL;
    }
    int which = strstr(req, "GET /1") ? 1 : 0;
    char head[160];
    int hl = snprintf(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", SIZE);
    if (write(c, head, (size_t)hl) != hl) { close(c); return NULL; }
    unsigned char piece[7000];                       /* (pieces that don't line up with the reader's) */
    for (long at = 0; at < SIZE;) {
        long k = SIZE - at < (long)sizeof piece ? SIZE - at : (long)sizeof piece;
        for (long i = 0; i < k; i++) piece[i] = byte_at(which + 1, at + i);
        for (long o = 0; o < k;) {
            ssize_t w = write(c, piece + o, (size_t)(k - o));
            if (w <= 0) { close(c); return NULL; }
            o += w;
        }
        at += k;
    }
    close(c);
    return NULL;
}

static void *server(void *arg)
{
    int s = (int)(long)arg;
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) return NULL;
        pthread_t t;
        if (pthread_create(&t, NULL, serve, (void *)(long)c) == 0) pthread_detach(t);
        else close(c);
    }
}

typedef struct { char url[100], out[512]; int64_t got; } job_t;

static void *run(void *arg)
{
    job_t *j = arg;
    j->got = http_download(j->url, j->out, NULL, NULL, NULL);
    return NULL;
}

/* ---- a radio stream (audio/decoder.h) and a server that isn't there ----
 * A connection that fails must fail when it does: the player has its own
 * tries, a minute of them (player.c), and FFmpeg trying each one again by
 * itself (reconnect_on_network_error: 11 s for a refused connection, and
 * nested in every reconnect of a stream that dropped) made a dead station
 * take minutes to be given up. A stream whose connection closes is still
 * picked up again (reconnect, reconnect_streamed). */
#include <time.h>
#include "audio/decoder.h"

static volatile int rs_conns, rs_gone;

/* A WAV with no length (44.1 kHz, 16 bits, stereo, silent): the first
 * connection gets a second of it and is closed; the ones after go on until
 * rs_gone. */
static void *radio_serve(void *arg)
{
    int c = (int)((long)arg & 0xffff), nth = (int)((long)arg >> 16);
    char req[1024];
    size_t n = 0;
    while (n < sizeof req - 1) {
        ssize_t k = read(c, req + n, sizeof req - 1 - n);
        if (k <= 0) break;
        n += (size_t)k;
        req[n] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    static const unsigned char wav[44] = {
        'R', 'I', 'F', 'F', 0xff, 0xff, 0xff, 0x7f, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,
        1, 0, 2, 0, 0x44, 0xac, 0, 0, 0x10, 0xb1, 2, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
    static const char head[] = "HTTP/1.0 200 OK\r\nContent-Type: audio/wav\r\n\r\n";
    static const unsigned char quiet[4096];
    long sent = 0;
    if (write(c, head, sizeof head - 1) == (ssize_t)sizeof head - 1 && write(c, wav, sizeof wav) == (ssize_t)sizeof wav)
        while (!rs_gone && !(nth == 1 && sent >= 44100 * 4)) {
            ssize_t w = write(c, quiet, sizeof quiet);
            if (w <= 0) break;
            sent += w;
        }
    close(c);
    return NULL;
}

static void *radio_server(void *arg)
{
    int s = (int)(long)arg;
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) return NULL;
        long a = (long)c | ((long)++rs_conns << 16);
        pthread_t t;
        if (pthread_create(&t, NULL, radio_serve, (void *)a) == 0) pthread_detach(t);
        else close(c);
    }
}

/* A server that answers every request with ps_reply (an expired episode's web page, a 404) */
static const char *volatile ps_reply;

static void *page_server(void *arg)
{
    int s = (int)(long)arg;
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) return NULL;
        char req[2048];
        size_t n = 0;
        while (n < sizeof req - 1) {
            ssize_t k = read(c, req + n, sizeof req - 1 - n);
            if (k <= 0) break;
            n += (size_t)k;
            req[n] = '\0';
            if (strstr(req, "\r\n\r\n")) break;
        }
        const char *r = ps_reply;
        if (write(c, r, strlen(r)) < 0) { /* (the test sees it) */ }
        close(c);
    }
}

static int local_listener(int *port)
{
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8) || getsockname(s, (struct sockaddr *)&a, &al)) return -1;
    *port = ntohs(a.sin_port);
    return s;
}

static void test_stream(void)
{
    char url[100];
    audio_format_t f;
    volatile int stop = 0;
    static int32_t pcm[4096 * 2];
    /* nothing listening: it fails at once (it took 11 s) */
    int port = 0, s = local_listener(&port);
    CHECKF(s >= 0, "a listener");
    close(s);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/radio.wav", port);
    double t0 = clock_fsec();
    decoder_t *d = decoder_open_ex(url, &f, &stop);
    double took = clock_fsec() - t0;
    CHECKF(!d && took < 3, "a refused stream: %s after %.1f s", d ? "opened" : "failed", took);
    if (d) decoder_close(d);
    CHECKF(decoder_open_why() == DECODER_WHY_NET, "a refused stream: why %d", decoder_open_why());

    /* a server reached, that answers with a web page (an expired link) or an error: not "can't reach the server"
     * (the page's "invalid data" was taken for a connection that failed) */
    s = local_listener(&port);
    CHECKF(s >= 0, "a listener");
    pthread_t ps;
    ps_reply = "HTTP/1.0 200 OK\r\nContent-Type: text/html\r\n\r\n<!DOCTYPE html><html><body><p>This link has expired.</p>"
               "<p>Find the episode on our site.</p></body></html>\n";
    pthread_create(&ps, NULL, page_server, (void *)(long)s);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/episode?id=12", port);   /* (no .mp3: probing it fails, as the H2's FFmpeg does) */
    d = decoder_open_ex(url, &f, &stop);
    CHECKF(!d && decoder_open_why() == 0, "a web page for an episode: %s, why %d", d ? "opened" : "failed", decoder_open_why());
    if (d) decoder_close(d);
    ps_reply = "HTTP/1.0 404 Not Found\r\nContent-Type: text/html\r\n\r\nNot here\n";
    d = decoder_open_ex(url, &f, &stop);
    CHECKF(!d && decoder_open_why() == DECODER_WHY_REFUSED, "a 404: %s, why %d", d ? "opened" : "failed", decoder_open_why());
    if (d) decoder_close(d);
    shutdown(s, SHUT_RDWR);
    close(s);
    pthread_join(ps, NULL);

    /* a stream whose connection is closed after a second: gone on with, on a
     * new connection */
    s = local_listener(&port);
    CHECKF(s >= 0, "a listener");
    pthread_t st;
    pthread_create(&st, NULL, radio_server, (void *)(long)s);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/radio.wav", port);
    d = decoder_open_ex(url, &f, &stop);
    CHECKF(d && f.rate == 44100 && f.channels == 2, "the stream opened (%u Hz, %u channels)", d ? f.rate : 0, d ? f.channels : 0);
    if (!d) return;
    long frames = 0, r = 1;
    t0 = clock_fsec();
    while (frames < 3 * 44100 && r > 0 && clock_fsec() - t0 < 60) {
        r = decoder_read(d, pcm, 4096);
        if (r > 0) frames += r;
    }
    CHECKF(frames >= 3 * 44100 && rs_conns >= 2, "after its connection closed: %ld frames over %d connections", frames, rs_conns);

    /* its server gone for good: the stream ends once FFmpeg's own reconnects
     * are used up (11 s of waits; over a minute when each of them tried five
     * times itself), for the player to take over */
    rs_gone = 1;
    shutdown(s, SHUT_RDWR);
    close(s);
    pthread_join(st, NULL);
    t0 = clock_fsec();
    while ((r = decoder_read(d, pcm, 4096)) > 0 && clock_fsec() - t0 < 180) ;
    took = clock_fsec() - t0;
    CHECKF(r <= 0 && took < 30, "its server gone: the stream %s after %.1f s", r <= 0 ? "ended" : "still going", took);
    printf("http: a refused stream fails at once; a dropped one reconnects; a dead one ends in %.1f s\n", took);
    decoder_close(d);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    char dir[512];
    t_mkdtemp(dir, sizeof dir, "http");
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 8) || getsockname(ls, (struct sockaddr *)&a, &al)) {
        perror("server");
        return 1;
    }
    pthread_t st;
    pthread_create(&st, NULL, server, (void *)(long)ls);
    pthread_detach(st);
    unsigned char b[8192];   /* (streamed: the H2 has ~9 MB free) */
    job_t j[2];
    for (int round = 0; round < 4; round++) {
        pthread_t t[2];
        for (int s = 0; s < 2; s++) {
            snprintf(j[s].url, sizeof j[s].url, "http://127.0.0.1:%d/%d", ntohs(a.sin_port), s);
            snprintf(j[s].out, sizeof j[s].out, "%s/out%d", dir, s);
            pthread_create(&t[s], NULL, run, &j[s]);
        }
        for (int s = 0; s < 2; s++) pthread_join(t[s], NULL);
        for (int s = 0; s < 2; s++) {
            CHECKF(j[s].got == SIZE, "round %d: download %d: %lld bytes", round, s, (long long)j[s].got);
            FILE *f = fopen(j[s].out, "rb");
            long n = 0, bad = -1;
            size_t k;
            while (f && (k = fread(b, 1, sizeof b, f)) > 0) {
                for (size_t i = 0; i < k && bad < 0; i++) if (b[i] != byte_at(s + 1, n + (long)i)) bad = n + (long)i;
                n += (long)k;
            }
            if (f) fclose(f);
            CHECKF(n == SIZE && bad < 0, "round %d: download %d mixed up from byte %ld", round, s, bad);
            remove(j[s].out);
        }
    }
    /* capped (an update, a pack): a file longer than asked for is given up,
     * nothing left on the card; one within it comes whole */
    char url[100], out[600], part[620];
    snprintf(url, sizeof url, "http://127.0.0.1:%d/0", ntohs(a.sin_port));
    snprintf(out, sizeof out, "%s/capped", dir);
    snprintf(part, sizeof part, "%s.part", out);
    int64_t got = http_download_cap(url, out, SIZE / 2, NULL, NULL, NULL);
    CHECKF(got == HTTP_ERR_TOO_BIG && access(out, F_OK) && access(part, F_OK), "over its cap: %lld", (long long)got);
    got = http_download_cap(url, out, SIZE, NULL, NULL, NULL);
    CHECKF(got == SIZE, "within its cap: %lld", (long long)got);
    remove(out);
    /* a redirect from plain http (to plain http) followed, for what's meant
     * to stay public as for the rest (only https to http is refused) */
    snprintf(url, sizeof url, "http://127.0.0.1:%d/r", ntohs(a.sin_port));
    got = http_download_public(url, out, NULL, NULL, NULL);
    CHECKF(got == SIZE, "public, sent on from http to http: %lld", (long long)got);
    remove(out);
    got = http_download(url, out, NULL, NULL, NULL);
    CHECKF(got == SIZE, "sent on from http to http: %lld", (long long)got);
    remove(out);
    test_downgraded();
    close(ls);
    rmdir(dir);
    test_stream();
    test_tries();
    return t_result();
}
#endif
