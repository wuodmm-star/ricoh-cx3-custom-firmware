/*
 * m32r_core.h - instruction-level emulator core for the Renesas M32R
 *               (base M32R + M32Rx + M32R2 instruction sets), big-endian.
 *
 * CPU core only: no peripherals.  Memory outside the registered RAM blocks
 * is forwarded to a user MMIO callback.
 *
 * See README.md for the API summary, the verification results and the list
 * of known deviations / unverified corners.
 */
#ifndef M32R_CORE_H
#define M32R_CORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- PSW bits (cr0, low 16 bits) -------------------------------------- */
#define M32R_PSW_C    0x0001u   /* condition bit (same bit as CBR / cr1)   */
#define M32R_PSW_IE   0x0040u   /* interrupt enable                        */
#define M32R_PSW_SM   0x0080u   /* stack mode: 0 = SPI, 1 = SPU            */
#define M32R_PSW_BC   0x0100u   /* backup of C                             */
#define M32R_PSW_BIE  0x4000u   /* backup of IE                            */
#define M32R_PSW_BSM  0x8000u   /* backup of SM                            */
#define M32R_PSW_MASK 0xC1C1u

/* ---- control register numbers (mvtc / mvfc) --------------------------- */
#define M32R_CR_PSW   0
#define M32R_CR_CBR   1
#define M32R_CR_SPI   2
#define M32R_CR_SPU   3
#define M32R_CR_EVB   5
#define M32R_CR_BPC   6
#define M32R_CR_BBPSW 8
#define M32R_CR_BBPC  14

/* ---- EIT vector offsets (added to EVB) -------------------------------- */
#define M32R_VEC_SBI   0x10
#define M32R_VEC_RIE   0x20
#define M32R_VEC_AE    0x30
#define M32R_VEC_TRAP  0x40     /* + 4*n */
#define M32R_VEC_EI    0x80
#define M32R_RESET_PC  0x7ffffff0u

/* ---- m32r_run() return codes ------------------------------------------ */
enum {
    M32R_STOP_COUNT    = 0,     /* max_insns executed                       */
    M32R_STOP_REQUEST  = 1,     /* m32r_request_stop() was called           */
    M32R_STOP_UNMAPPED = 2,     /* access outside RAM with no mmio callback */
    M32R_STOP_UNSURE   = 3      /* stop_on_unsure set and a doubtful
                                   instruction was executed                 */
};

/* ---- access kinds (mmio callback "is_write" argument, watch "kind") --- */
enum {
    M32R_ACC_READ  = 0,
    M32R_ACC_WRITE = 1,
    M32R_ACC_FETCH = 2
};
#define M32R_WATCH_R 1          /* kind masks for m32r_watch_add()          */
#define M32R_WATCH_W 2
#define M32R_WATCH_X 4
#define M32R_WATCH_ALL 7

/* ---- "unsure" reasons: behaviours that could not be verified ---------- */
/* Each time such an instruction is executed the bit is OR-ed into
   cpu->unsure_mask, cpu->unsure_count is incremented and cpu->unsure_pc is
   set.  Nothing else happens unless cpu->stop_on_unsure is non-zero.      */
#define M32R_UNSURE_PAR_ILLEGAL  0x0001u /* parallel pair that the assembler
                                            would reject (wrong pipeline, or
                                            both halves write one register) */
#define M32R_UNSURE_SC_SEQ       0x0002u /* sc/snc not as left half of a pair */
#define M32R_UNSURE_M32R2_DIV    0x0004u /* divh/divb/divuh/divub/remh/remb/
                                            remuh/remub                      */
#define M32R_UNSURE_DIV_OVF      0x0008u /* 0x80000000 / -1                  */
#define M32R_UNSURE_DIV_ZERO     0x0010u /* division by zero                 */
#define M32R_UNSURE_CR           0x0020u /* mvtc/mvfc on an undefined cr     */
#define M32R_UNSURE_ACC_IDX      0x0040u /* accumulator field value 2 or 3   */
#define M32R_UNSURE_LDPLUS_SAME  0x0080u /* ld Rx,@Rx+ (same register)       */
#define M32R_UNSURE_MVTC_CBR     0x0100u /* mvtc to CBR                      */
#define M32R_UNSURE_ODD_PAR      0x0200u /* resumed at pc&2 on a halfword
                                            whose bit 15 is set              */
#define M32R_UNSURE_LOCK         0x0400u /* lock / unlock executed           */
#define M32R_UNSURE_HIDDEN       0x0800u /* undocumented M32Rx insn executed:
                                            sat, pcmpbz, sc, snc, jc, jnc,
                                            sth @r+, stb @r+, macwhi/macwlo/
                                            mulwhi/mulwlo with a1            */
