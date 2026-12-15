/* ut_main.c - kernel unit tests in the M32R simulator: every assembly kernel against its C model
 * (yka_cmodel.c) on random and extreme inputs.  Prints one line per kernel: cases, mismatches. */
#include "yka.h"

extern int sim_write(int fd, const void *buf, int len);
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *a = d; const unsigned char *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int v, unsigned long n) { unsigned char *a = d; while (n--) *a++ = (unsigned char)v; return d; }

static char obuf[256];
static void out_s(const char *s) { int n = 0; while (s[n]) n++; sim_write(1, s, n); }
static void out_i(int v)
{
    char t[12]; int n = 0, k = 0; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    if (v < 0) obuf[k++] = '-';
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n) obuf[k++] = t[--n];
    sim_write(1, obuf, k);
}

static yk_u32 seed = 12345;
static yk_u32 rnd(void) { seed = seed * 1664525u + 1013904223u; return seed >> 8; }
static int rr(int lo, int hi) { return lo + (int)(rnd() % (yk_u32)(hi - lo + 1)); }

/* value generator with a "mode": 0 random, 1 all max, 2 all min, 3 mixed extremes */
static int mode;
static int val8(void) { return mode == 1 ? 255 : mode == 2 ? 0 : mode == 3 ? (rnd() & 1) * 255 : rr(0, 255); }
static int wt8(void) { return mode == 1 ? 127 : mode == 2 ? -128 : mode == 3 ? ((rnd() & 1) ? 127 : -128) : rr(-128, 127); }
static yk_u32 word(void) { return (yk_u32)val8() | ((yk_u32)val8() << 23); }

/* record header with |lane sum| bound; M, sh random (or extreme) */
static void mkhdr(yk_u32 *R, yk_s32 sum_abs_w, int ofs)
{
    yk_s32 lim = (1 << 22) - 1 - 255 * sum_abs_w, b;
    yk_u32 lo, hi, a, lo2;
    int M = mode == 1 ? 32767 : mode == 2 ? 1 : rr(1, 32767), sh = rr(0, 20);
    if (lim < 0) lim = 0;
    b = rr(-lim, lim) / (mode == 0 ? (int)(1 + (rnd() & 255)) : 1);
    lo = (yk_u32)b << 23; hi = (yk_u32)(b >> 9); a = (yk_u32)(b + (1 << 22)); lo2 = lo + a;
    hi += (lo2 < lo) + ((b + (1 << 22)) < 0 ? 0xffffffffu : 0u);
    R[0] = hi; R[1] = lo2; R[2] = (yk_u32)M; R[3] = (yk_u32)sh;
    R[4] = (yk_u32)((ofs << sh) - 64 * M); R[5] = (yk_u32)(ofs << sh);
}

#define BUF 9000
static yk_u32 bin[BUF], brec[BUF], bo1[BUF], bo2[BUF], br0[BUF], br1[BUF], br2[BUF];
static yk_u8 img[3][700];

static int cmpbuf(const yk_u32 *a, const yk_u32 *b, int n)
{
    int i, bad = 0;
    for (i = 0; i < n; i++) bad += a[i] != b[i];
    return bad;
}

static void report(const char *name, int cases, int bad)
{
    out_s(name); out_s(": cases "); out_i(cases); out_s(" mismatching cases "); out_i(bad); out_s("\n");
}

static void t_pw(int ci, void (*fn)(const yka_pw_t *), const char *name, int n)
{
    int k, bad = 0;
    for (k = 0; k < n; k++) {
        yka_pw_t p;
        int h, nr, co, o, i, rs = 6 + ci / 2, cs;
        mode = k < 8 ? k & 3 : rnd() % 8 == 0 ? (int)(rnd() % 4) : 0;
        h = k % 5 == 0 ? rr(1, 3) : rr(1, 41); nr = rr(1, 2); co = rr(1, 8); if (k % 7 == 0) co = 6;
        cs = 4 * (4 * (h + 2) + rr(0, 3));
        if (h * nr * ci > BUF || co * rs > BUF || co * cs / 4 > BUF) { k--; continue; }
        for (i = 0; i < h * nr * ci; i++) bin[i] = word();
        for (o = 0; o < co; o++) {
            yk_u32 *R = brec + o * rs;
            yk_s32 sa = 0;
            for (i = 0; i < ci / 2; i++) {
                int w0 = wt8(), w1 = wt8();
                R[6 + i] = ((yk_u32)w0 << 16) | ((yk_u32)w1 & 0xffff);
                sa += (w0 < 0 ? -w0 : w0) + (w1 < 0 ? -w1 : w1);
            }
            mkhdr(R, sa, 128);
        }
        for (i = 0; i < BUF; i++) bo1[i] = bo2[i] = 0xdeadbeef;
        p.in = bin; p.rec = brec; p.h = h; p.nrows = nr; p.co = co; p.cstride = cs; p.oddfix = rnd() & 1;
        p.out = bo1 + 2; yka_pw_c(&p, ci);
        p.out = bo2 + 2; fn(&p);
        bad += cmpbuf(bo1, bo2, BUF) != 0;
    }
    report(name, n, bad);
}

