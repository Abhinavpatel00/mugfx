#include "fg_mobile.h"
#include <stdlib.h>
#include <string.h>

#define FG_MAX_MIPS       16u
#define FG_POOL_IDLE_AGE  4u

typedef struct FgSubState {
    VkImageLayout         layout;
    VkPipelineStageFlags2 stage;
    VkAccessFlags2        access;
    bool                  write;
    uint32_t              last_writer;
    uint32_t              last_reader;
} FgSubState;

typedef struct FgPhysImage {
    Image      handle;
    uint32_t   mips;
    uint32_t   layers;
    bool       is_depth;
    FgSubState subs[FG_MAX_MIPS];
} FgPhysImage;

typedef struct FgImageSlot {
    bool          imported;
    bool          is_depth;
    bool          in_use;
    ImageDesc     desc;
    Image         handle;
    VkImageLayout initial_layout;
    VkImageLayout final_layout;
    uint32_t      first_live_pass;
    uint32_t      last_live_pass;
    uint32_t      last_reader_mip[FG_MAX_MIPS];
    uint32_t      last_writer_mip[FG_MAX_MIPS];
    FgPhysImage   inline_phys;
    FgPhysImage  *phys;
} FgImageSlot;

typedef struct FgBufferSlot {
    Buffer                handle;
    VkPipelineStageFlags2 cur_stage;
    VkAccessFlags2        cur_access;
    bool                  cur_write;
} FgBufferSlot;

typedef struct FgTransientCacheEntry {
    ImageDesc   desc;
    FgPhysImage phys;
    uint64_t    last_used_frame;
    uint32_t    busy_until_pass;
    bool        active;
} FgTransientCacheEntry;

typedef struct FgPassNode {
    FgPassDesc desc;
    bool       live;
} FgPassNode;

struct Fg {
    Gpu                   *gpu;
    uint64_t               frame_id;
    FgImageSlot           *images;
    uint32_t               image_count, image_cap;
    FgBufferSlot          *buffers;
    uint32_t               buffer_count, buffer_cap;
    FgPassNode            *passes;
    uint32_t               pass_count, pass_cap;
    FgTransientCacheEntry *pool;
    uint32_t               pool_count, pool_cap;
};

static VkPipelineStageFlags2 fg_stage_mask(StageFlags stages, bool graphics) {
    VkPipelineStageFlags2 out = 0;
    if (stages & STAGE_VERTEX)   out |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (stages & STAGE_FRAGMENT) out |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (stages & STAGE_COMPUTE)  out |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    if (!out) out = graphics ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    return out;
}

static void fg_access_info(FgAccess acc, StageFlags stages, bool graphics, bool is_depth,
                           VkPipelineStageFlags2 *stage, VkAccessFlags2 *access,
                           VkImageLayout *layout, bool *is_write) {
    *is_write = false;
    switch (acc) {
    case FG_READ_SAMPLED:
        *stage = fg_stage_mask(stages, graphics);
        *access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        *layout = is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        break;
    case FG_READ_STORAGE:
        *stage = fg_stage_mask(stages, graphics);
        *access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        *layout = VK_IMAGE_LAYOUT_GENERAL;
        break;
    case FG_WRITE_STORAGE:
        *stage = fg_stage_mask(stages, graphics);
        *access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *layout = VK_IMAGE_LAYOUT_GENERAL;
        *is_write = true;
        break;
    case FG_RW_STORAGE:
        *stage = fg_stage_mask(stages, graphics);
        *access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *layout = VK_IMAGE_LAYOUT_GENERAL;
        *is_write = true;
        break;
    case FG_READ_UNIFORM:
        *stage = fg_stage_mask(stages, graphics);
        *access = VK_ACCESS_2_UNIFORM_READ_BIT;
        *layout = VK_IMAGE_LAYOUT_UNDEFINED;
        break;
    case FG_READ_VERTEX:
        *stage = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
        *access = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;
        *layout = VK_IMAGE_LAYOUT_UNDEFINED;
        break;
    case FG_READ_INDEX:
        *stage = VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
        *access = VK_ACCESS_2_INDEX_READ_BIT;
        *layout = VK_IMAGE_LAYOUT_UNDEFINED;
        break;
    case FG_READ_INDIRECT:
        *stage = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        *access = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
        *layout = VK_IMAGE_LAYOUT_UNDEFINED;
        break;
    case FG_ATTACH_COLOR:
        *stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        *access = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        *layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        *is_write = true;
        break;
    case FG_ATTACH_DEPTH_WRITE:
        *stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        *access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        *layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        *is_write = true;
        break;
    case FG_ATTACH_DEPTH_READ:
        *stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        *access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        *layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        break;
    case FG_READ_INPUT_ATTACH:
        *stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        *access = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
        *layout = is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        break;
    }
}

static uint32_t clamped_mips(uint32_t m) {
    if (!m) return 1u;
    return m > FG_MAX_MIPS ? FG_MAX_MIPS : m;
}

static uint32_t slot_mips(const FgImageSlot *s) {
    return s->phys ? s->phys->mips : (s->imported ? s->inline_phys.mips : clamped_mips(s->desc.mips));
}

static void mip_span(uint32_t total_mips, uint32_t base, uint32_t count, uint32_t *out_begin, uint32_t *out_end) {
    uint32_t b = base < total_mips ? base : total_mips - 1u;
    uint32_t e = count ? b + count : total_mips;
    if (e > total_mips) e = total_mips;
    *out_begin = b;
    *out_end = e;
}

