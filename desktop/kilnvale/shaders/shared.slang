/* desktop/kilnvale/shaders/shared.slang
 * Shared ABI extending desktop/shaders/shared.slang for After the Rain / Kilnvale.
 * SOURCE ONLY — not compiled to .spv in this environment (slangc not on PATH).
 */
#ifndef KILNVALE_SHARED_SLANG
#define KILNVALE_SHARED_SLANG

#include "../../shaders/shared.slang"
#include "../../../mu_lib/mu/shaders/common.slang"
#include "../../../mu_lib/mu/shaders/lighting.slang"
#include "../../../mu_lib/mu/shaders/post.slang"
#include "../../../mu_lib/mu/shaders/stylized.slang"

[[vk::binding(2, 0)]] RWTexture2D<float4> g_storage_images[];

/* 64 B creature / slime GPU record addressed by BDA from push constants (§4.2). */
struct SlimeGpu
{
    float4 pos_scale; /* xyz world pos, w radius */
    float4 squash;    /* x sy, y sx, z tilt, w yaw */
    float4 face;      /* x eye_open, y mouth_open, z cheek, w react */
    float4 color;     /* rgb body (linear), a emissive/glow */
};

/* 48 B virtual material entry (indexed by uint16 mat_id). */
struct GpuMaterial
{
    uint   albedo_tex;
    uint   detail_tex;
    uint   profile; /* 0 matte, 1 foliage, 2 clearcoat/ceramic, 3 jelly/glass, 4 water */
    uint   flags;
    float4 p0;      /* x roughness, y coat_or_metal, z sss, w emissive */
    float4 base_lin;
    float4 shadow_tint;
};

/* 32 B GPU-driven cull item. */
struct CullItem
{
    float4 sphere_xyz_r;
    uint   mesh_bucket;
    uint   mat_id;
    uint   flags;
    uint   xform_id;
};

/* 32 B punctual light record for Clustered Forward+. */
struct GpuLight
{
    float4 pos_radius;
    float4 color_kind; /* rgb linear radiance, w kind */
};

struct DrawIndexedIndirectCmd
{
    uint index_count;
    uint instance_count;
    uint first_index;
    int  vertex_offset;
    uint first_instance;
};

#endif
