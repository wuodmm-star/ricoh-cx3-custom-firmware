#!/usr/bin/env python3
"""Differential tests of m32r_core against the GNU simulator (m32r-elf-run).

    difftest.py corpus1 [--n N] [--seed S] [--jobs J] [--work DIR]
    difftest.py fuzz    [--jobs J] [--work DIR] [--quick]
    difftest.py corpus2 [--jobs J] [--work DIR] --image BIN --funcs all.c
    difftest.py bench   [--work DIR]

Run inside WSL (see run_tests.sh).  Nothing outside --work and the directory of
this script is written.
"""
import argparse, json, os, random, re, shutil, subprocess, sys, struct
from multiprocessing import Pool

HERE = os.path.dirname(os.path.abspath(__file__))
TC = os.path.expanduser('~/m32r/tc/bin/')
AS, LD, RUN, OBJCOPY, NM, GCC = (TC + 'm32r-elf-' + t for t in ('as', 'ld', 'run', 'objcopy', 'nm', 'gcc'))
CORETEST = os.environ.get('CORETEST_BIN', os.path.join(HERE, 'coretest'))

TEXT = 0x1000
VEC2 = 0x80000
STOP = 0x100000
DATA = 0x200000
DATA_SIZE = 1024
DUMP = DATA + DATA_SIZE
DUMP_SIZE = 128

LDSCRIPT = """ENTRY(_start)
SECTIONS {
  . = 0x0;       .vec  : { *(.vec) }
  . = 0x1000;    .text : { *(.text) }
  . = 0x80000;   .vec2 : { *(.vec2) }
  . = 0x100000;  .stop : { *(.stop) }
  . = 0x200000;  .data : { *(.data) }
}
"""

EDGE = [0, 1, 2, 3, 4, 0xffffffff, 0xfffffffe, 0x80000000, 0x7fffffff, 0x80000001, 0xff, 0x80, 0x7f,
        0x100, 0xffff, 0x8000, 0x7fff, 0x10000, 0xffff0000, 0xffff8000, 0xffffff80, 0x00ff00ff,
        0x55555555, 0xaaaaaaaa, 31, 32, 33, 63, 64, 16, 8, 0x00007fff, 0x7fff0000, 0x80008000]

CRS_NAMED = ['psw', 'cbr', 'spi', 'spu', 'bpc', 'bbpsw', 'bbpc', 'cr4', 'evb']
CRS_ODD = ['cr7', 'cr9', 'cr10', 'cr11', 'cr12', 'cr13', 'cr15']


