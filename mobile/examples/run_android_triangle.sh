#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."

ANDROID_SDK="${ANDROID_HOME:-/opt/android-sdk}"
NDK="${ANDROID_NDK_HOME:-$ANDROID_SDK/ndk/27.0.12077973}"
BUILD_TOOLS="$ANDROID_SDK/build-tools/34.0.0"
PLATFORM_JAR="$ANDROID_SDK/platforms/android-35/android.jar"
CC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android31-clang"
GLUE="$NDK/sources/android/native_app_glue"

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# 1. Compile shaders and embed as C arrays
glslangValidator -V examples/triangle.vert -o "$tmp/vs.spv" >/dev/null
glslangValidator -V examples/triangle.frag -o "$tmp/fs.spv" >/dev/null
python3 - "$tmp/vs.spv" "$tmp/fs.spv" "$tmp/triangle_spv.inc" <<'PY'
import sys
def dump(name, path):
    data = open(path, "rb").read()
    hexs = ", ".join(f"0x{b:02x}" for b in data)
    return f"static const unsigned char {name}[] = {{ {hexs} }};\n"
with open(sys.argv[3], "w") as out:
    out.write(dump("triangle_vert_spv", sys.argv[1]))
    out.write(dump("triangle_frag_spv", sys.argv[2]))
PY

# 2. Build libtriangle_mobile.so (arm64-v8a)
mkdir -p "$tmp/apk/lib/arm64-v8a"
EXTRA_DEFS=""
if [ -f /tmp/vvl-android/libVkLayer_khronos_validation.so ]; then
    cp /tmp/vvl-android/libVkLayer_khronos_validation.so "$tmp/apk/lib/arm64-v8a/"
    EXTRA_DEFS="-DENABLE_VALIDATION=1"
fi
"$CC" -O2 -g -std=c11 -fPIC -c "$GLUE/android_native_app_glue.c" -I"$GLUE" -o "$tmp/glue.o"
"$CC" -O2 -g -std=c11 -Wall -Wextra -Werror -fPIC -shared \
    -DVK_USE_PLATFORM_ANDROID_KHR $EXTRA_DEFS \
    -I. -I"$tmp" -I../desktop/external/vulkan/include -I../desktop/external/mu_lib -I"$GLUE" \
    vk_mobile.c fg_mobile.c examples/android_triangle.c "$tmp/glue.o" \
    -o "$tmp/apk/lib/arm64-v8a/libtriangle_mobile.so" \
    -Wl,-u,ANativeActivity_onCreate -lvulkan -landroid -llog -lm

# 3. Package, align, and sign APK
"$BUILD_TOOLS/aapt2" link \
    --manifest examples/AndroidManifest.xml \
    -I "$PLATFORM_JAR" \
    -o "$tmp/unaligned.apk"

(cd "$tmp/apk" && zip -q -r "$tmp/unaligned.apk" lib)
"$BUILD_TOOLS/zipalign" -f 4 "$tmp/unaligned.apk" "$tmp/aligned.apk"

keytool -genkeypair -v -keystore "$tmp/debug.keystore" -storepass android -keypass android \
    -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1

"$BUILD_TOOLS/apksigner" sign --ks "$tmp/debug.keystore" --ks-pass pass:android \
    --key-pass pass:android --out "$tmp/triangle_mobile.apk" "$tmp/aligned.apk"

# 4. Install and launch on connected device
adb logcat -c
adb uninstall com.mugfx.triangle_mobile >/dev/null 2>&1 || true
adb install "$tmp/triangle_mobile.apk"
adb shell am start -W -n com.mugfx.triangle_mobile/android.app.NativeActivity
sleep 3
adb logcat -d | grep -iE "vk_mobile|VUID-|SYNC-HAZARD|Validation Error|Validation Warning|AndroidRuntime" || true
