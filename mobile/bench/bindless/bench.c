// Headless bindless descriptor-cost benchmark for vk_mobile.
//
//   bench <shader-dir> [width] [height] [iters] [runs] [reps] [max-textures]
//
// Compares four ways to reach the same 8x8 RGBA8 texture data:
//
//   fixed     one statically bound sampled image (set 0 element 0)
//   uni       bindless array, dynamically uniform index (hoistable descriptor load)
//   nu_const  bindless array, compile-time constant index (array control)
//   nu        bindless array, non-uniform index (dependent descriptor load)
//
// All textures hold identical bytes, and every shader performs exactly the same
// number of textureLod calls with the same UVs. The only difference is how the
// descriptor is reached, so the timing delta is the descriptor cost.
//
// `nu` is swept over the number of live textures (1 .. max) to show the effect
// of the descriptor working set on the cache. `max-textures` must be a power of
// two: the shader uses a mask, not an integer modulo (Mali has no hardware
// integer divide, and a `%` inside the loop would measure the divide).

#include "vk_mobile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct PC {
    uint32_t iters, seed, count, sampler_index, width, height;
} PC;

typedef struct Variant {
    const char *name;
    Gpu        *g;
    Pipe        pipe;
    Buffer      out;
    uint64_t    out_bytes;
    Image       tex0;          // fixed path only
    Sampler     samp;
    uint32_t    sampler_index; // bindless path
    int         bindless;
} Variant;

enum {
    S_FIXED = 0, S_UNI, S_NUCONST, S_NU1, S_NU4, S_NU16, S_NU64, S_NUMAX, S_EMPTY, S_COUNT
};

static double best_ms[S_COUNT];

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static Image make_texture(Gpu *g) {
    uint8_t data[8 * 8 * 4];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            int i = (y * 8 + x) * 4;
            data[i + 0] = (uint8_t)(x * 32);
            data[i + 1] = (uint8_t)(y * 32);
            data[i + 2] = (uint8_t)((x ^ y) * 32);
            data[i + 3] = 255;
        }
    }
    return image_from_bytes(g, 8, 8, FMT_RGBA8_UNORM, data, sizeof data);
}

static double run_batch(Variant *v, uint32_t iters, uint32_t count,
                        uint32_t runs, uint32_t w, uint32_t h) {
    double t0 = now_ms();
    for (uint32_t r = 0; r < runs; ++r) {
        PassDesc d = {
            .name         = "bindless-bench",
            .kind         = PASS_COMPUTE,
            .pipe         = v->pipe,
            .buffers      = { use_storage_buffer(RANGE(v->out, v->out_bytes), ACC_WRITE, STAGE_COMPUTE) },
            .buffer_count = 1,
        };
        if (!v->bindless) {
            d.images[0]   = use_image(SUB(v->tex0), ACC_READ, IMAGE_SAMPLED, STAGE_COMPUTE);
            d.image_count = 1;
        }
        Pass *p = begin_pass(v->g, &d);
        if (!p) {
            fprintf(stderr, "%s: begin_pass failed: %s\n", v->name,
                    gpu_error(v->g) ? gpu_error(v->g) : "(unknown)");
            exit(1);
        }
        if (v->bindless) {
            bind_bindless_resources(p);
        } else {
            bind_sampled_image(p, SUB(v->tex0));
            bind_sampler(p, v->samp);
        }
        bind_storage_buffer(p, RANGE(v->out, v->out_bytes));
        PC pc = { iters, 0x12345678u, count, v->sampler_index, w, h };
        dispatch(p, BYTE_SPAN(pc), (w + 7) / 8, (h + 7) / 8, 1);
        end_pass(p);
    }
    gpu_wait_idle(v->g);
    return now_ms() - t0;
}

static void print_info(const char *tag, Gpu *g) {
    GpuInfo i = gpu_info(g);
    printf("%-8s %s  api %u.%u.%u  descriptor_indexing=%d\n", tag, i.name,
           VK_API_VERSION_MAJOR(i.vulkan_api_version),
           VK_API_VERSION_MINOR(i.vulkan_api_version),
           VK_API_VERSION_PATCH(i.vulkan_api_version),
           i.descriptor_indexing);
}

