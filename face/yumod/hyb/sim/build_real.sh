#!/bin/bash
# same harness, but the loader = the exact bytes of the firmware build (fdl_text/ro.bin), MCCR as plain memory
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
L=../../../fdload
A=../../../yunet_asm/obj
$T-ld -r $L/stubs.o $L/loader.o -o fdlr_r.o
$T-objcopy --rename-section .text=.fdl_text --rename-section .bss=.fdl_bss --rename-section .rodata.str1.4=.fdl_ro fdlr_r.o fdlr.o
LG=$(dirname $($T-gcc -print-libgcc-file-name))
$T-gcc -nostdlib -o hsim_real.elf $A/crt0_sim.o hsim.o hfake.o fdlr.o -L$LG -lgcc \
  -Wl,--section-start=.fdl_text=0x2011e918,--section-start=.fdl_bss=0x2011ef28,--section-start=.fdl_ro=0x201e7404 \
  -Wl,--section-start=.fw_clock=0x200e39b0,--section-start=.fw_open=0x20116734,--section-start=.fw_close=0x201169fc \
  -Wl,--section-start=.fw_read=0x20116b1c,--section-start=.fw_write=0x20116c68,--section-start=.fw_create=0x20117a04 \
  -Wl,--section-start=.fw_wait=0x200e366c,--section-start=.fw_flgclr=0x202c7cbc,--section-start=.fw_req=0x202c7fd4 \
  -Wl,--section-start=.fw_done=0x202c8004,--section-start=.fw_info=0x202c827c,--section-start=.fw_hwst=0x202cae80 \
  -Wl,--section-start=.fw_hwloop=0x202cb274,--section-start=.fw_cb=0x202cb098,--section-start=.fw_stock=0x202cab5c,--section-start=.fw_orient=0x202cada4,--section-start=.fw_delete=0x20116f90
$T-objcopy -O binary -j .fdl_text hsim_real.elf t.bin; $T-objcopy -O binary -j .fdl_ro hsim_real.elf r.bin
cmp t.bin $L/fdl_text.bin && cmp r.bin $L/fdl_ro.bin && echo "loader bytes identical to the firmware build"
RUN="$HOME/m32r/tc/bin/m32r-elf-run --memory-region 0x20000000,0x800000 --memory-region 0x22e00000,0x200000 --memory-region 0xfffff000,0x1000"
for s in guard full; do
  rm -rf runr_$s; mkdir runr_$s
  cp ../../boot/FACEDET_BOOT.BIN runr_$s/FACEDET.BIN; cp ../YUMOD_HYB.BIN runr_$s/YUMOD.BIN
  [ $s = guard ] && touch runr_$s/FACEDET.TRY
  (cd runr_$s && $RUN ../hsim_real.elf; echo "rc=$?")
done
