/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* About an artist, looked up online when asked: see artistinfo.h. */
#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#include "net/artistinfo.h"
#include "net/artistinfo_int.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "core/clock.h"
#include "core/fsafe.h"
#include "core/thread.h"
#include "library/library.h"   /* library_art_decode_banner */
#include "net/coverfind.h"     /* cf_norm, MusicBrainz's turn */
#include "net/json.h"
#include "net/neturl.h"

/* An answer: an artist with every link MusicBrainz has is 20 to 60 KB; a whole
 * Wikidata entry 20 KB for most and 200 to 410 KB for the most written about
 * (Michael Jackson 406, Mozart 360, Bob Dylan 361, The Beatles 215: measured
 * 2026-12-15). One longer than this isn't read: MusicBrainz's way then. */
#define ANSWER_MAX  (512 * 1024)
#define AI_CANDS    3                  /* of several with the name, those Wikidata ranks first are looked at */
#define AI_NEAR     2                  /* ...and as many whose name begins with it (the band its albums are under) */
#define PICTURE_MAX (2 * 1024 * 1024)  /* its picture, asked for 320 pixels wide: 20 to 60 KB */

/* ---------- addresses ---------- */

/* s as a search phrase: in quotes, its own quotes and backslashes escaped */
void ai_phrase(const char *s, char *out, size_t cap)
{
    size_t o = 0;
    if (cap < 3) { if (cap) out[0] = '\0'; return; }
    out[o++] = '"';
    for (; *s && o + 3 < cap; s++) {
        if (*s == '"' || *s == '\\') out[o++] = '\\';
        out[o++] = *s;
    }
    out[o++] = '"';
    out[o] = '\0';
}

void ai_wd_find_url(const char *name, const char *by, char *out, size_t cap)
{
    char ph[600], q[700];
    ai_phrase(name, ph, sizeof ph);
    /* P434: has a MusicBrainz artist id (a musical artist); P175: performed by */
    if (by) snprintf(q, sizeof q, "haswbstatement:P175=%s %s", by, ph);
    else snprintf(q, sizeof q, "haswbstatement:P434 %s", ph);
    size_t o = (size_t)snprintf(out, cap, "https://www.wikidata.org/w/api.php?action=query&generator=search&gsrlimit=%d"
                                          "&prop=entityterms&wbetterms=label%%7Calias%%7Cdescription&wbetlanguage=" AI_LANG
                                          "&format=json&formatversion=2&gsrsearch=", by ? 10 : 20);
    if (o >= cap) return;
    net_url_put(out, o, cap, q, 0);
}

void ai_wd_entity_url(const char *qid, char *out, size_t cap)
{
    snprintf(out, cap, "https://www.wikidata.org/w/api.php?action=wbgetentities&ids=%s&props=claims%%7Csitelinks%%7Clabels"
                       "&languages=" AI_LANG "&languagefallback=1&sitefilter=" AI_LANG "wiki&format=json", qid);
}

void ai_album_url(const char *name, const char *album, char *out, size_t cap)
{
    char t[600], ar[600], first[600], lead[256], q[2000];
    ai_phrase(album, t, sizeof t);
    ai_phrase(name, ar, sizeof ar);
    /* (a name that is several together: the album by them all, or by the first of them) */
    int several = ai_lead_name(name, lead, sizeof lead) == 0;
    if (several) {
        ai_phrase(lead, first, sizeof first);
        snprintf(q, sizeof q, "releasegroup:%s AND (artist:%s OR artist:%s)", t, ar, first);
    } else snprintf(q, sizeof q, "releasegroup:%s AND artist:%s", t, ar);
    size_t o = (size_t)snprintf(out, cap, "https://musicbrainz.org/ws/2/release-group/?query=");
    if (o >= cap) return;
    o = net_url_put(out, o, cap, q, 0);
    snprintf(out + o, cap - o, "&fmt=json&limit=%d", several ? 8 : 5);
}

void ai_search_url(const char *name, char *out, size_t cap)
{
    char ar[600], q[700];
    ai_phrase(name, ar, sizeof ar);
    snprintf(q, sizeof q, "artist:%s", ar);
    size_t o = (size_t)snprintf(out, cap, "https://musicbrainz.org/ws/2/artist/?query=");
    if (o >= cap) return;
    o = net_url_put(out, o, cap, q, 0);
    snprintf(out + o, cap - o, "&fmt=json&limit=8");
}

void ai_artist_url(const char *mbid, char *out, size_t cap)
{
    snprintf(out, cap, "https://musicbrainz.org/ws/2/artist/%s?inc=url-rels+genres&fmt=json", mbid);
}

void ai_wikidata_url(const char *qid, char *out, size_t cap)
{
    snprintf(out, cap, "https://www.wikidata.org/w/api.php?action=wbgetentities&ids=%s&props=sitelinks"
                       "&sitefilter=" AI_LANG "wiki&format=json", qid);
}

void ai_wiki_url(const char *lang, const char *title, char *out, size_t cap)
{
    size_t o = (size_t)snprintf(out, cap, "https://%s.wikipedia.org/w/api.php?action=query&prop=extracts%%7Cpageimages"
                                          "&exintro=1&explaintext=1&piprop=thumbnail%%7Cname&pithumbsize=320"
                                          "&redirects=1&format=json&formatversion=2&titles=", lang);
    if (o >= cap) return;
    net_url_put(out, o, cap, title, 0);
}

void ai_credit_url(const char *lang, const char *file, char *out, size_t cap)
{
    size_t o = (size_t)snprintf(out, cap, "https://%s.wikipedia.org/w/api.php?action=query&prop=imageinfo"
                                          "&iiprop=extmetadata&iiextmetadatafilter=Artist%%7CLicenseShortName"
                                          "&format=json&formatversion=2&titles=File%%3A", lang);
    if (o >= cap) return;
    net_url_put(out, o, cap, file, 0);
}

/* ---------- answers ---------- */

/* An id from an answer, before it goes into an address: MusicBrainz's (36 of
 * 0-9 a-f and -) or Wikidata's (Q and digits) */
int ai_mbid_ok(const char *s)
{
    size_t n = strlen(s);
    if (n != 36) return 0;
    for (size_t i = 0; i < n; i++)
        if (!(isxdigit((unsigned char)s[i]) || s[i] == '-')) return 0;
    return 1;
}

int ai_skip_has(const ai_skip_t *skip, const char *id)
{
    if (!skip || !id || !id[0]) return 0;
    for (int i = 0; i < skip->n; i++)
        if (!strcasecmp(skip->id[i], id)) return 1;
    return 0;
}

void ai_skip_add(ai_skip_t *skip, const char *id)
{
    if (!id || !id[0] || strlen(id) >= sizeof skip->id[0] || ai_skip_has(skip, id)) return;
    if (skip->n == AI_SKIP_MAX) {                 /* (full: the oldest makes way) */
        memmove(skip->id[0], skip->id[1], (AI_SKIP_MAX - 1) * sizeof skip->id[0]);
        skip->n--;
    }
    snprintf(skip->id[skip->n++], sizeof skip->id[0], "%s", id);
}

int ai_qid_ok(const char *s)
{
    if (s[0] != 'Q' || !s[1] || strlen(s) > 20) return 0;
    for (const char *p = s + 1; *p; p++)
        if (!isdigit((unsigned char)*p)) return 0;
    return 1;
}

int ai_same_name(const char *a, const char *b, int title)
{
    char x[320], y[320];
    cf_norm(a, title, x, sizeof x);
    cf_norm(b, title, y, sizeof y);
    return x[0] && !strcmp(x, y);
}

/* A member's text as one line (no line breaks or tabs) into out; "" without it */
void ai_get_line(json_t obj, const char *member, char *out, size_t cap)
{
    char raw[512] = "";
    json_get_string(obj, member, raw, sizeof raw);
    net_one_line(out, cap, raw);
}

/* Whether name's words are in full's, in a row and whole ("brahms" in
 * "johannes brahms", not in "brahmsiana"); both as cf_norm gives them */
int ai_words_in(const char *full, const char *name)
{
    size_t n = strlen(name);
    if (n < 3) return 0;
    for (const char *p = full; (p = strstr(p, name)) != NULL; p++)
        if ((p == full || p[-1] == ' ') && (p[n] == '\0' || p[n] == ' ')) return 1;
    return 0;
}

/* An album's answer is looked through four times, the surest first: one it
 * credits under that very name, or all it credits together when the name is
 * theirs joined as the album joins them ("Ana Brisa con Farol Quartet", an
 * album artist in the library: the first of them); the first of a name of
 * several, credited by that name; one whose name has the name's words in it
 * (the library's "Brahms" on an album by Johannes Brahms: the album says
 * which Brahms, where the name alone found a trio called BRAHMS); and the
 * same for the first of several. */
int ai_pick_from_albums(const char *json, size_t len, const char *name, const char *album, char *mbid)
{
    return ai_pick_from_albums_not(json, len, name, album, NULL, mbid);
}