static void load_pipe(Variant *v, const char *dir, const char *spv) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, spv);
    ShaderId s = shader_load_path(v->g, path, STAGE_COMPUTE);
    if (!s) {
        fprintf(stderr, "%s: shader load failed (%s): %s\n", v->name, path,
                gpu_error(v->g) ? gpu_error(v->g) : "(unknown)");
        exit(1);
    }
    v->pipe = pipe_create(v->g, &(PipeDesc){ .name = v->name, .compute = s, .compute_entry = "main" });
    if (!HANDLE_VALID(v->pipe)) {
        fprintf(stderr, "%s: pipe_create failed: %s\n", v->name,
                gpu_error(v->g) ? gpu_error(v->g) : "(unknown)");
        exit(1);
    }
}

static void measure(int slot, Variant *v, uint32_t iters, uint32_t count,
                    uint32_t runs, uint32_t w, uint32_t h) {
    double ms = run_batch(v, iters, count, runs, w, h) / (double)runs;
    if (ms < best_ms[slot]) best_ms[slot] = ms;
}

static void report(const char *name, uint32_t count, uint32_t iters,
                   uint32_t w, uint32_t h, int slot) {
    double ms = best_ms[slot];
    double gsamples = (double)w * h * iters / (ms * 1e6);
    printf("%-8s %6u %12.3f %12.2f\n", name, count, ms, gsamples);
}

