/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Why a Wi-Fi join failed (app/core/wifiwhy.c), from wpa_supplicant's own lines. */
#include <string.h>

#include "core/wifiwhy.h"
#include "test_util.h"

static wifiwhy_info_t fold(const char *const *lines)
{
    wifiwhy_info_t w;
    wifiwhy_init(&w);
    for (int i = 0; lines[i]; i++) wifiwhy_line(&w, lines[i]);
    return w;
}

int main(void)
{
    CHECK(wifiwhy_channel(2412) == 1 && wifiwhy_channel(2462) == 11 && wifiwhy_channel(2472) == 13 &&
          wifiwhy_channel(2484) == 14 && wifiwhy_channel(5180) == 36 && wifiwhy_channel(900) == 0);

    /* heard on channel 13, never answered (a fullmac driver's timeout) */
    const char *ch13[] = {"<3>Trying to associate with 11:22:33:44:55:66 (SSID='Home' freq=2472 MHz)",
                          "<3>CTRL-EVENT-ASSOC-REJECT bssid=11:22:33:44:55:66 status_code=1 timeout",
                          "<3>CTRL-EVENT-SSID-TEMP-DISABLED id=0 ssid=\"Home\" auth_failures=1 duration=10 reason=CONN_FAILED", NULL};
    wifiwhy_info_t w = fold(ch13);
    CHECK(w.why == WIFIWHY_NO_ANSWER && w.channel == 13);

    /* a network named with "freq=" in it: the channel from the real one, after the name */
    const char *named[] = {"<3>Trying to associate with 11:22:33:44:55:66 (SSID='freq=5180' freq=2472 MHz)",
                           "<3>CTRL-EVENT-ASSOC-REJECT bssid=11:22:33:44:55:66 status_code=1 timeout", NULL};
    w = fold(named);
    CHECK(w.channel == 13);

    /* the same as the H2's brcmfmac says it: every failed join is status 16, never a timeout */
    const char *brcm[] = {"<3>Trying to associate with 11:22:33:44:55:66 (SSID='Home' freq=2472 MHz)",
                          "<3>CTRL-EVENT-ASSOC-REJECT bssid=11:22:33:44:55:66 status_code=16", NULL};
    w = fold(brcm);
    CHECK(w.why == WIFIWHY_NO_ANSWER && w.channel == 13);

    /* the SME's own words for it */
    const char *sme[] = {"<3>SME: Trying to authenticate with 11:22:33:44:55:66 (SSID='Home' freq=2437 MHz)",
                         "<3>SME: Authentication with 11:22:33:44:55:66 timed out.", NULL};
    w = fold(sme);
    CHECK(w.why == WIFIWHY_NO_ANSWER && w.channel == 6);

    /* full, a security it doesn't share, any other no */
    const char *full[] = {"<3>CTRL-EVENT-ASSOC-REJECT bssid=11:22:33:44:55:66 status_code=17", NULL};
    w = fold(full);
    CHECK(w.why == WIFIWHY_FULL && w.code == 17);
    const char *sec[] = {"<3>CTRL-EVENT-AUTH-REJECT 11:22:33:44:55:66 auth_type=0 auth_transaction=2 status_code=13", NULL};
    w = fold(sec);
    CHECK(w.why == WIFIWHY_SECURITY && w.code == 13);
    const char *no[] = {"CTRL-EVENT-ASSOC-REJECT bssid=11:22:33:44:55:66 status_code=12", NULL};
    w = fold(no);
    CHECK(w.why == WIFIWHY_REFUSED && w.code == 12);

    /* not found; then found and refused: the refusal is what's said */
    const char *nf[] = {"<3>CTRL-EVENT-NETWORK-NOT-FOUND", NULL};
    w = fold(nf);
    CHECK(w.why == WIFIWHY_NOT_FOUND);
    const char *later[] = {"<3>CTRL-EVENT-NETWORK-NOT-FOUND", "<3>CTRL-EVENT-ASSOC-REJECT bssid=11:22:33:44:55:66 status_code=12", NULL};
    w = fold(later);
    CHECK(w.why == WIFIWHY_REFUSED);

    /* the password: above everything else */
    const char *key[] = {"<3>CTRL-EVENT-ASSOC-REJECT bssid=11:22:33:44:55:66 status_code=1 timeout",
                         "<3>CTRL-EVENT-SSID-TEMP-DISABLED id=0 ssid=\"Home\" auth_failures=1 duration=10 reason=WRONG_KEY", NULL};
    w = fold(key);
    CHECK(w.why == WIFIWHY_WRONG_KEY);

    /* nothing telling */
    const char *none[] = {"<2>CTRL-EVENT-SCAN-STARTED ", "<3>CTRL-EVENT-SCAN-RESULTS ", NULL};
    w = fold(none);
    CHECK(w.why == WIFIWHY_NONE && w.channel == 0);
    return t_result();
}