Fg *fg_create(Gpu *g) {
    if (!g) return NULL;
    Fg *fg = calloc(1, sizeof *fg);
    if (!fg) return NULL;
    fg->gpu = g;
    fg->image_cap = 128u;
    fg->buffer_cap = 128u;
    fg->pass_cap = 128u;
    fg->pool_cap = 64u;
    fg->images = calloc(fg->image_cap, sizeof *fg->images);
    fg->buffers = calloc(fg->buffer_cap, sizeof *fg->buffers);
    fg->passes = calloc(fg->pass_cap, sizeof *fg->passes);
    fg->pool = calloc(fg->pool_cap, sizeof *fg->pool);
    if (!fg->images || !fg->buffers || !fg->passes || !fg->pool) {
        fg_destroy(fg);
        return NULL;
    }
    return fg;
}

void fg_destroy(Fg *fg) {
    if (!fg) return;
    for (uint32_t i = 0; i < fg->pool_count; ++i) {
        if (fg->pool[i].active && HANDLE_VALID(fg->pool[i].phys.handle))
            image_destroy(fg->gpu, fg->pool[i].phys.handle);
    }
    free(fg->images);
    free(fg->buffers);
    free(fg->passes);
    free(fg->pool);
    free(fg);
}

void fg_begin(Fg *fg) {
    if (!fg) return;
    ++fg->frame_id;
    fg->image_count = 0;
    fg->buffer_count = 0;
    fg->pass_count = 0;
    for (uint32_t i = 0; i < fg->pool_count; ++i) {
        FgTransientCacheEntry *e = &fg->pool[i];
        if (!e->active) continue;
        e->busy_until_pass = 0;
        if (fg->frame_id > e->last_used_frame + FG_POOL_IDLE_AGE) {
            if (HANDLE_VALID(e->phys.handle)) image_destroy(fg->gpu, e->phys.handle);
            *e = (FgTransientCacheEntry){0};
        }
    }
}

FgImage fg_import_image(Fg *fg, Image img, VkImageLayout initial_layout,
                        VkImageLayout final_layout, bool is_depth) {
    if (!fg || !HANDLE_VALID(img)) return FG_IMAGE_NIL;
    if (fg->image_count == fg->image_cap) {
        uint32_t nc = fg->image_cap * 2u;
        FgImageSlot *p = realloc(fg->images, nc * sizeof *p);
        if (!p) return FG_IMAGE_NIL;
        fg->images = p;
        fg->image_cap = nc;
    }
    uint32_t idx = fg->image_count++;
    uint32_t mips = clamped_mips(gpu_image_mips(fg->gpu, img));
    FgImageSlot *s = &fg->images[idx];
    *s = (FgImageSlot){
        .imported        = true,
        .is_depth        = is_depth,
        .handle          = img,
        .initial_layout  = initial_layout,
        .final_layout    = final_layout,
        .first_live_pass = UINT32_MAX,
        .last_live_pass  = 0,
        .inline_phys = {
            .handle   = img,
            .mips     = mips,
            .layers   = 1u,
            .is_depth = is_depth
        }
    };
    s->phys = &s->inline_phys;
    for (uint32_t m = 0; m < FG_MAX_MIPS; ++m) {
        s->last_reader_mip[m] = UINT32_MAX;
        s->last_writer_mip[m] = UINT32_MAX;
        s->inline_phys.subs[m] = (FgSubState){
            .layout      = initial_layout,
            .stage       = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
            .access      = 0,
            .write       = false,
            .last_writer = UINT32_MAX,
            .last_reader = UINT32_MAX
        };
    }
    return (FgImage){ idx + 1u };
}

FgImage fg_transient_image(Fg *fg, const ImageDesc *desc) {
    if (!fg || !desc) return FG_IMAGE_NIL;
    if (fg->image_count == fg->image_cap) {
        uint32_t nc = fg->image_cap * 2u;
        FgImageSlot *p = realloc(fg->images, nc * sizeof *p);
        if (!p) return FG_IMAGE_NIL;
        fg->images = p;
        fg->image_cap = nc;
    }
    uint32_t idx = fg->image_count++;
    bool is_depth = desc->format == FMT_D32F || desc->format == FMT_D16_UNORM || desc->format == FMT_D24S8;
    FgImageSlot *s = &fg->images[idx];
    *s = (FgImageSlot){
        .imported        = false,
        .is_depth        = is_depth,
        .desc            = *desc,
        .first_live_pass = UINT32_MAX,
        .last_live_pass  = 0
    };
    s->desc.name = NULL;
    for (uint32_t m = 0; m < FG_MAX_MIPS; ++m) {
        s->last_reader_mip[m] = UINT32_MAX;
        s->last_writer_mip[m] = UINT32_MAX;
    }
    return (FgImage){ idx + 1u };
}

FgBuffer fg_import_buffer(Fg *fg, Buffer buf, VkPipelineStageFlags2 initial_stage,
                          VkAccessFlags2 initial_access) {
    if (!fg || !HANDLE_VALID(buf)) return FG_BUFFER_NIL;
    if (fg->buffer_count == fg->buffer_cap) {
        uint32_t nc = fg->buffer_cap * 2u;
        FgBufferSlot *p = realloc(fg->buffers, nc * sizeof *p);
        if (!p) return FG_BUFFER_NIL;
        fg->buffers = p;
        fg->buffer_cap = nc;
    }
    uint32_t idx = fg->buffer_count++;
    fg->buffers[idx] = (FgBufferSlot){
        .handle     = buf,
        .cur_stage  = initial_stage ? initial_stage : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        .cur_access = initial_access,
        .cur_write  = initial_access != 0
    };
    return (FgBuffer){ idx + 1u };
}

