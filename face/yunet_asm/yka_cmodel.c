/* yka_cmodel.c - C model of the assembly kernels (same data formats, see yka.h).
 * The accumulator is modelled with 64-bit integers exactly as the M32R MACW/MULWLO sequence
 * computes it; used for host tests and as the reference in the kernel unit tests. */
#include "yka.h"

typedef long long s64;

static int wk(const yk_u32 *R, int k)            /* tap k of a 12-word dw / conv0 record */
{
    yk_u32 v = R[6 + (k >> 1)];
    return (k & 1) ? (int)(yk_s16)(v & 0xffff) : (int)(yk_s16)(v >> 16);
}

static s64 acc_init(const yk_u32 *R)
{
    return (s64)(((unsigned long long)(yk_s32)R[0] << 32) | R[1]);
}

static yk_u32 lane_out(s64 acc, const yk_u32 *R)
{
    s64 L0 = acc & 0x7fffff, L1 = acc >> 23;
    int M = (int)(yk_s16)(R[2] & 0xffff), sh = (int)R[3];
    int t0 = (int)((L0 * M) >> 16), t1 = (int)((L1 * M) >> 16);
    int v0 = (t0 + (int)R[4]) >> sh, v1 = (t1 + (int)R[5]) >> sh;
    if (v0 < 0) v0 = 0; else if (v0 > 255) v0 = 255;
    if (v1 < 0) v1 = 0; else if (v1 > 255) v1 = 255;
    return (yk_u32)v0 | ((yk_u32)v1 << 23);
}

void yka_pw_c(const yka_pw_t *p, int ci)
{
    int o, r, x, i, h = p->h, rs = 6 + ci / 2;
    for (o = 0; o < p->co; o++) {
        const yk_u32 *R = p->rec + o * rs;
        for (r = 0; r < p->nrows; r++) {
            yk_u32 *seg = (yk_u32 *)((yk_u8 *)p->out + o * p->cstride) + r * (h + 2);
            const yk_u32 *in = p->in + r * h * ci;
            for (x = 0; x < h; x++, in += ci) {
                s64 acc = acc_init(R);
                for (i = 0; i < ci; i += 2) {
                    yk_u32 w = R[6 + i / 2];
                    acc += (s64)(yk_s32)in[i] * (yk_s16)(w >> 16);
                    acc += (s64)(yk_s32)in[i + 1] * (yk_s16)(w & 0xffff);
                }
                seg[1 + x] = lane_out(acc, R);
            }
            if (p->oddfix)
                seg[h] = (seg[h] & 0x7fffff) | (128u << 23);
            seg[0] = 128u + ((seg[h] & 255u) << 23);
            seg[h + 1] = (seg[1] >> 23) + (128u << 23);
        }
    }
}

void yka_dw_c(const yka_dw_t *p, int relu)
{
    int c, x, h = p->h;
    const yk_u32 *a = p->r0, *b = p->r1, *d = p->r2;
    (void)relu;                     /* the record's K0/K1 select the output format */
    for (c = 0; c < p->c; c++) {
        const yk_u32 *R = p->rec + 12 * c;
        for (x = 0; x < h; x++) {
            s64 acc = acc_init(R);
            acc += (s64)(yk_s32)a[x] * wk(R, 0) + (s64)(yk_s32)a[x + 1] * wk(R, 1) + (s64)(yk_s32)a[x + 2] * wk(R, 2);
            acc += (s64)(yk_s32)b[x] * wk(R, 3) + (s64)(yk_s32)b[x + 1] * wk(R, 4) + (s64)(yk_s32)b[x + 2] * wk(R, 5);
            acc += (s64)(yk_s32)d[x] * wk(R, 6) + (s64)(yk_s32)d[x + 1] * wk(R, 7) + (s64)(yk_s32)d[x + 2] * wk(R, 8);
            p->out[x * p->c + c] = lane_out(acc, R);
        }
        a = (const yk_u32 *)((const yk_u8 *)(a + h + 2) + p->s0);
        b = (const yk_u32 *)((const yk_u8 *)(b + h + 2) + p->s1);
        d = (const yk_u32 *)((const yk_u8 *)(d + h + 2) + p->s2);
    }
}

