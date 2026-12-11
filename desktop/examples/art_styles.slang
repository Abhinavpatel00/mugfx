/* examples/art_styles.slang — unified shader for the 7 art-style desktop examples.
 * Uses mu_lib/mu/shaders/{stylized,toon,dof,shadows,post,noise,format}.slang. */
#include "../../mu_lib/mu/shaders/common.slang"
#include "../../mu_lib/mu/shaders/dispatch.slang"
#include "../../mu_lib/mu/shaders/toon.slang"
#include "../../mu_lib/mu/shaders/stylized.slang"
#include "../../mu_lib/mu/shaders/shadows.slang"
#include "../../mu_lib/mu/shaders/noise.slang"
#include "../../mu_lib/mu/shaders/post.slang"
#include "../../mu_lib/mu/shaders/dof.slang"
#include "../../mu_lib/mu/shaders/format.slang"

[[vk::binding(0, 0)]] Texture2D         g_textures[];
[[vk::binding(1, 0)]] SamplerState      g_samplers[];
[[vk::binding(3, 0)]] ByteAddressBuffer g_data;

static const uint STYLE_FANTASY   = 0u; /* Stylized 3D Fantasy (Slime Rancher) */
static const uint STYLE_ATMOS     = 1u; /* Atmospheric Minimalism (Sky)        */
static const uint STYLE_NATURE    = 2u; /* Illustrative Nature (Alba)          */
static const uint STYLE_PAINTERLY = 3u; /* Painterly Fantasy (Ori)             */
static const uint STYLE_DIORAMA   = 4u; /* Geometric Diorama (Monument Valley) */
static const uint STYLE_SOFT3D    = 5u; /* Soft Stylized 3D                    */
static const uint STYLE_LIGNE     = 6u; /* Mobius / Ligne Claire & Paper       */
static const uint STYLE_MUSHROOM  = 7u; /* Soft Stylized Mushroom Diorama      */

struct Vertex { float3 p; float3 n; float2 uv; };

struct Instance
{
    float4x4 model;
    float4   base;    /* rgb albedo, a = mat_flag (0=solid, 1=foliage, 2=water, 3=glow) */
    float4   shade;   /* rgb shadow/secondary tint, a = gloss/emissive                   */
    float4   extra;   /* x outline_id, y ink_weight, z ao/phase, w style_override        */
};

struct ScenePush
{
    float4x4  view_proj;
    float4x4  light_view_proj;
    float4    camera;     /* xyz eye, w time */
    float4    sun;        /* xyz dir, w shadow_texel_world */
    float4    sun_color;  /* rgb, w inv_shadow_size */
    float4    sky_color;  /* rgb, w style_id */
    float4    fog_params; /* rgb fog_color, w fog_density */
    Instance *instances;
    uint      vertex_offset;
    uint      index_offset;
    uint      shadow_map;
    uint      shadow_sampler;
};

struct SkyPush
{
    float4x4 inv_view_proj;
    float4   camera;
    float4   sun;
    float4   sun_color;
    float4   zenith;
    float4   mid_sky;
    float4   horizon;
};

struct PostPush
{
    float4 texel; /* xy src inv, zw frame inv */
    float4 ink;   /* rgb, a opacity */
    float4 edges; /* x radius_px, y depth_th, z normal_th, w id_th */
    float4 grade; /* x exposure, y bloom, z sat, w vignette */
    float4 dof;   /* x focus_dist, y dead_zone, z transition, w max_px */
    uint   color_map;
    uint   aux_map;
    uint   id_map;
    uint   bloom_map;
    uint   dof_map;
    uint   linear_sampler;
    float  paper_strength;
    float  bloom_threshold;
};

struct SceneVaryings
{
    float4 clip     : SV_Position;
    float3 world    : POSITION0;
    float3 local    : POSITION1;
    float3 normal   : NORMAL0;
    float2 uv       : TEXCOORD0;
    float  depth    : DEPTH0;
    nointerpolation uint instance : INSTANCE0;
};

