#ifndef MUGFX_ANDROID_APP_H
#define MUGFX_ANDROID_APP_H

// Optional NativeActivity lifecycle, surface/swapchain, multi-touch input,
// APK asset loader, and app-private path helper for vk_mobile + fg_mobile.

#include "fg_mobile.h"

#ifdef __ANDROID__

#include <android/asset_manager.h>
#include <android/input.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <vulkan/vulkan_android.h>

#ifndef LOGI
#define LOGI(tag, ...) __android_log_print(ANDROID_LOG_INFO,  (tag), __VA_ARGS__)
#define LOGW(tag, ...) __android_log_print(ANDROID_LOG_WARN,  (tag), __VA_ARGS__)
#define LOGE(tag, ...) __android_log_print(ANDROID_LOG_ERROR, (tag), __VA_ARGS__)
#endif

#define APP_MAX_TOUCHES 8

typedef struct TouchPoint {
    int32_t id;
    float   x, y;
    float   dx, dy;
    bool    down, pressed, released;
} TouchPoint;

typedef struct AppInput {
    TouchPoint touches[APP_MAX_TOUCHES];
    uint32_t   touch_count;
    bool       back_pressed;
} AppInput;

typedef struct AndroidApp AndroidApp;
typedef void (*AppHookFn)(AndroidApp *app);

struct AndroidApp {
    struct android_app *native;
    Gpu                *gpu;
    Fg                 *fg;
    VkSurfaceKHR        surface;
    GpuDesc             gpu_desc;

    uint32_t            width, height;
    uint32_t            frames;
    bool                ready, focused, paused;
    bool                gpu_has_surface;  // a surface was attached once, so resume from now on
    bool                showing_fallback; // fallback screen owns the window
    bool                exit_requested;   // Exit was chosen on the fallback screen
    char                fail_title[48];
    char                fail_detail[192];

    AppInput            input;
    void               *user;
    AppHookFn           on_surface_lost; // optional before gpu_suspend()
    AppHookFn           on_resize;       // optional after gpu_resize()
};

// Initialize lifecycle handlers and pump until the first Vulkan window + Gpu + Fg
// are ready (returns false if activity is destroyed before opening a window).
bool app_start(AndroidApp *app, struct android_app *native, const char *name);
bool app_start_desc(AndroidApp *app, struct android_app *native, const GpuDesc *desc);

// Poll Android events, manage surface suspend/resume/resize, and block while
// backgrounded without a window. Returns false when destroyRequested is set.
bool app_poll(AndroidApp *app);

static inline bool app_begin(AndroidApp *app) {
    return app->ready && !app->exit_requested && frame_begin(app->gpu);
}
static inline void app_end(AndroidApp *app) {
    frame_end(app->gpu);
    ++app->frames;
}

// Native fallback screen: a plain CPU frame with a message and RETRY/EXIT, used
// when Vulkan, the surface, a shader or an asset cannot be set up, so nobody is
// left staring at a black screen. Blocks while the player decides. Returns true
// when Retry was pressed and Gpu/surface/frame-graph setup then succeeded, false
// when the player exits (the activity is finished and app_poll() returns false).
// title/detail may be NULL to reuse the reason already recorded by the last
// failed setup step. Call it for your own startup failures too.
bool app_fallback(AndroidApp *app, const char *title, const char *detail);

void app_quit(AndroidApp *app);

DataSpan app_asset(struct android_app *native, const char *rel_path);
// Same as app_asset, but keeps the fallback screen up with a Retry action while
// the file cannot be read. Returns SPAN_NIL when the player exits.
DataSpan app_asset_required(struct android_app *native, const char *rel_path);
void     app_asset_free(DataSpan asset);
ShaderId app_shader(Gpu *g, struct android_app *native, const char *rel_path, StageFlags stage);
bool     app_data_path(struct android_app *native, const char *file, char *out, size_t out_cap);

#endif // __ANDROID__
#endif // MUGFX_ANDROID_APP_H
