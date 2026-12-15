/* hyb.c - hybrid face detection module (YUMOD.BIN, header version 2), firmware v13.
 *   bg():    called from the face task's mode-1 loop while the hardware detector runs.  Requests one grey
 *            frame (320x240) from the frame task, runs YuNet (assembly kernels, 128x96 input) on it in
 *            small steps, publishes the faces.
 *   merge(): called with the hardware result array (10 entries of 16 bytes: x, y, w, h, yaw as int16 in
 *            2x the 320x240 frame, top-left corner) before the stock callback sorts and publishes it:
 *            adds the YuNet faces that the hardware did not find to empty entries.  May run in interrupt
 *            context: no firmware calls, no waiting.
 *   pass():  software-only mode (FACEDET.SW on the card): YuNet replaces the stock detector.
 * Writes /ATA1/HYBRIDn.TXT once per session after LOGN detections (timings, frames, hardware vs YuNet).
 */
#include "yunet.h"
#include "yunet_frame.h"
typedef unsigned int u32;
extern u32 fw3(u32 fn, u32 a, u32 b, u32 c);
extern int fw5(u32 fn, u32 a, u32 b, u32 c, u32 d, u32 e);
#define CLOCK()         fw3(0x200e39b0u, 0, 0, 0)
#define FOPEN(p)        (int)fw3(0x20116734u, (u32)(p), 0, 0)
#define FCREATE(p)      (int)fw3(0x20117a04u, (u32)(p), 2, 0)
#define FWRITE(h, b, n) fw3(0x20116c68u, (u32)(h), (u32)(b), (u32)(n))
#define FCLOSE(h)       fw3(0x201169fcu, (u32)(h), 0, 0)
#define FREAD(h, b, n)  (int)fw3(0x20116b1cu, (u32)(h), (u32)(b), (u32)(n))
#define FLAG_CLR()      fw3(0x202c7cbcu, 0, 0, 0)          /* clear the frame-ready event bit */
#define FRAME_REQ()     fw3(0x202c7fd4u, 0, 0, 0)          /* ask the frame task for one grey frame */
#define FRAME_DONE()    fw3(0x202c8004u, 0, 0, 0)
#define FRAME_INFO(p)   (int)fw3(0x202c827cu, (u32)(p), 0, 0)   /* {buf, pitch, w, h, x} */
#define ORIENT()        (int)fw3(0x202cada4u, 0, 0, 0)     /* 0 landscape, 1 = 226..314 deg, 2 = 46..134 deg */
#define FLAG_POLL(o)    fw5(0x200e366cu, 0x1b, 2, 0, (u32)(o), 0)  /* wait for bit 2, timeout 0 = poll */

extern unsigned char blob_start[], blob_end[];

#define LW 160
#define LH 120
#define THR 24576                 /* 0.75: fine-tuned model at 160x120 */
#define BUDGET 300000u            /* MACs per bg() call */
#define MAXAGE 300                /* hardware callbacks after which a YuNet result is no longer used (backstop) */
#define FRESH_MS 600u             /* a result from a frame older than this is not published */
#define VALID_MS 800u             /* a published result is used until its frame is this old */
#define LOGN 30                   /* detections per log file */
#define LOGFILES 5                /* log files per session */
#define NDUMP 8                   /* detector input images saved when hardware and YuNet disagree */
/* rotation that makes faces upright, per orientation code: the firmware's EXIF code for 46..134 deg is 8
   (view = rotate 90 anticlockwise), for 226..314 deg 6 (rotate 90 clockwise) */
#define ROT_CODE1 1
#define ROT_CODE2 3

static unsigned char work[221440] __attribute__((aligned(4)));
static yk_u32 wbuf[139792 / 4 + 64];
static yk_u8 inbuf[160 * 128] __attribute__((aligned(4)));
static yunet_ctx yc;
static int ready;

/* ---- YuNet result shared with merge(): double buffer, entries in hardware units */
typedef struct { int n; short e[8][4]; } ybox;
static ybox yb[2];
static volatile int yact;
static volatile u32 yseq;
static volatile int yvalid;               /* cleared by bg when the published result is too old */
static u32 ytime;                         /* frame time of the published result */

