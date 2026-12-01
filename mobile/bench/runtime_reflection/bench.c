#define _POSIX_C_SOURCE 200809L
#include "vk_mobile.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint64_t now(clockid_t clock) {
    struct timespec t;
    if (clock_gettime(clock, &t)) { perror("clock_gettime"); exit(1); }
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
static void die(Gpu *g, const char *step) {
    fprintf(stderr, "%s: %s\n", step, gpu_error(g)); exit(1);
}
int main(int argc, char **argv) {
    if (argc != 4) { fprintf(stderr, "usage: bench shader.spv count validation\n"); return 1; }
    int count = atoi(argv[2]), validation = atoi(argv[3]);
    if (count < 1 || count > 200 || (validation != 0 && validation != 1)) return 1;
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror("fopen"); return 1; }
    if (fseek(f, 0, SEEK_END)) return 1;
    long size = ftell(f); if (size <= 0 || size > 10000000 || (size & 3)) return 1;
    rewind(f); void *code = malloc((size_t)size); if (!code) return 1;
    if (fread(code, 1, (size_t)size, f) != (size_t)size || fclose(f)) return 1;
    uint64_t begin = now(CLOCK_MONOTONIC);
    Gpu *g = gpu_create(&(GpuDesc){.enable_validation = validation != 0});
    uint64_t gpu_ns = now(CLOCK_MONOTONIC) - begin;
    if (!g) { fprintf(stderr, "gpu_create failed\n"); return 1; }
    GpuInfo info = gpu_info(g);
    ShaderId shaders[200]; Pipe pipes[200];
    uint64_t wall = now(CLOCK_MONOTONIC), cpu = now(CLOCK_THREAD_CPUTIME_ID);
    for (int i = 0; i < count; ++i) {
        shaders[i] = shader_load_code(g, (DataSpan){code, (uint32_t)size}, STAGE_COMPUTE);
        if (!shaders[i]) die(g, "shader_load");
    }
    uint64_t shader_cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu, shader_wall = now(CLOCK_MONOTONIC) - wall;
    wall = now(CLOCK_MONOTONIC); cpu = now(CLOCK_THREAD_CPUTIME_ID);
    for (int i = 0; i < count; ++i) {
        pipes[i] = pipe_compute(g, shaders[i]);
        if (!HANDLE_VALID(pipes[i])) die(g, "pipe_compute");
    }
    uint64_t pipe_cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu, pipe_wall = now(CLOCK_MONOTONIC) - wall;
    wall = now(CLOCK_MONOTONIC); cpu = now(CLOCK_THREAD_CPUTIME_ID);
    for (int i = 0; i < count; ++i) pipe_destroy(g, pipes[i]);
    gpu_destroy(g);
    uint64_t destroy_cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu, destroy_wall = now(CLOCK_MONOTONIC) - wall;
    free(code);
    printf("device\t%s\t%u\n", info.name, info.vulkan_api_version);
    printf("times\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\n",
           gpu_ns, shader_wall, shader_cpu, pipe_wall, pipe_cpu, destroy_wall, destroy_cpu);
    return 0;
}
