#!/bin/sh
# Synchronization validation for split multi-subpass input/resolve attachments.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
for shader in attachment_test.vert attachment_red.frag attachment_input.frag attachment_depth_input.frag; do
    glslangValidator -V --target-env vulkan1.1 "tests/$shader" -o "$tmp/$shader.spv" >/dev/null
done
python3 - "$tmp/forced11.c" <<'PY'
import sys
s=open('vk_mobile.c').read()
old='uint32_t instance_version = loader_version < VK_API_VERSION_1_3 ? loader_version : VK_API_VERSION_1_3;'
assert s.count(old)==1
open(sys.argv[1],'w').write(s.replace(old,'uint32_t instance_version = VK_API_VERSION_1_1;'))
PY
for src in vk_mobile.c "$tmp/forced11.c"; do
    for test in mv_color_input_split mv_depth_input_split mv_color_resolve_split depth_resolve_split; do
        cc -std=c11 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib \
            "$src" "tests/$test.c" -l:libvulkan.so.1 -lm -o "$tmp/test"
        if [ "$test" = depth_resolve_split ]; then
            VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
                "$tmp/test" "$tmp/attachment_test.vert.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
            cat "$tmp/log"
            if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
            continue
        fi
        case "$test" in
            mv_color_input_split) extra="$tmp/attachment_input.frag.spv";;
            mv_depth_input_split) extra="$tmp/attachment_depth_input.frag.spv";;
            *) extra='';;
        esac
        VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
            "$tmp/test" "$tmp/attachment_test.vert.spv" "$tmp/attachment_red.frag.spv" $extra >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
        cat "$tmp/log"
        if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
    done
done