/* ---- statistics / log */
static char log[9000];
static int nlog, logged, nfiles, ndump;
static void ps(const char *s) { while (*s && nlog < (int)sizeof log - 1) log[nlog++] = *s++; }
static void pi(int v)
{
    char t[12]; int n = 0; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    if (v < 0) ps("-");
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n && nlog < (int)sizeof log - 1) log[nlog++] = t[--n];
}
static void px(u32 v) { int i; for (i = 28; i >= 0; i -= 4) if (nlog < (int)sizeof log - 1) log[nlog++] = "0123456789abcdef"[(v >> i) & 15]; }
static void wnum(const char *s, int digit, const void *buf, int n)   /* first free /ATA1/<s with digit> */
{
    static char p[24];
    int i, h;
    for (i = 0; s[i]; i++) p[i] = s[i];
    p[i] = 0;
    for (i = 0; i < 10; i++) {
        p[digit] = (char)('0' + i);
        h = FOPEN(p);
        if (h >= 0) { FCLOSE(h); continue; }
        h = FCREATE(p);
        if (h < 0) return;
        FWRITE(h, buf, (u32)n);
        FCLOSE(h);
        return;
    }
}
static void wfile(void) { wnum("/ATA1/HYBRID0.TXT", 12, log, nlog); }

/* hardware entries of the latest callback (before merging), copied in merge */
static volatile int hw_n;
static volatile short hw_e[2][4];

/* merge-side snapshots: hardware entries right after a new YuNet result (filled in merge, read in bg) */
#define NSNAP 6
typedef struct { u32 seq; short hw[10][5]; int added; } snap_t;
static snap_t snap[NSNAP];
static volatile int nsnap;
static volatile u32 nmerge, nadded, snap_seq;
static u32 last_seq, since;

/* ---- bg state */
static int st, ndet, nto, nerr, fw, fh;
static u32 t_req, t_det0, t_frame, calls, info0[5], nstale, mlast;
static int rot, orient, ndw, ndh;
/* portrait rotation, self-calibrating.  Per orientation code: the rotation in use, misses in a row
   (the hardware sees a face and no YuNet face lies on it: an upside-down image can still give false
   faces) and whether it is confirmed (a YuNet face centre inside a hardware
   face).  4 misses -> try the other direction.  A confirmed choice is kept in /ATA1/FACEROTn.BIN (1 byte,
   written once), read at every start. */
static int rsel[3], rmiss[3], rlock[3];
static char rpath[20];                       /* in bss: writing into the image would break its checksum */
static void rpath_set(int o)
{
    const char *t = "/ATA1/FACEROT0.BIN";
    int i;
    for (i = 0; t[i]; i++) rpath[i] = t[i];
    rpath[i] = 0;
    rpath[13] = (char)('0' + o);
}
static void rot_load(void)
{
    int o, h;
    unsigned char b[4];
    rsel[0] = 0; rsel[1] = ROT_CODE1; rsel[2] = ROT_CODE2;
    for (o = 1; o <= 2; o++) {
        rmiss[o] = 0; rlock[o] = 0;
        rpath_set(o);
        h = FOPEN(rpath);
        if (h < 0) continue;
        if (FREAD(h, b, 1) == 1 && (b[0] == 1 || b[0] == 3)) { rsel[o] = b[0]; rlock[o] = 1; }
        FCLOSE(h);
    }
}
static void rot_check(short (*e)[4], int k)          /* after a detection; e = its boxes (hw units) */
{
    static unsigned char b[4];
    int i, j, h, o = orient;
    if (o < 1 || o > 2 || rlock[o]) return;
    for (j = 0; j < k; j++) {
        int cx = e[j][0] + e[j][2] / 2, cy = e[j][1] + e[j][3] / 2;
        for (i = 0; i < hw_n && i < 2; i++)
            if (cx >= hw_e[i][0] && cx < hw_e[i][0] + hw_e[i][2] && cy >= hw_e[i][1] && cy < hw_e[i][1] + hw_e[i][3]) {
                rlock[o] = 1; rmiss[o] = 0;
                if (!logged) { ps("  -> portrait rotation confirmed: code "); pi(o); ps(" rot "); pi(rsel[o]); ps("\n"); }
                rpath_set(o);
                h = FOPEN(rpath);
                if (h >= 0) { FCLOSE(h); return; }       /* FCREATE would add a duplicate entry */
                h = FCREATE(rpath);
                if (h < 0) return;
                b[0] = (unsigned char)rsel[o];
                FWRITE(h, b, 1);
                FCLOSE(h);
                return;
            }
    }
    if (hw_n > 0 && ++rmiss[o] >= 4) {           /* hardware face, none of ours on it */
        rsel[o] = 4 - rsel[o];
        rmiss[o] = 0;
        if (!logged) { ps("  -> 4 misses in portrait: trying rot "); pi(rsel[o]); ps(" for code "); pi(o); ps("\n"); }
    }
}

