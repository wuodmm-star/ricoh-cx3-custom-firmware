/* grain kernel test in the m32r gdb simulator.  stdout: per case 32-byte header
   {w, h, pitch, gs, vs, seed, ret, ok} (big-endian u32) + input plane + output plane. */
typedef unsigned int u32; typedef unsigned char u8;
extern int sim_write(int, const void *, int);
extern void call_grain(u32 *job, u32 *out);
#define IMG ((u8 *)0x20700000)
#define SCR ((u8 *)0x20680000)
static void out(const char *s) { int n = 0; while (s[n]) n++; sim_write(2, s, n); }
static void hex(u32 v) { char b[11]; int i; b[0] = ' '; for (i = 0; i < 8; i++) b[1 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; b[9] = 0; out(b); }
#define inp ((u8 *)0x20800000)
static const u32 C[][6] = {      /* w (px), h, pitch (bytes), gs, vs, seed */
    {640, 480, 1280, 3, 2, 1234}, {176, 150, 384, 1, 3, 7}, {64, 64, 128, 0, 1, 0},
    {128, 70, 256, 2, 0, 99}, {100, 40, 224, 2, 2, 5}, {64, 32, 128, 0, 0, 5}, {656, 129, 1400, 2, 1, 0xdeadbeef},
    {64, 32, 120, 1, 1, 3}, {2736, 40, 7296, 3, 3, 77}, {360, 48, 720, 2, 2, 11}, {1944, 20, 3888, 3, 1, 12},
    {24, 16, 48, 1, 1, 1}, {16, 8193, 32, 1, 1, 1}, {16, 8192, 32, 1, 3, 2}, {8, 16, 16, 1, 1, 1},
};
int main(void)
{
    int k, i, x, y, bad = 0;
    for (k = 0; k < (int)(sizeof C / sizeof C[0]); k++) {
        u32 w = C[k][0], h = C[k][1], p = C[k][2], job[7], r[8], hd[8];
        for (y = 0; y < (int)h; y++) for (x = 0; x < (int)p; x++)
            inp[y * p + x] = IMG[y * p + x] = (u8)(x * 3 + y * 2 + ((x ^ y) & 31) + (x * y >> 7));
        for (i = 0; i < 21248; i++) SCR[i] = 0xa5;
        job[0] = (u32)IMG; job[1] = p; job[2] = w; job[3] = h; job[4] = (u32)SCR; job[5] = C[k][5];
        job[6] = (C[k][3] << 24) | (C[k][4] << 16) | 0x7777;
        call_grain(job, r);
        int ok = 1;
        for (i = 1; i <= 6; i++) if (r[i] != 0x40404008u + (i - 1)) ok = 0;
        if (r[7] != 0) ok = 0;
        out("case"); hex(k); out(" ret"); hex(r[0]); out(ok ? " regs+sp ok\n" : " REGS/SP BAD\n");
        if (!ok) bad++;
        hd[0] = w; hd[1] = h; hd[2] = p; hd[3] = C[k][3]; hd[4] = C[k][4]; hd[5] = C[k][5]; hd[6] = r[0]; hd[7] = ok;
        sim_write(1, hd, 32); sim_write(1, inp, p * h); sim_write(1, IMG, p * h);
    }
    out(bad ? "REG CHECK FAILED\n" : "all register checks ok\n");
    return 0;
}