int ai_pick_from_albums_not(const char *json, size_t len, const char *name, const char *album, const ai_skip_t *skip,
                            char *mbid)
{
    json_t root = json_root(json, len), groups, g, credits, c, artist;
    if (!json_member(root, "release-groups", &groups)) return -1;
    char lead[256], want[320], want_lead[320] = "";
    cf_norm(name, 0, want, sizeof want);
    if (ai_lead_name(name, lead, sizeof lead) == 0) cf_norm(lead, 0, want_lead, sizeof want_lead);
    for (int pass = 0; pass < 4; pass++) {
        const char *w = pass == 1 || pass == 3 ? want_lead : want;
        if (!w[0]) continue;
        size_t at = 0;
        while (json_next(groups, &at, &g)) {
            char title[300] = "";
            json_get_string(g, "title", title, sizeof title);
            if (!ai_same_name(title, album, 1) || !json_member(g, "artist-credit", &credits)) continue;
            char joined[600] = "", first[40] = "";
            size_t ac = 0, jo = 0;
            int all = 1;
            while (json_next(credits, &ac, &c)) {
                char as[300] = "", own[300] = "", id[64] = "", join[40] = "", x[320], y[320];
                json_get_string(c, "name", as, sizeof as);            /* (as the album credits them) */
                json_get_string(c, "joinphrase", join, sizeof join);
                if (!json_member(c, "artist", &artist)) continue;
                json_get_string(artist, "name", own, sizeof own);
                json_get_string(artist, "id", id, sizeof id);
                if (!ai_mbid_ok(id)) { all = 0; continue; }
                int not_them = ai_skip_has(skip, id);          /* (said not to be who's meant: never the one taken) */
                cf_norm(as, 0, x, sizeof x);
                cf_norm(own, 0, y, sizeof y);
                if (!not_them && (pass < 2 ? !strcmp(x, w) || !strcmp(y, w) : ai_words_in(x, w) || ai_words_in(y, w))) {
                    snprintf(mbid, 40, "%s", id);
                    return 0;
                }
                if (!first[0]) snprintf(first, sizeof first, "%s", not_them ? "-" : id);
                int n = snprintf(joined + jo, sizeof joined - jo, "%s%s", as[0] ? as : own, join);
                if (n < 0 || (size_t)n >= sizeof joined - jo) all = 0;
                else jo += (size_t)n;
            }
            if (pass == 0 && all && first[0] && first[0] != '-' && ai_same_name(joined, name, 0)) {
                snprintf(mbid, 40, "%s", first);
                return 0;
            }
        }
    }
    return -1;
}

int ai_pick_from_artists(const char *json, size_t len, const char *name, char *mbid)
{
    return ai_pick_from_artists_not(json, len, name, NULL, mbid);
}

int ai_pick_from_artists_not(const char *json, size_t len, const char *name, const ai_skip_t *skip, char *mbid)
{
    json_t root = json_root(json, len), artists, a, aliases, al;
    if (!json_member(root, "artists", &artists)) return -1;
    /* the first of that very name; failing that, the first one of whose other
     * names it is (MusicBrainz's order: the likeliest first) */
    for (int pass = 0; pass < 2; pass++) {
        size_t at = 0;
        while (json_next(artists, &at, &a)) {
            char own[300] = "", id[64] = "";
            json_get_string(a, "name", own, sizeof own);
            json_get_string(a, "id", id, sizeof id);
            if (!ai_mbid_ok(id) || ai_skip_has(skip, id)) continue;
            int fits = 0;
            if (!pass) fits = ai_same_name(own, name, 0);
            else if (json_member(a, "aliases", &aliases)) {
                size_t aa = 0;
                while (!fits && json_next(aliases, &aa, &al)) {
                    char other[300] = "";
                    json_get_string(al, "name", other, sizeof other);
                    fits = ai_same_name(other, name, 0);
                }
            }
            if (fits) { snprintf(mbid, 40, "%s", id); return 0; }
        }
    }
    return -1;
}

int ai_lead_name(const char *name, char *out, size_t cap)
{
    static const char *const JOIN[] = {" & ", " and ", " with ", " feat. ", " feat ", " featuring ", " ft. ", " con ",
                                       " y ", " e ", " et ", " und ", " + ", " / ", ", ", "; "};
    const char *cut = NULL;
    for (size_t i = 0; i < sizeof JOIN / sizeof *JOIN; i++) {
        size_t jn = strlen(JOIN[i]);
        for (const char *p = name; *p && (!cut || p < cut); p++)
            if (!strncasecmp(p, JOIN[i], jn)) { cut = p; break; }
    }
    if (cap) out[0] = '\0';
    if (!cut || cut - name < 2 || (size_t)(cut - name) >= cap) return -1;
    memcpy(out, name, (size_t)(cut - name));
    out[cut - name] = '\0';
    return 0;
}

/* A date's year ("1926-05-26", "1955"): its four digits, or "" */
void ai_year_of(const char *date, char *out, size_t cap)
{
    out[0] = '\0';
    if (strlen(date) >= 4 && isdigit((unsigned char)date[0]) && isdigit((unsigned char)date[1]) &&
        isdigit((unsigned char)date[2]) && isdigit((unsigned char)date[3]))
        snprintf(out, cap, "%.4s", date);
}

/* Where: the town it began in and its country ("Alton, United States"), or the one there is */
static void set_area(ai_info_t *info, const char *from, const char *land)
{
    if (from[0] && land[0] && strcmp(from, land)) {
        char a[29], b[29];                        /* (28 bytes of each, never half a character) */
        net_one_line(a, sizeof a, from);
        net_one_line(b, sizeof b, land);
        snprintf(info->area, sizeof info->area, "%s, %s", a, b);
    } else snprintf(info->area, sizeof info->area, "%s", from[0] ? from : land);
}

/* The three genres most have named, in a MusicBrainz answer (an artist's, an album's) */
void ai_mb_genres(json_t root, char *out, size_t cap)
{
    json_t v, e;
    out[0] = '\0';
    if (!json_member(root, "genres", &v)) return;
    char best[3][40] = {"", "", ""};
    long long count[3] = {0, 0, 0};
    size_t at = 0;
    while (json_next(v, &at, &e)) {
        char g[40] = "";
        ai_get_line(e, "name", g, sizeof g);
        long long n = json_get_int(e, "count", 0);
        if (!g[0]) continue;
        for (int i = 0; i < 3; i++) {
            if (n <= count[i]) continue;
            for (int j = 2; j > i; j--) { memcpy(best[j], best[j - 1], sizeof best[j]); count[j] = count[j - 1]; }
            snprintf(best[i], sizeof best[i], "%s", g);
            count[i] = n;
            break;
        }
    }
    size_t o = 0;
    for (int i = 0; i < 3 && best[i][0]; i++) {
        int w = snprintf(out + o, cap - o, "%s%s", i ? ", " : "", best[i]);
        if (w < 0 || (size_t)w >= cap - o) { out[o] = '\0'; break; }
        o += (size_t)w;
    }
}

/* ...and the Wikidata entry it names, into qid (24 bytes; "": none) */
void ai_mb_wikidata(json_t root, char *qid)
{
    json_t v, e, url;
    size_t at = 0;
    qid[0] = '\0';
    if (!json_member(root, "relations", &v)) return;
    while (json_next(v, &at, &e)) {
        char type[32] = "", res[200] = "";
        json_get_string(e, "type", type, sizeof type);
        if (strcmp(type, "wikidata") || !json_member(e, "url", &url)) continue;
        json_get_string(url, "resource", res, sizeof res);
        const char *q = strrchr(res, '/');
        if (q && ai_qid_ok(q + 1)) { snprintf(qid, 24, "%s", q + 1); break; }
    }
}

int ai_parse_artist(const char *json, size_t len, ai_info_t *info, char *qid)
{
    json_t root = json_root(json, len), v;
    char id[64] = "";
    qid[0] = '\0';
    if (json_type(root) != JSON_OBJECT || json_get_string(root, "id", id, sizeof id) < 0 || !ai_mbid_ok(id)) return -1;
    memset(info, 0, sizeof *info);
    snprintf(info->mbid, sizeof info->mbid, "%s", id);
    ai_get_line(root, "name", info->name, sizeof info->name);
    ai_get_line(root, "type", info->kind, sizeof info->kind);
    ai_get_line(root, "disambiguation", info->about, sizeof info->about);
    char from[64] = "", land[64] = "";
    if (json_member(root, "begin-area", &v)) ai_get_line(v, "name", from, sizeof from);
    if (json_member(root, "area", &v)) ai_get_line(v, "name", land, sizeof land);
    set_area(info, from, land);
    if (json_member(root, "life-span", &v)) {
        char d[32] = "";
        json_get_string(v, "begin", d, sizeof d);
        ai_year_of(d, info->begin, sizeof info->begin);
        d[0] = '\0';
        json_get_string(v, "end", d, sizeof d);
        ai_year_of(d, info->end, sizeof info->end);
    }
    ai_mb_genres(root, info->genres, sizeof info->genres);
    ai_mb_wikidata(root, qid);
    return 0;
}

int ai_parse_sitelink(const char *json, size_t len, const char *lang, char *title, size_t cap)
{
    json_t root = json_root(json, len), ents, ent, links, link;
    char site[24];
    snprintf(site, sizeof site, "%swiki", lang);
    size_t at = 0;
    if (cap) title[0] = '\0';
    if (!json_member(root, "entities", &ents) || !json_next(ents, &at, &ent)) return -1;
    if (!json_member(ent, "sitelinks", &links) || !json_member(links, site, &link)) return -1;
    char raw[400] = "";
    if (json_get_string(link, "title", raw, sizeof raw) <= 0) return -1;
    net_one_line(title, cap, raw);
    return title[0] ? 0 : -1;
}

/* ---------- Wikidata's way ---------- */

static int term_is(json_t terms, const char *member, const char *name, int title)
{
    json_t arr, v;
    size_t at = 0;
    if (!json_member(terms, member, &arr)) return 0;
    while (json_next(arr, &at, &v)) {
        char s[300] = "";
        json_string(v, s, sizeof s);
        if (ai_same_name(s, name, title)) return 1;
    }
    return 0;
}

/* Whether one of terms' member begins with name and a word more ("bob marley
 * and the wailers" for "bob marley"); name as cf_norm gives it */
static int term_begins(json_t terms, const char *member, const char *name)
{
    json_t arr, v;
    size_t at = 0, n = strlen(name);
    if (!json_member(terms, member, &arr)) return 0;
    while (json_next(arr, &at, &v)) {
        char s[300] = "", x[320];
        json_string(v, s, sizeof s);
        cf_norm(s, 0, x, sizeof x);
        if (!strncmp(x, name, n) && x[n] == ' ') return 1;
    }
    return 0;
}

