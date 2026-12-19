/* hybrid simulation: real v13 loader code (SIM build: no MCCR) at its firmware address + boot stage 1 (SIM) +
   hybrid module from the card files, fake firmware (files, clock, frame task, hardware face engine).
   Scenario from the run directory: FACEDET.TRY without OK -> guard test, else the full test. */
typedef unsigned int u32;
extern int sim_write(int, const void *, int);
extern int sim_open(const char *, int, int);
extern int sim_read(int, void *, int);
extern int sim_close(int);
extern int sim_unlink(const char *);
extern u32 callfw1(u32 fn, u32 a);
extern void acc_set(u32 hi, u32 lo);
extern u32 acc_hi(void), acc_lo(void);
extern u32 merge_stub(void), hwstart_stub(void), loop_stub(void), mode_stub(void);
extern u32 fd_bg;

static void out(const char *s) { int n = 0; while (s[n]) n++; sim_write(1, s, n); }
static void pn(const char *s, int v)
{
    char t[16], o[64]; int n = 0, k = 0; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    while (s[k]) { o[k] = s[k]; k++; }
    if (v < 0) o[k++] = '-';
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n) o[k++] = t[--n];
    o[k++] = ' ';
    sim_write(1, o, k);
}
static int fails;
static void check(int ok, const char *what) { out(ok ? "  ok   " : "  FAIL "); out(what); out("\n"); if (!ok) fails++; }

/* ---- fake firmware */
static u32 clk;
static int nreads, nopen;
u32 fk_clock(void) { return clk; }
int fk_open(const char *p, int m) { (void)m; nopen++; return sim_open(p + 6, 0, 0); }
int fk_create(const char *p, int m) { (void)m; return sim_open(p + 6, 1 | 0x200 | 0x400, 0644); }
int fk_read(int h, void *b, int n) { nreads++; return sim_read(h, b, n); }
int fk_write(int h, const void *b, int n) { return sim_write(h, b, n); }
int fk_close(int h) { return sim_close(h); }
static int exists(const char *p) { int h = sim_open(p, 0, 0); if (h < 0) return 0; sim_close(h); return 1; }
static int ndel;
int fk_delete(const char *p) { ndel++; return sim_unlink(p + 6); }
static char nm_[16];
static const char *lname(const char *pfx, int s, int f, const char *ext)   /* "HYB" 0 1 ".TXT" -> HYB01.TXT */
{
    int i = 0;
    while (*pfx) nm_[i++] = *pfx++;
    nm_[i++] = (char)('0' + s); nm_[i++] = (char)('0' + f);
    while (*ext) nm_[i++] = *ext++;
    nm_[i] = 0;
    return nm_;
}
static u32 yulog(void)
{
    unsigned char b[4]; int h = sim_open("YULOG.BIN", 0, 0), n;
    if (h < 0) return 0;
    n = sim_read(h, b, 4); sim_close(h);
    return n == 4 ? (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3] : 0xffffffffu;
}
static int starts(const char *p, const char *t)
{
    char b[32]; int h = sim_open(p, 0, 0), n, i;
    if (h < 0) return 0;
    n = sim_read(h, b, sizeof b); sim_close(h);
    for (i = 0; t[i]; i++) if (i >= n || b[i] != t[i]) return 0;
    return 1;
}

static unsigned char frame[320 * 240];
static int d78, ready, frames_on, nreq, nframes, info_ok;
static u32 req_t, info[5];
int fk_wait(u32 flg, u32 ptn, u32 mode, u32 *pout, int tmo)
{
    if (flg != 0x1b || ptn != 2 || mode != 0 || tmo != 0) { out("bad wait args\n"); fails++; return -1; }
    if (ready & ptn) { *pout = (u32)ready; return 0; }
    return -1;
}
void fk_flgclr(void) { ready = 0; }
void fk_req(void) { d78 = 1; req_t = clk; nreq++; }
void fk_done(void) { d78 = 0; }
int fk_info(u32 *p) { int i; if (!info_ok) return -1; for (i = 0; i < 5; i++) p[i] = info[i]; return 0; }
static void frame_task(void)                    /* the firmware's frame task, 40 ms after a request */
{
    if (frames_on && d78 && clk - req_t >= 40) {
        d78 = 0;
        info[0] = (u32)frame; info[1] = 320; info[2] = 320; info[3] = 240; info[4] = 0; info_ok = 1;
        ready |= 2;
        nframes++;
    }
}
static int hwst_calls, hwloop_ret;
u32 fk_hwst(void) { hwst_calls++; return 0; }
u32 fk_hwloop(void) { return (u32)hwloop_ret; }
u32 fk_stock(void) { out("stock setup called\n"); return 0; }
static int orient_code;
int fk_orient(void) { return orient_code; }

