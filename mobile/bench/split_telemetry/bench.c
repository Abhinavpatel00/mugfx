#define _POSIX_C_SOURCE 200809L
#include "vk_mobile.h"
#include <assert.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint64_t time_ns(clockid_t clock) {
    struct timespec t;
    assert(clock_gettime(clock, &t) == 0);
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}

int main(int argc, char **argv) {
    assert(argc == 8);
    char *end;
    unsigned long count = strtoul(argv[4], &end, 10); assert(*argv[4] && !*end && count && count <= 1000000);
    unsigned long warm = strtoul(argv[5], &end, 10); assert(*argv[5] && !*end && warm <= 1000000);
    int telemetry = atoi(argv[6]), validation = atoi(argv[7]);
    assert((telemetry == 0 || telemetry == 1) && (validation == 0 || validation == 1));
    Gpu *g = gpu_create(&(GpuDesc){.enable_validation = validation != 0});
    if (!g) { fprintf(stderr, "gpu_create failed (Vulkan device, or validation layer when enabled)\n"); return 1; }
    GpuInfo info = gpu_info(g);
    if (!info.fragment_storage_writes) { fprintf(stderr, "SKIP: fragment storage writes unavailable\n"); gpu_destroy(g); return 77; }
    printf("device\t%s\t%u\n", info.name, info.vulkan_api_version);
    ShaderId vs = shader_load_path(g, argv[1], STAGE_VERTEX);
    ShaderId plain_fs = shader_load_path(g, argv[2], STAGE_FRAGMENT);
    ShaderId split_fs = shader_load_path(g, argv[3], STAGE_FRAGMENT);
    assert(vs && plain_fs && split_fs);
    DrawState state = draw_state_opaque(SC_1, CULL_NONE);
    PassFormat fmt = {.colors = {FMT_RGBA8_UNORM}, .color_count = 1};
    Pipe plain = pipe_create(g, &(PipeDesc){.vertex = vs, .fragment = plain_fs, .state = state, .format = fmt});
    Pipe split = pipe_create(g, &(PipeDesc){.vertex = vs, .fragment = split_fs, .state = state, .format = fmt});
    assert(HANDLE_VALID(plain) && HANDLE_VALID(split));
    Image img = image_create(g, &(ImageDesc){.width = 8, .height = 8, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC});
    Buffer buf = buffer_host(g, 256); assert(HANDLE_VALID(img) && HANDLE_VALID(buf));
    Range range = RANGE(buf, 256); uint32_t zero[64] = {0};
    Upload *upload = upload_begin(g); assert(upload); upload_buffer(upload, range, (DataSpan){ zero, (uint32_t)(range).size }); upload_end(g, upload);
    PassDesc d = {.name = "split telemetry benchmark", .kind = PASS_GRAPHICS, .pipe = plain,
        .state = state, .width = 8, .height = 8, .color_count = 1, .colors = {attach_clear(img, 0, 0, 0, 1)}};

    for (unsigned workload = 0; workload < 2; ++workload) {
        d.pipe = workload ? split : plain;
        d.buffer_count = workload ? 1 : 0;
        d.buffers[0] = use_storage_buffer(range, ACC_RW, STAGE_FRAGMENT);
        uint64_t wall_start = 0, cpu_start = 0;
        for (unsigned long i = 0; i < warm + count; ++i) {
            if (i == warm) { wall_start = time_ns(CLOCK_MONOTONIC); cpu_start = time_ns(CLOCK_THREAD_CPUTIME_ID); }
            Pass *p = begin_pass(g, &d);
            if (!p) { fprintf(stderr, "begin_pass: %s\n", gpu_error(g)); return 1; }
            if (workload) bind_storage_buffer(p, range);
            draw(p, SPAN_NIL, 3, 1); draw(p, SPAN_NIL, 3, 1); end_pass(p);
        }
        uint64_t cpu_ns = time_ns(CLOCK_THREAD_CPUTIME_ID) - cpu_start;
        uint64_t wall_ns = time_ns(CLOCK_MONOTONIC) - wall_start;
        FrameStats stats = frame_stats(g);
        assert(stats.pass_splits == (workload && telemetry ? warm + count : 0));
        Readback *rb = readback_image_sync(g, SUB(img)); assert(rb);
        DataSpan bytes = readback_data(g, rb); assert(bytes.size == 8 * 8 * 4);
        const uint8_t *pixel = bytes.data;
        for (unsigned i = 0; i < 64; ++i)
            assert(pixel[4*i] == (workload ? 0 : 255) && pixel[4*i+1] == (workload ? 255 : 0) &&
                   pixel[4*i+2] == 0 && pixel[4*i+3] == 255);
        readback_destroy(g, rb);
        if (workload) {
            rb = readback_buffer_sync(g, range); assert(rb);
            const uint32_t *values = readback_data(g, rb).data;
            for (unsigned i = 0; i < 64; ++i) assert(values[i] == 2 * (warm + count));
            readback_destroy(g, rb);
        }
        printf("%s\t%" PRIu64 "\t%" PRIu64 "\t%u\n", workload ? "split" : "plain", cpu_ns, wall_ns, stats.pass_splits);
    }
    image_destroy(g, img); buffer_destroy(g, buf); pipe_destroy(g, plain); pipe_destroy(g, split); gpu_destroy(g);
    return 0;
}