void yka_conv0_c(const yka_c0_t *p)
{
    int x, co, k, h = p->h;
    const yk_u8 *rows[3];
    rows[0] = p->r0; rows[1] = p->r1; rows[2] = p->r2;
    for (x = 0; x < h; x++)
        for (co = 0; co < 16; co++) {
            const yk_u32 *R = p->rec + 12 * co;
            s64 acc = acc_init(R);
            for (k = 0; k < 9; k++) {
                const yk_u8 *r = rows[k / 3];
                int c0 = 2 * x - 1 + k % 3, c1 = 2 * (x + h) - 1 + k % 3;
                yk_u32 z = (c0 >= 0 ? r[c0] : 0) + ((yk_u32)r[c1] << 23);
                acc += (s64)z * wk(R, k);
            }
            p->out[x * 16 + co] = lane_out(acc, R);
        }
}

static yk_u32 lmax(yk_u32 a, yk_u32 b)
{
    yk_u32 a0 = a & 0x7fffff, a1 = a >> 23, b0 = b & 0x7fffff, b1 = b >> 23;
    return (a0 > b0 ? a0 : b0) | ((a1 > b1 ? a1 : b1) << 23);
}

void yka_pool_c(const yka_pool_t *p)
{
    int x, c, C = p->c;
    for (x = 0; x < p->hout; x++)
        for (c = 0; c < C; c++) {
            const yk_u32 *a = p->r0 + 2 * x * C + c, *b = p->r1 + 2 * x * C + c;
            p->out[x * C + c] = lmax(lmax(a[0], a[C]), lmax(b[0], b[C]));
        }
}

void yka_upadd_c(const yka_up_t *p)
{
    int x, c, l, C = p->c, rnd = 1 << (p->S - 1);
    for (x = 0; x < p->h; x++)
        for (c = 0; c < C; c++) {
            yk_u32 s = p->skip[x * C + c], k = p->coarse[(x >> 1) * C + c], o = 0;
            int Ma = (int)(p->rec[c] & 0xffff), Mb = (int)(p->rec[c] >> 16);
            for (l = 0; l < 2; l++) {
                int u = (int)(l ? s >> 23 : s & 0x7fffff), cv = (int)(l ? k >> 23 : k & 0x7fffff);
                int v = (u * Ma + cv * Mb + rnd) >> p->S;
                if (v > 255) v = 255;
                o |= (yk_u32)v << (23 * l);
            }
            p->skip[x * C + c] = o;
        }
}

int yka_dscan_c(const yk_u8 *map, int ncells, const yk_u16 *sig_cls, const yk_u16 *sig_obj,
                yk_s32 thr2, yk_u32 *hits)
{
    int i, n = 0;
    for (i = 0; i < ncells; i++, map += 6) {
        yk_s32 sc2 = (yk_s32)sig_cls[(yk_s8)map[0] + 128] * (yk_s32)sig_obj[(yk_s8)map[1] + 128];
        if (sc2 >= thr2)
            hits[n++] = (yk_u32)i;
    }
    return n;
}

#ifdef YKA_CMODEL            /* host build: the kernel names resolve to the C model */
void yka_pw16(const yka_pw_t *p) { yka_pw_c(p, 16); }
void yka_pw32(const yka_pw_t *p) { yka_pw_c(p, 32); }
void yka_pw64(const yka_pw_t *p) { yka_pw_c(p, 64); }
void yka_dwr16(const yka_dw_t *p) { yka_dw_c(p, 1); }
void yka_dwr32(const yka_dw_t *p) { yka_dw_c(p, 1); }
void yka_dwr64(const yka_dw_t *p) { yka_dw_c(p, 1); }
void yka_dwl6(const yka_dw_t *p) { yka_dw_c(p, 0); }
void yka_conv0(const yka_c0_t *p) { yka_conv0_c(p); }
void yka_pool(const yka_pool_t *p) { yka_pool_c(p); }
void yka_upadd(const yka_up_t *p) { yka_upadd_c(p); }
int  yka_dscan(const yk_u8 *map, int ncells, const yk_u16 *sig_cls, const yk_u16 *sig_obj,
               yk_s32 thr2, yk_u32 *hits) { return yka_dscan_c(map, ncells, sig_cls, sig_obj, thr2, hits); }
#endif
