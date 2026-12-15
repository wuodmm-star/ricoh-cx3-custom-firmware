#!/bin/bash
# M32R build: asm kernels + glue -> objects, size report, alignment check
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
CF="-O2 -mmodel=large -ffreestanding -fno-builtin -nostdlib -fno-common -Wall"
mkdir -p obj
for s in yka_pw yka_dw yka_misc; do $T-as -o obj/$s.o $s.S; done
$T-gcc $CF -I. -c yunet_asm.c -o obj/yunet_asm.o
$T-gcc $CF -I. -c yka_cmodel.c -o obj/yka_cmodel.o
$T-gcc $CF -Iref -c ref/yunet.c -o obj/yunet_ref.o
for o in yka_pw yka_dw yka_misc yunet_asm; do $T-objdump -d obj/$o.o > obj/$o.dis; done
python3 ../m32r_check.py obj/yka_pw.dis obj/yka_dw.dis obj/yka_misc.dis obj/yunet_asm.dis
echo "parallel pairs emitted by gas in the kernels: $(cat obj/yka_*.dis | grep -c '||' || true)"
echo "libgcc calls in yunet_asm.o: $(grep -oE 'bl .*<__[a-z0-9_]+>' obj/yunet_asm.dis | sort | uniq -c | tr '\n' ' ')"
$T-size obj/yka_pw.o obj/yka_dw.o obj/yka_misc.o obj/yunet_asm.o obj/yunet_ref.o
# kernel unit tests in the simulator
$T-as -o obj/crt0_sim.o crt0_sim.S
$T-gcc $CF -I. -c ut_main.c -o obj/ut_main.o
LG=$(dirname $($T-gcc -print-libgcc-file-name))
$T-gcc -nostdlib -o obj/ut.elf obj/crt0_sim.o obj/ut_main.o obj/yka_pw.o obj/yka_dw.o obj/yka_misc.o obj/yka_cmodel.o -L$LG -lgcc
# full-detection simulator programs: asm library and the reference C library
$T-as -o obj/blob_sim.o blob_sim.S
$T-gcc $CF -I. -DASM -c sim_det.c -o obj/sim_det_asm.o
$T-gcc $CF -Iref -c sim_det.c -o obj/sim_det_ref.o
$T-gcc -nostdlib -o obj/det_asm.elf obj/crt0_sim.o obj/sim_det_asm.o obj/yunet_asm.o obj/yka_pw.o obj/yka_dw.o obj/yka_misc.o obj/blob_sim.o -L$LG -lgcc
$T-gcc -nostdlib -o obj/det_ref.elf obj/crt0_sim.o obj/sim_det_ref.o obj/yunet_ref.o obj/blob_sim.o -L$LG -lgcc
$T-nm -n obj/det_asm.elf > obj/det_asm.nm; $T-nm -n obj/det_ref.elf > obj/det_ref.nm
# same programs with the fine-tuned blob
$T-as -o obj/blob_sim_ft.o blob_sim_ft.S
$T-gcc -nostdlib -o obj/det_asm_ft.elf obj/crt0_sim.o obj/sim_det_asm.o obj/yunet_asm.o obj/yka_pw.o obj/yka_dw.o obj/yka_misc.o obj/blob_sim_ft.o -L$LG -lgcc
$T-gcc -nostdlib -o obj/det_ref_ft.elf obj/crt0_sim.o obj/sim_det_ref.o obj/yunet_ref.o obj/blob_sim_ft.o -L$LG -lgcc
mkdir -p out; gcc -O2 -o out/trcost trcost.c
