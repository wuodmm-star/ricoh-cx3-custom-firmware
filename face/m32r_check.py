"""check an m32r objdump listing: 32-bit instructions must be word aligned, branch/bl targets word aligned.
usage: python m32r_check.py file.dis [...]"""
import sys, re
bad = 0
for f in sys.argv[1:]:
    for l in open(f):
        m = re.match(r'\s*([0-9a-f]{8}):\s+((?:[0-9a-f]{2} ){2,4})\s*(.*)', l)
        if not m: continue
        a = int(m.group(1), 16); by = m.group(2).split(); txt = m.group(3)
        if len(by) == 4 and int(by[0], 16) & 0x80 and a % 4:
            print('%s: 32-bit insn at unaligned %08x: %s' % (f, a, l.strip())); bad += 1
        if a % 4 == 2 and len(by) == 4:
            print('%s: 4-byte group at %08x' % (f, a)); bad += 1
        if '||' in txt and not txt.rstrip().endswith('|| nop'):      # parallel pair = a 32-bit insn split by gas
            print('%s: parallel pair (misplaced 32-bit insn?) at %08x: %s' % (f, a, l.strip())); bad += 1
        for t in re.findall(r'\b(?:b\w*|bl|bra)\s+(?:r\d+,)*\s*([0-9a-f]{8})\b', txt):
            if int(t, 16) % 4:
                print('%s: branch target %s not aligned: %s' % (f, t, l.strip())); bad += 1
print('m32r_check: %d problems' % bad)
sys.exit(1 if bad else 0)
