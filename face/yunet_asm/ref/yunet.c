/* yunet.c - integer-only YuNet (grey) inference, decode and NMS.  See yunet.h and REPORT.txt.
 * Pure C89-ish, no libc, no float, no malloc.  Bit-exact with quant.py (int_forward / i_decode). */
#include "yunet.h"

/* plain 32-bit MUL: hide the operand width so gcc does not emit MULLO/MVFACMI (accumulator unit)
   for 8/16-bit products.  Build with -DYUNET_ALLOW_ACC to let the compiler choose. */
#ifdef YUNET_ALLOW_ACC
#define I(v) ((int)(v))
#else
static inline int I(int v) { __asm__("" : "+r"(v)); return v; }
#endif

#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

/* requantise: floor(acc * M / 2^(16+sh)).  |acc| < 2^31, M < 2^16, sh 0..31.
   t = (acc >> 16) * M + ((acc & 0xFFFF) * M >> 16) is exact floor(acc*M/2^16) without 64-bit math. */
static inline int yk_rq(int acc, unsigned M, int sh)
{
    int t = I(acc >> 16) * (int)M + (int)((I(acc & 0xFFFF) * M) >> 16);
    return t >> sh;
}

/* ------------------------------------------------------------------ layer kernels */

/* first conv: 3x3, stride 2, pad 1, 1 -> 16 channels, ReLU, uint8 out.
   r0, r1, r2: input rows 2y-1, 2y, 2y+1 (NULL = zero row), width 2*wout.  w: [9][16] */
static void conv0_ref(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int x0, int x1,
                      const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh, yk_u8 *out)
{
    const yk_u8 *rows[3];
    int x, co, ky, kx;
    rows[0] = r0; rows[1] = r1; rows[2] = r2;
    for (x = x0; x < x1; x++) {
        for (co = 0; co < 16; co++) {
            int acc = bias[co];
            for (ky = 0; ky < 3; ky++) {
                const yk_u8 *r = rows[ky];
                if (!r)
                    continue;
                for (kx = 0; kx < 3; kx++) {
                    int xi = 2 * x + kx - 1;
                    if (xi < 0)
                        continue;
                    acc += I(r[xi]) * I(w[(ky * 3 + kx) * 16 + co]);
                }
            }
            acc = yk_rq(acc, M[co], sh[co]);
            out[x * 16 + co] = (yk_u8)CLAMP(acc, 0, 255);
        }
    }
}

/* pointwise 1x1: uint8 in (npix x ci), w [co][ci] int8, int8 out (npix x co), no ReLU */
static void pw_ref(const yk_u8 *in, int npix, int ci, const yk_s8 *w, const yk_s32 *bias,
           const yk_u16 *M, const yk_u8 *sh, int co, yk_u8 *out)
{
    int p, o, i;
    for (p = 0; p < npix; p++, in += ci, out += co) {
        const yk_s8 *wr = w;
        for (o = 0; o < co; o++, wr += ci) {
            int acc = bias[o];
            for (i = 0; i < ci; i += 2)          /* ci is even (16/32/64) */
                acc += I(in[i]) * I(wr[i]) + I(in[i + 1]) * I(wr[i + 1]);
            acc = yk_rq(acc, M[o], sh[o]);
            out[o] = (yk_u8)CLAMP(acc, -128, 127);
        }
    }
}

/* depthwise 3x3, stride 1, pad 1, one output row.  r0, r1, r2: int8 rows y-1, y, y+1 (NULL = zero
   row), each wd x c.  w: [9][c].  out clamped to lo..hi: 0..255 (ReLU, uint8) or -128..127 (heads). */
