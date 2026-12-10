/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * MP3 files as the decoder opens them: the LAME/Info frame's encoder delay
 * and padding are taken off (gapless) whether or not an ID3v2 tag stands in
 * front of the audio, and a tag (a big cover in it) changes nothing of what
 * is decoded. The decoder passes over the tag without reading it (tags are
 * the library's: library/tags.c). Files written here by hand: an Info frame
 * and silent frames, 128 kb/s, 44.1 kHz stereo.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <mpg123.h>

#include "audio/decoder.h"
#include "library/cue.h"
#include "test_util.h"

#define FRAME_BYTES 417           /* 144 * 128000 / 44100 */
#define SPF 1152                  /* samples a frame */

static void be32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

/* An ID3v2.3 tag: a title, and a picture of `cover` bytes. */
static void write_id3(FILE *f, size_t cover)
{
    static const char mime[] = "image/jpeg";
    size_t apic = 1 + sizeof mime + 1 + 1 + cover;   /* encoding, mime and its NUL, type, description's NUL, data */
    size_t body = 10 + 6 + 10 + apic;
    unsigned char h[10] = {'I', 'D', '3', 3, 0, 0};
    h[6] = (unsigned char)(body >> 21 & 0x7f);
    h[7] = (unsigned char)(body >> 14 & 0x7f);
    h[8] = (unsigned char)(body >> 7 & 0x7f);
    h[9] = (unsigned char)(body & 0x7f);
    fwrite(h, 1, sizeof h, f);
    unsigned char fh[10] = {'T', 'I', 'T', '2'};
    be32(fh + 4, 6);
    fwrite(fh, 1, sizeof fh, f);
    fwrite("\0Title", 1, 6, f);
    memcpy(fh, "APIC", 4);
    be32(fh + 4, (unsigned long)apic);
    fwrite(fh, 1, sizeof fh, f);
    fputc(0, f);
    fwrite(mime, 1, sizeof mime, f);
    fputc(3, f);
    fputc(0, f);
    for (size_t i = 0; i < cover; i++) fputc((int)(i * 7 & 0xfe), f);   /* (never 0xFF: nothing that looks like a frame) */
}

/* `frames` silent frames after an Info frame that says how many there are
 * and what the encoder added: `delay` samples before, `padding` after. */
static int write_mp3(const char *path, size_t cover, unsigned frames, unsigned delay, unsigned padding)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (cover) write_id3(f, cover);
    unsigned char fr[FRAME_BYTES] = {0xFF, 0xFB, 0x90, 0x00};
    unsigned char *x = fr + 4 + 32;                  /* after the header and the (empty) side info */
    memcpy(x, "Info", 4);
    be32(x + 4, 0xF);                                /* frames, bytes, a seek table, quality */
    be32(x + 8, frames);
    be32(x + 12, (unsigned long)frames * FRAME_BYTES);
    for (int i = 0; i < 100; i++) x[16 + i] = (unsigned char)(i * 256 / 100);
    be32(x + 116, 50);
    unsigned char *l = x + 120;
    memcpy(l, "LAME3.100", 9);
    l[9] = 0x01;                                     /* tag revision 0, constant bitrate */
    l[21] = (unsigned char)(delay >> 4);
    l[22] = (unsigned char)((delay & 15) << 4 | padding >> 8);
    l[23] = (unsigned char)padding;
    fwrite(fr, 1, sizeof fr, f);
    memset(fr + 4, 0, sizeof fr - 4);
    for (unsigned i = 0; i < frames; i++) fwrite(fr, 1, sizeof fr, f);
    return fclose(f);
}

/* Everything the decoder gives for `path` from frame `from`: how many frames
 * (-1: it didn't open or seek), and a sum over the samples with their place. */
