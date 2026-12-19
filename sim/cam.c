/* cam.c - whole-firmware boot harness for the CX3 main processor (system model on top of m32r_core).
 *
 * usage: cam <MLAUNCH3> [options]
 *   -n <Minsn>      run this many million instructions (default 200)
 *   -mode <n>       boot mode word passed by the ROM (1 main, 2 backup, 3 ramload; default 1)
 *   -noparam        ROM passes a NULL parameter block
 *   -w lo:hi        watch a range (hex, inclusive); may repeat. Reports reads / writes / execution by the
 *                   main processor and by the second processor
 *   -wf <file>      watch ranges from a file ("lo hi" hex per line)
 *   -q              less output
 *   -tick <insns>   instructions per timer tick (default 150000)
 *   -hle <file>     extra HLE entries: "<addr hex> ret <value hex>" or "<addr hex> name <text>"
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "m32r_core.h"
#include "loadimg.h"

#define SDRAM_BASE 0x20000000u
#define SDRAM_SIZE 0x04000000u
#define IRAM_BASE  0x05000000u
#define IRAM_SIZE  0x00100000u
#define VEC_BASE   0x7fff0000u
#define VEC_SIZE   0x00010000u
#define PARAM_BASE 0x7ffe0000u   /* ROM parameter block lives here */
#define PARAM_SIZE 0x00010000u

static m32r_cpu cpu;
static uint8_t *sdram, *iram, *vec, *parm;
static uint8_t *fwfile; static size_t fwlen;
static int quiet = 0, mmshow = 0;
static uint64_t tick_insns = 150000;

/* ---------------- helpers ---------------- */
static uint32_t be32(const uint8_t *p){ return (uint32_t)p[0]<<24 | p[1]<<16 | p[2]<<8 | p[3]; }
static void wbe32(uint8_t *p, uint32_t v){ p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=v; }
static void wbe16(uint8_t *p, uint32_t v){ p[0]=v>>8; p[1]=v; }
static uint8_t *hp(uint32_t a, uint32_t n){ return m32r_host_ptr(&cpu, a, n); }
static uint32_t g32(uint32_t a){ uint8_t *p = hp(a,4); return p ? be32(p) : 0xdeadbeef; }

/* ---------------- MMIO shadow ---------------- */
#define NSH 65536
static struct { uint32_t addr, val; int used; } sh[NSH];
static uint32_t *sh_slot(uint32_t addr, int create){
    uint32_t h = (addr * 2654435761u) >> 16;
    for (int i = 0; i < NSH; i++) {
        uint32_t k = (h + i) & (NSH-1);
        if (sh[k].used && sh[k].addr == addr) return &sh[k].val;
        if (!sh[k].used) { if (!create) return NULL; sh[k].used = 1; sh[k].addr = addr; sh[k].val = 0; return &sh[k].val; }
    }
    return NULL;
}
static uint32_t sh_rd(uint32_t addr, int size){   /* byte-granular big-endian shadow */
    uint32_t v = 0;
    for (int i = 0; i < size; i++) { uint32_t *p = sh_slot(addr+i, 0); v = v<<8 | (p ? (*p & 0xff) : 0); }
    return v;
}
static void sh_wr(uint32_t addr, int size, uint32_t v){
    for (int i = 0; i < size; i++) { uint32_t *p = sh_slot(addr+i, 1); if (p) *p = (v >> (8*(size-1-i))) & 0xff; }
}

/* unique (addr,pc,kind) log */
#define NLOG 20000
static struct { uint32_t addr, pc; int kind, size; uint32_t first, count; } mlog[NLOG]; static int nmlog;
static void mmio_log(uint32_t addr, int size, int kind, uint32_t v, uint32_t pc){
    for (int i = 0; i < nmlog; i++) if (mlog[i].addr == addr && mlog[i].pc == pc && mlog[i].kind == kind) { mlog[i].count++; return; }
    if (nmlog < NLOG) { mlog[nmlog].addr = addr; mlog[nmlog].pc = pc; mlog[nmlog].kind = kind; mlog[nmlog].size = size; mlog[nmlog].first = v; mlog[nmlog].count = 1; nmlog++; }
}

/* ---------------- interrupt controller + tick ---------------- */
static uint32_t imask;            /* last value written to 0xff401008 */
static int      in_service;       /* a source was handed out and the mask has not been restored yet */
static uint8_t  pend[128];        /* pending flag per source */
static int      tick_on, tick_vec = 65;
static uint64_t next_tick;
static uint64_t n_irq[128];

static int next_pending(void){ for (int i = 0; i < 128; i++) if (pend[i]) return i; return -1; }
static void irq_update(void){
    if (!in_service && next_pending() >= 0) m32r_raise_ei(&cpu);
}
static void irq_raise(int src){ if (src >= 0 && src < 128) { pend[src] = 1; irq_update(); } }

/* read rules from a text file: "<lo hex> <hi hex> or|set|tog <value hex>" */
static struct { uint32_t lo, hi; int op; uint32_t val; } rule[256]; static int nrule;
static void load_rules(const char *fn){
    FILE *f = fopen(fn, "r"); char line[256]; if (!f) { printf("no rules file %s\n", fn); return; }
    while (fgets(line, sizeof line, f)) { uint32_t lo, hi, v; char op[16];
        if (line[0] == '#') continue;
        if (sscanf(line, "%x %x %15s %x", &lo, &hi, op, &v) == 4 && nrule < 256) { rule[nrule].lo = lo; rule[nrule].hi = hi; rule[nrule].val = v;
            rule[nrule].op = !strcmp(op, "or") ? 1 : !strcmp(op, "set") ? 2 : !strcmp(op, "tog") ? 3 : 0; nrule++; } }
    fclose(f);
}
static uint32_t recent_rd[16][2]; static int nrecent;
/* console UART (channel 1, 0xff703100): receive injection */
static char uart_q[65536]; static int uart_n, uart_i, uart_ready, uart_rx_src = 0x58; static uint32_t uart_data_reg = 0;
static uint64_t uart_next, uart_gap = 300000; static uint64_t uart_at[64]; static int uart_at_pos[64], n_uart_at, uart_seg;
static int uart_end[64];
static void load_uart(const char *fn){ FILE *f = fopen(fn, "r"); char line[1024]; if (!f) { printf("no uart file %s\n", fn); return; }
    while (fgets(line, sizeof line, f)) { if (line[0] == '#') continue; double t; int used; if (sscanf(line, "%lf%n", &t, &used) != 1 || n_uart_at >= 64) continue;
        char *q = line + used; if (*q == ' ') q++; size_t L = strlen(q); while (L && (q[L-1] == '\n' || q[L-1] == '\r')) q[--L] = 0;
        uart_at[n_uart_at] = (uint64_t)(t * 1e6); uart_at_pos[n_uart_at] = uart_n; memcpy(uart_q + uart_n, q, L); uart_n += (int)L; uart_q[uart_n++] = '\r'; uart_end[n_uart_at] = uart_n; n_uart_at++; }
    fclose(f); }