static void dw_ref(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int wd, int c, int x0, int x1,
                   const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh,
                   int lo, int hi, yk_u8 *out)
{
    const yk_s8 *rows[3];
    int x, ch, ky, kx;
    rows[0] = (const yk_s8 *)r0; rows[1] = (const yk_s8 *)r1; rows[2] = (const yk_s8 *)r2;
    for (x = x0; x < x1; x++) {
        int k0 = x == 0 ? 1 : 0, k1 = x == wd - 1 ? 1 : 2;
        for (ch = 0; ch < c; ch++) {
            int acc = bias[ch];
            for (ky = 0; ky < 3; ky++) {
                const yk_s8 *r = rows[ky];
                if (!r)
                    continue;
                r += (x - 1) * c + ch;
                for (kx = k0; kx <= k1; kx++)
                    acc += I(r[kx * c]) * I(w[(ky * 3 + kx) * c + ch]);
            }
            acc = yk_rq(acc, M[ch], sh[ch]);
            out[x * c + ch] = (yk_u8)CLAMP(acc, lo, hi);
        }
    }
}

/* ---- public kernels: reference loops above, or (default) the same arithmetic with the channel
   count as a compile-time constant, 2 output channels per pass (pw) and constant displacements.
   -DYUNET_REF_KERNELS selects the plain reference loops only. */
#ifndef YUNET_REF_KERNELS
static inline void pw_fast(const yk_u8 *in, int npix, const int ci, const yk_s8 *w, const yk_s32 *bias,
                           const yk_u16 *M, const yk_u8 *sh, int co, yk_u8 *out)
{
    int p, o, i;
    for (p = 0; p < npix; p++, in += ci, out += co) {
        const yk_s8 *w0 = w;
        for (o = 0; o < co; o += 2, w0 += 2 * ci) {
            int a0 = bias[o], a1 = bias[o + 1];
            for (i = 0; i < ci; i += 4) {
                int x0 = I(in[i]), x1 = I(in[i + 1]), x2 = I(in[i + 2]), x3 = I(in[i + 3]);
                a0 += x0 * I(w0[i]) + x1 * I(w0[i + 1]) + x2 * I(w0[i + 2]) + x3 * I(w0[i + 3]);
                a1 += x0 * I(w0[ci + i]) + x1 * I(w0[ci + i + 1]) + x2 * I(w0[ci + i + 2]) + x3 * I(w0[ci + i + 3]);
            }
            a0 = yk_rq(a0, M[o], sh[o]);
            a1 = yk_rq(a1, M[o + 1], sh[o + 1]);
            out[o] = (yk_u8)CLAMP(a0, -128, 127);
            out[o + 1] = (yk_u8)CLAMP(a1, -128, 127);
        }
    }
}

static inline void dw_fast(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int wd, const int c,
                           const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh,
                           int lo, int hi, yk_u8 *out)
{
    int x, ch;
    for (ch = 0; ch < c; ch++) {           /* channel outer: one channel's 9 weights stay near */
        const yk_s8 *p0 = (const yk_s8 *)r0 + ch, *p1 = (const yk_s8 *)r1 + ch, *p2 = (const yk_s8 *)r2 + ch;
        const yk_s8 *wk = w + ch;
        int b = bias[ch], m = M[ch], s = sh[ch];
        yk_u8 *o = out + c + ch;
        for (x = 1; x < wd - 1; x++, p0 += c, p1 += c, p2 += c, o += c) {
            int acc = b;
            acc += I(p0[0]) * I(wk[0]) + I(p0[c]) * I(wk[c]) + I(p0[2 * c]) * I(wk[2 * c]);
            acc += I(p1[0]) * I(wk[3 * c]) + I(p1[c]) * I(wk[4 * c]) + I(p1[2 * c]) * I(wk[5 * c]);
            acc += I(p2[0]) * I(wk[6 * c]) + I(p2[c]) * I(wk[7 * c]) + I(p2[2 * c]) * I(wk[8 * c]);
            acc = yk_rq(acc, (unsigned)m, s);
            o[0] = (yk_u8)CLAMP(acc, lo, hi);
        }
    }
}

