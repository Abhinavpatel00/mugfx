#pragma once

/* showcase_app.h — shared desktop API runner for the 7 art-style examples.
 * Uses vk.h + fg.h + platform.h + mu_shapes.h + examples/art_styles.slang. */

#include "../../mu_lib/mu/mu_macros.h"
#include "../../mu_lib/mu/mu_common.h"
#include "../../mu_lib/mu/mu_math.h"
#include "../../mu_lib/mu/mu_noise_math.h"
#define MU_NOISE_MATH_H
#include "../../mu_lib/mu/mu_shapes.h"
#include "../../mu_lib/mu/mu_input.h"
#include "../../mu_lib/mu/mu_log.h"
#include "../../mu_lib/mu/mu_pcg.h"
#include "../../mu_lib/mu/mu_sort.h"
#include "../../mu_lib/mu/mu_time.h"

#include "../platform.h"
#include "../fg.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../external/glfw/deps/stb_image_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    STYLE_FANTASY   = 0,
    STYLE_ATMOS     = 1,
    STYLE_NATURE    = 2,
    STYLE_PAINTERLY = 3,
    STYLE_DIORAMA   = 4,
    STYLE_SOFT3D    = 5,
    STYLE_LIGNE     = 6,
    STYLE_MUSHROOM  = 7
};

enum {
    MAT_SOLID   = 0,
    MAT_FOLIAGE = 1,
    MAT_WATER   = 2,
    MAT_GLOW    = 3,
    MAT_JELLY   = 4,
    MAT_SPOTTED = 5,
    MAT_LEDGE   = 6,
    MAT_LAGOON  = 7,
    MAT_SOFT_WATER    = 8,
    MAT_GRASS_TERRAIN = 9,
    MAT_FLOWER        = 10,
    MAT_SNOW          = 11,
    MAT_SNOW_PINE     = 12,
    MAT_ICE           = 13
};

#define SHOWCASE_PUSH(name, ...) typedef struct name { __VA_ARGS__ } name

typedef struct ScInstance {
    mu_mat4 model;
    mu_vec4 base;  /* rgb, a = mat_kind */
    mu_vec4 shade; /* rgb, a = gloss/emissive */
    mu_vec4 extra; /* x outline_id, y ink_weight, z ao, w unused */
} ScInstance;

SHOWCASE_PUSH(ScScenePush,
    mu_mat4  view_proj;
    mu_mat4  light_view_proj;
    mu_vec4  camera;
    mu_vec4  sun;
    mu_vec4  sun_color;
    mu_vec4  sky_color;
    mu_vec4  fog_params;
    uint64_t instances;
    uint32_t vertex_offset;
    uint32_t index_offset;
    uint32_t shadow_map;
    uint32_t shadow_sampler;
);

SHOWCASE_PUSH(ScSkyPush,
    mu_mat4 inv_view_proj;
    mu_vec4 camera;
    mu_vec4 sun;
    mu_vec4 sun_color;
    mu_vec4 zenith;
    mu_vec4 mid_sky;
    mu_vec4 horizon;
);

SHOWCASE_PUSH(ScPostPush,
    mu_vec4  texel;
    mu_vec4  ink;
    mu_vec4  edges;
    mu_vec4  grade;
    mu_vec4  dof;
    uint32_t color_map;
    uint32_t aux_map;
    uint32_t id_map;
    uint32_t bloom_map;
    uint32_t dof_map;
    uint32_t linear_sampler;
    float    paper_strength;
    float    bloom_threshold;
);

typedef struct ScObj {
    uint32_t mesh;
    mu_vec3  pos;
    mu_vec3  rot;
    mu_vec3  scale;
    float    albedo[3];
    float    shade[3];
    uint8_t  mat_kind;
    float    gloss;
    float    ink_weight;
    float    ao;
    float    bob_amp;
    float    bob_phase;
    bool     two_sided;
} ScObj;

