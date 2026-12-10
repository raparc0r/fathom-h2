/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * resident FILE: which of FILE's pages are in memory (the page cache), one
 * character a page, 0 or 1, on one line; the count to stderr. For the player's
 * code layout (tools/layout/layout.py): run on the H2 against the player's own
 * file while it runs.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    int fd = open(argv[1], O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) { perror(argv[1]); return 1; }
    long pg = sysconf(_SC_PAGESIZE);
    size_t n = ((size_t)st.st_size + pg - 1) / pg;
    void *m = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    unsigned char *v = malloc(n);
    if (m == MAP_FAILED || !v || mincore(m, st.st_size, v)) { perror("mincore"); return 1; }
    size_t r = 0;
    for (size_t i = 0; i < n; i++) { putchar('0' + (v[i] & 1)); r += v[i] & 1; }
    putchar('\n');
    fprintf(stderr, "%zu of %zu pages (%ld B) resident\n", r, n, pg);
    return 0;
}