struct ScreenVaryings
{
    float4 clip : SV_Position;
    float2 uv   : TEXCOORD0;
};

struct SceneTargets
{
    float4 color : SV_Target0;
    float4 aux   : SV_Target1;
    float4 id    : SV_Target2;
};

[shader("vertex")]
SceneVaryings vs_scene(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID,
                       uniform ScenePush push)
{
    uint     idx  = g_data.Load<uint>(push.index_offset + vertex_id * 4u);
    Vertex   v    = g_data.Load<Vertex>(push.vertex_offset + idx * 32u);
    Instance inst = push.instances[instance_id];
    float3x3 cols = transpose((float3x3)inst.model);
    uint     mat_kind = uint(inst.base.a + 0.5);
    float    t = push.camera.w;
    SceneVaryings o;
    o.world    = mul(inst.model, float4(v.p, 1.0)).xyz;
    o.local    = v.p;
    o.normal   = cross(cols[1], cols[2]) * v.n.x + cross(cols[2], cols[0]) * v.n.y + cross(cols[0], cols[1]) * v.n.z;
    if (mat_kind == 8u) {
        float w1 = sin(o.world.x * 1.15 + t * 1.8 + o.world.z * 0.45) * 0.09;
        float w2 = cos(o.world.z * 1.45 - t * 1.45 + o.world.x * 0.65) * 0.06;
        o.world.y += w1 + w2;
    } else if (mat_kind == 10u || mat_kind == 1u) {
        float sway = max(0.0, v.p.y) * 0.06 * sin(t * 2.1 + o.world.x * 0.7 + o.world.z * 0.5);
        o.world.x += sway;
    }
    o.uv       = v.uv;
    o.clip     = mul(push.view_proj, float4(o.world, 1.0));
    o.depth    = o.clip.w;
    o.instance = instance_id;
    return o;
}

[shader("vertex")]
float4 vs_shadow(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID,
                 uniform ScenePush push) : SV_Position
{
    uint     idx   = g_data.Load<uint>(push.index_offset + vertex_id * 4u);
    Vertex   v     = g_data.Load<Vertex>(push.vertex_offset + idx * 32u);
    Instance inst  = push.instances[instance_id];
    float3   world = mul(inst.model, float4(v.p, 1.0)).xyz;
    return mul(push.light_view_proj, float4(world, 1.0));
}

float shadow_vis(ScenePush push, float3 world, float3 N)
{
    Texture2D    map  = g_textures[NonUniformResourceIndex(push.shadow_map)];
    SamplerState samp = g_samplers[NonUniformResourceIndex(push.shadow_sampler)];
    float3       p    = mu_normal_offset(world, N, push.sun.xyz, push.sun.w, 2.2);
    float4       clip = mul(push.light_view_proj, float4(p, 1.0));
    float2       uv   = mu_mad(clip.xy, MU_NDC_TO_UV, float2(0.5));
    float        ref  = clip.z - 0.0015;
    float        o    = push.sun_color.w;
    float4       lit  = mu_shadow_compare4(map.GatherRed(samp, uv + float2(-o, -o)), ref, 1.0)
                      + mu_shadow_compare4(map.GatherRed(samp, uv + float2( o, -o)), ref, 1.0)
                      + mu_shadow_compare4(map.GatherRed(samp, uv + float2(-o,  o)), ref, 1.0)
                      + mu_shadow_compare4(map.GatherRed(samp, uv + float2( o,  o)), ref, 1.0);
    return lerp(1.0, (lit.x + lit.y + lit.z + lit.w) * (1.0 / 16.0), mu_shadow_in_bounds(uv, clip.z));
}