static inline void conv0_fast(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int wout,
                              const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh, yk_u8 *out)
{
    int x, co;
    for (x = 1; x < wout; x++) {
        const yk_u8 *a = r0 + 2 * x - 1, *b = r1 + 2 * x - 1, *d = r2 + 2 * x - 1;
        int v0 = I(a[0]), v1 = I(a[1]), v2 = I(a[2]), v3 = I(b[0]), v4 = I(b[1]), v5 = I(b[2]);
        int v6 = I(d[0]), v7 = I(d[1]), v8 = I(d[2]);
        yk_u8 *o = out + x * 16;
        for (co = 0; co < 16; co++) {
            int acc = bias[co] + v0 * I(w[co]) + v1 * I(w[16 + co]) + v2 * I(w[32 + co]) + v3 * I(w[48 + co]) +
                      v4 * I(w[64 + co]) + v5 * I(w[80 + co]) + v6 * I(w[96 + co]) + v7 * I(w[112 + co]) +
                      v8 * I(w[128 + co]);
            acc = yk_rq(acc, M[co], sh[co]);
            o[co] = (yk_u8)CLAMP(acc, 0, 255);
        }
    }
}
#endif

void yk_pw(const yk_u8 *in, int npix, int ci, const yk_s8 *w, const yk_s32 *bias,
           const yk_u16 *M, const yk_u8 *sh, int co, yk_u8 *out)
{
#ifndef YUNET_REF_KERNELS
    if (!(co & 1)) {
        if (ci == 64) { pw_fast(in, npix, 64, w, bias, M, sh, co, out); return; }
        if (ci == 32) { pw_fast(in, npix, 32, w, bias, M, sh, co, out); return; }
        if (ci == 16) { pw_fast(in, npix, 16, w, bias, M, sh, co, out); return; }
    }
#endif
    pw_ref(in, npix, ci, w, bias, M, sh, co, out);
}

void yk_dw_row(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int wd, int c,
               const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh,
               int lo, int hi, yk_u8 *out)
{
#ifndef YUNET_REF_KERNELS
    if (r0 && r2 && wd >= 3 && (c == 64 || c == 32 || c == 16 || c == 6)) {
        if (c == 64) dw_fast(r0, r1, r2, wd, 64, w, bias, M, sh, lo, hi, out);
        else if (c == 32) dw_fast(r0, r1, r2, wd, 32, w, bias, M, sh, lo, hi, out);
        else if (c == 16) dw_fast(r0, r1, r2, wd, 16, w, bias, M, sh, lo, hi, out);
        else dw_fast(r0, r1, r2, wd, 6, w, bias, M, sh, lo, hi, out);
        dw_ref(r0, r1, r2, wd, c, 0, 1, w, bias, M, sh, lo, hi, out);
        dw_ref(r0, r1, r2, wd, c, wd - 1, wd, w, bias, M, sh, lo, hi, out);
        return;
    }
#endif
    dw_ref(r0, r1, r2, wd, c, 0, wd, w, bias, M, sh, lo, hi, out);
}

void yk_conv0_row(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int wout,
                  const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh, yk_u8 *out)
{
#ifndef YUNET_REF_KERNELS
    if (r0 && r1 && r2 && wout >= 2) {
        conv0_fast(r0, r1, r2, wout, w, bias, M, sh, out);
        conv0_ref(r0, r1, r2, 0, 1, w, bias, M, sh, out);
        return;
    }
#endif
    conv0_ref(r0, r1, r2, 0, wout, w, bias, M, sh, out);
}

/* 2x2 max pool, stride 2, of two uint8 rows (2*wout x c) */
void yk_maxpool2_row(const yk_u8 *r0, const yk_u8 *r1, int wout, int c, yk_u8 *out)
{
    int x, ch;
    for (x = 0; x < wout; x++, r0 += 2 * c, r1 += 2 * c, out += c)
        for (ch = 0; ch < c; ch++) {
            int a = r0[ch], b = r0[c + ch], d = r1[ch], e = r1[c + ch];
            if (b > a) a = b;
            if (d > a) a = d;
            if (e > a) a = e;
            out[ch] = (yk_u8)a;
        }
}

/* skip row (w x c, uint8) += nearest-upsampled coarse row (w/2 x c), in place:
   skip = clamp((skip*Ma + coarse*Mb + 2^(S-1)) >> S, 0, 255) */
void yk_upadd_row(yk_u8 *skip, const yk_u8 *coarse, int w, int c,
                  const yk_u16 *Ma, const yk_u16 *Mb, int S)
{
    int x, ch, rnd = 1 << (S - 1);
    for (x = 0; x < w; x++, skip += c) {
        const yk_u8 *cr = coarse + (x >> 1) * c;
        for (ch = 0; ch < c; ch++) {
            int v = (I(skip[ch]) * I(Ma[ch]) + I(cr[ch]) * I(Mb[ch]) + rnd) >> S;
            skip[ch] = (yk_u8)CLAMP(v, 0, 255);
        }
    }
}

