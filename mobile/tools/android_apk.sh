#!/usr/bin/env bash
set -euo pipefail

# Reusable NDK + Vulkan NativeActivity APK builder & launcher for mugfx mobile/.
# All intermediate .o / .a / keystore / staging files go into mobile/build/android/.

MOBILE_DIR="$(cd "$(dirname "$0")/.." && pwd)"
ROOT_DIR="$(cd "$MOBILE_DIR/.." && pwd)"

ANDROID_SDK="${ANDROID_HOME:-/opt/android-sdk}"
NDK="${ANDROID_NDK_HOME:-$ANDROID_SDK/ndk/27.0.12077973}"
BUILD_TOOLS="${ANDROID_BUILD_TOOLS:-$ANDROID_SDK/build-tools/34.0.0}"
PLATFORM_JAR="${ANDROID_PLATFORM_JAR:-$ANDROID_SDK/platforms/android-35/android.jar}"
API_LEVEL="${ANDROID_API:-31}"
CC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android${API_LEVEL}-clang"
AR="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-ar"
GLUE="$NDK/sources/android/native_app_glue"

NAME=""
PACKAGE=""
LABEL=""
MIN_SDK=29
TARGET_SDK=34
MANIFEST=""
OUT_APK=""
VVL_SO="${VVL_ANDROID_SO:-/tmp/vvl-android/libVkLayer_khronos_validation.so}"
USE_VALIDATION=0
USE_REFLECT=0
USE_CACHE_FILE=0
USE_DIAG=0
DO_RUN=0
JAVAC="${JAVAC:-javac}"
JAR="${JAR:-jar}"
RUN_SECS=3
EXTRA_CFLAGS=""
SRCS=()
INCS=()
DEFS=()
SHADERS=()
ASSETS=()