static void t_dw(int C, int relu, void (*fn)(const yka_dw_t *), const char *name, int n)
{
    int k, bad = 0;
    for (k = 0; k < n; k++) {
        yka_dw_t p;
        int h, c, o, i, seg, j;
        yk_u32 *rows[3];
        mode = k < 8 ? k & 3 : rnd() % 8 == 0 ? (int)(rnd() % 4) : 0;
        h = k % 5 == 0 ? rr(1, 3) : rr(1, 41); c = rr(1, C); seg = h + 2;
        if (c * 4 * seg + 8 > BUF || h * C > BUF) { k--; continue; }
        rows[0] = br0; rows[1] = br1; rows[2] = br2;
        for (j = 0; j < 3; j++) {
            int pad = rnd() % 4 == 0;          /* pad-type row: one segment re-read for every channel */
            for (i = 0; i < c * 4 * seg; i++) rows[j][i] = word();
            if (j == 0) { p.r0 = br0; p.s0 = pad ? -4 * seg : 12 * seg; }
            if (j == 1) { p.r1 = br1; p.s1 = pad ? -4 * seg : 12 * seg; }
            if (j == 2) { p.r2 = br2; p.s2 = pad ? -4 * seg : 12 * seg; }
        }
        for (o = 0; o < c; o++) {
            yk_u32 *R = brec + o * 12;
            int t[10]; yk_s32 sa = 0;
            for (i = 0; i < 9; i++) { t[i] = wt8(); sa += t[i] < 0 ? -t[i] : t[i]; }
            t[9] = 0;
            for (i = 0; i < 10; i += 2) R[6 + i / 2] = ((yk_u32)t[i] << 16) | ((yk_u32)t[i + 1] & 0xffff);
            R[11] = 0;
            mkhdr(R, sa, relu ? 0 : 128);
        }
        for (i = 0; i < BUF; i++) bo1[i] = bo2[i] = 0xdeadbeef;
        p.rec = brec; p.h = h; p.c = c; p.span = h * C * 4;
        p.out = bo1 + 2; yka_dw_c(&p, relu);         /* model writes [x][c] with stride c: use C */
        {   /* the model uses p->c as the stride; rerun with stride C by emulation */
            yka_dw_t q = p; int x, ch;
            for (i = 0; i < BUF; i++) bo1[i] = 0xdeadbeef;
            q.out = bo2; q.c = c;
            for (i = 0; i < BUF; i++) bo2[i] = 0;
            yka_dw_c(&q, relu);
            for (x = 0; x < h; x++) for (ch = 0; ch < c; ch++) bo1[2 + x * C + ch] = bo2[x * c + ch];
        }
        for (i = 0; i < BUF; i++) bo2[i] = 0xdeadbeef;
        p.out = bo2 + 2; fn(&p);
        bad += cmpbuf(bo1, bo2, BUF) != 0;
    }
    report(name, n, bad);
}

static void t_conv0(int n)
{
    int k, bad = 0;
    for (k = 0; k < n; k++) {
        yka_c0_t p;
        int h, o, i, j;
        mode = k < 8 ? k & 3 : rnd() % 8 == 0 ? (int)(rnd() % 4) : 0;
        h = k % 5 == 0 ? rr(1, 3) : rr(1, 160);
        for (j = 0; j < 3; j++) for (i = 0; i < 4 * h + 8; i++) img[j][i] = (yk_u8)val8();
        for (o = 0; o < 16; o++) {
            yk_u32 *R = brec + o * 12;
            int t[10]; yk_s32 sa = 0;
            for (i = 0; i < 9; i++) { t[i] = wt8(); sa += t[i] < 0 ? -t[i] : t[i]; }
            t[9] = 0;
            for (i = 0; i < 10; i += 2) R[6 + i / 2] = ((yk_u32)t[i] << 16) | ((yk_u32)t[i + 1] & 0xffff);
            R[11] = 0;
            mkhdr(R, sa, 0);
        }
        for (i = 0; i < BUF; i++) bo1[i] = bo2[i] = 0xdeadbeef;
        p.r0 = img[0] + 4; p.r1 = img[1] + 4; p.r2 = img[2] + 4; p.rec = brec; p.h = h;
        p.out = bo1 + 2; yka_conv0_c(&p);
        p.out = bo2 + 2; yka_conv0(&p);
        bad += cmpbuf(bo1, bo2, BUF) != 0;
    }
    report("conv0", n, bad);
}

