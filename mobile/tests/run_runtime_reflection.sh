#!/bin/sh
# Host integration tests; requires glslangValidator, Vulkan loader and validation layer.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
CC=${CC:-cc}
cat > "$tmp/binding.comp" <<'EOF'
#version 450
layout(local_size_x=1) in;
layout(set=3,binding=1) buffer B { uint x; } b;
void main(){b.x=1;}
EOF
cat > "$tmp/type.comp" <<'EOF'
#version 450
layout(local_size_x=1) in;
layout(set=3,binding=0) uniform B { uint x; } b;
layout(set=2,binding=0,r32ui) uniform writeonly uimage2D out_image;
void main(){imageStore(out_image,ivec2(0),uvec4(b.x));}
EOF
cat > "$tmp/push.comp" <<'EOF'
#version 450
layout(local_size_x=1) in;
layout(push_constant) uniform P {layout(offset=128) uint x;} p;
layout(set=3,binding=0) buffer B {uint x;} b;
void main(){b.x=p.x;}
EOF
cat > "$tmp/spec.comp" <<'EOF'
#version 450
layout(local_size_x=1) in;
layout(constant_id=0) const int N=1;
layout(set=3,binding=0) buffer B {uint x;} b[N];
void main(){b[0].x=1;}
EOF
cat > "$tmp/attribute.vert" <<'EOF'
#version 450
layout(location=0) in vec2 position;
void main(){gl_Position=vec4(position,0,1);}
EOF
cat > "$tmp/attribute_uint.vert" <<'EOF'
#version 450
layout(location=0) in uvec4 position;
void main(){gl_Position=vec4(position);}
EOF
cat > "$tmp/interface.vert" <<'EOF'
#version 450
layout(location=0) out vec2 uv;
void main(){
    vec2 positions[3]=vec2[](vec2(-1,-1),vec2(3,-1),vec2(-1,3));
    gl_Position=vec4(positions[gl_VertexIndex],0,1);
    uv=vec2(0.25,0.75);
}
EOF
cat > "$tmp/interface_match.frag" <<'EOF'
#version 450
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
void main(){color=vec4(uv,0,1);}
EOF
cat > "$tmp/interface_location.frag" <<'EOF'
#version 450
layout(location=1) in vec2 uv;
layout(location=0) out vec4 color;
void main(){color=vec4(uv,0,1);}
EOF
cat > "$tmp/interface_type.frag" <<'EOF'
#version 450
layout(location=0) in vec3 uv;
layout(location=0) out vec4 color;
void main(){color=vec4(uv,1);}
EOF
for name in attribute attribute_uint interface; do
    glslangValidator -V --target-env vulkan1.1 "$tmp/$name.vert" -o "$tmp/$name.spv" >/dev/null
done
for name in interface_match interface_location interface_type; do
    glslangValidator -V --target-env vulkan1.1 "$tmp/$name.frag" -o "$tmp/$name.spv" >/dev/null
done
cat > "$tmp/runtime.comp" <<'EOF'
#version 450
#extension GL_EXT_nonuniform_qualifier : require
layout(local_size_x=1) in;
layout(set=0,binding=0) uniform texture2D tex[];
layout(set=1,binding=0) uniform sampler sm;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=texture(sampler2D(tex[nonuniformEXT(gl_GlobalInvocationID.x)],sm),vec2(0)).x;}
EOF
cat > "$tmp/fixed.comp" <<'EOF'
#version 450
layout(local_size_x=1) in;
layout(set=0,binding=0) uniform texture2D tex[4];
layout(set=1,binding=0) uniform sampler sm;
layout(set=3,binding=0) buffer B {float x;} b;
void main(){b.x=texture(sampler2D(tex[2],sm),vec2(0)).x;}
EOF
cat > "$tmp/float64.comp" <<'EOF'
#version 450
#extension GL_ARB_gpu_shader_fp64 : require
layout(local_size_x=1) in;
layout(set=3,binding=0) buffer B {double x;} b;
void main(){b.x+=double(gl_GlobalInvocationID.x);}
EOF
cat > "$tmp/int64.comp" <<'EOF'
#version 450
#extension GL_ARB_gpu_shader_int64 : require
layout(local_size_x=1) in;
layout(set=3,binding=0) buffer B {uint64_t x;} b;
void main(){b.x=uint64_t(1);}
EOF
for name in runtime fixed int64; do
    glslangValidator -V --target-env vulkan1.2 "$tmp/$name.comp" -o "$tmp/$name.spv" >/dev/null
done
for name in binding type push spec float64; do
    glslangValidator -V --target-env vulkan1.1 "$tmp/$name.comp" -o "$tmp/$name.spv" >/dev/null
done
for f in tests/compute_indirect.comp tests/async_frame.vert tests/async_frame.frag tests/attachment_input.frag; do
    glslangValidator -V --target-env vulkan1.1 "$f" -o "$tmp/$(basename "$f").spv" >/dev/null
done
glslangValidator -V --target-env vulkan1.1 --source-entrypoint main -e other \
    tests/async_frame.comp -o "$tmp/other.spv" >/dev/null
spirv-link --target-env vulkan1.1 "$tmp/other.spv" "$tmp/binding.spv" -o "$tmp/multi.spv"
spirv-val --target-env vulkan1.1 "$tmp/multi.spv"
$CC -std=c11 -O2 -Wall -Wextra -Werror -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib \
    tests/runtime_reflection_unit.c external/spirv-reflect/spirv_reflect.c -l:libvulkan.so.1 -lm -o "$tmp/unit"
"$tmp/unit" "$tmp/runtime.spv" "$tmp/fixed.spv" "$tmp/int64.spv"
python3 - "$tmp/forced11.c" <<'PY'
import sys
src = open('vk_mobile.c').read()
old = 'uint32_t instance_version = loader_version < VK_API_VERSION_1_3 ? loader_version : VK_API_VERSION_1_3;'
assert src.count(old) == 1
open(sys.argv[1], 'w').write(src.replace(old, 'uint32_t instance_version = VK_API_VERSION_1_1;'))
PY
for src in vk_mobile.c "$tmp/forced11.c"; do
    $CC -std=c11 -O2 -Wall -Wextra -Werror -DVK_MOBILE_WITH_SPIRV_REFLECT \
       -I. -I../desktop/external/vulkan/include -I../desktop/external/mu_lib \
       "$src" external/spirv-reflect/spirv_reflect.c tests/runtime_reflection.c \
       -Wl,--wrap=vkCreateShaderModule -Wl,--wrap=vkCreateComputePipelines -Wl,--wrap=vkCreateGraphicsPipelines \
       -l:libvulkan.so.1 -lm -o "$tmp/test"
    VK_LAYER_VALIDATE_SYNC=1 \
        "$tmp/test" "$tmp/compute_indirect.comp.spv" "$tmp/binding.spv" "$tmp/type.spv" "$tmp/push.spv" \
        "$tmp/spec.spv" "$tmp/async_frame.vert.spv" "$tmp/async_frame.frag.spv" "$tmp/attachment_input.frag.spv" "$tmp/multi.spv" "$tmp/float64.spv" "$tmp/attribute.spv" "$tmp/attribute_uint.spv" \
        "$tmp/interface.spv" "$tmp/interface_match.spv" "$tmp/interface_location.spv" "$tmp/interface_type.spv" \
        >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
    cat "$tmp/log"
    if grep -E -i 'validation error|SYNC-HAZARD|VUID-' "$tmp/log"; then exit 1; fi
done