int mod_init(void)
{
    int r = yunet_init(&yc, blob_start, (yk_u32)(blob_end - blob_start));
    ready = 0;
    if (!r && yunet_wbuf_size(&yc) <= sizeof wbuf && !yunet_init_asm(&yc, wbuf, yunet_wbuf_size(&yc)) &&
        yunet_work_size(LW, LH) <= sizeof work)
        ready = 1;
    st = 0; ndet = 0; nto = 0; nerr = 0; nlog = 0; logged = 0; nfiles = 0; ndump = 0; hw_n = 0;
    rot_load();
    yact = 0; yseq = 0; yvalid = 0; yb[0].n = yb[1].n = 0; nstale = 0; mlast = 0;
    nsnap = 0; nmerge = 0; nadded = 0; snap_seq = 0; last_seq = 0; since = 0;
    return ready ? 0 : -1;
}

static void finish_detection(void)
{
    yunet_face f[YUNET_MAX_FACES];
    int n = yunet_result(&yc, f, YUNET_MAX_FACES), i, k = 0, w = 1 - yact, pub;
    u32 now = CLOCK(), age = now - t_frame;
    yunet_faces_to_frame(f, n, rot, LW, LH, fw);
    for (i = 0; i < n && k < 8; i++) {
        int x = f[i].x / 8, y = f[i].y / 8, bw = f[i].w / 8, bh = f[i].h / 8;   /* 1/16 px -> 2x px */
        if (x < 0) { bw += x; x = 0; }
        if (y < 0) { bh += y; y = 0; }
        if (x + bw > fw * 2) bw = fw * 2 - x;
        if (y + bh > fh * 2) bh = fh * 2 - y;
        if (bw < 4 || bh < 4) continue;
        yb[w].e[k][0] = (short)x; yb[w].e[k][1] = (short)y; yb[w].e[k][2] = (short)bw; yb[w].e[k][3] = (short)bh;
        k++;
    }
    yb[w].n = k;
    ndet++;
    rot_check(yb[w].e, k);
    pub = age <= FRESH_MS && (orient == 0 || rlock[orient]);   /* unconfirmed portrait direction: not used */
    if (pub) {                                /* publish: merge switches to the new buffer */
        yvalid = 0;
        ytime = t_frame;
        yact = w;
        yseq++;
        yvalid = 1;
    } else nstale++;
    if (!logged) {
        if (ndet == 1) {
            ps("hybrid module v3: YuNet 160x120 / 120x160 portrait, thr 0.75 (asm, yunet_w_ft.bin) + hardware detector\n");
            ps("frame info: buf "); px(info0[0]); ps(" pitch "); pi((int)info0[1]); ps(" w "); pi((int)info0[2]);
            ps(" h "); pi((int)info0[3]); ps(" x "); pi((int)info0[4]); ps("\n");
            ps("det n: t(ms) frame-age(ms) detect(ms) bg-calls hw-callbacks-since-last orientation(rot) hw-faces(first 2) published yunet-faces; boxes in hw units (2x 320x240, landscape)\n");
        }
        ps("det "); pi(ndet); ps(": t "); pi((int)now); ps(" age "); pi((int)age); ps(" ms "); pi((int)(now - t_det0));
        ps(" calls "); pi((int)calls); ps(" hwcb "); pi((int)(nmerge - mlast)); ps(" o"); pi(orient); ps("(r"); pi(rot); ps(")");
        ps(" hw "); pi(hw_n);
        for (i = 0; i < hw_n && i < 2; i++) { ps(" {"); pi(hw_e[i][0]); ps(" "); pi(hw_e[i][1]); ps(" "); pi(hw_e[i][2]); ps(" "); pi(hw_e[i][3]); ps("}"); }
        ps(pub ? " pub" : age > FRESH_MS ? " STALE" : " UNCONFIRMED");
        mlast = nmerge;
        for (i = 0; i < k; i++) { ps(" ["); pi(yb[w].e[i][0]); ps(" "); pi(yb[w].e[i][1]); ps(" "); pi(yb[w].e[i][2]); ps(" "); pi(yb[w].e[i][3]); ps("]"); }
        ps("\n");
        if (ndump < NDUMP && (k > 0) != (hw_n > 0)) {      /* disagreement: save the detector input */
            ps("  -> saved detector input DUMP"); pi(ndump); ps(".RAW ("); pi(ndw); ps("x"); pi(ndh); ps(")\n");
            wnum("/ATA1/DUMP0.RAW", 10, inbuf, ndw * ndh);
            ndump++;
        }
    }
}