class Gen:
    """Random test program generator.  kind:
         u  user environment, M32R2 instruction set
         b  user environment, base M32R instruction set only (assembled with -m32r)
         s  like u, with "sc || x" / "snc || x" pairs (GNU sim: only correct without trace)
         p  like u, with setpsw (GNU sim deviates from the manual; compared in --compat mode)
         o  operating environment: traps, RTE, address exceptions, stack mode changes
         d  operating environment: traps and RTE without any GNU-deviating feature
         e  like d, base M32R instruction set (base engine: "trap || nop" is comparable)
         f  like o, base M32R instruction set
         x  like u, plus arbitrary pairs of register-only instructions written as raw
            encodings (legal or not: same destination twice, wrong pipeline slot, ...)
         y  one raw pair per program (only with --kinds y; used to isolate a failing pair)
    """

    def __init__(self, seed, kind):
        self.r = random.Random(seed)
        self.kind = kind
        self.x = kind not in 'bef'      # extended (M32Rx/M32R2) instructions allowed
        self.oper = kind in 'odef'
        self.safe = kind in 'de'        # operating environment without GNU-deviating features
        self.L = []
        self.nlab = 0
        self.handlers = []

    # ---- helpers -------------------------------------------------------
    def e(self, s):
        self.L.append('\t' + s)

    def label(self):
        self.nlab += 1
        return 'L%d' % self.nlab

    def place(self, lab):
        self.L.append('\t.fillinsn')
        self.L.append(lab + ':')

    def reg(self, avoid=()):
        while True:
            n = self.r.randrange(16)
            if n not in avoid:
                return n

    def val(self):
        p = self.r.random()
        if p < 0.35:
            return self.r.choice(EDGE)
        if p < 0.55:
            return self.r.randrange(41)
        if p < 0.65:
            return (-self.r.randrange(1, 41)) & 0xffffffff
        bits = self.r.choice([8, 16, 24, 32, 32, 32])
        return self.r.getrandbits(bits)

    def li(self, n, v):
        v &= 0xffffffff
        sv = v - (1 << 32) if v & 0x80000000 else v
        c = self.r.random()
        if v < 0x1000000 and c < 0.5:
            self.e('ld24 r%d,#%d' % (n, v))
        elif -128 <= sv < 128 and c < 0.7:
            self.e('ldi r%d,#%d' % (n, sv))
        elif -32768 <= sv < 32768 and c < 0.8:
            self.e('ldi r%d,#%d' % (n, sv))
        else:
            self.e('seth r%d,#0x%x' % (n, v >> 16))
            if v & 0xffff or self.r.random() < 0.3:
                self.e('or3 r%d,r%d,#0x%x' % (n, n, v & 0xffff))

    def addr(self, align):
        return DATA + self.r.randrange(0, DATA_SIZE - 8, align)

    def acc(self):
        if not self.x:
            return ''
        return self.r.choice(['', ',a0', ',a1', ',a1'])

    # ---- single instructions (text only, no preparation needed) -----------
    def simple(self, avoid=()):
        """One instruction that only touches registers / flags."""
        a, b = self.reg(avoid), self.reg()
        c = self.r.random()
        ops2 = ['add', 'addv', 'addx', 'sub', 'subv', 'subx', 'and', 'or', 'xor', 'not', 'neg', 'mv',
                'mul', 'sll', 'srl', 'sra']
        if c < 0.45:
            return '%s r%d,r%d' % (self.r.choice(ops2), a, b)
        if c < 0.55:
            ops = ['cmp', 'cmpu'] + (['cmpeq'] if self.x else [])
            return '%s r%d,r%d' % (self.r.choice(ops), self.reg(), b)
        if c < 0.58 and self.x:
            return '%s r%d' % (self.r.choice(['cmpz', 'pcmpbz']), self.reg())
        if c < 0.68:
            return 'addi r%d,#%d' % (a, self.r.randrange(-128, 128))
        if c < 0.74:
            return 'ldi r%d,#%d' % (a, self.r.randrange(-128, 128))
        if c < 0.84:
            return '%s r%d,#%d' % (self.r.choice(['slli', 'srli', 'srai']), a, self.r.randrange(32))
        if c < 0.88:
            op = self.r.choice(['add3', 'addv3'] if self.x or True else ['add3'])
            return '%s r%d,r%d,#%d' % (op, a, b, self.r.choice([self.r.randrange(-32768, 32768), -1, 1, 0, 32767, -32768]))
        if c < 0.92:
            return '%s r%d,r%d,#0x%x' % (self.r.choice(['and3', 'or3', 'xor3']), a, b, self.r.choice([self.r.getrandbits(16), 0xffff, 0x8000, 0]))
        if c < 0.95:
            return '%s r%d,#%d' % (self.r.choice(['cmpi', 'cmpui']), self.reg(), self.r.choice([self.r.randrange(-32768, 32768), -1, 0, 1]))
        if c < 0.98:
            return '%s r%d,r%d,#%d' % (self.r.choice(['sll3', 'srl3', 'sra3']), a, b, self.r.choice([self.r.randrange(-32768, 32768), 31, 32, 33, 0, -1]))
        return 'seth r%d,#0x%x' % (a, self.r.getrandbits(16))

    def acc_insn(self):
        a, b = self.reg(), self.reg()
        c = self.r.random()
        if c < 0.45:
            op = self.r.choice(['mulhi', 'mullo', 'mulwhi', 'mulwlo', 'machi', 'maclo', 'macwhi', 'macwlo'])
            return '%s r%d,r%d%s' % (op, a, b, self.acc())
        if c < 0.55 and self.x:
            return '%s r%d,r%d' % (self.r.choice(['mulwu1', 'macwu1', 'maclh1', 'msblo']), a, b)
        if c < 0.65:
            return '%s r%d%s' % (self.r.choice(['mvtachi', 'mvtaclo']), a, self.acc())
        if c < 0.85:
            return '%s r%d%s' % (self.r.choice(['mvfachi', 'mvfaclo', 'mvfacmi']), a, self.acc())
        if c < 0.88 and self.x:
            return 'sadd'
        op = self.r.choice(['rac', 'rach'])
        if not self.x:
            return op
        f = self.r.randrange(4)
        if f == 0:
            return op
        if f == 1:
            return '%s a%d' % (op, self.r.randrange(2))
        if f == 2:
            return '%s a%d,a%d' % (op, self.r.randrange(2), self.r.randrange(2))
        return '%s a%d,a%d,#%d' % (op, self.r.randrange(2), self.r.randrange(2), self.r.randrange(1, 3))

    def cr_read(self):
        names = CRS_NAMED + (CRS_ODD if self.r.random() < 0.15 else [])
        return 'mvfc r%d,%s' % (self.reg(), self.r.choice(names))

    # ---- snippets ---------------------------------------------------------
    def s_simple(self):
        self.e(self.simple())

    def s_li(self):
        self.li(self.reg(), self.val())

    def s_acc(self):
        if self.r.random() < 0.3:
            a = self.reg()
            self.li(a, self.val())
            self.e('%s r%d%s' % (self.r.choice(['mvtachi', 'mvtaclo']), a, self.acc()))
        self.e(self.acc_insn())

    def mem16(self, load, prep=True, align_all=False):
        """A 16-bit memory instruction with its base register prepared."""
        a, b = self.reg(), self.reg()
        if load:
            op = self.r.choice(['ld', 'ld', 'ldb', 'ldub', 'ldh', 'lduh', 'ld+'])
        else:
            op = self.r.choice(['st', 'st', 'stb', 'sth', 'st+', 'st-'] + (['stb+', 'sth+'] if self.x else []))
        size = 1 if 'b' in op else 2 if 'h' in op else 4
        ad = self.addr(4 if align_all else size)
        if op == 'st+':
            ad -= 4
        elif op == 'st-':
            ad += 4
        if prep:
            self.li(b, ad)
        form = {'ld+': 'ld r%d,@r%d+', 'st+': 'st r%d,@+r%d', 'st-': 'st r%d,@-r%d',
                'stb+': 'stb r%d,@r%d+', 'sth+': 'sth r%d,@r%d+'}.get(op, op + ' r%d,@r%d')
        return form % (a, b), b, ad

    def s_load(self):
        if self.r.random() < 0.5:
            t, _, _ = self.mem16(True)
            self.e(t)
        else:
            a, b = self.reg(), self.reg()
            op = self.r.choice(['ld', 'ldb', 'ldub', 'ldh', 'lduh'])
            size = 1 if 'b' in op else 2 if 'h' in op else 4
            ad = self.addr(size)
            d = self.r.choice([self.r.randrange(-32768, 32768), 0, 4, -4, 32767, -32768])
            self.li(b, ad - d)
            self.e('%s r%d,@(%d,r%d)' % (op, a, d, b))

    def s_store(self):
        if self.r.random() < 0.5:
            t, _, _ = self.mem16(False)
            self.e(t)
        else:
            a, b = self.reg(), self.reg()
            op = self.r.choice(['st', 'stb', 'sth'])
            size = 1 if 'b' in op else 2 if 'h' in op else 4
            ad = self.addr(size)
            d = self.r.choice([self.r.randrange(-32768, 32768), 0, 4, -4, 32767, -32768])
            self.li(b, ad - d)
            self.e('%s r%d,@(%d,r%d)' % (op, a, d, b))

    def s_pushpop(self):
        self.li(15, self.addr(4) + 4)
        for _ in range(self.r.randrange(1, 4)):
            if self.r.random() < 0.5:
                self.e('push r%d' % self.reg())
            else:
                self.e('pop r%d' % self.reg())
                self.li(15, self.addr(4) + 4)

    def s_lock(self):
        b = self.reg()
        a = self.reg((b,))
        self.li(b, self.addr(4))
        seq = self.r.choice([['lock', 'unlock'], ['unlock'], ['lock'], ['lock', 'unlock', 'unlock']])
        for op in seq:
            self.e('%s r%d,@r%d' % (op, a, b))

    def s_bit(self):
        if not self.x:
            return self.s_simple()
        c = self.r.random()
        if c < 0.3:
            self.e('btst #%d,r%d' % (self.r.randrange(8), self.reg()))
        else:
            b = self.reg()
            ad = self.addr(1)
            d = self.r.choice([self.r.randrange(-32768, 32768), 0, 1, -1])
            self.li(b, ad - d)
            self.e('%s #%d,@(%d,r%d)' % (self.r.choice(['bset', 'bclr']), self.r.randrange(8), d, b))

    def s_sat(self):
        if not self.x:
            return self.s_simple()
        if self.r.random() < 0.5:
            self.e(self.simple())
        self.e('%s r%d,r%d' % (self.r.choice(['sat', 'satb', 'sath']), self.reg(), self.reg()))

    def s_div(self):
        a = self.reg()
        b = self.reg((a,))
        ops = ['div', 'divu', 'rem', 'remu']
        if self.x:
            ops += ['divh', 'divb', 'divuh', 'divub', 'remh', 'remb', 'remuh', 'remub']
        op = self.r.choice(ops)
        x = self.val()
        y = self.r.choice([0, 1, 0xffffffff, 2, 3, 0x80000000, 0x7fffffff, 0xff, 0x80, 0xffff, 0x8000, 7,
                           self.val(), self.val(), self.val()])
        if x == 0x80000000 and y == 0xffffffff:
            x = 0x80000001          # the GNU simulator itself crashes (host SIGFPE) on 0x80000000 / -1
        self.li(a, x)
        self.li(b, y)
        self.e('%s r%d,r%d' % (op, a, b))

    def s_carry(self):
        # add/subtract with carry on edge operands, with C known to be 0 or 1
        a = self.reg()
        b = self.reg((a,))
        c = self.reg((a, b))
        x = self.r.choice(EDGE)
        y = self.r.choice([0xffffffff, 0, 1, 0x7fffffff, 0x80000000, x, x ^ 0xffffffff, (0 - x) & 0xffffffff,
                           (x - 1) & 0xffffffff, self.r.choice(EDGE)])
        self.li(a, x)
        self.li(b, y)
        self.e('ldi r%d,#0' % c)
        self.e('cmpui r%d,#%d' % (c, self.r.randrange(2)))
        for _ in range(self.r.randrange(1, 4)):
            self.e('%s r%d,r%d' % (self.r.choice(['addx', 'subx', 'addx', 'subx', 'addv', 'subv']), a, b))

    def s_crread(self):
        self.e(self.cr_read())

    def psw_value(self):
        v = self.r.getrandbits(16)
        if self.safe:
            # never change the stack mode in the "safe" kinds
            v &= ~0x8080
        return v

    def s_crwrite(self):
        a = self.reg()
        c = self.r.random()
        if c < 0.3:
            self.li(a, self.psw_value() | (self.r.getrandbits(32) & 0xffff0000 if self.r.random() < 0.3 else 0))
            self.e('mvtc r%d,psw' % a)
        elif c < 0.45:
            self.li(a, self.val())
            self.e('mvtc r%d,cbr' % a)
        elif c < 0.6:
            self.li(a, self.addr(4) + 4 if self.r.random() < 0.7 else self.val())
            self.e('mvtc r%d,%s' % (a, self.r.choice(['spi', 'spu'])))
        elif c < 0.9:
            self.li(a, self.val())
            names = ['bpc', 'bbpc', 'bbpsw', 'cr4'] + ([] if self.oper else ['evb']) + (CRS_ODD if self.r.random() < 0.2 else [])
            self.e('mvtc r%d,%s' % (a, self.r.choice(names)))
        else:
            self.e('clrpsw #0x%x' % (self.r.getrandbits(8) & (0x7f if self.safe else 0xff)) if self.x else 'nop')
        if self.r.random() < 0.7:
            self.e(self.cr_read())

    def s_setpsw(self):
        v = self.r.getrandbits(8)
        self.e('setpsw #0x%x' % v)
        self.e('mvfc r%d,psw' % self.reg())

    def filler(self, n, avoid=()):
        for _ in range(n):
            self.e(self.simple(avoid))

    def s_branch(self):
        lab = self.label()
        c = self.r.random()
        if self.r.random() < 0.5:
            self.e(self.simple())
        if c < 0.35:
            ops = ['bc', 'bnc', 'bra', 'bl'] + (['bcl', 'bncl'] if self.x else [])
            self.e('%s.%s %s' % (self.r.choice(ops), self.r.choice('sl'), lab))
        elif c < 0.55:
            a = self.reg()
            b = a if self.r.random() < 0.3 else self.reg()
            self.e('%s r%d,r%d,%s' % (self.r.choice(['beq', 'bne']), a, b, lab))
        elif c < 0.85:
            self.e('%s r%d,%s' % (self.r.choice(['beqz', 'bnez', 'bltz', 'bgez', 'blez', 'bgtz']), self.reg(), lab))
        else:
            t = self.reg()
            self.e('ld24 r%d,#%s' % (t, lab))
            ops = ['jmp', 'jl'] + (['jc', 'jnc'] if self.x else [])
            self.e('%s r%d' % (self.r.choice(ops), t))
        self.filler(self.r.randrange(1, 4))
        self.place(lab)

    def s_call(self):
        f, end = self.label(), self.label()
        c = self.r.random()
        if c < 0.5:
            self.e('bl.%s %s' % (self.r.choice('sl'), f))
        else:
            t = self.reg()
            self.e('ld24 r%d,#%s' % (t, f))
            self.e('jl r%d' % t)
        self.filler(self.r.randrange(0, 3))
        self.e('bra.%s %s' % (self.r.choice('sl'), end))
        self.place(f)
        self.filler(self.r.randrange(1, 4), avoid=(14,))
        self.e('jmp lr')
        self.place(end)

    def s_loop(self):
        c = self.reg()
        lab = self.label()
        self.e('ldi r%d,#%d' % (c, self.r.randrange(2, 7)))
        self.place(lab)
        self.filler(self.r.randrange(1, 5), avoid=(c,))
        self.e('addi r%d,#-1' % c)
        self.e('%s r%d,%s' % (self.r.choice(['bnez', 'bgtz']), c, lab))

    def half(self, left):
        """One half of a parallel pair: (text, preparation already emitted)."""
        c = self.r.random()
        if c < 0.40:
            while True:
                t = self.simple()
                m = t.split()[0]
                if m not in ('add3', 'addv3', 'and3', 'or3', 'xor3', 'cmpi', 'cmpui', 'sll3', 'srl3', 'sra3', 'seth'):
                    if m == 'ldi':
                        t = 'ldi8' + t[3:]
                    return t
        if c < 0.55:
            return self.acc_insn()
        if c < 0.75:
            t, _, _ = self.mem16(self.r.random() < 0.5, align_all=True)
            return t
        if c < 0.82:
            return self.cr_read()
        if c < 0.86:
            return 'nop'
        if c < 0.90:
            return 'btst #%d,r%d' % (self.r.randrange(8), self.reg())
        if c < 0.93:
            return 'mvtc r%d,%s' % (self.reg(), self.r.choice(['cbr', 'bpc', 'bbpc', 'cr4']))
        return self.simple()

    def s_pair(self):
        if not self.x:
            return self.s_simple()
        c = self.r.random()
        if c < 0.25:
            # branch in the left half
            lab = self.label()
            b = self.half(False)
            cc = self.r.random()
            if cc < 0.7:
                self.e('%s.s %s || %s' % (self.r.choice(['bc', 'bnc', 'bra', 'bl', 'bcl', 'bncl']), lab, b))
            else:
                t = self.reg()
                self.e('ld24 r%d,#%s' % (t, lab))
                self.e('%s r%d || %s' % (self.r.choice(['jmp', 'jl', 'jc', 'jnc']), t, b))
            self.filler(self.r.randrange(1, 3))
            self.place(lab)
        else:
            a = self.half(True)
            b = self.half(False)
            if self.r.random() < 0.5:
                a, b = b, a
            self.e('%s || %s' % (a, b))

    def raw16(self):
        """A random valid 16-bit register-only instruction, as a number."""
        r = self.r
        while True:
            op1 = r.choice([0, 0, 1, 4, 5, 5, 6])
            v = (op1 << 12) | r.getrandbits(12)
            r1, op2, r2 = (v >> 8) & 15, (v >> 4) & 15, v & 15
            if op1 == 0:
                if op2 == 7 and r1 not in (0, 3):
                    continue
                if op2 == 15 and r1 >= 8:
                    continue
            elif op1 == 1:
                # (mvtc is left out: two control-register writes in one pair, or mvtc psw
                #  against a write of R15, are not reproduced exactly - see README)
                if op2 not in (0, 2, 4, 6, 8, 9):
                    continue
            elif op1 == 5:
                if op2 == 6 or (op2 == 7 and (r2 & 3) >= 2) or (op2 in (8, 9) and (v & 0x0302)):
                    continue
                if (op2 == 14 and v != 0x50e4) or (op2 == 15 and (r2 & 3) == 3):
                    continue
            return v

    def s_rawpair(self):
        # any two register-only instructions as a parallel pair, legal or not
        self.L.append('\t.fillinsn')
        self.L.append('\t.short 0x%04x, 0x%04x' % (self.raw16(), self.raw16() | 0x8000))

    def s_scsnc(self):
        if self.r.random() < 0.5:
            self.e(self.simple())
        op = self.r.choice(['sc', 'snc'])
        if self.kind == 's' and self.r.random() < 0.8:
            self.e('%s || %s' % (op, self.half(False)))
        else:
            self.e(op)

    # ---- operating-environment events ----------------------------------------
    def s_trap(self):
        # The GNU M32Rx/M32R2 engine loses the jump to the vector for "trap || x" in the
        # operating environment, and the assembler turns every trap in a left slot into
        # "trap || nop".  So for those kinds the trap is forced into a sequential position;
        # the base engine has no pairs and handles the assembler's "trap || nop" correctly.
        n = self.r.randrange(16)
        c = self.r.random()
        if not self.x and c < 0.4:
            if self.safe:
                self.L.append('\t.fillinsn')       # left slot: becomes "trap || nop"
            self.e('trap #%d' % n)
            self.L.append('\t.fillinsn')
        elif c < 0.7 or self.safe:
            # (right-slot traps only in the --compat kinds: the GNU sim stores BPC = X+6
            #  there, my core the address of the next word, X+4)
            self.L.append('\t.fillinsn')
            self.L.append('\t.short 0x%04x, 0x7000' % (0x10f0 + n))
        else:
            self.L.append('\t.fillinsn')
            self.e(self.r.choice(['nop', 'addi r%d,#%d' % (self.reg(), self.r.randrange(-128, 128)),
                                  'mv r%d,r%d' % (self.reg(), self.reg()), 'cmp r%d,r%d' % (self.reg(), self.reg())]))
            self.e('trap #%d' % n)

    def s_rte(self):
        lab = self.label()
        t, u = self.reg(), self.reg()
        self.e('ld24 r%d,#%s' % (t, lab))
        self.e('mvtc r%d,bpc' % t)
        self.li(u, self.psw_value())
        self.e('mvtc r%d,psw' % u)
        if self.r.random() < 0.3:
            self.e(self.simple())
        self.e('rte')
        self.filler(self.r.randrange(0, 2))
        self.place(lab)
        self.e('mvfc r%d,psw' % self.reg())

    def s_unaligned(self):
        a, b = self.reg(), self.reg()
        c = self.r.random()
        if c < 0.6:
            op = self.r.choice(['ld r%d,@r%d', 'st r%d,@r%d', 'ldh r%d,@r%d', 'lduh r%d,@r%d', 'sth r%d,@r%d',
                                'ld r%d,@r%d+', 'st r%d,@+r%d', 'st r%d,@-r%d'] + (['sth r%d,@r%d+'] if self.x else []))
            half = 'h' in op.split()[0]
            self.li(b, self.addr(4) + (1 if half else self.r.randrange(1, 4)))
            self.e(op % (a, b))
        else:
            op = self.r.choice(['ld', 'st', 'ldh', 'lduh', 'sth'])
            half = 'h' in op
            d = self.r.randrange(-2000, 2000)
            self.li(b, self.addr(4) + (1 if half else self.r.randrange(1, 4)) - d)
            self.e('%s r%d,@(%d,r%d)' % (op, a, d, b))
        self.L.append('\t.fillinsn')

    def s_evb(self):
        t = self.reg()
        self.e('ld24 r%d,#%s' % (t, self.r.choice(['vec2', '0'])))
        self.e('mvtc r%d,evb' % t)

    def make_vectors(self):
        V = ['\t.section .vec,"ax"', '\t.org 0x30', '\tbra.l h_ae']
        for n in range(16):
            V += ['\t.org 0x%x' % (0x40 + 4 * n), '\tbra.l h_t%d' % n]
        V += ['\t.section .vec2,"ax"', 'vec2:', '\t.org 0x30', '\tbra.l h_ae']
        for n in range(16):
            V += ['\t.org 0x%x' % (0x40 + 4 * n), '\tbra.l h_u%d' % n]
        H = ['\t.text', '\t.fillinsn', 'h_ae:']
        a = self.reg()
        b = self.reg((a,))
        H += ['\tmvfc r%d,bpc' % a, '\tmvfc r%d,psw' % b]
        if self.r.random() < 0.5:
            H += ['\tmvfc r%d,bbpsw' % self.reg((a,)), '\tmvfc r%d,bbpc' % self.reg((a,))]
        H += ['\taddi r%d,#4' % a, '\tmvtc r%d,bpc' % a, '\trte']
        for pre in 'tu':
            for n in range(16):
                H += ['\t.fillinsn', 'h_%s%d:' % (pre, n)]
                for _ in range(self.r.randrange(0, 3)):
                    H.append('\t' + self.r.choice(['mvfc r%d,bpc', 'mvfc r%d,psw', 'mvfc r%d,bbpsw', 'mvfc r%d,bbpc']) % self.reg())
                if n < 8 and self.r.random() < 0.4:
                    # nested trap; the outer return state must come back through BBPC/BBPSW
                    H.append('\t.fillinsn')
                    H.append('\t.short 0x%04x, 0x7000' % (0x10f0 + self.r.randrange(8, 16)))
                    H.append('\tmvfc r%d,bpc' % self.reg())
                if not self.safe and self.r.random() < 0.2:
                    t = self.reg()
                    H.append('\tmvfc r%d,psw' % t)
                    H.append('\txor3 r%d,r%d,#0x%x' % (t, t, self.r.choice([0x8000, 0x4000, 0x0100, 0xc100])))
                    H.append('\tmvtc r%d,psw' % t)
                if pre == 'u':
                    H.append('\taddi r%d,#1' % self.reg())
                H.append('\trte')
        return V, H

    # ---- whole program -------------------------------------------------------
    def program(self, nsnip):
        r = self.r
        self.L = ['\t.text', '\t.global _start', '_start:']
        if self.oper:
            # two valid stacks
            self.e('ld24 r0,#%d' % (DATA + 512))
            self.e('mvtc r0,spu')
            self.e('ld24 sp,#%d' % (DATA + 256))
        for n in range(16):
            if self.oper and n == 15:
                continue
            self.li(n, self.val())
        for accn in ((0, 1) if self.x else (0,)):
            a = self.reg()
            self.li(a, self.val())
            self.e('mvtachi r%d%s' % (a, ',a%d' % accn if self.x else ''))
            self.li(a, self.val())
            self.e('mvtaclo r%d%s' % (a, ',a%d' % accn if self.x else ''))
        table = [(self.s_simple, 22), (self.s_li, 8), (self.s_acc, 9), (self.s_load, 8), (self.s_store, 8),
                 (self.s_pushpop, 2), (self.s_lock, 1), (self.s_carry, 4), (self.s_bit, 3), (self.s_sat, 2), (self.s_div, 6),
                 (self.s_crread, 3), (self.s_crwrite, 3), (self.s_branch, 9), (self.s_call, 3), (self.s_loop, 1),
                 (self.s_pair, 12)]
        if self.kind in 'us' and self.x:
            table.append((self.s_scsnc, 4 if self.kind == 's' else 1))
        if self.kind == 'p':
            table.append((self.s_setpsw, 4))
        if self.kind == 'x':
            table.append((self.s_rawpair, 40))
        if self.oper:
            table += [(self.s_trap, 6), (self.s_rte, 3), (self.s_evb, 1)]
            if not self.safe:
                table += [(self.s_unaligned, 4)]
                if self.x:
                    table += [(self.s_setpsw, 1)]
        if self.safe:
            # my core clears the LOCK bit on RTE (manual), the GNU sim does not
            table = [(f, w) for f, w in table if f != self.s_lock]
        fns = [f for f, w in table]
        wts = [w for f, w in table]
        if self.kind == 'y':                 # experiment: exactly one raw pair per program
            self.s_rawpair()
            nsnip = 0
        for _ in range(nsnip):
            r.choices(fns, wts)[0]()
        # ---- epilogue: dump every register in a fixed order ----
        self.L.append('\t.fillinsn')
        self.e('mvtc r0,cr4')
        self.e('ld24 r0,#%d' % DUMP)
        for n in range(1, 16):
            self.e('st r%d,@(%d,r0)' % (n, 4 * n))
        self.e('mvfc r1,cr4')
        self.e('st r1,@r0')
        off = 64
        for cr in ['psw', 'cbr', 'spi', 'spu', 'bpc', 'bbpsw', 'bbpc', 'evb']:
            self.e('mvfc r1,%s' % cr)
            self.e('st r1,@(%d,r0)' % off)
            off += 4
        for accn in ((0, 1) if self.x else (0,)):
            for op in ('mvfachi', 'mvfaclo', 'mvfacmi'):
                self.e('%s r1%s' % (op, ',a%d' % accn if self.x else ''))
                self.e('st r1,@(%d,r0)' % off)
                off += 4
        if self.oper:
            self.e('bra.l stop')
        else:
            self.e('ldi r0,#5')
            self.e('ldi r1,#1')
            self.e('ld24 r2,#%d' % DATA)
            self.e('ld24 r3,#%d' % (DATA_SIZE + DUMP_SIZE))
            self.e('trap #0 || nop')
            self.e('ldi r0,#1')
            self.e('ldi r1,#0')
            self.e('trap #0 || nop')
        out = []
        if self.oper:
            V, H = self.make_vectors()
            out += V
        out += self.L
        if self.oper:
            out += H
        out += ['\t.section .stop,"ax"', 'stop:', '\t.long 0xc0000000']
        out += ['\t.data', 'dat:']
        for i in range(0, DATA_SIZE, 4):
            out.append('\t.long 0x%08x' % r.choice([r.getrandbits(32), r.getrandbits(32), r.choice(EDGE)]))
        out.append('\t.space %d' % DUMP_SIZE)
        return out


