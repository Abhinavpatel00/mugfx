#include "fg_mobile.h"
#include <stdlib.h>
#include <string.h>

#define FG_MAX_IMAGES 128u
#define FG_MAX_BUFFERS 128u
#define FG_MAX_PASSES 128u
#define FG_TRANSIENT_POOL_CAP 64u

typedef struct FgImageSlot {
    bool imported;
    bool is_depth;
    bool in_use;
    Image handle;
    ImageDesc desc;
    VkImageLayout cur_layout;
    VkImageLayout final_layout;
    VkPipelineStageFlags2 cur_stage;
    VkAccessFlags2 cur_access;
    bool cur_write;
    uint32_t last_writer_pass;
    uint32_t last_reader_pass;
} FgImageSlot;

typedef struct FgBufferSlot {
    Buffer handle;
    VkPipelineStageFlags2 cur_stage;
    VkAccessFlags2 cur_access;
    bool cur_write;
    uint32_t last_writer_pass;
    uint32_t last_reader_pass;
} FgBufferSlot;

typedef struct FgTransientCacheEntry {
    bool active;
    bool used_this_frame;
    ImageDesc desc;
    Image image;
} FgTransientCacheEntry;

typedef struct FgPassNode {
    FgPassDesc desc;
    bool live;
} FgPassNode;

struct Fg {
    Gpu *gpu;
    FgImageSlot images[FG_MAX_IMAGES];
    uint32_t image_count;
    FgBufferSlot buffers[FG_MAX_BUFFERS];
    uint32_t buffer_count;
    FgPassNode passes[FG_MAX_PASSES];
    uint32_t pass_count;
    FgTransientCacheEntry transient_cache[FG_TRANSIENT_POOL_CAP];
};

static VkPipelineStageFlags2 fg_stage_mask(StageFlags stages, bool graphics) {
    VkPipelineStageFlags2 out = 0;
    if (stages & STAGE_VERTEX) out |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (stages & STAGE_FRAGMENT) out |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (stages & STAGE_COMPUTE) out |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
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
    }
}

Fg *fg_create(Gpu *g) {
    if (!g) return NULL;
    Fg *fg = calloc(1, sizeof *fg);
    if (!fg) return NULL;
    fg->gpu = g;
    return fg;
}

void fg_destroy(Fg *fg) {
    if (!fg) return;
    for (uint32_t i = 0; i < FG_TRANSIENT_POOL_CAP; ++i) {
        if (fg->transient_cache[i].active && HANDLE_VALID(fg->transient_cache[i].image)) {
            image_destroy(fg->gpu, fg->transient_cache[i].image);
        }
    }
    free(fg);
}

void fg_begin(Fg *fg) {
    if (!fg) return;
    fg->image_count = 0;
    fg->buffer_count = 0;
    fg->pass_count = 0;
    for (uint32_t i = 0; i < FG_TRANSIENT_POOL_CAP; ++i) {
        fg->transient_cache[i].used_this_frame = false;
    }
}

FgImage fg_import_image(Fg *fg, Image img, VkImageLayout initial_layout,
                        VkImageLayout final_layout, bool is_depth) {
    if (!fg || !HANDLE_VALID(img) || fg->image_count >= FG_MAX_IMAGES) return FG_IMAGE_NIL;
    uint32_t idx = fg->image_count++;
    fg->images[idx] = (FgImageSlot){
        .imported = true,
        .is_depth = is_depth,
        .handle = img,
        .cur_layout = initial_layout,
        .final_layout = final_layout,
        .cur_stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        .cur_access = 0,
        .last_writer_pass = UINT32_MAX,
        .last_reader_pass = UINT32_MAX
    };
    return (FgImage){ idx + 1u };
}

FgImage fg_transient_image(Fg *fg, const ImageDesc *desc) {
    if (!fg || !desc || fg->image_count >= FG_MAX_IMAGES) return FG_IMAGE_NIL;
    uint32_t idx = fg->image_count++;
    bool is_depth = desc->format == FMT_D32F || desc->format == FMT_D16_UNORM || desc->format == FMT_D24S8;
    fg->images[idx] = (FgImageSlot){
        .imported = false,
        .is_depth = is_depth,
        .desc = *desc,
        .cur_layout = VK_IMAGE_LAYOUT_UNDEFINED,
        .final_layout = VK_IMAGE_LAYOUT_UNDEFINED,
        .cur_stage = VK_PIPELINE_STAGE_2_NONE,
        .cur_access = 0,
        .last_writer_pass = UINT32_MAX,
        .last_reader_pass = UINT32_MAX
    };
    fg->images[idx].desc.name = NULL;
    return (FgImage){ idx + 1u };
}

