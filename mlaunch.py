"""Ricoh CX3 MLAUNCH3 firmware container: parse header, build flat images for Ghidra.

Layout (reverse engineered from v1.11):
  0x000  16-byte magic
  0x010  model/version word (02 01 01 11 -> v1.11)
  0x018  build date/time BCD (20100723 00124051)
  0x020  segment table, 20-byte big-endian entries:
         (file_off rel. to 0x200, load_addr, size, bss_addr, bss_size)
  0x160  trailer entry: (entry?, payload_end, file_end, checksum?, 1)
  0x200  payload
"""
import struct
import sys
import json
from pathlib import Path

HDR = 0x200


def parse(b: bytes):
    segs = []
    i = 0x20
    while i < 0x160:
        off, load, size, bss, bss_size = struct.unpack(">5I", b[i:i + 20])
        segs.append(dict(off=off, load=load, size=size, bss=bss, bss_size=bss_size))
        i += 20
    tail = struct.unpack(">5I", b[0x160:0x174])
    info = dict(
        version=b[0x10:0x14].hex(),
        build=b[0x18:0x20].hex(),
        entry=tail[0], payload_end=tail[1], file_end=tail[2], checksum=tail[3],
        segments=segs,
    )
    assert tail[2] == len(b), "file_end field does not match file length"
    return info


def main(src, outdir):
    b = Path(src).read_bytes()
    info = parse(b)
    out = Path(outdir)
    out.mkdir(parents=True, exist_ok=True)
    main_segs = [s for s in info["segments"] if s["load"] >= 0x20000000]
    other = [s for s in info["segments"] if s["load"] < 0x20000000]
    base = min(s["load"] for s in main_segs)
    end = max(s["load"] + s["size"] for s in main_segs)
    flat = bytearray(end - base)
    for s in main_segs:
        assert s["load"] - base == s["off"], "load/offset relation broken"
        flat[s["load"] - base:s["load"] - base + s["size"]] = b[HDR + s["off"]:HDR + s["off"] + s["size"]]
    (out / f"main_{base:08x}.bin").write_bytes(flat)
    for s in other:
        (out / f"seg_{s['load']:08x}.bin").write_bytes(b[HDR + s["off"]:HDR + s["off"] + s["size"]])
    info["flat_base"] = base
    info["flat_size"] = len(flat)
    (out / "layout.json").write_text(json.dumps(info, indent=1))
    print(json.dumps({k: (hex(v) if isinstance(v, int) else v) for k, v in info.items() if k != "segments"}))
    for s in info["segments"]:
        print(" ".join(f"{k}={v:#x}" for k, v in s.items()))


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
