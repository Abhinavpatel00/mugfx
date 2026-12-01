#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
CC=${CC:-cc}
INC='-I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib'
$CC -std=c11 -O2 -Wall -Wextra -Werror $INC tests/pipeline_cache_file_unit.c \
  -Wl,--wrap=read -Wl,--wrap=write -Wl,--wrap=fsync -Wl,--wrap=rename -o "$tmp/unit"
"$tmp/unit"
glslangValidator -V --target-env vulkan1.1 tests/compute_indirect.comp -o "$tmp/shader.spv" >/dev/null
spirv-val --target-env vulkan1.1 "$tmp/shader.spv"
python3 tests/force_vulkan11.py "$tmp/forced11.c"
for version in native 1.1; do
  if [ "$version" = 1.1 ]; then src="$tmp/forced11.c"; check=-DTEST_REQUIRE_VULKAN_11; else src=vk_mobile.c; check=; fi
  for mode in default reflection; do
    if [ "$mode" = reflection ]; then reflect='-DVK_MOBILE_WITH_SPIRV_REFLECT external/spirv-reflect/spirv_reflect.c'; else reflect=; fi
    $CC -std=c11 -O2 -Wall -Wextra -Werror $INC $check $reflect "$src" optional/pipeline_cache_file.c tests/pipeline_cache_file_integration.c \
      -Wl,--wrap=vkCreatePipelineCache -Wl,--wrap=vkMergePipelineCaches -Wl,--wrap=vkDestroyPipelineCache \
      -l:libvulkan.so.1 -lm -o "$tmp/integration"
    VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT "$tmp/integration" "$tmp/shader.spv" "$tmp/cache" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
    cat "$tmp/log"
    if grep -Ei 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
  done
done