typedef struct ShowcaseConfig {
    const char *title;
    uint32_t    style_id;
    float       orbit_deg;
    float       elev_deg;
    float       distance;
    float       target_y;
    float       shadow_reach;
    float       sun_dir[3];
    float       sun_color[3];
    float       sky_color[3];
    float       zenith[3];
    float       mid_sky[3];
    float       horizon[3];
    float       fog_color[3];
    float       fog_density;
    float       ink_color[4];   /* rgb, opacity */
    float       edge_thresh[4]; /* radius_px, depth, normal, id */
    float       grade[4];       /* exposure, bloom, sat, vignette */
    float       paper_strength;
    float       bloom_threshold;
    float       dof[4];         /* focus_dist, dead_zone, transition, max_px */
    void      (*tick)(float dt, float t_sec, ScObj *objs, uint32_t obj_count, void *user);
    void       *tick_user;
} ShowcaseConfig;

static void sc_make_model(mu_mat4 out, const mu_vec3 pos, const mu_vec3 rot, const mu_vec3 sc)
{
    mu_mat4 t, rx, ry, rz, rxy, r, s, tr;
    mu_mat4_translate(t, pos);
    mu_mat4_rotate(rx, (mu_vec3){ 1, 0, 0 }, rot[0]);
    mu_mat4_rotate(ry, (mu_vec3){ 0, 1, 0 }, rot[1]);
    mu_mat4_rotate(rz, (mu_vec3){ 0, 0, 1 }, rot[2]);
    mu_mat4_mul(ry, rx, rxy);
    mu_mat4_mul(rxy, rz, r);
    mu_mat4_scale(s, sc);
    mu_mat4_mul(t, r, tr);
    mu_mat4_mul(tr, s, out);
}

