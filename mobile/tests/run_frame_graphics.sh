#!/bin/sh
# Linux: needs cc, Python 3, glslangValidator, Xvfb, XCB, Vulkan loader,
# Khronos validation layer and a Vulkan 1.1+ implementation.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
for shader in async_frame.vert async_frame.frag async_frame.comp async_frame_images.comp graphics_storage_multi.frag draw_count_generate.comp draw_parameters.vert draw_parameters.frag; do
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
    for test in async_frame graphics_storage_multi graphics_storage_subpasses draw_parameters; do
        wrap=''
        libs=''
        if [ "$test" = async_frame ]; then wrap='-Wl,--wrap=vkQueueWaitIdle -Wl,--wrap=vkDeviceWaitIdle -Wl,--wrap=vkWaitForFences'; libs='-lxcb'; fi
        # Intentional word splitting for compiler flag lists.
        cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib \
            "$src" "tests/$test.c" $wrap -l:libvulkan.so.1 $libs -lm -o "$tmp/test"
        if [ "$test" = async_frame ]; then
            VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
                xvfb-run -a "$tmp/test" "$tmp/async_frame.vert.spv" "$tmp/async_frame.frag.spv" \
                "$tmp/async_frame.comp.spv" "$tmp/async_frame_images.comp.spv" "$tmp/graphics_storage_multi.frag.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
        elif [ "$test" = graphics_storage_multi ]; then
            VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
                "$tmp/test" "$tmp/async_frame.vert.spv" "$tmp/graphics_storage_multi.frag.spv" "$tmp/draw_count_generate.comp.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
        elif [ "$test" = draw_parameters ]; then
            VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
                "$tmp/test" "$tmp/draw_parameters.vert.spv" "$tmp/draw_parameters.frag.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
        else
            VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
                "$tmp/test" "$tmp/async_frame.vert.spv" "$tmp/graphics_storage_multi.frag.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
        fi
        cat "$tmp/log"
        if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
    done
done

# Simulate a 1.1 device with multiDrawIndirect disabled. This tests feature
# fallback logic, not physical hardware capability negotiation.
python3 - "$tmp/forced11.c" "$tmp/no-multi.c" <<'PY'
import sys
s=open(sys.argv[1]).read()
old='.multiDrawIndirect = supported.features.multiDrawIndirect,'
assert s.count(old)==1
open(sys.argv[2],'w').write(s.replace(old,'.multiDrawIndirect = VK_FALSE,'))
PY
cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib \
    "$tmp/no-multi.c" tests/draw_parameters.c -l:libvulkan.so.1 -lm -o "$tmp/test"
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
    "$tmp/test" "$tmp/draw_parameters.vert.spv" "$tmp/draw_parameters.frag.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
cat "$tmp/log"
if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi

python3 - "$tmp/forced11.c" "$tmp/no-draw-parameters.c" <<'PY'
import sys
s=open(sys.argv[1]).read()
old='.shaderDrawParameters = supported_draw_parameters.shaderDrawParameters'
assert s.count(old)==1
open(sys.argv[2],'w').write(s.replace(old,'.shaderDrawParameters = VK_FALSE'))
PY
cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib \
    "$tmp/no-draw-parameters.c" tests/draw_parameters.c -l:libvulkan.so.1 -lm -o "$tmp/test"
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
    "$tmp/test" "$tmp/draw_parameters.vert.spv" "$tmp/draw_parameters.frag.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
cat "$tmp/log"
if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
