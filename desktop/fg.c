#include "fg.h"
#include "../mu_lib/mu/mu_macros.h"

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

typedef struct FgPoolEntry {
    ImageDesc   desc;
    FgPhysImage phys;
    uint64_t    last_used_frame;
    uint32_t    busy_until_pass;
    bool        active;
} FgPoolEntry;

typedef struct FgPassNode {
    FgPassDesc desc;
    bool       live;
} FgPassNode;

struct Fg {
    Gpu          *gpu;
    uint64_t      frame_id;
    FgImageSlot  *images;
    uint32_t      image_count, image_cap;
    FgBufferSlot *buffers;
    uint32_t      buffer_count, buffer_cap;
    FgPassNode   *passes;
    uint32_t      pass_count, pass_cap;
    FgPoolEntry  *pool;
    uint32_t      pool_count, pool_cap;
};

static VkPipelineStageFlags2 map_stages(FgStageFlags s, bool graphics) {
    VkPipelineStageFlags2 out = 0;
    if (s & FG_STAGE_VERTEX)   out |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (s & FG_STAGE_FRAGMENT) out |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (s & FG_STAGE_COMPUTE)  out |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    if (s & FG_STAGE_TASK)     out |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT;
    if (s & FG_STAGE_MESH)     out |= VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
    if (s & FG_STAGE_TRANSFER) out |= VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    if (!out) out = graphics ? (VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT)
                             : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    return out;
}

static void map_image_access(FgAccess a, FgStageFlags stages, bool graphics, bool is_depth,
                             VkImageLayout *layout, VkPipelineStageFlags2 *stage,
                             VkAccessFlags2 *access, bool *is_write) {
    switch (a) {
    case FG_READ_SAMPLED:
        *layout = is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        *stage = map_stages(stages, graphics);
        *access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        *is_write = false;
        break;
    case FG_READ_STORAGE:
        *layout = VK_IMAGE_LAYOUT_GENERAL;
        *stage = map_stages(stages, graphics);
        *access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        *is_write = false;
        break;
    case FG_WRITE_STORAGE:
        *layout = VK_IMAGE_LAYOUT_GENERAL;
        *stage = map_stages(stages, graphics);
        *access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *is_write = true;
        break;
    case FG_RW_STORAGE:
        *layout = VK_IMAGE_LAYOUT_GENERAL;
        *stage = map_stages(stages, graphics);
        *access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *is_write = true;
        break;
    case FG_ATTACH_COLOR:
        *layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        *stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        *access = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        *is_write = true;
        break;
    case FG_ATTACH_DEPTH_WRITE:
        *layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        *stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        *access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        *is_write = true;
        break;
    case FG_ATTACH_DEPTH_READ:
        *layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        *stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        *access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        *is_write = false;
        break;
    default:
        *layout = VK_IMAGE_LAYOUT_GENERAL;
        *stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        *access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        *is_write = true;
        break;
    }
}

