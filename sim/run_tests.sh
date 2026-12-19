#!/bin/bash
# Build the core + test runner and run every test.  Run inside WSL:
#
#     bash run_tests.sh [quick]
#
# Needs: host gcc, python3, and the M32R toolchain in ~/m32r/tc/bin
# (m32r-elf-as/ld/objcopy/gcc and the GNU simulator m32r-elf-run).
# Temporary files go to ~/fullsim_tmp/work (inside WSL); results/ is written
# next to this script.  Nothing else is touched; the firmware files are only read.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
FW="$(dirname "$HERE")"
WORK="${FULLSIM_WORK:-$HOME/fullsim_tmp/work}"
N1=8000
QUICK=""
if [ "${1:-}" = "quick" ]; then N1=400; QUICK="--quick"; fi
mkdir -p "$HERE/results" "$WORK"
OUT="$HERE/results/summary.txt"
cd "$HERE"

{
echo "m32r_core test run: $(date)"
echo "host compiler: $(which gcc) / $(gcc --version | head -1)"
echo "reference:     $($HOME/m32r/tc/bin/m32r-elf-run --version 2>&1 | head -1)"
echo

sh "$HERE/build.sh" > /dev/null || exit 1
fail=0

echo "== self test (features the GNU simulator does not have) =="
./coretest selftest || fail=1
echo

echo "== update-file loader =="
python3 loadcheck.py "${CX3_FW_DIR:-$FW/stock}/MLAUNCH3" || fail=1
echo

python3 difftest.py corpus1 --n $N1 --work "$WORK" || fail=1
echo
python3 difftest.py fuzz $QUICK --work "$WORK" || fail=1
echo
if [ -n "${CX3_SIM_IMAGE:-}" ] && [ -n "${CX3_SIM_FUNCS:-}" ]; then
    python3 difftest.py corpus2 --work "$WORK" --image "$CX3_SIM_IMAGE" --funcs "$CX3_SIM_FUNCS" || fail=1
else
    echo "== corpus 2 skipped (CX3_SIM_IMAGE / CX3_SIM_FUNCS not set) =="
fi
echo
python3 difftest.py bench --work "$WORK" || fail=1
echo
echo "== harness sanity: planted bugs must be detected =="
python3 mutation_check.py --n 150 || fail=1
echo
echo "== demonstrations of the GNU-simulator deviations (informational) =="
bash "$HERE/gnu_bugs/run.sh" 2>&1
echo
if [ $fail = 0 ]; then echo "ALL TESTS PASSED"; else echo "SOME TESTS FAILED"; fi
} 2>&1 | tee "$OUT"
