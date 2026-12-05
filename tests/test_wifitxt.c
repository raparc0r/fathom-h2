/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* fathom/wifi.txt (app/core/wifitxt.c): what a person might type on a computer. */
#include <stdio.h>
#include <string.h>

#include "core/wifitxt.h"
#include "test_util.h"

static int parse(const char *t, wifitxt_net_t *n, int *bad)
{
    return wifitxt_parse(t, strlen(t), n, WIFITXT_MAX, bad);
}

int main(void)
{
    wifitxt_net_t n[WIFITXT_MAX];
    int bad;

    /* the template, filled in */
    CHECK(parse("# Fathom: Wi-Fi networks\nnetwork = My home\npassword = correct horse\n", n, &bad) == 1 && !bad);
    CHECK(!strcmp(n[0].ssid, "My home") && !strcmp(n[0].pass, "correct horse"));

    /* Windows: a BOM, CRLF, no spaces, any case */
    CHECK(parse("\xEF\xBB\xBFNETWORK=Caf\xC3\xA9\r\nPassword=12345678\r\n", n, &bad) == 1 && !bad);
    CHECK(!strcmp(n[0].ssid, "Caf\xC3\xA9") && !strcmp(n[0].pass, "12345678"));

    /* two, the second open (no password line, or an empty one) */
    CHECK(parse("network = A\npassword = aaaaaaaa\nnetwork = Open one\n", n, &bad) == 2 && !bad);
    CHECK(!strcmp(n[1].ssid, "Open one") && !n[1].pass[0]);
    CHECK(parse("network = B\npassword =\nnetwork = C\npassword = cccccccc\n", n, &bad) == 2 && !bad);
    CHECK(!n[0].pass[0] && !strcmp(n[1].ssid, "C"));

    /* an = in the password is kept; spaces inside too */
    CHECK(parse("network = x\npassword = a=b c d e f\n", n, &bad) == 1 && !strcmp(n[0].pass, "a=b c d e f"));

    /* what can't be used: counted, the rest kept */
    CHECK(parse("network = short\npassword = 1234567\nnetwork = ok\npassword = 12345678\n", n, &bad) == 1 && bad == 1 &&
          !strcmp(n[0].ssid, "ok"));   /* (too short: that network dropped) */
    CHECK(parse("password = orphaned1\n", n, &bad) == 0 && bad == 1);
    CHECK(parse("network = 012345678901234567890123456789012\n", n, &bad) == 0 && bad == 1);   /* 33 bytes */
    CHECK(parse("hello\nssid = x\n", n, &bad) == 0 && bad == 2);
    CHECK(parse("", n, &bad) == 0 && !bad);

    /* a router's raw key: exactly 64 hexadecimal digits, taken; 64 of anything
     * else, or 65 digits, not (8 to 63 characters for the words people type) */
    const char *hex64 = "0123456789abcdefABCDEF0123456789abcdef0123456789abcdef0123456789";
    CHECK(strlen(hex64) == 64 && wifitxt_pass_ok(hex64, 64) == 2);
    CHECK(wifitxt_pass_ok(hex64, 63) == 1 && wifitxt_pass_ok(hex64, 8) == 1 && wifitxt_pass_ok(hex64, 7) == 0);
    char t[200], g64[65];
    memcpy(g64, hex64, 65);
    g64[40] = 'g';
    CHECK(wifitxt_pass_ok(g64, 64) == 0);
    snprintf(t, sizeof t, "network = Raw\npassword = %s\n", hex64);
    CHECK(parse(t, n, &bad) == 1 && !bad && !strcmp(n[0].pass, hex64));
    snprintf(t, sizeof t, "network = Raw\npassword = %s\nnetwork = ok\npassword = 12345678\n", g64);
    CHECK(parse(t, n, &bad) == 1 && bad == 1 && !strcmp(n[0].ssid, "ok"));
    snprintf(t, sizeof t, "network = Raw\npassword = %s0\n", hex64);
    CHECK(parse(t, n, &bad) == 0 && bad == 1);

    /* no more than asked for */
    char many[1024] = "";
    for (int i = 0; i < 12; i++) snprintf(many + strlen(many), sizeof many - strlen(many), "network = n%d\n", i);
    CHECK(parse(many, n, &bad) == WIFITXT_MAX);

    return t_result();
}