# ---------------------------------------------------------------------------
def sh(cmd, timeout=60, **kw):
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout, **kw)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired as ex:
        return -999, ex.stdout or b'', ex.stderr or b''


def assemble(base, lines, march):
    """Assemble + link; lines the assembler rejects are replaced by nop."""
    dropped = 0
    for _ in range(8):
        with open(base + '.S', 'w', newline='\n') as f:
            f.write('\n'.join(lines) + '\n')
        flags = ['-m32r'] if march == 'm32r' else ['-' + march, '-hidden', '-bitinst', '-Wnp']
        rc, out, err = sh([AS] + flags + ['-o', base + '.o', base + '.S'])
        if rc == 0:
            break
        bad = set(int(m.group(1)) for m in re.finditer(r'\.S:(\d+): Error', err.decode('latin1')))
        if not bad:
            raise RuntimeError('assembler failed: ' + err.decode('latin1')[:500])
        for ln in bad:
            t = lines[ln - 1]
            if t.startswith('\t') and not t.startswith('\t.'):
                lines[ln - 1] = '\tnop'
                dropped += 1
            else:
                raise RuntimeError('assembler rejects a directive: %s / %s' % (t, err.decode('latin1')[:300]))
    else:
        raise RuntimeError('assembler keeps failing')
    rc, out, err = sh([LD, '-T', os.path.join(os.path.dirname(base), 'test.ld'), '-o', base + '.elf', base + '.o'])
    if rc != 0:
        raise RuntimeError('link failed: ' + err.decode('latin1')[:500])
    return dropped


