/* sim_det.c - full detection in the M32R simulator on the images of a list file.
 *   m32r-elf-run sim_det.elf      reads tv/list.txt (lines "file w h"), writes outdir/<name>.heads/.faces
 * Built twice: with yunet_asm.o + kernels (ASM) or with the reference C library ref/yunet.o.
 * Arguments come from the file sim_args.txt: "outdir budget thr_q15 first count". */
#include "yunet.h"
extern int sim_write(int fd, const void *buf, int len);
extern int sim_open(const char *path, int flags, int mode);
extern int sim_read(int fd, void *buf, int len);
extern int sim_close(int fd);
#ifndef ARGS_FILE
#define ARGS_FILE "sim_args.txt"
#endif
extern unsigned char blob_start[], blob_end[];
void *memcpy(void *d, const void *s, unsigned long n) { unsigned char *a = d; const unsigned char *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int v, unsigned long n) { unsigned char *a = d; while (n--) *a++ = (unsigned char)v; return d; }

static unsigned char work[600000] __attribute__((aligned(4)));
#ifdef ASM
static unsigned int wbuf[40000];
#endif
static unsigned char img[160 * 160];
static char lst[16384], args[256];
static yunet_ctx ctx;
/* profiling: the trace analyser (trcost.c) watches calls of this function and reads its argument */
void __attribute__((noinline)) prof_mark(int op) { __asm__ volatile("" :: "r"(op)); }

static char *put_s(char *o, const char *s) { while (*s) *o++ = *s++; return o; }
static char *put_i(char *o, int v)
{
    char t[12]; int n = 0; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    if (v < 0) *o++ = '-';
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n) *o++ = t[--n];
    return o;
}
static const char *get_w(const char *p, char *w) { while (*p == ' ' || *p == '\n') p++; while (*p && *p != ' ' && *p != '\n') *w++ = *p++; *w = 0; return p; }
static int atoi_(const char *s) { int v = 0, neg = *s == '-'; if (neg) s++; while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0'; return neg ? -v : v; }

int main(void)
{
    char w[256], name[256], outd[128], path[300], buf[1024], *o;
    const char *p, *q;
    int fd, n, r, W, H, budget, thr, first, count, idx = 0;
    fd = sim_open(ARGS_FILE, 0, 0); if (fd < 0) return 1;
    n = sim_read(fd, args, sizeof args - 1); args[n] = 0; sim_close(fd);
    q = get_w(args, outd); q = get_w(q, w); budget = atoi_(w); q = get_w(q, w); thr = atoi_(w);
    q = get_w(q, w); first = atoi_(w); q = get_w(q, w); count = atoi_(w);
    r = yunet_init(&ctx, blob_start, (yk_u32)(blob_end - blob_start));
    if (r) return 2;
#ifdef ASM
    if (yunet_wbuf_size(&ctx) > sizeof wbuf) return 3;
    r = yunet_init_asm(&ctx, wbuf, yunet_wbuf_size(&ctx));
    if (r) return 4;
#endif
    fd = sim_open("tv/list.txt", 0, 0); if (fd < 0) return 5;
    n = sim_read(fd, lst, sizeof lst - 1); lst[n] = 0; sim_close(fd);
    p = lst;
    for (;;) {
        yunet_face f[YUNET_MAX_FACES];
        int nf, i, l, steps = 0;
        unsigned need;
        p = get_w(p, name); if (!name[0]) break;
        p = get_w(p, w); W = atoi_(w); p = get_w(p, w); H = atoi_(w);
        if (idx++ < first) continue;
        if (count-- <= 0) break;
        fd = sim_open(name, 0, 0); if (fd < 0) return 6;
        if (sim_read(fd, img, W * H) != W * H) return 7;
        sim_close(fd);
        need = yunet_work_size(W, H);
        if (need > sizeof work) return 8;
        if (budget < 0) {                  /* profile mode: one row per step, op index marked */
            prof_mark(-1);
            r = yunet_start(&ctx, img, W, H, W, work, need, thr); if (r) return 9;
            do { prof_mark(ctx.op); steps++; } while ((r = yunet_step(&ctx, 1)) == 0);
            prof_mark(1000);
            steps = 0;
        } else {
        r = yunet_start(&ctx, img, W, H, W, work, need, thr); if (r) return 9;
        while ((r = yunet_step(&ctx, budget ? (unsigned)budget : 0xffffffffu)) == 0) steps++;
        }
        if (r < 0) return 10;
        nf = yunet_result(&ctx, f, YUNET_MAX_FACES);
        q = name; for (i = 0; name[i]; i++) if (name[i] == '/') q = name + i + 1;
        o = put_s(path, outd); *o++ = '/'; o = put_s(o, q); o = put_s(o, ".heads"); *o = 0;
        fd = sim_open(path, 1 | 0x200 | 0x400, 0644); if (fd < 0) return 11;
        for (l = 0; l < 3; l++) {
            int s = 8 << l, wp = (W + 31) & ~31, hp = (H + 31) & ~31;
            sim_write(fd, yunet_head_map(&ctx, l), (wp / s) * (hp / s) * 6);
        }
        sim_close(fd);
        o = put_s(path, outd); *o++ = '/'; o = put_s(o, q); o = put_s(o, ".faces"); *o = 0;
        fd = sim_open(path, 1 | 0x200 | 0x400, 0644); if (fd < 0) return 12;
        o = buf;
        for (i = 0; i < nf; i++) {
            o = put_i(o, f[i].x); *o++ = ' '; o = put_i(o, f[i].y); *o++ = ' '; o = put_i(o, f[i].w); *o++ = ' ';
            o = put_i(o, f[i].h); *o++ = ' '; o = put_i(o, f[i].score); *o++ = '\n';
        }
        sim_write(fd, buf, o - buf);
        sim_close(fd);
        o = put_s(buf, q); o = put_s(o, " steps="); o = put_i(o, steps + 1); o = put_s(o, " faces="); o = put_i(o, nf); *o++ = '\n';
        sim_write(1, buf, o - buf);
    }
    return 0;
}
