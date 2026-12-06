#include "android_app.h"

#ifdef __ANDROID__

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "mugfx_android"

static void android_init_window(AndroidApp *app) {
    ANativeWindow *win = app->native ? app->native->window : NULL;
    if (!win) return;
    uint32_t w = (uint32_t)ANativeWindow_getWidth(win);
    uint32_t h = (uint32_t)ANativeWindow_getHeight(win);
    if (!w || !h) return;

    app->width  = w;
    app->height = h;
    bool first = (app->gpu == NULL);
    if (first) {
        GpuDesc d = app->gpu_desc;
        if (!d.name) d.name = "mugfx_android";
        d.width  = w;
        d.height = h;
        app->gpu = gpu_create(&d);
        if (!app->gpu) { LOGE(TAG, "gpu_create failed"); return; }
    }

    VkAndroidSurfaceCreateInfoKHR sci = {
        .sType  = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = win
    };
    if (vkCreateAndroidSurfaceKHR(gpu_raw_instance(app->gpu), &sci, NULL, &app->surface) != VK_SUCCESS) {
        LOGE(TAG, "vkCreateAndroidSurfaceKHR failed");
        return;
    }

    bool ok = first
        ? gpu_set_surface(app->gpu, app->surface)
        : gpu_resume(app->gpu, app->surface, w, h);
    if (!ok) {
        LOGE(TAG, "surface attach/resume failed: %s", gpu_error(app->gpu));
        vkDestroySurfaceKHR(gpu_raw_instance(app->gpu), app->surface, NULL);
        app->surface = VK_NULL_HANDLE;
        return;
    }

    if (!app->fg) {
        app->fg = fg_create(app->gpu);
        if (!app->fg) { LOGE(TAG, "fg_create failed"); return; }
    }
    app->ready = true;
}

static void android_term_window(AndroidApp *app) {
    if (app->ready && app->on_surface_lost)
        app->on_surface_lost(app);
    app->ready = false;
    if (app->gpu && app->surface) {
        gpu_suspend(app->gpu);
        vkDestroySurfaceKHR(gpu_raw_instance(app->gpu), app->surface, NULL);
        app->surface = VK_NULL_HANDLE;
    }
}

static void on_app_cmd(struct android_app *native, int32_t cmd) {
    AndroidApp *app = (AndroidApp *)native->userData;
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        android_init_window(app);
        break;
    case APP_CMD_TERM_WINDOW:
        android_term_window(app);
        break;
    case APP_CMD_WINDOW_RESIZED:
    case APP_CMD_CONFIG_CHANGED:
        if (app->ready && app->native->window) {
            uint32_t w = (uint32_t)ANativeWindow_getWidth(app->native->window);
            uint32_t h = (uint32_t)ANativeWindow_getHeight(app->native->window);
            if (w && h && (w != app->width || h != app->height)) {
                app->width  = w;
                app->height = h;
                if (gpu_resize(app->gpu, w, h) && app->on_resize)
                    app->on_resize(app);
            }
        }
        break;
    case APP_CMD_GAINED_FOCUS: app->focused = true;  break;
    case APP_CMD_LOST_FOCUS:   app->focused = false; break;
    case APP_CMD_RESUME:       app->paused  = false; break;
    case APP_CMD_PAUSE:        app->paused  = true;  break;
    default: break;
    }
}

static int32_t on_input_event(struct android_app *native, AInputEvent *ev) {
    AndroidApp *app = (AndroidApp *)native->userData;
    int32_t type = AInputEvent_getType(ev);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_DOWN &&
            AKeyEvent_getKeyCode(ev) == AKEYCODE_BACK) {
            app->input.back_pressed = true;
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
        for (uint32_t i = 0; i < APP_MAX_TOUCHES; ++i) {
            if (app->input.touches[i].down) {
                app->input.touches[i].down     = false;
                app->input.touches[i].released = true;
            }
        }
        app->input.touch_count = 0;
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
        for (uint32_t i = 0; i < APP_MAX_TOUCHES; ++i) {
            if ((app->input.touches[i].down || app->input.touches[i].released) && app->input.touches[i].id == id) {
                slot = (int32_t)i;
                break;
            }
            if (slot < 0 && !app->input.touches[i].down && !app->input.touches[i].released)
                slot = (int32_t)i;
        }
        if (slot < 0) continue;

        TouchPoint *t = &app->input.touches[slot];
        if (is_target && is_down) {
            *t = (TouchPoint){ .id = id, .x = x, .y = y, .down = true, .pressed = true };
        } else if (is_target && is_up) {
            t->dx += x - t->x; t->dy += y - t->y;
            t->x = x; t->y = y; t->down = false; t->released = true;
        } else if (t->down) {
            t->dx += x - t->x; t->dy += y - t->y;
            t->x = x; t->y = y;
        }
    }

    uint32_t active = 0;
    for (uint32_t i = 0; i < APP_MAX_TOUCHES; ++i)
        if (app->input.touches[i].down) ++active;
    app->input.touch_count = active;
    return 1;
}

