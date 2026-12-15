/* portrait test frames: U = upright 240x320 (frame320 2:3-area-scaled into the middle), S1/S2 = what the
   sensor sees for orientation codes 1/2 (module rotates S1 clockwise, S2 anticlockwise to get U back) */
#include <stdio.h>
#include <string.h>
#include "yunet.h"
#include "yunet_frame.h"
static unsigned char F[240][320], U[320][240], S1[240][320], S2[240][320], in[160 * 128], inU[160 * 120];
static unsigned char work[400000], blob[100000];
int main(void)
{
    yunet_ctx c; yunet_face f[16]; int x, y, n, dw, dh, k, rot;
    FILE *p = fopen("../../frame320.raw", "rb"); fread(F, 1, sizeof F, p); fclose(p);
    p = fopen("../../../yunet_asm/ref/yunet_w_ft.bin", "rb"); n = fread(blob, 1, sizeof blob, p); fclose(p);
    if (yunet_init(&c, blob, n)) return 1;
    memset(U, 128, sizeof U);
    for (y = 0; y < 180; y++) for (x = 0; x < 240; x++) U[70 + y][x] = F[y * 4 / 3][x * 4 / 3];
    /* S1: U rotated anticlockwise -> rotating S1 clockwise gives U.  S1[r][c] = U[c][239-r]... derive:
       clockwise rotation R of S (240 rows x 320 cols) has R[i][j] = S[239-j][i] (R: 320 rows x 240 cols) */
    for (y = 0; y < 320; y++) for (x = 0; x < 240; x++) { S1[239 - x][y] = U[y][x]; S2[x][319 - y] = U[y][x]; }
    p = fopen("portrait_s1.raw", "wb"); fwrite(S1, 1, sizeof S1, p); fclose(p);
    p = fopen("portrait_s2.raw", "wb"); fwrite(S2, 1, sizeof S2, p); fclose(p);
    p = fopen("portrait_u.raw", "wb"); fwrite(U, 1, sizeof U, p); fclose(p);
    p = 0;
    for (y = 0; y < 160; y++) for (x = 0; x < 120; x++)          /* U 2x2 average, as the helper does */
        inU[y * 120 + x] = (U[2*y][2*x] + U[2*y][2*x+1] + U[2*y+1][2*x] + U[2*y+1][2*x+1] + 2) >> 2;
    for (k = 1; k <= 2; k++) {
        unsigned char (*S)[320] = k == 1 ? S1 : S2;
        rot = k == 1 ? 1 : 3;
        yunet_frame_input(&S[0][0], 320, 240, 320, 160, rot, in, &dw, &dh);
        if (k == 1) { FILE *q = fopen("portrait_in.raw", "wb"); fwrite(in, 1, 120 * 160, q); fclose(q); }
        printf("code %d rot %d input %dx%d equal-to-upright %s\n", k, rot, dw, dh,
               dw == 120 && dh == 160 && !memcmp(in, inU, sizeof inU) ? "YES" : "NO");
        n = yunet_detect(&c, in, dw, dh, dw, work, yunet_work_size(dw, dh), 24576, f, 16);
        yunet_faces_to_frame(f, n, rot, 160, 120, 320);
        for (x = 0; x < n; x++) {
            int bx = f[x].x / 8, by = f[x].y / 8, bw = f[x].w / 8, bh = f[x].h / 8;
            if (bx < 0) { bw += bx; bx = 0; }
            if (by < 0) { bh += by; by = 0; }
            if (bx + bw > 640) bw = 640 - bx;
            if (by + bh > 480) bh = 480 - by;
            printf("EXP%d %d %d %d %d\n", k, bx, by, bw, bh);
        }
    }
    return 0;
}