static long decode(const char *path, uint64_t from, audio_format_t *fmt, uint64_t *sum)
{
    decoder_t *d = decoder_open(path, fmt);
    if (!d) return -1;
    if (from && decoder_seek(d, from)) { decoder_close(d); return -1; }
    static int32_t buf[2048 * 2];
    long total = 0, n;
    uint64_t h = 1469598103934665603ULL;
    while ((n = decoder_read(d, buf, 2048)) > 0) {
        for (long i = 0; i < n * fmt->channels; i++) h = (h ^ (uint32_t)buf[i]) * 1099511628211ULL;
        total += n;
    }
    decoder_close(d);
    if (sum) *sum = h;
    return n < 0 ? -1 : total;
}

/* Frames with no Info frame: `pattern` says each one's channels ('s' stereo,
 * 'm' mono); their side info and data are `noise`'s (bytes from a seed, so
 * that they decode to something other than silence), or zeros. */
static int write_frames(const char *path, const char *pattern, unsigned noise)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    uint32_t r = noise;
    for (const char *p = pattern; *p; p++) {
        unsigned char fr[FRAME_BYTES] = {0xFF, 0xFB, 0x90, *p == 'm' ? 0xC0 : 0x00};
        for (int i = 4; i < FRAME_BYTES && noise; i++) {
            r ^= r << 13; r ^= r >> 17; r ^= r << 5;
            fr[i] = (unsigned char)(r >> 24);
        }
        fwrite(fr, 1, sizeof fr, f);
    }
    return fclose(f);
}

/* What mpg123 itself makes of a mono file, at the encoding the decoder takes
 * (32 bits if this mpg123 has it): left-justified, into out; frames, or -1 */
static long mpg123_mono(const char *path, int32_t *out, long cap)
{
    mpg123_handle *mh = mpg123_new(NULL, NULL);
    if (!mh) return -1;
    mpg123_param(mh, MPG123_ADD_FLAGS, MPG123_QUIET | MPG123_GAPLESS, 0);
    mpg123_param(mh, MPG123_RESYNC_LIMIT, -1, 0);
    mpg123_format_none(mh);
    int enc = mpg123_format(mh, 44100, MPG123_MONO, MPG123_ENC_SIGNED_32) == MPG123_OK ? MPG123_ENC_SIGNED_32
            : (mpg123_format(mh, 44100, MPG123_MONO, MPG123_ENC_SIGNED_16), MPG123_ENC_SIGNED_16);
    long got = 0;
    if (mpg123_open(mh, path) == MPG123_OK) {
        unsigned char b[4096 * 4];
        size_t done;
        int r;
        while ((r = mpg123_read(mh, b, sizeof b, &done)) == MPG123_OK || r == MPG123_NEW_FORMAT || done) {
            for (size_t i = 0; enc == MPG123_ENC_SIGNED_32 && i + 4 <= done && got < cap; i += 4) memcpy(&out[got++], b + i, 4);
            for (size_t i = 0; enc == MPG123_ENC_SIGNED_16 && i + 2 <= done && got < cap; i += 2) {
                int16_t s;
                memcpy(&s, b + i, 2);
                out[got++] = (int32_t)((uint32_t)(uint16_t)s << 16);
            }
            if (r == MPG123_DONE) break;
        }
        mpg123_close(mh);
    } else {
        got = -1;
    }
    mpg123_delete(mh);
    return got;
}

/* A file that changes between stereo and mono on the way (stitched together:
 * a podcast's ads, a show's music and talk) plays to its end; a mono file
 * gives both sides the same samples mpg123 decodes */
