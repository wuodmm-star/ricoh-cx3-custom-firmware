/* yunet.h (yunet_asm variant: assembly kernels, see README.txt) - integer-only YuNet face detector (grey input) for small CPUs without FPU.
 *
 * Model: OpenCV zoo face_detection_yunet_2023mar, first conv folded for a luma input, int8 weights,
 * 8-bit activations, per-channel scales (see REPORT.txt).  No malloc, no libc, no float.
 * Byte-order independent: the weight blob is big-endian; on a little-endian host yunet_init()
 * converts it IN PLACE once (so the blob must then be writable); on a big-endian CPU it is only read.
 *
 * Input: 8-bit grey image of any size up to 2048x2048; it is zero-padded at the right and the bottom
 * to multiples of 32 (like OpenCV).  Sizes used: 160x120 and 128x96 (landscape), 120x160 and
 * 96x128 (portrait, see yunet_frame.h).  When the width is not a multiple of 32, faces whose box
 * centre falls in the right-hand padding are dropped.
 *
 * Usage (incremental):
 *     yunet_init(&ctx, blob, blob_len);                        once
 *     yunet_start(&ctx, img, 160, 120, pitch, work, yunet_work_size(160,120), thr_q15);
 *     while (yunet_step(&ctx, 2000000) == 0) { ...return to the scheduler, call again later... }
 *     n = yunet_result(&ctx, faces, YUNET_MAX_FACES);
 * The image is read only while the first op (stem, ~18 % of the MACs) runs:
 * yunet_image_released() becomes 1 after that, then the image buffer may change.
 * The work buffer must stay untouched between yunet_start() and the last yunet_step().
 */
#ifndef YUNET_H
#define YUNET_H

#define YUNET_MAX_FACES  16
#define YUNET_NCAND      64      /* candidates kept before NMS */
#define YUNET_NLAYERS    35      /* conv0, 14 x (pw, dw), 3 x (head pw, head dw) */

typedef signed char    yk_s8;
typedef unsigned char  yk_u8;
typedef short          yk_s16;
typedef unsigned short yk_u16;
typedef int            yk_s32;
typedef unsigned int   yk_u32;

typedef struct {               /* one face; boxes in 1/16 pixel of the input image */
    yk_s32 x, y, w, h;         /* top-left corner and size, may extend past the image */
    yk_s32 score;              /* 0..32767 = score 0..1 (sqrt(cls*obj) as in OpenCV) */
} yunet_face;

typedef struct {               /* conv layer: pointers into the blob */
    const yk_s32 *bias;
    const yk_u16 *M;
    const yk_u8  *sh;
    const yk_s8  *w;
    int ci, co;
} yk_conv;

typedef struct { const yk_u16 *Ma, *Mb; int c, S; } yk_upadd;
typedef struct { yk_s32 kx, ky; const yk_u16 *sig_cls, *sig_obj, *expw, *exph; int stride; } yk_dec;

typedef struct {
    yk_s32 sc2, seq, x, y, w, h;
} yk_cand;

typedef struct yunet_ctx {
    /* model (filled by yunet_init) */
    yk_conv L[YUNET_NLAYERS];
    yk_upadd U[2];
    yk_dec D[3];
    int ready;
    /* run state (yunet_start / yunet_step) */
    const yk_u8 *img;
    int iw, ih, pitch, Wp, Hp;
    yk_u8 *work;
    yk_u32 q;                 /* bytes per quarter-unit = Wp*Hp/64 */
    yk_u8 *ring, *tmp, *stemrow;
    int op, row, pw_next, state;
    yk_s32 thr2, seq;
    int ncand, nfaces;
    yk_cand cand[YUNET_NCAND];
    yunet_face faces[YUNET_MAX_FACES];
    yk_u8 *padrows;           /* (added last) 3 zero-padded input rows when width % 32 != 0 */
    /* ---- yunet_asm additions (yunet_init_asm / yunet_start) */
    int asm_ready;
    yk_u32 *rec[YUNET_NLAYERS];   /* expanded per-channel records (see yunet_asm.c / README) */
    yk_u32 *urec[2];              /* up-add: one word (Mb << 16 | Ma) per channel */
    yk_u32 *zrow, *padseg, *r32, *hS[3], *hits;
    yk_u8 *hmap[3];
    yk_u32 ring_w;                /* ring size in words */
} yunet_ctx;

/* ---- driver API */
int      yunet_init(yunet_ctx *c, void *blob, yk_u32 blob_len);     /* 0 ok, <0 bad blob */
yk_u32   yunet_work_size(int w, int h);                               /* bytes, 0 if unsupported */
int      yunet_start(yunet_ctx *c, const yk_u8 *img, int w, int h, int pitch,
                     void *work, yk_u32 work_len, int score_thr_q15);   /* 0 ok, <0 error */
int      yunet_step(yunet_ctx *c, yk_u32 budget_macs);  /* 0 = call again, 1 = done, <0 error.
                                     processes whole rows until about budget_macs MACs are done
                                     (at least one row); see REPORT.txt for the row sizes. */
int      yunet_image_released(const yunet_ctx *c);
int      yunet_result(const yunet_ctx *c, yunet_face *out, int max);
int      yunet_detect(yunet_ctx *c, const yk_u8 *img, int w, int h, int pitch, void *work,
                      yk_u32 work_len, int score_thr_q15, yunet_face *out, int max);  /* one shot */
const yk_u8 *yunet_head_map(const yunet_ctx *c, int level);  /* test only: int8 map, 6 ch HWC */

/* ---- yunet_asm: expanded weights for the assembly kernels.  Call once after yunet_init():
 *     static yk_u32 wbuf[...]; yunet_init_asm(&ctx, wbuf, yunet_wbuf_size(&ctx));
 * wbuf must stay valid and untouched while the detector is used.  Returns 0, or <0 when the blob
 * violates a range the kernels rely on (then use the plain C library instead). */
yk_u32   yunet_wbuf_size(const yunet_ctx *c);                         /* bytes */
int      yunet_init_asm(yunet_ctx *c, void *wbuf, yk_u32 wbuf_len);

/* ---- layer kernels: the bit-exact C reference for hand-written assembly.
 * Activations are HWC (channel-last) byte arrays; C is 16/32/64 (6 for heads), so every pixel
 * starts on a 4-byte boundary when the buffer does.  requant: see yk_rq() in yunet.c. */
void yk_conv0_row(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int wout,
                  const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh, yk_u8 *out);
void yk_pw(const yk_u8 *in, int npix, int ci, const yk_s8 *w, const yk_s32 *bias,
           const yk_u16 *M, const yk_u8 *sh, int co, yk_u8 *out);
void yk_dw_row(const yk_u8 *r0, const yk_u8 *r1, const yk_u8 *r2, int wd, int c,
               const yk_s8 *w, const yk_s32 *bias, const yk_u16 *M, const yk_u8 *sh,
               int lo, int hi, yk_u8 *out);
void yk_maxpool2_row(const yk_u8 *r0, const yk_u8 *r1, int wout, int c, yk_u8 *out);
void yk_upadd_row(yk_u8 *skip, const yk_u8 *coarse, int w, int c,
                  const yk_u16 *Ma, const yk_u16 *Mb, int S);
void yk_decode_level(yunet_ctx *ctx, const yk_u8 *map, int ws, int hs, const yk_dec *d);

#endif
