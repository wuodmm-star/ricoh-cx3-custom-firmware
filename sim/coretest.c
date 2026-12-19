/*
 * coretest.c - stand-alone test runner for m32r_core.
 *
 *   coretest cmp    [opts] prog.elf gnu_trace.txt   run the program one instruction at a
 *                                                   time and compare every instruction with
 *                                                   a "m32r-elf-run --trace-insn
 *                                                   --trace-register" trace
 *   coretest run    [opts] prog.elf                 run with GNU-sim style system calls
 *                                                   (trap 0: write / exit); exit code and
 *                                                   written bytes are comparable with
 *                                                   m32r-elf-run
 *   coretest fwscan [opts] image.bin funcs.txt out  second test corpus: call real firmware
 *                                                   functions with random arguments, keep
 *                                                   the calls that return cleanly, write
 *                                                   them as 8 MB memory images (out.NNN.bin)
 *   coretest bench  [opts] prog.elf                 speed measurement
 *   coretest selftest                               features the GNU sim does not have
 *                                                   (EI, RIE, watch, MMIO, stop, AE switch)
 *   coretest loadtest FILE                          load an update file, print CRCs
 *
 * options: --ram BASE,SIZE (repeatable; default 0,0x2000000)
 *          --compat      reproduce the known GNU-simulator deviations (see README)
 *          --operating   GNU "--environment operating": traps are real traps
 *          --no-ae       switch the address exception off
 *          --max N       instruction limit       --chunk N   m32r_run() slice (run mode)
 *          --cov FILE|-  per-instruction counts  --out FILE  bytes written by write()
 *          --final       print the final CPU state and a hash of all RAM
 *          --stop-pc A   run mode: stop after the instruction fetched at A
 *   fwscan: --base ADDR (image load address, default 0x2004b000) --cases N
 *           --per-batch N --batches N --budget N (instructions per call) --seed N
 *
 * Everything this program checks is described in README.md.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "m32r_core.h"
#include "loadimg.h"

static m32r_cpu cpu;
static int opt_compat, opt_operating, opt_noae, opt_quiet, opt_final;
static uint64_t opt_max = 200000000ull, opt_chunk = 1000000;
static uint32_t opt_stop_pc = 0xffffffffu;
static const char *opt_cov, *opt_out;
static struct { uint32_t base, size; } ramdef[M32R_MAX_RAM];
static int nramdef;

static void die(const char *msg, const char *arg)
{
    fprintf(stderr, "coretest: %s%s%s\n", msg, arg ? ": " : "", arg ? arg : "");
    exit(2);
}

/* ------------------------------------------------------------------------ */
/* instruction names (used for the coverage table and to cross-check the     */
/* decoder against the mnemonic printed by the GNU simulator)                */
/* ------------------------------------------------------------------------ */
static const char *name16(uint32_t insn)
{
    static const char *const alu[16] = { "subv", "subx", "sub", "neg", "cmp", "cmpu", "cmpeq", NULL,
                                         "addv", "addx", "add", "not", "and", "xor", "or", NULL };
    static const char *const mac[8] = { "mulhi", "mullo", "mulwhi", "mulwlo", "machi", "maclo", "macwhi", "macwlo" };
    static const char *const mac1[8] = { "mulhi/a1", "mullo/a1", "mulwhi/a1", "mulwlo/a1", "machi/a1", "maclo/a1", "macwhi/a1", "macwlo/a1" };
    unsigned r1 = (insn >> 8) & 15, k = ((insn >> 8) & 0xf0) | ((insn >> 4) & 15);

    insn &= 0x7fff;
    if (k < 0x10) {
        if (k == 0x07) return r1 == 0 ? "cmpz" : r1 == 3 ? "pcmpbz" : "?";
        if (k == 0x0f) return (r1 & 8) ? "?" : "btst";
        return alu[k];
    }
    switch (k) {
    case 0x10: return "srl";  case 0x12: return "sra";  case 0x14: return "sll";
    case 0x16: return "mul";  case 0x18: return "mv";   case 0x19: return "mvfc";
    case 0x1a: return "mvtc";
    case 0x1c: return r1 == 12 ? "jc" : r1 == 13 ? "jnc" : r1 == 14 ? "jl" : r1 == 15 ? "jmp" : "?";
    case 0x1d: return insn == 0x10d6 ? "rte" : "?";
    case 0x1f: return r1 == 0 ? "trap" : "?";
    case 0x20: return "stb";  case 0x21: return "stb/@r+";
    case 0x22: return "sth";  case 0x23: return "sth/@r+";
    case 0x24: return "st";   case 0x25: return "unlock";
    case 0x26: return "st/@+r"; case 0x27: return "st/@-r";
    case 0x28: return "ldb";  case 0x29: return "ldub"; case 0x2a: return "ldh";
    case 0x2b: return "lduh"; case 0x2c: return "ld";   case 0x2d: return "lock";
    case 0x2e: return "ld/@r+";
    case 0x50: case 0x51: return "srli";
    case 0x52: case 0x53: return "srai";
    case 0x54: case 0x55: return "slli";
    case 0x57: return (insn & 3) == 0 ? "mvtachi" : (insn & 3) == 1 ? "mvtaclo" : "?";
    case 0x58: return (insn & 0x0302) ? "?" : "rach";
    case 0x59: return (insn & 0x0302) ? "?" : "rac";
    case 0x5a: return "mulwu1"; case 0x5b: return "macwu1";
    case 0x5c: return "maclh1"; case 0x5d: return "msblo";
    case 0x5e: return insn == 0x50e4 ? "sadd" : "?";
    case 0x5f: return (insn & 3) == 0 ? "mvfachi" : (insn & 3) == 1 ? "mvfaclo" : (insn & 3) == 2 ? "mvfacmi" : "?";
    default: break;
    }
    if (k >= 0x30 && k <= 0x3f) return (insn & 0x80) ? mac1[(insn >> 4) & 7] : mac[(insn >> 4) & 7];
    if (k >= 0x40 && k <= 0x4f) return "addi";
    if (k >= 0x60 && k <= 0x6f) return "ldi8";
    if (k >= 0x70 && k <= 0x7f) {
        switch (r1) {
        case 0:  return insn == 0x7000 ? "nop" : "?";
        case 1:  return "setpsw";
        case 2:  return "clrpsw";
        case 4:  return insn == 0x7401 ? "sc" : "?";
        case 5:  return insn == 0x7501 ? "snc" : "?";
        case 8:  return "bcl.s";  case 9:  return "bncl.s";
        case 12: return "bc.s";   case 13: return "bnc.s";
        case 14: return "bl.s";   case 15: return "bra.s";
        default: return "?";
        }
    }
    return "?";
}

static const char *name32(uint32_t insn)
{
    unsigned r1 = (insn >> 24) & 15, r2 = (insn >> 16) & 15, imm = insn & 0xffff;
    unsigned k = ((insn >> 24) & 0xf0) | ((insn >> 20) & 15);
    static const char *const dv[4][3] = { { "div", "divh", "divb" }, { "divu", "divuh", "divub" },
                                          { "rem", "remh", "remb" }, { "remu", "remuh", "remub" } };
    switch (k) {
    case 0x84: return r1 ? "?" : "cmpi";
    case 0x85: return r1 ? "?" : "cmpui";
    case 0x86: return imm == 0 ? "sat" : imm == 0x200 ? "sath" : imm == 0x300 ? "satb" : "?";
    case 0x88: return "addv3"; case 0x8a: return "add3"; case 0x8c: return "and3";
    case 0x8d: return "xor3";  case 0x8e: return "or3";
    case 0x90: case 0x91: case 0x92: case 0x93:
        return imm == 0 ? dv[k & 3][0] : imm == 0x10 ? dv[k & 3][1] : imm == 0x18 ? dv[k & 3][2] : "?";
    case 0x98: return "srl3"; case 0x9a: return "sra3"; case 0x9c: return "sll3";
    case 0x9f: return r2 ? "?" : "ldi16";
    case 0xa0: return "stb/d"; case 0xa2: return "sth/d"; case 0xa4: return "st/d";
    case 0xa6: return (r1 & 8) ? "?" : "bset";
    case 0xa7: return (r1 & 8) ? "?" : "bclr";
    case 0xa8: return "ldb/d"; case 0xa9: return "ldub/d"; case 0xaa: return "ldh/d";
    case 0xab: return "lduh/d"; case 0xac: return "ld/d";
    case 0xb0: return "beq"; case 0xb1: return "bne";
    case 0xb8: return r1 ? "?" : "beqz"; case 0xb9: return r1 ? "?" : "bnez";
    case 0xba: return r1 ? "?" : "bltz"; case 0xbb: return r1 ? "?" : "bgez";
    case 0xbc: return r1 ? "?" : "blez"; case 0xbd: return r1 ? "?" : "bgtz";
    case 0xdc: return r2 ? "?" : "seth";
    default: break;
    }
    if (k >= 0xe0 && k <= 0xef) return "ld24";
    if (k >= 0xf0) {
        switch (r1) {
        case 8:  return "bcl.l";  case 9:  return "bncl.l";
        case 12: return "bc.l";   case 13: return "bnc.l";
        case 14: return "bl.l";   case 15: return "bra.l";
        default: return "?";
        }
    }
    return "?";
}

static const char *insn_name(uint32_t insn)
{
    return (insn & 0x80000000u) ? name32(insn) : name16(insn & 0x7fff);
}

/* coverage: name -> count */
#define MAXCOV 256
static struct { const char *name; uint64_t n; } cov[MAXCOV];
static int ncov;

static void cov_add(const char *name, uint64_t n)
{
    int i;
    for (i = 0; i < ncov; i++)
        if (cov[i].name == name || !strcmp(cov[i].name, name)) { cov[i].n += n; return; }
    if (ncov < MAXCOV) { cov[ncov].name = name; cov[ncov].n = n; ncov++; }
}