/* Whether one of an entry's names is name with a subtitle after it: "Legend
 * – The Best of Bob Marley and The Wailers" for the album the library calls
 * "Legend", "Pulp Fiction: Music from the Motion Picture" */
static int term_headed(json_t terms, const char *member, const char *name)
{
    static const char *const SEP[] = {" \xe2\x80\x93 ", " \xe2\x80\x94 ", " - ", ": ", " ("};
    json_t arr, v;
    size_t at = 0;
    if (!json_member(terms, member, &arr)) return 0;
    while (json_next(arr, &at, &v)) {
        char s[300] = "", head[300];
        json_string(v, s, sizeof s);
        for (size_t i = 1; s[i]; i++)
            for (size_t k = 0; k < sizeof SEP / sizeof *SEP; k++) {
                if (strncmp(s + i, SEP[k], strlen(SEP[k]))) continue;
                memcpy(head, s, i);
                head[i] = '\0';
                if (ai_same_name(head, name, 1)) return 1;
            }
    }
    return 0;
}

/* A search finds the name anywhere in an entry (Kurt Cobain's says "Nirvana"
 * in its few words): only those called so count, in the order Wikidata
 * ranks them ("index": the pages come in no order). near 1: those not called
 * so whose name begins with it instead; near 2: those not called so whose
 * name is it with a subtitle after it. */
static int wd_pick(const char *json, size_t len, const char *name, int title, int near, ai_cand_t *out, int max)
{
    json_t root = json_root(json, len), q, pages, page, terms, arr, v;
    long long rank[8];
    char norm[320];
    int n = 0, kept = 0;
    size_t at = 0;
    if (max > 8) max = 8;
    cf_norm(name, 0, norm, sizeof norm);
    if (near == 1 && !strchr(norm, ' ')) return 0;
    if (!json_member(root, "query", &q) || !json_member(q, "pages", &pages)) return 0;
    while (json_next(pages, &at, &page)) {
        char id[64] = "";
        json_get_string(page, "title", id, sizeof id);
        if (!ai_qid_ok(id) || !json_member(page, "entityterms", &terms)) continue;
        int is = term_is(terms, "label", name, title) || term_is(terms, "alias", name, title);
        if (near == 2 ? is || !term_headed(terms, "label", name)
            : near ? is || (!term_begins(terms, "label", norm) && !term_begins(terms, "alias", norm)) : !is) continue;
        n++;
        long long idx = json_get_int(page, "index", 1000 + n);
        int i = kept;
        while (i > 0 && rank[i - 1] > idx) i--;
        if (i >= max) continue;
        if (kept < max) kept++;
        for (int k = kept - 1; k > i; k--) { out[k] = out[k - 1]; rank[k] = rank[k - 1]; }
        rank[i] = idx;
        memset(&out[i], 0, sizeof out[i]);
        snprintf(out[i].qid, sizeof out[i].qid, "%s", id);
        size_t aa = 0;
        if (json_member(terms, "description", &arr) && json_next(arr, &aa, &v)) {
            char d[300] = "";
            json_string(v, d, sizeof d);
            net_one_line(out[i].about, sizeof out[i].about, d);
        }
    }
    return n;
}

int ai_wd_matches(const char *json, size_t len, const char *name, int title, ai_cand_t *out, int max)
{
    return wd_pick(json, len, name, title, 0, out, max);
}

int ai_wd_near(const char *json, size_t len, const char *name, ai_cand_t *out, int max)
{
    return wd_pick(json, len, name, 0, 1, out, max);
}

int ai_wd_albums_under(const char *json, size_t len, const char *title, ai_cand_t *out, int max)
{
    return wd_pick(json, len, title, 1, 2, out, max);
}

/* A property's values in an entry's claims, up to max, each under 40 bytes:
 * those of its best rank (the preferred ones when it has any, else the
 * normal ones; never the deprecated), and only real values (not "unknown").
 * kind: 'q' an entry's id, 's' a string, 't' a time's year (one known to
 * the year at least, of our era); 'Q' as 'q', the normal ones after the
 * preferred. How many. */
int ai_claim_values(json_t claims, const char *prop, char kind, char out[][40], int max)
{
    json_t list, st, snak, dv, val;
    int n = 0, all = kind == 'Q';
    if (all) kind = 'q';
    if (!json_member(claims, prop, &list)) return 0;
    for (int pass = 0; pass < 2 && (all || !n); pass++) {
        size_t at = 0;
        while (n < max && json_next(list, &at, &st)) {
            char rank[16] = "", type[16] = "", v[80] = "";
            json_get_string(st, "rank", rank, sizeof rank);
            if (strcmp(rank, pass ? "normal" : "preferred") || !json_member(st, "mainsnak", &snak)) continue;
            json_get_string(snak, "snaktype", type, sizeof type);
            if (strcmp(type, "value") || !json_member(snak, "datavalue", &dv) || !json_member(dv, "value", &val)) continue;
            if (kind == 's') json_string(val, v, sizeof v);
            else if (kind == 'q') {
                json_get_string(val, "id", v, sizeof v);
                if (!ai_qid_ok(v)) continue;
            } else {
                char t[48] = "";
                json_get_string(val, "time", t, sizeof t);              /* "+1948-11-05T00:00:00Z" */
                if (t[0] != '+' || json_get_int(val, "precision", 0) < 9) continue;
                ai_year_of(t + 1, v, sizeof v);
            }
            if (!v[0]) continue;
            snprintf(out[n++], 40, "%.39s", v);
        }
    }
    return n;
}

int ai_wd_parse_entity(const char *json, size_t len, const char *qid, ai_info_t *info, ai_wd_refs_t *refs,
                       char *title, size_t tcap)
{
    json_t root = json_root(json, len), ents, ent, claims, v, w;
    char val[4][40];
    memset(info, 0, sizeof *info);
    memset(refs, 0, sizeof *refs);
    if (tcap) title[0] = '\0';
    if (!json_member(root, "entities", &ents) || !json_member(ents, qid, &ent) || !json_member(ent, "claims", &claims))
        return -1;
    if (json_member(ent, "labels", &v) && json_member(v, AI_LANG, &w)) ai_get_line(w, "value", info->name, sizeof info->name);
    if (json_member(ent, "sitelinks", &v) && json_member(v, AI_LANG "wiki", &w)) {
        char raw[400] = "";
        json_get_string(w, "title", raw, sizeof raw);
        net_one_line(title, tcap, raw);
    }
    if (ai_claim_values(claims, "P434", 's', val, 1) && ai_mbid_ok(val[0])) snprintf(info->mbid, sizeof info->mbid, "%s", val[0]);
    /* what it is (P31): a human, or what its other kinds are called ("rock
     * band", "symphony orchestra": asked with the other names) */
    int human = 0, k = 0, n = ai_claim_values(claims, "P31", 'q', val, 4);
    for (int i = 0; i < n; i++) {
        if (!strcmp(val[i], "Q5")) human = 1;
        else if (k < 3) snprintf(refs->kind[k++], sizeof refs->kind[0], "%.23s", val[i]);
    }
    if (human) {
        snprintf(info->kind, sizeof info->kind, "Person");
        memset(refs->kind, 0, sizeof refs->kind);
    }
    /* a person: born and died, where born, citizen of; the others: begun and
     * ended, where formed, country of origin */
    if (ai_claim_values(claims, human ? "P569" : "P571", 't', val, 1)) snprintf(info->begin, sizeof info->begin, "%.7s", val[0]);
    if (ai_claim_values(claims, human ? "P570" : "P576", 't', val, 1)) snprintf(info->end, sizeof info->end, "%.7s", val[0]);
    /* (where: a second one too, for when the first is a hospital: Michael
     * Jackson's preferred birthplace is "St. Mary's Mercy Hospital") */
    n = ai_claim_values(claims, human ? "P19" : "P740", 'Q', val, 2);
    if (n > 0) snprintf(refs->place, sizeof refs->place, "%.23s", val[0]);
    if (n > 1) snprintf(refs->place2, sizeof refs->place2, "%.23s", val[1]);
    /* (a country only when it's the one: a composer of 1833 has three or
     * four states that have been since, none of them what one would say) */
    if (ai_claim_values(claims, human ? "P27" : "P495", 'q', val, 2) == 1) snprintf(refs->land, sizeof refs->land, "%.23s", val[0]);
    n = ai_claim_values(claims, "P136", 'q', val, 3);
    for (int i = 0; i < n; i++) snprintf(refs->genre[i], sizeof refs->genre[0], "%.23s", val[i]);
    return 0;
}

int ai_wd_labels_url(const ai_wd_refs_t *refs, char *out, size_t cap)
{
    const char *ids[9];
    int n = 0;
    if (refs->place[0]) ids[n++] = refs->place;
    if (refs->place2[0]) ids[n++] = refs->place2;
    if (refs->land[0]) ids[n++] = refs->land;
    for (int i = 0; i < 3; i++) if (refs->genre[i][0]) ids[n++] = refs->genre[i];
    for (int i = 0; i < 3; i++) if (refs->kind[i][0]) ids[n++] = refs->kind[i];
    if (cap) out[0] = '\0';
    if (!n) return 0;
    size_t o = (size_t)snprintf(out, cap, "https://www.wikidata.org/w/api.php?action=wbgetentities&props=labels&languages=" AI_LANG
                                          "&languagefallback=1&format=json&ids=");
    for (int i = 0; i < n && o < cap; i++) o += (size_t)snprintf(out + o, cap - o, "%s%s", i ? "%7C" : "", ids[i]);
    return n;
}

void ai_wd_label(json_t ents, const char *id, char *out, size_t cap)
{
    json_t e, l, v;
    out[0] = '\0';
    if (id[0] && json_member(ents, id, &e) && json_member(e, "labels", &l) && json_member(l, AI_LANG, &v))
        ai_get_line(v, "value", out, cap);
}

