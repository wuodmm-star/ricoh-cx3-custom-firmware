#!/bin/sh
# Build the boot simulator (cam) and the core test runner (coretest) with the host gcc.
set -e
cd "$(dirname "$0")"
CC=${CC:-gcc}
$CC -O2 -w -o cam cam.c m32r_core.c loadimg.c
$CC -O2 -Wall -Wextra -o coretest coretest.c m32r_core.c loadimg.c
echo "built ./cam and ./coretest"
