/* shaders/frame.slang — everything after the scene pass.
 * ============================================================================
 *    bloom      13-tap down (Jimenez) to 1/2, 1/4, 1/8, 1/16; 9-tap tent back
 *               up, each level added onto the next with BLEND_ADD.
 *    composite  ink lines from the resolved normal/depth/id targets, bloom,
 *               tone map, grade, paper, sRGB, dither — one fullscreen triangle
 *               straight into the frame image.
 *
 *  Why the ink is anti-aliased: the scene targets are MSAA-resolved by average,
 *  so a pixel on a silhouette holds depth = mix(near, far, coverage). The depth
 *  detector recovers that coverage as (far - depth) / (far - near) and uses it
 *  as the ink amount. One full pixel inside the edge plus the covered share of
 *  the edge pixel: a line with a smooth outer contour and no stair steps.
 * ==========================================================================*/
#include "shared.slang"
#include "../../mu_lib/mu/shaders/post.slang"
#include "../../mu_lib/mu/shaders/format.slang"
#include "../../mu_lib/mu/shaders/toon.slang"
#include "../../mu_lib/mu/shaders/dof.slang"

struct FramePush
{
    float4 texel; /* xy 1/size of the image being read, zw 1/size of the frame         */
    float4 ink;   /* rgb ink colour, a opacity (0 = no lines)                          */
    float4 edges; /* x tap radius in pixels, y depth, z normal, w id thresholds        */
    float4 grade; /* x exposure, y bloom strength, z saturation, w vignette radius     */
    float4 paper; /* x grain strength, y line wobble in pixels, z time, w bloom knee   */
    float4 dof;   /* x focus_dist, y dead_zone, z transition, w max_radius_px          */
    uint   color_map;
    uint   aux_map;
    uint   id_map;
    uint   bloom_map;
    uint   paper_map;
    uint   dof_map;
    uint   linear_sampler;
    uint   mirror_sampler;
    float  bloom_threshold;
};
[[vk::push_constant]] FramePush push;

[shader("vertex")]
ScreenVaryings vs_screen(uint vertex_id : SV_VertexID)
{
    return screen_triangle(vertex_id, 0.0);
}

float3 tap(float2 uv, float2 offset)
{
    return g_textures[NonUniformResourceIndex(push.color_map)].SampleLevel(g_samplers[NonUniformResourceIndex(push.linear_sampler)], uv + offset * push.texel.xy, 0.0).rgb;
}

/* The 13 taps mu_bloom_downsample13 expects, in its a..m order. */
float3 downsample13(float2 uv, bool prefilter)
{
    float3 t[13];
    t[0]  = tap(uv, float2(-2, -2)); t[1]  = tap(uv, float2(0, -2)); t[2]  = tap(uv, float2(2, -2));
    t[3]  = tap(uv, float2(-2, 0));  t[4]  = tap(uv, float2(0, 0));  t[5]  = tap(uv, float2(2, 0));
    t[6]  = tap(uv, float2(-2, 2));  t[7]  = tap(uv, float2(0, 2));  t[8]  = tap(uv, float2(2, 2));
    t[9]  = tap(uv, float2(-1, -1)); t[10] = tap(uv, float2(1, -1)); t[11] = tap(uv, float2(-1, 1)); t[12] = tap(uv, float2(1, 1));
    /* first level only: keep what is brighter than paper white, and stop one
     * hot pixel from flickering through the whole chain (Karis) */
    [ForceUnroll]
    for (int k = 0; k < 13; ++k)
        t[k] = select(prefilter, mu_karis_weight(mu_bloom_threshold(t[k], push.bloom_threshold, push.paper.w)), t[k]);
    return mu_bloom_downsample13(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11], t[12]);
}

[shader("fragment")]
float4 fs_bloom_prefilter(ScreenVaryings i) : SV_Target0
{
    return float4(downsample13(i.uv, true), 1.0);
}