/* decode one head level (int8 map hs x ws x 6: cls, obj, bx, by, bw, bh) into the candidate list */
void yk_decode_level(yunet_ctx *ctx, const yk_u8 *map, int ws, int hs, const yk_dec *d)
{
    int r, cc, s = d->stride;
    for (r = 0; r < hs; r++)
        for (cc = 0; cc < ws; cc++, map += 6) {
            const yk_s8 *v = (const yk_s8 *)map;
            yk_s32 sc2 = (yk_s32)(I(d->sig_cls[v[0] + 128]) * I(d->sig_obj[v[1] + 128]));
            yk_s32 cx, cy, w, h;
            yk_cand *k;
            ctx->seq++;
            if (sc2 < ctx->thr2)
                continue;
            cx = cc * s * 16 + ((I(v[2]) * d->kx + 2048) >> 12);
            cy = r * s * 16 + ((I(v[3]) * d->ky + 2048) >> 12);
            w = d->expw[v[4] + 128];
            h = d->exph[v[5] + 128];
            if (ctx->ncand < YUNET_NCAND)
                k = &ctx->cand[ctx->ncand++];
            else {                                /* replace the weakest (latest among equals) */
                int i, j = 0;
                for (i = 1; i < YUNET_NCAND; i++)
                    if (ctx->cand[i].sc2 < ctx->cand[j].sc2 ||
                        (ctx->cand[i].sc2 == ctx->cand[j].sc2 && ctx->cand[i].seq > ctx->cand[j].seq))
                        j = i;
                if (sc2 <= ctx->cand[j].sc2)
                    continue;
                k = &ctx->cand[j];
            }
            k->sc2 = sc2; k->seq = ctx->seq;
            k->x = cx - (w >> 1); k->y = cy - (h >> 1); k->w = w; k->h = h;
        }
}

/* ------------------------------------------------------------------ blob */
static yk_u32 rd32(const yk_u8 *p) { return ((yk_u32)p[0] << 24) | ((yk_u32)p[1] << 16) | ((yk_u32)p[2] << 8) | p[3]; }
static int rd16(const yk_u8 *p) { return (p[0] << 8) | p[1]; }
static yk_u32 pad4(yk_u32 n) { return (n + 3) & ~3u; }

static void swap32(yk_u8 *p, int n)
{
    for (; n > 0; n--, p += 4) { yk_u8 t = p[0]; p[0] = p[3]; p[3] = t; t = p[1]; p[1] = p[2]; p[2] = t; }
}
static void swap16(yk_u8 *p, int n)
{
    for (; n > 0; n--, p += 2) { yk_u8 t = p[0]; p[0] = p[1]; p[1] = t; }
}

