#!/bin/bash
# grain kernel in the gdb simulator; run in WSL after ../build.sh
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
A=../../face/yunet_asm/obj
$T-gcc -O2 -mmodel=large -ffreestanding -fno-builtin -nostdlib -Wall -c tsim.c -o tsim.o
$T-as -o tcall.o tcall.S
$T-objcopy --rename-section .text=.grain_text ../grain.o grain_sim.o
LG=$(dirname $($T-gcc -print-libgcc-file-name))
$T-gcc -nostdlib -o tsim.elf $A/crt0_sim.o tsim.o tcall.o grain_sim.o -L$LG -lgcc -Wl,--section-start=.grain_text=0x2025bb0c
cmp <($T-objcopy -O binary -j .grain_text tsim.elf /dev/stdout) ../grain.bin; echo "kernel bytes in the test = grain.bin"
$T-run --memory-region 0x20000000,0x1000000 tsim.elf > out.bin
echo "now: py check.py out.bin (Windows python)"