static int trc_left; static uint32_t trc_prev;
static void trc_fn(m32r_cpu *c, uint32_t pc, uint32_t insn){
    if (trc_left <= 0) { c->trace = NULL; return; }
    if (pc < trc_prev || pc > trc_prev + 4) { printf("   -> %08x (lr %08x r0 %08x r4 %08x)\n", pc, c->r[14], c->r[0], c->r[4]); trc_left--; }
    trc_prev = pc;
}
static uint32_t uq_seen[4096]; static int uq_n; static uint64_t uq_from, uq_to;
static void uq_fn(m32r_cpu *c, uint32_t pc, uint32_t insn){
    if (c->icount > uq_to) { c->trace = NULL; return; }
    if ((pc < trc_prev || pc > trc_prev + 4) && c->r[14] >= trc_prev && c->r[14] <= trc_prev + 4 && pc >= 0x20000000) {
        int i; for (i = 0; i < uq_n; i++) if (uq_seen[i] == pc) break;
        if (i == uq_n && uq_n < 4096) { uq_seen[uq_n++] = pc; printf("   CALL %08x from %08x (r4 %08x r5 %08x r6 %08x) @%.1fM\n", pc, trc_prev, c->r[4], c->r[5], c->r[6], c->icount/1e6); }
    }
    trc_prev = pc;
}
static uint32_t uart_ier, uart_tx_reg; static uint64_t uart_tx_next; static char uart_tx[1<<20]; static int uart_tx_n; static int uart_line_start = 1;
static void uart_tx_byte(uint32_t v){
    if (uart_tx_n < (int)sizeof uart_tx - 1) uart_tx[uart_tx_n++] = (char)v;
    if (uart_line_start) { printf("[%7.1fM] TX> ", cpu.icount / 1e6); uart_line_start = 0; }
    if (v == '\n') { printf("\n"); uart_line_start = 1; } else if (v == '\r') ; else if (v >= 32 && v < 127) putchar(v); else printf("<%02x>", v & 255);
}
static void uart_poll(void){
    if ((uart_ier & 3) && cpu.icount >= uart_tx_next) { irq_raise(0x59); uart_tx_next = cpu.icount + 40000; }
    if (getenv("UQ") && !uq_from && cpu.icount >= (uint64_t)(atof(getenv("UQ"))*1e6)) { uq_from = cpu.icount; uq_to = uq_from + (uint64_t)(atof(getenv("UQLEN") ? getenv("UQLEN") : "20")*1e6); cpu.trace = uq_fn; }
    if (uart_ready || uart_seg >= n_uart_at) return;
    if (cpu.icount < uart_at[uart_seg] || cpu.icount < uart_next) return;
    if (uart_i < uart_at_pos[uart_seg]) uart_i = uart_at_pos[uart_seg];
    if (uart_i >= uart_end[uart_seg]) { uart_seg++; return; }
    uart_ready = 1; irq_raise(uart_rx_src); if (getenv("TRC") && uart_i == 0) { trc_left = atoi(getenv("TRC")); cpu.trace = trc_fn; }
}
/* second-processor control registers */
static uint32_t core2_boot, core2_param; static int core2_started; static uint64_t core2_start_icount; static uint32_t core2_start_pc;
/* ---- second processor co-simulation ---- */
static m32r_cpu cpu2; static uint8_t *c2ram; static int c2_on, c2_run, c2_cmd_prev, c2_pend8, c2_insvc, lazy_sections;
static uint32_t c2_reply, c2_imask, c2_f8_prev; static uint64_t c2_replies, c2_starts, c2_cmds;
static uint32_t c2shadow[4096][2]; static int nc2shadow;
#define C2PAGES 16384
static uint32_t c2_wr_cnt[C2PAGES], c2_wr_pc[C2PAGES], c2_wr_addr[C2PAGES];
static struct { uint32_t addr, pc; int kind, size; uint32_t first, count; } c2log[4000]; static int nc2log;
static void c2_mlog(uint32_t addr, int size, int kind, uint32_t v, uint32_t pc){
    for (int i = 0; i < nc2log; i++) if (c2log[i].addr == addr && c2log[i].pc == pc && c2log[i].kind == kind) { c2log[i].count++; return; }
    if (nc2log < 4000) { c2log[nc2log].addr = addr; c2log[nc2log].pc = pc; c2log[nc2log].kind = kind; c2log[nc2log].size = size; c2log[nc2log].first = v; c2log[nc2log].count = 1; nc2log++; } }