/* walk the records; when swap is set, convert multi-byte fields to little-endian in place */
static int parse(yunet_ctx *c, yk_u8 *b, yk_u32 len, int swap)
{
    yk_u32 o = 16;
    int nl = 0, nu = 0, nd = 0, rec;
    for (rec = 0; rec < b[6]; rec++) {
        int typ, a, bb, cc, n;
        if (o + 8 > len) return -2;
        typ = b[o]; a = rd16(b + o + 2); bb = rd16(b + o + 4); cc = rd16(b + o + 6);
        o += 8;
        if (typ >= 1 && typ <= 3) {
            yk_conv *L;
            int nw = typ == 2 ? a * bb : 9 * bb;
            n = bb;
            if (nl >= YUNET_NLAYERS || o + 4 * n + pad4(2 * n) + pad4(n) + pad4(nw) > len) return -3;
            L = &c->L[nl++];
            L->ci = a; L->co = bb;
            if (swap) swap32(b + o, n);
            L->bias = (const yk_s32 *)(b + o); o += 4 * n;
            if (swap) swap16(b + o, n);
            L->M = (const yk_u16 *)(b + o); o += pad4(2 * n);
            L->sh = b + o; o += pad4(n);
            L->w = (const yk_s8 *)(b + o); o += pad4(nw);
        } else if (typ == 4) {
            yk_upadd *U;
            if (nu >= 2 || o + 2 * pad4(2 * a) > len) return -4;
            U = &c->U[nu++];
            U->c = a; U->S = cc;
            if (swap) swap16(b + o, a);
            U->Ma = (const yk_u16 *)(b + o); o += pad4(2 * a);
            if (swap) swap16(b + o, a);
            U->Mb = (const yk_u16 *)(b + o); o += pad4(2 * a);
        } else if (typ == 5) {
            yk_dec *D;
            if (nd >= 3 || o + 8 + 4 * 512 > len) return -5;
            D = &c->D[nd++];
            D->stride = bb;
            if (swap) { swap32(b + o, 2); swap16(b + o + 8, 4 * 256); }
            D->kx = *(const yk_s32 *)(b + o); D->ky = *(const yk_s32 *)(b + o + 4); o += 8;
            D->sig_cls = (const yk_u16 *)(b + o); o += 512;
            D->sig_obj = (const yk_u16 *)(b + o); o += 512;
            D->expw = (const yk_u16 *)(b + o); o += 512;
            D->exph = (const yk_u16 *)(b + o); o += 512;
        } else
            return -6;
    }
    return (nl == YUNET_NLAYERS && nu == 2 && nd == 3) ? 0 : -7;
}

int yunet_init(yunet_ctx *c, void *blob, yk_u32 blob_len)
{
    yk_u8 *b = (yk_u8 *)blob;
    union { yk_u32 i; yk_u8 c[4]; } e;
    int little, r;
    yk_u32 i, sum = 0;
    c->ready = 0;
    if (((unsigned long)b & 3) || blob_len < 16 || b[0] != 'Y' || b[1] != 'U' || b[2] != 'N' || b[3] != '8' || b[4] != 1)
        return -1;
    if (rd32(b + 8) > blob_len) return -1;
    blob_len = rd32(b + 8);
    e.i = 1; little = e.c[0] == 1;
    if (b[5] == 0) {                       /* big-endian content as written by quant.py */
        for (i = 16; i < blob_len; i++) sum += b[i];
        if (sum != rd32(b + 12)) return -8;
        if (little) {
            if (parse(c, b, blob_len, 1)) return -9;
            b[5] = 1;                      /* converted to little-endian */
        }
    } else if (!little)
        return -10;
    r = parse(c, b, blob_len, 0);
    if (r) return r;
    c->ready = 1;
    return 0;
}

/* ------------------------------------------------------------------ schedule
 * Tensors live in one arena of 64 units, unit u = (Wp/4)*(Hp/4) bytes; offsets in quarter units q.
 *   id  tensor        res   C   offset(q)
 *   1   189 (B0 out)  /4   16    0        7  214 / 252   /8  64  128     13 232  /32 64   8
 *   2   193           /4   16  128        8  215         /16 64    0     14 236  /32 64 208
 *   3   197           /4   32    0        9  219         /16 64   16     15 246  /16 64 224
 *   4   201           /4   32  128       10  223 / 242   /16 64  192     16 256  /8  64   0
 *   5   206           /8   64    0       11  224         /32 64    0     17 h8   /8   6  64
 *   6   210           /8   64   64       12  228         /32 64    4     18 h16  /16  6  72
 *                                                                        19 h32  /32  6  76
 * Scratch after the arena: ring 3 rows x 16*Wp, tmp 2 rows x 16*Wp, stem row 8*Wp bytes. */
static const yk_u8 T_SHIFT[20] = { 0, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 5, 5, 4, 3, 3, 4, 5 };
static const yk_u8 T_C[20]     = { 1, 16, 16, 32, 32, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 6, 6, 6 };
static const yk_u8 T_OFF[20]   = { 0, 0, 128, 0, 128, 0, 64, 128, 0, 16, 192, 0, 4, 8, 208, 224, 0, 64, 72, 76 };

