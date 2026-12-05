#include "fg_mobile.h"

#include <vulkan/vulkan_android.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "triangle_spv.inc"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "vk_mobile_tri", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "vk_mobile_tri", __VA_ARGS__)

typedef struct AppState {
    struct android_app *app;
    Gpu         *g;
    Fg          *fg;
    VkSurfaceKHR surface;
    Pipe         tri_pipe;
    uint32_t     width, height;
    uint32_t     frames;
    bool         has_window;
} AppState;

static void record_triangle(Pass *p, void *user) {
    Pipe pipe = *(const Pipe *)user;
    bind_pipe(p, pipe);
    draw(p, (DataSpan){0}, 3, 1);
}

static void init_window(AppState *s) {
    if (!s->app->window) return;
    uint32_t w = (uint32_t)ANativeWindow_getWidth(s->app->window);
    uint32_t h = (uint32_t)ANativeWindow_getHeight(s->app->window);
    if (!w || !h) return;
    s->width = w;
    s->height = h;

    if (!s->g) {
        s->g = gpu_create(&(GpuDesc){
            .name = "triangle_mobile",
            .width = w,
            .height = h,
#ifdef ENABLE_VALIDATION
            .enable_validation = true,
#endif
            .vsync = true,
            .enable_async_frames = true
        });
        if (!s->g) { LOGE("gpu_create failed"); return; }
    }

    VkAndroidSurfaceCreateInfoKHR sci = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = s->app->window
    };
    if (vkCreateAndroidSurfaceKHR(gpu_raw_instance(s->g), &sci, NULL, &s->surface) != VK_SUCCESS) {
        LOGE("vkCreateAndroidSurfaceKHR failed");
        return;
    }
    bool surface_ok = HANDLE_VALID(s->tri_pipe)
        ? gpu_resume(s->g, s->surface, w, h)
        : gpu_set_surface(s->g, s->surface);
    if (!surface_ok) {
        LOGE("surface attach failed");
        return;
    }

    if (!HANDLE_VALID(s->tri_pipe)) {
        ShaderId vs = shader_load(s->g, &(ShaderDesc){
            .code = { triangle_vert_spv, sizeof(triangle_vert_spv) },
            .stage = STAGE_VERTEX,
            .entry = "main"
        });
        ShaderId fs = shader_load(s->g, &(ShaderDesc){
            .code = { triangle_frag_spv, sizeof(triangle_frag_spv) },
            .stage = STAGE_FRAGMENT,
            .entry = "main"
        });
        s->tri_pipe = pipe_create(s->g, &(PipeDesc){
            .vertex = vs,
            .fragment = fs,
            .format = { .color_count = 1, .colors = { frame_format(s->g) } },
            .state = { .samples = SC_1, .write_mask = 0xF }
        });
        s->fg = fg_create(s->g);
        if (!HANDLE_VALID(s->tri_pipe) || !s->fg) {
            LOGE("pipeline or fg_create failed");
            return;
        }
        GpuInfo info = gpu_info(s->g);
        LOGI("initialized on %s (%ux%u, fmt=%d)", info.name, w, h, (int)frame_format(s->g));
    }
    s->has_window = true;
}

static void term_window(AppState *s) {
    s->has_window = false;
    if (s->g && s->surface) {
        gpu_suspend(s->g);
        vkDestroySurfaceKHR(gpu_raw_instance(s->g), s->surface, NULL);
        s->surface = VK_NULL_HANDLE;
    }
}

static void on_app_cmd(struct android_app *app, int32_t cmd) {
    AppState *s = (AppState *)app->userData;
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        init_window(s);
        break;
    case APP_CMD_TERM_WINDOW:
        term_window(s);
        break;
    case APP_CMD_WINDOW_RESIZED:
        if (s->has_window && s->app->window) {
            uint32_t w = (uint32_t)ANativeWindow_getWidth(s->app->window);
            uint32_t h = (uint32_t)ANativeWindow_getHeight(s->app->window);
            if (w && h && (w != s->width || h != s->height)) {
                s->width = w; s->height = h;
                gpu_resize(s->g, w, h);
            }
        }
        break;
    default:
        break;
    }
}

void android_main(struct android_app *app) {
    AppState s = { .app = app };
    app->userData = &s;
    app->onAppCmd = on_app_cmd;

    while (!app->destroyRequested) {
        int events = 0;
        struct android_poll_source *src = NULL;
        while (ALooper_pollOnce(s.has_window ? 0 : -1, NULL, &events, (void **)&src) >= 0) {
            if (src) src->process(app, src);
            if (app->destroyRequested) break;
        }
        if (app->destroyRequested || !s.has_window) continue;

        uint32_t w = (uint32_t)ANativeWindow_getWidth(app->window);
        uint32_t h = (uint32_t)ANativeWindow_getHeight(app->window);
        if (w && h && (w != s.width || h != s.height)) {
            s.width = w; s.height = h;
            gpu_resize(s.g, w, h);
        }

        if (!frame_begin(s.g)) continue;
        Image swap_img = frame_image(s.g);

        fg_begin(s.fg);
        FgImage fg_swap = fg_import_image(s.fg, swap_img,
                                          VK_IMAGE_LAYOUT_UNDEFINED,
                                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                          false);
        fg_add_pass(s.fg, &(FgPassDesc){
            .name = "triangle",
            .graphics = true,
            .width = s.width,
            .height = s.height,
            .color_count = 1,
            .colors = { {
                .image = fg_swap,
                .load = VM_CLEAR,
                .clear = { 0.08f, 0.09f, 0.12f, 1.0f }
            } },
            .record = record_triangle,
            .user = &s.tri_pipe,
            .has_side_effects = true
        });
        FgStats stats = {0};
        if (!fg_compile_and_execute(s.fg, &stats)) {
            LOGE("fg_compile_and_execute failed");
            break;
        }
        frame_end(s.g);
        ++s.frames;
        if (s.frames == 1 || (s.frames % 60) == 0) {
            LOGI("frame %u: passes=%u culled=%u batches=%u img_barriers=%u",
                 s.frames, stats.passes_submitted, stats.passes_culled,
                 stats.barrier_batches, stats.image_barriers);
        }
    }

    term_window(&s);
    if (s.fg) fg_destroy(s.fg);
    if (s.g && HANDLE_VALID(s.tri_pipe)) pipe_destroy(s.g, s.tri_pipe);
    if (s.g) gpu_destroy(s.g);
}