static int is_building(const char *label)
{
    char l[64];
    size_t i = 0;
    for (; label[i] && i < sizeof l - 1; i++) l[i] = (char)tolower((unsigned char)label[i]);
    l[i] = '\0';
    return strstr(l, "hospital") || strstr(l, "clinic") || strstr(l, "medical cent") || strstr(l, "infirmary");
}

void ai_wd_apply_labels(const char *json, size_t len, const ai_wd_refs_t *refs, ai_info_t *info)
{
    json_t root = json_root(json ? json : "{}", json ? len : 2), ents;
    int have = json_member(root, "entities", &ents);
    char from[64] = "", land[64] = "";
    if (have) {
        /* a town, not the building: a hospital gives way to the other place, or to none */
        ai_wd_label(ents, refs->place, from, sizeof from);
        if (!from[0] || is_building(from)) ai_wd_label(ents, refs->place2, from, sizeof from);
        if (is_building(from)) from[0] = '\0';
        /* (a country of the past can be long, "Prince-Archbishopric of Salzburg": whole, or not at all) */
        ai_wd_label(ents, refs->land, land, sizeof land);
        if (strlen(land) > 28) land[0] = '\0';
    }
    set_area(info, from, land);
    size_t o = 0;
    info->genres[0] = '\0';
    for (int i = 0; have && i < 3; i++) {
        char g[40];
        ai_wd_label(ents, refs->genre[i], g, sizeof g);
        if (!g[0]) continue;
        int w = snprintf(info->genres + o, sizeof info->genres - o, "%s%s", o ? ", " : "", g);
        if (w < 0 || (size_t)w >= sizeof info->genres - o) { info->genres[o] = '\0'; break; }
        o += (size_t)w;
    }
    /* not a person: an orchestra or a choir when one of its kinds is called
     * so ("symphony orchestra", "boys' choir"), else a group */
    if (!info->kind[0]) {
        const char *kind = NULL;
        for (int i = 0; i < 3; i++) {
            char l[80];
            if (!refs->kind[i][0]) continue;
            if (!kind) kind = "Group";
            l[0] = '\0';
            if (have) ai_wd_label(ents, refs->kind[i], l, sizeof l);
            for (char *c = l; *c; c++) *c = (char)tolower((unsigned char)*c);
            if (strstr(l, "orchestra") || strstr(l, "philharmonic")) kind = "Orchestra";
            else if ((strstr(l, "choir") || strstr(l, "chorus")) && strcmp(kind, "Orchestra")) kind = "Choir";
        }
        if (kind) snprintf(info->kind, sizeof info->kind, "%s", kind);
    }
}

/* An article's opening as the screen shows it: its paragraphs one line break
 * apart, no other control characters, nothing blank at either end */
static void tidy_text(char *s)
{
    char *o = s;
    int gap = 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\n' || c == '\r') { gap = 1; continue; }
        if (c < 32) c = ' ';
        if (gap && o > s) *o++ = '\n';
        gap = 0;
        if (c == ' ' && (o == s || o[-1] == '\n' || o[-1] == ' ')) continue;
        *o++ = (char)c;
    }
    while (o > s && (o[-1] == ' ' || o[-1] == '\n')) o--;
    *o = '\0';
}

/* An article's opening often says how the name is pronounced, in phonetic
 * letters the player's fonts don't have: "Name (Icelandic: [ˈsɪːɣʏr̥] SEE-ur;
 * born 1965) is...". The first brackets of the first paragraph, when they
 * hold phonetic letters (U+0250 to U+036F), keep only what follows their
 * last semicolon ("(born 1965)"), and go altogether when there's none. */
void ai_drop_pronunciation(char *s)
{
    char *open = NULL, *close = NULL;
    int depth = 0;
    for (char *p = s; *p && *p != '\n' && p - s < 600; p++) {
        if (*p == '(') { if (!depth++) open = p; }
        else if (*p == ')' && depth && !--depth) { close = p; break; }
    }
    if (!open || !close) return;
    int phonetic = 0;
    char *semi = NULL;
    for (unsigned char *p = (unsigned char *)open; p < (unsigned char *)close; p++) {
        /* U+0250..U+036F: C9 90 .. CD AF in UTF-8 */
        if ((p[0] == 0xC9 && p[1] >= 0x90) || (p[0] >= 0xCA && p[0] <= 0xCC && p[1] >= 0x80) || (p[0] == 0xCD && p[1] >= 0x80 && p[1] <= 0xAF))
            phonetic = 1;
        if (*p == ';') semi = (char *)p;
    }
    if (!phonetic) return;
    if (semi) {
        char *keep = semi + 1;
        while (*keep == ' ') keep++;
        if (keep < close) { memmove(open + 1, keep, strlen(keep) + 1); return; }
    }
    /* all of it, and the space before it (or after, at the very start) */
    char *from = open > s && open[-1] == ' ' ? open - 1 : open;
    char *to = close + 1;
    if (from == open && *to == ' ') to++;
    memmove(from, to, strlen(to) + 1);
}

/* An opening cut where the text's room ended: back to the end of its last
 * whole paragraph or, when that would leave under half of it, of its last
 * whole sentence; failing both, to its last whole word and "..." as one
 * character */
static void cut_whole(char *s, size_t cap)
{
    size_t n = strlen(s);
    char *nl = strrchr(s, '\n');
    if (nl && (size_t)(nl - s) >= n / 2) { *nl = '\0'; return; }
    for (size_t i = n; i > n / 2; i--)
        if (s[i - 1] == '.' && s[i] == ' ') { s[i] = '\0'; return; }
    char *sp = strrchr(s, ' ');
    if (!sp) return;
    if ((size_t)(sp - s) + 4 <= cap) memcpy(sp, "\xe2\x80\xa6", 4);
    else *sp = '\0';
}

int ai_parse_wiki(const char *json, size_t len, char *text, size_t tcap, char *image, size_t icap,
                  char *file, size_t fcap)
{
    json_t root = json_root(json, len), q, pages, page, thumb;
    size_t at = 0;
    if (tcap) text[0] = '\0';
    if (icap) image[0] = '\0';
    if (fcap) file[0] = '\0';
    if (!json_member(root, "query", &q) || !json_member(q, "pages", &pages) || !json_next(pages, &at, &page)) return -1;
    if (json_get_bool(page, "missing", 0)) return -1;
    long tn = json_get_string(page, "extract", text, tcap);
    int cut = tn > 0 && (size_t)tn + 4 >= tcap;   /* (cut at a whole character: up to 3 bytes short of its room) */
    tidy_text(text);
    ai_drop_pronunciation(text);
    if (cut) cut_whole(text, tcap);
    if (json_member(page, "thumbnail", &thumb)) {
        char src[600] = "";
        json_get_string(thumb, "source", src, sizeof src);
        /* (over https only, and from where Wikipedia keeps its pictures) */
        char host[128];
        http_host(src, host, sizeof host);
        size_t hn = strlen(host);
        int theirs = hn > 14 && !strcmp(host + hn - 14, ".wikimedia.org");
        if (!strncmp(src, "https://", 8) && theirs && strlen(src) < icap) {
            snprintf(image, icap, "%s", src);
            json_get_string(page, "pageimage", file, fcap);
        }
    }
    return 0;
}

/* (an opening tag that hides what it holds: style="display: none", as
 * Commons' "Unknown author<span style=\"display: none;\">Unknown author</span>") */
static int tag_hides(const char *t, size_t n)
{
    char sq[200];
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < sizeof sq; i++)
        if (t[i] != ' ' && t[i] != '\t') sq[o++] = (char)tolower((unsigned char)t[i]);
    sq[o] = '\0';
    return strstr(sq, "display:none") != NULL;
}

/* (a tag that holds nothing: <br>, <img ...>, <x/>) */
static int tag_empty(const char *t, size_t n)
{
    static const char *const v[] = {"br", "img", "hr", "wbr", "meta", "link", "input"};
    if (n && t[n - 1] == '/') return 1;
    size_t w = 0;
    while (w < n && isalnum((unsigned char)t[w])) w++;
    for (size_t i = 0; i < sizeof v / sizeof *v; i++)
        if (w == strlen(v[i]) && !strncasecmp(t, v[i], w)) return 1;
    return 0;
}

/* HTML as plain text into out: tags dropped, and what a hidden element
 * (display: none) holds with them; the few entities a name has
 * (&amp; &quot; &#39; &lt; &gt; &nbsp;) as their characters, spaces single */