static uint32_t mmio2(m32r_cpu *c, uint32_t addr, int size, int is_write, uint32_t value, uint32_t pc)
{
    if (is_write == M32R_ACC_FETCH) { c2_mlog(addr, size, 2, 0, pc); return 0x7000f000; }
    if (is_write) {
        c2_mlog(addr, size, 1, value, pc);
        if (addr == 0xff4000f4) c2_reply = value;
        else if (addr == 0xff4000f8) {
            if ((value & 1) && !c2_f8_prev) { c2_replies++;
                if (c2_replies <= 12) printf("[%7.1fM] CORE2 -> main: reply %08x (core2 pc %08x, its insn %llu)\n", cpu.icount / 1e6, c2_reply, pc, (unsigned long long)c->icount);
                irq_raise(0x68); }
            c2_f8_prev = value & 1; }
        else if (addr == 0xff401008 && size == 2) { c2_imask = value; c2_insvc = 0; if (c2_pend8) m32r_raise_ei(&cpu2); }
        else if (addr == 0xff400010 && value) { c2_replies++; if (c2_replies <= 12) printf("[%7.1fM] CORE2 -> main: signal (reply %08x, core2 pc %08x, its insn %llu)\n", cpu.icount / 1e6, c2_reply, pc, (unsigned long long)c->icount); irq_raise(0x69); }
        for (int i = 0; i < nc2shadow; i++) if (c2shadow[i][0] == addr) { c2shadow[i][1] = value; return 0; }
        if (nc2shadow < 4096) { c2shadow[nc2shadow][0] = addr; c2shadow[nc2shadow][1] = value; nc2shadow++; }
        return 0;
    }
    uint32_t v = 0;
    for (int i = 0; i < nc2shadow; i++) if (c2shadow[i][0] == addr) { v = c2shadow[i][1]; break; }
    if (addr == 0xff4000f0) v = core2_param;
    if (addr == 0xf0001108) v = 0;             /* image-hardware 'busy' flag: finishes at once */
    if (addr == 0xff401000 && size == 2) { int sN = 0; if (c2_pend8) { sN = 8; c2_pend8 = 0; } c2_insvc = 1; v = (c2_imask & 0xff80) | (uint32_t)sN; }
    c2_mlog(addr, size, 0, v, pc);
    return v;
}
/* user watch ranges (-w / -wf) also apply to the second processor: it reads and runs main-firmware bytes */
static struct { uint32_t lo, hi; } uw[64]; static int nuw;
#define NC2WH 2048
static struct { uint32_t addr, pc; int kind; uint64_t first_icount, count; } c2wh[NC2WH]; static int nc2wh;
static void uw_add(uint32_t lo, uint32_t hi){ if (nuw < 64) { uw[nuw].lo = lo; uw[nuw].hi = hi; nuw++; } }
static void watch2(m32r_cpu *c, int kind, uint32_t addr, int size, uint32_t pc)
{
    (void)size;
    if (nuw && ((addr >> 28) == 2 || (addr >> 28) == 8)) {
        uint32_t a = (addr & 0x03ffffffu) | SDRAM_BASE;
        for (int u = 0; u < nuw; u++) if (a >= uw[u].lo && a <= uw[u].hi) {
            int i; for (i = 0; i < nc2wh; i++) if (c2wh[i].pc == pc && c2wh[i].kind == kind && (c2wh[i].addr >> 4) == (a >> 4)) { c2wh[i].count++; break; }
            if (i == nc2wh && nc2wh < NC2WH) { c2wh[nc2wh].addr = a; c2wh[nc2wh].pc = pc; c2wh[nc2wh].kind = kind; c2wh[nc2wh].first_icount = c->icount; c2wh[nc2wh].count = 1; nc2wh++; }
            break; }
    }
    if (kind != M32R_ACC_WRITE) return;
    uint32_t pg = ((addr & 0x03ffffff) >> 12) & (C2PAGES - 1);
    if (!c2_wr_cnt[pg]++) { c2_wr_pc[pg] = pc; c2_wr_addr[pg] = addr; }
}
static void core2_start(void)
{
    if (!c2ram) c2ram = calloc(1, 0x100000);
    memset(c2ram, 0, 0x100000);
    m32r_init(&cpu2);
    m32r_add_ram(&cpu2, 0x00000000u, 0x100000u, c2ram);
    m32r_add_ram(&cpu2, SDRAM_BASE, SDRAM_SIZE, sdram);
    m32r_add_ram(&cpu2, 0x80000000u, SDRAM_SIZE, sdram);
    m32r_add_ram(&cpu2, 0x45000000u, IRAM_SIZE, iram);      /* main processor's on-chip RAM as seen from core 2 */
    cpu2.mmio = mmio2; cpu2.watch = watch2; cpu2.ae_enable = 1;
    m32r_watch_add(&cpu2, SDRAM_BASE, SDRAM_BASE + SDRAM_SIZE - 1, M32R_WATCH_W);
    for (int u = 0; u < nuw; u++) {                         /* reads and fetches inside the user ranges (both address aliases) */
        m32r_watch_add(&cpu2, uw[u].lo, uw[u].hi, M32R_WATCH_R | M32R_WATCH_X);
        m32r_watch_add(&cpu2, (uw[u].lo & 0x03ffffffu) | 0x80000000u, (uw[u].hi & 0x03ffffffu) | 0x80000000u, M32R_WATCH_ALL);
    }
    cpu2.pc = core2_boot; cpu2.psw = 0; c2_on = 1; c2_run = 1; c2_starts++; c2_pend8 = 0; c2_insvc = 0; c2_f8_prev = 0;
    printf("[%7.1fM] CORE2 started at %08x (param %08x)\n", cpu.icount / 1e6, core2_boot, core2_param);
}

