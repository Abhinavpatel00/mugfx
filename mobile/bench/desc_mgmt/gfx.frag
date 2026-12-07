#version 450
// Same bindful ABI as abi.comp, but through a draw: set 0 slot 0 texture,
// set 1 slot 0 sampler, set 3 binding 1 dynamic uniform buffer.
layout(set = 0, binding = 0) uniform texture2D tex;
layout(set = 1, binding = 0) uniform sampler smp;
layout(set = 3, binding = 1) uniform UBO { vec4 tint; } ubo;

layout(location = 0) out vec4 o;

void main() { o = textureLod(sampler2D(tex, smp), vec2(0.5), 0.0) * ubo.tint; }