static int showcase_run(int argc, char **argv, const ShowcaseConfig *cfg,
                        mu_shape *shapes, uint32_t shape_count,
                        ScObj *objs, uint32_t obj_count)
{
    const char *shot_path = NULL;
    int width = 1280, height = 720, msaa = 4, frame_limit = 0, validate = 1;
    for (int a = 1; a < argc; ++a)
    {
        if (!strcmp(argv[a], "--shot") && a + 1 < argc) shot_path = argv[++a];
        else if (!strcmp(argv[a], "--width") && a + 1 < argc) width = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--height") && a + 1 < argc) height = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--msaa") && a + 1 < argc) msaa = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--frames") && a + 1 < argc) frame_limit = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--validate") && a + 1 < argc) validate = atoi(argv[++a]);
    }
    frame_limit = frame_limit ? frame_limit : (shot_path ? 6 : INT32_MAX);

    Gpu *g = gpu_create(&(GpuDesc){
        .name = cfg->title, .width = (uint32_t)width, .height = (uint32_t)height,
        .enable_validation = validate != 0,
        .vsync = true,
    });
    Platform *win = platform_create(&(PlatformDesc){
        .title = cfg->title, .width = (uint32_t)width, .height = (uint32_t)height,
        .headless = shot_path != NULL,
    });
    MuInputState *input = platform_input(win);
    if (!shot_path)
        gpu_set_surface(g, platform_create_surface(win, gpu_raw_instance(g)));

    /* Ensure every mesh has valid normals before upload */
    for (uint32_t i = 0; i < shape_count; ++i)
        if (shapes[i].npoints > 0 && mu_vec3_length(shapes[i].verts[0].n) < 1e-5f)
            mu_shape_compute_normals(&shapes[i]);

    /* Upload meshes into device arena */
    typedef struct { Range v, idx; uint32_t count; } MeshGpu;
    MeshGpu *mg = (MeshGpu *)calloc(shape_count, sizeof(MeshGpu));
    size_t total_geom = 0;
    for (uint32_t i = 0; i < shape_count; ++i)
        total_geom += (size_t)shapes[i].npoints * sizeof(mu_shapes_vertex) + (size_t)shapes[i].ntriangles * 3u * sizeof(uint32_t) + 32u;

    Range geom_range = arena_alloc(g, ARENA_DEVICE, total_geom, 16);
    Upload *up = upload_begin(g);
    size_t cursor = 0;
    for (uint32_t i = 0; i < shape_count; ++i)
    {
        size_t vb = (size_t)shapes[i].npoints * sizeof(mu_shapes_vertex);
        size_t ib = (size_t)shapes[i].ntriangles * 3u * sizeof(uint32_t);
        cursor = (cursor + 15u) & ~(size_t)15u;
        mg[i].v = (Range){ .buffer = geom_range.buffer, .offset = geom_range.offset + cursor, .size = vb };
        upload_buffer(up, mg[i].v, (DataSpan){ shapes[i].verts, (uint32_t)vb });
        cursor += vb;
        cursor = (cursor + 15u) & ~(size_t)15u;
        mg[i].idx = (Range){ .buffer = geom_range.buffer, .offset = geom_range.offset + cursor, .size = ib };
        upload_buffer(up, mg[i].idx, (DataSpan){ shapes[i].triangles, (uint32_t)ib });
        cursor += ib;
        mg[i].count = shapes[i].ntriangles * 3u;
    }
    upload_end(g, up);

    const char *sh_path = "examples/art_styles.slang";
    ShaderId vs_sc   = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "vs_scene", .stage = STAGE_VERTEX });
    ShaderId fs_sc   = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_scene", .stage = STAGE_FRAGMENT });
    ShaderId vs_sh   = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "vs_shadow", .stage = STAGE_VERTEX });
    ShaderId vs_sky  = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "vs_sky", .stage = STAGE_VERTEX });
    ShaderId fs_sky  = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_sky", .stage = STAGE_FRAGMENT });
    ShaderId vs_scr  = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "vs_screen", .stage = STAGE_VERTEX });
    ShaderId fs_pre  = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_bloom_prefilter", .stage = STAGE_FRAGMENT });
    ShaderId fs_dn   = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_bloom_down", .stage = STAGE_FRAGMENT });
    ShaderId fs_up   = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_bloom_up", .stage = STAGE_FRAGMENT });
    ShaderId fs_dp   = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_dof_prep", .stage = STAGE_FRAGMENT });
    ShaderId fs_dg   = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_dof_gather", .stage = STAGE_FRAGMENT });
    ShaderId fs_cmp  = shader_load(g, &(ShaderDesc){ .path = sh_path, .entry = "fs_composite", .stage = STAGE_FRAGMENT });

    Pipe p_sc  = pipe_create(g, &(PipeDesc){ .name = "scene", .vertex = vs_sc, .fragment = fs_sc });
    Pipe p_sh  = pipe_create(g, &(PipeDesc){ .name = "shadow", .vertex = vs_sh });
    Pipe p_sky = pipe_create(g, &(PipeDesc){ .name = "sky", .vertex = vs_sky, .fragment = fs_sky });
    Pipe p_pre = pipe_create(g, &(PipeDesc){ .name = "bloom pre", .vertex = vs_scr, .fragment = fs_pre });
    Pipe p_dn  = pipe_create(g, &(PipeDesc){ .name = "bloom dn", .vertex = vs_scr, .fragment = fs_dn });
    Pipe p_up  = pipe_create(g, &(PipeDesc){ .name = "bloom up", .vertex = vs_scr, .fragment = fs_up });
    Pipe p_dp  = pipe_create(g, &(PipeDesc){ .name = "dof prep", .vertex = vs_scr, .fragment = fs_dp });
    Pipe p_dg  = pipe_create(g, &(PipeDesc){ .name = "dof gather", .vertex = vs_scr, .fragment = fs_dg });
    Pipe p_cmp = pipe_create(g, &(PipeDesc){ .name = "composite", .vertex = vs_scr, .fragment = fs_cmp });

    Sampler linear  = sampler_linear_clamp(g);
    Sampler nearest = sampler_nearest_clamp(g);
    Image   shadow_map = image_create(g, &(ImageDesc){ .name = "shadow map", .width = 2048, .height = 2048, .format = FMT_D32F, .usage = IMG_ATTACH | IMG_SAMPLED });

    enum { T_MS_COL, T_MS_AUX, T_MS_ID, T_COL, T_AUX, T_ID, T_DEPTH, T_SHOT, T_COUNT };
    Image targets[T_COUNT];
    const char *tnames[T_COUNT] = { "ms col", "ms aux", "ms id", "col", "aux", "id", "depth", "shot" };
    Format tfmts[T_COUNT] = { FMT_RGBA16F, FMT_RGBA16F, FMT_RGBA8_UNORM, FMT_RGBA16F, FMT_RGBA16F, FMT_RGBA8_UNORM, FMT_D32F, FMT_RGBA8_UNORM };
    for (int i = 0; i < T_COUNT; ++i)
    {
        bool ms = (i <= T_MS_ID || i == T_DEPTH);
        targets[i] = image_create(g, &(ImageDesc){
            .name = tnames[i], .format = tfmts[i],
            .usage = ms ? IMG_ATTACH : (IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC),
            .samples = ms ? (SampleCount)msaa : SC_1, .transient = ms,
        });
    }
    Image bloom    = image_create(g, &(ImageDesc){ .name = "bloom", .frame_shift = 1, .mips = 4, .format = FMT_RGBA16F, .usage = IMG_ATTACH | IMG_SAMPLED });
    Image dof_prep = image_create(g, &(ImageDesc){ .name = "dof prep", .frame_shift = 1, .mips = 1, .format = FMT_RGBA16F, .usage = IMG_ATTACH | IMG_SAMPLED });
    Image dof_blur = image_create(g, &(ImageDesc){ .name = "dof blur", .frame_shift = 1, .mips = 1, .format = FMT_RGBA16F, .usage = IMG_ATTACH | IMG_SAMPLED });

    DrawState st_opaque  = draw_state_opaque((uint8_t)msaa, CULL_BACK);
    DrawState st_2sided  = draw_state_opaque((uint8_t)msaa, CULL_NONE);
    DrawState st_shadow  = draw_state_depth(SC_1);
    st_shadow.depth_compare = CMP_LESS;
    st_shadow.cull = CULL_FRONT;
    DrawState st_sky = draw_state_opaque((uint8_t)msaa, CULL_NONE);
    st_sky.depth_compare = CMP_GEQUAL;
    st_sky.depth_write = 0;
    DrawState st_add = { .blend = BLEND_ADD, .write_mask = 0xffff };

    Fg *fg = fg_create(g);
    uint8_t *pixels = NULL;
    float orbit = cfg->orbit_deg * (MU_PI / 180.0f);
    float elev  = cfg->elev_deg * (MU_PI / 180.0f);
    float dist  = cfg->distance;
    float t_sec = 0.0f;
    bool  paused = false;

    for (int frame = 0; frame < frame_limit && platform_poll(win); ++frame)
    {
        if (!shot_path)
        {
            if (mu_input_key_pressed(input, MU_KEY_ESCAPE)) break;
            if (mu_input_key_pressed(input, MU_KEY_SPACE)) paused = !paused;
            if (mu_input_mouse_down(input, MU_MOUSE_LEFT))
            {
                orbit -= input->mouse_dx * 0.006f;
                elev = MU_CLAMP(elev + input->mouse_dy * 0.006f, -0.2f, 1.3f);
            }
            dist = MU_CLAMP(dist - input->wheel_y * 1.2f, 4.0f, 60.0f);
            uint32_t ww = 0, wh = 0;
            platform_size(win, &ww, &wh);
            gpu_resize(g, ww, wh);
        }
        if (!paused) {
            t_sec += 1.0f / 60.0f;
            if (cfg->tick) cfg->tick(1.0f / 60.0f, t_sec, objs, obj_count, cfg->tick_user);
        }

        if (!frame_begin(g)) { mu_sleep_ms(16); continue; }
        GpuInfo info = gpu_info(g);
        bool capture = (shot_path && frame == frame_limit - 1);

        mu_vec3 eye, target = { 0.0f, cfg->target_y, 0.0f }, up = { 0.0f, 1.0f, 0.0f };
        eye[0] = dist * cosf(elev) * sinf(orbit);
        eye[1] = cfg->target_y + dist * sinf(elev);
        eye[2] = dist * cosf(elev) * cosf(orbit);

        mu_mat4 view, proj, vp, inv_vp, lview, lproj, lvp;
        mu_mat4_look_at(view, eye, target, up);
        mu_mat4_perspective_zo(proj, 45.0f * (MU_PI / 180.0f), (float)info.width / (float)info.height, 160.0f, 0.4f);
        mu_mat4_mul(proj, view, vp);
        mu_mat4_inverse(vp, inv_vp);

        mu_vec3 sun_d = { cfg->sun_dir[0], cfg->sun_dir[1], cfg->sun_dir[2] };
        mu_vec3_normalize(sun_d, sun_d);
        mu_vec3 light_eye = { sun_d[0] * 35.0f, sun_d[1] * 35.0f, sun_d[2] * 35.0f };
        mu_mat4_look_at(lview, light_eye, target, up);
        float sr = cfg->shadow_reach;
        mu_mat4_ortho(lproj, -sr, sr, -sr, sr, 1.0f, 85.0f);
        for (int c = 0; c < 4; ++c)
            lproj[4 * c + 2] = 0.5f * lproj[4 * c + 2] + 0.5f * lproj[4 * c + 3];
        mu_mat4_mul(lproj, lview, lvp);

        Range inst_r = arena_alloc(g, ARENA_TRANSIENT, (size_t)obj_count * sizeof(ScInstance), 16);
        ScInstance *insts = (ScInstance *)((uint8_t *)buffer_info(g, inst_r.buffer).mapped + inst_r.offset);
        uint64_t inst_addr = buffer_info(g, inst_r.buffer).address + inst_r.offset;
        for (uint32_t i = 0; i < obj_count; ++i)
        {
            mu_vec3 p = { objs[i].pos[0], objs[i].pos[1] + objs[i].bob_amp * sinf(t_sec * 2.4f + objs[i].bob_phase), objs[i].pos[2] };
            sc_make_model(insts[i].model, p, objs[i].rot, objs[i].scale);
            mu_vec4_make(insts[i].base, objs[i].albedo[0], objs[i].albedo[1], objs[i].albedo[2], (float)objs[i].mat_kind);
            mu_vec4_make(insts[i].shade, objs[i].shade[0], objs[i].shade[1], objs[i].shade[2], objs[i].gloss);
            mu_vec4_make(insts[i].extra, (float)(i + 1u), objs[i].ink_weight, objs[i].ao, 0.0f);
        }

        ScScenePush sc_push;
        memcpy(sc_push.view_proj, vp, sizeof(mu_mat4));
        memcpy(sc_push.light_view_proj, lvp, sizeof(mu_mat4));
        mu_vec4_make(sc_push.camera, eye[0], eye[1], eye[2], t_sec);
        mu_vec4_make(sc_push.sun, sun_d[0], sun_d[1], sun_d[2], (2.0f * sr) / 2048.0f);
        mu_vec4_make(sc_push.sun_color, cfg->sun_color[0], cfg->sun_color[1], cfg->sun_color[2], 1.0f / 2048.0f);
        mu_vec4_make(sc_push.sky_color, cfg->sky_color[0], cfg->sky_color[1], cfg->sky_color[2], (float)cfg->style_id);
        mu_vec4_make(sc_push.fog_params, cfg->fog_color[0], cfg->fog_color[1], cfg->fog_color[2], cfg->fog_density);
        sc_push.shadow_map = image_sampled_id(g, shadow_map);
        sc_push.shadow_sampler = sampler_id(g, nearest);

        fg_begin(fg);
        FgImage fg_sh    = fg_import(fg, shadow_map);
        FgImage fg_col   = fg_import(fg, targets[T_COL]);
        FgImage fg_aux   = fg_import(fg, targets[T_AUX]);
        FgImage fg_id    = fg_import(fg, targets[T_ID]);
        FgImage fg_msc   = fg_import(fg, targets[msaa > 1 ? T_MS_COL : T_COL]);
        FgImage fg_msa   = fg_import(fg, targets[msaa > 1 ? T_MS_AUX : T_AUX]);
        FgImage fg_msi   = fg_import(fg, targets[msaa > 1 ? T_MS_ID  : T_ID]);
        FgImage fg_dep   = fg_import(fg, targets[T_DEPTH]);
        FgImage fg_blm   = fg_import(fg, bloom);
        FgImage fg_dp    = fg_import(fg, dof_prep);
        FgImage fg_db    = fg_import(fg, dof_blur);
        FgBuffer fg_geom  = fg_buf(fg, geom_range.buffer);

        FG_PASS(fg, p, .name = "shadow", .pipe = p_sh, .depth = depth_clear(fg_sh, 1.0f),
                .buffers = { ssbo_use(fg_geom, FG_READ_STORAGE, STAGE_VERTEX) }) {
            set_state(p, st_shadow);
            for (uint32_t i = 0; i < obj_count; ++i)
            {
                sc_push.instances     = inst_addr + i * sizeof(ScInstance);
                sc_push.vertex_offset = (uint32_t)mg[objs[i].mesh].v.offset;
                sc_push.index_offset  = (uint32_t)mg[objs[i].mesh].idx.offset;
                draw_idx_push(p, sc_push, mg[objs[i].mesh].count, 1);
            }
        }

        FG_PASS(fg, p, .name = "scene", .pipe = p_sc,
                .colors = { rt_msaa_dc(fg_msc, msaa > 1 ? fg_col : FG_IMAGE_NIL),
                            rt_msaa_dc(fg_msa, msaa > 1 ? fg_aux : FG_IMAGE_NIL),
                            rt_msaa_dc(fg_msi, msaa > 1 ? fg_id  : FG_IMAGE_NIL) },
                .depth  = depth_clear(fg_dep, 0.0f),
                .images = { tex(fg_sh) },
                .buffers = { ssbo_use(fg_geom, FG_READ_STORAGE, STAGE_VERTEX) }) {
            for (uint32_t i = 0; i < obj_count; ++i)
            {
                sc_push.instances     = inst_addr + i * sizeof(ScInstance);
                sc_push.vertex_offset = (uint32_t)mg[objs[i].mesh].v.offset;
                sc_push.index_offset  = (uint32_t)mg[objs[i].mesh].idx.offset;
                set_state(p, objs[i].two_sided ? st_2sided : st_opaque);
                draw_idx_push(p, sc_push, mg[objs[i].mesh].count, 1);
            }
            ScSkyPush sk;
            memcpy(sk.inv_view_proj, inv_vp, sizeof(mu_mat4));
            mu_vec4_make(sk.camera, eye[0], eye[1], eye[2], t_sec);
            mu_vec4_make(sk.sun, sun_d[0], sun_d[1], sun_d[2], 0.0f);
            mu_vec4_make(sk.sun_color, cfg->sun_color[0], cfg->sun_color[1], cfg->sun_color[2], 1.0f);
            mu_vec4_make(sk.zenith, cfg->zenith[0], cfg->zenith[1], cfg->zenith[2], 1.0f);
            mu_vec4_make(sk.mid_sky, cfg->mid_sky[0], cfg->mid_sky[1], cfg->mid_sky[2], 1.0f);
            mu_vec4_make(sk.horizon, cfg->horizon[0], cfg->horizon[1], cfg->horizon[2], 1.0f);
            bind_pipe(p, p_sky);
            set_state(p, st_sky);
            draw_push(p, sk, 3, 1);
        }

        ScPostPush post = {0};
        post.linear_sampler  = sampler_id(g, linear);
        post.bloom_threshold = cfg->bloom_threshold;
        post.paper_strength  = cfg->paper_strength;
        for (uint32_t i = 0; i < 4; ++i)
        {
            ImageSub src = i ? SUB_MIP(bloom, i - 1, 1) : SUB(targets[T_COL]);
            post.texel[0] = 1.0f / (float)MU_MAX(info.width >> i, 1u);
            post.texel[1] = 1.0f / (float)MU_MAX(info.height >> i, 1u);
            post.color_map = image_sub_sampled_id(g, src);
            FG_PASS(fg, p, .name = i ? "bloom dn" : "bloom pre", .pipe = i ? p_dn : p_pre,
                    .width = MU_MAX(info.width >> (i + 1), 1u), .height = MU_MAX(info.height >> (i + 1), 1u),
                    .colors = { rt_mip(fg_blm, i, LOAD_DISCARD) },
                    .images = { tex_mip(i ? fg_blm : fg_col, i ? i - 1u : 0u, 1u) }) {
                draw_push(p, post, 3, 1);
            }
        }
        for (uint32_t i = 3; i > 0; --i)
        {
            post.texel[0] = 1.0f / (float)MU_MAX(info.width >> (i + 1), 1u);
            post.texel[1] = 1.0f / (float)MU_MAX(info.height >> (i + 1), 1u);
            post.color_map = image_sub_sampled_id(g, SUB_MIP(bloom, i, 1));
            FG_PASS(fg, p, .name = "bloom up", .pipe = p_up, .state = st_add,
                    .width = MU_MAX(info.width >> i, 1u), .height = MU_MAX(info.height >> i, 1u),
                    .colors = { rt_mip(fg_blm, i - 1u, LOAD_KEEP) }, .images = { tex_mip(fg_blm, i, 1u) }) {
                draw_push(p, post, 3, 1);
            }
        }

        uint32_t hw = MU_MAX(info.width >> 1, 1u), hh = MU_MAX(info.height >> 1, 1u);
        mu_vec4_make(post.texel, 1.0f / (float)hw, 1.0f / (float)hh, 1.0f / (float)info.width, 1.0f / (float)info.height);
        mu_vec4_make(post.dof, cfg->dof[0] > 0.0f ? cfg->dof[0] : dist, cfg->dof[1], cfg->dof[2], cfg->dof[3]);
        post.color_map = image_sampled_id(g, targets[T_COL]);
        post.aux_map   = image_sampled_id(g, targets[T_AUX]);
        FG_PASS(fg, p, .name = "dof prep", .pipe = p_dp, .width = hw, .height = hh,
                .colors = { rt_write(fg_dp) }, .images = { tex(fg_col), tex(fg_aux) }) { draw_push(p, post, 3, 1); }
        post.dof_map = image_sampled_id(g, dof_prep);
        FG_PASS(fg, p, .name = "dof gather", .pipe = p_dg, .width = hw, .height = hh,
                .colors = { rt_write(fg_db) }, .images = { tex(fg_dp) }) { draw_push(p, post, 3, 1); }

        mu_vec4_make(post.texel, 1.0f / (float)info.width, 1.0f / (float)info.height, 1.0f / (float)info.width, 1.0f / (float)info.height);
        mu_vec4_make(post.ink, cfg->ink_color[0], cfg->ink_color[1], cfg->ink_color[2], cfg->ink_color[3]);
        mu_vec4_make(post.edges, cfg->edge_thresh[0], cfg->edge_thresh[1], cfg->edge_thresh[2], cfg->edge_thresh[3]);
        mu_vec4_make(post.grade, cfg->grade[0], cfg->grade[1], cfg->grade[2], cfg->grade[3]);
        post.color_map = image_sampled_id(g, targets[T_COL]);
        post.aux_map   = image_sampled_id(g, targets[T_AUX]);
        post.id_map    = image_sampled_id(g, targets[T_ID]);
        post.bloom_map = image_sub_sampled_id(g, SUB(bloom));
        post.dof_map   = image_sampled_id(g, dof_blur);

        Image outs[2] = { frame_image(g), targets[T_SHOT] };
        uint32_t out_n = 1u + (uint32_t)capture;
        for (uint32_t i = 0; i < out_n; ++i)
        {
            FgImage fg_out = (i == 0) ? fg_swapchain(fg, outs[0])
                                      : fg_import_ex(fg, outs[1], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, false);
            FG_PASS(fg, p, .name = "composite", .pipe = p_cmp, .colors = { rt_write(fg_out) },
                    .images = { tex(fg_col), tex(fg_aux), tex(fg_id), tex(fg_blm), tex(fg_db) }, .has_side_effects = true) {
                draw_push(p, post, 3, 1);
            }
        }
        fg_execute(fg, NULL);
        frame_end(g);

        if (capture)
        {
            pixels = (uint8_t *)realloc(pixels, (size_t)info.width * info.height * 4u);
            Readback *rb = readback_image(g, SUB(targets[T_SHOT]), (DataSpan){ pixels, info.width * info.height * 4u });
            readback_ready(g, rb, true);
            readback_release(g, rb);
            stbi_write_png(shot_path, (int)info.width, (int)info.height, 4, pixels, (int)info.width * 4);
            log_info("wrote %s (%ux%u)", shot_path, info.width, info.height);
        }
    }

    gpu_wait_idle(g);
    free(pixels); free(mg);
    fg_destroy(fg);
    gpu_destroy(g);
    platform_destroy(win);
    return 0;
}