def gnu_run(base, elf, oper, trace, extra=()):
    """Run the GNU simulator.  Returns (rc, stdout bytes).  The trace goes to base.trace."""
    env = ['--environment', 'operating'] if oper else []
    if trace:
        if oper:
            # no way to stop the GNU sim in the operating environment: cut at the stop marker
            cmd = ("timeout 30 %s %s %s --trace-insn --trace-register %s 2>&1 >/dev/null | head -c 40000000 | "
                   "awk '/--invalid--/{exit} {print} /bra.l 0x%08x/{exit}' > %s.trace") % (RUN, ' '.join(env), ' '.join(extra), elf, STOP, base)
            rc, out, err = sh(['bash', '-c', cmd], timeout=60)
            return rc, b''
        cmd = "ulimit -f 40000; exec timeout 30 %s %s --trace-insn --trace-register --trace-file %s.trace %s" % (
            RUN, ' '.join(extra), base, elf)
        rc, out, err = sh(['bash', '-c', cmd], timeout=60)
        return rc, out
    rc, out, err = sh(['timeout', '30', RUN] + env + list(extra) + [elf], timeout=60)
    return rc, out


def parse_ct(out):
    """Parse coretest stdout: status line, FINAL line, COV lines."""
    res = {'status': None, 'final': None, 'cov': {}, 'insns': 0, 'units': 0, 'end': None, 'unsure': 0, 'pairs': 0}
    for ln in out.decode('latin1').splitlines():
        if ln.startswith('CMP '):
            res['status'] = ln
            m = re.search(r'units=(\d+) insns=(\d+)', ln)
            if m:
                res['units'], res['insns'] = int(m.group(1)), int(m.group(2))
            m = re.search(r'pairs=(\d+)', ln)
            if m:
                res['pairs'] = int(m.group(1))
            m = re.search(r'end=(\w+)', ln)
            if m:
                res['end'] = m.group(1)
            m = re.search(r'unsure=([0-9a-f]+)', ln)
            if m:
                res['unsure'] = int(m.group(1), 16)
            m = re.search(r'riepc=([0-9a-f]+)', ln)
            if m:
                res['riepc'] = int(m.group(1), 16)
        elif ln.startswith('FINAL'):
            res['final'] = ln
        elif ln.startswith('COV '):
            _, n, c = ln.split()
            res['cov'][n] = res['cov'].get(n, 0) + int(c)
    return res