#define M32R_UNSURE_BACKUP2      0x1000u /* mvtc/mvfc of BBPSW/BBPC (cr8/cr14;
                                            exist in the GNU model only)     */

#define M32R_MAX_RAM    32
#define M32R_MAX_WATCH  64
#define M32R_PAGE_SHIFT 12

typedef struct m32r_cpu m32r_cpu;

/* MMIO callback.  kind: M32R_ACC_READ / M32R_ACC_WRITE / M32R_ACC_FETCH.
   size = 1, 2 or 4.  For reads/fetches return the value (right-justified);
   for writes 'value' is the value written and the return value is ignored.
   pc is the address of the instruction doing the access.                  */
typedef uint32_t (*m32r_mmio_fn)(m32r_cpu *cpu, uint32_t addr, int size,
                                 int is_write, uint32_t value, uint32_t pc);

/* Per-instruction trace callback, called BEFORE the instruction executes.
   insn is the 32-bit instruction word (bit 31 set) or a 16-bit instruction
   (value < 0x10000).  For the right half of a parallel pair bit 15 is set
   (e.g. 0xf000 for "|| nop"); both halves of a parallel pair are reported
   (left, then right) before the pair executes.                            */
typedef void (*m32r_trace_fn)(m32r_cpu *cpu, uint32_t pc, uint32_t insn);

/* Watch callback.  kind = M32R_ACC_*.  For writes it is called before the
   memory changes; cpu->watch_value holds the value written (writes) or the
   value read (reads/fetches).                                             */
typedef void (*m32r_watch_fn)(m32r_cpu *cpu, int kind, uint32_t addr,
                              int size, uint32_t pc);

/* TRAP hook: called when a TRAP n instruction executes, before any state
   change.  Return 0 for normal EIT processing (vector EVB+0x40+4n), or
   non-zero if the hook handled the trap: execution then continues at
   (pc & ~3) + 4 with no other state change.                               */
typedef int (*m32r_trap_fn)(m32r_cpu *cpu, int n);

typedef struct { uint32_t base, size; uint8_t *host; } m32r_ram;
typedef struct { uint32_t lo, hi; int kinds; } m32r_watch;   /* [lo, hi] inclusive */

struct m32r_cpu {
    /* ------------------- architectural state ------------------------- */
    uint32_t r[16];     /* R0..R15.  R15 is the ACTIVE stack pointer       */
    uint32_t pc;        /* valid whenever m32r_run() is not executing      */
    uint32_t psw;       /* BSM BIE BC (bits 15,14,8)  SM IE C (bits 7,6,0);
                           bit 0 is always the live condition bit (= CBR)  */
    uint32_t spi;       /* storage of SPI while it is NOT the active stack
                           pointer (PSW.SM = 1).  Use m32r_get_cr().       */
    uint32_t spu;       /* storage of SPU while PSW.SM = 0                 */
    uint32_t bpc;       /* cr6                                             */
    uint32_t evb;       /* cr5: EIT vector base                            */
    uint32_t bbpsw;     /* cr8  (second-level backup, GNU sim model)       */
    uint32_t bbpc;      /* cr14 (second-level backup, GNU sim model)       */
    uint32_t cr4;       /* cr4: plain storage (as in the GNU sim)          */
    int64_t  acc[2];    /* A0, A1: 56-bit accumulators, always stored
                           sign-extended from bit 55                       */
    uint32_t lock;      /* LOCK bit                                        */

    /* ------------------- configuration ------------------------------- */
    int ae_enable;      /* 1: unaligned 16/32-bit data access raises AE
                           0: access is done byte-wise (default 1)         */
    int ei_clears_sm;   /* 1: accepting EI clears PSW.SM (default 1)       */
    int gnu_compat;     /* TEST ONLY: reproduce the known GNU-sim bugs
                           (see README.md).  Default 0.                   */
    int stop_on_unsure; /* stop the run after an "unsure" instruction      */

    /* ------------------- hooks --------------------------------------- */
    void         *user;
    m32r_mmio_fn  mmio;
    m32r_trace_fn trace;      /* NULL = no tracing                         */
    m32r_watch_fn watch;
    m32r_trap_fn  trap_hook;
    void        (*ei_ack)(m32r_cpu *cpu);  /* called when EI is accepted   */