static void mono_and_stereo(const char *dir)
{
    char path[300];
    snprintf(path, sizeof path, "%s/mixed.mp3", dir);
    static const char *const kinds[] = {"ssssssssssmmmmmmmmmm", "mmmmmmmmmmssssssssss", "sssssmmmmmsssssmmmmm"};
    for (int k = 0; k < 3; k++) {
        CHECK(write_frames(path, kinds[k], 0) == 0);
        audio_format_t f;
        long n = decode(path, 0, &f, NULL);
        CHECKF(n == (long)strlen(kinds[k]) * SPF && f.channels == 2, "%s: %ld frames of %ld, %u channels", kinds[k], n,
               (long)strlen(kinds[k]) * SPF, f.channels);
    }

    CHECK(write_frames(path, "mmmmmmmmmmmmmmmmmmmmmmmmmmmmmm", 12345) == 0);
    static int32_t want[30 * SPF], got[30 * SPF * 2];
    long nw = mpg123_mono(path, want, 30 * SPF);
    audio_format_t f;
    decoder_t *d = decoder_open(path, &f);
    CHECK(d && f.channels == 2);
    long ng = 0, r;
    while (d && ng < 30 * SPF && (r = decoder_read(d, got + ng * 2, 30 * SPF - ng)) > 0) ng += r;
    decoder_close(d);
    long same = 0, loud = 0;
    for (long i = 0; i < ng && i < nw; i++) {
        same += got[2 * i] == want[i] && got[2 * i + 1] == want[i];
        loud += want[i] != 0;
    }
    CHECKF(nw > 0 && ng == nw && same == nw && loud > nw / 4, "mono: %ld frames (mpg123 %ld), %ld the same, %ld not silent",
           ng, nw, same, loud);
    unlink(path);
}

/* The frames read from a CUE track of `file` (CD frames [cs, ce), ce 0: to
 * the end), what it said its length was in *says; -1 if it didn't open */
static long decode_part(const char *file, uint32_t cs, uint32_t ce, uint64_t *says)
{
    char p[400];
    cue_part_path(p, sizeof p, file, 1, cs, ce);
    audio_format_t f = {0};
    long n = decode(p, 0, &f, NULL);
    *says = f.total_frames;
    return n;
}

/* A whole album in one MP3 with no Info frame, its frames of different sizes
 * (an encoder that writes none: mpg123's length is a guess from the first
 * frame's bitrate): a CUE sheet's tracks are where the sheet says, past the
 * guess too. They were refused beyond it, and the track across it played on
 * to the file's end. */
static void cue_on_a_guessed_length(const char *dir)
{
    char path[300];
    snprintf(path, sizeof path, "%s/album.mp3", dir);
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    unsigned char big[1044] = {0xFF, 0xFB, 0xE0, 0x00};   /* 320 kb/s: 144 * 320000 / 44100 */
    unsigned char small[104] = {0xFF, 0xFB, 0x10, 0x00};  /* 32 kb/s */
    fwrite(big, 1, sizeof big, f);
    for (int i = 0; i < 199; i++) fwrite(small, 1, sizeof small, f);
    CHECK(fclose(f) == 0);
    const long all = 200L * SPF, at2 = 2 * 44100, at4 = 4 * 44100;   /* 5.2 s; tracks at 2 s and 4 s */
    uint64_t says;
    long n = decode_part(path, 0, 2 * CUE_FPS, &says);
    CHECKF(n == at2 && (long)says == at2, "track 1: %ld frames (says %llu), want %ld", n, (unsigned long long)says, at2);
    n = decode_part(path, 2 * CUE_FPS, 4 * CUE_FPS, &says);
    CHECKF(n == at4 - at2 && (long)says == at4 - at2, "track 2: %ld frames (says %llu), want %ld", n,
           (unsigned long long)says, at4 - at2);
    n = decode_part(path, 4 * CUE_FPS, 0, &says);
    /* (its length a guess, from the bitrate of the file before it: near, and not
     * 0, where the first frame's guess ended before the track began) */
    long off = (long)says - (all - at4);
    CHECKF(n == all - at4 && says > 0 && labs(off) * 10 < all - at4, "track 3: %ld frames (says %llu), want %ld", n,
           (unsigned long long)says, all - at4);
    unlink(path);

    /* the same album with a cover in front of it (an ID3v2 tag ten times the music) and an ID3v1 tag
     * after: the last track's length is guessed from the sound's bytes, not the tags' (counted in,
     * it came out a fraction of itself: shown short, and the wheel couldn't reach its end) */
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    write_id3(f, 200 * 1024);
    fwrite(big, 1, sizeof big, f);
    for (int i = 0; i < 199; i++) fwrite(small, 1, sizeof small, f);
    unsigned char v1[128] = "TAG";
    fwrite(v1, 1, sizeof v1, f);
    CHECK(fclose(f) == 0);
    n = decode_part(path, 4 * CUE_FPS, 0, &says);
    off = (long)says - (all - at4);
    CHECKF(n == all - at4 && says > 0 && labs(off) * 10 < all - at4, "track 3 behind a cover: %ld frames (says %llu), want %ld",
           n, (unsigned long long)says, all - at4);
    unlink(path);

    /* a Xing header with no LAME part (iTunes', older encoders': no encoder delay in it) says how many
     * frames there are: the length is exact, and the last track's is the rest of it, not an estimate */
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    unsigned char xing[104] = {0xFF, 0xFB, 0x10, 0x00};
    memcpy(xing + 4 + 32, "Xing", 4);
    be32(xing + 4 + 32 + 4, 0x1);                    /* frames */
    be32(xing + 4 + 32 + 8, 200);
    fwrite(xing, 1, sizeof xing, f);
    fwrite(big, 1, sizeof big, f);
    for (int i = 0; i < 199; i++) fwrite(small, 1, sizeof small, f);
    CHECK(fclose(f) == 0);
    n = decode_part(path, 4 * CUE_FPS, 0, &says);
    /* (mpg123 leaves the decoder's own 529 samples of delay out of such a file) */
    CHECKF(n == all - 529 - at4 && (long)says == n, "track 3 of a Xing file: %ld frames (says %llu), want %ld", n,
           (unsigned long long)says, all - 529 - at4);
    n = decode_part(path, 6 * CUE_FPS, 0, &says);    /* (a track past its end: none, as its length is known) */
    CHECK(n == -1);
    unlink(path);
}