static uint32_t mmio(m32r_cpu *c, uint32_t addr, int size, int is_write, uint32_t value, uint32_t pc)
{
    (void)c;
    if (is_write == M32R_ACC_FETCH) {
        printf("!! FETCH from unmapped %08x (pc %08x) icount %llu\n", addr, pc, (unsigned long long)cpu.icount);
        m32r_request_stop(&cpu); return 0x7000f000;   /* nops */
    }
    if (is_write) {
        mmio_log(addr, size, 1, value, pc);
        if (addr == 0xff401008 && size == 2) { imask = value; in_service = 0; irq_update(); }
        if (addr == 0xff701882 && size == 2) { tick_on = (value & 1); next_tick = cpu.icount + tick_insns; }
        if (addr == 0xf0500000) core2_boot = value;
        if (addr == 0xf0500008) core2_param = value;
        if (addr == 0xf0500004 && (value & 1) && core2_boot && !c2_run) core2_start();
        if (addr == 0xff700068 && value == 0 && c2_run) { c2_run = 0; printf("[%7.1fM] CORE2 stopped by main (pc %08x); core2 was at pc %08x after %llu insns\n", cpu.icount / 1e6, pc, cpu2.pc, (unsigned long long)cpu2.icount); }
        if (addr == 0xf050000c) { if ((value & 1) && !c2_cmd_prev && c2_run) { c2_cmds++; c2_pend8 = 1; if (!c2_insvc) m32r_raise_ei(&cpu2); if (c2_cmds <= 12) printf("[%7.1fM] main -> CORE2: command, param %08x (pc %08x)\n", cpu.icount / 1e6, core2_param, pc); } c2_cmd_prev = value & 1; }
        if (addr == 0xf0500004 || addr == 0xf050000c) {
            if (!core2_started && core2_boot) { core2_started = 1; core2_start_icount = cpu.icount; core2_start_pc = pc;
                printf("## SECOND PROCESSOR released: boot %08x param %08x by pc %08x at icount %llu\n", core2_boot, core2_param, pc, (unsigned long long)cpu.icount); }
        }
        if ((addr & 0xffffff00) == 0xff703100) {
            uint32_t o = addr & 0xff;
            if (o == 0x0f && size == 1) uart_ier = value;
            else if (o != 0x02 && o != 0x04 && o != 0x12 && o != 0x17 && o != 0x16 && o != 0x06 && o != 0x05) {
                if (!uart_tx_reg) { uart_tx_reg = addr; printf("## UART transmit data register found: %08x size %d (pc %08x)\n", addr, size, pc); }
                if (addr == uart_tx_reg) uart_tx_byte(value);
            }
        }
        sh_wr(addr, size, value);
        return 0;
    }
    uint32_t v = sh_rd(addr, size);
    if (addr == 0xff401000 && size == 2) {
        int s = next_pending();
        if (s < 0) s = 0;
        else { pend[s] = 0; n_irq[s]++; }
        in_service = 1;
        v = (imask & 0xff80) | (uint32_t)s;
    } else if ((addr & 0xffffff00) == 0xff703100) {
        if (addr == 0xff70310a && size == 2) v = (v & ~4u) | 1 | (uart_ready ? 4 : 0);
        else if (uart_ready && addr != 0xff70312b && (uart_data_reg == 0 || uart_data_reg == addr)) {
            if (!uart_data_reg) { uart_data_reg = addr; printf("## UART receive data register found: %08x size %d (pc %08x)\n", addr, size, pc); }
            v = (uint8_t)uart_q[uart_i++]; uart_ready = 0; uart_next = cpu.icount + uart_gap; }
    } else if (addr == 0xf0500010) {
        v = c2_reply;
    } else if (addr == 0xfffffffc) {
        v = sh_rd(addr, size);                 /* cache control: plain storage */
    } else if (addr == 0xff70b140) {
        v = sh_rd(addr, size) | 1;             /* second-core clock ready */
    }
    for (int i = 0; i < nrule; i++) if (addr >= rule[i].lo && addr <= rule[i].hi) {
        if (rule[i].op == 1) v |= rule[i].val; else if (rule[i].op == 2) v = rule[i].val;
        else if (rule[i].op == 3) { static uint32_t t; t++; if (t & 1) v ^= rule[i].val; }
    }
    recent_rd[nrecent & 15][0] = addr; recent_rd[nrecent & 15][1] = pc; nrecent++;
    mmio_log(addr, size, 0, v, pc);
    return v;
}

/* ---------------- ROM services (traps 0,1,2) + HLE trap 15 ---------------- */
static uint32_t vec_table;   /* address given to trap 0 */
static int rom_mode = 1, rom_noparam = 0;

static void build_vectors(uint32_t tab)
{
    /* table: reset, SBI, RIE, AE, trap0..15, EI */
    uint32_t stub[21];
    for (int i = 0; i < 21; i++) stub[i] = g32(tab + 4*i);
    memset(vec, 0, VEC_SIZE);
    /* 16-byte launch pads at 0x200 + 16*i : push r0; push r1; seth r1; or3 r1; jmp r1; nop */
    for (int i = 0; i < 21; i++) {
        uint8_t *p = vec + 0x200 + 16*i;
        p[0]=0x20; p[1]=0x7f; p[2]=0x21; p[3]=0x7f;
        p[4]=0xd1; p[5]=0xc0; wbe16(p+6, stub[i] >> 16);
        p[8]=0x81; p[9]=0xe1; wbe16(p+10, stub[i] & 0xffff);
        p[12]=0x1f; p[13]=0xc1; p[14]=0x70; p[15]=0x00;
    }
    /* vectors: bra24 to the pads */
    static const int off[21] = {0x00,0x10,0x20,0x30, 0x40,0x44,0x48,0x4c,0x50,0x54,0x58,0x5c,0x60,0x64,0x68,0x6c,0x70,0x74,0x78,0x7c, 0x80};
    for (int i = 1; i < 21; i++) {
        int32_t disp = ((0x200 + 16*i) - off[i]) / 4;
        uint8_t *p = vec + off[i];
        p[0] = 0xff; p[1] = (disp >> 16) & 0xff; p[2] = (disp >> 8) & 0xff; p[3] = disp & 0xff;
    }
    if (!quiet) { printf("## ROM trap 0: vector table %08x installed; stubs:", tab); for (int i = 0; i < 21; i++) printf(" %08x", stub[i]); printf("\n"); }
}

static void pr_str(uint32_t a);
/* sub-processor ("asio") replies: file lines "<cmd hex> <byte hex> <byte hex> ..." */
static struct { uint32_t cmd; int n; uint8_t d[64]; uint64_t reads, writes; } asio[256]; static int nasio;
static void load_asio(const char *fn){
    FILE *f = fopen(fn, "r"); char line[512]; if (!f) { printf("no asio file %s\n", fn); return; }
    while (fgets(line, sizeof line, f)) { if (line[0] == '#') continue; char *q = line; unsigned c; int k = 0, used;
        if (sscanf(q, "%x%n", &c, &used) != 1 || nasio >= 256) continue; q += used; asio[nasio].cmd = c; unsigned b;
        while (k < 64 && sscanf(q, "%x%n", &b, &used) == 1) { asio[nasio].d[k++] = (uint8_t)b; q += used; } asio[nasio].n = k; nasio++; }
    fclose(f);
}
static int asio_find(uint32_t cmd){ for (int i = 0; i < nasio; i++) if (asio[i].cmd == cmd) return i;
    if (nasio < 256) { asio[nasio].cmd = cmd; asio[nasio].n = 0; return nasio++; } return 0; }