[shader("fragment")]
SceneTargets fs_scene(SceneVaryings i, bool front : SV_IsFrontFace, uniform ScenePush push)
{
    Instance inst     = push.instances[i.instance];
    uint     mat_kind = uint(inst.base.a + 0.5);
    uint     style    = uint(push.sky_color.w + 0.5);
    float    time     = push.camera.w;
    float3   L        = mu_safe_normalize(push.sun.xyz);
    float3   V        = mu_safe_normalize(push.camera.xyz - i.world);
    float3   N        = mu_safe_normalize(i.normal) * select(front, 1.0, -1.0);
    float3   albedo   = inst.base.rgb;
    float3   tint     = inst.shade.rgb;
    float    gloss    = inst.shade.a;
    float    vis      = (mat_kind == 3u) ? 1.0 : shadow_vis(push, i.world, N);
    float3   sun_col  = push.sun_color.rgb * lerp(0.32, 1.0, vis);
    float3   color    = float3(0.0);

    if (mat_kind == 3u)
    {
        /* Luminous / emissive element */
        color = albedo * max(gloss, 1.5);
    }
    else if (mat_kind == 2u)
    {
        /* Illustrative coastal / stylized water */
        float2 flow  = i.world.xz * 1.4 + float2(time * 0.15, time * 0.09);
        float2 cells = mu_worley2_f1f2(flow + mu_value_noise2(flow * 0.6) * 0.5, 0.9);
        float  foam  = 1.0 - smoothstep(0.04, 0.11, mu_worley_edge(cells));
        float3 Nw    = normalize(N + float3(cells.x - 0.5, 0.0, cells.y - 0.5) * 0.10);
        float  depth_t = mu_saturate(length(i.world.xz) * 0.06);
        color = mu_coastal_water_shade(albedo, tint, push.sky_color.rgb, Nw, L, V, depth_t, foam * 0.45);
    }
    else if (mat_kind == 7u)
    {
        /* Turquoise-mint lagoon with crisp white shore-contour ripple rings */
        float  r      = length(i.world.xz);
        float  wobble = mu_value_noise2(i.world.xz * 0.65) * 0.55;
        float  ring_v = abs(frac((r + wobble) * 0.35 - time * 0.04) - 0.5) * 2.0;
        float  ring   = 1.0 - smoothstep(0.02, 0.07, ring_v);
        float3 water  = lerp(albedo, tint, mu_saturate(r * 0.07));
        float  fres   = mu_rim4(N, V) * 0.38;
        color = lerp(water, push.sky_color.rgb, fres) + float3(0.96, 0.99, 0.98) * (ring * 0.55);
    }
    else if (mat_kind == 8u)
    {
        /* Soft Stylized Water: Gerstner normal, depth gradient, caustics, shore foam, sun glints */
        float2 p2 = i.world.xz;
        float  nx = cos(p2.x * 1.15 + time * 1.8 + p2.y * 0.45) * 0.10 + sin(p2.y * 2.4 - time * 2.1) * 0.04;
        float  nz = -sin(p2.y * 1.45 - time * 1.45 + p2.x * 0.65) * 0.09 + cos(p2.x * 2.1 + time * 1.9) * 0.04;
        float2 flow = p2 * 0.85 + float2(time * 0.14, -time * 0.10);
        float2 c1 = mu_worley2_f1f2(flow + mu_value_noise2(flow * 0.7) * 0.45, 0.9);
        float  caustic = pow(1.0 - mu_saturate(mu_worley_edge(c1) * 1.6), 3.0);
        float3 Nw = normalize(float3(nx, 1.0, nz));
        float  depth_t = mu_saturate(length(p2) * 0.055 + 0.12 * sin(p2.x * 0.3));
        float3 shallow = albedo;
        float3 deep    = tint;
        float3 base_w  = lerp(shallow, deep, depth_t);
        float  fres    = pow(1.0 - mu_saturate(dot(Nw, V)), 3.2) * 0.52;
        float3 H       = mu_safe_normalize(L + V);
        float  spec    = pow(mu_saturate(dot(Nw, H)), 96.0) * 1.15;
        float  glint   = smoothstep(0.84, 0.96, mu_value_noise2(p2 * 3.8 + float2(time * 0.6, -time * 0.5))) * pow(mu_saturate(dot(Nw, H)), 24.0) * 0.9;
        float  shore_r = abs(frac(length(p2) * 0.24 - time * 0.08 + mu_value_noise2(p2 * 0.5) * 0.25) - 0.5) * 2.0;
        float  foam    = (1.0 - smoothstep(0.02, 0.09, shore_r)) * 0.32 + (1.0 - smoothstep(0.05, 0.14, mu_worley_edge(c1))) * 0.18;
        color = lerp(base_w + shallow * caustic * 0.28, push.sky_color.rgb * 1.06, fres);
        color = color * lerp(0.55, 1.0, vis) + push.sun_color.rgb * (spec + glint) + float3(0.95, 0.99, 1.0) * foam;
    }
    else if (mat_kind == 9u)
    {
        /* Infinite Stylized Landscape: layered meadow grass, sunlit ridge moss, cliff strata */
        float  mottle = mu_fbm4(i.world.xz * 0.18, 2.0, 0.5) * 0.5 + 0.5;
        float  slope  = smoothstep(0.70, 0.86, N.y);
        float3 meadow = lerp(albedo * 0.88, albedo * float3(1.16, 1.14, 0.78), mottle);
        float  ridge  = smoothstep(1.5, 5.5, i.world.y);
        meadow = lerp(meadow, albedo * float3(1.20, 1.22, 0.82), ridge * 0.45);
        float3 cliff  = tint * (0.85 + 0.30 * sin(i.world.y * 2.8 + mottle * 2.0));
        float3 mat_c  = lerp(cliff, meadow, slope);
        color = mu_soft_stylized_shade(mat_c, push.sky_color.rgb * 0.58, tint * 0.52, mat_c * 0.65, N, L, V, sun_col, 0.12, 0.44);
    }
    else if (mat_kind == 10u)
    {
        /* Stylized Wildflower / Blossom */
        float3 mat_c = lerp(albedo, float3(1.0, 0.92, 0.45), smoothstep(0.35, 0.75, 1.0 - length(i.local.xz) * 1.8));
        color = mu_soft_stylized_shade(mat_c, push.sky_color.rgb * 0.65, tint * 0.55, mat_c * 0.85, N, L, V, sun_col, 0.25, 0.55);
    }
    else if (mat_kind == 11u)
    {
        /* Stylized Snow: soft wrap shading, cool blue shadows, SSS rim & micro-sparkle */
        float3 H = mu_safe_normalize(L + V);
        float  spark_cell = mu_value_noise2(floor(i.world.xz * 26.0 + i.world.y * 12.0));
        float  sparkle = smoothstep(0.87, 0.98, spark_cell) * pow(mu_saturate(dot(N, H)), 14.0) * 1.35;
        float  rim = mu_rim4(N, V) * 0.35;
        color = mu_soft_stylized_shade(albedo, push.sky_color.rgb * 0.78, tint, float3(0.86, 0.94, 1.0), N, L, V, sun_col, 0.22, 0.60);
        color += push.sun_color.rgb * (sparkle + rim * 0.45);
    }
    else if (mat_kind == 12u)
    {
        /* Snow-laden Evergreen Pine: procedural snow accumulation on upward surfaces */
        float  n_acc = mu_value_noise2(i.world.xz * 1.6) * 0.22;
        float  snow_m = smoothstep(0.34, 0.64, N.y + n_acc);
        float3 pine_c = mu_soft_stylized_shade(albedo, push.sky_color.rgb * 0.55, tint * 0.5, albedo * 0.45, N, L, V, sun_col, 0.14, 0.38);
        float3 snow_c = mu_soft_stylized_shade(float3(0.95, 0.97, 1.0), push.sky_color.rgb * 0.80, float3(0.55, 0.68, 0.88), float3(0.86, 0.94, 1.0), N, L, V, sun_col, 0.24, 0.58);
        color = lerp(pine_c, snow_c, snow_m);
    }
    else if (mat_kind == 13u)
    {
        /* Frozen Crystal Ice Pond */
        float2 cells = mu_worley2_f1f2(i.world.xz * 0.8, 0.9);
        float  crack = 1.0 - smoothstep(0.02, 0.08, mu_worley_edge(cells));
        float  fres  = mu_rim4(N, V) * 0.55;
        float3 H     = mu_safe_normalize(L + V);
        float  spec  = pow(mu_saturate(dot(N, H)), 72.0) * 0.85;
        float3 ice_c = lerp(albedo, tint, 0.35 + 0.35 * cells.x) + float3(0.85, 0.95, 1.0) * (crack * 0.22);
        color = lerp(ice_c, push.sky_color.rgb * 1.05, fres) * lerp(0.65, 1.0, vis) + push.sun_color.rgb * spec;
    }
    else if (mat_kind == 6u)
    {
        /* Cream-top / sage-side rounded stone ledge with soft moss transition */
        float  top_m = smoothstep(0.55, 0.78, N.y);
        float3 base  = lerp(tint, albedo, top_m);
        color = mu_soft_stylized_shade(base, push.sky_color.rgb * 0.62, tint * 0.55, base * 0.5, N, L, V, sun_col, 0.12, 0.48);
    }
    else if (mat_kind == 5u)
    {
        /* Spotted mushroom (cream stem below local.y 0.58, polka-dot cap above) */
        float  is_cap = smoothstep(0.56, 0.62, i.local.y);
        float3 p      = i.local * 4.4;
        float3 cell   = floor(p);
        float3 rnd    = mu_hash3_u3(uint3(int3(cell) + int3(64, 64, 64)));
        float3 ctr    = cell + 0.5 + (rnd - 0.5) * 0.36;
        float  d_spot = length(p - ctr);
        float  spot   = smoothstep(0.34, 0.26, d_spot) * step(0.35, rnd.x);
        float3 cap_c  = lerp(albedo, float3(0.97, 0.95, 0.90), spot);
        float3 mat_c  = lerp(float3(0.95, 0.90, 0.78), cap_c, is_cap);
        color = mu_soft_stylized_shade(mat_c, push.sky_color.rgb * 0.60, tint * 0.55, mat_c * 0.75, N, L, V, sun_col, 0.22, 0.48);
    }
    else if (style == STYLE_MUSHROOM)
    {
        /* Soft Stylized Mushroom Diorama: creamy wrap + SSS + subtle AO */
        float ao = lerp(0.70, 1.0, inst.extra.z);
        color = mu_soft_stylized_shade(albedo, push.sky_color.rgb * 0.62, tint * 0.56, albedo * 0.75, N, L, V, sun_col, max(gloss, 0.15), 0.50) * ao;
    }
    else if (style == STYLE_FANTASY)
    {
        if (mat_kind == 4u) /* Jelly / Slime */
            color = mu_jelly_shade(albedo, tint, N, L, V, sun_col, push.sky_color.rgb, max(gloss, 0.85));
        else if (mat_kind == 1u)
        {
            float clump = smoothstep(-0.1, 0.25, mu_value_noise3(i.local * 2.5));
            color = mu_nature_foliage_shade(albedo, albedo * float3(1.25, 1.22, 0.72), tint, N, L, V, sun_col, clump);
        }
        else
            color = mu_soft_stylized_shade(albedo, push.sky_color.rgb * 0.55, tint * 0.45, albedo * 0.8, N, L, V, sun_col, gloss * 0.4, 0.35);
    }
    else if (style == STYLE_ATMOS)
    {
        float ndl  = dot(N, L);
        float diff = mu_wrap_lambert(ndl, 0.35) * lerp(0.35, 1.0, vis);
        float rim  = mu_rim4(N, V) * (0.35 + 0.65 * mu_saturate(ndl * 0.5 + 0.5));
        color = albedo * (push.sky_color.rgb * 0.45 + push.sun_color.rgb * diff) + push.sun_color.rgb * (rim * 0.55);
    }
    else if (style == STYLE_NATURE)
    {
        if (mat_kind == 1u)
        {
            float clump = smoothstep(-0.15, 0.25, mu_value_noise3(i.local * 3.0));
            color = mu_nature_foliage_shade(albedo, albedo * float3(1.25, 1.18, 0.68), tint, N, L, V, sun_col, clump);
        }
        else
            color = mu_soft_stylized_shade(albedo, push.sky_color.rgb * 0.5, tint * 0.5, albedo * 0.4, N, L, V, sun_col, gloss * 0.25, 0.30);
    }
    else if (style == STYLE_PAINTERLY)
    {
        float mottle = mu_fbm4(i.world.xz * 0.8 + i.world.y * 0.4, 2.0, 0.5) * 0.5 + 0.5;
        color = mu_painterly_shade(albedo, tint, push.sky_color.rgb, N, L, V, sun_col, mottle, gloss * 0.35);
    }
    else if (style == STYLE_DIORAMA)
    {
        float3 top_c   = albedo * 1.08;
        float3 front_c = albedo * 0.88;
        float3 side_c  = tint;
        float  ao      = inst.extra.z * lerp(0.75, 1.0, vis);
        color = mu_diorama_shade(top_c, front_c, side_c, N, L, ao);
    }
    else if (style == STYLE_SOFT3D)
    {
        color = mu_soft_stylized_shade(albedo, push.sky_color.rgb * 0.60, tint * 0.50, albedo * 0.9, N, L, V, sun_col, max(gloss, 0.35), 0.50);
    }
    else /* STYLE_LIGNE */
    {
        float3 anorm = abs(N);
        float2 huv   = select(anorm.y > 0.6, i.world.xz, select(anorm.x > 0.6, i.world.zy, i.world.xy)) * 4.5;
        float  paper_t = mu_value_noise2(i.world.xz * 12.0) * 0.5 + 0.5;
        color = mu_ligne_claire_shade(albedo, tint, N, L, V, sun_col, huv, 0.65);
        color = lerp(color, mu_paper_shade(albedo, tint, N, L, sun_col, paper_t, 0.14), 0.30);
    }

    /* Atmospheric aerial perspective */
    if (push.fog_params.w > 0.0)
    {
        float dist = length(push.camera.xyz - i.world);
        color = mu_aerial_perspective(color, push.fog_params.rgb, dist, i.world.y, push.fog_params.w, 0.08);
    }

    float id_h = inst.extra.x;
    float3 id_rgb = float3(frac(id_h * 0.1031), frac(id_h * 0.1030), frac(id_h * 0.0973));
    SceneTargets o;
    o.color = float4(max(color, float3(0.0)), 1.0);
    o.aux   = float4(N, i.depth);
    o.id    = float4(id_rgb, inst.extra.y);
    return o;
}

