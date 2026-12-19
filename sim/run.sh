#!/bin/bash
# usage: run.sh <MLAUNCH3 to boot> <Minsn> [extra cam options]
# CX3_FW_DIR = folder with the stock 1.11 MLAUNCH3 (default: ../stock).  The default adjust-data block
# (16 KB at file offset 0xf2004 of the stock file) is copied from it once and preloaded into RAM.
set -e
F="$(realpath "$1")"; N="$2"; shift 2
cd "$(dirname "$0")"
if [ ! -f adj_default.bin ]; then
    dd if="${CX3_FW_DIR:-../stock}/MLAUNCH3" of=adj_default.bin bs=4 skip=$((0xf2004 / 4)) count=4096 status=none
fi
./cam "$F" -n "$N" -rules rules.txt -asio asio.txt -fillat 200e7c90 20022000 adj_default.bin "$@"