usage() {
    cat <<EOF
Usage: $(basename "$0") --name <app_name> --src <app.c> [options]

Options:
  --name <id>            Shared library & default APK name (required)
  --package <pkg>        Android package name (default: com.mugfx.<name>)
  --label <text>         Launcher app label (default: <name>)
  --min-sdk <N>          minSdkVersion (default: 29)
  --target-sdk <N>       targetSdkVersion (default: 34)
  --manifest <path>      Custom AndroidManifest.xml (auto-generated if omitted)
  --src <file.c>         Application C source (repeatable)
  --inc <dir>            Extra -I include directory (repeatable)
  --def <K[=V]>          Extra -D preprocessor define (repeatable)
  --shaders <path>       GLSL file or dir -> compiled to assets/shaders/*.spv (repeatable)
  --assets <dir>         Extra asset directory -> copied into APK assets/ (repeatable)
  --validation           Bundle Khronos validation layer if available & -DENABLE_VALIDATION=1
  --vvl <path.so>        Explicit libVkLayer_khronos_validation.so path (implies --validation)
  --reflect              Build backend with VK_MOBILE_WITH_SPIRV_REFLECT
  --pipeline-cache-file  Compile optional/pipeline_cache_file.c into app
  --diagnostics          Diagnostic APK: startup log, share/save failure window,
                         debuggable manifest, classes.dex; default <name>-diag.apk
  --cflags <flags>       Extra clang flags
  --out <path.apk>       Output APK path (default: mobile/build/android/<name>[-diag].apk)
  --run                  Install via adb, start NativeActivity, and print logcat
  --secs <N>             Seconds to wait before logcat dump with --run (default: 3)
  -h, --help             Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --name) NAME="$2"; shift 2 ;;
        --package) PACKAGE="$2"; shift 2 ;;
        --label) LABEL="$2"; shift 2 ;;
        --min-sdk) MIN_SDK="$2"; shift 2 ;;
        --target-sdk) TARGET_SDK="$2"; shift 2 ;;
        --manifest) MANIFEST="$2"; shift 2 ;;
        --src) SRCS+=("$2"); shift 2 ;;
        --inc) INCS+=("$2"); shift 2 ;;
        --def) DEFS+=("$2"); shift 2 ;;
        --shaders) SHADERS+=("$2"); shift 2 ;;
        --assets) ASSETS+=("$2"); shift 2 ;;
        --validation) USE_VALIDATION=1; shift ;;
        --vvl) VVL_SO="$2"; USE_VALIDATION=1; shift 2 ;;
        --reflect) USE_REFLECT=1; shift ;;
        --pipeline-cache-file) USE_CACHE_FILE=1; shift ;;
        --diagnostics) USE_DIAG=1; shift ;;
        --cflags) EXTRA_CFLAGS="$2"; shift 2 ;;
        --out) OUT_APK="$2"; shift 2 ;;
        --run) DO_RUN=1; shift ;;
        --secs) RUN_SECS="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage; exit 1 ;;
    esac
done

if [[ -z "$NAME" || ${#SRCS[@]} -eq 0 ]]; then
    echo "Error: --name and at least one --src are required." >&2
    usage
    exit 1
fi

if [[ -z "$PACKAGE" ]]; then
    clean_id="${NAME//[^a-zA-Z0-9_]/_}"
    PACKAGE="com.mugfx.${clean_id}"
fi
[[ -n "$LABEL" ]] || LABEL="$NAME"
if [[ $USE_DIAG -eq 1 ]]; then
    LABEL="$LABEL Diag"
fi

ANDROID_BUILD="$MOBILE_DIR/build/android"
OBJ_ABI="$ANDROID_BUILD/arm64-v8a"
APP_WORK="$ANDROID_BUILD/apps/$NAME"
APK_ROOT="$APP_WORK/apk"
KEYSTORE="$ANDROID_BUILD/debug.keystore"
if [[ -z "$OUT_APK" ]]; then
    if [[ $USE_DIAG -eq 1 ]]; then
        OUT_APK="$ANDROID_BUILD/${NAME}-diag.apk"
    else
        OUT_APK="$ANDROID_BUILD/${NAME}.apk"
    fi
fi

mkdir -p "$OBJ_ABI" "$APP_WORK" "$APK_ROOT/lib/arm64-v8a" "$(dirname "$OUT_APK")"
rm -rf "$APK_ROOT/assets" "$APK_ROOT/lib/arm64-v8a"/*.so

BASE_CFLAGS=(-O2 -g -std=c11 -fPIC -DVK_USE_PLATFORM_ANDROID_KHR
    -I"$MOBILE_DIR" -I"$MOBILE_DIR/optional"
    -I"$ROOT_DIR/desktop/external/vulkan/include" -I"$ROOT_DIR/mu_lib" -I"$GLUE")
WARN_CFLAGS=(-Wall -Wextra -Werror)

compile_if_stale() {
    local src="$1" obj="$2"; shift 2
    if [[ ! -f "$obj" || "$src" -nt "$obj" ]]; then
        "$CC" "${BASE_CFLAGS[@]}" "$@" -c "$src" -o "$obj"
    fi
}

# 1. Cache reusable Android arm64-v8a runtime objects in build/android/arm64-v8a/
compile_if_stale "$GLUE/android_native_app_glue.c" "$OBJ_ABI/android_native_app_glue.o"
compile_if_stale "$MOBILE_DIR/fg_mobile.c" "$OBJ_ABI/fg_mobile.o" "${WARN_CFLAGS[@]}"
compile_if_stale "$MOBILE_DIR/optional/fallback_screen.c" "$OBJ_ABI/fallback_screen.o" "${WARN_CFLAGS[@]}"

if [[ $USE_DIAG -eq 1 ]]; then
    compile_if_stale "$MOBILE_DIR/optional/android_app.c" "$OBJ_ABI/android_app_diag.o" \
        "${WARN_CFLAGS[@]}" -DMUGFX_DIAGNOSTICS
    compile_if_stale "$MOBILE_DIR/optional/diagnostics.c" "$OBJ_ABI/mugfx_diagnostics.o" \
        "${WARN_CFLAGS[@]}"
    CORE_OBJS=("$OBJ_ABI/android_native_app_glue.o" "$OBJ_ABI/fg_mobile.o"
               "$OBJ_ABI/android_app_diag.o" "$OBJ_ABI/mugfx_diagnostics.o"
               "$OBJ_ABI/fallback_screen.o")
else
    compile_if_stale "$MOBILE_DIR/optional/android_app.c" "$OBJ_ABI/android_app.o" "${WARN_CFLAGS[@]}"
    CORE_OBJS=("$OBJ_ABI/android_native_app_glue.o" "$OBJ_ABI/fg_mobile.o"
               "$OBJ_ABI/android_app.o" "$OBJ_ABI/fallback_screen.o")
fi
if [[ $USE_REFLECT -eq 1 ]]; then
    compile_if_stale "$MOBILE_DIR/vk_mobile.c" "$OBJ_ABI/vk_mobile_reflect.o" \
        "${WARN_CFLAGS[@]}" -DVK_MOBILE_WITH_SPIRV_REFLECT
    compile_if_stale "$MOBILE_DIR/external/spirv-reflect/spirv_reflect.c" "$OBJ_ABI/spirv_reflect.o"
    CORE_OBJS+=("$OBJ_ABI/vk_mobile_reflect.o" "$OBJ_ABI/spirv_reflect.o")
    APP_LIB="$OBJ_ABI/libvk_mobile_android_reflect.a"
else
    compile_if_stale "$MOBILE_DIR/vk_mobile.c" "$OBJ_ABI/vk_mobile.o" "${WARN_CFLAGS[@]}"
    CORE_OBJS+=("$OBJ_ABI/vk_mobile.o")
    APP_LIB="$OBJ_ABI/libvk_mobile_android.a"
fi
if [[ $USE_CACHE_FILE -eq 1 ]]; then
    compile_if_stale "$MOBILE_DIR/optional/pipeline_cache_file.c" "$OBJ_ABI/pipeline_cache_file.o" "${WARN_CFLAGS[@]}"
    CORE_OBJS+=("$OBJ_ABI/pipeline_cache_file.o")
fi
"$AR" rcs "$APP_LIB" "${CORE_OBJS[@]}"

# 2. Optional shader & asset packing into APK assets/
ASSET_ARG=()
if [[ ${#SHADERS[@]} -gt 0 ]]; then
    mkdir -p "$APK_ROOT/assets/shaders"
    for item in "${SHADERS[@]}"; do
        if [[ -d "$item" ]]; then
            for spv_src in "$item"/*.vert "$item"/*.frag "$item"/*.comp; do
                [[ -e "$spv_src" ]] || continue
                glslangValidator -V --target-env vulkan1.1 "$spv_src" \
                    -o "$APK_ROOT/assets/shaders/$(basename "$spv_src").spv" >/dev/null
            done
        elif [[ -f "$item" ]]; then
            glslangValidator -V --target-env vulkan1.1 "$item" \
                -o "$APK_ROOT/assets/shaders/$(basename "$item").spv" >/dev/null
        else
            echo "Error: shader path not found: $item" >&2; exit 1
        fi
    done
    ASSET_ARG=(-A "$APK_ROOT/assets")
fi
if [[ ${#ASSETS[@]} -gt 0 ]]; then
    mkdir -p "$APK_ROOT/assets"
    for dir in "${ASSETS[@]}"; do
        cp -a "$dir"/. "$APK_ROOT/assets/"
    done
    ASSET_ARG=(-A "$APK_ROOT/assets")
fi

# 3. Compile application C sources into build/android/apps/<name>/ and link .so
APP_OBJS=()
APP_FLAGS=("${BASE_CFLAGS[@]}" "${WARN_CFLAGS[@]}")
if [[ $USE_DIAG -eq 1 ]]; then
    APP_FLAGS+=(-DMUGFX_DIAGNOSTICS)
fi
for d in "${INCS[@]}"; do APP_FLAGS+=(-I"$d"); done
for m in "${DEFS[@]}"; do APP_FLAGS+=(-D"$m"); done
if [[ $USE_VALIDATION -eq 1 ]]; then
    APP_FLAGS+=(-DENABLE_VALIDATION=1)
    if [[ -f "$VVL_SO" ]]; then
        cp "$VVL_SO" "$APK_ROOT/lib/arm64-v8a/"
    else
        echo "Note: validation requested cleanly in C, layer .so not found at $VVL_SO" >&2
    fi
fi
if [[ -n "$EXTRA_CFLAGS" ]]; then
    # shellcheck disable=SC2206
    APP_FLAGS+=($EXTRA_CFLAGS)
fi

for s in "${SRCS[@]}"; do
    base="$(basename "$s" .c)"
    obj="$APP_WORK/${base}.o"
    "$CC" "${APP_FLAGS[@]}" -c "$s" -o "$obj"
    APP_OBJS+=("$obj")
done

"$CC" -shared "${APP_OBJS[@]}" "$APP_LIB" \
    -o "$APK_ROOT/lib/arm64-v8a/lib${NAME}.so" \
    -Wl,-u,ANativeActivity_onCreate -lvulkan -landroid -llog -lm

# 4. Generate manifest if not supplied, package, zipalign & sign APK
if [[ -z "$MANIFEST" ]]; then
    MANIFEST="$APP_WORK/AndroidManifest.xml"
    cat > "$MANIFEST" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="$PACKAGE"
    android:versionCode="1"
    android:versionName="1.0">
    <uses-sdk android:minSdkVersion="$MIN_SDK" android:targetSdkVersion="$TARGET_SDK" />
    <uses-feature android:name="android.hardware.vulkan.version" android:version="0x401000" android:required="true" />
    <application android:label="$LABEL" android:hasCode="false">
        <activity android:name="android.app.NativeActivity"
            android:exported="true"
            android:configChanges="orientation|keyboardHidden|screenSize">
            <meta-data android:name="android.app.lib_name" android:value="$NAME" />
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
EOF
else
    # Keep PACKAGE consistent with custom manifest if a manifest was provided
    pkg_in_manifest=$(sed -n 's/.*package="\([^"]*\)".*/\1/p' "$MANIFEST" | head -n1)
    [[ -n "$pkg_in_manifest" ]] && PACKAGE="$pkg_in_manifest"
fi

if [[ $USE_DIAG -eq 1 ]]; then
    DIAG_MANIFEST="$APP_WORK/AndroidManifest.diag.xml"
    cp "$MANIFEST" "$DIAG_MANIFEST"
    sed -i 's/android:hasCode="false"/android:hasCode="true"/' "$DIAG_MANIFEST"
    if ! grep -q 'android:hasCode=' "$DIAG_MANIFEST"; then
        sed -i 's/<application/<application android:hasCode="true" /' "$DIAG_MANIFEST"
    fi
    if grep -q 'android:debuggable=' "$DIAG_MANIFEST"; then
        sed -i 's/android:debuggable="[^"]*"/android:debuggable="true"/' "$DIAG_MANIFEST"
    else
        sed -i 's/<application/<application android:debuggable="true" /' "$DIAG_MANIFEST"
    fi
    MANIFEST="$DIAG_MANIFEST"

    echo "== Diagnostics Java helper"
    rm -rf "$APP_WORK/java-classes" "$APP_WORK/dex" "$APP_WORK/diagnostics.jar"
    mkdir -p "$APP_WORK/java-classes" "$APP_WORK/dex"
    "$JAVAC" -source 8 -target 8 -Xlint:-options -classpath "$PLATFORM_JAR" \
        -d "$APP_WORK/java-classes" \
        "$MOBILE_DIR/optional/diagnostics_java/com/mugfx/diagnostics/Diagnostics.java"
    "$JAR" cf "$APP_WORK/diagnostics.jar" -C "$APP_WORK/java-classes" .
    "$BUILD_TOOLS/d8" --release --min-api "$MIN_SDK" --lib "$PLATFORM_JAR" \
        --output "$APP_WORK/dex" "$APP_WORK/diagnostics.jar"
fi

"$BUILD_TOOLS/aapt2" link \
    --manifest "$MANIFEST" \
    "${ASSET_ARG[@]}" \
    -I "$PLATFORM_JAR" \
    -o "$APP_WORK/unaligned.apk"

(cd "$APK_ROOT" && zip -q -r "$APP_WORK/unaligned.apk" lib)
if [[ $USE_DIAG -eq 1 ]]; then
    (cd "$APP_WORK/dex" && zip -q -0 "$APP_WORK/unaligned.apk" classes.dex)
fi
"$BUILD_TOOLS/zipalign" -f 4 "$APP_WORK/unaligned.apk" "$APP_WORK/aligned.apk"

if [[ ! -f "$KEYSTORE" ]]; then
    keytool -genkeypair -v -keystore "$KEYSTORE" -storepass android -keypass android \
        -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi

"$BUILD_TOOLS/apksigner" sign --ks "$KEYSTORE" --ks-pass pass:android \
    --key-pass pass:android --out "$OUT_APK" "$APP_WORK/aligned.apk"

echo "Built APK: $OUT_APK ($PACKAGE)"

if [[ $DO_RUN -eq 1 ]]; then
    adb shell "input keyevent KEYCODE_WAKEUP; wm dismiss-keyguard" >/dev/null 2>&1 || true
    adb logcat -c
    adb uninstall "$PACKAGE" >/dev/null 2>&1 || true
    adb install "$OUT_APK"
    adb shell am start -W -n "${PACKAGE}/android.app.NativeActivity"
    sleep "$RUN_SECS"
    adb logcat -d | grep -iE "(vk_mobile|mugfx_android|mugfx_diag|${NAME})[a-zA-Z0-9_]*:|VUID-|SYNC-HAZARD|Validation Error|Validation Warning|AndroidRuntime" || true
fi