enum { OP_BLOCK, OP_POOL, OP_UPADD, OP_DECODE };
typedef struct { yk_u8 kind, layer, src, dst, pool, head; } yk_op;
static const yk_op OPS[] = {
    { OP_BLOCK, 0, 0, 1, 1, 0 },          /* stem: conv0 + B0 + pool */
    { OP_BLOCK, 1, 1, 2, 0, 0 },  { OP_BLOCK, 2, 2, 3, 0, 0 },  { OP_BLOCK, 3, 3, 4, 0, 0 },
    { OP_BLOCK, 4, 4, 5, 1, 0 },
    { OP_BLOCK, 5, 5, 6, 0, 0 },  { OP_BLOCK, 6, 6, 7, 0, 0 },
    { OP_POOL, 0, 7, 8, 0, 0 },
    { OP_BLOCK, 7, 8, 9, 0, 0 },  { OP_BLOCK, 8, 9, 10, 0, 0 },
    { OP_POOL, 0, 10, 11, 0, 0 },
    { OP_BLOCK, 9, 11, 12, 0, 0 }, { OP_BLOCK, 10, 12, 13, 0, 0 }, { OP_BLOCK, 11, 13, 14, 0, 0 },
    { OP_UPADD, 0, 14, 10, 0, 0 },        /* 242 = 223 + up(236), in place */
    { OP_BLOCK, 12, 10, 15, 0, 0 },
    { OP_UPADD, 1, 15, 7, 0, 0 },         /* 252 = 214 + up(246), in place */
    { OP_BLOCK, 13, 7, 16, 0, 0 },
    { OP_BLOCK, 14, 16, 17, 0, 1 },       /* heads: layers 29+2l (pw 64->6), 30+2l (dw) */
    { OP_BLOCK, 15, 15, 18, 0, 1 },
    { OP_BLOCK, 16, 14, 19, 0, 1 },
    { OP_DECODE, 0, 0, 0, 0, 0 },
};
#define NOPS ((int)(sizeof(OPS) / sizeof(OPS[0])))

yk_u32 yunet_work_size(int w, int h)
{
    int Wp = (w + 31) & ~31, Hp = (h + 31) & ~31;
    if (w <= 0 || h <= 0 || Wp > 2048 || Hp > 2048)
        return 0;
    /* 64 units + scratch; + 3 zero-padded input rows when the width is not a multiple of 32 */
    return (yk_u32)Wp * Hp * 4 + 88u * Wp + (w != Wp ? 3u * Wp : 0u);
}

static yk_u8 *T(yunet_ctx *c, int id) { return c->work + c->q * T_OFF[id]; }

int yunet_start(yunet_ctx *c, const yk_u8 *img, int w, int h, int pitch,
                void *work, yk_u32 work_len, int thr_q15)
{
    yk_u32 need = yunet_work_size(w, h);
    if (!c->ready) return -1;
    if (!need || work_len < need || ((unsigned long)work & 3)) return -2;
    c->img = img; c->iw = w; c->ih = h; c->pitch = pitch;
    c->Wp = (w + 31) & ~31; c->Hp = (h + 31) & ~31;
    c->work = (yk_u8 *)work;
    c->q = (yk_u32)c->Wp * c->Hp / 64;
    c->ring = c->work + 256 * c->q;
    c->tmp = c->ring + 48 * c->Wp;
    c->stemrow = c->tmp + 32 * c->Wp;
    c->padrows = w != c->Wp ? c->stemrow + 8 * c->Wp : 0;
    c->op = 0; c->row = 0; c->pw_next = 0; c->state = 0;
    c->thr2 = (yk_s32)thr_q15 * thr_q15;
    c->seq = 0; c->ncand = 0; c->nfaces = 0;
    return 0;
}

int yunet_image_released(const yunet_ctx *c) { return c->op > 0; }

static yk_s32 isqrt(yk_s32 n)
{
    yk_s32 r = 0, b = 1 << 30;
    while (b > n) b >>= 2;
    while (b) {
        if (n >= r + b) { n -= r + b; r = (r >> 1) + b; }
        else r >>= 1;
        b >>= 2;
    }
    return r;
}

