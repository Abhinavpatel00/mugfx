#!/bin/sh
# Build the descriptor-management benchmark for arm64 and push it to a device.
#
#   sh build.sh [out-dir] [adb-serial]
#
# Needs an Android NDK (ANDROID_NDK_HOME or ~/Android/Sdk/ndk/27.*),
# glslangValidator, and an authorised arm64 device.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${1:-/tmp/desc-mgmt}
APIDIR=${API:-30}

if [ -n "${ANDROID_NDK_HOME:-}" ]; then
    NDK=$ANDROID_NDK_HOME
else
    NDK=$(ls -d "$HOME"/Android/Sdk/ndk/27.* 2>/dev/null | tail -1)
    [ -n "$NDK" ] || NDK=$(ls -d /opt/android-sdk/ndk/27.* 2>/dev/null | tail -1)
    [ -n "$NDK" ] || NDK=$(ls -d "$HOME"/Android/Sdk/ndk/* 2>/dev/null | tail -1)
fi
[ -n "$NDK" ] || { echo "no Android NDK found (set ANDROID_NDK_HOME)" >&2; exit 1; }
CC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android$APIDIR-clang
[ -x "$CC" ] || { echo "no clang at $CC" >&2; exit 1; }

SERIAL=${2:-}
[ -n "$SERIAL" ] || SERIAL=$(adb devices | awk 'NR>1 && $2=="device"{print $1; exit}')
[ -n "$SERIAL" ] || { echo "no authorised adb device (tap Allow USB debugging)" >&2; exit 1; }

mkdir -p "$OUT"
glslangValidator -V --target-env vulkan1.2 "$HERE/ubo.comp"      -o "$OUT/ubo.spv"
glslangValidator -V --target-env vulkan1.2 "$HERE/bindless.comp"    -o "$OUT/bindless.spv"
glslangValidator -V --target-env vulkan1.2 "$HERE/bindless_nu.comp" -o "$OUT/bindless_nu.spv"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror \
    -I "$ROOT/desktop/external/vulkan/include" \
    "$HERE/bench.c" -o "$OUT/bench" -lvulkan -lm -landroid

adb -s "$SERIAL" shell rm -rf /data/local/tmp/desc_mgmt
adb -s "$SERIAL" push "$OUT" /data/local/tmp/desc_mgmt >/dev/null
adb -s "$SERIAL" shell chmod +x /data/local/tmp/desc_mgmt/bench
echo "built $OUT, pushed to /data/local/tmp/desc_mgmt (device $SERIAL)"

# API-level benchmark: links the real vk_mobile backend and measures the bindful path.
glslangValidator -V --target-env vulkan1.1 "$HERE/abi.comp" -o "$OUT/abi.comp.spv"
glslangValidator -V --target-env vulkan1.1 "$HERE/gfx.vert" -o "$OUT/gfx.vert.spv"
glslangValidator -V --target-env vulkan1.1 "$HERE/gfx.frag" -o "$OUT/gfx.frag.spv"
"$CC" -std=c11 -O2 -Wall -Wextra -Werror \
    -I "$ROOT/mobile" -I "$ROOT/desktop/external/vulkan/include" -I "$ROOT/mu_lib" \
    "$ROOT/mobile/vk_mobile.c" "$HERE/api_bench.c" -o "$OUT/api_bench" -lvulkan -lm -landroid
adb -s "$SERIAL" push "$OUT/api_bench" "$OUT/abi.comp.spv" "$OUT/gfx.vert.spv" "$OUT/gfx.frag.spv" /data/local/tmp/desc_mgmt/ >/dev/null
adb -s "$SERIAL" shell chmod +x /data/local/tmp/desc_mgmt/api_bench
echo "built $OUT/api_bench (vk_mobile API bench) and pushed it to /data/local/tmp/desc_mgmt"