[shader("fragment")]
float4 fs_bloom_down(ScreenVaryings i) : SV_Target0
{
    return float4(downsample13(i.uv, false), 1.0);
}

/* Drawn with BLEND_ADD onto the next larger level. */
[shader("fragment")]
float4 fs_bloom_up(ScreenVaryings i) : SV_Target0
{
    return float4(mu_bloom_upsample9(tap(i.uv, float2(-1, -1)), tap(i.uv, float2(0, -1)), tap(i.uv, float2(1, -1)),
                                     tap(i.uv, float2(-1, 0)),  tap(i.uv, float2(0, 0)),  tap(i.uv, float2(1, 0)),
                                     tap(i.uv, float2(-1, 1)),  tap(i.uv, float2(0, 1)),  tap(i.uv, float2(1, 1))), 1.0);
}

/* ------------------------------------------------------ depth of field */
/* Half-res CoC + Karis-weighted colour pack. */
[shader("fragment")]
float4 fs_dof_prep(ScreenVaryings i) : SV_Target0
{
    SamplerState linear = g_samplers[NonUniformResourceIndex(push.linear_sampler)];
    Texture2D    col    = g_textures[NonUniformResourceIndex(push.color_map)];
    Texture2D    aux    = g_textures[NonUniformResourceIndex(push.aux_map)];
    float2       h      = push.texel.zw * 0.5;

    float3 c0 = col.SampleLevel(linear, i.uv + float2(-h.x, -h.y), 0.0).rgb;
    float3 c1 = col.SampleLevel(linear, i.uv + float2( h.x, -h.y), 0.0).rgb;
    float3 c2 = col.SampleLevel(linear, i.uv + float2(-h.x,  h.y), 0.0).rgb;
    float3 c3 = col.SampleLevel(linear, i.uv + float2( h.x,  h.y), 0.0).rgb;
    float  w0 = mu_dof_karis_weight(c0);
    float  w1 = mu_dof_karis_weight(c1);
    float  w2 = mu_dof_karis_weight(c2);
    float  w3 = mu_dof_karis_weight(c3);
    float3 avg = (c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3) * mu_rcp(max(w0 + w1 + w2 + w3, MU_EPS));

    float  d   = aux.SampleLevel(linear, i.uv, 0.0).w;
    float  coc = mu_dof_coc_band(d, push.dof.x, push.dof.y, push.dof.z);
    return float4(avg, coc);
}

/* Half-res 16-tap Vogel-disk bokeh gather. */
[shader("fragment")]
float4 fs_dof_gather(ScreenVaryings i) : SV_Target0
{
    SamplerState linear = g_samplers[NonUniformResourceIndex(push.linear_sampler)];
    Texture2D    prep   = g_textures[NonUniformResourceIndex(push.dof_map)];
    return mu_dof_gather16_packed(prep, linear, i.uv, push.texel.xy, push.dof.w, i.clip.xy);
}

