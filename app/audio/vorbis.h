/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Ogg Vorbis files. On the H2 through Tremor (libvorbisidec: integer, as
 * floating point is slow on the X1000), on a computer through Tremor or
 * libvorbisfile, whichever pkg-config finds (FATHOM_HAVE_VORBIS, and
 * FATHOM_VORBIS_TREMOR for Tremor). Both have vorbisfile's API, which does
 * the gapless trimming (granule positions), exact seeking and the length;
 * this hides where they differ (headers, ov_read's arguments, the samples).
 */
#ifndef FATHOM_VORBIS_H
#define FATHOM_VORBIS_H

#include <stddef.h>
#include <stdint.h>

/* The first n bytes of a file are an Ogg page starting a Vorbis stream (Opus
 * and FLAC in Ogg are not). 64 bytes are enough. Always built. */
int vorbis_sniff(const unsigned char *head, size_t n);
/* The same, for a file. */
int vorbis_file_is_vorbis(const char *path);

/* A file whose comment header (its tags, and any pictures in them: a 3 MB
 * cover is a 4 MB comment) is very big takes about four times that to open,
 * all of it read and kept: a 4 MB one took the H2 from 10 MB free to the
 * edge of being stopped for memory. Always built.
 * vorbis_comment_bytes: the size of a file's comment header, from its Ogg
 * pages' sizes alone (nothing of it read), counted no further than `enough`
 * (it's at least that, then); -1 if the pages don't say.
 * vorbis_too_big: whether one of that size is better not opened with
 * avail_kb of memory available (0 or less: not known, never). Under 1 MB
 * never (ordinary covers, whatever the memory).
 * vorbis_too_big_now: the same for a file, with the memory there is now
 * (/proc/meminfo's MemAvailable; vorbis_test_mem_kb for the tests: -1 is
 * that again). */
int64_t vorbis_comment_bytes(const char *path, int64_t enough);
int vorbis_too_big(int64_t comment_bytes, long avail_kb);
int vorbis_too_big_now(const char *path);
void vorbis_test_mem_kb(long kb);

typedef struct vorbis_file vorbis_file_t;

/* NULL if it can't be opened, isn't Vorbis, isn't mono or stereo, or no
 * Vorbis library was built in. *frames is 0 when the length is unknown. */
vorbis_file_t *vorbis_open(const char *path, uint32_t *rate, uint8_t *channels, uint64_t *frames);
/* A stream (radio: no length, no seeking), its bytes from src (up to n into
 * buf; 0 at the end or on an error). */
vorbis_file_t *vorbis_open_stream(size_t (*src)(void *ctx, void *buf, size_t n), void *ctx,
                                  uint32_t *rate, uint8_t *channels);
/* When a link (a chained stream's next song) has begun since the last call:
 * 1 and its "Artist - Title" (or "Title") in out; else 0. */
int vorbis_title(vorbis_file_t *v, char *out, size_t cap);
/* Up to max frames, interleaved and left-justified (the decoder's samples):
 * frames read, 0 at the end, -1 on error. Tremor gives 16 bits. */
long vorbis_read(vorbis_file_t *v, int32_t *out, long max);
int  vorbis_seek(vorbis_file_t *v, uint64_t frame);
void vorbis_close(vorbis_file_t *v);

#endif
