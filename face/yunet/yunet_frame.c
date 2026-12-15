/* yunet_frame.c - see yunet_frame.h */
#include "yunet_frame.h"

int yunet_rot_for_orientation(int code, int rot_for_code2, int rot_for_code3)
{
    return code == 2 ? rot_for_code2 : code == 3 ? rot_for_code3 : 0;
}

static void put(yk_u8 *dst, int lw, int lh, int rot, int x, int y, int v)
{
    if (rot == 1)      dst[x * lh + (lh - 1 - y)] = (yk_u8)v;          /* R[x][lh-1-y], width lh */
    else if (rot == 3) dst[(lw - 1 - x) * lh + y] = (yk_u8)v;          /* R[lw-1-x][y], width lh */
    else if (rot == 2) dst[(lh - 1 - y) * lw + (lw - 1 - x)] = (yk_u8)v;
    else               dst[y * lw + x] = (yk_u8)v;
}

int yunet_frame_input(const yk_u8 *frame, int fw, int fh, int fpitch, int lw, int rot,
                      yk_u8 *dst, int *dw, int *dh)
{
    int lh, x, y;
    if (rot < 0 || rot > 3) return -1;
    if (fw == 2 * lw && (fh & 1) == 0) {                     /* factor 2: 2x2 box */
        lh = fh / 2;
        for (y = 0; y < lh; y++) {
            const yk_u8 *a = frame + (yk_u32)(2 * y) * fpitch, *b = a + fpitch;
            for (x = 0; x < lw; x++)
                put(dst, lw, lh, rot, x, y, (a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2);
        }
    } else if (2 * fw == 5 * lw && (2 * fh) % 5 == 0) {      /* factor 2.5: weights (2,2,1) / (1,2,2) */
        lh = 2 * fh / 5;
        for (y = 0; y < lh; y++) {
            int y0 = (5 * y) >> 1, wy0 = (y & 1) ? 1 : 2, wy2 = (y & 1) ? 2 : 1;
            const yk_u8 *r0 = frame + (yk_u32)y0 * fpitch, *r1 = r0 + fpitch, *r2 = r1 + fpitch;
            for (x = 0; x < lw; x++) {
                int x0 = (5 * x) >> 1, wx0 = (x & 1) ? 1 : 2, wx2 = (x & 1) ? 2 : 1;
                int h0 = wx0 * r0[x0] + 2 * r0[x0 + 1] + wx2 * r0[x0 + 2];
                int h1 = wx0 * r1[x0] + 2 * r1[x0 + 1] + wx2 * r1[x0 + 2];
                int h2 = wx0 * r2[x0] + 2 * r2[x0 + 1] + wx2 * r2[x0 + 2];
                int s = wy0 * h0 + 2 * h1 + wy2 * h2;            /* <= 25*255 */
                put(dst, lw, lh, rot, x, y, (s * 2621 + 32768) >> 16);
            }
        }
    } else
        return -2;
    if (rot == 1 || rot == 3) { *dw = lh; *dh = lw; } else { *dw = lw; *dh = lh; }
    return 0;
}

void yunet_faces_to_frame(yunet_face *f, int n, int rot, int lw, int lh, int fw)
{
    int i;
    yk_s32 W16 = lw * 16, H16 = lh * 16;
    for (i = 0; i < n; i++, f++) {
        yk_s32 x = f->x, y = f->y, w = f->w, h = f->h;
        if (rot == 1)      { f->x = y; f->y = H16 - (x + w); f->w = h; f->h = w; }
        else if (rot == 3) { f->x = W16 - (y + h); f->y = x; f->w = h; f->h = w; }
        else if (rot == 2) { f->x = W16 - (x + w); f->y = H16 - (y + h); }
        if (fw == 2 * lw) { f->x *= 2; f->y *= 2; f->w *= 2; f->h *= 2; }
        else { f->x = (f->x * 5) >> 1; f->y = (f->y * 5) >> 1; f->w = (f->w * 5) >> 1; f->h = (f->h * 5) >> 1; }
    }
}
