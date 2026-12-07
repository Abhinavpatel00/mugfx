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

    Pipe gfx_pipe  = pipe_gfx(g, vs, fs, FMT_RGBA8_UNORM);
    Pipe hdr_pipe  = pipe_gfx(g, vs, fs, FMT_RGBA16F);
    Pipe comp_pipe = pipe_compute(g, cs);

    PassFormat merged_fmt = {
        .color_count = 2, .colors = { FMT_RGBA8_UNORM, FMT_RGBA8_UNORM },
        .subpass_count = 2,
        .subpass_color_masks = { 0x3, 0x2 },
        .subpass_input_masks = { 0x0, 0x1 },
    };
    PassFormat fmt_sub0 = merged_fmt; fmt_sub0.subpass_index = 0; fmt_sub0.input_attachment_mask = 0x0;
    PassFormat fmt_sub1 = merged_fmt; fmt_sub1.subpass_index = 1; fmt_sub1.input_attachment_mask = 0x1;
    Pipe gbuf_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs, .fragment = gbuf_fs, .format = fmt_sub0, .state = draw_state_opaque(SC_1, CULL_NONE)
    });
    Pipe tile_pipe = pipe_create(g, &(PipeDesc){
        .vertex = vs, .fragment = tile_fs, .format = fmt_sub1, .state = draw_state_opaque(SC_1, CULL_NONE)
    });
    assert(HANDLE_VALID(gfx_pipe) && HANDLE_VALID(hdr_pipe) && HANDLE_VALID(gbuf_pipe) &&
           HANDLE_VALID(tile_pipe) && HANDLE_VALID(comp_pipe));
    assert(gpu_pipe_is_graphics(g, gfx_pipe) && !gpu_pipe_is_graphics(g, comp_pipe));

    Sampler samp = sampler_create(g, &(SamplerDesc){
        .min_filter = FILT_LINEAR, .mag_filter = FILT_LINEAR, .mip_filter = FILT_NEAREST,
        .addr_u = ADDR_CLAMP, .addr_v = ADDR_CLAMP, .addr_w = ADDR_CLAMP
    });
    assert(HANDLE_VALID(samp));

    // 1. Overhauled Manual HAL: GPU_GFX / GPU_COMP + gpu_bar_* + GpuEvent split barrier
    Image manual_img = image_create(g, &(ImageDesc){
        .width = 8, .height = 8, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC
    });
    Image manual_out = image_create(g, &(ImageDesc){
        .width = 8, .height = 8, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_SAMPLED
    });
    GpuEvent split_ev = gpu_event_create(g);
    GpuCmd *cmd = gpu_cmd_begin(g);
    assert(cmd);

    GPU_GFX(cmd, p, .name = "manual_clear", .pipe = gfx_pipe,
            .colors = { gpu_attach_clear(manual_img, 0.25f, 0.5f, 0.75f, 1.0f) },
            .img_barriers = { gpu_bar_undefined_to_color(manual_img) }) {
        draw_n(p, 3);
    }

    GpuImgBarrier split_bar[2] = {
        gpu_bar_color_to_sampled(manual_img, STAGE_COMPUTE),
        gpu_bar_to_storage_write(manual_out, STAGE_COMPUTE),
    };
    gpu_cmd_signal_event(cmd, split_ev, split_bar, 2, NULL, 0);
    gpu_cmd_wait_event(cmd, split_ev, split_bar, 2, NULL, 0);

    GPU_COMP(cmd, p, .name = "manual_copy", .pipe = comp_pipe) {
        bind_sampled_image(p, SUB(manual_img));
        bind_sampler(p, samp);
        bind_storage_image(p, SUB(manual_out));
        dispatch_n(p, 8, 8, 1);
    }
    assert(gpu_cmd_end_and_submit(g, cmd));
    gpu_event_destroy(g, split_ev);

    // 2. Bindful TBDR Frame Graph (fg_mobile.h):
    //    - Dead pass culling + TBDR subpass fusion (fg_tile + tile_in + fg_bind_tile)
    //    - Cross-format GpuAliasHeap aliasing + Read Access Groups + plan cache
    Image out_img_a = image_create(g, &(ImageDesc){ .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_XFER_SRC });
    Image out_img_b = image_create(g, &(ImageDesc){ .width = 64, .height = 64, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_XFER_SRC });
    Buffer out_buf = buffer_device(g, 64);

    Fg *fg = fg_create(g);
    assert(fg);
    FgStats stats = {0};

    for (int f = 0; f < 4; ++f) {
        fg_begin_desc(fg, &(FgDesc){ .name = "mobile_frame", .sched_mode = FG_SCHED_DECLARED });

        FgImage  dead_img   = fg_rt(fg, 64, 64, FMT_RGBA8_UNORM);
        FgImage  early_rt   = fg_rt(fg, 64, 64, FMT_RGBA8_UNORM);
        FgImage  gbuf_color = fg_tile(fg, 64, 64, FMT_RGBA8_UNORM);
        FgImage  tonemap_rt = fg_rt(fg, 64, 64, FMT_RGBA8_UNORM);
        FgImage  late_rt    = fg_rt(fg, 64, 64, FMT_RGBA16F);
        FgImage  fg_out_a   = fg_import_ex(fg, out_img_a, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgImage  fg_out_b   = fg_import_ex(fg, out_img_b, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FgBuffer fg_out_buf = fg_buf(fg, out_buf);

        assert(HANDLE_VALID(fg_image(fg, gbuf_color)));

        FG_PASS(fg, p, .name = "dead_pass", .pipe = gfx_pipe, .colors = { rt_clear(dead_img, 1, 0, 0, 1) })
            draw_n(p, 3);

        FG_PASS(fg, p, .name = "early_pass", .pipe = gfx_pipe, .colors = { rt_clear(early_rt, 0.3f, 0.3f, 0.3f, 1) })
            draw_n(p, 3);

        FG_PASS(fg, p, .name = "gbuffer_pass", .pipe = gbuf_pipe,
                .colors = { rt_clear(gbuf_color, 0.2f, 0.4f, 0.6f, 1), rt_clear(tonemap_rt, 0, 0, 0, 1) },
                .images = { tex(early_rt) }) {
            draw_n(p, 3);
        }

        FG_PASS(fg, p, .name = "tile_composite", .pipe = tile_pipe,
                .colors = { rt_load(gbuf_color), rt_load(tonemap_rt) },
                .images = { tile_in(gbuf_color) }) {
            fg_bind_tile(fg, p, 0, gbuf_color);
            draw_n(p, 3);
        }

        FG_PASS(fg, p, .name = "compute_read_a", .pipe = comp_pipe,
                .images  = { tex(tonemap_rt), img_w(fg_out_a) },
                .buffers = { ssbo_w(fg_out_buf) }) {
            fg_bind_tex(fg, p, tonemap_rt);
            bind_sampler(p, samp);
            fg_bind_img(fg, p, fg_out_a);
            dispatch_n(p, 8, 8, 1);
        }

        FG_PASS(fg, p, .name = "late_fx_pass", .pipe = hdr_pipe, .colors = { rt_clear(late_rt, 0.1f, 0.2f, 0.3f, 1) })
            draw_n(p, 3);

        FG_PASS(fg, p, .name = "compute_read_b", .pipe = comp_pipe,
                .images = { tex(tonemap_rt), tex(late_rt), img_w(fg_out_b) }) {
            fg_bind_tex(fg, p, tonemap_rt);
            bind_sampler(p, samp);
            fg_bind_img(fg, p, fg_out_b);
            dispatch_n(p, 8, 8, 1);
        }

        assert(fg_execute(fg, &stats));
        assert(stats.passes_culled == 1 && stats.passes_submitted == 6);
        assert(stats.subpasses_merged == 1 && stats.alias_heaps >= 1 && stats.rar_barriers_skipped >= 1);
        assert(stats.transient_aliased_bytes < stats.transient_unaliased_bytes);
        if (f == 0) assert(!stats.plan_cache_hit && stats.transient_reuses >= 1);
        else        assert(stats.plan_cache_hit && stats.transient_allocations == 0);

        if (f == 1) {
            fg_dump_plan(fg, stdout);
            fg_dump_json(fg, "/tmp/fg_mobile_plan.json");
            fg_emit_c(fg, "/tmp/fg_mobile_emitted.c");
            assert(file_nonempty("/tmp/fg_mobile_plan.json"));
            assert(file_nonempty("/tmp/fg_mobile_emitted.c"));
        }
    }

    // 3. FG_SCHED_EXPLICIT keeps dead passes unculled
    {
        fg_begin_desc(fg, &(FgDesc){ .name = "explicit_mode", .sched_mode = FG_SCHED_EXPLICIT });
        FgImage dead_img = fg_rt(fg, 64, 64, FMT_RGBA8_UNORM);
        FG_PASS(fg, p, .name = "explicit_clear", .pipe = gfx_pipe, .colors = { rt_clear(dead_img, 1, 0, 0, 1) })
            draw_n(p, 3);
        FgStats est = {0};
        assert(fg_execute(fg, &est));
        assert(est.passes_culled == 0 && est.passes_submitted == 1);
    }

    // 4. Persistent BindGroup + dynamic UBO offset + baked Pipe switch (without set_state)
    {
        GpuInfo gi = gpu_info(g);
        uint32_t align = gi.min_uniform_buffer_offset_alignment ? gi.min_uniform_buffer_offset_alignment : 256u;
        if (align < 64u) align = 64u;
        Buffer ubo_buf = buffer_create(g, &(BufferDesc){ .size = align * 2u, .usage = BUF_UNIFORM | BUF_DEVICE, .host_visible = true });
        Image bg_src = image_create(g, &(ImageDesc){ .width = 4, .height = 4, .format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC });
        Image bg_dst = image_create(g, &(ImageDesc){ .width = 4, .height = 4, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_XFER_SRC });
        Pipe alpha_pipe = pipe_create(g, &(PipeDesc){
            .vertex = vs, .fragment = fs, .format = { .color_count = 1, .colors = { FMT_RGBA8_UNORM } },
            .state = draw_state_alpha(SC_1, CULL_NONE)
        });
        assert(HANDLE_VALID(ubo_buf) && HANDLE_VALID(bg_src) && HANDLE_VALID(bg_dst) && HANDLE_VALID(alpha_pipe));
        BindGroup bg = bind_group_create(g, &(BindGroupDesc){
            .name     = "test_bg",
            .images   = { SUB(bg_src) },
            .samplers = { samp },
            .storage  = { SUB(bg_dst) },
            .ubo      = { ubo_buf, 0, 64 },
        });
        assert(HANDLE_VALID(bg));

        fg_begin_desc(fg, &(FgDesc){ .name = "bind_group_frame", .sched_mode = FG_SCHED_DECLARED });
        FgImage fg_src = fg_import_ex(fg, bg_src, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, false);
        FgImage fg_dst = fg_import_ex(fg, bg_dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, false);
        FG_PASS(fg, p, .name = "bg_draw", .pipe = gfx_pipe, .colors = { rt_clear(fg_src, 0, 0, 0, 1) }) {
            draw_n(p, 3);
            bind_pipe(p, alpha_pipe);
            draw_n(p, 3);
        }
        FG_PASS(fg, p, .name = "bg_comp", .pipe = comp_pipe, .images = { tex(fg_src), img_w(fg_dst) }) {
            fg_bind_group(p, bg, 0);
            dispatch_n(p, 4, 4, 1);
            fg_bind_group(p, bg, align);
            dispatch_n(p, 4, 4, 1);
        }
        FgStats bgs = {0};
        assert(fg_execute(fg, &bgs));
        assert(bgs.passes_submitted == 2);

        Readback *rb = readback_image_sync(g, SUB(bg_dst));
        assert(rb);
        const uint8_t *px = (const uint8_t *)readback_data(g, rb).data;
        assert(px && px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
        readback_destroy(g, rb);

        bind_group_destroy(g, bg);
        image_destroy(g, bg_src);
        image_destroy(g, bg_dst);
        buffer_destroy(g, ubo_buf);
        pipe_destroy(g, alpha_pipe);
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
