/*
 * loadimg.c - loader for the firmware update container (see loadimg.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loadimg.h"

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void seterr(char *err, size_t errlen, const char *msg, uint32_t a, uint32_t b)
{
    if (err && errlen)
        snprintf(err, errlen, msg, (unsigned)a, (unsigned)b);
}

int fw_parse(const uint8_t *file, size_t len, fw_info *info, char *err, size_t errlen)
{
    int i;

    memset(info, 0, sizeof(*info));
    if (len < FW_HDR_SIZE) {
        seterr(err, errlen, "file too short (%u bytes, header needs %u)", (uint32_t)len, FW_HDR_SIZE);
        return -1;
    }
    memcpy(info->magic, file, 16);
    info->version = be32(file + 0x10);
    memcpy(info->build, file + 0x18, 8);
    info->entry       = be32(file + 0x160);
    info->payload_end = be32(file + 0x164);
    info->file_end    = be32(file + 0x168);
    info->checksum    = be32(file + 0x16c);
    info->flag        = be32(file + 0x170);

    for (i = 0; i < FW_MAX_SEG; i++) {
        const uint8_t *e = file + 0x20 + 20 * i;
        fw_segment *s = &info->seg[i];
        s->off = be32(e); s->load = be32(e + 4); s->size = be32(e + 8);
        s->bss = be32(e + 12); s->bss_size = be32(e + 16);
        s->used = !(s->load == 0xffffffffu || (s->size == 0 && s->bss_size == 0));
        if (!s->used)
            continue;
        info->nused++;
        if ((uint64_t)FW_HDR_SIZE + s->off + s->size > len) {
            seterr(err, errlen, "segment at file offset 0x%x (size 0x%x) runs past the end of the file",
                   s->off, s->size);
            return -1;
        }
    }
    if (info->file_end != (uint32_t)len) {
        seterr(err, errlen, "file_end field 0x%x does not match the file length 0x%x",
               info->file_end, (uint32_t)len);
        return -1;
    }
    return 0;
}

int fw_load(m32r_cpu *cpu, const uint8_t *file, size_t len, fw_info *info,
            char *err, size_t errlen)
{
    int i;

    if (fw_parse(file, len, info, err, errlen) != 0)
        return -1;

    /* first pass: every target range must be plain RAM */
    for (i = 0; i < FW_MAX_SEG; i++) {
        const fw_segment *s = &info->seg[i];
        if (!s->used)
            continue;
        if (s->size && !m32r_host_ptr(cpu, s->load, s->size)) {
            seterr(err, errlen, "segment load range 0x%08x (size 0x%x) is not inside registered RAM",
                   s->load, s->size);
            return -1;
        }
        if (s->bss_size && !m32r_host_ptr(cpu, s->bss, s->bss_size)) {
            seterr(err, errlen, "bss range 0x%08x (size 0x%x) is not inside registered RAM",
                   s->bss, s->bss_size);
            return -1;
        }
    }
    /* second pass: copy, then clear, entry by entry in table order */
    for (i = 0; i < FW_MAX_SEG; i++) {
        const fw_segment *s = &info->seg[i];
        if (!s->used)
            continue;
        if (s->size)
            memcpy(m32r_host_ptr(cpu, s->load, s->size), file + FW_HDR_SIZE + s->off, s->size);
        if (s->bss_size)
            memset(m32r_host_ptr(cpu, s->bss, s->bss_size), 0, s->bss_size);
    }
    return 0;
}

int fw_load_file(m32r_cpu *cpu, const char *path, fw_info *info, char *err, size_t errlen)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    int rc;

    if (!f) {
        if (err && errlen) snprintf(err, errlen, "cannot open %s", path);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || !(buf = (uint8_t *)malloc((size_t)n))) {
        fclose(f);
        if (err && errlen) snprintf(err, errlen, "cannot read %s", path);
        return -1;
    }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f); free(buf);
        if (err && errlen) snprintf(err, errlen, "short read on %s", path);
        return -1;
    }
    fclose(f);
    rc = fw_load(cpu, buf, (size_t)n, info, err, errlen);
    free(buf);
    return rc;
}
