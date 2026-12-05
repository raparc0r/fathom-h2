#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""Every time in an ISO 9660 image set to one, so that the image made twice
from the same files is the same file (make-upt.sh, the installer):

    tools/release/iso-times.py IMAGE EPOCH

EPOCH: seconds since 1970 (SOURCE_DATE_EPOCH), written as UTC. The times are
the volume's creation and modification dates (in each volume descriptor:
the primary one and Joliet's), each file's and folder's date (its directory
record) and the Rock Ridge times beside it (TF: macOS's hdiutil writes the
time each file's inode last changed, which nothing can set beforehand). The
image is changed in place; nothing else in it moves. Stops, leaving it as it
was, at anything it doesn't expect (a continuation area, a record that runs
out of its sector).
"""
import sys
import time

SECTOR = 2048


def short_date(t):
    """A directory record's 7 bytes: year since 1900, month, day, hour,
    minute, second, zone (15-minute steps; 0: UTC)"""
    return bytes([t.tm_year - 1900, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, 0])


def long_date(t):
    """A volume descriptor's 17: 16 digits (hundredths last) and the zone"""
    return time.strftime('%Y%m%d%H%M%S00', t).encode() + b'\0'


class Bad(Exception):
    pass


def set_tf(img, at, end, short, long_):
    """The System Use entries of a record (at..end): each TF's times"""
    while at + 4 <= end:
        sig, n = bytes(img[at:at + 2]), img[at + 2]
        if n == 0 and sig == b'\0\0':
            return                                   # (padding)
        if n < 4 or at + n > end:
            raise Bad('a System Use entry runs out of its record at %d' % at)
        if sig == b'CE':
            raise Bad('a continuation area (CE) at %d' % at)
        if sig == b'TF':
            flags = img[at + 4]
            size = 17 if flags & 0x80 else 7
            count = bin(flags & 0x7f).count('1')
            if 5 + count * size > n:
                raise Bad('a TF entry shorter than its times at %d' % at)
            for i in range(count):
                p = at + 5 + i * size
                img[p:p + size] = long_ if size == 17 else short
        at += n


def set_dir(img, extent, length, short, long_, seen):
    """Every record of the folder at extent (length bytes), and its folders"""
    if extent in seen:
        return
    seen.add(extent)
    start = extent * SECTOR
    if start + length > len(img):
        raise Bad('a folder past the end of the image')
    sub = []
    for s in range(start, start + length, SECTOR):
        at = s
        while at < s + SECTOR:
            n = img[at]
            if n == 0:
                break                                # (the rest of this sector is empty)
            if n < 34 or at + n > s + SECTOR:
                raise Bad('a directory record runs out of its sector at %d' % at)
            img[at + 18:at + 25] = short
            name_len = img[at + 32]
            su = at + 33 + name_len + (1 - name_len % 2)   # (padded to an even length)
            set_tf(img, su, at + n, short, long_)
            name = bytes(img[at + 33:at + 33 + name_len])
            if img[at + 25] & 2 and name not in (b'\0', b'\1'):
                sub.append((int.from_bytes(img[at + 2:at + 6], 'little'),
                            int.from_bytes(img[at + 10:at + 14], 'little')))
            at += n
    for e, l in sub:
        set_dir(img, e, l, short, long_, seen)


def set_times(img, epoch):
    t = time.gmtime(epoch)
    short, long_ = short_date(t), long_date(t)
    s = 16
    while True:
        at = s * SECTOR
        if at + SECTOR > len(img) or img[at + 1:at + 6] != b'CD001':
            raise Bad('no volume descriptor in sector %d' % s)
        kind = img[at]
        if kind == 255:
            return
        if kind in (1, 2):                           # the primary one, Joliet's
            img[at + 813:at + 830] = long_          # created
            img[at + 830:at + 847] = long_          # modified
            root = at + 156
            img[root + 18:root + 25] = short
            set_dir(img, int.from_bytes(img[root + 2:root + 6], 'little'),
                    int.from_bytes(img[root + 10:root + 14], 'little'), short, long_, set())
        s += 1
        if s >= 32:
            raise Bad('no end to the volume descriptors')


def main():
    if len(sys.argv) != 3:
        sys.exit('usage: iso-times.py IMAGE EPOCH')
    path, epoch = sys.argv[1], int(sys.argv[2])
    with open(path, 'rb') as f:
        img = bytearray(f.read())
    size = len(img)
    try:
        set_times(img, epoch)
    except Bad as e:
        sys.exit('iso-times: %s: %s' % (path, e))
    assert len(img) == size
    with open(path, 'r+b') as f:
        f.write(img)


if __name__ == '__main__':
    main()
