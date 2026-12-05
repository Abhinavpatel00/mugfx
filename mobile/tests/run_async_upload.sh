#!/bin/sh
# Headless Vulkan 1.1+ regression, including injected failure paths.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
CC=${CC:-cc}
INC='-I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib'
glslangValidator -V --target-env vulkan1.1 tests/compute_indirect.comp -o "$tmp/shader.spv" >/dev/null
spirv-val --target-env vulkan1.1 "$tmp/shader.spv"
$CC -std=c11 -O2 -Wall -Wextra -Werror $INC tests/async_upload_unit.c -l:libvulkan.so.1 -lm -o "$tmp/unit"
"$tmp/unit"
python3 tests/force_vulkan11.py "$tmp/forced11.c"
for version in native 1.1; do
  if [ "$version" = 1.1 ]; then src="$tmp/forced11.c"; check=-DTEST_REQUIRE_VULKAN_11; else src=vk_mobile.c; check=; fi
  # Force the noncoherent branch while using a host-coherent allocation. This
  # tests control flow, not real noncoherent hardware/cache behavior.
  python3 - "$src" "$tmp/noncoherent.c" <<'PYTHON'
import sys
src = open(sys.argv[1]).read()
old = 'if (uma_coherent != UINT32_MAX) { *coherent = true; return uma_coherent; }\n    if (host_coherent != UINT32_MAX) { *coherent = true; return host_coherent; }'
assert src.count(old) == 1
open(sys.argv[2], 'w').write(src.replace(old, 'if (uma_coherent != UINT32_MAX) { *coherent = false; return uma_coherent; }\n    if (host_coherent != UINT32_MAX) { *coherent = false; return host_coherent; }'))
PYTHON
  $CC -std=c11 -O2 -Wall -Wextra -Werror $INC $check "$tmp/noncoherent.c" tests/async_upload_noncoherent.c \
    -l:libvulkan.so.1 -lm -Wl,--wrap=vkFlushMappedMemoryRanges -o "$tmp/noncoherent"
  $CC -std=c11 -O2 -Wall -Wextra -Werror $INC $check "$src" tests/async_upload.c -l:libvulkan.so.1 -lm \
    -Wl,--wrap=vkQueueSubmit -Wl,--wrap=vkDeviceWaitIdle -Wl,--wrap=vkQueueWaitIdle \
    -Wl,--wrap=vkCreateFence -Wl,--wrap=vkAllocateMemory -Wl,--wrap=vkMapMemory -Wl,--wrap=vkCreateBuffer \
    -Wl,--wrap=vkBeginCommandBuffer -Wl,--wrap=vkEndCommandBuffer -Wl,--wrap=vkGetFenceStatus -Wl,--wrap=vkWaitForFences \
    -Wl,--wrap=vkFreeCommandBuffers -Wl,--wrap=vkDestroyBuffer -o "$tmp/test"
  VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT "$tmp/test" "$tmp/shader.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
  cat "$tmp/log"
  if grep -Ei 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
  VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT "$tmp/noncoherent" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
  cat "$tmp/log"
  if grep -Ei 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
done
