/* Face detector loader (in the firmware image).  At every face-mode start (call of FUN_202cab5c in
   FUN_202cac60) it reads /ATA1/FACEDET.BIN into the stock classifier buffer, checks it, invalidates the
   instruction cache (as the firmware's own loader FUN_201039f0 does) and calls its init.  If anything is
   wrong it runs the stock setup, so the camera behaves exactly as before.
   Crash guard: before the first use it writes FACEDET.TRY; after 50 completed passes it writes FACEDET.OK.
   TRY without OK = an earlier attempt crashed -> stock detector until the files are removed.
   FACEDET.OFF on the card = stock detector. */
#include "mod.h"
extern u32 fw3(u32 fn, u32 a, u32 b, u32 c);
#define FOPEN(p)        (int)fw3(0x20116734u, (u32)(p), 0, 0)
#define FREAD(h, b, n)  (int)fw3(0x20116b1cu, (u32)(h), (u32)(b), (u32)(n))
#define FCREATE(p)      (int)fw3(0x20117a04u, (u32)(p), 2, 0)
#define FCLOSE(h)       fw3(0x201169fcu, (u32)(h), 0, 0)
#define STOCK_SETUP()   fw3(0x202cab5cu, 0, 0, 0)
#define MCCR            (*(volatile u32 *)0xfffffffcu)

u32 fd_active;                               /* read by the pass stub */
static u32 npass, ok_written;

static __attribute__((noinline)) int exists(const char *p)
{
    int h = FOPEN(p);
    if (h == -1) return 0;
    FCLOSE(h);
    return 1;
}
static __attribute__((noinline)) void touch(const char *p)
{
    if (!exists(p)) FCLOSE(FCREATE(p));
}

static int load(void)
{
    volatile struct fd_hdr *H = (volatile struct fd_hdr *)FD_ADDR;
    u32 *w, *e, a = 0, b = 0, i;
    int h, n;
    if (exists("/ATA1/FACEDET.OFF")) return -1;
    h = FOPEN("/ATA1/FACEDET.BIN");
    if (h == -1) return -1;
    n = FREAD(h, FD_ADDR, FD_MAX);
    FCLOSE(h);
    if (n < 64 || H->magic != FD_MAGIC || (H->ver != 1 && H->ver != 2) || H->size != (u32)n || (n & 3) ||
        H->size + H->bss > FD_MAX || H->init - FD_ADDR >= H->size || H->pass - FD_ADDR >= H->size ||
        (H->ver == 2 && (H->bg - FD_ADDR >= H->size || H->merge - FD_ADDR >= H->size)))
        return -1;
    for (w = (u32 *)(FD_ADDR + 32), e = (u32 *)(FD_ADDR + H->size); w < e; w++) { a += *w; b += a; }
    if (a != H->sum_a || b != H->sum_b) return -1;
    for (i = H->size; i < H->size + H->bss; i += 4) *(volatile u32 *)(FD_ADDR + i) = 0;
#ifndef SIM                                  /* the gdb simulator has no readable MCCR */
    if (MCCR & 1) MCCR = 0x101;              /* invalidate I-cache, exactly like FUN_201039f0 */
#endif
    if (!exists("/ATA1/FACEDET.OK")) {
        if (exists("/ATA1/FACEDET.TRY")) return -1;
        touch("/ATA1/FACEDET.TRY");
    }
    return ((int (*)(void))H->init)();
}

/* replaces the call of FUN_202cab5c in FUN_202cac60; firmware result convention: 0 ok, else error */
u32 fd_setup(void)
{
    fd_active = 0;
    if (load() == 0) { fd_active = 1; npass = 0; return 0; }
    return STOCK_SETUP();
}

/* called by the pass stub when fd_active */
u32 fd_pass(u32 ctx, u32 hits, u32 stop, u32 passp)
{
    u32 r = ((u32 (*)(u32, u32, u32, u32))((volatile struct fd_hdr *)FD_ADDR)->pass)(ctx, hits, stop, passp);
    if (!ok_written && ++npass >= 50) { touch("/ATA1/FACEDET.OK"); ok_written = 1; }
    return r;
}

/* replaces the call of FUN_202cd2d4 (returns &face_mode) at the start of FUN_202ccc40, which starts the face
   task in mode 1 (hardware face detector: "face priority"), 2 (software detector path, FUN_202ca480) or
   3.  v13: face priority stays on the hardware detector (hybrid mode, see fd_hwstart); only with
   FACEDET.SW on the card it runs the software path, where the module replaces the stock detector. */
static unsigned char fd_mode_byte;
u32 fd_mode(void)
{
    unsigned char m = *(volatile unsigned char *)0x206e2beeu;
    if (m == 1 && exists("/ATA1/FACEDET.SW") && exists("/ATA1/FACEDET.BIN") && !exists("/ATA1/FACEDET.OFF") &&
        (exists("/ATA1/FACEDET.OK") || !exists("/ATA1/FACEDET.TRY")))
        m = 2;
    fd_mode_byte = m;
    return (u32)&fd_mode_byte;
}

/* ---- hybrid mode (v13): hardware detector + module in the background */
u32 fd_bg;                                   /* module loaded for the hardware path */
static u32 nbg;

/* replaces the call of FUN_202cae80 (mode-1 start) in the face task FUN_202cc78c */
u32 fd_hwstart(void)
{
    volatile struct fd_hdr *H = (volatile struct fd_hdr *)FD_ADDR;
    u32 r = fw3(0x202cae80u, 0, 0, 0);
    fd_bg = 0;
    if (r == 0 && load() == 0 && H->ver == 2) { fd_bg = 1; nbg = 0; }
    return r;
}

/* replaces the call of FUN_202cb274 in the face task's mode-1 loop */
u32 fd_loop(void)
{
    volatile struct fd_hdr *H = (volatile struct fd_hdr *)FD_ADDR;
    u32 r = fw3(0x202cb274u, 0, 0, 0);
    if (r == 0 && fd_bg) {
        /* bg returns 1 when a detection has finished: OK after 3 (frame path, detector and merge all ran) */
        if (((u32 (*)(void))H->bg)() == 1 && !ok_written && ++nbg >= 3) { touch("/ATA1/FACEDET.OK"); ok_written = 1; }
    }
    return r;
}

/* called by merge_stub (the hardware result callback) before the stock callback 0x202cb098 */
void fd_merge(u32 arr)
{
    volatile struct fd_hdr *H = (volatile struct fd_hdr *)FD_ADDR;
    if (fd_bg) ((void (*)(u32))H->merge)(arr);
}
