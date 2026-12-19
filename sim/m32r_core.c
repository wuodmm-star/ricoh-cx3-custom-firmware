/*
 * m32r_core.c - Renesas M32R / M32Rx / M32R2 instruction-level emulator core.
 *
 * Reference for the semantics: binutils cpu/m32r.cpu (the description the GNU
 * simulator is generated from), cross-checked by differential testing against
 * m32r-elf-run.  Deliberate deviations from the GNU simulator are marked
 * "DEVIATION" and are switched back to the GNU behaviour by cpu->gnu_compat.
 */
#include <stdlib.h>
#include <string.h>
#include "m32r_core.h"

#if defined(__GNUC__)
#define LIKELY(x)     __builtin_expect(!!(x), 1)
#define UNLIKELY(x)   __builtin_expect(!!(x), 0)
#define ALWAYS_INLINE static inline __attribute__((always_inline))
#define NOINLINE      __attribute__((noinline))
#else
#define LIKELY(x)     (x)
#define UNLIKELY(x)   (x)
#define ALWAYS_INLINE static inline
#define NOINLINE
#endif

#define PAGE_SHIFT M32R_PAGE_SHIFT
#define NPAGES     (1u << (32 - PAGE_SHIFT))
#define PAGE_SIZE  (1u << PAGE_SHIFT)

/* ------------------------------------------------------------------------ */
/* big-endian host access                                                    */
/* ------------------------------------------------------------------------ */
ALWAYS_INLINE uint32_t ld_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
ALWAYS_INLINE uint32_t ld_be16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}
ALWAYS_INLINE void st_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
ALWAYS_INLINE void st_be16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}

/* ------------------------------------------------------------------------ */
/* small helpers                                                             */
/* ------------------------------------------------------------------------ */
#define CBIT(cpu)      ((cpu)->psw & 1u)
#define SETC(cpu, x)   ((cpu)->psw = ((cpu)->psw & ~1u) | (uint32_t)((x) & 1))
#define SX56(x)        ((int64_t)((uint64_t)(x) << 8) >> 8)
#define SX48(x)        ((int64_t)((uint64_t)(x) << 16) >> 16)

static NOINLINE void unsure(m32r_cpu *cpu, uint32_t why)
{
    cpu->unsure_mask |= why;
    cpu->unsure_count++;
    cpu->unsure_pc = cpu->ipc;
    if (cpu->stop_on_unsure) {
        if (!cpu->stop_pending) cpu->stop_pending = M32R_STOP_UNSURE;
        cpu->evt = 1;
    }
}

static void recompute_evt(m32r_cpu *cpu)
{
    if (cpu->stop_req || cpu->stop_pending ||
        (cpu->ei_pending && (cpu->psw & M32R_PSW_IE)))
        cpu->evt = 1;
    /* never cleared here: the run loop clears it once nothing is pending */
}

/* Change PSW.SM, swapping the active stack pointer exactly like the CPU:
   R15 names SPI when SM=0 and SPU when SM=1.                               */
ALWAYS_INLINE void switch_sm(m32r_cpu *cpu, uint32_t old_psw, uint32_t new_psw)
{
    if ((old_psw ^ new_psw) & M32R_PSW_SM) {
        if (old_psw & M32R_PSW_SM) {          /* user -> interrupt stack */
            cpu->spu = cpu->r[15];
            cpu->r[15] = cpu->spi;
        } else {                              /* interrupt -> user stack */
            cpu->spi = cpu->r[15];
            cpu->r[15] = cpu->spu;
        }
    }
}

void m32r_set_psw(m32r_cpu *cpu, uint32_t v)
{
    uint32_t old = cpu->psw;
    v &= M32R_PSW_MASK;
    switch_sm(cpu, old, v);
    cpu->psw = v;
    recompute_evt(cpu);
}

uint32_t m32r_get_cr(m32r_cpu *cpu, unsigned n)
{
    switch (n & 15) {
    case 0:  return cpu->psw & M32R_PSW_MASK;
    case 1:  return cpu->psw & 1u;
    case 2:  return (cpu->psw & M32R_PSW_SM) ? cpu->spi : cpu->r[15];
    case 3:  return (cpu->psw & M32R_PSW_SM) ? cpu->r[15] : cpu->spu;
    case 4:  unsure(cpu, M32R_UNSURE_CR); return cpu->cr4;
    case 5:  return cpu->evb;
    case 6:  return cpu->bpc & 0xfffffffeu;
    case 8:  unsure(cpu, M32R_UNSURE_BACKUP2); return cpu->bbpsw & 0xc1u;
    case 14: unsure(cpu, M32R_UNSURE_BACKUP2); return cpu->bbpc & 0xfffffffeu;
    default: unsure(cpu, M32R_UNSURE_CR); return 0;
    }
}

void m32r_set_cr(m32r_cpu *cpu, unsigned n, uint32_t v)
{
    switch (n & 15) {
    case 0:  m32r_set_psw(cpu, v); break;
    case 1:  unsure(cpu, M32R_UNSURE_MVTC_CBR); SETC(cpu, v); break;
    case 2:  if (cpu->psw & M32R_PSW_SM) cpu->spi = v; else cpu->r[15] = v; break;
    case 3:  if (cpu->psw & M32R_PSW_SM) cpu->r[15] = v; else cpu->spu = v; break;
    case 4:  unsure(cpu, M32R_UNSURE_CR); cpu->cr4 = v; break;
    case 5:  cpu->evb = v; break;
    case 6:  cpu->bpc = v; break;
    case 8:  unsure(cpu, M32R_UNSURE_BACKUP2); cpu->bbpsw = v & 0xc1u; break;
    case 14: unsure(cpu, M32R_UNSURE_BACKUP2); cpu->bbpc = v; break;
    default: unsure(cpu, M32R_UNSURE_CR); break;
    }
}

/* ------------------------------------------------------------------------ */
/* EIT                                                                       */
/* ------------------------------------------------------------------------ */
/* Common EIT entry.
     BBPC <- BPC, BPC <- bpc
     BBPSW <- BPSW, BPSW (BSM,BIE,BC) <- PSW (SM,IE,C)
     IE <- 0, C <- 0, SM unchanged (RIE, AE, TRAP) or cleared (EI)
     PC <- EVB + offset
   Returns the new PC and records it in cpu->eit_npc.                        */
static NOINLINE uint32_t eit_enter(m32r_cpu *cpu, uint32_t vec, uint32_t bpc,
                                   int clear_sm, int which)
{
    uint32_t old = cpu->psw & M32R_PSW_MASK;
    uint32_t nw;
    uint32_t base = cpu->evb;

    cpu->bbpc = cpu->bpc;
    cpu->bpc = bpc;
    if (!(cpu->gnu_compat && which == 1))   /* GNU's AE path does not save BBPSW */
        cpu->bbpsw = (old >> 8) & 0xc1u;
    nw = ((old & 0xc1u) << 8) | (old & M32R_PSW_SM);
    if (clear_sm && (nw & M32R_PSW_SM)) {
        switch_sm(cpu, nw, nw & ~M32R_PSW_SM);
        nw &= ~M32R_PSW_SM;
    }
    cpu->psw = nw;
    if (cpu->gnu_compat && which == 1)      /* GNU's AE vector ignores EVB */
        base = 0;
    cpu->n_eit[which]++;
    cpu->eit_taken = 1;
    cpu->eit_npc = (base + vec) & ~3u;
    return cpu->eit_npc;
}

static NOINLINE uint32_t do_rie(m32r_cpu *cpu, uint32_t pc)
{
    return eit_enter(cpu, M32R_VEC_RIE, pc, 0, 0);
}

static NOINLINE uint32_t do_trap(m32r_cpu *cpu, uint32_t pc, unsigned n)
{
    if (cpu->trap_hook && cpu->trap_hook(cpu, (int)n))
        return (pc & ~3u) + 4;
    /* BPC <- address of the next instruction WORD.  For a trap in the
       right-hand slot (address X+2) that is X+4; the GNU sim stores X+6
       ("pc + 4" without alignment), which RTE then masks down to X+4.       */
    return eit_enter(cpu, M32R_VEC_TRAP + 4 * n, cpu->gnu_compat ? pc + 4 : (pc & ~3u) + 4, 0, 2);
}

