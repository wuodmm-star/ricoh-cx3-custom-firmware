"""Ricoh CX3 MLAUNCH checksum (from FUN_20103300): sum(byte * ((start+i)%6 + 2)) over the payload."""
import sys, struct
import numpy as np

def ricoh_csum(data: bytes, start: int) -> int:
    a = np.frombuffer(data, np.uint8).astype(np.uint64)
    w = (np.arange(start, start + len(a), dtype=np.uint64) % 6) + 2
    return int((a * w).sum()) & 0xffffffff

def check(path):
    b = open(path, 'rb').read()
    start, total, fsize, stored = struct.unpack('>I', b[0x20:0x24])[0], *struct.unpack('>III', b[0x164:0x170])
    calc = ricoh_csum(b[0x200:0x200 + total], start)
    print(f"{path.split('/')[-1]}: stored {stored:08x} calc {calc:08x} {'OK' if calc == stored else 'MISMATCH'}")
    return calc == stored

if __name__ == '__main__':
    ok = all(check(p) for p in sys.argv[1:])
    sys.exit(0 if ok else 1)