FgBuffer fg_import_buffer(Fg *fg, Buffer buf, VkPipelineStageFlags2 initial_stage,
                          VkAccessFlags2 initial_access) {
    if (!fg || !HANDLE_VALID(buf) || fg->buffer_count >= FG_MAX_BUFFERS) return FG_BUFFER_NIL;
    uint32_t idx = fg->buffer_count++;
    fg->buffers[idx] = (FgBufferSlot){
        .handle = buf,
        .cur_stage = initial_stage ? initial_stage : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        .cur_access = initial_access,
        .last_writer_pass = UINT32_MAX,
        .last_reader_pass = UINT32_MAX
    };
    return (FgBuffer){ idx + 1u };
}

bool fg_add_pass(Fg *fg, const FgPassDesc *desc) {
    if (!fg || !desc || fg->pass_count >= FG_MAX_PASSES) return false;
    fg->passes[fg->pass_count++] = (FgPassNode){ .desc = *desc, .live = false };
    return true;
}

static Image fg_acquire_transient(Fg *fg, const ImageDesc *desc) {
    for (uint32_t i = 0; i < FG_TRANSIENT_POOL_CAP; ++i) {
        FgTransientCacheEntry *e = &fg->transient_cache[i];
        if (!e->active || e->used_this_frame) continue;
        if (e->desc.width == desc->width && e->desc.height == desc->height &&
            e->desc.format == desc->format && e->desc.usage == desc->usage &&
            e->desc.samples == desc->samples && e->desc.transient == desc->transient) {
            e->used_this_frame = true;
            return e->image;
        }
    }
    Image img = image_create(fg->gpu, desc);
    if (!HANDLE_VALID(img)) return IMAGE_NIL;
    for (uint32_t i = 0; i < FG_TRANSIENT_POOL_CAP; ++i) {
        if (!fg->transient_cache[i].active) {
            fg->transient_cache[i] = (FgTransientCacheEntry){
                .active = true, .used_this_frame = true, .desc = *desc, .image = img
            };
            fg->transient_cache[i].desc.name = NULL;
            return img;
        }
    }
    return img;
}

