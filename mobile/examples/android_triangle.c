#include "android_app.h"
#include "pipeline_cache_file.h"

#define TAG "vk_mobile_tri"

void android_main(struct android_app *native) {
    AndroidApp app = {0};
    if (!app_start(&app, native, "vk_mobile_tri")) return;

    char cache_path[512];
    if (app_data_path(native, "triangle_pipeline.bin", cache_path, sizeof cache_path))
        mugfx_cache_file_load(app.gpu, cache_path, 1);

    Pipe tri_pipe = pipe_gfx(app.gpu,
        app_shader(app.gpu, native, "shaders/triangle.vert.spv", STAGE_VERTEX),
        app_shader(app.gpu, native, "shaders/triangle.frag.spv", STAGE_FRAGMENT),
        frame_format(app.gpu));

    GpuInfo info = gpu_info(app.gpu);
    LOGI(TAG, "initialized on %s (%ux%u, fmt=%d)", info.name, app.width, app.height, (int)frame_format(app.gpu));

    while (app_poll(&app)) {
        if (!app_begin(&app)) continue;

        fg_begin(app.fg);
        FG_PASS(app.fg, p, .name = "triangle", .pipe = tri_pipe,
                .colors = { rt_clear(fg_swapchain(app.fg, frame_image(app.gpu)), 0.08f, 0.09f, 0.12f, 1.0f) }) {
            draw_n(p, 3);
        }

        FgStats stats = {0};
        if (!fg_execute(app.fg, &stats)) {
            LOGE(TAG, "fg_execute failed");
            break;
        }
        app_end(&app);

        if (app.frames == 1 || (app.frames % 60) == 0) {
            LOGI(TAG, "frame %u: passes=%u culled=%u batches=%u img_barriers=%u cache=%s",
                 app.frames, stats.passes_submitted, stats.passes_culled,
                 stats.barrier_batches, stats.image_barriers,
                 stats.plan_cache_hit ? "HIT" : "MISS");
        }
    }

    if (app.gpu) {
        if (app_data_path(native, "triangle_pipeline.bin", cache_path, sizeof cache_path))
            mugfx_cache_file_save(app.gpu, cache_path, 1);
        pipe_destroy(app.gpu, tri_pipe);
    }
    app_quit(&app);
}
