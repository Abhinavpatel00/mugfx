// Host test for the native fallback screen (no Vulkan, no device, no Android).
// Checks the layout, the hit targets, the wrap and the pixel output, and writes
// PPM images so the drawn screen can be inspected.

#include "fallback_screen.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 1080
#define H 2400

static int failures;

static void check(bool cond, const char *what) {
    if (!cond) { fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}

static bool pixel_is(uint32_t p, uint8_t r, uint8_t g, uint8_t b) {
    return (uint8_t)(p & 0xFF) == r && (uint8_t)((p >> 8) & 0xFF) == g && (uint8_t)((p >> 16) & 0xFF) == b;
}

static void write_ppm(const char *path, const uint32_t *px, int32_t w, int32_t h) {
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "FAIL: cannot write %s\n", path); ++failures; return; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int32_t i = 0; i < w * h; ++i) {
        unsigned char rgb[3] = { (unsigned char)(px[i] & 0xFF),
                                 (unsigned char)((px[i] >> 8) & 0xFF),
                                 (unsigned char)((px[i] >> 16) & 0xFF) };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static int32_t count_color(const uint32_t *px, int32_t n, uint8_t r, uint8_t g, uint8_t b) {
    int32_t c = 0;
    for (int32_t i = 0; i < n; ++i) c += pixel_is(px[i], r, g, b) ? 1 : 0;
    return c;
}

int main(void) {
    uint32_t *px = malloc((size_t)W * H * sizeof *px);
    if (!px) { fprintf(stderr, "FAIL: out of memory\n"); return 1; }
    memset(px, 0, (size_t)W * H * sizeof *px);

    fallback_draw(px, W, H, W, "GPU INIT FAILED",
                  "No usable Vulkan device was found on this phone. Update the graphics driver or try again.");
    write_ppm("build/fallback_screen.ppm", px, W, H);

    // Background everywhere except the panel/buttons/text.
    check(!pixel_is(px[0], 0, 0, 0), "background drawn (not left black)");
    check(count_color(px, W * H, 0x12, 0x16, 0x1B) > W * H / 5, "background covers the screen");
    check(count_color(px, W * H, 0x1B, 0x22, 0x2A) > W * H / 5, "message panel drawn");
    check(count_color(px, W * H, 0xF2, 0xF5, 0xF9) > 500, "title glyphs drawn");
    check(count_color(px, W * H, 0xA9, 0xB4, 0xC0) > 500, "detail + EXIT label drawn");
    check(count_color(px, W * H, 0x2F, 0x7D, 0x5B) > 1000, "RETRY button filled");
    // Verify button labels sit inside their own left/right halves (not overlapped at center).
    int32_t left_text = 0, right_text = 0;
    for (int32_t y = H - H / 4; y < H; ++y) {
        for (int32_t x = 0; x < W / 2; ++x)
            left_text += pixel_is(px[y * W + x], 0xEC, 0xFF, 0xF4) ? 1 : 0;
        for (int32_t x = W / 2; x < W; ++x)
            right_text += pixel_is(px[y * W + x], 0xA9, 0xB4, 0xC0) ? 1 : 0;
    }
    check(left_text > 500, "RETRY label drawn inside left button");
    check(right_text > 200, "EXIT label drawn inside right button");

    // Hit targets: button centres retry/exit, top of screen does nothing.
    FallbackAction a = fallback_hit(W, H, (float)(W / 4), (float)(H - H / 32));
    check(a == FALLBACK_RETRY, "left button centre is RETRY");
    a = fallback_hit(W, H, (float)(W - W / 4), (float)(H - H / 32));
    check(a == FALLBACK_EXIT, "right button centre is EXIT");
    check(fallback_hit(W, H, (float)(W / 2), (float)(H / 2)) == FALLBACK_NONE, "middle of screen is not a button");

    // Layout survives small, huge and degenerate sizes.
    for (int32_t w = 240; w <= 4096; w += 37) {
        int32_t h = w * 2;
        uint32_t *big = malloc((size_t)w * (size_t)h * sizeof *big);
        check(big != NULL, "alloc for size sweep");
        if (!big) break;
        fallback_draw(big, w, h, w, "SHADER LOAD FAILED", "shaders/triangle.vert.spv: missing from the APK");
        check(!pixel_is(big[0], 0, 0, 0), "background drawn at every size");
        // Both actions stay reachable at every size.
        FallbackAction r = fallback_hit(w, h, (float)(w / 4), (float)(h - h / 32));
        FallbackAction e = fallback_hit(w, h, (float)(w - w / 4), (float)(h - h / 32));
        check(r == FALLBACK_RETRY && e == FALLBACK_EXIT, "both actions hit at every size");
        free(big);
    }
    fallback_draw(NULL, W, H, W, "X", "Y");            // must not crash
    fallback_draw(px, W, H, W, NULL, NULL);            // empty message is fine

    free(px);
    if (failures) { fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    printf("fallback_screen: all checks passed; wrote build/fallback_screen.ppm\n");
    return 0;
}