static NOINLINE uint32_t do_rte(m32r_cpu *cpu)
{
    uint32_t old = cpu->psw & M32R_PSW_MASK;
    uint32_t npc = cpu->bpc & ~3u;
    uint32_t nw = ((old >> 8) & 0xc1u) | ((cpu->bbpsw & 0xc1u) << 8);

    cpu->bpc = cpu->bbpc;
    if (!cpu->gnu_compat) {
        /* DEVIATION from the GNU sim: restoring SM from BSM switches the
           stack pointer (R15 is an alias of SPI/SPU selected by PSW.SM), and
           RTE clears the LOCK bit.  The GNU sim does neither.               */
        switch_sm(cpu, old, nw);
        cpu->lock = 0;
    }
    cpu->psw = nw;
    cpu->n_eit[4]++;
    recompute_evt(cpu);
    return npc;
}

void m32r_eit_rie(m32r_cpu *cpu)        { cpu->ipc = cpu->pc; cpu->pc = eit_enter(cpu, M32R_VEC_RIE, cpu->pc, 0, 0); }
void m32r_eit_ae(m32r_cpu *cpu)         { cpu->ipc = cpu->pc; cpu->pc = eit_enter(cpu, M32R_VEC_AE, cpu->pc, 0, 1); }
void m32r_eit_trap(m32r_cpu *cpu, int n){ cpu->ipc = cpu->pc; cpu->pc = eit_enter(cpu, M32R_VEC_TRAP + 4 * (uint32_t)(n & 15), (cpu->pc & ~3u) + 4, 0, 2); }
void m32r_eit_ei(m32r_cpu *cpu)         { cpu->ipc = cpu->pc; cpu->pc = eit_enter(cpu, M32R_VEC_EI, cpu->pc, cpu->ei_clears_sm, 3); }
void m32r_rte(m32r_cpu *cpu)            { cpu->pc = do_rte(cpu); }

void m32r_raise_ei(m32r_cpu *cpu)       { cpu->ei_pending = 1; cpu->evt = 1; }
void m32r_clear_ei(m32r_cpu *cpu)       { cpu->ei_pending = 0; }
void m32r_request_stop(m32r_cpu *cpu)   { cpu->stop_req = 1; cpu->evt = 1; }

/* ------------------------------------------------------------------------ */
/* memory map                                                                */
/* ------------------------------------------------------------------------ */
static int region_of(const m32r_cpu *cpu, uint32_t addr)
{
    int i;
    for (i = 0; i < cpu->nram; i++)
        if (addr - cpu->ram[i].base < cpu->ram[i].size)
            return i;
    return -1;
}

static void recalc_page(m32r_cpu *cpu, uint32_t page)
{
    uint32_t lo = page << PAGE_SHIFT, hi = lo + (PAGE_SIZE - 1);
    uintptr_t bias = 0;
    int i, kinds = 0;

    i = region_of(cpu, lo);
    if (i >= 0 && hi - cpu->ram[i].base < cpu->ram[i].size)
        bias = (uintptr_t)cpu->ram[i].host - (uintptr_t)cpu->ram[i].base;
    for (i = 0; i < cpu->nwatch; i++)
        if (cpu->wat[i].lo <= hi && cpu->wat[i].hi >= lo)
            kinds |= cpu->wat[i].kinds;
    cpu->rtab[page] = (kinds & M32R_WATCH_R) ? 0 : bias;
    cpu->wtab[page] = (kinds & M32R_WATCH_W) ? 0 : bias;
    cpu->ftab[page] = (kinds & M32R_WATCH_X) ? 0 : bias;
}

static void recalc_range(m32r_cpu *cpu, uint32_t lo, uint32_t hi)
{
    uint32_t p, p0 = lo >> PAGE_SHIFT, p1 = hi >> PAGE_SHIFT;
    for (p = p0; ; p++) {
        recalc_page(cpu, p);
        if (p == p1) break;
    }
}

int m32r_add_ram(m32r_cpu *cpu, uint32_t base, uint32_t size, uint8_t *host)
{
    if (cpu->nram >= M32R_MAX_RAM || size == 0 || host == NULL)
        return -1;
    if ((uint64_t)base + size > 0x100000000ull)
        return -1;
    cpu->ram[cpu->nram].base = base;
    cpu->ram[cpu->nram].size = size;
    cpu->ram[cpu->nram].host = host;
    cpu->nram++;
    recalc_range(cpu, base, base + (size - 1));
    return 0;
}

int m32r_watch_add(m32r_cpu *cpu, uint32_t lo, uint32_t hi, int kinds)
{
    int id = cpu->nwatch;
    if (id >= M32R_MAX_WATCH || hi < lo)
        return -1;
    cpu->wat[id].lo = lo;
    cpu->wat[id].hi = hi;
    cpu->wat[id].kinds = kinds & M32R_WATCH_ALL;
    cpu->nwatch++;
    recalc_range(cpu, lo, hi);
    return id;
}

void m32r_watch_clear(m32r_cpu *cpu)
{
    m32r_watch old[M32R_MAX_WATCH];
    int i, n = cpu->nwatch;
    memcpy(old, cpu->wat, sizeof(old));
    cpu->nwatch = 0;
    for (i = 0; i < n; i++)
        recalc_range(cpu, old[i].lo, old[i].hi);
}

uint8_t *m32r_host_ptr(m32r_cpu *cpu, uint32_t addr, uint32_t len)
{
    int i = region_of(cpu, addr);
    if (i < 0 || len == 0)
        return NULL;
    if ((addr - cpu->ram[i].base) + (uint64_t)len > cpu->ram[i].size)
        return NULL;
    return cpu->ram[i].host + (addr - cpu->ram[i].base);
}

static void check_watch(m32r_cpu *cpu, int kind, uint32_t addr, int size, uint32_t value)
{
    int i, bit = 1 << kind;
    uint32_t last = addr + (uint32_t)(size - 1);
    if (!cpu->watch)
        return;
    for (i = 0; i < cpu->nwatch; i++) {
        if ((cpu->wat[i].kinds & bit) && cpu->wat[i].lo <= last && cpu->wat[i].hi >= addr) {
            cpu->watch_value = value;
            cpu->watch(cpu, kind, addr, size, cpu->ipc);
            return;
        }
    }
}

static uint32_t io_access(m32r_cpu *cpu, uint32_t addr, int size, int kind, uint32_t value)
{
    if (cpu->mmio)
        return cpu->mmio(cpu, addr, size, kind, value, cpu->ipc);
    cpu->fault_addr = addr;
    cpu->fault_pc = cpu->ipc;
    cpu->fault_kind = kind;
    cpu->fault_size = size;
    if (!cpu->stop_pending) cpu->stop_pending = M32R_STOP_UNMAPPED;
    cpu->evt = 1;
    return 0;
}

/* Slow path for every access that is not a plain aligned RAM hit.
   kind: M32R_ACC_READ / WRITE / FETCH.  check_align: raise AE if unaligned.
   Returns 1 if an exception was taken (cpu->eit_npc is the new PC).         */
static NOINLINE int mem_slow(m32r_cpu *cpu, uint32_t addr, int size, int kind,
                             uint32_t *val, int check_align)
{
    int i, k, any = 0;
    uint32_t v = 0;

    if (check_align && cpu->ae_enable && (addr & (uint32_t)(size - 1))) {
        cpu->fault_addr = addr;
        cpu->fault_pc = cpu->ipc;
        cpu->fault_kind = kind;
        cpu->fault_size = size;
        eit_enter(cpu, M32R_VEC_AE, cpu->ipc, 0, 1);
        return 1;
    }

    i = region_of(cpu, addr);
    if (i >= 0 && (uint64_t)(addr - cpu->ram[i].base) + (uint32_t)size <= cpu->ram[i].size) {
        uint8_t *p = cpu->ram[i].host + (addr - cpu->ram[i].base);
        if (kind == M32R_ACC_WRITE) {
            v = *val;
            if (size < 4) v &= (1u << (8 * size)) - 1;
            if (cpu->nwatch) check_watch(cpu, kind, addr, size, v);
            if (size == 4) st_be32(p, v); else if (size == 2) st_be16(p, v); else p[0] = (uint8_t)v;
        } else {
            v = (size == 4) ? ld_be32(p) : (size == 2) ? ld_be16(p) : p[0];
            if (cpu->nwatch) check_watch(cpu, kind, addr, size, v);
            *val = v;
        }
        return 0;
    }

    /* not completely inside one RAM block */
    for (k = 0; k < size; k++) {
        if (region_of(cpu, addr + (uint32_t)k) >= 0) any = 1;
    }
    if (!any) {                                  /* pure MMIO */
        if (kind == M32R_ACC_WRITE) {
            v = *val;
            if (size < 4) v &= (1u << (8 * size)) - 1;
            if (cpu->nwatch) check_watch(cpu, kind, addr, size, v);
            io_access(cpu, addr, size, kind, v);
        } else {
            v = io_access(cpu, addr, size, kind, 0);
            if (size < 4) v &= (1u << (8 * size)) - 1;
            if (cpu->nwatch) check_watch(cpu, kind, addr, size, v);
            *val = v;
        }
        return 0;
    }
    /* straddles RAM blocks / RAM and MMIO: byte by byte */
    if (kind == M32R_ACC_WRITE) {
        v = *val;
        if (size < 4) v &= (1u << (8 * size)) - 1;
        if (cpu->nwatch) check_watch(cpu, kind, addr, size, v);
        for (k = 0; k < size; k++) {
            uint32_t a = addr + (uint32_t)k;
            uint32_t b = (v >> (8 * (size - 1 - k))) & 0xff;
            i = region_of(cpu, a);
            if (i >= 0) cpu->ram[i].host[a - cpu->ram[i].base] = (uint8_t)b;
            else io_access(cpu, a, 1, kind, b);
        }
    } else {
        for (k = 0; k < size; k++) {
            uint32_t a = addr + (uint32_t)k, b;
            i = region_of(cpu, a);
            if (i >= 0) b = cpu->ram[i].host[a - cpu->ram[i].base];
            else b = io_access(cpu, a, 1, kind, 0) & 0xff;
            v = (v << 8) | b;
        }
        if (cpu->nwatch) check_watch(cpu, kind, addr, size, v);
        *val = v;
    }
    return 0;
}

