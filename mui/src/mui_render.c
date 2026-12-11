/* mui_render.c -- batched vk_mobile pass, atlas/image uploads, geometry ring.
 *
 * One graphics pass per frame in the common case (<= MAX_IMAGE_USES distinct
 * textures); automatically splits into LOAD+STORE continuation passes if a
 * scene ever exceeds MAX_IMAGE_USES sampled images. Zero dynamic pipeline
 * state beyond viewport/scissor; premultiplied + opaque variants are warmed
 * up front so set_state() is a table lookup.
 */
#include "internal/mui_internal.h"
#include "internal/mui_shaders_spv.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct UiUniforms {
    float pre_rot[16];
    float inv_vp[2];
    float srgb;
    float _pad;
} UiUniforms;

typedef struct UiPush {
    float clip_rect[4];
    float clip_radii[4];
    float params[4];
} UiPush;

_Static_assert(sizeof(UiUniforms) == 80, "UiUniforms layout");
_Static_assert(sizeof(UiPush) == 48, "UiPush layout");

static uint64_t align_u64(uint64_t v, uint64_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

static float srgb_to_linear_f(float c) {
    if (c <= 0.0f) return 0.0f;
    if (c >= 1.0f) return 1.0f;
    return (c <= 0.04045f) ? (c / 12.92f) : powf((c + 0.055f) / 1.055f, 2.4f);
}

static DrawState ui_state(Blend blend) {
    return (DrawState){
        .samples       = SC_1,
        .blend         = (uint8_t)blend,
        .depth_compare = CMP_NONE,
        .depth_write   = 0,
        .cull          = CULL_NONE,
        .topology      = TOPO_TRI,
        .write_mask    = 15,
    };
}

static void die_gpu(Gpu *gpu, const char *what) {
    fprintf(stderr, "mui_render: %s (%s)\n", what, gpu_error(gpu));
    abort();
}

static void ensure_vb(MuiCtx *ui, Gpu *gpu, uint64_t min_stride) {
    MuiRenderState *r = &ui->render;
    uint64_t stride = align_u64(min_stride, 256);
    if (HANDLE_VALID(r->vb) && r->slot_stride >= stride) return;
    if (HANDLE_VALID(r->vb)) {
        buffer_destroy(gpu, r->vb);
        r->vb = BUFFER_NIL;
    }
    r->vb = buffer_create(gpu, &(BufferDesc){
        .name         = "mui_geom_ring",
        .size         = stride * FRAMES_IN_FLIGHT,
        .usage        = (BufferUsage)(BUF_VERTEX | BUF_INDEX | BUF_UNIFORM),
        .host_visible = true,
    });
    if (!HANDLE_VALID(r->vb)) die_gpu(gpu, "geometry ring buffer_create failed");
    r->slot_stride = stride;
}

static bool ensure_pipes(MuiCtx *ui, Gpu *gpu, Format fmt) {
    MuiRenderState *r = &ui->render;
    if (fmt == FMT_NONE) return false;

    if (!HANDLE_VALID(r->sampler)) {
        r->sampler = sampler_linear_clamp(gpu);
        if (!HANDLE_VALID(r->sampler)) die_gpu(gpu, "sampler_create failed");
    }
    if (!HANDLE_VALID(r->white_img)) {
        static const uint8_t white[4] = { 255, 255, 255, 255 };
        r->white_img = image_from_bytes(gpu, 1, 1, FMT_RGBA8_UNORM, white, 4);
        if (!HANDLE_VALID(r->white_img)) die_gpu(gpu, "white_img create failed");
    }
    if (!r->vs) {
        r->vs = shader_load_code(gpu,
            (DataSpan){ mui_ui_vert_spv, (uint32_t)sizeof mui_ui_vert_spv },
            STAGE_VERTEX);
        if (!r->vs) die_gpu(gpu, "ui.vert load failed");
    }
    if (!r->fs) {
        r->fs = shader_load_code(gpu,
            (DataSpan){ mui_ui_frag_spv, (uint32_t)sizeof mui_ui_frag_spv },
            STAGE_FRAGMENT);
        if (!r->fs) die_gpu(gpu, "ui.frag load failed");
    }
    ensure_vb(ui, gpu, ui->cfg.geometry_budget);

    if (r->pipes_ready && r->cached_format == fmt && HANDLE_VALID(r->pipe_main))
        return true;

    if (HANDLE_VALID(r->pipe_main)) {
        pipe_destroy(gpu, r->pipe_main);
        r->pipe_main = PIPE_NIL;
    }

    PassFormat pfmt = { .colors = { fmt }, .color_count = 1 };
    DrawState st_premul = ui_state(BLEND_PREMUL);
    DrawState st_opaque = ui_state(BLEND_OPAQUE);
    VertexLayout vlay = {
        .strides = { sizeof(MuiVertPos), sizeof(MuiVertAttr) },
        .attrib_count = 3,
        .attribs = {
            { .location = 0, .binding = 0, .offset = 0, .format = ATTR_FLOAT32x2 },
            { .location = 1, .binding = 1, .offset = 0, .format = ATTR_FLOAT32x2 },
            { .location = 2, .binding = 1, .offset = 8, .format = ATTR_UNORM8x4  },
        },
    };
    r->pipe_main = pipe_create(gpu, &(PipeDesc){
        .name          = "mui_ui",
        .vertex        = r->vs,
        .fragment      = r->fs,
        .state         = st_premul,
        .format        = pfmt,
        .vertex_layout = vlay,
    });
    if (!HANDLE_VALID(r->pipe_main)) die_gpu(gpu, "pipe_create failed");
    pipe_warm(gpu, r->pipe_main, st_opaque, pfmt);

    if (!HANDLE_VALID(r->pipe_offscreen)) {
        bool is_srgb = (fmt == FMT_RGBA8_SRGB || fmt == FMT_BGRA8_SRGB);
        PassFormat ofmt = { .colors = { is_srgb ? FMT_RGBA8_SRGB : FMT_RGBA8_UNORM }, .color_count = 1 };
        r->pipe_offscreen = pipe_create(gpu, &(PipeDesc){
            .name          = "mui_ui_offscreen",
            .vertex        = r->vs,
            .fragment      = r->fs,
            .state         = st_premul,
            .format        = ofmt,
            .vertex_layout = vlay,
        });
        if (!HANDLE_VALID(r->pipe_offscreen)) die_gpu(gpu, "offscreen pipe_create failed");
        pipe_warm(gpu, r->pipe_offscreen, st_opaque, ofmt);
    }

    r->cached_format = fmt;
    r->pipes_ready = true;
    return true;
}

static void ensure_blur_targets(MuiRenderState *r, Gpu *gpu, uint32_t lw, uint32_t lh, Format bfmt) {
    uint32_t bw0 = lw / 2u; if (bw0 < 1u) bw0 = 1u;
    uint32_t bh0 = lh / 2u; if (bh0 < 1u) bh0 = 1u;
    if (HANDLE_VALID(r->blur_img[0]) && r->blur_w == bw0 && r->blur_h == bh0) return;
    for (uint32_t i = 0; i < 3; ++i) {
        if (HANDLE_VALID(r->blur_img[i])) {
            image_destroy(gpu, r->blur_img[i]);
            r->blur_img[i] = IMAGE_NIL;
        }
    }
    static const uint32_t divs[3] = { 1u, 2u, 4u };
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t w = bw0 / divs[i]; if (w < 1u) w = 1u;
        uint32_t h = bh0 / divs[i]; if (h < 1u) h = 1u;
        r->blur_img[i] = image_create(gpu, &(ImageDesc){
            .name    = "mui_blur",
            .width   = w,
            .height  = h,
            .format  = bfmt,
            .usage   = IMG_ATTACH | IMG_SAMPLED,
            .samples = SC_1,
        });
        if (!HANDLE_VALID(r->blur_img[i])) die_gpu(gpu, "blur target create failed");
    }
    r->blur_w = bw0;
    r->blur_h = bh0;
}

