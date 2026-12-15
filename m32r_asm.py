"""Tiny M32R assembler for the hand-written firmware hooks (big endian).
Program = list of items: ('label', name) | (16, value) | (32, value) | ('b8'|'b16'|'b24', opcode, label).
Rules of the CPU that the assembler enforces: a 32-bit instruction and a label start on a 4-byte
boundary (a lone 16-bit half is padded with 0xf000); branch target = (pc & ~3) + disp * 4."""
import struct


def L(name): return ('label', name)
ALIGN = ('align',)                 # pad to a 4-byte boundary (use after JL: it returns to the next word)
def PUSH(r): return (16, 0x207f | r << 8)
def POP(r): return (16, 0x20ef | r << 8)
def MV(d, s): return (16, 0x1080 | d << 8 | s)
def ADD(d, s): return (16, 0x00a0 | d << 8 | s)
def SUB(d, s): return (16, 0x0020 | d << 8 | s)
def MUL(d, s): return (16, 0x1060 | d << 8 | s)
def NEG(d, s): return (16, 0x0030 | d << 8 | s)
def OR(d, s): return (16, 0x00e0 | d << 8 | s)
def CMP(a, b): return (16, 0x0040 | a << 8 | b)
def CMPU(a, b): return (16, 0x0050 | a << 8 | b)
def LDI(r, v): assert -128 <= v <= 127; return (16, 0x6000 | r << 8 | (v & 0xff))
def ADDI(r, v): assert -128 <= v <= 127; return (16, 0x4000 | r << 8 | (v & 0xff))
def SLLI(r, n): return (16, 0x5040 | r << 8 | n)
def SRLI(r, n): return (16, 0x5000 | r << 8 | n)
def SRAI(r, n): return (16, 0x5020 | r << 8 | n)
def LDUB0(d, s): return (16, 0x2090 | d << 8 | s)
def LDB0(d, s): return (16, 0x2080 | d << 8 | s)
def STB0(src, base): return (16, 0x2000 | src << 8 | base)
def JL(r): return (16, 0x1ec0 | r)
def JMP(r): return (16, 0x1fc0 | r)
def BC(lab): return ('b8', 0x7c00, lab)
def BNC(lab): return ('b8', 0x7d00, lab)
def BRA(lab): return ('b8', 0x7f00, lab)
def w32(h, l): return (32, (h & 0xffff) << 16 | (l & 0xffff))
def SETH(r, v): return w32(0xd0c0 | r << 8, v)
def OR3(d, s, v): return w32(0x80e0 | d << 8 | s, v)
def ADD3(d, s, v): assert -32768 <= v <= 32767; return w32(0x80a0 | d << 8 | s, v)
def AND3(d, s, v): return w32(0x80c0 | d << 8 | s, v)
def XOR3(d, s, v): return w32(0x80d0 | d << 8 | s, v)
def LD(d, disp, s): return w32(0xa0c0 | d << 8 | s, disp)
def ST(src, disp, base): return w32(0xa040 | src << 8 | base, disp)
def LDUB(d, disp, s): return w32(0xa090 | d << 8 | s, disp)
def LDB(d, disp, s): return w32(0xa080 | d << 8 | s, disp)
def STB(src, disp, base): return w32(0xa000 | src << 8 | base, disp)
def CMPI(r, v): return w32(0x8040 | r, v)
def CMPUI(r, v): return w32(0x8050 | r, v)
def BEQZ(r, lab): return ('b16', 0xb080 | r, lab)
def BNEZ(r, lab): return ('b16', 0xb090 | r, lab)
def BLTZ(r, lab): return ('b16', 0xb0a0 | r, lab)
def BGEZ(r, lab): return ('b16', 0xb0b0 | r, lab)
def BEQ(a, b, lab): return ('b16', 0xb000 | a << 8 | b, lab)
def BNE(a, b, lab): return ('b16', 0xb010 | a << 8 | b, lab)
def BL(lab): return ('b24', 0xfe, lab)
def LA(r, addr): return [SETH(r, addr >> 16), OR3(r, r, addr & 0xffff)]   # load a 32-bit constant


def flat(items):
    out = []
    for it in items:
        if isinstance(it, list):
            out += flat(it)
        else:
            out.append(it)
    return out


def assemble(items, base, extern=None):
    """-> (bytes, {label: addr}).  extern = {label: addr} for targets outside this block."""
    assert base % 4 == 0
    items = flat(items)
    for final in (False, True):
        labels = dict(extern or {})
        out = bytearray()

        def pad():
            if len(out) % 4:
                out.extend(struct.pack('>H', 0xf000))

        for it in items:
            pc = base + len(out)
            if it[0] == 'align':
                pad()
            elif it[0] == 'label':
                pad()
                labels[it[1]] = base + len(out)
                if final:
                    assert labels[it[1]] == lab_final[it[1]]
            elif it[0] == 16:
                out += struct.pack('>H', it[1])
            elif it[0] == 32:
                pad()
                out += struct.pack('>I', it[1])
            else:
                kind, op, lab = it
                if kind != 'b8':
                    pad()
                    pc = base + len(out)
                tgt = lab_final[lab] if final else 0
                assert tgt % 4 == 0
                d = (tgt - (pc & ~3)) // 4 if final else 0
                if kind == 'b8':
                    assert -128 <= d <= 127, lab
                    out += struct.pack('>H', op | (d & 0xff))
                elif kind == 'b16':
                    assert -32768 <= d <= 32767
                    out += struct.pack('>HH', op, d & 0xffff)
                else:
                    out += struct.pack('>I', op << 24 | (d & 0xffffff))
        pad()
        lab_final = labels
    return bytes(out), labels
