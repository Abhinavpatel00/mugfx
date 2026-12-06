#pragma once

// fg_mobile.h -- zero-bindless, TBDR-aware frame graph over vk_mobile.h.
//
// Design:
//   - No bindless descriptor arrays needed on mobile: `fg_image(fg, h)` returns a
//     valid `Image` handle immediately during inline `fg_pass()` recording for use
//     with `bind_sampled_image`, `bind_storage_image`, and `bind_tile_input`.
//   - Automatic TBDR subpass fusion via `FG_READ_TILE_INPUT` (`fg_use_tile_input`)
//   - 3 schedule modes: `FG_SCHED_DECLARED`, `FG_SCHED_OPT`, `FG_SCHED_EXPLICIT`
//   - Dead-pass culling, dead-attachment `STORE_DISCARD`, Read Access Groups,
//     per-mip Sync2/1.1 barriers, cross-format `VkDeviceMemory` aliasing (`GpuAliasHeap`)
//     with `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` on discardable tile intermediates
//   - Steady-state structural plan caching (0 allocations on steady-state frames)
//   - Barrier blame (`fg_dump_plan`, `fg_dump_json`) + C99 manual HAL codegen (`fg_emit_c`)

#include "vk_mobile.h"
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Fg Fg;
typedef Fg FrameGraph;

typedef struct FgImage  { uint32_t index; } FgImage;
typedef struct FgBuffer { uint32_t index; } FgBuffer;

#define FG_IMAGE_NIL  ((FgImage){0})
#define FG_BUFFER_NIL ((FgBuffer){0})

typedef enum FgAccess {
    FG_READ_SAMPLED = 1,
    FG_READ_STORAGE,
    FG_WRITE_STORAGE,
    FG_RW_STORAGE,
    FG_READ_UNIFORM,
    FG_READ_VERTEX,
    FG_READ_INDEX,
    FG_READ_INDIRECT,
    FG_READ_XFER,
    FG_WRITE_XFER,
    FG_ATTACH_COLOR,
    FG_ATTACH_DEPTH_WRITE,
    FG_ATTACH_DEPTH_READ,
    FG_READ_TILE_INPUT,
    FG_READ_INPUT_ATTACH = FG_READ_TILE_INPUT
} FgAccess;

typedef enum FgSchedMode {
    FG_SCHED_DECLARED = 0, // user FIFO order + dead pass culling + subpass fusion + barriers + aliasing
    FG_SCHED_OPT      = 1, // dead pass culling + critical-path/fusion reorder + barriers + aliasing
    FG_SCHED_EXPLICIT = 2  // exact user passes & order (no culling/reordering) + barriers + aliasing
} FgSchedMode;

typedef struct FgDesc {
    const char *name;
    FgSchedMode sched_mode;
    bool        disable_aliasing;
    bool        disable_subpass_fusion;
} FgDesc;

typedef struct FgImageUse {
    FgImage    image;
    FgAccess   access;
    StageFlags stages;
    uint32_t   mip, mip_count, layer, layer_count; // 0 = mip 0 / remaining
    bool       by_region; // sets VK_DEPENDENCY_BY_REGION_BIT
} FgImageUse;

typedef struct FgBufferUse {
    FgBuffer   buffer;
    FgAccess   access;
    StageFlags stages;
} FgBufferUse;

typedef struct FgAttach {
    FgImage     image;
    FgImage     resolve;
    ResolveMode resolve_mode;
    VmLoad      load;
    float       clear[4];
    bool        read_only;
    uint32_t    mip, layer;
} FgAttach;

typedef void (*FgRecordFn)(Pass *p, void *user);