static void write_log(void)
{
    int i, j, ns = nsnap;
    ps("timeouts "); pi(nto); ps(" errors "); pi(nerr); ps(" stale "); pi((int)nstale); ps(" hw callbacks "); pi((int)nmerge);
    ps(" YuNet faces added "); pi((int)nadded); ps("\n");
    for (i = 0; i < ns && i < NSNAP; i++) {
        ps("hw snapshot after YuNet result "); pi((int)snap[i].seq); ps(", added "); pi(snap[i].added); ps(":");
        for (j = 0; j < 10; j++)
            if (snap[i].hw[j][2] != 0 && snap[i].hw[j][3] != 0) {
                ps(" ["); pi(snap[i].hw[j][0]); ps(" "); pi(snap[i].hw[j][1]); ps(" "); pi(snap[i].hw[j][2]);
                ps(" "); pi(snap[i].hw[j][3]); ps(" yaw "); pi(snap[i].hw[j][4]); ps("]");
            }
        ps("\n");
    }
    wfile();
    nlog = 0;
    if (++nfiles >= LOGFILES) logged = 1;
}

u32 mod_bg(void)
{
    int r;
    if (!ready) return 0;
    if (yvalid && CLOCK() - ytime > VALID_MS) yvalid = 0;   /* the face may have moved: stop adding it */
    if (st == 0) {                                    /* request a frame */
        FLAG_CLR();
        FRAME_REQ();
        t_req = CLOCK();
        st = 1;
        return 0;
    }
    if (st == 1) {                                    /* wait (polling) for it */
        u32 pat, info[5];
        int dw, dh;
        r = FLAG_POLL(&pat);
        if (r < 0) {
            if (CLOCK() - t_req > 2000u) { FRAME_DONE(); nto++; st = 0; }
            return 0;
        }
        r = FRAME_INFO(info);
        FRAME_DONE();
        t_frame = CLOCK();
        if (r != 0) { nerr++; st = 0; return 0; }
        if (ndet == 0) { int i; for (i = 0; i < 5; i++) info0[i] = info[i]; }
        fw = (int)info[2]; fh = (int)info[3];
        orient = ORIENT();
        if (orient < 0 || orient > 2) orient = 0;
        rot = rsel[orient];
        if (yunet_frame_input((const yk_u8 *)info[0], fw, fh, (int)info[1], LW, rot, inbuf, &dw, &dh) < 0 ||
            yunet_start(&yc, inbuf, dw, dh, dw, work, yunet_work_size(dw, dh), THR)) { nerr++; st = 0; return 0; }
        ndw = dw; ndh = dh;
        t_det0 = CLOCK(); calls = 0;
        st = 2;
        return 0;
    }
    r = yunet_step(&yc, BUDGET);                      /* st == 2: detect */
    calls++;
    if (r == 0) return 0;
    if (r < 0) { nerr++; st = 0; return 0; }
    finish_detection();
    if (!logged && ndet % LOGN == 0) write_log();
    st = 0;
    return 1;
}

