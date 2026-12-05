/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* MP3 tags (app/library/tags.c) on generated files: ID3v2.2's three-letter
 * frames and its PIC, ID3v2.3 and v2.4 extended headers, ID3v1 (and v1.1's
 * track number) alone or filling what a v2 tag left out, numbered genres. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "library/tags.h"
#include "test_flac.h"
#include "test_util.h"

typedef struct { unsigned char b[4096]; size_t n; } buf_t;

static void put(buf_t *b, const void *p, size_t n) { memcpy(b->b + b->n, p, n); b->n += n; }
static void put_be(buf_t *b, uint32_t v, int bytes)
{
    for (int i = bytes - 1; i >= 0; i--) b->b[b->n++] = (unsigned char)(v >> (8 * i));
}
static void put_syncsafe(buf_t *b, uint32_t v)
{
    for (int i = 3; i >= 0; i--) b->b[b->n++] = (unsigned char)((v >> (7 * i)) & 0x7f);
}

/* n bytes of p unsynchronised: a 00 after each FF followed by 00 or by
 * 111xxxxx (what could pass for a sync), and after an FF at the end */
static void unsync(buf_t *b, const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        b->b[b->n++] = p[i];
        if (p[i] == 0xFF && (i + 1 == n || p[i + 1] == 0 || (p[i + 1] & 0xE0) == 0xE0)) b->b[b->n++] = 0;
    }
}

/* A text frame: encoding byte, then the text. */
static void frame(buf_t *b, int version, const char *id, int enc, const void *body, size_t n)
{
    if (version == 2) {
        put(b, id, 3);
        put_be(b, (uint32_t)n + 1, 3);
    } else {
        put(b, id, 4);
        if (version == 4) put_syncsafe(b, (uint32_t)n + 1);
        else put_be(b, (uint32_t)n + 1, 4);
        put_be(b, 0, 2);                               /* flags */
    }
    b->b[b->n++] = (unsigned char)enc;
    put(b, body, n);
}
static void text(buf_t *b, int version, const char *id, const char *s) { frame(b, version, id, 0, s, strlen(s)); }

/* The tag (header, `ext` an extended header's bytes, frames) and some
 * silent MPEG-1 Layer III frames, then a v1 tag if given. */
static void write_mp3(const char *path, int version, int flags, const buf_t *ext, const buf_t *frames, const unsigned char *v1)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    if (frames) {
        buf_t h = {.n = 0};
        put(&h, "ID3", 3);
        h.b[h.n++] = (unsigned char)version;
        h.b[h.n++] = 0;
        h.b[h.n++] = (unsigned char)flags;
        put_syncsafe(&h, (uint32_t)((ext ? ext->n : 0) + frames->n + 64));   /* (and some padding) */
        fwrite(h.b, 1, h.n, f);
        if (ext) fwrite(ext->b, 1, ext->n, f);
        fwrite(frames->b, 1, frames->n, f);
        static const unsigned char pad[64];
        fwrite(pad, 1, sizeof pad, f);
    }
    static unsigned char mp3[417] = {0xFF, 0xFB, 0x90, 0x00};   /* 128 kb/s, 44.1 kHz */
    for (int i = 0; i < 40; i++) fwrite(mp3, 1, sizeof mp3, f);
    if (v1) fwrite(v1, 1, 128, f);
    fclose(f);
}

static void v1_field(unsigned char *at, const char *s, size_t n) { memcpy(at, s, strlen(s) < n ? strlen(s) : n); }

/* A tag with a picture of `pic` bytes (pic[i] = i * 7 + 3) between a title
 * and an album, written straight to the file: megabytes of it. `ext`: with
 * an extended header (v2.3, v2.4). `before`: bytes of some other big frame
 * ahead of the picture (GEOB, GEO). */
static void write_big_mp3(const char *path, int version, int ext, size_t pic, size_t before)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    buf_t a = {.n = 0}, z = {.n = 0}, ph = {.n = 0}, bh = {.n = 0}, x = {.n = 0};
    text(&a, version, version == 2 ? "TT2" : "TIT2", "Big Tag Song");
    text(&z, version, version == 2 ? "TAL" : "TALB", "Big Tag Album");
    text(&z, version, version == 2 ? "TP1" : "TPE1", "Big Tag Artist");
    /* the picture frame's header and the start of its body */
    unsigned char lead[32];
    size_t ln = 0;
    lead[ln++] = 0;                                              /* Latin-1 */
    if (version == 2) { memcpy(lead + ln, "JPG", 3); ln += 3; }
    else { memcpy(lead + ln, "image/jpeg", 11); ln += 11; }
    lead[ln++] = 3;                                              /* front cover */
    lead[ln++] = 0;                                              /* no description */
    uint32_t psz = (uint32_t)(ln + pic), bsz = (uint32_t)before;
    if (version == 2) { put(&ph, "PIC", 3); put_be(&ph, psz, 3); put(&bh, "GEO", 3); put_be(&bh, bsz, 3); }
    else {
        put(&ph, "APIC", 4);
        if (version == 4) put_syncsafe(&ph, psz); else put_be(&ph, psz, 4);
        put_be(&ph, 0, 2);
        put(&bh, "GEOB", 4);
        if (version == 4) put_syncsafe(&bh, bsz); else put_be(&bh, bsz, 4);
        put_be(&bh, 0, 2);
    }
    if (ext) {
        if (version == 3) { put_be(&x, 6, 4); put_be(&x, 0, 2); put_be(&x, 0, 4); }
        else { put_syncsafe(&x, 6); x.b[x.n++] = 1; x.b[x.n++] = 0; }
    }
    size_t total = x.n + a.n + (before ? bh.n + before : 0) + ph.n + psz + z.n + 64;
    buf_t h = {.n = 0};
    put(&h, "ID3", 3);
    h.b[h.n++] = (unsigned char)version;
    h.b[h.n++] = 0;
    h.b[h.n++] = ext ? 0x40 : 0;
    put_syncsafe(&h, (uint32_t)total);
    fwrite(h.b, 1, h.n, f);
    fwrite(x.b, 1, x.n, f);
    fwrite(a.b, 1, a.n, f);
    if (before) {
        fwrite(bh.b, 1, bh.n, f);
        for (size_t i = 0; i < before; i++) fputc('g', f);
    }
    fwrite(ph.b, 1, ph.n, f);
    fwrite(lead, 1, ln, f);
    for (size_t i = 0; i < pic; i++) fputc((int)((i * 7 + 3) & 0xff), f);
    fwrite(z.b, 1, z.n, f);
    static const unsigned char pad[64];
    fwrite(pad, 1, sizeof pad, f);
    static unsigned char mp3[417] = {0xFF, 0xFB, 0x90, 0x00};
    for (int i = 0; i < 40; i++) fwrite(mp3, 1, sizeof mp3, f);
    fclose(f);
}

