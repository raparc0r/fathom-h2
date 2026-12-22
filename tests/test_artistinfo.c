/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* An artist's info looked up online (net/artistinfo.h): the addresses asked,
 * the answers read, what's kept on the card, and the worker, with answers
 * from saved files (tests/data/artistinfo: an artist that doesn't exist, in
 * the shapes MusicBrainz's, Wikidata's and Wikipedia's answers have) and a
 * made-up picture. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "net/artistinfo.h"
#include "net/coverfind.h"
#include "core/thread.h"
#include "test_util.h"

#define A1 "11111111-2222-4333-8444-555555555555"   /* the quartet from Lisbon */
#define A2 "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee"   /* another of the same name */
#define A3 "99999999-8888-4777-8666-555555555555"

static char *data(const char *name, size_t *len)
{
    char p[256];
    snprintf(p, sizeof p, "tests/data/artistinfo/%s", name);
    char *b = t_slurp(p, len);
    CHECKF(b != NULL, "no %s", p);
    return b;
}

static void test_urls(void)
{
    char u[1700];
    ai_album_url("Farol Quartet", "Night \"Ferry\"", u, sizeof u);
    CHECK_STR(u, "https://musicbrainz.org/ws/2/release-group/?query=releasegroup%3A%22Night%20%5C%22Ferry%5C%22%22"
                 "%20AND%20artist%3A%22Farol%20Quartet%22&fmt=json&limit=5");
    /* a name that is several together: the album by them all, or by the first of them */
    ai_album_url("Ana Brisa con Farol Quartet", "By the River", u, sizeof u);
    CHECKF(strstr(u, "?query=releasegroup%3A%22By%20the%20River%22%20AND%20%28artist%3A%22Ana%20Brisa%20con%20Farol%20Quartet%22"
                     "%20OR%20artist%3A%22Ana%20Brisa%22%29&fmt=json&limit=8"), "%s", u);
    ai_search_url("Sigur R\xc3\xb3s", u, sizeof u);
    CHECK_STR(u, "https://musicbrainz.org/ws/2/artist/?query=artist%3A%22Sigur%20R%C3%B3s%22&fmt=json&limit=8");
    ai_artist_url(A1, u, sizeof u);
    CHECK_STR(u, "https://musicbrainz.org/ws/2/artist/" A1 "?inc=url-rels+genres&fmt=json");
    ai_wikidata_url("Q999999901", u, sizeof u);
    CHECK_STR(u, "https://www.wikidata.org/w/api.php?action=wbgetentities&ids=Q999999901&props=sitelinks"
                 "&sitefilter=enwiki&format=json");
    ai_wiki_url("en", "AC/DC & friends", u, sizeof u);
    CHECKF(!strncmp(u, "https://en.wikipedia.org/w/api.php?action=query&prop=extracts%7Cpageimages&exintro=1", 84) &&
           strstr(u, "&titles=AC%2FDC%20%26%20friends") && !strchr(u, ' '), "%s", u);
    ai_credit_url("en", "Farol Quartet 2019.jpg", u, sizeof u);
    CHECKF(!strncmp(u, "https://en.wikipedia.org/w/api.php?action=query&prop=imageinfo", 62) &&
           strstr(u, "&titles=File%3AFarol%20Quartet%202019.jpg"), "%s", u);
}

static void test_pick(void)
{
    size_t len;
    char id[40] = "";
    char *j = data("mb_albums.json", &len);
    /* by the album: the one credited on it (under another spelling there), not
     * the same-named artist of the album listed first; an edition's note on
     * the title doesn't matter */
    CHECK(ai_pick_from_albums(j, len, "Farol Quartet", "Night Ferry", id) == 0);
    CHECK_STR(id, A1);
    id[0] = '\0';
    CHECK(ai_pick_from_albums(j, len, "farol quartet", "Tide Tables", id) == 0);
    CHECK_STR(id, A2);
    CHECK(ai_pick_from_albums(j, len, "Ana Brisa", "Night Ferry", id) == 0);
    CHECK_STR(id, A3);
    CHECK(ai_pick_from_albums(j, len, "Farol Quartet", "Some Other Album", id) == -1);
    CHECK(ai_pick_from_albums(j, len, "Somebody Else", "Night Ferry", id) == -1);
    CHECK(ai_pick_from_albums("{\"error\":\"busy\"}", 16, "Farol Quartet", "Night Ferry", id) == -1);
    CHECK(ai_pick_from_albums(j, len / 2, "Somebody Else", "Night Ferry", id) == -1);   /* (cut short: no crash) */
    /* the ones it isn't are never the one taken: the album's other artist of the name's words is
     * none (nobody else on it); one named with another isn't taken for the pair either */
    ai_skip_t not1 = {1, {A1}}, not2 = {1, {A2}}, not3 = {1, {A3}};
    CHECK(ai_pick_from_albums_not(j, len, "Farol Quartet", "Night Ferry", &not1, id) == -1);
    CHECK(ai_pick_from_albums_not(j, len, "farol quartet", "Tide Tables", &not2, id) == -1);
    id[0] = '\0';
    CHECK(ai_pick_from_albums_not(j, len, "Farol Quartet", "Night Ferry", &not2, id) == 0);
    CHECK_STR(id, A1);
    CHECK(ai_pick_from_albums_not(j, len, "Ana Brisa", "Night Ferry", &not3, id) == -1);
    free(j);

    j = data("mb_artists.json", &len);
    /* by the name alone: the first of that very name, though one listed
     * before it has it among its other names */
    CHECK(ai_pick_from_artists(j, len, "Farol Quartet", id) == 0);
    CHECK_STR(id, A2);
    CHECK(ai_pick_from_artists(j, len, "FAROL", id) == 0);
    CHECK_STR(id, A3);
    CHECK(ai_pick_from_artists(j, len, "Farol Trio", id) == -1);
    /* ...not the first of the name: the next; neither: the one it's another name of; none of them: nobody */
    CHECK(ai_pick_from_artists_not(j, len, "Farol Quartet", &not2, id) == 0);
    CHECK_STR(id, A1);
    ai_skip_t both = {2, {A2, A1}};
    CHECK(ai_pick_from_artists_not(j, len, "Farol Quartet", &both, id) == 0);
    CHECK_STR(id, A3);
    ai_skip_add(&both, A3);
    CHECK(ai_pick_from_artists_not(j, len, "Farol Quartet", &both, id) == -1);
    CHECK(ai_pick_from_artists_not(j, len, "Farol Quartet", &not3, id) == 0);
    CHECK_STR(id, A2);
    free(j);
    const char *alias = "{\"artists\":[{\"id\":\"" A1 "\",\"name\":\"Prince\",\"aliases\":[{\"name\":\"The Artist\"}]},"
                        "{\"id\":\"not-an-id\",\"name\":\"The Artist\"}]}";
    CHECK(ai_pick_from_artists(alias, strlen(alias), "The Artist", id) == 0);   /* (the second has no usable id) */
    CHECK_STR(id, A1);

    /* an album by two, as the library names its album artist: all of them
     * together, joined as the album joins them, is the first; either alone
     * is itself; joined another way, or with one that has no usable id: the
     * first of the name, which the album credits */
#define DUET(second_id) "{\"release-groups\":[{\"title\":\"By the River\",\"artist-credit\":[" \
                        "{\"name\":\"Ana Brisa\",\"joinphrase\":\" con \",\"artist\":{\"id\":\"" A3 "\",\"name\":\"Ana Brisa\"}}," \
                        "{\"name\":\"Farol Quartet\",\"artist\":{\"id\":\"" second_id "\",\"name\":\"Farol Quartet\"}}]}]}"
    const char *duet = DUET(A1);
    CHECK(ai_pick_from_albums(duet, strlen(duet), "Ana Brisa con Farol Quartet", "By the River", id) == 0);
    CHECK_STR(id, A3);
    CHECK(ai_pick_from_albums(duet, strlen(duet), "ana brisa con farol quartet", "By The River (Remastered)", id) == 0);
    CHECK_STR(id, A3);
    CHECK(ai_pick_from_albums(duet, strlen(duet), "Farol Quartet", "By the River", id) == 0);
    CHECK_STR(id, A1);
    id[0] = '\0';
    CHECK(ai_pick_from_albums(duet, strlen(duet), "Farol Quartet with Ana Brisa", "By the River", id) == 0);
    CHECK_STR(id, A1);
    CHECK(ai_pick_from_albums(duet, strlen(duet), "Ana Brisa con", "By the River", id) == -1);
    CHECK(ai_pick_from_albums(duet, strlen(duet), "Rui Faro & Ana Brisa", "By the River", id) == -1);   /* (its first isn't on it) */
    /* (the first of the two is one it isn't: the pair isn't the second of them) */
    CHECK(ai_pick_from_albums_not(duet, strlen(duet), "Ana Brisa con Farol Quartet", "By the River", &not3, id) == -1);
    CHECK(ai_pick_from_albums_not(duet, strlen(duet), "Ana Brisa con Farol Quartet", "By the River", &not1, id) == 0);
    CHECK_STR(id, A3);
    const char *half = DUET("no-id");
    CHECK(ai_pick_from_albums(half, strlen(half), "Ana Brisa con Farol Quartet", "By the River", id) == 0);
    CHECK_STR(id, A3);
#undef DUET
    /* a short name: the one on the album whose name has its words, whole and
     * in a row (the library's "Brahms" for Johannes Brahms); so for the first
     * of several; a name the album credits as it is comes before either */
    const char *works = "{\"release-groups\":[{\"title\":\"Piano Works\",\"artist-credit\":["
                        "{\"name\":\"Rui Faro\",\"joinphrase\":\", \",\"artist\":{\"id\":\"" A2 "\",\"name\":\"Rui Faro\"}},"
                        "{\"name\":\"Johann Ana Brisa\",\"artist\":{\"id\":\"" A3 "\",\"name\":\"Johann Ana Brisa\"}}]},"
                        "{\"title\":\"Piano Works\",\"artist-credit\":[{\"name\":\"Brisa\",\"artist\":{\"id\":\"" A1 "\",\"name\":\"Brisa\"}}]}]}";
    CHECK(ai_pick_from_albums(works, strlen(works), "Ana Brisa", "Piano Works", id) == 0);
    CHECK_STR(id, A3);
    CHECK(ai_pick_from_albums(works, strlen(works), "Brisa", "Piano Works", id) == 0);
    CHECK_STR(id, A1);                                                /* (that very name, though listed after) */
    CHECK(ai_pick_from_albums(works, strlen(works), "Faro, Brisa", "Piano Works", id) == 0);
    CHECK_STR(id, A2);                                                /* (its first, "Faro": in "Rui Faro") */
    CHECK(ai_pick_from_albums(works, strlen(works), "Bris", "Piano Works", id) == -1);
    CHECK(ai_pick_from_albums(works, strlen(works), "Johann Brisa", "Piano Works", id) == -1);   /* (not in a row) */
    CHECK(ai_pick_from_albums(works, strlen(works), "An", "Piano Works", id) == -1);
    CHECK(ai_pick_from_albums(works, strlen(works), "Ana Brisa", "Other Works", id) == -1);
}

static void lead_is(const char *name, const char *want)
{
    char out[64] = "?";
    int r = ai_lead_name(name, out, sizeof out);
    if (want) CHECKF(r == 0 && !strcmp(out, want), "\"%s\" gave %d \"%s\", not \"%s\"", name, r, out, want);
    else CHECKF(r == -1 && !out[0], "\"%s\" gave %d \"%s\", not none", name, r, out);
}

/* the first of several named together */
static void test_lead(void)
{
    lead_is("Ana Brisa con Farol Quartet", "Ana Brisa");
    lead_is("Ana Brisa & Farol Quartet", "Ana Brisa");
    lead_is("Ana Brisa AND the Farol Quartet", "Ana Brisa");
    lead_is("Ana Brisa feat. Rui and Farol", "Ana Brisa");          /* (the first of its joins) */
    lead_is("Ana Brisa, Rui Faro & Farol Quartet", "Ana Brisa");
    lead_is("Ana Brisa y su Conjunto", "Ana Brisa");
    lead_is("Farol Quartet", NULL);
    lead_is("Sandy", NULL);                                         /* ("and" inside a word) */
    lead_is("& the Others", NULL);
    lead_is("A & B", NULL);                                         /* (one letter isn't a name to look for) */
    lead_is("", NULL);
    char tiny[4] = "?";
    CHECK(ai_lead_name("Ana Brisa con Farol Quartet", tiny, sizeof tiny) == -1 && !tiny[0]);
}

static void test_parse(void)
{
    size_t len;
    ai_info_t in;
    char qid[24], title[200], text[AI_TEXT_MAX], image[600], file[300], credit[160], lic[48];

    char *j = data("mb_artist.json", &len);
    CHECK(ai_parse_artist(j, len, &in, qid) == 0);
    CHECK_STR(in.name, "Farol Quartet");
    CHECK_STR(in.kind, "Group");
    CHECK_STR(in.about, "jazz quartet from Lisbon");           /* (its tab: a space) */
    CHECK_STR(in.area, "Lisbon, Portugal");
    CHECK_STR(in.begin, "1998");
    CHECK_STR(in.end, "");
    CHECK_STR(in.genres, "jazz, post-bop, cool jazz");         /* (the most named first; equal ones as they came) */
    CHECK_STR(in.mbid, A1);
    CHECK_STR(qid, "Q999999901");
    CHECK(ai_parse_artist(j, len / 3, &in, qid) == -1 || in.name[0]);   /* (cut short: no crash) */
    free(j);
    j = data("mb_artist_plain.json", &len);
    CHECK(ai_parse_artist(j, len, &in, qid) == 0);
    CHECK_STR(in.area, "Brazil");
    CHECK_STR(in.begin, "2011");
    CHECK_STR(in.end, "2019");
    CHECK_STR(in.genres, "");
    CHECK_STR(qid, "");
    free(j);
    CHECK(ai_parse_artist("[]", 2, &in, qid) == -1);
    /* a long town and country: 28 bytes of each, never half a character (here two-byte ones) */
    const char *town = "{\"id\":\"" A1 "\",\"name\":\"X\","
                       "\"begin-area\":{\"name\":\"S\xc3\xa3o Jo\xc3\xa3o da Madeira de Cima e de Baixo\"},"
                       "\"area\":{\"name\":\"\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\"}}";
    CHECK(ai_parse_artist(town, strlen(town), &in, qid) == 0);
    CHECK_STR(in.area, "S\xc3\xa3o Jo\xc3\xa3o da Madeira de Cim, "
                       "\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89\xc3\x89");
    const char *bad = "{\"id\":\"" A1 "\",\"name\":\"X\",\"relations\":[{\"type\":\"wikidata\","
                      "\"url\":{\"resource\":\"https://www.wikidata.org/wiki/Q12&x=../..\"}}]}";
    CHECK(ai_parse_artist(bad, strlen(bad), &in, qid) == 0);
    CHECK_STR(qid, "");                                        /* (not an id: not put in an address) */

    j = data("wikidata.json", &len);
    CHECK(ai_parse_sitelink(j, len, "en", title, sizeof title) == 0);
    CHECK_STR(title, "Farol Quartet");
    CHECK(ai_parse_sitelink(j, len, "pt", title, sizeof title) == -1);
    free(j);
    j = data("wikidata_none.json", &len);
    CHECK(ai_parse_sitelink(j, len, "en", title, sizeof title) == -1);
    free(j);

    j = data("wiki.json", &len);
    CHECK(ai_parse_wiki(j, len, text, sizeof text, image, sizeof image, file, sizeof file) == 0);
    CHECKF(!strncmp(text, "The Farol Quartet is a made-up jazz quartet", 43), "%.60s", text);
    /* three paragraphs, one line break apart, nothing blank at the ends */
    int breaks = 0;
    for (const char *p = text; *p; p++) breaks += *p == '\n';
    CHECKF(breaks == 2 && !strstr(text, "\n\n") && !strstr(text, "\n ") && !strstr(text, "  "), "%d breaks", breaks);
    CHECKF(strlen(text) > 28 && !strcmp(text + strlen(text) - 28, "A third one, short, ends it."), "...%s",
           text + (strlen(text) > 30 ? strlen(text) - 30 : 0));
    CHECK_STR(image, "https://upload.wikimedia.org/wikipedia/commons/thumb/0/00/Farol_Quartet_2019.jpg/330px-Farol_Quartet_2019.jpg");
    CHECK_STR(file, "Farol_Quartet_2019.jpg");
    /* cut where the text's room ends: whole, and ended */
    char small[64];
    CHECK(ai_parse_wiki(j, len, small, sizeof small, image, sizeof image, file, sizeof file) == 0);
    CHECK(strlen(small) < sizeof small && !strncmp(small, "The Farol Quartet", 17));
    free(j);
    /* ...at the end of its last whole paragraph; of its last whole sentence
     * when the paragraph before is under half of it; else at its last whole
     * word, with an ellipsis; one that fits is left as it is */
#define PAGE(words) "{\"query\":{\"pages\":[{\"title\":\"X\",\"extract\":\"" words "\"}]}}"
    char cut[80];
    const char *para = PAGE("One paragraph that is long enough to be most of it.\\nAnd a second one that doesn't fit in here at all.");
    CHECK(ai_parse_wiki(para, strlen(para), cut, sizeof cut, image, sizeof image, file, sizeof file) == 0);
    CHECK_STR(cut, "One paragraph that is long enough to be most of it.");
    const char *sent = PAGE("Short.\\nThen a sentence that is most of the room there is. And one more that doesn't fit in here.");
    CHECK(ai_parse_wiki(sent, strlen(sent), cut, sizeof cut, image, sizeof image, file, sizeof file) == 0);
    CHECK_STR(cut, "Short.\nThen a sentence that is most of the room there is.");
    const char *word = PAGE("One sentence with no end in sight that goes on and on past the room there is for it and further still");
    CHECK(ai_parse_wiki(word, strlen(word), cut, sizeof cut, image, sizeof image, file, sizeof file) == 0);
    CHECK_STR(cut, "One sentence with no end in sight that goes on and on past the room there is\xe2\x80\xa6");
    const char *fits = PAGE("It fits. All of it");
    CHECK(ai_parse_wiki(fits, strlen(fits), cut, sizeof cut, image, sizeof image, file, sizeof file) == 0);
    CHECK_STR(cut, "It fits. All of it");
#undef PAGE
    j = data("wiki_missing.json", &len);
    CHECK(ai_parse_wiki(j, len, text, sizeof text, image, sizeof image, file, sizeof file) == -1);
    CHECK_STR(text, "");
    free(j);
    /* a picture from anywhere else, or over plain http: none */
    const char *far = "{\"query\":{\"pages\":[{\"title\":\"X\",\"extract\":\"Words.\",\"pageimage\":\"x.jpg\","
                      "\"thumbnail\":{\"source\":\"https://pictures.example/x.jpg\"}}]}}";
    CHECK(ai_parse_wiki(far, strlen(far), text, sizeof text, image, sizeof image, file, sizeof file) == 0);
    CHECK_STR(text, "Words.");
    CHECK_STR(image, "");
    CHECK_STR(file, "");
    const char *plain = "{\"query\":{\"pages\":[{\"title\":\"X\",\"extract\":\"Words.\",\"pageimage\":\"x.jpg\","
                        "\"thumbnail\":{\"source\":\"http://upload.wikimedia.org/x.jpg\"}}]}}";
    CHECK(ai_parse_wiki(plain, strlen(plain), text, sizeof text, image, sizeof image, file, sizeof file) == 0);
    CHECK_STR(image, "");

    j = data("credit.json", &len);
    CHECK(ai_parse_credit(j, len, credit, sizeof credit, lic, sizeof lic) == 0);
    CHECK_STR(credit, "In\xc3\xaas Tavares from Lisbon & Porto");   /* (its link's tags gone, &amp; a character) */
    CHECK_STR(lic, "CC BY-SA 2.0");
    free(j);
    j = data("credit_none.json", &len);
    CHECK(ai_parse_credit(j, len, credit, sizeof credit, lic, sizeof lic) == -1);
    CHECK_STR(credit, "");
    CHECK_STR(lic, "");
    const char *pd = "{\"query\":{\"pages\":[{\"imageinfo\":[{\"extmetadata\":{\"LicenseShortName\":"
                     "{\"value\":\"Public domain\"}}}]}]}}";
    CHECK(ai_parse_credit(pd, strlen(pd), credit, sizeof credit, lic, sizeof lic) == 0);   /* (a licence alone will do) */
    CHECK_STR(credit, "");
    CHECK_STR(lic, "Public domain");
    /* Commons' "Unknown author" template: the name again, hidden (it read "Unknown authorUnknown author") */
    const char *hid = "{\"query\":{\"pages\":[{\"imageinfo\":[{\"extmetadata\":{\"Artist\":{\"value\":"
                      "\"Unknown author<span style=\\\"display: none;\\\">Unknown author</span>\"},"
                      "\"LicenseShortName\":{\"value\":\"Public domain\"}}}]}]}}";
    CHECK(ai_parse_credit(hid, strlen(hid), credit, sizeof credit, lic, sizeof lic) == 0);
    CHECK_STR(credit, "Unknown author");
    const char *nest = "{\"query\":{\"pages\":[{\"imageinfo\":[{\"extmetadata\":{\"Artist\":{\"value\":"
                       "\"<a href=\\\"x\\\">Ana</a> <DIV STYLE='DISPLAY:NONE'>a<br>b<span>c</span>d</DIV>Lu<img src=x/>z\"}}}]}]}}";
    CHECK(ai_parse_credit(nest, strlen(nest), credit, sizeof credit, lic, sizeof lic) == 0);
    CHECK_STR(credit, "Ana Luz");               /* (what it holds hidden, nested and all; then the rest) */
    free(j);
}

static void pron_is(const char *in, const char *want)
{
    char b[400];
    snprintf(b, sizeof b, "%s", in);
    ai_drop_pronunciation(b);
    CHECKF(!strcmp(b, want), "\"%s\" gave \"%s\", not \"%s\"", in, b, want);
}

/* (made-up names and pronunciations, in the shapes articles' openings have) */
#define W1 "33333333-3333-4333-8333-333333333333"   /* the pianist, as Wikidata names her */

/* Wikidata's way: the addresses, who a search found, an entry's facts and the names it points to */
static void test_wikidata(void)
{
    char u[1700], title[200];
    size_t len;
    ai_cand_t c[4];
    ai_info_t in;
    ai_wd_refs_t refs;
    ai_wd_find_url("Sigur R\xc3\xb3s", NULL, u, sizeof u);
    CHECK_STR(u, "https://www.wikidata.org/w/api.php?action=query&generator=search&gsrlimit=20&prop=entityterms"
                 "&wbetterms=label%7Calias%7Cdescription&wbetlanguage=en&format=json&formatversion=2"
                 "&gsrsearch=haswbstatement%3AP434%20%22Sigur%20R%C3%B3s%22");
    ai_wd_find_url("Night \"Ferry\"", "Q999999913", u, sizeof u);
    CHECKF(strstr(u, "&gsrlimit=10&") && strstr(u, "&gsrsearch=haswbstatement%3AP175%3DQ999999913%20%22Night%20%5C%22Ferry%5C%22%22"),
           "%s", u);
    ai_wd_entity_url("Q999999913", u, sizeof u);
    CHECK_STR(u, "https://www.wikidata.org/w/api.php?action=wbgetentities&ids=Q999999913&props=claims%7Csitelinks%7Clabels"
                 "&languages=en&languagefallback=1&sitefilter=enwiki&format=json");

    /* who is called so: by the name or another name, case and accents apart, a leading "The" too;
     * in Wikidata's order (the answer's own is none), the first three kept and all counted */
    char *b = data("wd_find.json", &len);
    memset(c, 0, sizeof c);
    CHECK(ai_wd_matches(b, len, "Vela", 0, c, 3) == 4);
    CHECK_STR(c[0].qid, "Q999999911");
    CHECK_STR(c[0].about, "made-up rock band");
    CHECK_STR(c[1].qid, "Q999999913");
    CHECK_STR(c[2].qid, "Q999999912");
    CHECK_STR(c[3].qid, "");
    CHECK(ai_wd_matches(b, len, "vela ensemble", 0, c, 1) == 1);
    CHECK_STR(c[0].qid, "Q999999912");
    CHECK(ai_wd_matches(b, len, "Vela", 0, c, 1) == 4);
    CHECK_STR(c[0].qid, "Q999999911");
    CHECK(ai_wd_matches(b, len, "Vel", 0, c, 3) == 0 && ai_wd_matches(b, len, "", 0, c, 3) == 0);
    CHECK(ai_wd_matches(b, len, "Vela", 0, c, 0) == 4);
    free(b);
    b = data("wd_find_one.json", &len);
    CHECK(ai_wd_matches(b, len, "Marta Corvo", 0, c, 3) == 1);
    CHECK_STR(c[0].qid, "Q999999913");
    CHECK_STR(c[0].about, "made-up pianist of Porto");
    free(b);
    b = data("wd_find_none.json", &len);
    CHECK(ai_wd_matches(b, len, "Vela", 0, c, 3) == 0);
    free(b);
    /* those whose name begins with it, a word ending there: the band the albums are under; in
     * Wikidata's order; not those called so, nor for a name of one word */
    b = data("wd_find_band.json", &len);
    memset(c, 0, sizeof c);
    CHECK(ai_wd_matches(b, len, "Corvo Pires", 0, c, 3) == 2);
    CHECK_STR(c[0].qid, "Q999999913");
    CHECK_STR(c[1].qid, "Q999999951");
    memset(c, 0, sizeof c);
    CHECK(ai_wd_near(b, len, "Corvo Pires", c, 2) == 3);
    CHECK_STR(c[0].qid, "Q999999952");
    CHECK_STR(c[0].about, "made-up band");
    CHECK_STR(c[1].qid, "Q999999955");
    CHECK_STR(c[2].qid, "");
    CHECK(ai_wd_near(b, len, "Corvo", c, 2) == 0 && ai_wd_near(b, len, "", c, 2) == 0 && ai_wd_near(b, len, "Os Ventos", c, 2) == 0);
    free(b);
    b = data("wd_find.json", &len);
    CHECK(ai_wd_near(b, len, "Vela", c, 2) == 0);
    free(b);
    /* an album: by its title, the tour of that name isn't it */
    b = data("wd_albums.json", &len);
    CHECK(ai_wd_matches(b, len, "Salt Roads", 1, c, 1) == 1);
    CHECK_STR(c[0].qid, "Q999999932");
    CHECK(ai_wd_matches(b, len, "Salt", 1, c, 1) == 0);
    free(b);

    /* a person: the preferred birthplace and the other one, the one country, the first three
     * genres; a deprecated id, a date nobody knows and one known to the century only passed over */
    b = data("wd_person.json", &len);
    CHECK(ai_wd_parse_entity(b, len, "Q999999913", &in, &refs, title, sizeof title) == 0);
    CHECK_STR(in.name, "Marta Corvo");
    CHECK_STR(in.kind, "Person");
    CHECK_STR(in.mbid, W1);
    CHECK_STR(in.begin, "1948");
    CHECK_STR(in.end, "2017");
    CHECK_STR(title, "Farol Quartet");
    CHECK_STR(refs.place, "Q999999940");
    CHECK_STR(refs.place2, "Q999999941");
    CHECK_STR(refs.land, "Q999999942");
    CHECK_STR(refs.genre[0], "Q999999943");
    CHECK_STR(refs.genre[2], "Q999999945");
    CHECK_STR(refs.kind[0], "");
    CHECK(ai_wd_parse_entity(b, len, "Q999999911", &in, &refs, title, sizeof title) == -1);   /* (not the entry asked for) */
    CHECK(ai_wd_labels_url(&refs, u, sizeof u) == 0 && !u[0]);
    CHECK(ai_wd_parse_entity(b, len, "Q999999913", &in, &refs, title, sizeof title) == 0);
    CHECK(ai_wd_labels_url(&refs, u, sizeof u) == 6);
    CHECK_STR(u, "https://www.wikidata.org/w/api.php?action=wbgetentities&props=labels&languages=en&languagefallback=1"
                 "&format=json&ids=Q999999940%7CQ999999941%7CQ999999942%7CQ999999943%7CQ999999944%7CQ999999945");
    free(b);
    /* the names: the hospital gives way to the town; a genre without a name in English is left out */
    b = data("wd_labels.json", &len);
    ai_wd_apply_labels(b, len, &refs, &in);
    CHECK_STR(in.area, "Porto, Portugal");
    CHECK_STR(in.genres, "fado, jazz");
    CHECK_STR(in.kind, "Person");
    /* ...a hospital and no other place: the country alone */
    refs.place2[0] = '\0';
    ai_wd_apply_labels(b, len, &refs, &in);
    CHECK_STR(in.area, "Portugal");
    /* the names not had: who it is, as far as the entry says */
    ai_wd_apply_labels(NULL, 0, &refs, &in);
    CHECK_STR(in.area, "");
    CHECK_STR(in.genres, "");
    CHECK_STR(in.kind, "Person");
    free(b);

    /* a group: its years (not a person's, nor one before our era), where it formed, no country
     * when it names two, no article; an orchestra by what its kinds are called */
    b = data("wd_group.json", &len);
    CHECK(ai_wd_parse_entity(b, len, "Q999999911", &in, &refs, title, sizeof title) == 0);
    CHECK_STR(in.name, "Vela");
    CHECK_STR(in.kind, "");
    CHECK_STR(in.begin, "1987");
    CHECK_STR(in.end, "");
    CHECK_STR(in.mbid, "");
    CHECK_STR(title, "");
    CHECK_STR(refs.place, "Q999999941");
    CHECK_STR(refs.land, "");
    CHECK_STR(refs.kind[1], "Q999999961");
    free(b);
    b = data("wd_labels.json", &len);
    ai_wd_apply_labels(b, len, &refs, &in);
    CHECK_STR(in.kind, "Orchestra");
    CHECK_STR(in.area, "Porto");
    in.kind[0] = '\0';
    ai_wd_apply_labels(NULL, 0, &refs, &in);
    CHECK_STR(in.kind, "Group");
    /* a country of the past, too long to say whole: not said */
    snprintf(refs.land, sizeof refs.land, "Q999999947");
    ai_wd_apply_labels(b, len, &refs, &in);
    CHECK_STR(in.area, "Porto");
    /* a choir; and what is nothing Wikidata says isn't given a kind */
    in.kind[0] = '\0';
    static const char choir[] = "{\"entities\":{\"Q999999960\":{\"labels\":{\"en\":{\"value\":\"Boys' Choir\"}}}}}";
    snprintf(refs.kind[1], sizeof refs.kind[1], "%s", "");
    ai_wd_apply_labels(choir, sizeof choir - 1, &refs, &in);
    CHECK_STR(in.kind, "Choir");
    in.kind[0] = '\0';
    memset(refs.kind, 0, sizeof refs.kind);
    ai_wd_apply_labels(b, len, &refs, &in);
    CHECK_STR(in.kind, "");
    free(b);
}

static void test_pronunciation(void)
{
    /* phonetic letters in the first brackets: what follows their last semicolon is kept */
    pron_is("Ana Brisa (, BREE-za, Portuguese: [\xcb\x88\xc9\x90n\xc9\x90 \xcb\x88" "b\xc9\xbeiz\xc9\x90] ; born 2 May 1971) is a singer.",
            "Ana Brisa (born 2 May 1971) is a singer.");
    /* none: the brackets go, and one space with them */
    pron_is("Farol (Portuguese pronunciation: [f\xc9\x90\xcb\x88\xc9\xbe\xc9\x94l] fa-ROL) is a band.", "Farol is a band.");
    pron_is("(\xcb\x88x) Farol is a band.", "Farol is a band.");
    /* no phonetic letters: as it is, accents and all */
    pron_is("Ana Brisa (2 May 1971 \xe2\x80\x93 3 June 2011) was a singer.", "Ana Brisa (2 May 1971 \xe2\x80\x93 3 June 2011) was a singer.");
    pron_is("Sigur R\xc3\xb3s (formed 1994; named after a sister) is a band.", "Sigur R\xc3\xb3s (formed 1994; named after a sister) is a band.");
    /* brackets within brackets, none closed, none at all, phonetic ones in a later paragraph: as it is */
    pron_is("Farol (the (old) one: [\xc9\x90]; from Lisbon) plays.", "Farol (from Lisbon) plays.");
    pron_is("Farol (never closed [\xc9\x90] plays.", "Farol (never closed [\xc9\x90] plays.");
    pron_is("Farol plays.", "Farol plays.");
    pron_is("Farol plays.\nLater (said [\xc9\x90]) on.", "Farol plays.\nLater (said [\xc9\x90]) on.");
    pron_is("", "");
}

static void test_kept(void)
{
    char dir[600], p[700], q[700];
    t_mkdtemp(dir, sizeof dir, "artistinfo-kept");
    /* one file for a name however it's written; another for another name */
    ai_cache_path(dir, "The Farol Quartet", "txt", p, sizeof p);
    ai_cache_path(dir, "farol  quartet", "txt", q, sizeof q);
    CHECK_STR(p, q);
    ai_cache_path(dir, "Farol Trio", "txt", q, sizeof q);
    CHECK(strcmp(p, q) != 0);
    CHECKF(strlen(p) == strlen(dir) + 1 + 16 + 4 && !strcmp(p + strlen(p) - 4, ".txt"), "%s", p);

    ai_info_t a, b;
    memset(&a, 0, sizeof a);
    snprintf(a.name, sizeof a.name, "Farol Quartet");
    snprintf(a.kind, sizeof a.kind, "Group");
    snprintf(a.about, sizeof a.about, "a = b, said twice");
    snprintf(a.area, sizeof a.area, "Lisbon, Portugal");
    snprintf(a.begin, sizeof a.begin, "1998");
    snprintf(a.genres, sizeof a.genres, "jazz, fado");
    snprintf(a.mbid, sizeof a.mbid, A1);
    snprintf(a.lang, sizeof a.lang, "en");
    snprintf(a.title, sizeof a.title, "Farol Quartet");
    snprintf(a.credit, sizeof a.credit, "In\xc3\xaas Tavares");
    snprintf(a.licence, sizeof a.licence, "CC BY-SA 2.0");
    snprintf(a.fetched, sizeof a.fetched, "2026-12-14");
    snprintf(a.facts, sizeof a.facts, "wikidata");
    a.has_picture = 1;
    snprintf(a.text, sizeof a.text, "First paragraph.\nSecond one, with text=\nin it.\nname=not a field");
    CHECK(ai_save(p, &a) == 0);
    CHECK(ai_load(p, &b) == 0);
    CHECK(!memcmp(&a, &b, sizeof a));
    /* not one of these files, one cut before its text, none: not an answer */
    FILE *f = fopen(q, "w");
    fputs("something else\nname=X\ntext=\nwords\n", f);
    fclose(f);
    CHECK(ai_load(q, &b) == -1);
    f = fopen(q, "w");
    fputs("fathom-artist 1\nname=X\nkind=Group\n", f);
    fclose(f);
    CHECK(ai_load(q, &b) == -1);
    remove(q);
    CHECK(ai_load(q, &b) == -1);
    /* an album's: who it's by and its label too, and that it's an album's */
    a.album = 1;
    a.has_picture = 0;
    snprintf(a.by, sizeof a.by, "Farol Quartet & Ana Brisa");
    snprintf(a.label, sizeof a.label, "Rio Largo Records");
    CHECK(ai_save(p, &a) == 0);
    CHECK(ai_load(p, &b) == 0);
    CHECK(!memcmp(&a, &b, sizeof a));

    /* the ones it isn't: a list that takes each once, however it's written, and none that is no id */
    ai_skip_t sk = {0}, got;
    CHECK(!ai_skip_has(&sk, "Q5") && !ai_skip_has(NULL, "Q5") && !ai_skip_has(&sk, ""));
    ai_skip_add(&sk, "Q999999911");
    ai_skip_add(&sk, "");
    ai_skip_add(&sk, "q999999911");
    ai_skip_add(&sk, A1);
    ai_skip_add(&sk, "0123456789012345678901234567890123456789");   /* (too long to be one) */
    CHECK(sk.n == 2 && ai_skip_has(&sk, "Q999999911") && ai_skip_has(&sk, A1) && !ai_skip_has(&sk, A2) && !ai_skip_has(&sk, "Q99999991"));
    /* ...kept with an answer, which reads back as it was (its Wikidata entry too) */
    a.album = 0;
    snprintf(a.qid, sizeof a.qid, "Q999999913");
    CHECK(ai_save_not(p, &a, &sk, 1) == 0);                    /* (an answer is never "nobody else") */
    CHECK(ai_load_not(p, &b, &got) == 0 && !memcmp(&a, &b, sizeof a));
    CHECK(got.n == 2 && !strcmp(got.id[0], "Q999999911") && !strcmp(got.id[1], A1));
    CHECK(ai_load(p, &b) == 0 && !memcmp(&a, &b, sizeof a) && ai_load_not(p, &b, NULL) == 0);
    /* ...kept alone: to be looked up (2), or nobody else was found (1); neither is an answer */
    CHECK(ai_save_not(p, NULL, &sk, 0) == 0);
    CHECK(ai_load_not(p, &b, &got) == 2 && got.n == 2 && !b.name[0] && ai_load(p, &b) == -1);
    CHECK(ai_save_not(p, NULL, &sk, 1) == 0);
    CHECK(ai_load_not(p, &b, &got) == 1 && got.n == 2 && !b.name[0] && ai_load(p, &b) == -1);
    /* ...nothing kept, an empty list kept alone, a file that isn't one: none */
    got.n = 5;
    CHECK(ai_load_not(q, &b, &got) == -1 && got.n == 0);
    ai_skip_t empty = {0};
    CHECK(ai_save_not(q, NULL, &empty, 1) == 0 && ai_load_not(q, &b, &got) == -1 && got.n == 0);
    /* ...what isn't an id isn't taken from a file; a full list lets its oldest go */
    f = fopen(q, "w");
    fputs("fathom-artist 1\nname=X\nnot=../../etc\nnot=Q12\nnot=\nnot=Q1x\nnot=" A2 "\nnot=Q12\ntext=\nwords\n", f);
    fclose(f);
    CHECK(ai_load_not(q, &b, &got) == 0 && got.n == 2 && !strcmp(got.id[0], "Q12") && !strcmp(got.id[1], A2));
    for (int i = 0; i < AI_SKIP_MAX + 3; i++) {
        char id[24];
        snprintf(id, sizeof id, "Q%d", 100 + i);
        ai_skip_add(&got, id);
    }
    CHECK(got.n == AI_SKIP_MAX && !ai_skip_has(&got, "Q12") && !ai_skip_has(&got, "Q102") && ai_skip_has(&got, "Q103") &&
          !strcmp(got.id[AI_SKIP_MAX - 1], "Q114"));
    CHECK(ai_save_not(p, &a, &got, 0) == 0 && ai_load_not(p, &b, &sk) == 0 && sk.n == AI_SKIP_MAX && !memcmp(&a, &b, sizeof a));
    /* (a file from before 0.29: no entry, no list) */
    f = fopen(q, "w");
    fputs("fathom-artist 1\nname=X\nmbid=" A1 "\nalbum=0\npicture=0\ntext=\nwords\n", f);
    fclose(f);
    CHECK(ai_load_not(q, &b, &got) == 0 && got.n == 0 && !b.qid[0] && !strcmp(b.mbid, A1) && !strcmp(b.text, "words\n"));
    t_rm_rf(dir);
}

/* ---------- an album's ---------- */

#define RG1 "0f0f0f0f-0000-4000-8000-000000000001"   /* the quartet's "Tide Tables" */
#define RG2 "0f0f0f0f-0000-4000-8000-000000000002"   /* Vela's of the same title */
#define RG9 "0f0f0f0f-0000-4000-8000-000000000009"   /* the quartet's single of the title */

static void test_album(void)
{
    char url[2600], p[700], q[700];
    size_t len;
    ai_cand_t c[4];
    ai_info_t in;
    ai_wd_album_refs_t refs;
    char title[200], id[40], qid[24];

    /* the search: the title and the artist's name, each a phrase, among those with a release group's id */
    ai_wd_album_url("Tide \"Tables\"", "Farol Quartet", url, sizeof url);
    CHECKF(strstr(url, "gsrsearch=haswbstatement%3AP436%20%22Tide%20%5C%22Tables%5C%22%22%20%22Farol%20Quartet%22") != NULL, "%s", url);
    ai_wd_album_url("Tide Tables", "", url, sizeof url);
    CHECKF(strstr(url, "haswbstatement%3AP436%20%22Tide%20Tables%22") && !strstr(url, "%22%20%22"), "%s", url);
    ai_rg_url(RG1, url, sizeof url);
    CHECK_STR(url, "https://musicbrainz.org/ws/2/release-group/" RG1 "?inc=url-rels+genres&fmt=json");

    /* its answer: those called so (an edition's notes apart), the albums before the single of the name
     * whatever their rank; the one with a subtitle only as such */
    char *b = data("wd_find_album.json", &len);
    CHECK(ai_wd_albums(b, len, "Tide Tables (Remastered)", c, 4) == 3);
    CHECK_STR(c[0].qid, "Q999999801");
    CHECK_STR(c[1].qid, "Q999999802");               /* ("album by singer-songwriter ...": an album) */
    CHECK_STR(c[2].qid, "Q999999804");
    CHECK_STR(c[0].about, "2003 studio album by Farol Quartet");
    memset(c, 0, sizeof c);
    CHECK(ai_wd_albums(b, len, "Tide Tables", c, 2) == 3 && !strcmp(c[1].qid, "Q999999802") && !c[2].qid[0]);
    CHECK(ai_wd_albums(b, len, "Tide", c, 4) == 0 && ai_wd_albums(b, len, "Low Water Marks", c, 4) == 0);
    CHECK(ai_wd_albums_under(b, len, "Tide Tables", c, 4) == 1);
    CHECK_STR(c[0].qid, "Q999999805");
    free(b);
    b = data("wd_find_album_under.json", &len);
    CHECK(ai_wd_albums(b, len, "Tide Tables", c, 4) == 0);
    CHECK(ai_wd_albums_under(b, len, "Tide Tables", c, 4) == 2);
    CHECK_STR(c[0].qid, "Q999999801");               /* "Tide Tables: The Best of ..." */
    CHECK_STR(c[1].qid, "Q999999802");               /* "Tide Tables (Vela album)" */
    CHECK(ai_wd_albums_under(b, len, "Tide", c, 4) == 0 && ai_wd_albums_under(b, len, "Low", c, 4) == 0);
    free(b);

    /* its entry: what it is (its form before "album"), who by, the first of its dates, one label, its genres */
    b = data("wd_album.json", &len);
    CHECK(ai_wd_parse_album(b, len, "Q999999801", &in, &refs, title, sizeof title) == 0);
    CHECK(in.album == 1);
    CHECK_STR(in.name, "Tide Tables");
    CHECK_STR(in.begin, "2003");
    CHECK_STR(in.mbid, RG1);
    CHECK_STR(title, "Tide Tables (album)");
    CHECK_STR(refs.kind[0], "Q999999861");
    CHECK_STR(refs.kind[1], "Q999999860");
    CHECK_STR(refs.by[0], "Q999999901");
    CHECK_STR(refs.by[1], "");
    CHECK_STR(refs.label, "Q999999870");
    CHECK_STR(refs.genre[1], "Q999999943");
    CHECK(ai_wd_parse_album(b, len, "Q999999802", &in, &refs, title, sizeof title) == -1);
    CHECK(ai_wd_album_labels_url(&refs, url, sizeof url) == 0 && !url[0]);
    CHECK(ai_wd_parse_album(b, len, "Q999999801", &in, &refs, title, sizeof title) == 0);
    CHECK(ai_wd_album_labels_url(&refs, url, sizeof url) == 6);
    CHECKF(strstr(url, "&ids=Q999999901%7CQ999999870%7CQ999999945%7CQ999999943%7CQ999999861%7CQ999999860") != NULL, "%s", url);
    free(b);
    b = data("wd_album_labels.json", &len);
    CHECK(ai_wd_apply_album_labels(b, len, &refs, &in, "Farol Quartet") == 2);
    CHECK_STR(in.by, "Farol Quartet");
    CHECK_STR(in.label, "Rio Largo Records");
    CHECK_STR(in.genres, "jazz, fado");
    CHECK_STR(in.kind, "Studio album");
    CHECK(ai_wd_apply_album_labels(b, len, &refs, &in, "The Farol Quartet & Ana Brisa") == 2);
    CHECK(ai_wd_apply_album_labels(b, len, &refs, &in, "Vela") == 0);
    CHECK(ai_wd_apply_album_labels(b, len, &refs, &in, "") == 1);
    CHECK(ai_wd_apply_album_labels(NULL, 0, &refs, &in, "Vela") == 1 && !in.by[0] && !in.kind[0] && !in.label[0]);
    char *bare = data("wd_album_bare.json", &len);
    CHECK(ai_wd_parse_album(bare, len, "Q999999803", &in, &refs, title, sizeof title) == 0 && !title[0] && !in.begin[0] && !in.mbid[0]);
    free(bare);
    len = strlen(b);
    CHECK(ai_wd_apply_album_labels(b, len, &refs, &in, "Vela") == 1);    /* (it names nobody) */
    CHECK_STR(in.kind, "EP");
    free(b);
    CHECK(ai_by_matches("Bob Marley & The Wailers", "Bob Marley") && ai_by_matches("Vela", "VELA") && ai_by_matches("Ana Brisa", "Farol Quartet con Ana Brisa"));
    CHECK(!ai_by_matches("Vela", "Farol Quartet") && !ai_by_matches("", "Vela") && !ai_by_matches("Vela", "") && !ai_by_matches("Velas", "Vela"));

    /* MusicBrainz's: the album of that title by that artist before a single of it, somebody else's never */
    b = data("mb_rgs.json", &len);
    CHECK(ai_pick_album(b, len, "Farol Quartet", "Tide Tables", &in, id) == 0);
    CHECK_STR(id, RG1);
    CHECK_STR(in.name, "Tide Tables (Deluxe Edition)");
    CHECK_STR(in.by, "Farol Quartet & Ana Brisa");
    CHECK_STR(in.kind, "Live album");
    CHECK_STR(in.begin, "2003");
    CHECK(in.album == 1);
    CHECK(ai_pick_album(b, len, "Vela", "Tide Tables", &in, id) == 0);
    CHECK_STR(id, RG2);
    CHECK_STR(in.kind, "Album");
    CHECK_STR(in.begin, "1971");
    CHECK(ai_pick_album(b, len, "Farol Quartet & Ana Brisa", "Tide Tables", &in, id) == 0 && !strcmp(id, RG1));
    CHECK(ai_pick_album(b, len, "", "Tide Tables", &in, id) == 0 && !strcmp(id, RG2));      /* (anyone's: the first album) */
    CHECK(ai_pick_album(b, len, "Nobody Known", "Tide Tables", &in, id) == -1);
    CHECK(ai_pick_album(b, len, "Farol Quartet", "Low Water", &in, id) == -1);
    /* not that album: the single of the title, which is theirs too; nor that: none */
    ai_skip_t not_rg = {1, {RG1}};
    CHECK(ai_pick_album_not(b, len, "Farol Quartet", "Tide Tables", &not_rg, &in, id) == 0);
    CHECK_STR(id, RG9);
    CHECK_STR(in.kind, "Single");
    ai_skip_add(&not_rg, RG9);
    CHECK(ai_pick_album_not(b, len, "Farol Quartet", "Tide Tables", &not_rg, &in, id) == -1);
    CHECK(ai_pick_album_not(b, len, "", "Tide Tables", &not_rg, &in, id) == 0 && !strcmp(id, RG2));
    free(b);
    static const char ONLY_SINGLE[] = "{\"release-groups\":[{\"id\":\"" RG2 "\",\"title\":\"Tide Tables\",\"primary-type\":\"Single\","
                                      "\"artist-credit\":[{\"name\":\"Vela\",\"artist\":{\"id\":\"" A2 "\",\"name\":\"Vela\"}}]}]}";
    CHECK(ai_pick_album(ONLY_SINGLE, strlen(ONLY_SINGLE), "Vela", "Tide Tables", &in, id) == 0);
    CHECK_STR(in.kind, "Single");
    CHECK_STR(in.begin, "");
    b = data("mb_rg.json", &len);
    memset(&in, 0, sizeof in);
    CHECK(ai_parse_rg(b, len, &in, qid) == 0);
    CHECK_STR(in.genres, "choro, jazz, fado");
    CHECK_STR(qid, "Q999999801");
    CHECK(ai_parse_rg("[]", 2, &in, qid) == -1 && ai_parse_rg("{\"id\":\"x\"}", 10, &in, qid) == -1);
    free(b);

    /* what's kept: a file of its own for the artist and the title, never an artist's */
    ai_album_cache_path("d", "Farol Quartet", "Tide Tables", p, sizeof p);
    ai_album_cache_path("d", "the farol  quartet", "TIDE TABLES (Remastered)", q, sizeof q);
    CHECKF(!strncmp(p, "d/al-", 5) && strlen(p) == 5 + 16 + 4 && !strcmp(p + strlen(p) - 4, ".txt"), "%s", p);
    CHECK(strcmp(p, q) != 0);                        /* (another edition: its own) */
    ai_album_cache_path("d", "the farol  quartet", "TIDE  TABLES", q, sizeof q);
    CHECK_STR(p, q);
    ai_album_cache_path("d", "Vela", "Tide Tables", q, sizeof q);
    CHECK(strcmp(p, q) != 0);
    ai_album_cache_path("d", "", "Tide Tables", q, sizeof q);
    CHECK(strcmp(p, q) != 0);
    ai_album_cache_path("d", "Farol Quartet Tide", "Tables", q, sizeof q);
    CHECK(strcmp(p, q) != 0);
    ai_cache_path("d", "Tide Tables", "txt", q, sizeof q);
    CHECK(strcmp(p, q) != 0);

    /* a title without its edition's notes */
    cf_title_plain("Back to Black (Deluxe Edition)", title, sizeof title);
    CHECK_STR(title, "Back to Black");
    cf_title_plain("Abbey Road - Remastered", title, sizeof title);
    CHECK_STR(title, "Abbey Road");
    cf_title_plain("Tide Tables (Live in Porto)", title, sizeof title);
    CHECK_STR(title, "Tide Tables (Live in Porto)");
    cf_title_plain(NULL, title, sizeof title);
    CHECK_STR(title, "");
}

/* ---------- the worker ---------- */

static int n_mb, n_other, n_dl, n_find;           /* (n_find: Wikidata asked who is called so) */
static int wd_down, wd_big, wd_labels_down;      /* Wikidata: no answer; an entry too long to read; the names not coming */
static int stage_find;                           /* ai_progress as Wikidata was asked who it is */
static int net_down, no_wikidata, no_article, no_credit, no_picture, unknown;
static int mb_busy, wiki_down, dl_fail, dl_big;   /* MusicBrainz busy this many times more; no answer; a download failing, too big */
static int stage_at[3], again_seen;               /* ai_progress as the album search, the article's name and the credit were asked */
static char asked_album[8], asked_artist[40];          /* (asked_artist: the last artist MusicBrainz was asked for by id) */
static int al_mode, al_find, n_alfind;            /* an album is looked up; what Wikidata's search finds (below); how many searches */

static long give(const char *name, char *buf, size_t cap)
{
    size_t len;
    char *b = data(name, &len);
    if (!b || len >= cap) { free(b); return -1; }
    memcpy(buf, b, len + 1);
    free(b);
    return (long)len;
}

static long fake_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    if (net_down) return -1;
    int again = 0, stage = ai_progress(&again);
    if (strstr(url, "/release-group/")) stage_at[0] = stage;
    else if (strstr(url, "props=sitelinks&")) stage_at[1] = stage;
    else if (strstr(url, "prop=imageinfo")) stage_at[2] = stage;
    again_seen |= again;
    if (strstr(url, "musicbrainz.org")) {
        n_mb++;
        if (mb_busy > 0) { mb_busy--; return -1; }
        if (al_mode && strstr(url, "/release-group/?query=")) return unknown ? snprintf(buf, cap, "{\"release-groups\":[]}") : give("mb_rgs.json", buf, cap);
        if (al_mode && strstr(url, "/release-group/" RG1 "?")) return give("mb_rg.json", buf, cap);
        if (al_mode) return -3;
        if (strstr(url, "/release-group/")) { snprintf(asked_album, sizeof asked_album, "yes"); return give("mb_albums.json", buf, cap); }
        /* (two named together aren't known as one; the first of them is) */
        if (strstr(url, "/artist/?query=") && strstr(url, "%20con%20")) return snprintf(buf, cap, "{\"artists\":[]}");
        if (strstr(url, "/artist/?query=artist%3A%22Ana%20Brisa%22&") && !unknown)
            return snprintf(buf, cap, "{\"artists\":[{\"id\":\"" A1 "\",\"name\":\"Ana Brisa\"}]}");
        if (strstr(url, "/artist/?query=")) return unknown ? snprintf(buf, cap, "{\"artists\":[]}") : give("mb_artists.json", buf, cap);
        if (strstr(url, "/artist/" A1 "?")) {
            snprintf(asked_artist, sizeof asked_artist, A1);
            return give(no_wikidata ? "mb_artist_plain.json" : "mb_artist.json", buf, cap);
        }
        if (strstr(url, "/artist/" A2 "?")) {
            snprintf(asked_artist, sizeof asked_artist, A2);
            return give("mb_artist_plain.json", buf, cap);
        }
        return -3;
    }
    if (strstr(url, "generator=search") && strstr(url, "haswbstatement%3AP434%20")) {
        n_find++;
        stage_find = stage;
        if (wd_down) return -1;
        return give(strstr(url, "%22Marta%20Corvo%22") ? "wd_find_one.json" : strstr(url, "%22Vela%22") ? "wd_find.json"
                  : strstr(url, "%22Corvo%20Pires%22") ? "wd_find_band.json" : "wd_find_none.json", buf, cap);
    }
    /* an album's search: al_find 0 several of the title (and one with a subtitle), 1 only with a subtitle
     * (two of them), 2 one with a subtitle that names nobody, 3 none */
    if (strstr(url, "generator=search") && strstr(url, "haswbstatement%3AP436%20")) {
        n_alfind++;
        stage_find = stage;
        if (wd_down) return -1;
        if (!strstr(url, "%22Tide%20Tables%22") || al_find == 3) return give("wd_find_none.json", buf, cap);
        if (al_find == 2)
            return snprintf(buf, cap, "{\"query\":{\"pages\":[{\"title\":\"Q999999803\",\"index\":1,\"entityterms\":{\"label\":"
                                      "[\"Tide Tables \xe2\x80\x93 Music from the Film\"],\"description\":[\"soundtrack album; various artists\"]}}]}}");
        return give(al_find == 1 ? "wd_find_album_under.json" : "wd_find_album.json", buf, cap);
    }
    n_other++;
    if (al_mode && strstr(url, "props=claims")) {
        if (wd_big) return -2;
        return strstr(url, "ids=Q999999801&") ? give("wd_album.json", buf, cap)
             : strstr(url, "ids=Q999999802&") ? give("wd_album_other.json", buf, cap)
             : strstr(url, "ids=Q999999803&") ? give("wd_album_bare.json", buf, cap) : -3;
    }
    if (al_mode && strstr(url, "props=labels")) return wd_labels_down ? -1 : give("wd_album_labels.json", buf, cap);
    if (al_mode && strstr(url, "wikipedia.org") && strstr(url, "Tide%20Tables"))
        return wiki_down ? -1 : give(no_article ? "wiki_missing.json" : "wiki_album.json", buf, cap);
    if (strstr(url, "generator=search"))
        return give(strstr(url, "haswbstatement%3AP175%3DQ999999913%20%22Salt%20Roads%22") ||
                    strstr(url, "haswbstatement%3AP175%3DQ999999952%20%22Salt%20Roads%20Tour%22") ? "wd_albums.json"
                                                                                                     : "wd_find_none.json", buf, cap);
    if (strstr(url, "props=claims")) {
        if (wd_big) return -2;
        return strstr(url, "ids=Q999999913&") ? give("wd_person.json", buf, cap)
             : strstr(url, "ids=Q999999911&") ? give("wd_group.json", buf, cap) : -3;
    }
    if (strstr(url, "props=labels")) return wd_labels_down ? -1 : give("wd_labels.json", buf, cap);
    if (strstr(url, "wikidata.org")) return give("wikidata.json", buf, cap);
    if (strstr(url, "prop=imageinfo")) return give(no_credit ? "credit_none.json" : "credit.json", buf, cap);
    if (strstr(url, "wikipedia.org")) return wiki_down ? -1 : give(no_article ? "wiki_missing.json" : "wiki.json", buf, cap);
    return -3;
}

