/* rec80 in the gdb simulator.  Messages go to fd 2; the layer-3 plane after the "draw" case goes to fd 1
   (raw 640x480 palette indices) so the host can compare it with ../expect_plane.bin. */
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
extern int sim_write(int, const void *, int);
extern void call_rec80(u32 r8val, u32 *out);
extern volatile u32 fill_calls, bad_layer, show_args[5];
#define PLANE ((volatile u8 *)0x20858000)
#define FLAG (*(volatile u32 *)0x2044fccc)
#define VGA (*(volatile u32 *)0x206e407c)
static void out(const char *s) { int n = 0; while (s[n]) n++; sim_write(2, s, n); }
static void num(u32 v) { char b[12]; int k = 11; b[k] = 0; do { b[--k] = '0' + v % 10; v /= 10; } while (v); out(b + k); }
static int fails;
static void check(int ok, const char *what) { if (!ok) { fails++; out("FAIL "); out(what); out("\n"); } else { out("ok   "); out(what); out("\n"); } }

static void prep(u32 flag, u32 vga)
{
    for (int i = 0; i < 640 * 480; i++) PLANE[i] = 0xa5;
    FLAG = flag; VGA = vga; fill_calls = 0; bad_layer = 0;
    for (int i = 0; i < 5; i++) show_args[i] = 0;
}

static void common(const char *name, u32 r8, const u32 *r)
{
    out("-- "); out(name); out("\n");
    check(show_args[3] == 1, "FUN_202f3df8 called once");
    check(show_args[0] == 3 && show_args[1] == 0 && show_args[2] == 0, "FUN_202f3df8 args (3, 0, 0)");
    check(show_args[4] == r8, "r8 unchanged at FUN_202f3df8");
    check(r[0] == r8, "r8 preserved");
    int ok = 1;
    for (int k = 1; k < 6; k++) ok &= r[k] == 0x40404009u + k - 1;
    check(ok, "r9..r13 preserved");
    check(r[6] == 0, "sp preserved");
}

static int untouched(void)
{
    for (int i = 0; i < 640 * 480; i++) if (PLANE[i] != 0xa5) return 0;
    return 1;
}

int main(void)
{
    u32 r[7];
    /* 1: msg 0xb, shooting flag set, VGA -> draw */
    prep(1, 1); call_rec80(0x58, r);
    common("msg 0xb, flag 1, VGA 1: draws", 0x58, r);
    check(bad_layer == 0, "all fills on layer 3");
    check(fill_calls == 5 + 76, "fill calls = 5 + runs");
    int other = 0, white = 0;
    for (int i = 0; i < 640 * 480; i++) { if (PLANE[i] == 0x03) white++; else if (PLANE[i] != 0xff) other++; }
    check(other == 0, "plane only black (0xff) / white (0x03)");
    out("white pixels "); num(white); out("\n");
    sim_write(1, (const void *)PLANE, 640 * 480);
    /* 2: other message -> stock */
    prep(1, 1); call_rec80(0x50, r);
    common("msg 0xa: stock", 0x50, r);
    check(fill_calls == 0 && untouched(), "nothing drawn");
    /* 3: flag 0 (caller without the post-shot flag) -> v17 draws as well */
    prep(0, 1); call_rec80(0x58, r);
    common("msg 0xb, flag 0: draws (v17)", 0x58, r);
    check(fill_calls == 5 + 76, "fill calls = 5 + runs (flag 0)");
    /* 4: QVGA OSD -> stock */
    prep(1, 0); call_rec80(0x58, r);
    common("msg 0xb, flag 1, VGA 0: stock", 0x58, r);
    check(fill_calls == 0 && untouched(), "nothing drawn");
    /* 5: draw twice in a row (second shot) gives the same picture */
    prep(1, 1); call_rec80(0x58, r); call_rec80(0x58, r);
    check(show_args[3] == 2 && fill_calls == 2 * 81, "second call draws again");
    out(fails ? "rec80 sim: FAIL\n" : "rec80 sim: all checks ok\n");
    return fails;
}
