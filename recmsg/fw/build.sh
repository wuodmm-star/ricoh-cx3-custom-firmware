#!/bin/bash
# rec80 stub (firmware part); run in WSL
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
$T-as -o rec80.o rec80.S
$T-ld -nostdlib -T link.ld rec80.o -o rec80.elf
$T-objcopy -O binary -j .text rec80.elf rec80.bin
$T-objdump -d rec80.elf > rec80.dis; $T-nm -n rec80.elf > rec80.nm
python3 ../../face/m32r_check.py rec80.dis | tail -2
$T-size -A rec80.elf | grep -E '^\.text'
