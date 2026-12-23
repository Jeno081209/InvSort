#!/usr/bin/env bash
# host 侧规划器测试：编译成 Android .so，用 python ctypes 调 run_planner_tests()。
# 这样不需要可执行文件的 crt（本工作区 NDK sysroot 是给共享库裁剪过的）。
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WS="$(cd "$ROOT/../.." && pwd)"
source "$WS/.tools/env.sh" >/dev/null
API="${ANDROID_API:-26}"
SL="$NDK_SYSROOT/usr/lib/aarch64-linux-android/$API"
SLT="$NDK_SYSROOT/usr/lib/aarch64-linux-android"
OUT="$ROOT/tests/.build/libinvsort_tests.so"
mkdir -p "$(dirname "$OUT")"
"$CXX" --target=aarch64-linux-android$API --sysroot="$NDK_SYSROOT" \
  -std=c++20 -O2 -fPIC -shared -Wall -Wextra -fvisibility=hidden -Wl,--exclude-libs,ALL \
  -I"$ROOT/src" -I"$ROOT/src/model" \
  -DINVSORT_RULES="\"$ROOT/config/rules.default.json\"" \
  -isystem "$NDK_SYSROOT/usr/include/c++/v1" \
  -isystem "$NDK_SYSROOT/usr/include/aarch64-linux-android" \
  --target=aarch64-linux-android$API \
  "$ROOT/tests/planner_test.cpp" "$ROOT/src/model/Rules.cpp" "$ROOT/src/model/Planner.cpp" \
  -nostdlib -Wl,--hash-style=gnu \
  "$SL/crtbegin_so.o" \
  -L"$SL" -L"$SLT" -lc++_static -lc++abi -lc -lm -ldl \
  "$NDK_SYSROOT/libclang_rt.builtins-aarch64-android.a" \
  "$SL/crtend_so.o" -o "$OUT"
python3 - "$OUT" <<'PY'
import ctypes, sys
lib = ctypes.CDLL(sys.argv[1])
lib.run_planner_tests.restype = ctypes.c_int
rc = lib.run_planner_tests()
sys.exit(0 if rc == 0 else 1)
PY
