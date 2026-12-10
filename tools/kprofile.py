#!/usr/bin/env python3
"""Where the kernel spent its time, from the H2's /proc/profile.

    python3 tools/kprofile.py PROFILE System.map [TOP]          one profile
    python3 tools/kprofile.py BEFORE AFTER System.map [TOP]     what came between two

The kernel samples itself at every timer tick when booted with profile=N
(CONFIG_PROFILING; linux_cmdline.txt on the card). /proc/profile: a 32-bit
word with the bucket's size in bytes, then one 32-bit counter a bucket,
from _stext on (little-endian on the X1000). The last bucket also counts
anything past the kernel's text (modules: Wi-Fi). Only the kernel's own
time: a user program's ticks are not in it. Code run with interrupts off
is counted where they come back on.

Copy it with `cat /proc/profile > /tmp/p` (writing to it starts it over),
and use the System.map of the kernel that wrote it (the build's
/cache/br-h2/build/linux-*/System.map).
"""
import bisect
import struct
import sys


def load_profile(path):
    data = open(path, 'rb').read()
    step = struct.unpack_from('<I', data, 0)[0]
    n = (len(data) - 4) // 4
    return step, list(struct.unpack_from('<%dI' % n, data, 4))


def load_map(path):
    addrs, names, stext = [], [], None
    for line in open(path):
        f = line.split()
        if len(f) < 3:
            continue
        a = int(f[0], 16)
        if f[2] == '_stext':
            stext = a
        if f[1] in 'tTwW':
            addrs.append(a)
            names.append(f[2])
    order = sorted(range(len(addrs)), key=lambda i: addrs[i])
    return stext, [addrs[i] for i in order], [names[i] for i in order]


def main(argv):
    if len(argv) >= 4 and not argv[3].isdigit():
        step, before = load_profile(argv[1])
        step2, after = load_profile(argv[2])
        if step != step2 or len(before) != len(after):
            sys.exit('the two profiles are not from the same boot')
        counts = [b - a for a, b in zip(before, after)]
        mapf, rest = argv[3], argv[4:]
    elif len(argv) >= 3:
        step, counts = load_profile(argv[1])
        mapf, rest = argv[2], argv[3:]
    else:
        sys.exit(__doc__)
    top = int(rest[0]) if rest else 30
    stext, addrs, names = load_map(mapf)
    if stext is None:
        sys.exit('no _stext in the map')
    per = {}
    last = len(counts) - 1
    for i, c in enumerate(counts):
        if not c:
            continue
        if i == last:
            name = '(last bucket: past the text, modules)'
        else:
            k = bisect.bisect_right(addrs, stext + i * step) - 1
            name = names[k] if k >= 0 else '?'
        per[name] = per.get(name, 0) + c
    total = sum(per.values())
    print('%d ticks in the kernel, %d-byte buckets' % (total, step))
    acc = 0
    for name, c in sorted(per.items(), key=lambda kv: -kv[1])[:top]:
        acc += c
        print('%7d %5.1f%% %5.1f%%  %s' % (c, 100.0 * c / total, 100.0 * acc / total, name))


if __name__ == '__main__':
    main(sys.argv)