Image fg_image_handle(const Fg *fg, FgImage img) {
    if (!fg || !img.index || img.index > fg->image_count) return IMAGE_NIL;
    return fg->images[img.index - 1u].handle;
}

Buffer fg_buffer_handle(const Fg *fg, FgBuffer buf) {
    if (!fg || !buf.index || buf.index > fg->buffer_count) return BUFFER_NIL;
    return fg->buffers[buf.index - 1u].handle;
}

uint32_t fg_sampled_id(const Fg *fg, FgImage img) {
    Image h = fg_image_handle(fg, img);
    return HANDLE_VALID(h) ? image_sampled_id(fg->gpu, h) : 0u;
}

uint32_t fg_storage_id(const Fg *fg, FgImage img) {
    Image h = fg_image_handle(fg, img);
    return HANDLE_VALID(h) ? image_storage_id(fg->gpu, h) : 0u;
}

bool fg_add_pass(Fg *fg, const FgPassDesc *desc) {
    if (!fg || !desc) return false;
    if (fg->pass_count == fg->pass_cap) {
        uint32_t nc = fg->pass_cap * 2u;
        FgPassNode *p = realloc(fg->passes, nc * sizeof *p);
        if (!p) return false;
        fg->passes = p;
        fg->pass_cap = nc;
    }
    fg->passes[fg->pass_count++] = (FgPassNode){ .desc = *desc, .live = false };
    return true;
}

static bool desc_matches(const ImageDesc *a, const ImageDesc *b) {
    return a->width == b->width && a->height == b->height &&
           a->depth == b->depth && a->layers == b->layers && a->mips == b->mips &&
           a->format == b->format && a->usage == b->usage &&
           a->samples == b->samples && a->transient == b->transient;
}

static FgPhysImage *fg_acquire_transient(Fg *fg, const ImageDesc *desc,
                                         uint32_t first_pass, uint32_t last_pass,
                                         FgStats *stats) {
    bool is_depth = desc->format == FMT_D32F || desc->format == FMT_D16_UNORM || desc->format == FMT_D24S8;
    uint32_t mips = clamped_mips(desc->mips);
    uint32_t layers = desc->layers ? desc->layers : 1u;

    /* Reuse matching entry whose intra-frame lifetime does not overlap first_pass */
    for (uint32_t i = 0; i < fg->pool_count; ++i) {
        FgTransientCacheEntry *e = &fg->pool[i];
        if (!e->active) continue;
        if (e->busy_until_pass <= first_pass && desc_matches(&e->desc, desc)) {
            e->busy_until_pass = last_pass + 1u;
            e->last_used_frame = fg->frame_id;
            ++stats->transient_reuses;
            return &e->phys;
        }
    }

    Image img = image_create(fg->gpu, desc);
    if (!HANDLE_VALID(img)) return NULL;
    ++stats->transient_allocations;

    int32_t slot_idx = -1;
    for (uint32_t i = 0; i < fg->pool_count; ++i) {
        if (!fg->pool[i].active) { slot_idx = (int32_t)i; break; }
    }
    if (slot_idx < 0) {
        if (fg->pool_count == fg->pool_cap) {
            uint32_t nc = fg->pool_cap * 2u;
            FgTransientCacheEntry *np = realloc(fg->pool, nc * sizeof *np);
            if (!np) { image_destroy(fg->gpu, img); return NULL; }
            fg->pool = np;
            fg->pool_cap = nc;
        }
        slot_idx = (int32_t)fg->pool_count++;
    }

    FgTransientCacheEntry *e = &fg->pool[slot_idx];
    *e = (FgTransientCacheEntry){
        .desc = *desc,
        .phys = {
            .handle   = img,
            .mips     = mips,
            .layers   = layers,
            .is_depth = is_depth
        },
        .last_used_frame = fg->frame_id,
        .busy_until_pass = last_pass + 1u,
        .active          = true
    };
    e->desc.name = NULL;
    for (uint32_t m = 0; m < FG_MAX_MIPS; ++m) {
        e->phys.subs[m] = (FgSubState){
            .layout      = VK_IMAGE_LAYOUT_UNDEFINED,
            .stage       = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
            .access      = 0,
            .write       = false,
            .last_writer = UINT32_MAX,
            .last_reader = UINT32_MAX
        };
    }
    return &e->phys;
}

static bool pass_reads_or_writes_mip(const FgPassDesc *d, uint32_t img_idx, uint32_t total_mips,
                                     uint32_t mip, bool want_write) {
    for (uint32_t c = 0; c < d->color_count; ++c) {
        if (d->colors[c].image.index == img_idx && clamped_mips(d->colors[c].mip + 1u) - 1u == mip && want_write)
            return true;
        if (d->colors[c].resolve.index == img_idx && d->colors[c].mip == mip && want_write)
            return true;
    }
    if (d->has_depth && d->depth.image.index == img_idx && d->depth.mip == mip) {
        if (want_write && !d->depth.read_only) return true;
        if (!want_write && (d->depth.read_only || d->depth.load == VM_LOAD)) return true;
    }
    for (uint32_t c = 0; c < d->color_count; ++c) {
        if (!want_write && d->colors[c].image.index == img_idx && d->colors[c].load == VM_LOAD &&
            d->colors[c].mip == mip)
            return true;
    }
    for (uint32_t k = 0; k < d->image_count; ++k) {
        if (d->images[k].image.index != img_idx) continue;
        uint32_t b, e;
        mip_span(total_mips, d->images[k].mip, d->images[k].mip_count, &b, &e);
        if (mip < b || mip >= e) continue;
        bool writes = d->images[k].access == FG_WRITE_STORAGE || d->images[k].access == FG_RW_STORAGE;
        if (want_write && writes) return true;
        if (!want_write && !writes) return true;
    }
    return false;
}

