#!/bin/sh
# Linux regression; requires glslangValidator, Vulkan loader, validation layer,
# and a Vulkan 1.1+ implementation (e.g. llvmpipe). Run from any directory.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
glslangValidator -V --target-env vulkan1.1 tests/compute_indirect.comp -o "$tmp/shader.spv"
# This exercises the 1.1 code paths on the available implementation; it is
# not a substitute for testing on a physical Vulkan 1.1 device.
python3 - "$tmp/forced11.c" <<'PY'
import sys
src = open('vk_mobile.c').read()
old = 'uint32_t instance_version = loader_version < VK_API_VERSION_1_3 ? loader_version : VK_API_VERSION_1_3;'
assert src.count(old) == 1
open(sys.argv[1], 'w').write(src.replace(old, 'uint32_t instance_version = VK_API_VERSION_1_1;'))
PY
for src in vk_mobile.c "$tmp/forced11.c"; do
    cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include \
        -I../desktop/external/mu_lib "$src" tests/compute_indirect.c \
        -l:libvulkan.so.1 -lm -o "$tmp/test"
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
    VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
        "$tmp/test" "$tmp/shader.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
    cat "$tmp/log"
    if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
done
