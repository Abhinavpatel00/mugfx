#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
CC=${CC:-cc}
INC='-I. -I../desktop/external/vulkan/include -I../mu_lib'

cat > "$tmp/gbuf.frag" << 'EOF'
#version 450
layout(location=0) out vec4 g0;
layout(location=1) out vec4 g1;
void main(){ g0 = vec4(0.25, 0.60, 0.80, 1.0); g1 = vec4(0.0, 0.0, 0.0, 1.0); }
EOF

cat > "$tmp/tile.frag" << 'EOF'
#version 450
layout(input_attachment_index=0, set=5, binding=0) uniform subpassInput u_tile;
layout(location=1) out vec4 o1;
void main(){ o1 = subpassLoad(u_tile) * vec4(0.5, 1.0, 0.5, 1.0); }
EOF

glslangValidator -V --target-env vulkan1.1 tests/async_frame.vert -o "$tmp/vs.spv" >/dev/null
glslangValidator -V --target-env vulkan1.1 tests/async_frame.frag -o "$tmp/fs.spv" >/dev/null
glslangValidator -V --target-env vulkan1.1 "$tmp/gbuf.frag" -o "$tmp/gbuf.spv" >/dev/null
glslangValidator -V --target-env vulkan1.1 "$tmp/tile.frag" -o "$tmp/tile.spv" >/dev/null
glslangValidator -V --target-env vulkan1.1 tests/async_frame_images.comp -o "$tmp/cs.spv" >/dev/null

$CC -std=c11 -O2 -Wall -Wextra -Werror $INC vk_mobile.c fg_mobile.c tests/fg_mobile_test.c -l:libvulkan.so.1 -lm -o "$tmp/fg_test"
VK_LAYER_VALIDATE_SYNC=1 "$tmp/fg_test" "$tmp/vs.spv" "$tmp/fs.spv" "$tmp/gbuf.spv" "$tmp/tile.spv" "$tmp/cs.spv" >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
cat "$tmp/log"
if grep -Ei 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