/* A FLAC with no audio: STREAMINFO, then a comment block of a title, a
 * comment of `big` bytes (a rip's log, lyrics, a cover as text), a sheet if
 * given, and an album after them. */
static void put_le32(FILE *f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((int)((v >> (8 * i)) & 0xff), f); }
static void put_entry(FILE *f, const char *e) { put_le32(f, (uint32_t)strlen(e)); fwrite(e, 1, strlen(e), f); }

static void write_big_flac(const char *path, size_t big, const char *sheet)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    unsigned char si[34] = {0};
    si[0] = 0x10; si[2] = 0x10;                                  /* block sizes 4096 */
    si[10] = 0x0A; si[11] = 0xC4; si[12] = 0x42; si[13] = 0xF0;  /* 44.1 kHz, stereo, 16-bit */
    si[15] = 0x02; si[16] = 0xB1; si[17] = 0x10;                 /* 176400 samples: 4 s */
    fwrite("fLaC", 1, 4, f);
    fputc(0x00, f); fputc(0, f); fputc(0, f); fputc(34, f);
    fwrite(si, 1, 34, f);
    const char *vendor = "test", *title = "TITLE=Big Comment Song", *album = "ALBUM=Big Comment Album";
    char sh[600] = "";
    if (sheet) snprintf(sh, sizeof sh, "CUESHEET=%s", sheet);
    uint32_t n = 3 + (sheet != NULL);
    uint32_t len = 4 + (uint32_t)strlen(vendor) + 4 + 4 + (uint32_t)strlen(title) + 4 + 4 + (uint32_t)big +
                   (sheet ? 4 + (uint32_t)strlen(sh) : 0) + 4 + (uint32_t)strlen(album);
    fputc(0x84, f); fputc((int)(len >> 16), f); fputc((int)((len >> 8) & 0xff), f); fputc((int)(len & 0xff), f);   /* the last block */
    put_entry(f, vendor);
    put_le32(f, n);
    put_entry(f, title);
    put_le32(f, 4 + (uint32_t)big);
    fwrite("LOG=", 1, 4, f);
    for (size_t i = 0; i < big; i++) fputc('x', f);
    if (sheet) put_entry(f, sh);
    put_entry(f, album);
    fclose(f);
}

/* A FLAC with `empty` metadata blocks of no bytes (padding) between its
 * STREAMINFO and its comments (a title) and front cover (4 bytes) */
static void write_padded_flac(const char *path, int empty)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    unsigned char si[34] = {0};
    si[0] = 0x10; si[2] = 0x10;
    si[10] = 0x0A; si[11] = 0xC4; si[12] = 0x42; si[13] = 0xF0;
    si[15] = 0x02; si[16] = 0xB1; si[17] = 0x10;
    fwrite("fLaC", 1, 4, f);
    fputc(0x00, f); fputc(0, f); fputc(0, f); fputc(34, f);
    fwrite(si, 1, 34, f);
    for (int i = 0; i < empty; i++) fwrite("\x01\0\0\0", 1, 4, f);
    const char *title = "TITLE=Past The Padding";
    uint32_t len = 4 + 4 + 4 + (uint32_t)strlen(title);
    fputc(0x04, f); fputc(0, f); fputc(0, f); fputc((int)len, f);
    put_le32(f, 0);                                              /* no vendor */
    put_le32(f, 1);
    put_entry(f, title);
    static const unsigned char pic[] = {0x86, 0, 0, 36, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0,   /* the last block: type 3, no MIME, no words */
                                        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,       /* sizes */
                                        0, 0, 0, 4, 0xFF, 0xD8, 0xFF, 0xD9};
    fwrite(pic, 1, sizeof pic, f);
    fclose(f);
}

/* A FLAC whose comment block says it has 2^32 - 1 comments, the first of
 * 2^32 - 4 bytes (lengths a damaged or made-up file may have), and then a
 * picture block whose data says it is 2^32 - 1 bytes long */
static void write_bad_comment_flac(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    unsigned char si[34] = {0};
    si[0] = 0x10; si[2] = 0x10;
    si[10] = 0x0A; si[11] = 0xC4; si[12] = 0x42; si[13] = 0xF0;
    si[15] = 0x02; si[16] = 0xB1; si[17] = 0x10;
    fwrite("fLaC", 1, 4, f);
    fputc(0x00, f); fputc(0, f); fputc(0, f); fputc(34, f);
    fwrite(si, 1, 34, f);
    uint32_t len = 4 + 4 + 4 + 16 + 64;
    fputc(0x04, f); fputc(0, f); fputc(0, f); fputc((int)len, f);
    put_le32(f, 0);                                              /* no vendor */
    put_le32(f, 0xFFFFFFFFu);
    put_le32(f, 0xFFFFFFFCu);
    fwrite("LYRICS=xxxxxxxxx", 1, 16, f);
    for (int i = 0; i < 64; i++) fputc(0, f);
    static const unsigned char pic[] = {0x86, 0, 0, 36, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0,   /* the last block: type 3 */
                                        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xD8, 0xFF, 0xD9};
    fwrite(pic, 1, sizeof pic, f);
    for (int i = 0; i < 4096; i++) fputc(0, f);
    fclose(f);
}

