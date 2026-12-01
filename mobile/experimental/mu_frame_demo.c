// ============================================================================
// mu_frame_demo.c -- one whole frame of a mobile renderer, in one function.
//
// Device, resources, pipelines, the loop and the shutdown all live inside
// main(). Nothing is split into game_init()/game_frame() and no struct is
// carried between functions, because a frame that is spread across functions
// is a frame whose control flow you have to reconstruct by reading four files.
//
// What it shows, in the order it happens:
//   - intended pipeline compilation at load with static state
//   - a shadow pass that exists only inside an `if`
//   - transient MSAA/depth, plus a resolve that the post pass samples
//   - an intended static-pipeline state change mid-pass
//   - front-to-back sort keys for early-Z / FPK / LRZ
//   - uploads batched before the passes
//
// Compile (declarations only, this does not link):
//   cc -std=c11 -Wall -Wextra -Werror -I$VULKAN_HEADERS -fsyntax-only mu_frame_demo.c
// ============================================================================

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mu.h"

#if defined(__ANDROID__)
#include <android/native_window.h>
#include <vulkan/vulkan_android.h>
#endif

// ---------------------------------------------------------------------------
// The only three things main() cannot obtain by itself.
//
// On Android the window arrives through APP_CMD_INIT_WINDOW and the quit flag
// from the input queue, both on a different thread, so neither can be a
// parameter. On desktop the platform layer creates the surface before main().
// Everything else in this file is a local variable in main().
// ---------------------------------------------------------------------------
static void        *g_window;    // ANativeWindow* on Android
static bool         g_quit;      // set by the input queue / window close
static VkSurfaceKHR g_surface;   // desktop only

enum {
    CHUNKS      = 600,   // terrain chunks, one draw each
    VERTS       = 256,   // vertices per chunk
    IDX_PER     = 384,   // indices per chunk (128 triangles)
    SHADOW_SIZE = 1024,
};

