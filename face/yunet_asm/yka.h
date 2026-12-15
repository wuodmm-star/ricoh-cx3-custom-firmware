/* yka.h - internal data formats and the assembly kernel interface of yunet_asm.
 *
 * SH word ("split-half lanes"): one 32-bit word holds two 8-bit values of the same channel and row,
 *     word = u0 + (u1 << 23),   0 <= u0, u1 <= 255,
 * u0 = pixel x, u1 = pixel x + h, h = ceil(Wd / 2) words per row and channel.  A pixel >= Wd (odd Wd)
 * is a padding lane.  MACWHI/MACWLO (32 x 16 bit, product at ACC bit 0) multiply both lanes by one
 * weight, so one instruction does two MACs; the 56-bit accumulator holds two lane sums
 *     ACC = L0' + L1 * 2^23,  L0' = L0 + 2^22 (offset, makes the lane-0 field non-negative).
 *
 * R tensors (ReLU / pool / up-add outputs = pointwise inputs, uint8):  [row][x][c] words.
 * S ring (pointwise outputs = depthwise inputs, int8 q stored as u = q + 128):
 *     [c][slot 0..3][h + 2] words, row r in slot r & 3, each segment = VL, L_0 .. L_{h-1}, VR with
 *     VL = (128, lane0 of L_{h-1}) = left neighbours of lanes 0/1 of L_0, VR = (lane1 of L_0, 128).
 * Head maps (depthwise S output, C = 6): [row][x][6] words, converted to int8 HWC afterwards.
 *
 * Per-channel records (built by yunet_init_asm from the blob; all words):
 *     [0] Ihi [1] Ilo   accumulator start value (bias b in both lanes, + 2^22 in lane 0), 56 bit
 *     [2] M   [3] sh    [4] K0 = (OFS << sh) - 64*M   [5] K1 = OFS << sh   (OFS = 128 for S output)
 *     pointwise: [6 ..] (w[o][2k] << 16) | (w[o][2k+1] & 0xffff), k < ci/2      -> 6 + ci/2 words
 *     depthwise / conv0: [6] w0|w1 [7] w2|w3 [8] w4|w5 [9] w6|w7 [10] w8|0 [11] 0  -> 12 words
 *     (depthwise b = bias - 128 * sum(w): folds the +128 of the S input format.)
 * requant per lane:  t = floor(L * M / 2^16) (MULWLO + MVFACMI);  u = clamp((t + K) >> sh, 0, 255)
 * yka_conv0 reads the first words of the record after the 16th (prefetch of the next channel's
 * accumulator); the conv0 records are followed by the layer-1 records, so the read stays in wbuf.
 * Loop ends: the depthwise and pointwise x loops stop when the output pointer equals the row end
 * exactly (stride 4c resp. 4), so h >= 1 and the strides must be as documented below.
 */
#ifndef YKA_H
#define YKA_H
#include "yunet.h"

#define YKA_OFF   (1 << 22)
#define YKA_PADW  (128u + (128u << 23))        /* S-format word of two zeros */

typedef struct {               /* pointwise, nrows rows of h SH words, ci inputs, co outputs */
    const yk_u32 *in;          /*  0 R rows, contiguous */
    yk_u32 *out;               /*  4 S ring: segment start (VL) of channel 0, first row */
    const yk_u32 *rec;         /*  8 co records of 6 + ci/2 words */
    int h;                     /* 12 */
    int nrows;                 /* 16 1 or 2; row r goes to out + r*(h+2) (+ o*cstride) */
    int co;                    /* 20 */
    int cstride;               /* 24 bytes between the segments of channel o and o+1 */
    int oddfix;                /* 28 1: odd width, lane 1 of L_{h-1} is padding (forced to 128) */
} yka_pw_t;

typedef struct {               /* depthwise 3x3, one output row */
    const yk_u32 *r0, *r1, *r2;/*  0  4  8 segment starts (VL) of channel 0, rows y-1, y, y+1 */
    int s0, s1, s2;            /* 12 16 20 bytes added after a channel's h+2 words were read */
    yk_u32 *out;               /* 24 [x][c] words */
    const yk_u32 *rec;         /* 28 c records of 12 words */
    int h;                     /* 32 */
    int c;                     /* 36 */
    int span;                  /* 40 h * c * 4 (bytes of one output row) */
} yka_dw_t;

typedef struct {               /* conv0 3x3 stride 2, 1 -> 16, ReLU, one output row */
    const yk_u8 *r0, *r1, *r2; /*  0  4  8 input rows 2y-1, 2y, 2y+1 (zero row if missing), 4h bytes */
    yk_u32 *out;               /* 12 [x][16] words */
    const yk_u32 *rec;         /* 16 16 records of 12 words */
    int h;                     /* 20 output words per row (output width 2h) */
} yka_c0_t;

typedef struct {               /* 2x2 max pool of two R rows, h_in = 2*hout, lane aligned */
    const yk_u32 *r0, *r1;     /*  0  4 */
    yk_u32 *out;               /*  8 */
    int hout;                  /* 12 */
    int c;                     /* 16 */
} yka_pool_t;

typedef struct {               /* skip = clamp((skip*Ma + coarse*Mb + 2^(S-1)) >> S, 0, 255) */
    yk_u32 *skip;              /*  0 R row, h words per channel, in place */
    const yk_u32 *coarse;      /*  4 R row of the coarse map, h/2 words per channel */
    const yk_u32 *rec;         /*  8 c words (Mb << 16) | Ma */
    int h;                     /* 12 even */
    int c;                     /* 16 */
    int S;                     /* 20 */
} yka_up_t;

/* kernels (assembly in *.S, C model in yka_cmodel.c with the same names + _c) */
void yka_pw16(const yka_pw_t *p);
void yka_pw32(const yka_pw_t *p);
void yka_pw64(const yka_pw_t *p);
void yka_dwr16(const yka_dw_t *p);
void yka_dwr32(const yka_dw_t *p);
void yka_dwr64(const yka_dw_t *p);
void yka_dwl6(const yka_dw_t *p);
void yka_conv0(const yka_c0_t *p);
void yka_pool(const yka_pool_t *p);
void yka_upadd(const yka_up_t *p);
/* decode scan: cells whose score^2 >= thr2; writes cell indices to hits, returns their number */
int  yka_dscan(const yk_u8 *map, int ncells, const yk_u16 *sig_cls, const yk_u16 *sig_obj,
               yk_s32 thr2, yk_u32 *hits);

void yka_pw_c(const yka_pw_t *p, int ci);
void yka_dw_c(const yka_dw_t *p, int relu);
void yka_conv0_c(const yka_c0_t *p);
void yka_pool_c(const yka_pool_t *p);
void yka_upadd_c(const yka_up_t *p);
int  yka_dscan_c(const yk_u8 *map, int ncells, const yk_u16 *sig_cls, const yk_u16 *sig_obj,
                 yk_s32 thr2, yk_u32 *hits);
#endif
