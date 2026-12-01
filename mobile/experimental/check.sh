#!/bin/sh
# C11 syntax checks and synchronization helper unit tests.
set -eu
cd "$(dirname "$0")"
INC=${VULKAN_HEADERS:-third_party/vulkan/include}
CC=${CC:-cc}
flags="-std=c11 -Wall -Wextra -Werror"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
printf '1/6  mu.h standalone\n'
$CC $flags -I"$INC" -fsyntax-only -x c mu.h
printf '2/6  single-main example\n'
$CC $flags -I"$INC" -fsyntax-only mu_frame_demo.c
printf '3/6  Android header branch (stub native window; not an NDK build)\n'
mkdir -p "$tmp/android"
printf 'typedef struct ANativeWindow ANativeWindow;\n' > "$tmp/android/native_window.h"
$CC $flags -D__ANDROID__ -I"$tmp" -I"$INC" -fsyntax-only mu_frame_demo.c
printf '4/6  value-object sizes on this host\n'
cat > "$tmp/sizes.c" <<'C'
#include "mu.h"
#include <stdio.h>
int main(void) {
    printf("  DrawState %zu  PassDesc %zu  ImageUse %zu  BufferUse %zu\n",
           sizeof(DrawState), sizeof(PassDesc), sizeof(ImageUse), sizeof(BufferUse));
    return 0;
}
C
$CC $flags -I"$INC" -I. -o "$tmp/sizes" "$tmp/sizes.c"
"$tmp/sizes"
printf '5/6  synchronization2 construction tests (mock recorder)\n'
$CC $flags -I"$INC" barrier.c barrier_test.c -o "$tmp/barrier_test"
"$tmp/barrier_test"
printf '6/6  buffer tracker interval and hazard tests (mock recorder)\n'
$CC $flags -I"$INC" barrier.c buffer_tracker.c buffer_tracker_test.c -o "$tmp/tracker_test"
"$tmp/tracker_test"
if [ "${VULKAN_TEST:-0}" = 1 ]; then
    printf 'optional real Vulkan synchronization2 smoke test\n'
    $CC $flags -I"$INC" barrier.c buffer_tracker.c vulkan_barrier_test.c -Wl,-l:libvulkan.so.1 -o "$tmp/vulkan_test"
    "$tmp/vulkan_test"
fi
echo 'Helper checks passed; this script does not exercise the renderer or validation layers.'  
