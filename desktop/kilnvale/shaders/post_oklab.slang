/* desktop/kilnvale/shaders/post_oklab.slang
 * S7: Optional hue-shifted Roberts outline.
 * S8: Stylized YCoCg-variance TAA, selective bloom, OKLab grading,
 *     AgX-inspired tonemap, IGN dither, sRGB encode (§4.6a anti-haze defaults).
 * SOURCE ONLY — requires slangc to compile to SPIR-V.
 */
#include "shared.slang"

struct PostPush
{
    float4 inv_res_exp_bloom; /* xy inv_res, z exposure_ev, w bloom_gain (<= 0.10) */
    float4 bloom_thresh_sat;  /* x threshold (>= 1.5), y knee (0.15), z chroma_scale, w luma_gamma */
    float4 shadow_hl_ab;      /* xy shadow OKLab ab tint, zw highlight OKLab ab tint */
    float4 outline_cfg;       /* x strength, y d_thresh, z fade_start, w fade_end */
    uint   color_tex;
    uint   history_tex;
    uint   bloom_tex;
    uint   depth_tex;
    uint   motion_tex;
    uint   id_tex;
    uint   sampler_id;
    uint   flags; /* bit0 outline, bit1 taa */
};

[[vk::push_constant]] PostPush pc_post;

float3 rgb_to_ycocg(float3 c)
{
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
                  0.5 * c.r - 0.5 * c.b,
                  -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

float3 ycocg_to_rgb(float3 y)
{
    return float3(y.x + y.y - y.z, y.x + y.z, y.x - y.y - y.z);
}

[shader("fragment")]
float4 fs_taa_resolve(ScreenVaryings i) : SV_Target0
{
    float2 vel  = g_textures[pc_post.motion_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv, 0).rg;
    float2 prev = clamp(i.uv - vel, 0.0, 1.0);
    float3 curr = g_textures[pc_post.color_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv, 0).rgb;
    float3 hist = g_textures[pc_post.history_tex].SampleLevel(g_samplers[pc_post.sampler_id], prev, 0).rgb;

    /* 3x3 YCoCg variance clamp, tightened on creature IDs to avoid eye ghosting. */
    float3 m1 = 0.0, m2 = 0.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            float2 suv = clamp(i.uv + float2(dx, dy) * pc_post.inv_res_exp_bloom.xy, 0.0, 1.0);
            float3 s = rgb_to_ycocg(g_textures[pc_post.color_tex].SampleLevel(g_samplers[pc_post.sampler_id], suv, 0).rgb);
            m1 += s;
            m2 += s * s;
        }
    }
    m1 /= 9.0;
    float3 sigma = sqrt(max(m2 / 9.0 - m1 * m1, 0.0));
    float  is_hero = g_textures[pc_post.id_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv, 0).a;
    float  gamma   = lerp(1.25, 0.75, step(0.5, is_hero));
    float3 clamped = ycocg_to_rgb(clamp(rgb_to_ycocg(hist), m1 - sigma * gamma, m1 + sigma * gamma));
    float  alpha   = lerp(0.08, 0.35, saturate(length(vel) * 40.0));
    return float4(lerp(clamped, curr, alpha), 1.0);
}

[shader("fragment")]
float4 fs_composite_oklab(ScreenVaryings i) : SV_Target0
{
    float3 hdr   = g_textures[pc_post.color_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv, 0).rgb;
    float3 bloom = g_textures[pc_post.bloom_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv, 0).rgb;

    if ((pc_post.flags & 1u) != 0u)
    {
        float2 px = pc_post.inv_res_exp_bloom.xy;
        float dc = g_textures[pc_post.depth_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv, 0).r;
        float d0 = g_textures[pc_post.depth_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv + float2(-px.x, -px.y), 0).r;
        float d1 = g_textures[pc_post.depth_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv + float2( px.x, -px.y), 0).r;
        float d2 = g_textures[pc_post.depth_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv + float2(-px.x,  px.y), 0).r;
        float d3 = g_textures[pc_post.depth_tex].SampleLevel(g_samplers[pc_post.sampler_id], i.uv + float2( px.x,  px.y), 0).r;
        float edge = mu_edge_roberts_depth(d0, d1, d2, d3, dc, pc_post.outline_cfg.y) * pc_post.outline_cfg.x;
        float3 ink = lerp(hdr * 0.42, float3(0.08, 0.12, 0.22), 0.35);
        hdr = lerp(hdr, ink, saturate(edge));
    }

    float3 c = (hdr + bloom * pc_post.inv_res_exp_bloom.w) * exp2(pc_post.inv_res_exp_bloom.z);
    c = mu_tonemap_agx(c);

    float3 lab = mu_linear_to_oklab(max(c, 0.0));
    lab.x = pow(max(lab.x, 0.0), pc_post.bloom_thresh_sat.w);
    float2 tint = lerp(pc_post.shadow_hl_ab.xy, pc_post.shadow_hl_ab.zw, smoothstep(0.15, 0.85, lab.x));
    lab.yz = lab.yz * pc_post.bloom_thresh_sat.z + tint;
    float3 graded = max(mu_oklab_to_linear(lab), 0.0);
    graded = mu_vignette(graded, i.uv, 0.78, 0.45);
    return float4(mu_linear_to_srgb(mu_dither_ign(graded, i.clip.xy, 1.0 / 255.0)), 1.0);
}