static bool can_merge_subpass(const FgPassDesc *first, const FgPassDesc *next,
                              uint32_t sub_count, uint32_t next_idx, const FgPassNode *nodes) {
    (void)nodes; (void)next_idx;
    if (!first->graphics || !next->graphics || sub_count >= MAX_SUBPASSES) return false;
    if (first->width != next->width || first->height != next->height) return false;
    if (first->color_count != next->color_count || first->has_depth != next->has_depth) return false;
    if (first->has_depth && first->depth.image.index != next->depth.image.index) return false;
    for (uint32_t i = 0; i < first->color_count; ++i) {
        if (first->colors[i].image.index != next->colors[i].image.index ||
            first->colors[i].mip != next->colors[i].mip ||
            first->colors[i].layer != next->colors[i].layer)
            return false;
    }
    /* Next subpass may only use FG_READ_INPUT_ATTACH on this RP's own outputs, and cannot add storage barriers mid-RP */
    bool has_input_attach = false;
    for (uint32_t i = 0; i < next->image_count; ++i) {
        if (next->images[i].access == FG_READ_INPUT_ATTACH) has_input_attach = true;
        else if (next->images[i].access == FG_WRITE_STORAGE || next->images[i].access == FG_RW_STORAGE) return false;
        else {
            /* Reads of external textures: safe only if not written by first pass */
            uint32_t img_idx = next->images[i].image.index;
            for (uint32_t c = 0; c < first->color_count; ++c)
                if (first->colors[c].image.index == img_idx || first->colors[c].resolve.index == img_idx) return false;
            if (first->has_depth && !first->depth.read_only && first->depth.image.index == img_idx) return false;
        }
    }
    for (uint32_t i = 0; i < next->buffer_count; ++i) {
        if (next->buffers[i].access == FG_WRITE_STORAGE || next->buffers[i].access == FG_RW_STORAGE) return false;
    }
    return has_input_attach;
}

static void emit_image_barrier_mips(GpuCmd *cmd, VkImageMemoryBarrier2 *arr, uint32_t *count,
                                    FgImageSlot *slot, uint32_t mip_begin, uint32_t mip_end,
                                    uint32_t layer_base, uint32_t layer_count,
                                    VkImageLayout dst_layout, VkPipelineStageFlags2 dst_stage,
                                    VkAccessFlags2 dst_access, bool is_write,
                                    bool discard_old, uint32_t pass_idx) {
    (void)cmd;
    FgPhysImage *phys = slot->phys;
    VkImageAspectFlags aspect = phys->is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    uint32_t first_barrier = *count;
    for (uint32_t m = mip_begin; m < mip_end; ++m) {
        FgSubState *st = &phys->subs[m];
        VkImageLayout old_l = discard_old ? VK_IMAGE_LAYOUT_UNDEFINED : st->layout;
        if (old_l != dst_layout || st->write || (is_write && st->last_reader != UINT32_MAX)) {
            bool need_mem = st->write || (old_l != dst_layout);
            VkAccessFlags2 src_a = need_mem && st->write ? st->access : 0;
            VkAccessFlags2 dst_a = need_mem ? dst_access : 0;
            if (*count > first_barrier) {
                VkImageMemoryBarrier2 *prev = &arr[*count - 1u];
                if (prev->subresourceRange.baseMipLevel + prev->subresourceRange.levelCount == m &&
                    prev->oldLayout == old_l && prev->srcStageMask == st->stage &&
                    prev->srcAccessMask == src_a && prev->dstAccessMask == dst_a) {
                    ++prev->subresourceRange.levelCount;
                    goto update_state;
                }
            }
            arr[(*count)++] = (VkImageMemoryBarrier2){
                .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask        = st->stage,
                .srcAccessMask       = src_a,
                .dstStageMask        = dst_stage,
                .dstAccessMask       = dst_a,
                .oldLayout           = old_l,
                .newLayout           = dst_layout,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image               = VK_NULL_HANDLE,
                .subresourceRange    = { aspect, m, 1u, layer_base, layer_count ? layer_count : VK_REMAINING_ARRAY_LAYERS }
            };
        }
    update_state:
        st->layout = dst_layout;
        st->stage = is_write ? dst_stage : (st->stage | dst_stage);
        st->access = is_write ? dst_access : (st->access | dst_access);
        st->write = is_write;
        if (is_write) { st->last_writer = pass_idx; st->last_reader = UINT32_MAX; }
        else st->last_reader = pass_idx;
    }
}