[shader("vertex")]
ScreenVaryings vs_screen(uint vertex_id : SV_VertexID)
{
    ScreenVaryings o;
    o.uv   = mu_fullscreen_triangle_uv(vertex_id);
    o.clip = float4(mu_fullscreen_triangle_pos(vertex_id).xy, 0.0, 1.0);
    return o;
}

[shader("vertex")]
ScreenVaryings vs_sky(uint vertex_id : SV_VertexID)
{
    ScreenVaryings o;
    o.uv   = mu_fullscreen_triangle_uv(vertex_id);
    o.clip = float4(mu_fullscreen_triangle_pos(vertex_id).xy, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 fs_sky(ScreenVaryings i, uniform SkyPush push) : SV_Target0
{
    float2 ndc = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0);
    float4 wp  = mul(push.inv_view_proj, float4(ndc, 0.0, 1.0));
    float3 dir = normalize(wp.xyz / wp.w - push.camera.xyz);
    float3 col = mu_sky_minimal_gradient(dir, normalize(push.sun.xyz),
                                         push.zenith.rgb, push.mid_sky.rgb,
                                         push.horizon.rgb, push.sun_color.rgb);
    return float4(col, 1.0);
}

float3 tap_col(PostPush push, float2 uv, float2 off)
{
    return g_textures[NonUniformResourceIndex(push.color_map)].SampleLevel(
        g_samplers[NonUniformResourceIndex(push.linear_sampler)], uv + off * push.texel.xy, 0.0).rgb;
}

float3 down13(PostPush push, float2 uv, bool prefilter)
{
    float3 t[13];
    t[0]  = tap_col(push, uv, float2(-2,-2)); t[1]  = tap_col(push, uv, float2(0,-2)); t[2]  = tap_col(push, uv, float2(2,-2));
    t[3]  = tap_col(push, uv, float2(-2, 0)); t[4]  = tap_col(push, uv, float2(0, 0)); t[5]  = tap_col(push, uv, float2(2, 0));
    t[6]  = tap_col(push, uv, float2(-2, 2)); t[7]  = tap_col(push, uv, float2(0, 2)); t[8]  = tap_col(push, uv, float2(2, 2));
    t[9]  = tap_col(push, uv, float2(-1,-1)); t[10] = tap_col(push, uv, float2(1,-1));
    t[11] = tap_col(push, uv, float2(-1, 1)); t[12] = tap_col(push, uv, float2(1, 1));
    [ForceUnroll]
    for (int k = 0; k < 13; ++k)
        t[k] = select(prefilter, mu_karis_weight(mu_bloom_threshold(t[k], push.bloom_threshold, 0.5)), t[k]);
    return mu_bloom_downsample13(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11], t[12]);
}