static void cov_write(void)
{
    FILE *f;
    int i;
    if (!opt_cov) return;
    f = strcmp(opt_cov, "-") ? fopen(opt_cov, "a") : stdout;
    if (!f) return;
    for (i = 0; i < ncov; i++)
        fprintf(f, "COV %s %llu\n", cov[i].name, (unsigned long long)cov[i].n);
    if (f != stdout) fclose(f);
}

/* ------------------------------------------------------------------------ */
/* setup, ELF loading                                                        */
/* ------------------------------------------------------------------------ */
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint32_t be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f) die("cannot open", path);
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = (uint8_t *)malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) die("cannot read", path);
    fclose(f);
    *len = (size_t)n;
    return buf;
}

static void setup_cpu(void)
{
    int i;
    if (m32r_init(&cpu) != 0) die("out of memory", NULL);
    if (nramdef == 0) { ramdef[0].base = 0; ramdef[0].size = 0x2000000; nramdef = 1; }
    for (i = 0; i < nramdef; i++) {
        uint8_t *m = (uint8_t *)calloc(ramdef[i].size, 1);
        if (!m || m32r_add_ram(&cpu, ramdef[i].base, ramdef[i].size, m) != 0)
            die("cannot add RAM", NULL);
    }
    cpu.gnu_compat = opt_compat;
    cpu.ae_enable = !opt_noae;
}

/* Load every allocated PROGBITS section at its address; returns the entry. */
static uint32_t load_elf(const char *path)
{
    size_t len;
    uint8_t *f = read_file(path, &len);
    uint32_t shoff, shentsize, shnum, i, entry;

    if (len < 52 || memcmp(f, "\177ELF", 4) != 0 || f[4] != 1 || f[5] != 2)
        die("not a 32-bit big-endian ELF", path);
    entry = be32(f + 24);
    shoff = be32(f + 32);
    shentsize = be16(f + 46);
    shnum = be16(f + 48);
    for (i = 0; i < shnum; i++) {
        const uint8_t *s = f + shoff + i * shentsize;
        uint32_t type = be32(s + 4), flags = be32(s + 8), addr = be32(s + 12);
        uint32_t off = be32(s + 16), size = be32(s + 20);
        uint8_t *dst;
        if (type != 1 || !(flags & 2) || size == 0)
            continue;
        dst = m32r_host_ptr(&cpu, addr, size);
        if (!dst) die("ELF section outside RAM", path);
        memcpy(dst, f + off, size);
    }
    free(f);
    return entry;
}

static void init_like_gnu(uint32_t entry)
{
    /* m32r-elf-run start state: everything 0, PC = entry; in the (default)
       user environment SPI = SPU = 0x1f00000.                               */
    cpu.pc = entry;
    cpu.psw = 0;
    if (!opt_operating) {
        cpu.r[15] = 0x1f00000;
        cpu.spu = 0x1f00000;
    }
}

/* ------------------------------------------------------------------------ */
/* GNU-sim style system calls (user environment, trap 0)                     */
/* ------------------------------------------------------------------------ */
static int prog_exited, prog_exit_code, prog_marker;
static FILE *sys_out;

