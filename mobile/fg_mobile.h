#pragma once

// fg_mobile.h -- bindful, TBDR-subpass-first, zero-bindless frame graph over vk_mobile.h.

#include "vk_mobile.h"
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Fg Fg;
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
    FG_READ_TILE_INPUT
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
    StageFlags stages; // 0 = auto-inferred from pass kind
    uint32_t   mip, mip_count, layer, layer_count;
    bool       by_region;
} FgImageUse;

typedef struct FgBufferUse {
    FgBuffer   buffer;
    FgAccess   access;
    StageFlags stages; // 0 = auto-inferred from pass kind/access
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
    PassKind    kind;          // auto-inferred from pipe when omitted; 0 = PASS_GRAPHICS
    Pipe        pipe;
    DrawState   state;         // {0} = pipe's static state
    uint32_t    width, height; // 0 = inferred from first attachment
    FgAttach    colors[MAX_COLOR_ATTACHMENTS];
    uint32_t    color_count;   // 0 = auto-count non-nil colors[]
    FgAttach    depth;
    bool        has_depth;     // auto-set if depth.image is non-nil
    FgImageUse  images[MAX_IMAGE_USES];
    uint32_t    image_count;   // 0 = auto-count non-nil images[]
    FgBufferUse buffers[MAX_BUFFER_USES];
    uint32_t    buffer_count;  // 0 = auto-count non-nil buffers[]
    FgRecordFn  record;        // optional callback alternative to FG_PASS / fg_pass
    void       *user;
    bool        has_side_effects;
} FgPassDesc;