static void strip_html(const char *in, char *out, size_t cap)
{
    static const struct { const char *e, *c; } ent[] = {
        {"&amp;", "&"}, {"&quot;", "\""}, {"&#39;", "'"}, {"&#039;", "'"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&nbsp;", " "},
    };
    size_t o = 0;
    int hidden = 0;                               /* (how deep inside a hidden element) */
    if (!cap) return;
    for (const char *p = in; *p && o + 1 < cap;) {
        if (*p == '<') {
            const char *t = p + 1, *e = strchr(t, '>');
            if (!e) break;                        /* (a tag never closed: nothing after it is text) */
            size_t n = (size_t)(e - t);
            if (*t == '/') {
                if (hidden) hidden--;
            } else if (*t != '!' && !tag_empty(t, n)) {
                if (hidden) hidden++;
                else if (tag_hides(t, n)) hidden = 1;
            }
            p = e + 1;
            continue;
        }
        if (hidden) { p++; continue; }
        char c = *p;
        size_t step = 1;
        if (c == '&')
            for (size_t i = 0; i < sizeof ent / sizeof *ent; i++)
                if (!strncmp(p, ent[i].e, strlen(ent[i].e))) { c = ent[i].c[0]; step = strlen(ent[i].e); break; }
        if ((unsigned char)c < 32) c = ' ';
        if (!(c == ' ' && (o == 0 || out[o - 1] == ' '))) out[o++] = c;
        p += step;
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = '\0';
}

int ai_parse_credit(const char *json, size_t len, char *out, size_t cap, char *licence, size_t lcap)
{
    json_t root = json_root(json, len), q, pages, page, ii, one, meta, m;
    size_t at = 0, ai = 0;
    if (cap) out[0] = '\0';
    if (lcap) licence[0] = '\0';
    if (!json_member(root, "query", &q) || !json_member(q, "pages", &pages) || !json_next(pages, &at, &page)) return -1;
    if (!json_member(page, "imageinfo", &ii) || !json_next(ii, &ai, &one) || !json_member(one, "extmetadata", &meta)) return -1;
    char raw[1200] = "", who[1200] = "", lic[48] = "";
    if (json_member(meta, "Artist", &m)) json_get_string(m, "value", raw, sizeof raw);
    strip_html(raw, who, sizeof who);
    /* (never half a UTF-8 character: net_one_line cuts whole ones) */
    char who_cut[120];
    net_one_line(who_cut, sizeof who_cut, who);
    raw[0] = '\0';
    if (json_member(meta, "LicenseShortName", &m)) json_get_string(m, "value", raw, sizeof raw);
    strip_html(raw, lic, sizeof lic);
    if (!who_cut[0] && !lic[0]) return -1;
    net_one_line(out, cap, who_cut);
    net_one_line(licence, lcap, lic);
    return 0;
}

/* ---------- what's kept ---------- */

void ai_cache_path(const char *dir, const char *name, const char *ext, char *out, size_t cap)
{
    char norm[320];
    cf_norm(name, 0, norm, sizeof norm);
    uint64_t h = 1469598103934665603ULL;                         /* FNV-1a of the name as it's compared */
    for (const unsigned char *p = (const unsigned char *)(norm[0] ? norm : name); *p; p++) { h ^= *p; h *= 1099511628211ULL; }
    snprintf(out, cap, "%s/%016llx.%s", dir, (unsigned long long)h, ext);
}

/* (an album's: another name's shape, "al-...", so no artist's file is ever taken for it) */
void ai_album_cache_path(const char *dir, const char *artist, const char *album, char *out, size_t cap)
{
    char a[320], t[320];
    cf_norm(artist, 0, a, sizeof a);
    cf_norm(album, 0, t, sizeof t);
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)a; *p; p++) { h ^= *p; h *= 1099511628211ULL; }
    h ^= '\n';
    h *= 1099511628211ULL;
    for (const unsigned char *p = (const unsigned char *)(t[0] ? t : album); *p; p++) { h ^= *p; h *= 1099511628211ULL; }
    snprintf(out, cap, "%s/al-%016llx.txt", dir, (unsigned long long)h);
}

#define AI_MAGIC "fathom-artist 1\n"

#define AI_HEAD_MAX 3072                           /* a file's lines before its text, at their longest */
int ai_save(const char *path, const ai_info_t *info) { return ai_save_not(path, info, NULL, 0); }

int ai_save_not(const char *path, const ai_info_t *info, const ai_skip_t *skip, int nobody_else)
{
    static const ai_info_t nobody;
    char head[AI_HEAD_MAX];
    if (!info) info = &nobody;                    /* (no answer: the ones it isn't are all there is) */
    else nobody_else = 0;
    int n = snprintf(head, sizeof head,
                     AI_MAGIC "name=%s\nkind=%s\nabout=%s\narea=%s\nbegin=%s\nend=%s\ngenres=%s\nmbid=%s\nqid=%s\nlang=%s\n"
                     "title=%s\ncredit=%s\nlicence=%s\nfetched=%s\nfacts=%s\nby=%s\nlabel=%s\nalbum=%d\npicture=%d\nnone=%d\n",
                     info->name, info->kind, info->about, info->area, info->begin, info->end, info->genres, info->mbid,
                     info->qid, info->lang, info->title, info->credit, info->licence, info->fetched, info->facts, info->by,
                     info->label, info->album ? 1 : 0, info->has_picture, nobody_else ? 1 : 0);
    if (n < 0 || (size_t)n >= sizeof head) return -1;
    for (int i = 0; i <= (skip ? skip->n : 0); i++) {   /* (the ones it isn't, then "text=") */
        int m = skip && i < skip->n ? snprintf(head + n, sizeof head - (size_t)n, "not=%s\n", skip->id[i])
                                    : snprintf(head + n, sizeof head - (size_t)n, "text=\n");
        if (m < 0 || (size_t)m >= sizeof head - (size_t)n) return -1;
        n += m;
    }
    return file_write_whole(path, head, (size_t)n, info->text, strlen(info->text));
}

int ai_load(const char *path, ai_info_t *info) { return ai_load_not(path, info, NULL) == 0 ? 0 : -1; }

int ai_load_not(const char *path, ai_info_t *info, ai_skip_t *skip)
{
    size_t len = 0;
    ai_skip_t unused;
    if (!skip) skip = &unused;
    skip->n = 0;
    char *all = file_read_all(path, AI_HEAD_MAX + AI_TEXT_MAX, &len, NULL);
    if (!all) return -1;
    memset(info, 0, sizeof *info);
    size_t mn = strlen(AI_MAGIC);
    if (len < mn || memcmp(all, AI_MAGIC, mn)) { free(all); return -1; }
    static const struct { const char *key; size_t off, cap; } F[] = {
#define FIELD(k, f) {k, offsetof(ai_info_t, f), sizeof ((ai_info_t *)0)->f}
        FIELD("name", name), FIELD("kind", kind), FIELD("about", about), FIELD("area", area), FIELD("begin", begin),
        FIELD("end", end), FIELD("genres", genres), FIELD("mbid", mbid), FIELD("qid", qid), FIELD("lang", lang), FIELD("title", title),
        FIELD("credit", credit), FIELD("licence", licence), FIELD("fetched", fetched), FIELD("facts", facts),
        FIELD("by", by), FIELD("label", label),
#undef FIELD
    };
    int whole = 0, none = 0;
    char *p = all + mn;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (!nl) break;
        *nl = '\0';
        if (!strcmp(p, "text=")) { snprintf(info->text, sizeof info->text, "%s", nl + 1); whole = 1; break; }
        char *eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            if (!strcmp(p, "picture")) info->has_picture = atoi(eq + 1) == 1;
            if (!strcmp(p, "album")) info->album = atoi(eq + 1) == 1;
            if (!strcmp(p, "none")) none = atoi(eq + 1) == 1;
            if (!strcmp(p, "not") && (ai_mbid_ok(eq + 1) || ai_qid_ok(eq + 1))) ai_skip_add(skip, eq + 1);
            for (size_t i = 0; i < sizeof F / sizeof *F; i++)
                if (!strcmp(p, F[i].key)) net_one_line((char *)info + F[i].off, F[i].cap, eq + 1);
        }
        p = nl + 1;
    }
    free(all);
    if (whole && info->name[0]) return 0;
    if (whole && skip->n) { memset(info, 0, sizeof *info); return none ? 1 : 2; }
    skip->n = 0;
    return -1;                                    /* (one cut short isn't an answer: looked up again) */
}

/* ---------- the worker ---------- */

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv, done_cv;
    pthread_t th;
    int started, left, done;
    volatile int stop;
    char dir[512];
    /* the lookup asked for (want), and the one the worker is at or has answered (gen) */
    int want, again;
    char not_qid[24], not_mbid[40];   /* AI_NOT_THIS: the answer it had as that was asked ("": none) */
    unsigned gen;
    ai_req_t req;
    volatile int abort;
    volatile int stage, busy;  /* where the lookup is, and whether it's asking something again (ai_progress) */
    int asked_again;           /* (the worker's own: how many times, for the log) */
    int state;                 /* as ai_state gives it */
    int skipped;               /* ...and ai_skipped */
    ai_info_t *info;           /* the answer (state 1) */
    uint16_t *px;              /* its picture, req.w x req.h (NULL: none) */
    int px_n;                  /* its pixels */
} A = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .done_cv = PTHREAD_COND_INITIALIZER,
       .state = -1};

static http_get_fn g_fetch = http_get_public;           /* (meant to stay public: http.h) */

/* A picture's download, given up once it's past PICTURE_MAX (nothing of it left on the card) */
static int64_t download_capped(const char *url, const char *path, http_progress_fn progress, void *ctx,
                               const volatile int *abort)
{
    return http_download_public_cap(url, path, PICTURE_MAX, progress, ctx, abort);
}

static http_download_fn g_download = download_capped;

void ai_set_fetch(http_get_fn fn) { g_fetch = fn ? fn : http_get_public; }
void ai_set_download(http_download_fn fn) { g_download = fn ? fn : download_capped; }

/* Between an answer's tries. MusicBrainz's "busy" asks for a second
 * ("Retry-After: 1"), which each try has waited already for its turn
 * (cf_mb_begin): the first three are asked again at that turn, the others 1
 * and 2 s after it. Eight tries: its searches are the busy ones (5 of 8 at a
 * busy hour, when 8 of 8 lookups by id were answered; on the H2 one lookup
 * got through after 10 busy answers), and with six, one search in twenty
 * would have failed at that rate. */
#define MB_TRIES 8
static int g_retry_ms[2] = {2000, 3000};
static int g_mb_retry_ms[MB_TRIES - 1] = {0, 0, 0, 1000, 1000, 2000, 2000};
void ai_set_retry_ms(int ms)
{
    static const int other[2] = {2000, 3000}, mb[MB_TRIES - 1] = {0, 0, 0, 1000, 1000, 2000, 2000};
    for (int i = 0; i < 2; i++) g_retry_ms[i] = ms > 0 ? ms : other[i];
    for (int i = 0; i < MB_TRIES - 1; i++) g_mb_retry_ms[i] = ms > 0 ? ms : mb[i];
}

static int gone(void) { return flag_get(&A.abort) || flag_get(&A.stop); }

static int wait_ms(int ms)
{
    for (int t = 0; t < ms && !gone(); t += 50) {
        struct timespec ts = {0, 50 * 1000 * 1000L};
        nanosleep(&ts, NULL);
    }
    return gone();
}