/* stock result callback: count entries, remember the last array */
static int cb_calls, cb_codes, cb_last_n;
static short cb_last[10][5];
void fk_cb(u32 arr)
{
    int i, k;
    cb_calls++;
    if (arr != 0x206dfb5cu && arr != 0x206dfbfcu) { cb_codes++; return; }
    cb_last_n = 0;
    for (i = 0; i < 10; i++) {
        volatile short *e = (volatile short *)arr + i * 8;
        for (k = 0; k < 5; k++) cb_last[i][k] = e[k];
        if (e[2] * e[3]) cb_last_n++;
    }
}

static void hw_result(u32 arr, int x, int y, int w, int h)   /* the engine fills its buffer, int 0x69 */
{
    volatile short *e = (volatile short *)arr;
    int i;
    for (i = 0; i < 80; i++) e[i] = 0;
    if (w) { e[0] = (short)x; e[1] = (short)y; e[2] = (short)w; e[3] = (short)h; e[4] = 3; }
    callfw1((u32)merge_stub, arr);
}

int main(void)
{
    volatile unsigned char *mode = (volatile unsigned char *)0x206e2beeu;
    int fd, i, r, guard = exists("FACEDET.TRY") && !exists("FACEDET.OK");
    int vguard = exists("YUM5T5.TRY") && !exists("YUM5.OK"), delcrash = exists("YUDEL5.TRY") && !exists("YUDEL5.OK");
    u32 c0 = yulog();
    int s0 = (int)(c0 % 10u);
    static char hyb0[16];
    u32 a, b;

    int portrait = exists("PORTRAIT1") ? 1 : exists("PORTRAIT2") ? 2 : 0, wrongdir = exists("WRONGDIR");
    fd = sim_open(portrait == 1 || wrongdir ? "../portrait_s1.raw" : portrait == 2 ? "../portrait_s2.raw" : "../../../frame320.raw", 0, 0);
    if (fd < 0 || sim_read(fd, frame, sizeof frame) != (int)sizeof frame) { out("no frame\n"); return 5; }
    sim_close(fd);

    { const char *t = lname("HYB", s0, 0, ".TXT"); for (i = 0; (hyb0[i] = t[i]) != 0; i++) ; }
    out(guard ? "== scenario: TRY without OK (crash guard)\n" : vguard ? "== scenario: module version guard (5 tries)\n" :
        delcrash ? "== scenario: an earlier delete crashed\n" : c0 ? "== scenario: full, log ring wraps\n" : "== scenario: full\n");
    *mode = 1;
    r = (int)*(volatile unsigned char *)mode_stub();
    check(r == 1, "face priority stays mode 1 without FACEDET.SW");

    r = (int)hwstart_stub();
    check(r == 0 && hwst_calls == 1, "hwstart: stock FUN_202cae80 called, result passed on");
    if (guard) {
        check(fd_bg == 0, "guard: module not started");
        for (i = 0; i < 200; i++) { clk += 5; frame_task(); loop_stub(); }
        check(nreq == 0, "guard: no frame requests");
        hw_result(0x206dfb5cu, 100, 100, 60, 60);
        check(cb_calls == 1 && cb_last_n == 1, "guard: stock callback gets the hardware result unchanged");
        return fails;
    }
    if (vguard) {
        check(fd_bg == 0, "version guard: 5 starts without YUM5.OK -> module off, stock path");
        check(!exists("YUM5T6.TRY"), "version guard: no further TRY file");
        for (i = 0; i < 200; i++) { clk += 5; frame_task(); loop_stub(); }
        check(nreq == 0, "version guard: no frame requests");
        hw_result(0x206dfb5cu, 100, 100, 60, 60);
        check(cb_calls == 1 && cb_last_n == 1, "version guard: stock callback gets the hardware result unchanged");
        return fails;
    }
    check(fd_bg == 1, "module started (fd_bg)");
    check(exists("YUM5T1.TRY") || exists("YUM5.OK"), "version guard: YUM5T1.TRY written at the first start");
    if (wrongdir) {     /* code-1 frame reported as code 2: starts with the wrong rotation, hardware sees the face */
        unsigned char b = 0; int h;
        orient_code = 2;
        frames_on = 1;
        for (i = 0; i < 40000 && !exists("FACEROT2.BIN"); i++) { clk += 5; frame_task(); loop_stub(); if (i % 7 == 0) hw_result(0x206dfb5cu, 185, 148, 78, 59); }
        h = sim_open("FACEROT2.BIN", 0, 0);
        if (h >= 0) { sim_read(h, &b, 1); sim_close(h); }
        pn("iterations", i); pn("FACEROT2.BIN", b); out("\n");
        check(b == 1, "wrong direction corrected (rot 1) and stored in FACEROT2.BIN");
        hw_result(0x206dfb5cu, 185, 148, 78, 59);
        check(cb_last_n == 2 && cb_last[1][0] == 262 && cb_last[1][1] == 333, "then only the second face is added (first one = hardware face)");
        r = nreads;
        check(hwstart_stub() == 0 && fd_bg == 1, "restart");
        for (i = 0; i < 400; i++) { clk += 5; frame_task(); loop_stub(); if (i % 7 == 0) hw_result(0x206dfb5cu, 185, 148, 78, 59); }
        hw_result(0x206dfb5cu, 185, 148, 78, 59);
        check(cb_last_n == 2 && cb_last[1][0] == 262, "after restart the stored rotation is used at once");
        return fails;
    }
    if (portrait) {                         /* camera held upright: sensor frame sideways */
        static char t[20000]; int h, n2;
        orient_code = portrait;
        frames_on = 1;
        /* the hardware sees the first face every other callback: confirms the direction; when it sees
           nothing YuNet disagrees -> dumps */
        for (i = 0; i < 40000 && !exists(hyb0); i++) {
            clk += 5; frame_task(); loop_stub();
            if (i % 7 == 0) {
                if ((i / 7) % 3 == 0) hw_result(0x206dfb5cu, 0, 0, 0, 0);
                else if (portrait == 1) hw_result(0x206dfb5cu, 185, 148, 78, 59);
                else hw_result(0x206dfb5cu, 376, 272, 78, 59);
            }
        }
        hw_result(0x206dfb5cu, 0, 0, 0, 0);
        for (i = 0; i < 10; i++) if (cb_last[i][2]) { pn("PBOX", cb_last[i][0]); pn("", cb_last[i][1]); pn("", cb_last[i][2]); pn("", cb_last[i][3]); out("\n"); }
        h = sim_open(lname("DMP", s0, 0, ".RAW"), 0, 0); n2 = h < 0 ? -1 : sim_read(h, t, sizeof t); if (h >= 0) sim_close(h);
        pn("dump bytes", n2); out("\n");
        check(n2 == 120 * 160, "disagreement dump written (120x160 portrait input)");
        if (portrait == 1) {
            static char r[20000]; int q = sim_open("../portrait_in.raw", 0, 0), m = sim_read(q, r, sizeof r), z, same = m == n2;
            sim_close(q);
            for (z = 0; same && z < m; z++) same = r[z] == t[z];
            check(same, "dumped input identical to the host's rotated input");
        }
        return fails;
    }
    check(exists("FACEDET.TRY"), "FACEDET.TRY written before first use");

    /* frames off for 2.5 s: the request must time out and be retried */
    frames_on = 0;
    for (i = 0; i < 600; i++) { clk += 5; frame_task(); loop_stub(); if (i % 7 == 0) hw_result(0x206dfb5cu, 100, 100, 60, 60); }
    check(nreq == 2, "frame request timed out after 2 s and was repeated");
    check(cb_last_n == 1, "no YuNet result yet: hardware entries unchanged");
    frames_on = 1;

    /* slow phase (busy camera): 40 ms per loop pass -> the detection finishes > 600 ms after its frame */
    for (i = 0; i < 400; i++) { clk += 40; frame_task(); loop_stub(); if (i % 7 == 0) hw_result(0x206dfb5cu, 100, 100, 60, 60); }
    check(cb_last_n == 1, "slow detection (stale frame) not added");

    /* hybrid running: hardware callbacks alternate between a separate face and one overlapping YuNet's */
    for (i = 0; i < (delcrash ? 30000 : 40000) && (delcrash || !exists(hyb0)); i++) {
        clk += 5;
        frame_task();
        r = (int)loop_stub();
        if (r) { pn("loop_stub returned", r); break; }
        if (i % 7 == 0) {
            u32 arr = (i / 7) & 1 ? 0x206dfbfcu : 0x206dfb5cu;
            acc_set(0x00001234u, 0x89abcdefu);
            if ((i / 7) % 4 < 2) hw_result(arr, 100, 100, 60, 60);     /* another face */
            else hw_result(arr, 362, 38, 90, 112);                     /* the same face as YuNet */
            a = acc_hi(); b = acc_lo();
            if (a != 0x00001234u || b != 0x89abcdefu) { pn("ACC changed at", i); fails++; }
        }
    }
    pn("loop iterations", i); pn("frame requests", nreq); pn("frames", nframes); pn("callbacks", cb_calls); out("\n");
    check(exists("FACEDET.OK"), "FACEDET.OK written");
    check(exists("YUM5.OK"), "version guard: YUM5.OK written after 3 detections");
    if (delcrash) {
        check(starts(hyb0, "OLD-SESSION"), "deletes off: the old log is kept, not overwritten");
        check(ndel == 0, "deletes off: delete never called");
        check(yulog() == c0, "deletes off: counter file unchanged");
        hw_result(0x206dfb5cu, 100, 100, 60, 60);
        check(cb_last_n >= 2, "deletes off: YuNet faces still added");
        return fails;
    }
    check(starts(hyb0, "hybrid module v5"), "session log written after 30 detections (v5 header)");
    pn("counter before", (int)c0); pn("after", (int)yulog()); pn("slot", s0); pn("deletes", ndel); out("\n");
    check(yulog() == c0 + 1, "session counter incremented once");
    if (c0) {
        check(!exists(lname("HYB", s0, 4, ".TXT")), "ring: the slot's other old log removed");
        check(exists("YUDEL5.TRY") && exists("YUDEL5.OK"), "ring: delete guard files written around the first delete");
        check(ndel >= 3, "ring: deletes used (counter, 2 old logs)");
    } else check(ndel == 0, "fresh card: nothing to delete");

    /* last callbacks: separate face -> 2 entries, YuNet face at (368,42,81,106); overlapping -> 1 */
    hw_result(0x206dfb5cu, 100, 100, 60, 60);
    pn("after merge: entries", cb_last_n);
    for (i = 0; i < 10; i++) if (cb_last[i][2]) { pn(" [", cb_last[i][0]); pn("", cb_last[i][1]); pn("", cb_last[i][2]); pn("", cb_last[i][3]); pn("yaw", cb_last[i][4]); out("]"); }
    out("\n");
    /* thr 0.80: host reference scores 0.896 (368,42,81,106 -> hw 367,55,72,98) and 0.797 (128,159: below) */
    check(cb_last_n == 2 && cb_last[0][0] == 100 &&
          cb_last[1][0] == 367 && cb_last[1][1] == 55 && cb_last[1][2] == 72 && cb_last[1][3] == 98 && cb_last[1][4] == 0,
          "the YuNet face above 0.80 added next to the hardware face (host reference box at 160x120)");
    hw_result(0x206dfbfcu, 362, 38, 90, 112);
    check(cb_last_n == 1 && cb_last[0][0] == 362, "overlapping face not added twice");
    hw_result(0x206dfb5cu, 0, 0, 0, 0);
    check(cb_last_n == 1 && cb_last[0][0] == 367, "hardware found nothing: YuNet face alone");
    r = cb_codes;
    acc_set(0x00000077u, 0x01020304u);
    callfw1((u32)merge_stub, (u32)-3005);
    check(cb_codes == r + 1 && acc_hi() == 0x77u && acc_lo() == 0x01020304u, "error code passed to the stock callback untouched");

    /* no new frames: once the published frame is > 800 ms old the faces are no longer added */
    frames_on = 0;
    for (i = 0; i < 250; i++) { clk += 5; loop_stub(); }
    hw_result(0x206dfb5cu, 0, 0, 0, 0);
    check(cb_last_n == 0, "YuNet faces dropped when their frame is older than 800 ms");
    frames_on = 1;
    hwloop_ret = 1;
    check(loop_stub() == 1, "loop_stub passes the stop result on");
    hwloop_ret = 0;
    {   /* the log must show the stale detection */
        static char t[9000]; int h = sim_open(hyb0, 0, 0), n = h < 0 ? 0 : sim_read(h, t, sizeof t - 1), k, st = 0;
        if (h >= 0) sim_close(h);
        for (k = 0; k + 5 <= n; k++) if (t[k] == 'S' && t[k+1] == 'T' && t[k+2] == 'A' && t[k+3] == 'L' && t[k+4] == 'E') st++;
        check(st >= 1, "log marks the slow detection STALE");
    }

    /* second start: stage 2 still valid in memory -> no 90 KB read */
    r = nreads;
    check(hwstart_stub() == 0 && fd_bg == 1, "second start ok");
    pn("reads at second start", nreads - r); out("\n");
    check(nreads - r <= 2, "second start reads only stage 1");
    check(!exists("YUM5T2.TRY"), "second start: YUM5.OK present, no new TRY file");
    {   /* second session: next slot */
        static char h1[16]; const char *t = lname("HYB", (s0 + 1) % 10, 0, ".TXT");
        for (i = 0; (h1[i] = t[i]) != 0; i++) ;
        for (i = 0; i < 40000 && !exists(h1); i++) {
            clk += 5; frame_task(); loop_stub();
            if (i % 7 == 0) hw_result(0x206dfb5cu, 100, 100, 60, 60);
        }
        check(exists(h1) && exists(hyb0), "second session writes the next slot, first slot kept");
        check(yulog() == c0 + 2, "counter incremented by the second session");
    }
    return fails;
}
