/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * fathom-decode-bench FILE...: each file decoded as fast as it goes, through the
 * player's own decoders (decoder_open, decoder_read), and its cost said as the
 * share of one CPU it takes while playing (process CPU time over audio time).
 * Read the file once first (cat FILE > /dev/null) so the card isn't timed. With
 * FATHOM_BENCH_HASH set, a hash of every sample too (two builds' decoders compared).
 * With FATHOM_BENCH_PROF=FILE, where the time goes: the program counter every
 * 10 ms of CPU (SIGPROF), written to FILE as hex addresses, one a line, to be
 * matched to the unstripped binary's symbols (nm -n) on the Mac.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include "audio/decoder.h"

static double secs(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

#define PROF_MAX 200000
static unsigned long prof_pc[PROF_MAX];
static volatile int prof_n;

static void prof_tick(int sig, siginfo_t *si, void *ctx)
{
    (void)sig, (void)si;
#if defined(__mips__)
    unsigned long pc = (unsigned long)((ucontext_t *)ctx)->uc_mcontext.pc;
#else
    unsigned long pc = 0;
    (void)ctx;
#endif
    if (prof_n < PROF_MAX) prof_pc[prof_n++] = pc;
}

static void prof_start(void)
{
    struct sigaction sa = {0};
    sa.sa_sigaction = prof_tick;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    struct itimerval it = {{0, 10000}, {0, 10000}};
    setitimer(ITIMER_PROF, &it, NULL);
}

static void prof_write(const char *path)
{
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_PROF, &off, NULL);
    FILE *o = fopen(path, "w");
    if (!o) return;
    for (int i = 0; i < prof_n; i++) fprintf(o, "%lx\n", prof_pc[i]);
    fclose(o);
    printf("profile: %d samples in %s\n", prof_n, path);
}

int main(int argc, char **argv)
{
    const char *prof = getenv("FATHOM_BENCH_PROF");
    if (prof) prof_start();
    static int32_t buf[4096 * 8];
    for (int a = 1; a < argc; a++) {
        audio_format_t f;
        decoder_t *d = decoder_open(argv[a], &f);
        if (!d) { printf("%s: can't be opened (why %d)\n", argv[a], decoder_open_why()); continue; }
        double w0 = secs(CLOCK_MONOTONIC), c0 = secs(CLOCK_PROCESS_CPUTIME_ID);
        unsigned long long frames = 0, hash = 1469598103934665603ull;
        int hashing = getenv("FATHOM_BENCH_HASH") != NULL;
        long n;
        while ((n = decoder_read(d, buf, 4096)) > 0) {
            frames += (unsigned long long)n;
            if (hashing)
                for (long i = 0; i < n * f.channels; i++) hash = (hash ^ (uint32_t)buf[i]) * 1099511628211ull;
        }
        double wall = secs(CLOCK_MONOTONIC) - w0, cpu = secs(CLOCK_PROCESS_CPUTIME_ID) - c0;
        double audio = f.rate ? (double)frames / f.rate : 0;
        printf("%s: %u Hz %u-bit %u ch, %.1f s of audio in %.2f s (CPU %.2f s): %.1f %% of the CPU while playing",
               argv[a], f.rate, f.bits, f.channels, audio, wall, cpu, audio > 0 ? 100 * cpu / audio : 0);
        if (hashing) printf("; samples %016llx", hash);
        printf("\n");
        decoder_close(d);
    }
    if (prof) prof_write(prof);
    return 0;
}
