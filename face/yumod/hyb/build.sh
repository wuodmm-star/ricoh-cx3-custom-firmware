#!/bin/bash
# hybrid module (stage 2, header v2, linked at FD_ADDR + 0x2000) -> YUMOD_HYB.BIN (card: YUMOD.BIN)
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
EXTRA=""; OUTBIN=YUMOD_HYB.BIN
[ "$1" = t76 ] && EXTRA="-DTHR=24904" && OUTBIN=YUMOD_T76.BIN   # test build: old threshold, for the rotation logic test
F="$EXTRA -O2 -mmodel=large -ffreestanding -fno-builtin -nostdlib -fno-common -Wall -I. -I../../yunet_asm -I../../yunet"
LG="-L$(dirname $($T-gcc -print-libgcc-file-name)) -lgcc"
A=../../yunet_asm/obj
$T-gcc $F -c hyb.c -o hyb.o
$T-gcc $F -c ../../yunet/yunet_frame.c -o yunet_frame.o
$T-gcc $F -c mem.c -o mem.o
$T-as -o hdr2.o hdr2.S
$T-as -o hfw.o hfw.S
sed 's/ENTRY(mod_init)/ENTRY(mod_init)/; s/modhdr.o(.hdr)/hdr2.o(.hdr)/' ../mod2.ld > mod2h.ld
$T-ld -nostdlib -T mod2h.ld hdr2.o hfw.o hyb.o yunet_frame.o mem.o $A/yunet_asm.o $A/yka_pw.o $A/yka_dw.o $A/yka_misc.o $LG -o hyb.elf
$T-objcopy -O binary -j .hdr -j .text hyb.elf hyb.img
$T-objdump -d hyb.elf > hyb.dis; $T-nm -n hyb.elf > hyb.nm
python3 ../../fdload/pack.py hyb.img $(( 0x$(grep __bss_end hyb.nm | cut -c1-8) - 0x$(grep __bss_start hyb.nm | cut -c1-8) )) $OUTBIN
echo "end of bss: $(grep __bss_end hyb.nm | cut -c1-8) (limit 22facc00)"
grep -E " (fw3|fw5|mod_init|mod_pass|mod_bg|mod_merge|blob_start)$" hyb.nm
