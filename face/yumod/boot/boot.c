/* stage 1 (FACEDET.BIN, small: the firmware loader reads it in one go): reads the detector module
   /ATA1/YUMOD.BIN in 4 KB chunks to S2_ADDR, checks it, logs every step to /ATA1/FDLOADn.TXT, starts it. */
#include "../../fdload/mod.h"
extern u32 fw3(u32 fn, u32 a, u32 b, u32 c);
#define FOPEN(p)        (int)fw3(0x20116734u, (u32)(p), 0, 0)
#define FREAD(h, b, n)  (int)fw3(0x20116b1cu, (u32)(h), (u32)(b), (u32)(n))
#define FCREATE(p)      (int)fw3(0x20117a04u, (u32)(p), 2, 0)
#define FWRITE(h, b, n) fw3(0x20116c68u, (u32)(h), (u32)(b), (u32)(n))
#define FCLOSE(h)       fw3(0x201169fcu, (u32)(h), 0, 0)
#define MCCR            (*(volatile u32 *)0xfffffffcu)
#define S2_ADDR  (FD_ADDR + 0x2000u)
#define S2_MAX   (FD_MAX - 0x2000u)

static char log[1024];
static int nlog;
static u32 s2_pass, s2_bg, s2_merge;
static void ps(const char *s) { while (*s && nlog < (int)sizeof log - 1) log[nlog++] = *s++; }
static void pi(int v)
{
    char t[12]; int n = 0; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    if (v < 0) ps("-");
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n && nlog < (int)sizeof log - 1) log[nlog++] = t[--n];
}
static void px(u32 v)
{
    int i;
    for (i = 28; i >= 0; i -= 4) if (nlog < (int)sizeof log - 1) log[nlog++] = "0123456789abcdef"[(v >> i) & 15];
}
static int fail;
static void wlog(void)
{
    static char p[20];
    const char *src = fail ? "/ATA1/FDFAIL0.TXT" : "/ATA1/FDLOAD0.TXT";
    int i, h;
    for (i = 0; src[i]; i++) p[i] = src[i];
    p[i] = 0;
    for (i = 0; i < 10; i++) {
        p[12] = (char)('0' + i);
        if (!fail && i > 0) break;                   /* success: one log file only */
        h = FOPEN(p);
        if (h >= 0) { FCLOSE(h); continue; }
        h = FCREATE(p);
        if (h < 0) return;
        FWRITE(h, log, (u32)nlog);
        FCLOSE(h);
        break;
    }
    nlog = 0;
}

static int hdr_ok(volatile struct fd_hdr *H, u32 tot)
{
    return !(tot < 64 || H->magic != FD_MAGIC || (H->ver != 1 && H->ver != 2) || H->size != tot || (tot & 3) ||
             H->size + H->bss > S2_MAX || H->init - S2_ADDR >= H->size || H->pass - S2_ADDR >= H->size ||
             (H->ver == 2 && (H->bg - S2_ADDR >= H->size || H->merge - S2_ADDR >= H->size)));
}
static int valid(volatile struct fd_hdr *H, u32 tot)
{
    u32 *w, *e, a = 0, b = 0;
    if (!hdr_ok(H, tot)) return 0;
    for (w = (u32 *)(S2_ADDR + 32), e = (u32 *)(S2_ADDR + H->size); w < e; w++) { a += *w; b += a; }
    return a == H->sum_a && b == H->sum_b;
}

int boot_init(void)
{
    volatile struct fd_hdr *H = (volatile struct fd_hdr *)S2_ADDR;
    u32 *w, *e, a = 0, b = 0, i, tot = 0;
    int h, n, chunks = 0, firstshort = -1, r;
    s2_pass = 0; s2_bg = 0; s2_merge = 0; fail = 1;
    if (valid(H, H->size)) {                  /* still in memory from an earlier start: no 90 KB read */
        ps("stage 2 already in memory\n");
        goto start;
    }
    ps("stage1: open YUMOD.BIN ");
    h = FOPEN("/ATA1/YUMOD.BIN");
    pi(h); ps("\n");
    if (h == -1) { wlog(); return -1; }
    for (;;) {
        u32 want = S2_MAX - tot;
        if (want > 4096) want = 4096;
        if (!want) break;
        n = FREAD(h, S2_ADDR + tot, want);
        chunks++;
        if (n < 0) { ps("read error at "); pi((int)tot); ps("\n"); break; }
        tot += (u32)n;
        if ((u32)n < want) { firstshort = n; break; }
    }
    FCLOSE(h);
    ps("read "); pi((int)tot); ps(" bytes in "); pi(chunks); ps(" chunks, last "); pi(firstshort); ps("\n");
    ps("hdr magic "); px(H->magic); ps(" ver "); pi((int)H->ver); ps(" size "); pi((int)H->size);
    ps(" bss "); pi((int)H->bss); ps(" init "); px(H->init); ps(" pass "); px(H->pass); ps("\n");
    if (!hdr_ok(H, tot)) { ps("header check FAILED\n"); wlog(); return -1; }
    for (w = (u32 *)(S2_ADDR + 32), e = (u32 *)(S2_ADDR + H->size); w < e; w++) { a += *w; b += a; }
    ps("sums "); px(a); ps(" "); px(b); ps(" expected "); px(H->sum_a); ps(" "); px(H->sum_b); ps("\n");
    if (a != H->sum_a || b != H->sum_b) { ps("sum check FAILED\n"); wlog(); return -1; }
start:
    for (i = H->size; i < H->size + H->bss; i += 4) *(volatile u32 *)(S2_ADDR + i) = 0;
#ifndef SIM                                  /* the gdb simulator has no readable MCCR */
    if (MCCR & 1) MCCR = 0x101;
#endif
    fail = 0;
    ps("calling stage 2 init\n");
    wlog();
    r = ((int (*)(void))H->init)();
    if (r) fail = 1;
    ps("stage 2 init returned "); pi(r); ps("\n");
    wlog();
    if (r) return r;
    s2_pass = H->pass;
    if (H->ver == 2) { s2_bg = H->bg; s2_merge = H->merge; }
    return 0;
}

u32 boot_bg(void) { return s2_bg ? ((u32 (*)(void))s2_bg)() : 0; }
void boot_merge(u32 arr) { if (s2_merge) ((void (*)(u32))s2_merge)(arr); }

u32 boot_pass(u32 ctx, u32 hits, u32 stop, u32 passp)
{
    return ((u32 (*)(u32, u32, u32, u32))s2_pass)(ctx, hits, stop, passp);
}
