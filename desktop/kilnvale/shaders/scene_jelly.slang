/* desktop/kilnvale/shaders/scene_jelly.slang
 * VirtualMaterial Forward+ opaque + L1 SH stylized GI + contact shadow +
 * hero jelly/glass material (caustic crescent, wet hotspot, Fresnel rim,
 * depth-rejected refraction, wetness, droplets — §4.3).
 * SOURCE ONLY — requires slangc to compile to SPIR-V.
 */
#include "shared.slang"

struct ScenePush
{
    float4x4 view_proj;
    float4   cam_pos_wet;     /* xyz camera pos, w wetness 0..1 */
    float4   sun_dir_int;     /* xyz toward sun, w intensity */
    float4   sun_color_wrap;  /* rgb linear, w wrap <= 0.25 */
    float4   amb_sky_fill;    /* rgb linear sky fill (<= 0.25 * key) */
    float4   shadow_tint;     /* rgb hue-shifted shadow tint */
    float4   fog_params;      /* rgb fog color, w fog_density <= 0.004 */
    float4   fog_start_res;   /* x fog_start_m >= 16, yz inv_res, w time */
    uint64_t materials_addr;
    uint     refract_tex;
    uint     depth_tex;
    uint     sampler_id;
    uint     mat_id;
};

[[vk::push_constant]] ScenePush pc;

float3 apply_wetness(float3 albedo, inout float rough, float wet_mask, float wetness)
{
    float w = saturate(wet_mask * wetness);
    albedo = lerp(albedo, albedo * albedo * 1.15, w * 0.55);
    rough  = lerp(rough, 0.08, w);
    return albedo;
}

float3 shade_jelly(float3 albedo, float3 tint, float3 N, float3 L, float3 V,
                   float3 sun_col, float3 sky_col, float2 uv, float depth_here,
                   float wetness, float emissive)
{
    float NoL  = dot(N, L);
    float NoV  = saturate(dot(N, V));
    float fres = pow(1.0 - NoV, 3.2);

    /* 1. Bright inner caustic crescent on shadow-side rim (strongest SSS cue). */
    float back_sss = pow(saturate(dot(V, -L + N * 0.35)), 3.0);
    float caustic  = back_sss * (0.45 + 0.55 * fres);

    /* 2. Crisp wet specular hotspot + rain wetness boost. */
    float3 H = normalize(L + V);
    float  spec_pow = lerp(72.0, 140.0, wetness);
    float  spec = pow(saturate(dot(N, H)), spec_pow) * lerp(1.15, 1.85, wetness);

    /* 3. Depth-rejected refraction from scene copy / fg_history. */
    float2 refr_uv = clamp(uv + N.xy * (0.018 / max(depth_here, 0.5)), 0.001, 0.999);
    float  bg_z    = g_textures[pc.depth_tex].SampleLevel(g_samplers[pc.sampler_id], refr_uv, 0).r;
    float  use_r   = step(bg_z, g_textures[pc.depth_tex].SampleLevel(g_samplers[pc.sampler_id], uv, 0).r + 0.002);
    float2 tap_uv  = lerp(uv, refr_uv, use_r);
    float3 bg      = g_textures[pc.refract_tex].SampleLevel(g_samplers[pc.sampler_id], tap_uv, 0).rgb;

    float3 body_abs = lerp(bg * albedo * 1.15, albedo, 0.58);
    float  diff     = mu_wrap_lambert(NoL, 0.22); /* tight wrap <= 0.25 */
    float3 rim_col  = lerp(albedo, float3(1.0), 0.35) * fres * 0.85;
    float3 core     = body_abs * (sky_col * 0.25 + sun_col * diff);
    core += lerp(tint, albedo * 1.4, 0.5) * caustic * 0.95;
    core += rim_col + albedo * emissive;
    return core + sun_col * spec;
}

float3 apply_start_distance_fog(float3 col, float dist_m)
{
    float d = max(dist_m - pc.fog_start_res.x, 0.0);
    float f = 1.0 - exp(-d * pc.fog_params.w);
    return lerp(col, pc.fog_params.rgb, saturate(f));
}

float3 shade_virtual_material(GpuMaterial m, float3 P, float3 N, float3 V,
                              float2 uv, float depth_here, float wet_mask)
{
    float3 L = normalize(pc.sun_dir_int.xyz);
    float3 sun_col = pc.sun_color_wrap.rgb * pc.sun_dir_int.w;
    float3 albedo = m.base_lin.rgb;
    float  rough  = m.p0.x;
    albedo = apply_wetness(albedo, rough, wet_mask, pc.cam_pos_wet.w);

    float3 col;
    if (m.profile == 3u)
    {
        col = shade_jelly(albedo, m.shadow_tint.rgb, N, L, V, sun_col,
                          pc.amb_sky_fill.rgb, uv, depth_here, pc.cam_pos_wet.w, m.p0.w);
    }
    else
    {
        float NoL  = saturate(dot(N, L));
        float NoV  = saturate(dot(N, V));
        float diff = mu_burley_diffuse(NoV, NoL, saturate(dot(V, normalize(L + V))), rough);
        float3 amb = lerp(pc.shadow_tint.rgb, pc.amb_sky_fill.rgb, N.y * 0.5 + 0.5);
        col = albedo * (amb + sun_col * diff);
        if (m.profile == 2u)
        {
            float3 H = normalize(L + V);
            col += sun_col * pow(saturate(dot(N, H)), 64.0) * m.p0.y;
        }
        col += albedo * m.p0.w;
    }
    return apply_start_distance_fog(col, length(P - pc.cam_pos_wet.xyz));
}