    /* ------------------- status / statistics ------------------------- */
    uint64_t icount;          /* instructions executed (a parallel pair
                                 counts 2, "insn || nop" counts 1)         */
    uint64_t n_pairs;         /* true parallel pairs executed              */
    uint64_t n_eit[5];        /* RIE, AE, TRAP, EI, RTE counts             */
    uint32_t unsure_mask, unsure_count, unsure_pc;
    uint32_t fault_addr, fault_pc; int fault_kind, fault_size; /* last
                                 unmapped access / last address exception  */
    uint32_t watch_value;
    uint32_t ipc;             /* address of the instruction being executed */

    /* ------------------- internals ----------------------------------- */
    volatile int evt;         /* something needs attention at next boundary */
    volatile int stop_req;
    int       ei_pending;
    int       stop_pending;   /* internal stop reason (>0)                 */
    int       eit_taken;
    uint32_t  eit_npc;
    int       nram, nwatch;
    m32r_ram   ram[M32R_MAX_RAM];
    m32r_watch wat[M32R_MAX_WATCH];
    uintptr_t *rtab, *wtab, *ftab;   /* page -> host bias, 0 = slow path   */
};

/* ---- life cycle -------------------------------------------------------- */
int  m32r_init(m32r_cpu *cpu);       /* zero + allocate tables; 0 = ok       */
void m32r_free(m32r_cpu *cpu);
void m32r_reset(m32r_cpu *cpu);      /* reset EIT: PSW=0, EVB=0, PC=7ffffff0 */

/* ---- memory map -------------------------------------------------------- */
int  m32r_add_ram(m32r_cpu *cpu, uint32_t base, uint32_t size, uint8_t *host);
int  m32r_watch_add(m32r_cpu *cpu, uint32_t lo, uint32_t hi, int kinds); /* returns id or -1 */
void m32r_watch_clear(m32r_cpu *cpu);
uint8_t *m32r_host_ptr(m32r_cpu *cpu, uint32_t addr, uint32_t len); /* NULL if not inside one RAM block */

/* Data access exactly as an instruction would do it (RAM fast path, MMIO
   callback, watches).  These never raise AE: unaligned = byte-wise.       */
uint32_t m32r_rd8 (m32r_cpu *cpu, uint32_t addr);
uint32_t m32r_rd16(m32r_cpu *cpu, uint32_t addr);
uint32_t m32r_rd32(m32r_cpu *cpu, uint32_t addr);
void     m32r_wr8 (m32r_cpu *cpu, uint32_t addr, uint32_t v);
void     m32r_wr16(m32r_cpu *cpu, uint32_t addr, uint32_t v);
void     m32r_wr32(m32r_cpu *cpu, uint32_t addr, uint32_t v);

/* ---- execution --------------------------------------------------------- */
int  m32r_run(m32r_cpu *cpu, uint64_t max_insns);   /* returns M32R_STOP_*  */
void m32r_request_stop(m32r_cpu *cpu);              /* from a callback      */

/* ---- registers --------------------------------------------------------- */
uint32_t m32r_get_cr(m32r_cpu *cpu, unsigned n);          /* like mvfc      */
void     m32r_set_cr(m32r_cpu *cpu, unsigned n, uint32_t v); /* like mvtc   */
void     m32r_set_psw(m32r_cpu *cpu, uint32_t v);  /* swaps SPI/SPU if SM changes */
#define  m32r_get_psw(cpu) ((cpu)->psw & M32R_PSW_MASK)
#define  m32r_get_c(cpu)   ((cpu)->psw & 1u)

/* ---- EIT (callable between m32r_run() calls) --------------------------- */
void m32r_raise_ei(m32r_cpu *cpu);   /* latch an external interrupt request;
                                        taken when PSW.IE=1 at a word
                                        boundary, then the latch is cleared */
void m32r_clear_ei(m32r_cpu *cpu);   /* withdraw a not-yet-accepted request */
void m32r_eit_rie(m32r_cpu *cpu);    /* BPC = cpu->pc, PC = EVB+0x20        */
void m32r_eit_ae(m32r_cpu *cpu);     /* BPC = cpu->pc, PC = EVB+0x30        */
void m32r_eit_trap(m32r_cpu *cpu, int n); /* BPC = (cpu->pc & ~3)+4, PC = EVB+0x40+4n */
void m32r_eit_ei(m32r_cpu *cpu);     /* unconditional: BPC = cpu->pc, PC = EVB+0x80 */
void m32r_rte(m32r_cpu *cpu);        /* what the RTE instruction does       */

#ifdef __cplusplus
}
#endif
#endif /* M32R_CORE_H */
