#ifndef MUGFX_ANDROID_APP_H
#define MUGFX_ANDROID_APP_H

// Optional reusable NativeActivity lifecycle, surface/swapchain, touch input,
// APK asset loading, and app-private cache path helper for Android vk_mobile +
// fg_mobile applications. Compile optional/android_app.c (only on Android) or
// package with tools/android_apk.sh.

#include "fg_mobile.h"

#ifdef __ANDROID__

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <vulkan/vulkan_android.h>

#define MUGFX_LOGI(tag, ...) __android_log_print(ANDROID_LOG_INFO,  (tag), __VA_ARGS__)
#define MUGFX_LOGW(tag, ...) __android_log_print(ANDROID_LOG_WARN,  (tag), __VA_ARGS__)
#define MUGFX_LOGE(tag, ...) __android_log_print(ANDROID_LOG_ERROR, (tag), __VA_ARGS__)

#define MUGFX_MAX_TOUCHES 8

typedef struct MugfxTouch {
    int32_t id;
    float   x, y;
    float   dx, dy;
    bool    down;
    bool    pressed;
    bool    released;
} MugfxTouch;

typedef struct MugfxAndroidInput {
    MugfxTouch touches[MUGFX_MAX_TOUCHES];
    uint32_t   touch_count;
    bool       back_pressed;
} MugfxAndroidInput;

typedef struct MugfxAndroidApp MugfxAndroidApp;

typedef void (*MugfxAndroidHookFn)(MugfxAndroidApp *ctx);

struct MugfxAndroidApp {
    struct android_app *native;
    Gpu                *gpu;
    Fg                 *fg;
    VkSurfaceKHR        surface;
    GpuDesc             gpu_desc;

    uint32_t            width, height;
    uint32_t            frames;
    bool                ready;       // true when Vulkan device + surface are live
    bool                focused;
    bool                paused;

    MugfxAndroidInput   input;
    void               *user;
    MugfxAndroidHookFn  on_gpu_ready;    // called once after first Gpu+Fg creation
    MugfxAndroidHookFn  on_surface_lost; // called before gpu_suspend() on TERM_WINDOW/shutdown
    MugfxAndroidHookFn  on_resize;       // called after gpu_resize()
};

// Initialize lifecycle context and install appCmd / input handlers on native_app.
// gpu_desc may be NULL (uses sensible defaults: vsync=true, async frames=true,
// validation enabled if ENABLE_VALIDATION is defined).
void mugfx_android_init(MugfxAndroidApp *ctx, struct android_app *native_app, const GpuDesc *gpu_desc);

// Poll pending Android looper events, update touch deltas, handle surface
// creation/suspend/resize, and block cleanly while backgrounded without a window.
// Returns false when Android requests activity shutdown (app->destroyRequested).
bool mugfx_android_poll(MugfxAndroidApp *ctx);

// Tear down Fg, VkSurfaceKHR, and Gpu cleanly (call once after exiting loop).
void mugfx_android_shutdown(MugfxAndroidApp *ctx);

// Load a binary asset (such as precompiled .spv under assets/) into a malloc'd
// DataSpan. Free with mugfx_android_free_asset(). Returns SPAN_NIL on failure.
DataSpan mugfx_android_load_asset(struct android_app *app, const char *rel_path);
void     mugfx_android_free_asset(DataSpan asset);

// Convenience: load a SPIR-V shader asset directly into Gpu and free CPU bytes.
ShaderId mugfx_android_load_shader_asset(Gpu *g, struct android_app *app, const char *rel_path, StageFlags stage);

// Format an app-private filesystem path (<internalDataPath>/<filename>) safe for
// mugfx_cache_file_load()/save(). Returns false if internalDataPath is unavailable.
bool mugfx_android_internal_path(struct android_app *app, const char *filename, char *out, size_t out_cap);

#endif // __ANDROID__
#endif // MUGFX_ANDROID_APP_H
