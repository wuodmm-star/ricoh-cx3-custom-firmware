/*
 * loadimg.h - loader for the firmware update container ("MLAUNCH3" style).
 *
 * Layout (all fields big-endian):
 *   0x000  16-byte magic
 *   0x010  model/version word, 0x018 build date/time (BCD)
 *   0x020  16 segment entries of 20 bytes:
 *            file_off (relative to 0x200), load_addr, size, bss_addr, bss_size
 *          an entry with load_addr 0xffffffff, or with size 0 and bss_size 0,
 *          is unused
 *   0x160  trailer: entry, payload_end, file_end, checksum, flag(1)
 *   0x200  payload
 */
#ifndef LOADIMG_H
#define LOADIMG_H

#include <stdint.h>
#include <stddef.h>
#include "m32r_core.h"

#define FW_HDR_SIZE  0x200u
#define FW_MAX_SEG   16

typedef struct {
    uint32_t off;        /* file offset relative to FW_HDR_SIZE */
    uint32_t load;       /* load address                        */
    uint32_t size;       /* bytes to copy                       */
    uint32_t bss;        /* address of the range to clear       */
    uint32_t bss_size;   /* bytes to clear                      */
    int      used;
} fw_segment;

typedef struct {
    uint8_t    magic[16];
    uint32_t   version;        /* word at 0x10                    */
    uint8_t    build[8];       /* bytes at 0x18                   */
    uint32_t   entry;          /* trailer word 0 (entry point?)   */
    uint32_t   payload_end;    /* trailer word 1                  */
    uint32_t   file_end;       /* trailer word 2 (= file length)  */
    uint32_t   checksum;       /* trailer word 3 (not verified)   */
    uint32_t   flag;           /* trailer word 4 (1)              */
    int        nused;
    fw_segment seg[FW_MAX_SEG];
} fw_info;

/* Parse the header.  Returns 0 on success; on failure returns -1 and writes
   a message to err (if not NULL).                                          */
int fw_parse(const uint8_t *file, size_t len, fw_info *info, char *err, size_t errlen);

/* Copy every used segment to its load address and zero its bss range.
   All target ranges must lie inside RAM blocks registered with
   m32r_add_ram(); otherwise nothing is loaded and -1 is returned.
   The copy goes straight to host memory (no MMIO / watch callbacks).       */
int fw_load(m32r_cpu *cpu, const uint8_t *file, size_t len, fw_info *info,
            char *err, size_t errlen);

/* Read the file and call fw_load().                                        */
int fw_load_file(m32r_cpu *cpu, const char *path, fw_info *info,
                 char *err, size_t errlen);

#endif /* LOADIMG_H */
