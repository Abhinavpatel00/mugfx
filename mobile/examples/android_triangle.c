#include "android_app.h"
#include "pipeline_cache_file.h"

#define TAG "vk_mobile_tri"

static void on_gpu_ready(MugfxAndroidApp *ctx) {
    Pipe *tri_pipe = (Pipe *)ctx->user;
    char cache_path[512];
    if (mugfx_android_internal_path(ctx->native, "triangle_pipeline.bin", cache_path, sizeof cache_path))
        mugfx_cache_file_load(ctx->gpu, cache_path, 1);

    ShaderId vs = mugfx_android_load_shader_asset(ctx->gpu, ctx->native, "shaders/triangle.vert.spv", STAGE_VERTEX);
    ShaderId fs = mugfx_android_load_shader_asset(ctx->gpu, ctx->native, "shaders/triangle.frag.spv", STAGE_FRAGMENT);
    *tri_pipe = pipe_create(ctx->gpu, &(PipeDesc){
        .vertex   = vs,
        .fragment = fs,
        .format   = { .color_count = 1, .colors = { frame_format(ctx->gpu) } },
        .state    = draw_state_opaque(SC_1, CULL_NONE),
    });
    GpuInfo info = gpu_info(ctx->gpu);
    MUGFX_LOGI(TAG, "initialized on %s (%ux%u, fmt=%d)", info.name, ctx->width, ctx->height, (int)frame_format(ctx->gpu));
}

void android_main(struct android_app *native_app) {
    Pipe tri_pipe = PIPE_NIL;
    MugfxAndroidApp ctx = {0};
    mugfx_android_init(&ctx, native_app, NULL);
    ctx.user         = &tri_pipe;
    ctx.on_gpu_ready = on_gpu_ready;

    while (mugfx_android_poll(&ctx)) {
        if (!ctx.ready || !HANDLE_VALID(tri_pipe)) continue;
        if (!frame_begin(ctx.gpu)) continue;

        fg_begin(ctx.fg);
        FgImage fg_swap = fg_import_swapchain(ctx.fg, frame_image(ctx.gpu));
        Pass *p = fg_pass(ctx.fg, &(FgPassDesc){
            .name   = "triangle",
            .pipe   = tri_pipe,
            .colors = { fg_attach_clear(fg_swap, 0.08f, 0.09f, 0.12f, 1.0f) },
        });
        draw(p, SPAN_NIL, 3, 1);
        pass_end(p);

        FgStats stats = {0};
        if (!fg_execute(ctx.fg, &stats)) {
            MUGFX_LOGE(TAG, "fg_execute failed");
            break;
        }
        frame_end(ctx.gpu);
        ++ctx.frames;
        if (ctx.frames == 1 || (ctx.frames % 60) == 0) {
            MUGFX_LOGI(TAG, "frame %u: passes=%u culled=%u batches=%u img_barriers=%u cache=%s",
                       ctx.frames, stats.passes_submitted, stats.passes_culled,
                       stats.barrier_batches, stats.image_barriers,
                       stats.plan_cache_hit ? "HIT" : "MISS");
        }
    }

    if (ctx.gpu) {
        char cache_path[512];
        if (mugfx_android_internal_path(native_app, "triangle_pipeline.bin", cache_path, sizeof cache_path))
            mugfx_cache_file_save(ctx.gpu, cache_path, 1);
        if (HANDLE_VALID(tri_pipe)) pipe_destroy(ctx.gpu, tri_pipe);
    }
    mugfx_android_shutdown(&ctx);
}
