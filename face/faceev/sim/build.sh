#!/bin/bash
# faceev stub in the gdb simulator; run in WSL after ../build.sh
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
A=../../yunet_asm/obj
$T-gcc -O2 -mmodel=large -ffreestanding -fno-builtin -nostdlib -Wall -c tsim.c -o tsim.o
$T-as -o tfake.o tfake.S
$T-objcopy --rename-section .text=.fev_text ../faceev.o fev_sim.o
LG=$(dirname $($T-gcc -print-libgcc-file-name))
$T-gcc -nostdlib -o tsim.elf $A/crt0_sim.o tsim.o tfake.o fev_sim.o -L$LG -lgcc \
  -Wl,--section-start=.fev_text=0x2011f0a0,--section-start=.fw_spot=0x20280bc0
cmp <($T-objcopy -O binary -j .fev_text tsim.elf /dev/stdout) ../fev.bin && echo "stub bytes in the test = fev.bin"
$HOME/m32r/tc/bin/m32r-elf-run --memory-region 0x20000000,0x800000 tsim.elf
