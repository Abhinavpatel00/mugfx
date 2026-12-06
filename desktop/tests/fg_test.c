#include "../../mu_lib/mu/mu_macros.h"
#include "../../mu_lib/mu/mu_math.h"
#include "../fg.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

PUSH(FgTestPush,
    mu_mat4  view_proj;
    uint64_t instances;
    uint32_t vertex_offset;
    uint32_t index_offset;
    uint32_t texture_id;
    uint32_t sampler_id;
    uint32_t storage_id;
    float    time;
);
_Static_assert(sizeof(FgTestPush) < MAX_PUSH_CONSTANTS, "PUSH macro no longer pads to 256 bytes");

/* fg_dump_plan into a string, so tests can look at the blame lines. */
static const char *plan_text(const Fg *fg) {
    static char buf[16384];
    FILE *t = tmpfile();
    assert(t);
    fg_dump_plan(fg, t);
    rewind(t);
    size_t n = fread(buf, 1, sizeof buf - 1u, t);
    buf[n] = '\0';
    fclose(t);
    return buf;
}

static void storage_pass(Fg *fg, Pipe pipe, const char *name, FgImageUse a, FgImageUse b, FgImage target, bool run) {
    FG_PASS(fg, p, .name = name, .kind = PASS_COMPUTE, .pipe = pipe, .images = { a, b }) {
        if (run) {
            FgTestPush pc = { .storage_id = fg_storage_id(fg, target) };
            dispatch_push(p, pc, 8, 8, 1);
        }
    }
}

