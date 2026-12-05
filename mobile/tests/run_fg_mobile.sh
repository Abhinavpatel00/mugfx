#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
CC=${CC:-cc}
INC='-I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib'

glslangValidator -V --target-env vulkan1.1 tests/async_frame.vert -o "$tmp/vs.spv" >/dev/null
glslangValidator -V --target-env vulkan1.1 tests/async_frame.frag -o "$tmp/fs.spv" >/dev/null
glslangValidator -V --target-env vulkan1.1 tests/async_frame_images.comp -o "$tmp/cs.spv" >/dev/null

$CC -std=c11 -O2 -Wall -Wextra -Werror $INC vk_mobile.c fg_mobile.c tests/fg_mobile_test.c -l:libvulkan.so.1 -lm -o "$tmp/fg_test"
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT "$tmp/fg_test" "$tmp/vs.spv" "$tmp/fs.spv" "$tmp/cs.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
cat "$tmp/log"
if grep -Ei 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
