/* trcost.c - cycle model from an M32R simulator instruction trace.
 *
 *   m32r-elf-run --trace-insn prog.elf 2>&1 | trcost prog.nm > report.txt
 *
 * prog.nm is `m32r-elf-nm -n prog.elf`.  The analyser rebuilds the register file from the
 * "gr <- value" effects of the trace, so it knows the address of every load and store.  With that
 * it applies the measured camera costs (see README.txt, "cost model"):
 *   - every instruction 1 cycle; MUL 3; MACWHI/MACWLO/MULWHI/MULWLO 1.79; DIV/REM 37 (manual);
 *   - taken branch / jump / call: 3 cycles (any PC discontinuity);
 *   - load-use: +2 if the next instruction reads the loaded register, else +1 if the one after;
 *   - D-cache: set-associative LRU, 16-byte lines, read-allocate, write-through no-allocate;
 *     a load miss costs +24 cycles (4 words at the measured 7 cycles/word streaming rate, minus
 *     the 4 cycles of the loads themselves);  three cache sizes are simulated side by side;
 *   - stores: two variants, 1 cycle (write buffer hides SDRAM) or the measured ST 7.9 / STB,STH 7.2.
 * Instructions are attributed to the function (from prog.nm) and to the network op: the driver
 * calls prof_mark(op) before each yunet_step (op -1 = yunet_start, 1000 = end of detection).
 * Only instructions between the first mark and mark 1000, outside main and prof_mark, count. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NSYM 4096
#define NB 64
#define NCC 3
typedef unsigned int u32;

static struct { u32 a; char n[64]; } sym[NSYM];
static int nsym;
static const char *fname(u32 pc, int *idx)
{
    int lo = 0, hi = nsym - 1, m;
    if (!nsym || pc < sym[0].a) { *idx = -1; return "?"; }
    while (lo < hi) { m = (lo + hi + 1) / 2; if (sym[m].a <= pc) lo = m; else hi = m - 1; }
    *idx = lo;
    return sym[lo].n;
}

/* cache */
static const int CC_SIZE[NCC] = { 8192, 16384, 32768 }, CC_WAYS[NCC] = { 2, 4, 4 };
#define LINE 16
#define MISS_EXTRA 24.0
static u32 *ctag[NCC], *cage[NCC];
static u32 tick;
static int cache_load(int k, u32 addr)
{
    int sets = CC_SIZE[k] / LINE / CC_WAYS[k], w, W = CC_WAYS[k], old = 0;
    u32 line = addr / LINE, set = line % sets, *t = ctag[k] + set * W, *g = cage[k] + set * W;
    for (w = 0; w < W; w++) if (t[w] == line + 1) { g[w] = ++tick; return 0; }
    for (w = 1; w < W; w++) if (g[w] < g[old]) old = w;
    t[old] = line + 1; g[old] = ++tick;
    return 1;
}

typedef struct { double n, cyc, stall, br, miss[NCC], st, stb; } acc_t;
static acc_t byfn[NSYM], byop[NB], tot;
static void add(acc_t *a, double cyc, double stall, double br, const int *miss, int st, int stb)
{
    int k;
    a->n += 1; a->cyc += cyc; a->stall += stall; a->br += br; a->st += st; a->stb += stb;
    for (k = 0; k < NCC; k++) a->miss[k] += miss[k];
}

static int regno(const char *t, int n)
{
    if (n == 2 && t[0] == 'f' && t[1] == 'p') return 13;
    if (n == 2 && t[0] == 'l' && t[1] == 'r') return 14;
    if (n == 2 && t[0] == 's' && t[1] == 'p') return 15;
    if (t[0] == 'r' && n >= 2 && n <= 3 && t[1] >= '0' && t[1] <= '9') {
        int v = atoi(t + 1);
        if (v < 16 && (n == 2 || (t[2] >= '0' && t[2] <= '9'))) return v;
    }
    return -1;
}

/* instruction info */
typedef struct {
    u32 pc; char mn[16]; int regs[4], nr;   /* register tokens in operand order */
    int pure_dest;                         /* first register is written only */
    int load_dest;                         /* register loaded from memory, -1 */
    double cost;
} ins_t;

static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