static void map_buffer_access(FgAccess a, FgStageFlags stages, bool graphics,
                              VkPipelineStageFlags2 *stage, VkAccessFlags2 *access, bool *is_write) {
    *stage = map_stages(stages, graphics);
    switch (a) {
    case FG_READ_UNIFORM:
        *access = VK_ACCESS_2_UNIFORM_READ_BIT;
        *is_write = false;
        break;
    case FG_READ_VERTEX:
        *stage = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
        *access = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;
        *is_write = false;
        break;
    case FG_READ_INDEX:
        *stage = VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
        *access = VK_ACCESS_2_INDEX_READ_BIT;
        *is_write = false;
        break;
    case FG_READ_INDIRECT:
        *stage = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        *access = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
        *is_write = false;
        break;
    case FG_READ_STORAGE:
        *access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        *is_write = false;
        break;
    case FG_WRITE_STORAGE:
        *access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *is_write = true;
        break;
    case FG_RW_STORAGE:
        *access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *is_write = true;
        break;
    default:
        *access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        *is_write = true;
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
    MU_ASSERT(g);
    Fg *fg = calloc(1, sizeof *fg);
    if (!fg) return NULL;
    fg->gpu        = g;
    fg->image_cap  = 128u;
    fg->buffer_cap = 128u;
    fg->pass_cap   = 128u;
    fg->pool_cap   = 64u;
    fg->images     = calloc(fg->image_cap, sizeof *fg->images);
    fg->buffers    = calloc(fg->buffer_cap, sizeof *fg->buffers);
    fg->passes     = calloc(fg->pass_cap, sizeof *fg->passes);
    fg->pool       = calloc(fg->pool_cap, sizeof *fg->pool);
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
    MU_ASSERT(fg);
    ++fg->frame_id;
    fg->image_count = 0;
    fg->buffer_count = 0;
    fg->pass_count = 0;
    for (uint32_t i = 0; i < fg->pool_count; ++i) {
        FgPoolEntry *e = &fg->pool[i];
        if (!e->active) continue;
        e->busy_until_pass = 0;
        if (fg->frame_id > e->last_used_frame + FG_POOL_IDLE_AGE) {
            if (HANDLE_VALID(e->phys.handle)) image_destroy(fg->gpu, e->phys.handle);
            *e = (FgPoolEntry){0};
        }
    }
}

FgImage fg_import_image(Fg *fg, Image img, VkImageLayout initial_layout,
                        VkImageLayout final_layout, bool is_depth) {
    MU_ASSERT(fg && HANDLE_VALID(img));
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
    MU_ASSERT(fg && desc);
    if (fg->image_count == fg->image_cap) {
        uint32_t nc = fg->image_cap * 2u;
        FgImageSlot *p = realloc(fg->images, nc * sizeof *p);
        if (!p) return FG_IMAGE_NIL;
        fg->images = p;
        fg->image_cap = nc;
    }
    uint32_t idx = fg->image_count++;
    bool is_depth = desc->format == FMT_D16_UNORM || desc->format == FMT_D24S8 || desc->format == FMT_D32F;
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
    MU_ASSERT(fg && HANDLE_VALID(buf));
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
           a->format == b->format && a->usage == b->usage && a->samples == b->samples &&
           a->frame_shift == b->frame_shift;
}

static FgPhysImage *fg_acquire_transient(Fg *fg, const ImageDesc *desc,
                                         uint32_t first_pass, uint32_t last_pass,
                                         FgStats *stats) {
    bool is_depth = desc->format == FMT_D16_UNORM || desc->format == FMT_D24S8 || desc->format == FMT_D32F;
    uint32_t mips = clamped_mips(desc->mips);
    uint32_t layers = desc->layers ? desc->layers : 1u;

    for (uint32_t i = 0; i < fg->pool_count; ++i) {
        FgPoolEntry *e = &fg->pool[i];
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
            FgPoolEntry *np = realloc(fg->pool, nc * sizeof *np);
            if (!np) { image_destroy(fg->gpu, img); return NULL; }
            fg->pool = np;
            fg->pool_cap = nc;
        }
        slot_idx = (int32_t)fg->pool_count++;
    }

    FgPoolEntry *e = &fg->pool[slot_idx];
    *e = (FgPoolEntry){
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

static bool pass_writes_mip(const FgPassDesc *d, uint32_t img_idx, uint32_t total_mips, uint32_t mip) {
    for (uint32_t c = 0; c < d->color_count; ++c) {
        if (d->colors[c].image.index == img_idx && d->colors[c].mip == mip) return true;
        if (d->colors[c].resolve.index == img_idx && d->colors[c].mip == mip) return true;
    }
    if (d->has_depth && !d->depth.read_only && d->depth.image.index == img_idx && d->depth.mip == mip)
        return true;
    for (uint32_t k = 0; k < d->image_count; ++k) {
        if (d->images[k].image.index != img_idx) continue;
        if (d->images[k].access != FG_WRITE_STORAGE && d->images[k].access != FG_RW_STORAGE) continue;
        uint32_t b, e;
        mip_span(total_mips, d->images[k].mip, d->images[k].mip_count, &b, &e);
        if (mip >= b && mip < e) return true;
    }
    return false;
}

static void emit_image_barrier_mips(const Fg *fg, VkImageMemoryBarrier2 *arr, uint32_t *count,
                                    FgImageSlot *slot, uint32_t mip_begin, uint32_t mip_end,
                                    uint32_t layer_base, uint32_t layer_count,
                                    VkImageLayout dst_layout, VkPipelineStageFlags2 dst_stage,
                                    VkAccessFlags2 dst_access, bool is_write,
                                    bool discard_old, uint32_t pass_idx) {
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
                .image               = gpu_raw_image(fg->gpu, slot->handle),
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
    MU_ASSERT(fg);
    FgStats stats = {0};
    if (!fg->pass_count) {
        if (out_stats) *out_stats = stats;
        return true;
    }

    /* 1. Seed liveness from side-effect passes and passes writing imported resources */
    for (uint32_t pi = 0; pi < fg->pass_count; ++pi) {
        const FgPassDesc *p = &fg->passes[pi].desc;
        if (p->has_side_effects) { fg->passes[pi].live = true; continue; }
        for (uint32_t i = 0; i < p->color_count; ++i) {
            uint32_t idx = p->colors[i].image.index;
            if (idx && fg->images[idx - 1u].imported) fg->passes[pi].live = true;
            if (p->colors[i].resolve.index && fg->images[p->colors[i].resolve.index - 1u].imported)
                fg->passes[pi].live = true;
        }
        if (p->has_depth && !p->depth.read_only && p->depth.image.index &&
            fg->images[p->depth.image.index - 1u].imported)
            fg->passes[pi].live = true;
        for (uint32_t i = 0; i < p->image_count; ++i) {
            uint32_t idx = p->images[i].image.index;
            if (idx && fg->images[idx - 1u].imported &&
                (p->images[i].access == FG_WRITE_STORAGE || p->images[i].access == FG_RW_STORAGE))
                fg->passes[pi].live = true;
        }
        for (uint32_t i = 0; i < p->buffer_count; ++i) {
            if (p->buffers[i].buffer.index &&
                (p->buffers[i].access == FG_WRITE_STORAGE || p->buffers[i].access == FG_RW_STORAGE))
                fg->passes[pi].live = true;
        }
    }

    /* Reverse liveness propagation per (image, mip) and buffer */
    for (int32_t pi = (int32_t)fg->pass_count - 1; pi >= 0; --pi) {
        if (!fg->passes[pi].live) continue;
        const FgPassDesc *p = &fg->passes[pi].desc;
        for (uint32_t i = 0; i < p->image_count; ++i) {
            uint32_t img_idx = p->images[i].image.index;
            if (!img_idx) continue;
            uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
            uint32_t b, e;
            mip_span(tm, p->images[i].mip, p->images[i].mip_count, &b, &e);
            for (uint32_t m = b; m < e; ++m) {
                for (int32_t w = pi - 1; w >= 0; --w) {
                    if (pass_writes_mip(&fg->passes[w].desc, img_idx, tm, m)) {
                        fg->passes[w].live = true;
                        break;
                    }
                }
            }
        }
        for (uint32_t c = 0; c < p->color_count; ++c) {
            if (p->colors[c].load != LOAD) continue;
            uint32_t img_idx = p->colors[c].image.index;
            uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
            for (int32_t w = pi - 1; w >= 0; --w) {
                if (pass_writes_mip(&fg->passes[w].desc, img_idx, tm, p->colors[c].mip)) {
                    fg->passes[w].live = true;
                    break;
                }
            }
        }
        if (p->has_depth && (p->depth.load == LOAD || p->depth.read_only)) {
            uint32_t img_idx = p->depth.image.index;
            uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
            for (int32_t w = pi - 1; w >= 0; --w) {
                if (pass_writes_mip(&fg->passes[w].desc, img_idx, tm, p->depth.mip)) {
                    fg->passes[w].live = true;
                    break;
                }
            }
        }
        for (uint32_t b = 0; b < p->buffer_count; ++b) {
            uint32_t buf_idx = p->buffers[b].buffer.index;
            if (!buf_idx) continue;
            for (int32_t w = pi - 1; w >= 0; --w) {
                const FgPassDesc *wp = &fg->passes[w].desc;
                bool writes = false;
                for (uint32_t u = 0; u < wp->buffer_count; ++u)
                    if (wp->buffers[u].buffer.index == buf_idx &&
                        (wp->buffers[u].access == FG_WRITE_STORAGE || wp->buffers[u].access == FG_RW_STORAGE))
                        writes = true;
                if (writes) { fg->passes[w].live = true; break; }
            }
        }
    }

    /* 2. Track [first_live_pass, last_live_pass] lifetimes and per-mip last readers/writers */
    for (uint32_t pi = 0; pi < fg->pass_count; ++pi) {
        if (!fg->passes[pi].live) { ++stats.passes_culled; continue; }
        ++stats.passes_submitted;
        const FgPassDesc *d = &fg->passes[pi].desc;
        for (uint32_t i = 0; i < d->color_count; ++i) {
            uint32_t idx = d->colors[i].image.index;
            if (idx && idx <= fg->image_count) {
                FgImageSlot *s = &fg->images[idx - 1u];
                s->in_use = true;
                if (pi < s->first_live_pass) s->first_live_pass = pi;
                if (pi > s->last_live_pass)  s->last_live_pass = pi;
                if (d->colors[i].mip < FG_MAX_MIPS) s->last_writer_mip[d->colors[i].mip] = pi;
            }
            uint32_t ridx = d->colors[i].resolve.index;
            if (ridx && ridx <= fg->image_count) {
                FgImageSlot *s = &fg->images[ridx - 1u];
                s->in_use = true;
                if (pi < s->first_live_pass) s->first_live_pass = pi;
                if (pi > s->last_live_pass)  s->last_live_pass = pi;
                if (d->colors[i].mip < FG_MAX_MIPS) s->last_writer_mip[d->colors[i].mip] = pi;
            }
        }
        if (d->has_depth && d->depth.image.index && d->depth.image.index <= fg->image_count) {
            FgImageSlot *s = &fg->images[d->depth.image.index - 1u];
            s->in_use = true;
            if (pi < s->first_live_pass) s->first_live_pass = pi;
            if (pi > s->last_live_pass)  s->last_live_pass = pi;
            if (d->depth.mip < FG_MAX_MIPS) {
                if (d->depth.read_only) s->last_reader_mip[d->depth.mip] = pi;
                else s->last_writer_mip[d->depth.mip] = pi;
            }
        }
        for (uint32_t i = 0; i < d->image_count; ++i) {
            uint32_t idx = d->images[i].image.index;
            if (!idx || idx > fg->image_count) continue;
            FgImageSlot *s = &fg->images[idx - 1u];
            s->in_use = true;
            if (pi < s->first_live_pass) s->first_live_pass = pi;
            if (pi > s->last_live_pass)  s->last_live_pass = pi;
            uint32_t tm = slot_mips(s);
            uint32_t b, e;
            mip_span(tm, d->images[i].mip, d->images[i].mip_count, &b, &e);
            bool writes = d->images[i].access == FG_WRITE_STORAGE || d->images[i].access == FG_RW_STORAGE;
            for (uint32_t m = b; m < e; ++m) {
                if (writes) s->last_writer_mip[m] = pi;
                else s->last_reader_mip[m] = pi;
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

    /* 3. Record live passes into a single GpuCmd with coalesced per-pass barriers */
    GpuCmd *cmd = gpu_cmd_begin(fg->gpu);
    if (!cmd) return false;

    for (uint32_t pi = 0; pi < fg->pass_count; ++pi) {
        if (!fg->passes[pi].live) continue;
        const FgPassDesc *p = &fg->passes[pi].desc;

        VkImageMemoryBarrier2  img_barriers[MAX_IMAGE_USES * FG_MAX_MIPS + 2u * MAX_COLOR_ATTACHMENTS + 1u];
        VkBufferMemoryBarrier2 buf_barriers[MAX_BUFFER_USES];
        uint32_t img_b = 0, buf_b = 0;

        VkImageLayout attach_layouts[MAX_COLOR_ATTACHMENTS] = {0};
        VkImageLayout resolve_layouts[MAX_COLOR_ATTACHMENTS] = {0};
        VkImageLayout depth_layout = VK_IMAGE_LAYOUT_UNDEFINED;

        for (uint32_t i = 0; i < p->color_count; ++i) {
            const FgAttach *a = &p->colors[i];
            FgImageSlot *is = &fg->images[a->image.index - 1u];
            uint32_t mip = a->mip < FG_MAX_MIPS ? a->mip : 0u;
            VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
            map_image_access(FG_ATTACH_COLOR, FG_STAGE_FRAGMENT, true, false, &nl, &ns, &na, &nw);
            attach_layouts[i] = nl;
            emit_image_barrier_mips(fg, img_barriers, &img_b, is, mip, mip + 1u,
                                    a->layer, 1u, nl, ns, na, true, a->load != LOAD, pi);

            if (a->resolve.index) {
                FgImageSlot *rs = &fg->images[a->resolve.index - 1u];
                resolve_layouts[i] = nl;
                emit_image_barrier_mips(fg, img_barriers, &img_b, rs, mip, mip + 1u,
                                        a->layer, 1u, nl, ns, na, true, true, pi);
            }
        }

        if (p->has_depth) {
            const FgAttach *a = &p->depth;
            FgImageSlot *ds = &fg->images[a->image.index - 1u];
            uint32_t mip = a->mip < FG_MAX_MIPS ? a->mip : 0u;
            bool ro = a->read_only;
            VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
            map_image_access(ro ? FG_ATTACH_DEPTH_READ : FG_ATTACH_DEPTH_WRITE,
                             FG_STAGE_FRAGMENT, true, true, &nl, &ns, &na, &nw);
            depth_layout = nl;
            emit_image_barrier_mips(fg, img_barriers, &img_b, ds, mip, mip + 1u,
                                    a->layer, 1u, nl, ns, na, nw, a->load != LOAD && !ro, pi);
        }

        for (uint32_t i = 0; i < p->image_count; ++i) {
            FgImageUse u = p->image_count ? p->images[i] : (FgImageUse){0};
            if (!u.image.index || u.image.index > fg->image_count) continue;
            FgImageSlot *is = &fg->images[u.image.index - 1u];
            VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
            map_image_access(u.access, u.stages, p->graphics, is->is_depth, &nl, &ns, &na, &nw);
            uint32_t tm = slot_mips(is);
            uint32_t b, e;
            mip_span(tm, u.mip, u.mip_count, &b, &e);
            emit_image_barrier_mips(fg, img_barriers, &img_b, is, b, e,
                                    u.layer, u.layer_count, nl, ns, na, nw, false, pi);
        }

        for (uint32_t i = 0; i < p->buffer_count; ++i) {
            FgBufferSlot *bs = &fg->buffers[p->buffers[i].buffer.index - 1u];
            VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
            map_buffer_access(p->buffers[i].access, p->buffers[i].stages, p->graphics, &ns, &na, &nw);
            if (bs->cur_write || nw) {
                buf_barriers[buf_b++] = (VkBufferMemoryBarrier2){
                    .sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                    .srcStageMask        = bs->cur_stage,
                    .srcAccessMask       = bs->cur_write ? bs->cur_access : 0,
                    .dstStageMask        = ns,
                    .dstAccessMask       = bs->cur_write ? na : 0,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .buffer              = gpu_raw_buffer(fg->gpu, bs->handle),
                    .offset              = 0,
                    .size                = VK_WHOLE_SIZE
                };
            }
            bs->cur_stage = ns; bs->cur_access = na; bs->cur_write = nw;
        }

        if (img_b || buf_b) {
            VkDependencyInfo dep = {
                .sType                    = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .bufferMemoryBarrierCount = buf_b,
                .pBufferMemoryBarriers    = buf_barriers,
                .imageMemoryBarrierCount  = img_b,
                .pImageMemoryBarriers     = img_barriers
            };
            gpu_cmd_barrier(cmd, &dep);
            ++stats.barrier_batches;
            stats.image_barriers += img_b;
            stats.buffer_barriers += buf_b;
        }

        if (p->graphics) {
            GpuRenderPassDesc rp = {
                .name        = p->name,
                .width       = p->width,
                .height      = p->height,
                .color_count = p->color_count,
                .has_depth   = p->has_depth
            };
            for (uint32_t i = 0; i < p->color_count; ++i) {
                const FgAttach *a = &p->colors[i];
                FgImageSlot *is = &fg->images[a->image.index - 1u];
                uint32_t mip = a->mip < FG_MAX_MIPS ? a->mip : 0u;
                bool needed_later = is->imported || (is->last_reader_mip[mip] > pi && is->last_reader_mip[mip] != UINT32_MAX);
                rp.colors[i] = (GpuRenderPassAttach){
                    .image          = (ImageSub){ .image = is->handle, .mip = mip, .mip_count = 1u, .layer = a->layer, .layer_count = 1u },
                    .load           = a->load,
                    .store          = (needed_later || a->resolve.index) ? STORE : STORE_DISCARD,
                    .layout         = attach_layouts[i],
                    .resolve_layout = resolve_layouts[i],
                    .resolve_mode   = a->resolve_mode,
                    .read_only      = a->read_only
                };
                memcpy(rp.colors[i].clear, a->clear, sizeof(rp.colors[i].clear));
                if (a->resolve.index) {
                    rp.colors[i].resolve = SUB(fg->images[a->resolve.index - 1u].handle);
                    rp.colors[i].store = STORE_DISCARD;
                }
            }
            if (p->has_depth) {
                const FgAttach *a = &p->depth;
                FgImageSlot *ds = &fg->images[a->image.index - 1u];
                uint32_t mip = a->mip < FG_MAX_MIPS ? a->mip : 0u;
                bool needed_later = ds->imported || (ds->last_reader_mip[mip] > pi && ds->last_reader_mip[mip] != UINT32_MAX);
                rp.depth = (GpuRenderPassAttach){
                    .image     = (ImageSub){ .image = ds->handle, .mip = mip, .mip_count = 1u, .layer = a->layer, .layer_count = 1u },
                    .load      = a->load,
                    .store     = a->read_only ? STORE : (needed_later ? STORE : STORE_DISCARD),
                    .layout    = depth_layout,
                    .read_only = a->read_only
                };
                memcpy(rp.depth.clear, a->clear, sizeof(rp.depth.clear));
            }
            Pass *gp = gpu_cmd_begin_graphics(cmd, &rp);
            if (!gp) return false;
            if (p->record) p->record(gp, p->user);
            gpu_cmd_end_graphics(cmd, gp);
        } else {
            Pass *cp = gpu_cmd_begin_compute(cmd, p->compute_pipe);
            if (!cp) return false;
            if (p->record) p->record(cp, p->user);
            gpu_cmd_end_compute(cmd, cp);
        }
    }

    /* 4. Final layout transitions for imported images */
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