/* --- inline fast paths: return non-zero if an exception was taken -------- */
ALWAYS_INLINE int rd32(m32r_cpu *cpu, uint32_t a, uint32_t *v)
{
    uintptr_t b = cpu->rtab[a >> PAGE_SHIFT];
    if (LIKELY(b != 0 && (a & 3) == 0)) { *v = ld_be32((const uint8_t *)(b + a)); return 0; }
    return mem_slow(cpu, a, 4, M32R_ACC_READ, v, 1);
}
ALWAYS_INLINE int rd16(m32r_cpu *cpu, uint32_t a, uint32_t *v)
{
    uintptr_t b = cpu->rtab[a >> PAGE_SHIFT];
    if (LIKELY(b != 0 && (a & 1) == 0)) { *v = ld_be16((const uint8_t *)(b + a)); return 0; }
    return mem_slow(cpu, a, 2, M32R_ACC_READ, v, 1);
}
ALWAYS_INLINE int rd8(m32r_cpu *cpu, uint32_t a, uint32_t *v)
{
    uintptr_t b = cpu->rtab[a >> PAGE_SHIFT];
    if (LIKELY(b != 0)) { *v = *(const uint8_t *)(b + a); return 0; }
    return mem_slow(cpu, a, 1, M32R_ACC_READ, v, 1);
}
ALWAYS_INLINE int wr32(m32r_cpu *cpu, uint32_t a, uint32_t v)
{
    uintptr_t b = cpu->wtab[a >> PAGE_SHIFT];
    if (LIKELY(b != 0 && (a & 3) == 0)) { st_be32((uint8_t *)(b + a), v); return 0; }
    return mem_slow(cpu, a, 4, M32R_ACC_WRITE, &v, 1);
}
ALWAYS_INLINE int wr16(m32r_cpu *cpu, uint32_t a, uint32_t v)
{
    uintptr_t b = cpu->wtab[a >> PAGE_SHIFT];
    if (LIKELY(b != 0 && (a & 1) == 0)) { st_be16((uint8_t *)(b + a), v); return 0; }
    return mem_slow(cpu, a, 2, M32R_ACC_WRITE, &v, 1);
}
ALWAYS_INLINE int wr8(m32r_cpu *cpu, uint32_t a, uint32_t v)
{
    uintptr_t b = cpu->wtab[a >> PAGE_SHIFT];
    if (LIKELY(b != 0)) { *(uint8_t *)(b + a) = (uint8_t)v; return 0; }
    return mem_slow(cpu, a, 1, M32R_ACC_WRITE, &v, 1);
}

/* public accessors (no alignment exception) */
uint32_t m32r_rd8(m32r_cpu *cpu, uint32_t a)  { uint32_t v = 0; mem_slow(cpu, a, 1, M32R_ACC_READ, &v, 0); return v; }
uint32_t m32r_rd16(m32r_cpu *cpu, uint32_t a) { uint32_t v = 0; mem_slow(cpu, a, 2, M32R_ACC_READ, &v, 0); return v; }
uint32_t m32r_rd32(m32r_cpu *cpu, uint32_t a) { uint32_t v = 0; mem_slow(cpu, a, 4, M32R_ACC_READ, &v, 0); return v; }
void m32r_wr8(m32r_cpu *cpu, uint32_t a, uint32_t v)  { mem_slow(cpu, a, 1, M32R_ACC_WRITE, &v, 0); }
void m32r_wr16(m32r_cpu *cpu, uint32_t a, uint32_t v) { mem_slow(cpu, a, 2, M32R_ACC_WRITE, &v, 0); }
void m32r_wr32(m32r_cpu *cpu, uint32_t a, uint32_t v) { mem_slow(cpu, a, 4, M32R_ACC_WRITE, &v, 0); }

/* ------------------------------------------------------------------------ */
/* life cycle                                                                */
/* ------------------------------------------------------------------------ */
int m32r_init(m32r_cpu *cpu)
{
    memset(cpu, 0, sizeof(*cpu));
    cpu->rtab = (uintptr_t *)calloc(NPAGES, sizeof(uintptr_t));
    cpu->wtab = (uintptr_t *)calloc(NPAGES, sizeof(uintptr_t));
    cpu->ftab = (uintptr_t *)calloc(NPAGES, sizeof(uintptr_t));
    if (!cpu->rtab || !cpu->wtab || !cpu->ftab) {
        m32r_free(cpu);
        return -1;
    }
    cpu->ae_enable = 1;
    cpu->ei_clears_sm = 1;
    m32r_reset(cpu);
    return 0;
}

void m32r_free(m32r_cpu *cpu)
{
    free(cpu->rtab); free(cpu->wtab); free(cpu->ftab);
    cpu->rtab = cpu->wtab = cpu->ftab = NULL;
}

void m32r_reset(m32r_cpu *cpu)
{
    /* Reset interrupt: SM=0 (so R15 = SPI), IE=0, C=0, PC = 0x7ffffff0.
       General registers, accumulators, BPC and the backup bits are
       undefined on the real CPU and are left untouched here; EVB is
       cleared.                                                             */
    switch_sm(cpu, cpu->psw, cpu->psw & ~M32R_PSW_SM);
    cpu->psw &= (M32R_PSW_BSM | M32R_PSW_BIE | M32R_PSW_BC);
    cpu->evb = 0;
    cpu->lock = 0;
    cpu->pc = M32R_RESET_PC;
    cpu->ei_pending = 0;
    cpu->stop_req = 0;
    cpu->stop_pending = 0;
    cpu->evt = 0;
}

/* ------------------------------------------------------------------------ */
/* instruction semantics                                                     */
/* ------------------------------------------------------------------------ */
ALWAYS_INLINE int acc_index(m32r_cpu *cpu, unsigned f)
{
    if (UNLIKELY(f > 1)) unsure(cpu, M32R_UNSURE_ACC_IDX);
    return f != 0;
}

/* rac / rach, M32Rx form: accd <- round/saturate(accs << sh)               */
static NOINLINE void do_rac(m32r_cpu *cpu, uint32_t insn, int high)
{
    int d = acc_index(cpu, (insn >> 10) & 3);
    int s = acc_index(cpu, (insn >> 2) & 3);
    int sh = (int)(insn & 1) + 1;
    int64_t t = (int64_t)((uint64_t)cpu->acc[s] << sh);
    if (high) {
        t = (int64_t)((uint64_t)t + 0x80000000ull);
        if (t > (int64_t)0x00007fff00000000ll)      t = (int64_t)0x00007fff00000000ll;
        else if (t < (int64_t)0xffff800000000000ull) t = (int64_t)0xffff800000000000ull;
        else t &= (int64_t)0xffffffff00000000ull;
    } else {
        t = (int64_t)((uint64_t)t + 0x8000ull);
        if (t > (int64_t)0x00007fffffff0000ll)      t = (int64_t)0x00007fffffff0000ll;
        else if (t < (int64_t)0xffff800000000000ull) t = (int64_t)0xffff800000000000ull;
        else t &= (int64_t)0xffffffffffff0000ull;
    }
    cpu->acc[d] = SX56(t);
}

