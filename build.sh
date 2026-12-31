#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds NoBitsLeft for Windows (x64, static, MinGW-w64): out/x64/NoBitsLeft.exe
# and, with a native g++, for Linux (static): out/linux-x64/NoBitsLeft, plus the unit tests.
set -e
cd "$(dirname "$0")"
CXX=${CXX:-x86_64-w64-mingw32-g++}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
COMMON="src/main.cpp src/util.cpp src/hw.cpp src/plan.cpp src/erase.cpp src/verify.cpp src/judge.cpp src/surface.cpp src/repair.cpp src/report.cpp src/api.cpp src/demo.cpp src/health.cpp src/drivedb.cpp src/pgp.cpp"
mkdir -p out/x64 out/linux-x64
$WINDRES src/NoBitsLeft.rc -O coff -o out/x64/NoBitsLeft.res
$CXX -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -municode \
  -o out/x64/NoBitsLeft.exe $COMMON src/os_win.cpp \
  out/x64/NoBitsLeft.res -static -s -lpowrprof -lwtsapi32 -lsetupapi -lcfgmgr32
if command -v g++ >/dev/null 2>&1; then
  g++ -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -pthread \
    -o out/linux-x64/NoBitsLeft $COMMON src/os_linux.cpp -static -s
  g++ -std=c++17 -O2 -Wall -Wextra -pthread -Isrc tests/unit/verify_test.cpp src/verify.cpp -o out/verify_test && out/verify_test
  g++ -std=c++17 -O2 -Wall -Wextra -pthread -Isrc tests/unit/judge_test.cpp src/judge.cpp src/verify.cpp src/util.cpp -static -o out/judge_test && out/judge_test
  g++ -std=c++17 -O2 -Wall -Wextra -pthread -Isrc tests/unit/surface_test.cpp src/surface.cpp -o out/surface_test && out/surface_test
  g++ -std=c++17 -O2 -Wall -Wextra -pthread -Isrc tests/unit/repair_test.cpp src/repair.cpp -o out/repair_test && out/repair_test
  g++ -std=c++17 -O2 -Wall -Wextra -pthread -Isrc tests/unit/health_test.cpp src/health.cpp src/drivedb.cpp src/pgp.cpp src/util.cpp -o out/health_test && out/health_test tests/unit
  g++ -std=c++17 -O2 -Wall -Wextra -Isrc tests/unit/ataid_test.cpp -o out/ataid_test && out/ataid_test
  g++ -std=c++17 -O1 -Wall -Wextra -Wno-missing-field-initializers -pthread -DNBL_LOOP_TEST \
    -o out/NoBitsLeft-looptest $COMMON src/os_linux.cpp     # loop devices count as drives
  if command -v python3 >/dev/null 2>&1; then
    g++ -std=c++17 -O1 -Wall -Wextra -Wno-missing-field-initializers -pthread -DNBL_TEST_ROOT \
      -o out/NoBitsLeft-test $COMMON src/os_linux.cpp
    python3 tests/unit/linux_detect_test.py out/NoBitsLeft-test
    python3 tests/unit/lang_test.py
    [ -n "$QUICK" ] || python3 tests/unit/api_test.py out/linux-x64/NoBitsLeft     # seven minutes, QUICK=1 skips it
  fi
fi
