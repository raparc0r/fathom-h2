/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "core/wifiwhy.h"

#include <stdlib.h>
#include <string.h>

/* How telling each reason is: a later line replaces what's known only with a more telling one */
static int rank(wifiwhy_t w)
{
    switch (w) {
    case WIFIWHY_WRONG_KEY: return 5;
    case WIFIWHY_REFUSED: case WIFIWHY_SECURITY: case WIFIWHY_FULL: return 4;
    case WIFIWHY_NO_ANSWER: return 3;
    case WIFIWHY_NOT_FOUND: return 2;
    default: return 0;
    }
}

static void keep(wifiwhy_info_t *w, wifiwhy_t why, int code)
{
    if (rank(why) < rank(w->why)) return;
    w->why = why;
    w->code = code;
}

/* The number after "key=" in line, or -1 */
static int number_after(const char *line, const char *key)
{
    const char *p = strstr(line, key);
    if (!p) return -1;
    p += strlen(key);
    if (*p < '0' || *p > '9') return -1;
    return atoi(p);
}

void wifiwhy_init(wifiwhy_info_t *w)
{
    memset(w, 0, sizeof *w);
}

int wifiwhy_channel(int mhz)
{
    if (mhz == 2484) return 14;
    if (mhz >= 2412 && mhz <= 2472) return (mhz - 2407) / 5;
    if (mhz >= 5000 && mhz <= 5900) return (mhz - 5000) / 5;
    return 0;
}

/* A network's "no", by its status code: too many devices, a security it doesn't share, or no */
static void said_no(wifiwhy_info_t *w, int code)
{
    switch (code) {
    case 16:   /* "timed out waiting for the next frame": nothing came back. And brcmfmac
                * (the H2's) gives every join that fails this code, never a timeout */
        keep(w, WIFIWHY_NO_ANSWER, 0);
        break;
    case 17:                                        /* too many stations */
        keep(w, WIFIWHY_FULL, code);
        break;
    case 13: case 30: case 31: case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 72: case 77:
        /* authentication algorithm, PMF, ciphers, AKM, RSN capabilities, SAE: its security, not the H2's */
        keep(w, WIFIWHY_SECURITY, code);
        break;
    default:
        keep(w, WIFIWHY_REFUSED, code < 0 ? 0 : code);
        break;
    }
}

void wifiwhy_line(wifiwhy_info_t *w, const char *line)
{
    if (line[0] == '<') {                           /* "<3>": its level */
        const char *gt = strchr(line, '>');
        if (gt) line = gt + 1;
    }
    /* "Trying to associate with 11:22:.. (SSID='Home' freq=2472 MHz)": the channel */
    if (strstr(line, "Trying to associate") || strstr(line, "Trying to authenticate")) {
        /* (the last "freq=": the network's name comes before it, and may hold one) */
        const char *f = NULL;
        for (const char *q = strstr(line, "freq="); q; q = strstr(q + 1, "freq=")) f = q;
        int c = wifiwhy_channel(f ? number_after(f, "freq=") : -1);   /* (none: -1, channel 0) */
        if (c) w->channel = c;
        return;
    }
    if (strstr(line, "CTRL-EVENT-NETWORK-NOT-FOUND")) {
        keep(w, WIFIWHY_NOT_FOUND, 0);
        return;
    }
    if (strstr(line, "CTRL-EVENT-ASSOC-REJECT") || strstr(line, "CTRL-EVENT-AUTH-REJECT")) {
        /* a refusal timed out ("timeout", "timed_out=1"): nothing came back */
        if (strstr(line, " timeout") || strstr(line, "timed_out=1")) keep(w, WIFIWHY_NO_ANSWER, 0);
        else said_no(w, number_after(line, "status_code="));
        return;
    }
    if (strstr(line, "timed out") && (strstr(line, "Authentication with") || strstr(line, "Association with"))) {
        keep(w, WIFIWHY_NO_ANSWER, 0);
        return;
    }
    if (strstr(line, "CTRL-EVENT-SSID-TEMP-DISABLED") && strstr(line, "reason=WRONG_KEY")) {
        keep(w, WIFIWHY_WRONG_KEY, 0);
        return;
    }
}