static void clipbox(const yk_cand *k, yk_s32 W16, yk_s32 H16, yk_s32 *o)
{
    yk_s32 x1 = k->x, y1 = k->y, x2 = k->x + k->w, y2 = k->y + k->h;
    o[0] = CLAMP(x1, 0, W16); o[1] = CLAMP(y1, 0, H16); o[2] = CLAMP(x2, 0, W16); o[3] = CLAMP(y2, 0, H16);
}

static void finish(yunet_ctx *c)
{
    int i, j, n = c->ncand;
    yk_s32 W16 = c->iw * 16, H16 = c->ih * 16;
    yk_cand *k = c->cand;
    /* sort by score desc, then discovery order (insertion sort, stable) */
    for (i = 1; i < n; i++) {
        yk_cand t = k[i];
        for (j = i; j > 0 && (k[j - 1].sc2 < t.sc2 || (k[j - 1].sc2 == t.sc2 && k[j - 1].seq > t.seq)); j--)
            k[j] = k[j - 1];
        k[j] = t;
    }
    c->nfaces = 0;
    for (i = 0; i < n && c->nfaces < YUNET_MAX_FACES; i++) {
        yk_s32 a[4], b[4], aa, sup = 0;
        if (c->iw < c->Wp && k[i].x + (k[i].w >> 1) >= W16)
            continue;                    /* centre in the right-hand padding: not a face */
        clipbox(&k[i], W16, H16, a);
        aa = (a[2] - a[0]) * (a[3] - a[1]);
        for (j = 0; j < c->nfaces && !sup; j++) {
            yk_cand kk;
            yk_s32 ka, iw, ih, inter;
            kk.x = c->faces[j].x; kk.y = c->faces[j].y; kk.w = c->faces[j].w; kk.h = c->faces[j].h;
            clipbox(&kk, W16, H16, b);
            ka = (b[2] - b[0]) * (b[3] - b[1]);
            iw = (a[2] < b[2] ? a[2] : b[2]) - (a[0] > b[0] ? a[0] : b[0]);
            ih = (a[3] < b[3] ? a[3] : b[3]) - (a[1] > b[1] ? a[1] : b[1]);
            if (iw <= 0 || ih <= 0) continue;
            inter = iw * ih;
            if (inter * 10 > (aa + ka - inter) * 3) sup = 1;      /* IoU > 0.3 */
        }
        if (!sup) {
            yunet_face *f = &c->faces[c->nfaces++];
            f->x = k[i].x; f->y = k[i].y; f->w = k[i].w; f->h = k[i].h; f->score = isqrt(k[i].sc2);
        }
    }
}

/* one dw output row of a block (op row y); returns MACs done */
static yk_u32 block_row(yunet_ctx *c, const yk_op *op)
{
    int stem = op->src == 0;
    int li_pw = op->head ? 29 + 2 * (op->layer - 14) : (stem ? 1 : 1 + 2 * op->layer);
    const yk_conv *Lp = &c->L[li_pw], *Ld = &c->L[li_pw + 1];
    int sh = stem ? 1 : T_SHIFT[op->src];          /* resolution of pw/dw */
    int wd = c->Wp >> sh, hd = c->Hp >> sh, co = Lp->co, ci = Lp->ci;
    yk_u32 slot = (yk_u32)wd * co, macs = 0;
    int y = c->row;
    const yk_u8 *src = stem ? 0 : T(c, op->src);
    yk_u8 *out;
    /* pw rows up to y+1 into the 3-row ring */
    while (c->pw_next <= y + 1 && c->pw_next < hd) {
        int r = c->pw_next;
        const yk_u8 *in;
        if (stem) {
            const yk_u8 *rr[3];
            int k;
            for (k = 0; k < 3; k++) {
                int iy = 2 * r - 1 + k;
                rr[k] = (iy >= 0 && iy < c->ih) ? c->img + (yk_u32)iy * c->pitch : 0;
                if (rr[k] && c->padrows) {           /* width not a multiple of 32: zero-pad on the right */
                    yk_u8 *d = c->padrows + k * c->Wp;
                    int x;
                    for (x = 0; x < c->iw; x++) d[x] = rr[k][x];
                    for (; x < c->Wp; x++) d[x] = 0;
                    rr[k] = d;
                }
            }
            yk_conv0_row(rr[0], rr[1], rr[2], wd, c->L[0].w, c->L[0].bias, c->L[0].M, c->L[0].sh, c->stemrow);
            in = c->stemrow;
            macs += 9u * 16 * wd;
        } else
            in = src + (yk_u32)r * wd * ci;
        yk_pw(in, wd, ci, Lp->w, Lp->bias, Lp->M, Lp->sh, co, c->ring + (r % 3) * slot);
        macs += (yk_u32)wd * ci * co;
        c->pw_next++;
    }
    if (op->pool)
        out = c->tmp + (y & 1) * slot;
    else
        out = T(c, op->dst) + (yk_u32)y * slot;
    yk_dw_row(y > 0 ? c->ring + ((y - 1) % 3) * slot : 0, c->ring + (y % 3) * slot,
              y + 1 < hd ? c->ring + ((y + 1) % 3) * slot : 0, wd, co, Ld->w, Ld->bias, Ld->M, Ld->sh,
              op->head ? -128 : 0, op->head ? 127 : 255, out);
    macs += 9u * slot;
    if (op->pool && (y & 1))
        yk_maxpool2_row(c->tmp, c->tmp + slot, wd >> 1, co, T(c, op->dst) + (yk_u32)(y >> 1) * (wd >> 1) * co);
    if (++c->row == hd) { c->row = 0; c->pw_next = 0; c->op++; }
    return macs;
}

