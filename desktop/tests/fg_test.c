#include "../../mu_lib/mu/mu_macros.h"
#include "../../mu_lib/mu/mu_math.h"
#include "../fg.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

PUSH(FgTestPush,
    mu_mat4  view_proj;
    uint64_t instances;
    uint32_t vertex_offset;
    uint32_t index_offset;
    uint32_t texture_id;
    uint32_t sampler_id;
    uint32_t storage_id;
    float    time;
);

typedef struct FgComputeCtx {
    const Fg *fg;
    FgImage   dst;
    Image     raw_dst;
    uint32_t  w, h;
} FgComputeCtx;

typedef struct FgBlitCtx {
    const Fg *fg;
    Pipe      pipe;
    FgImage   src;
    Image     raw_src;
    uint32_t  samp_id;
} FgBlitCtx;

static void record_compute(Pass *p, void *user) {
    const FgComputeCtx *c = (const FgComputeCtx *)user;
    uint32_t sid = c->fg ? fg_storage_id(c->fg, c->dst) : image_storage_id(NULL, c->raw_dst);
    assert(sid != 0);
    FgTestPush push = { .storage_id = sid };
    dispatch(p, (DataSpan){ &push, sizeof push }, c->w / 8, c->h / 8, 1);
}

static void record_blit(Pass *p, void *user) {
    const FgBlitCtx *b = (const FgBlitCtx *)user;
    uint32_t tid = b->fg ? fg_sampled_id(b->fg, b->src) : b->raw_src.index;
    assert(tid != 0);
    FgTestPush push = { .texture_id = tid, .sampler_id = b->samp_id };
    bind_pipe(p, b->pipe);
    draw(p, (DataSpan){ &push, sizeof push }, 3, 1);
}