static void t_pool(int n)
{
    int k, bad = 0;
    for (k = 0; k < n; k++) {
        yka_pool_t p;
        int ho, c, i;
        mode = k < 8 ? k & 3 : rnd() % 8 == 0 ? (int)(rnd() % 4) : 0;
        ho = rr(1, 20); c = rr(1, 64);
        if (2 * ho * c > BUF / 2) { k--; continue; }
        for (i = 0; i < 2 * ho * c; i++) { br0[i] = word(); br1[i] = word(); }
        for (i = 0; i < BUF; i++) bo1[i] = bo2[i] = 0xdeadbeef;
        p.r0 = br0; p.r1 = br1; p.hout = ho; p.c = c;
        p.out = bo1 + 2; yka_pool_c(&p);
        p.out = bo2 + 2; yka_pool(&p);
        bad += cmpbuf(bo1, bo2, BUF) != 0;
    }
    report("pool", n, bad);
}

static void t_upadd(int n)
{
    int k, bad = 0;
    for (k = 0; k < n; k++) {
        yka_up_t p;
        int h, c, i;
        mode = k < 8 ? k & 3 : rnd() % 8 == 0 ? (int)(rnd() % 4) : 0;
        h = 2 * rr(1, 20); c = rr(1, 64);
        if (h * c > BUF) { k--; continue; }
        for (i = 0; i < h * c; i++) br0[i] = word();
        for (i = 0; i < h / 2 * c; i++) br1[i] = word();
        for (i = 0; i < c; i++) {
            int ma = mode == 1 ? 16384 : mode == 2 ? 0 : rr(0, 16384), mb = mode == 1 ? 16384 : rr(0, 16384);
            brec[i] = ((yk_u32)mb << 16) | (yk_u32)ma;
        }
        p.S = rr(1, 22);
        for (i = 0; i < h * c; i++) { bo1[i] = br0[i]; bo2[i] = br0[i]; }
        p.coarse = br1; p.rec = brec; p.h = h; p.c = c;
        p.skip = bo1; yka_upadd_c(&p);
        p.skip = bo2; yka_upadd(&p);
        bad += cmpbuf(bo1, bo2, h * c) != 0;
    }
    report("upadd", n, bad);
}

static yk_u16 lut1[256], lut2[256];
static void t_dscan(int n)
{
    int k, bad = 0;
    for (k = 0; k < n; k++) {
        int nc = rr(0, 400), i, n1, n2;
        yk_s32 thr;
        yk_u8 *m = (yk_u8 *)bin;
        for (i = 0; i < 256; i++) { lut1[i] = (yk_u16)rr(0, 32767); lut2[i] = (yk_u16)rr(0, 32767); }
        for (i = 0; i < 6 * nc; i++) m[i] = (yk_u8)rr(0, 255);
        thr = k % 4 == 0 ? 0 : (yk_s32)rr(0, 32767) * rr(0, 32767);
        n1 = yka_dscan_c(m, nc, lut1, lut2, thr, bo1);
        n2 = yka_dscan(m, nc, lut1, lut2, thr, bo2);
        bad += n1 != n2 || cmpbuf(bo1, bo2, n1);
    }
    report("dscan", n, bad);
}

int main(void)
{
    t_pw(16, yka_pw16, "pw16", 150);
    t_pw(32, yka_pw32, "pw32", 120);
    t_pw(64, yka_pw64, "pw64", 80);
    t_dw(16, 1, yka_dwr16, "dwr16", 150);
    t_dw(32, 1, yka_dwr32, "dwr32", 120);
    t_dw(64, 1, yka_dwr64, "dwr64", 80);
    t_dw(6, 0, yka_dwl6, "dwl6", 150);
    t_conv0(120);
    t_pool(150);
    t_upadd(150);
    t_dscan(150);
    out_s("done\n");
    return 0;
}