/* `mp3` (a file that starts with an ID3 tag) as the ID3 chunk of a WAV or an
 * AIFF, after a little sound; `tag` 0: the same file without that chunk */
static void wrap_id3(const char *mp3, const char *out, int aiff, int tag)
{
    FILE *in = fopen(mp3, "rb"), *f = fopen(out, "wb");
    if (!in || !f) { perror(out); exit(1); }
    fseek(in, 0, SEEK_END);
    long n = ftell(in);
    rewind(in);
    unsigned char *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, in) != (size_t)n) exit(1);
    fclose(in);
    unsigned char sound[1001] = {0};                             /* (an odd size: padded) */
    uint32_t total = 4 + 8 + sizeof sound + 1 + (tag ? 8 + (uint32_t)n + ((uint32_t)n & 1) : 0);
    if (aiff) {
        fwrite("FORM", 1, 4, f);
        for (int i = 3; i >= 0; i--) fputc((int)((total >> (8 * i)) & 0xff), f);
        fwrite("AIFFSSND", 1, 8, f);
        for (int i = 3; i >= 0; i--) fputc((int)((sizeof sound >> (8 * i)) & 0xff), f);
    } else {
        fwrite("RIFF", 1, 4, f);
        put_le32(f, total);
        fwrite("WAVEdata", 1, 8, f);
        put_le32(f, sizeof sound);
    }
    fwrite(sound, 1, sizeof sound, f);
    fputc(0, f);
    if (tag) {
        fwrite(aiff ? "ID3 " : "id3 ", 1, 4, f);
        if (aiff) for (int i = 3; i >= 0; i--) fputc((int)(((uint32_t)n >> (8 * i)) & 0xff), f);
        else put_le32(f, (uint32_t)n);
        fwrite(b, 1, (size_t)n, f);
        if (n & 1) fputc(0, f);
    }
    free(b);
    fclose(f);
}

static int pic_right(const unsigned char *d, size_t n, size_t want)
{
    if (!d || n != want) return 0;
    for (size_t i = 0; i < n; i += 4099) if (d[i] != (unsigned char)((i * 7 + 3) & 0xff)) return 0;
    return d[n - 1] == (unsigned char)(((n - 1) * 7 + 3) & 0xff);
}

