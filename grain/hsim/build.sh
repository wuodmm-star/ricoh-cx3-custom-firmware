#!/bin/bash
# hook + kernel in the gdb simulator with fake firmware functions; run after ../build.sh
# FWDIR = output folder of the firmware build whose film-row table is tested (holds packs_info.json)
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
A=../../face/yunet_asm/obj
HT=$(awk '$3=="gr_hook"{print $1}' ../hook.nm)
HR=$($T-objdump -h ../hook.elf | awk '$2==".rodata"{print $4}')
$T-gcc -O2 -mmodel=large -ffreestanding -fno-builtin -nostdlib -Wall -c tsim.c -o tsim.o
$T-as -o fakes.o fakes.S
$T-objcopy --rename-section .text=.k_text ../grain.o k.o
$T-objcopy --rename-section .text=.h_text --rename-section .rodata=.h_ro ../hook.o h.o
py() { python3 -c "$1"; }
# real firmware bytes for ROWCODE (24) and C2R (10)
python3 - <<'PY'
import os, json
B = os.environ['FWDIR']   # firmware build whose tables are tested
d = open(B + '/CX3 Update/Firmware rel 1.11/MLAUNCH3', 'rb').read()
j = json.load(open(B + '/packs_info.json'))
RC, N = j['rowcode'], j['n'] + 1
fo = lambda a: a - 0x2004b000 + 0x200
open('tabs.S', 'w').write('    .section .rowcode, "a"\n    .byte ' + ','.join(str(x) for x in d[fo(RC):fo(RC) + N]) +
    '\n    .section .c2r, "a"\n    .byte ' + ','.join(str(x) for x in d[fo(0x203f9944):fo(0x203f9944) + 10]) + '\n')
PY
$T-as -o tabs.o tabs.S
LG=$(dirname $($T-gcc -print-libgcc-file-name))
$T-gcc -nostdlib -o tsim.elf $A/crt0_sim.o tsim.o fakes.o h.o k.o tabs.o -L$LG -lgcc \
  -Wl,--defsym,grain_run=0x2025bb0c \
  -Wl,--section-start=.k_text=0x2025bb0c,--section-start=.h_text=0x$HT,--section-start=.h_ro=0x$HR \
  -Wl,--section-start=.f_resize=0x202174a8,--section-start=.f_width=0x20233738,--section-start=.f_height=0x2023375c \
  -Wl,--section-start=.f_take=0x20228fc0,--section-start=.f_give=0x20228fdc,--section-start=.f_getpri=0x200e31c8 \
  -Wl,--section-start=.f_prifb=0x20218d0c,--section-start=.f_taskid=0x200e39e0,--section-start=.f_setpri=0x200e3158 \
  -Wl,--section-start=.f_ms=0x200e39b0,--section-start=.sysptr=0x20138a44,--section-start=.rowcode=$(python3 -c "import json,os; print(hex(json.load(open(os.environ['FWDIR']+'/packs_info.json'))['rowcode']))"),--section-start=.c2r=0x203f9944
cmp <($T-objcopy -O binary -j .k_text tsim.elf /dev/stdout) ../grain.bin && echo "kernel bytes = grain.bin"
cmp <($T-objcopy -O binary -j .h_text -j .h_ro tsim.elf /dev/stdout) ../hook.bin && echo "hook bytes = hook.bin"
$T-run --memory-region 0x20000000,0x1000000 --memory-region 0x80000000,0x1000000 tsim.elf > out.bin
echo "now: py check.py out.bin"
