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
static const char *plan_text(const FrameGraph *fg) {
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

static void storage_pass(FrameGraph *fg, Pipe pipe, const char *name, FgImageUse a, FgImageUse b, FgImage target, bool run) {
    Pass *p = fg_pass(fg, &(FgPassDesc){ .name = name, .kind = PASS_COMPUTE, .pipe = pipe, .images = { a, b } });
    if (run) {
        FgTestPush pc = { .storage_id = fg_storage_id(fg, target) };
        dispatch(p, BYTE_SPAN(pc), 8, 8, 1);
    }
    pass_end(p);
}

int main(void) {
    enum { W = 64, H = 64 };
    Gpu *g = gpu_create(&(GpuDesc){
        .name = "fg_test",
        .width = W,
        .height = H,
        .enable_validation = true
    });
    assert(g);

    ShaderId vs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "vs_fullscreen", .stage = STAGE_VERTEX });
    ShaderId fs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "fs_blit", .stage = STAGE_FRAGMENT });
    ShaderId cs = shader_load(g, &(ShaderDesc){ .path = "tests/smoke.slang", .entry = "cs_pattern", .stage = STAGE_COMPUTE });

    Pipe gfx_pipe  = pipe_graphics(g, vs, fs);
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

    /* 1. Manual HAL: gpu_pass_compute + gpu_bar_* presets + GpuEvent split barrier + pass_end */
    GpuEvent ev = gpu_event_create(g);
    GpuCmd *cmd = gpu_cmd_begin(g);
    assert(cmd);

    Pass *p = gpu_pass_compute(cmd, &(GpuComputePass){
        .name = "manual_compute",
        .pipe = comp_pipe,
        .img_barriers = { gpu_bar_to_storage_write(pat, STAGE_COMPUTE) },
    });
    FgTestPush manual_cpush = { .storage_id = image_storage_id(g, pat) };
    dispatch(p, BYTE_SPAN(manual_cpush), W / 8, H / 8, 1);
    pass_end(p);

    GpuImgBarrier pat_to_samp = gpu_bar_storage_to_sampled_region(pat, STAGE_COMPUTE, STAGE_FRAGMENT);
    gpu_cmd_signal_event(cmd, ev, &pat_to_samp, 1, NULL, 0);
    gpu_cmd_wait_event(cmd, ev, &pat_to_samp, 1, NULL, 0);

    p = gpu_pass_graphics(cmd, &(GpuGraphicsPass){
        .name = "manual_blit",
        .pipe = gfx_pipe,
        .colors = { gpu_attach_clear(out_img, 0.0f, 0.0f, 0.0f, 1.0f) },
        .img_barriers = { gpu_bar_undefined_to_color(out_img) },
    });
    FgTestPush manual_gpush = { .texture_id = image_sampled_id(g, pat), .sampler_id = samp_id };
    draw(p, BYTE_SPAN(manual_gpush), 3, 1);
    pass_end(p);
    assert(gpu_cmd_end_and_submit(g, cmd));

    /* 2. FrameGraph inline 1-loop (fg_pass / pass_end), immediate bindless IDs, Read Access Groups,
          cross-format VkDeviceMemory heap aliasing, and steady-state plan cache */
    FrameGraph *fg = fg_create(g);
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

        FgImage fg_a    = fg_transient_image(fg, &alias_rgba);
        FgImage fg_b    = fg_transient_image(fg, &alias_hdr);
        FgImage fg_c    = fg_transient_image(fg, &alias_rgba); /* disjoint -> aliases heap bytes with fg_a/fg_b! */
        FgImage fg_mip  = fg_transient_image(fg, &mip_desc);
        FgImage fg_dead = fg_transient_image(fg, &alias_rgba);
        FgImage fg_out  = fg_import_color(fg, out_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        /* Pass 0: compute -> fg_a */
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "fg_compute_a",
            .pipe   = comp_pipe,
            .images = { fg_use_storage_write(fg_a, STAGE_COMPUTE) },
        });
        FgTestPush p0 = { .storage_id = fg_storage_id(fg, fg_a) };
        assert(p0.storage_id != 0);
        dispatch(p, BYTE_SPAN(p0), W / 8, H / 8, 1);
        pass_end(p);

        /* Pass 1 & Pass 2: both read fg_a -> merged Read Access Group, 0 RAR barrier */
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "fg_blit_b",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_clear(fg_b, 0, 0, 0, 1) },
            .images = { fg_use_sampled(fg_a) },
        });
        FgTestPush p1 = { .texture_id = fg_sampled_id(fg, fg_a), .sampler_id = samp_id };
        assert(p1.texture_id != 0);
        draw(p, BYTE_SPAN(p1), 3, 1);
        pass_end(p);

        p = fg_pass(fg, &(FgPassDesc){
            .name   = "fg_dead",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_clear(fg_dead, 1, 0, 0, 1) },
            .images = { fg_use_sampled(fg_b) },
        });
        FgTestPush pd = { .texture_id = fg_sampled_id(fg, fg_b), .sampler_id = samp_id };
        draw(p, BYTE_SPAN(pd), 3, 1);
        pass_end(p);

        /* Pass 3: fg_b -> fg_c (cross-format alias with fg_a!) */
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "fg_blit_c",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_clear(fg_c, 0, 0, 0, 1) },
            .images = { fg_use_sampled(fg_b) },
        });
        FgTestPush p3 = { .texture_id = fg_sampled_id(fg, fg_b), .sampler_id = samp_id };
        draw(p, BYTE_SPAN(p3), 3, 1);
        pass_end(p);

        /* Pass 4: fg_c -> fg_mip mip 0 */
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "fg_mip0",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_mip(fg_mip, 0, LOAD_CLEAR) },
            .images = { fg_use_sampled(fg_c) },
        });
        FgTestPush p4 = { .texture_id = fg_sampled_id(fg, fg_c), .sampler_id = samp_id };
        draw(p, BYTE_SPAN(p4), 3, 1);
        pass_end(p);

        /* Pass 5: fg_mip mip 0 -> fg_mip mip 1 */
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "fg_mip1",
            .pipe   = gfx_pipe,
            .width  = W / 2, .height = H / 2,
            .colors = { fg_attach_mip(fg_mip, 1, LOAD_CLEAR) },
            .images = { fg_use_sampled_mip(fg_mip, 0, 1) },
        });
        FgTestPush p5 = { .texture_id = fg_sub_sampled_id(fg, FG_SUB_MIP(fg_mip, 0, 1)), .sampler_id = samp_id };
        draw(p, BYTE_SPAN(p5), 3, 1);
        pass_end(p);

        /* Pass 6: fg_mip mip 1 -> out */
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "fg_final",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_clear(fg_out, 0, 0, 0, 1) },
            .images = { fg_use_sampled_mip(fg_mip, 1, 1) },
            .has_side_effects = true
        });
        FgTestPush p6 = { .texture_id = fg_sub_sampled_id(fg, FG_SUB_MIP(fg_mip, 1, 1)), .sampler_id = samp_id };
        draw(p, BYTE_SPAN(p6), 3, 1);
        pass_end(p);

        assert(fg_execute(fg, &stats));
        assert(stats.passes_submitted == 6);
        assert(stats.passes_culled == 1);
        assert(stats.alias_heaps >= 1);
        assert(stats.transient_aliased_bytes < stats.transient_unaliased_bytes);
        if (f == 0) {
            assert(!stats.plan_cache_hit);
            fg_dump_json(fg, "/tmp/fg_desktop_plan.json");
            fg_emit_c(fg, "/tmp/fg_desktop_manual.c");
        } else {
            assert(stats.plan_cache_hit);
        }
    }

    /* 3. Verify FG_SCHED_DECLARED and FG_SCHED_EXPLICIT modes cleanly */
    fg_begin_desc(fg, &(FgDesc){ .sched_mode = FG_SCHED_EXPLICIT, .disable_aliasing = false });
    FgImage fg_x   = fg_transient_image(fg, &alias_rgba);
    FgImage fg_out = fg_import_color(fg, out_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    p = fg_pass(fg, &(FgPassDesc){ .name = "explicit_uncullable", .pipe = gfx_pipe, .colors = { fg_attach_clear(fg_x, 0, 0, 0, 1) } });
    FgTestPush pe = { .sampler_id = samp_id };
    draw(p, BYTE_SPAN(pe), 3, 1);
    pass_end(p);
    p = fg_pass(fg, &(FgPassDesc){ .name = "explicit_out", .pipe = gfx_pipe, .colors = { fg_attach_clear(fg_out, 0, 0, 0, 1) } });
    draw(p, BYTE_SPAN(pe), 3, 1);
    pass_end(p);
    assert(fg_execute(fg, &stats));
    assert(stats.passes_submitted == 2 && stats.passes_culled == 0);

    fg_dump_plan(fg, stdout);
    assert(gpu_error(g)[0] == '\0');

    /* 4. Regression: more than MAX_IMAGE_USES barriers before one pass. 18 storage
          images are written, then one graphics pass samples 16 of them and clears
          4 transient targets: 16 + 4 barriers on that pass, 38 in the plan.
          These used to be dropped past 16 while the state was still updated. */
    {
        const ImageDesc st_desc = { .name = "fg_many", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
                                    .usage = IMG_STORAGE | IMG_SAMPLED };
        const ImageDesc rt_desc = { .name = "fg_many_rt", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
                                    .usage = IMG_ATTACH | IMG_SAMPLED };
        for (int f = 0; f < 2; ++f) {
            fg_begin_desc(fg, &(FgDesc){ .name = "many_barriers", .sched_mode = FG_SCHED_EXPLICIT });
            FgImage im[18];
            for (int i = 0; i < 18; ++i) im[i] = fg_transient_image(fg, &st_desc);
            for (int i = 0; i < 18; ++i)
                storage_pass(fg, comp_pipe, "many_producer", fg_use_storage_write(im[i], STAGE_COMPUTE), (FgImageUse){0}, im[i], true);
            FgPassDesc c = { .name = "many_consumer", .pipe = gfx_pipe, .has_side_effects = true };
            for (int i = 0; i < 16; ++i) c.images[i] = fg_use_sampled(im[i]);
            for (int i = 0; i < 4; ++i) c.colors[i] = fg_attach_clear(fg_transient_image(fg, &rt_desc), 0, 0, 0, 1);
            p = fg_pass(fg, &c);
            FgTestPush pm = { .texture_id = fg_sampled_id(fg, im[15]), .sampler_id = samp_id };
            draw(p, BYTE_SPAN(pm), 3, 1);
            pass_end(p);
            assert(fg_execute(fg, &stats));
            assert(stats.image_barriers == 38);
        }
    }

    /* 5. Regression: array layers are tracked one by one. Writing layer 1 after
          layer 0 is a first use of layer 1 (UNDEFINED -> GENERAL), not a WAW on
          layer 0, and the two writes need no barrier between them. */
    {
        const ImageDesc arr_desc = { .name = "fg_layers", .width = W, .height = H, .layers = 2,
                                     .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_SAMPLED };
        fg_begin_desc(fg, &(FgDesc){ .name = "layers", .sched_mode = FG_SCHED_EXPLICIT });
        FgImage arr  = fg_transient_image(fg, &arr_desc);
        FgImage sink = fg_import_image(fg, pat, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImageUse l0 = fg_use_storage_write(arr, STAGE_COMPUTE); l0.layer = 0; l0.layer_count = 1;
        FgImageUse l1 = fg_use_storage_write(arr, STAGE_COMPUTE); l1.layer = 1; l1.layer_count = 1;
        FgImageUse r1 = fg_use_sampled(arr); r1.stages = STAGE_COMPUTE; r1.layer = 1; r1.layer_count = 1;
        storage_pass(fg, comp_pipe, "write_layer0", l0, (FgImageUse){0}, arr, false);
        storage_pass(fg, comp_pipe, "write_layer1", l1, (FgImageUse){0}, arr, false);
        storage_pass(fg, comp_pipe, "read_layer1", r1, fg_use_storage_write(sink, STAGE_COMPUTE), sink, true);
        assert(fg_execute(fg, &stats));
        const char *plan = plan_text(fg);
        assert(!strstr(plan, "WAW"));
        assert(stats.waves == 2 && stats.barrier_batches == 2);
    }

    /* 6. Regression: FG_SCHED_OPT batches barriers per wave. A->C and B->D are
          independent chains: 2 waves {A,B} {C,D}, so 2 barrier batches, not 4. */
    {
        const ImageDesc st_desc = { .name = "fg_wave", .width = W, .height = H, .format = FMT_RGBA8_UNORM,
                                    .usage = IMG_STORAGE | IMG_SAMPLED };
        Image ox_img = image_create(g, &st_desc), oy_img = image_create(g, &st_desc);
        fg_begin_desc(fg, &(FgDesc){ .name = "waves", .sched_mode = FG_SCHED_OPT });
        FgImage x  = fg_transient_image(fg, &st_desc), y = fg_transient_image(fg, &st_desc);
        FgImage ox = fg_import_image(fg, ox_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImage oy = fg_import_image(fg, oy_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        storage_pass(fg, comp_pipe, "A_write_x", fg_use_storage_write(x, STAGE_COMPUTE), (FgImageUse){0}, x, true);
        storage_pass(fg, comp_pipe, "C_read_x", fg_use_storage_read(x, STAGE_COMPUTE), fg_use_storage_write(ox, STAGE_COMPUTE), ox, true);
        storage_pass(fg, comp_pipe, "B_write_y", fg_use_storage_write(y, STAGE_COMPUTE), (FgImageUse){0}, y, true);
        storage_pass(fg, comp_pipe, "D_read_y", fg_use_storage_read(y, STAGE_COMPUTE), fg_use_storage_write(oy, STAGE_COMPUTE), oy, true);
        assert(fg_execute(fg, &stats));
        assert(stats.passes_reordered >= 1);
        assert(stats.waves == 2);
        assert(stats.barrier_batches == 2);
        /* x and y live in the same wave, so they must not share memory */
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