int main(void)
{
    char dir[200], path[300];
    t_mkdtemp(dir, sizeof dir, "fathom-test-tags");
    tags_t t;

    /* ID3v2.2 (iTunes until 2005 or so): no tags at all before */
    buf_t fr = {.n = 0};
    text(&fr, 2, "TT2", "Caf\xE9 Song");                 /* (Latin-1) */
    text(&fr, 2, "TP1", "Old Artist");
    text(&fr, 2, "TP2", "Old Album Artist");
    text(&fr, 2, "TAL", "Old Album");
    text(&fr, 2, "TRK", "3/10");
    text(&fr, 2, "TPA", "2/2");
    text(&fr, 2, "TYE", "1999");
    text(&fr, 2, "TCO", "(17)");
    text(&fr, 2, "TCM", "Some Composer");
    static const unsigned char pic[] = "JPG\x03" "\0" "\xFF\xD8\xFF\xE0 not really a JPEG";
    frame(&fr, 2, "PIC", 0, pic, sizeof pic - 1);
    snprintf(path, sizeof path, "%s/v22.mp3", dir);
    write_mp3(path, 2, 0, NULL, &fr, NULL);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "Caf\xC3\xA9 Song");
    CHECK_STR(t.artist, "Old Artist");
    CHECK_STR(t.album_artist, "Old Album Artist");
    CHECK_STR(t.album, "Old Album");
    CHECK_STR(t.genre, "Rock");
    CHECK_STR(t.composer, "Some Composer");
    CHECK(t.track == 3 && t.disc == 2 && t.year == 1999 && t.has_picture);
    CHECK(!strcmp(t.codec, "MP3") && t.sample_rate == 44100);
    unsigned char *data = NULL;
    size_t len = 0;
    CHECK(tags_picture(path, &data, &len) == 0 && len == 22 && data && !memcmp(data, "\xFF\xD8\xFF\xE0", 4));
    free(data);

    /* The compilation flag (iTunes' TCMP; v2.2's TCP): with no album artist,
     * or the song's own artist there, the album artist is "Various Artists";
     * another album artist stays; "0" isn't the flag */
    static const struct { int v; const char *flag, *aa, *want; } CMP[] = {
        {3, "1", NULL, "Various Artists"}, {2, "1", NULL, "Various Artists"}, {4, "1", "Comp Artist", "Various Artists"},
        {3, "1", "DJ Mixer", "DJ Mixer"}, {3, "0", NULL, ""},
    };
    for (size_t i = 0; i < sizeof CMP / sizeof *CMP; i++) {
        int v = CMP[i].v;
        fr.n = 0;
        text(&fr, v, v == 2 ? "TT2" : "TIT2", "Comp Song");
        text(&fr, v, v == 2 ? "TP1" : "TPE1", "Comp Artist");
        text(&fr, v, v == 2 ? "TAL" : "TALB", "Comp Album");
        if (CMP[i].aa) text(&fr, v, v == 2 ? "TP2" : "TPE2", CMP[i].aa);
        text(&fr, v, v == 2 ? "TCP" : "TCMP", CMP[i].flag);
        snprintf(path, sizeof path, "%s/comp%zu.mp3", dir, i);
        write_mp3(path, v, 0, NULL, &fr, NULL);
        CHECK(tags_read(path, &t) == 0);
        CHECK(t.compilation == (CMP[i].flag[0] == '1'));
        CHECK_STR(t.album_artist, CMP[i].want);
        CHECK_STR(t.artist, "Comp Artist");
    }
    /* ...and as a TXXX COMPILATION (some taggers') */
    fr.n = 0;
    text(&fr, 3, "TPE1", "Comp Artist");
    frame(&fr, 3, "TXXX", 0, "COMPILATION\0" "1", 13);
    snprintf(path, sizeof path, "%s/compx.mp3", dir);
    write_mp3(path, 3, 0, NULL, &fr, NULL);
    CHECK(tags_read(path, &t) == 0 && t.compilation);
    CHECK_STR(t.album_artist, "Various Artists");

    /* Frames compressed or encrypted are skipped, not read as text; a v2.3 frame's group
     * byte comes before its body */
    {
        fr.n = 0;
        static const char junk[] = "\0Zlib Junk";        /* (its encoding byte, then the "text") */
        put(&fr, "TIT2", 4); put_be(&fr, sizeof junk - 1, 4); put_be(&fr, 0x0080, 2); put(&fr, junk, sizeof junk - 1);
        put(&fr, "TALB", 4); put_be(&fr, sizeof junk - 1, 4); put_be(&fr, 0x0040, 2); put(&fr, junk, sizeof junk - 1);
        static const char grouped[] = "\x07\0Grouped Artist";
        put(&fr, "TPE1", 4); put_be(&fr, sizeof grouped - 1, 4); put_be(&fr, 0x0020, 2); put(&fr, grouped, sizeof grouped - 1);
        snprintf(path, sizeof path, "%s/flags3.mp3", dir);
        write_mp3(path, 3, 0, NULL, &fr, NULL);
        CHECK(tags_read(path, &t) == 0);
        CHECKF(!strstr(t.title, "Junk") && !strstr(t.album, "Junk"), "v2.3 compressed/encrypted read: %s / %s", t.title, t.album);
        CHECK_STR(t.artist, "Grouped Artist");
        fr.n = 0;
        put(&fr, "TALB", 4); put_syncsafe(&fr, sizeof junk - 1); put_be(&fr, 0x0004, 2); put(&fr, junk, sizeof junk - 1);
        text(&fr, 4, "TPE1", "Four Artist");
        snprintf(path, sizeof path, "%s/flags4.mp3", dir);
        write_mp3(path, 4, 0, NULL, &fr, NULL);
        CHECK(tags_read(path, &t) == 0);
        CHECKF(!strstr(t.album, "Junk"), "v2.4 encrypted read: %s", t.album);
        CHECK_STR(t.artist, "Four Artist");
    }

    /* TXXX in UTF-16 (Mp3tag's ID3v2.3, Picard's): ReplayGain and the
     * compilation flag were read only from Latin-1 and UTF-8 ones. With a
     * byte-order mark on each text, on the description's alone (the value
     * in its order), and big-endian with none (encoding 2) */
    {
        static const struct { int enc; const char *key, *val; int bom_val, le; } TX[] = {
            {1, "REPLAYGAIN_TRACK_GAIN", "-6.50 dB", 1, 1}, {1, "replaygain_album_gain", "-7.25 dB", 0, 1},
            {1, "REPLAYGAIN_TRACK_PEAK", "0.875", 1, 0}, {2, "REPLAYGAIN_ALBUM_PEAK", "0.5", 0, 0},
            {1, "COMPILATION", "1", 1, 1},
        };
        fr.n = 0;
        text(&fr, 3, "TPE1", "Wide Artist");
        for (size_t i = 0; i < sizeof TX / sizeof *TX; i++) {
            unsigned char body[200];
            size_t n = 0;
            for (int part = 0; part < 2; part++) {   /* the description (and its two NULs), then the value */
                const char *s = part ? TX[i].val : TX[i].key;
                if (TX[i].enc == 1 && (!part || TX[i].bom_val)) {
                    body[n++] = TX[i].le ? 0xFF : 0xFE;
                    body[n++] = TX[i].le ? 0xFE : 0xFF;
                }
                size_t sl = strlen(s) + (part ? 0 : 1);
                for (size_t k = 0; k < sl; k++) {
                    body[n++] = TX[i].le ? (unsigned char)s[k] : 0;
                    body[n++] = TX[i].le ? 0 : (unsigned char)s[k];
                }
            }
            frame(&fr, 3, "TXXX", TX[i].enc, body, n);
        }
        snprintf(path, sizeof path, "%s/txxx16.mp3", dir);
        write_mp3(path, 3, 0, NULL, &fr, NULL);
        CHECK(tags_read(path, &t) == 0);
        CHECKF(t.has_rg_track && t.rg_track_gain == -6.5f && t.rg_track_peak == 0.875f, "track gain %d %.3f peak %.3f",
               t.has_rg_track, t.rg_track_gain, t.rg_track_peak);
        CHECKF(t.has_rg_album && t.rg_album_gain == -7.25f && t.rg_album_peak == 0.5f, "album gain %d %.3f peak %.3f",
               t.has_rg_album, t.rg_album_gain, t.rg_album_peak);
        CHECK(t.compilation);
        CHECK_STR(t.album_artist, "Various Artists");
    }

    /* A ReplayGain gain past ±24 dB is a damaged tag: none (a "+1000 dB"
     * played at the engine's +18 dB cap); the other gain, if sound, kept */
    {
        static const struct { const char *tg, *ag, *r128t, *r128a; int has_t; float t; int has_a; float a; } RG[] = {
            {"+1000 dB", "-3.00 dB", NULL, NULL, 0, 0, 1, -3.0f},        /* the track's damaged, the album's kept */
            {"-2.50 dB", "nan", NULL, NULL, 1, -2.5f, 0, 0},              /* and the other way round */
            {"+24.00 dB", "-24.01 dB", NULL, NULL, 1, 24.0f, 0, 0},       /* (the limits) */
            {"-24.00 dB", "inf", NULL, NULL, 1, -24.0f, 0, 0},
            {"-99 dB", NULL, "-1280", "-10000", 1, 0.0f, 0, 0},           /* R128 in its place (-5 dB + 5); -34 dB: none */
        };
        for (size_t i = 0; i < sizeof RG / sizeof *RG; i++) {
            snprintf(path, sizeof path, "%s/rg%zu.flac", dir, i);
            CHECK(t_write_flac(path, &(t_flac_t){.frames = 441, .tags = {{"TITLE", "Gains"},
                                                                         {"REPLAYGAIN_TRACK_GAIN", RG[i].tg},
                                                                         {"REPLAYGAIN_ALBUM_GAIN", RG[i].ag},
                                                                         {"R128_TRACK_GAIN", RG[i].r128t},
                                                                         {"R128_ALBUM_GAIN", RG[i].r128a}}}) == 0);
            memset(&t, 0, sizeof t);
            CHECK(tags_read(path, &t) == 0);
            CHECKF(t.has_rg_track == RG[i].has_t && (!t.has_rg_track || t.rg_track_gain == RG[i].t) &&
                   t.has_rg_album == RG[i].has_a && (!t.has_rg_album || t.rg_album_gain == RG[i].a),
                   "gains %zu: track %d %.2f album %d %.2f", i, t.has_rg_track, t.rg_track_gain, t.has_rg_album,
                   t.rg_album_gain);
        }
        /* an MP3's TXXX the same */
        fr.n = 0;
        text(&fr, 3, "TIT2", "Loud Tag");
        frame(&fr, 3, "TXXX", 0, "REPLAYGAIN_TRACK_GAIN\0" "+1000 dB", 30);
        frame(&fr, 3, "TXXX", 0, "REPLAYGAIN_ALBUM_GAIN\0" "-4.00 dB", 30);
        snprintf(path, sizeof path, "%s/rgloud.mp3", dir);
        write_mp3(path, 3, 0, NULL, &fr, NULL);
        CHECK(tags_read(path, &t) == 0);
        CHECKF(!t.has_rg_track && t.has_rg_album && t.rg_album_gain == -4.0f, "MP3 gains: track %d album %d %.2f",
               t.has_rg_track, t.has_rg_album, t.rg_album_gain);
    }

    /* ID3v2.3 with an extended header (6 bytes, its size not counting itself):
     * read as a frame, it ended the tag */
    fr.n = 0;
    text(&fr, 3, "TIT2", "Ext Three");
    text(&fr, 3, "TPE1", "Artist Three");
    text(&fr, 3, "TCON", "(8)Free Jazz");             /* (its own words win) */
    buf_t ext = {.n = 0};
    put_be(&ext, 6, 4);
    put_be(&ext, 0, 2);                                /* flags */
    put_be(&ext, 64, 4);                               /* padding size */
    snprintf(path, sizeof path, "%s/v23ext.mp3", dir);
    write_mp3(path, 3, 0x40, &ext, &fr, NULL);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "Ext Three");
    CHECK_STR(t.artist, "Artist Three");
    CHECK_STR(t.genre, "Free Jazz");

    /* ID3v2.4 with an extended header (syncsafe, counting itself), UTF-8 text */
    fr.n = 0;
    frame(&fr, 4, "TIT2", 3, "Ext F\xC3\xBCnf", 9);
    frame(&fr, 4, "TALB", 3, "Album Four", 10);
    frame(&fr, 4, "TCON", 3, "Electronic", 10);
    ext.n = 0;
    put_syncsafe(&ext, 6);
    ext.b[ext.n++] = 1;                                /* one byte of flags */
    ext.b[ext.n++] = 0;
    snprintf(path, sizeof path, "%s/v24ext.mp3", dir);
    write_mp3(path, 4, 0x40, &ext, &fr, NULL);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "Ext F\xC3\xBCnf");
    CHECK_STR(t.album, "Album Four");
    CHECK_STR(t.genre, "Electronic");

    /* A frame whose size, added to where it starts, comes round to 0 in 32 bits
     * (the H2's size_t): the same frame was read again for good. On a 64-bit
     * computer the sum never wrapped, so there this only shows the file is
     * refused the same way; the alarm ends the test where it would hang. */
    alarm(30);
    fr.n = 0;
    put(&fr, "TIT2", 4);
    put_be(&fr, 0xFFFFFFF6u, 4);                       /* 10 (the frame's header) + this = 2^32 */
    put_be(&fr, 0, 2);
    snprintf(path, sizeof path, "%s/wrap.mp3", dir);
    write_mp3(path, 3, 0, NULL, &fr, NULL);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "wrap");
    data = NULL;
    CHECK(tags_picture(path, &data, &len) != 0 && data == NULL);
    unlink(path);
    /* (the audit's 26 bytes: three frames that step backwards) */
    static const unsigned char back[] = {'I', 'D', '3', 3, 0, 0, 0, 0, 0, 16, 'T', 'I', 'T', '2', 0xFF, 0xFF, 0xFF, 0xFA,
                                         0xFF, 0xFF, 0xFF, 0xF2, 0, 0, 0, 0};
    snprintf(path, sizeof path, "%s/back.mp3", dir);
    FILE *bf = fopen(path, "wb");
    if (bf) { fwrite(back, 1, sizeof back, bf); fclose(bf); }
    tags_read(path, &t);
    CHECK_STR(t.title, "back");
    unlink(path);
    /* and an extended header of nearly 4 GB (4 + its size wrapped to 2): no frames */
    fr.n = 0;
    text(&fr, 3, "TIT2", "Never Read");
    ext.n = 0;
    put_be(&ext, 0xFFFFFFFEu, 4);
    snprintf(path, sizeof path, "%s/extwrap.mp3", dir);
    write_mp3(path, 3, 0x40, &ext, &fr, NULL);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "extwrap");
    unlink(path);
    alarm(0);

    /* Unsynchronisation (FF 00 for each FF that could pass for a sync): over the
     * whole tag in v2.3, frame by frame in v2.4, where a frame's size counts the
     * bytes as written. A v2.4 tag with the header's flag, undone whole as v2.3's,
     * lost every frame after the first with an FF in it (a JPEG cover): no title. */
    {
        static const unsigned char jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0x00, 0xFF, 0xFF, 0xE1, 'J'};
        unsigned char apic[64];
        size_t an = 0;
        memcpy(apic, "\0image/jpeg\0\x03\0", 14);                    /* Latin-1, MIME, front cover, no words */
        an = 14;
        memcpy(apic + an, jpeg, sizeof jpeg);
        an += sizeof jpeg;
        for (int version = 3; version <= 4; version++) {
            for (int how = 0; how < (version == 4 ? 2 : 1); how++) {   /* (v2.4: the header's flag, or each frame's) */
                buf_t body = {.n = 0}, fr2 = {.n = 0};
                if (version == 4) unsync(&body, apic, an);   /* (v2.3: the whole tag below, sizes as plain) */
                else put(&body, apic, an);
                put(&fr2, "APIC", 4);
                if (version == 4) put_syncsafe(&fr2, (uint32_t)body.n);
                else put_be(&fr2, (uint32_t)body.n, 4);
                put_be(&fr2, version == 4 ? 0x0002 : 0, 2);
                put(&fr2, body.b, body.n);
                if (version == 4) {
                    /* a title with a data length before it (flag 01), an artist with a group byte (40) */
                    static const char ti[] = "\x03Real Title", ar[] = "\x03Real Artist";
                    put(&fr2, "TIT2", 4);
                    put_syncsafe(&fr2, 4 + sizeof ti - 1);
                    put_be(&fr2, 0x0003, 2);
                    put_syncsafe(&fr2, sizeof ti - 1);
                    put(&fr2, ti, sizeof ti - 1);
                    put(&fr2, "TPE1", 4);
                    put_syncsafe(&fr2, 1 + sizeof ar - 1);
                    put_be(&fr2, 0x0040, 2);
                    fr2.b[fr2.n++] = 7;
                    put(&fr2, ar, sizeof ar - 1);
                } else {
                    buf_t plain = {.n = 0};
                    text(&plain, 3, "TIT2", "Real Title");
                    text(&plain, 3, "TPE1", "Real Artist");
                    put(&fr2, plain.b, plain.n);
                }
                buf_t whole = {.n = 0};
                if (version == 3) unsync(&whole, fr2.b, fr2.n);
                else put(&whole, fr2.b, fr2.n);
                snprintf(path, sizeof path, "%s/unsync%d%d.mp3", dir, version, how);
                write_mp3(path, version, version == 3 || how == 0 ? 0x80 : 0, NULL, &whole, NULL);
                CHECK(tags_read(path, &t) == 0 && t.has_picture);
                CHECKF(!strcmp(t.title, "Real Title") && !strcmp(t.artist, "Real Artist"),
                       "v2.%d/%d: \"%s\" \"%s\"", version, how, t.title, t.artist);
                data = NULL;
                CHECKF(tags_picture(path, &data, &len) == 0 && len == sizeof jpeg && data && !memcmp(data, jpeg, len), "v2.%d/%d len %zu %02x %02x", version, how, len, data ? data[0] : 0, data && len > 1 ? data[1] : 0);
                free(data);
                unlink(path);
            }
        }
    }

    /* UTF-16 with half a surrogate pair: a high half not followed by a low one
     * was joined with the next character anyway ("⑁B" for D800 'A' 'B': the A
     * eaten), and a lone low half was written as a 3-byte surrogate, which isn't
     * UTF-8. Either is now U+FFFD, and what follows it is kept. */
    {
        static const unsigned char ti[] = {0xFF, 0xFE, 0x00, 0xD8, 'A', 0, 'B', 0,       /* BOM, D800 A B */
                                           0x00, 0xDC, 'C', 0,                          /* DC00 C */
                                           0x3D, 0xD8, 0x00, 0xDE,                      /* a whole pair: U+1F600 */
                                           0x3D, 0xD8};                                 /* a high half at the end */
        static const unsigned char ar[] = {0xFE, 0xFF, 0xD8, 0x3D, 0xDE, 0x00, 0, 'Z'};   /* big-endian: U+1F600 Z */
        buf_t f16 = {.n = 0};
        frame(&f16, 3, "TIT2", 1, ti, sizeof ti);
        frame(&f16, 3, "TPE1", 1, ar, sizeof ar);
        snprintf(path, sizeof path, "%s/halves.mp3", dir);
        write_mp3(path, 3, 0, NULL, &f16, NULL);
        CHECK(tags_read(path, &t) == 0);
        CHECK_STR(t.title, "\xEF\xBF\xBD" "AB" "\xEF\xBF\xBD" "C" "\xF0\x9F\x98\x80" "\xEF\xBF\xBD");
        CHECK_STR(t.artist, "\xF0\x9F\x98\x80" "Z");
        unlink(path);
    }

    /* ID3v1.1 only: the file name was all there was */
    unsigned char v1[128] = "TAG";
    v1_field(v1 + 3, "V1 Title", 30);
    v1_field(v1 + 33, "V1 Artist \xC9t\xE9", 30);     /* (Latin-1) */
    v1_field(v1 + 63, "V1 Album", 30);
    v1_field(v1 + 93, "2001", 4);
    v1_field(v1 + 97, "a comment", 28);
    v1[125] = 0;
    v1[126] = 7;                                       /* v1.1: track 7 */
    v1[127] = 8;                                       /* Jazz */
    snprintf(path, sizeof path, "%s/v1only.mp3", dir);
    write_mp3(path, 0, 0, NULL, NULL, v1);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "V1 Title");
    CHECK_STR(t.artist, "V1 Artist \xC3\x89t\xC3\xA9");
    CHECK_STR(t.album, "V1 Album");
    CHECK_STR(t.genre, "Jazz");
    CHECK(t.year == 2001 && t.track == 7);

    /* a v2.3 tag with just a title (and a numbered genre), v1 for the rest */
    fr.n = 0;
    text(&fr, 3, "TIT2", "From V2");
    text(&fr, 3, "TCON", "32");
    v1[126] = 0;                                       /* (v1.0: no track number) */
    v1[127] = 255;                                     /* (no genre) */
    snprintf(path, sizeof path, "%s/both.mp3", dir);
    write_mp3(path, 3, 0, NULL, &fr, v1);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "From V2");
    CHECK_STR(t.artist, "V1 Artist \xC3\x89t\xC3\xA9");
    CHECK_STR(t.genre, "Classical");
    CHECK(t.track == 0 && t.year == 2001);

    /* none at all: the file's name */
    snprintf(path, sizeof path, "%s/Bare Name.mp3", dir);
    write_mp3(path, 0, 0, NULL, NULL, NULL);
    CHECK(tags_read(path, &t) == 0);
    CHECK_STR(t.title, "Bare Name");
    CHECK(!t.artist[0] && !t.genre[0]);

    /* A tag too big to hold whole (a cover of megabytes in each song: read
     * whole, twice over, it took the H2's memory and the player with it):
     * the texts on both sides of the picture, and the picture itself from
     * the file, in each version; with an extended header; with another big
     * frame ahead of it */
    {
        static const struct { int version, ext; size_t pic, before; } big[] = {
            {3, 0, 3000000, 0}, {4, 0, 3000000, 0}, {2, 0, 3000000, 0},
            {3, 1, 2500000, 0}, {4, 1, 2500000, 0}, {3, 0, 1500000, 2000000}, {4, 0, 12000000, 0},
        };
        /* (on the H2, the limit its player sets: a picture of 12 MB held
         * whole is more than the H2 has, for this test as for the player) */
        size_t most = getenv("FATHOM_TEST_ON_H2") ? (size_t)4 * 1024 * 1024 : (size_t)-1;
        tags_set_max_picture(most);
        for (size_t i = 0; i < sizeof big / sizeof big[0]; i++) {
            snprintf(path, sizeof path, "%s/big%d.mp3", dir, (int)i);
            write_big_mp3(path, big[i].version, big[i].ext, big[i].pic, big[i].before);
            CHECK(tags_read(path, &t) == 0);
            CHECK_STR(t.title, "Big Tag Song");
            CHECK_STR(t.album, "Big Tag Album");
            CHECK_STR(t.artist, "Big Tag Artist");
            CHECK(t.has_picture == 1 && t.sample_rate == 44100);
            unsigned char *bd = NULL;
            size_t bn = 0;
            if (big[i].pic <= most) CHECK(tags_picture(path, &bd, &bn) == 0 && pic_right(bd, bn, big[i].pic));
            else CHECK(tags_picture(path, &bd, &bn) != 0 && bd == NULL);
            free(bd);
            /* a picture over the limit set (4 MB on the H2) is left unread */
            tags_set_max_picture(1024 * 1024);
            bd = NULL;
            CHECK(tags_picture(path, &bd, &bn) != 0 && bd == NULL);
            tags_set_max_picture(most);
            unlink(path);
        }
        /* a small picture in a big tag (behind a big frame of something else) is found as ever */
        snprintf(path, sizeof path, "%s/bigsmall.mp3", dir);
        write_big_mp3(path, 3, 0, 30000, 2000000);
        unsigned char *bd = NULL;
        size_t bn = 0;
        CHECK(tags_read(path, &t) == 0 && t.has_picture == 1);
        CHECK_STR(t.album, "Big Tag Album");
        CHECK(tags_picture(path, &bd, &bn) == 0 && pic_right(bd, bn, 30000));
        free(bd);
        unlink(path);
        /* a WAV's and an AIFF's cover, from the ID3 chunk they keep it in
         * (read from the file, as an MP3's: not through FFmpeg, twice over) */
        {
            char src[300], out[300];
            snprintf(src, sizeof src, "%s/forwav.mp3", dir);
            write_big_mp3(src, 3, 0, 3000001, 0);
            for (int aiff = 0; aiff < 2; aiff++) {
                snprintf(out, sizeof out, "%s/cover.%s", dir, aiff ? "aiff" : "wav");
                wrap_id3(src, out, aiff, 1);
                bd = NULL;
                CHECK(tags_picture(out, &bd, &bn) == 0 && pic_right(bd, bn, 3000001));
                free(bd);
                wrap_id3(src, out, aiff, 0);
                bd = NULL;
                CHECK(tags_picture(out, &bd, &bn) != 0 && bd == NULL);
                unlink(out);
            }
            unlink(src);
        }
        /* a FLAC whose comment block is megabytes (read whole before): the
         * tags on both sides of the big comment, and a sheet among them */
        snprintf(path, sizeof path, "%s/bigvc.flac", dir);
        write_big_flac(path, 12000000, NULL);
        CHECK(tags_read(path, &t) == 0 && t.sample_rate == 44100 && t.bits == 16 && t.duration_ms == 4000);
        CHECK_STR(t.title, "Big Comment Song");
        CHECK_STR(t.album, "Big Comment Album");
        unlink(path);
        snprintf(path, sizeof path, "%s/bigvcsheet.flac", dir);
        write_big_flac(path, 3000000, "FILE \"x.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n");
        char *sheet = NULL;
        size_t sn = 0;
        CHECK(tags_read(path, &t) == 0 && t.has_cuesheet == 1);
        CHECK_STR(t.album, "Big Comment Album");
        CHECK(tags_cuesheet(path, &sheet, &sn) == 0 && sheet && sn > 20 && !strncmp(sheet, "FILE \"x.flac\"", 13));
        free(sheet);
        unlink(path);
        /* and a tag just under the size held whole reads as before */
        snprintf(path, sizeof path, "%s/whole.mp3", dir);
        write_big_mp3(path, 3, 0, 900000, 0);
        bd = NULL;
        CHECK(tags_read(path, &t) == 0 && t.has_picture == 1);
        CHECK_STR(t.title, "Big Tag Song");
        CHECK(tags_picture(path, &bd, &bn) == 0 && pic_right(bd, bn, 900000));
        free(bd);
        unlink(path);
    }

    /* A FLAC's metadata blocks are walked 1,024 of them at most: a file of
     * empty blocks (zeros after "fLaC") was read from end to end, four bytes
     * at a time. What a file has in its first blocks is read as ever. */
    {
        long off = 0, plen = 0;
        snprintf(path, sizeof path, "%s/padded.flac", dir);
        write_padded_flac(path, 500);
        CHECK(tags_read(path, &t) == 0 && t.sample_rate == 44100 && t.has_picture == 1);
        CHECK_STR(t.title, "Past The Padding");
        CHECK(tags_picture_at(path, &off, &plen) == 0 && plen == 4);
        write_padded_flac(path, 5000);
        CHECK(tags_read(path, &t) == 0 && t.sample_rate == 44100 && t.has_picture == 0);
        CHECK_STR(t.title, "padded");
        CHECK(tags_picture_at(path, &off, &plen) == -1);
        unlink(path);
    }

    /* Comments whose lengths are past their block's end: a count of 2^32 - 1
     * and a first comment of 2^32 - 4 bytes. On the H2 (a 32-bit long) the
     * lyrics' reader passed over it with a seek 4 bytes back, onto the same
     * length, and read it again 4 billion times. The tags32 test runs this
     * with fseek as the H2's; the alarm ends it where it would hang. */
    {
        alarm(10);
        snprintf(path, sizeof path, "%s/longcomment.flac", dir);
        write_bad_comment_flac(path);
        char *ly = NULL;
        size_t lyn = 0;
        CHECK(tags_lyrics(path, &ly, &lyn) == -1 && ly == NULL);
        char *sheet = NULL;
        size_t sn = 0;
        CHECK(tags_cuesheet(path, &sheet, &sn) == -1 && sheet == NULL);
        CHECK(tags_read(path, &t) == 0 && t.sample_rate == 44100);
        CHECK_STR(t.title, "longcomment");
        long off = 0, plen = 0;
        CHECK(tags_picture_at(path, &off, &plen) == -1);
        unlink(path);
        alarm(0);
    }

    /* A text longer than a field (255 bytes) is cut at a character's start: a
     * long title in Japanese (three bytes a character) ended in half of one.
     * A FLAC's comment, an ID3v2.4 frame in UTF-8 and one in UTF-16 */
    {
        char longjp[400];
        size_t n = 0;
        longjp[n++] = 'a';                             /* (so that 255 falls inside a character) */
        while (n + 3 < 300) { memcpy(longjp + n, "\xE4\xBA\xA4", 3); n += 3; }   /* 交 */
        longjp[n] = '\0';
        snprintf(path, sizeof path, "%s/longjp.flac", dir);
        CHECK(t_write_flac(path, &(t_flac_t){.frames = 441, .tags = {{"TITLE", longjp}, {"ARTIST", longjp}}}) == 0);
        CHECK(tags_read(path, &t) == 0);
        CHECKF(strlen(t.title) == 253 && !memcmp(t.title, longjp, 253), "FLAC: %zu bytes", strlen(t.title));
        CHECK(!strcmp(t.title, t.artist));
        unlink(path);
        fr.n = 0;
        longjp[0] = 'b';                               /* ("bb": 253, where ID3 text stops, falls inside a character) */
        memmove(longjp + 1, longjp, strlen(longjp) + 1);
        frame(&fr, 4, "TIT2", 3, longjp, strlen(longjp));
        unsigned char u16[700];
        size_t un = 0;
        u16[un++] = 0xFF, u16[un++] = 0xFE;
        for (int k = 0; k < 120; k++) u16[un++] = 0xA4, u16[un++] = 0x4E;   /* (交, 120 of them) */
        frame(&fr, 4, "TALB", 1, u16, un);
        snprintf(path, sizeof path, "%s/longjp.mp3", dir);
        write_mp3(path, 4, 0, NULL, &fr, NULL);
        CHECK(tags_read(path, &t) == 0);
        CHECKF(strlen(t.title) % 3 == 2 && strlen(t.title) >= 250 && !memcmp(t.title, longjp, strlen(t.title)),
               "MP3: %zu bytes", strlen(t.title));
        CHECKF(strlen(t.album) % 3 == 0 && strlen(t.album) >= 249 && !memcmp(t.album, longjp + 2, strlen(t.album)),
               "MP3 UTF-16: %zu bytes", strlen(t.album));
        unlink(path);
    }

    const char *names[] = {"v22", "v23ext", "v24ext", "v1only", "both", "Bare Name"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        snprintf(path, sizeof path, "%s/%s.mp3", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
    return t_result();
}
