#!/bin/sh
# Opt-in memory accounting: synthetic failures and validated Vulkan integration.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
CC=${CC:-cc}
INC='-I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib'
$CC -std=c11 -O2 -Wall -Wextra -Werror $INC tests/memory_stats_unit.c \
  -Wl,--wrap=vkAllocateMemory -Wl,--wrap=vkFreeMemory -l:libvulkan.so.1 -lm -o "$tmp/unit"
"$tmp/unit"
python3 tests/force_vulkan11.py "$tmp/forced11.c"
for version in native 1.1; do
  if [ "$version" = 1.1 ]; then src="$tmp/forced11.c"; check=-DTEST_REQUIRE_VULKAN_11; else src=vk_mobile.c; check=; fi
  $CC -std=c11 -O2 -Wall -Wextra -Werror $INC $check "$src" tests/memory_stats.c \
    -Wl,--wrap=vkAllocateMemory -Wl,--wrap=vkFreeMemory -Wl,--wrap=vkBindBufferMemory -Wl,--wrap=vkMapMemory \
    -l:libvulkan.so.1 -lm -o "$tmp/test"
  VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT "$tmp/test" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
  cat "$tmp/log"
  if grep -Ei 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
done