typedef struct FgPassDesc {
    const char *name;
    PassKind    kind;          // 0 = PASS_GRAPHICS; auto-inferred PASS_COMPUTE if compute pipe set
    Pipe        pipe;
    DrawState   state;         // optional; {0} keeps pipeline's static state
    uint32_t    width, height; // 0 = inferred from first attachment
    FgAttach    colors[MAX_COLOR_ATTACHMENTS];
    uint32_t    color_count;   // 0 = auto-count non-nil colors[]
    FgAttach    depth;
    bool        has_depth;     // auto-set if depth.image is non-nil
    FgImageUse  images[MAX_IMAGE_USES];
    uint32_t    image_count;   // 0 = auto-count non-nil images[]
    FgBufferUse buffers[MAX_BUFFER_USES];
    uint32_t    buffer_count;  // 0 = auto-count non-nil buffers[]
    FgRecordFn  record;        // optional callback alternative to fg_pass / pass_end
    void       *user;
    bool        has_side_effects;
} FgPassDesc;

typedef struct FgStats {
    uint32_t passes_submitted;
    uint32_t passes_culled;
    uint32_t passes_reordered;
    uint32_t subpasses_merged;
    uint32_t waves;           // groups of render passes that run with no barrier between them
    uint32_t barrier_batches; // one per wave that needs barriers, plus the final transitions
    uint32_t image_barriers;
    uint32_t buffer_barriers;
    uint32_t rar_barriers_skipped;
    uint32_t transient_allocations;
    uint32_t transient_reuses;
    uint32_t alias_heaps;
    uint64_t transient_unaliased_bytes;
    uint64_t transient_aliased_bytes;
    bool     plan_cache_hit;
} FgStats;

Fg  *fg_create(Gpu *g);
void fg_destroy(Fg *fg);

void     fg_begin(Fg *fg);
void     fg_begin_desc(Fg *fg, const FgDesc *desc);
FgImage  fg_import_image(Fg *fg, Image img, VkImageLayout initial_layout,
                         VkImageLayout final_layout, bool is_depth);
FgImage  fg_transient_image(Fg *fg, const ImageDesc *desc);
FgBuffer fg_import_buffer(Fg *fg, Buffer buf, VkPipelineStageFlags2 initial_stage,
                          VkAccessFlags2 initial_access);

