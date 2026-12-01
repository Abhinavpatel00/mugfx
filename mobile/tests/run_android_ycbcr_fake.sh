#!/bin/sh
# Tests core multi-planar YCbCr conversion using the Android compile branch and
# push descriptors. This is NOT an AHardwareBuffer, sync_file, or Android test.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
python3 - "$tmp" <<'PY'
import sys
out=sys.argv[1]
src=open('vk_mobile.c').read()
old='uint32_t instance_version = loader_version < VK_API_VERSION_1_3 ? loader_version : VK_API_VERSION_1_3;'
assert src.count(old)==1
open(out+'/forced11.c','w').write(src.replace(old,'uint32_t instance_version = VK_API_VERSION_1_1;'))
test=open('tests/android_ycbcr_fake.c').read()
assert test.count('#include "../vk_mobile.c"')==1
open(out+'/forced-test.c','w').write(test.replace('#include "../vk_mobile.c"','#include "'+out+'/forced11.c"'))
PY
for src in tests/android_ycbcr_fake.c "$tmp/forced-test.c"; do
    cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib "$src" \
        -l:libvulkan.so.1 -lm -o "$tmp/test"
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
        "$tmp/test" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
    cat "$tmp/log"
    if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
done

cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib tests/android_import_negative.c \
    -l:libvulkan.so.1 -lm -o "$tmp/test-negative"
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
    "$tmp/test-negative" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
cat "$tmp/log"
if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
