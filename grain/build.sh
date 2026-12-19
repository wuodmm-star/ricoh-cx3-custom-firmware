#!/bin/bash
# grain kernel + hook; run in WSL.  Kernel at the cave FUN_2025bb0c (1300 B), hook + tables at the cave
# FUN_2011be58 (1004 B).  Needs hook_cfg.inc (py -I gen_hook.py <firmware build dir>).
set -e
cd "$(dirname "$0")"
K_ORG=0x2025bb0c
H_ORG=0x2011be58
T=~/m32r/tc/bin/m32r-elf
$T-as -o grain.o grain.S
$T-ld -nostdlib -e grain_run -Ttext=$K_ORG grain.o -o grain.elf
$T-objcopy -O binary -j .text grain.elf grain.bin
$T-objdump -d grain.elf > grain.dis; $T-nm -n grain.elf > grain.nm
K=$(awk '$3=="grain_run"{print $1}' grain.nm)
$T-as -o hook.o hook.S
$T-ld -nostdlib -e gr_hook -Ttext=$H_ORG --defsym grain_run=0x$K hook.o -o hook.elf
$T-objcopy -O binary -j .text -j .rodata hook.elf hook.bin
$T-objdump -d -j .text hook.elf > hook.dis; $T-nm -n hook.elf > hook.nm
python3 ../face/m32r_check.py grain.dis | tail -1
python3 ../face/m32r_check.py hook.dis | tail -1
$T-objdump -h hook.elf | grep -E ' \.(text|rodata) '
echo "kernel $(stat -c %s grain.bin) B (cave 1300) at $K_ORG, hook $(stat -c %s hook.bin) B (cave 1004) at $H_ORG"
