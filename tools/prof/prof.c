/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Where a program's CPU goes, for a build made with it (the device build's
 * -DFATHOM_PROF=ON links it into fathom-player; nothing else changes): with
 * FATHOM_PROF=FILE in the environment, the program counter of whichever
 * thread is running, every 10 ms of the process's CPU (ITIMER_PROF), appended
 * to FILE.PID every 2 s as hex addresses, one a line (FILE.PID: the reading
 * helper, the same program started again, inherits FATHOM_PROF and writes
 * its own). Matched to the unstripped
 * binary's symbols with tools/decode-bench/profsum.py. Started before main()
 * (a constructor), so the program itself is untouched.
 */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define RING 8192                      /* (80 s of one busy CPU between two writes: far more than 2 s) */
static unsigned long ring[RING];
static volatile unsigned head;         /* written by the handler only */
static unsigned tail;                  /* read by the writer thread only */
static char out_path[256];

static void tick(int sig, siginfo_t *si, void *ctx)
{
    (void)sig, (void)si;
#if defined(__mips__)
    unsigned long pc = (unsigned long)((ucontext_t *)ctx)->uc_mcontext.pc;
#else
    unsigned long pc = 0;
    (void)ctx;
#endif
    unsigned h = head;
    ring[h % RING] = pc;
    head = h + 1;
}

static void *writer(void *arg)
{
    (void)arg;
    for (;;) {
        nanosleep(&(struct timespec){2, 0}, NULL);
        unsigned h = head;
        if (h - tail > RING) tail = h - RING;   /* (lost: more than the ring) */
        if (h == tail) continue;
        FILE *o = fopen(out_path, "a");
        if (!o) continue;
        for (; tail != h; tail++) fprintf(o, "%lx\n", ring[tail % RING]);
        fclose(o);
    }
    return NULL;
}

__attribute__((constructor)) static void prof_init(void)
{
    const char *e = getenv("FATHOM_PROF");
    if (!e || !*e) return;
    snprintf(out_path, sizeof out_path, "%s.%d", e, (int)getpid());
    struct sigaction sa = {0};
    sa.sa_sigaction = tick;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPROF, &sa, NULL)) return;
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, writer, NULL)) return;
    pthread_attr_destroy(&at);
    struct itimerval it = {{0, 10000}, {0, 10000}};
    setitimer(ITIMER_PROF, &it, NULL);
}