def run_prog(spec):
    """Generate, build and compare one program.  Returns a result dict."""
    work, idx, seed, kind, nsnip = spec
    base = os.path.join(work, '%s%05d' % (kind, idx))
    res = {'name': os.path.basename(base), 'kind': kind, 'ok': True, 'why': [], 'insns': 0, 'units': 0,
           'cov': {}, 'early': False, 'unsure': 0, 'dropped': 0, 'modes': 0}
    try:
        g = Gen(seed, kind)
        lines = g.program(nsnip)
        march = 'm32r' if kind in 'bef' else 'm32r2'
        res['dropped'] = assemble(base, lines, march)
        elf = base + '.elf'
        oper = kind in 'odef'
        opts = ['--operating'] if oper else []
        modes = []                       # coretest option sets to compare against the GNU trace
        if kind in 'ubdexy':
            modes = [[], ['--compat']]
        elif kind in 'pof':
            modes = [['--compat']]
        finals = []
        outs = {}
        if kind != 's':
            rc, gout = gnu_run(base, elf, oper, True)
            outs['gnu-traced'] = gout
            for mi, m in enumerate(modes):
                rc, out, err = sh([CORETEST, 'cmp', '--max', '400000'] + opts + m + ['--final', '--cov', '-', '--out', base + '.mout%d' % mi,
                                                                 elf, base + '.trace'])
                ct = parse_ct(out)
                res['modes'] += 1
                if rc != 0 or not ct['status'] or 'CMP OK' not in ct['status']:
                    res['ok'] = False
                    res['why'].append('cmp%s: %s' % (''.join(m), (ct['status'] or err.decode('latin1')[:200])))
                    with open(base + '.cmp%d.err' % mi, 'wb') as f:
                        f.write(out + err)
                else:
                    if mi == 0:
                        res['insns'], res['units'], res['cov'] = ct['insns'], ct['units'], ct['cov']
                        res['pairs'] = ct['pairs']
                        res['early'] = ct['end'] not in ('exit', 'marker')
                        res['unsure'] = ct['unsure']
                    finals.append(('cmp' + ''.join(m), ct['final'], m))
                    if not oper:
                        outs['mine-cmp' + ''.join(m)] = open(base + '.mout%d' % mi, 'rb').read()
        else:
            modes = [[]]
        # bulk execution (the fast path) must end in the same state as single-stepping
        for m in modes:
            for chunk in ('1000000', '1', '7'):
                stop = ['--stop-pc', '0x%x' % STOP] if oper else []
                rc, out, err = sh([CORETEST, 'run', '--max', '400000'] + opts + m + stop + ['--final', '--chunk', chunk, '--out', base + '.rout', elf])
                ct = parse_ct(out)
                finals.append(('run%s/chunk%s' % (''.join(m), chunk), ct['final'], m))
                if not oper:
                    outs['mine-run%s/%s' % (''.join(m), chunk)] = open(base + '.rout', 'rb').read()
        if not oper:
            rc, gout2 = gnu_run(base, elf, False, False)
            outs['gnu-untraced'] = gout2
            if kind == 's':
                # count instructions with our own core
                rc, out, err = sh([CORETEST, 'bench', elf])
                m = re.search(rb'insns=(\d+)', out)
                res['insns'] = int(m.group(1)) if m else 0
        if not res['early']:
            for m in modes:
                fs = [(n, f) for n, f, mm in finals if mm == m]
                if len(set(f for n, f in fs)) != 1 or fs[0][1] is None:
                    res['ok'] = False
                    res['why'].append('final state differs between single-step and bulk execution (%s): %s' % (
                        ''.join(m), ' | '.join('%s=%s' % (n, f) for n, f in fs)[:3000]))
            if not oper:
                ref = outs['gnu-untraced']
                if len(ref) != DATA_SIZE + DUMP_SIZE:
                    res['ok'] = False
                    res['why'].append('GNU sim output has %d bytes' % len(ref))
                for n, o in outs.items():
                    if o != ref:
                        res['ok'] = False
                        diff = [i for i in range(min(len(o), len(ref))) if o[i] != ref[i]][:6]
                        res['why'].append('output of %s differs from gnu-untraced (len %d vs %d, first diffs at %s)' % (
                            n, len(o), len(ref), diff))
    except Exception as ex:                     # noqa
        res['ok'] = False
        res['why'].append('harness error: %r' % (ex,))
    if res['ok']:
        for ext in ('.S', '.o', '.elf', '.trace', '.mout0', '.mout1', '.rout'):
            try:
                os.remove(base + ext)
            except OSError:
                pass
    return res