/* div/divu/rem/remu and the M32Rx/M32R2 narrow variants.  op = 0..3
   (div, divu, rem, remu), sub = low 16 bits of the instruction.            */
static NOINLINE void do_div(m32r_cpu *cpu, unsigned op, unsigned r1, unsigned r2, uint32_t sub)
{
    uint32_t a = cpu->r[r1], b = cpu->r[r2];

    if (sub == 0x10) {                    /* divh, divuh, remh, remuh */
        unsure(cpu, M32R_UNSURE_M32R2_DIV);
        if (op == 0 || op == 2) a = (uint32_t)(int32_t)(int16_t)a;
        /* divuh / remuh: the GNU sim does NOT truncate the dividend */
    } else if (sub == 0x18) {             /* divb, divub, remb, remub */
        unsure(cpu, M32R_UNSURE_M32R2_DIV);
        if (op == 0 || op == 2) a &= 0xffu;   /* GNU sim: zero-extended low byte */
        /* divub / remub: the GNU sim does NOT truncate the dividend */
    }
    if (b == 0) {                         /* divisor 0: Rdest unchanged (GNU sim) */
        unsure(cpu, M32R_UNSURE_DIV_ZERO);
        return;
    }
    switch (op) {
    case 0:
        if (a == 0x80000000u && b == 0xffffffffu) {   /* GNU sim crashes here */
            unsure(cpu, M32R_UNSURE_DIV_OVF);
            cpu->r[r1] = 0x80000000u;
        } else
            cpu->r[r1] = (uint32_t)((int32_t)a / (int32_t)b);
        break;
    case 1:
        cpu->r[r1] = a / b;
        break;
    case 2:
        if (a == 0x80000000u && b == 0xffffffffu) {
            unsure(cpu, M32R_UNSURE_DIV_OVF);
            cpu->r[r1] = 0;
        } else
            cpu->r[r1] = (uint32_t)((int32_t)a % (int32_t)b);
        break;
    default:
        cpu->r[r1] = a % b;
        break;
    }
}

static NOINLINE void do_setpsw(m32r_cpu *cpu, uint32_t imm8)
{
    if (cpu->gnu_compat) {
        /* GNU sim bug: "setpsw #imm" REPLACES the whole PSW by imm8
           (clears BSM/BIE/BC and every bit not in imm8).                    */
        m32r_set_psw(cpu, imm8);
    } else {
        /* DEVIATION: PSW |= imm8 (manual; also the comment in m32r.cpu).    */
        m32r_set_psw(cpu, (cpu->psw & M32R_PSW_MASK) | (imm8 & 0xffu));
    }
}

static NOINLINE void do_clrpsw(m32r_cpu *cpu, uint32_t imm8)
{
    m32r_set_psw(cpu, (cpu->psw & M32R_PSW_MASK) & ((~imm8 & 0xffu) | 0xff00u));
}

/* Execute one 16-bit instruction (bit 15 already cleared) located at pc.
   Returns the address of the next instruction: pc + 2 when execution simply
   continues, a branch target, or an EIT vector.                             */
