#ifndef MUGFX_FALLBACK_SCREEN_H
#define MUGFX_FALLBACK_SCREEN_H

// Native fallback screen: a CPU-written RGBA frame with a message and
// Retry/Exit actions. Used when Vulkan, shader, asset or surface setup fails,
// so the player never sits in front of a black window. No Vulkan, no Java, no
// Android headers here, so the layout and hit-testing are unit-testable.
//
// Pixels are little-endian RGBA8888 packed as 0xAABBGGRR, the layout that
// ANativeWindow_lock(WINDOW_FORMAT_RGBA_8888) hands back on Android.

#include <stdint.h>

typedef enum FallbackAction {
    FALLBACK_NONE = 0,
    FALLBACK_RETRY,
    FALLBACK_EXIT
} FallbackAction;

// Title and detail are drawn uppercase; unknown characters render as '?'.
// detail is wrapped to the screen width. A NULL/empty title or detail is skipped.
void fallback_draw(uint32_t *pixels, int32_t width, int32_t height, int32_t stride_px,
                   const char *title, const char *detail);

// Touch position in window pixels. FALLBACK_NONE outside both buttons.
FallbackAction fallback_hit(int32_t width, int32_t height, float x, float y);

#endif // MUGFX_FALLBACK_SCREEN_H