bool fg_compile_and_execute(Fg *fg, FgStats *out_stats) {
    if (!fg) return false;
    FgStats stats = {0};
    if (!fg->pass_count) {
        if (out_stats) *out_stats = stats;
        return true;
    }

    /* 1. Seed liveness from side effects and writes to imported resources */
    for (uint32_t p = 0; p < fg->pass_count; ++p) {
        const FgPassDesc *d = &fg->passes[p].desc;
        if (d->has_side_effects) fg->passes[p].live = true;
        for (uint32_t i = 0; i < d->color_count; ++i) {
            uint32_t idx = d->colors[i].image.index;
            if (idx && idx <= fg->image_count && fg->images[idx - 1u].imported) fg->passes[p].live = true;
            uint32_t ridx = d->colors[i].resolve.index;
            if (ridx && ridx <= fg->image_count && fg->images[ridx - 1u].imported) fg->passes[p].live = true;
        }
        if (d->has_depth && d->depth.image.index && d->depth.image.index <= fg->image_count &&
            fg->images[d->depth.image.index - 1u].imported && !d->depth.read_only) {
            fg->passes[p].live = true;
        }
        for (uint32_t i = 0; i < d->image_count; ++i) {
            FgImageUse u = d->images[i];
            if ((u.access == FG_WRITE_STORAGE || u.access == FG_RW_STORAGE) &&
                u.image.index && u.image.index <= fg->image_count && fg->images[u.image.index - 1u].imported) {
                fg->passes[p].live = true;
            }
        }
        for (uint32_t i = 0; i < d->buffer_count; ++i) {
            FgBufferUse u = d->buffers[i];
            if (u.access == FG_WRITE_STORAGE || u.access == FG_RW_STORAGE) fg->passes[p].live = true;
        }
    }

    /* Reverse liveness propagation per (image, mip) and buffer */
    for (uint32_t pass_iter = fg->pass_count; pass_iter > 0; --pass_iter) {
        uint32_t p = pass_iter - 1u;
        if (!fg->passes[p].live) continue;
        const FgPassDesc *d = &fg->passes[p].desc;
        for (uint32_t i = 0; i < d->image_count; ++i) {
            uint32_t img_idx = d->images[i].image.index;
            if (!img_idx || img_idx > fg->image_count) continue;
            uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
            uint32_t b, e;
            mip_span(tm, d->images[i].mip, d->images[i].mip_count, &b, &e);
            for (uint32_t m = b; m < e; ++m) {
                for (uint32_t prev = p; prev > 0; --prev) {
                    if (pass_reads_or_writes_mip(&fg->passes[prev - 1u].desc, img_idx, tm, m, true)) {
                        fg->passes[prev - 1u].live = true;
                        break;
                    }
                }
            }
        }
        for (uint32_t c = 0; c < d->color_count; ++c) {
            if (d->colors[c].load != VM_LOAD) continue;
            uint32_t img_idx = d->colors[c].image.index;
            if (!img_idx || img_idx > fg->image_count) continue;
            uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
            for (uint32_t prev = p; prev > 0; --prev) {
                if (pass_reads_or_writes_mip(&fg->passes[prev - 1u].desc, img_idx, tm, d->colors[c].mip, true)) {
                    fg->passes[prev - 1u].live = true;
                    break;
                }
            }
        }
        if (d->has_depth && (d->depth.load == VM_LOAD || d->depth.read_only)) {
            uint32_t img_idx = d->depth.image.index;
            if (img_idx && img_idx <= fg->image_count) {
                uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
                for (uint32_t prev = p; prev > 0; --prev) {
                    if (pass_reads_or_writes_mip(&fg->passes[prev - 1u].desc, img_idx, tm, d->depth.mip, true)) {
                        fg->passes[prev - 1u].live = true;
                        break;
                    }
                }
            }
        }
        for (uint32_t i = 0; i < d->buffer_count; ++i) {
            uint32_t buf_idx = d->buffers[i].buffer.index;
            if (!buf_idx) continue;
            for (uint32_t prev = p; prev > 0; --prev) {
                const FgPassDesc *pd = &fg->passes[prev - 1u].desc;
                bool wrote = false;
                for (uint32_t k = 0; k < pd->buffer_count; ++k)
                    if (pd->buffers[k].buffer.index == buf_idx &&
                        (pd->buffers[k].access == FG_WRITE_STORAGE || pd->buffers[k].access == FG_RW_STORAGE)) wrote = true;
                if (wrote) { fg->passes[prev - 1u].live = true; break; }
            }
        }
    }

    /* 2. Track [first_live_pass, last_live_pass] lifetimes and per-mip last readers/writers */
    for (uint32_t p = 0; p < fg->pass_count; ++p) {
        if (!fg->passes[p].live) { ++stats.passes_culled; continue; }
        ++stats.passes_submitted;
        const FgPassDesc *d = &fg->passes[p].desc;
        for (uint32_t i = 0; i < d->color_count; ++i) {
            uint32_t idx = d->colors[i].image.index;
            if (idx && idx <= fg->image_count) {
                FgImageSlot *s = &fg->images[idx - 1u];
                s->in_use = true;
                if (p < s->first_live_pass) s->first_live_pass = p;
                if (p > s->last_live_pass)  s->last_live_pass = p;
                if (d->colors[i].mip < FG_MAX_MIPS) s->last_writer_mip[d->colors[i].mip] = p;
            }
            uint32_t ridx = d->colors[i].resolve.index;
            if (ridx && ridx <= fg->image_count) {
                FgImageSlot *s = &fg->images[ridx - 1u];
                s->in_use = true;
                if (p < s->first_live_pass) s->first_live_pass = p;
                if (p > s->last_live_pass)  s->last_live_pass = p;
                if (d->colors[i].mip < FG_MAX_MIPS) s->last_writer_mip[d->colors[i].mip] = p;
            }
        }
        if (d->has_depth && d->depth.image.index && d->depth.image.index <= fg->image_count) {
            FgImageSlot *s = &fg->images[d->depth.image.index - 1u];
            s->in_use = true;
            if (p < s->first_live_pass) s->first_live_pass = p;
            if (p > s->last_live_pass)  s->last_live_pass = p;
            if (d->depth.mip < FG_MAX_MIPS) {
                if (d->depth.read_only) s->last_reader_mip[d->depth.mip] = p;
                else s->last_writer_mip[d->depth.mip] = p;
            }
        }
        for (uint32_t i = 0; i < d->image_count; ++i) {
            uint32_t idx = d->images[i].image.index;
            if (!idx || idx > fg->image_count) continue;
            FgImageSlot *s = &fg->images[idx - 1u];
            s->in_use = true;
            if (p < s->first_live_pass) s->first_live_pass = p;
            if (p > s->last_live_pass)  s->last_live_pass = p;
            uint32_t tm = slot_mips(s);
            uint32_t b, e;
            mip_span(tm, d->images[i].mip, d->images[i].mip_count, &b, &e);
            bool writes = d->images[i].access == FG_WRITE_STORAGE || d->images[i].access == FG_RW_STORAGE;
            for (uint32_t m = b; m < e; ++m) {
                if (writes) s->last_writer_mip[m] = p;
                else s->last_reader_mip[m] = p;
            }
        }
    }

    /* Materialize transient images with intra-frame aliasing + LRU cache */
    for (uint32_t i = 0; i < fg->image_count; ++i) {
        FgImageSlot *s = &fg->images[i];
        if (!s->imported && s->in_use) {
            s->phys = fg_acquire_transient(fg, &s->desc, s->first_live_pass, s->last_live_pass, &stats);
            if (!s->phys) return false;
            s->handle = s->phys->handle;
        }
    }

    /* 3. Compile passes (merging consecutive subpass-compatible graphics passes) */
    GpuCmd *cmd = gpu_cmd_begin(fg->gpu);
    if (!cmd) return false;

    for (uint32_t p = 0; p < fg->pass_count; ++p) {
        if (!fg->passes[p].live) continue;
        const FgPassDesc *d = &fg->passes[p].desc;

        /* Check if consecutive live passes merge as subpasses of this graphics pass */
        uint32_t merged_indices[MAX_SUBPASSES];
        uint32_t sub_count = 1u;
        merged_indices[0] = p;
        if (d->graphics) {
            uint32_t scan = p + 1u;
            while (scan < fg->pass_count && sub_count < MAX_SUBPASSES) {
                if (!fg->passes[scan].live) { ++scan; continue; }
                if (!can_merge_subpass(d, &fg->passes[scan].desc, sub_count, scan, fg->passes)) break;
                merged_indices[sub_count++] = scan;
                ++scan;
            }
        }
        stats.subpasses_merged += sub_count - 1u;

        VkImageMemoryBarrier2  img_barriers[MAX_IMAGE_USES * FG_MAX_MIPS + 2u * MAX_COLOR_ATTACHMENTS + 1u];
        VkBufferMemoryBarrier2 buf_barriers[MAX_BUFFER_USES];
        uint32_t img_count = 0, buf_count = 0;

        /* Collect pre-pass (or pre-merged-RP) barriers for buffers & external images */
        for (uint32_t s = 0; s < sub_count; ++s) {
            const FgPassDesc *sd = &fg->passes[merged_indices[s]].desc;
            for (uint32_t i = 0; i < sd->buffer_count; ++i) {
                FgBufferUse u = sd->buffers[i];
                if (!u.buffer.index || u.buffer.index > fg->buffer_count) continue;
                FgBufferSlot *bs = &fg->buffers[u.buffer.index - 1u];
                VkPipelineStageFlags2 dst_stage = 0; VkAccessFlags2 dst_access = 0; VkImageLayout unused = VK_IMAGE_LAYOUT_UNDEFINED; bool is_write = false;
                fg_access_info(u.access, u.stages, sd->graphics, false, &dst_stage, &dst_access, &unused, &is_write);
                if (bs->cur_write || is_write) {
                    buf_barriers[buf_count++] = (VkBufferMemoryBarrier2){
                        .sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                        .srcStageMask        = bs->cur_stage,
                        .srcAccessMask       = bs->cur_write ? bs->cur_access : 0,
                        .dstStageMask        = dst_stage,
                        .dstAccessMask       = bs->cur_write ? dst_access : 0,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .buffer              = gpu_raw_buffer(fg->gpu, bs->handle),
                        .offset              = 0,
                        .size                = VK_WHOLE_SIZE
                    };
                }
                bs->cur_stage = dst_stage;
                bs->cur_access = dst_access;
                bs->cur_write = is_write;
            }

            for (uint32_t i = 0; i < sd->image_count; ++i) {
                FgImageUse u = sd->images[i];
                if (u.access == FG_READ_INPUT_ATTACH) continue; /* handled inside subpass */
                if (!u.image.index || u.image.index > fg->image_count) continue;
                FgImageSlot *is = &fg->images[u.image.index - 1u];
                VkPipelineStageFlags2 dst_stage = 0; VkAccessFlags2 dst_access = 0; VkImageLayout dst_layout = VK_IMAGE_LAYOUT_UNDEFINED; bool is_write = false;
                fg_access_info(u.access, u.stages, sd->graphics, is->is_depth, &dst_stage, &dst_access, &dst_layout, &is_write);
                uint32_t tm = slot_mips(is);
                uint32_t b, e;
                mip_span(tm, u.mip, u.mip_count, &b, &e);
                uint32_t before = img_count;
                emit_image_barrier_mips(cmd, img_barriers, &img_count, is, b, e,
                                        u.layer, u.layer_count, dst_layout, dst_stage, dst_access,
                                        is_write, false, merged_indices[s]);
                for (uint32_t k = before; k < img_count; ++k)
                    img_barriers[k].image = gpu_raw_image(fg->gpu, is->handle);
            }
        }

        GpuRenderPassDesc rp = {0};
        if (d->graphics) {
            uint32_t last_sub_p = merged_indices[sub_count - 1u];
            rp = (GpuRenderPassDesc){
                .width         = d->width,
                .height        = d->height,
                .color_count   = d->color_count,
                .has_depth     = d->has_depth,
                .subpass_count = sub_count > 1u ? sub_count : 0u
            };
            if (sub_count > 1u) {
                for (uint32_t s = 0; s < sub_count; ++s) {
                    const FgPassDesc *sd = &fg->passes[merged_indices[s]].desc;
                    uint8_t input_mask = 0;
                    uint8_t write_mask = 0;
                    for (uint32_t u = 0; u < sd->image_count; ++u) {
                        if (sd->images[u].access != FG_READ_INPUT_ATTACH) continue;
                        uint32_t tidx = sd->images[u].image.index;
                        for (uint32_t c = 0; c < sd->color_count; ++c)
                            if (sd->colors[c].image.index == tidx) input_mask |= (uint8_t)(1u << c);
                        if (sd->has_depth && sd->depth.image.index == tidx) input_mask |= 0x80u;
                    }
                    for (uint32_t c = 0; c < sd->color_count; ++c) {
                        if (!(input_mask & (1u << c))) write_mask |= (uint8_t)(1u << c);
                    }
                    rp.subpasses[s] = (SubpassDesc){
                        .color_write_mask  = write_mask,
                        .input_attach_mask = input_mask,
                        .depth_read_only   = sd->has_depth && sd->depth.read_only
                    };
                }
            }

            for (uint32_t i = 0; i < d->color_count; ++i) {
                const FgAttach *a = &d->colors[i];
                FgImageSlot *is = &fg->images[a->image.index - 1u];
                uint32_t mip = a->mip < FG_MAX_MIPS ? a->mip : 0u;
                FgSubState *st = &is->phys->subs[mip];
                VkImageLayout old_l = (a->load == VM_LOAD) ? st->layout : VK_IMAGE_LAYOUT_UNDEFINED;
                VkImageLayout attach_l = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                if (old_l != attach_l || st->write || st->last_reader != UINT32_MAX) {
                    img_barriers[img_count++] = (VkImageMemoryBarrier2){
                        .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask        = st->stage,
                        .srcAccessMask       = st->write ? st->access : 0,
                        .dstStageMask        = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        .dstAccessMask       = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                        .oldLayout           = old_l,
                        .newLayout           = attach_l,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image               = gpu_raw_image(fg->gpu, is->handle),
                        .subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1u, a->layer, 1u }
                    };
                }
                bool needed_later = is->imported || (is->last_reader_mip[mip] > last_sub_p && is->last_reader_mip[mip] != UINT32_MAX);
                VkImageLayout final_l = (is->imported && is->last_writer_mip[mip] <= last_sub_p &&
                                         (is->last_reader_mip[mip] <= last_sub_p || is->last_reader_mip[mip] == UINT32_MAX) &&
                                         is->final_layout != VK_IMAGE_LAYOUT_UNDEFINED) ? is->final_layout : attach_l;
                ImageSub resolve_sub = {0};
                if (a->resolve.index) resolve_sub = SUB(fg->images[a->resolve.index - 1u].handle);
                rp.colors[i] = (GpuRenderPassAttach){
                    .image          = (ImageSub){ .image = is->handle, .mip = mip, .mip_count = 1u, .layer = a->layer, .layer_count = 1u },
                    .resolve        = resolve_sub,
                    .resolve_mode   = a->resolve_mode,
                    .load           = a->load,
                    .store          = (needed_later || a->resolve.index) ? VM_STORE : VM_STORE_DISCARD,
                    .initial_layout = attach_l,
                    .final_layout   = final_l
                };
                memcpy(rp.colors[i].clear, a->clear, sizeof(rp.colors[i].clear));
                if (a->resolve.index) {
                    FgImageSlot *rs = &fg->images[a->resolve.index - 1u];
                    FgSubState *rst = &rs->phys->subs[mip];
                    img_barriers[img_count++] = (VkImageMemoryBarrier2){
                        .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask        = rst->stage,
                        .srcAccessMask       = rst->write ? rst->access : 0,
                        .dstStageMask        = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        .dstAccessMask       = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                        .oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED,
                        .newLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image               = gpu_raw_image(fg->gpu, rs->handle),
                        .subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 1u, a->layer, 1u }
                    };
                    rst->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                    rst->stage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                    rst->access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                    rst->write  = true;
                    rp.colors[i].store = VM_STORE_DISCARD;
                }
                st->layout      = final_l;
                st->stage       = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                st->access      = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                st->write       = true;
                st->last_writer = last_sub_p;
                st->last_reader = UINT32_MAX;
            }

            if (d->has_depth) {
                const FgAttach *a = &d->depth;
                FgImageSlot *ds = &fg->images[a->image.index - 1u];
                uint32_t mip = a->mip < FG_MAX_MIPS ? a->mip : 0u;
                FgSubState *st = &ds->phys->subs[mip];
                bool ro = a->read_only;
                VkImageLayout old_l = (a->load == VM_LOAD || ro) ? st->layout : VK_IMAGE_LAYOUT_UNDEFINED;
                VkImageLayout attach_l = ro ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                            : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                VkPipelineStageFlags2 ds_stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                VkAccessFlags2 ds_access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                           (ro ? 0 : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
                if (old_l != attach_l || st->write || (!ro && st->last_reader != UINT32_MAX)) {
                    img_barriers[img_count++] = (VkImageMemoryBarrier2){
                        .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask        = st->stage,
                        .srcAccessMask       = st->write ? st->access : 0,
                        .dstStageMask        = ds_stage,
                        .dstAccessMask       = ds_access,
                        .oldLayout           = old_l,
                        .newLayout           = attach_l,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image               = gpu_raw_image(fg->gpu, ds->handle),
                        .subresourceRange    = { VK_IMAGE_ASPECT_DEPTH_BIT, mip, 1u, a->layer, 1u }
                    };
                }
                bool needed_later = ds->imported || (ds->last_reader_mip[mip] > last_sub_p && ds->last_reader_mip[mip] != UINT32_MAX);
                rp.depth = (GpuRenderPassAttach){
                    .image          = (ImageSub){ .image = ds->handle, .mip = mip, .mip_count = 1u, .layer = a->layer, .layer_count = 1u },
                    .load           = a->load,
                    .store          = ro ? VM_STORE : (needed_later ? VM_STORE : VM_STORE_DISCARD),
                    .initial_layout = attach_l,
                    .final_layout   = attach_l,
                    .read_only      = ro
                };
                memcpy(rp.depth.clear, a->clear, sizeof(rp.depth.clear));
                st->layout      = attach_l;
                st->stage       = ds_stage;
                st->access      = ds_access;
                st->write       = !ro;
                if (!ro) { st->last_writer = last_sub_p; st->last_reader = UINT32_MAX; }
                else st->last_reader = last_sub_p;
            }
        }

        if (img_count || buf_count) {
            VkDependencyInfo dep = {
                .sType                    = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .bufferMemoryBarrierCount = buf_count,
                .pBufferMemoryBarriers    = buf_barriers,
                .imageMemoryBarrierCount  = img_count,
                .pImageMemoryBarriers     = img_barriers
            };
            gpu_cmd_barrier(cmd, &dep);
            ++stats.barrier_batches;
            stats.image_barriers += img_count;
            stats.buffer_barriers += buf_count;
        }

        if (d->graphics) {
            Pass *gp = gpu_cmd_begin_graphics(cmd, &rp);
            if (!gp) return false;
            for (uint32_t s = 0; s < sub_count; ++s) {
                if (s > 0) next_subpass(gp);
                const FgPassDesc *sd = &fg->passes[merged_indices[s]].desc;
                if (sd->record) sd->record(gp, sd->user);
            }
            gpu_cmd_end_graphics(cmd, gp);
            p = merged_indices[sub_count - 1u]; /* advance outer loop past merged subpasses */
        } else {
            Pass *cp = gpu_cmd_begin_compute(cmd, d->compute_pipe);
            if (!cp) return false;
            if (d->record) d->record(cp, d->user);
            gpu_cmd_end_compute(cmd, cp);
        }
    }

    /* 4. Transition any imported images not already in their final_layout */
    uint32_t final_count = 0;
    VkImageMemoryBarrier2 *final_barriers = calloc(fg->image_count ? fg->image_count : 1u, sizeof *final_barriers);
    if (!final_barriers) return false;
    for (uint32_t i = 0; i < fg->image_count; ++i) {
        FgImageSlot *is = &fg->images[i];
        if (!is->imported || is->final_layout == VK_IMAGE_LAYOUT_UNDEFINED) continue;
        FgSubState *st = &is->phys->subs[0];
        if (st->layout == is->final_layout) continue;
        VkImageAspectFlags aspect = is->is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        final_barriers[final_count++] = (VkImageMemoryBarrier2){
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask        = st->stage,
            .srcAccessMask       = st->write ? st->access : 0,
            .dstStageMask        = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
            .dstAccessMask       = 0,
            .oldLayout           = st->layout,
            .newLayout           = is->final_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image               = gpu_raw_image(fg->gpu, is->handle),
            .subresourceRange    = { aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS }
        };
    }
    if (final_count) {
        VkDependencyInfo dep = {
            .sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = final_count,
            .pImageMemoryBarriers    = final_barriers
        };
        gpu_cmd_barrier(cmd, &dep);
        ++stats.barrier_batches;
        stats.image_barriers += final_count;
    }
    free(final_barriers);

    if (out_stats) *out_stats = stats;
    bool ok = gpu_cmd_end_and_submit(fg->gpu, cmd);
    if (ok) {
        for (uint32_t i = 0; i < fg->image_count; ++i) {
            FgImageSlot *is = &fg->images[i];
            if (!is->imported) continue;
            FgSubState *st = &is->phys->subs[0];
            VkImageLayout layout = is->final_layout != VK_IMAGE_LAYOUT_UNDEFINED ? is->final_layout : st->layout;
            if (layout != VK_IMAGE_LAYOUT_UNDEFINED) {
                VkPipelineStageFlags2 pst = (layout == is->final_layout && layout != st->layout)
                    ? VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT : st->stage;
                VkAccessFlags2 pac = (layout == is->final_layout && layout != st->layout)
                    ? 0 : (st->write ? st->access : 0);
                gpu_mark_image_layout(fg->gpu, is->handle, layout, pst, pac);
            }
        }
    }
    return ok;
}