static void delta(const char *name, uint32_t count, int slot) {
    double d = best_ms[slot] - best_ms[S_FIXED];
    printf("  %-9s %6u  %+9.3f ms  (%+7.1f%%)\n", name, count, d,
           100.0 * d / best_ms[S_FIXED]);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/data/local/tmp/bindless";
    uint32_t w       = argc > 2 ? (uint32_t)atoi(argv[2]) : 512;
    uint32_t h       = argc > 3 ? (uint32_t)atoi(argv[3]) : 512;
    uint32_t iters   = argc > 4 ? (uint32_t)atoi(argv[4]) : 128;
    uint32_t runs    = argc > 5 ? (uint32_t)atoi(argv[5]) : 4;
    uint32_t reps    = argc > 6 ? (uint32_t)atoi(argv[6]) : 5;
    uint32_t max_tex = argc > 7 ? (uint32_t)atoi(argv[7]) : 256;

    if (!max_tex || (max_tex & (max_tex - 1))) {
        printf("max-textures must be a power of two (got %u)\n", max_tex);
        return 1;
    }
    for (int i = 0; i < S_COUNT; i++) best_ms[i] = 1e30;

    Gpu *gf = gpu_create(&(GpuDesc){ .width = w, .height = h });
    if (!gf) { printf("fixed gpu_create failed\n"); return 1; }

    Gpu *gb = gpu_create(&(GpuDesc){
        .width = w, .height = h,
        .bindless_sampled_image_count = max_tex + 1,
        .bindless_sampler_count = 8,
        .bindless_storage_image_count = 8,
    });
    if (!gb) {
        printf("bindless gpu_create failed: descriptor indexing unavailable\n");
        gpu_destroy(gf);
        return 1;
    }

    print_info("fixed", gf);
    print_info("bindless", gb);
    printf("config: %ux%u iters=%u runs=%u reps=%u max_textures=%u\n",
           w, h, iters, runs, reps, max_tex);

    uint64_t out_bytes = (uint64_t)w * h * 4;

    Variant fixed = {
        .name = "fixed", .g = gf, .bindless = 0,
        .out = buffer_device(gf, out_bytes), .out_bytes = out_bytes,
        .tex0 = make_texture(gf), .samp = sampler_linear_clamp(gf),
    };
    Variant uni = {
        .name = "uni", .g = gb, .bindless = 1,
        .out = buffer_device(gb, out_bytes), .out_bytes = out_bytes,
        .samp = sampler_linear_clamp(gb),
    };
    Variant nuc = {
        .name = "nu_const", .g = gb, .bindless = 1,
        .out = buffer_device(gb, out_bytes), .out_bytes = out_bytes,
        .samp = sampler_linear_clamp(gb),
    };
    Variant nu = {
        .name = "nu", .g = gb, .bindless = 1,
        .out = buffer_device(gb, out_bytes), .out_bytes = out_bytes,
        .samp = sampler_linear_clamp(gb),
    };

    if (!HANDLE_VALID(fixed.out) || !HANDLE_VALID(uni.out) ||
        !HANDLE_VALID(nuc.out) || !HANDLE_VALID(nu.out)) {
        printf("output buffer creation failed: %s\n", gpu_error(gb));
        return 1;
    }
    if (!HANDLE_VALID(fixed.tex0) || !HANDLE_VALID(fixed.samp) || !HANDLE_VALID(uni.samp)) {
        printf("fixed resources failed: %s\n", gpu_error(gf));
        return 1;
    }
    uni.sampler_index = sampler_id(gb, uni.samp);
    nuc.sampler_index = uni.sampler_index;
    nu.sampler_index  = uni.sampler_index;
    if (!uni.sampler_index) {
        printf("sampler_id failed: %s\n", gpu_error(gb));
        return 1;
    }

    // Identical 8x8 textures, one per bindless slot. The backend reserves slot 0.
    for (uint32_t i = 0; i < max_tex; ++i) {
        Image t = make_texture(gb);
        if (!HANDLE_VALID(t)) {
            printf("texture %u/%u failed: %s\n", i, max_tex, gpu_error(gb));
            return 1;
        }
    }

    load_pipe(&fixed, dir, "fixed.spv");
    load_pipe(&uni, dir, "uni.spv");
    load_pipe(&nuc, dir, "nu_const.spv");
    load_pipe(&nu, dir, "nu.spv");

    // Warm-up: pipeline caches, descriptor caches, clock ramp.
    run_batch(&fixed, iters, 1, 2, w, h);
    run_batch(&uni, iters, max_tex, 2, w, h);
    run_batch(&nuc, iters, 1, 2, w, h);
    run_batch(&nu, iters, max_tex, 2, w, h);

    for (uint32_t rep = 0; rep < reps; ++rep) {
        measure(S_FIXED,   &fixed, iters, 1, runs, w, h);
        measure(S_UNI,     &uni,   iters, max_tex, runs, w, h);
        measure(S_NUCONST, &nuc,   iters, 1, runs, w, h);
        measure(S_NU1,     &nu,    iters, 1, runs, w, h);
        measure(S_NU4,     &nu,    iters, 4, runs, w, h);
        measure(S_NU16,    &nu,    iters, 16, runs, w, h);
        measure(S_NU64,    &nu,    iters, 64, runs, w, h);
        measure(S_NUMAX,   &nu,    iters, max_tex, runs, w, h);
        measure(S_EMPTY,   &fixed, 0, 1, runs, w, h);
    }

    printf("\n%-10s %6s %12s %12s\n", "variant", "count", "ms/dispatch", "Gsamples/s");
    report("fixed", 1, iters, w, h, S_FIXED);
    report("uni", max_tex, iters, w, h, S_UNI);
    report("nu_const", 1, iters, w, h, S_NUCONST);
    report("nu", 1, iters, w, h, S_NU1);
    report("nu", 4, iters, w, h, S_NU4);
    report("nu", 16, iters, w, h, S_NU16);
    report("nu", 64, iters, w, h, S_NU64);
    report("nu", max_tex, iters, w, h, S_NUMAX);
    report("fixed-empty", 1, 0, w, h, S_EMPTY);

    printf("\ndelta vs fixed:\n");
    delta("uni", max_tex, S_UNI);
    delta("nu_const", 1, S_NUCONST);
    delta("nu", 1, S_NU1);
    delta("nu", 4, S_NU4);
    delta("nu", 16, S_NU16);
    delta("nu", 64, S_NU64);
    delta("nu", max_tex, S_NUMAX);

    gpu_destroy(gb);
    gpu_destroy(gf);
    return 0;
}
