/* test module: no detection, reports one fixed "face" box in the frame centre (visible as a face frame on
   the live view), counts calls.  Proves loading + execution from the card. */
#include "mod.h"
static u32 calls;
int mod_init(void) { calls = 0; return 0; }
u32 mod_pass(u32 ctx, u32 hits, u32 stop, u32 passp)
{
    volatile u32 *H = (volatile u32 *)hits, *C = (volatile u32 *)ctx;
    u32 w = C[1], h = C[2];
    (void)stop;
    calls++;
    H[0] = 1; H[1] = 0;
    H[2] = w / 2 - w / 10; H[3] = h / 2 - w / 10;     /* x0, y0 */
    H[4] = w / 2 + w / 10; H[5] = h / 2 + w / 10;     /* x1, y1 */
    H[6] = 0; H[7] = 0; H[8] = 0;
    *(volatile u32 *)passp = 1000;                    /* ends FUN_202ca480's pass loop */
    return 0;
}