/* --------------------------------------------------------------- ink lines */
float ink_amount(float2 uv)
{
    Texture2D    aux_map = g_textures[NonUniformResourceIndex(push.aux_map)];
    Texture2D    id_map  = g_textures[NonUniformResourceIndex(push.id_map)];
    SamplerState linear  = g_samplers[NonUniformResourceIndex(push.linear_sampler)];
    float2       reach   = push.texel.zw * push.edges.x;

    float4 a00 = aux_map.SampleLevel(linear, uv + float2(-reach.x, -reach.y), 0.0);
    float4 a11 = aux_map.SampleLevel(linear, uv + float2( reach.x,  reach.y), 0.0);
    float4 a01 = aux_map.SampleLevel(linear, uv + float2(-reach.x,  reach.y), 0.0);
    float4 a10 = aux_map.SampleLevel(linear, uv + float2( reach.x, -reach.y), 0.0);
    float4 ac  = aux_map.SampleLevel(linear, uv, 0.0);

    float4 id00 = id_map.SampleLevel(linear, uv + float2(-reach.x, -reach.y), 0.0);
    float4 id11 = id_map.SampleLevel(linear, uv + float2( reach.x,  reach.y), 0.0);
    float4 id01 = id_map.SampleLevel(linear, uv + float2(-reach.x,  reach.y), 0.0);
    float4 id10 = id_map.SampleLevel(linear, uv + float2( reach.x, -reach.y), 0.0);
    float4 idc  = id_map.SampleLevel(linear, uv, 0.0);

    float depth    = ac.w;
    float nearest  = min(depth, min(min(a00.w, a11.w), min(a01.w, a10.w)));
    float farthest = max(depth, max(max(a00.w, a11.w), max(a01.w, a10.w)));
    float weight   = idc.a;
    weight = select(a00.w < depth, id00.a, weight);
    weight = select(a11.w < depth, id11.a, weight);
    weight = select(a01.w < depth, id01.a, weight);
    weight = select(a10.w < depth, id10.a, weight);

    float depth_gap  = mu_edge_roberts_depth(a00.w, a11.w, a01.w, a10.w, depth, push.edges.y);
    float cover      = mu_saturate((farthest - depth) / max(farthest - nearest, 1e-4));
    float depth_line = depth_gap * lerp(0.55, 1.0, cover);

    float id_line    = mu_edge_roberts_id(id00.rgb, id11.rgb, id01.rgb, id10.rgb, push.edges.w);
    float crease_raw = mu_edge_roberts_normal(a00.xyz, a11.xyz, a01.xyz, a10.xyz, push.edges.z);
    /* Suppress low-poly facet webbing inside a single smooth mesh */
    float normal_line = crease_raw * lerp(0.14, 1.0, max(depth_gap, id_line));

    /* Distant lines thin out cleanly instead of turning the horizon muddy */
    float fade = mu_saturate(1.40 - nearest * 0.011);
    return mu_saturate(max(max(depth_line, normal_line), id_line)) * weight * fade;
}

[shader("fragment")]
float4 fs_composite(ScreenVaryings i) : SV_Target0
{
    SamplerState linear = g_samplers[NonUniformResourceIndex(push.linear_sampler)];
    SamplerState mirror = g_samplers[NonUniformResourceIndex(push.mirror_sampler)];
    float4 paper  = g_textures[NonUniformResourceIndex(push.paper_map)].SampleLevel(mirror, i.clip.xy / 512.0, 0.0);
    float3 sharp  = g_textures[NonUniformResourceIndex(push.color_map)].SampleLevel(linear, i.uv, 0.0).rgb;
    float  depth  = g_textures[NonUniformResourceIndex(push.aux_map)].SampleLevel(linear, i.uv, 0.0).w;
    float4 dof    = g_textures[NonUniformResourceIndex(push.dof_map)].SampleLevel(linear, i.uv, 0.0);
    float3 bloom  = g_textures[NonUniformResourceIndex(push.bloom_map)].SampleLevel(linear, i.uv, 0.0).rgb;

    float  coc    = mu_dof_coc_band(depth, push.dof.x, push.dof.y, push.dof.z);
    /* Ink lines are crisp on in-focus geometry and soften naturally with DoF */
    float  ink    = ink_amount(i.uv) * push.ink.a * (1.0 - mu_saturate(abs(coc) * 0.75));

    float3 color  = mu_dof_composite(sharp, dof, coc);
    color = lerp(color, push.ink.rgb + color * 0.12, ink);
    color = color + bloom * push.grade.y;

    color = mu_tonemap_neutral(color * push.grade.x);
    color = mu_saturation(color, push.grade.z);
    color = mu_vignette(color, i.uv, push.grade.w, 0.35);
    color *= 1.0 + ((paper.b - 0.5) + (paper.a - 0.5) * 0.35) * push.paper.x * float3(1.0, 1.04, 1.12);

    color = mu_linear_to_srgb(color);
    color = mu_dither_ign(color, i.clip.xy, 1.0 / 255.0);
    return float4(color, 1.0);
}
