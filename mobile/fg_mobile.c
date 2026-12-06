#include "fg_mobile.h"
#include "../mu_lib/mu/mu_macros.h"

#include <stdlib.h>
#include <string.h>

#define FG_MAX_MIPS   16u
#define FG_MAX_BLAMES 256u
#define FG_MAX_HEAPS  8u
/* Array layers tracked one by one. An image with more layers keeps one shared
   state, and every barrier on it covers all of its layers. */
#define FG_MAX_LAYERS 8u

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
    uint32_t   heap_idx;
    uint64_t   heap_offset;
    uint64_t   heap_size;
    FgSubState subs[FG_MAX_MIPS][FG_MAX_LAYERS];
} FgPhysImage;

typedef struct FgImageSlot {
    bool          imported;
    bool          is_depth;
    bool          in_use;
    ImageDesc     desc;
    ImageDesc     resolved_desc;
    Image         handle;
    VkImageLayout initial_layout;
    VkImageLayout final_layout;
    uint32_t      first_live_order;
    uint32_t      last_live_order;
    uint32_t      first_wave, last_wave; /* lifetime in waves: what aliasing packs */
    uint32_t      last_reader_mip[FG_MAX_MIPS];
    uint32_t      last_writer_mip[FG_MAX_MIPS];
    uint32_t      transient_ordinal;
    FgPhysImage   phys;
} FgImageSlot;

typedef struct FgBufferSlot {
    Buffer                handle;
    VkPipelineStageFlags2 cur_stage;
    VkAccessFlags2        cur_access;
    bool                  cur_write;
} FgBufferSlot;

typedef struct FgPassNode {
    FgPassDesc desc;
    uint32_t   cmd_offset;
    uint32_t   cmd_count;
    bool       live;
    bool       fused;  /* set by fg_compile: a later subpass of the render pass begun before it */
    uint32_t   wave;   /* set by fg_compile */
} FgPassNode;

typedef struct FgBlame {
    uint32_t              exec_idx;
    char                  pass[48];
    char                  resource[48];
    VkImageLayout         old_layout, new_layout;
    VkPipelineStageFlags2 src_stage, dst_stage;
    const char           *hazard;
    bool                  by_region;
} FgBlame;

typedef struct FgCompiledImgBar {
    uint32_t      fg_image_idx;
    GpuImgBarrier bar;
} FgCompiledImgBar;

typedef struct FgCompiledBufBar {
    uint32_t      fg_buffer_idx;
    GpuBufBarrier bar;
} FgCompiledBufBar;

typedef struct FgCompiledAttach {
    uint32_t fg_image_idx;
    uint32_t fg_resolve_idx;
    GpuRenderPassAttach attach;
} FgCompiledAttach;

typedef struct FgCompiledSubgroup {
    uint32_t          sub_count;
    uint32_t          pass_indices[MAX_SUBPASSES]; /* indices into exec_order / orig passes */
    PassKind          kind;
    const char       *name;
    Pipe              compute_pipe;
    uint32_t          width, height;
    uint32_t          view_mask;
    uint32_t          wave;
    /* This render pass's barriers (all subpasses): ranges in Fg.ibars / Fg.bbars,
       unlimited in number. */
    uint32_t          img_bar_first, img_bar_count;
    uint32_t          buf_bar_first, buf_bar_count;
    /* First render pass of a wave: the whole wave's barriers start at this
       group's ranges and are issued as one batch before it. */
    bool              wave_begin;
    uint32_t          wave_img_count, wave_buf_count;
    FgCompiledAttach  colors[MAX_COLOR_ATTACHMENTS];
    uint32_t          color_count;
    FgCompiledAttach  depth;
    bool              has_depth;
    SubpassDesc       subpasses[MAX_SUBPASSES];
} FgCompiledSubgroup;

typedef struct FgAliasBlock {
    uint64_t offset;
    uint64_t size;
    uint32_t first_order;
    uint32_t last_order;
    uint32_t slot_idx;
    Image    img;
} FgAliasBlock;

typedef struct FgHeapRec {
    GpuAliasHeap *heap;
    uint64_t      size;
    uint32_t      type_bits;
    bool          prefer_lazy;
    FgAliasBlock *blocks;
    uint32_t      block_count, block_cap;
} FgHeapRec;

typedef struct FgCachedTransient {
    ImageDesc desc;
    Image     handle;
} FgCachedTransient;

struct Fg {
    Gpu               *gpu;
    FgDesc             desc;
    uint64_t           frame_id;
    FgImageSlot       *images;
    uint32_t           image_count, image_cap;
    uint32_t           transient_count;
    FgBufferSlot      *buffers;
    uint32_t           buffer_count, buffer_cap;
    FgPassNode        *passes;
    uint32_t           pass_count, pass_cap;
    GpuPassCmd        *cmds;
    uint32_t           cmd_count, cmd_cap;
    uint8_t           *push_bytes;
    uint32_t           push_used, push_cap;
    uint32_t           recording_pass;

    uint64_t           cached_plan_hash;
    uint32_t           cached_exec_count;
    uint32_t           cached_group_count;
    bool               has_cached_plan;
    bool               compiled;
    uint32_t          *exec_order;
    uint32_t           exec_count;
    FgCompiledSubgroup *cgroups;
    uint32_t           cgroup_count, cgroup_cap;
    FgCompiledImgBar  *final_bars;
    uint32_t           final_bar_count, final_bar_cap;
    FgCompiledImgBar  *ibars;
    uint32_t           ibar_count, ibar_cap;
    FgCompiledBufBar  *bbars;
    uint32_t           bbar_count, bbar_cap;
    uint32_t           wave_count;
    /* Sized at compile time so fg_execute never allocates. */
    GpuImgBarrier     *scratch_img;
    GpuBufBarrier     *scratch_buf;
    uint32_t           scratch_img_cap, scratch_buf_cap;

    FgHeapRec          heaps[FG_MAX_HEAPS];
    uint32_t           heap_count;
    FgCachedTransient *cached_transients;
    uint32_t           cached_transient_count, cached_transient_cap;

    FgBlame            blames[FG_MAX_BLAMES];
    uint32_t           blame_count;
    FgSubState         cached_imported_end[64];
    FgStats            last_stats;
};

