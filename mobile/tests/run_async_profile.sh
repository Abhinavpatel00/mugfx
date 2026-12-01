#!/bin/sh
# Linux: requires glslangValidator, Python 3, Xvfb, XCB, Vulkan loader,
# a Vulkan 1.1+ implementation and the Khronos validation layer.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
for shader in async_frame.vert async_frame.frag async_frame.comp; do
    glslangValidator -V --target-env vulkan1.1 "tests/$shader" -o "$tmp/$shader.spv" >/dev/null
done
python3 - "$tmp/forced11.c" <<'PY'
import sys
src = open('vk_mobile.c').read()
old = 'uint32_t instance_version = loader_version < VK_API_VERSION_1_3 ? loader_version : VK_API_VERSION_1_3;'
assert src.count(old) == 1
open(sys.argv[1], 'w').write(src.replace(old, 'uint32_t instance_version = VK_API_VERSION_1_1;'))
PY
for src in vk_mobile.c "$tmp/forced11.c"; do
    cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib \
        "$src" tests/async_profile.c -Wl,--wrap=vkQueueWaitIdle -Wl,--wrap=vkDeviceWaitIdle \
        -Wl,--wrap=vkQueueSubmit -Wl,--wrap=vkGetQueryPoolResults -Wl,--wrap=vkWaitForFences \
        -Wl,--wrap=vkAcquireNextImageKHR -Wl,--wrap=vkQueuePresentKHR -l:libvulkan.so.1 -lxcb -lm -o "$tmp/test"
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
        xvfb-run -a "$tmp/test" "$tmp/async_frame.vert.spv" "$tmp/async_frame.frag.spv" "$tmp/async_frame.comp.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
    cat "$tmp/log"
    if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
done
