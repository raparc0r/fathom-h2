/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A Wi-Fi network that needs a sign-in (app/net/portal.c): what an answer to
 * the check's request says. */
#include <string.h>

#include "net/portal.h"
#include "test_util.h"

static portal_t v(const char *resp) { return portal_verdict(resp, strlen(resp)); }

int main(void)
{
    /* the page as Mozilla sends it: the internet */
    CHECK(v("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 8\r\n\r\nsuccess\n") == PORTAL_OPEN);
    CHECK(v("HTTP/1.0 200 OK\r\nContent-Length: 7\r\n\r\nsuccess") == PORTAL_OPEN);
    CHECK(v("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n8\r\nsuccess\n\r\n0\r\n\r\n") == PORTAL_OPEN);

    /* a sign-in in the way: sent to the portal's page, its page in place of the answer, 511 */
    CHECK(v("HTTP/1.1 302 Found\r\nLocation: http://192.168.1.1/login?url=x\r\n\r\n") == PORTAL_SIGNIN);
    CHECK(v("HTTP/1.1 307 Temporary Redirect\r\nlocation: https://portal.hotel.example/\r\nContent-Length: 0\r\n\r\n") == PORTAL_SIGNIN);
    CHECK(v("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<html><head><title>Welcome</title>") == PORTAL_SIGNIN);
    CHECK(v("HTTP/1.1 200 OK\r\n\r\nsuccess, almost: sign in first") == PORTAL_SIGNIN);
    CHECK(v("HTTP/1.1 200 OK\r\n\r\n<meta http-equiv=\"refresh\" content=\"0; url=http://10.0.0.1/\">") == PORTAL_SIGNIN);
    CHECK(v("HTTP/1.1 511 Network Authentication Required\r\n\r\n<html>") == PORTAL_SIGNIN);
    CHECK(v("HTTP/1.1 302 Found\r\nLocation: //portal.example.net/login\r\n\r\n") == PORTAL_SIGNIN);   /* (no scheme: another host) */

    /* says nothing: Mozilla's page moved within its own host, an error, nothing yet, not HTTP */
    CHECK(v("HTTP/1.1 301 Moved Permanently\r\nLocation: https://detectportal.firefox.com/success.txt\r\n\r\n") == PORTAL_UNKNOWN);
    CHECK(v("HTTP/1.1 301 Moved Permanently\r\nLocation: HTTPS://DetectPortal.Firefox.com:443/x\r\n\r\n") == PORTAL_UNKNOWN);
    CHECK(v("HTTP/1.1 302 Found\r\nLocation: /success.txt\r\n\r\n") == PORTAL_UNKNOWN);
    CHECK(v("HTTP/1.1 302 Found\r\nLocation: //detectportal.firefox.com/success.txt\r\n\r\n") == PORTAL_UNKNOWN);
    CHECK(v("HTTP/1.1 302 Found\r\n\r\n") == PORTAL_UNKNOWN);                   /* (nowhere said) */
    CHECK(v("HTTP/1.1 404 Not Found\r\n\r\nnot here") == PORTAL_UNKNOWN);
    CHECK(v("HTTP/1.1 503 Service Unavailable\r\n\r\n") == PORTAL_UNKNOWN);
    CHECK(v("HTTP/1.1 200 OK\r\nContent-Length: 8\r\n\r\n") == PORTAL_UNKNOWN);  /* (the body not here yet) */
    CHECK(v("HTTP/1.1 200 OK\r\nContent-Length: 8\r\n") == PORTAL_UNKNOWN);      /* (cut in the headers) */
    CHECK(v("SSH-2.0-dropbear\r\n") == PORTAL_UNKNOWN);
    CHECK(v("") == PORTAL_UNKNOWN && portal_verdict(NULL, 0) == PORTAL_UNKNOWN);
    CHECK(v("HTTP/1.1 ") == PORTAL_UNKNOWN);
    /* not NUL-terminated: only n bytes read */
    const char cut[] = "HTTP/1.1 200 OK\r\n\r\nsuccess\nXYZ";
    CHECK(portal_verdict(cut, sizeof cut - 4) == PORTAL_OPEN);
    /* ...the status line's number too, where the n bytes end in it ("511",
     * with a digit after it in memory: read as 5110, it said nothing) */
    const char status_cut[] = "HTTP/1.1 5110";
    CHECK(portal_verdict(status_cut, sizeof status_cut - 2) == PORTAL_SIGNIN);
    return t_result();
}
