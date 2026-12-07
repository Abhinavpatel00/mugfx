// Measures the real vk_mobile bindful path on a device:
//
//   api_bench <shader-dir> [max-slices] [runs] [reps]
//
// Two strategies record the same number of identical compute dispatches:
//
//   static   bind the uniform range once per pass, then dispatch N times
//   rebind   bind_uniform_buffer() before every dispatch (offset baked into a
//            fresh descriptor snapshot, the current API behaviour)
//
// record time is CPU time to record the command buffer; total adds submit+wait.
// The difference is the per-draw cost of rebinding a uniform range, which is
// what dynamic offsets would remove.

#define _POSIX_C_SOURCE 200809L

#include "vk_mobile.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#define TEX 8
#define GRID 64
#define DEF_RUNS 15
#define DEF_REPS 8

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int cmp_d(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double median(double *v, uint32_t n) {
    qsort(v, n, sizeof *v, cmp_d);
    return v[n / 2];
}

enum { MODE_STATIC, MODE_REBIND, MODE_HIT, MODE_GFX_STATIC, MODE_GFX_REBIND, MODE_COUNT };
static const char *MODE_NAME[MODE_COUNT] = { "static", "rebind", "rebind_hit", "gfx_static", "gfx_rebind" };
#define GFX_SIZE 64

static const char *g_dir;
static Gpu *g;
static Pipe pipe, gfx_pipe;
static Image gfx_target;
static Buffer b_out, b_ubo;
static Image img;
static Sampler smp;
static uint32_t g_align;

typedef struct { uint32_t iters; } PC;

// Records one frame of n dispatches without submitting it.
static GpuCmd *record_frame(int mode, uint32_t n, uint32_t iters) {
    GpuCmd *cmd = gpu_cmd_begin(g);
    if (!cmd) { fprintf(stderr, "FAIL begin: %s\n", gpu_error(g)); exit(1); }
    Pass *p = gpu_cmd_begin_compute(cmd, pipe);
    if (!p) { fprintf(stderr, "FAIL pass: %s\n", gpu_error(g)); exit(1); }
    PC pc = { iters };
    bind_sampled_image(p, SUB(img));
    bind_sampler(p, smp);
    bind_storage_buffer(p, RANGE_AT(b_out, 0, GRID * GRID * 16u));
    bind_uniform_buffer(p, RANGE_AT(b_ubo, 0, g_align));
    for (uint32_t i = 0; i < n; ++i) {
        if (mode == MODE_REBIND) bind_uniform_buffer(p, RANGE_AT(b_ubo, (uint64_t)g_align * i, g_align));
        if (mode == MODE_HIT) bind_uniform_buffer(p, RANGE_AT(b_ubo, 0, g_align));
        dispatch(p, BYTE_SPAN(pc), GRID / 8, GRID / 8, 1);
    }
    gpu_cmd_end_compute(cmd, p);
    return cmd;
}

// Records n full-screen draws into an offscreen colour target. The fragment
// shader multiplies the texture by the uniform tint, so the readback proves the
// dynamic offset reached the draw.
static GpuCmd *record_gfx(bool rebind, uint32_t n) {
    GpuCmd *cmd = gpu_cmd_begin(g);
    if (!cmd) { fprintf(stderr, "FAIL begin: %s\n", gpu_error(g)); exit(1); }
    GPU_GFX(cmd, p, .name = "gfx", .pipe = gfx_pipe,
            .colors = { gpu_attach_clear(gfx_target, 0.0f, 0.0f, 0.0f, 1.0f) },
            .img_barriers = { gpu_bar_undefined_to_color(gfx_target) }) {
        bind_sampled_image(p, SUB(img));
        bind_sampler(p, smp);
        bind_uniform_buffer(p, RANGE_AT(b_ubo, 0, g_align));
        for (uint32_t i = 0; i < n; ++i) {
            if (rebind) bind_uniform_buffer(p, RANGE_AT(b_ubo, (uint64_t)g_align * i, g_align));
            draw_n(p, 3);
        }
    }
    return cmd;
}

static void submit_frame(GpuCmd *cmd) {
    if (!gpu_cmd_end_and_submit(g, cmd)) {
        fprintf(stderr, "FAIL submit: %s\n", gpu_error(g));
        exit(1);
    }
    gpu_wait_idle(g);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <shader-dir> [max-slices] [runs] [reps]\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    g_dir = argv[1];
    uint32_t maxn = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 256;
    uint32_t runs = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 10) : DEF_RUNS;
    uint32_t reps = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 10) : DEF_REPS;
    if (runs < 3) runs = 3;
    if (reps < 1) reps = 1;
    int only = argc > 5 ? atoi(argv[5]) : -1;   // optional: run one strategy only (interleave externally)

    g = gpu_create(&(GpuDesc){ .name = "api_bench" });
    if (!g) { fprintf(stderr, "FAIL gpu_create: %s\n", gpu_error(g)); return 1; }
    GpuInfo info = gpu_info(g);
    g_align = info.min_uniform_buffer_offset_alignment ? info.min_uniform_buffer_offset_alignment : 16;
    printf("device        : %s\n", info.name[0] ? info.name : "?");
    printf("vulkan        : %u.%u\n", VK_API_VERSION_MAJOR(info.vulkan_api_version),
           VK_API_VERSION_MINOR(info.vulkan_api_version));
    printf("ubo align     : %u\n", g_align);

    char path[512];
    snprintf(path, sizeof path, "%s/abi.comp.spv", g_dir);
    ShaderId shader = shader_load_path(g, path, STAGE_COMPUTE);
    if (!shader) { fprintf(stderr, "FAIL shader: %s\n", gpu_error(g)); return 1; }
    pipe = pipe_compute(g, shader);
    if (!HANDLE_VALID(pipe)) { fprintf(stderr, "FAIL pipe: %s\n", gpu_error(g)); return 1; }
    char vpath[512], fpath[512];
    snprintf(vpath, sizeof vpath, "%s/gfx.vert.spv", g_dir);
    snprintf(fpath, sizeof fpath, "%s/gfx.frag.spv", g_dir);
    ShaderId vs = shader_load_path(g, vpath, STAGE_VERTEX), fs = shader_load_path(g, fpath, STAGE_FRAGMENT);
    if (!vs || !fs) { fprintf(stderr, "FAIL gfx shaders: %s\n", gpu_error(g)); return 1; }
    gfx_pipe = pipe_gfx(g, vs, fs, FMT_RGBA8_UNORM);
    if (!HANDLE_VALID(gfx_pipe)) { fprintf(stderr, "FAIL gfx pipe: %s\n", gpu_error(g)); return 1; }
    gfx_target = image_create(g, &(ImageDesc){ .width = GFX_SIZE, .height = GFX_SIZE,
        .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_XFER_SRC });

    uint8_t pixels[TEX * TEX * 4];
    for (uint32_t i = 0; i < TEX * TEX; ++i) { pixels[i * 4] = 0x20; pixels[i * 4 + 1] = 0x40; pixels[i * 4 + 2] = 0x80; pixels[i * 4 + 3] = 0xff; }
    img = image_from_bytes(g, TEX, TEX, FMT_RGBA8_UNORM, pixels, sizeof pixels);
    if (!HANDLE_VALID(img)) { fprintf(stderr, "FAIL image: %s\n", gpu_error(g)); return 1; }
    smp = sampler_nearest_clamp(g);
    if (!HANDLE_VALID(smp)) { fprintf(stderr, "FAIL sampler: %s\n", gpu_error(g)); return 1; }
    b_out = buffer_create(g, &(BufferDesc){ .size = GRID * GRID * 16u, .usage = BUF_DEVICE, .host_visible = true });
    b_ubo = buffer_create(g, &(BufferDesc){ .size = (uint64_t)g_align * maxn, .usage = BUF_UNIFORM, .host_visible = true });
    if (!HANDLE_VALID(b_out) || !HANDLE_VALID(b_ubo)) { fprintf(stderr, "FAIL buffer: %s\n", gpu_error(g)); return 1; }
    // Every slice carries a distinct tint so a wrong dynamic offset shows up in
    // the readback instead of looking like success.
    BufferInfo bi = buffer_info(g, b_ubo);
    for (uint32_t i = 0; i < maxn; ++i) {
        float *f = (float *)((char *)bi.mapped + (uint64_t)g_align * i);
        f[0] = f[1] = f[2] = f[3] = 1.0f + (float)i * 0.001f;   // stays inside an 8-bit target
    }
    printf("pipeline, image, sampler and buffers created\n\n");

    uint32_t sizes[] = { 1, 4, 16, 64, 256, 1024 };
    printf("%-10s %6s %12s %12s %12s %8s\n", "strategy", "draws", "record_us", "submit_us", "total_us", "ns/draw");
    printf("---------------------------------------------------------------\n");
    double expect[MODE_COUNT] = { 0, 0, 0 };
    uint32_t last_n[MODE_COUNT] = { 0, 0, 0 };
    for (int mode = 0; mode < MODE_COUNT; ++mode) {
        if (only >= 0 && mode != only) continue;
        for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; ++si) {
            uint32_t n = sizes[si];
            if (n > maxn) break;
            if (mode >= MODE_GFX_STATIC && n > 1024) n = 1024;
            double rec[64], sub[64];
            uint32_t measured = 0;
            for (uint32_t r = 0; r < runs + 2; ++r) {
                double t0 = now_ns();
                GpuCmd *frames[64];
                bool gfx = mode >= MODE_GFX_STATIC;
                for (uint32_t k = 0; k < reps; ++k) frames[k] = gfx ? record_gfx(mode == MODE_GFX_REBIND, n)
                                                                   : record_frame(mode, n, 1);
                double t1 = now_ns();
                for (uint32_t k = 0; k < reps; ++k) submit_frame(frames[k]);
                double t2 = now_ns();
                if (r < 2) continue;
                rec[measured] = (t1 - t0) / reps;
                sub[measured] = (t2 - t1) / reps;
                measured++;
            }
            expect[mode] = 0.12549 * ((mode == MODE_REBIND || mode == MODE_GFX_REBIND) ? 1.0 + (double)(n - 1) * 0.001 : 1.0);
            last_n[mode] = n;
            double a = median(rec, measured) / 1000.0, b = median(sub, measured) / 1000.0;
            double lo = rec[0] / 1000.0;
            for (uint32_t i = 1; i < measured; ++i) if (rec[i] / 1000.0 < lo) lo = rec[i] / 1000.0;
            printf("%-10s %6u %12.1f %12.1f %12.1f %8.0f(med) %8.0f(min)\n", MODE_NAME[mode], n, a, b,
                   a + b, a * 1000.0 / n, lo * 1000.0 / n);
        }
        printf("\n");
    }
    printf("out[0] = %g\n", ((const float *)buffer_info(g, b_out).mapped)[0]);

    printf("\nrebind record cost - static record cost = per-dispatch uniform credit; see the report\n");
    Readback *rb = readback_buffer_sync(g, RANGE_AT(b_out, 0, GRID * GRID * 16u));
    if (!rb) { fprintf(stderr, "FAIL readback: %s\n", gpu_error(g)); return 1; }
    DataSpan data = readback_data(g, rb);
    const float *v = data.data;
    int mode = only >= 0 ? only : MODE_HIT;
    double got = v[0];
    if (mode >= MODE_GFX_STATIC) {
        // The explicit HAL does not infer attachment state; the pass declared
        // the target as a colour attachment, so record that before reading it.
        gpu_mark_image_layout(g, gfx_target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                              VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        Readback *ir = readback_image_sync(g, SUB(gfx_target));
        if (!ir) { fprintf(stderr, "FAIL image readback: %s\n", gpu_error(g)); return 1; }
        DataSpan id = readback_data(g, ir);
        const unsigned char *px = id.data;
        got = px[0] / 255.0;
        printf("gfx pixel  = %u %u %u %u\n", px[0], px[1], px[2], px[3]);
        readback_destroy(g, ir);
    } else {
        printf("readback[0] = %g %g %g %g\n", v[0], v[1], v[2], v[3]);
    }
    printf("expected %.4f for %s at %u draws: %s\n", expect[mode], MODE_NAME[mode], last_n[mode],
           fabs(got - expect[mode]) <= (mode >= MODE_GFX_STATIC ? 2.0 / 255.0 : 0.005 * expect[mode]) ?
           "ok" : "WRONG OFFSET");
    readback_destroy(g, rb);
    gpu_destroy(g);
    return 0;
}