static int64_t fake_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                             const volatile int *abort)
{
    (void)progress; (void)ctx; (void)abort;
    n_dl++;
    if (dl_fail) return -1;
    if (dl_big) return HTTP_ERR_TOO_BIG;
    if (no_picture || !strstr(url, "upload.wikimedia.org")) return -3;
    size_t len;
    char *b = t_slurp("tests/data/covers/cover.jpg", &len);
    FILE *f = b ? fopen(path, "wb") : NULL;
    if (f) { fwrite(b, 1, len, f); fclose(f); }
    free(b);
    return f ? (int64_t)len : -1;
}

static ai_req_t req(const char *name, const char *album)
{
    ai_req_t r;
    memset(&r, 0, sizeof r);
    snprintf(r.name, sizeof r.name, "%s", name);
    snprintf(r.album, sizeof r.album, "%s", album);
    r.w = 320;
    r.h = 120;
    r.fade_from = 40;
    r.bg = 0x102030;
    return r;
}

static int ask(const char *name, const char *album, int again)
{
    ai_req_t r = req(name, album);
    asked_album[0] = '\0';
    CHECK(ai_ask(&r, again) == 0);
    int st = 0;
    for (int i = 0; i < 1000 && (st = ai_state()) == 0; i++) usleep(5000);
    return st;
}

