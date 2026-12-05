#define _POSIX_C_SOURCE 200809L
#include "fg_mobile.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static DataSpan load_spv(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "failed to open shader: %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    void *buf = malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "failed to read shader: %s\n", path); exit(1);
    }
    fclose(f);
    return (DataSpan){ buf, (size_t)sz };
}

static void record_triangle(Pass *p, void *user) {
    Pipe pipe = *(const Pipe *)user;
    bind_pipe(p, pipe);
    draw(p, (DataSpan){0}, 3, 1);
}

int main(int argc, char **argv) {
    const char *vs_path = argc > 1 ? argv[1] : "triangle.vert.spv";
    const char *fs_path = argc > 2 ? argv[2] : "triangle.frag.spv";
    uint32_t max_frames = 0;
    bool validation = false;
    for (int i = 3; i < argc; ++i) {
        if (!strcmp(argv[i], "--validation")) validation = true;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) max_frames = (uint32_t)atoi(argv[++i]);
    }

    if (!glfwInit()) { fprintf(stderr, "glfwInit failed\n"); return 1; }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    uint32_t width = 800, height = 600;
    GLFWwindow *win = glfwCreateWindow((int)width, (int)height, "vk_mobile + fg_mobile triangle", NULL, NULL);
    if (!win) { fprintf(stderr, "glfwCreateWindow failed\n"); glfwTerminate(); return 1; }

    Gpu *g = gpu_create(&(GpuDesc){
        .name = "triangle_mobile",
        .width = width,
        .height = height,
        .enable_validation = validation,
        .vsync = true,
        .enable_async_frames = true
    });
    if (!g) { fprintf(stderr, "gpu_create failed\n"); return 1; }

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (glfwCreateWindowSurface(gpu_raw_instance(g), win, NULL, &surface) != VK_SUCCESS ||
        !gpu_set_surface(g, surface)) {
        fprintf(stderr, "surface setup failed\n");
        return 1;
    }

    DataSpan vs_spv = load_spv(vs_path);
    DataSpan fs_spv = load_spv(fs_path);
    ShaderId vs = shader_load(g, &(ShaderDesc){ .code = vs_spv, .stage = STAGE_VERTEX, .entry = "main" });
    ShaderId fs = shader_load(g, &(ShaderDesc){ .code = fs_spv, .stage = STAGE_FRAGMENT, .entry = "main" });
    free((void *)vs_spv.data);
    free((void *)fs_spv.data);

    Format swap_fmt = frame_format(g);
    Pipe tri_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs,
        .fragment = fs,
        .format = { .color_count = 1, .colors = { swap_fmt } },
        .state = { .samples = SC_1, .write_mask = 0xF }
    });
    if (!HANDLE_VALID(tri_pipe)) { fprintf(stderr, "pipe_create failed\n"); return 1; }

    Fg *fg = fg_create(g);
    if (!fg) { fprintf(stderr, "fg_create failed\n"); return 1; }

    uint32_t frames = 0;
    FgStats last_stats = {0};
    while (!glfwWindowShouldClose(win) && (!max_frames || frames < max_frames)) {
        glfwPollEvents();
        if (glfwGetKey(win, GLFW_KEY_ESCAPE) == GLFW_PRESS) break;

        int fbw = 0, fbh = 0;
        glfwGetFramebufferSize(win, &fbw, &fbh);
        if (fbw <= 0 || fbh <= 0) continue;
        if ((uint32_t)fbw != width || (uint32_t)fbh != height) {
            width = (uint32_t)fbw; height = (uint32_t)fbh;
            gpu_resize(g, width, height);
        }

        if (!frame_begin(g)) continue;
        Image swap_img = frame_image(g);

        fg_begin(fg);
        FgImage fg_swap = fg_import_image(fg, swap_img,
                                          VK_IMAGE_LAYOUT_UNDEFINED,
                                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                          false);
        fg_add_pass(fg, &(FgPassDesc){
            .name = "triangle",
            .graphics = true,
            .width = width,
            .height = height,
            .color_count = 1,
            .colors = { {
                .image = fg_swap,
                .load = VM_CLEAR,
                .clear = { 0.08f, 0.09f, 0.12f, 1.0f }
            } },
            .record = record_triangle,
            .user = &tri_pipe,
            .has_side_effects = true
        });
        if (!fg_compile_and_execute(fg, &last_stats)) {
            fprintf(stderr, "fg_compile_and_execute failed\n");
            return 1;
        }
        frame_end(g);
        ++frames;
    }

    printf("triangle_mobile: rendered %u frames (passes=%u, culled=%u, barrier_batches=%u, img_barriers=%u)\n",
           frames, last_stats.passes_submitted, last_stats.passes_culled,
           last_stats.barrier_batches, last_stats.image_barriers);

    fg_destroy(fg);
    pipe_destroy(g, tri_pipe);
    gpu_suspend(g);
    vkDestroySurfaceKHR(gpu_raw_instance(g), surface, NULL);
    gpu_destroy(g);
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
