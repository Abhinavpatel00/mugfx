#include "android_app.h"

#ifdef __ANDROID__

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "mugfx_android"

static void android_init_window(MugfxAndroidApp *ctx) {
    ANativeWindow *win = ctx->native ? ctx->native->window : NULL;
    if (!win) return;
    uint32_t w = (uint32_t)ANativeWindow_getWidth(win);
    uint32_t h = (uint32_t)ANativeWindow_getHeight(win);
    if (!w || !h) return;

    ctx->width  = w;
    ctx->height = h;
    bool first_init = (ctx->gpu == NULL);
    if (first_init) {
        GpuDesc d = ctx->gpu_desc;
        if (!d.name) d.name = "mugfx_android";
        d.width  = w;
        d.height = h;
        ctx->gpu = gpu_create(&d);
        if (!ctx->gpu) {
            MUGFX_LOGE(TAG, "gpu_create failed");
            return;
        }
    }

    VkAndroidSurfaceCreateInfoKHR sci = {
        .sType  = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = win
    };
    if (vkCreateAndroidSurfaceKHR(gpu_raw_instance(ctx->gpu), &sci, NULL, &ctx->surface) != VK_SUCCESS) {
        MUGFX_LOGE(TAG, "vkCreateAndroidSurfaceKHR failed");
        return;
    }

    bool ok = first_init
        ? gpu_set_surface(ctx->gpu, ctx->surface)
        : gpu_resume(ctx->gpu, ctx->surface, w, h);
    if (!ok) {
        MUGFX_LOGE(TAG, "surface attach/resume failed: %s", gpu_error(ctx->gpu));
        vkDestroySurfaceKHR(gpu_raw_instance(ctx->gpu), ctx->surface, NULL);
        ctx->surface = VK_NULL_HANDLE;
        return;
    }

    if (!ctx->fg) {
        ctx->fg = fg_create(ctx->gpu);
        if (!ctx->fg) {
            MUGFX_LOGE(TAG, "fg_create failed");
            return;
        }
    }

    ctx->ready = true;
    if (first_init && ctx->on_gpu_ready)
        ctx->on_gpu_ready(ctx);
}

static void android_term_window(MugfxAndroidApp *ctx) {
    if (ctx->ready && ctx->on_surface_lost)
        ctx->on_surface_lost(ctx);
    ctx->ready = false;
    if (ctx->gpu && ctx->surface) {
        gpu_suspend(ctx->gpu);
        vkDestroySurfaceKHR(gpu_raw_instance(ctx->gpu), ctx->surface, NULL);
        ctx->surface = VK_NULL_HANDLE;
    }
}

static void on_app_cmd(struct android_app *app, int32_t cmd) {
    MugfxAndroidApp *ctx = (MugfxAndroidApp *)app->userData;
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        android_init_window(ctx);
        break;
    case APP_CMD_TERM_WINDOW:
        android_term_window(ctx);
        break;
    case APP_CMD_WINDOW_RESIZED:
    case APP_CMD_CONFIG_CHANGED:
        if (ctx->ready && ctx->native->window) {
            uint32_t w = (uint32_t)ANativeWindow_getWidth(ctx->native->window);
            uint32_t h = (uint32_t)ANativeWindow_getHeight(ctx->native->window);
            if (w && h && (w != ctx->width || h != ctx->height)) {
                ctx->width  = w;
                ctx->height = h;
                if (gpu_resize(ctx->gpu, w, h) && ctx->on_resize)
                    ctx->on_resize(ctx);
            }
        }
        break;
    case APP_CMD_GAINED_FOCUS:
        ctx->focused = true;
        break;
    case APP_CMD_LOST_FOCUS:
        ctx->focused = false;
        break;
    case APP_CMD_RESUME:
        ctx->paused = false;
        break;
    case APP_CMD_PAUSE:
        ctx->paused = true;
        break;
    default:
        break;
    }
}

static int32_t on_input_event(struct android_app *app, AInputEvent *ev) {
    MugfxAndroidApp *ctx = (MugfxAndroidApp *)app->userData;
    int32_t type = AInputEvent_getType(ev);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_DOWN &&
            AKeyEvent_getKeyCode(ev) == AKEYCODE_BACK) {
            ctx->input.back_pressed = true;
            return 1;
        }
        return 0;
    }
    if (type != AINPUT_EVENT_TYPE_MOTION) return 0;

    int32_t action = AMotionEvent_getAction(ev);
    int32_t code   = action & AMOTION_EVENT_ACTION_MASK;
    int32_t pidx   = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    size_t  pcount = AMotionEvent_getPointerCount(ev);

    if (code == AMOTION_EVENT_ACTION_CANCEL) {
        for (uint32_t i = 0; i < MUGFX_MAX_TOUCHES; ++i) {
            if (ctx->input.touches[i].down) {
                ctx->input.touches[i].down     = false;
                ctx->input.touches[i].released = true;
            }
        }
        ctx->input.touch_count = 0;
        return 1;
    }

    for (size_t pi = 0; pi < pcount; ++pi) {
        int32_t id = AMotionEvent_getPointerId(ev, pi);
        float   x  = AMotionEvent_getX(ev, pi);
        float   y  = AMotionEvent_getY(ev, pi);
        bool is_target = ((int32_t)pi == pidx);
        bool is_down   = (code == AMOTION_EVENT_ACTION_DOWN || code == AMOTION_EVENT_ACTION_POINTER_DOWN);
        bool is_up     = (code == AMOTION_EVENT_ACTION_UP   || code == AMOTION_EVENT_ACTION_POINTER_UP);

        int32_t slot = -1;
        for (uint32_t i = 0; i < MUGFX_MAX_TOUCHES; ++i) {
            if ((ctx->input.touches[i].down || ctx->input.touches[i].released) && ctx->input.touches[i].id == id) {
                slot = (int32_t)i;
                break;
            }
            if (slot < 0 && !ctx->input.touches[i].down && !ctx->input.touches[i].released)
                slot = (int32_t)i;
        }
        if (slot < 0) continue;

        MugfxTouch *t = &ctx->input.touches[slot];
        if (is_target && is_down) {
            *t = (MugfxTouch){ .id = id, .x = x, .y = y, .down = true, .pressed = true };
        } else if (is_target && is_up) {
            t->dx      += x - t->x;
            t->dy      += y - t->y;
            t->x        = x;
            t->y        = y;
            t->down     = false;
            t->released = true;
        } else if (t->down) {
            t->dx += x - t->x;
            t->dy += y - t->y;
            t->x   = x;
            t->y   = y;
        }
    }

    uint32_t active = 0;
    for (uint32_t i = 0; i < MUGFX_MAX_TOUCHES; ++i)
        if (ctx->input.touches[i].down) ++active;
    ctx->input.touch_count = active;
    return 1;
}

