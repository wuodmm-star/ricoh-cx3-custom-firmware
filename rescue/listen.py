"""Listen only on a USB serial adapter (never transmits). Usage: python listen.py COM4 [seconds]
Shows what arrives at 38400 8N1, saves it to listen_<time>.log, and says when the CX3 boot text is seen."""
import sys, time, serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM4"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 60
s = serial.Serial(port, 38400, bytesize=8, parity="N", stopbits=1, timeout=0.2)
log = open(time.strftime("listen_%m%d_%H%M%S.log"), "wb")
print(f"listening on {port} at 38400 8N1 for {secs:.0f} s (receive only)", flush=True)
buf = b""; t0 = time.time(); found = False
while time.time() - t0 < secs:
    d = s.read(256)
    if not d:
        continue
    log.write(d); log.flush(); buf += d
    txt = "".join(chr(c) if 32 <= c < 127 or c in (10, 13) else f"<{c:02x}>" for c in d)
    print(f"[{time.time() - t0:6.2f}s] {txt}", flush=True)
    if not found and (b"DCD starting" in buf or b"Version 01.11" in buf):
        found = True
        print("\n*** CX3 boot text seen: this point is the camera's transmit pin ***\n", flush=True)
printable = sum(1 for c in buf if 32 <= c < 127 or c in (10, 13, 27))
print(f"done: {len(buf)} bytes, {printable} readable; boot text {'FOUND' if found else 'not seen'}")