/* logical inputs (keys, switches): file lines "<index hex> <value hex>" */
static int32_t inval[256]; static uint64_t inq[256];
static void load_inputs(const char *fn){ FILE *f = fopen(fn, "r"); char line[128]; unsigned a; int v; if (!f) { printf("no inputs file %s\n", fn); return; }
    while (fgets(line, sizeof line, f)) if (line[0] != '#' && sscanf(line, "%x %i", &a, &v) == 2) inval[a & 255] = v; fclose(f); }
/* HLE table */
typedef struct { uint32_t addr; const char *name; int kind; uint32_t ret; uint8_t save[8]; uint64_t calls; } hle_t;
enum { H_RET = 1, H_NAND_HDR, H_NAND_RD, H_LOG, H_PRINTF, H_ASIO, H_INPUT };
#define NHLE 256
static hle_t hle[NHLE]; static int nhle;

static void hle_add(uint32_t addr, const char *name, int kind, uint32_t ret)
{
    uint8_t *p = hp(addr, 8);
    if (!p || nhle >= NHLE) { printf("hle_add %08x failed\n", addr); return; }
    hle_t *h = &hle[nhle++]; h->addr = addr; h->name = name; h->kind = kind; h->ret = ret; memcpy(h->save, p, 8);
    if (kind != H_LOG) {            /* trap #15 ; nop ; jmp lr ; nop */
        p[0]=0x10; p[1]=0xff; p[2]=0x70; p[3]=0x00; p[4]=0x1f; p[5]=0xce; p[6]=0x70; p[7]=0x00;
    }
}

static int trap_hook(m32r_cpu *c, int n)
{
    uint32_t pc = c->ipc & ~3u;
    if (n == 2) {
        if (rom_noparam) c->r[0] = 0;
        else {
            /* parameter block: {reboot info ptr, header copy ptr, loaded flags ptr, mode} */
            memset(parm, 0, PARAM_SIZE);
            wbe32(parm + 0, PARAM_BASE + 0x100);     /* 0x100 bytes of reboot info, reason 0 */
            wbe32(parm + 4, PARAM_BASE + 0x400);     /* main header copy */
            wbe32(parm + 8, PARAM_BASE + 0x200);     /* 16 loaded flags */
            wbe32(parm + 12, (uint32_t)rom_mode);
            memcpy(parm + 0x400, fwfile, 0x200);
            memset(parm + 0x200, lazy_sections ? 0 : 1, 16); parm[0x200] = 1;
            c->r[0] = PARAM_BASE;
        }
        if (!quiet) printf("## ROM trap 2 at %08x -> params %08x (mode %d)\n", pc, c->r[0], rom_mode);
        return 1;
    }
    if (n == 0) { vec_table = c->r[4]; build_vectors(vec_table); return 1; }
    if (n == 1) { printf("## ROM trap 1 (reboot request) at %08x r4=%08x r5=%08x icount %llu\n", pc, c->r[4], c->r[5], (unsigned long long)c->icount); m32r_request_stop(c); return 1; }
    if (n == 15) {
        for (int i = 0; i < nhle; i++) if (hle[i].addr == pc) {
            hle_t *h = &hle[i]; h->calls++;
            switch (h->kind) {
            case H_RET: c->r[0] = h->ret; break;
            case H_INPUT: { uint32_t n = c->r[4] & 255; c->r[0] = (uint32_t)inval[n]; if (!inq[n]++ && !quiet) printf("[%7.1fM] INPUT %02x -> %d (lr %08x)\n", c->icount / 1e6, n, inval[n], c->r[14]); h->calls++; return 1; }
            case H_ASIO: {   /* whole transaction with the sub-processor */
                uint32_t tx = g32(0x20592da8), rx = g32(0x20592da4), tb = g32(tx + 8), rb = g32(rx + 8), want = g32(rx + 4);
                uint8_t *t = hp(tb, 67), *r = hp(rb, 67); if (!t || !r) { c->r[0] = 0xffffffff; break; }
                int wr = t[0] >> 7, len = t[0] & 0x7f; uint32_t cmd = t[1] << 8 | t[2]; int k = asio_find(cmd);
                memcpy(r, t, 3); 
                if (wr) { asio[k].writes++; }
                else { asio[k].reads++; memset(r + 3, 0, len); memcpy(r + 3, asio[k].d, asio[k].n < len ? asio[k].n : len); }
                uint8_t *rc = hp(rx, 4); if (rc) wbe32(rc, want); uint8_t *tc = hp(tx, 8); if (tc) wbe32(tc, g32(tx + 4));
                if (asio[k].reads + asio[k].writes <= 2 && !quiet) { printf("[%7.1fM] ASIO %s cmd %04x len %d:", c->icount / 1e6, wr ? "WRITE" : "READ ", cmd, len); for (int j = 0; j < len && j < 24; j++) printf(" %02x", wr ? t[3+j] : r[3+j]); printf("  (lr %08x)\n", c->r[14]); }
                c->r[0] = 0; h->calls++; return 1; }
            case H_PRINTF: { uint32_t sp = c->r[15]; if (h->calls < 400) { printf("[%7.1fM] PRINT ", c->icount / 1e6); pr_str(g32(sp)); printf(" | %x %x %x %x (lr %08x)\n", g32(sp+4), g32(sp+8), g32(sp+12), g32(sp+16), c->r[14]); } c->r[0] = 0; h->calls++; return 1; }
            case H_NAND_HDR: {   /* (buf, len): main program header */
                uint8_t *d = hp(c->r[4], c->r[5]); if (d) memcpy(d, fwfile, c->r[5] < 0x200 ? c->r[5] : 0x200);
                c->r[0] = 0; break; }
            case H_NAND_RD: {    /* (buf, sector, count) */
                uint32_t n8 = c->r[6] * 512u, o = 0x200u + c->r[5] * 512u; uint8_t *d = hp(c->r[4], n8);
                if (d && o < fwlen) memcpy(d, fwfile + o, o + n8 <= fwlen ? n8 : fwlen - o); else printf("!! NAND read out of range sector %u count %u buf %08x\n", c->r[5], c->r[6], c->r[4]);
                c->r[0] = 0; break; }
            }
            if (h->calls <= 3 && !quiet) printf("## HLE %s(%08x,%08x,%08x) lr %08x -> %08x\n", h->name, c->r[4], c->r[5], c->r[6], c->r[14], c->r[0]);
            return 1;
        }
        printf("!! trap 15 at %08x without HLE entry\n", pc);
    }
    return 0;
}