[shader("fragment")] float4 fs_bloom_prefilter(ScreenVaryings i, uniform PostPush push) : SV_Target0 { return float4(down13(push, i.uv, true), 1.0); }
[shader("fragment")] float4 fs_bloom_down(ScreenVaryings i, uniform PostPush push) : SV_Target0 { return float4(down13(push, i.uv, false), 1.0); }
[shader("fragment")] float4 fs_bloom_up(ScreenVaryings i, uniform PostPush push) : SV_Target0
{
    return float4(mu_bloom_upsample9(tap_col(push, i.uv, float2(-1,-1)), tap_col(push, i.uv, float2(0,-1)), tap_col(push, i.uv, float2(1,-1)),
                                     tap_col(push, i.uv, float2(-1, 0)), tap_col(push, i.uv, float2(0, 0)), tap_col(push, i.uv, float2(1, 0)),
                                     tap_col(push, i.uv, float2(-1, 1)), tap_col(push, i.uv, float2(0, 1)), tap_col(push, i.uv, float2(1, 1))), 1.0);
}

[shader("fragment")]
float4 fs_dof_prep(ScreenVaryings i, uniform PostPush push) : SV_Target0
{
    SamplerState linear = g_samplers[NonUniformResourceIndex(push.linear_sampler)];
    Texture2D    col    = g_textures[NonUniformResourceIndex(push.color_map)];
    Texture2D    aux    = g_textures[NonUniformResourceIndex(push.aux_map)];
    float2       h      = push.texel.zw * 0.5;
    float3 c0 = col.SampleLevel(linear, i.uv + float2(-h.x,-h.y), 0.0).rgb;
    float3 c1 = col.SampleLevel(linear, i.uv + float2( h.x,-h.y), 0.0).rgb;
    float3 c2 = col.SampleLevel(linear, i.uv + float2(-h.x, h.y), 0.0).rgb;
    float3 c3 = col.SampleLevel(linear, i.uv + float2( h.x, h.y), 0.0).rgb;
    float  w0 = mu_dof_karis_weight(c0), w1 = mu_dof_karis_weight(c1);
    float  w2 = mu_dof_karis_weight(c2), w3 = mu_dof_karis_weight(c3);
    float3 avg = (c0*w0 + c1*w1 + c2*w2 + c3*w3) * mu_rcp(max(w0+w1+w2+w3, MU_EPS));
    float  d   = aux.SampleLevel(linear, i.uv, 0.0).w;
    return float4(avg, mu_dof_coc_band(d, push.dof.x, push.dof.y, push.dof.z));
}

