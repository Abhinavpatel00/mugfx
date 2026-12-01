#!/bin/sh
# Build the headless bindless benchmark for arm64 and push it to the device.
#
#   sh build.sh [out-dir]
#
# Needs the Android NDK (ANDROID_NDK_HOME or /opt/android-sdk/ndk/27.*),
# glslangValidator, and adb with a connected arm64 device.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
OUT=${1:-/tmp/bindless-bench}
SERIAL=${ANDROID_SERIAL:-ZPQGEIDI8XTWYH7L}
API=${API:-30}

if [ -n "${ANDROID_NDK_HOME:-}" ]; then
    NDK=$ANDROID_NDK_HOME
else
    NDK=$(ls -d /opt/android-sdk/ndk/27.* 2>/dev/null | tail -1)
    [ -n "$NDK" ] || NDK=$(ls -d /opt/android-sdk/ndk/* 2>/dev/null | tail -1)
fi
[ -n "$NDK" ] || { echo "no Android NDK found (set ANDROID_NDK_HOME)" >&2; exit 1; }
CC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android$API-clang
[ -x "$CC" ] || { echo "no clang at $CC" >&2; exit 1; }

mkdir -p "$OUT"
glslangValidator -V --target-env vulkan1.2 "$HERE/fixed.comp"    -o "$OUT/fixed.spv"
glslangValidator -V --target-env vulkan1.2 "$HERE/uni.comp"      -o "$OUT/uni.spv"
glslangValidator -V --target-env vulkan1.2 "$HERE/nu_const.comp" -o "$OUT/nu_const.spv"
glslangValidator -V --target-env vulkan1.2 "$HERE/nu.comp"       -o "$OUT/nu.spv"

"$CC" -std=c11 -O2 -Wall -Wextra -Werror \
    -I "$ROOT/mobile" \
    -I "$ROOT/desktop/external/vulkan/include" \
    -I "$ROOT/desktop/external/mu_lib" \
    "$HERE/bench.c" "$ROOT/mobile/vk_mobile.c" \
    -o "$OUT/bench" -lvulkan -lm -landroid

adb -s "$SERIAL" shell rm -rf /data/local/tmp/bindless
adb -s "$SERIAL" push "$OUT" /data/local/tmp/bindless >/dev/null
adb -s "$SERIAL" shell chmod +x /data/local/tmp/bindless/bench
echo "built $OUT and pushed to /data/local/tmp/bindless"
echo "run: adb -s $SERIAL shell /data/local/tmp/bindless/bench /data/local/tmp/bindless"
