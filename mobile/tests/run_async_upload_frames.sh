#!/bin/sh
# Linux regression using Xvfb for genuine asynchronous frame paths.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
CC=${CC:-cc}
INC='-I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib'
glslangValidator -V --target-env vulkan1.1 tests/compute_indirect.comp -o "$tmp/shader.spv" >/dev/null
spirv-val --target-env vulkan1.1 "$tmp/shader.spv"
python3 tests/force_vulkan11.py "$tmp/forced11.c"
for version in native 1.1; do
  if [ "$version" = 1.1 ]; then src="$tmp/forced11.c"; check=-DTEST_REQUIRE_VULKAN_11; else src=vk_mobile.c; check=; fi
  $CC -std=c11 -O2 -Wall -Wextra -Werror $INC $check "$src" tests/async_upload_frames.c -l:libvulkan.so.1 -lxcb -lm \
    -Wl,--wrap=vkQueueWaitIdle -Wl,--wrap=vkDeviceWaitIdle -o "$tmp/test"
  VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT xvfb-run -a "$tmp/test" "$tmp/shader.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
  cat "$tmp/log"
  if grep -Ei 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
done