ALWAYS_INLINE uint32_t exec16(m32r_cpu *cpu, uint32_t insn, uint32_t pc)
{
    uint32_t *const r = cpu->r;
    const unsigned r1 = (insn >> 8) & 15, r2 = insn & 15;
    uint32_t a, b, t, c;

    switch (((insn >> 8) & 0xf0) | ((insn >> 4) & 15)) {
    /* ---------------- op1 = 0 : ALU ---------------- */
    case 0x00: /* subv */
        a = r[r1]; b = r[r2]; t = a - b;
        r[r1] = t; SETC(cpu, ((a ^ b) & (a ^ t)) >> 31);
        break;
    case 0x01: /* subx */
        a = r[r1]; b = r[r2]; c = CBIT(cpu); t = a - b - c;
        r[r1] = t; SETC(cpu, (a < b) || (c && a == b));
        break;
    case 0x02: r[r1] -= r[r2]; break;                              /* sub  */
    case 0x03: r[r1] = 0u - r[r2]; break;                          /* neg  */
    case 0x04: SETC(cpu, (int32_t)r[r1] < (int32_t)r[r2]); break;  /* cmp  */
    case 0x05: SETC(cpu, r[r1] < r[r2]); break;                    /* cmpu */
    case 0x06: SETC(cpu, r[r1] == r[r2]); break;                   /* cmpeq (M32Rx) */
    case 0x07:
        if (r1 == 0) {                                             /* cmpz (M32Rx) */
            SETC(cpu, r[r2] == 0);
        } else if (r1 == 3) {                                      /* pcmpbz (M32Rx) */
            a = r[r2];
            SETC(cpu, !(a & 0xffu) || !(a & 0xff00u) || !(a & 0xff0000u) || !(a & 0xff000000u));
            unsure(cpu, M32R_UNSURE_HIDDEN);
        } else
            goto rie;
        break;
    case 0x08: /* addv */
        a = r[r1]; b = r[r2]; t = a + b;
        r[r1] = t; SETC(cpu, (~(a ^ b) & (a ^ t)) >> 31);
        break;
    case 0x09: /* addx */
        a = r[r1]; b = r[r2]; c = CBIT(cpu); t = a + b + c;
        r[r1] = t; SETC(cpu, (t < a) || (c && t == a));
        break;
    case 0x0a: r[r1] += r[r2]; break;                              /* add */
    case 0x0b: r[r1] = ~r[r2]; break;                              /* not */
    case 0x0c: r[r1] &= r[r2]; break;                              /* and */
    case 0x0d: r[r1] ^= r[r2]; break;                              /* xor */
    case 0x0e: r[r1] |= r[r2]; break;                              /* or  */
    case 0x0f: /* btst #bit,Rsrc : bit numbering MSB-first inside the low byte */
        if (r1 & 8) goto rie;
        SETC(cpu, (r[r2] & 0xffu) >> (7 - (r1 & 7)));
        break;

    /* ---------------- op1 = 1 ---------------- */
    case 0x10: r[r1] = r[r1] >> (r[r2] & 31); break;                         /* srl */
    case 0x12: r[r1] = (uint32_t)((int32_t)r[r1] >> (r[r2] & 31)); break;    /* sra */
    case 0x14: r[r1] = r[r1] << (r[r2] & 31); break;                         /* sll */
    case 0x16: r[r1] = r[r1] * r[r2]; break;                                 /* mul */
    case 0x18: r[r1] = r[r2]; break;                                         /* mv  */
    case 0x19: r[r1] = m32r_get_cr(cpu, r2); break;                          /* mvfc */
    case 0x1a: m32r_set_cr(cpu, r1, r[r2]); break;                           /* mvtc */
    case 0x1c:
        switch (r1) {
        case 12: unsure(cpu, M32R_UNSURE_HIDDEN); if (CBIT(cpu)) return r[r2] & ~3u; break;   /* jc  (M32Rx) */
        case 13: unsure(cpu, M32R_UNSURE_HIDDEN); if (!CBIT(cpu)) return r[r2] & ~3u; break;  /* jnc (M32Rx) */
        case 14:                                                   /* jl: target is read BEFORE R14 is written */
            t = r[r2] & ~3u;
            r[14] = (pc & ~3u) + 4;
            return t;
        case 15: return r[r2] & ~3u;                               /* jmp */
        default: goto rie;
        }
        break;
    case 0x1d:
        if (insn != 0x10d6) goto rie;
        return do_rte(cpu);                                        /* rte */
    case 0x1f:
        if (r1 != 0) goto rie;
        return do_trap(cpu, pc, r2);                               /* trap */

    /* ---------------- op1 = 2 : load / store ---------------- */
    case 0x20: if (UNLIKELY(wr8(cpu, r[r2], r[r1]))) return cpu->eit_npc; break;          /* stb */
    case 0x21: /* stb Rsrc1,@Rsrc2+ (M32Rx) */
        unsure(cpu, M32R_UNSURE_HIDDEN);
        a = r[r2]; if (UNLIKELY(wr8(cpu, a, r[r1]))) return cpu->eit_npc; r[r2] = a + 1; break;
    case 0x22: if (UNLIKELY(wr16(cpu, r[r2], r[r1]))) return cpu->eit_npc; break;         /* sth */
    case 0x23: /* sth Rsrc1,@Rsrc2+ (M32Rx) */
        unsure(cpu, M32R_UNSURE_HIDDEN);
        a = r[r2]; if (UNLIKELY(wr16(cpu, a, r[r1]))) return cpu->eit_npc; r[r2] = a + 2; break;
    case 0x24: if (UNLIKELY(wr32(cpu, r[r2], r[r1]))) return cpu->eit_npc; break;         /* st */
    case 0x25: /* unlock */
        unsure(cpu, M32R_UNSURE_LOCK);
        if (cpu->lock) { if (UNLIKELY(wr32(cpu, r[r2], r[r1]))) return cpu->eit_npc; }
        cpu->lock = 0;
        break;
    case 0x26: /* st Rsrc1,@+Rsrc2 */
        a = r[r2] + 4; if (UNLIKELY(wr32(cpu, a, r[r1]))) return cpu->eit_npc; r[r2] = a; break;
    case 0x27: /* st Rsrc1,@-Rsrc2 (push) */
        a = r[r2] - 4; if (UNLIKELY(wr32(cpu, a, r[r1]))) return cpu->eit_npc; r[r2] = a; break;
    case 0x28: if (UNLIKELY(rd8(cpu, r[r2], &t))) return cpu->eit_npc; r[r1] = (uint32_t)(int32_t)(int8_t)t; break;   /* ldb  */
    case 0x29: if (UNLIKELY(rd8(cpu, r[r2], &t))) return cpu->eit_npc; r[r1] = t; break;                             /* ldub */
    case 0x2a: if (UNLIKELY(rd16(cpu, r[r2], &t))) return cpu->eit_npc; r[r1] = (uint32_t)(int32_t)(int16_t)t; break; /* ldh  */
    case 0x2b: if (UNLIKELY(rd16(cpu, r[r2], &t))) return cpu->eit_npc; r[r1] = t; break;                            /* lduh */
    case 0x2c: if (UNLIKELY(rd32(cpu, r[r2], &t))) return cpu->eit_npc; r[r1] = t; break;                            /* ld   */
    case 0x2d: /* lock */
        unsure(cpu, M32R_UNSURE_LOCK);
        cpu->lock = 1;
        if (UNLIKELY(rd32(cpu, r[r2], &t))) return cpu->eit_npc;
        r[r1] = t;
        break;
    case 0x2e: /* ld Rdest,@Rsrc+ (pop).  If Rdest == Rsrc the increment wins (GNU sim). */
        a = r[r2];
        if (UNLIKELY(rd32(cpu, a, &t))) return cpu->eit_npc;
        if (UNLIKELY(r1 == r2)) unsure(cpu, M32R_UNSURE_LDPLUS_SAME);
        r[r1] = t; r[r2] = a + 4;
        break;

    /* ---------------- op1 = 3 : multiply / accumulate ---------------- */
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
    case 0x38: case 0x39: case 0x3a: case 0x3b: case 0x3c: case 0x3d: case 0x3e: case 0x3f: {
        const int ai = (insn >> 7) & 1;
        const int32_t s1 = (int32_t)r[r1], s2 = (int32_t)r[r2];
        int64_t p;
        switch ((insn >> 4) & 7) {
        case 0: p = (int64_t)(int32_t)((uint32_t)s1 & 0xffff0000u) * (int64_t)(int16_t)(s2 >> 16);
                cpu->acc[ai] = SX48(p); break;                                            /* mulhi  */
        case 1: p = (int64_t)(int32_t)((uint32_t)s1 << 16) * (int64_t)(int16_t)s2;
                cpu->acc[ai] = SX48(p); break;                                            /* mullo  */
        case 2: p = (int64_t)s1 * (int64_t)(int16_t)(s2 >> 16);
                if (ai) unsure(cpu, M32R_UNSURE_HIDDEN);
                cpu->acc[ai] = SX56(p); break;                                            /* mulwhi */
        case 3: p = (int64_t)s1 * (int64_t)(int16_t)s2;
                if (ai) unsure(cpu, M32R_UNSURE_HIDDEN);
                cpu->acc[ai] = SX56(p); break;                                            /* mulwlo */
        case 4: p = (int64_t)(int32_t)((uint32_t)s1 & 0xffff0000u) * (int64_t)(int16_t)(s2 >> 16);
                cpu->acc[ai] = SX56((uint64_t)cpu->acc[ai] + (uint64_t)p); break;         /* machi  */
        case 5: p = (int64_t)(int32_t)((uint32_t)s1 << 16) * (int64_t)(int16_t)s2;
                cpu->acc[ai] = SX56((uint64_t)cpu->acc[ai] + (uint64_t)p); break;         /* maclo  */
        case 6: p = (int64_t)s1 * (int64_t)(int16_t)(s2 >> 16);
                if (ai) unsure(cpu, M32R_UNSURE_HIDDEN);
                cpu->acc[ai] = SX56((uint64_t)cpu->acc[ai] + (uint64_t)p); break;         /* macwhi */
        default: p = (int64_t)s1 * (int64_t)(int16_t)s2;
                if (ai) unsure(cpu, M32R_UNSURE_HIDDEN);
                cpu->acc[ai] = SX56((uint64_t)cpu->acc[ai] + (uint64_t)p); break;         /* macwlo */
        }
        break;
    }

    /* ---------------- op1 = 4 : addi ---------------- */
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4a: case 0x4b: case 0x4c: case 0x4d: case 0x4e: case 0x4f:
        r[r1] += (uint32_t)(int32_t)(int8_t)insn;
        break;

    /* ---------------- op1 = 5 : shifts by immediate, accumulator ------- */
    case 0x50: case 0x51: r[r1] = r[r1] >> (insn & 31); break;                       /* srli */
    case 0x52: case 0x53: r[r1] = (uint32_t)((int32_t)r[r1] >> (insn & 31)); break;  /* srai */
    case 0x54: case 0x55: r[r1] = r[r1] << (insn & 31); break;                       /* slli */
    case 0x57: {
        int ai;
        if ((insn & 3) > 1) goto rie;
        ai = acc_index(cpu, (insn >> 2) & 3);
        if (insn & 1)                                                               /* mvtaclo */
            cpu->acc[ai] = (int64_t)(((uint64_t)cpu->acc[ai] & 0xffffffff00000000ull) | r[r1]);
        else                                                                        /* mvtachi */
            cpu->acc[ai] = SX56(((uint64_t)cpu->acc[ai] & 0xffffffffull) | ((uint64_t)r[r1] << 32));
        break;
    }
    case 0x58: if (insn & 0x0302) goto rie; do_rac(cpu, insn, 1); break;             /* rach */
    case 0x59: if (insn & 0x0302) goto rie; do_rac(cpu, insn, 0); break;             /* rac  */
    case 0x5a: { /* mulwu1 (M32Rx) */
        int64_t p = (int64_t)(int32_t)r[r1] * (int64_t)(r[r2] & 0xffffu);
        cpu->acc[1] = SX48(p);
        break;
    }
    case 0x5b: { /* macwu1 (M32Rx) */
        int64_t p = (int64_t)(int32_t)r[r1] * (int64_t)(r[r2] & 0xffffu);
        cpu->acc[1] = SX56((uint64_t)cpu->acc[1] + (uint64_t)p);
        break;
    }
    case 0x5c: { /* maclh1 (M32Rx) */
        int32_t p = (int32_t)((uint32_t)(int32_t)(int16_t)r[r1] * (uint32_t)((int32_t)r[r2] >> 16));
        cpu->acc[1] = SX56((uint64_t)cpu->acc[1] + ((uint64_t)(int64_t)p << 16));
        break;
    }
    case 0x5d: { /* msblo (M32Rx) */
        int64_t p = (int64_t)(int16_t)r[r1] * (int64_t)(int16_t)r[r2];
        p = (int64_t)((uint64_t)p << 32) >> 16;
        cpu->acc[0] = SX56((uint64_t)cpu->acc[0] - (uint64_t)p);
        break;
    }
    case 0x5e: /* sadd (M32Rx) */
        if (insn != 0x50e4) goto rie;
        cpu->acc[0] = SX56((uint64_t)(cpu->acc[1] >> 16) + (uint64_t)cpu->acc[0]);
        break;
    case 0x5f: {
        int ai;
        if ((insn & 3) == 3) goto rie;
        ai = acc_index(cpu, (insn >> 2) & 3);
        switch (insn & 3) {
        case 0:  r[r1] = (uint32_t)(cpu->acc[ai] >> 32); break;                      /* mvfachi */
        case 1:  r[r1] = (uint32_t)cpu->acc[ai]; break;                              /* mvfaclo */
        default: r[r1] = (uint32_t)(cpu->acc[ai] >> 16); break;                      /* mvfacmi */
        }
        break;
    }

    /* ---------------- op1 = 6 : ldi8 ---------------- */
    case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: case 0x67:
    case 0x68: case 0x69: case 0x6a: case 0x6b: case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        r[r1] = (uint32_t)(int32_t)(int8_t)insn;
        break;

    /* ---------------- op1 = 7 : nop, psw bits, short branches -------- */
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f:
        t = (pc & ~3u) + ((uint32_t)(int32_t)(int8_t)insn << 2);
        switch (r1) {
        case 0:  if (insn != 0x7000) goto rie; break;                                /* nop */
        case 1:  do_setpsw(cpu, insn & 0xff); break;                                 /* setpsw */
        case 2:  do_clrpsw(cpu, insn & 0xff); break;                                 /* clrpsw */
        case 4:  if (insn != 0x7401) goto rie; unsure(cpu, M32R_UNSURE_SC_SEQ); break; /* sc  */
        case 5:  if (insn != 0x7501) goto rie; unsure(cpu, M32R_UNSURE_SC_SEQ); break; /* snc */
        case 8:  if (CBIT(cpu))  { r[14] = (pc & ~3u) + 4; return t; } break;        /* bcl8  (M32Rx) */
        case 9:  if (!CBIT(cpu)) { r[14] = (pc & ~3u) + 4; return t; } break;        /* bncl8 (M32Rx) */
        case 12: if (CBIT(cpu))  return t; break;                                    /* bc8  */
        case 13: if (!CBIT(cpu)) return t; break;                                    /* bnc8 */
        case 14: r[14] = (pc & ~3u) + 4; return t;                                   /* bl8  */
        case 15: return t;                                                           /* bra8 */
        default: goto rie;
        }
        break;

    default:
        goto rie;
    }
    return pc + 2;

rie:
    return do_rie(cpu, pc);
}

