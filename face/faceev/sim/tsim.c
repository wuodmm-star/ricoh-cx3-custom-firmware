/* faceev in the simulator: luminance scaled by x - x/4 - x/32 - x/64 in all three places, nothing else touched */
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
extern int sim_write(int, const void *, int);
extern void call_faceev(u32 *out);
volatile u16 fake_L;
static u8 adj[0x2000];
static void out(const char *s) { int n = 0; while (s[n]) n++; sim_write(1, s, n); }
static void num(u32 v) { char b[12]; int k = 11; b[k] = 0; do { b[--k] = '0' + v % 10; v /= 10; } while (v); out(b + k); }
static int fails;
static void check(int ok, const char *what) { if (!ok) { fails++; out("FAIL "); out(what); out("\n"); } }
int main(void)
{
    static const u16 L[] = {0, 1, 17, 64, 100, 136, 272, 1000, 1088, 4095, 65535};
    *(volatile u32 *)0x20138a34 = (u32)adj;
    for (unsigned i = 0; i < sizeof L / sizeof L[0]; i++) {
        u32 r[12];
        u32 x = L[i], want = x - (x >> 2) - (x >> 5) - (x >> 6);
        for (int k = 0; k < 0x2000; k++) adj[k] = 0xa5;
        fake_L = L[i];
        call_faceev(r);
        u16 a = *(u16 *)(adj + 0x1dce), b = *(u16 *)(adj + 0x1dd0), c = *(volatile u16 *)0x206b7424;
        out("L="); num(x); out(" -> "); num(a); out(" "); num(b); out(" "); num(c); out(" (want "); num(want); out(")\n");
        check(a == want && b == want && c == want, "scaled value");
        for (int k = 0; k < 10; k++) check(r[k] == 0x40404004u + k, "r4..r13 preserved");
        check(r[10] == 0x345678 && r[11] == 0x9abcdef0u, "accumulator preserved");
        int other = 0;
        for (int k = 0; k < 0x2000; k++) if ((k < 0x1dce || k > 0x1dd1) && adj[k] != 0xa5) other++;
        check(other == 0, "no other adj byte written");
    }
    out(fails ? "faceev sim: FAIL\n" : "faceev sim: all checks ok\n");
    return fails;
}
