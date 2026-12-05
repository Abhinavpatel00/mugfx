#include "vk_mobile.h"
#include "fg_mobile.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static DataSpan read_spv(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz > 0);
    rewind(f);
    void *buf = malloc((size_t)sz);
    assert(buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    return (DataSpan){ .data = buf, .size = (size_t)sz };
}

static void record_clear_pass(Pass *p, void *user) {
    Pipe pipe = *(Pipe *)user;
    bind_pipe(p, pipe);
    draw(p, SPAN_NIL, 3, 1);
}

static void record_compute_pass(Pass *p, void *user) {
    struct { ImageSub img; Range buf; } *ctx = user;
    bind_storage_image(p, ctx->img);
    bind_storage_buffer(p, ctx->buf);
    dispatch(p, SPAN_NIL, 4, 4, 1);
}

static void record_dead_pass(Pass *p, void *user) {
    (void)p;
    *(bool *)user = true;
}

int main(int argc, char **argv) {
    assert(argc == 4);
    Gpu *g = gpu_create(&(GpuDesc){ .enable_validation = true });
    assert(g);

    DataSpan vs_spv = read_spv(argv[1]);
    DataSpan fs_spv = read_spv(argv[2]);
    DataSpan cs_spv = read_spv(argv[3]);

    ShaderId vs = shader_load(g, &(ShaderDesc){ .code = vs_spv, .stage = STAGE_VERTEX, .entry = "main" });
    ShaderId fs = shader_load(g, &(ShaderDesc){ .code = fs_spv, .stage = STAGE_FRAGMENT, .entry = "main" });
    ShaderId cs = shader_load(g, &(ShaderDesc){ .code = cs_spv, .stage = STAGE_COMPUTE, .entry = "main" });
    assert(vs && fs && cs);

    Pipe gfx_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs, .fragment = fs,
        .format = { .color_count = 1, .colors = { FMT_RGBA8_UNORM } },
        .state = { .samples = SC_1, .write_mask = 0xF }
    });
    Pipe comp_pipe = pipe_create(g, &(PipeDesc){ .compute = cs });
    assert(HANDLE_VALID(gfx_pipe) && HANDLE_VALID(comp_pipe));

    // 1. Test explicit manual-barrier HAL path directly via vk_mobile.h
    Image manual_img = image_create(g, &(ImageDesc){
        .width = 4, .height = 4, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC
    });
    assert(HANDLE_VALID(manual_img));
    GpuCmd *cmd = gpu_cmd_begin(g);
    assert(cmd);
    VkImageMemoryBarrier2 pre = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = gpu_raw_image(g, manual_img),
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    gpu_cmd_barrier(cmd, &(VkDependencyInfo){
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &pre
    });
    Pass *gp = gpu_cmd_begin_graphics(cmd, &(GpuRenderPassDesc){
        .width = 4, .height = 4, .color_count = 1,
        .colors = { { .image = SUB(manual_img), .load = VM_CLEAR, .store = VM_STORE,
                      .initial_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      .final_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      .clear = { 0.25f, 0.5f, 0.75f, 1.0f } } }
    });
    assert(gp);
    bind_pipe(gp, gfx_pipe);
    draw(gp, SPAN_NIL, 3, 1);
    gpu_cmd_end_graphics(cmd, gp);
    assert(gpu_cmd_end_and_submit(g, cmd));

    // 2. Test fg_mobile.h frame graph: dead pass culling + graphics + compute
    Image out_img = image_create(g, &(ImageDesc){
        .width = 4, .height = 4, .format = FMT_RGBA8_UNORM,
        .usage = IMG_STORAGE | IMG_XFER_SRC
    });
    Buffer out_buf = buffer_device(g, 64);
    assert(HANDLE_VALID(out_img) && HANDLE_VALID(out_buf));

    Fg *fg = fg_create(g);
    assert(fg);
    FgStats stats = {0};
    for (int f = 0; f < 2; ++f) {
        fg_begin(fg);

        FgImage dead_img = fg_transient_image(fg, &(ImageDesc){
            .width = 4, .height = 4, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED
        });
        FgImage fg_color = fg_transient_image(fg, &(ImageDesc){
            .width = 4, .height = 4, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED
        });
        FgImage fg_out_img = fg_import_image(fg, out_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgBuffer fg_out_buf = fg_import_buffer(fg, out_buf, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0);

        bool dead_ran = false;
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "dead_pass", .graphics = true, .width = 4, .height = 4,
            .color_count = 1,
            .colors = { { .image = dead_img, .load = VM_CLEAR, .clear = { 1, 0, 0, 1 } } },
            .record = record_dead_pass, .user = &dead_ran
        }));
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "clear_pass", .graphics = true, .width = 4, .height = 4,
            .color_count = 1,
            .colors = { { .image = fg_color, .load = VM_CLEAR, .clear = { 0, 1, 0, 1 } } },
            .record = record_clear_pass, .user = &gfx_pipe
        }));

        struct { ImageSub img; Range buf; } comp_ctx = {
            .img = SUB(out_img), .buf = RANGE_AT(out_buf, 0, 64)
        };
        assert(fg_add_pass(fg, &(FgPassDesc){
            .name = "compute_pass", .graphics = false, .compute_pipe = comp_pipe,
            .image_count = 2,
            .images = {
                { .image = fg_color, .access = FG_READ_SAMPLED, .stages = STAGE_COMPUTE },
                { .image = fg_out_img, .access = FG_WRITE_STORAGE, .stages = STAGE_COMPUTE }
            },
            .buffer_count = 1,
            .buffers = { { .buffer = fg_out_buf, .access = FG_WRITE_STORAGE, .stages = STAGE_COMPUTE } },
            .record = record_compute_pass, .user = &comp_ctx
        }));

        assert(fg_compile_and_execute(fg, &stats));
        assert(!dead_ran);
        assert(HANDLE_VALID(fg_image_handle(fg, fg_color)));
        assert(stats.passes_culled == 1 && stats.passes_submitted == 2);
        if (f > 0) assert(stats.transient_allocations == 0 && stats.transient_reuses >= 1);
    }
    printf("fg_mobile passed: submitted=%u culled=%u batches=%u img_barriers=%u buf_barriers=%u reuses=%u\n",
           stats.passes_submitted, stats.passes_culled, stats.barrier_batches,
           stats.image_barriers, stats.buffer_barriers, stats.transient_reuses);

    fg_destroy(fg);
    image_destroy(g, manual_img);
    image_destroy(g, out_img);
    buffer_destroy(g, out_buf);
    pipe_destroy(g, gfx_pipe);
    pipe_destroy(g, comp_pipe);
    assert(gpu_try_destroy(g));
    free((void *)vs_spv.data);
    free((void *)fs_spv.data);
    free((void *)cs_spv.data);
    return 0;
}