/* An answer, tried up to 3 times (MB_TRIES for MusicBrainz, which says it's
 * busy to many: HTTP 503): its length, or under 0 as http_get (-3: it isn't
 * there).
 * MusicBrainz's "busy" to a search is its own doing, not this player's: the
 * answer says "x-ratelimit-zone: search, x-ratelimit-who: search-shed", a
 * share of all searches turned away to lighten its load, whoever asks and
 * however seldom (21 of 36 from a computer on 2026-12-15, a question just
 * answered turned away the next time; all four of the owner's lookups on the
 * H2 that day, once to four times each). Being turned away once or twice is
 * a search's usual course then, about 1.3 s each: said as busy (ai_progress)
 * only from the third time, for the screen said "busy: asking again" at
 * every lookup, which read as the lookup failing (the owner: "only works
 * the second time"). */
#define MB_QUIET 2
static long fetch_n(const char *url, char *buf, int mb, int tries)
{
    long n = -1;
    flag_set(&A.busy, 0);
    for (int i = 0; i < tries; i++) {
        if (mb && cf_mb_begin(&A.abort, &A.stop)) return -1;
        n = g_fetch(url, buf, ANSWER_MAX, &A.abort);
        if (mb) cf_mb_end();
        if (n >= 0 || n == -2 || n == -3 || i == tries - 1 || gone()) break;
        if (!mb || i >= MB_QUIET) flag_set(&A.busy, 1);
        A.asked_again++;
        if (wait_ms(mb ? g_mb_retry_ms[i] : g_retry_ms[i])) break;
    }
    if (n >= 0) flag_set(&A.busy, 0);
    if (n < 0 && n != -3 && !gone()) http_log_failed(url, "artist info");
    return n;
}

static long fetch(const char *url, char *buf, int mb) { return fetch_n(url, buf, mb, mb ? MB_TRIES : 3); }

/* Whether an answer that didn't come may come another time (the network, a
 * server that didn't answer), as opposed to one that isn't there (-3) or is
 * longer than any real one (-2) */
static int later(long n) { return n < 0 && n != -3 && n != -2; }

/* The picture file at path as the banner req asks for (malloc'd), or NULL */
static uint16_t *banner(const char *path, const ai_req_t *req)
{
    size_t n = 0;
    unsigned char *enc = (unsigned char *)file_read_all(path, PICTURE_MAX, &n, NULL);
    if (!enc || !n || req->w < 1 || req->h < 1) { free(enc); return NULL; }
    uint16_t *px = malloc((size_t)req->w * (size_t)req->h * sizeof *px);
    if (px && library_art_decode_banner(enc, n, req->w, req->h, req->fade_from, req->bg, px)) { free(px); px = NULL; }
    free(enc);
    return px;
}

/* Wikidata's entries called name, the first AI_CANDS of them into c: how
 * many there are; -1 when it couldn't be asked. Those whose name begins
 * with it into near, *n_near of them. Asked twice at most: when Wikidata
 * doesn't answer, MusicBrainz's way has its own tries to make. */
static int wd_called(const char *name, char *buf, ai_cand_t *c, int max, ai_cand_t *near, int *n_near)
{
    char url[1700];
    *n_near = 0;
    ai_wd_find_url(name, NULL, url, sizeof url);
    long n = fetch_n(url, buf, 0, 2);
    if (n < 0) return n == -3 ? 0 : -1;
    *n_near = ai_wd_near(buf, (size_t)n, name, near, AI_NEAR);
    if (*n_near > AI_NEAR) *n_near = AI_NEAR;
    int found = ai_wd_matches(buf, (size_t)n, name, 0, c, max);
    return found > max ? max : found;
}

/* A list without the ones it isn't; how many are left */
static int not_skipped(ai_cand_t *c, int n, const ai_skip_t *skip)
{
    int m = 0;
    for (int i = 0; i < n; i++)
        if (!ai_skip_has(skip, c[i].qid)) c[m++] = c[i];
    return m;
}

/* Whether Wikidata has an album of that title by the entry: 1, 0; -1 when it couldn't be asked */
static int wd_album_by(const char *qid, const char *album, char *buf)
{
    char url[1700];
    ai_cand_t a;
    ai_wd_find_url(album, qid, url, sizeof url);
    long n = fetch(url, buf, 0);
    if (n < 0 && n != -3) return -1;
    return n > 0 && ai_wd_matches(buf, (size_t)n, album, 1, &a, 1) > 0;
}

/* Who it is, Wikidata's way (artistinfo.h): 1 with info filled and its
 * article's title in title ("" when it has none); 0 when this way doesn't
 * say (nobody called so, several and none by the album, no answer), and
 * MusicBrainz's is to be gone. *whole = 0 when a part couldn't be asked.
 * The ones in skip aren't taken (and one of them known only by its
 * MusicBrainz id, which its entry tells, gets its entry added there). */
static int who_wikidata(const ai_req_t *req, ai_skip_t *skip, ai_info_t *info, char *buf, char *title, size_t tcap,
                        int *whole)
{
    char url[1700], lead[256];
    const char *name = req->name;
    ai_cand_t c[AI_CANDS + AI_SKIP_MAX], near[AI_NEAR];
    ai_wd_refs_t refs;
    long n;
    int pick = 0, n_near = 0, found, all = wd_called(name, buf, c, AI_CANDS + AI_SKIP_MAX, near, &n_near);
    /* nobody of that name, which names several: the first of them, when it's
     * two words or more (as MusicBrainz's way: one word alone is anybody's) */
    if (all == 0 && !gone() && ai_lead_name(req->name, lead, sizeof lead) == 0 && strchr(lead, ' ')) {
        name = lead;
        all = wd_called(name, buf, c, AI_CANDS + AI_SKIP_MAX, near, &n_near);
    }
    if (all < 1 || gone()) return 0;
    for (int round = 0;; round++) {
        all = not_skipped(c, all, skip);
        n_near = not_skipped(near, n_near, skip);
        found = all < AI_CANDS ? all : AI_CANDS;
        if (found < 1 || round > AI_SKIP_MAX) return 0;
        pick = 0;
        /* several of the name: the one who has an album of that title, as
         * Wikidata has it. (MusicBrainz's list of an artist's albums, asked by
         * id, was the other way: 452 entries for Nirvana, bootlegs and all, a
         * hundred an answer.) None of them, and the album is by one whose name
         * begins with theirs: the first of them (Bob Marley's albums are "Bob
         * Marley & The Wailers"' in Wikidata, and a comedian has his name: on
         * the H2 that lookup went to MusicBrainz and took 15 s). Neither:
         * MusicBrainz's way, which starts from the album. No album to go by:
         * the one ranked first. */
        if (found > 1 && req->album[0]) {
            pick = -1;
            for (int i = 0; i < found && pick < 0; i++) {
                int by = wd_album_by(c[i].qid, req->album, buf);
                if (by < 0 || gone()) return 0;
                if (by) pick = i;
            }
            for (int i = 0; i < n_near && pick < 0; i++) {
                int by = wd_album_by(near[i].qid, req->album, buf);
                if (by < 0 || gone()) return 0;
                if (by) pick = 0;
            }
            if (pick < 0) return 0;
        }
        ai_wd_entity_url(c[pick].qid, url, sizeof url);
        n = fetch(url, buf, 0);
        if (n <= 0 || ai_wd_parse_entity(buf, (size_t)n, c[pick].qid, info, &refs, title, tcap)) return 0;
        if (!ai_skip_has(skip, info->mbid)) break;
        ai_skip_add(skip, c[pick].qid);               /* (one it isn't, by its other id: the next) */
        if (gone()) return 0;
    }
    snprintf(info->qid, sizeof info->qid, "%s", c[pick].qid);
    if (!info->name[0]) net_one_line(info->name, sizeof info->name, name);
    snprintf(info->about, sizeof info->about, "%s", c[pick].about);
    snprintf(info->facts, sizeof info->facts, "wikidata");
    /* the names of what it points to: without them the years are all there is (shown, and not kept) */
    n = ai_wd_labels_url(&refs, url, sizeof url) ? fetch(url, buf, 0) : 0;
    if (n < 0 && n != -3) *whole = 0;
    ai_wd_apply_labels(n > 0 ? buf : NULL, n > 0 ? (size_t)n : 0, &refs, info);
    return !gone();
}

/* One lookup, from the network: 1 with info filled (and its picture kept at
 * jpg when it has one), -2 it couldn't be asked, -3 no such artist */