static VkImageLayout layout_of(Gpu *gpu, Image img) {
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    gpu_image_sync_state(gpu, img, 0, &layout, NULL, NULL, NULL);
    return layout;
}

static void mark_sampled(Gpu *gpu, Image img) {
    gpu_mark_image_layout(gpu, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          stage_to_vk2(STAGE_FRAGMENT),
                          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

static void mark_color(Gpu *gpu, Image img) {
    gpu_mark_image_layout(gpu, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
}

/* Make a texture visible to the fragment shader. The image state tracker is
 * authoritative here because mui owns the upload and blur transitions; direct
 * explicit passes do not update it on our behalf. */
static void add_sample_barrier(Gpu *gpu, GpuGraphicsPass *gp, Image img) {
    if (!HANDLE_VALID(img) || gp->img_barrier_count >= MAX_IMAGE_USES) return;
    VkImageLayout old = layout_of(gpu, img);
    if (old == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) return;

    VkPipelineStageFlags2 src_stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkAccessFlags2 src_access = 0;
    if (old == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        src_stage = VK_PIPELINE_STAGE_2_COPY_BIT;
        src_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    } else if (old == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        src_stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        src_access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    }

    gp->img_barriers[gp->img_barrier_count++] = gpu_img_barrier(
        img, old, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        src_stage, src_access,
        stage_to_vk2(STAGE_FRAGMENT), VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    mark_sampled(gpu, img);
}

static void blur_quad_pass(Gpu *gpu, GpuCmd *cmd, MuiRenderState *r, Image dst_img,
                           uint32_t dw, uint32_t dh, Image src_img,
                           Range r_ubo, Range r_pos, Range r_attr, Range r_idx,
                           float step_u, float step_v) {
    VkImageLayout dst_old = layout_of(gpu, dst_img);
    GpuRenderPassAttach dst = {
        .image = SUB(dst_img),
        .load = LOAD_CLEAR,
        .store = STORE_KEEP,
        .initial_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .final_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .clear = { 0.0f, 0.0f, 0.0f, 1.0f },
    };
    GpuGraphicsPass gp = {
        .name         = "mui_blur",
        .pipe         = r->pipe_offscreen,
        .state        = ui_state(BLEND_OPAQUE),
        .width        = dw,
        .height       = dh,
        .color_count  = 1,
        .colors       = { dst },
        .buf_barriers = {
            gpu_buf_barrier(r->vb,
                VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT,
                stage_to_vk2(STAGE_VERTEX_INPUT | STAGE_VERTEX | STAGE_FRAGMENT),
                VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT |
                VK_ACCESS_2_UNIFORM_READ_BIT),
        },
        .buf_barrier_count = 1,
    };
    if (dst_old == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        gp.img_barriers[gp.img_barrier_count++] = gpu_img_barrier(
            dst_img, dst_old, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    } else {
        gp.img_barriers[gp.img_barrier_count++] = gpu_img_barrier(
            dst_img, dst_old, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    }
    add_sample_barrier(gpu, &gp, src_img);

    Pass *p = gpu_pass_graphics(cmd, &gp);
    if (!p) return;
    bind_uniform_buffer(p, r_ubo);
    bind_vertex_buffers(p, r_pos, r_attr);
    bind_index_buffer(p, r_idx, INDEX_U16);
    bind_sampler(p, r->sampler);
    bind_sampled_image(p, SUB(src_img));
    set_scissor(p, 0, 0, dw, dh);
    UiPush pc = {
        .clip_rect  = { 0.0f, 0.0f, 0.0f, 0.0f },
        .clip_radii = { 0.0f, 0.0f, 0.0f, 0.0f },
        .params     = { 3.0f, 0.0f, step_u, step_v },
    };
    draw_indexed(p, BYTE_SPAN(pc), 6, 1, 0, 0);
    pass_end(p);
    mark_color(gpu, dst_img);
}

static void sync_textures(MuiCtx *ui, Gpu *gpu) {
    MuiRenderState *r = &ui->render;
    bool need_upload = false;

    for (uint32_t i = 0; i < r->page_count; ++i) {
        MuiAtlasPage *pg = &r->pages[i];
        if (!pg->dirty) continue;
        if (!HANDLE_VALID(pg->img)) {
            pg->img = image_create(gpu, &(ImageDesc){
                .name    = "mui_atlas",
                .width   = pg->size,
                .height  = pg->size,
                .format  = pg->channels == 1 ? FMT_R8_UNORM : FMT_RGBA8_UNORM,
                .usage   = IMG_SAMPLED | IMG_XFER_DST,
                .samples = SC_1,
            });
            if (!HANDLE_VALID(pg->img)) die_gpu(gpu, "atlas image_create failed");
        }
        need_upload = true;
    }

    MuiImageCache *ic = &r->images;
    for (uint32_t i = 1; i < ic->cap; ++i) {
        MuiImageSlot *is = &ic->slots[i];
        if (!(is->gen & 1) || !is->staging) continue;
        if (!HANDLE_VALID(is->gpu)) {
            is->gpu = image_create(gpu, &(ImageDesc){
                .name    = "mui_image",
                .width   = is->w,
                .height  = is->h,
                .format  = FMT_RGBA8_UNORM,
                .usage   = IMG_SAMPLED | IMG_XFER_DST,
                .samples = SC_1,
            });
            if (!HANDLE_VALID(is->gpu)) die_gpu(gpu, "content image_create failed");
        }
        need_upload = true;
    }

    if (need_upload) {
        Upload *up = upload_begin(gpu);
        if (!up) die_gpu(gpu, "begin_upload failed");
        for (uint32_t i = 0; i < r->page_count; ++i) {
            MuiAtlasPage *pg = &r->pages[i];
            if (!pg->dirty) continue;
            uint64_t bytes = (uint64_t)pg->size * pg->size * pg->channels;
            upload_image(up, SUB(pg->img), (DataSpan){ pg->cpu, (uint32_t)bytes });
            pg->dirty = 0;
        }
        for (uint32_t i = 1; i < ic->cap; ++i) {
            MuiImageSlot *is = &ic->slots[i];
            if (!(is->gen & 1) || !is->staging) continue;
            uint64_t bytes = (uint64_t)is->w * is->h * 4u;
            upload_image(up, SUB(is->gpu), (DataSpan){ is->staging, (uint32_t)bytes });
            free(is->staging);
            is->staging = NULL;
        }
        upload_end(gpu, up);
    }

    ui->stats.atlas_pages = r->page_count;
}

static Image resolve_run_image(const MuiCtx *ui, uint32_t slot, float *out_mode) {
    const MuiRenderState *r = &ui->render;
    *out_mode = 0.0f;
    if (slot == MUI_IMG_NONE) return r->white_img;
    if (slot & 0x80000000u) {
        uint32_t idx = MUI_CONTENT_SLOT_IDX(slot);
        if (idx && idx < r->images.cap) {
            const MuiImageSlot *is = &r->images.slots[idx];
            if ((is->gen & 1) && HANDLE_VALID(is->gpu)) {
                *out_mode = 2.0f;
                return is->gpu;
            }
        }
        return r->white_img;
    }
    uint32_t pg = MUI_ATLAS_SLOT_PAGE(slot);
    if (pg < r->page_count && HANDLE_VALID(r->pages[pg].img)) {
        *out_mode = (r->pages[pg].channels == 1) ? 1.0f : 2.0f;
        return r->pages[pg].img;
    }
    return r->white_img;
}

static bool transform_scissor(MuiRect logical, SurfaceTransform xf,
                              uint32_t lw, uint32_t lh,
                              uint32_t fb_w, uint32_t fb_h,
                              int32_t *ox, int32_t *oy,
                              uint32_t *ow, uint32_t *oh) {
    float x0 = logical.x, y0 = logical.y;
    float x1 = logical.x + logical.w, y1 = logical.y + logical.h;
    if (x0 < 0.0f) x0 = 0.0f;
    if (y0 < 0.0f) y0 = 0.0f;
    if (x1 > (float)lw) x1 = (float)lw;
    if (y1 > (float)lh) y1 = (float)lh;
    if (x1 <= x0 || y1 <= y0) return false;

    float px0, py0, px1, py1;
    switch (xf) {
    case TRANSFORM_ROTATE_90:
        px0 = (float)lh - y1; py0 = x0;
        px1 = (float)lh - y0; py1 = x1;
        break;
    case TRANSFORM_ROTATE_180:
        px0 = (float)lw - x1; py0 = (float)lh - y1;
        px1 = (float)lw - x0; py1 = (float)lh - y0;
        break;
    case TRANSFORM_ROTATE_270:
        px0 = y0; py0 = (float)lw - x1;
        px1 = y1; py1 = (float)lw - x0;
        break;
    default:
        px0 = x0; py0 = y0; px1 = x1; py1 = y1;
        break;
    }

    int32_t ix0 = (int32_t)floorf(px0);
    int32_t iy0 = (int32_t)floorf(py0);
    int32_t ix1 = (int32_t)ceilf(px1);
    int32_t iy1 = (int32_t)ceilf(py1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > (int32_t)fb_w) ix1 = (int32_t)fb_w;
    if (iy1 > (int32_t)fb_h) iy1 = (int32_t)fb_h;
    if (ix1 <= ix0 || iy1 <= iy0) return false;

    *ox = ix0;
    *oy = iy0;
    *ow = (uint32_t)(ix1 - ix0);
    *oh = (uint32_t)(iy1 - iy0);
    return true;
}

static bool image_in_list(const Image *imgs, uint32_t n, Image img) {
    for (uint32_t i = 0; i < n; ++i)
        if (imgs[i].index == img.index && imgs[i].gen == img.gen)
            return true;
    return false;
}

static GpuRenderPassAttach present_attach(Image target, bool keep,
                                          float r, float g, float b, float a) {
    /* The frame target enters in COLOR_ATTACHMENT_OPTIMAL (see
     * mui_target_barrier, which transitions PRESENT_SRC_KHR images left by
     * a preceding frame-graph pass). Ending in COLOR is fine: frame_end
     * transitions the swapchain image to PRESENT_SRC_KHR. Loading directly
     * from PRESENT_SRC_KHR discards contents on some tile drivers. */
    return (GpuRenderPassAttach){
        .image = SUB(target),
        .load = keep ? LOAD_KEEP : LOAD_CLEAR,
        .store = STORE_KEEP,
        .initial_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .final_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .clear = { r, g, b, a },
    };
}

/* If the tracked target layout is PRESENT_SRC_KHR (left there by a previous
 * fg_execute composite), transition it to COLOR_ATTACHMENT_OPTIMAL with an
 * explicit barrier so LOAD_KEEP actually preserves the frame contents. */
static void mui_target_barrier(Gpu *gpu, GpuGraphicsPass *gp, Image target) {
    if (layout_of(gpu, target) != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) return;
    if (gp->img_barrier_count >= MAX_IMAGE_USES) return;
    gp->img_barriers[gp->img_barrier_count++] = gpu_img_barrier(
        target, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    mark_color(gpu, target);
}

void mui_render_pass(MuiCtx *ui, Gpu *gpu) {
    MuiRenderState *r = &ui->render;
    Format fmt = frame_format(gpu);
    if (!ensure_pipes(ui, gpu, fmt)) return;

    GpuInfo ginfo = gpu_info(gpu);
    uint32_t fb_w = ginfo.width, fb_h = ginfo.height;
    if (!fb_w || !fb_h) return;

    sync_textures(ui, gpu);

    SurfaceTransform xf = frame_transform(gpu);
    bool rot_swap = (xf == TRANSFORM_ROTATE_90 || xf == TRANSFORM_ROTATE_270);
    uint32_t lw = rot_swap ? fb_h : fb_w;
    uint32_t lh = rot_swap ? fb_w : fb_h;
    bool is_srgb = (fmt == FMT_RGBA8_SRGB || fmt == FMT_BGRA8_SRGB);

    MuiColor bg = ui->theme.colors[MUI_T_BG];
    float cr = bg.r / 255.0f, cg = bg.g / 255.0f, cb = bg.b / 255.0f, ca = bg.a / 255.0f;
    if (is_srgb) {
        cr = srgb_to_linear_f(cr);
        cg = srgb_to_linear_f(cg);
        cb = srgb_to_linear_f(cb);
    }

    Image target = frame_image(gpu);
    if (!HANDLE_VALID(target)) return;

    /* MUI_RENDER_KEEP: the app already drew into this frame's target (e.g. a
     * chart/background pass); load instead of clearing so the UI composites
     * on top. */
    bool keep = ui->cfg.render_damage == MUI_RENDER_KEEP;

    GpuCmd *cmd = gpu_cmd_begin(gpu);
    if (!cmd) return;

    const MuiPaintList *list = &r->list;
    ui->stats.draw_calls = 0;
    ui->stats.draw_runs  = list->run_count;
    r->binds_this_pass = 0;

    /* Empty UI: still clear the swapchain target cleanly. */
    if (!list->run_count || !list->vert_count || !list->idx_count) {
        GpuGraphicsPass pd = {
            .name        = "mui_ui_clear",
            .pipe        = r->pipe_main,
            .state       = ui_state(BLEND_PREMUL),
            .width       = fb_w,
            .height      = fb_h,
            .color_count = 1,
            .colors      = { present_attach(target, keep, cr, cg, cb, ca) },
        };
        mui_target_barrier(gpu, &pd, target);
        Pass *p = gpu_pass_graphics(cmd, &pd);
        if (p) pass_end(p);
        (void)gpu_cmd_end_and_submit(gpu, cmd);
        r->frame_slot = (r->frame_slot + 1u) % FRAMES_IN_FLIGHT;
        return;
    }

    bool do_blur = (list->blur_run != UINT32_MAX && list->blur_run <= list->run_count &&
                    list->blur_rect.w > 1.0f && list->blur_rect.h > 1.0f &&
                    !keep && !rot_swap);
    if (do_blur) ensure_blur_targets(r, gpu, lw, lh, is_srgb ? FMT_RGBA8_SRGB : FMT_RGBA8_UNORM);

    bool u32 = (list->flags & MUI_PL_U32) != 0;
    uint64_t off_ubo      = 0;
    uint64_t sz_ubo       = sizeof(UiUniforms);
    uint64_t off_ubo_half = 256;
    uint64_t off_ubo_unit = 512;
    uint64_t off_qpos_u   = 768;
    uint64_t off_qattr_u  = 768 + 64;
    uint64_t off_qpos_c   = 768 + 64 + 128;
    uint64_t off_qattr_c  = 768 + 64 + 128 + 64;
    uint64_t off_qidx     = 768 + 64 + 128 + 64 + 128;
    uint64_t off_pos      = align_u64(off_qidx + 16, 16);
    uint64_t sz_pos       = (uint64_t)list->vert_count * sizeof(MuiVertPos);
    uint64_t off_attr     = align_u64(off_pos + sz_pos, 16);
    uint64_t sz_attr      = (uint64_t)list->vert_count * sizeof(MuiVertAttr);
    uint64_t off_idx      = align_u64(off_attr + sz_attr, 4);
    uint64_t sz_idx       = (uint64_t)list->idx_count * (u32 ? 4u : 2u);
    uint64_t needed       = off_idx + sz_idx;

    if (needed > r->slot_stride)
        ensure_vb(ui, gpu, needed * 2u);

    uint64_t base = (uint64_t)r->frame_slot * r->slot_stride;
    char *dst = (char *)buffer_info(gpu, r->vb).mapped + base;

    UiUniforms ubo;
    memset(&ubo, 0, sizeof ubo);
    frame_pre_rotation_matrix(gpu, ubo.pre_rot);
    ubo.inv_vp[0] = 2.0f / (float)lw;
    ubo.inv_vp[1] = 2.0f / (float)lh;
    ubo.srgb      = is_srgb ? 1.0f : 0.0f;

    memcpy(dst + off_ubo,  &ubo,       (size_t)sz_ubo);
    memcpy(dst + off_pos,  list->pos,  (size_t)sz_pos);
    memcpy(dst + off_attr, list->attr, (size_t)sz_attr);
    memcpy(dst + off_idx,  list->idx,  (size_t)sz_idx);

    Range r_ubo      = RANGE_AT(r->vb, base + off_ubo,      sz_ubo);
    Range r_ubo_half = RANGE_AT(r->vb, base + off_ubo_half, sz_ubo);
    Range r_ubo_unit = RANGE_AT(r->vb, base + off_ubo_unit, sz_ubo);
    Range r_qpos_u   = RANGE_AT(r->vb, base + off_qpos_u,   sizeof(MuiVertPos) * 4);
    Range r_qattr_u  = RANGE_AT(r->vb, base + off_qattr_u,  sizeof(MuiVertAttr) * 4);
    Range r_qpos_c   = RANGE_AT(r->vb, base + off_qpos_c,   sizeof(MuiVertPos) * 4);
    Range r_qattr_c  = RANGE_AT(r->vb, base + off_qattr_c,  sizeof(MuiVertAttr) * 4);
    Range r_qidx     = RANGE_AT(r->vb, base + off_qidx,     sizeof(uint16_t) * 6);
    Range r_pos      = RANGE_AT(r->vb, base + off_pos,      sz_pos);
    Range r_attr     = RANGE_AT(r->vb, base + off_attr,     sz_attr);
    Range r_idx      = RANGE_AT(r->vb, base + off_idx,      sz_idx);

    DrawState st_premul = ui_state(BLEND_PREMUL);
    DrawState st_opaque = ui_state(BLEND_OPAQUE);

    bool full_blur = false;
    if (do_blur) {
        UiUniforms uhalf = {0}, uunit = {0};
        uhalf.pre_rot[0] = uhalf.pre_rot[5] = uhalf.pre_rot[10] = uhalf.pre_rot[15] = 1.0f;
        uhalf.inv_vp[0] = 2.0f / (float)lw;
        uhalf.inv_vp[1] = 2.0f / (float)lh;
        uhalf.srgb      = is_srgb ? 1.0f : 0.0f;
        uunit.pre_rot[0] = uunit.pre_rot[5] = uunit.pre_rot[10] = uunit.pre_rot[15] = 1.0f;
        uunit.inv_vp[0] = 2.0f;
        uunit.inv_vp[1] = 2.0f;
        memcpy(dst + off_ubo_half, &uhalf, sizeof uhalf);
        memcpy(dst + off_ubo_unit, &uunit, sizeof uunit);

        MuiVertPos qpu[4] = { {0,0}, {1,0}, {1,1}, {0,1} };
        MuiVertAttr qau[4] = {
            {0,0,0xFFFFFFFFu}, {1,0,0xFFFFFFFFu}, {1,1,0xFFFFFFFFu}, {0,1,0xFFFFFFFFu}
        };
        MuiRect br = list->blur_rect;
        float bx0 = br.x, by0 = br.y, bx1 = br.x + br.w, by1 = br.y + br.h;
        float u0 = bx0 / (float)lw, v0 = by0 / (float)lh;
        float u1 = bx1 / (float)lw, v1 = by1 / (float)lh;
        MuiVertPos qpc[4] = { {bx0,by0}, {bx1,by0}, {bx1,by1}, {bx0,by1} };
        MuiVertAttr qac[4] = {
            {u0,v0,0xFFFFFFFFu}, {u1,v0,0xFFFFFFFFu}, {u1,v1,0xFFFFFFFFu}, {u0,v1,0xFFFFFFFFu}
        };
        uint16_t qi[6] = { 0, 1, 2, 0, 2, 3 };
        memcpy(dst + off_qpos_u,  qpu, sizeof qpu);
        memcpy(dst + off_qattr_u, qau, sizeof qau);
        memcpy(dst + off_qpos_c,  qpc, sizeof qpc);
        memcpy(dst + off_qattr_c, qac, sizeof qac);
        memcpy(dst + off_qidx,    qi,  sizeof qi);

        full_blur = (bx0 <= 1.0f && by0 <= 1.0f &&
                     bx1 >= (float)lw - 1.0f && by1 >= (float)lh - 1.0f);

        uint32_t bw0 = r->blur_w, bh0 = r->blur_h;
        uint32_t bw1 = bw0 / 2u; if (bw1 < 1u) bw1 = 1u;
        uint32_t bh1 = bh0 / 2u; if (bh1 < 1u) bh1 = 1u;
        uint32_t bw2 = bw0 / 4u; if (bw2 < 1u) bw2 = 1u;
        uint32_t bh2 = bh0 / 4u; if (bh2 < 1u) bh2 = 1u;

        /* 1) Background runs [0 .. blur_run) into 1/2-res target */
        float obg_r = cr, obg_g = cg, obg_b = cb;
        uint32_t bg_cursor = 0;
        uint32_t bg_pass = 0;
        while (bg_cursor < list->blur_run) {
            GpuRenderPassAttach bg_att = {
                .image = SUB(r->blur_img[0]),
                .load = bg_pass == 0 ? LOAD_CLEAR : LOAD_KEEP,
                .store = STORE_KEEP,
                .initial_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .final_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                .clear = { obg_r, obg_g, obg_b, 1.0f },
            };
            GpuGraphicsPass bpd = {
                .name         = "mui_blur_bg",
                .pipe         = r->pipe_offscreen,
                .state        = st_premul,
                .width        = bw0,
                .height       = bh0,
                .color_count  = 1,
                .colors       = { bg_att },
                .buf_barriers = {
                    gpu_buf_barrier(r->vb,
                        VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT,
                        stage_to_vk2(STAGE_VERTEX_INPUT | STAGE_VERTEX | STAGE_FRAGMENT),
                        VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT |
                        VK_ACCESS_2_UNIFORM_READ_BIT),
                },
                .buf_barrier_count = 1,
            };
            if (bg_pass == 0 && layout_of(gpu, r->blur_img[0]) != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
                bpd.img_barriers[bpd.img_barrier_count++] = gpu_img_barrier(
                    r->blur_img[0], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
            }
            add_sample_barrier(gpu, &bpd, r->white_img);

            Image used[MAX_IMAGE_USES];
            uint32_t used_count = 0;
            used[used_count++] = r->white_img;
            uint32_t bg_end = bg_cursor;
            while (bg_end < list->blur_run) {
                float dummy_mode;
                Image img = resolve_run_image(ui, list->runs[bg_end].image_slot, &dummy_mode);
                if (!image_in_list(used, used_count, img)) {
                    if (used_count >= MAX_IMAGE_USES ||
                        bpd.img_barrier_count >= MAX_IMAGE_USES) break;
                    used[used_count++] = img;
                    add_sample_barrier(gpu, &bpd, img);
                }
                bg_end++;
            }
            Pass *bp = gpu_pass_graphics(cmd, &bpd);
            if (!bp) break;
            bind_uniform_buffer(bp, r_ubo_half);
            bind_vertex_buffers(bp, r_pos, r_attr);
            bind_index_buffer(bp, r_idx, u32 ? INDEX_U32 : INDEX_U16);
            bind_sampler(bp, r->sampler);
            Image bcur = IMAGE_NIL;
            uint8_t bb = 0;
            for (uint32_t ri = bg_cursor; ri < bg_end; ++ri) {
                const MuiRun *run = &list->runs[ri];
                if (!run->index_count) continue;
                int32_t sx, sy;
                uint32_t sw, sh;
                MuiRect srect = {
                    run->scissor.x * ((float)bw0 / (float)lw),
                    run->scissor.y * ((float)bh0 / (float)lh),
                    run->scissor.w * ((float)bw0 / (float)lw),
                    run->scissor.h * ((float)bh0 / (float)lh),
                };
                if (!transform_scissor(srect, TRANSFORM_IDENTITY, bw0, bh0, bw0, bh0,
                                       &sx, &sy, &sw, &sh))
                    continue;
                set_scissor(bp, sx, sy, sw, sh);
                if (run->blend != bb) {
                    set_state(bp, run->blend ? st_opaque : st_premul);
                    bb = run->blend;
                }
                float tm = 0.0f;
                Image img = resolve_run_image(ui, run->image_slot, &tm);
                if (img.index != bcur.index || img.gen != bcur.gen) {
                    bind_sampled_image(bp, SUB(img));
                    bcur = img;
                }
                UiPush pc = {
                    .clip_rect  = { run->scissor.x, run->scissor.y,
                                    run->scissor.w, run->scissor.h },
                    .clip_radii = { run->radii[0], run->radii[1],
                                    run->radii[2], run->radii[3] },
                    .params     = { tm, (float)run->clip_mode, 0.0f, 0.0f },
                };
                draw_indexed(bp, BYTE_SPAN(pc), run->index_count, 1, run->first_index, 0);
            }
            pass_end(bp);
            mark_color(gpu, r->blur_img[0]);
            bg_cursor = bg_end;
            bg_pass++;
        }

        /* 2) Dual-Kawase downsample + upsample tent filter chain */
        float rscale = list->blur_dp >= 12.0f ? 1.0f : (list->blur_dp / 12.0f);
        if (rscale < 0.35f) rscale = 0.35f;
        blur_quad_pass(gpu, cmd, r, r->blur_img[1], bw1, bh1, r->blur_img[0],
                       r_ubo_unit, r_qpos_u, r_qattr_u, r_qidx,
                       (1.0f * rscale) / (float)bw0, (1.0f * rscale) / (float)bh0);
        blur_quad_pass(gpu, cmd, r, r->blur_img[2], bw2, bh2, r->blur_img[1],
                       r_ubo_unit, r_qpos_u, r_qattr_u, r_qidx,
                       (1.5f * rscale) / (float)bw1, (1.5f * rscale) / (float)bh1);
        blur_quad_pass(gpu, cmd, r, r->blur_img[1], bw1, bh1, r->blur_img[2],
                       r_ubo_unit, r_qpos_u, r_qattr_u, r_qidx,
                       (1.5f * rscale) / (float)bw2, (1.5f * rscale) / (float)bh2);
    }

    uint32_t run_cursor = (do_blur && full_blur) ? list->blur_run : 0;
    uint32_t pass_idx = 0;
    bool blur_composited = false;
    while (run_cursor < list->run_count || (do_blur && !blur_composited)) {
        GpuGraphicsPass pd = {
            .name         = "mui_ui",
            .pipe         = r->pipe_main,
            .state        = st_premul,
            .width        = fb_w,
            .height       = fb_h,
            .color_count  = 1,
            .colors       = {
                present_attach(target, keep || pass_idx != 0, cr, cg, cb, ca),
            },
            .buf_barriers = {
                gpu_buf_barrier(r->vb,
                    VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT,
                    stage_to_vk2(STAGE_VERTEX_INPUT | STAGE_VERTEX | STAGE_FRAGMENT),
                    VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT |
                    VK_ACCESS_2_UNIFORM_READ_BIT),
            },
            .buf_barrier_count = 1,
        };
        mui_target_barrier(gpu, &pd, target);

        /* Always declare white_img first (+ composite blur texture when active). */
        Image used[MAX_IMAGE_USES];
        uint32_t used_count = 0;
        used[used_count++] = r->white_img;
        add_sample_barrier(gpu, &pd, r->white_img);
        if (do_blur && !blur_composited) {
            used[used_count++] = r->blur_img[1];
            add_sample_barrier(gpu, &pd, r->blur_img[1]);
        }

        uint32_t chunk_end = run_cursor;
        bool composite_in_chunk = (do_blur && !blur_composited &&
                                   (full_blur || run_cursor <= list->blur_run));
        uint32_t limit = composite_in_chunk && !full_blur && run_cursor < list->blur_run
                             ? list->blur_run
                             : list->run_count;
        while (chunk_end < limit) {
            float dummy_mode;
            Image img = resolve_run_image(ui, list->runs[chunk_end].image_slot,
                                          &dummy_mode);
            if (!image_in_list(used, used_count, img)) {
                if (used_count >= MAX_IMAGE_USES ||
                    pd.img_barrier_count >= MAX_IMAGE_USES) break;
                used[used_count++] = img;
                add_sample_barrier(gpu, &pd, img);
            }
            chunk_end++;
        }

        /* The composite quad reuses the geometry stream and index range; the
         * single buffer barrier above covers those reads too. */
        Pass *p = gpu_pass_graphics(cmd, &pd);
        if (!p) break;

        bind_uniform_buffer(p, r_ubo);
        bind_sampler(p, r->sampler);

        if (do_blur && !blur_composited && full_blur) {
            bind_vertex_buffers(p, r_qpos_c, r_qattr_c);
            bind_index_buffer(p, r_qidx, INDEX_U16);
            set_state(p, st_opaque);
            bind_sampled_image(p, SUB(r->blur_img[1]));
            int32_t bsx, bsy;
            uint32_t bsw, bsh;
            if (transform_scissor(list->blur_rect, xf, lw, lh, fb_w, fb_h,
                                  &bsx, &bsy, &bsw, &bsh)) {
                set_scissor(p, bsx, bsy, bsw, bsh);
                uint32_t bw1_c = r->blur_w / 2u; if (bw1_c < 1u) bw1_c = 1u;
                uint32_t bh1_c = r->blur_h / 2u; if (bh1_c < 1u) bh1_c = 1u;
                UiPush pc = {
                    .clip_rect  = { list->blur_rect.x, list->blur_rect.y,
                                    list->blur_rect.w, list->blur_rect.h },
                    .clip_radii = { list->blur_radii[0], list->blur_radii[1],
                                    list->blur_radii[2], list->blur_radii[3] },
                    .params     = { 3.0f, 0.0f, 0.5f / (float)bw1_c, 0.5f / (float)bh1_c },
                };
                draw_indexed(p, BYTE_SPAN(pc), 6, 1, 0, 0);
                ui->stats.draw_calls++;
            }
            blur_composited = true;
        }

        bind_vertex_buffers(p, r_pos, r_attr);
        bind_index_buffer(p, r_idx, u32 ? INDEX_U32 : INDEX_U16);

        Image cur_img = IMAGE_NIL;
        uint8_t cur_blend = full_blur ? 1 : 0;
        if (full_blur) {
            set_state(p, st_premul);
            cur_blend = 0;
        }
        int32_t cur_sx = -1, cur_sy = -1;
        uint32_t cur_sw = 0, cur_sh = 0;

        for (uint32_t ri = run_cursor; ri < chunk_end; ++ri) {
            const MuiRun *run = &list->runs[ri];
            if (!run->index_count) continue;

            int32_t sx, sy;
            uint32_t sw, sh;
            if (!transform_scissor(run->scissor, xf, lw, lh, fb_w, fb_h,
                                   &sx, &sy, &sw, &sh))
                continue;

            if (sx != cur_sx || sy != cur_sy || sw != cur_sw || sh != cur_sh) {
                set_scissor(p, sx, sy, sw, sh);
                cur_sx = sx; cur_sy = sy; cur_sw = sw; cur_sh = sh;
            }
            if (run->blend != cur_blend) {
                set_state(p, run->blend ? st_opaque : st_premul);
                cur_blend = run->blend;
            }

            float tex_mode = 0.0f;
            Image img = resolve_run_image(ui, run->image_slot, &tex_mode);
            if (img.index != cur_img.index || img.gen != cur_img.gen) {
                bind_sampled_image(p, SUB(img));
                cur_img = img;
                r->binds_this_pass++;
            }

            UiPush pc = {
                .clip_rect  = { run->scissor.x, run->scissor.y,
                                run->scissor.w, run->scissor.h },
                .clip_radii = { run->radii[0], run->radii[1],
                                run->radii[2], run->radii[3] },
                .params     = { tex_mode, (float)run->clip_mode, 0.0f, 0.0f },
            };
            draw_indexed(p, BYTE_SPAN(pc), run->index_count, 1,
                         run->first_index, 0);
            ui->stats.draw_calls++;
        }

        if (do_blur && !blur_composited && chunk_end == list->blur_run) {
            bind_vertex_buffers(p, r_qpos_c, r_qattr_c);
            bind_index_buffer(p, r_qidx, INDEX_U16);
            set_state(p, st_premul);
            bind_sampled_image(p, SUB(r->blur_img[1]));
            int32_t bsx, bsy;
            uint32_t bsw, bsh;
            if (transform_scissor(list->blur_rect, xf, lw, lh, fb_w, fb_h,
                                  &bsx, &bsy, &bsw, &bsh)) {
                set_scissor(p, bsx, bsy, bsw, bsh);
                bool has_rad = list->blur_radii[0] > 0.0f || list->blur_radii[1] > 0.0f ||
                               list->blur_radii[2] > 0.0f || list->blur_radii[3] > 0.0f;
                uint32_t bw1_c = r->blur_w / 2u; if (bw1_c < 1u) bw1_c = 1u;
                uint32_t bh1_c = r->blur_h / 2u; if (bh1_c < 1u) bh1_c = 1u;
                UiPush pc = {
                    .clip_rect  = { list->blur_rect.x, list->blur_rect.y,
                                    list->blur_rect.w, list->blur_rect.h },
                    .clip_radii = { list->blur_radii[0], list->blur_radii[1],
                                    list->blur_radii[2], list->blur_radii[3] },
                    .params     = { 3.0f, has_rad ? 1.0f : 0.0f, 0.5f / (float)bw1_c, 0.5f / (float)bh1_c },
                };
                draw_indexed(p, BYTE_SPAN(pc), 6, 1, 0, 0);
                ui->stats.draw_calls++;
            }
            blur_composited = true;
        }

        pass_end(p);
        run_cursor = chunk_end;
        pass_idx++;
    }

    (void)gpu_cmd_end_and_submit(gpu, cmd);
    r->frame_slot = (r->frame_slot + 1u) % FRAMES_IN_FLIGHT;
}

void mui_render_shutdown(MuiCtx *ui) {
    if (!ui) return;
    MuiRenderState *r = &ui->render;
    Gpu *gpu = ui->gpu;

    if (gpu) {
        if (HANDLE_VALID(r->pipe_main))      pipe_destroy(gpu, r->pipe_main);
        if (HANDLE_VALID(r->pipe_offscreen)) pipe_destroy(gpu, r->pipe_offscreen);
        if (HANDLE_VALID(r->pipe_composite)) pipe_destroy(gpu, r->pipe_composite);
        if (HANDLE_VALID(r->target))         image_destroy(gpu, r->target);
        for (uint32_t i = 0; i < 3; ++i)
            if (HANDLE_VALID(r->blur_img[i])) image_destroy(gpu, r->blur_img[i]);
        if (HANDLE_VALID(r->white_img))      image_destroy(gpu, r->white_img);
        if (HANDLE_VALID(r->sampler))        sampler_destroy(gpu, r->sampler);
        if (HANDLE_VALID(r->vb))             buffer_destroy(gpu, r->vb);
    }

    for (uint32_t i = 0; i < r->page_count; ++i) {
        if (gpu && HANDLE_VALID(r->pages[i].img))
            image_destroy(gpu, r->pages[i].img);
        free(r->pages[i].cpu);
    }
    free(r->pages);

    if (r->images.slots) {
        for (uint32_t i = 1; i < r->images.cap; ++i) {
            MuiImageSlot *is = &r->images.slots[i];
            free(is->staging);
            if ((is->gen & 1) && gpu && HANDLE_VALID(is->gpu)) {
                if (is->owned) image_destroy(gpu, is->gpu);
                else (void)image_release_hardware_buffer(gpu, is->gpu);
            }
        }
        free(r->images.slots);
    }

    free(r->list.pos);
    free(r->list.attr);
    free(r->list.idx);
    free(r->list.runs);
    memset(r, 0, sizeof *r);
}
