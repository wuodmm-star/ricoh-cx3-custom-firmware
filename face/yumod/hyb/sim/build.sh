#!/bin/bash
# hybrid chain in the gdb simulator; run in WSL
set -e; trap "" ERR
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
L=../../../fdload
A=../../../yunet_asm/obj
F="-Os -mmodel=large -ffreestanding -fno-builtin -nostdlib -fno-common -Wall"
$T-gcc $F -DSIM -c $L/loader.c -o loader_sim.o
$T-as -o stubs.o $L/stubs.S
$T-ld -r stubs.o loader_sim.o -o fdl_r.o
$T-objcopy --rename-section .text=.fdl_text --rename-section .bss=.fdl_bss --rename-section .rodata=.fdl_ro \
  --rename-section .rodata.str1.4=.fdl_ro2 fdl_r.o fdl_sim.o
$T-gcc -O2 -mmodel=large -ffreestanding -fno-builtin -nostdlib -Wall -c hsim.c -o hsim.o
$T-as -o hfake.o hfake.S
LG=$(dirname $($T-gcc -print-libgcc-file-name))
$T-gcc -nostdlib -o hsim.elf $A/crt0_sim.o hsim.o hfake.o fdl_sim.o -L$LG -lgcc \
  -Wl,--section-start=.fdl_text=0x2011e918,--section-start=.fdl_bss=0x2011f000,--section-start=.fdl_ro=0x201e7404 \
  -Wl,--section-start=.fdl_ro2=0x201e7600 \
  -Wl,--section-start=.fw_clock=0x200e39b0,--section-start=.fw_open=0x20116734,--section-start=.fw_close=0x201169fc \
  -Wl,--section-start=.fw_read=0x20116b1c,--section-start=.fw_write=0x20116c68,--section-start=.fw_create=0x20117a04 \
  -Wl,--section-start=.fw_wait=0x200e366c,--section-start=.fw_flgclr=0x202c7cbc,--section-start=.fw_req=0x202c7fd4 \
  -Wl,--section-start=.fw_done=0x202c8004,--section-start=.fw_info=0x202c827c,--section-start=.fw_hwst=0x202cae80 \
  -Wl,--section-start=.fw_hwloop=0x202cb274,--section-start=.fw_cb=0x202cb098,--section-start=.fw_stock=0x202cab5c,--section-start=.fw_orient=0x202cada4,--section-start=.fw_delete=0x20116f90
$T-nm -n hsim.elf | grep -E " (merge_stub|hwstart_stub|loop_stub|fd_bg)$"
RUN="$HOME/m32r/tc/bin/m32r-elf-run --memory-region 0x20000000,0x800000 --memory-region 0x22e00000,0x200000"
gcc -O2 -w -I../../../yunet -o pgen pgen.c ../../../yunet/yunet.c ../../../yunet/yunet_frame.c -lm   # host tool: portrait test frames
./pgen > pgen.txt
[ -f ../YUMOD_T76.BIN ] || { bash ../build.sh t76 > /dev/null; bash ../build.sh > /dev/null; }   # test build with the old threshold
for s in guard full p1 p2 wrong ring vguard delcrash; do
  rm -rf run_$s; mkdir run_$s
  cp ../../boot/FACEDET_BOOT_SIM.BIN run_$s/FACEDET.BIN; if [ $s = wrong ]; then cp ../YUMOD_T76.BIN run_$s/YUMOD.BIN; else cp ../YUMOD_HYB.BIN run_$s/YUMOD.BIN; fi
  [ $s = guard ] && touch run_$s/FACEDET.TRY
  [ $s = p1 ] && touch run_$s/PORTRAIT1
  [ $s = p2 ] && touch run_$s/PORTRAIT2
  [ $s = wrong ] && touch run_$s/WRONGDIR
  if [ $s = ring ]; then printf '\x00\x00\x00\x0a' > run_$s/YULOG.BIN; echo OLD-SESSION > run_$s/HYB00.TXT; echo OLD > run_$s/HYB04.TXT; fi
  [ $s = vguard ] && for k in 1 2 3 4 5; do touch run_$s/YUM5T$k.TRY; done
  [ $s = delcrash ] && touch run_$s/YUDEL5.TRY && printf '\x00\x00\x00\x0a' > run_$s/YULOG.BIN && echo OLD-SESSION > run_$s/HYB00.TXT
  (cd run_$s && $RUN ../hsim.elf; echo "rc=$?") || true
done
echo "--- HYB00.TXT"; head -4 run_full/HYB00.TXT; echo "--- FDLOAD0.TXT"; cat run_full/FDLOAD0.TXT; for s in full ring vguard delcrash p1; do echo "--- $s:"; ls run_$s | tr '\n' ' '; echo; done
