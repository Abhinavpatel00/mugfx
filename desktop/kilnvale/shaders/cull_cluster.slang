/* desktop/kilnvale/shaders/cull_cluster.slang
 * S1: GPU-driven frustum + reverse-Z Hi-Z culling.
 * S2: Logarithmic 16x9x24 Clustered Forward+ light binning.
 * SOURCE ONLY — requires slangc to compile to SPIR-V.
 */
#include "shared.slang"

struct CullPush
{
    float4x4 prev_vp;
    float4   planes[6];
    uint64_t items_addr;
    uint64_t cmds_addr;
    uint64_t vis_addr;
    uint64_t bucket_base_addr;
    uint     item_count;
    uint     hiz_tex_id;
    uint     sampler_id;
    uint     use_hiz;
};

[[vk::push_constant]] CullPush pc_cull;

bool sphere_in_frustum(float4 s, float4 planes[6])
{
    [unroll]
    for (uint i = 0u; i < 6u; ++i)
    {
        if (dot(planes[i].xyz, s.xyz) + planes[i].w < -s.w) return false;
    }
    return true;
}

bool sphere_occluded_hiz_revz(float4 s, float4x4 vp, uint tex_id, uint smp_id)
{
    float4 clip = mul(vp, float4(s.xyz, 1.0));
    if (clip.w <= s.w) return false;
    float2 ndc = clip.xy / clip.w;
    float2 uv  = ndc * float2(0.5, -0.5) + 0.5;
    float  z_front = saturate((clip.z + s.w * 0.5) / clip.w);
    float  hiz_z   = g_textures[tex_id].SampleLevel(g_samplers[smp_id], uv, 2.0).r;
    return z_front < hiz_z; /* reverse-Z: smaller depth is farther */
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_cull(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= pc_cull.item_count) return;
    CullItem *items = (CullItem *)pc_cull.items_addr;
    DrawIndexedIndirectCmd *cmds = (DrawIndexedIndirectCmd *)pc_cull.cmds_addr;
    uint *vis = (uint *)pc_cull.vis_addr;
    uint *bases = (uint *)pc_cull.bucket_base_addr;

    CullItem it = items[tid.x];
    if (!sphere_in_frustum(it.sphere_xyz_r, pc_cull.planes)) return;
    if (pc_cull.use_hiz != 0u && sphere_occluded_hiz_revz(it.sphere_xyz_r, pc_cull.prev_vp, pc_cull.hiz_tex_id, pc_cull.sampler_id))
        return;

    uint slot = 0u;
    InterlockedAdd(cmds[it.mesh_bucket].instance_count, 1u, slot);
    vis[bases[it.mesh_bucket] + slot] = tid.x;
}

struct ClusterPush
{
    float4x4 view;
    uint64_t lights_addr;
    uint64_t grid_addr;
    uint64_t indices_addr;
    uint     light_count;
    uint     tiles_x;
    uint     tiles_y;
    uint     z_slices;
    float    z_near;
    float    z_far;
    float    fov_y_tan;
    float    aspect;
};

[[vk::push_constant]] ClusterPush pc_cl;

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_cluster_cull(uint3 tid : SV_DispatchThreadID)
{
    uint total = pc_cl.tiles_x * pc_cl.tiles_y * pc_cl.z_slices;
    if (tid.x >= total) return;

    uint tx = tid.x % pc_cl.tiles_x;
    uint ty = (tid.x / pc_cl.tiles_x) % pc_cl.tiles_y;
    uint tz = tid.x / (pc_cl.tiles_x * pc_cl.tiles_y);

    float z0 = pc_cl.z_near * pow(pc_cl.z_far / pc_cl.z_near, (float)tz / (float)pc_cl.z_slices);
    float z1 = pc_cl.z_near * pow(pc_cl.z_far / pc_cl.z_near, (float)(tz + 1u) / (float)pc_cl.z_slices);
    float zm = 0.5 * (z0 + z1);

    float nx = ((float)tx + 0.5) / (float)pc_cl.tiles_x * 2.0 - 1.0;
    float ny = ((float)ty + 0.5) / (float)pc_cl.tiles_y * 2.0 - 1.0;
    float3 center = float3(nx * zm * pc_cl.fov_y_tan * pc_cl.aspect, -ny * zm * pc_cl.fov_y_tan, -zm);
    float  tile_r = length(float3(zm * pc_cl.fov_y_tan * pc_cl.aspect / pc_cl.tiles_x,
                                  zm * pc_cl.fov_y_tan / pc_cl.tiles_y,
                                  0.5 * (z1 - z0)));

    GpuLight *lights = (GpuLight *)pc_cl.lights_addr;
    uint2 *grid = (uint2 *)pc_cl.grid_addr;
    uint *indices = (uint *)pc_cl.indices_addr;

    uint base = tid.x * 32u;
    uint count = 0u;
    for (uint i = 0u; i < pc_cl.light_count && count < 32u; ++i)
    {
        float3 lv = mul(pc_cl.view, float4(lights[i].pos_radius.xyz, 1.0)).xyz;
        float  sum_r = tile_r + lights[i].pos_radius.w;
        float3 d = lv - center;
        if (dot(d, d) <= sum_r * sum_r)
        {
            indices[base + count] = i;
            count++;
        }
    }
    grid[tid.x] = uint2(base, count);
}