/* ---------------- log points (fetch watches on function entries) ---------------- */
static struct { uint32_t addr; char name[48]; int strarg; uint64_t calls; uint64_t maxshow; } lp[512]; static int nlp;
static void pr_str(uint32_t a){ uint8_t *p = hp(a, 1); int n = 0; if (!p) { printf("<%08x>", a); return; }
    putchar('"'); while (n < 120 && (p = hp(a + n, 1)) && *p) { unsigned ch = *p; if (ch == '\n') printf("\\n"); else if (ch < 32 || ch > 126) printf("\\x%02x", ch); else putchar(ch); n++; } putchar('"'); }
static void load_logpts(const char *fn){
    FILE *f = fopen(fn, "r"); char line[256]; if (!f) { printf("no logpts file %s\n", fn); return; }
    while (fgets(line, sizeof line, f)) { uint32_t a; char nm[48]; int sa = 0; unsigned mx = 30; if (line[0] == '#') continue;
        if (sscanf(line, "%x %47s %d %u", &a, nm, &sa, &mx) >= 2 && nlp < 512) { lp[nlp].addr = a; strcpy(lp[nlp].name, nm); lp[nlp].strarg = sa; lp[nlp].maxshow = mx; nlp++; m32r_watch_add(&cpu, a, a + 1, M32R_WATCH_X); } }
    fclose(f);
}
static int logpt_hit(m32r_cpu *c, uint32_t pc){
    for (int i = 0; i < nlp; i++) if (lp[i].addr == pc) {
        lp[i].calls++;
        if (lp[i].calls <= lp[i].maxshow && !strncmp(lp[i].name, "ret_", 4)) { printf("[%7.1fM] %s = %d (0x%x)\n", c->icount / 1e6, lp[i].name, (int)c->r[0], c->r[0]); return 1; }
        if (lp[i].calls <= lp[i].maxshow) { printf("[%7.1fM] %s(", c->icount / 1e6, lp[i].name);
            for (int k = 4; k < 8; k++) { if (lp[i].strarg == k) pr_str(c->r[k]); else printf("%x", c->r[k]); if (k < 7) putchar(','); }
            printf(") lr %08x\n", c->r[14]); }
        return 1; }
    return 0;
}
/* fill memory from a file the first time a pc is reached */
static struct { uint32_t pc, addr; char file[200]; int done; } fill[8]; static int nfill;
static int fill_hit(uint32_t pc){
    for (int i = 0; i < nfill; i++) if (fill[i].pc == pc) { if (!fill[i].done) { fill[i].done = 1; FILE *f = fopen(fill[i].file, "rb"); if (f) { uint8_t buf[65536]; size_t n = fread(buf, 1, sizeof buf, f); fclose(f);
            uint8_t *d = hp(fill[i].addr, (uint32_t)n); if (d) memcpy(d, buf, n); printf("## filled %08x with %zu bytes of %s at pc %08x\n", fill[i].addr, n, fill[i].file, pc); } } return 1; }
    return 0; }
/* ---------------- watches ---------------- */
#define NWH 4096
static struct { uint32_t addr, pc; int kind; uint64_t first_icount, count; } wh[NWH]; static int nwh;
static void watch_cb(m32r_cpu *c, int kind, uint32_t addr, int size, uint32_t pc)
{
    (void)size;
    if (kind == M32R_ACC_FETCH && nfill && fill_hit(pc)) { if (nlp) logpt_hit(c, pc); return; }
    if (kind == M32R_ACC_FETCH && nlp && logpt_hit(c, pc)) return;
    for (int i = 0; i < nwh; i++) if (wh[i].pc == pc && wh[i].kind == kind && (wh[i].addr >> 4) == (addr >> 4)) { wh[i].count++; return; }
    if (nwh < NWH) { wh[nwh].addr = addr; wh[nwh].pc = pc; wh[nwh].kind = kind; wh[nwh].first_icount = c->icount; wh[nwh].count = 1; nwh++; }
}

