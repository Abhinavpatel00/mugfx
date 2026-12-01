/* mui_platform.h -- the platform seam. Exactly ten operations; no window
 * system knowledge anywhere else in mui.
 *
 * Backends:
 *   mui_platform_glfw(struct GLFWwindow *)   desktop (X11/Wayland/Win32)
 *   mui_platform_android(struct android_app *)  NativeActivity, no dex
 *
 * vk_mobile does not own the window ("The API does not own your window"):
 * the backend produces the VkSurfaceKHR the app hands to gpu_set_surface().
 */
#ifndef MUI_PLATFORM_H
#define MUI_PLATFORM_H

#include "mui_types.h"

#include <vulkan/vulkan_core.h>

typedef struct MuiEvent MuiEvent;   /* mui_input.h */
typedef struct MuiCtx MuiCtx;
typedef struct Gpu Gpu;

typedef struct MuiPlatform {
    void *user;

    /* Pump pending events; return how many were written (0 = none).
     * Called from mui_new_frame; single-threaded. */
    uint32_t (*poll)(void *user, MuiEvent *out, uint32_t cap);

    /* VkSurfaceKHR for gpu_set_surface(); created against inst. */
    VkSurfaceKHR (*surface)(void *user, VkInstance inst);

    /* Physical pixel size of the drawable. */
    void (*drawable_size)(void *user, uint32_t *w, uint32_t *h);

    /* Density scale: px per dp (Android density, GLFW content scale). */
    float (*scale)(void *user);

    /* Display cutout / system bar insets in px. */
    MuiInsets (*insets)(void *user);

    /* Show/hide the IME (Android soft keyboard), caret rect in px as the
     * anchor hint. Backends without an IME no-op this. */
    void (*text_input)(void *user, bool visible, MuiRect caret_px);

    /* Clipboard: return false when unavailable. */
    bool (*clipboard_get)(void *user, char *buf, uint32_t cap);
    bool (*clipboard_set)(void *user, const char *text);

    /* Monotonic seconds (for animation dt fallback and gesture timing). */
    double (*time)(void *user);

    void (*shutdown)(void *user);

    /* Optional platform services (NULL on minimal backends). */
    const char *(*data_dir)(void *user);
    bool (*haptic)(void *user, int kind); /* 0 = subtle tick, 1 = confirm click */
    bool (*open_settings)(void *user, const char *action, const char *pkg);
} MuiPlatform;

/* Portable convenience wrappers (safe when optional callbacks are NULL). */
const char *mui_platform_data_dir(const MuiPlatform *plat);
bool mui_platform_haptic(const MuiPlatform *plat, int kind);
bool mui_platform_open_settings(const MuiPlatform *plat, const char *action, const char *pkg);

/* Load platform UI sans, bold, and optional monospace fallback fonts. */
void mui_load_system_fonts(MuiCtx *ui, uint16_t *out_mono);

/* Load/save vk_mobile pipeline cache blobs atomically into `dir/filename`. */
bool mui_pipeline_cache_load(const char *dir, const char *filename,
                             void **out_buf, size_t *out_sz);
bool mui_pipeline_cache_save(const char *dir, const char *filename, Gpu *gpu);

/* ------------------------------------------------------------ backends --- */

struct GLFWwindow;
struct android_app;

/* Desktop. Reads window size/scale/clipboard from GLFW; surface via
 * glfwCreateWindowSurface. */
MuiPlatform mui_platform_glfw(struct GLFWwindow *window);

/* Android NativeActivity (the standard vk_mobile lifecycle loop, factored out).
 * Ownership of the android_app stays with the app's android_main(). */
MuiPlatform mui_platform_android(struct android_app *app);

#endif /* MUI_PLATFORM_H */