def summarize(results, title, out_json):
    tot = {'programs': 0, 'ok': 0, 'mismatch': 0, 'insns': 0, 'early': 0, 'cmp_runs': 0, 'pairs': 0, 'illegal_pair_programs': 0}
    cov = {}
    bykind = {}
    bad = []
    for r in results:
        k = bykind.setdefault(r['kind'], {'programs': 0, 'mismatch': 0, 'insns': 0, 'early': 0})
        k['programs'] += 1
        tot['programs'] += 1
        tot['cmp_runs'] += r.get('modes', 0)
        k['insns'] += r['insns']
        tot['insns'] += r['insns']
        tot['pairs'] += r.get('pairs', 0)
        if r.get('unsure', 0) & 1:
            tot['illegal_pair_programs'] += 1
        if r['early']:
            k['early'] += 1
            tot['early'] += 1
        if r['ok']:
            tot['ok'] += 1
        else:
            tot['mismatch'] += 1
            k['mismatch'] += 1
            bad.append(r)
        for n, c in r['cov'].items():
            cov[n] = cov.get(n, 0) + c
    print('== %s ==' % title)
    print('programs=%d  instructions compared=%d  mismatching programs=%d  (ended early by a fault: %d)' % (
        tot['programs'], tot['insns'], tot['mismatch'], tot['early']))
    print('true parallel pairs executed (not counting "|| nop"): %d; programs that executed at least one pair '
          'the assembler would reject: %d' % (tot['pairs'], tot['illegal_pair_programs']))
    for kname in sorted(bykind):
        k = bykind[kname]
        print('  kind %s: programs=%d instructions=%d mismatches=%d early=%d' % (kname, k['programs'], k['insns'], k['mismatch'], k['early']))
    for r in bad[:40]:
        print('  MISMATCH %s: %s' % (r['name'], ' ; '.join(r['why'])[:600]))
    if cov:
        print('  per-instruction counts (compared against the GNU trace):')
        items = sorted(cov.items())
        for i in range(0, len(items), 6):
            print('    ' + '  '.join('%s=%d' % it for it in items[i:i + 6]))
    with open(out_json, 'w') as f:
        json.dump({'total': tot, 'bykind': bykind, 'coverage': cov, 'bad': bad}, f, indent=1)
    return tot


def cmd_corpus1(a):
    work = os.path.join(a.work, 'c1')
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    open(os.path.join(work, 'test.ld'), 'w').write(LDSCRIPT)
    rng = random.Random(a.seed)
    mix = [('u', 0.30), ('b', 0.15), ('s', 0.05), ('p', 0.04), ('o', 0.13), ('d', 0.09), ('e', 0.08), ('f', 0.08), ('x', 0.08)]
    if a.kinds:
        mix = [(k, w) for k, w in mix + [('y', 0.1)] if k in a.kinds]
        s = sum(w for k, w in mix)
        mix = [(k, w / s) for k, w in mix]
    specs = []
    idx = 0
    for kind, frac in mix:
        for _ in range(max(1, int(a.n * frac))):
            specs.append((work, idx, rng.getrandbits(48), kind, rng.randrange(60, 400)))
            idx += 1
    with Pool(a.jobs) as pool:
        results = pool.map(run_prog, specs, chunksize=4)
    tot = summarize(results, 'corpus 1: generated programs', os.path.join(a.results, 'corpus1.json'))
    return 0 if tot['mismatch'] == 0 else 1


# ---------------------------------------------------------------------------
# decoder fuzz: every 16-bit pattern and a grid of 32-bit patterns, one per run
# ---------------------------------------------------------------------------
FUZZ_PAD = 160
FUZZ_MARK = 0x5a5aa5a5


def fuzz_template(work):
    L = ['\t.text', '\t.global _start', '_start:']
    for n in range(16):
        L.append('\tld24 r%d,#%d' % (n, DATA + 64 * n))
    L += ['\tmvtc r1,bpc', '\tmvtc r1,bbpc', '\tmvtachi r1,a0', '\tmvtaclo r2,a0', '\tmvtachi r3,a1', '\tmvtaclo r4,a1',
          '\tld24 r1,#%d' % (DATA + 64), '\tbra.l fz', '\t.fillinsn']
    L += ['\t.long 0xd0d0d0d0'] * FUZZ_PAD
    L += ['fz:', '\t.long 0x%08x' % FUZZ_MARK]
    L += ['\t.long 0xd0d0d0d0'] * FUZZ_PAD
    L += ['\t.section .stop,"ax"', '\t.long 0xd0d0d0d0', '\t.data']
    L += ['\t.long 0xd0d0d0d0'] * 512
    base = os.path.join(work, 'tmpl')
    assemble(base, L, 'm32r2')
    blob = open(base + '.elf', 'rb').read()
    off = blob.index(struct.pack('>I', FUZZ_MARK))
    assert blob.count(struct.pack('>I', FUZZ_MARK)) == 1
    rc, out, err = sh([NM, base + '.elf'])
    fz = [int(l.split()[0], 16) for l in out.decode().splitlines() if l.split()[-1] == 'fz'][0]
    return blob, off, fz


def fuzz_one(spec):
    work, tag, word, blob, off = spec
    base = os.path.join(work, '%s_%08x' % (tag, word))
    elf = base + '.elf'
    with open(elf, 'wb') as f:
        f.write(blob[:off] + struct.pack('>I', word) + blob[off + 4:])
    res = {'word': word, 'ok': True, 'why': '', 'valid': None}
    cmd = "ulimit -f 100000; exec timeout 20 %s --trace-insn --trace-register --trace-file %s.trace %s" % (RUN, base, elf)
    rc, out, err = sh(['bash', '-c', cmd], timeout=40)
    rc2, out2, err2 = sh([CORETEST, 'cmp', '--final', elf, base + '.trace'])
    ct = parse_ct(out2)
    if rc2 != 0 or not ct['status'] or 'CMP OK' not in ct['status']:
        res['ok'] = False
        res['why'] = (ct['status'] or '') + ' | gnu: ' + err.decode('latin1').strip()[:120]
        with open(base + '.err', 'wb') as f:
            f.write(out2 + err2)
    else:
        res['end'] = ct['end']
        res['riepc'] = ct.get('riepc', 0)
        for ext in ('.elf', '.trace'):
            os.remove(base + ext)
    return res


