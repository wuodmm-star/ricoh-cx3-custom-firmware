#!/bin/bash
# Reproduce the GNU-simulator deviations listed in README.md.
#   bash gnu_bugs/run.sh
# Builds in ~/fullsim_tmp/gnu_bugs; prints the GNU sim traces and what m32r_core does.
HERE="$(cd "$(dirname "$0")" && pwd)"
TC=$HOME/m32r/tc/bin
W=$HOME/fullsim_tmp/gnu_bugs
CT="$HERE/../coretest"
mkdir -p "$W"; cd "$W"
cat > test.ld <<'LD'
ENTRY(_start)
SECTIONS {
  . = 0x0;       .vec  : { *(.vec) }
  . = 0x1000;    .text : { *(.text) }
  . = 0x80000;   .vec2 : { *(.vec2) }
  . = 0x100000;  .stop : { *(.stop) }
  . = 0x200000;  .data : { *(.data) }
}
LD
build() {  # name march
  $TC/m32r-elf-as -$2 $3 -o $1.o "$HERE/$1.S" && $TC/m32r-elf-ld -T test.ld -o $1.elf $1.o
}
optrace() { # elf extra-args...: operating-environment trace, cut at the stop marker
  elf=$1; shift
  timeout 10 $TC/m32r-elf-run --environment operating "$@" --trace-insn --trace-register $elf 2>&1 >/dev/null \
    | head -c 1000000 | awk '/--invalid--/{exit} {print} /bra.l 0x00100000/{n++} n>1{exit}' | head -40
}

echo "### 1. setpsw #imm8 (0x71ii): GNU sim replaces the PSW instead of OR-ing"
build setpsw m32r2 -hidden
$TC/m32r-elf-run --trace-insn --trace-register setpsw.elf 2>&1 | grep -E 'mvfc|setpsw'
echo "    m32r_core (default) agrees with this trace? ->"; $TC/m32r-elf-run --trace-insn --trace-register --trace-file t.trace setpsw.elf
$CT cmp setpsw.elf t.trace 2>/dev/null | head -1
echo "    m32r_core --compat ->"; $CT cmp --compat setpsw.elf t.trace | head -1
echo

echo "### 2. sc/snc || x (0x7401/0x7501): GNU sim does not skip when tracing"
build scsnc m32r2 -hidden
$TC/m32r-elf-run scsnc.elf; echo "    GNU sim, no trace:   exit code (= r6) $?"
$TC/m32r-elf-run --trace-insn --trace-file t.trace scsnc.elf; echo "    GNU sim, with trace: exit code (= r6) $?"
$CT run scsnc.elf; echo "    m32r_core:           exit code (= r6) $?"
echo

echo "### 3. div/rem 0x80000000 by -1 (0x9012 0x0000): the GNU sim process crashes"
build divovf m32r2 -hidden
bash -c "$TC/m32r-elf-run divovf.elf" > /dev/null 2>&1; echo "    GNU sim exit status: $? (136 = killed by SIGFPE)"
$CT run divovf.elf; echo "    m32r_core exit status: $? (quotient 0x80000000, remainder 0; flagged M32R_UNSURE_DIV_OVF)"
echo

echo "### 4. rte (0x10d6) restoring SM: GNU sim does not switch R15"
build rte_sm m32r2 -hidden
optrace rte_sm.elf | grep -E 'rte|mvfc|mv '
optrace rte_sm.elf > t.trace
echo "    m32r_core (default) vs this trace ->"; $CT cmp --operating rte_sm.elf t.trace 2>/dev/null | head -1
echo "    m32r_core --compat ->"; $CT cmp --operating --compat rte_sm.elf t.trace | head -1
echo

echo "### 5. trap #n || nop (0x10fn 0xf000), operating environment"
build trap_par m32r
echo "    GNU M32R2 engine:"; optrace trap_par.elf --architecture m32r2 | sed 's/^/      /'
echo "    GNU base M32R engine:"; optrace trap_par.elf --architecture m32r | sed 's/^/      /' | head -8
optrace trap_par.elf --architecture m32r | awk 'NR>1 && $0==prev {exit} {print; prev=$0}' > t.trace
echo "    m32r_core vs the base engine ->"; $CT cmp --operating trap_par.elf t.trace | head -1
echo

echo "### 6. address exception with EVB = 0x80000: GNU sim uses absolute 0x30"
build ae_evb m32r2 -hidden
optrace ae_evb.elf | sed 's/^/      /'
optrace ae_evb.elf > t.trace
echo "    m32r_core (default: vector = EVB + 0x30) vs this trace ->"; $CT cmp --operating ae_evb.elf t.trace 2>/dev/null | head -1
echo "    m32r_core --compat ->"; $CT cmp --operating --compat ae_evb.elf t.trace | head -1
echo

echo "### 7. trap in a right-hand slot: BPC"
build trap_bpc m32r2 -hidden
optrace trap_bpc.elf | grep -E 'trap|mvfc|rte|mv ' | sed 's/^/      /'
optrace trap_bpc.elf > t.trace
echo "    m32r_core (default: BPC = next word) vs this trace ->"; $CT cmp --operating trap_bpc.elf t.trace 2>/dev/null | head -1
echo "    m32r_core --compat ->"; $CT cmp --operating --compat trap_bpc.elf t.trace | head -1