static int look_up(const ai_req_t *req, ai_skip_t *skip, ai_info_t *info, const char *jpg)
{
    char url[1700], mbid[40] = "", qid[24] = "";
    char title[200] = "", image[600] = "", file[300] = "", lead[256];
    int64_t got = -1, t0 = clock_ms(), t1 = 0, t2 = 0;
    char *buf = malloc(ANSWER_MAX);
    if (!buf) return -2;
    int r = -2, whole = 1, by_wikidata;
    long n;
    A.asked_again = 0;
    flag_set(&A.stage, 1);
    by_wikidata = who_wikidata(req, skip, info, buf, title, sizeof title, &whole);
    if (gone()) goto out;
    if (by_wikidata) {
        r = 1;
        t1 = clock_ms();
    } else {
        /* MusicBrainz's way. Who: by an album of theirs, then by the name alone */
        flag_set(&A.stage, 4);
        memset(info, 0, sizeof *info);
        whole = 1;
        title[0] = '\0';
        if (req->album[0]) {
            ai_album_url(req->name, req->album, url, sizeof url);
            n = fetch(url, buf, 1);
            if (n < 0 && n != -3) goto out;
            if (n > 0) ai_pick_from_albums_not(buf, (size_t)n, req->name, req->album, skip, mbid);
        }
        if (!mbid[0]) {
            ai_search_url(req->name, url, sizeof url);
            n = fetch(url, buf, 1);
            if (n < 0 && n != -3) goto out;
            if (n > 0) ai_pick_from_artists_not(buf, (size_t)n, req->name, skip, mbid);
        }
        /* nobody of that name, which names several: the first of them, when it's
         * a name of two words or more. One word alone is anybody's: "Brahms,
         * Schumann" was a trio called BRAHMS (the album's search, above, is what
         * finds Johannes Brahms: by an album of his). */
        if (!mbid[0] && ai_lead_name(req->name, lead, sizeof lead) == 0 && strchr(lead, ' ')) {
            ai_search_url(lead, url, sizeof url);
            n = fetch(url, buf, 1);
            if (n < 0 && n != -3) goto out;
            if (n > 0) ai_pick_from_artists_not(buf, (size_t)n, lead, skip, mbid);
        }
        if (!mbid[0]) { r = -3; goto out; }
        ai_artist_url(mbid, url, sizeof url);
        n = fetch(url, buf, 1);
        if (n <= 0) goto out;
        if (ai_parse_artist(buf, (size_t)n, info, qid)) goto out;
        if (ai_skip_has(skip, qid)) { r = -3; goto out; }   /* (one it isn't, by its Wikidata entry) */
        snprintf(info->qid, sizeof info->qid, "%s", qid);
        r = 1;                                    /* (who it is, at least: the rest is what Wikipedia has) */
        t1 = clock_ms();
        if (!qid[0] || gone()) goto out;
        flag_set(&A.stage, 2);
        ai_wikidata_url(qid, url, sizeof url);
        n = fetch(url, buf, 0);
        if (later(n)) whole = 0;
        if (n <= 0 || ai_parse_sitelink(buf, (size_t)n, AI_LANG, title, sizeof title)) goto out;
    }
    if (!title[0] || gone()) goto out;
    flag_set(&A.stage, 2);
    ai_wiki_url(AI_LANG, title, url, sizeof url);
    n = fetch(url, buf, 0);
    if (later(n)) whole = 0;
    if (n <= 0 || ai_parse_wiki(buf, (size_t)n, info->text, sizeof info->text, image, sizeof image, file, sizeof file))
        goto out;
    t2 = clock_ms();
    if (info->text[0]) {
        snprintf(info->lang, sizeof info->lang, "%s", AI_LANG);
        snprintf(info->title, sizeof info->title, "%s", title);
    }
    if (!image[0] || gone()) goto out;
    /* its picture: only with its author and licence, which go with it on the
     * screen (a picture whose credit can't be had isn't shown) */
    flag_set(&A.stage, 3);
    if (file[0]) {
        ai_credit_url(AI_LANG, file, url, sizeof url);
        n = fetch(url, buf, 0);
        if (later(n)) whole = 0;
        if (n > 0) ai_parse_credit(buf, (size_t)n, info->credit, sizeof info->credit, info->licence, sizeof info->licence);
    }
    free(buf);                                    /* (a quarter of a megabyte, not held through the download) */
    buf = NULL;
    if ((!info->credit[0] && !info->licence[0]) || gone()) goto out;
    /* (a download that fails leaves the card as it was: http_download writes beside, then renames) */
    for (int i = 0; i < 3 && !gone(); i++) {
        got = g_download(image, jpg, NULL, NULL, &A.abort);
        if (got > PICTURE_MAX) { remove(jpg); got = HTTP_ERR_TOO_BIG; }
        if (got > 0 || got == -3 || got == HTTP_ERR_TOO_BIG || got == HTTP_ERR_FULL || got == HTTP_ERR_WRITE) break;
        flag_set(&A.busy, 1);
        A.asked_again++;
        if (i == 2 || wait_ms(g_retry_ms[0])) break;
    }
    flag_set(&A.busy, 0);
    info->has_picture = got > 0;
    if (got <= 0) {
        info->credit[0] = info->licence[0] = '\0';
        if (got != -3 && got != HTTP_ERR_TOO_BIG) whole = 0;   /* (it may come another time) */
    }
out:
    free(buf);
    if (gone()) return -2;
    info->partial = r == 1 && !whole;
    /* (how long each part took: on the H2 a connection is one to three seconds) */
    int64_t now = clock_ms();
    fprintf(stderr, "artist info: %s%s: who %lld ms, article %lld ms, picture %lld ms, asked again %d times\n",
            r == 1 ? (whole ? "found" : "found in part") : r == -3 ? "nobody of that name" : "no answer",
            r != 1 ? "" : by_wikidata ? " by Wikidata" : " by MusicBrainz",
            (long long)((t1 ? t1 : now) - t0), (long long)(t1 ? (t2 ? t2 : now) - t1 : 0),
            (long long)(t2 ? now - t2 : 0), A.asked_again);
    return r;
}

/* An album, Wikidata's way (artistinfo.h): 1 with info filled and its
 * article's title in title; 0 when this way doesn't say. */
static int album_wikidata(const ai_req_t *req, const ai_skip_t *skip, ai_info_t *info, char *buf, char *title, size_t tcap,
                          int *whole)
{
    enum { EXACT = AI_CANDS + AI_SKIP_MAX, UNDER = AI_NEAR + AI_SKIP_MAX };   /* (room for the ones it isn't, taken out below) */
    char url[2600], plain[256];
    const char *name = req->album;
    ai_cand_t c[EXACT + UNDER];
    ai_wd_album_refs_t refs;
    long n;
    int found = 0, under = 0;
    /* by its title as the library has it, then without its edition's notes ("(Deluxe Edition)") */
    cf_title_plain(req->album, plain, sizeof plain);
    for (int v = 0; v < 2 && found + under < 1; v++) {
        if (v && (!plain[0] || !strcmp(plain, req->album))) break;
        name = v ? plain : req->album;
        ai_wd_album_url(name, req->name, url, sizeof url);
        n = fetch_n(url, buf, 0, 2);
        if ((n < 0 && n != -3) || gone()) return 0;
        found = n > 0 ? ai_wd_albums(buf, (size_t)n, name, c, EXACT) : 0;
        found = not_skipped(c, found > EXACT ? EXACT : found, skip);
        if (found > AI_CANDS) found = AI_CANDS;
        /* ...and after those called so, those called so with a subtitle ("Legend – The Best of ...") */
        under = n > 0 ? ai_wd_albums_under(buf, (size_t)n, name, c + found, UNDER) : 0;
        under = not_skipped(c + found, under > UNDER ? UNDER : under, skip);
        /* (by nobody named: a title is many albums', and one alone can be told) */
        if (!req->name[0] && (found > 1 || (!found && under > 1))) return 0;
        if (!req->name[0] && found) under = 0;
        if (under > AI_NEAR) under = AI_NEAR;
    }
    for (int i = 0; i < found + under; i++) {
        ai_wd_entity_url(c[i].qid, url, sizeof url);
        n = fetch(url, buf, 0);
        if (gone()) return 0;
        if (n <= 0 || ai_wd_parse_album(buf, (size_t)n, c[i].qid, info, &refs, title, tcap)) continue;
        if (ai_skip_has(skip, info->mbid)) continue;           /* (one it isn't, by its other id) */
        snprintf(info->qid, sizeof info->qid, "%s", c[i].qid);
        if (!info->name[0]) net_one_line(info->name, sizeof info->name, name);
        snprintf(info->about, sizeof info->about, "%s", c[i].about);
        snprintf(info->facts, sizeof info->facts, "wikidata");
        *whole = 1;
        n = ai_wd_album_labels_url(&refs, url, sizeof url) ? fetch(url, buf, 0) : 0;
        if (gone()) return 0;
        if (n < 0 && n != -3) *whole = 0;
        /* somebody else's album of that title: the next one; and one only
         * called so with a subtitle must say it's theirs */
        int theirs = ai_wd_apply_album_labels(n > 0 ? buf : NULL, n > 0 ? (size_t)n : 0, &refs, info, req->name);
        if (!theirs || (i >= found && req->name[0] && theirs != 2)) continue;
        return 1;
    }
    return 0;
}

/* One album's lookup, from the network: as look_up */
static int look_up_album(const ai_req_t *req, const ai_skip_t *skip, ai_info_t *info)
{
    char url[2600], rgid[40] = "", qid[24] = "", title[200] = "", image[600], file[300];
    int64_t t0 = clock_ms(), t1 = 0;
    char *buf = malloc(ANSWER_MAX);
    if (!buf) return -2;
    int r = -2, whole = 1, by_wikidata;
    long n;
    A.asked_again = 0;
    flag_set(&A.stage, 1);
    by_wikidata = album_wikidata(req, skip, info, buf, title, sizeof title, &whole);
    if (gone()) goto out;
    if (by_wikidata) r = 1;
    else {
        flag_set(&A.stage, 4);
        memset(info, 0, sizeof *info);
        whole = 1;
        title[0] = '\0';
        ai_album_url(req->name[0] ? req->name : "Various Artists", req->album, url, sizeof url);
        n = fetch(url, buf, 1);
        if (n < 0 && n != -3) goto out;
        if (n <= 0 || ai_pick_album_not(buf, (size_t)n, req->name, req->album, skip, info, rgid)) { r = -3; goto out; }
        r = 1;                                    /* (which album it is, at least) */
        ai_rg_url(rgid, url, sizeof url);
        n = fetch(url, buf, 1);
        if (later(n)) whole = 0;
        if (n <= 0 || ai_parse_rg(buf, (size_t)n, info, qid) || !qid[0] || gone()) goto out;
        if (ai_skip_has(skip, qid)) { r = -3; goto out; }      /* (one it isn't, by its Wikidata entry) */
        snprintf(info->qid, sizeof info->qid, "%s", qid);
        flag_set(&A.stage, 2);
        ai_wikidata_url(qid, url, sizeof url);
        n = fetch(url, buf, 0);
        if (later(n)) whole = 0;
        if (n <= 0 || ai_parse_sitelink(buf, (size_t)n, AI_LANG, title, sizeof title)) goto out;
    }
    t1 = clock_ms();
    if (!title[0] || gone()) goto out;
    flag_set(&A.stage, 2);
    ai_wiki_url(AI_LANG, title, url, sizeof url);
    n = fetch(url, buf, 0);
    if (later(n)) whole = 0;
    /* (its picture isn't asked for: the screen shows the album's own cover) */
    if (n > 0 && ai_parse_wiki(buf, (size_t)n, info->text, sizeof info->text, image, sizeof image, file, sizeof file) == 0 &&
        info->text[0]) {
        snprintf(info->lang, sizeof info->lang, "%s", AI_LANG);
        snprintf(info->title, sizeof info->title, "%s", title);
    }
out:
    free(buf);
    if (gone()) return -2;
    info->album = 1;
    info->partial = r == 1 && !whole;
    int64_t now = clock_ms();
    fprintf(stderr, "album info: %s%s: which %lld ms, article %lld ms, asked again %d times\n",
            r == 1 ? (whole ? "found" : "found in part") : r == -3 ? "no album of that name" : "no answer",
            r != 1 ? "" : by_wikidata ? " by Wikidata" : " by MusicBrainz",
            (long long)((t1 ? t1 : now) - t0), (long long)(t1 ? now - t1 : 0), A.asked_again);
    return r;
}