int main(void)
{
    char dir[200], bare[300], tagged[300];
    t_mkdtemp(dir, sizeof dir, "fathom-test-mp3");
    snprintf(bare, sizeof bare, "%s/bare.mp3", dir);
    snprintf(tagged, sizeof tagged, "%s/tagged.mp3", dir);
    const unsigned frames = 60, delay = 576, padding = 1105;
    const long want = (long)frames * SPF - delay - padding;
    CHECK(write_mp3(bare, 0, frames, delay, padding) == 0);
    CHECK(write_mp3(tagged, 300 * 1024, frames, delay, padding) == 0);   /* a 300 KB cover in front */

    audio_format_t fb, ft;
    uint64_t sb = 0, st = 0;
    long nb = decode(bare, 0, &fb, &sb), nt = decode(tagged, 0, &ft, &st);
    /* the length is the music's: the encoder's delay and padding are off it,
     * said at the open and true of what's read */
    CHECK(nb == want && (long)fb.total_frames == want);
    CHECK(nt == want && (long)ft.total_frames == want);
    if (nb != want || nt != want || (long)fb.total_frames != want || (long)ft.total_frames != want)
        fprintf(stderr, "want %ld frames: bare %ld (says %llu), tagged %ld (says %llu)\n", want, nb,
                (unsigned long long)fb.total_frames, nt, (unsigned long long)ft.total_frames);
    CHECK(fb.rate == 44100 && fb.channels == 2 && !strcmp(fb.codec, "MP3"));
    CHECK(ft.rate == 44100 && ft.channels == 2 && !strcmp(ft.codec, "MP3"));
    CHECK(sb == st);                                 /* the same samples, tag or no tag */

    /* a seek lands on the same frame of the music in both */
    long kb = decode(bare, 20000, &fb, &sb), kt = decode(tagged, 20000, &ft, &st);
    CHECK(kb == want - 20000 && kt == want - 20000 && sb == st);

    /* no Info frame's worth of knowledge lost with a tag so big that it is
     * most of the file (a cover of 3 MB) */
    CHECK(write_mp3(tagged, 3 * 1024 * 1024, frames, delay, padding) == 0);
    nt = decode(tagged, 0, &ft, &st);
    CHECK(nt == want && (long)ft.total_frames == want);

    mono_and_stereo(dir);
    cue_on_a_guessed_length(dir);

    unlink(bare);
    unlink(tagged);
    rmdir(dir);
    return t_result();
}