static inline FgImage fg_import(Fg *fg, Image img, VkImageLayout init_l, VkImageLayout final_l, bool is_depth) {
    return fg_import_image(fg, img, init_l, final_l, is_depth);
}
static inline FgImage fg_transient(Fg *fg, const ImageDesc *desc) {
    return fg_transient_image(fg, desc);
}
static inline FgImage fg_import_color(Fg *fg, Image img, VkImageLayout init_l, VkImageLayout final_l) {
    return fg_import_image(fg, img, init_l, final_l, false);
}
static inline FgImage fg_import_depth(Fg *fg, Image img, VkImageLayout init_l, VkImageLayout final_l) {
    return fg_import_image(fg, img, init_l, final_l, true);
}
static inline FgImage fg_import_history(Fg *fg, Image img) {
    return fg_import_image(fg, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
}
static inline FgImage fg_import_swapchain(Fg *fg, Image img) {
    return fg_import_image(fg, img, VK_IMAGE_LAYOUT_UNDEFINED,
                           VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, false);
}

// Resolves valid Image / Buffer handles IMMEDIATELY (usable directly with
// bind_sampled_image, bind_storage_image, bind_tile_input — zero bindless!).
Image  fg_image(const Fg *fg, FgImage img);
Buffer fg_buffer(const Fg *fg, FgBuffer buf);
static inline Image  fg_image_handle(const Fg *fg, FgImage img) { return fg_image(fg, img); }
static inline Buffer fg_buffer_handle(const Fg *fg, FgBuffer buf) { return fg_buffer(fg, buf); }

// Inline 1-loop recording: open with fg_pass(), close with universal pass_end(p)
Pass *fg_pass(Fg *fg, const FgPassDesc *desc);
static inline Pass *fg_begin_pass(Fg *fg, const FgPassDesc *desc) { return fg_pass(fg, desc); }
static inline void  fg_end_pass(Pass *p) { pass_end(p); }

// Optional callback registration
bool fg_add_pass(Fg *fg, const FgPassDesc *desc);

bool fg_compile(Fg *fg);
bool fg_execute(Fg *fg, FgStats *out_stats);
static inline bool fg_compile_and_execute(Fg *fg, FgStats *out_stats) {
    return fg_execute(fg, out_stats);
}
const FgStats *fg_plan_stats(const Fg *fg);
void fg_dump_plan(const Fg *fg, FILE *out);
void fg_dump_json(const Fg *fg, const char *path);
void fg_emit_c(const Fg *fg, const char *path);

// ============================================================
// Concise Attachment & Dependency Helpers (TBDR-ready)
// ============================================================

static inline FgAttach fg_attach_clear(FgImage img, float r, float g, float b, float a) {
    return (FgAttach){ .image = img, .load = LOAD_CLEAR, .clear = { r, g, b, a } };
}
static inline FgAttach fg_attach_write(FgImage img) {
    return (FgAttach){ .image = img, .load = LOAD_DISCARD };
}
static inline FgAttach fg_attach_load(FgImage img) {
    return (FgAttach){ .image = img, .load = LOAD_KEEP };
}
static inline FgAttach fg_attach_msaa_resolve(FgImage msaa, FgImage resolve, float r, float g, float b, float a) {
    return (FgAttach){ .image = msaa, .resolve = resolve, .resolve_mode = RESOLVE_AVERAGE,
                       .load = LOAD_CLEAR, .clear = { r, g, b, a } };
}
static inline FgAttach fg_attach_mip(FgImage img, uint32_t mip, Load load) {
    return (FgAttach){ .image = img, .load = load, .mip = mip };
}
static inline FgAttach fg_attach_depth_clear(FgImage img, float depth) {
    return (FgAttach){ .image = img, .load = LOAD_CLEAR, .clear = { depth, 0, 0, 0 } };
}
static inline FgAttach fg_attach_depth_read(FgImage img) {
    return (FgAttach){ .image = img, .load = LOAD_KEEP, .read_only = true };
}

static inline FgImageUse fg_use_sampled(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED, .stages = STAGE_FRAGMENT };
}
static inline FgImageUse fg_use_sampled_mip(FgImage img, uint32_t mip, uint32_t mip_count) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED, .stages = STAGE_FRAGMENT, .mip = mip, .mip_count = mip_count };
}
static inline FgImageUse fg_use_sampled_stages(FgImage img, StageFlags stages) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED, .stages = stages };
}
static inline FgImageUse fg_use_sampled_region(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED, .stages = STAGE_FRAGMENT, .by_region = true };
}
static inline FgImageUse fg_use_tile_input(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_READ_TILE_INPUT, .stages = STAGE_FRAGMENT };
}
static inline FgImageUse fg_use_storage(FgImage img, FgAccess acc, StageFlags stages) {
    return (FgImageUse){ .image = img, .access = acc, .stages = stages };
}
static inline FgImageUse fg_use_storage_write(FgImage img, StageFlags stages) {
    return (FgImageUse){ .image = img, .access = FG_WRITE_STORAGE, .stages = stages };
}
static inline FgImageUse fg_use_storage_read(FgImage img, StageFlags stages) {
    return (FgImageUse){ .image = img, .access = FG_READ_STORAGE, .stages = stages };
}
static inline FgImageUse fg_use_storage_rw(FgImage img, StageFlags stages) {
    return (FgImageUse){ .image = img, .access = FG_RW_STORAGE, .stages = stages };
}
static inline FgBufferUse fg_use_uniform(FgBuffer buf, StageFlags stages) {
    return (FgBufferUse){ .buffer = buf, .access = FG_READ_UNIFORM, .stages = stages };
}
static inline FgBufferUse fg_use_storage_buf(FgBuffer buf, FgAccess acc, StageFlags stages) {
    return (FgBufferUse){ .buffer = buf, .access = acc, .stages = stages };
}
static inline FgBufferUse fg_use_indirect(FgBuffer buf) {
    return (FgBufferUse){ .buffer = buf, .access = FG_READ_INDIRECT, .stages = STAGE_INDIRECT };
}

#ifdef __cplusplus
}
#endif
