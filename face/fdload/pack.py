"""make FACEDET.BIN from a module ELF image: python pack.py <image.bin> <bss size> <out>"""
import sys, struct
b = bytearray(open(sys.argv[1], 'rb').read())
while len(b) % 4: b.append(0)
bss = int(sys.argv[2], 0)
a = s = 0
for i in range(32, len(b), 4):
    a = (a + struct.unpack_from('>I', b, i)[0]) & 0xffffffff
    s = (s + a) & 0xffffffff
struct.pack_into('>IIII', b, 8, len(b), bss, a, s)
assert struct.unpack_from('>I', b, 0)[0] == 0x46445431 and len(b) + bss <= 0xe3000
open(sys.argv[3], 'wb').write(b)
print('%s: %d bytes + bss %d, sums %08x %08x' % (sys.argv[3], len(b), bss, a, s))
