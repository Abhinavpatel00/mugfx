#version 450

layout(location = 0) in vec2 in_pos;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_color;   // premultiplied UNORM8x4

layout(set = 4, binding = 0) uniform UiUniforms {
    mat4  pre_rot;
    vec2  inv_vp;    // (2.0 / logical_w, 2.0 / logical_h)
    float srgb;      // 1.0 if target attachment is *_SRGB
    float _pad;
} ubo;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec2 v_pos;

vec3 srgb_to_linear(vec3 c) {
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(lo, hi, greaterThan(c, vec3(0.04045)));
}

void main() {
    vec2 ndc = in_pos * ubo.inv_vp - 1.0;
    gl_Position = ubo.pre_rot * vec4(ndc, 0.0, 1.0);
    v_uv = in_uv;
    v_pos = in_pos;

    if (ubo.srgb > 0.5 && in_color.a > 0.0) {
        vec3 straight = clamp(in_color.rgb / in_color.a, 0.0, 1.0);
        v_color = vec4(srgb_to_linear(straight) * in_color.a, in_color.a);
    } else {
        v_color = in_color;
    }
}