static uint64_t fnv1a_step(uint64_t h, const void *data, size_t n) {
    const uint8_t *b = (const uint8_t *)data;
    for (size_t i = 0; i < n; ++i)
        h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static uint32_t clamped_mips(uint32_t m) {
    uint32_t v = m ? m : 1u;
    return v < FG_MAX_MIPS ? v : FG_MAX_MIPS;
}

static uint32_t slot_mips(const FgImageSlot *s) {
    return clamped_mips(s->phys.mips ? s->phys.mips : s->resolved_desc.mips);
}

/* Tracked layers: one entry per layer, or one shared entry past FG_MAX_LAYERS. */
static bool slot_layers_shared(const FgImageSlot *s) {
    return s->phys.layers > FG_MAX_LAYERS;
}

static uint32_t slot_layers(const FgImageSlot *s) {
    return slot_layers_shared(s) ? 1u : MU_MAX(s->phys.layers, 1u);
}

/* Tracked layer span [begin, end) of a use at `layer`, `count` layers (0 = the rest). */
static void layer_span(const FgImageSlot *s, uint32_t layer, uint32_t count, uint32_t *out_begin, uint32_t *out_end) {
    if (slot_layers_shared(s)) { *out_begin = 0; *out_end = 1; return; }
    uint32_t n = slot_layers(s);
    MU_ASSERT(layer < n);
    *out_begin = layer;
    *out_end   = count ? MU_MIN(layer + count, n) : n;
}

static void note_wave(FgImageSlot *s, uint32_t w) {
    if (w < s->first_wave) s->first_wave = w;
    if (s->last_wave == UINT32_MAX || w > s->last_wave) s->last_wave = w;
}

static void mip_span(uint32_t total_mips, uint32_t base, uint32_t count, uint32_t *out_begin, uint32_t *out_end) {
    uint32_t b = base < total_mips ? base : (total_mips - 1u);
    uint32_t c = count ? count : (total_mips - b);
    uint32_t e = b + c;
    *out_begin = b;
    *out_end   = e <= total_mips ? e : total_mips;
}

static ImageDesc resolve_image_desc(const Gpu *g, const ImageDesc *in) {
    GpuInfo gi = gpu_info(g);
    ImageDesc d = *in;
    d.name = NULL;
    if (!d.width) {
        d.width  = MU_MAX(gi.width >> d.frame_shift, 1u);
        d.height = MU_MAX(gi.height >> d.frame_shift, 1u);
        d.frame_shift = 0;
    }
    if (!d.depth)   d.depth   = 1u;
    if (!d.layers)  d.layers  = 1u;
    if (!d.samples) d.samples = SC_1;
    if (!d.mips)    d.mips    = 1u;
    return d;
}

static bool resolved_desc_eq(const ImageDesc *a, const ImageDesc *b) {
    return a->width == b->width && a->height == b->height &&
           a->depth == b->depth && a->layers == b->layers && a->mips == b->mips &&
           a->format == b->format && a->usage == b->usage && a->samples == b->samples &&
           a->transient == b->transient;
}

static VkPipelineStageFlags2 map_stages(StageFlags s, PassKind kind) {
    if (s) return stage_to_vk2(s);
    return (kind == PASS_GRAPHICS)
         ? (VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT)
         : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
}

static void map_image_access(FgAccess a, StageFlags stages, PassKind kind, bool is_depth,
                             VkImageLayout *out_layout, VkPipelineStageFlags2 *out_stage,
                             VkAccessFlags2 *out_access, bool *out_write) {
    VkPipelineStageFlags2 s = map_stages(stages, kind);
    *out_write = false;
    switch (a) {
    case FG_READ_SAMPLED:
        *out_layout = is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                               : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        *out_stage  = s;
        *out_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        break;
    case FG_READ_STORAGE:
        *out_layout = VK_IMAGE_LAYOUT_GENERAL;
        *out_stage  = s;
        *out_access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        break;
    case FG_WRITE_STORAGE:
        *out_layout = VK_IMAGE_LAYOUT_GENERAL;
        *out_stage  = s;
        *out_access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *out_write  = true;
        break;
    case FG_RW_STORAGE:
        *out_layout = VK_IMAGE_LAYOUT_GENERAL;
        *out_stage  = s;
        *out_access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        *out_write  = true;
        break;
    case FG_READ_XFER:
        *out_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        *out_stage  = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        *out_access = VK_ACCESS_2_TRANSFER_READ_BIT;
        break;
    case FG_WRITE_XFER:
        *out_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        *out_stage  = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        *out_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        *out_write  = true;
        break;
    case FG_READ_TILE_INPUT:
        *out_layout = is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                               : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        *out_stage  = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        *out_access = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
        break;
    case FG_ATTACH_COLOR:
        *out_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        *out_stage  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        *out_access = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        *out_write  = true;
        break;
    case FG_ATTACH_DEPTH_WRITE:
        *out_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        *out_stage  = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        *out_access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        *out_write  = true;
        break;
    case FG_ATTACH_DEPTH_READ:
        *out_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        *out_stage  = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        *out_access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        break;
    default:
        *out_layout = VK_IMAGE_LAYOUT_GENERAL;
        *out_stage  = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        *out_access = VK_ACCESS_2_MEMORY_READ_BIT;
        break;
    }
}

static void map_buffer_access(FgAccess a, StageFlags stages, PassKind kind,
                              VkPipelineStageFlags2 *out_stage, VkAccessFlags2 *out_access, bool *out_write) {
    VkPipelineStageFlags2 s = map_stages(stages, kind);
    *out_write = false;
    switch (a) {
    case FG_READ_UNIFORM:  *out_stage = s; *out_access = VK_ACCESS_2_UNIFORM_READ_BIT; break;
    case FG_READ_VERTEX:   *out_stage = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT; *out_access = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT; break;
    case FG_READ_INDEX:    *out_stage = VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT; *out_access = VK_ACCESS_2_INDEX_READ_BIT; break;
    case FG_READ_INDIRECT: *out_stage = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT; *out_access = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT; break;
    case FG_READ_XFER:     *out_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; *out_access = VK_ACCESS_2_TRANSFER_READ_BIT; break;
    case FG_WRITE_XFER:    *out_stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT; *out_access = VK_ACCESS_2_TRANSFER_WRITE_BIT; *out_write = true; break;
    case FG_WRITE_STORAGE: *out_stage = s; *out_access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT; *out_write = true; break;
    case FG_RW_STORAGE:    *out_stage = s; *out_access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT; *out_write = true; break;
    default:               *out_stage = s; *out_access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT; break;
    }
}

static FgPassDesc normalize_desc(const Fg *fg, const FgPassDesc *src) {
    FgPassDesc d = *src;
    if (!d.color_count)
        while (d.color_count < MAX_COLOR_ATTACHMENTS && d.colors[d.color_count].image.index) ++d.color_count;
    if (!d.image_count)
        while (d.image_count < MAX_IMAGE_USES && d.images[d.image_count].image.index) ++d.image_count;
    if (!d.buffer_count)
        while (d.buffer_count < MAX_BUFFER_USES && d.buffers[d.buffer_count].buffer.index) ++d.buffer_count;
    if (d.depth.image.index)
        d.has_depth = true;
    if (HANDLE_VALID(d.pipe) && !d.color_count && !d.has_depth && !gpu_pipe_is_graphics(fg->gpu, d.pipe))
        d.kind = PASS_COMPUTE;
    if (d.kind == PASS_GRAPHICS && (!d.width || !d.height)) {
        uint32_t img_idx = d.color_count ? d.colors[0].image.index : (d.has_depth ? d.depth.image.index : 0u);
        uint32_t mip     = d.color_count ? d.colors[0].mip : d.depth.mip;
        if (img_idx && img_idx <= fg->image_count) {
            const FgImageSlot *s = &fg->images[img_idx - 1u];
            uint32_t w = s->imported ? gpu_image_width(fg->gpu, s->handle) : s->resolved_desc.width;
            uint32_t h = s->imported ? gpu_image_height(fg->gpu, s->handle) : s->resolved_desc.height;
            if (!d.width  && w) d.width  = MU_MAX(w >> mip, 1u);
            if (!d.height && h) d.height = MU_MAX(h >> mip, 1u);
        }
    }
    return d;
}

static void release_plan_resources(Fg *fg) {
    for (uint32_t i = 0; i < fg->heap_count; ++i) {
        for (uint32_t b = 0; b < fg->heaps[i].block_count; ++b) {
            Image h = fg->heaps[i].blocks[b].img;
            if (HANDLE_VALID(h)) {
                /* keep reserved handle table clean */
                bool in_cached = false;
                for (uint32_t c = 0; c < fg->cached_transient_count; ++c) {
                    if (fg->cached_transients[c].handle.index == h.index &&
                        fg->cached_transients[c].handle.gen == h.gen) { in_cached = true; break; }
                }
                if (!in_cached) gpu_release_reserved_image_slot(fg->gpu, h);
            }
        }
        gpu_alias_heap_destroy(fg->gpu, fg->heaps[i].heap);
        free(fg->heaps[i].blocks);
        fg->heaps[i] = (FgHeapRec){0};
    }
    fg->heap_count      = 0;
    fg->has_cached_plan = false;
}

Fg *fg_create(Gpu *g) {
    MU_ASSERT(g);
    Fg *fg = calloc(1, sizeof *fg);
    if (!fg) return NULL;
    fg->gpu        = g;
    fg->image_cap  = 64u;
    fg->buffer_cap = 64u;
    fg->pass_cap   = 64u;
    fg->cmd_cap    = 512u;
    fg->push_cap   = 16384u;
    fg->cgroup_cap = 64u;
    fg->final_bar_cap = 64u;
    fg->images     = calloc(fg->image_cap, sizeof *fg->images);
    fg->buffers    = calloc(fg->buffer_cap, sizeof *fg->buffers);
    fg->passes     = calloc(fg->pass_cap, sizeof *fg->passes);
    fg->cmds       = calloc(fg->cmd_cap, sizeof *fg->cmds);
    fg->push_bytes = calloc(fg->push_cap, 1u);
    fg->exec_order = calloc(fg->pass_cap, sizeof *fg->exec_order);
    fg->cgroups    = calloc(fg->cgroup_cap, sizeof *fg->cgroups);
    fg->final_bars = calloc(fg->final_bar_cap, sizeof *fg->final_bars);
    if (!fg->images || !fg->buffers || !fg->passes || !fg->cmds ||
        !fg->push_bytes || !fg->exec_order || !fg->cgroups || !fg->final_bars) {
        fg_destroy(fg);
        return NULL;
    }
    return fg;
}

void fg_destroy(Fg *fg) {
    if (!fg) return;
    release_plan_resources(fg);
    for (uint32_t c = 0; c < fg->cached_transient_count; ++c)
        gpu_release_reserved_image_slot(fg->gpu, fg->cached_transients[c].handle);
    free(fg->cached_transients);
    free(fg->images);
    free(fg->buffers);
    free(fg->passes);
    free(fg->cmds);
    free(fg->push_bytes);
    free(fg->exec_order);
    free(fg->cgroups);
    free(fg->final_bars);
    free(fg->ibars);
    free(fg->bbars);
    free(fg->scratch_img);
    free(fg->scratch_buf);
    free(fg);
}

void fg_begin_desc(Fg *fg, const FgDesc *desc) {
    MU_ASSERT(fg);
    fg->desc = desc ? *desc : (FgDesc){ .sched_mode = FG_SCHED_OPT };
    ++fg->frame_id;
    fg->image_count     = 0;
    fg->transient_count = 0;
    fg->buffer_count    = 0;
    fg->pass_count      = 0;
    fg->cmd_count       = 0;
    fg->push_used       = 0;
    fg->exec_count      = 0;
    fg->cgroup_count    = 0;
    fg->final_bar_count = 0;
    fg->blame_count     = 0;
    fg->compiled        = false;
}

void fg_begin(Fg *fg) {
    fg_begin_desc(fg, &(FgDesc){ .sched_mode = FG_SCHED_OPT });
}

FgImage fg_import_ex(Fg *fg, Image img, VkImageLayout initial_layout,
                     VkImageLayout final_layout, bool is_depth) {
    MU_ASSERT(fg && HANDLE_VALID(img));
    for (uint32_t i = 0; i < fg->image_count; ++i) {
        FgImageSlot *ex = &fg->images[i];
        if (ex->imported && ex->handle.index == img.index && ex->handle.gen == img.gen &&
            ex->initial_layout == initial_layout && ex->final_layout == final_layout)
            return (FgImage){ i + 1u };
    }
    if (fg->image_count == fg->image_cap) {
        uint32_t nc = fg->image_cap * 2u;
        FgImageSlot *p = realloc(fg->images, nc * sizeof *p);
        if (!p) return FG_IMAGE_NIL;
        fg->images = p;
        fg->image_cap = nc;
    }
    uint32_t idx = fg->image_count++;
    uint32_t mips = clamped_mips(gpu_image_mips(fg->gpu, img));
    uint32_t layers = gpu_image_layers(fg->gpu, img);
    FgImageSlot *s = &fg->images[idx];
    *s = (FgImageSlot){
        .imported         = true,
        .is_depth         = is_depth,
        .handle           = img,
        .initial_layout   = initial_layout,
        .final_layout     = final_layout,
        .first_live_order = UINT32_MAX,
        .first_wave       = UINT32_MAX,
        .phys             = { .handle = img, .mips = mips, .layers = layers, .is_depth = is_depth, .heap_idx = UINT32_MAX }
    };
    for (uint32_t m = 0; m < FG_MAX_MIPS; ++m) {
        s->last_reader_mip[m] = UINT32_MAX;
        s->last_writer_mip[m] = UINT32_MAX;
        VkImageLayout sy_l = initial_layout;
        VkPipelineStageFlags2 sy_s = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        VkAccessFlags2 sy_a = 0;
        bool sy_w = false;
        if (m < mips && initial_layout != VK_IMAGE_LAYOUT_UNDEFINED) {
            gpu_image_sync_state(fg->gpu, img, m, &sy_l, &sy_s, &sy_a, &sy_w);
            if (!sy_s) sy_s = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        }
        for (uint32_t l = 0; l < FG_MAX_LAYERS; ++l)
            s->phys.subs[m][l] = (FgSubState){
                .layout = (initial_layout == VK_IMAGE_LAYOUT_UNDEFINED) ? VK_IMAGE_LAYOUT_UNDEFINED : sy_l,
                .stage = sy_s, .access = sy_a, .write = sy_w,
                .last_writer = UINT32_MAX, .last_reader = UINT32_MAX
            };
    }
    return (FgImage){ idx + 1u };
}

FgImage fg_import(Fg *fg, Image img) {
    MU_ASSERT(fg && HANDLE_VALID(img));
    bool is_depth = gpu_image_is_depth(fg->gpu, img);
    VkImageLayout lay = VK_IMAGE_LAYOUT_UNDEFINED;
    gpu_image_sync_state(fg->gpu, img, 0, &lay, NULL, NULL, NULL);
    VkImageLayout final_l = (lay != VK_IMAGE_LAYOUT_UNDEFINED) ? lay
                          : (is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                      : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return fg_import_ex(fg, img, lay, final_l, is_depth);
}

FgImage fg_transient(Fg *fg, const ImageDesc *desc) {
    MU_ASSERT(fg && desc);
    if (fg->image_count == fg->image_cap) {
        uint32_t nc = fg->image_cap * 2u;
        FgImageSlot *p = realloc(fg->images, nc * sizeof *p);
        if (!p) return FG_IMAGE_NIL;
        fg->images = p;
        fg->image_cap = nc;
    }
    uint32_t idx = fg->image_count++;
    uint32_t ti  = fg->transient_count++;
    ImageDesc ndesc = resolve_image_desc(fg->gpu, desc);
    bool is_depth = ndesc.format == FMT_D16_UNORM || ndesc.format == FMT_D24S8 || ndesc.format == FMT_D32F;

    /* Reserve or reuse cached Image handle IMMEDIATELY so bind_sampled/storage/tile works inline */
    if (ti >= fg->cached_transient_cap) {
        uint32_t nc = fg->cached_transient_cap ? fg->cached_transient_cap * 2u : 32u;
        while (nc <= ti) nc *= 2u;
        FgCachedTransient *np = realloc(fg->cached_transients, nc * sizeof *np);
        MU_ASSERT(np);
        memset(np + fg->cached_transient_cap, 0, (nc - fg->cached_transient_cap) * sizeof *np);
        fg->cached_transients     = np;
        fg->cached_transient_cap  = nc;
    }
    if (ti >= fg->cached_transient_count)
        fg->cached_transient_count = ti + 1u;

    FgCachedTransient *ct = &fg->cached_transients[ti];
    if (!HANDLE_VALID(ct->handle) || !resolved_desc_eq(&ct->desc, &ndesc)) {
        if (HANDLE_VALID(ct->handle))
            gpu_release_reserved_image_slot(fg->gpu, ct->handle);
        ct->desc   = ndesc;
        ct->handle = gpu_reserve_image_slot(fg->gpu, &ndesc);
        fg->has_cached_plan = false;
    }

    FgImageSlot *s = &fg->images[idx];
    *s = (FgImageSlot){
        .imported          = false,
        .is_depth          = is_depth,
        .desc              = *desc,
        .resolved_desc     = ndesc,
        .handle            = ct->handle,
        .first_live_order  = UINT32_MAX,
        .first_wave        = UINT32_MAX,
        .transient_ordinal = ti,
        .phys              = { .handle = ct->handle, .mips = clamped_mips(ndesc.mips), .layers = MU_MAX(ndesc.layers, 1u), .is_depth = is_depth, .heap_idx = UINT32_MAX }
    };
    s->desc.name = NULL;
    for (uint32_t m = 0; m < FG_MAX_MIPS; ++m) {
        s->last_reader_mip[m] = UINT32_MAX;
        s->last_writer_mip[m] = UINT32_MAX;
        for (uint32_t l = 0; l < FG_MAX_LAYERS; ++l)
            s->phys.subs[m][l] = (FgSubState){
                .layout = VK_IMAGE_LAYOUT_UNDEFINED, .stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                .last_writer = UINT32_MAX, .last_reader = UINT32_MAX
            };
    }
    return (FgImage){ idx + 1u };
}

FgBuffer fg_import_buffer(Fg *fg, Buffer buf, VkPipelineStageFlags2 initial_stage,
                          VkAccessFlags2 initial_access) {
    MU_ASSERT(fg && HANDLE_VALID(buf));
    for (uint32_t i = 0; i < fg->buffer_count; ++i) {
        if (fg->buffers[i].handle.index == buf.index && fg->buffers[i].handle.gen == buf.gen)
            return (FgBuffer){ i + 1u };
    }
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

Image  fg_image(const Fg *fg, FgImage img)   { return (fg && img.index && img.index <= fg->image_count) ? fg->images[img.index - 1u].handle : IMAGE_NIL; }
Buffer fg_buffer(const Fg *fg, FgBuffer buf) { return (fg && buf.index && buf.index <= fg->buffer_count) ? fg->buffers[buf.index - 1u].handle : BUFFER_NIL; }

static void fg_defer_emit(void *user, const GpuPassCmd *src_cmd) {
    Fg *fg = (Fg *)user;
    if (fg->cmd_count == fg->cmd_cap) {
        uint32_t nc = fg->cmd_cap * 2u;
        GpuPassCmd *p = realloc(fg->cmds, nc * sizeof *p);
        MU_ASSERT(p);
        fg->cmds = p;
        fg->cmd_cap = nc;
    }
    GpuPassCmd c = *src_cmd;
    if (c.push.size && c.push.data) {
        uint32_t aligned = (fg->push_used + 15u) & ~15u;
        if (aligned + (uint32_t)c.push.size > fg->push_cap) {
            uint32_t nc = fg->push_cap * 2u;
            while (nc < aligned + (uint32_t)c.push.size) nc *= 2u;
            uint8_t *p = realloc(fg->push_bytes, nc);
            MU_ASSERT(p);
            ptrdiff_t delta = p - fg->push_bytes;
            for (uint32_t k = 0; k < fg->cmd_count; ++k) {
                if (fg->cmds[k].push.data)
                    fg->cmds[k].push.data = (const uint8_t *)fg->cmds[k].push.data + delta;
            }
            fg->push_bytes = p;
            fg->push_cap = nc;
        }
        memcpy(fg->push_bytes + aligned, c.push.data, c.push.size);
        c.push.data = fg->push_bytes + aligned;
        fg->push_used = aligned + (uint32_t)c.push.size;
    }
    fg->cmds[fg->cmd_count++] = c;
    fg->passes[fg->recording_pass].cmd_count++;
}

static void fg_defer_end(Pass *p, void *user) {
    (void)user;
    pass_close_deferred(p);
}

static bool push_pass_node(Fg *fg, const FgPassDesc *desc) {
    if (fg->pass_count == fg->pass_cap) {
        uint32_t nc = fg->pass_cap * 2u;
        FgPassNode *np = realloc(fg->passes, nc * sizeof *np);
        uint32_t   *ne = realloc(fg->exec_order, nc * sizeof *ne);
        if (!np || !ne) return false;
        fg->passes = np;
        fg->exec_order = ne;
        fg->pass_cap = nc;
    }
    fg->passes[fg->pass_count++] = (FgPassNode){
        .desc       = normalize_desc(fg, desc),
        .cmd_offset = fg->cmd_count,
        .cmd_count  = 0,
        .live       = false
    };
    return true;
}

Pass *fg_pass(Fg *fg, const FgPassDesc *desc) {
    MU_ASSERT(fg && desc);
    MU_ASSERT(push_pass_node(fg, desc));
    fg->recording_pass = fg->pass_count - 1u;
    const FgPassDesc *nd = &fg->passes[fg->recording_pass].desc;
    Pass *p = pass_open_deferred(fg->gpu, nd->kind, nd->width, nd->height, fg_defer_emit, fg_defer_end, fg);
    uint64_t state_bits = 0;
    memcpy(&state_bits, &nd->state, sizeof state_bits);
    if (state_bits)
        set_state(p, nd->state);
    if (HANDLE_VALID(nd->pipe))
        bind_pipe(p, nd->pipe);
    return p;
}

bool fg_add_pass(Fg *fg, const FgPassDesc *desc) {
    if (!fg || !desc) return false;
    return push_pass_node(fg, desc);
}

static bool pass_touches_mip(const FgPassDesc *d, uint32_t img_idx, uint32_t total_mips, uint32_t mip, bool *out_writes) {
    bool touched = false, writes = false;
    for (uint32_t c = 0; c < d->color_count; ++c) {
        if (d->colors[c].image.index == img_idx && d->colors[c].mip == mip) { touched = true; writes = true; }
        if (d->colors[c].resolve.index == img_idx && d->colors[c].mip == mip) { touched = true; writes = true; }
    }
    if (d->has_depth && d->depth.image.index == img_idx && d->depth.mip == mip) {
        touched = true;
        if (!d->depth.read_only) writes = true;
    }
    for (uint32_t k = 0; k < d->image_count; ++k) {
        if (d->images[k].image.index != img_idx) continue;
        uint32_t b, e;
        mip_span(total_mips, d->images[k].mip, d->images[k].mip_count, &b, &e);
        if (mip >= b && mip < e) {
            touched = true;
            if (d->images[k].access == FG_WRITE_STORAGE || d->images[k].access == FG_RW_STORAGE || d->images[k].access == FG_WRITE_XFER)
                writes = true;
        }
    }
    if (out_writes) *out_writes = writes;
    return touched;
}

static bool can_merge_subpass(const FgPassDesc *first, const FgPassDesc *next, uint32_t sub_count) {
    if (first->kind != PASS_GRAPHICS || next->kind != PASS_GRAPHICS || sub_count >= MAX_SUBPASSES) return false;
    if (first->width != next->width || first->height != next->height) return false;
    if (first->color_count != next->color_count || first->has_depth != next->has_depth) return false;
    if (first->has_depth && first->depth.image.index != next->depth.image.index) return false;
    for (uint32_t i = 0; i < first->color_count; ++i) {
        if (first->colors[i].image.index != next->colors[i].image.index ||
            first->colors[i].mip != next->colors[i].mip ||
            first->colors[i].layer != next->colors[i].layer)
            return false;
    }
    bool has_tile_input = false;
    for (uint32_t i = 0; i < next->image_count; ++i) {
        if (next->images[i].access == FG_READ_TILE_INPUT) {
            has_tile_input = true;
        } else if (next->images[i].access == FG_WRITE_STORAGE || next->images[i].access == FG_RW_STORAGE) {
            return false;
        } else {
            uint32_t img_idx = next->images[i].image.index;
            for (uint32_t c = 0; c < first->color_count; ++c)
                if (first->colors[c].image.index == img_idx || first->colors[c].resolve.index == img_idx) return false;
            if (first->has_depth && !first->depth.read_only && first->depth.image.index == img_idx) return false;
        }
    }
    for (uint32_t i = 0; i < next->buffer_count; ++i) {
        if (next->buffers[i].access == FG_WRITE_STORAGE || next->buffers[i].access == FG_RW_STORAGE) return false;
    }
    return has_tile_input;
}

static void record_blame(Fg *fg, uint32_t ei, const char *pass_name, const char *res_name,
                         VkImageLayout old_l, VkImageLayout new_l,
                         VkPipelineStageFlags2 src_s, VkPipelineStageFlags2 dst_s,
                         const char *hazard, bool by_region) {
    if (fg->blame_count >= FG_MAX_BLAMES) return;
    FgBlame *bl = &fg->blames[fg->blame_count++];
    bl->exec_idx   = ei;
    bl->old_layout = old_l;
    bl->new_layout = new_l;
    bl->src_stage  = src_s;
    bl->dst_stage  = dst_s;
    bl->hazard     = hazard;
    bl->by_region  = by_region;
    snprintf(bl->pass, sizeof bl->pass, "%s", pass_name ? pass_name : "<unnamed>");
    snprintf(bl->resource, sizeof bl->resource, "%s", res_name ? res_name : "image");
}

typedef struct FgBarDecision {
    bool                  need;
    VkImageLayout         old_layout;
    VkPipelineStageFlags2 src_stage;
    VkAccessFlags2        src_access, dst_access;
    const char           *hazard;
} FgBarDecision;

static FgBarDecision decide_img_barrier(const FgSubState *st, bool imported, VkImageLayout dst_layout,
                                        VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access,
                                        bool is_write, bool discard_old) {
    FgBarDecision d = { .old_layout = discard_old ? VK_IMAGE_LAYOUT_UNDEFINED : st->layout, .src_stage = st->stage };
    bool stage_missing = !is_write && ((st->stage & dst_stage) != dst_stage || (st->access & dst_access) != dst_access);
    d.need = d.old_layout != dst_layout || st->write || stage_missing || (is_write && st->last_reader != UINT32_MAX);
    if (!d.need) return d;
    bool need_mem = st->write || (d.old_layout != dst_layout) || stage_missing;
    d.src_access = need_mem && st->write ? st->access : 0;
    d.dst_access = need_mem ? dst_access : 0;
    d.hazard = (d.old_layout == VK_IMAGE_LAYOUT_UNDEFINED && st->stage != VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT && !imported) ? "ALIAS"
             : st->write ? (is_write ? "WAW" : "RAW")
             : (is_write && st->last_reader != UINT32_MAX) ? "WAR"
             : "LAYOUT";
    return d;
}

static FgCompiledImgBar *push_img_bar(Fg *fg, FgCompiledSubgroup *cg) {
    if (fg->ibar_count == fg->ibar_cap) {
        fg->ibar_cap = fg->ibar_cap ? fg->ibar_cap * 2u : 64u;
        fg->ibars = realloc(fg->ibars, fg->ibar_cap * sizeof *fg->ibars);
        MU_ASSERT(fg->ibars);
    }
    ++cg->img_bar_count;
    return &fg->ibars[fg->ibar_count++];
}

static void append_img_barrier(Fg *fg, FgCompiledSubgroup *cg,
                               uint32_t fg_img_idx, FgImageSlot *slot,
                               uint32_t mip_begin, uint32_t mip_end,
                               uint32_t layer_base, uint32_t layer_count,
                               VkImageLayout dst_layout, VkPipelineStageFlags2 dst_stage,
                               VkAccessFlags2 dst_access, bool is_write,
                               bool discard_old, bool by_region, uint32_t order_idx,
                               const char *pass_name, FgStats *stats) {
    FgPhysImage *phys = &slot->phys;
    bool shared = slot_layers_shared(slot);
    /* With one shared state for all layers, only a use of every layer may drop the old contents. */
    if (shared && !(layer_base == 0 && (layer_count == 0 || layer_count >= phys->layers)))
        discard_old = false;
    uint32_t lb, le;
    layer_span(slot, layer_base, layer_count, &lb, &le);
    uint32_t first_barrier = fg->ibar_count;

    for (uint32_t m = mip_begin; m < mip_end; ++m) {
        for (uint32_t l = lb; l < le;) {
            FgBarDecision d = decide_img_barrier(&phys->subs[m][l], slot->imported, dst_layout, dst_stage,
                                                 dst_access, is_write, discard_old);
            uint32_t r = l + 1u;
            /* A run of layers that need the same barrier becomes one barrier. */
            while (r < le) {
                FgBarDecision n = decide_img_barrier(&phys->subs[m][r], slot->imported, dst_layout, dst_stage,
                                                     dst_access, is_write, discard_old);
                if (n.need != d.need || (d.need && (n.old_layout != d.old_layout || n.src_stage != d.src_stage ||
                                                    n.src_access != d.src_access || n.dst_access != d.dst_access)))
                    break;
                ++r;
            }
            uint32_t bar_layer = shared ? 0u : l, bar_layers = shared ? 0u : r - l; /* 0 = all layers */
            if (d.need) {
                bool merged = false;
                if (fg->ibar_count > first_barrier) {
                    FgCompiledImgBar *pb = &fg->ibars[fg->ibar_count - 1u];
                    GpuImgBarrier *prev = &pb->bar;
                    if (pb->fg_image_idx == fg_img_idx && prev->mip + prev->mip_count == m &&
                        prev->layer == bar_layer && prev->layer_count == bar_layers &&
                        prev->old_layout == d.old_layout && prev->src_stage == d.src_stage &&
                        prev->src_access == d.src_access && prev->dst_access == d.dst_access &&
                        prev->by_region == by_region) {
                        ++prev->mip_count;
                        merged = true;
                    }
                }
                if (!merged) {
                    *push_img_bar(fg, cg) = (FgCompiledImgBar){
                        .fg_image_idx = fg_img_idx,
                        .bar = {
                            .image       = slot->handle,
                            .old_layout  = d.old_layout,
                            .new_layout  = dst_layout,
                            .src_stage   = d.src_stage,
                            .dst_stage   = dst_stage,
                            .src_access  = d.src_access,
                            .dst_access  = d.dst_access,
                            .mip         = m,
                            .mip_count   = 1u,
                            .layer       = bar_layer,
                            .layer_count = bar_layers,
                            .by_region   = by_region
                        }
                    };
                    record_blame(fg, order_idx, pass_name, slot->imported ? "imported" : "transient",
                                 d.old_layout, dst_layout, d.src_stage, dst_stage, d.hazard, by_region);
                }
            }
            for (uint32_t k = l; k < r; ++k) {
                FgSubState *st = &phys->subs[m][k];
                if (!d.need && !is_write && st->last_reader != UINT32_MAX) ++stats->rar_barriers_skipped;
                st->layout = dst_layout;
                st->stage  = is_write ? dst_stage : (st->stage | dst_stage);
                st->access = is_write ? dst_access : (st->access | dst_access);
                st->write  = is_write;
                if (is_write) { st->last_writer = order_idx; st->last_reader = UINT32_MAX; }
                else st->last_reader = order_idx;
            }
            l = r;
        }
    }
}

/* A render pass's finalLayout moves its attachment: record that for the attachment's layer. */
static void set_tracked_layout(FgImageSlot *s, uint32_t mip, uint32_t layer, VkImageLayout layout) {
    uint32_t lb, le;
    layer_span(s, layer, 1u, &lb, &le);
    for (uint32_t l = lb; l < le; ++l) s->phys.subs[mip][l].layout = layout;
}

static void read_group_union(const Fg *fg, uint32_t exec_idx, uint32_t img_idx, uint32_t mip,
                             VkImageLayout target_layout,
                             VkPipelineStageFlags2 *io_stage, VkAccessFlags2 *io_access, bool *io_region) {
    uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
    for (uint32_t k = exec_idx + 1u; k < fg->exec_count; ++k) {
        const FgPassDesc *np = &fg->passes[fg->exec_order[k]].desc;
        bool writes = false;
        if (!pass_touches_mip(np, img_idx, tm, mip, &writes)) continue;
        if (writes) break;
        for (uint32_t u = 0; u < np->image_count; ++u) {
            if (np->images[u].image.index != img_idx || np->images[u].access == FG_READ_TILE_INPUT) continue;
            uint32_t b, e;
            mip_span(tm, np->images[u].mip, np->images[u].mip_count, &b, &e);
            if (mip < b || mip >= e) continue;
            VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
            map_image_access(np->images[u].access, np->images[u].stages, np->kind,
                             fg->images[img_idx - 1u].is_depth, &nl, &ns, &na, &nw);
            if (nl != target_layout || nw) return;
            *io_stage  |= ns;
            *io_access |= na;
            *io_region &= np->images[u].by_region;
        }
    }
}

static bool buffer_access_writes(FgAccess a) {
    return a == FG_WRITE_STORAGE || a == FG_RW_STORAGE || a == FG_WRITE_XFER;
}

/* Read group for buffers: the first reader after a write waits once for every
   reader up to the next write, so later readers need nothing. */
static void buffer_read_group_union(const Fg *fg, uint32_t exec_idx, uint32_t buf_idx,
                                    VkPipelineStageFlags2 *io_stage, VkAccessFlags2 *io_access) {
    for (uint32_t k = exec_idx + 1u; k < fg->exec_count; ++k) {
        const FgPassDesc *np = &fg->passes[fg->exec_order[k]].desc;
        for (uint32_t u = 0; u < np->buffer_count; ++u) {
            if (np->buffers[u].buffer.index != buf_idx) continue;
            if (buffer_access_writes(np->buffers[u].access)) return;
            VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
            map_buffer_access(np->buffers[u].access, np->buffers[u].stages, np->kind, &ns, &na, &nw);
            *io_stage  |= ns;
            *io_access |= na;
        }
    }
}

/* One image use of a pass, in tracked units: mips [mb, me), tracked layers [lb, le). */
typedef struct FgUseSpan {
    uint32_t      img;
    uint32_t      mb, me, lb, le;
    VkImageLayout layout;
    bool          write;
} FgUseSpan;

#define FG_MAX_USE_SPANS (MAX_COLOR_ATTACHMENTS * 2u + 1u + MAX_IMAGE_USES)

static uint32_t collect_use_spans(const Fg *fg, const FgPassDesc *d, FgUseSpan *out) {
    uint32_t n = 0;
    for (uint32_t c = 0; c < d->color_count; ++c) {
        uint32_t ids[2] = { d->colors[c].image.index, d->colors[c].resolve.index };
        for (uint32_t k = 0; k < 2; ++k) {
            if (!ids[k]) continue;
            const FgImageSlot *s = &fg->images[ids[k] - 1u];
            uint32_t lb, le;
            layer_span(s, k ? 0u : d->colors[c].layer, 1u, &lb, &le);
            out[n++] = (FgUseSpan){ ids[k], d->colors[c].mip, d->colors[c].mip + 1u, lb, le,
                                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, true };
        }
    }
    if (d->has_depth && d->depth.image.index) {
        const FgImageSlot *s = &fg->images[d->depth.image.index - 1u];
        uint32_t lb, le;
        layer_span(s, d->depth.layer, 1u, &lb, &le);
        out[n++] = (FgUseSpan){ d->depth.image.index, d->depth.mip, d->depth.mip + 1u, lb, le,
                                d->depth.read_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                   : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                !d->depth.read_only };
    }
    for (uint32_t u = 0; u < d->image_count; ++u) {
        uint32_t idx = d->images[u].image.index;
        if (!idx || idx > fg->image_count) continue;
        const FgImageSlot *s = &fg->images[idx - 1u];
        VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
        map_image_access(d->images[u].access, d->images[u].stages, d->kind, s->is_depth, &nl, &ns, &na, &nw);
        FgUseSpan sp = { .img = idx, .layout = nl, .write = nw };
        mip_span(slot_mips(s), d->images[u].mip, d->images[u].mip_count, &sp.mb, &sp.me);
        layer_span(s, d->images[u].layer, d->images[u].layer_count, &sp.lb, &sp.le);
        out[n++] = sp;
    }
    return n;
}

/* Two passes may share a wave (no barrier between them) only if nothing they
   touch in common is written by either or needed in two different layouts.
   Waves never reorder passes; they only move declared barriers earlier. */
static bool passes_conflict(const Fg *fg, const FgPassDesc *a, const FgPassDesc *b) {
    FgUseSpan ua[FG_MAX_USE_SPANS], ub[FG_MAX_USE_SPANS];
    uint32_t na = collect_use_spans(fg, a, ua), nb = collect_use_spans(fg, b, ub);
    for (uint32_t i = 0; i < na; ++i)
        for (uint32_t j = 0; j < nb; ++j) {
            if (ua[i].img != ub[j].img) continue;
            if (ua[i].me <= ub[j].mb || ub[j].me <= ua[i].mb) continue;
            if (ua[i].le <= ub[j].lb || ub[j].le <= ua[i].lb) continue;
            if (ua[i].write || ub[j].write || ua[i].layout != ub[j].layout) return true;
        }
    for (uint32_t i = 0; i < a->buffer_count; ++i)
        for (uint32_t j = 0; j < b->buffer_count; ++j)
            if (a->buffers[i].buffer.index == b->buffers[j].buffer.index &&
                (buffer_access_writes(a->buffers[i].access) || buffer_access_writes(b->buffers[j].access)))
                return true;
    return false;
}

static uint64_t compute_plan_hash(const Fg *fg) {
    GpuInfo gi = gpu_info(fg->gpu);
    uint64_t h = 0xcbf29ce484222325ull;
    uint8_t flags = (uint8_t)fg->desc.sched_mode |
                    (fg->desc.disable_aliasing ? 0x10u : 0u) |
                    (fg->desc.disable_subpass_fusion ? 0x20u : 0u);
    h = fnv1a_step(h, &flags, 1);
    h = fnv1a_step(h, &gi.width, sizeof gi.width);
    h = fnv1a_step(h, &gi.height, sizeof gi.height);
    h = fnv1a_step(h, &fg->image_count, sizeof fg->image_count);
    for (uint32_t i = 0; i < fg->image_count; ++i) {
        const FgImageSlot *s = &fg->images[i];
        uint8_t fl = (s->imported ? 1u : 0u) | (s->is_depth ? 2u : 0u);
        h = fnv1a_step(h, &fl, 1);
        h = fnv1a_step(h, &s->initial_layout, sizeof s->initial_layout);
        h = fnv1a_step(h, &s->final_layout, sizeof s->final_layout);
        uint32_t sm = s->phys.mips;
        h = fnv1a_step(h, &sm, sizeof sm);
        if (!s->imported) {
            const ImageDesc *rd = &s->resolved_desc;
            uint32_t fields[7] = { rd->width, rd->height, rd->depth, rd->layers, rd->mips, (uint32_t)rd->format, rd->usage };
            h = fnv1a_step(h, fields, sizeof fields);
            uint32_t ts = (uint32_t)rd->samples | (rd->transient ? 0x100u : 0u);
            h = fnv1a_step(h, &ts, sizeof ts);
        }
    }
    h = fnv1a_step(h, &fg->pass_count, sizeof fg->pass_count);
    for (uint32_t i = 0; i < fg->pass_count; ++i) {
        const FgPassDesc *d = &fg->passes[i].desc;
        uint32_t phdr[5] = { (uint32_t)d->kind, d->width, d->height, d->color_count,
                             (d->has_depth ? 1u : 0u) | (d->has_side_effects ? 2u : 0u) };
        h = fnv1a_step(h, phdr, sizeof phdr);
        for (uint32_t c = 0; c < d->color_count; ++c) {
            uint32_t cf[6] = { d->colors[c].image.index, d->colors[c].resolve.index,
                               (uint32_t)d->colors[c].resolve_mode, (uint32_t)d->colors[c].load,
                               d->colors[c].mip, d->colors[c].layer };
            h = fnv1a_step(h, cf, sizeof cf);
        }
        if (d->has_depth) {
            uint32_t df[5] = { d->depth.image.index, (uint32_t)d->depth.load,
                               d->depth.mip, d->depth.layer, d->depth.read_only ? 1u : 0u };
            h = fnv1a_step(h, df, sizeof df);
        }
        h = fnv1a_step(h, &d->image_count, sizeof d->image_count);
        for (uint32_t u = 0; u < d->image_count; ++u) {
            uint32_t uf[8] = { d->images[u].image.index, (uint32_t)d->images[u].access,
                               (uint32_t)d->images[u].stages, d->images[u].mip,
                               d->images[u].mip_count, d->images[u].layer,
                               d->images[u].layer_count, d->images[u].by_region ? 1u : 0u };
            h = fnv1a_step(h, uf, sizeof uf);
        }
        h = fnv1a_step(h, &d->buffer_count, sizeof d->buffer_count);
        for (uint32_t b = 0; b < d->buffer_count; ++b) {
            uint32_t bf[3] = { d->buffers[b].buffer.index, (uint32_t)d->buffers[b].access,
                               (uint32_t)d->buffers[b].stages };
            h = fnv1a_step(h, bf, sizeof bf);
        }
    }
    return h;
}

typedef struct TransientReq {
    uint32_t    slot_idx;
    uint32_t    first_order;
    uint32_t    last_order;
    GpuHeapInfo req;
} TransientReq;

static int cmp_transient_req(const void *a, const void *b) {
    const TransientReq *x = (const TransientReq *)a;
    const TransientReq *y = (const TransientReq *)b;
    if (x->first_order != y->first_order) return x->first_order < y->first_order ? -1 : 1;
    if (x->req.size != y->req.size) return x->req.size > y->req.size ? -1 : 1;
    return 0;
}

static bool pack_aliased_transients(Fg *fg, FgStats *stats) {
    release_plan_resources(fg);
    TransientReq reqs[256];
    uint32_t rcount = 0;
    uint64_t unaliased = 0;

    for (uint32_t i = 0; i < fg->image_count; ++i) {
        FgImageSlot *s = &fg->images[i];
        if (s->imported || !s->in_use) continue;
        MU_ASSERT(rcount < MU_ARRAY_COUNT(reqs));
        GpuHeapInfo hi = gpu_image_mem_reqs(fg->gpu, &s->resolved_desc);
        unaliased += hi.size;
        reqs[rcount++] = (TransientReq){
            .slot_idx    = i,
            .first_order = s->first_wave,
            .last_order  = s->last_wave,
            .req         = hi
        };
    }
    stats->transient_unaliased_bytes = unaliased;
    if (!rcount) {
        stats->transient_aliased_bytes = 0;
        stats->alias_heaps = 0;
        return true;
    }

    qsort(reqs, rcount, sizeof reqs[0], cmp_transient_req);

    for (uint32_t ri = 0; ri < rcount; ++ri) {
        TransientReq *tr = &reqs[ri];
        FgImageSlot  *s  = &fg->images[tr->slot_idx];
        uint32_t      chosen_heap = UINT32_MAX;
        uint64_t      chosen_off  = 0;
        uint64_t      align       = MU_MAX(tr->req.alignment, (uint64_t)16);

        for (uint32_t hi = 0; hi < fg->heap_count && !fg->desc.disable_aliasing; ++hi) {
            FgHeapRec *hr = &fg->heaps[hi];
            if (!(hr->type_bits & tr->req.memory_type_bits)) continue;
            if (hr->prefer_lazy != s->resolved_desc.transient) continue;

            uint64_t best_cand = UINT64_MAX;
            for (uint32_t bi = 0; bi <= hr->block_count; ++bi) {
                uint64_t base = bi == 0 ? 0 : hr->blocks[bi - 1u].offset + hr->blocks[bi - 1u].size;
                uint64_t off  = MU_ALIGN_UP(base, align);
                uint64_t end  = off + tr->req.size;
                bool conflict = false;
                for (uint32_t k = 0; k < hr->block_count; ++k) {
                    const FgAliasBlock *bk = &hr->blocks[k];
                    bool time_overlap = !(bk->last_order < tr->first_order || tr->last_order < bk->first_order);
                    bool mem_overlap  = !(end <= bk->offset || bk->offset + bk->size <= off);
                    if (time_overlap && mem_overlap) { conflict = true; break; }
                }
                if (!conflict && off < best_cand) best_cand = off;
            }
            if (best_cand != UINT64_MAX) {
                chosen_heap = hi;
                chosen_off  = best_cand;
                break;
            }
        }

        if (chosen_heap == UINT32_MAX) {
            MU_ASSERT(fg->heap_count < FG_MAX_HEAPS);
            chosen_heap = fg->heap_count++;
            fg->heaps[chosen_heap] = (FgHeapRec){
                .type_bits   = tr->req.memory_type_bits,
                .prefer_lazy = s->resolved_desc.transient,
                .block_cap   = 32u,
                .blocks      = calloc(32u, sizeof(FgAliasBlock))
            };
            MU_ASSERT(fg->heaps[chosen_heap].blocks);
            chosen_off = 0;
        } else {
            ++stats->transient_reuses;
        }

        FgHeapRec *hr = &fg->heaps[chosen_heap];
        hr->type_bits &= tr->req.memory_type_bits;
        if (hr->block_count == hr->block_cap) {
            hr->block_cap *= 2u;
            hr->blocks = realloc(hr->blocks, hr->block_cap * sizeof *hr->blocks);
            MU_ASSERT(hr->blocks);
        }
        bool any_mem_reuse = false;
        for (uint32_t k = 0; k < hr->block_count; ++k) {
            if (!(chosen_off + tr->req.size <= hr->blocks[k].offset || hr->blocks[k].offset + hr->blocks[k].size <= chosen_off))
                any_mem_reuse = true;
        }
        if (!any_mem_reuse) ++stats->transient_allocations;
        hr->blocks[hr->block_count++] = (FgAliasBlock){
            .offset      = chosen_off,
            .size        = tr->req.size,
            .first_order = tr->first_order,
            .last_order  = tr->last_order,
            .slot_idx    = tr->slot_idx,
            .img         = s->handle
        };
        hr->size = MU_MAX(hr->size, chosen_off + tr->req.size);
        s->phys.heap_idx    = chosen_heap;
        s->phys.heap_offset = chosen_off;
        s->phys.heap_size   = tr->req.size;
    }

    uint64_t aliased_total = 0;
    for (uint32_t hi = 0; hi < fg->heap_count; ++hi) {
        FgHeapRec *hr = &fg->heaps[hi];
        hr->heap = gpu_alias_heap_create(fg->gpu, hr->size, hr->type_bits, hr->prefer_lazy);
        if (!hr->heap && hr->prefer_lazy)
            hr->heap = gpu_alias_heap_create(fg->gpu, hr->size, hr->type_bits, false);
        if (!hr->heap) return false;
        aliased_total += hr->size;
    }
    stats->transient_aliased_bytes = aliased_total;
    stats->alias_heaps             = fg->heap_count;

    for (uint32_t hi = 0; hi < fg->heap_count; ++hi) {
        FgHeapRec *hr = &fg->heaps[hi];
        for (uint32_t bi = 0; bi < hr->block_count; ++bi) {
            FgAliasBlock *bk = &hr->blocks[bi];
            FgImageSlot  *s  = &fg->images[bk->slot_idx];
            if (!gpu_bind_aliased_image(fg->gpu, s->handle, &s->resolved_desc, hr->heap, bk->offset))
                return false;
            bk->img        = s->handle;
            s->phys.handle = s->handle;
        }
    }
    return true;
}

static void apply_heap_alias_hazards(const Fg *fg, FgImageSlot *s, uint32_t first_wave) {
    if (s->imported || s->phys.heap_idx == UINT32_MAX) return;
    const FgHeapRec *hr = &fg->heaps[s->phys.heap_idx];
    uint64_t off = s->phys.heap_offset, end = off + s->phys.heap_size;
    VkPipelineStageFlags2 max_stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
    VkAccessFlags2 max_acc = 0;
    bool any_write = false;

    for (uint32_t k = 0; k < hr->block_count; ++k) {
        const FgAliasBlock *bk = &hr->blocks[k];
        if (bk->last_order >= first_wave) continue; /* lifetimes are in waves */
        if (end <= bk->offset || bk->offset + bk->size <= off) continue;
        const FgImageSlot *prev = &fg->images[bk->slot_idx];
        uint32_t pm = slot_mips(prev), pl = slot_layers(prev);
        for (uint32_t m = 0; m < pm; ++m)
            for (uint32_t l = 0; l < pl; ++l) {
                max_stage |= prev->phys.subs[m][l].stage;
                if (prev->phys.subs[m][l].write) {
                    any_write = true;
                    max_acc |= prev->phys.subs[m][l].access;
                }
            }
    }
    if (max_stage != VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT) {
        uint32_t mips = slot_mips(s), layers = slot_layers(s);
        for (uint32_t m = 0; m < mips; ++m)
            for (uint32_t l = 0; l < layers; ++l) {
                s->phys.subs[m][l].layout = VK_IMAGE_LAYOUT_UNDEFINED;
                s->phys.subs[m][l].stage  = max_stage;
                s->phys.subs[m][l].access = max_acc;
                s->phys.subs[m][l].write  = any_write;
            }
    }
}

bool fg_compile(Fg *fg) {
    MU_ASSERT(fg);
    if (fg->compiled) return true;
    FgStats stats = {0};
    if (!fg->pass_count) {
        fg->last_stats = stats;
        fg->compiled = true;
        return true;
    }

    uint64_t plan_hash = compute_plan_hash(fg);
    if (fg->has_cached_plan && plan_hash == fg->cached_plan_hash && fg->cached_exec_count) {
        fg->exec_count   = fg->cached_exec_count;
        fg->cgroup_count = fg->cached_group_count;
        stats = fg->last_stats;
        stats.plan_cache_hit        = true;
        stats.transient_allocations = 0;
        stats.transient_reuses      = 0;
        for (uint32_t i = 0; i < fg->image_count; ++i) {
            FgImageSlot *s = &fg->images[i];
            if (s->imported) {
                if (i < MU_ARRAY_COUNT(fg->cached_imported_end))
                    s->phys.subs[0][0] = fg->cached_imported_end[i];
                continue;
            }
            for (uint32_t h = 0; h < fg->heap_count; ++h) {
                for (uint32_t b = 0; b < fg->heaps[h].block_count; ++b) {
                    const FgAliasBlock *bk = &fg->heaps[h].blocks[b];
                    if (bk->slot_idx != i) continue;
                    s->in_use           = true;
                    s->first_wave       = bk->first_order;
                    s->last_wave        = bk->last_order;
                    s->phys.heap_idx    = h;
                    s->phys.heap_offset = bk->offset;
                    s->phys.heap_size   = bk->size;
                    s->handle           = bk->img;
                    s->phys.handle      = bk->img;
                }
            }
        }
        fg->last_stats = stats;
        fg->compiled   = true;
        return true;
    }

    /* 1. Liveness / Dead-pass culling */
    if (fg->desc.sched_mode == FG_SCHED_EXPLICIT) {
        for (uint32_t pi = 0; pi < fg->pass_count; ++pi) fg->passes[pi].live = true;
    } else {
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
                    (p->images[i].access == FG_WRITE_STORAGE || p->images[i].access == FG_RW_STORAGE || p->images[i].access == FG_WRITE_XFER))
                    fg->passes[pi].live = true;
            }
            for (uint32_t i = 0; i < p->buffer_count; ++i) {
                if (p->buffers[i].buffer.index &&
                    (p->buffers[i].access == FG_WRITE_STORAGE || p->buffers[i].access == FG_RW_STORAGE || p->buffers[i].access == FG_WRITE_XFER))
                    fg->passes[pi].live = true;
            }
        }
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
                        bool writes = false;
                        if (pass_touches_mip(&fg->passes[w].desc, img_idx, tm, m, &writes) && writes) {
                            fg->passes[w].live = true;
                            break;
                        }
                    }
                }
            }
            for (uint32_t c = 0; c < p->color_count; ++c) {
                if (p->colors[c].load != LOAD_KEEP) continue;
                uint32_t img_idx = p->colors[c].image.index;
                uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
                for (int32_t w = pi - 1; w >= 0; --w) {
                    bool writes = false;
                    if (pass_touches_mip(&fg->passes[w].desc, img_idx, tm, p->colors[c].mip, &writes) && writes) {
                        fg->passes[w].live = true;
                        break;
                    }
                }
            }
            if (p->has_depth && (p->depth.load == LOAD_KEEP || p->depth.read_only)) {
                uint32_t img_idx = p->depth.image.index;
                uint32_t tm = slot_mips(&fg->images[img_idx - 1u]);
                for (int32_t w = pi - 1; w >= 0; --w) {
                    bool writes = false;
                    if (pass_touches_mip(&fg->passes[w].desc, img_idx, tm, p->depth.mip, &writes) && writes) {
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
                            (wp->buffers[u].access == FG_WRITE_STORAGE || wp->buffers[u].access == FG_RW_STORAGE || wp->buffers[u].access == FG_WRITE_XFER))
                            writes = true;
                    if (writes) { fg->passes[w].live = true; break; }
                }
            }
        }
    }

    /* 2. Schedule ordering (FIFO vs critical-path + TBDR fusion priority) */
    uint32_t n = fg->pass_count;
    fg->exec_count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (fg->passes[i].live) ++stats.passes_submitted;
        else ++stats.passes_culled;
    }

    if (fg->desc.sched_mode != FG_SCHED_OPT) {
        for (uint32_t i = 0; i < n; ++i)
            if (fg->passes[i].live) fg->exec_order[fg->exec_count++] = i;
    } else {
        uint8_t  *adj       = calloc((size_t)n * n, 1u);
        uint32_t *indeg     = calloc(n, sizeof *indeg);
        uint32_t *crit_lvl  = calloc(n, sizeof *crit_lvl);
        bool     *scheduled = calloc(n, sizeof *scheduled);
        MU_ASSERT(adj && indeg && crit_lvl && scheduled);

        for (uint32_t u = 0; u < n; ++u) {
            if (!fg->passes[u].live) continue;
            const FgPassDesc *du = &fg->passes[u].desc;
            for (uint32_t v = u + 1u; v < n; ++v) {
                if (!fg->passes[v].live) continue;
                const FgPassDesc *dv = &fg->passes[v].desc;
                bool dep = (du->has_side_effects && dv->has_side_effects);
                for (uint32_t iu = 0; iu < fg->image_count && !dep; ++iu) {
                    uint32_t tm = slot_mips(&fg->images[iu]);
                    for (uint32_t m = 0; m < tm && !dep; ++m) {
                        bool wu = false, wv = false;
                        if (pass_touches_mip(du, iu + 1u, tm, m, &wu) &&
                            pass_touches_mip(dv, iu + 1u, tm, m, &wv) && (wu || wv))
                            dep = true;
                    }
                }
                for (uint32_t bu = 0; bu < du->buffer_count && !dep; ++bu) {
                    uint32_t bid = du->buffers[bu].buffer.index;
                    bool wu = du->buffers[bu].access == FG_WRITE_STORAGE || du->buffers[bu].access == FG_RW_STORAGE || du->buffers[bu].access == FG_WRITE_XFER;
                    for (uint32_t bv = 0; bv < dv->buffer_count; ++bv) {
                        if (dv->buffers[bv].buffer.index != bid) continue;
                        bool wv = dv->buffers[bv].access == FG_WRITE_STORAGE || dv->buffers[bv].access == FG_RW_STORAGE || dv->buffers[bv].access == FG_WRITE_XFER;
                        if (wu || wv) { dep = true; break; }
                    }
                }
                if (dep) {
                    adj[(size_t)u * n + v] = 1u;
                    ++indeg[v];
                    if (crit_lvl[u] + 1u > crit_lvl[v]) crit_lvl[v] = crit_lvl[u] + 1u;
                }
            }
        }

        const FgPassDesc *prev_desc = NULL;
        uint32_t prev_raw = 0;
        for (uint32_t step = 0; step < stats.passes_submitted; ++step) {
            int32_t best = -1;
            bool best_can_fuse = false;
            for (uint32_t i = 0; i < n; ++i) {
                if (!fg->passes[i].live || scheduled[i] || indeg[i] != 0) continue;
                bool fi = prev_desc && !fg->desc.disable_subpass_fusion &&
                          can_merge_subpass(prev_desc, &fg->passes[i].desc, 1u);
                if (best < 0) { best = (int32_t)i; best_can_fuse = fi; continue; }
                /* Strongly prefer immediate subpass fusion into previous graphics pass */
                if (fi && !best_can_fuse) { best = (int32_t)i; best_can_fuse = true; continue; }
                if (!fi && best_can_fuse) continue;
                if (crit_lvl[i] < crit_lvl[best]) { best = (int32_t)i; best_can_fuse = fi; continue; }
                if (crit_lvl[i] == crit_lvl[best] && prev_desc) {
                    bool mi = fg->passes[i].desc.kind == prev_desc->kind;
                    bool mb = fg->passes[best].desc.kind == prev_desc->kind;
                    if (mi && !mb) { best = (int32_t)i; best_can_fuse = fi; }
                }
            }
            MU_ASSERT(best >= 0);
            uint32_t b = (uint32_t)best;
            scheduled[b] = true;
            if (step > 0 && b < prev_raw) ++stats.passes_reordered;
            prev_raw  = b;
            prev_desc = &fg->passes[b].desc;
            fg->exec_order[fg->exec_count++] = b;
            for (uint32_t v = b + 1u; v < n; ++v)
                if (adj[(size_t)b * n + v]) --indeg[v];
        }
        free(adj); free(indeg); free(crit_lvl); free(scheduled);
    }

    /* 2b. Subpass fusion groups (render passes), then waves of render passes: a
       render pass joins the current wave if none of its subpasses conflicts with
       a pass already in the wave. A wave's barriers are issued in one batch
       before it. Fusion is decided here so that aliasing can use waves. */
    fg->wave_count = 0;
    for (uint32_t ei = 0, wave_start = 0; ei < fg->exec_count;) {
        uint32_t orig0 = fg->exec_order[ei];
        const FgPassDesc *d = &fg->passes[orig0].desc;
        uint32_t group_end = ei + 1u, sub_count = 1u;
        fg->passes[orig0].fused = false;
        if (d->kind == PASS_GRAPHICS && !fg->desc.disable_subpass_fusion) {
            while (group_end < fg->exec_count && sub_count < MAX_SUBPASSES &&
                   can_merge_subpass(d, &fg->passes[fg->exec_order[group_end]].desc, sub_count)) {
                fg->passes[fg->exec_order[group_end]].fused = true;
                ++group_end;
                ++sub_count;
            }
        }
        bool conflict = ei == 0;
        for (uint32_t k = wave_start; k < ei && !conflict; ++k)
            for (uint32_t j = ei; j < group_end && !conflict; ++j)
                conflict = passes_conflict(fg, &fg->passes[fg->exec_order[k]].desc,
                                           &fg->passes[fg->exec_order[j]].desc);
        if (conflict) { wave_start = ei; ++fg->wave_count; }
        for (uint32_t j = ei; j < group_end; ++j)
            fg->passes[fg->exec_order[j]].wave = fg->wave_count - 1u;
        ei = group_end;
    }
    stats.waves = fg->wave_count;

    /* 3. Lifetime intervals (exec order and waves) & last reader/writer per mip */
    for (uint32_t ei = 0; ei < fg->exec_count; ++ei) {
        const FgPassDesc *d = &fg->passes[fg->exec_order[ei]].desc;
        uint32_t w = fg->passes[fg->exec_order[ei]].wave;
        for (uint32_t i = 0; i < d->color_count; ++i) {
            uint32_t idx = d->colors[i].image.index;
            if (idx && idx <= fg->image_count) {
                FgImageSlot *s = &fg->images[idx - 1u];
                s->in_use = true;
                if (ei < s->first_live_order) s->first_live_order = ei;
                if (ei > s->last_live_order)  s->last_live_order = ei;
                note_wave(s, w);
                if (d->colors[i].mip < FG_MAX_MIPS) s->last_writer_mip[d->colors[i].mip] = ei;
            }
            uint32_t ridx = d->colors[i].resolve.index;
            if (ridx && ridx <= fg->image_count) {
                FgImageSlot *s = &fg->images[ridx - 1u];
                s->in_use = true;
                if (ei < s->first_live_order) s->first_live_order = ei;
                if (ei > s->last_live_order)  s->last_live_order = ei;
                note_wave(s, w);
                if (d->colors[i].mip < FG_MAX_MIPS) s->last_writer_mip[d->colors[i].mip] = ei;
            }
        }
        if (d->has_depth && d->depth.image.index && d->depth.image.index <= fg->image_count) {
            FgImageSlot *s = &fg->images[d->depth.image.index - 1u];
            s->in_use = true;
            if (ei < s->first_live_order) s->first_live_order = ei;
            if (ei > s->last_live_order)  s->last_live_order = ei;
            note_wave(s, w);
            if (d->depth.mip < FG_MAX_MIPS) {
                if (d->depth.read_only) s->last_reader_mip[d->depth.mip] = ei;
                else s->last_writer_mip[d->depth.mip] = ei;
            }
        }
        for (uint32_t i = 0; i < d->image_count; ++i) {
            uint32_t idx = d->images[i].image.index;
            if (!idx || idx > fg->image_count) continue;
            FgImageSlot *s = &fg->images[idx - 1u];
            s->in_use = true;
            if (ei < s->first_live_order) s->first_live_order = ei;
            if (ei > s->last_live_order)  s->last_live_order = ei;
            note_wave(s, w);
            uint32_t tm = slot_mips(s);
            uint32_t b, e;
            mip_span(tm, d->images[i].mip, d->images[i].mip_count, &b, &e);
            bool writes = d->images[i].access == FG_WRITE_STORAGE || d->images[i].access == FG_RW_STORAGE || d->images[i].access == FG_WRITE_XFER;
            for (uint32_t m = b; m < e; ++m) {
                if (writes) s->last_writer_mip[m] = ei;
                else s->last_reader_mip[m] = ei;
            }
        }
    }

    /* 4. Pack aliased transients into GpuAliasHeap(s) & bind to reserved Image handles */
    if (!pack_aliased_transients(fg, &stats)) return false;

    /* 5. Group fused TBDR subpasses & compute Read Access Groups + Sync2 barriers */
    fg->cgroup_count = 0;
    if (fg->exec_count > fg->cgroup_cap) {
        fg->cgroup_cap = fg->exec_count;
        fg->cgroups = realloc(fg->cgroups, fg->cgroup_cap * sizeof *fg->cgroups);
        MU_ASSERT(fg->cgroups);
    }

    fg->ibar_count = 0;
    fg->bbar_count = 0;
    for (uint32_t ei = 0; ei < fg->exec_count; ++ei) {
        uint32_t orig0 = fg->exec_order[ei];
        const FgPassDesc *d = &fg->passes[orig0].desc;

        FgCompiledSubgroup *cg = &fg->cgroups[fg->cgroup_count++];
        memset(cg, 0, sizeof *cg);
        cg->wave          = fg->passes[orig0].wave;
        cg->img_bar_first = fg->ibar_count;
        cg->buf_bar_first = fg->bbar_count;
        cg->kind         = d->kind;
        cg->name         = d->name;
        cg->compute_pipe = d->pipe;
        cg->width        = d->width;
        cg->height       = d->height;
        cg->pass_indices[0] = orig0;
        cg->sub_count    = 1u;

        /* the groups decided in step 2b */
        while (ei + 1u < fg->exec_count && fg->passes[fg->exec_order[ei + 1u]].fused) {
            cg->pass_indices[cg->sub_count++] = fg->exec_order[ei + 1u];
            ++ei;
            ++stats.subpasses_merged;
        }

        uint32_t first_sub_ei = ei - (cg->sub_count - 1u);
        for (uint32_t si = first_sub_ei; si <= ei; ++si) {
            for (uint32_t i = 0; i < fg->image_count; ++i) {
                FgImageSlot *s = &fg->images[i];
                if (!s->imported && s->in_use && s->first_live_order == si)
                    apply_heap_alias_hazards(fg, s, s->first_wave);
            }
        }

        for (uint32_t s = 0; s < cg->sub_count; ++s) {
            uint32_t sub_ei = first_sub_ei + s;
            const FgPassDesc *sd = &fg->passes[cg->pass_indices[s]].desc;
            for (uint32_t i = 0; i < sd->buffer_count; ++i) {
                FgBufferSlot *bs = &fg->buffers[sd->buffers[i].buffer.index - 1u];
                VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
                map_buffer_access(sd->buffers[i].access, sd->buffers[i].stages, sd->kind, &ns, &na, &nw);
                if (!nw && bs->cur_write)
                    buffer_read_group_union(fg, sub_ei, sd->buffers[i].buffer.index, &ns, &na);
                if (bs->cur_write || nw || (!nw && ((bs->cur_stage & ns) != ns || (bs->cur_access & na) != na))) {
                    if (fg->bbar_count == fg->bbar_cap) {
                        fg->bbar_cap = fg->bbar_cap ? fg->bbar_cap * 2u : 64u;
                        fg->bbars = realloc(fg->bbars, fg->bbar_cap * sizeof *fg->bbars);
                        MU_ASSERT(fg->bbars);
                    }
                    ++cg->buf_bar_count;
                    fg->bbars[fg->bbar_count++] = (FgCompiledBufBar){
                        .fg_buffer_idx = sd->buffers[i].buffer.index,
                        .bar = {
                            .buffer     = bs->handle,
                            .src_stage  = bs->cur_stage,
                            .dst_stage  = ns,
                            .src_access = bs->cur_write ? bs->cur_access : 0,
                            .dst_access = (bs->cur_write || !nw) ? na : 0
                        }
                    };
                }
                bs->cur_stage  = nw ? ns : (bs->cur_stage | ns);
                bs->cur_access = nw ? na : (bs->cur_access | na);
                bs->cur_write  = nw;
            }

            for (uint32_t i = 0; i < sd->image_count; ++i) {
                FgImageUse u = sd->images[i];
                if (u.access == FG_READ_TILE_INPUT) continue;
                if (!u.image.index || u.image.index > fg->image_count) continue;
                FgImageSlot *is = &fg->images[u.image.index - 1u];
                VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
                map_image_access(u.access, u.stages, sd->kind, is->is_depth, &nl, &ns, &na, &nw);
                uint32_t tm = slot_mips(is);
                uint32_t b, e;
                mip_span(tm, u.mip, u.mip_count, &b, &e);
                for (uint32_t m = b; m < e; ++m) {
                    VkPipelineStageFlags2 us = ns; VkAccessFlags2 ua = na; bool ur = u.by_region;
                    if (!nw) read_group_union(fg, sub_ei, u.image.index, m, nl, &us, &ua, &ur);
                    append_img_barrier(fg, cg, u.image.index, is, m, m + 1u,
                                       u.layer, u.layer_count, nl, us, ua, nw, false, ur, sub_ei, sd->name, &stats);
                }
            }
        }

        if (d->kind == PASS_GRAPHICS) {
            if (cg->sub_count > 1u) {
                for (uint32_t s = 0; s < cg->sub_count; ++s) {
                    const FgPassDesc *sd = &fg->passes[cg->pass_indices[s]].desc;
                    uint8_t input_mask = 0, write_mask = 0;
                    for (uint32_t u = 0; u < sd->image_count; ++u) {
                        if (sd->images[u].access != FG_READ_TILE_INPUT) continue;
                        uint32_t tidx = sd->images[u].image.index;
                        for (uint32_t c = 0; c < sd->color_count; ++c)
                            if (sd->colors[c].image.index == tidx) input_mask |= (uint8_t)(1u << c);
                        if (sd->has_depth && sd->depth.image.index == tidx) input_mask |= 0x80u;
                    }
                    for (uint32_t c = 0; c < sd->color_count; ++c)
                        if (!(input_mask & (1u << c))) write_mask |= (uint8_t)(1u << c);
                    cg->subpasses[s] = (SubpassDesc){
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
                VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
                map_image_access(FG_ATTACH_COLOR, STAGE_FRAGMENT, PASS_GRAPHICS, false, &nl, &ns, &na, &nw);
                append_img_barrier(fg, cg, a->image.index, is, mip, mip + 1u,
                                   a->layer, 1u, nl, ns, na, true, a->load != LOAD_KEEP, false, ei, d->name, &stats);

                bool needed_later = is->imported || (is->last_reader_mip[mip] > ei && is->last_reader_mip[mip] != UINT32_MAX);
                VkImageLayout final_l = (is->imported && is->last_writer_mip[mip] <= ei &&
                                         (is->last_reader_mip[mip] <= ei || is->last_reader_mip[mip] == UINT32_MAX) &&
                                         is->final_layout != VK_IMAGE_LAYOUT_UNDEFINED) ? is->final_layout : nl;
                cg->colors[i] = (FgCompiledAttach){
                    .fg_image_idx   = a->image.index,
                    .fg_resolve_idx = a->resolve.index,
                    .attach = {
                        .image          = (ImageSub){ .image = is->handle, .mip = (uint16_t)mip, .mip_count = 1u, .layer = (uint16_t)a->layer, .layer_count = 1u },
                        .resolve_mode   = a->resolve_mode,
                        .load           = a->load,
                        .store          = (needed_later || a->resolve.index) ? STORE_KEEP : STORE_DISCARD,
                        .initial_layout = nl,
                        .final_layout   = final_l
                    }
                };
                memcpy(cg->colors[i].attach.clear, a->clear, sizeof cg->colors[i].attach.clear);
                set_tracked_layout(is, mip, a->layer, final_l);

                if (a->resolve.index) {
                    FgImageSlot *rs = &fg->images[a->resolve.index - 1u];
                    append_img_barrier(fg, cg, a->resolve.index, rs, mip, mip + 1u,
                                       a->layer, 1u, nl, ns, na, true, true, false, ei, d->name, &stats);
                    VkImageLayout rfinal = (rs->imported && rs->last_writer_mip[mip] <= ei &&
                                            (rs->last_reader_mip[mip] <= ei || rs->last_reader_mip[mip] == UINT32_MAX) &&
                                            rs->final_layout != VK_IMAGE_LAYOUT_UNDEFINED) ? rs->final_layout : nl;
                    cg->colors[i].attach.resolve = SUB(rs->handle);
                    cg->colors[i].attach.store   = STORE_DISCARD;
                    cg->colors[i].attach.final_layout = rfinal;
                    set_tracked_layout(rs, mip, 0u, rfinal);
                }
            }
            cg->color_count = d->color_count;

            if (d->has_depth) {
                const FgAttach *a = &d->depth;
                FgImageSlot *ds = &fg->images[a->image.index - 1u];
                uint32_t mip = a->mip < FG_MAX_MIPS ? a->mip : 0u;
                bool ro = a->read_only;
                VkImageLayout nl; VkPipelineStageFlags2 ns; VkAccessFlags2 na; bool nw;
                map_image_access(ro ? FG_ATTACH_DEPTH_READ : FG_ATTACH_DEPTH_WRITE,
                                 STAGE_FRAGMENT, PASS_GRAPHICS, true, &nl, &ns, &na, &nw);
                append_img_barrier(fg, cg, a->image.index, ds, mip, mip + 1u,
                                   a->layer, 1u, nl, ns, na, nw, a->load != LOAD_KEEP && !ro, false, ei, d->name, &stats);
                bool needed_later = ds->imported || (ds->last_reader_mip[mip] > ei && ds->last_reader_mip[mip] != UINT32_MAX);
                cg->has_depth = true;
                cg->depth = (FgCompiledAttach){
                    .fg_image_idx = a->image.index,
                    .attach = {
                        .image          = (ImageSub){ .image = ds->handle, .mip = (uint16_t)mip, .mip_count = 1u, .layer = (uint16_t)a->layer, .layer_count = 1u },
                        .load           = a->load,
                        .store          = ro ? STORE_KEEP : (needed_later ? STORE_KEEP : STORE_DISCARD),
                        .initial_layout = nl,
                        .final_layout   = nl,
                        .read_only      = ro
                    }
                };
                memcpy(cg->depth.attach.clear, a->clear, sizeof cg->depth.attach.clear);
            }
        }

        stats.image_barriers  += cg->img_bar_count;
        stats.buffer_barriers += cg->buf_bar_count;
    }

    /* 5b. A wave's render passes are consecutive and so are their barrier
       ranges: the first render pass of the wave issues all of them at once. */
    uint32_t max_wave_img = 0, max_wave_buf = 0;
    for (uint32_t gi = 0, begin = 0; gi < fg->cgroup_count; ++gi) {
        FgCompiledSubgroup *cg = &fg->cgroups[gi];
        if (gi == 0 || cg->wave != fg->cgroups[gi - 1u].wave) {
            begin = gi;
            cg->wave_begin = true;
        }
        FgCompiledSubgroup *wb = &fg->cgroups[begin];
        wb->wave_img_count += cg->img_bar_count;
        wb->wave_buf_count += cg->buf_bar_count;
        bool wave_end = gi + 1u == fg->cgroup_count || fg->cgroups[gi + 1u].wave != cg->wave;
        if (wave_end && (wb->wave_img_count || wb->wave_buf_count)) ++stats.barrier_batches;
        max_wave_img = MU_MAX(max_wave_img, wb->wave_img_count);
        max_wave_buf = MU_MAX(max_wave_buf, wb->wave_buf_count);
    }

    /* 6. Final layout transitions for imported images not settled by render-pass finalLayout */
    fg->final_bar_count = 0;
    for (uint32_t i = 0; i < fg->image_count; ++i) {
        FgImageSlot *is = &fg->images[i];
        if (!is->imported || is->final_layout == VK_IMAGE_LAYOUT_UNDEFINED) continue;
        uint32_t tm = slot_mips(is), tl = slot_layers(is);
        for (uint32_t m = 0; m < tm; ++m)
        for (uint32_t l = 0; l < tl; ++l) {
            FgSubState *st = &is->phys.subs[m][l];
            if (st->layout == is->final_layout) continue;
            VkPipelineStageFlags2 dst_s = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
            VkAccessFlags2 dst_a = 0;
            bool dst_w = false;
            if (is->final_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
                dst_s = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
                dst_a = VK_ACCESS_2_TRANSFER_READ_BIT;
            } else if (is->final_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
                dst_s = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
                dst_a = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                dst_w = true;
            } else if (is->final_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                dst_s = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                dst_a = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            } else if (is->final_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL) {
                dst_s = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                dst_a = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
            }
            if (fg->final_bar_count == fg->final_bar_cap) {
                fg->final_bar_cap *= 2u;
                fg->final_bars = realloc(fg->final_bars, fg->final_bar_cap * sizeof *fg->final_bars);
                MU_ASSERT(fg->final_bars);
            }
            fg->final_bars[fg->final_bar_count++] = (FgCompiledImgBar){
                .fg_image_idx = i + 1u,
                .bar = {
                    .image       = is->handle,
                    .old_layout  = st->layout,
                    .new_layout  = is->final_layout,
                    .src_stage   = st->stage,
                    .dst_stage   = dst_s,
                    .src_access  = st->write ? st->access : 0,
                    .dst_access  = dst_a,
                    .mip         = m,
                    .mip_count   = 1u,
                    .layer       = slot_layers_shared(is) ? 0u : l,
                    .layer_count = slot_layers_shared(is) ? 0u : 1u /* 0 = all layers */
                }
            };
            st->layout = is->final_layout;
            st->stage  = dst_s;
            st->access = dst_a;
            st->write  = dst_w;
        }
    }
    if (fg->final_bar_count) {
        ++stats.barrier_batches;
        stats.image_barriers += fg->final_bar_count;
    }
    for (uint32_t i = 0; i < fg->image_count && i < MU_ARRAY_COUNT(fg->cached_imported_end); ++i)
        if (fg->images[i].imported)
            fg->cached_imported_end[i] = fg->images[i].phys.subs[0][0];

    /* Scratch for fg_execute, so steady-state frames do not allocate. */
    max_wave_img = MU_MAX(max_wave_img, fg->final_bar_count);
    if (max_wave_img > fg->scratch_img_cap) {
        fg->scratch_img_cap = max_wave_img;
        fg->scratch_img = realloc(fg->scratch_img, max_wave_img * sizeof *fg->scratch_img);
        MU_ASSERT(fg->scratch_img);
    }
    if (max_wave_buf > fg->scratch_buf_cap) {
        fg->scratch_buf_cap = max_wave_buf;
        fg->scratch_buf = realloc(fg->scratch_buf, max_wave_buf * sizeof *fg->scratch_buf);
        MU_ASSERT(fg->scratch_buf);
    }

    fg->cached_plan_hash   = plan_hash;
    fg->cached_exec_count  = fg->exec_count;
    fg->cached_group_count = fg->cgroup_count;
    fg->has_cached_plan    = true;
    fg->last_stats         = stats;
    fg->compiled           = true;
    return true;
}

bool fg_execute(Fg *fg, FgStats *out_stats) {
    MU_ASSERT(fg);
    if (!fg_compile(fg)) return false;
    if (!fg->cgroup_count) {
        if (out_stats) *out_stats = fg->last_stats;
        return true;
    }

    GpuCmd *cmd = gpu_cmd_begin(fg->gpu);
    if (!cmd) return false;

    for (uint32_t gi = 0; gi < fg->cgroup_count; ++gi) {
        const FgCompiledSubgroup *cg = &fg->cgroups[gi];
        Pass *rp = NULL;

        /* One batch per wave: every barrier of every render pass in the wave,
           before its first render pass. The pass descriptors carry none. */
        if (cg->wave_begin && (cg->wave_img_count || cg->wave_buf_count)) {
            for (uint32_t i = 0; i < cg->wave_img_count; ++i) {
                const FgCompiledImgBar *cb = &fg->ibars[cg->img_bar_first + i];
                fg->scratch_img[i] = cb->bar;
                fg->scratch_img[i].image = fg->images[cb->fg_image_idx - 1u].handle;
            }
            for (uint32_t i = 0; i < cg->wave_buf_count; ++i) {
                const FgCompiledBufBar *cb = &fg->bbars[cg->buf_bar_first + i];
                fg->scratch_buf[i] = cb->bar;
                fg->scratch_buf[i].buffer = fg->buffers[cb->fg_buffer_idx - 1u].handle;
            }
            gpu_cmd_barriers(cmd, fg->scratch_img, cg->wave_img_count, fg->scratch_buf, cg->wave_buf_count);
        }

        if (cg->kind == PASS_GRAPHICS) {
            const FgPassDesc *first_d = &fg->passes[cg->pass_indices[0]].desc;
            GpuGraphicsPass gp = {
                .name = cg->name, .pipe = first_d->pipe, .state = first_d->state,
                .width = cg->width, .height = cg->height,
                .color_count = cg->color_count, .has_depth = cg->has_depth,
                .subpass_count = cg->sub_count > 1u ? cg->sub_count : 0u,
                .view_mask = cg->view_mask
            };
            if (cg->sub_count > 1u)
                memcpy(gp.subpasses, cg->subpasses, cg->sub_count * sizeof cg->subpasses[0]);
            for (uint32_t i = 0; i < cg->color_count; ++i) {
                gp.colors[i] = cg->colors[i].attach;
                gp.colors[i].image.image = fg->images[cg->colors[i].fg_image_idx - 1u].handle;
                if (cg->colors[i].fg_resolve_idx)
                    gp.colors[i].resolve.image = fg->images[cg->colors[i].fg_resolve_idx - 1u].handle;
            }
            if (cg->has_depth) {
                gp.depth = cg->depth.attach;
                gp.depth.image.image = fg->images[cg->depth.fg_image_idx - 1u].handle;
            }
            rp = gpu_pass_graphics(cmd, &gp);
            if (!rp) return false;
            for (uint32_t s = 0; s < cg->sub_count; ++s) {
                if (s > 0) next_subpass(rp);
                const FgPassNode *pn = &fg->passes[cg->pass_indices[s]];
                const FgPassDesc *sd = &pn->desc;
                for (uint32_t ci = 0; ci < pn->cmd_count; ++ci)
                    pass_replay_cmd(rp, &fg->cmds[pn->cmd_offset + ci]);
                if (sd->record) sd->record(rp, sd->user);
            }
            pass_end(rp);
        } else {
            const FgPassNode *pn = &fg->passes[cg->pass_indices[0]];
            const FgPassDesc *sd = &pn->desc;
            rp = gpu_pass_compute(cmd, &(GpuComputePass){ .name = cg->name, .pipe = cg->compute_pipe });
            if (!rp) return false;
            for (uint32_t ci = 0; ci < pn->cmd_count; ++ci)
                pass_replay_cmd(rp, &fg->cmds[pn->cmd_offset + ci]);
            if (sd->record) sd->record(rp, sd->user);
            pass_end(rp);
        }
    }

    /* Through the HAL like every other barrier: right aspect for depth/stencil
       formats, exact layers, no allocation. */
    if (fg->final_bar_count) {
        for (uint32_t i = 0; i < fg->final_bar_count; ++i) {
            fg->scratch_img[i] = fg->final_bars[i].bar;
            fg->scratch_img[i].image = fg->images[fg->final_bars[i].fg_image_idx - 1u].handle;
        }
        gpu_cmd_barriers(cmd, fg->scratch_img, fg->final_bar_count, NULL, 0);
    }

    bool ok = gpu_cmd_end_and_submit(fg->gpu, cmd);
    if (ok) {
        for (uint32_t i = 0; i < fg->image_count; ++i) {
            FgImageSlot *is = &fg->images[i];
            if (!is->imported) continue;
            const FgSubState *st = &is->phys.subs[0][0];
            VkImageLayout layout = is->final_layout != VK_IMAGE_LAYOUT_UNDEFINED ? is->final_layout : st->layout;
            if (layout != VK_IMAGE_LAYOUT_UNDEFINED) {
                gpu_mark_image_layout(fg->gpu, is->handle, layout, st->stage, st->write ? st->access : 0);
            }
        }
    }
    if (out_stats) *out_stats = fg->last_stats;
    return ok;
}

const FgStats *fg_plan_stats(const Fg *fg) {
    return fg ? &fg->last_stats : NULL;
}

void fg_dump_plan(const Fg *fg, FILE *out) {
    if (!fg) return;
    if (!out) out = stdout;
    const FgStats *st = &fg->last_stats;
    double saved_pct = st->transient_unaliased_bytes
        ? 100.0 * (1.0 - (double)st->transient_aliased_bytes / (double)st->transient_unaliased_bytes)
        : 0.0;
    fprintf(out, "fg_mobile plan  submitted=%u culled=%u reordered=%u merged=%u waves=%u batches=%u img_bars=%u buf_bars=%u rar_skip=%u heaps=%u unaliased=%lluB aliased=%lluB (saved %.1f%%) cache=%s\n",
            st->passes_submitted, st->passes_culled, st->passes_reordered, st->subpasses_merged, st->waves,
            st->barrier_batches, st->image_barriers, st->buffer_barriers,
            st->rar_barriers_skipped, st->alias_heaps,
            (unsigned long long)st->transient_unaliased_bytes,
            (unsigned long long)st->transient_aliased_bytes,
            saved_pct, st->plan_cache_hit ? "HIT" : "MISS");
    for (uint32_t gi = 0; gi < fg->cgroup_count; ++gi) {
        const FgCompiledSubgroup *cg = &fg->cgroups[gi];
        fprintf(out, "  rp[%u] wave %u%s %-20s kind=%s subpasses=%u img_bars=%u buf_bars=%u\n",
                gi, cg->wave, cg->wave_begin ? "*" : " ", cg->name ? cg->name : "<unnamed>",
                cg->kind == PASS_COMPUTE ? "COMPUTE" : "GRAPHICS",
                cg->sub_count, cg->img_bar_count, cg->buf_bar_count);
    }
    for (uint32_t bi = 0; bi < fg->blame_count; ++bi) {
        const FgBlame *bl = &fg->blames[bi];
        fprintf(out, "  blame [%u:%-16s] %-10s hazard=%-6s layout=%d->%d src=0x%llx dst=0x%llx%s\n",
                bl->exec_idx, bl->pass, bl->resource, bl->hazard,
                (int)bl->old_layout, (int)bl->new_layout,
                (unsigned long long)bl->src_stage, (unsigned long long)bl->dst_stage,
                bl->by_region ? " [BY_REGION]" : "");
    }
}

void fg_dump_json(const Fg *fg, const char *path) {
    if (!fg || !path) return;
    FILE *f = fopen(path, "w");
    if (!f) return;
    const FgStats *st = &fg->last_stats;
    fprintf(f, "{\n  \"passes_submitted\": %u, \"passes_culled\": %u, \"passes_reordered\": %u, \"subpasses_merged\": %u,\n",
            st->passes_submitted, st->passes_culled, st->passes_reordered, st->subpasses_merged);
    fprintf(f, "  \"waves\": %u, \"barrier_batches\": %u, \"image_barriers\": %u, \"buffer_barriers\": %u,\n",
            st->waves, st->barrier_batches, st->image_barriers, st->buffer_barriers);
    fprintf(f, "  \"rar_barriers_skipped\": %u, \"alias_heaps\": %u,\n",
            st->rar_barriers_skipped, st->alias_heaps);
    fprintf(f, "  \"transient_unaliased_bytes\": %llu, \"transient_aliased_bytes\": %llu,\n",
            (unsigned long long)st->transient_unaliased_bytes,
            (unsigned long long)st->transient_aliased_bytes);
    fprintf(f, "  \"plan_cache_hit\": %s,\n  \"render_passes\": [\n",
            st->plan_cache_hit ? "true" : "false");
    for (uint32_t gi = 0; gi < fg->cgroup_count; ++gi) {
        const FgCompiledSubgroup *cg = &fg->cgroups[gi];
        fprintf(f, "    {\"rp\": %u, \"wave\": %u, \"name\": \"%s\", \"kind\": \"%s\", \"subpasses\": %u, \"img_barriers\": %u, \"buf_barriers\": %u}%s\n",
                gi, cg->wave, cg->name ? cg->name : "unnamed",
                cg->kind == PASS_COMPUTE ? "COMPUTE" : "GRAPHICS",
                cg->sub_count, cg->img_bar_count, cg->buf_bar_count,
                (gi + 1u < fg->cgroup_count) ? "," : "");
    }
    fprintf(f, "  ]\n}\n");
    fclose(f);
}

static void emit_sub(FILE *f, const char *field, uint32_t fg_idx, const ImageSub *s) {
    fprintf(f, " .%s = { .image = imgs[%u], .mip = %u, .mip_count = %u, .layer = %u, .layer_count = %u, .stencil_only = %s },",
            field, fg_idx - 1u, s->mip, s->mip_count, s->layer, s->layer_count, s->stencil_only ? "true" : "false");
}

static void emit_attach(FILE *f, const char *field, int index, const GpuRenderPassAttach *a,
                        uint32_t fg_idx, uint32_t fg_resolve_idx) {
    if (index >= 0) fprintf(f, "            .%s[%d] = {", field, index);
    else            fprintf(f, "            .%s = {", field);
    emit_sub(f, "image", fg_idx, &a->image);
    if (fg_resolve_idx) {
        emit_sub(f, "resolve", fg_resolve_idx, &a->resolve);
        fprintf(f, " .resolve_mode = (ResolveMode)%d,", (int)a->resolve_mode);
    }
    fprintf(f, "\n                .load = (VmLoad)%d, .store = (VmStore)%d, .initial_layout = (VkImageLayout)%d,"
               " .final_layout = (VkImageLayout)%d, .clear = { %ff, %ff, %ff, %ff }, .read_only = %s },\n",
            (int)a->load, (int)a->store, (int)a->initial_layout, (int)a->final_layout,
            (double)a->clear[0], (double)a->clear[1], (double)a->clear[2], (double)a->clear[3],
            a->read_only ? "true" : "false");
}

static void emit_barrier_batch(FILE *f, const Fg *fg, const FgCompiledImgBar *ibars, uint32_t ni,
                               const FgCompiledBufBar *bbars, uint32_t nb) {
    fprintf(f, "    gpu_cmd_barriers(cmd,\n");
    if (ni) {
        fprintf(f, "        (GpuImgBarrier[]){\n");
        for (uint32_t i = 0; i < ni; ++i) {
            const GpuImgBarrier *b = &ibars[i].bar;
            fprintf(f, "            { .image = imgs[%u], .old_layout = (VkImageLayout)%d, .new_layout = (VkImageLayout)%d,"
                       " .src_stage = 0x%llxULL, .src_access = 0x%llxULL, .dst_stage = 0x%llxULL, .dst_access = 0x%llxULL,"
                       " .mip = %u, .mip_count = %u, .layer = %u, .layer_count = %u, .by_region = %s },\n",
                    ibars[i].fg_image_idx - 1u, (int)b->old_layout, (int)b->new_layout,
                    (unsigned long long)b->src_stage, (unsigned long long)b->src_access,
                    (unsigned long long)b->dst_stage, (unsigned long long)b->dst_access,
                    b->mip, b->mip_count, b->layer, b->layer_count, b->by_region ? "true" : "false");
        }
        fprintf(f, "        }, %u,\n", ni);
    } else {
        fprintf(f, "        NULL, 0,\n");
    }
    if (nb) {
        fprintf(f, "        (GpuBufBarrier[]){\n");
        for (uint32_t i = 0; i < nb; ++i)
            fprintf(f, "            { .buffer = bufs[%u], .src_stage = 0x%llxULL, .src_access = 0x%llxULL,"
                       " .dst_stage = 0x%llxULL, .dst_access = 0x%llxULL },\n",
                    bbars[i].fg_buffer_idx - 1u,
                    (unsigned long long)bbars[i].bar.src_stage, (unsigned long long)bbars[i].bar.src_access,
                    (unsigned long long)bbars[i].bar.dst_stage, (unsigned long long)bbars[i].bar.dst_access);
        fprintf(f, "        }, %u);\n", nb);
    } else {
        fprintf(f, "        NULL, 0);\n");
    }
    (void)fg;
}

void fg_emit_c(const Fg *fg, const char *path) {
    if (!fg || !path) return;
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "/* Generated by fg_emit_c (mobile, direct descriptor slots, TBDR subpasses) */\n");
    fprintf(f, "static void render_frame_mobile_manual(Gpu *g, const Image *imgs, const Buffer *bufs, const Pipe *pipes) {\n");
    fprintf(f, "    GpuCmd *cmd = gpu_cmd_begin(g);\n");
    for (uint32_t gi = 0; gi < fg->cgroup_count; ++gi) {
        const FgCompiledSubgroup *cg = &fg->cgroups[gi];
        if (cg->wave_begin && (cg->wave_img_count || cg->wave_buf_count)) {
            fprintf(f, "    /* wave %u */\n", cg->wave);
            emit_barrier_batch(f, fg, &fg->ibars[cg->img_bar_first], cg->wave_img_count,
                               &fg->bbars[cg->buf_bar_first], cg->wave_buf_count);
        }
        fprintf(f, "    {\n        Pass *p = %s(cmd, &(%s){\n",
                cg->kind == PASS_COMPUTE ? "gpu_pass_compute" : "gpu_pass_graphics",
                cg->kind == PASS_COMPUTE ? "GpuComputePass" : "GpuGraphicsPass");
        fprintf(f, "            .name = \"%s\", .pipe = pipes[%u], /* pipes[] indexed by submit order */\n",
                cg->name ? cg->name : "pass", cg->pass_indices[0]);
        if (cg->kind == PASS_GRAPHICS) {
            fprintf(f, "            .width = %u, .height = %u,\n", cg->width, cg->height);
            fprintf(f, "            .color_count = %u, .subpass_count = %u,\n", cg->color_count, cg->sub_count > 1u ? cg->sub_count : 0u);
            for (uint32_t i = 0; i < cg->color_count; ++i)
                emit_attach(f, "colors", (int)i, &cg->colors[i].attach, cg->colors[i].fg_image_idx, cg->colors[i].fg_resolve_idx);
            if (cg->has_depth) {
                fprintf(f, "            .has_depth = true,\n");
                emit_attach(f, "depth", -1, &cg->depth.attach, cg->depth.fg_image_idx, 0);
            }
            if (cg->sub_count > 1u)
                for (uint32_t s = 0; s < cg->sub_count; ++s)
                    fprintf(f, "            .subpasses[%u] = { .pipe = pipes[%u], .color_write_mask = 0x%02x, .input_attach_mask = 0x%02x, .depth_read_only = %s },\n",
                            s, cg->pass_indices[s], cg->subpasses[s].color_write_mask, cg->subpasses[s].input_attach_mask,
                            cg->subpasses[s].depth_read_only ? "true" : "false");
        }
        fprintf(f, "        });\n        /* replay %u subpass(es) with bind_sampled_image / bind_tile_input */\n        pass_end(p);\n    }\n",
                cg->sub_count);
    }
    if (fg->final_bar_count) {
        fprintf(f, "    /* final transitions */\n");
        emit_barrier_batch(f, fg, fg->final_bars, fg->final_bar_count, NULL, 0);
    }
    fprintf(f, "    gpu_cmd_end_and_submit(g, cmd);\n}\n");
    fclose(f);
}