/* Execute one 32-bit instruction located at pc (pc is word aligned).
   Returns the address of the next instruction.                              */
ALWAYS_INLINE uint32_t exec32(m32r_cpu *cpu, uint32_t insn, uint32_t pc)
{
    uint32_t *const r = cpu->r;
    const unsigned r1 = (insn >> 24) & 15, r2 = (insn >> 16) & 15;
    const uint32_t imm = insn & 0xffffu;
    const uint32_t simm = (uint32_t)(int32_t)(int16_t)insn;
    uint32_t a, b, t;

    switch (((insn >> 24) & 0xf0) | ((insn >> 20) & 15)) {
    /* ---------------- op1 = 8 ---------------- */
    case 0x84: if (r1) goto rie; SETC(cpu, (int32_t)r[r2] < (int32_t)simm); break;   /* cmpi  */
    case 0x85: if (r1) goto rie; SETC(cpu, r[r2] < simm); break;                     /* cmpui */
    case 0x86:
        a = r[r2];
        if (imm == 0x0000) {                                                         /* sat (M32Rx) */
            unsure(cpu, M32R_UNSURE_HIDDEN);
            r[r1] = CBIT(cpu) ? (((int32_t)a < 0) ? 0x7fffffffu : 0x80000000u) : a;
        } else if (imm == 0x0200) {                                                  /* sath (M32Rx) */
            r[r1] = ((int32_t)a >= 32767) ? 32767u : ((int32_t)a <= -32768) ? (uint32_t)-32768 : a;
        } else if (imm == 0x0300) {                                                  /* satb (M32Rx) */
            r[r1] = ((int32_t)a >= 127) ? 127u : ((int32_t)a <= -128) ? (uint32_t)-128 : a;
        } else
            goto rie;
        break;
    case 0x88: /* addv3 */
        a = r[r2]; b = simm; t = a + b;
        r[r1] = t; SETC(cpu, (~(a ^ b) & (a ^ t)) >> 31);
        break;
    case 0x8a: r[r1] = r[r2] + simm; break;                                          /* add3 */
    case 0x8c: r[r1] = r[r2] & imm; break;                                           /* and3 */
    case 0x8d: r[r1] = r[r2] ^ imm; break;                                           /* xor3 */
    case 0x8e: r[r1] = r[r2] | imm; break;                                           /* or3  */

    /* ---------------- op1 = 9 ---------------- */
    case 0x90: case 0x91: case 0x92: case 0x93:
        if (LIKELY(imm == 0)) {
            const unsigned op = (insn >> 20) & 3;
            a = r[r1]; b = r[r2];
            if (LIKELY(b != 0 && !(a == 0x80000000u && b == 0xffffffffu))) {
                switch (op) {
                case 0:  r[r1] = (uint32_t)((int32_t)a / (int32_t)b); break;         /* div  */
                case 1:  r[r1] = a / b; break;                                       /* divu */
                case 2:  r[r1] = (uint32_t)((int32_t)a % (int32_t)b); break;         /* rem  */
                default: r[r1] = a % b; break;                                       /* remu */
                }
            } else
                do_div(cpu, op, r1, r2, 0);
        } else if (imm == 0x10 || imm == 0x18) {
            do_div(cpu, (insn >> 20) & 3, r1, r2, imm);
        } else
            goto rie;
        break;
    case 0x98: r[r1] = r[r2] >> (imm & 31); break;                                   /* srl3 */
    case 0x9a: r[r1] = (uint32_t)((int32_t)r[r2] >> (imm & 31)); break;              /* sra3 */
    case 0x9c: r[r1] = r[r2] << (imm & 31); break;                                   /* sll3 */
    case 0x9f: if (r2) goto rie; r[r1] = simm; break;                                /* ldi16 */

    /* ---------------- op1 = 10 : load / store with displacement ------ */
    case 0xa0: if (UNLIKELY(wr8(cpu, r[r2] + simm, r[r1]))) return cpu->eit_npc; break;   /* stb */
    case 0xa2: if (UNLIKELY(wr16(cpu, r[r2] + simm, r[r1]))) return cpu->eit_npc; break;  /* sth */
    case 0xa4: if (UNLIKELY(wr32(cpu, r[r2] + simm, r[r1]))) return cpu->eit_npc; break;  /* st  */
    case 0xa6: /* bset #bit,@(disp,Rsrc) */
        if (r1 & 8) goto rie;
        a = r[r2] + simm;
        if (UNLIKELY(rd8(cpu, a, &t))) return cpu->eit_npc;
        t |= 1u << (7 - (r1 & 7));
        if (UNLIKELY(wr8(cpu, a, t))) return cpu->eit_npc;
        break;
    case 0xa7: /* bclr #bit,@(disp,Rsrc) */
        if (r1 & 8) goto rie;
        a = r[r2] + simm;
        if (UNLIKELY(rd8(cpu, a, &t))) return cpu->eit_npc;
        t &= ~(1u << (7 - (r1 & 7)));
        if (UNLIKELY(wr8(cpu, a, t))) return cpu->eit_npc;
        break;
    case 0xa8: if (UNLIKELY(rd8(cpu, r[r2] + simm, &t))) return cpu->eit_npc; r[r1] = (uint32_t)(int32_t)(int8_t)t; break;    /* ldb  */
    case 0xa9: if (UNLIKELY(rd8(cpu, r[r2] + simm, &t))) return cpu->eit_npc; r[r1] = t; break;                              /* ldub */
    case 0xaa: if (UNLIKELY(rd16(cpu, r[r2] + simm, &t))) return cpu->eit_npc; r[r1] = (uint32_t)(int32_t)(int16_t)t; break;  /* ldh  */
    case 0xab: if (UNLIKELY(rd16(cpu, r[r2] + simm, &t))) return cpu->eit_npc; r[r1] = t; break;                             /* lduh */
    case 0xac: if (UNLIKELY(rd32(cpu, r[r2] + simm, &t))) return cpu->eit_npc; r[r1] = t; break;                             /* ld   */

    /* ---------------- op1 = 11 : compare and branch ---------------- */
    case 0xb0: if (r[r1] == r[r2]) return pc + (simm << 2); break;                   /* beq  */
    case 0xb1: if (r[r1] != r[r2]) return pc + (simm << 2); break;                   /* bne  */
    case 0xb8: if (r1) goto rie; if (r[r2] == 0) return pc + (simm << 2); break;              /* beqz */
    case 0xb9: if (r1) goto rie; if (r[r2] != 0) return pc + (simm << 2); break;              /* bnez */
    case 0xba: if (r1) goto rie; if ((int32_t)r[r2] < 0) return pc + (simm << 2); break;      /* bltz */
    case 0xbb: if (r1) goto rie; if ((int32_t)r[r2] >= 0) return pc + (simm << 2); break;     /* bgez */
    case 0xbc: if (r1) goto rie; if ((int32_t)r[r2] <= 0) return pc + (simm << 2); break;     /* blez */
    case 0xbd: if (r1) goto rie; if ((int32_t)r[r2] > 0) return pc + (simm << 2); break;      /* bgtz */

    /* ---------------- op1 = 13 : seth ---------------- */
    case 0xdc: if (r2) goto rie; r[r1] = imm << 16; break;                           /* seth */

    /* ---------------- op1 = 14 : ld24 ---------------- */
    case 0xe0: case 0xe1: case 0xe2: case 0xe3: case 0xe4: case 0xe5: case 0xe6: case 0xe7:
    case 0xe8: case 0xe9: case 0xea: case 0xeb: case 0xec: case 0xed: case 0xee: case 0xef:
        r[r1] = insn & 0x00ffffffu;
        break;

    /* ---------------- op1 = 15 : 24-bit branches ---------------- */
    case 0xf0: case 0xf1: case 0xf2: case 0xf3: case 0xf4: case 0xf5: case 0xf6: case 0xf7:
    case 0xf8: case 0xf9: case 0xfa: case 0xfb: case 0xfc: case 0xfd: case 0xfe: case 0xff:
        t = pc + ((uint32_t)((int32_t)(insn << 8) >> 8) << 2);
        switch (r1) {
        case 8:  if (CBIT(cpu))  { r[14] = pc + 4; return t; } break;                /* bcl24  (M32Rx) */
        case 9:  if (!CBIT(cpu)) { r[14] = pc + 4; return t; } break;                /* bncl24 (M32Rx) */
        case 12: if (CBIT(cpu))  return t; break;                                    /* bc24  */
        case 13: if (!CBIT(cpu)) return t; break;                                    /* bnc24 */
        case 14: r[14] = pc + 4; return t;                                           /* bl24  */
        case 15: return t;                                                           /* bra24 */
        default: goto rie;
        }
        break;

    default:
        goto rie;
    }
    return pc + 4;

rie:
    return do_rie(cpu, pc);
}

