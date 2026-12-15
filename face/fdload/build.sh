#!/bin/bash
# loader (firmware part) + test module; run in WSL from this folder
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
F="-Os -mmodel=large -ffreestanding -fno-builtin -nostdlib -fno-common -Wall"
LG="-L$(dirname $($T-gcc -print-libgcc-file-name)) -lgcc"
$T-gcc $F -c loader.c -o loader.o
$T-as -o stubs.o stubs.S
$T-ld -nostdlib -T link.ld stubs.o loader.o $LG -o fdl.elf
$T-objcopy -O binary -j .text fdl.elf fdl_text.bin
$T-objcopy -O binary -j .ro fdl.elf fdl_ro.bin
$T-objcopy -O binary --set-section-flags .bss=alloc,load,contents -j .bss fdl.elf fdl_bss.bin
$T-objdump -h fdl.elf > fdl.sec; $T-objdump -d fdl.elf > fdl.dis; $T-nm -n fdl.elf > fdl.nm
# test module
$T-gcc $F -c testmod.c -o testmod.o
$T-as -o modhdr.o modhdr.S
$T-ld -nostdlib -T mod.ld modhdr.o testmod.o $LG -o testmod.elf
$T-objcopy -O binary -j .hdr -j .text testmod.elf testmod.img
$T-objdump -d testmod.elf > testmod.dis; $T-nm -n testmod.elf > testmod.nm
python3 pack.py testmod.img $(( 0x$(grep __bss_end testmod.nm | cut -c1-8) - 0x$(grep __bss_start testmod.nm | cut -c1-8) )) FACEDET_TEST.BIN
$T-size -A fdl.elf | grep -E '^\.'