static int ask_album(const char *artist, const char *album, int again)
{
    ai_req_t r = req(artist, album);
    r.is_album = 1;
    CHECK(ai_ask(&r, again) == 0);
    int st = 0;
    for (int i = 0; i < 1000 && (st = ai_state()) == 0; i++) usleep(5000);
    return st;
}

/* "Not the right artist", "Not the right album": the one shown passed over,
 * the next looked for, and what's kept of it (the worker started, in dir) */
static void worker_not_this(const char *dir)
{
    char txt[700], jpg[700];
    ai_info_t in;
    ai_skip_t sk;
    /* several of the name, and the one with that album is shown: not her. None of the others
     * has the album, MusicBrainz knows nobody of the name: nobody else, which is what's kept */
    ai_cache_path(dir, "Vela", "txt", txt, sizeof txt);
    ai_cache_path(dir, "Vela", "jpg", jpg, sizeof jpg);
    CHECK(ask("Vela", "Salt Roads", AI_AGAIN) == 1);
    CHECK(ai_get(&in) == 0 && ai_skipped() == 0);
    CHECK_STR(in.name, "Marta Corvo");
    CHECK_STR(in.qid, "Q999999913");
    CHECK_STR(in.mbid, W1);
    CHECK(ai_load_not(txt, &in, &sk) == 0 && sk.n == 0 && !strcmp(in.qid, "Q999999913") && t_file_size(jpg) > 0);
    /* ...said with no network: the lookup fails, but it's kept as said, and her answer is gone */
    net_down = 1;
    CHECK(ask("Vela", "Salt Roads", AI_NOT_THIS) == -2);
    CHECK(ai_load_not(txt, &in, &sk) == 2 && sk.n == 2 && ai_skip_has(&sk, "Q999999913") && ai_skip_has(&sk, W1));
    CHECK(ask("Vela", "Salt Roads", AI_NOT_THIS) == -2);       /* (<Play> tries again: nothing more is passed over) */
    CHECK(ai_load_not(txt, &in, &sk) == 2 && sk.n == 2);
    net_down = 0;
    /* ...the screen opened again later: looked up then, without her */
    n_mb = n_find = 0;
    CHECK(ask("Vela", "Salt Roads", AI_KEPT) == -3);
    CHECKF(ai_skipped() == 2 && n_find == 1 && n_mb == 2, "%d passed over, %d searches, %d MusicBrainz", ai_skipped(), n_find, n_mb);
    CHECK(ai_load_not(txt, &in, &sk) == 1 && sk.n == 2 && !t_exists(jpg) && ai_kept("Vela") == 1);
    /* ...and from then on said at once, nothing asked, the network there or not */
    n_mb = n_find = n_other = 0;
    CHECK(ask("Vela", "Salt Roads", AI_KEPT) == -3 && ai_skipped() == 2);
    net_down = 1;
    CHECK(ask("Vela", "Salt Roads", AI_KEPT) == -3 && ai_skipped() == 2 && ai_get(&in) == -1);
    CHECK(ask("Vela", "Salt Roads", AI_AGAIN) == -2);          /* (from the start, and it can't be asked: still what's kept) */
    CHECK(ai_load_not(txt, &in, &sk) == 1 && sk.n == 2);
    net_down = 0;
    CHECKF(n_mb + n_find + n_other == 0, "%d asked", n_mb + n_find + n_other);
    /* Look up again from there: from the start, nobody passed over: her again, kept so */
    CHECK(ask("Vela", "Salt Roads", AI_AGAIN) == 1);
    CHECK(ai_get(&in) == 0 && ai_skipped() == 0 && !strcmp(in.name, "Marta Corvo"));
    CHECK(ai_load_not(txt, &in, &sk) == 0 && sk.n == 0 && t_file_size(jpg) > 0);

    /* no album to go by: the first Wikidata ranks, an orchestra; not it: the next it ranks,
     * kept with the one it isn't; Look up again keeps to that */
    CHECK(ask("Vela", "", AI_AGAIN) == 1);
    CHECK(ai_get(&in) == 0 && !strcmp(in.name, "Vela") && !strcmp(in.qid, "Q999999911") && !in.mbid[0]);
    CHECK(ask("Vela", "", AI_NOT_THIS) == 1);
    CHECK(ai_get(&in) == 0 && ai_skipped() == 1);
    CHECK_STR(in.name, "Marta Corvo");
    CHECK(ai_load_not(txt, &in, &sk) == 0 && sk.n == 1 && !strcmp(sk.id[0], "Q999999911") && !strcmp(in.qid, "Q999999913"));
    net_down = 1;
    CHECK(ask("Vela", "", AI_KEPT) == 1 && ai_get(&in) == 0 && !strcmp(in.name, "Marta Corvo") && ai_skipped() == 1);
    net_down = 0;
    CHECK(ask("Vela", "", AI_AGAIN) == 1 && ai_get(&in) == 0 && !strcmp(in.name, "Marta Corvo") && ai_skipped() == 1);
    /* ...not her either: the two after them have no entry to read here, MusicBrainz nobody: nobody else */
    CHECK(ask("Vela", "", AI_NOT_THIS) == -3 && ai_skipped() == 3);
    CHECK(ai_load_not(txt, &in, &sk) == 1 && sk.n == 3 && ai_skip_has(&sk, W1) && !t_exists(jpg));
    remove(txt);

    /* one kept before entries were kept (her MusicBrainz id alone): not her. Wikidata's one of
     * the name is read, is her by that id, and is passed over by its entry from then on */
    ai_cache_path(dir, "Marta Corvo", "txt", txt, sizeof txt);
    memset(&in, 0, sizeof in);
    snprintf(in.name, sizeof in.name, "Marta Corvo");
    snprintf(in.mbid, sizeof in.mbid, W1);
    snprintf(in.facts, sizeof in.facts, "wikidata");
    CHECK(ai_save(txt, &in) == 0);
    net_down = 1;
    CHECK(ask("Marta Corvo", "", AI_KEPT) == 1 && ai_get(&in) == 0 && !in.qid[0]);
    net_down = 0;
    n_mb = n_find = 0;
    CHECK(ask("Marta Corvo", "", AI_NOT_THIS) == -3);
    CHECKF(ai_skipped() == 2 && n_find == 1 && n_mb == 1, "%d passed over, %d searches, %d MusicBrainz", ai_skipped(), n_find, n_mb);
    CHECK(ai_load_not(txt, &in, &sk) == 1 && sk.n == 2 && ai_skip_has(&sk, W1) && ai_skip_has(&sk, "Q999999913"));
    remove(txt);

    /* MusicBrainz's way (Wikidata knows nobody called so): the first of that very name; not
     * them: the next of it; not them either: the one it's another name of, whose answer doesn't
     * come here: the lookup fails, and what's said so far stays said */
    ai_cache_path(dir, "Farol Quartet", "txt", txt, sizeof txt);
    CHECK(ask("Farol Quartet", "", AI_AGAIN) == 1);
    CHECK(ai_get(&in) == 0 && !in.facts[0]);
    char first[40];
    snprintf(first, sizeof first, "%s", in.mbid);
    asked_artist[0] = '\0';
    CHECK(ask("Farol Quartet", "", AI_NOT_THIS) == 1);
    CHECK(ai_get(&in) == 0 && ai_skipped() >= 1 && strcmp(in.mbid, first) != 0);
    CHECKF(!strcmp(asked_artist, A1), "the artist asked for: %s", asked_artist);
    CHECK(ask("Farol Quartet", "", AI_NOT_THIS) == -2);
    CHECK(ai_load_not(txt, &in, &sk) == 2 && ai_skip_has(&sk, A1) && ai_skip_has(&sk, A2) && !ai_skip_has(&sk, A3));
    CHECK(ask("Farol Quartet", "", AI_AGAIN) == -2 && ai_skipped() == sk.n);   /* (Look up again: they stay passed over) */
    remove(txt);
    CHECK(ask("Farol Quartet", "Night Ferry", AI_KEPT) == 1);  /* (as the tests after this expect it kept) */
    CHECK(ai_get(&in) == 0 && !strcmp(in.mbid, A1) && ai_skipped() == 0);

    /* an album: not the album shown (Wikidata's). The others of the title there are somebody
     * else's or can't be read; MusicBrainz has their single of the title: that; not it
     * either: no other album */
    al_mode = 1;
    ai_album_cache_path(dir, "Farol Quartet", "Tide Tables", txt, sizeof txt);
    CHECK(ask_album("Farol Quartet", "Tide Tables", AI_AGAIN) == 1);
    CHECK(ai_get(&in) == 0 && !strcmp(in.qid, "Q999999801") && !strcmp(in.mbid, RG1) && ai_skipped() == 0);
    CHECK(ask_album("Farol Quartet", "Tide Tables", AI_NOT_THIS) == 1);
    CHECK(ai_get(&in) == 0 && in.album == 1 && ai_skipped() == 2);
    CHECK_STR(in.mbid, RG9);
    CHECK_STR(in.kind, "Single");
    CHECK_STR(in.facts, "");
    CHECK(ask_album("Farol Quartet", "Tide Tables", AI_NOT_THIS) == -3 && ai_skipped() == 3);
    CHECK(ai_load_not(txt, &in, &sk) == 1 && sk.n == 3 && ai_skip_has(&sk, RG9) && ai_skip_has(&sk, "Q999999801"));
    net_down = 1;
    CHECK(ask_album("Farol Quartet", "Tide Tables", AI_KEPT) == -3 && ai_skipped() == 3);
    net_down = 0;
    CHECK(ask_album("Farol Quartet", "Tide Tables", AI_AGAIN) == 1);
    CHECK(ai_get(&in) == 0 && !strcmp(in.mbid, RG1) && ai_skipped() == 0);
    CHECK(ai_load_not(txt, &in, &sk) == 0 && sk.n == 0);
    al_mode = 0;
}

