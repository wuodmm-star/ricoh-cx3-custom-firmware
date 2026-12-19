#!/bin/bash
# face exposure bias stub (firmware part); run in WSL
set -e
cd "$(dirname "$0")"
T=~/m32r/tc/bin/m32r-elf
$T-as -o faceev.o faceev.S
$T-ld -nostdlib -T link.ld faceev.o -o fev.elf
$T-objcopy -O binary -j .text fev.elf fev.bin
$T-objdump -d fev.elf > fev.dis; $T-nm -n fev.elf > fev.nm
python3 ../m32r_check.py fev.dis | tail -2
$T-size -A fev.elf | grep -E '^\.text'