int main(void) {
    enum { W = 64, H = 64 };
    Gpu *g = gpu_create(&(GpuDesc){
        .name = "fg_test",
        .width = W,
        .height = H,
        .enable_validation = true
    });
    assert(g);

    ShaderId vs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "vs_fullscreen", .stage = STAGE_VERTEX });
    ShaderId fs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "fs_blit", .stage = STAGE_FRAGMENT });
    ShaderId cs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "cs_pattern", .stage = STAGE_COMPUTE });

    Pipe gfx_pipe = pipe_create(g, &(PipeDesc){ .vertex = vs, .fragment = fs });
    Pipe comp_pipe = pipe_create(g, &(PipeDesc){ .compute = cs });
    Sampler samp = sampler_create(g, &(SamplerDesc){ .min_filter = FILT_NEAREST, .mag_filter = FILT_NEAREST });
    uint32_t samp_id = sampler_id(g, samp);

    Image pat = image_create(g, &(ImageDesc){
        .name = "manual_pat", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
        .usage = IMG_STORAGE | IMG_SAMPLED
    });
    Image out_img = image_create(g, &(ImageDesc){
        .name = "manual_out", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED
    });

    /* 1. Test explicit manual-barrier HAL */
    GpuCmd *cmd = gpu_cmd_begin(g);
    assert(cmd);

    VkImageMemoryBarrier2 pre_comp = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        .srcAccessMask = 0,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = gpu_raw_image(g, pat),
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    gpu_cmd_barrier(cmd, &(VkDependencyInfo){
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &pre_comp
    });

    Pass *cp = gpu_cmd_begin_compute(cmd, comp_pipe);
    FgTestPush manual_cpush = { .storage_id = image_storage_id(g, pat) };
    dispatch(cp, (DataSpan){ &manual_cpush, sizeof manual_cpush }, W / 8, H / 8, 1);
    gpu_cmd_end_compute(cmd, cp);

    VkImageMemoryBarrier2 pre_gfx[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = gpu_raw_image(g, pat),
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
            .srcAccessMask = 0,
            .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = gpu_raw_image(g, out_img),
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
        }
    };
    gpu_cmd_barrier(cmd, &(VkDependencyInfo){
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 2, .pImageMemoryBarriers = pre_gfx
    });

    Pass *gp = gpu_cmd_begin_graphics(cmd, &(GpuRenderPassDesc){
        .name = "manual_blit",
        .width = W, .height = H,
        .color_count = 1,
        .colors = { {
            .image = SUB(out_img),
            .load = CLEAR,
            .store = STORE,
            .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .clear = { 0.0f, 0.0f, 0.0f, 1.0f }
        } }
    });
    FgTestPush manual_gpush = { .texture_id = image_sampled_id(g, pat), .sampler_id = samp_id };
    bind_pipe(gp, gfx_pipe);
    draw(gp, (DataSpan){ &manual_gpush, sizeof manual_gpush }, 3, 1);
    gpu_cmd_end_graphics(cmd, gp);

    assert(gpu_cmd_end_and_submit(g, cmd));

    /* 2. Test production desktop/fg.h: transient bindless IDs, dead-pass culling,
       intra-frame aliasing, and per-mip barriers across multiple frames */
    Fg *fg = fg_create(g);
    assert(fg);

    FgStats stats = {0};
    const ImageDesc alias_desc = {
        .name = "fg_alias", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
        .usage = IMG_STORAGE | IMG_SAMPLED | IMG_ATTACH
    };
    const ImageDesc mip_desc = {
        .name = "fg_mip", .width = W, .height = H, .mips = 2, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED
    };

    for (int f = 0; f < 3; ++f) {
        fg_begin(fg);

        FgImage fg_a    = fg_transient_image(fg, &alias_desc);
        FgImage fg_b    = fg_transient_image(fg, &alias_desc);
        FgImage fg_c    = fg_transient_image(fg, &alias_desc); /* aliases fg_a inside same frame! */
        FgImage fg_mip  = fg_transient_image(fg, &mip_desc);
        FgImage fg_dead = fg_transient_image(fg, &alias_desc);
        FgImage fg_out  = fg_import_image(fg, out_img,
                                          VK_IMAGE_LAYOUT_UNDEFINED,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          false);

        /* Pass 0: compute -> fg_a [passes 0..1] */
        FgComputeCtx ctx0 = { .fg = fg, .dst = fg_a, .w = W, .h = H };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "fg_compute_a", .graphics = false, .compute_pipe = comp_pipe,
            .images = { { .image = fg_a, .access = FG_WRITE_STORAGE, .stages = FG_STAGE_COMPUTE } },
            .image_count = 1, .record = record_compute, .user = &ctx0
        }));

        /* Pass 1: blit fg_a -> fg_b [passes 1..2] */
        FgBlitCtx ctx1 = { .fg = fg, .pipe = gfx_pipe, .src = fg_a, .samp_id = samp_id };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "fg_blit_b", .graphics = true, .width = W, .height = H,
            .color_count = 1, .colors = { { .image = fg_b, .load = CLEAR } },
            .images = { { .image = fg_a, .access = FG_READ_SAMPLED, .stages = FG_STAGE_FRAGMENT } },
            .image_count = 1, .record = record_blit, .user = &ctx1
        }));

        /* Pass 2: dead pass (never read -> culled) */
        FgBlitCtx dead_ctx = { .fg = fg, .pipe = gfx_pipe, .src = fg_b, .samp_id = samp_id };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "fg_dead", .graphics = true, .width = W, .height = H,
            .color_count = 1, .colors = { { .image = fg_dead, .load = CLEAR, .clear = { 1, 0, 0, 1 } } },
            .images = { { .image = fg_b, .access = FG_READ_SAMPLED, .stages = FG_STAGE_FRAGMENT } },
            .image_count = 1, .record = record_blit, .user = &dead_ctx
        }));

        /* Pass 3: blit fg_b -> fg_c [passes 3..4] (aliases fg_a whose lifetime ended at pass 1!) */
        FgBlitCtx ctx3 = { .fg = fg, .pipe = gfx_pipe, .src = fg_b, .samp_id = samp_id };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "fg_blit_c", .graphics = true, .width = W, .height = H,
            .color_count = 1, .colors = { { .image = fg_c, .load = CLEAR } },
            .images = { { .image = fg_b, .access = FG_READ_SAMPLED, .stages = FG_STAGE_FRAGMENT } },
            .image_count = 1, .record = record_blit, .user = &ctx3
        }));

        /* Pass 4: blit fg_c -> fg_mip mip 0 */
        FgBlitCtx ctx4 = { .fg = fg, .pipe = gfx_pipe, .src = fg_c, .samp_id = samp_id };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "fg_mip0", .graphics = true, .width = W, .height = H,
            .color_count = 1, .colors = { { .image = fg_mip, .mip = 0, .load = CLEAR } },
            .images = { { .image = fg_c, .access = FG_READ_SAMPLED, .stages = FG_STAGE_FRAGMENT } },
            .image_count = 1, .record = record_blit, .user = &ctx4
        }));

        /* Pass 5: downsample fg_mip mip 0 -> fg_mip mip 1 (per-mip tracking!) */
        FgBlitCtx ctx5 = { .fg = fg, .pipe = gfx_pipe, .src = fg_mip, .samp_id = samp_id };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "fg_mip1", .graphics = true, .width = W / 2, .height = H / 2,
            .color_count = 1, .colors = { { .image = fg_mip, .mip = 1, .load = CLEAR } },
            .images = { { .image = fg_mip, .access = FG_READ_SAMPLED, .stages = FG_STAGE_FRAGMENT, .mip = 0, .mip_count = 1 } },
            .image_count = 1, .record = record_blit, .user = &ctx5
        }));

        /* Pass 6: final blit fg_mip -> imported fg_out */
        FgBlitCtx ctx6 = { .fg = fg, .pipe = gfx_pipe, .src = fg_mip, .samp_id = samp_id };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "fg_final", .graphics = true, .width = W, .height = H,
            .color_count = 1, .colors = { { .image = fg_out, .load = CLEAR } },
            .images = { { .image = fg_mip, .access = FG_READ_SAMPLED, .stages = FG_STAGE_FRAGMENT, .mip = 1, .mip_count = 1 } },
            .image_count = 1, .record = record_blit, .user = &ctx6,
            .has_side_effects = true
        }));

        assert(fg_compile_and_execute(fg, &stats));
        assert(stats.passes_submitted == 6);
        assert(stats.passes_culled == 1);
        assert(stats.transient_reuses >= 1); /* intra-frame aliasing on frame 0, full pool reuse on frame 1+ */
    }

    printf("desktop fg_test passed: submitted=%u culled=%u batches=%u img_barriers=%u allocs=%u reuses=%u\n",
           stats.passes_submitted, stats.passes_culled, stats.barrier_batches,
           stats.image_barriers, stats.transient_allocations, stats.transient_reuses);

    fg_destroy(fg);
    image_destroy(g, out_img);
    image_destroy(g, pat);
    sampler_destroy(g, samp);
    pipe_destroy(g, gfx_pipe);
    pipe_destroy(g, comp_pipe);
    gpu_destroy(g);
    return 0;
}