typedef struct FgStats {
    uint32_t passes_submitted;
    uint32_t passes_culled;
    uint32_t passes_reordered;
    uint32_t subpasses_merged;
    uint32_t waves;
    uint32_t barrier_batches;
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

FgImage  fg_transient(Fg *fg, const ImageDesc *desc);
FgImage  fg_import(Fg *fg, Image img);
FgImage  fg_import_ex(Fg *fg, Image img, VkImageLayout initial_layout,
                      VkImageLayout final_layout, bool is_depth);
FgBuffer fg_import_buffer(Fg *fg, Buffer buf, VkPipelineStageFlags2 initial_stage,
                          VkAccessFlags2 initial_access);

static inline FgImage fg_rt(Fg *fg, uint32_t w, uint32_t h, Format fmt) {
    return fg_transient(fg, &(ImageDesc){ .width = w, .height = h, .format = fmt, .usage = IMG_ATTACH | IMG_SAMPLED });
}
static inline FgImage fg_rt_msaa(Fg *fg, uint32_t w, uint32_t h, Format fmt, SampleCount sc) {
    return fg_transient(fg, &(ImageDesc){ .width = w, .height = h, .format = fmt, .samples = sc, .usage = IMG_ATTACH });
}
static inline FgImage fg_tile(Fg *fg, uint32_t w, uint32_t h, Format fmt) {
    return fg_transient(fg, &(ImageDesc){ .width = w, .height = h, .format = fmt, .usage = IMG_ATTACH | IMG_INPUT_ATTACH });
}
static inline FgImage fg_depth_rt(Fg *fg, uint32_t w, uint32_t h, Format fmt) {
    return fg_transient(fg, &(ImageDesc){ .width = w, .height = h, .format = fmt, .usage = IMG_ATTACH | IMG_SAMPLED });
}
static inline FgImage fg_swapchain(Fg *fg, Image img) {
    return fg_import_ex(fg, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, false);
}
static inline FgImage fg_history(Fg *fg, Image img) {
    return fg_import_ex(fg, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
}
static inline FgBuffer fg_buf(Fg *fg, Buffer buf) {
    return fg_import_buffer(fg, buf, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0);
}

// Resolves valid Image / Buffer handles IMMEDIATELY for bindful bindings.
Image  fg_image(const Fg *fg, FgImage img);
Buffer fg_buffer(const Fg *fg, FgBuffer buf);

static inline void fg_bind_group(Pass *p, BindGroup bg, uint32_t ubo_offset) {
    bind_group(p, bg, ubo_offset);
}
static inline void fg_bind_group_offsets(Pass *p, BindGroup bg, uint32_t ssbo_offset, uint32_t ubo_offset) {
    bind_group_offsets(p, bg, ssbo_offset, ubo_offset);
}
static inline void fg_bind_tex(const Fg *fg, Pass *p, FgImage img) {
    bind_sampled_image(p, SUB(fg_image(fg, img)));
}
static inline void fg_bind_tex_at(const Fg *fg, Pass *p, uint32_t slot, FgImage img) {
    bind_sampled_image_at(p, slot, SUB(fg_image(fg, img)));
}
static inline void fg_bind_sampler_at(Pass *p, uint32_t slot, Sampler sampler) {
    bind_sampler_at(p, slot, sampler);
}
static inline void fg_bind_img(const Fg *fg, Pass *p, FgImage img) {
    bind_storage_image(p, SUB(fg_image(fg, img)));
}
static inline void fg_bind_img_at(const Fg *fg, Pass *p, uint32_t slot, FgImage img) {
    bind_storage_image_at(p, slot, SUB(fg_image(fg, img)));
}
static inline void fg_bind_tile(const Fg *fg, Pass *p, uint32_t input_slot, FgImage img) {
    bind_tile_input(p, input_slot, SUB(fg_image(fg, img)));
}

// Pass recording
Pass *fg_pass(Fg *fg, const FgPassDesc *desc);
bool  fg_add_pass(Fg *fg, const FgPassDesc *desc);

#define FG_PASS(fg_, p_, ...) \
    for (Pass *p_ = fg_pass((fg_), &(FgPassDesc){ __VA_ARGS__ }); p_; pass_end(p_), p_ = NULL)

bool fg_compile(Fg *fg);
bool fg_execute(Fg *fg, FgStats *out_stats);
const FgStats *fg_plan_stats(const Fg *fg);
void fg_dump_plan(const Fg *fg, FILE *out);
void fg_dump_json(const Fg *fg, const char *path);
void fg_emit_c(const Fg *fg, const char *path);

// TBDR-first attachments
static inline FgAttach rt_clear(FgImage img, float r, float g, float b, float a) {
    return (FgAttach){ .image = img, .load = LOAD_CLEAR, .clear = { r, g, b, a } };
}
static inline FgAttach rt_write(FgImage img) {
    return (FgAttach){ .image = img, .load = LOAD_DISCARD };
}
static inline FgAttach rt_load(FgImage img) {
    return (FgAttach){ .image = img, .load = LOAD_KEEP };
}
static inline FgAttach rt_msaa(FgImage msaa, FgImage resolve, float r, float g, float b, float a) {
    return (FgAttach){ .image = msaa, .resolve = resolve, .resolve_mode = RESOLVE_AVERAGE,
                       .load = LOAD_CLEAR, .clear = { r, g, b, a } };
}
static inline FgAttach rt_msaa_dc(FgImage msaa, FgImage resolve) {
    return (FgAttach){ .image = msaa, .resolve = resolve, .resolve_mode = RESOLVE_AVERAGE, .load = LOAD_DISCARD };
}
static inline FgAttach rt_mip(FgImage img, uint32_t mip, Load load) {
    return (FgAttach){ .image = img, .load = load, .mip = mip };
}
static inline FgAttach depth_clear(FgImage img, float depth) {
    return (FgAttach){ .image = img, .load = LOAD_CLEAR, .clear = { depth, 0, 0, 0 } };
}
static inline FgAttach depth_load(FgImage img) {
    return (FgAttach){ .image = img, .load = LOAD_KEEP };
}
static inline FgAttach depth_read(FgImage img) {
    return (FgAttach){ .image = img, .load = LOAD_KEEP, .read_only = true };
}

// Image uses (stages = 0 infers STAGE_COMPUTE for compute passes, VERTEX|FRAGMENT for graphics)
static inline FgImageUse tex(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED };
}
static inline FgImageUse tex_mip(FgImage img, uint32_t mip, uint32_t count) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED, .mip = mip, .mip_count = count };
}
static inline FgImageUse tex_stages(FgImage img, StageFlags stages) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED, .stages = stages };
}
static inline FgImageUse tex_region(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_READ_SAMPLED, .stages = STAGE_FRAGMENT, .by_region = true };
}
static inline FgImageUse tile_in(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_READ_TILE_INPUT, .stages = STAGE_FRAGMENT };
}
static inline FgImageUse img_r(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_READ_STORAGE };
}
static inline FgImageUse img_w(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_WRITE_STORAGE };
}
static inline FgImageUse img_rw(FgImage img) {
    return (FgImageUse){ .image = img, .access = FG_RW_STORAGE };
}
static inline FgImageUse img_use(FgImage img, FgAccess acc, StageFlags stages) {
    return (FgImageUse){ .image = img, .access = acc, .stages = stages };
}

// Buffer uses
static inline FgBufferUse ubo(FgBuffer buf) {
    return (FgBufferUse){ .buffer = buf, .access = FG_READ_UNIFORM };
}
static inline FgBufferUse ubo_stages(FgBuffer buf, StageFlags stages) {
    return (FgBufferUse){ .buffer = buf, .access = FG_READ_UNIFORM, .stages = stages };
}
static inline FgBufferUse ssbo_r(FgBuffer buf) {
    return (FgBufferUse){ .buffer = buf, .access = FG_READ_STORAGE };
}
static inline FgBufferUse ssbo_w(FgBuffer buf) {
    return (FgBufferUse){ .buffer = buf, .access = FG_WRITE_STORAGE };
}
static inline FgBufferUse ssbo_rw(FgBuffer buf) {
    return (FgBufferUse){ .buffer = buf, .access = FG_RW_STORAGE };
}
static inline FgBufferUse ssbo_use(FgBuffer buf, FgAccess acc, StageFlags stages) {
    return (FgBufferUse){ .buffer = buf, .access = acc, .stages = stages };
}
static inline FgBufferUse indirect_buf(FgBuffer buf) {
    return (FgBufferUse){ .buffer = buf, .access = FG_READ_INDIRECT, .stages = STAGE_INDIRECT };
}

#ifdef __cplusplus
}
#endif