static int trap_hook(m32r_cpu *c, int n)
{
    uint32_t func = c->r[0];
    uint32_t old;

    if (opt_operating)
        return 0;                       /* real EIT processing */
    if (n != 0) {
        fprintf(stderr, "coretest: unexpected trap %d at 0x%x in user environment\n", n, c->ipc);
        prog_exited = 1; prog_exit_code = 99;
        m32r_request_stop(c);
        return 1;
    }
    /* what the GNU trap semantics do before calling the syscall emulation */
    old = c->psw & M32R_PSW_MASK;
    c->bbpc = c->bpc;
    c->bpc = c->ipc + 4;
    c->bbpsw = (old >> 8) & 0xc1;
    c->psw = ((old & 0xc1) << 8) | (old & 0x80);

    if (func == 1) {                    /* exit */
        prog_exited = 1;
        prog_exit_code = (int)(c->r[1] & 0xff);
        m32r_request_stop(c);
    } else if (func == 5) {             /* write(fd, buf, len) */
        uint32_t buf = c->r[2], len = c->r[3];
        uint8_t *p = m32r_host_ptr(c, buf, len);
        if (p && sys_out) fwrite(p, 1, len, sys_out);
        c->r[0] = len; c->r[1] = 0; c->r[2] = 0;
    } else {
        fprintf(stderr, "coretest: unsupported syscall %u at 0x%x\n", (unsigned)func, c->ipc);
        prog_exited = 1; prog_exit_code = 98;
        m32r_request_stop(c);
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* cmp mode                                                                  */
/* ------------------------------------------------------------------------ */
#define STOP_MARKER 0xc0000000u       /* invalid opcode used to end operating-mode tests */

typedef struct { uint32_t pc, insn; } slot_t;
static slot_t q[8];
static int qn;
typedef struct { uint32_t addr, val; int size; } wlog_t;
static wlog_t wl[16];
static int wn;

static void cmp_trace(m32r_cpu *c, uint32_t pc, uint32_t insn)
{
    (void)c;
    if (qn < 8) { q[qn].pc = pc; q[qn].insn = insn; qn++; }
    if (insn == STOP_MARKER && opt_operating) prog_marker = 1;
}

static void cmp_watch(m32r_cpu *c, int kind, uint32_t addr, int size, uint32_t pc)
{
    (void)pc;
    if (kind == M32R_ACC_WRITE && wn < 16) {
        wl[wn].addr = addr; wl[wn].val = c->watch_value; wl[wn].size = size; wn++;
    }
}

typedef struct {
    uint32_t r[16], pc, psw, spi, spu, bpc, evb, bbpsw, bbpc, cr4, lock;
    int64_t acc[2];
} snap_t;

static void snap(snap_t *s)
{
    memcpy(s->r, cpu.r, sizeof(s->r));
    s->pc = cpu.pc; s->psw = cpu.psw; s->spi = cpu.spi; s->spu = cpu.spu; s->bpc = cpu.bpc;
    s->evb = cpu.evb; s->bbpsw = cpu.bbpsw; s->bbpc = cpu.bbpc; s->cr4 = cpu.cr4; s->lock = cpu.lock;
    s->acc[0] = cpu.acc[0]; s->acc[1] = cpu.acc[1];
}

#define MAXRES 12
typedef struct {
    uint32_t pc;
    int par;
    char mnem[24];
    char ops[48];
    int nreg, reg[6];
    int nres;
    struct { char name[8]; uint64_t val; } res[MAXRES];
} gline_t;

static int is_alnum(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* general registers named in the operand text, in order */
static void parse_regs(gline_t *g)
{
    const char *s = g->ops;
    size_t i, n = strlen(s);
    g->nreg = 0;
    for (i = 0; i < n; i++) {
        int r = -1, len = 0;
        if (i > 0 && is_alnum(s[i - 1])) continue;
        if (s[i] == 'r' && s[i + 1] >= '0' && s[i + 1] <= '9') {
            r = s[i + 1] - '0'; len = 2;
            if (s[i + 2] >= '0' && s[i + 2] <= '9') { r = r * 10 + (s[i + 2] - '0'); len = 3; }
        } else if (s[i] == 's' && s[i + 1] == 'p') { r = 15; len = 2; }
        else if (s[i] == 'l' && s[i + 1] == 'r') { r = 14; len = 2; }
        else if (s[i] == 'f' && s[i + 1] == 'p') { r = 13; len = 2; }
        if (r < 0 || r > 15 || is_alnum(s[i + (size_t)len])) continue;
        if (g->nreg < 6) g->reg[g->nreg++] = r;
        i += (size_t)len - 1;
    }
}

/* Parse one line of the GNU trace.  Returns 1 if it is an instruction line. */
static int parse_gline(const char *line, gline_t *g)
{
    const char *p;
    char *end;
    int i;

    if (line[0] != '0' || line[1] != 'x')
        return 0;
    g->pc = (uint32_t)strtoul(line, &end, 16);
    if (*end != ' ')
        return 0;
    end++;
    g->par = (*end == '|');
    if (*end == '|' || *end == ' ') end++;
    for (i = 0; i < 23 && end[i] && end[i] != ' ' && end[i] != '\n'; i++)
        g->mnem[i] = end[i];
    g->mnem[i] = 0;
    p = end + i;
    while (*p == ' ') p++;
    for (i = 0; i < 47 && p[i] && p[i] != ' ' && p[i] != '\n'; i++)
        g->ops[i] = p[i];
    g->ops[i] = 0;
    if (!strcmp(g->ops, "-")) g->ops[0] = 0;
    parse_regs(g);
    g->nres = 0;
    p = end;
    while ((p = strstr(p, " <- 0x")) != NULL) {
        const char *b = p;
        int n = 0;
        while (b > end && b[-1] >= 'a' && b[-1] <= 'z') { b--; n++; }
        if (g->nres < MAXRES && n > 0 && n < 8) {
            memcpy(g->res[g->nres].name, b, (size_t)n);
            g->res[g->nres].name[n] = 0;
            g->res[g->nres].val = strtoull(p + 6, NULL, 16);
            g->nres++;
        }
        p += 6;
    }
    return 1;
}

static gline_t g_pending;
static int g_has_pending;

static int next_gline(FILE *f, gline_t *g)
{
    char line[512];
    if (g_has_pending) { *g = g_pending; g_has_pending = 0; return 1; }
    while (fgets(line, sizeof(line), f))
        if (parse_gline(line, g))
            return 1;
    return 0;
}

static void dump_state(const char *tag, const snap_t *s)
{
    int i;
    fprintf(stderr, "  %s:", tag);
    for (i = 0; i < 16; i++) fprintf(stderr, " r%d=%08x", i, s->r[i]);
    fprintf(stderr, "\n      pc=%08x psw=%04x spi=%08x spu=%08x bpc=%08x evb=%08x bbpsw=%02x bbpc=%08x a0=%014llx a1=%014llx lock=%u\n",
            s->pc, s->psw, s->spi, s->spu, s->bpc, s->evb, s->bbpsw, s->bbpc,
            (unsigned long long)(s->acc[0] & 0xffffffffffffffull),
            (unsigned long long)(s->acc[1] & 0xffffffffffffffull), s->lock);
}

static uint64_t ram_hash(void)
{
    uint64_t h = 0x9e3779b97f4a7c15ull;
    int i;
    for (i = 0; i < nramdef; i++) {
        const uint8_t *p = m32r_host_ptr(&cpu, ramdef[i].base, ramdef[i].size);
        uint32_t k, n = ramdef[i].size / 8;
        for (k = 0; k < n; k++) {
            uint64_t w;
            memcpy(&w, p + 8 * (size_t)k, 8);
            if (w) h = (h ^ (w + k)) * 0x100000001b3ull + (h >> 29);
        }
    }
    return h;
}

static void print_final(void)
{
    int i;
    if (!opt_final) return;
    printf("FINAL");
    for (i = 0; i < 16; i++) printf(" %08x", cpu.r[i]);
    printf(" pc=%08x psw=%04x spi=%08x spu=%08x bpc=%08x evb=%08x bbpsw=%02x bbpc=%08x cr4=%08x a0=%014llx a1=%014llx lock=%u",
           cpu.pc, cpu.psw, cpu.spi, cpu.spu, cpu.bpc, cpu.evb, cpu.bbpsw, cpu.bbpc, cpu.cr4,
           (unsigned long long)(cpu.acc[0] & 0xffffffffffffffull),
           (unsigned long long)(cpu.acc[1] & 0xffffffffffffffull), cpu.lock);
    printf(" eit=%llu/%llu/%llu/%llu/%llu ram=%016llx exited=%d\n",
           (unsigned long long)cpu.n_eit[0], (unsigned long long)cpu.n_eit[1], (unsigned long long)cpu.n_eit[2],
           (unsigned long long)cpu.n_eit[3], (unsigned long long)cpu.n_eit[4],
           (unsigned long long)ram_hash(), prog_exited);
}

#define M56 0xffffffffffffffull

static int mnem_matches(const char *gm, const char *mine)
{
    size_t l = strcspn(mine, "/");
    return strlen(gm) == l && strncmp(gm, mine, l) == 0;
}

static int do_cmp(const char *elf, const char *tracefile)
{
    FILE *tf = fopen(tracefile, "r");
    uint64_t units = 0, insns = 0;
    const char *why = NULL;
    char whybuf[256];
    gline_t g[2];
    snap_t s0, s1;
    int k, i, j, ng = 0, rie_stop = 0, fault_stop = 0;

    if (!tf) die("cannot open", tracefile);
    setup_cpu();
    init_like_gnu(load_elf(elf));
    cpu.trace = cmp_trace;
    cpu.watch = cmp_watch;
    cpu.trap_hook = trap_hook;
    if (opt_out) sys_out = fopen(opt_out, "wb");
    for (i = 0; i < nramdef; i++)
        m32r_watch_add(&cpu, ramdef[i].base, ramdef[i].base + (ramdef[i].size - 1), M32R_WATCH_W);

    for (;;) {
        int rsn, has_cr = 0, has_cond = 0, n_mem = 0, n_pc = 0, n_gr = 0, n_changed = 0, waive, is_trap = 0;
        uint64_t rie_before = cpu.n_eit[0], ae_before = cpu.n_eit[1];
        uint32_t cond_val = 0, pc_val = 0;
        uint32_t unsure0 = (uint32_t)cpu.unsure_count, unsure_m0 = cpu.unsure_mask;

        snap(&s0);
        qn = 0; wn = 0; ng = 0;
        cpu.unsure_mask &= ~(uint32_t)M32R_UNSURE_PAR_ILLEGAL;
        rsn = m32r_run(&cpu, 1);
        /* a parallel pair in which both halves write the same thing: the
           GNU trace then contains a value that was overwritten */
        waive = ((uint32_t)cpu.unsure_count != unsure0) && (cpu.unsure_mask & M32R_UNSURE_PAR_ILLEGAL);
        cpu.unsure_mask |= unsure_m0;
        snap(&s1);
        if (qn == 0) break;                    /* nothing executed (fetch from unmapped memory) */
        if (prog_marker) break;                /* operating-mode stop marker */
        if (cpu.n_eit[0] != rie_before && !opt_operating) { rie_stop = 1; break; }
        if (cpu.n_eit[1] != ae_before && !opt_operating) { fault_stop = 1; break; }
        if (rsn == M32R_STOP_UNMAPPED) { fault_stop = 1; break; }
        if (qn == 2 && (q[0].insn & 0xfff0) == 0x10f0) {
            /* "trap || x" is never traced by the GNU M32Rx/M32R2 engine.  The base
               M32R engine has no pairs: it traces "trap" and never reaches the
               "|| nop".  The effects are checked by what follows.            */
            gline_t t;
            if (next_gline(tf, &t)) {
                if (t.pc == q[0].pc && !strcmp(t.mnem, "trap")) {
                    units++; insns++;
                    cov_add("trap", 1);
                } else {
                    g_pending = t; g_has_pending = 1;
                }
            }
            if (prog_exited) break;
            continue;
        }
        if (cpu.n_eit[1] != ae_before) {
            /* AE in the operating environment.  The GNU sim prints no line for a
               faulting sequential instruction, but it does print the line(s) of a
               faulting parallel pair (results are traced when queued, the fault
               comes when the queue is written).  Accept both.               */
            gline_t t;
            for (k = 0; k < qn; k++) {
                if (!next_gline(tf, &t)) break;
                if (t.pc != q[k].pc || t.pc == M32R_VEC_AE) { g_pending = t; g_has_pending = 1; break; }
            }
            units++;
            continue;
        }

        for (k = 0; k < qn; k++) {
            if (!next_gline(tf, &g[k])) {
                if (k == 1 && q[1].insn == 0xf000) { qn = 1; break; }
                why = "GNU trace ends before my core does"; goto mismatch;
            }
            if (k == 1 && q[1].insn == 0xf000 && (g[1].pc != q[1].pc || strcmp(g[1].mnem, "nop") != 0)) {
                /* The base-M32R engine treats "x || nop" as "x" followed by a nop:
                   when x branches, the nop is never reached and has no trace line. */
                g_pending = g[1]; g_has_pending = 1;
                qn = 1;
                break;
            }
            ng = k + 1;
            if (g[k].pc != q[k].pc) { why = "PC differs"; goto mismatch; }
            /* the base-M32R engine prints the "|| nop" filler without the bar */
            if (g[k].par != (k == 1) && q[k].insn != 0xf000) { why = "parallel flag differs"; goto mismatch; }
            if (!mnem_matches(g[k].mnem, insn_name(q[k].insn))) { why = "decoded mnemonic differs"; goto mismatch; }
            if (!strcmp(g[k].mnem, "trap")) is_trap = 1;
        }
        if (is_trap && !opt_operating) {       /* system call: harness semantics, not core semantics */
            units++; insns += (uint64_t)qn;
            if (prog_exited) break;
            continue;
        }

        /* --- compare the effects of the unit --- */
        for (k = 0; k < qn; k++) {
            int link = !strncmp(g[k].mnem, "bl", 2) || !strncmp(g[k].mnem, "jl", 2) ||
                       !strncmp(g[k].mnem, "bcl", 3) || !strncmp(g[k].mnem, "bncl", 4);
            int store = !strncmp(g[k].mnem, "st", 2);
            int line_gr = 0;
            uint64_t grv[4] = { 0, 0, 0, 0 };
            for (j = 0; j < g[k].nres; j++) {
                const char *n = g[k].res[j].name;
                uint64_t v = g[k].res[j].val;
                if (!strcmp(n, "gr")) {
                    if (line_gr < 4) grv[line_gr] = v;
                    line_gr++; n_gr++;
                } else if (!strcmp(n, "cond")) {
                    if (!has_cond) cond_val = (uint32_t)v & 1;   /* left half wins in a pair */
                    has_cond = 1;
                } else if (!strcmp(n, "accum") || !strcmp(n, "accums")) {
                    int found = 0;
                    for (i = 0; i < 2; i++) if (((uint64_t)s1.acc[i] & M56) == (v & M56)) found = 1;
                    if (!found && !waive) { why = "GNU wrote an accumulator value my core does not have"; goto mismatch; }
                } else if (!strcmp(n, "memory")) {
                    uint32_t mask;
                    if (n_mem >= wn) { why = "GNU wrote memory, my core did not"; goto mismatch; }
                    mask = wl[n_mem].size == 4 ? 0xffffffffu : wl[n_mem].size == 2 ? 0xffffu : 0xffu;
                    if ((wl[n_mem].val & mask) != ((uint32_t)v & mask)) { why = "memory write value differs"; goto mismatch; }
                    n_mem++;
                } else if (!strcmp(n, "pc")) {
                    n_pc++; pc_val = (uint32_t)v;
                } else if (!strcmp(n, "lock")) {
                    if (s1.lock != (uint32_t)v) { why = "lock bit differs"; goto mismatch; }
                } else {
                    has_cr = 1;                /* cr, psw, bpsw, bbpsw */
                }
            }
            /* which register received which value */
            if (!waive && line_gr == 1) {
                int dest = link ? 14 : store ? (g[k].nreg ? g[k].reg[g[k].nreg - 1] : -1) : (g[k].nreg ? g[k].reg[0] : -1);
                if (dest < 0) { why = "cannot tell the destination register from the GNU line"; goto mismatch; }
                if (s1.r[dest] != (uint32_t)grv[0]) {
                    snprintf(whybuf, sizeof(whybuf), "r%d is %08x, GNU wrote %08x", dest, s1.r[dest], (uint32_t)grv[0]);
                    why = whybuf; goto mismatch;
                }
            } else if (!waive && line_gr == 2) {
                int a, okc = 0;
                if (g[k].nreg < 2) { why = "two register results but fewer than two registers named"; goto mismatch; }
                for (a = 0; a < 2; a++) {
                    int d0 = g[k].reg[a ? 1 : 0], d1 = g[k].reg[a ? 0 : 1];
                    if (d0 == d1) { if (s1.r[d0] == (uint32_t)grv[1] || s1.r[d0] == (uint32_t)grv[0]) okc = 1; }
                    else if (s1.r[d0] == (uint32_t)grv[0] && s1.r[d1] == (uint32_t)grv[1]) okc = 1;
                }
                if (!okc) { why = "register results differ (two-result instruction)"; goto mismatch; }
            } else if (line_gr > 2) { why = "unexpected number of register results"; goto mismatch; }
        }
        if (n_mem != wn) { why = "my core wrote memory, GNU did not"; goto mismatch; }
        for (i = 0; i < 16; i++) {
            if (s1.r[i] != s0.r[i]) {
                int named = 0;
                if (i == 15 && has_cr) continue;       /* stack switch by a PSW write */
                n_changed++;
                for (k = 0; k < qn; k++) {
                    for (j = 0; j < g[k].nreg; j++) if (g[k].reg[j] == i) named = 1;
                    if (i == 14 && (!strncmp(g[k].mnem, "bl", 2) || !strncmp(g[k].mnem, "jl", 2) ||
                                    !strncmp(g[k].mnem, "bcl", 3) || !strncmp(g[k].mnem, "bncl", 4))) named = 1;
                }
                if (!named) { snprintf(whybuf, sizeof(whybuf), "r%d changed to %08x but is not an operand", i, s1.r[i]); why = whybuf; goto mismatch; }
            }
        }
        if (n_changed > n_gr) { why = "my core changed more registers than GNU wrote"; goto mismatch; }
        for (i = 0; i < 2; i++) {
            if (s1.acc[i] != s0.acc[i]) {
                int found = 0;
                for (k = 0; k < qn; k++)
                    for (j = 0; j < g[k].nres; j++)
                        if (g[k].res[j].name[0] == 'a' && (g[k].res[j].val & M56) == ((uint64_t)s1.acc[i] & M56)) found = 1;
                if (!found) { snprintf(whybuf, sizeof(whybuf), "a%d changed, value not in the GNU trace", i); why = whybuf; goto mismatch; }
            }
        }
        if (has_cond && !has_cr) {
            if ((s1.psw & 1) != cond_val) { why = "condition bit differs"; goto mismatch; }
            if ((s1.psw & ~1u) != (s0.psw & ~1u)) { why = "my core changed PSW, GNU only the condition bit"; goto mismatch; }
        } else if (!has_cond && !has_cr) {
            if (s1.psw != s0.psw) { why = "my core changed PSW, GNU did not"; goto mismatch; }
        }
        if (!has_cr) {
            if (s1.spi != s0.spi || s1.spu != s0.spu || s1.bpc != s0.bpc || s1.evb != s0.evb ||
                s1.bbpsw != s0.bbpsw || s1.bbpc != s0.bbpc || s1.cr4 != s0.cr4) {
                why = "my core changed a control register, GNU did not"; goto mismatch;
            }
        }
        if (n_pc >= 1 && s1.pc != pc_val && qn == 1) { why = "branch target differs"; goto mismatch; }

        for (k = 0; k < qn; k++) cov_add(insn_name(q[k].insn), 1);
        units++;
        insns += (uint64_t)qn;
        if (insns >= opt_max) { why = "instruction limit reached"; goto mismatch; }
    }

    /* my program ended: the GNU trace must be finished too */
    {
        gline_t extra;
        int have = next_gline(tf, &extra);
        ng = 0;
        if (rie_stop) {
            /* undefined instruction: the GNU sim prints "--invalid--" and stops */
            if (!have || strcmp(extra.mnem, "--invalid--") != 0 || extra.pc != cpu.bpc) {
                snprintf(whybuf, sizeof(whybuf), "my core raised RIE at 0x%x, GNU trace has %s at 0x%x",
                         cpu.bpc, have ? extra.mnem : "(end)", have ? extra.pc : 0);
                why = whybuf; goto mismatch;
            }
            while (have && !strcmp(extra.mnem, "--invalid--") && extra.pc == cpu.bpc)
                have = next_gline(tf, &extra);
        } else if (fault_stop) {
            /* The program died inside an instruction (access outside RAM, or a
               misaligned access in the user environment): the GNU sim still
               prints the line of that instruction, without results.         */
            for (k = 0; k < qn && have; k++)
                if (extra.pc == q[k].pc && (extra.nres == 0 || k + 1 < qn))
                    have = next_gline(tf, &extra);
        }
        if (have) {
            snprintf(whybuf, sizeof(whybuf), "my core stopped (%s) but the GNU trace continues at 0x%x %s",
                     prog_exited ? "exit" : prog_marker ? "marker" : rie_stop ? "RIE" : "fault/stop", extra.pc, extra.mnem);
            why = whybuf;
            goto mismatch;
        }
    }
    fclose(tf);
    if (sys_out) fclose(sys_out);
    cov_write();
    printf("CMP OK units=%llu insns=%llu pairs=%llu unsure=%08x end=%s riepc=%08x\n", (unsigned long long)units,
           (unsigned long long)insns, (unsigned long long)cpu.n_pairs, cpu.unsure_mask,
           prog_exited ? "exit" : prog_marker ? "marker" : rie_stop ? "rie" : fault_stop ? "fault" : "nofetch",
           rie_stop ? cpu.bpc : 0);
    print_final();
    return 0;

mismatch:
    printf("CMP MISMATCH after units=%llu insns=%llu : %s\n", (unsigned long long)units,
           (unsigned long long)insns, why);
    fprintf(stderr, "MISMATCH in %s: %s\n", elf, why);
    for (k = 0; k < qn; k++)
        fprintf(stderr, "  mine: pc=%08x insn=%08x %s\n", q[k].pc, q[k].insn, insn_name(q[k].insn));
    for (k = 0; k < ng; k++) {
        fprintf(stderr, "  gnu : pc=%08x %s%s %s", g[k].pc, g[k].par ? "|" : "", g[k].mnem, g[k].ops);
        for (j = 0; j < g[k].nres; j++)
            fprintf(stderr, "  %s<-%llx", g[k].res[j].name, (unsigned long long)g[k].res[j].val);
        fprintf(stderr, "\n");
    }
    for (k = 0; k < wn; k++)
        fprintf(stderr, "  mine: write%d [%08x] <- %x\n", wl[k].size, wl[k].addr, wl[k].val);
    dump_state("before", &s0);
    dump_state("after ", &s1);
    fclose(tf);
    cov_write();
    return 1;
}

/* ------------------------------------------------------------------------ */
/* run mode                                                                  */
/* ------------------------------------------------------------------------ */
static void run_watch(m32r_cpu *c, int kind, uint32_t addr, int size, uint32_t pc)
{
    (void)addr; (void)size; (void)pc;
    if (kind == M32R_ACC_FETCH) m32r_request_stop(c);
}

static int do_run(const char *elf)
{
    uint64_t left = opt_max;
    int rsn = 0;

    setup_cpu();
    init_like_gnu(load_elf(elf));
    cpu.trap_hook = trap_hook;
    if (opt_stop_pc != 0xffffffffu) {
        cpu.watch = run_watch;
        m32r_watch_add(&cpu, opt_stop_pc, opt_stop_pc + 3, M32R_WATCH_X);
    }
    sys_out = opt_out ? fopen(opt_out, "wb") : stdout;
    while (left > 0 && !prog_exited) {
        uint64_t chunk = left > opt_chunk ? opt_chunk : left;
        rsn = m32r_run(&cpu, chunk);
        left -= chunk;
        if (rsn == M32R_STOP_UNMAPPED) break;
        if (!opt_operating && cpu.n_eit[0] + cpu.n_eit[1]) break;  /* GNU sim would stop */
        if (rsn == M32R_STOP_REQUEST) break;                       /* stop marker fetched */
    }
    if (sys_out) fflush(sys_out);
    if (opt_out && sys_out) fclose(sys_out);
    print_final();
    if (prog_exited)
        return prog_exit_code;
    if (opt_final)
        return 0;
    fprintf(stderr, "coretest run: stopped without exit (reason %d, pc=%08x, fault addr=%08x, rie=%llu ae=%llu)\n",
            rsn, cpu.pc, cpu.fault_addr, (unsigned long long)cpu.n_eit[0], (unsigned long long)cpu.n_eit[1]);
    return 101;
}

/* ------------------------------------------------------------------------ */
/* bench mode                                                                */
/* ------------------------------------------------------------------------ */
static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int do_bench(const char *elf)
{
    double t0, t1;
    uint64_t n;
    int rsn;

    setup_cpu();
    init_like_gnu(load_elf(elf));
    cpu.trap_hook = trap_hook;
    sys_out = NULL;
    t0 = now_sec();
    rsn = m32r_run(&cpu, opt_max);
    t1 = now_sec();
    n = cpu.icount;
    printf("BENCH insns=%llu seconds=%.3f mips=%.1f stop=%d exited=%d exitcode=%d\n",
           (unsigned long long)n, t1 - t0, (double)n / (t1 - t0) / 1e6, rsn, prog_exited, prog_exit_code);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* fwscan mode: build call batches for real firmware functions               */
/* ------------------------------------------------------------------------ */
#define FW_RAM_BASE  0x20000000u
#define FW_RAM_SIZE  0x00800000u
#define FW_DRV_BASE  0x20780000u      /* generated driver code               */
#define FW_DRV_END   0x207b0000u
#define FW_SCR_BASE  0x207c0000u      /* scratch buffers for pointer args    */
#define FW_SCR_SIZE  0x00020000u
#define FW_STK_TOP   0x207f8000u

static uint64_t rng_s = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void)
{
    rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17;
    return (uint32_t)(rng_s >> 16);
}

static uint32_t rnd_arg(int arglike)
{
    static const uint32_t edge[] = { 0, 1, 2, 0xffffffffu, 0x7fffffffu, 0x80000000u, 0xffu, 0x80u,
                                     0x7fu, 0xffffu, 0x8000u, 0x7fffu, 0x100u, 0x10000u, 10, 100 };
    uint32_t p = rnd() % 100;
    if (arglike) {
        if (p < 35) return FW_SCR_BASE + 0x1000 + ((rnd() % (FW_SCR_SIZE - 0x4000)) & ~3u) + ((rnd() % 8 == 0) ? (rnd() & 3) : 0);
        if (p < 65) return rnd() % 41;
        if (p < 75) return rnd() % 4097;
        if (p < 85) return edge[rnd() % 16];
        return rnd() ^ (rnd() << 16);
    }
    if (p < 50) return rnd() ^ (rnd() << 16);
    if (p < 80) return FW_SCR_BASE + 0x1000 + ((rnd() % (FW_SCR_SIZE - 0x4000)) & ~3u);
    return rnd() % 41;
}

/* undo log for memory writes */
typedef struct { uint32_t addr; uint8_t old[4]; int size; } undo_t;
static undo_t *undo;
static int nundo, undo_cap;
static uint64_t case_calls, case_insns;
static int case_bad;
static struct { const char *name; uint32_t n; } ccov[MAXCOV];
static int nccov;

static void fw_watch(m32r_cpu *c, int kind, uint32_t addr, int size, uint32_t pc)
{
    uint8_t *p;
    (void)pc;
    if (kind != M32R_ACC_WRITE) return;
    p = m32r_host_ptr(c, addr, (uint32_t)size);
    if (!p) return;
    if (addr >= FW_DRV_BASE && addr < FW_DRV_END) case_bad = 1;   /* would overwrite the driver */
    if (nundo == undo_cap) {
        undo_cap = undo_cap ? undo_cap * 2 : 4096;
        undo = (undo_t *)realloc(undo, (size_t)undo_cap * sizeof(undo_t));
        if (!undo) die("out of memory", NULL);
    }
    undo[nundo].addr = addr; undo[nundo].size = size;
    memcpy(undo[nundo].old, p, (size_t)size);
    nundo++;
}

static void fw_trace(m32r_cpu *c, uint32_t pc, uint32_t insn)
{
    const char *nm = insn_name(insn);
    int i;
    (void)c;
    case_insns++;
    if (pc >= FW_DRV_BASE && pc < FW_DRV_END) return;
    if (!strcmp(nm, "jl") || !strncmp(nm, "bl.", 3)) case_calls++;
    if (!strcmp(nm, "trap") || !strcmp(nm, "rte") || !strcmp(nm, "mvtc") || nm[0] == '?') case_bad = 1;
    for (i = 0; i < nccov; i++) if (ccov[i].name == nm) { ccov[i].n++; return; }
    if (nccov < MAXCOV) { ccov[nccov].name = nm; ccov[nccov].n = 1; nccov++; }
}

static uint32_t fw_emit_pc;
static void emit32(uint32_t w)
{
    uint8_t *p = m32r_host_ptr(&cpu, fw_emit_pc, 4);
    p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16); p[2] = (uint8_t)(w >> 8); p[3] = (uint8_t)w;
    fw_emit_pc += 4;
}
static void emit_li(unsigned reg, uint32_t v)       /* seth + or3: always 2 words */
{
    emit32(0xd0c00000u | (reg << 24) | (v >> 16));
    emit32(0x80e00000u | (reg << 24) | (reg << 16) | (v & 0xffff));
}

static int do_fwscan(const char *image, const char *funcs, const char *outprefix,
                     uint32_t img_base, int ncases, int per_batch, int max_batches, uint64_t budget)
{
    size_t ilen, flen;
    uint8_t *img = read_file(image, &ilen);
    char *ftxt = (char *)read_file(funcs, &flen);
    uint32_t *fa = NULL;
    int nf = 0, capf = 0, i, fi, batch = 0, accepted = 0, tried = 0;
    uint8_t *ram, *pristine;
    char path[1024];
    FILE *info;
    int total_cases = 0, total_funcs = 0, total_leaf_funcs = 0;
    uint64_t total_insns = 0;
    char *tok;

    ftxt[flen] = 0;
    for (tok = strtok(ftxt, " \t\r\n"); tok; tok = strtok(NULL, " \t\r\n")) {
        if (nf == capf) { capf = capf ? capf * 2 : 1024; fa = (uint32_t *)realloc(fa, (size_t)capf * sizeof(uint32_t)); }
        fa[nf++] = (uint32_t)strtoul(tok, NULL, 16);
    }
    /* shuffle so that every batch is a mix */
    for (i = nf - 1; i > 0; i--) { int j = (int)(rnd() % (uint32_t)(i + 1)); uint32_t t = fa[i]; fa[i] = fa[j]; fa[j] = t; }

    nramdef = 1; ramdef[0].base = FW_RAM_BASE; ramdef[0].size = FW_RAM_SIZE;
    setup_cpu();
    ram = m32r_host_ptr(&cpu, FW_RAM_BASE, FW_RAM_SIZE);
    if (img_base < FW_RAM_BASE || img_base + ilen > FW_DRV_BASE) die("image does not fit", image);
    memcpy(ram + (img_base - FW_RAM_BASE), img, ilen);
    /* scratch: strings, small integers, pointers into the scratch area, random bytes */
    for (i = 0; i < (int)FW_SCR_SIZE; i += 4) {
        uint8_t *p = ram + (FW_SCR_BASE - FW_RAM_BASE) + i;
        uint32_t v, sel = (uint32_t)(i >> 12) & 3;
        if (sel == 0)      v = ((0x20 + rnd() % 0x5f) << 24) | ((0x20 + rnd() % 0x5f) << 16) | ((0x20 + rnd() % 0x5f) << 8) | ((rnd() % 6) ? (0x20 + rnd() % 0x5f) : 0);
        else if (sel == 1) v = rnd() % 256;
        else if (sel == 2) v = FW_SCR_BASE + 0x1000 + ((rnd() % (FW_SCR_SIZE - 0x4000)) & ~3u);
        else               v = rnd() ^ (rnd() << 16);
        p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
    }
    for (i = 0; i < 0x8000; i += 4) {                 /* "random" stack contents */
        uint8_t *p = ram + (FW_STK_TOP - 0x4000 - FW_RAM_BASE) + i;
        uint32_t v = rnd_arg(1);
        p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
    }
    pristine = (uint8_t *)malloc(FW_RAM_SIZE);
    if (!pristine) die("out of memory", NULL);
    memcpy(pristine, ram, FW_RAM_SIZE);

    cpu.watch = fw_watch;
    cpu.trace = fw_trace;
    m32r_watch_add(&cpu, FW_RAM_BASE, FW_RAM_BASE + FW_RAM_SIZE - 1, M32R_WATCH_W);

    snprintf(path, sizeof(path), "%s.info", outprefix);
    info = fopen(path, "w");
    if (!info) die("cannot write", path);

    fi = 0;
    while (fi < nf && batch < max_batches) {
        /* ---- start a new batch: pristine memory, fresh driver ---- */
        uint8_t *final_image;
        FILE *bf;
        int in_batch = 0;

        memcpy(ram, pristine, FW_RAM_SIZE);
        memset(&cpu.r, 0, sizeof(cpu.r));
        cpu.psw = 0; cpu.acc[0] = cpu.acc[1] = 0; cpu.spu = 0x1f00000; cpu.r[15] = 0x1f00000;
        cpu.bpc = cpu.bbpc = cpu.bbpsw = cpu.evb = cpu.cr4 = 0; cpu.lock = 0;
        cpu.pc = FW_DRV_BASE;
        fw_emit_pc = FW_DRV_BASE;
        /* the driver code is emitted while we go; keep a copy of the initial image
           (pristine + driver) to write out at the end */
        final_image = (uint8_t *)malloc(FW_RAM_SIZE);
        if (!final_image) die("out of memory", NULL);
        memcpy(final_image, pristine, FW_RAM_SIZE);

        while (fi < nf && in_batch < per_batch && fw_emit_pc + 0x400 < FW_DRV_END) {
            uint32_t f = fa[fi++];
            int c, func_ok = 0, func_leaf = 0;
            if (f < img_base || f >= img_base + ilen || (f & 3)) continue;
            for (c = 0; c < ncases; c++) {
                uint32_t start = fw_emit_pc, ret, args[14];
                snap_t before;
                uint64_t unsure0 = cpu.unsure_count, eit0, ic0 = case_insns;
                int rsn, ok, r, cov0 = nccov;
                uint32_t covn0[MAXCOV];

                tried++;
                for (r = 0; r < 14; r++) args[r] = rnd_arg(r < 8);
                /* emit the case driver */
                for (r = 0; r < 14; r++) emit_li((unsigned)r, args[r]);
                emit_li(15, FW_STK_TOP - 0x2000);
                emit32(0xfe000000u | (((f - fw_emit_pc) >> 2) & 0x00ffffffu));       /* bl.l f */
                ret = fw_emit_pc;
                for (r = 0; r < 16; r += 2)                                           /* mv rN,rN -> mv rN+1,rN+1 */
                    emit32(((0x1080u | ((unsigned)r << 8) | (unsigned)r) << 16) | (0x1080u | ((unsigned)(r + 1) << 8) | (unsigned)(r + 1)));
                emit32(0x1091f000u);                                                  /* mvfc r0,cbr || nop */

                snap(&before);
                for (r = 0; r < nccov; r++) covn0[r] = ccov[r].n;
                nundo = 0; case_calls = 0; case_bad = 0;
                eit0 = cpu.n_eit[0] + cpu.n_eit[1] + cpu.n_eit[2] + cpu.n_eit[3] + cpu.n_eit[4];
                cpu.pc = start;
                /* run the register set-up + call until we are back at 'ret' */
                rsn = m32r_run(&cpu, 15 * 2 + 1);                 /* set-up + bl */
                ok = (rsn == M32R_STOP_COUNT && cpu.pc == f);
                if (ok) {
                    uint64_t left = budget;
                    while (left > 0 && cpu.pc != ret && !case_bad) {
                        rsn = m32r_run(&cpu, 1);
                        left--;
                        if (rsn != M32R_STOP_COUNT) break;
                        if (cpu.pc < img_base || cpu.pc >= img_base + (uint32_t)ilen) { if (cpu.pc != ret) case_bad = 1; }
                    }
                    ok = (cpu.pc == ret && rsn == M32R_STOP_COUNT && !case_bad);
                }
                if (ok) {
                    rsn = m32r_run(&cpu, 16 + 1);                 /* read-out */
                    ok = (rsn == M32R_STOP_COUNT && cpu.pc == fw_emit_pc);
                }
                if (ok && (cpu.unsure_count != unsure0 ||
                           cpu.n_eit[0] + cpu.n_eit[1] + cpu.n_eit[2] + cpu.n_eit[3] + cpu.n_eit[4] != eit0 ||
                           (cpu.psw & ~1u) != (before.psw & ~1u) || cpu.evb != before.evb))
                    ok = 0;
                if (!ok) {
                    /* undo everything this case did */
                    while (nundo > 0) {
                        nundo--;
                        memcpy(m32r_host_ptr(&cpu, undo[nundo].addr, (uint32_t)undo[nundo].size), undo[nundo].old, (size_t)undo[nundo].size);
                    }
                    memcpy(cpu.r, before.r, sizeof(cpu.r));
                    cpu.psw = before.psw; cpu.spi = before.spi; cpu.spu = before.spu; cpu.bpc = before.bpc;
                    cpu.evb = before.evb; cpu.bbpsw = before.bbpsw; cpu.bbpc = before.bbpc; cpu.cr4 = before.cr4;
                    cpu.lock = before.lock; cpu.acc[0] = before.acc[0]; cpu.acc[1] = before.acc[1];
                    cpu.stop_pending = 0; cpu.stop_req = 0; cpu.evt = 0; cpu.ei_pending = 0;
                    cpu.pc = start;
                    fw_emit_pc = start;
                    for (r = 0; r < cov0; r++) ccov[r].n = covn0[r];
                    nccov = cov0;
                    case_insns = ic0;
                    continue;
                }
                /* accepted: copy the driver code of this case into the output image */
                memcpy(final_image + (start - FW_RAM_BASE), ram + (start - FW_RAM_BASE), fw_emit_pc - start);
                fprintf(info, "case batch=%d func=%08x insns=%llu calls=%llu\n", batch, f,
                        (unsigned long long)(case_insns - ic0), (unsigned long long)case_calls);
                accepted++; in_batch++; total_cases++;
                total_insns += case_insns - ic0;
                func_ok = 1;
                if (case_calls == 0) func_leaf = 1;
            }
            if (func_ok) { total_funcs++; if (func_leaf) total_leaf_funcs++; fprintf(info, "func %08x leaf=%d\n", f, func_leaf); }
        }
        /* batch epilogue: write(1, scratch, size); exit(0) */
        {
            uint32_t start = fw_emit_pc;
            emit_li(0, 5); emit_li(1, 1); emit_li(2, FW_SCR_BASE); emit_li(3, FW_SCR_SIZE);
            emit32(0x10f0f000u);                      /* trap #0 || nop */
            emit_li(0, 1); emit_li(1, 0);
            emit32(0x10f0f000u);
            memcpy(final_image + (start - FW_RAM_BASE), ram + (start - FW_RAM_BASE), fw_emit_pc - start);
        }
        snprintf(path, sizeof(path), "%s.%03d.bin", outprefix, batch);
        bf = fopen(path, "wb");
        if (!bf || fwrite(final_image, 1, FW_RAM_SIZE, bf) != FW_RAM_SIZE) die("cannot write", path);
        fclose(bf);
        free(final_image);
        fprintf(info, "batch %d cases=%d file=%s\n", batch, in_batch, path);
        batch++;
    }
    fprintf(info, "total batches=%d cases=%d tried=%d functions=%d leaf_functions=%d insns=%llu functions_seen=%d of %d\n",
            batch, total_cases, tried, total_funcs, total_leaf_funcs, (unsigned long long)total_insns, fi, nf);
    for (i = 0; i < nccov; i++) fprintf(info, "cov %s %u\n", ccov[i].name, ccov[i].n);
    fclose(info);
    printf("FWSCAN batches=%d cases=%d tried=%d functions=%d leaf_functions=%d insns=%llu functions_seen=%d/%d\n",
           batch, total_cases, tried, total_funcs, total_leaf_funcs, (unsigned long long)total_insns, fi, nf);
    (void)accepted;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* loadtest                                                                  */
/* ------------------------------------------------------------------------ */
static uint32_t crc32_buf(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static int do_loadtest(const char *path)
{
    fw_info fi;
    char err[256];
    int i, rc;
    uint8_t *m1, *m2;

    m32r_init(&cpu);
    m1 = (uint8_t *)malloc(0x800000); m2 = (uint8_t *)malloc(0x20000);
    memset(m1, 0xa5, 0x800000); memset(m2, 0xa5, 0x20000);   /* non-zero fill: bss clearing is visible */
    m32r_add_ram(&cpu, 0x20000000, 0x800000, m1);
    m32r_add_ram(&cpu, 0x05000000, 0x20000, m2);
    rc = fw_load_file(&cpu, path, &fi, err, sizeof(err));
    if (rc != 0) { printf("LOAD FAILED: %s\n", err); return 1; }
    printf("version=%08x entry=%08x payload_end=%08x file_end=%08x checksum=%08x flag=%u used=%d\n",
           fi.version, fi.entry, fi.payload_end, fi.file_end, fi.checksum, fi.flag, fi.nused);
    for (i = 0; i < FW_MAX_SEG; i++) {
        const fw_segment *s = &fi.seg[i];
        uint8_t *b;
        uint32_t k, nz = 0;
        if (!s->used) continue;
        b = s->bss_size ? m32r_host_ptr(&cpu, s->bss, s->bss_size) : NULL;
        for (k = 0; b && k < s->bss_size; k++) if (b[k]) nz++;
        printf("seg %2d off=%08x load=%08x size=%08x crc=%08x bss=%08x bss_size=%08x bss_nonzero=%u\n",
               i, s->off, s->load, s->size,
               s->size ? crc32_buf(m32r_host_ptr(&cpu, s->load, s->size), s->size) : 0,
               s->bss, s->bss_size, nz);
    }
    printf("ram20 crc=%08x ram05 crc=%08x\n", crc32_buf(m1, 0x800000), crc32_buf(m2, 0x20000));
    return 0;
}

/* ------------------------------------------------------------------------ */
/* selftest: features that cannot be compared with the GNU simulator         */
/* ------------------------------------------------------------------------ */
static int st_fail, st_count;
#define CHECK(cond) do { st_count++; if (!(cond)) { st_fail++; printf("  SELFTEST FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

static uint8_t st_mem[0x10000];
static void st_put16(uint32_t a, uint32_t v) { st_mem[a] = (uint8_t)(v >> 8); st_mem[a + 1] = (uint8_t)v; }
static void st_put32(uint32_t a, uint32_t v) { st_put16(a, v >> 16); st_put16(a + 2, v & 0xffff); }

static struct { int n; uint32_t addr[16], val[16], pc[16]; int size[16], wr[16]; } io;
static uint32_t st_mmio(m32r_cpu *c, uint32_t addr, int size, int is_write, uint32_t value, uint32_t pc)
{
    (void)c;
    if (io.n < 16) { io.addr[io.n] = addr; io.size[io.n] = size; io.wr[io.n] = is_write; io.val[io.n] = value; io.pc[io.n] = pc; io.n++; }
    return 0xa1b2c3d4u;
}
static struct { int n; int kind[16]; uint32_t addr[16], pc[16], val[16]; int size[16]; } wt;
static void st_watch(m32r_cpu *c, int kind, uint32_t addr, int size, uint32_t pc)
{
    if (wt.n < 16) { wt.kind[wt.n] = kind; wt.addr[wt.n] = addr; wt.size[wt.n] = size; wt.pc[wt.n] = pc; wt.val[wt.n] = c->watch_value; wt.n++; }
}
static int st_ack;
static void st_ei_ack(m32r_cpu *c) { (void)c; st_ack++; }
static int st_ntrace;
static void st_trace(m32r_cpu *c, uint32_t pc, uint32_t insn) { (void)c; (void)pc; (void)insn; st_ntrace++; }

static void st_reset(void)
{
    m32r_free(&cpu);
    m32r_init(&cpu);
    memset(st_mem, 0, sizeof(st_mem));
    m32r_add_ram(&cpu, 0x1000, 0x8000, st_mem + 0x1000);    /* RAM 0x1000..0x8fff */
    memset(&io, 0, sizeof(io)); memset(&wt, 0, sizeof(wt));
    cpu.pc = 0x2000;
    cpu.evb = 0x1000;                                         /* vectors at 0x1000 */
}

static int do_selftest(void)
{
    int rsn, i;

    m32r_init(&cpu);

    /* ---- RIE: undefined opcode, BPC = address of the instruction ---- */
    st_reset();
    cpu.psw = 0x00c1;                       /* SM=1 IE=1 C=1 */
    cpu.r[15] = 0x5000; cpu.spi = 0x6000;
    st_put32(0x2000, 0x60017000);           /* ldi r0,#1 -> nop */
    st_put32(0x2004, 0xc0000000);           /* undefined 32-bit opcode */
    st_put32(0x1020, 0x61027000);           /* handler: ldi r1,#2 -> nop */
    rsn = m32r_run(&cpu, 3);
    CHECK(rsn == M32R_STOP_COUNT);
    CHECK(cpu.pc == 0x1020);
    CHECK(cpu.bpc == 0x2004);
    CHECK(cpu.psw == 0xc180);               /* BSM BIE BC set; SM kept; IE=0; C=0 */
    CHECK(cpu.r[15] == 0x5000);             /* RIE does not switch stacks */
    CHECK(cpu.n_eit[0] == 1);
    /* undefined 16-bit opcode in the right-hand slot: BPC = pc+2 */
    st_reset();
    st_put32(0x2000, 0x60011110);           /* ldi r0,#1 -> 0x1110 (undefined) */
    rsn = m32r_run(&cpu, 2);
    CHECK(cpu.pc == 0x1020 && cpu.bpc == 0x2002 && cpu.r[0] == 1);
    /* RTE returns to BPC & ~3 and restores PSW */
    st_put32(0x1020, 0x10d6f000);           /* rte || nop */
    cpu.psw = 0xc100 | 0x0000;
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.pc == 0x2000);
    CHECK((cpu.psw & 0xff) == 0xc1);

    /* ---- EI: only with IE=1, only at word boundaries, SM cleared ---- */
    st_reset();
    cpu.ei_ack = st_ei_ack; st_ack = 0;
    cpu.psw = 0x0080;                       /* SM=1, IE=0 */
    cpu.r[15] = 0x5000; cpu.spi = 0x6000;
    st_put32(0x2000, 0x60016102);           /* ldi r0,#1 -> ldi r1,#2 */
    st_put32(0x2004, 0x62036304);           /* ldi r2,#3 -> ldi r3,#4 */
    st_put32(0x2008, 0x7140f000);           /* setpsw #0x40 || nop */
    st_put32(0x200c, 0x64056506);           /* ldi r4,#5 -> ldi r5,#6 */
    m32r_raise_ei(&cpu);
    rsn = m32r_run(&cpu, 4);                /* IE=0: nothing happens */
    CHECK(cpu.pc == 0x2008 && cpu.n_eit[3] == 0 && cpu.r[3] == 4);
    rsn = m32r_run(&cpu, 1);                /* setpsw: IE=1; EI is accepted at the next boundary,
                                               i.e. before this call returns */
    CHECK(cpu.n_eit[3] == 1);
    CHECK(cpu.pc == 0x1080);
    CHECK(cpu.bpc == 0x200c);
    CHECK(cpu.psw == 0xc000);               /* BSM=1 BIE=1 BC=0, SM=0 IE=0 C=0 */
    CHECK(cpu.r[15] == 0x6000 && cpu.spu == 0x5000);   /* switched to SPI */
    CHECK(st_ack == 1);
    /* raise while between the two halves of a sequential pair */
    st_reset();
    cpu.psw = 0x0040;
    st_put32(0x2000, 0x60016102);           /* ldi r0,#1 -> ldi r1,#2 */
    st_put32(0x2004, 0x62036304);
    rsn = m32r_run(&cpu, 1);                /* executes only the left half */
    CHECK(cpu.pc == 0x2002);
    m32r_raise_ei(&cpu);
    rsn = m32r_run(&cpu, 1);                /* must execute the right half first, then accept EI */
    CHECK(cpu.r[1] == 2 && cpu.n_eit[3] == 1 && cpu.bpc == 0x2004 && cpu.pc == 0x1080);
    /* ei_clears_sm = 0 keeps the stack mode */
    st_reset();
    cpu.ei_clears_sm = 0;
    cpu.psw = 0x00c0; cpu.r[15] = 0x5000; cpu.spi = 0x6000;
    st_put32(0x2000, 0x60016102);
    m32r_raise_ei(&cpu);
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.n_eit[3] == 1 && (cpu.psw & M32R_PSW_SM) && cpu.r[15] == 0x5000);
    /* m32r_clear_ei withdraws the request */
    st_reset();
    cpu.psw = 0x0040;
    st_put32(0x2000, 0x60016102);
    m32r_raise_ei(&cpu); m32r_clear_ei(&cpu);
    rsn = m32r_run(&cpu, 2);
    CHECK(cpu.n_eit[3] == 0 && cpu.pc == 0x2004);

    /* ---- AE: unaligned word access; switchable ---- */
    st_reset();
    cpu.r[1] = 0x3002; cpu.r[2] = 0x11223344;
    st_put32(0x2000, 0x2241f000);           /* st r2,@r1 || nop */
    st_put32(0x3000, 0xaaaaaaaa); st_put32(0x3004, 0xbbbbbbbb);
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.n_eit[1] == 1 && cpu.pc == 0x1030 && cpu.bpc == 0x2000);
    CHECK(cpu.fault_addr == 0x3002);
    CHECK(st_mem[0x3002] == 0xaa);          /* nothing written */
    st_reset();
    cpu.ae_enable = 0;
    cpu.r[1] = 0x3002; cpu.r[2] = 0x11223344;
    st_put32(0x2000, 0x2241f000);
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.n_eit[1] == 0 && cpu.pc == 0x2004);
    CHECK(st_mem[0x3002] == 0x11 && st_mem[0x3003] == 0x22 && st_mem[0x3004] == 0x33 && st_mem[0x3005] == 0x44);
    /* unaligned halfword load, AE on: ld r1,@r1+ style register must not change */
    st_reset();
    cpu.r[1] = 0x3001; cpu.r[3] = 0x55;
    st_put32(0x2000, 0x23e1f000);           /* ld r3,@r1+ || nop */
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.n_eit[1] == 1 && cpu.r[1] == 0x3001 && cpu.r[3] == 0x55);

    /* ---- TRAP vectors and BPC ---- */
    st_reset();
    cpu.psw = 0x0041;
    st_put32(0x2000, 0x10f5f000);           /* trap #5 || nop */
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.pc == 0x1000 + 0x40 + 20 && cpu.bpc == 0x2004 && cpu.psw == 0x4100 && cpu.n_eit[2] == 1);
    /* trap in the right-hand slot: BPC = next word; "trap || x": x runs first */
    st_reset();
    st_put32(0x2000, 0x610110f5);           /* ldi r1,#1 -> trap #5 */
    rsn = m32r_run(&cpu, 2);
    CHECK(cpu.pc == 0x1054 && cpu.bpc == 0x2004 && cpu.r[1] == 1);
    st_reset();
    cpu.gnu_compat = 1;
    st_put32(0x2000, 0x610110f5);
    rsn = m32r_run(&cpu, 2);
    CHECK(cpu.pc == 0x1054 && cpu.bpc == 0x2006);      /* what the GNU sim stores */
    st_reset();
    cpu.psw = 0x0041;
    st_put32(0x2000, 0x10f5c107);           /* trap #5 || addi r1,#7 */
    rsn = m32r_run(&cpu, 2);
    CHECK(cpu.pc == 0x1054 && cpu.bpc == 0x2004 && cpu.r[1] == 7 && cpu.psw == 0x4100 && cpu.icount == 2);
    /* API versions */
    st_reset();
    cpu.pc = 0x2468; cpu.psw = 0x0041;
    m32r_eit_trap(&cpu, 3);
    CHECK(cpu.pc == 0x104c && cpu.bpc == 0x246c);
    m32r_rte(&cpu);
    CHECK(cpu.pc == 0x246c && (cpu.psw & 0xff) == 0x41);
    cpu.pc = 0x2468; m32r_eit_rie(&cpu);
    CHECK(cpu.pc == 0x1020 && cpu.bpc == 0x2468);
    cpu.pc = 0x2468; m32r_eit_ae(&cpu);
    CHECK(cpu.pc == 0x1030 && cpu.bpc == 0x2468);
    cpu.pc = 0x2468; m32r_eit_ei(&cpu);
    CHECK(cpu.pc == 0x1080 && cpu.bpc == 0x2468);

    /* ---- SM switching through mvtc psw / RTE ---- */
    st_reset();
    cpu.r[15] = 0x6000; cpu.spu = 0x5000;   /* SM=0: R15 = SPI */
    cpu.r[0] = 0x0080;
    st_put32(0x2000, 0x10a0f000);           /* mvtc r0,psw || nop : SM <- 1 */
    st_put32(0x2004, 0x1192f000);           /* mvfc r1,spi || nop */
    st_put32(0x2008, 0x1293f000);           /* mvfc r2,spu || nop */
    rsn = m32r_run(&cpu, 3);
    CHECK(cpu.r[15] == 0x5000 && cpu.r[1] == 0x6000 && cpu.r[2] == 0x5000);
    CHECK(m32r_get_cr(&cpu, M32R_CR_SPI) == 0x6000 && m32r_get_cr(&cpu, M32R_CR_SPU) == 0x5000);
    cpu.psw = 0x0080;                       /* SM=1 now, BSM=0: RTE goes back to SPI */
    cpu.bpc = 0x2100;
    st_put32(0x200c, 0x10d6f000);
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.pc == 0x2100 && !(cpu.psw & M32R_PSW_SM) && cpu.r[15] == 0x6000 && cpu.spu == 0x5000);

    /* ---- MMIO callback: address, size, value, pc; stop when no callback ---- */
    st_reset();
    cpu.mmio = st_mmio;
    cpu.r[1] = 0x00ef0000; cpu.r[2] = 0x11223344;
    st_put32(0x2000, 0x2241f000);           /* st r2,@r1 || nop   (32-bit write) */
    st_put32(0x2004, 0xa2210006);           /* sth r2,@(6,r1) */
    st_put32(0x2008, 0xa3910009);           /* ldub r3,@(9,r1) */
    st_put32(0x200c, 0x24c1f000);           /* ld r4,@r1 || nop */
    rsn = m32r_run(&cpu, 4);
    CHECK(io.n == 4);
    CHECK(io.addr[0] == 0x00ef0000 && io.size[0] == 4 && io.wr[0] == 1 && io.val[0] == 0x11223344 && io.pc[0] == 0x2000);
    CHECK(io.addr[1] == 0x00ef0006 && io.size[1] == 2 && io.wr[1] == 1 && io.val[1] == 0x3344 && io.pc[1] == 0x2004);
    CHECK(io.addr[2] == 0x00ef0009 && io.size[2] == 1 && io.wr[2] == 0 && io.pc[2] == 0x2008 && cpu.r[3] == 0xd4);
    CHECK(io.addr[3] == 0x00ef0000 && io.size[3] == 4 && io.wr[3] == 0 && cpu.r[4] == 0xa1b2c3d4u);
    st_reset();                              /* no callback: run stops */
    cpu.r[1] = 0x00ef0000;
    st_put32(0x2000, 0x24c1f000);
    st_put32(0x2004, 0x60016102);
    rsn = m32r_run(&cpu, 10);
    CHECK(rsn == M32R_STOP_UNMAPPED && cpu.fault_addr == 0x00ef0000 && cpu.fault_pc == 0x2000 && cpu.pc == 0x2004);
    /* jump into unmapped memory */
    st_reset();
    cpu.r[1] = 0x00ef0000;
    st_put32(0x2000, 0x1fc1f000);           /* jmp r1 || nop */
    rsn = m32r_run(&cpu, 10);
    CHECK(rsn == M32R_STOP_UNMAPPED && cpu.pc == 0x00ef0000 && cpu.fault_kind == M32R_ACC_FETCH);

    /* ---- watch ranges ---- */
    st_reset();
    cpu.watch = st_watch;
    CHECK(m32r_watch_add(&cpu, 0x3004, 0x3007, M32R_WATCH_R | M32R_WATCH_W) == 0);
    CHECK(m32r_watch_add(&cpu, 0x2008, 0x200b, M32R_WATCH_X) == 1);
    cpu.r[1] = 0x3000; cpu.r[2] = 0xcafe1234;
    st_put32(0x3004, 0x01020304);
    st_put32(0x2000, 0x2241f000);           /* st r2,@r1 || nop      : 0x3000, outside the range */
    st_put32(0x2004, 0xa2210004);           /* st? no: sth r2,@(4,r1): inside, write */
    st_put32(0x2008, 0xa3c10004);           /* ld r3,@(4,r1)         : fetch watch + read watch */
    st_put32(0x200c, 0xa4910008);           /* ldub r4,@(8,r1)       : outside */
    rsn = m32r_run(&cpu, 4);
    CHECK(wt.n == 3);
    CHECK(wt.kind[0] == M32R_ACC_WRITE && wt.addr[0] == 0x3004 && wt.size[0] == 2 && wt.pc[0] == 0x2004 && wt.val[0] == 0x1234);
    CHECK(wt.kind[1] == M32R_ACC_FETCH && wt.addr[1] == 0x2008 && wt.size[1] == 4);
    CHECK(wt.kind[2] == M32R_ACC_READ && wt.addr[2] == 0x3004 && wt.size[2] == 4 && wt.pc[2] == 0x2008 && wt.val[2] == 0x12340304);
    CHECK(cpu.r[3] == 0x12340304);
    m32r_watch_clear(&cpu);
    cpu.pc = 0x2000; wt.n = 0;
    rsn = m32r_run(&cpu, 4);
    CHECK(wt.n == 0);
    /* 64 ranges can be registered, the 65th is refused */
    for (i = 0; i < 64; i++) CHECK(m32r_watch_add(&cpu, 0x4000 + 16u * (uint32_t)i, 0x4003 + 16u * (uint32_t)i, M32R_WATCH_W) == i);
    CHECK(m32r_watch_add(&cpu, 0x7000, 0x7003, M32R_WATCH_W) == -1);
    cpu.pc = 0x2000; cpu.r[1] = 0x4000 + 16 * 63; wt.n = 0;
    rsn = m32r_run(&cpu, 1);
    CHECK(wt.n == 1 && wt.addr[0] == 0x4000 + 16 * 63);

    /* ---- stop request from a callback; trace callback ---- */
    st_reset();
    cpu.trace = st_trace; st_ntrace = 0;
    st_put32(0x2000, 0x60016102);
    st_put32(0x2004, 0x7f00f000);           /* bra . || nop  (endless loop) */
    rsn = m32r_run(&cpu, 100);
    CHECK(rsn == M32R_STOP_COUNT && cpu.icount == 100 && cpu.pc == 0x2004);
    CHECK(st_ntrace == 2 + 98 * 2);         /* "bra || nop" reports both halves */
    m32r_request_stop(&cpu);
    rsn = m32r_run(&cpu, 100);
    CHECK(rsn == M32R_STOP_REQUEST && cpu.icount == 100);
    rsn = m32r_run(&cpu, 5);
    CHECK(rsn == M32R_STOP_COUNT && cpu.icount == 105);

    /* ---- reset ---- */
    st_reset();
    cpu.psw = 0xc1c1; cpu.r[15] = 0x5000; cpu.spi = 0x6000; cpu.evb = 0x1234;
    m32r_reset(&cpu);
    CHECK(cpu.pc == 0x7ffffff0u && (cpu.psw & 0xff) == 0 && cpu.r[15] == 0x6000 && cpu.evb == 0);

    /* ---- setpsw is an OR (documented deviation from the GNU sim) ---- */
    st_reset();
    cpu.psw = 0xc180;
    st_put32(0x2000, 0x7141f000);           /* setpsw #0x41 || nop */
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.psw == 0xc1c1);
    st_put32(0x2004, 0x7240f000);           /* clrpsw #0x40 || nop */
    rsn = m32r_run(&cpu, 1);
    CHECK(cpu.psw == 0xc181);

    /* ---- 0x80000000 / -1 does not crash ---- */
    st_reset();
    cpu.r[1] = 0x80000000u; cpu.r[2] = 0xffffffffu; cpu.r[3] = 0x80000000u;
    st_put32(0x2000, 0x90120000);           /* div r1,r2 */
    st_put32(0x2004, 0x93220000);           /* rem r3,r2 */
    rsn = m32r_run(&cpu, 2);
    CHECK(cpu.r[1] == 0x80000000u && cpu.r[3] == 0 && (cpu.unsure_mask & M32R_UNSURE_DIV_OVF));
    (void)rsn;

    printf("SELFTEST checks=%d failed=%d\n", st_count, st_fail);
    return st_fail != 0;
}