static NOINLINE uint32_t exec16_ni(m32r_cpu *cpu, uint32_t insn, uint32_t pc)
{
    return exec16(cpu, insn, pc);
}

/* ------------------------------------------------------------------------ */
/* parallel pairs                                                            */
/* ------------------------------------------------------------------------ */
/* Which pipelines may execute a 16-bit instruction: bit0 = O (left half),
   bit1 = S (right half).  Taken from the PIPE attributes in m32r.cpu, with
   the M32R2 rule for shifts (both pipes).                                   */
static int pipes16(uint32_t insn)
{
    unsigned k = ((insn >> 8) & 0xf0) | ((insn >> 4) & 15);
    if (k <= 0x0e) return 3;                      /* alu, cmp, cmpz, pcmpbz  */
    if (k == 0x10 || k == 0x12 || k == 0x14) return 3;       /* srl sra sll  */
    if (k == 0x16) return 2;                      /* mul                     */
    if (k == 0x18) return 3;                      /* mv                      */
    if (k >= 0x30 && k <= 0x3f) return 2;         /* mulXX, macXX            */
    if (k >= 0x40 && k <= 0x4f) return 3;         /* addi                    */
    if (k >= 0x50 && k <= 0x55) return 3;         /* srli srai slli          */
    if (k >= 0x57 && k <= 0x5f) return 2;         /* accumulator ops         */
    if (k >= 0x60 && k <= 0x6f) return 3;         /* ldi8                    */
    if (insn == 0x7000) return 3;                 /* nop                     */
    return 1;                                     /* everything else: O only */
}

/* What a 16-bit instruction writes: bits 0..15 = R0..R15, then the flags
   below.  Used to resolve "both halves of a pair write the same thing" the
   way the GNU sim does (the left half wins, even when it rewrites the old
   value), and to flag such pairs.                                           */
#define WS_C     0x00010000u
#define WS_A0    0x00020000u
#define WS_A1    0x00040000u
#define WS_LOCK  0x00080000u
#define WS_CR    0x00100000u    /* PSW / control registers: merged by value */
#define WS_R14C  0x00200000u    /* R14, only if the branch is taken (bcl, bncl) */

static uint32_t wset16(uint32_t insn)
{
    const unsigned r1 = (insn >> 8) & 15, r2 = insn & 15;
    const uint32_t d1 = 1u << r1, d2 = 1u << r2;

    switch (((insn >> 8) & 0xf0) | ((insn >> 4) & 15)) {
    case 0x00: case 0x01: case 0x08: case 0x09: return d1 | WS_C;      /* subv subx addv addx */
    case 0x02: case 0x03: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: return d1;
    case 0x04: case 0x05: case 0x06: case 0x07: case 0x0f: return WS_C;  /* cmp.. btst */
    case 0x10: case 0x12: case 0x14: case 0x16: case 0x18: case 0x19: return d1;
    case 0x1a: return r1 == 0 ? (WS_CR | WS_C) : r1 == 1 ? WS_C : WS_CR;   /* mvtc */
    case 0x1c: return r1 == 14 ? (1u << 14) : 0;                       /* jl */
    case 0x1d: return WS_CR | WS_C | WS_LOCK;                          /* rte */
    case 0x21: case 0x23: case 0x26: case 0x27: return d2;             /* stores with update */
    case 0x25: return WS_LOCK;                                         /* unlock */
    case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c: return d1;  /* loads */
    case 0x2d: return d1 | WS_LOCK;                                    /* lock */
    case 0x2e: return d1 | d2;                                         /* ld @r+ */
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: return d1;
    case 0x57: return (insn & 0x0c) ? WS_A1 : WS_A0;                   /* mvtachi/lo */
    case 0x58: case 0x59: return (insn & 0x0c00) ? WS_A1 : WS_A0;      /* rach, rac */
    case 0x5a: case 0x5b: case 0x5c: return WS_A1;                     /* mulwu1 macwu1 maclh1 */
    case 0x5d: case 0x5e: return WS_A0;                                /* msblo, sadd */
    case 0x5f: return d1;                                              /* mvfacXX */
    default: break;
    }
    switch (insn >> 12) {
    case 3: return (insn & 0x80) ? WS_A1 : WS_A0;                      /* mulXX, macXX */
    case 4: case 6: return d1;                                         /* addi, ldi8 */
    case 7:
        if (r1 == 1 || r1 == 2) return WS_CR | WS_C;                   /* setpsw, clrpsw */
        if (r1 == 8 || r1 == 9) return WS_R14C;                        /* bcl, bncl */
        if (r1 == 14) return 1u << 14;                                 /* bl */
        return 0;
    default: return 0;
    }
}

typedef struct {
    uint32_t r[16];
    uint32_t psw, spi, spu, bpc, evb, bbpsw, bbpc, cr4;
    int64_t  acc[2];
    uint32_t lock;
} arch_state;

static void save_arch(const m32r_cpu *cpu, arch_state *s)
{
    memcpy(s->r, cpu->r, sizeof(s->r));
    s->psw = cpu->psw; s->spi = cpu->spi; s->spu = cpu->spu; s->bpc = cpu->bpc;
    s->evb = cpu->evb; s->bbpsw = cpu->bbpsw; s->bbpc = cpu->bbpc; s->cr4 = cpu->cr4;
    s->acc[0] = cpu->acc[0]; s->acc[1] = cpu->acc[1];
    s->lock = cpu->lock;
}

static void load_arch(m32r_cpu *cpu, const arch_state *s)
{
    memcpy(cpu->r, s->r, sizeof(s->r));
    cpu->psw = s->psw; cpu->spi = s->spi; cpu->spu = s->spu; cpu->bpc = s->bpc;
    cpu->evb = s->evb; cpu->bbpsw = s->bbpsw; cpu->bbpc = s->bbpc; cpu->cr4 = s->cr4;
    cpu->acc[0] = s->acc[0]; cpu->acc[1] = s->acc[1];
    cpu->lock = s->lock;
}

/* Execute "L || R" at pc (word aligned).  Both halves read the state as it
   was before the pair.  When both write the same register the LEFT half
   wins (GNU sim order).  Special cases, as in the GNU sim:
     trap || R : R is executed first, then the trap;
     sc/snc || R : R is skipped when the condition holds.                    */
