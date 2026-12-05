/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "net/portal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0                  /* (macOS, for the tests) */
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* Where needle starts in hay[0..n), ignoring case; NULL if it isn't there */
static const char *find_nocase(const char *hay, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; k && i + k <= n; i++) {
        size_t j = 0;
        while (j < k && tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j])) j++;
        if (j == k) return hay + i;
    }
    return NULL;
}

/* The value of header name ("Location") in the headers hay[0..n), up to its
 * line's end, into out ("" if it isn't there) */
static void header(const char *hay, size_t n, const char *name, char *out, size_t cap)
{
    char key[40];
    snprintf(key, sizeof key, "\n%s:", name);
    out[0] = '\0';
    const char *p = find_nocase(hay, n, key);
    if (!p) return;
    p += strlen(key);
    const char *end = hay + n;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    size_t k = 0;
    while (p < end && *p != '\r' && *p != '\n' && k + 1 < cap) out[k++] = *p++;
    out[k] = '\0';
}

/* The host a URL names ("http://host:80/x" -> "host"), lower case */
static void url_host(const char *url, char *out, size_t cap)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : !strncmp(url, "//", 2) ? url + 2 : url;   /* ("//host/x": the scheme the request's) */
    size_t k = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#' && k + 1 < cap) out[k++] = (char)tolower((unsigned char)*p++);
    out[k] = '\0';
}

portal_t portal_verdict(const char *resp, size_t n)
{
    if (!resp || n < 12 || strncmp(resp, "HTTP/1.", 7)) return PORTAL_UNKNOWN;
    const char *sp = memchr(resp, ' ', n);
    if (!sp || sp + 4 > resp + n || !isdigit((unsigned char)sp[1])) return PORTAL_UNKNOWN;
    /* (its digits within the n bytes: atoi read on past them, into whatever
     * followed the answer in memory, when they ran to its end) */
    int status = 0;
    for (const char *c = sp + 1; c < resp + n && isdigit((unsigned char)*c); c++)
        if (status < 100000) status = status * 10 + (*c - '0');
    const char *eoh = find_nocase(resp, n, "\r\n\r\n");
    size_t hlen = eoh ? (size_t)(eoh - resp) : n;
    if (status == 511) return PORTAL_SIGNIN;            /* "network authentication required" */
    if (status >= 300 && status < 400) {
        /* Sent elsewhere: a sign-in page, unless it's the same host (should the
         * page ever move to HTTPS: that says nothing about a portal) */
        char loc[256], host[128];
        header(resp, hlen, "Location", loc, sizeof loc);
        if (!loc[0]) return PORTAL_UNKNOWN;
        if (loc[0] == '/' && loc[1] != '/') return PORTAL_UNKNOWN;   /* (relative: the same host) */
        url_host(loc, host, sizeof host);
        return strcmp(host, PORTAL_HOST) ? PORTAL_SIGNIN : PORTAL_UNKNOWN;
    }
    if (status != 200 || !eoh) return PORTAL_UNKNOWN;
    const char *body = eoh + 4, *end = resp + n;
    char te[32];
    header(resp, hlen, "Transfer-Encoding", te, sizeof te);
    int chunked = find_nocase(te, strlen(te), "chunked") != NULL;
    if (chunked) {        /* (a chunk's size line first) */
        while (body < end && isxdigit((unsigned char)*body)) body++;
        while (body < end && *body != '\n') body++;
        if (body < end) body++;
    }
    size_t blen = (size_t)(end - body), want = strlen(PORTAL_BODY);
    if (!blen) return PORTAL_UNKNOWN;                    /* (nothing came: says nothing) */
    if (blen >= want && !memcmp(body, PORTAL_BODY, want)) {
        for (size_t i = want; i < blen; i++)             /* "success" and a line break (and the last chunk's "0") */
            if (!isspace((unsigned char)body[i]) && !(chunked && body[i] == '0')) return PORTAL_SIGNIN;
        return PORTAL_OPEN;
    }
    return PORTAL_SIGNIN;                                /* another page in its place */
}

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Waits for fd to be ready for events until deadline: 1 if it is */
static int wait_for(int fd, short events, long deadline)
{
    for (;;) {
        long left = deadline - now_ms();
        if (left <= 0) return 0;
        struct pollfd pf = {.fd = fd, .events = events};
        int r = poll(&pf, 1, (int)left);
        if (r > 0) return 1;
        if (r < 0 && errno != EINTR) return 0;
    }
}

portal_t portal_check(int timeout_ms)
{
    long deadline = now_ms() + timeout_ms;
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *ai = NULL;
    if (getaddrinfo(PORTAL_HOST, "80", &hints, &ai) != 0 || !ai) return PORTAL_UNKNOWN;
    int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
    portal_t v = PORTAL_UNKNOWN;
    if (fd < 0) goto out;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    if (connect(fd, ai->ai_addr, ai->ai_addrlen) != 0) {
        int err = 0;
        socklen_t el = sizeof err;
        if (errno != EINPROGRESS || !wait_for(fd, POLLOUT, deadline) ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err)
            goto out;
    }
    /* HTTP/1.0: the answer whole, never in chunks, and the connection closed after it */
    static const char req[] = "GET " PORTAL_PATH " HTTP/1.0\r\nHost: " PORTAL_HOST "\r\n"
                              "User-Agent: Fathom\r\nAccept: */*\r\nConnection: close\r\n\r\n";
    size_t sent = 0;
    while (sent < sizeof req - 1) {
        if (!wait_for(fd, POLLOUT, deadline)) goto out;
        ssize_t w = send(fd, req + sent, sizeof req - 1 - sent, MSG_NOSIGNAL);
        if (w < 0 && errno != EAGAIN && errno != EINTR) goto out;
        if (w > 0) sent += (size_t)w;
    }
    char resp[2048];
    size_t n = 0;
    while (n < sizeof resp) {                             /* (a sign-in page is cut: its start tells) */
        if (!wait_for(fd, POLLIN, deadline)) break;
        ssize_t r = recv(fd, resp + n, sizeof resp - n, 0);
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (r <= 0) break;
        n += (size_t)r;
    }
    v = portal_verdict(resp, n);
out:
    if (fd >= 0) close(fd);
    freeaddrinfo(ai);
    return v;
}
