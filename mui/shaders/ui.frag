#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;    // premultiplied
layout(location = 2) in vec2 v_pos;      // logical px

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform texture2D u_tex;
layout(set = 1, binding = 0) uniform sampler   u_samp;

layout(set = 4, binding = 0) uniform UiUniforms {
    mat4  pre_rot;
    vec2  inv_vp;
    float srgb;
    float _pad;
} ubo;

layout(push_constant) uniform Push {
    vec4 clip_rect;   // x, y, w, h (logical px)
    vec4 clip_radii;  // tl, tr, br, bl (logical px)
    vec4 params;      // x = tex_mode (0=solid, 1=R8, 2=RGBA), y = clip_mode
} pc;

vec3 srgb_to_linear(vec3 c) {
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(lo, hi, greaterThan(c, vec3(0.04045)));
}

void main() {
    vec4 tex = texture(sampler2D(u_tex, u_samp), v_uv);
    int tmode = int(pc.params.x + 0.5);
    vec4 col = v_color;

    if (tmode == 1) {
        col *= tex.r;
    } else if (tmode == 2) {
        vec3 tc = (ubo.srgb > 0.5) ? srgb_to_linear(tex.rgb) : tex.rgb;
        col *= vec4(tc * tex.a, tex.a);
    } else if (tmode == 3) {
        /* 4-tap dual-Kawase tent sample using bilinear filtering; pc.params.zw = UV step. */
        vec2 d = pc.params.zw;
        vec4 sum = texture(sampler2D(u_tex, u_samp), v_uv + vec2(-d.x, -d.y));
        sum     += texture(sampler2D(u_tex, u_samp), v_uv + vec2( d.x, -d.y));
        sum     += texture(sampler2D(u_tex, u_samp), v_uv + vec2(-d.x,  d.y));
        sum     += texture(sampler2D(u_tex, u_samp), v_uv + vec2( d.x,  d.y));
        col *= sum * 0.25;
    }

    if (pc.params.y > 0.5) {
        vec2 half_sz = 0.5 * pc.clip_rect.zw;
        vec2 rel = v_pos - (pc.clip_rect.xy + half_sz);
        float r = (rel.y < 0.0)
            ? ((rel.x < 0.0) ? pc.clip_radii.x : pc.clip_radii.y)
            : ((rel.x >= 0.0) ? pc.clip_radii.z : pc.clip_radii.w);
        r = min(r, min(half_sz.x, half_sz.y));
        vec2 q = abs(rel) - half_sz + vec2(r);
        float d = min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
        col *= clamp(0.5 - d, 0.0, 1.0);
    }

    out_color = col;
}
