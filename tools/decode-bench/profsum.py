# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""profsum.py NM PCS [N]: fathom-decode-bench's profile (FATHOM_BENCH_PROF) by function, the N
(30) most sampled. NM: `nm -n` of the unstripped bench (the cross nm, on the build tree's copy)."""
import bisect, subprocess, sys, collections
syms = []
for l in open(sys.argv[1]):
    p = l.split()
    if len(p) >= 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
syms.sort(); addrs = [a for a, _ in syms]
c = collections.Counter()
pcs = [int(x, 16) for x in open(sys.argv[2]) if x.strip()]
for pc in pcs:
    i = bisect.bisect_right(addrs, pc) - 1
    c[syms[i][1] if i >= 0 else '?'] += 1
for name, n in c.most_common(int(sys.argv[3]) if len(sys.argv) > 3 else 30):
    print('%6.1f %%  %5d  %s' % (100 * n / len(pcs), n, name))
