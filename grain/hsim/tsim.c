/* hook test: stdout per case = 136-byte record (u32 BE) + frame before + frame after */
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
extern int sim_write(int, const void *, int);
extern void call_hook(u8 *img, u32 *out);
extern u32 rec[26];
u8 sysinfo[0x200];
#define IMG ((u8 *)0x20900000)
#define FRAME ((u8 *)0x80700000)
#define INP ((u8 *)0x20800000)
#define SCR_UNCACHED 0x80680000u
#define W 320
#define H 240
#define P 640
static void out(const char *s) { int n = 0; while (s[n]) n++; sim_write(2, s, n); }
/* name, kind 0xd, scene 0x6f, 0x61, aspect, row 0x1b2, code 0x1ae, scratch size, take result, getpri,
   raw img+7, base override (0 = FRAME + row0 * P), e4 override, window w, h, first row, H43 */
struct tc { const char *n; u8 kind, scene, x61, asp, row, code; u32 scr, take; int pri; u8 raw; u32 base, e4; u32 w, h, r0, h43; };
static const struct tc C[] = {
    {"Tri-X row 4, normal shot", 0, 0, 0, 0, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"continuous (kind 1)", 1, 0, 0, 0, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"scene 0x15", 0, 0x15, 0, 0, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"scene 5", 0, 5, 0, 0, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"Setting row 3 (no effect)", 0, 0, 0, 0, 3, 4, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"NR semaphore busy", 0, 0, 0, 0, 16, 5, 0xc3c000, 5, 27, 0, 0, 0, W, H, 0, H},
    {"row 10 but code 9 -> Velvia", 0, 0, 0, 0, 10, 9, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"0x61 + 1:1", 0, 0, 1, 3, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"0x61 + 3:2 (allowed)", 0, 0, 1, 1, 16, 5, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"scratch too small", 0, 0, 0, 0, 4, 3, 1000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"X-Pro row 16, getpri < 0", 0, 0, 0, 0, 16, 5, 0xc3c000, 0, -1, 0, 0, 0, W, H, 0, H},
    {"row 0, code 12 -> C2R[0]", 0, 0, 0, 0, 0, 12, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H},
    {"RAW + JPEG", 0, 0, 0, 0, 4, 3, 0xc3c000, 0, 27, 1, 0, 0, W, H, 0, H},
    {"base not 0x8...", 0, 0, 0, 0, 4, 3, 0xc3c000, 0, 27, 0, 0x20700000, 0, W, H, 0, H},
    {"NR buffer not 0x8...", 0, 0, 0, 0, 4, 3, 0xc3c000, 0, 27, 0, 0, 0x20680000, W, H, 0, H},
    {"window 1 row too tall", 0, 0, 0, 0, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, H, 0, H - 1},
    {"3:2 crop rows 20..219", 0, 0, 0, 1, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, 200, 20, H},
    {"crop 1 row past the end", 0, 0, 0, 1, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, W, 200, 41, H},
    {"1:1 crop 8-px edge 232 wide", 0, 0, 0, 3, 4, 3, 0xc3c000, 0, 27, 0, 0, 0, 232, H, 0, H},
};
int main(void)
{
    int k, i;
    for (k = 0; k < (int)(sizeof C / sizeof C[0]); k++) {
        const struct tc *t = &C[k];
        u32 r[8], hd[34];
        for (i = 0; i < 0x1c4; i++) IMG[i] = 0;
        IMG[5] = 8; IMG[6] = t->asp; IMG[7] = t->raw; IMG[0xd] = t->kind; IMG[0x61] = t->x61; IMG[0x6f] = t->scene;
        *(u32 *)(IMG + 0xe4) = t->e4 ? t->e4 : SCR_UNCACHED; *(u32 *)(IMG + 0xe8) = t->scr;
        *(u32 *)(IMG + 0x100) = t->base ? t->base : (u32)FRAME + t->r0 * P;
        *(u32 *)(IMG + 0x104) = (u32)FRAME; *(u16 *)(IMG + 0x108) = P; *(u16 *)(IMG + 0x10c) = t->h43;
        sysinfo[0x1b2] = t->row; sysinfo[0x1ae] = t->code;
        for (i = 0; i < 26; i++) rec[i] = 0;
        rec[17] = t->w; rec[18] = t->h; rec[19] = t->take; rec[20] = (u32)t->pri;
        for (i = 0; i < P * H; i++) INP[i] = FRAME[i] = (u8)(i * 7 + (i >> 9) * 3 + ((i >> 4) & 15));
        call_hook(IMG, r);
        for (i = 0; i < 8; i++) hd[i] = r[i];
        for (i = 0; i < 26; i++) hd[8 + i] = rec[i];
        sim_write(1, hd, 136); sim_write(1, INP, P * H); sim_write(1, FRAME, P * H);
        out("case done\n");
    }
    return 0;
}