bool fg_compile_and_execute(Fg *fg, FgStats *out_stats) {
    if (!fg) return false;
    FgStats stats = {0};
    if (!fg->pass_count) {
        if (out_stats) *out_stats = stats;
        return true;
    }

    // 1. Mark passes live if they write to an imported resource or have side effects,
    //    then propagate backwards through producer -> consumer edges.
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
            if (u.access != FG_READ_SAMPLED && u.access != FG_READ_STORAGE &&
                u.image.index && u.image.index <= fg->image_count && fg->images[u.image.index - 1u].imported) {
                fg->passes[p].live = true;
            }
        }
        for (uint32_t i = 0; i < d->buffer_count; ++i) {
            FgBufferUse u = d->buffers[i];
            if (u.access == FG_WRITE_STORAGE || u.access == FG_RW_STORAGE) fg->passes[p].live = true;
        }
    }

    for (uint32_t pass_iter = fg->pass_count; pass_iter > 0; --pass_iter) {
        uint32_t p = pass_iter - 1u;
        if (!fg->passes[p].live) continue;
        const FgPassDesc *d = &fg->passes[p].desc;
        // Any earlier pass writing an image or buffer that this live pass reads becomes live.
        for (uint32_t i = 0; i < d->image_count; ++i) {
            uint32_t img_idx = d->images[i].image.index;
            if (!img_idx) continue;
            for (uint32_t prev = p; prev > 0; --prev) {
                const FgPassDesc *pd = &fg->passes[prev - 1u].desc;
                bool wrote = false;
                for (uint32_t c = 0; c < pd->color_count; ++c)
                    if (pd->colors[c].image.index == img_idx || pd->colors[c].resolve.index == img_idx) wrote = true;
                if (pd->has_depth && pd->depth.image.index == img_idx && !pd->depth.read_only) wrote = true;
                for (uint32_t k = 0; k < pd->image_count; ++k)
                    if (pd->images[k].image.index == img_idx &&
                        (pd->images[k].access == FG_WRITE_STORAGE || pd->images[k].access == FG_RW_STORAGE)) wrote = true;
                if (wrote) { fg->passes[prev - 1u].live = true; break; }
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

    // Track last live reader/writer pass for storeOp = DONT_CARE inference and transient allocation.
    for (uint32_t p = 0; p < fg->pass_count; ++p) {
        if (!fg->passes[p].live) { ++stats.passes_culled; continue; }
        ++stats.passes_submitted;
        const FgPassDesc *d = &fg->passes[p].desc;
        for (uint32_t i = 0; i < d->color_count; ++i) {
            uint32_t idx = d->colors[i].image.index;
            if (idx && idx <= fg->image_count) { fg->images[idx - 1u].in_use = true; fg->images[idx - 1u].last_writer_pass = p; }
            uint32_t ridx = d->colors[i].resolve.index;
            if (ridx && ridx <= fg->image_count) { fg->images[ridx - 1u].in_use = true; fg->images[ridx - 1u].last_writer_pass = p; }
        }
        if (d->has_depth && d->depth.image.index && d->depth.image.index <= fg->image_count) {
            fg->images[d->depth.image.index - 1u].in_use = true;
            fg->images[d->depth.image.index - 1u].last_reader_pass = p;
        }
        for (uint32_t i = 0; i < d->image_count; ++i) {
            uint32_t idx = d->images[i].image.index;
            if (idx && idx <= fg->image_count) { fg->images[idx - 1u].in_use = true; fg->images[idx - 1u].last_reader_pass = p; }
        }
    }

    for (uint32_t i = 0; i < fg->image_count; ++i) {
        if (!fg->images[i].imported && fg->images[i].in_use) {
            fg->images[i].handle = fg_acquire_transient(fg, &fg->images[i].desc);
            if (!HANDLE_VALID(fg->images[i].handle)) return false;
        }
    }

    // 2. Compile into a single GpuCmd with one coalesced VkDependencyInfo per pass.
    GpuCmd *cmd = gpu_cmd_begin(fg->gpu);
    if (!cmd) return false;

    for (uint32_t p = 0; p < fg->pass_count; ++p) {
        if (!fg->passes[p].live) continue;
        const FgPassDesc *d = &fg->passes[p].desc;
        VkImageMemoryBarrier2 img_barriers[MAX_IMAGE_USES + 2u * MAX_COLOR_ATTACHMENTS + 1u];
        VkBufferMemoryBarrier2 buf_barriers[MAX_BUFFER_USES];
        uint32_t img_count = 0, buf_count = 0;

        // Collect barriers for buffer uses.
        for (uint32_t i = 0; i < d->buffer_count; ++i) {
            FgBufferUse u = d->buffers[i];
            if (!u.buffer.index || u.buffer.index > fg->buffer_count) continue;
            FgBufferSlot *bs = &fg->buffers[u.buffer.index - 1u];
            VkPipelineStageFlags2 dst_stage = 0; VkAccessFlags2 dst_access = 0; VkImageLayout unused = VK_IMAGE_LAYOUT_UNDEFINED; bool is_write = false;
            fg_access_info(u.access, u.stages, d->graphics, false, &dst_stage, &dst_access, &unused, &is_write);
            if (bs->cur_write || is_write) {
                buf_barriers[buf_count++] = (VkBufferMemoryBarrier2){
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                    .srcStageMask = bs->cur_stage,
                    .srcAccessMask = bs->cur_write ? bs->cur_access : 0, // execution-only for WAR
                    .dstStageMask = dst_stage,
                    .dstAccessMask = bs->cur_write ? dst_access : 0,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .buffer = gpu_raw_buffer(fg->gpu, bs->handle),
                    .offset = 0,
                    .size = VK_WHOLE_SIZE
                };
            }
            bs->cur_stage = dst_stage;
            bs->cur_access = dst_access;
            bs->cur_write = is_write;
        }

        // Collect barriers for sampled/storage image uses.
        for (uint32_t i = 0; i < d->image_count; ++i) {
            FgImageUse u = d->images[i];
            if (!u.image.index || u.image.index > fg->image_count) continue;
            FgImageSlot *is = &fg->images[u.image.index - 1u];
            VkPipelineStageFlags2 dst_stage = 0; VkAccessFlags2 dst_access = 0; VkImageLayout dst_layout = VK_IMAGE_LAYOUT_UNDEFINED; bool is_write = false;
            fg_access_info(u.access, u.stages, d->graphics, is->is_depth, &dst_stage, &dst_access, &dst_layout, &is_write);
            if (is->cur_layout != dst_layout || is->cur_write || is_write) {
                VkImageAspectFlags aspect = is->is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
                img_barriers[img_count++] = (VkImageMemoryBarrier2){
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                    .srcStageMask = is->cur_stage,
                    .srcAccessMask = is->cur_write ? is->cur_access : 0,
                    .dstStageMask = dst_stage,
                    .dstAccessMask = (is->cur_write || is->cur_layout != dst_layout) ? dst_access : 0,
                    .oldLayout = is->cur_layout,
                    .newLayout = dst_layout,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = gpu_raw_image(fg->gpu, is->handle),
                    .subresourceRange = { aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS }
                };
            }
            is->cur_layout = dst_layout;
            is->cur_stage = dst_stage;
            is->cur_access = dst_access;
            is->cur_write = is_write;
        }

        GpuRenderPassDesc rp = { .width = d->width, .height = d->height, .color_count = d->color_count, .has_depth = d->has_depth };
        if (d->graphics) {
            for (uint32_t i = 0; i < d->color_count; ++i) {
                const FgAttach *a = &d->colors[i];
                FgImageSlot *is = &fg->images[a->image.index - 1u];
                VkImageLayout old_l = (a->load == VM_LOAD) ? is->cur_layout : VK_IMAGE_LAYOUT_UNDEFINED;
                VkImageLayout attach_l = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                if (old_l != attach_l || is->cur_write) {
                    img_barriers[img_count++] = (VkImageMemoryBarrier2){
                        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask = is->cur_stage,
                        .srcAccessMask = is->cur_write ? is->cur_access : 0,
                        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                        .oldLayout = old_l,
                        .newLayout = attach_l,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image = gpu_raw_image(fg->gpu, is->handle),
                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
                    };
                }
                bool needed_later = is->imported || (is->last_reader_pass > p && is->last_reader_pass != UINT32_MAX);
                VkImageLayout final_l = (is->imported && is->last_writer_pass == p &&
                                         (is->last_reader_pass <= p || is->last_reader_pass == UINT32_MAX) &&
                                         is->final_layout != VK_IMAGE_LAYOUT_UNDEFINED) ? is->final_layout : attach_l;
                ImageSub resolve_sub = {0};
                if (a->resolve.index) resolve_sub = SUB(fg->images[a->resolve.index - 1u].handle);
                rp.colors[i] = (GpuRenderPassAttach){
                    .image = SUB(is->handle),
                    .resolve = resolve_sub,
                    .resolve_mode = a->resolve_mode,
                    .load = a->load,
                    .store = needed_later ? VM_STORE : VM_STORE_DISCARD,
                    .initial_layout = attach_l,
                    .final_layout = final_l
                };
                memcpy(rp.colors[i].clear, a->clear, sizeof a->clear);
                is->cur_layout = final_l;
                is->cur_stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
                is->cur_access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
                is->cur_write = true;
            }
            if (d->has_depth) {
                const FgAttach *a = &d->depth;
                FgImageSlot *is = &fg->images[a->image.index - 1u];
                VkImageLayout old_l = (a->load == VM_LOAD) ? is->cur_layout : VK_IMAGE_LAYOUT_UNDEFINED;
                VkImageLayout attach_l = a->read_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                if (old_l != attach_l || is->cur_write || !a->read_only) {
                    img_barriers[img_count++] = (VkImageMemoryBarrier2){
                        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                        .srcStageMask = is->cur_stage,
                        .srcAccessMask = is->cur_write ? is->cur_access : 0,
                        .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                        .dstAccessMask = a->read_only ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT :
                            (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT),
                        .oldLayout = old_l,
                        .newLayout = attach_l,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image = gpu_raw_image(fg->gpu, is->handle),
                        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 }
                    };
                }
                bool needed_later = (is->imported && !a->read_only) || (is->last_reader_pass > p && is->last_reader_pass != UINT32_MAX);
                rp.depth = (GpuRenderPassAttach){
                    .image = SUB(is->handle),
                    .load = a->load,
                    .store = needed_later ? VM_STORE : VM_STORE_DISCARD,
                    .initial_layout = attach_l,
                    .final_layout = attach_l,
                    .read_only = a->read_only
                };
                rp.depth.clear[0] = a->clear[0];
                is->cur_layout = attach_l;
                is->cur_stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
                is->cur_access = a->read_only ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                is->cur_write = !a->read_only;
            }
        }

        if (img_count || buf_count) {
            VkDependencyInfo dep = {
                .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                .bufferMemoryBarrierCount = buf_count, .pBufferMemoryBarriers = buf_barriers,
                .imageMemoryBarrierCount = img_count, .pImageMemoryBarriers = img_barriers
            };
            gpu_cmd_barrier(cmd, &dep);
            ++stats.barrier_batches;
            stats.image_barriers += img_count;
            stats.buffer_barriers += buf_count;
        }

        if (d->graphics) {
            Pass *pass = gpu_cmd_begin_graphics(cmd, &rp);
            if (!pass) { gpu_cmd_end_and_submit(fg->gpu, cmd); return false; }
            if (d->record) d->record(pass, d->user);
            gpu_cmd_end_graphics(cmd, pass);
        } else {
            Pass *pass = gpu_cmd_begin_compute(cmd, d->compute_pipe);
            if (!pass) { gpu_cmd_end_and_submit(fg->gpu, cmd); return false; }
            if (d->record) d->record(pass, d->user);
            gpu_cmd_end_compute(cmd, pass);
        }
    }

    // Final layout transitions for any imported images that didn't already end in final_layout.
    VkImageMemoryBarrier2 final_barriers[FG_MAX_IMAGES];
    uint32_t final_count = 0;
    for (uint32_t i = 0; i < fg->image_count; ++i) {
        FgImageSlot *is = &fg->images[i];
        if (!is->imported || is->final_layout == VK_IMAGE_LAYOUT_UNDEFINED || is->cur_layout == is->final_layout) continue;
        VkImageAspectFlags aspect = is->is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        final_barriers[final_count++] = (VkImageMemoryBarrier2){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = is->cur_stage,
            .srcAccessMask = is->cur_write ? is->cur_access : 0,
            .dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
            .dstAccessMask = 0,
            .oldLayout = is->cur_layout,
            .newLayout = is->final_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = gpu_raw_image(fg->gpu, is->handle),
            .subresourceRange = { aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS }
        };
    }
    if (final_count) {
        VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .imageMemoryBarrierCount = final_count, .pImageMemoryBarriers = final_barriers };
        gpu_cmd_barrier(cmd, &dep);
        ++stats.barrier_batches;
        stats.image_barriers += final_count;
    }

    if (out_stats) *out_stats = stats;
    bool ok = gpu_cmd_end_and_submit(fg->gpu, cmd);
    if (ok) {
        for (uint32_t i = 0; i < fg->image_count; ++i) {
            FgImageSlot *is = &fg->images[i];
            if (!is->imported) continue;
            VkImageLayout layout = is->final_layout != VK_IMAGE_LAYOUT_UNDEFINED ? is->final_layout : is->cur_layout;
            if (layout != VK_IMAGE_LAYOUT_UNDEFINED) {
                VkPipelineStageFlags2 st = (layout == is->final_layout && layout != is->cur_layout)
                    ? VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT : is->cur_stage;
                VkAccessFlags2 ac = (layout == is->final_layout && layout != is->cur_layout)
                    ? 0 : (is->cur_write ? is->cur_access : 0);
                gpu_mark_image_layout(fg->gpu, is->handle, layout, st, ac);
            }
        }
    }
    return ok;
}