bool app_start_desc(AndroidApp *app, struct android_app *native, const GpuDesc *desc) {
    assert(app && native);
    memset(app, 0, sizeof *app);
    app->native = native;
    app->gpu_desc = desc ? *desc : (GpuDesc){
        .name = "mugfx_android",
#ifdef ENABLE_VALIDATION
        .enable_validation = true,
#endif
        .vsync = true,
        .enable_async_frames = true,
    };
    native->userData     = app;
    native->onAppCmd     = on_app_cmd;
    native->onInputEvent = on_input_event;

    while (!app->ready && !native->destroyRequested) {
        int events = 0;
        struct android_poll_source *src = NULL;
        if (ALooper_pollOnce(-1, NULL, &events, (void **)&src) >= 0 && src)
            src->process(native, src);
    }
    return app->ready;
}

bool app_start(AndroidApp *app, struct android_app *native, const char *name) {
    GpuDesc desc = {
        .name = name ? name : "mugfx_android",
#ifdef ENABLE_VALIDATION
        .enable_validation = true,
#endif
        .vsync = true,
        .enable_async_frames = true,
    };
    return app_start_desc(app, native, &desc);
}

bool app_poll(AndroidApp *app) {
    assert(app && app->native);
    app->native->userData   = app;
    app->input.back_pressed = false;
    for (uint32_t i = 0; i < APP_MAX_TOUCHES; ++i) {
        app->input.touches[i].dx       = 0.0f;
        app->input.touches[i].dy       = 0.0f;
        app->input.touches[i].pressed  = false;
        app->input.touches[i].released = false;
    }

    int events = 0;
    struct android_poll_source *src = NULL;
    while (ALooper_pollOnce((app->ready && !app->paused) ? 0 : -1, NULL, &events, (void **)&src) >= 0) {
        if (src) src->process(app->native, src);
        if (app->native->destroyRequested) return false;
        if (!app->ready) break;
    }

    if (app->ready && app->native->window) {
        uint32_t w = (uint32_t)ANativeWindow_getWidth(app->native->window);
        uint32_t h = (uint32_t)ANativeWindow_getHeight(app->native->window);
        if (w && h && (w != app->width || h != app->height)) {
            app->width  = w;
            app->height = h;
            if (gpu_resize(app->gpu, w, h) && app->on_resize)
                app->on_resize(app);
        }
    }
    return !app->native->destroyRequested;
}

void app_quit(AndroidApp *app) {
    if (!app) return;
    android_term_window(app);
    if (app->fg)  { fg_destroy(app->fg);  app->fg  = NULL; }
    if (app->gpu) { gpu_destroy(app->gpu); app->gpu = NULL; }
}

DataSpan app_asset(struct android_app *native, const char *rel_path) {
    if (!native || !native->activity || !native->activity->assetManager || !rel_path) return SPAN_NIL;
    AAsset *asset = AAssetManager_open(native->activity->assetManager, rel_path, AASSET_MODE_BUFFER);
    if (!asset) { LOGE(TAG, "missing asset: %s", rel_path); return SPAN_NIL; }
    off64_t len = AAsset_getLength64(asset);
    if (len <= 0 || len > (off64_t)(256u * 1024u * 1024u)) { AAsset_close(asset); return SPAN_NIL; }
    void *buf = malloc((size_t)len);
    if (!buf) { AAsset_close(asset); return SPAN_NIL; }
    int64_t rd = AAsset_read(asset, buf, (size_t)len);
    AAsset_close(asset);
    if (rd != len) { free(buf); return SPAN_NIL; }
    return (DataSpan){ .data = buf, .size = (uint32_t)len };
}

void app_asset_free(DataSpan asset) {
    free((void *)asset.data);
}

ShaderId app_shader(Gpu *g, struct android_app *native, const char *rel_path, StageFlags stage) {
    DataSpan spv = app_asset(native, rel_path);
    if (!spv.data) return 0;
    ShaderId id = shader_load_code(g, spv, stage);
    free((void *)spv.data);
    return id;
}

bool app_data_path(struct android_app *native, const char *file, char *out, size_t out_cap) {
    if (!native || !native->activity || !native->activity->internalDataPath || !file || !out || !out_cap)
        return false;
    int n = snprintf(out, out_cap, "%s/%s", native->activity->internalDataPath, file);
    return n > 0 && (size_t)n < out_cap;
}

#endif // __ANDROID__
