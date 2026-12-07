// Device test for the native fallback screen. Build with -DFALLBACK_MODE=1 for a
// missing-shader failure (the app_shader path) or -DFALLBACK_MODE=2 for an
// explicit "Vulkan unavailable" message (the path taken when no device exists).
// Nothing is rendered with Vulkan after the failure: the screen is a CPU frame.

#include "android_app.h"

#define TAG "fallback_dev"

#ifndef FALLBACK_MODE
#define FALLBACK_MODE 1
#endif

void android_main(struct android_app *native) {
    AndroidApp app = {0};
    if (!app_start(&app, native, "fallback_dev")) return;
    LOGI(TAG, "gpu ready, requesting a failure in mode %d", FALLBACK_MODE);

#if FALLBACK_MODE == 1
    ShaderId vs = app_shader(app.gpu, native, "shaders/does_not_exist.vert.spv", STAGE_VERTEX);
    LOGI(TAG, "app_shader returned %u", vs);
    if (vs) return; // the fallback screen was dismissed with Retry and the file appeared
#else
    if (app_fallback(&app, "VULKAN UNAVAILABLE",
                     "This device did not provide a usable Vulkan device. Update Android or the GPU driver, then retry."))
        LOGI(TAG, "retry accepted, app is ready again");
#endif

    LOGI(TAG, "player left the fallback screen; exiting");
    app_quit(&app);
}
