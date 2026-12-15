/* FACEDET.BIN module interface (loader in firmware <-> detector module on the card) */
#ifndef FD_MOD_H
#define FD_MOD_H
typedef unsigned int u32;
#define FD_MAGIC    0x46445431u            /* "FDT1" */
#define FD_ADDR     0x22ec9c00u            /* stock classifier copy buffer 0x22ec9bf8 (fixed: the stock blob
                                              holds absolute pointers into it), rounded up to 32 */
#define FD_MAX      0x000e3000u            /* image + bss must fit (buffer is 0xe33b1 bytes from 0x22ec9bf8) */
struct fd_hdr {
    u32 magic, ver, size, bss;              /* size: bytes of the file (multiple of 4, header included) */
    u32 sum_a, sum_b;                       /* Fletcher-style sums over the words from offset 32 to size */
    u32 init;                               /* int init(void): 0 = use the module, else stock detector */
    u32 pass;                               /* u32 pass(ctx, hits, stop, passp): replaces FUN_202ca100 */
    /* ver 2 only (hybrid mode, hardware face detector running): */
    u32 bg;                                 /* u32 bg(void), 1 = a detection finished: called from the face task's mode-1 loop */
    u32 merge;                              /* void merge(arr): hardware result array (10 x 16 bytes) before
                                               the stock callback 0x202cb098 sorts and publishes it */
};
#endif
