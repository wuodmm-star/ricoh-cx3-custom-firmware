#!/bin/bash
# rec80 stub in the gdb simulator; run in WSL after ../build.sh
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
A=../../../face/yunet_asm/obj
$T-gcc -O2 -mmodel=large -ffreestanding -fno-builtin -nostdlib -Wall -c tsim.c -o tsim.o
$T-as -o tfake.o tfake.S
$T-objcopy --rename-section .text=.rec_text ../rec80.o rec80_sim.o
LG=$(dirname $($T-gcc -print-libgcc-file-name))
$T-gcc -nostdlib -o tsim.elf $A/crt0_sim.o tsim.o tfake.o rec80_sim.o -L$LG -lgcc \
  -Wl,--section-start=.rec_text=0x20295888,--section-start=.fw_fill=0x20300420,--section-start=.fw_show=0x202f3df8
cmp <($T-objcopy -O binary -j .rec_text tsim.elf /dev/stdout) ../rec80.bin && echo "stub bytes in the test = rec80.bin"
$HOME/m32r/tc/bin/m32r-elf-run --memory-region 0x20000000,0x1000000 tsim.elf > plane_sim.bin
cmp plane_sim.bin ../expect_plane.bin && echo "plane = expect_plane.bin (byte for byte)"