/* ------------------------------------------------------------------------ */
int main(int argc, char **argv)
{
    const char *pos[8];
    int npos = 0, i;
    uint32_t img_base = 0x2004b000u;
    int ncases = 3, per_batch = 400, max_batches = 1000;
    uint64_t budget = 4000;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--compat")) opt_compat = 1;
        else if (!strcmp(argv[i], "--operating")) opt_operating = 1;
        else if (!strcmp(argv[i], "--no-ae")) opt_noae = 1;
        else if (!strcmp(argv[i], "--quiet")) opt_quiet = 1;
        else if (!strcmp(argv[i], "--max") && i + 1 < argc) opt_max = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--cov") && i + 1 < argc) opt_cov = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) opt_out = argv[++i];
        else if (!strcmp(argv[i], "--final")) opt_final = 1;
        else if (!strcmp(argv[i], "--chunk") && i + 1 < argc) opt_chunk = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--stop-pc") && i + 1 < argc) opt_stop_pc = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc) rng_s ^= strtoull(argv[++i], NULL, 0) * 0x2545f4914f6cdd1dull;
        else if (!strcmp(argv[i], "--base") && i + 1 < argc) img_base = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--cases") && i + 1 < argc) ncases = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--per-batch") && i + 1 < argc) per_batch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--batches") && i + 1 < argc) max_batches = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--budget") && i + 1 < argc) budget = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--ram") && i + 1 < argc) {
            char *e;
            if (nramdef >= M32R_MAX_RAM) die("too many --ram", NULL);
            ramdef[nramdef].base = (uint32_t)strtoul(argv[++i], &e, 0);
            if (*e != ',') die("--ram BASE,SIZE", NULL);
            ramdef[nramdef].size = (uint32_t)strtoul(e + 1, NULL, 0);
            nramdef++;
        } else if (npos < 8) pos[npos++] = argv[i];
    }
    if (npos >= 3 && !strcmp(pos[0], "cmp")) return do_cmp(pos[1], pos[2]);
    if (npos >= 2 && !strcmp(pos[0], "run")) return do_run(pos[1]);
    if (npos >= 2 && !strcmp(pos[0], "bench")) return do_bench(pos[1]);
    if (npos >= 4 && !strcmp(pos[0], "fwscan")) return do_fwscan(pos[1], pos[2], pos[3], img_base, ncases, per_batch, max_batches, budget);
    if (npos >= 2 && !strcmp(pos[0], "loadtest")) return do_loadtest(pos[1]);
    if (npos >= 1 && !strcmp(pos[0], "selftest")) return do_selftest();
    fprintf(stderr, "usage: coretest cmp|run|bench|fwscan|loadtest|selftest ... (see the comment at the top of coretest.c)\n");
    return 2;
}