void mugfx_android_init(MugfxAndroidApp *ctx, struct android_app *native_app, const GpuDesc *gpu_desc) {
    assert(ctx && native_app);
    memset(ctx, 0, sizeof *ctx);
    ctx->native = native_app;
    if (gpu_desc) {
        ctx->gpu_desc = *gpu_desc;
    } else {
        ctx->gpu_desc = (GpuDesc){
            .name = "mugfx_android",
#ifdef ENABLE_VALIDATION
            .enable_validation = true,
#endif
            .vsync               = true,
            .enable_async_frames = true,
        };
    }
    native_app->userData     = ctx;
    native_app->onAppCmd     = on_app_cmd;
    native_app->onInputEvent = on_input_event;
}

bool mugfx_android_poll(MugfxAndroidApp *ctx) {
    assert(ctx && ctx->native);
    ctx->input.back_pressed = false;
    for (uint32_t i = 0; i < MUGFX_MAX_TOUCHES; ++i) {
        ctx->input.touches[i].dx       = 0.0f;
        ctx->input.touches[i].dy       = 0.0f;
        ctx->input.touches[i].pressed  = false;
        ctx->input.touches[i].released = false;
    }

    int events = 0;
    struct android_poll_source *src = NULL;
    while (ALooper_pollOnce((ctx->ready && !ctx->paused) ? 0 : -1, NULL, &events, (void **)&src) >= 0) {
        if (src) src->process(ctx->native, src);
        if (ctx->native->destroyRequested) return false;
        if (!ctx->ready) break; // re-check loop timeout until surface becomes ready
    }

    if (ctx->ready && ctx->native->window) {
        uint32_t w = (uint32_t)ANativeWindow_getWidth(ctx->native->window);
        uint32_t h = (uint32_t)ANativeWindow_getHeight(ctx->native->window);
        if (w && h && (w != ctx->width || h != ctx->height)) {
            ctx->width  = w;
            ctx->height = h;
            if (gpu_resize(ctx->gpu, w, h) && ctx->on_resize)
                ctx->on_resize(ctx);
        }
    }
    return !ctx->native->destroyRequested;
}

void mugfx_android_shutdown(MugfxAndroidApp *ctx) {
    if (!ctx) return;
    android_term_window(ctx);
    if (ctx->fg)  { fg_destroy(ctx->fg);  ctx->fg  = NULL; }
    if (ctx->gpu) { gpu_destroy(ctx->gpu); ctx->gpu = NULL; }
}

DataSpan mugfx_android_load_asset(struct android_app *app, const char *rel_path) {
    if (!app || !app->activity || !app->activity->assetManager || !rel_path) return SPAN_NIL;
    AAsset *asset = AAssetManager_open(app->activity->assetManager, rel_path, AASSET_MODE_BUFFER);
    if (!asset) {
        MUGFX_LOGE(TAG, "missing asset: %s", rel_path);
        return SPAN_NIL;
    }
    off64_t len = AAsset_getLength64(asset);
    if (len <= 0 || len > (off64_t)(256u * 1024u * 1024u)) {
        AAsset_close(asset);
        return SPAN_NIL;
    }
    void *buf = malloc((size_t)len);
    if (!buf) {
        AAsset_close(asset);
        return SPAN_NIL;
    }
    int64_t rd = AAsset_read(asset, buf, (size_t)len);
    AAsset_close(asset);
    if (rd != len) {
        free(buf);
        return SPAN_NIL;
    }
    return (DataSpan){ .data = buf, .size = (uint32_t)len };
}

void mugfx_android_free_asset(DataSpan asset) {
    free((void *)asset.data);
}

ShaderId mugfx_android_load_shader_asset(Gpu *g, struct android_app *app, const char *rel_path, StageFlags stage) {
    DataSpan spv = mugfx_android_load_asset(app, rel_path);
    if (!spv.data) return 0;
    ShaderId id = shader_load_code(g, spv, stage);
    free((void *)spv.data);
    return id;
}

bool mugfx_android_internal_path(struct android_app *app, const char *filename, char *out, size_t out_cap) {
    if (!app || !app->activity || !app->activity->internalDataPath || !filename || !out || !out_cap)
        return false;
    int n = snprintf(out, out_cap, "%s/%s", app->activity->internalDataPath, filename);
    return n > 0 && (size_t)n < out_cap;
}

#endif // __ANDROID__