int main(void)
{
    // =====================================================================
    // 1. DEVICE
    // =====================================================================
    Gpu *g = gpu_create(&(GpuDesc){
        .name  = "mu-demo",
        .width = 0, .height = 0,                  // 0 = take it from the surface
        .enable_validation = true,                // debug builds; off in release
        .bindless_sampled_image_count = 256,
        .bindless_sampler_count       = 16,
        .bindless_storage_image_count = 8,
        .size_of_cpu_pool     = 64u << 20,        // params, per-frame constants
        .size_of_gpu_pool     = 128u << 20,       // geometry, textures
        .size_of_staging_pool = 32u << 20,
        .initial_pipeline_cache = SPAN_NIL,    // or the blob you saved last run
        .vsync = true,
        .handle_surface_pre_rotation = true,      // rotate in the vertex shader
    });
    if (!g) return 1;                             // gpu_create has said why

#if defined(__ANDROID__)
    VkAndroidSurfaceCreateInfoKHR sci = {
        .sType  = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = (ANativeWindow *)g_window,
    };
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (vkCreateAndroidSurfaceKHR(gpu_raw_instance(g), &sci, NULL, &surface) != VK_SUCCESS)
        return 1;
#else
    VkSurfaceKHR surface = g_surface;
#endif
    if (!gpu_set_surface(g, surface)) return 1;

    const GpuInfo info = gpu_info(g);

    // The display rotation, folded into the projection below. Hardware
    // pre-rotation is an intended optimization; device behavior varies.
    float pre_rot[16];
    frame_pre_rotation_matrix(g, pre_rot);

    // =====================================================================
    // 2. RESOURCES   (all of them, here, on one screen)
    // =====================================================================
    Sampler smp_linear = sampler_linear_clamp(g);
    Sampler smp_shadow = sampler_shadow(g);
    Sampler smp_point  = sampler_nearest_clamp(g);

    // Scene colour. width/height 0 = as large as the frame, so a resize is the
    // device's problem, not a reallocation in the loop.
    Image t_scene = image_create(g, &(ImageDesc){
        .mips = 1, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED,   // never IMG_STORAGE: AFBC
        .samples = SC_1,
    });

    // Transient MSAA and depth may avoid external storage on a tile GPU.
    Image t_msaa  = image_transient(g, 0, 0, FMT_RGBA8_UNORM, SC_4);
    Image t_depth = image_transient(g, 0, 0, FMT_D24S8,       SC_4);

    // The one depth image that DOES need memory, because the scene pass samples
    // it afterwards. D16: half the tile footprint of D32F, and a shadow map
    // does not need 32 bits of precision.
    Image t_shadow = image_create(g, &(ImageDesc){
        .width = SHADOW_SIZE, .height = SHADOW_SIZE, .mips = 1,
        .format = FMT_D16_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED,
        .samples = SC_1,
    });

    // Shaders.
    ShaderId vs_scene = shader_load_path(g, "shaders/scene.vert.spv", STAGE_VERTEX);
    ShaderId fs_scene = shader_load_path(g, "shaders/scene.frag.spv", STAGE_FRAGMENT);
    ShaderId vs_full  = shader_load_path(g, "shaders/full.vert.spv",  STAGE_VERTEX);
    ShaderId fs_post  = shader_load_path(g, "shaders/post.frag.spv",  STAGE_FRAGMENT);

    // IDVS-friendly layout: binding 0 positions, binding 1 attributes.
    // Actual fetch behavior depends on GPU, shader and driver.
    VertexLayout layout_terrain = {
        .strides = { 12, 32 },                    // 3 floats, then 8 floats
        .attribs = {
            { .location = 0, .binding = 0, .offset = 0,  .format = ATTR_FLOAT32x3 },
            { .location = 1, .binding = 1, .offset = 0,  .format = ATTR_FLOAT32x2 },
            { .location = 2, .binding = 1, .offset = 8,  .format = ATTR_FLOAT16x4 },
            { .location = 3, .binding = 1, .offset = 16, .format = ATTR_FLOAT16x4 },
            { .location = 4, .binding = 1, .offset = 24, .format = ATTR_FLOAT16x2 },
        },
        .attrib_count = 5,
    };
    VertexLayout layout_full = { 0 };

    PassFormat fmt_shadow = { .color_count = 0, .depth = FMT_D16_UNORM };
    PassFormat fmt_scene  = { .colors = { FMT_RGBA8_UNORM }, .color_count = 1,
                                .depth = FMT_D24S8 };
    PassFormat fmt_post   = { .colors = { FMT_BGRA8_UNORM }, .color_count = 1,
                                .depth = FMT_NONE };

    // =====================================================================
    // 3. PIPELINES   (state baked in, compiled HERE, never mid-frame)
    // =====================================================================
    Pipe pipe_shadow = pipe_create(g, &(PipeDesc){
        .name = "shadow", .vertex = vs_scene, .fragment = fs_scene,
        .state = draw_state_depth(SC_1),
        .format = fmt_shadow,
        .vertex_layout = layout_terrain,
    });

    Pipe pipe_scene = pipe_create(g, &(PipeDesc){
        .name = "scene", .vertex = vs_scene, .fragment = fs_scene,
        .state = draw_state_opaque(SC_4, CULL_BACK),
        .format = fmt_scene,
        .vertex_layout = layout_terrain,
    });

    Pipe pipe_post = pipe_create(g, &(PipeDesc){
        .name = "post", .vertex = vs_full, .fragment = fs_post,
        .state = draw_state_opaque(SC_1, CULL_NONE),
        .format = fmt_post,
        .vertex_layout = layout_full,
    });

    // Compile the one variant that the scene pass switches to for translucency,
    // now, at load. After this, set_state() is a hash lookup and a bind.
    pipe_warm(g, pipe_scene, draw_state_alpha(SC_4, CULL_NONE), fmt_scene);

    // =====================================================================
    // 4. GEOMETRY   (one arena, uploaded before any pass opens)
    // =====================================================================
    const uint64_t pos_bytes  = (uint64_t)CHUNKS * VERTS * 12;
    const uint64_t attr_bytes = (uint64_t)CHUNKS * VERTS * 32;
    const uint64_t idx_bytes  = (uint64_t)CHUNKS * IDX_PER * 2;

    Range vbo_pos  = arena_alloc(g, ARENA_DEVICE, pos_bytes,
                                      info.min_storage_buffer_offset_alignment);
    Range vbo_attr = arena_alloc(g, ARENA_DEVICE, attr_bytes, 16);
    Range ibo      = arena_alloc(g, ARENA_DEVICE, idx_bytes, 2);

    float    *pos  = calloc(CHUNKS * VERTS * 3, sizeof(float));
    uint8_t  *attr = calloc(CHUNKS * VERTS, 32);
    uint16_t *idx  = calloc(CHUNKS * IDX_PER, sizeof(uint16_t));
    if (!pos || !attr || !idx) return 1;

    for (uint32_t c = 0; c < CHUNKS; c++)
        for (uint32_t v = 0; v < VERTS; v++) {
            pos[(c * VERTS + v) * 3 + 0] = (float)(c % 32) * 8.0f + (float)(v % 16);
            pos[(c * VERTS + v) * 3 + 1] = (float)(v / 16) * 0.5f;
            pos[(c * VERTS + v) * 3 + 2] = (float)(c / 32) * 8.0f;
        }
    memset(attr, 0xff, CHUNKS * VERTS * 32);       // stand-in for real attributes
    for (uint32_t c = 0; c < CHUNKS; c++)
        for (uint32_t i = 0; i < IDX_PER; i++)
            idx[c * IDX_PER + i] = (uint16_t)(i % VERTS);

    {
        Upload *u = begin_upload(g);
        upload_buffer(u, vbo_pos,  pos);
        upload_buffer(u, vbo_attr, attr);
        upload_buffer(u, ibo,      idx);
        end_upload(u);
    }

    // =====================================================================
    // 5. THE FRAME   (one loop; the GPU's day is visible in it)
    // =====================================================================
    bool   shadows_on = true;
    double t          = 0.0;
    uint32_t frame    = 0;

    while (!g_quit) {
        if (!frame_begin(g)) break;              // false = surface lost
        Image back = frame_image(g);           // the swapchain image

        // ---- shadow pass: the whole pass is one `if` ---------------------
        // It does not exist this frame if the setting is off. No declared
        // pass, no pre-allocated memory, no frame graph rescheduling it.
        if (shadows_on) {
            // Intended: depth writes become visible to the scene's fragment
            // sampling. Depth writes use EARLY/LATE_FRAGMENT_TESTS, not
            // COLOR_ATTACHMENT_OUTPUT. The tracker is not implemented.
            profile_begin(g, "shadow");
            Pass *p = begin_pass(g, &(PassDesc){
                .name  = "shadow",
                .kind  = PASS_GRAPHICS,
                .pipe  = pipe_shadow,
                .state = draw_state_depth(SC_1),   // writes depth, here
                .width = SHADOW_SIZE, .height = SHADOW_SIZE,
                .color_count = 0,                        // depth-only
                .depth = attach_clear_depth(t_shadow, 1.0f),
                .has_depth = true,
            });
            set_viewport(p, 0, 0, SHADOW_SIZE, SHADOW_SIZE);
            bind_vertex_buffers(p, vbo_pos, vbo_attr);   // arena_alloc returns a Range
            bind_index_buffer(p, ibo, INDEX_U16);
            for (uint32_t c = 0; c < CHUNKS; c++)
                draw_indexed(p, SPAN_NIL, IDX_PER, 1, c * IDX_PER, (int32_t)(c * VERTS));
            end_pass(p);
            profile_end(g);
        }

        // ---- scene pass: MSAA resolved on-tile, both transients discarded --
        profile_begin(g, "scene");
        Pass *p = begin_pass(g, &(PassDesc){
            .name  = "scene",
            .kind  = PASS_GRAPHICS,
            .pipe  = pipe_scene,
            .state = draw_state_opaque(SC_4, CULL_BACK),
            .width = info.width, .height = info.height,
            .colors = { attach_msaa_transient(t_msaa, t_scene, 0.05f, 0.07f, 0.09f, 1.0f) },
            .color_count = 1,
            .depth = attach_transient_depth(t_depth, 1.0f),  // may avoid external traffic
            .has_depth = true,
            .images = { use_image(SUB(t_shadow), ACC_READ,
                                     IMAGE_SAMPLED, STAGE_FRAGMENT) },
            .image_count = shadows_on ? 1u : 0u,
        });
        bind_vertex_buffers(p, vbo_pos, vbo_attr);
        bind_index_buffer(p, ibo, INDEX_U16);

        // Push constants carry descriptor ids and a matrix (88 bytes here).
        // Shader code must honor the shadow-disabled sentinel and ABI.
        struct { uint32_t samp_id, smp_id; float mvp[16]; float light[4]; } consts;
        consts.samp_id = shadows_on ? image_sampled_id(g, t_shadow) : 0;
        consts.smp_id  = sampler_id(g, smp_linear);
        memcpy(consts.mvp, pre_rot, sizeof consts.mvp);
        consts.light[0] = 0.3f; consts.light[1] = 0.9f;
        consts.light[2] = 0.2f; consts.light[3] = (float)t;

        // Opaque: build the sort keys, then draw in that order. Front-to-back
        // feeds early-Z, Mali's FPK and Adreno's LRZ; the pipe id in the high
        // bits keeps the pipeline binds collapsed.
        struct { uint64_t key; uint32_t chunk; } keys[CHUNKS];
        const DrawState st_opaque = draw_state_opaque(SC_4, CULL_BACK);
        for (uint32_t c = 0; c < CHUNKS; c++) {
            const uint16_t d = (uint16_t)((pos[c * VERTS * 3 + 2] * 64.0f) + 0.5f);
            keys[c].key = draw_sort_key_depth(0, st_opaque, d);
            keys[c].chunk = c;
        }
        for (uint32_t a = 1; a < CHUNKS; a++) {      // insertion sort, stable
            const uint64_t key = keys[a].key;
            const uint32_t chunk = keys[a].chunk;
            uint32_t b = a;
            while (b > 0 && keys[b - 1].key > key) { keys[b] = keys[b - 1]; b--; }
            keys[b].key = key;
            keys[b].chunk = chunk;
        }
        for (uint32_t c = 0; c < CHUNKS; c++) {
            const uint32_t chunk = keys[c].chunk;
            draw_indexed(p, BYTE_SPAN(consts), IDX_PER, 1, chunk * IDX_PER, (int32_t)(chunk * VERTS));
        }

        // Translucent: a state change that is a pipeline bind. The alpha variant
        // was compiled at load by pipe_warm, so this is a lookup.
        set_state(p, draw_state_alpha(SC_4, CULL_NONE));
        for (uint32_t c = CHUNKS - 64; c < CHUNKS; c++)   // far to near: view order
            draw_indexed(p, BYTE_SPAN(consts), IDX_PER, 1, c * IDX_PER, (int32_t)(c * VERTS));
        end_pass(p);
        profile_end(g);

        // ---- post pass: reads t_scene, writes the swapchain ----------------
        {
            Pass *q = begin_pass(g, &(PassDesc){
                .name  = "post",
                .kind  = PASS_GRAPHICS,
                .pipe  = pipe_post,
                .state = draw_state_opaque(SC_1, CULL_NONE),
                .width = info.width, .height = info.height,
                .colors = { attach_write(back) },
                .color_count = 1,
                .images = { use_sampled(t_scene) },
                .image_count = 1,
            });
            const uint32_t pc[2] = { image_sampled_id(g, t_scene),
                                     sampler_id(g, smp_point) };
            draw(q, BYTE_SPAN(pc), 3, 1);        // fullscreen triangle
            end_pass(q);
        }

        frame_end(g);                               // submit + present

        // ---- telemetry, once a second --------------------------------------
        if ((++frame % 60) == 0) {
            const FrameStats s = frame_stats(g);
            printf("frame %u  draws=%u binds=%u barriers=%u  gpu=%.2fms cpu=%.2fms  "
                   "tile_load=%lluB tile_store=%lluB\n",
                   frame, s.draw_calls, s.pipeline_binds, s.barriers_emitted,
                   s.frame_gpu_ms, s.frame_cpu_ms,
                   (unsigned long long)s.external_tile_load_bytes,
                   (unsigned long long)s.external_tile_store_bytes);
            // Intended telemetry only. Barrier counts and memory traffic depend
            // on the eventual implementation and the device.
        }

        t += 1.0 / 60.0;
    }

    // =====================================================================
    // 6. SHUTDOWN
    // =====================================================================
    gpu_wait_idle(g);

    image_destroy(g, t_shadow);
    image_destroy(g, t_depth);
    image_destroy(g, t_msaa);
    image_destroy(g, t_scene);
    sampler_destroy(g, smp_point);
    sampler_destroy(g, smp_shadow);
    sampler_destroy(g, smp_linear);
    pipe_destroy(g, pipe_post);
    pipe_destroy(g, pipe_scene);
    pipe_destroy(g, pipe_shadow);

    free(idx); free(attr); free(pos);

    // Save the pipeline cache so the next launch does not recompile. This is the
    // one line that pays for itself every time the app starts.
    const size_t cache_bytes = gpu_save_pipeline_cache(g, NULL, 0);
    if (cache_bytes > 0) {
        void *blob = malloc(cache_bytes);
        if (blob && gpu_save_pipeline_cache(g, blob, cache_bytes) == cache_bytes) {
            // write_pipeline_cache_file(blob, cache_bytes);  // your platform I/O
        }
        free(blob);
    }

    gpu_destroy(g);
    return 0;
}
