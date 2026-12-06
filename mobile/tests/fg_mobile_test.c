#include "vk_mobile.h"
#include "fg_mobile.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static DataSpan read_spv(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz > 0);
    rewind(f);
    void *buf = malloc((size_t)sz);
    assert(buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    return (DataSpan){ .data = buf, .size = (size_t)sz };
}

static bool file_nonempty(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fclose(f);
    return sz > 0;
}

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

static void empty_compute(Fg *fg, Pipe pipe, const char *name, FgImageUse a, FgImageUse b) {
    Pass *p = fg_pass(fg, &(FgPassDesc){ .name = name, .kind = PASS_COMPUTE, .pipe = pipe, .images = { a, b } });
    assert(p);
    pass_end(p);
}

int main(int argc, char **argv) {
    assert(argc == 6);
    Gpu *g = gpu_create(&(GpuDesc){ .enable_validation = true });
    assert(g);

    DataSpan vs_spv   = read_spv(argv[1]);
    DataSpan fs_spv   = read_spv(argv[2]);
    DataSpan gbuf_spv = read_spv(argv[3]);
    DataSpan tile_spv = read_spv(argv[4]);
    DataSpan cs_spv   = read_spv(argv[5]);

    ShaderId vs      = shader_load_code(g, vs_spv, STAGE_VERTEX);
    ShaderId fs      = shader_load_code(g, fs_spv, STAGE_FRAGMENT);
    ShaderId gbuf_fs = shader_load_code(g, gbuf_spv, STAGE_FRAGMENT);
    ShaderId tile_fs = shader_load_code(g, tile_spv, STAGE_FRAGMENT);
    ShaderId cs      = shader_load_code(g, cs_spv, STAGE_COMPUTE);
    assert(vs && fs && gbuf_fs && tile_fs && cs);

    Pipe gfx_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs, .fragment = fs,
        .format = { .color_count = 1, .colors = { FMT_RGBA8_UNORM } },
        .state  = draw_state_opaque(SC_1, CULL_NONE)
    });
    Pipe hdr_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs, .fragment = fs,
        .format = { .color_count = 1, .colors = { FMT_RGBA16F } },
        .state  = draw_state_opaque(SC_1, CULL_NONE)
    });
    PassFormat merged_fmt = {
        .color_count = 2,
        .colors      = { FMT_RGBA8_UNORM, FMT_RGBA8_UNORM },
        .subpass_count = 2,
        .subpass_color_masks = { 0x3, 0x2 },
        .subpass_input_masks = { 0x0, 0x1 },
    };
    PassFormat fmt_sub0 = merged_fmt;
    fmt_sub0.subpass_index = 0;
    fmt_sub0.input_attachment_mask = 0x0;
    Pipe gbuf_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs, .fragment = gbuf_fs,
        .format = fmt_sub0,
        .state  = draw_state_opaque(SC_1, CULL_NONE)
    });
    PassFormat fmt_sub1 = merged_fmt;
    fmt_sub1.subpass_index = 1;
    fmt_sub1.input_attachment_mask = 0x1;
    Pipe tile_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs, .fragment = tile_fs,
        .format = fmt_sub1,
        .state  = draw_state_opaque(SC_1, CULL_NONE)
    });
    Pipe comp_pipe = pipe_create(g, &(PipeDesc){ .compute = cs });
    assert(HANDLE_VALID(gfx_pipe) && HANDLE_VALID(hdr_pipe) && HANDLE_VALID(gbuf_pipe) &&
           HANDLE_VALID(tile_pipe) && HANDLE_VALID(comp_pipe));
    assert(gpu_pipe_is_graphics(g, gfx_pipe));
    assert(!gpu_pipe_is_graphics(g, comp_pipe));

    Sampler samp = sampler_create(g, &(SamplerDesc){
        .min_filter = FILT_LINEAR, .mag_filter = FILT_LINEAR, .mip_filter = FILT_NEAREST,
        .addr_u = ADDR_CLAMP, .addr_v = ADDR_CLAMP, .addr_w = ADDR_CLAMP
    });
    assert(HANDLE_VALID(samp));

    // 1. Test overhauled manual HAL: gpu_pass_graphics + gpu_bar_* + gpu_attach_* + pass_end + GpuEvent
    Image manual_img = image_create(g, &(ImageDesc){
        .width = 8, .height = 8, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC
    });
    Image manual_out = image_create(g, &(ImageDesc){
        .width = 8, .height = 8, .format = FMT_RGBA8_UNORM,
        .usage = IMG_STORAGE | IMG_SAMPLED
    });
    assert(HANDLE_VALID(manual_img) && HANDLE_VALID(manual_out));

    GpuEvent split_ev = gpu_event_create(g);
    assert(split_ev.index != 0);

    GpuCmd *cmd = gpu_cmd_begin(g);
    assert(cmd);
    Pass *gp = gpu_pass_graphics(cmd, &(GpuGraphicsPass){
        .name   = "manual_clear",
        .pipe   = gfx_pipe,
        .colors = { gpu_attach_clear(manual_img, 0.25f, 0.5f, 0.75f, 1.0f) },
        .img_barriers = { gpu_bar_undefined_to_color(manual_img) },
    });
    assert(gp);
    draw(gp, SPAN_NIL, 3, 1);
    pass_end(gp);

    GpuImgBarrier split_bar[2] = {
        gpu_bar_color_to_sampled(manual_img, STAGE_COMPUTE),
        gpu_bar_to_storage_write(manual_out, STAGE_COMPUTE),
    };
    gpu_cmd_signal_event(cmd, split_ev, split_bar, 2, NULL, 0);
    gpu_cmd_wait_event(cmd, split_ev, split_bar, 2, NULL, 0);

    Pass *cp = gpu_pass_compute(cmd, &(GpuComputePass){
        .name = "manual_copy",
        .pipe = comp_pipe,
    });
    assert(cp);
    bind_sampled_image(cp, SUB(manual_img));
    bind_sampler(cp, samp);
    bind_storage_image(cp, SUB(manual_out));
    dispatch(cp, SPAN_NIL, 8, 8, 1);
    pass_end(cp);
    assert(gpu_cmd_end_and_submit(g, cmd));
    gpu_event_destroy(g, split_ev);

    // 2. Test zero-bindless fg_mobile.h over 4 frames:
    //    - Dead pass culling + dead attachment STORE_DISCARD
    //    - TBDR subpass fusion (gbuffer -> tile_composite via FG_READ_TILE_INPUT)
    //    - Disjoint-lifetime cross-format GpuAliasHeap aliasing (gbuf_color aliases with late_rt RGBA16F)
    //    - Read Access Group RAR barrier skip (comp_read_a + comp_read_b reading tonemap_rt)
    //    - Steady-state plan cache hits on f >= 1 + immediate fg_image(fg, ...) handles
    Image out_img_a = image_create(g, &(ImageDesc){
        .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_XFER_SRC
    });
    Image out_img_b = image_create(g, &(ImageDesc){
        .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_XFER_SRC
    });
    Buffer out_buf = buffer_device(g, 64);
    assert(HANDLE_VALID(out_img_a) && HANDLE_VALID(out_img_b) && HANDLE_VALID(out_buf));

    Fg *fg = fg_create(g);
    assert(fg);
    FgStats stats = {0};

    for (int f = 0; f < 4; ++f) {
        fg_begin_desc(fg, &(FgDesc){ .name = "mobile_frame", .sched_mode = FG_SCHED_DECLARED });

        FgImage dead_img = fg_transient_image(fg, &(ImageDesc){
            .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED
        });
        FgImage early_rt = fg_transient_image(fg, &(ImageDesc){
            .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED
        });
        FgImage gbuf_color = fg_transient_image(fg, &(ImageDesc){
            .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_INPUT_ATTACH
        });
        FgImage tonemap_rt = fg_transient_image(fg, &(ImageDesc){
            .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED
        });
        FgImage late_rt = fg_transient_image(fg, &(ImageDesc){
            .width = 64, .height = 64, .format = FMT_RGBA16F, .usage = IMG_ATTACH | IMG_SAMPLED
        });
        FgImage fg_out_a = fg_import_image(fg, out_img_a, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImage fg_out_b = fg_import_image(fg, out_img_b, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgBuffer fg_out_buf = fg_import_buffer(fg, out_buf, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0);

        // Immediate handles valid before fg_compile/fg_execute (no bindless!)
        assert(HANDLE_VALID(fg_image(fg, gbuf_color)));
        assert(HANDLE_VALID(fg_image(fg, tonemap_rt)));
        assert(HANDLE_VALID(fg_image(fg, late_rt)));

        Pass *p = fg_pass(fg, &(FgPassDesc){
            .name   = "dead_pass",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_clear(dead_img, 1, 0, 0, 1) },
        });
        assert(p);
        draw(p, SPAN_NIL, 3, 1);
        pass_end(p);

        p = fg_pass(fg, &(FgPassDesc){
            .name   = "early_pass",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_clear(early_rt, 0.3f, 0.3f, 0.3f, 1.0f) },
        });
        assert(p);
        draw(p, SPAN_NIL, 3, 1);
        pass_end(p);

        p = fg_pass(fg, &(FgPassDesc){
            .name   = "gbuffer_pass",
            .pipe   = gbuf_pipe,
            .colors = {
                fg_attach_clear(gbuf_color, 0.2f, 0.4f, 0.6f, 1.0f),
                fg_attach_clear(tonemap_rt, 0.0f, 0.0f, 0.0f, 1.0f),
            },
            .images = { fg_use_sampled(early_rt) },
        });
        assert(p);
        draw(p, SPAN_NIL, 3, 1);
        pass_end(p);

        p = fg_pass(fg, &(FgPassDesc){
            .name   = "tile_composite",
            .pipe   = tile_pipe,
            .colors = {
                fg_attach_load(gbuf_color),
                fg_attach_load(tonemap_rt),
            },
            .images = { fg_use_tile_input(gbuf_color) },
        });
        assert(p);
        bind_tile_input(p, 0, SUB(fg_image(fg, gbuf_color)));
        draw(p, SPAN_NIL, 3, 1);
        pass_end(p);

        // Two consecutive compute readers of tonemap_rt -> Read Access Group skips RAR barrier
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "compute_read_a",
            .pipe   = comp_pipe,
            .images = {
                fg_use_sampled_stages(tonemap_rt, STAGE_COMPUTE),
                fg_use_storage_write(fg_out_a, STAGE_COMPUTE),
            },
            .buffers = { fg_use_storage_buf(fg_out_buf, FG_WRITE_STORAGE, STAGE_COMPUTE) },
        });
        assert(p);
        bind_sampled_image(p, SUB(fg_image(fg, tonemap_rt)));
        bind_sampler(p, samp);
        bind_storage_image(p, SUB(fg_image(fg, fg_out_a)));
        dispatch(p, SPAN_NIL, 8, 8, 1);
        pass_end(p);

        // Uses late_rt (RGBA16F) AFTER gbuf_color is dead -> aliases gbuf_color's heap!
        p = fg_pass(fg, &(FgPassDesc){
            .name   = "late_fx_pass",
            .pipe   = hdr_pipe,
            .colors = { fg_attach_clear(late_rt, 0.1f, 0.2f, 0.3f, 1.0f) },
        });
        assert(p);
        draw(p, SPAN_NIL, 3, 1);
        pass_end(p);

        p = fg_pass(fg, &(FgPassDesc){
            .name   = "compute_read_b",
            .pipe   = comp_pipe,
            .images = {
                fg_use_sampled_stages(tonemap_rt, STAGE_COMPUTE),
                fg_use_sampled_stages(late_rt, STAGE_COMPUTE),
                fg_use_storage_write(fg_out_b, STAGE_COMPUTE),
            },
        });
        assert(p);
        bind_sampled_image(p, SUB(fg_image(fg, tonemap_rt)));
        bind_sampler(p, samp);
        bind_storage_image(p, SUB(fg_image(fg, fg_out_b)));
        dispatch(p, SPAN_NIL, 8, 8, 1);
        pass_end(p);

        assert(fg_execute(fg, &stats));
        assert(stats.passes_culled == 1);
        assert(stats.passes_submitted == 6);
        assert(stats.subpasses_merged == 1);
        assert(stats.alias_heaps >= 1);
        assert(stats.rar_barriers_skipped >= 1);
        assert(stats.transient_aliased_bytes < stats.transient_unaliased_bytes);
        if (f == 0) {
            assert(!stats.plan_cache_hit && stats.transient_reuses >= 1);
        } else {
            assert(stats.plan_cache_hit && stats.transient_allocations == 0);
        }
        if (f == 1) {
            fg_dump_plan(fg, stdout);
            fg_dump_json(fg, "/tmp/fg_mobile_plan.json");
            fg_emit_c(fg, "/tmp/fg_mobile_emitted.c");
            assert(file_nonempty("/tmp/fg_mobile_plan.json"));
            assert(file_nonempty("/tmp/fg_mobile_emitted.c"));
        }
    }

    // 3. Test FG_SCHED_EXPLICIT: keeps dead passes unculled
    {
        fg_begin_desc(fg, &(FgDesc){ .name = "explicit_mode", .sched_mode = FG_SCHED_EXPLICIT });
        FgImage dead_img = fg_transient_image(fg, &(ImageDesc){
            .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED
        });
        Pass *p = fg_pass(fg, &(FgPassDesc){
            .name   = "explicit_clear",
            .pipe   = gfx_pipe,
            .colors = { fg_attach_clear(dead_img, 1, 0, 0, 1) },
        });
        assert(p);
        draw(p, SPAN_NIL, 3, 1);
        pass_end(p);
        FgStats est = {0};
        assert(fg_execute(fg, &est));
        assert(est.passes_culled == 0 && est.passes_submitted == 1);
    }

    // 4. Regression: more than MAX_IMAGE_USES barriers before one render pass.
    //    18 storage images are written, then one render pass samples 16 of them
    //    and clears a target: 17 barriers on that pass, 35 in the plan. The 17th
    //    (the colour target's) used to be dropped while the state was updated.
    {
        const ImageDesc st_desc = { .width = 16, .height = 16, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_SAMPLED };
        const ImageDesc rt_desc = { .width = 16, .height = 16, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED };
        for (int f = 0; f < 2; ++f) {
            fg_begin_desc(fg, &(FgDesc){ .name = "many_barriers", .sched_mode = FG_SCHED_EXPLICIT });
            FgImage im[18];
            for (int i = 0; i < 18; ++i) im[i] = fg_transient_image(fg, &st_desc);
            for (int i = 0; i < 18; ++i)
                empty_compute(fg, comp_pipe, "many_producer", fg_use_storage_write(im[i], STAGE_COMPUTE), (FgImageUse){0});
            FgPassDesc c = { .name = "many_consumer", .pipe = gfx_pipe, .has_side_effects = true,
                             .colors = { fg_attach_clear(fg_transient_image(fg, &rt_desc), 0, 0, 0, 1) } };
            for (int i = 0; i < 16; ++i) c.images[i] = fg_use_sampled(im[i]);
            Pass *p = fg_pass(fg, &c);
            assert(p);
            pass_end(p);
            FgStats ms = {0};
            assert(fg_execute(fg, &ms));
            assert(ms.image_barriers == 35);
        }
    }

    // 5. Regression: array layers are tracked one by one. Writing layer 1 after
    //    layer 0 is a first use of layer 1 (UNDEFINED -> GENERAL), not a WAW, and
    //    the two writes need no barrier between them.
    {
        fg_begin_desc(fg, &(FgDesc){ .name = "layers", .sched_mode = FG_SCHED_EXPLICIT });
        FgImage arr = fg_transient_image(fg, &(ImageDesc){
            .width = 16, .height = 16, .layers = 2, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_SAMPLED
        });
        FgImage sink = fg_import_image(fg, out_img_a, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImageUse l0 = fg_use_storage_write(arr, STAGE_COMPUTE); l0.layer = 0; l0.layer_count = 1;
        FgImageUse l1 = fg_use_storage_write(arr, STAGE_COMPUTE); l1.layer = 1; l1.layer_count = 1;
        FgImageUse r1 = fg_use_sampled(arr); r1.stages = STAGE_COMPUTE; r1.layer = 1; r1.layer_count = 1;
        empty_compute(fg, comp_pipe, "write_layer0", l0, (FgImageUse){0});
        empty_compute(fg, comp_pipe, "write_layer1", l1, (FgImageUse){0});
        empty_compute(fg, comp_pipe, "read_layer1", r1, fg_use_storage_write(sink, STAGE_COMPUTE));
        FgStats ls = {0};
        assert(fg_execute(fg, &ls));
        assert(!strstr(plan_text(fg), "WAW"));
        assert(ls.waves == 2 && ls.barrier_batches == 2);
    }

    // 6. Regression: barriers are batched per wave. A->C and B->D are independent
    //    chains: 2 waves {A,B} {C,D}, so 2 barrier batches, not 4.
    {
        fg_begin_desc(fg, &(FgDesc){ .name = "waves", .sched_mode = FG_SCHED_OPT });
        const ImageDesc wd = { .width = 16, .height = 16, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_SAMPLED };
        FgImage x  = fg_transient_image(fg, &wd), y = fg_transient_image(fg, &wd);
        FgImage ox = fg_import_image(fg, out_img_a, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImage oy = fg_import_image(fg, out_img_b, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        empty_compute(fg, comp_pipe, "A_write_x", fg_use_storage_write(x, STAGE_COMPUTE), (FgImageUse){0});
        empty_compute(fg, comp_pipe, "C_read_x", fg_use_storage_read(x, STAGE_COMPUTE), fg_use_storage_write(ox, STAGE_COMPUTE));
        empty_compute(fg, comp_pipe, "B_write_y", fg_use_storage_write(y, STAGE_COMPUTE), (FgImageUse){0});
        empty_compute(fg, comp_pipe, "D_read_y", fg_use_storage_read(y, STAGE_COMPUTE), fg_use_storage_write(oy, STAGE_COMPUTE));
        FgStats ws = {0};
        assert(fg_execute(fg, &ws));
        assert(ws.passes_reordered >= 1);
        assert(ws.waves == 2 && ws.barrier_batches == 2);
        assert(ws.transient_aliased_bytes == ws.transient_unaliased_bytes); // x and y share a wave: no aliasing
    }

    printf("fg_mobile passed: submitted=%u culled=%u merged=%u heaps=%u rar_skip=%u saved=%lluB->%lluB\n",
           stats.passes_submitted, stats.passes_culled, stats.subpasses_merged,
           stats.alias_heaps, stats.rar_barriers_skipped,
           (unsigned long long)stats.transient_unaliased_bytes,
           (unsigned long long)stats.transient_aliased_bytes);

    fg_destroy(fg);
    sampler_destroy(g, samp);
    image_destroy(g, manual_img);
    image_destroy(g, manual_out);
    image_destroy(g, out_img_a);
    image_destroy(g, out_img_b);
    buffer_destroy(g, out_buf);
    pipe_destroy(g, gfx_pipe);
    pipe_destroy(g, hdr_pipe);
    pipe_destroy(g, gbuf_pipe);
    pipe_destroy(g, tile_pipe);
    pipe_destroy(g, comp_pipe);
    assert(gpu_try_destroy(g));
    free((void *)vs_spv.data);
    free((void *)fs_spv.data);
    free((void *)gbuf_spv.data);
    free((void *)tile_spv.data);
    free((void *)cs_spv.data);
    return 0;
}