def cmd_fuzz(a):
    work = os.path.join(a.work, 'fuzz')
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    open(os.path.join(work, 'test.ld'), 'w').write(LDSCRIPT)
    blob, off, fz = fuzz_template(work)
    rng = random.Random(12345)
    specs = []
    step = 7 if a.quick else 1
    # every 16-bit pattern in the left slot, followed by a sequential nop
    def skip16(i):
        if (i & 0xfff0) == 0x10f0:
            return True                 # trap: system call in the user environment
        if (i & 0xf0ff) == 0x7000 and (i >> 8) & 15 in (8, 9, 12, 13, 14, 15):
            return True                 # branch to itself: endless loop
        return False

    for i in range(0, 0x8000, step):
        if skip16(i):
            continue
        specs.append((work, 'L', (i << 16) | 0x7000, blob, off))
    # every 16-bit pattern in the right slot after a sequential nop
    for i in range(0, 0x8000, step * 4):
        if skip16(i):
            continue
        specs.append((work, 'R', (0x7000 << 16) | i, blob, off))
    # 32-bit grid: opcode byte x op2 x r1 x r2, with the immediates that matter
    n32 = 0
    for op1 in range(8, 16):
        for r1 in range(16):
            if op1 == 15:
                for d in (3, 0xfffffd, 40, 0xffffd8, 1, 2):
                    specs.append((work, 'W', (0xf0 | r1) << 24 | d, blob, off))
                continue
            for op2 in range(16):
                for r2 in range(0, 16, step):
                    if op1 == 11:
                        imms = [1, 0xfffd]
                    else:
                        imms = [0, rng.choice([0x10, 0x18, 0x200, 0x300]), rng.choice([4, 8, 0xfffc, 0x20, rng.getrandbits(16)])]
                    for imm in imms:
                        specs.append((work, 'W', (0x80 | (op1 & 7) << 4 | r1) << 24 | (op2 << 4 | r2) << 16 | imm, blob, off))
                        n32 += 1
    with Pool(a.jobs) as pool:
        results = pool.map(fuzz_one, specs, chunksize=64)
    bad = [r for r in results if not r['ok']]
    ends = {}
    for r in results:
        if r['ok']:
            w = r['word']
            if w & 0x80000000:
                inv = r['end'] == 'rie' and r['riepc'] == fz
            elif (w >> 16) == 0x7000:
                inv = r['end'] == 'rie' and r['riepc'] == fz + 2
            else:
                inv = r['end'] == 'rie' and r['riepc'] == fz
            key = 'invalid' if inv else 'valid'
            ends[key] = ends.get(key, 0) + 1
    print('== decoder fuzz (one pattern per simulator run) ==')
    print('patterns=%d  mismatches=%d  (agreed valid: %d, agreed invalid: %d)' % (
        len(results), len(bad), ends.get('valid', 0), ends.get('invalid', 0)))
    for r in bad[:40]:
        print('  MISMATCH %08x: %s' % (r['word'], r['why'][:300]))
    json.dump({'patterns': len(results), 'mismatch': len(bad), 'ends': ends,
               'bad': [{'word': '%08x' % r['word'], 'why': r['why']} for r in bad]},
              open(os.path.join(a.results, 'fuzz.json'), 'w'), indent=1)
    return 0 if not bad else 1


# ---------------------------------------------------------------------------
# corpus 2: real firmware functions
# ---------------------------------------------------------------------------
FW_RAM = '0x20000000,0x800000'
FW_ENTRY = 0x20780000


def c2_batch(spec):
    work, binfile = spec
    base = binfile[:-4]
    elf = base + '.elf'
    res = {'name': os.path.basename(base), 'ok': True, 'why': [], 'insns': 0, 'cov': {}}
    try:
        rc, out, err = sh([OBJCOPY, '-I', 'binary', '-O', 'elf32-m32r', '-B', 'm32r',
                           '--change-section-address', '.data=0x20000000', '--set-start', '0x%x' % FW_ENTRY,
                           '--set-section-flags', '.data=alloc,load,code,contents', binfile, elf])
        if rc != 0:
            raise RuntimeError('objcopy: ' + err.decode('latin1')[:300])
        outs = {}
        for arch in ('m32r', 'm32r2'):
            extra = ['--memory-region', FW_RAM, '--architecture', arch]
            tb = base + '.' + arch
            cmd = "ulimit -f 4000000; exec timeout 300 %s %s --trace-insn --trace-register --trace-file %s.trace %s" % (
                RUN, ' '.join(extra), tb, elf)
            rc, gout, err = sh(['bash', '-c', cmd], timeout=400)
            outs['gnu-traced-' + arch] = gout
            rc, out, err = sh([CORETEST, 'cmp', '--ram', FW_RAM, '--final', '--cov', '-', '--out', tb + '.mout', elf, tb + '.trace'], timeout=400)
            ct = parse_ct(out)
            if rc != 0 or not ct['status'] or 'CMP OK' not in ct['status'] or ct['end'] != 'exit':
                res['ok'] = False
                res['why'].append('cmp vs %s: %s' % (arch, ct['status'] or err.decode('latin1')[:200]))
                open(tb + '.err', 'wb').write(out + err)
            else:
                res['insns_' + arch] = ct['insns']
                if arch == 'm32r2':
                    res['insns'] = ct['insns']
                    res['cov'] = ct['cov']
                    res['final'] = ct['final']
                outs['mine-cmp-' + arch] = open(tb + '.mout', 'rb').read()
                os.remove(tb + '.trace')
            rc, gout2, err = sh(['timeout', '300', RUN] + extra + [elf], timeout=400)
            outs['gnu-untraced-' + arch] = gout2
        finals = [res.get('final')]
        for chunk in ('1000000', '13'):
            rc, out, err = sh([CORETEST, 'run', '--ram', FW_RAM, '--final', '--chunk', chunk, '--out', base + '.rout', elf], timeout=400)
            finals.append(parse_ct(out)['final'])
            outs['mine-run-' + chunk] = open(base + '.rout', 'rb').read()
        if len(set(finals)) != 1:
            res['ok'] = False
            res['why'].append('final state differs between single-step and bulk execution')
        ref = outs['gnu-untraced-m32r2']
        if len(ref) != 0x20000:
            res['ok'] = False
            res['why'].append('GNU output has %d bytes' % len(ref))
        for n, o in outs.items():
            if o != ref:
                res['ok'] = False
                res['why'].append('scratch memory after the run differs: %s vs gnu-untraced-m32r2' % n)
        if res['ok']:
            for f in (elf, base + '.rout', base + '.m32r.mout', base + '.m32r2.mout'):
                try:
                    os.remove(f)
                except OSError:
                    pass
    except Exception as ex:                     # noqa
        res['ok'] = False
        res['why'].append('harness error: %r' % (ex,))
    return res