[shader("fragment")]
float4 fs_dof_gather(ScreenVaryings i, uniform PostPush push) : SV_Target0
{
    return mu_dof_gather16_packed(g_textures[NonUniformResourceIndex(push.dof_map)],
                                  g_samplers[NonUniformResourceIndex(push.linear_sampler)],
                                  i.uv, push.texel.xy, push.dof.w, i.clip.xy);
}

[shader("fragment")]
float4 fs_composite(ScreenVaryings i, uniform PostPush push) : SV_Target0
{
    SamplerState linear  = g_samplers[NonUniformResourceIndex(push.linear_sampler)];
    Texture2D    aux_map = g_textures[NonUniformResourceIndex(push.aux_map)];
    Texture2D    id_map  = g_textures[NonUniformResourceIndex(push.id_map)];

    float3 sharp = g_textures[NonUniformResourceIndex(push.color_map)].SampleLevel(linear, i.uv, 0.0).rgb;
    float4 ac    = aux_map.SampleLevel(linear, i.uv, 0.0);
    float4 dof   = g_textures[NonUniformResourceIndex(push.dof_map)].SampleLevel(linear, i.uv, 0.0);
    float3 bloom = g_textures[NonUniformResourceIndex(push.bloom_map)].SampleLevel(linear, i.uv, 0.0).rgb;

    float  coc   = mu_dof_coc_band(ac.w, push.dof.x, push.dof.y, push.dof.z);
    float3 color = mu_dof_composite(sharp, dof, coc);

    if (push.ink.a > 0.001)
    {
        float2 reach = push.texel.zw * push.edges.x;
        float4 a00 = aux_map.SampleLevel(linear, i.uv + float2(-reach.x,-reach.y), 0.0);
        float4 a11 = aux_map.SampleLevel(linear, i.uv + float2( reach.x, reach.y), 0.0);
        float4 a01 = aux_map.SampleLevel(linear, i.uv + float2(-reach.x, reach.y), 0.0);
        float4 a10 = aux_map.SampleLevel(linear, i.uv + float2( reach.x,-reach.y), 0.0);
        float4 id00 = id_map.SampleLevel(linear, i.uv + float2(-reach.x,-reach.y), 0.0);
        float4 id11 = id_map.SampleLevel(linear, i.uv + float2( reach.x, reach.y), 0.0);
        float4 id01 = id_map.SampleLevel(linear, i.uv + float2(-reach.x, reach.y), 0.0);
        float4 id10 = id_map.SampleLevel(linear, i.uv + float2( reach.x,-reach.y), 0.0);
        float4 idc  = id_map.SampleLevel(linear, i.uv, 0.0);
        float  weight = idc.a;
        weight = select(a00.w < ac.w, id00.a, weight);
        weight = select(a11.w < ac.w, id11.a, weight);
        weight = select(a01.w < ac.w, id01.a, weight);
        weight = select(a10.w < ac.w, id10.a, weight);

        float dg = mu_edge_roberts_depth(a00.w, a11.w, a01.w, a10.w, ac.w, push.edges.y);
        float ig = mu_edge_roberts_id(id00.rgb, id11.rgb, id01.rgb, id10.rgb, push.edges.w);
        float ng = mu_edge_roberts_normal(a00.xyz, a11.xyz, a01.xyz, a10.xyz, push.edges.z) * lerp(0.25, 1.0, max(dg, ig));
        float ink = mu_saturate(max(max(dg, ng), ig)) * weight * push.ink.a * (1.0 - mu_saturate(abs(coc) * 0.7));
        color = lerp(color, push.ink.rgb + color * 0.08, ink);
    }

    color = color + bloom * push.grade.y;
    color = mu_tonemap_neutral(color * push.grade.x);
    color = mu_saturation(color, push.grade.z);
    color = mu_vignette(color, i.uv, push.grade.w, 0.35);
    if (push.paper_strength > 0.0)
    {
        float grain = mu_paper_grain(i.clip.xy, push.paper_strength);
        color *= 1.0 + grain * float3(1.0, 1.02, 1.06);
    }
    color = mu_linear_to_srgb(color);
    color = mu_dither_ign(color, i.clip.xy, 1.0 / 255.0);
    return float4(color, 1.0);
}