int main(int argc, char **argv)
{
    static char line[1024];
    FILE *f;
    u32 reg[16] = { 0 };
    int k, active = 0, curop = 0, markidx = -1, have_prev = 0, excl_main = -1;
    u32 markpc = 0;
    /* pending stall bookkeeping: loaded register of the previous and the one before */
    int ld1 = -1, ld2 = -1;
    ins_t prev;
    int prev_fn = -1, prev_op = 0, prev_active = 0;
    double prev_stall = 0;
    int prev_miss[NCC] = { 0 }, prev_st = 0, prev_stb = 0;
    double stcost_hi_st = 7.9, stcost_hi_stb = 7.2;
    if (argc < 2) { fprintf(stderr, "usage: trcost prog.nm < trace\n"); return 1; }
    f = fopen(argv[1], "r");
    if (!f) { perror(argv[1]); return 1; }
    while (fgets(line, sizeof line, f) && nsym < NSYM) {
        u32 a; char ty, nm[256];
        if (sscanf(line, "%x %c %255s", &a, &ty, nm) == 3 && (ty == 'T' || ty == 't')) {
            sym[nsym].a = a; strncpy(sym[nsym].n, nm, 63); nsym++;
        }
    }
    fclose(f);
    for (k = 0; k < nsym; k++) {
        if (!strcmp(sym[k].n, "prof_mark")) { markpc = sym[k].a; markidx = k; }
        if (!strcmp(sym[k].n, "main")) excl_main = k;
    }
    for (k = 0; k < NCC; k++) {
        ctag[k] = calloc(CC_SIZE[k] / LINE, 4); cage[k] = calloc(CC_SIZE[k] / LINE, 4);
    }
    memset(&prev, 0, sizeof prev);
    while (fgets(line, sizeof line, stdin)) {
        ins_t I;
        char *p, *e, *ops, *eff;
        int fi, miss[NCC] = { 0 }, st = 0, stb = 0, i, nreg = 0;
        u32 vals[4]; int nv = 0;
        if (line[0] != '0' || line[1] != 'x') continue;
        I.pc = (u32)strtoul(line, &p, 16);
        while (*p == ' ') p++;
        /* mnemonic */
        for (i = 0; *p && *p != ' ' && i < 15; i++) I.mn[i] = *p++;
        I.mn[i] = 0;
        while (*p == ' ') p++;
        ops = p;
        /* end of operands: " -" followed by space or end */
        e = ops;
        while (*e && !(e[0] == ' ' && e[1] == '-' && (e[2] == ' ' || e[2] == '\n' || e[2] == 0))) e++;
        eff = *e ? e + 2 : e;
        /* register tokens of the operands */
        I.nr = 0;
        {
            char *q = ops;
            while (q < e) {
                if ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9')) {
                    char *s = q; int r;
                    while (q < e && ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == 'x')) q++;
                    r = regno(s, (int)(q - s));
                    if (r >= 0 && I.nr < 4 && !(s > ops && s[-1] == '#')) I.regs[I.nr++] = r;
                } else q++;
            }
        }
        /* effects: gr values */
        for (p = eff; (p = strstr(p, "gr <- ")) != 0 && nv < 4; ) { p += 6; vals[nv++] = (u32)strtoul(p, &p, 16); }
        /* classify */
        I.load_dest = -1;
        I.pure_dest = 0;
        I.cost = 1;
        if (!strcmp(I.mn, "ld") || !strcmp(I.mn, "ldb") || !strcmp(I.mn, "ldub") || !strcmp(I.mn, "ldh") || !strcmp(I.mn, "lduh")) {
            I.pure_dest = 1; if (I.nr) I.load_dest = I.regs[0];
        } else if (starts(I.mn, "ldi") || !strcmp(I.mn, "ld24") || !strcmp(I.mn, "seth") || !strcmp(I.mn, "mv") ||
                   starts(I.mn, "mvfac") || !strcmp(I.mn, "mvfc") || !strcmp(I.mn, "neg") || !strcmp(I.mn, "not") ||
                   (strlen(I.mn) > 1 && I.mn[strlen(I.mn) - 1] == '3'))
            I.pure_dest = 1;
        if (!strcmp(I.mn, "mul")) I.cost = 3;
        else if (starts(I.mn, "macw") || starts(I.mn, "mulw")) I.cost = 1.79;
        else if (starts(I.mn, "div") || starts(I.mn, "rem")) I.cost = 37;
        (void)nreg;

        /* attribution: function and op */
        fname(I.pc, &fi);
        if (I.pc == markpc) {
            int v = (int)reg[0];
            if (v == 1000) active = 0;
            else { active = 1; curop = v + 1; if (curop < 0) curop = 0; if (curop >= NB) curop = NB - 1; }
        }

        /* finish the previous instruction: taken-branch penalty known now */
        if (have_prev) {
            double br = 0, c;
            if (I.pc != prev.pc + 2 && I.pc != prev.pc + 4) br = 2;
            c = prev.cost + br;
            if (prev_active && prev_fn != markidx && prev_fn != excl_main) {
                add(&tot, c, prev_stall, br, prev_miss, prev_st, prev_stb);
                if (prev_fn >= 0) add(&byfn[prev_fn], c, prev_stall, br, prev_miss, prev_st, prev_stb);
                add(&byop[prev_op], c, prev_stall, br, prev_miss, prev_st, prev_stb);
            }
        }

        /* load-use stall of this instruction */
        {
            double stall = 0;
            int first = I.pure_dest ? 1 : 0;
            for (i = first; i < I.nr; i++) {
                if (ld1 >= 0 && I.regs[i] == ld1) stall = 2 > stall ? 2 : stall;
                else if (ld2 >= 0 && I.regs[i] == ld2) stall = stall > 1 ? stall : 1;
            }
            prev_stall = stall;
            I.cost += stall;
        }

        /* memory address */
        {
            char *at = memchr(ops, '@', (size_t)(e - ops));
            int isld = I.load_dest >= 0, isst = !strcmp(I.mn, "st") || !strcmp(I.mn, "stb") || !strcmp(I.mn, "sth");
            if (at && (isld || isst)) {
                u32 addr = 0; int b;
                char *q = at + 1;
                if (*q == '(') {
                    long d = strtol(q + 1, &q, 0);
                    while (*q == ',' || *q == ' ') q++;
                    b = regno(q, 2) >= 0 ? regno(q, 2) : regno(q, 3);
                    addr = reg[b < 0 ? 0 : b] + (u32)d;
                } else if (*q == '+' || *q == '-') {
                    int sgn = *q == '+' ? 4 : -4;
                    b = I.regs[I.nr - 1];
                    addr = reg[b] + (u32)sgn;
                } else {
                    b = I.regs[I.nr - 1];
                    addr = reg[b];
                }
                if (isld) for (k = 0; k < NCC; k++) miss[k] = cache_load(k, addr);
                if (isst) { if (!strcmp(I.mn, "st")) st = 1; else stb = 1; }
            }
        }
        prev_miss[0] = miss[0]; prev_miss[1] = miss[1]; prev_miss[2] = miss[2];
        prev_st = st; prev_stb = stb;

        /* register writes */
        if (nv) {
            if (!strcmp(I.mn, "jl") || starts(I.mn, "bl")) reg[14] = vals[0];
            else if (!strcmp(I.mn, "trap")) reg[0] = vals[0];
            else if ((!strcmp(I.mn, "st") || !strcmp(I.mn, "stb") || !strcmp(I.mn, "sth")) && I.nr) reg[I.regs[I.nr - 1]] = vals[0];
            else {
                if (I.nr) reg[I.regs[0]] = vals[0];
                if (nv > 1 && I.nr > 1) reg[I.regs[I.nr - 1]] = vals[1];
            }
        }
        ld2 = ld1; ld1 = I.load_dest;
        prev = I; prev_fn = fi; prev_op = curop; prev_active = active; have_prev = 1;
    }
    /* report */
    printf("# cycles: base = class costs + taken branches + load-use stalls; +miss = cache %dK/%dK/%dK; +st = measured store costs\n",
           CC_SIZE[0] / 1024, CC_SIZE[1] / 1024, CC_SIZE[2] / 1024);
    printf("%-22s %10s %12s %10s %10s %10s %10s %10s %10s %10s\n", "bucket", "insns", "base_cyc", "stall", "brpen",
           "miss8K", "miss16K", "miss32K", "st", "stb_sth");
#define ROW(name, a) printf("%-22s %10.0f %12.0f %10.0f %10.0f %10.0f %10.0f %10.0f %10.0f %10.0f\n", name, (a).n, (a).cyc, (a).stall, (a).br, (a).miss[0], (a).miss[1], (a).miss[2], (a).st, (a).stb)
    for (k = 0; k < nsym; k++) if (byfn[k].n) ROW(sym[k].n, byfn[k]);
    for (k = 0; k < NB; k++) if (byop[k].n) { char b[32]; sprintf(b, k ? "op%02d" : "op_start", k - 1); ROW(b, byop[k]); }
    ROW("TOTAL", tot);
    {
        double c0 = tot.cyc, sx = tot.st * (stcost_hi_st - 1) + tot.stb * (stcost_hi_stb - 1);
        printf("# TOTAL cycles: no-miss %.0f | +miss 8K %.0f 16K %.0f 32K %.0f | with measured stores add %.0f\n",
               c0, c0 + MISS_EXTRA * tot.miss[0], c0 + MISS_EXTRA * tot.miss[1], c0 + MISS_EXTRA * tot.miss[2], sx);
    }
    return 0;
}
