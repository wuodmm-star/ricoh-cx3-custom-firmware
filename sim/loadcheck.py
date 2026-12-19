#!/usr/bin/env python3
"""Check loadimg.c against an independent re-implementation of the update-file format.

    python3 loadcheck.py FILE [FILE ...]

For every file: parse the header here in Python, build the expected memory
image (RAM pre-filled with 0xA5 so that bss clearing is visible), and compare
segment CRCs, bss contents and whole-RAM CRCs with what "coretest loadtest"
reports after fw_load_file().  The files are only read.
"""
import os, re, struct, subprocess, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
CORETEST = os.path.join(HERE, 'coretest')
REGIONS = [(0x20000000, 0x800000), (0x05000000, 0x20000)]


def check(path):
    d = open(path, 'rb').read()
    ok = True
    segs = []
    for i in range(16):
        off, load, size, bss, bss_size = struct.unpack_from('>5I', d, 0x20 + 20 * i)
        if load == 0xffffffff or size == 0:
            continue
        segs.append((i, off, load, size, bss, bss_size))
    entry, payload_end, file_end, checksum, flag = struct.unpack_from('>5I', d, 0x160)
    ram = {b: bytearray(b'\xa5' * s) for b, s in REGIONS}

    def put(addr, data):
        for b, s in REGIONS:
            if b <= addr and addr + len(data) <= b + s:
                ram[b][addr - b:addr - b + len(data)] = data
                return
        raise SystemExit('segment outside the test RAM: %08x+%x' % (addr, len(data)))

    for i, off, load, size, bss, bss_size in segs:
        put(load, d[0x200 + off:0x200 + off + size])
        if bss_size:
            put(bss, bytes(bss_size))
    # overlaps between a bss area and the data of another segment would make the order matter
    spans = [(load, load + size, 'data%d' % i) for i, off, load, size, bss, bss_size in segs] + \
            [(bss, bss + bss_size, 'bss%d' % i) for i, off, load, size, bss, bss_size in segs if bss_size]
    spans.sort()
    overlaps = [(a, b) for a, b in zip(spans, spans[1:]) if b[0] < a[1]]
    out = subprocess.run([CORETEST, 'loadtest', path], stdout=subprocess.PIPE).stdout.decode()
    m = re.search(r'entry=([0-9a-f]+) payload_end=([0-9a-f]+) file_end=([0-9a-f]+) checksum=([0-9a-f]+) flag=(\d+) used=(\d+)', out)
    if not m:
        print('FAIL: no header line from coretest loadtest:\n' + out)
        return False
    got = [int(m.group(k), 16) for k in range(1, 5)] + [int(m.group(5)), int(m.group(6))]
    exp = [entry, payload_end, file_end, checksum, flag, len(segs)]
    if got != exp:
        print('FAIL header: got %s expected %s' % (got, exp))
        ok = False
    seen = 0
    for ln in out.splitlines():
        m = re.match(r'seg +(\d+) off=([0-9a-f]+) load=([0-9a-f]+) size=([0-9a-f]+) crc=([0-9a-f]+) bss=([0-9a-f]+) bss_size=([0-9a-f]+) bss_nonzero=(\d+)', ln)
        if not m:
            continue
        i = int(m.group(1))
        vals = [int(m.group(k), 16) for k in range(2, 8)]
        ref = [s for s in segs if s[0] == i]
        if not ref:
            print('FAIL: loader reports unused entry %d' % i)
            ok = False
            continue
        _, off, load, size, bss, bss_size = ref[0]
        crc = zlib.crc32(d[0x200 + off:0x200 + off + size]) & 0xffffffff
        if vals != [off, load, size, crc, bss, bss_size] or int(m.group(8)) != 0:
            print('FAIL seg %d: got %s nonzero=%s expected %s' % (i, ['%x' % v for v in vals], m.group(8),
                                                               ['%x' % v for v in (off, load, size, crc, bss, bss_size)]))
            ok = False
        seen += 1
    if seen != len(segs):
        print('FAIL: loader reports %d segments, file has %d' % (seen, len(segs)))
        ok = False
    m = re.search(r'ram20 crc=([0-9a-f]+) ram05 crc=([0-9a-f]+)', out)
    exp_crc = [zlib.crc32(bytes(ram[b])) & 0xffffffff for b, s in REGIONS]
    if not m or [int(m.group(1), 16), int(m.group(2), 16)] != exp_crc:
        print('FAIL: whole-RAM CRC differs (got %s, expected %s)' % (m.groups() if m else None, ['%08x' % c for c in exp_crc]))
        ok = False
    nbytes = sum(s[3] for s in segs)
    nbss = sum(s[5] for s in segs)
    print('%s: %s  segments=%d data=%d bytes bss=%d bytes entry=%08x payload_end=%x file_end=%x (file is %x) checksum=%08x overlaps=%d' % (
        'LOAD OK' if ok else 'LOAD FAIL', path, len(segs), nbytes, nbss, entry, payload_end, file_end, len(d), checksum, len(overlaps)))
    for a, b in overlaps:
        print('   overlap: %s %08x-%08x with %s %08x-%08x' % (a[2], a[0], a[1], b[2], b[0], b[1]))
    return ok


if __name__ == '__main__':
    res = [check(p) for p in sys.argv[1:]]
    sys.exit(0 if all(res) else 1)