/* An album looked up by the worker (started by test_worker, in dir) */
static void worker_albums(const char *dir)
{
    static uint16_t px[320 * 120];
    char txt[700];
    ai_info_t in;
    al_mode = 1;
    n_mb = n_other = n_dl = n_alfind = n_find = 0;
    CHECK(ai_album_kept("Farol Quartet", "Tide Tables") == 0);
    /* Wikidata's way, all of it: the album before the single of its name, its facts, the article; no picture asked for */
    CHECK(ask_album("Farol Quartet", "Tide Tables", 0) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK(in.album == 1 && !in.partial && !in.has_picture);
    CHECK_STR(in.facts, "wikidata");
    CHECK_STR(in.name, "Tide Tables");
    CHECK_STR(in.by, "Farol Quartet");
    CHECK_STR(in.kind, "Studio album");
    CHECK_STR(in.begin, "2003");
    CHECK_STR(in.label, "Rio Largo Records");
    CHECK_STR(in.genres, "jazz, fado");
    CHECK_STR(in.about, "2003 studio album by Farol Quartet");
    CHECK_STR(in.title, "Tide Tables (album)");
    CHECK_STR(in.mbid, RG1);
    CHECK(!strncmp(in.text, "Tide Tables is the made-up second album", 39) && in.fetched[0]);
    CHECKF(n_mb == 0 && n_alfind == 1 && n_find == 0 && n_other == 3 && n_dl == 0 && stage_find == 1,
           "%d MusicBrainz, %d searches, %d others, %d downloads", n_mb, n_alfind, n_other, n_dl);
    CHECK(ai_picture(px) == 0);
    CHECK(ai_album_kept("Farol Quartet", "Tide Tables") == 1 && ai_album_kept("Vela", "Tide Tables") == 0);
    CHECK(ai_kept("Tide Tables") == 0);
    /* kept: the network gone, nothing asked; and its file isn't its artist's, nor an artist's an album's */
    net_down = 1;
    CHECK(ask_album("the farol quartet", "tide tables", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.album == 1 && !strcmp(in.label, "Rio Largo Records"));
    CHECK(ask_album("Farol Quartet", "Tide Tables", 1) == -2);          /* (asked afresh: no network) */
    net_down = 0;
    ai_album_cache_path(dir, "Farol Quartet", "Tide Tables", txt, sizeof txt);
    CHECK(access(txt, F_OK) == 0);
    /* another's album of the title: the quartet's is passed over (it says whose it is) */
    n_other = 0;
    CHECK(ask_album("Vela", "Tide Tables", 0) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.by, "Vela");
    CHECK_STR(in.begin, "1971");
    CHECK_STR(in.kind, "Album");
    CHECK_STR(in.title, "Tide Tables (Vela album)");
    CHECKF(n_other == 5, "%d others", n_other);      /* two entries and their names, the article */
    /* nobody's of those called so, nor the one with a subtitle: MusicBrainz, which knows none by them either */
    n_mb = 0;
    CHECK(ask_album("Nobody Known", "Tide Tables", 0) == -3);
    CHECKF(n_mb == 1 && stage_at[0] == 4, "%d MusicBrainz, stage %d", n_mb, stage_at[0]);
    CHECK(ai_album_kept("Nobody Known", "Tide Tables") == 0);
    /* an edition's notes in the library's title: asked as it is, then without them */
    n_alfind = 0;
    CHECK(ask_album("Farol Quartet", "Tide Tables (Deluxe Edition)", 0) == 1);
    CHECK(ai_get(&in) == 0 && !strcmp(in.kind, "Studio album") && n_alfind == 2);
    /* called so only with a subtitle: theirs when it says so, never somebody else's */
    al_find = 1;
    n_mb = 0;
    CHECK(ask_album("Farol Quartet", "Tide Tables", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.facts, "wikidata");
    CHECK_STR(in.by, "Farol Quartet");
    CHECK(n_mb == 0);
    wd_labels_down = 1;                              /* (whose it is can't be asked: not taken, MusicBrainz's way) */
    CHECK(ask_album("Farol Quartet", "Tide Tables", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.facts, "");
    wd_labels_down = 0;
    unknown = 1;
    CHECK(ask_album("Somebody Else", "Tide Tables", 0) == -3);
    unknown = 0;
    /* by various artists: by its title alone; one alone is taken (with a subtitle too), several aren't told apart */
    al_find = 2;
    n_mb = 0;
    CHECK(ask_album("", "Tide Tables", 0) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.facts, "wikidata");
    CHECK_STR(in.kind, "EP");
    CHECK_STR(in.about, "soundtrack album; various artists");
    CHECK(n_mb == 0 && !in.text[0] && !in.partial);
    CHECK(ai_album_kept("", "Tide Tables") == 1);
    al_find = 0;
    CHECK(ask_album("", "Tide Tables", 1) == 1);     /* (several of the title: MusicBrainz's, asked for various artists') */
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.facts, "");
    CHECK_STR(in.by, "Vela");
    CHECKF(n_mb == 2 && !in.text[0], "%d MusicBrainz", n_mb);
    /* Wikidata not answering: MusicBrainz's way, all of it (the album's own answer for its genres and its entry) */
    wd_down = 1;
    n_mb = n_alfind = 0;
    mb_busy = 2;
    again_seen = 0;
    CHECK(ask_album("Farol Quartet", "Tide Tables", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK(in.album == 1 && !in.partial);
    CHECK_STR(in.facts, "");
    CHECK_STR(in.name, "Tide Tables (Deluxe Edition)");
    CHECK_STR(in.by, "Farol Quartet & Ana Brisa");
    CHECK_STR(in.kind, "Live album");
    CHECK_STR(in.genres, "choro, jazz, fado");
    CHECK_STR(in.mbid, RG1);
    CHECK(in.text[0] && in.title[0]);
    CHECKF(n_mb == 4 && n_alfind == 2 && again_seen, "%d MusicBrainz, %d searches, again %d", n_mb, n_alfind, again_seen);
    /* ...and Wikipedia not answering then: in part, not kept */
    wiki_down = 1;
    CHECK(ask_album("Farol Quartet", "Tide Tables", 1) == 1);
    CHECK(ai_get(&in) == 0 && in.partial && !in.text[0]);
    wiki_down = 0;
    wd_down = 0;
    /* an entry too long to read: the next of the title, here nobody's: MusicBrainz's */
    wd_big = 1;
    CHECK(ask_album("Farol Quartet", "Tide Tables", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.facts, "");
    wd_big = 0;
    /* no network at all */
    net_down = 1;
    CHECK(ask_album("Farol Quartet", "Low Water", 0) == -2);
    net_down = 0;
    al_mode = al_find = 0;
}

static void test_worker(void)
{
    char dir[600], txt[700], jpg[700];
    static uint16_t px[320 * 120];
    ai_info_t in;
    t_mkdtemp(dir, sizeof dir, "artistinfo");
    ai_set_fetch(fake_fetch);
    ai_set_download(fake_download);
    cf_set_mb_gap_ms(0);
    cf_set_apple_gap_ms(0);
    ai_set_retry_ms(10);
    CHECK(ai_state() == -1);
    CHECK(ai_ask(&(ai_req_t){.name = "X"}, 0) == -1);          /* (not started) */
    CHECK(ai_start(dir) == 0);
    CHECK(ai_kept("Farol Quartet") == 0);

    /* Wikidata knows nobody of that name: MusicBrainz's way, all of it: who by the album, the
     * facts, the article, the picture and its credit */
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.facts, "");
    CHECKF(n_find == 1 && stage_find == 1, "%d Wikidata searches, at stage %d", n_find, stage_find);
    CHECK_STR(in.mbid, A1);
    CHECK_STR(in.name, "Farol Quartet");
    CHECK_STR(in.area, "Lisbon, Portugal");
    CHECK_STR(in.lang, "en");
    CHECK_STR(in.title, "Farol Quartet");
    CHECK_STR(in.credit, "In\xc3\xaas Tavares from Lisbon & Porto");
    CHECK_STR(in.licence, "CC BY-SA 2.0");
    CHECK(in.has_picture == 1 && strlen(in.text) > 200 && strlen(in.fetched) == 10);
    CHECKF(n_mb == 2 && n_other == 3 && n_dl == 1, "%d MusicBrainz, %d others, %d downloads", n_mb, n_other, n_dl);
    memset(px, 0xff, sizeof px);
    CHECK(ai_picture(px) == 1);
    CHECK(ai_picture(px) == 0 && ai_get(&in) == 0);            /* (given once; the answer stays) */
    /* the picture's last row is the background itself (0x102030 as the screen has it), its first isn't */
    uint16_t bg = (uint16_t)(((0x10 >> 3) << 11) | ((0x20 >> 2) << 5) | (0x30 >> 3));
    int last = 1, first = 0;
    for (int x = 0; x < 320; x++) { last &= px[119 * 320 + x] == bg; first |= px[x] != bg; }
    CHECK(last && first);
    ai_cache_path(dir, "Farol Quartet", "txt", txt, sizeof txt);
    ai_cache_path(dir, "Farol Quartet", "jpg", jpg, sizeof jpg);
    CHECK(t_exists(txt) && t_file_size(jpg) > 0 && ai_kept("farol quartet") == 1);

    /* again, with the network gone: from the card, nothing asked */
    net_down = 1;
    n_mb = n_other = n_dl = 0;
    ai_close();
    CHECK(ai_state() == -1 && ai_get(&in) == -1 && ai_picture(px) == 0);
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.has_picture == 1 && strlen(in.text) > 200);
    CHECK(ai_picture(px) == 1 && n_mb + n_other + n_dl == 0);
    /* asked afresh without it: it fails, and what was kept stays */
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == -2);
    CHECK(ai_get(&in) == -1 && t_exists(txt));
    /* its picture gone from the card: the text without it */
    remove(jpg);
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.has_picture == 0 && ai_picture(px) == 0);
    net_down = 0;

    /* without an album, the first of that name: here the other one, which
     * names no Wikidata entry: who it is and nothing more, nothing else asked */
    n_mb = n_other = n_dl = 0;
    CHECK(ask("Farol Quartet", "", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.mbid, A2);
    CHECK_STR(in.text, "");
    CHECK_STR(in.lang, "");
    CHECK(in.has_picture == 0 && !asked_album[0]);
    CHECKF(n_mb == 2 && n_other == 0 && n_dl == 0, "%d MusicBrainz, %d others, %d downloads", n_mb, n_other, n_dl);
    /* an album MusicBrainz doesn't have under that name: by the name alone */
    CHECK(ask("Farol Quartet", "Unlisted Album", 1) == 1);
    CHECK(ai_get(&in) == 0 && asked_album[0]);
    CHECK_STR(in.mbid, A2);

    /* no article: the facts alone; no credit for its picture: no picture, and none fetched */
    no_article = 1;
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == 1);
    CHECK(ai_get(&in) == 0 && !in.text[0] && !in.lang[0] && !in.has_picture && !strcmp(in.kind, "Group"));
    no_article = 0;
    no_credit = 1;
    n_dl = 0;
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == 1);
    CHECK(ai_get(&in) == 0 && in.text[0] && !in.has_picture && !in.credit[0] && !in.licence[0] && n_dl == 0);
    no_credit = 0;
    /* a picture that isn't there: the text, and no credit for what isn't shown */
    no_picture = 1;
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == 1);
    CHECK(ai_get(&in) == 0 && in.text[0] && !in.has_picture && !in.credit[0] && !in.licence[0]);
    no_picture = 0;

    /* nobody of that name */
    unknown = 1;
    CHECK(ask("Nobody At All", "", 0) == -3);
    CHECK(ai_get(&in) == -1 && ai_kept("Nobody At All") == 0);
    /* ...nor of the first of two named together, asked for after the two as
     * one when it's two words or more: one word alone is anybody's */
    n_mb = 0;
    CHECK(ask("Nobody Here & Nothing", "", 0) == -3);
    CHECKF(n_mb == 2, "%d MusicBrainz", n_mb);
    n_mb = 0;
    CHECK(ask("Nobody & Nothing", "", 0) == -3);
    CHECKF(n_mb == 1, "%d MusicBrainz", n_mb);
    unknown = 0;
    /* two named together that MusicBrainz doesn't know as one: the first of them */
    n_mb = 0;
    CHECK(ask("Ana Brisa con Farol Quartet", "", 0) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.mbid, A1);
    CHECKF(n_mb == 3, "%d MusicBrainz", n_mb);

    /* where it is while it looks; MusicBrainz busy three times is asked again, and answers */
    remove(txt);
    n_mb = again_seen = 0;
    mb_busy = 3;
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECKF(n_mb == 5 && again_seen == 1, "%d MusicBrainz, again %d", n_mb, again_seen);
    CHECKF(stage_at[0] == 4 && stage_at[1] == 2 && stage_at[2] == 3, "stages %d %d %d", stage_at[0], stage_at[1], stage_at[2]);
    int again = 1;
    CHECK(ai_progress(&again) == 0 && again == 0);
    /* ...busy twice only: asked again all the same, and not said (its searches are turned away
     * that often as a matter of course: "busy" at every lookup read as the lookup failing) */
    remove(txt);
    n_mb = again_seen = 0;
    mb_busy = 2;
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECKF(n_mb == 4 && again_seen == 0, "%d MusicBrainz, again %d", n_mb, again_seen);
    /* busy every time: given up after eight tries */
    n_mb = 0;
    mb_busy = 99;
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == -2);
    CHECKF(n_mb == 8, "%d MusicBrainz", n_mb);
    mb_busy = 0;

    /* Wikipedia not answering: who it is, as a part, and not kept; the next time asks again and keeps it */
    remove(txt);
    wiki_down = 1;
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.partial == 1 && !in.text[0] && !strcmp(in.kind, "Group") && !t_exists(txt));
    wiki_down = 0;
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.partial == 0 && in.text[0] && in.has_picture && t_exists(txt) && t_file_size(jpg) > 0);
    /* asked afresh and only a part comes: shown, and what was kept stays, its picture too */
    wiki_down = 1;
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == 1);
    CHECK(ai_get(&in) == 0 && in.partial == 1 && !in.text[0]);
    wiki_down = 0;
    net_down = 1;
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.partial == 0 && in.text[0] && in.has_picture);
    net_down = 0;
    /* its picture not coming, in three tries: the text, as a part, not kept */
    remove(txt);
    remove(jpg);
    dl_fail = 1;
    n_dl = 0;
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.partial == 1 && in.text[0] && !in.has_picture && !in.credit[0] && !t_exists(txt));
    CHECKF(n_dl == 3, "%d downloads", n_dl);
    dl_fail = 0;
    /* one too big to be a picture: not asked for again, and the rest is whole and kept */
    dl_big = 1;
    n_dl = 0;
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.partial == 0 && in.text[0] && !in.has_picture && t_exists(txt) && !t_exists(jpg));
    CHECKF(n_dl == 1, "%d downloads", n_dl);
    dl_big = 0;
    /* a picture kept from before that a later whole answer no longer has: gone from the card */
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == 1);
    CHECK(t_file_size(jpg) > 0);
    no_picture = 1;
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == 1);
    CHECK(ai_get(&in) == 0 && !in.partial && !in.has_picture && !t_exists(jpg));
    no_picture = 0;

    /* Wikidata's way: one of that name: who, the facts and the names they point to, the article,
     * the picture; MusicBrainz not asked, and the album not needed */
    n_mb = n_other = n_dl = n_find = 0;
    CHECK(ask("Marta Corvo", "Salt Roads", 0) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.facts, "wikidata");
    CHECK_STR(in.name, "Marta Corvo");
    CHECK_STR(in.kind, "Person");
    CHECK_STR(in.about, "made-up pianist of Porto");
    CHECK_STR(in.area, "Porto, Portugal");
    CHECK_STR(in.begin, "1948");
    CHECK_STR(in.end, "2017");
    CHECK_STR(in.genres, "fado, jazz");
    CHECK_STR(in.mbid, W1);
    CHECK_STR(in.title, "Farol Quartet");
    CHECK(in.partial == 0 && in.has_picture == 1 && strlen(in.text) > 200);
    CHECKF(n_mb == 0 && n_find == 1 && n_other == 4 && n_dl == 1, "%d MusicBrainz, %d searches, %d others, %d downloads",
           n_mb, n_find, n_other, n_dl);
    CHECKF(stage_find == 1 && stage_at[2] == 3, "stages %d %d", stage_find, stage_at[2]);
    /* ...kept, with where its facts are from */
    net_down = 1;
    CHECK(ask("Marta Corvo", "", 0) == 1);
    CHECK(ai_get(&in) == 0 && !strcmp(in.facts, "wikidata") && !strcmp(in.area, "Porto, Portugal") && in.has_picture);
    net_down = 0;
    /* several of the name: the one Wikidata has that album by (the second it ranks) */
    n_mb = n_other = n_find = 0;
    CHECK(ask("Vela", "Salt Roads", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.name, "Marta Corvo");
    CHECK_STR(in.about, "made-up pianist");
    CHECKF(n_mb == 0 && n_find == 1 && n_other == 6, "%d MusicBrainz, %d searches, %d others", n_mb, n_find, n_other);
    /* ...no album to go by: the first it ranks; an orchestra with no article: the facts alone */
    n_mb = n_other = n_dl = 0;
    CHECK(ask("Vela", "", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.name, "Vela");
    CHECK_STR(in.kind, "Orchestra");
    CHECK_STR(in.area, "Porto");
    CHECK_STR(in.begin, "1987");
    CHECK_STR(in.facts, "wikidata");
    CHECK(in.partial == 0 && !in.text[0] && !in.lang[0] && !in.has_picture);
    CHECKF(n_mb == 0 && n_other == 2 && n_dl == 0, "%d MusicBrainz, %d others, %d downloads", n_mb, n_other, n_dl);
    /* ...an album none of them has: MusicBrainz's way, which here knows nobody called so */
    n_mb = n_other = 0;
    stage_at[0] = 0;
    CHECK(ask("Vela", "Unlisted Album", 1) == -3);
    CHECKF(n_mb == 2 && n_other == 3 && stage_at[0] == 4, "%d MusicBrainz, %d others, stage %d", n_mb, n_other, stage_at[0]);
    /* ...an album that is by the band whose name begins with theirs: the first of the name */
    n_mb = n_other = 0;
    CHECK(ask("Corvo Pires", "Salt Roads Tour", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.name, "Marta Corvo");
    CHECK_STR(in.facts, "wikidata");
    CHECKF(n_mb == 0 && n_other == 7, "%d MusicBrainz, %d others", n_mb, n_other);
    /* ...and one that is nobody's of them: MusicBrainz's way */
    n_mb = n_other = 0;
    CHECK(ask("Corvo Pires", "Unlisted Album", 1) == -3);
    CHECKF(n_mb == 2 && n_other == 4, "%d MusicBrainz, %d others", n_mb, n_other);
    /* a name that is several together, unknown as one: the first of them, of two words */
    n_mb = n_find = 0;
    CHECK(ask("Marta Corvo con Farol Quartet", "", 1) == 1);
    CHECK(ai_get(&in) == 0);
    CHECK_STR(in.name, "Marta Corvo");
    CHECKF(n_mb == 0 && n_find == 2, "%d MusicBrainz, %d searches", n_mb, n_find);
    /* the names its facts point to not coming: the rest, as a part, not kept */
    ai_cache_path(dir, "Marta Corvo", "txt", txt, sizeof txt);
    CHECK(t_exists(txt));
    remove(txt);
    wd_labels_down = 1;
    CHECK(ask("Marta Corvo", "", 0) == 1);
    CHECK(ai_get(&in) == 0 && in.partial == 1 && !strcmp(in.kind, "Person") && !in.area[0] && in.text[0] && !t_exists(txt));
    wd_labels_down = 0;
    /* an entry too long to read: MusicBrainz's way (which doesn't know her) */
    wd_big = 1;
    n_mb = 0;
    CHECK(ask("Marta Corvo", "", 0) == -3);
    CHECKF(n_mb == 1, "%d MusicBrainz", n_mb);
    wd_big = 0;
    /* Wikidata not answering: asked twice, then MusicBrainz's way */
    wd_down = 1;
    n_mb = n_find = 0;
    CHECK(ask("Farol Quartet", "Night Ferry", 1) == 1);
    CHECK(ai_get(&in) == 0 && !in.facts[0] && !strcmp(in.mbid, A1) && in.text[0]);
    CHECKF(n_mb == 2 && n_find == 2, "%d MusicBrainz, %d searches", n_mb, n_find);
    wd_down = 0;
    ai_cache_path(dir, "Farol Quartet", "txt", txt, sizeof txt);

    worker_albums(dir);
    worker_not_this(dir);

    /* stopped, and started again */
    ai_stop_ask();
    CHECK(ai_stop_wait(5000) == 1);
    CHECK(ai_ask(&(ai_req_t){.name = "X"}, 0) == -1);
    CHECK(ai_start(dir) == 0);
    CHECK(ask("Farol Quartet", "Night Ferry", 0) == 1);
    ai_stop_ask();
    CHECK(ai_stop_wait(5000) == 1);
    ai_set_fetch(NULL);
    ai_set_download(NULL);
    ai_set_retry_ms(0);
    t_rm_rf(dir);
}

/* ---------- answers that aren't what they should be ---------- */

static unsigned g_seed = 20261215u;
static unsigned rnd(void) { g_seed = g_seed * 1664525u + 1013904223u; return g_seed >> 8; }

/* Every reader over n bytes with nothing after them (no NUL: a read past the
 * end is one the sanitizer build catches); what they give stays in its room */
static void every_parser(const char *b, size_t n)
{
    static char text[AI_TEXT_MAX];
    ai_info_t in;
    char id[40] = "", qid[24], title[200], image[600], file[300], credit[160], lic[48];
    ai_pick_from_albums(b, n, "Farol Quartet", "Night Ferry", id);
    ai_pick_from_artists(b, n, "Farol Quartet", id);
    CHECK(strlen(id) < sizeof id);
    if (ai_parse_artist(b, n, &in, qid) == 0)
        CHECK(strlen(in.name) < sizeof in.name && strlen(in.kind) < sizeof in.kind && strlen(in.about) < sizeof in.about &&
              strlen(in.area) < sizeof in.area && strlen(in.genres) < sizeof in.genres && strlen(in.begin) <= 4 &&
              strlen(in.end) <= 4 && strlen(in.mbid) == 36 && strlen(qid) < sizeof qid);
    ai_parse_sitelink(b, n, "en", title, sizeof title);
    CHECK(strlen(title) < sizeof title);
    ai_parse_wiki(b, n, text, sizeof text, image, sizeof image, file, sizeof file);
    CHECK(strlen(text) < sizeof text && strlen(image) < sizeof image && strlen(file) < sizeof file);
    CHECK(!image[0] || !strncmp(image, "https://", 8));
    ai_parse_credit(b, n, credit, sizeof credit, lic, sizeof lic);
    CHECK(strlen(credit) < sizeof credit && strlen(lic) < sizeof lic);
    ai_cand_t c[3];
    ai_wd_refs_t refs;
    char url[1700];
    int found = ai_wd_matches(b, n, "Vela", 0, c, 3);
    for (int i = 0; i < found && i < 3; i++) CHECK(strlen(c[i].qid) < sizeof c[i].qid && strlen(c[i].about) < sizeof c[i].about);
    ai_wd_matches(b, n, "Salt Roads", 1, c, 1);
    found = ai_wd_near(b, n, "Corvo Pires", c, 2);
    for (int i = 0; i < found && i < 2; i++) CHECK(strlen(c[i].qid) < sizeof c[i].qid && strlen(c[i].about) < sizeof c[i].about);
    memset(&refs, 0, sizeof refs);
    if (ai_wd_parse_entity(b, n, n % 2 ? "Q999999913" : "Q999999911", &in, &refs, title, sizeof title) == 0)
        CHECK(strlen(in.name) < sizeof in.name && strlen(in.begin) <= 4 && strlen(in.end) <= 4 && strlen(title) < sizeof title &&
              (!in.mbid[0] || strlen(in.mbid) == 36) && strlen(refs.place) < sizeof refs.place &&
              strlen(refs.genre[2]) < sizeof refs.genre[2] && strlen(refs.kind[2]) < sizeof refs.kind[2]);
    CHECK(ai_wd_labels_url(&refs, url, sizeof url) <= 9 && strlen(url) < sizeof url);
    snprintf(refs.place, sizeof refs.place, "Q999999940");
    snprintf(refs.place2, sizeof refs.place2, "Q999999941");
    snprintf(refs.land, sizeof refs.land, "Q999999942");
    snprintf(refs.genre[0], sizeof refs.genre[0], "Q999999943");
    snprintf(refs.genre[1], sizeof refs.genre[1], "Q999999945");
    snprintf(refs.kind[0], sizeof refs.kind[0], "Q999999961");
    in.kind[0] = '\0';
    ai_wd_apply_labels(b, n, &refs, &in);
    CHECK(strlen(in.area) < sizeof in.area && strlen(in.genres) < sizeof in.genres && strlen(in.kind) < sizeof in.kind);
    /* an album's */
    ai_wd_album_refs_t ar;
    char rg[40] = "";
    found = ai_wd_albums(b, n, "Tide Tables", c, 3);
    for (int i = 0; i < found && i < 3; i++) CHECK(strlen(c[i].qid) < sizeof c[i].qid && strlen(c[i].about) < sizeof c[i].about);
    found = ai_wd_albums_under(b, n, "Tide Tables", c, 2);
    for (int i = 0; i < found && i < 2; i++) CHECK(strlen(c[i].qid) < sizeof c[i].qid);
    if (ai_wd_parse_album(b, n, n % 2 ? "Q999999801" : "Q999999802", &in, &ar, title, sizeof title) == 0)
        CHECK(strlen(in.name) < sizeof in.name && strlen(in.begin) <= 4 && strlen(title) < sizeof title &&
              (!in.mbid[0] || strlen(in.mbid) == 36) && strlen(ar.by[1]) < sizeof ar.by[1] && strlen(ar.label) < sizeof ar.label &&
              strlen(ar.genre[2]) < sizeof ar.genre[2] && strlen(ar.kind[2]) < sizeof ar.kind[2]);
    CHECK(ai_wd_album_labels_url(&ar, url, sizeof url) <= 9 && strlen(url) < sizeof url);
    snprintf(ar.by[0], sizeof ar.by[0], "Q999999901");
    snprintf(ar.label, sizeof ar.label, "Q999999870");
    snprintf(ar.genre[0], sizeof ar.genre[0], "Q999999945");
    snprintf(ar.kind[0], sizeof ar.kind[0], "Q999999861");
    ai_wd_apply_album_labels(b, n, &ar, &in, "Farol Quartet");
    CHECK(strlen(in.by) < sizeof in.by && strlen(in.label) < sizeof in.label && strlen(in.genres) < sizeof in.genres &&
          strlen(in.kind) < sizeof in.kind);
    if (ai_pick_album(b, n, n % 3 ? "Farol Quartet" : "", "Tide Tables", &in, rg) == 0)
        CHECK(strlen(rg) == 36 && strlen(in.name) < sizeof in.name && strlen(in.by) < sizeof in.by && strlen(in.kind) < sizeof in.kind &&
              strlen(in.begin) <= 4);
    if (ai_parse_rg(b, n, &in, qid) == 0) CHECK(strlen(in.genres) < sizeof in.genres && strlen(qid) < sizeof qid);
}

/* Each saved answer cut at every length, and with a few bytes changed (the
 * same ones every run), read by every reader, its own or not; the kept file
 * and the pronunciation remover the same way. Nothing to see in a plain
 * build but that it ends: the sanitizer build is what looks. */
static void test_broken(void)
{
    static const char *const FILES[] = {"mb_albums.json", "mb_artists.json", "mb_artist.json", "mb_artist_plain.json",
                                        "wikidata.json", "wikidata_none.json", "wiki.json", "wiki_missing.json",
                                        "credit.json", "credit_none.json", "wd_find.json", "wd_find_one.json", "wd_find_band.json", "wd_albums.json",
                                        "wd_person.json", "wd_group.json", "wd_labels.json",
                                        "wd_find_album.json", "wd_find_album_under.json", "wd_album.json", "wd_album_other.json",
                                        "wd_album_bare.json", "wd_album_labels.json", "mb_rgs.json", "mb_rg.json", "wiki_album.json"};
    static const char SWAP[] = "\"\\{}[]:,\n\t &<>;()u0";
    for (size_t f = 0; f < sizeof FILES / sizeof *FILES; f++) {
        size_t len;
        char *b = data(FILES[f], &len);
        if (!b) continue;
        for (size_t n = 0; n <= len; n++) {
            char *c = malloc(n ? n : 1);
            memcpy(c, b, n);
            every_parser(c, n);
            free(c);
        }
        for (int round = 0; round < 2000 && len; round++) {
            char *c = malloc(len);
            memcpy(c, b, len);
            for (int k = 1 + (int)(rnd() % 4); k > 0; k--) {
                size_t at = rnd() % len;
                unsigned how = rnd() % 4;
                c[at] = how == 0 ? (char)(rnd() & 255) : how == 1 ? '\0' : SWAP[rnd() % (sizeof SWAP - 1)];
            }
            every_parser(c, len);
            free(c);
        }
        free(b);
    }
    /* depths no answer has, and one long string with no end */
    size_t deep = 200000;
    char *d = malloc(deep);
    memset(d, '[', deep);
    every_parser(d, deep);
    memset(d, '{', deep);
    every_parser(d, deep);
    memset(d, 'a', deep);
    d[0] = '"';
    every_parser(d, deep);
    memcpy(d, "{\"query\":{\"pages\":[{\"extract\":\"", 30);
    every_parser(d, deep);
    free(d);

    /* the kept file: cut anywhere, bytes changed */
    char dir[600], p[700];
    t_mkdtemp(dir, sizeof dir, "artistinfo-broken");
    snprintf(p, sizeof p, "%s/x.txt", dir);
    ai_info_t a, got;
    memset(&a, 0, sizeof a);
    snprintf(a.name, sizeof a.name, "Farol Quartet");
    snprintf(a.area, sizeof a.area, "Lisbon, Portugal");
    snprintf(a.title, sizeof a.title, "Farol Quartet");
    snprintf(a.text, sizeof a.text, "First paragraph.\nSecond one.");
    a.has_picture = 1;
    CHECK(ai_save(p, &a) == 0);
    size_t len;
    char *whole = t_slurp(p, &len);
    CHECK(whole != NULL && len > 100);
    for (int round = 0; whole && round < 600; round++) {
        size_t n = round < 300 ? len * (size_t)round / 300 : len;
        FILE *f = fopen(p, "wb");
        if (!f) break;
        fwrite(whole, 1, n, f);
        if (round >= 300)
            for (int k = 1 + (int)(rnd() % 3); k > 0; k--) {
                fseek(f, (long)(rnd() % len), SEEK_SET);
                fputc(rnd() % 3 ? (int)(rnd() & 255) : '\n', f);
            }
        fclose(f);
        if (ai_load(p, &got) == 0)
            CHECK(got.name[0] && strlen(got.name) < sizeof got.name && strlen(got.text) < sizeof got.text &&
                  (got.has_picture == 0 || got.has_picture == 1));
    }
    free(whole);
    t_rm_rf(dir);

    /* an opening of brackets and phonetic letters in any order: only ever shorter */
    static const char *const BITS[] = {"(", ")", ";", " ", "[", "]", "\n", "a", "\xc9\x90", "\xcb\x88", "\xcd", "\xc9", "born"};
    for (int round = 0; round < 20000; round++) {
        char s[96] = "";
        size_t o = 0;
        for (int k = (int)(rnd() % 24); k > 0; k--) {
            const char *bit = BITS[rnd() % (sizeof BITS / sizeof *BITS)];
            if (o + strlen(bit) + 1 >= sizeof s) break;
            o += (size_t)snprintf(s + o, sizeof s - o, "%s", bit);
        }
        char *c = malloc(o + 1);                    /* (its own room, to the byte) */
        memcpy(c, s, o + 1);
        ai_drop_pronunciation(c);
        CHECKF(strlen(c) <= o, "\"%s\" grew", s);
        free(c);
    }
}

int main(void)
{
    test_urls();
    test_pick();
    test_lead();
    test_parse();
    test_wikidata();
    test_pronunciation();
    test_kept();
    test_album();
    test_broken();
    test_worker();
    return t_result();
}
