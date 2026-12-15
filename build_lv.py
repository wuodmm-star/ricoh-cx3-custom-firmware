"""Build CX3 MLAUNCH3 with the 56 fps live-view patch (A: 15 sites, B: half-press AE floor).

Every patched byte is checked against its expected original value first; the checksum at 0x16c
is recomputed. Writes only to the output directory given on the command line.
"""
import os
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from csum import ricoh_csum

SRC_DIR = Path(os.environ.get('CX3_FW_DIR', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'stock')))
BASE = 0x2004b000


def fo(addr):
    return addr - BASE + 0x200


# (address of byte to change, original byte, new byte, note)
PATCH_A = [(a + 3, 0x1e, 0x3c, "ld24 #0x12001e -> #0x12003c") for a in (
    0x20239f14, 0x2021d918, 0x2021db1c, 0x2021e898, 0x2021f288, 0x20221ea4, 0x20222178, 0x20222500,
    0x2022d8e4, 0x2022e914, 0x2022ee04, 0x2022ef2c, 0x2022f140, 0x2027f430, 0x2027f738)]
PATCH_B = [(0x20292cc9, 0x3c, 0x3d, "ldi r1,#0x3c -> #0x3d (keep stock half-press AE floor)")]


def build(out_dir: Path, with_b: bool = True):
    f = bytearray((SRC_DIR / "MLAUNCH3").read_bytes())
    orig = bytes(f)
    for addr, old, new, note in PATCH_A + (PATCH_B if with_b else []):
        o = fo(addr)
        assert f[o] == old, f"unexpected byte at {addr:#x}: {f[o]:#04x}"
        f[o] = new
    total = struct.unpack(">I", f[0x164:0x168])[0]
    start = struct.unpack(">I", f[0x20:0x24])[0]
    f[0x16c:0x170] = struct.pack(">I", ricoh_csum(bytes(f[0x200:0x200 + total]), start))
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "MLAUNCH3").write_bytes(f)
    shutil.copyfile(SRC_DIR / "MLAUNCH8", out_dir / "MLAUNCH8")
    diff = [i for i in range(len(f)) if f[i] != orig[i]]
    print(f"{out_dir}: {len(diff)} bytes differ, csum {f[0x16c:0x170].hex()}, size {len(f)} (orig {len(orig)})")
    for i in diff:
        print(f"  file+{i:#08x}  {orig[i]:02x} -> {f[i]:02x}")


if __name__ == "__main__":
    build(Path(sys.argv[1]), with_b=(len(sys.argv) < 3 or sys.argv[2] != "A"))