int yunet_step(yunet_ctx *c, yk_u32 budget)
{
    yk_u32 done = 0;
    if (!c->ready || !c->work) return -1;
    while (c->op < NOPS) {
        const yk_op *op = &OPS[c->op];
        if (op->kind == OP_BLOCK)
            done += block_row(c, op);
        else if (op->kind == OP_POOL) {
            int sh = T_SHIFT[op->dst], wo = c->Wp >> sh, ho = c->Hp >> sh, C = T_C[op->dst];
            const yk_u8 *in = T(c, op->src) + (yk_u32)c->row * 2 * (2 * wo) * C;
            yk_maxpool2_row(in, in + 2 * wo * C, wo, C, T(c, op->dst) + (yk_u32)c->row * wo * C);
            done += (yk_u32)wo * C;
            if (++c->row == ho) { c->row = 0; c->op++; }
        } else if (op->kind == OP_UPADD) {
            int sh = T_SHIFT[op->dst], wo = c->Wp >> sh, ho = c->Hp >> sh, C = T_C[op->dst];
            const yk_upadd *U = &c->U[op->layer];
            yk_upadd_row(T(c, op->dst) + (yk_u32)c->row * wo * C,
                         T(c, op->src) + (yk_u32)(c->row >> 1) * (wo >> 1) * C, wo, C, U->Ma, U->Mb, U->S);
            done += (yk_u32)wo * C * 2;
            if (++c->row == ho) { c->row = 0; c->op++; }
        } else {
            int l;
            for (l = 0; l < 3; l++)
                yk_decode_level(c, T(c, 17 + l), c->Wp >> (3 + l), c->Hp >> (3 + l), &c->D[l]);
            finish(c);
            c->op++;
            return 1;
        }
        if (done >= budget) break;
    }
    return c->op >= NOPS ? 1 : 0;
}

int yunet_result(const yunet_ctx *c, yunet_face *out, int max)
{
    int i, n = c->op >= NOPS ? c->nfaces : 0;
    if (n > max) n = max;
    for (i = 0; i < n; i++) out[i] = c->faces[i];
    return n;
}

int yunet_detect(yunet_ctx *c, const yk_u8 *img, int w, int h, int pitch, void *work,
                 yk_u32 work_len, int thr_q15, yunet_face *out, int max)
{
    int r = yunet_start(c, img, w, h, pitch, work, work_len, thr_q15);
    if (r) return r;
    while ((r = yunet_step(c, 0xFFFFFFFFu)) == 0)
        ;
    if (r < 0) return r;
    return yunet_result(c, out, max);
}

const yk_u8 *yunet_head_map(const yunet_ctx *c, int level)
{
    return c->work + c->q * T_OFF[17 + level];
}
