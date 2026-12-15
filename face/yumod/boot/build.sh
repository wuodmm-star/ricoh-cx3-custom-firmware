#!/bin/bash
# stage 1 -> FACEDET_BOOT.BIN (card: FACEDET.BIN); the stage 2 module is face/yumod/hyb
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
F="-Os -mmodel=large -ffreestanding -fno-builtin -nostdlib -fno-common -Wall"
LG="-L$(dirname $($T-gcc -print-libgcc-file-name)) -lgcc"
$T-gcc $F -c boot.c -o boot.o
$T-as -o bhdr.o bhdr.S
$T-ld -nostdlib -T boot.ld bhdr.o boot.o $LG -o boot.elf
$T-objcopy -O binary -j .hdr -j .text boot.elf boot.img
$T-objdump -d boot.elf > boot.dis; $T-nm -n boot.elf > boot.nm
python3 ../../m32r_check.py boot.dis | tail -2
python3 ../../fdload/pack.py boot.img $(( 0x$(grep __bss_end boot.nm | cut -c1-8) - 0x$(grep __bss_start boot.nm | cut -c1-8) )) FACEDET_BOOT.BIN
$T-gcc $F -DSIM -c boot.c -o boot_sim.o
$T-ld -nostdlib -T boot.ld bhdr.o boot_sim.o $LG -o boot_sim.elf
$T-objcopy -O binary -j .hdr -j .text boot_sim.elf boot_sim.img
python3 ../../fdload/pack.py boot_sim.img $(( 0x$(grep __bss_end boot.nm | cut -c1-8) - 0x$(grep __bss_start boot.nm | cut -c1-8) )) FACEDET_BOOT_SIM.BIN
echo "boot end of bss: $(grep __bss_end boot.nm | cut -c1-8) (must be < 22ecbc00)"