/* ---------------- main ---------------- */
int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: cam MLAUNCH3 [options]\n"); return 2; }
    uint64_t maxm = 200;
    const char *hlefile = NULL;
    m32r_init(&cpu);
    sdram = calloc(1, SDRAM_SIZE); iram = calloc(1, IRAM_SIZE); vec = calloc(1, VEC_SIZE); parm = calloc(1, PARAM_SIZE);
    m32r_add_ram(&cpu, SDRAM_BASE, SDRAM_SIZE, sdram);
    m32r_add_ram(&cpu, 0x80000000u, SDRAM_SIZE, sdram);     /* uncached alias */
    m32r_add_ram(&cpu, IRAM_BASE, IRAM_SIZE, iram);
    m32r_add_ram(&cpu, VEC_BASE, VEC_SIZE, vec);
    m32r_add_ram(&cpu, PARAM_BASE, PARAM_SIZE, parm);
    cpu.mmio = mmio; cpu.trap_hook = trap_hook; cpu.watch = watch_cb; cpu.ae_enable = 1;

    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i+1 < argc) maxm = strtoull(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "-mode") && i+1 < argc) rom_mode = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-noparam")) rom_noparam = 1;
        else if (!strcmp(argv[i], "-q")) quiet = 1;
        else if (!strcmp(argv[i], "-mm") && i+1 < argc) mmshow = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-tick") && i+1 < argc) tick_insns = strtoull(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "-tickvec") && i+1 < argc) tick_vec = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-hle") && i+1 < argc) hlefile = argv[++i];
        else if (!strcmp(argv[i], "-rules") && i+1 < argc) load_rules(argv[++i]);
        else if (!strcmp(argv[i], "-logpts") && i+1 < argc) load_logpts(argv[++i]);
        else if (!strcmp(argv[i], "-asio") && i+1 < argc) load_asio(argv[++i]);
        else if (!strcmp(argv[i], "-lazy")) lazy_sections = 1;
        else if (!strcmp(argv[i], "-uart") && i+1 < argc) load_uart(argv[++i]);
        else if (!strcmp(argv[i], "-inputs") && i+1 < argc) load_inputs(argv[++i]);
        else if (!strcmp(argv[i], "-fillat") && i+3 < argc) { fill[nfill].pc = strtoul(argv[i+1], 0, 16); fill[nfill].addr = strtoul(argv[i+2], 0, 16); strcpy(fill[nfill].file, argv[i+3]); m32r_watch_add(&cpu, fill[nfill].pc, fill[nfill].pc + 1, M32R_WATCH_X); nfill++; i += 3; }
        else if (!strcmp(argv[i], "-w") && i+1 < argc) { uint32_t lo, hi; if (sscanf(argv[++i], "%x:%x", &lo, &hi) == 2) { m32r_watch_add(&cpu, lo, hi, M32R_WATCH_ALL); uw_add(lo, hi); } }
        else if (!strcmp(argv[i], "-wf") && i+1 < argc) { FILE *f = fopen(argv[++i], "r"); uint32_t lo, hi; if (f) { while (fscanf(f, "%x %x", &lo, &hi) == 2) { m32r_watch_add(&cpu, lo, hi, M32R_WATCH_ALL); uw_add(lo, hi); } fclose(f); } }
    }

    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END); fwlen = ftell(f); fseek(f, 0, SEEK_SET); fwfile = malloc(fwlen); if (fread(fwfile, 1, fwlen, f) != fwlen) return 2; fclose(f);
    fw_info info; char err[256];
    if (fw_load(&cpu, fwfile, fwlen, &info, err, sizeof err)) { fprintf(stderr, "load: %s\n", err); return 2; }
    if (!quiet) for (int i = 0; i < FW_MAX_SEG; i++) if (info.seg[i].used) printf("seg %2d load %08x size %06x bss %08x+%x\n", i, info.seg[i].load, info.seg[i].size, info.seg[i].bss, info.seg[i].bss_size);

    if (lazy_sections) for (int i = 1; i < FW_MAX_SEG; i++) if (info.seg[i].used) { uint8_t *d = hp(info.seg[i].load, info.seg[i].size); if (d) memset(d, 0, info.seg[i].size); }
    /* storage HLE (function-level): header read and sector read of the program area */
    hle_add(0x2010375c, "nand_main_header", H_NAND_HDR, 0);
    hle_add(0x201036e0, "nand_header_a", H_NAND_HDR, 0);
    hle_add(0x20103718, "nand_read_sectors", H_NAND_RD, 0);
    if (!getenv("NOPRINTHLE")) hle_add(0x200e3000, "printf", H_PRINTF, 0);
    hle_add(0x200ee4ac, "asio_xfer", H_ASIO, 0);
    if (!getenv("NOINPUTHLE")) hle_add(0x200e596c, "input", H_INPUT, 0);
    if (hlefile) { FILE *h = fopen(hlefile, "r"); char line[256]; if (h) { while (fgets(line, sizeof line, h)) { uint32_t a, r; char nm[64];
            if (sscanf(line, "%x ret %x %63s", &a, &r, nm) == 3) hle_add(a, strdup(nm), H_RET, r); } fclose(h); } }

    cpu.evb = VEC_BASE;
    cpu.pc = 0x200e1000; cpu.psw = 0;
    uint64_t total = maxm * 1000000ull, last_report = 0;
    uint32_t pcs[64]; int npcs = 0; int stuck_reports = 0;
    while (cpu.icount < total) {
        uint64_t slice = 20000;
        int rc = m32r_run(&cpu, slice);
        if (c2_run) m32r_run(&cpu2, slice);
        uart_poll();
        if (tick_on && tick_vec >= 0 && cpu.icount >= next_tick) { next_tick = cpu.icount + tick_insns; irq_raise(tick_vec); }
        if (rc == M32R_STOP_REQUEST || rc == M32R_STOP_UNMAPPED) { printf("## stop rc=%d pc %08x icount %llu fault %08x kind %d (pc %08x)\n", rc, cpu.pc, (unsigned long long)cpu.icount, cpu.fault_addr, cpu.fault_kind, cpu.fault_pc); break; }
        pcs[npcs++ & 63] = cpu.pc;
        { static uint64_t chk_ic, chk_ei; static uint32_t slo = 0xffffffff, shi = 0;
          if (cpu.pc < slo) slo = cpu.pc; if (cpu.pc > shi) shi = cpu.pc;
          if (cpu.icount - chk_ic >= 6000000ull) {
              if (shi - slo < 0x200 && cpu.n_eit[3] == chk_ei) {
                  printf("## STUCK in %08x..%08x (pc %08x lr %08x sp %08x psw %04x) at icount %lluM; recent MMIO reads:", slo, shi, cpu.pc, cpu.r[14], cpu.r[15], cpu.psw & 0xffff, (unsigned long long)(cpu.icount/1000000));
                  for (int k = 0; k < 16 && k < nrecent; k++) printf(" %08x@%08x", recent_rd[k][0], recent_rd[k][1]); printf("\n");
                  printf("   stack:"); for (int k = 0; k < 24; k++) printf(" %08x", g32(cpu.r[15] + 4*k)); printf("\n");
                  break; }
              chk_ic = cpu.icount; chk_ei = cpu.n_eit[3]; slo = 0xffffffff; shi = 0; } }
        if (cpu.icount - last_report >= 20000000ull) {
            last_report = cpu.icount;
            uint32_t lo = 0xffffffff, hi = 0; for (int i = 0; i < 64 && i < npcs; i++) { if (pcs[i] < lo) lo = pcs[i]; if (pcs[i] > hi) hi = pcs[i]; }
            if (!quiet && stuck_reports < 12) { printf(".. icount %lluM pc %08x (recent pc range %08x..%08x) psw %04x eit rie %llu ae %llu trap %llu ei %llu\n", (unsigned long long)(cpu.icount/1000000), cpu.pc, lo, hi, cpu.psw & 0xffff,
                (unsigned long long)cpu.n_eit[0], (unsigned long long)cpu.n_eit[1], (unsigned long long)cpu.n_eit[2], (unsigned long long)cpu.n_eit[3]); stuck_reports++; }
        }
    }
    printf("== end: icount %llu pc %08x psw %04x sp %08x lr %08x  RIE %llu AE %llu TRAP %llu EI %llu  unsure mask %04x count %u pc %08x\n",
        (unsigned long long)cpu.icount, cpu.pc, cpu.psw & 0xffff, cpu.r[15], cpu.r[14],
        (unsigned long long)cpu.n_eit[0], (unsigned long long)cpu.n_eit[1], (unsigned long long)cpu.n_eit[2], (unsigned long long)cpu.n_eit[3], cpu.unsure_mask, cpu.unsure_count, cpu.unsure_pc);
    printf("== second processor started: %d (pc %08x icount %llu)\n", core2_started, core2_start_pc, (unsigned long long)core2_start_icount);
    printf("== CORE2: starts %llu, replies to main %llu, commands from main %llu, running now %d, pc %08x, insns %llu, RIE %llu AE %llu TRAP %llu EI %llu\n", (unsigned long long)c2_starts, (unsigned long long)c2_replies, (unsigned long long)c2_cmds, c2_run, cpu2.pc, (unsigned long long)cpu2.icount,
        (unsigned long long)cpu2.n_eit[0], (unsigned long long)cpu2.n_eit[1], (unsigned long long)cpu2.n_eit[2], (unsigned long long)cpu2.n_eit[3]);
    if (c2_on) { printf("== CORE2 writes into shared memory, by 4 KB page (page: count, first pc, first addr):\n"); int shown = 0; for (int i = 0; i < C2PAGES; i++) if (c2_wr_cnt[i]) { if (shown++ < 60) printf("   %08x: %u pc %08x addr %08x\n", SDRAM_BASE + (i << 12), c2_wr_cnt[i], c2_wr_pc[i], c2_wr_addr[i]); } printf("   (%d pages)\n", shown);
        printf("== CORE2 device accesses (%d):\n", nc2log); for (int i = 0; i < nc2log && i < 400; i++) if (!(c2log[i].addr >= 0xff401040 && c2log[i].addr < 0xff401240 && c2log[i].kind == 1 && c2log[i].count == 1) && !(c2log[i].addr >= 0xf0010000 && c2log[i].addr < 0xf0020000)) printf("   %c%d %08x pc %08x first %08x x%u\n", c2log[i].kind == 2 ? 'X' : c2log[i].kind ? 'W' : 'R', c2log[i].size, c2log[i].addr, c2log[i].pc, c2log[i].first, c2log[i].count); }
    printf("== HLE calls:"); for (int i = 0; i < nhle; i++) printf(" %s=%llu", hle[i].name, (unsigned long long)hle[i].calls); printf("\n");
    printf("== irq counts:"); for (int i = 0; i < 128; i++) if (n_irq[i]) printf(" %d:%llu", i, (unsigned long long)n_irq[i]); printf("\n");
    printf("== handler table 0x0500eba8 (non-default):"); { uint32_t d = g32(0x0500eba8); for (int i = 0; i < 128; i++) { uint32_t v = g32(0x0500eba8 + 4*i); if (v != d) printf(" [%d]=%08x", i, v); } printf(" default=%08x\n", d); }
    printf("== MMIO accesses (unique addr/pc), %d entries:\n", nmlog);
    for (int i = 0; i < nmlog && i < mmshow; i++) printf("   %c%d %08x pc %08x first %08x x%u\n", mlog[i].kind ? 'W' : 'R', mlog[i].size, mlog[i].addr, mlog[i].pc, mlog[i].first, mlog[i].count);
    printf("== asio commands (cmd:reads/writes):"); for (int i = 0; i < nasio; i++) printf(" %04x:%llu/%llu", asio[i].cmd, (unsigned long long)asio[i].reads, (unsigned long long)asio[i].writes); printf("\n");
    printf("== inputs queried (index:count):"); for (int i = 0; i < 256; i++) if (inq[i]) printf(" %02x:%llu", i, (unsigned long long)inq[i]); printf("\n");
    printf("== log point totals:"); for (int i = 0; i < nlp; i++) if (lp[i].calls) printf(" %s=%llu", lp[i].name, (unsigned long long)lp[i].calls); printf("\n");
    printf("== watch hits by the second processor (16-byte groups): %d\n", nc2wh);
    for (int i = 0; i < nc2wh && i < 40; i++) printf("   %s %08x by core2 pc %08x first at its icount %llu x%llu\n", c2wh[i].kind == M32R_ACC_READ ? "READ " : c2wh[i].kind == M32R_ACC_WRITE ? "WRITE" : "EXEC ", c2wh[i].addr, c2wh[i].pc, (unsigned long long)c2wh[i].first_icount, (unsigned long long)c2wh[i].count);
    if (nc2wh > 40) printf("   ... %d more\n", nc2wh - 40);
    printf("== watch hits: %d\n", nwh);
    for (int i = 0; i < nwh; i++) printf("   %s %08x by pc %08x first at icount %llu x%llu\n", wh[i].kind == M32R_ACC_READ ? "READ " : wh[i].kind == M32R_ACC_WRITE ? "WRITE" : "EXEC ", wh[i].addr, wh[i].pc, (unsigned long long)wh[i].first_icount, (unsigned long long)wh[i].count);
    return 0;
}