def cmd_corpus2(a):
    work = os.path.join(a.work, 'c2')
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    # function entry points from the Ghidra export ("// ===== FUN_xxxxxxxx @ xxxxxxxx")
    addrs = set()
    with open(a.funcs, 'r', errors='replace') as f:
        for line in f:
            if line.startswith('// ===== '):
                m = re.search(r'@ ([0-9a-fA-F]{8})', line)
                if m:
                    addrs.add(int(m.group(1), 16))
    fl = os.path.join(work, 'funcs.txt')
    with open(fl, 'w') as f:
        f.write('\n'.join('%08x' % x for x in sorted(addrs)) + '\n')
    rc, out, err = sh([CORETEST, 'fwscan', '--cases', str(a.cases), '--per-batch', '300', '--budget', '3000',
                       a.image, fl, os.path.join(work, 'b')], timeout=3000)
    sys.stdout.write(out.decode('latin1'))
    if rc != 0:
        print('fwscan failed: ' + err.decode('latin1')[:500])
        return 1
    info = open(os.path.join(work, 'b.info')).read()
    shutil.copy(os.path.join(work, 'b.info'), os.path.join(a.results, 'corpus2_cases.txt'))
    bins = sorted(os.path.join(work, f) for f in os.listdir(work) if f.endswith('.bin'))
    with Pool(max(1, min(a.jobs, 8))) as pool:
        results = pool.map(c2_batch, [(work, b) for b in bins], chunksize=1)
    for b in bins:
        if os.path.exists(b) and all(r['ok'] for r in results if r['name'] == os.path.basename(b)[:-4]):
            os.remove(b)
    bad = [r for r in results if not r['ok']]
    m = re.search(r'total batches=(\d+) cases=(\d+) tried=(\d+) functions=(\d+) leaf_functions=(\d+) insns=(\d+)', info)
    cov = {}
    for r in results:
        for n, c in r['cov'].items():
            cov[n] = cov.get(n, 0) + c
    ins2 = sum(r.get('insns_m32r2', 0) for r in results)
    ins1 = sum(r.get('insns_m32r', 0) for r in results)
    print('== corpus 2: real firmware functions ==')
    print('function entries in the Ghidra export: %d' % len(addrs))
    if m:
        print('functions with at least one accepted call: %s (of these %s never call another function)' % (m.group(4), m.group(5)))
        print('calls (cases) compared: %s, in %s batches' % (m.group(2), m.group(1)))
    print('instructions compared one by one: %d against the M32R2 engine, %d against the base M32R engine' % (ins2, ins1))
    print('mismatching batches: %d of %d' % (len(bad), len(results)))
    for r in bad[:20]:
        print('  MISMATCH %s: %s' % (r['name'], ' ; '.join(r['why'])[:500]))
    items = sorted(cov.items())
    print('  per-instruction counts:')
    for i in range(0, len(items), 6):
        print('    ' + '  '.join('%s=%d' % it for it in items[i:i + 6]))
    json.dump({'functions': m.group(4) if m else None, 'leaf': m.group(5) if m else None, 'cases': m.group(2) if m else None,
               'insns_m32r2': ins2, 'insns_m32r': ins1, 'mismatch': len(bad), 'batches': len(results), 'coverage': cov,
               'bad': bad}, open(os.path.join(a.results, 'corpus2.json'), 'w'), indent=1)
    return 0 if not bad else 1


# ---------------------------------------------------------------------------
BENCH_C = r"""
/* speed benchmark: CRC-32, insertion sort, integer mixing, division */
static unsigned int tab[256];
static unsigned char buf[4096];
static int arr[512];
extern void finish(unsigned int);
void bench_main(void)
{
    unsigned int i, j, c, x = 12345, sum = 0, rep;
    for (i = 0; i < 256; i++) {
        c = i;
        for (j = 0; j < 8; j++) c = (c & 1) ? (c >> 1) ^ 0xedb88320u : c >> 1;
        tab[i] = c;
    }
    for (rep = 0; rep < REPS; rep++) {
        for (i = 0; i < sizeof(buf); i++) { x = x * 1103515245u + 12345u; buf[i] = (unsigned char)(x >> 16); }
        c = 0xffffffffu;
        for (i = 0; i < sizeof(buf); i++) c = tab[(c ^ buf[i]) & 0xff] ^ (c >> 8);
        sum += c;
        for (i = 0; i < 512; i++) { x = x * 1103515245u + 12345u; arr[i] = (int)(x >> 8) % 1000; }
        for (i = 1; i < 512; i++) {
            int v = arr[i]; int k = (int)i - 1;
            while (k >= 0 && arr[k] > v) { arr[k + 1] = arr[k]; k--; }
            arr[k + 1] = v;
        }
        sum += (unsigned int)arr[100] + (unsigned int)arr[400] / (rep + 1);
    }
    finish(sum);
}
"""
BENCH_S = """
	.text
	.global _start
	.global finish
_start:
	ld24 sp,#0x1f0000
	bl bench_main
finish:
	mv r1,r0		; exit code = low 8 bits of the checksum
	ldi r0,#1
	trap #0 || nop
"""


def cmd_bench(a):
    work = os.path.join(a.work, 'bench')
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    open(os.path.join(work, 'bench.c'), 'w').write(BENCH_C)
    open(os.path.join(work, 'start.S'), 'w').write(BENCH_S)
    open(os.path.join(work, 'test.ld'), 'w').write(LDSCRIPT.replace('*(.text)', '*(.text*)').replace('*(.data)', '*(.data*) *(.rodata*) *(.bss*) *(COMMON) *(.sdata*) *(.sbss*)'))
    elf = os.path.join(work, 'bench.elf')
    rc, out, err = sh([GCC, '-O2', '-DREPS=%d' % a.reps, '-nostdlib', '-nostartfiles', '-T', os.path.join(work, 'test.ld'), '-o', elf,
                       os.path.join(work, 'start.S'), os.path.join(work, 'bench.c'), '-lgcc'])
    if rc != 0:
        print('bench build failed: ' + err.decode('latin1')[:800])
        return 1
    print('== speed ==')
    best = 0.0
    for i in range(3):
        rc, out, err = sh([CORETEST, 'bench', '--max', '100000000000', elf], timeout=600)
        line = out.decode().strip()
        print('  ' + line)
        m = re.search(r'mips=([0-9.]+)', line)
        if m:
            best = max(best, float(m.group(1)))
    # same program in the GNU simulator, for reference and to check the result
    import time
    t0 = time.time()
    rc, out, err = sh(['timeout', '600', RUN, elf], timeout=700)
    t1 = time.time()
    m = re.search(r'insns=(\d+)', line)
    n = int(m.group(1)) if m else 0
    print('  GNU simulator: %.2f s for the same program (%.1f million instructions/s)' % (t1 - t0, n / (t1 - t0) / 1e6 if n else 0))
    m = re.search(r'exitcode=(\d+)', line)
    mine = int(m.group(1)) if m else -1
    print('  program result (checksum & 0xff as exit code): GNU %d, m32r_core %d -> %s' % (rc, mine, 'same' if rc == mine else 'DIFFERENT'))
    if rc != mine:
        return 1
    print('  best of 3: %.1f million instructions per second' % best)
    json.dump({'mips': best, 'insns': n, 'gnu_seconds': t1 - t0}, open(os.path.join(a.results, 'bench.json'), 'w'))
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('cmd', choices=['corpus1', 'fuzz', 'corpus2', 'bench'])
    ap.add_argument('--n', type=int, default=4000)
    ap.add_argument('--seed', type=int, default=20261218)
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--work', default=os.path.expanduser('~/fullsim_tmp/work'))
    ap.add_argument('--results', default=os.path.join(HERE, 'results'))
    ap.add_argument('--kinds', default='')
    ap.add_argument('--quick', action='store_true')
    ap.add_argument('--image', default='')
    ap.add_argument('--funcs', default='')
    ap.add_argument('--cases', type=int, default=3)
    ap.add_argument('--reps', type=int, default=400)
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    os.makedirs(a.results, exist_ok=True)
    return {'corpus1': cmd_corpus1, 'fuzz': cmd_fuzz, 'corpus2': cmd_corpus2, 'bench': cmd_bench}[a.cmd](a)


if __name__ == '__main__':
    sys.exit(main())