static NOINLINE uint32_t exec_pair(m32r_cpu *cpu, uint32_t w, uint32_t pc)
{
    const uint32_t L = w >> 16, R = w & 0x7fffu;
    arch_state pre, postL;
    uint32_t nL, nR, chg, wl, wr;
    int i, conflict = 0;

    cpu->n_pairs++;
    if (!(pipes16(L) & 1) || !(pipes16(R) & 2))
        unsure(cpu, M32R_UNSURE_PAR_ILLEGAL);

    if ((L & 0xfff0u) == 0x10f0u) {               /* trap || R */
        cpu->eit_taken = 0;
        cpu->ipc = pc + 2;
        nR = exec16_ni(cpu, R, pc + 2);
        if (cpu->eit_taken) return nR;
        cpu->ipc = pc;
        return exec16_ni(cpu, L, pc);
    }
    if (L == 0x7401u || L == 0x7501u) {           /* sc || R, snc || R */
        uint32_t skip = (L == 0x7401u) ? CBIT(cpu) : !CBIT(cpu);
        unsure(cpu, M32R_UNSURE_HIDDEN);
        if (skip) return pc + 4;
        cpu->ipc = pc + 2;
        return exec16_ni(cpu, R, pc + 2);
    }

    save_arch(cpu, &pre);
    cpu->eit_taken = 0;
    cpu->ipc = pc;
    nL = exec16_ni(cpu, L, pc);
    if (cpu->eit_taken)                           /* exception in L cancels R */
        return nL;
    save_arch(cpu, &postL);
    load_arch(cpu, &pre);
    cpu->ipc = pc + 2;
    nR = exec16_ni(cpu, R, pc + 2);

    /* merge: everything L writes goes on top of R's result */
    wl = wset16(L);
    wr = wset16(R);
    if (wl & WS_R14C) wl = (nL != pc + 2) ? (1u << 14) : 0;
    if (wr & WS_R14C) wr = 1u << 14;
    if (wl & wr & ~(uint32_t)WS_CR) conflict = 1;
    for (i = 0; i < 16; i++)
        if (wl & (1u << i)) cpu->r[i] = postL.r[i];
    if (wl & WS_A0) cpu->acc[0] = postL.acc[0];
    if (wl & WS_A1) cpu->acc[1] = postL.acc[1];
    if (wl & WS_C) cpu->psw = (cpu->psw & ~M32R_PSW_C) | (postL.psw & M32R_PSW_C);
    if (wl & WS_LOCK) cpu->lock = postL.lock;
    if (wl & WS_CR) {
        /* mvtc / setpsw / clrpsw / rte on the left: merge what changed */
        chg = (postL.psw ^ pre.psw) & ~M32R_PSW_C;
        if (chg) {
            if ((cpu->psw ^ pre.psw) & chg) conflict = 1;
            cpu->psw = (cpu->psw & ~chg) | (postL.psw & chg);
        }
        if (postL.r[15] != pre.r[15]) {
            if (wr & 0x8000u) conflict = 1;
            cpu->r[15] = postL.r[15];
        }
        if (postL.spi != pre.spi) cpu->spi = postL.spi;
        if (postL.spu != pre.spu) cpu->spu = postL.spu;
        if (postL.bpc != pre.bpc) cpu->bpc = postL.bpc;
        if (postL.evb != pre.evb) cpu->evb = postL.evb;
        if (postL.bbpsw != pre.bbpsw) cpu->bbpsw = postL.bbpsw;
        if (postL.bbpc != pre.bbpc) cpu->bbpc = postL.bbpc;
        if (postL.cr4 != pre.cr4) cpu->cr4 = postL.cr4;
    }
    if (conflict)
        unsure(cpu, M32R_UNSURE_PAR_ILLEGAL);
    recompute_evt(cpu);

    if (cpu->eit_taken)                           /* exception raised by R */
        return nR;
    if (nL != pc + 2)                             /* L branched */
        return nL;
    return nR;                                    /* pc + 4, or R's target (illegal pair) */
}

/* ------------------------------------------------------------------------ */
/* run loop                                                                  */
/* ------------------------------------------------------------------------ */
/* Returns a stop reason (>= 0) or -1 to continue.                           */
static NOINLINE int handle_events(m32r_cpu *cpu)
{
    if (cpu->stop_pending) {
        int rsn = cpu->stop_pending;
        cpu->stop_pending = 0;
        return rsn;
    }
    if (cpu->stop_req) {
        cpu->stop_req = 0;
        return M32R_STOP_REQUEST;
    }
    if (cpu->ei_pending && (cpu->psw & M32R_PSW_IE)) {
        if (cpu->pc & 2)
            return -1;      /* interrupts are accepted at word boundaries only;
                               evt stays set, so we come back after the
                               right-hand instruction                        */
        cpu->ei_pending = 0;
        cpu->ipc = cpu->pc;
        cpu->pc = eit_enter(cpu, M32R_VEC_EI, cpu->pc, cpu->ei_clears_sm, 3);
        if (cpu->ei_ack)
            cpu->ei_ack(cpu);
    }
    cpu->evt = 0;
    recompute_evt(cpu);
    return -1;
}

int m32r_run(m32r_cpu *cpu, uint64_t max_insns)
{
    uint64_t left = max_insns;
    uint32_t pc = cpu->pc;
    m32r_trace_fn tr = cpu->trace;
    int reason;

    for (;;) {
        uint32_t w, npc;

        if (UNLIKELY(cpu->evt)) {
            cpu->pc = pc;
            reason = handle_events(cpu);
            if (reason >= 0)
                break;
            pc = cpu->pc;
            tr = cpu->trace;
        }
        if (UNLIKELY(left == 0)) {
            reason = M32R_STOP_COUNT;
            break;
        }

        if (LIKELY((pc & 2) == 0)) {
            uintptr_t fb = cpu->ftab[pc >> PAGE_SHIFT];
            cpu->ipc = pc;
            if (LIKELY(fb != 0))
                w = ld_be32((const uint8_t *)(fb + pc));
            else {
                mem_slow(cpu, pc, 4, M32R_ACC_FETCH, &w, 0);
                if (UNLIKELY(cpu->stop_pending)) continue;   /* fetch from unmapped memory */
            }

            if (w & 0x80000000u) {                        /* one 32-bit instruction */
                if (UNLIKELY(tr != NULL)) tr(cpu, pc, w);
                pc = exec32(cpu, w, pc);
                left--;
            } else if ((w & 0x8000u) && (w & 0xffffu) != 0xf000u) {   /* L || R */
                if (UNLIKELY(tr != NULL)) { tr(cpu, pc, w >> 16); tr(cpu, pc + 2, w & 0xffffu); }
                cpu->pc = pc;
                pc = exec_pair(cpu, w, pc);
                left = (left >= 2) ? left - 2 : 0;
            } else {                                      /* L -> R, or L || nop */
                if (UNLIKELY(tr != NULL)) {
                    tr(cpu, pc, w >> 16);
                    if (w & 0x8000u) tr(cpu, pc + 2, 0xf000u);
                }
                npc = exec16(cpu, w >> 16, pc);
                left--;
                if (LIKELY(npc == pc + 2)) {
                    if (w & 0x8000u) {                    /* "|| nop": nothing to do */
                        npc = pc + 4;
                    } else if (LIKELY(left != 0 && !cpu->evt)) {
                        cpu->ipc = npc;
                        if (UNLIKELY(tr != NULL)) tr(cpu, npc, w & 0xffffu);
                        npc = exec16(cpu, w & 0xffffu, npc);
                        left--;
                    }
                }
                pc = npc;
            }
        } else {
            /* resuming at the right-hand 16-bit instruction of a word */
            uintptr_t fb = cpu->ftab[pc >> PAGE_SHIFT];
            cpu->ipc = pc;
            if (LIKELY(fb != 0))
                w = ld_be16((const uint8_t *)(fb + pc));
            else {
                mem_slow(cpu, pc, 2, M32R_ACC_FETCH, &w, 0);
                if (UNLIKELY(cpu->stop_pending)) continue;
            }
            if (UNLIKELY(tr != NULL)) tr(cpu, pc, w);
            if (w & 0x8000u) {
                if (w != 0xf000u) unsure(cpu, M32R_UNSURE_ODD_PAR);
                w &= 0x7fffu;
            }
            pc = exec16_ni(cpu, w, pc);
            left--;
        }
    }

    cpu->pc = pc;
    cpu->icount += max_insns - left;
    return reason;
}
