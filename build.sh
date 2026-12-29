#!/usr/bin/env bash
# InvSort 12.2.0 构建（26.62 / 26.66 / 26.70；工作区布局：<_WS>/_work/invsort-10.8.1-fresh）
# 用法: bash build.sh [--package]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WS="$(cd "$ROOT/../.." && pwd)"
OUT="$ROOT/build"
DIST="$ROOT/dist"
SO_NAME="libinvsort.so"

source "$WS/.tools/env.sh" >/dev/null

API="${ANDROID_API:-26}"
SYSROOT_INC="$NDK_SYSROOT/usr/include"
SYSROOT_LIB="$NDK_SYSROOT/usr/lib/aarch64-linux-android/$API"
SYSROOT_LIB_TOP="$NDK_SYSROOT/usr/lib/aarch64-linux-android"
LIBCXX_INC="$SYSROOT_INC/c++/v1"
ARCH_INC="$SYSROOT_INC/aarch64-linux-android"
RT_LIB="$NDK_SYSROOT/libclang_rt.builtins-aarch64-android.a"
UNWIND_LIB="$NDK_SYSROOT/libunwind.a"
PRELOADER_STUB="$WS/.tools/preloader/lib/libpreloader-1.5.16.so"
TARGET="aarch64-linux-android${API}"

[[ -x "$CXX" ]] || { echo "error: CXX 不存在（先 source .tools/env.sh）" >&2; exit 1; }

CXXFLAGS=(
    --target="$TARGET" --sysroot="$NDK_SYSROOT"
    -I"$WS/.tools/inc" -std=c++20 -fPIC -Os
    -fvisibility=hidden -fvisibility-inlines-hidden
    -fno-rtti -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-stack-protector
    -fno-exceptions -fmerge-all-constants -ffunction-sections -fdata-sections
    -Wall -Wextra -Wno-unused-parameter
    -isystem"$LIBCXX_INC" -isystem"$ARCH_INC" -isystem"$SYSROOT_INC"
    -I"$WS/.tools/preloader/include"
    -I"$WS/.tools/preloader/third_party/fmt"
    -I"$WS/.tools/preloader/third_party"
    -DFMT_HEADER_ONLY -I"$ROOT/src"
)

LDFLAGS=(
    --target="$TARGET" -shared -nostdlib
    -Wl,-z,max-page-size=16384 -Wl,--hash-style=gnu
    -Wl,--gc-sections -Wl,--icf=all -Wl,--exclude-libs,ALL
    -L"$SYSROOT_LIB" -L"$SYSROOT_LIB_TOP"
    -Wl,--no-as-needed "$PRELOADER_STUB" -Wl,--as-needed "$UNWIND_LIB"
)

mkdir -p "$OUT" "$DIST"
rm -f "$OUT"/*.o
echo "==> 校验事务签名（26.66 / 26.62 / 26.70）"
for v in 26.66 26.62 26.70; do
    [[ -f "$WS/lib/$v/libminecraftpe.so" ]] || continue
    ( cd "$ROOT" && python3 tools/verify_sigs.py "$WS/lib/$v/libminecraftpe.so" )
done

echo "==> 编译"
for src in "$ROOT"/src/*.cpp "$ROOT"/src/model/*.cpp "$ROOT"/src/engine/*.cpp "$ROOT"/src/i18n/*.cpp; do
    obj="$OUT/$(basename "${src%.cpp}").o"
    echo "    $src"
    "$CXX" "${CXXFLAGS[@]}" -c "$src" -o "$obj"
done

echo "==> 链接"
"$CXX" "${LDFLAGS[@]}" \
    "$SYSROOT_LIB/crtbegin_so.o" "$OUT"/*.o \
    -lc++_static -lc++abi -ldl -llog -lm -lc "${RT_LIB}" \
    "$SYSROOT_LIB/crtend_so.o" -o "$OUT/$SO_NAME"

if command -v "$STRIP" >/dev/null 2>&1; then
    cp "$OUT/$SO_NAME" "$OUT/$SO_NAME.unstripped"
    "$STRIP" --strip-all "$OUT/$SO_NAME"
fi

echo "==> 出厂自检"
EXPORTED="$(readelf --dyn-syms -W "$OUT/$SO_NAME" | awk 'NR>3 && $7 != "UND" {print $8}' | sort -u | tr '\n' ' ')"
[[ "$EXPORTED" == "PLGetModRegistration " ]] || { echo "error: 导出面=[$EXPORTED]" >&2; exit 1; }
readelf -dW "$OUT/$SO_NAME" | grep -q 'Shared library: \[libpreloader.so\]' \
    || { echo "error: NEEDED 缺 libpreloader.so" >&2; exit 1; }
UNDEF_OWN="$(readelf --dyn-syms -W "$OUT/$SO_NAME" | awk '$7 == "UND" {print $8}' | grep -cE '^_ZN(2lm|7invsort)' || true)"
[[ "${UNDEF_OWN:-0}" == "0" ]] || { echo "error: $UNDEF_OWN 个未解析自有符号" >&2; exit 1; }

cp "$OUT/$SO_NAME" "$DIST/$SO_NAME"
cp "$ROOT/manifest.json" "$DIST/manifest.json"
SIZE="$(stat -c%s "$DIST/$SO_NAME")"
SHA="$(sha256sum "$DIST/$SO_NAME" | cut -d' ' -f1)"
echo "    exports: PLGetModRegistration | NEEDED: ok | own symbols: resolved"
echo "==> 产物 $DIST/$SO_NAME  ${SIZE} B  sha256 ${SHA}"
printf '%s  %s\n' "$SHA" "$SO_NAME" > "$DIST/$SO_NAME.sha256"

if [ "${1:-}" = "--package" ]; then
    ( cd "$DIST" && pc=python3; $pc - <<'PY'
import json, os, zipfile
m = json.load(open('manifest.json', encoding='utf-8'))
name = f"{m['name']}_{m['version']}"
with zipfile.ZipFile(f'{name}.levipack', 'w', zipfile.ZIP_DEFLATED, 9) as z:
    z.write('manifest.json', 'manifest.json')
    z.write(m['entry'], m['entry'])
    if os.path.exists('icon.png'):
        z.write('icon.png', 'icon.png')
    rules = os.path.join('..', 'config', 'rules.default.json')
    if os.path.exists(rules):
        z.write(rules, 'config/rules.default.json')
print('packed', f'{name}.levipack')
PY
    )
fi