/* hardware entries: 10 x {int16 x, y, w, h, yaw, 3 more}, 2x the 320x240 frame */
void mod_merge(u32 arr)
{
    volatile short *E = (volatile short *)arr;
    const ybox *Y;
    int i, j, k, added = 0;
    u32 s = yseq;
    snap_t *cur = 0;
    if (arr != 0x206dfb5cu && arr != 0x206dfbfcu) return;   /* error code, not a result array */
    nmerge++;
    for (i = 0, k = 0; i < 10; i++)                    /* what the hardware found (for the log) */
        if (E[i * 8 + 2] != 0 && E[i * 8 + 3] != 0) {
            if (k < 2) { hw_e[k][0] = E[i * 8]; hw_e[k][1] = E[i * 8 + 1]; hw_e[k][2] = E[i * 8 + 2]; hw_e[k][3] = E[i * 8 + 3]; }
            k++;
        }
    hw_n = k;
    if (!s) return;
    if (s != last_seq) { last_seq = s; since = 0; } else since++;
    if (s != snap_seq && nsnap < NSNAP) {             /* first callback after a new YuNet result: keep the
                                                         hardware entries as they came (before merging) */
        cur = &snap[nsnap];
        snap_seq = s;
        cur->seq = s; cur->added = 0;
        for (i = 0; i < 10; i++) for (k = 0; k < 5; k++) cur->hw[i][k] = E[i * 8 + k];
        nsnap++;
    }
    if (since > MAXAGE || !yvalid) return;
    Y = &yb[yact];
    for (j = 0; j < Y->n; j++) {
        int x0 = Y->e[j][0], y0 = Y->e[j][1], x1 = x0 + Y->e[j][2], y1 = y0 + Y->e[j][3], hit = 0, slot = -1;
        for (i = 0; i < 10; i++) {
            volatile short *e = E + i * 8;
            int ex0 = e[0], ey0 = e[1], ex1 = ex0 + e[2], ey1 = ey0 + e[3];
            if (e[2] * e[3] == 0) { if (slot < 0) slot = i; continue; }
            /* the same face if the centres lie inside each other's box */
            if (((x0 + x1) / 2 >= ex0 && (x0 + x1) / 2 < ex1 && (y0 + y1) / 2 >= ey0 && (y0 + y1) / 2 < ey1) ||
                ((ex0 + ex1) / 2 >= x0 && (ex0 + ex1) / 2 < x1 && (ey0 + ey1) / 2 >= y0 && (ey0 + ey1) / 2 < y1)) { hit = 1; break; }
        }
        if (hit || slot < 0) continue;
        E[slot * 8 + 0] = (short)x0; E[slot * 8 + 1] = (short)y0;
        E[slot * 8 + 2] = (short)(x1 - x0); E[slot * 8 + 3] = (short)(y1 - y0);
        E[slot * 8 + 4] = 0;
        added++;
    }
    nadded += (u32)added;
    if (cur) cur->added = added;
}

/* ---- software-only mode (FACEDET.SW): replaces FUN_202ca100 */
static int prun, pnb;
static u32 pbox[8][4];
u32 mod_pass(u32 ctx, u32 hits, u32 stop, u32 passp)
{
    volatile u32 *H = (volatile u32 *)hits, *C = (volatile u32 *)ctx;
    int i, r;
    (void)stop;
    if (ready) {
        if (!prun) {
            int dw, dh;
            fw = (int)C[1]; fh = (int)C[2];
            if (yunet_frame_input((const yk_u8 *)C[4], fw, fh, (int)C[0], LW, 0, inbuf, &dw, &dh) >= 0 &&
                !yunet_start(&yc, inbuf, dw, dh, dw, work, yunet_work_size(dw, dh), THR)) prun = 1;
        }
        if (prun) {
            r = yunet_step(&yc, 2000000u);
            if (r != 0) {
                prun = 0;
                if (r == 1) {
                    yunet_face f[YUNET_MAX_FACES];
                    int n = yunet_result(&yc, f, YUNET_MAX_FACES);
                    yunet_faces_to_frame(f, n, 0, LW, LH, fw);
                    pnb = 0;
                    for (i = 0; i < n && pnb < 8; i++) {
                        int x0 = f[i].x / 16, y0 = f[i].y / 16, x1 = (f[i].x + f[i].w) / 16 - 1, y1 = (f[i].y + f[i].h) / 16 - 1;
                        if (x0 < 0) x0 = 0;
                        if (y0 < 0) y0 = 0;
                        if (x1 > fw - 1) x1 = fw - 1;
                        if (y1 > fh - 1) y1 = fh - 1;
                        if (x1 <= x0 || y1 <= y0) continue;
                        pbox[pnb][0] = (u32)x0; pbox[pnb][1] = (u32)y0; pbox[pnb][2] = (u32)x1; pbox[pnb][3] = (u32)y1;
                        pnb++;
                    }
                }
            }
        }
    }
    H[1] = 0;
    for (i = 0; i < pnb; i++) {
        volatile u32 *E = H + 2 + i * 7;
        E[0] = pbox[i][0]; E[1] = pbox[i][1]; E[2] = pbox[i][2]; E[3] = pbox[i][3];
        E[4] = 0; E[5] = 0; E[6] = 0;
    }
    H[0] = (u32)pnb;
    *(volatile u32 *)passp = 1000;
    return 0;
}