static void today(char *out, size_t cap)
{
    time_t t = time(NULL);
    struct tm tm;
    out[0] = '\0';
    if (localtime_r(&t, &tm) && tm.tm_year + 1900 >= 2025) strftime(out, cap, "%Y-%m-%d", &tm);
}

static void *worker(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&A.mu);
    for (;;) {
        while (!A.want && !flag_get(&A.stop)) pthread_cond_wait(&A.cv, &A.mu);
        if (flag_get(&A.stop)) break;
        A.want = 0;
        unsigned gen = A.gen;
        ai_req_t req = A.req;
        int how = A.again;
        char not_qid[24], not_mbid[40];
        snprintf(not_qid, sizeof not_qid, "%s", A.not_qid);
        snprintf(not_mbid, sizeof not_mbid, "%s", A.not_mbid);
        flag_set(&A.abort, 0);
        flag_set(&A.stage, 0);
        flag_set(&A.busy, 0);
        pthread_mutex_unlock(&A.mu);

        char txt[700], jpg[700] = "";
        if (req.is_album) ai_album_cache_path(A.dir, req.name, req.album, txt, sizeof txt);
        else {
            ai_cache_path(A.dir, req.name, "txt", txt, sizeof txt);
            ai_cache_path(A.dir, req.name, "jpg", jpg, sizeof jpg);
        }
        ai_info_t *info = calloc(1, sizeof *info);
        uint16_t *px = NULL;
        int st = -2;
        /* What's kept: an answer (0), "nobody else" (1), only the ones it
         * isn't (2) or nothing, and the ones it isn't. */
        ai_skip_t skip = {0};
        int kept = info ? ai_load_not(txt, info, &skip) : -1;
        if (kept == 0 && info->album != (req.is_album != 0)) { kept = -1; skip.n = 0; }
        if (info && how == AI_NOT_THIS) {
            if (!not_qid[0] && !not_mbid[0] && kept == 0) {   /* (nothing shown: the one kept) */
                snprintf(not_qid, sizeof not_qid, "%s", info->qid);
                snprintf(not_mbid, sizeof not_mbid, "%s", info->mbid);
            }
            if (not_qid[0] || not_mbid[0]) {
                ai_skip_add(&skip, not_qid);
                ai_skip_add(&skip, not_mbid);
                /* said: kept at once, and the answer it was goes, whatever comes of the lookup */
                ai_save_not(txt, NULL, &skip, 0);
                kept = 2;
            }
        }
        if (kept == 1 && how == AI_AGAIN) skip.n = 0;   /* (from the start) */
        if (!info) ;
        else if (how == AI_KEPT && kept == 0) st = 1;
        else if (how == AI_KEPT && kept == 1) st = -3;
        else {
            memset(info, 0, sizeof *info);
            st = req.is_album ? look_up_album(&req, &skip, info) : look_up(&req, &skip, info, jpg);
            if (st == 1) {
                today(info->fetched, sizeof info->fetched);
                /* kept when it's whole (one that can't be written is looked up
                 * again the next time); a picture from an earlier time that it
                 * no longer has goes */
                if (!info->partial) {
                    ai_save_not(txt, info, &skip, 0);
                    if (!info->has_picture && jpg[0]) remove(jpg);
                }
            } else if (st == -3 && skip.n && kept != 0) {
                ai_save_not(txt, NULL, &skip, 1);     /* nobody else: that is what's kept */
                if (jpg[0]) remove(jpg);
            } else if (st == -3 && kept == 1) {
                remove(txt);                          /* (from the start, and nobody at all: as never asked) */
            }
        }
        if (st == 1 && info->has_picture && !gone()) {
            px = banner(jpg, &req);
            if (!px) info->has_picture = 0;       /* (it's gone from the card, or can't be read) */
        }

        pthread_mutex_lock(&A.mu);
        flag_set(&A.stage, 0);
        if (gen == A.gen && !flag_get(&A.stop)) {
            free(A.info);
            free(A.px);
            A.info = st == 1 ? info : NULL;
            A.px = st == 1 ? px : NULL;
            A.px_n = req.w * req.h;
            A.state = st;
            A.skipped = skip.n;
            if (st == 1) { info = NULL; px = NULL; }
        }
        free(info);
        free(px);
    }
    A.done = 1;
    pthread_cond_broadcast(&A.done_cv);
    pthread_mutex_unlock(&A.mu);
    return NULL;
}

static void ended(void)
{
    pthread_join(A.th, NULL);
    free(A.info);
    free(A.px);
    A.info = NULL;
    A.px = NULL;
    A.state = -1;
    A.want = 0;
}

int ai_start(const char *dir)
{
    if (A.started) return 0;
    if (A.left) {                                 /* a worker the last stop left at its fetch */
        pthread_mutex_lock(&A.mu);
        int done = A.done;
        pthread_mutex_unlock(&A.mu);
        if (!done) return -1;
        ended();
        A.left = 0;
    }
    snprintf(A.dir, sizeof A.dir, "%s", dir);
    mkdir(A.dir, 0755);
    flag_set(&A.stop, 0);
    A.done = 0;
    if (pthread_create(&A.th, NULL, worker, NULL)) return -1;
    A.started = 1;
    return 0;
}

void ai_stop_ask(void)
{
    if (!A.started) return;
    pthread_mutex_lock(&A.mu);
    flag_set(&A.stop, 1);
    flag_set(&A.abort, 1);
    pthread_cond_broadcast(&A.cv);
    pthread_mutex_unlock(&A.mu);
}

int ai_stop_wait(int ms)
{
    if (!A.started) return 1;
    pthread_mutex_lock(&A.mu);
    int back = cond_wait_flag(&A.done_cv, &A.mu, &A.done, ms);
    A.started = 0;
    A.left = !back;
    pthread_mutex_unlock(&A.mu);
    if (back) ended();
    return back;
}

int ai_kept(const char *name)
{
    char txt[700];
    if (!A.started) return 0;
    ai_cache_path(A.dir, name, "txt", txt, sizeof txt);
    return file_exists(txt);
}

int ai_album_kept(const char *artist, const char *album)
{
    char txt[700];
    if (!A.started) return 0;
    ai_album_cache_path(A.dir, artist, album, txt, sizeof txt);
    return file_exists(txt);
}

int ai_ask(const ai_req_t *req, int how)
{
    if (!A.started) return -1;
    pthread_mutex_lock(&A.mu);
    A.gen++;
    flag_set(&A.abort, 1);                        /* (the last one, if it's still going) */
    A.req = *req;
    A.again = how;
    A.want = 1;
    A.state = 0;
    A.skipped = 0;
    A.not_qid[0] = A.not_mbid[0] = '\0';
    if (how == AI_NOT_THIS && A.info) {           /* (the one on the screen: it may be one that wasn't kept) */
        snprintf(A.not_qid, sizeof A.not_qid, "%s", A.info->qid);
        snprintf(A.not_mbid, sizeof A.not_mbid, "%s", A.info->mbid);
    }
    free(A.info);
    free(A.px);
    A.info = NULL;
    A.px = NULL;
    pthread_cond_broadcast(&A.cv);
    pthread_mutex_unlock(&A.mu);
    return 0;
}

int ai_state(void)
{
    pthread_mutex_lock(&A.mu);
    int st = A.state;
    pthread_mutex_unlock(&A.mu);
    return st;
}

int ai_skipped(void)
{
    pthread_mutex_lock(&A.mu);
    int n = A.skipped;
    pthread_mutex_unlock(&A.mu);
    return n;
}

int ai_progress(int *again)
{
    if (again) *again = flag_get(&A.busy);
    return flag_get(&A.stage);
}

int ai_get(ai_info_t *info)
{
    pthread_mutex_lock(&A.mu);
    int ok = A.state == 1 && A.info;
    if (ok) *info = *A.info;
    pthread_mutex_unlock(&A.mu);
    return ok ? 0 : -1;
}

int ai_picture(uint16_t *px)
{
    pthread_mutex_lock(&A.mu);
    int ok = A.state == 1 && A.px && px;
    if (ok) {
        memcpy(px, A.px, (size_t)A.px_n * sizeof *px);
        free(A.px);                               /* (given once: the screen has its own copy now) */
        A.px = NULL;
    }
    pthread_mutex_unlock(&A.mu);
    return ok;
}

void ai_close(void)
{
    if (!A.started) return;
    pthread_mutex_lock(&A.mu);
    A.gen++;
    flag_set(&A.abort, 1);
    A.want = 0;
    A.state = -1;
    free(A.info);
    free(A.px);
    A.info = NULL;
    A.px = NULL;
    pthread_mutex_unlock(&A.mu);
}
