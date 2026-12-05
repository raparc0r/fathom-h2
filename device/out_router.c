/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "out_router.h"
#include "audio/out_bt.h"

#include <stdio.h>

typedef struct {
    audio_output_t alsa, bt;
    int use_bt;
} router_t;

static router_t R;
static audio_output_t *cur(void) { return R.use_bt ? &R.bt : &R.alsa; }

static int r_open(void *c, const audio_format_t *f) { (void)c; return cur()->open(cur()->ctx, f); }
static long r_write(void *c, const int32_t *x, long n) { (void)c; return cur()->write(cur()->ctx, x, n); }
static long r_delay(void *c) { (void)c; return cur()->delay(cur()->ctx); }
static void r_drain(void *c) { (void)c; cur()->drain(cur()->ctx); }
static void r_flush(void *c) { (void)c; cur()->flush(cur()->ctx); }
static void r_pause(void *c, int on) { (void)c; cur()->pause(cur()->ctx, on); }
static void r_close(void *c) { (void)c; cur()->close(cur()->ctx); }
static void r_describe(void *c, char *o, int cap) { (void)c; cur()->describe(cur()->ctx, o, cap); }
/* (Bluetooth has none: its flush) */
static void r_flush_soft(void *c)
{
    (void)c;
    if (cur()->flush_soft) cur()->flush_soft(cur()->ctx);
    else cur()->flush(cur()->ctx);
}
static long r_join_depth(void *c)
{
    (void)c;
    return cur()->join_depth ? cur()->join_depth(cur()->ctx) : 0;
}
static int r_open_keeps(void *c)
{
    (void)c;
    return cur()->open_keeps ? cur()->open_keeps(cur()->ctx) : 0;
}
static unsigned r_wire_bits(void *c)
{
    (void)c;
    return cur()->wire_bits ? cur()->wire_bits(cur()->ctx) : 0;
}
/* (Bluetooth has none: 0, nothing given back) */
static int r_idle(void *c, int what)
{
    (void)c;
    return cur()->idle ? cur()->idle(cur()->ctx, what) : 0;
}
/* (Bluetooth has none: its pause ends the stream) */
static int r_pause_fades(void *c)
{
    (void)c;
    return cur()->pause_fades ? cur()->pause_fades(cur()->ctx) : 0;
}
static int r_set_eq(void *c, const eq_profile_t *p)
{
    (void)c;
    return cur()->set_eq ? cur()->set_eq(cur()->ctx, p) : 0;
}

void out_router_create(audio_output_t *out, const audio_output_t *alsa, const audio_output_t *bt)
{
    R.alsa = *alsa;
    if (bt) R.bt = *bt;
    *out = (audio_output_t){.open = r_open, .write = r_write, .delay = r_delay, .drain = r_drain, .flush = r_flush,
                            .pause = r_pause, .close = r_close, .describe = r_describe, .ctx = &R, .set_eq = r_set_eq,
                            .flush_soft = r_flush_soft, .join_depth = r_join_depth,
                            .open_keeps = r_open_keeps, .wire_bits = r_wire_bits, .idle = r_idle,
                            .pause_fades = r_pause_fades};
}

void out_router_alsa(void *ctx, void *device)
{
    (void)ctx;
    R.use_bt = 0;
    out_alsa_set_device(R.alsa.ctx, device);
}

void out_router_bt(void *ctx, void *pcm)
{
    (void)ctx;
    if (!R.bt.ctx) return;
    R.use_bt = pcm != NULL;
    out_bt_set_pcm(R.bt.ctx, pcm);
}

int out_router_on_bt(void) { return R.use_bt; }