int main(void) {
    enum { W = 64, H = 64 };
    Gpu *g = gpu_create(&(GpuDesc){
        .name = "fg_test", .width = W, .height = H, .enable_validation = true
    });
    assert(g);

    ShaderId vs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "vs_fullscreen", .stage = STAGE_VERTEX });
    ShaderId fs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "fs_blit", .stage = STAGE_FRAGMENT });
    ShaderId cs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "cs_pattern", .stage = STAGE_COMPUTE });

    Pipe gfx_pipe  = pipe_gfx(g, vs, fs, FMT_RGBA8_UNORM);
    Pipe comp_pipe = pipe_compute(g, cs);
    Sampler samp   = sampler_nearest_clamp(g);
    uint32_t samp_id = sampler_id(g, samp);

    Image pat = image_create(g, &(ImageDesc){
        .name = "manual_pat", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
        .usage = IMG_STORAGE | IMG_SAMPLED
    });
    Image out_img = image_create(g, &(ImageDesc){
        .name = "manual_out", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC
    });

    /* 1. Manual HAL: GPU_COMP / GPU_GFX + gpu_bar_* presets + GpuEvent split barrier */
    GpuEvent ev = gpu_event_create(g);
    GpuCmd *cmd = gpu_cmd_begin(g);
    assert(cmd);

    GPU_COMP(cmd, p, .name = "manual_compute", .pipe = comp_pipe,
             .img_barriers = { gpu_bar_to_storage_write(pat, STAGE_COMPUTE) }) {
        FgTestPush cp = { .storage_id = image_storage_id(g, pat) };
        dispatch_push(p, cp, W / 8, H / 8, 1);
    }

    GpuImgBarrier pat_to_samp = gpu_bar_storage_to_sampled_region(pat, STAGE_COMPUTE, STAGE_FRAGMENT);
    gpu_cmd_signal_event(cmd, ev, &pat_to_samp, 1, NULL, 0);
    gpu_cmd_wait_event(cmd, ev, &pat_to_samp, 1, NULL, 0);

    GPU_GFX(cmd, p, .name = "manual_blit", .pipe = gfx_pipe,
            .colors = { gpu_attach_clear(out_img, 0, 0, 0, 1) },
            .img_barriers = { gpu_bar_undefined_to_color(out_img) }) {
        FgTestPush gp = { .texture_id = image_sampled_id(g, pat), .sampler_id = samp_id };
        draw_push(p, gp, 3, 1);
    }
    assert(gpu_cmd_end_and_submit(g, cmd));

    /* 2. FrameGraph inline FG_PASS, immediate bindless IDs, Read Access Groups,
          cross-format VkDeviceMemory heap aliasing, and steady-state plan cache */
    Fg *fg = fg_create(g);
    assert(fg);

    FgStats stats = {0};
    const ImageDesc alias_rgba = {
        .name = "fg_alias_rgba", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
        .usage = IMG_STORAGE | IMG_SAMPLED | IMG_ATTACH
    };
    const ImageDesc alias_hdr = {
        .name = "fg_alias_hdr", .width = W, .height = H, .format = FMT_RGBA16F,
        .usage = IMG_ATTACH | IMG_SAMPLED
    };
    const ImageDesc mip_desc = {
        .name = "fg_mip", .width = W, .height = H, .mips = 2, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED
    };

    for (int f = 0; f < 4; ++f) {
        fg_begin_desc(fg, &(FgDesc){ .name = "test_graph", .sched_mode = FG_SCHED_OPT });

        FgImage fg_a    = fg_transient(fg, &alias_rgba);
        FgImage fg_b    = fg_transient(fg, &alias_hdr);
        FgImage fg_c    = fg_transient(fg, &alias_rgba);
        FgImage fg_mip  = fg_transient(fg, &mip_desc);
        FgImage fg_dead = fg_transient(fg, &alias_rgba);
        FgImage fg_out  = fg_import(fg, out_img);

        FG_PASS(fg, p, .name = "fg_compute_a", .pipe = comp_pipe, .images = { img_w(fg_a) }) {
            FgTestPush p0 = { .storage_id = fg_storage_id(fg, fg_a) };
            assert(p0.storage_id != 0);
            dispatch_push(p, p0, W / 8, H / 8, 1);
        }

        FG_PASS(fg, p, .name = "fg_blit_b", .pipe = gfx_pipe,
                .colors = { rt_clear(fg_b, 0, 0, 0, 1) },
                .images = { tex(fg_a) }) {
            FgTestPush p1 = { .texture_id = fg_id(fg, fg_a), .sampler_id = samp_id };
            assert(p1.texture_id != 0);
            draw_push(p, p1, 3, 1);
        }

        FG_PASS(fg, p, .name = "fg_dead", .pipe = gfx_pipe,
                .colors = { rt_clear(fg_dead, 1, 0, 0, 1) },
                .images = { tex(fg_b) }) {
            FgTestPush pd = { .texture_id = fg_id(fg, fg_b), .sampler_id = samp_id };
            draw_push(p, pd, 3, 1);
        }

        FG_PASS(fg, p, .name = "fg_blit_c", .pipe = gfx_pipe,
                .colors = { rt_clear(fg_c, 0, 0, 0, 1) },
                .images = { tex(fg_b) }) {
            FgTestPush p3 = { .texture_id = fg_id(fg, fg_b), .sampler_id = samp_id };
            draw_push(p, p3, 3, 1);
        }

        FG_PASS(fg, p, .name = "fg_mip0", .pipe = gfx_pipe,
                .colors = { rt_mip(fg_mip, 0, LOAD_CLEAR) },
                .images = { tex(fg_c) }) {
            FgTestPush p4 = { .texture_id = fg_id(fg, fg_c), .sampler_id = samp_id };
            draw_push(p, p4, 3, 1);
        }

        FG_PASS(fg, p, .name = "fg_mip1", .pipe = gfx_pipe,
                .width  = W / 2, .height = H / 2,
                .colors = { rt_mip(fg_mip, 1, LOAD_CLEAR) },
                .images = { tex_mip(fg_mip, 0, 1) }) {
            FgTestPush p5 = { .texture_id = fg_sub_id(fg, FG_SUB_MIP(fg_mip, 0, 1)), .sampler_id = samp_id };
            draw_push(p, p5, 3, 1);
        }

        FG_PASS(fg, p, .name = "fg_final", .pipe = gfx_pipe,
                .colors = { rt_clear(fg_out, 0, 0, 0, 1) },
                .images = { tex_mip(fg_mip, 1, 1) },
                .has_side_effects = true) {
            FgTestPush p6 = { .texture_id = fg_sub_id(fg, FG_SUB_MIP(fg_mip, 1, 1)), .sampler_id = samp_id };
            draw_push(p, p6, 3, 1);
        }

        assert(fg_execute(fg, &stats));
        assert(stats.passes_submitted == 6);
        assert(stats.passes_culled == 1);
        assert(stats.alias_heaps >= 1);
        assert(stats.transient_aliased_bytes < stats.transient_unaliased_bytes);
        if (f == 0) {
            assert(!stats.plan_cache_hit);
            fg_dump_json(fg, "/tmp/fg_desktop_plan.json");
            fg_emit_c(fg, "/tmp/fg_desktop_manual.c");
        } else if (f >= 2) {
            assert(stats.plan_cache_hit);
        }
    }

    /* 3. Verify FG_SCHED_EXPLICIT mode keeps dead passes */
    fg_begin_desc(fg, &(FgDesc){ .sched_mode = FG_SCHED_EXPLICIT });
    FgImage fg_x   = fg_transient(fg, &alias_rgba);
    FgImage fg_out = fg_import(fg, out_img);
    FgTestPush pe  = { .sampler_id = samp_id };
    FG_PASS(fg, p, .name = "explicit_uncullable", .pipe = gfx_pipe, .colors = { rt_clear(fg_x, 0, 0, 0, 1) })
        draw_push(p, pe, 3, 1);
    FG_PASS(fg, p, .name = "explicit_out", .pipe = gfx_pipe, .colors = { rt_clear(fg_out, 0, 0, 0, 1) })
        draw_push(p, pe, 3, 1);
    assert(fg_execute(fg, &stats));
    assert(stats.passes_submitted == 2 && stats.passes_culled == 0);

    fg_dump_plan(fg, stdout);
    assert(gpu_error(g)[0] == '\0');

    /* 4. Regression: > MAX_IMAGE_USES barriers before one pass */
    {
        const ImageDesc st_desc = { .name = "fg_many", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
                                    .usage = IMG_STORAGE | IMG_SAMPLED };
        for (int f = 0; f < 2; ++f) {
            fg_begin_desc(fg, &(FgDesc){ .name = "many_barriers", .sched_mode = FG_SCHED_EXPLICIT });
            FgImage im[18];
            for (int i = 0; i < 18; ++i) im[i] = fg_transient(fg, &st_desc);
            for (int i = 0; i < 18; ++i)
                storage_pass(fg, comp_pipe, "many_producer", img_w(im[i]), (FgImageUse){0}, im[i], true);
            FgPassDesc c = { .name = "many_consumer", .pipe = gfx_pipe, .has_side_effects = true };
            for (int i = 0; i < 16; ++i) c.images[i] = tex(im[i]);
            for (int i = 0; i < 4; ++i) c.colors[i] = rt_clear(fg_rt(fg, W, H, FMT_RGBA8_UNORM), 0, 0, 0, 1);
            Pass *p = fg_pass(fg, &c);
            FgTestPush pm = { .texture_id = fg_id(fg, im[15]), .sampler_id = samp_id };
            draw_push(p, pm, 3, 1);
            pass_end(p);
            assert(fg_execute(fg, &stats));
            assert(stats.image_barriers == 38);
        }
    }

    /* 5. Regression: array layers are tracked one by one */
    {
        const ImageDesc arr_desc = { .name = "fg_layers", .width = W, .height = H, .layers = 2,
                                     .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_SAMPLED };
        fg_begin_desc(fg, &(FgDesc){ .name = "layers", .sched_mode = FG_SCHED_EXPLICIT });
        FgImage arr  = fg_transient(fg, &arr_desc);
        FgImage sink = fg_import_ex(fg, pat, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImageUse l0 = img_w(arr); l0.layer = 0; l0.layer_count = 1;
        FgImageUse l1 = img_w(arr); l1.layer = 1; l1.layer_count = 1;
        FgImageUse r1 = tex_stages(arr, STAGE_COMPUTE); r1.layer = 1; r1.layer_count = 1;
        storage_pass(fg, comp_pipe, "write_layer0", l0, (FgImageUse){0}, arr, false);
        storage_pass(fg, comp_pipe, "write_layer1", l1, (FgImageUse){0}, arr, false);
        storage_pass(fg, comp_pipe, "read_layer1", r1, img_w(sink), sink, true);
        assert(fg_execute(fg, &stats));
        const char *plan = plan_text(fg);
        assert(!strstr(plan, "WAW"));
        assert(stats.waves == 2 && stats.barrier_batches == 2);
    }

    /* 6. Regression: FG_SCHED_OPT batches barriers per wave */
    {
        const ImageDesc st_desc = { .name = "fg_wave", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
                                    .usage = IMG_STORAGE | IMG_SAMPLED };
        Image ox_img = image_create(g, &st_desc), oy_img = image_create(g, &st_desc);
        fg_begin_desc(fg, &(FgDesc){ .name = "waves", .sched_mode = FG_SCHED_OPT });
        FgImage x  = fg_transient(fg, &st_desc), y = fg_transient(fg, &st_desc);
        FgImage ox = fg_import_ex(fg, ox_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImage oy = fg_import_ex(fg, oy_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        storage_pass(fg, comp_pipe, "A_write_x", img_w(x), (FgImageUse){0}, x, true);
        storage_pass(fg, comp_pipe, "C_read_x", img_r(x), img_w(ox), ox, true);
        storage_pass(fg, comp_pipe, "B_write_y", img_w(y), (FgImageUse){0}, y, true);
        storage_pass(fg, comp_pipe, "D_read_y", img_r(y), img_w(oy), oy, true);
        assert(fg_execute(fg, &stats));
        assert(stats.passes_reordered >= 1);
        assert(stats.waves == 2);
        assert(stats.barrier_batches == 2);
        assert(stats.transient_aliased_bytes == stats.transient_unaliased_bytes);
        gpu_wait_idle(g);
        image_destroy(g, ox_img);
        image_destroy(g, oy_img);
    }
    assert(gpu_error(g)[0] == '\0');

    fg_destroy(fg);
    gpu_event_destroy(g, ev);
    image_destroy(g, out_img);
    image_destroy(g, pat);
    sampler_destroy(g, samp);
    pipe_destroy(g, gfx_pipe);
    pipe_destroy(g, comp_pipe);
    gpu_destroy(g);
    return 0;
}
