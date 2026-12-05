#pragma once

// fg.h -- production frame graph compiler layered on top of desktop/vk.h.
//
// Compiles a frame's passes into a single GpuCmd with:
//   - Dead-pass culling and dead-attachment storeOp = DONT_CARE inference
//   - Exact RAW / WAR / WAW barrier tracking per mip level (execution-only WAR)
//   - Single coalesced VkDependencyInfo per pass (zero ALL_COMMANDS stalls)
//   - Cached transient image pooling with LRU idle eviction & intra-frame aliasing

#include "vk.h"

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
    FG_ATTACH_COLOR,
    FG_ATTACH_DEPTH_WRITE,
    FG_ATTACH_DEPTH_READ
} FgAccess;

typedef enum FgStageBits {
    FG_STAGE_VERTEX       = 1u << 0,
    FG_STAGE_FRAGMENT     = 1u << 1,
    FG_STAGE_COMPUTE      = 1u << 2,
    FG_STAGE_TASK         = 1u << 3,
    FG_STAGE_MESH         = 1u << 4,
    FG_STAGE_TRANSFER     = 1u << 5,
    FG_STAGE_ALL_GRAPHICS = FG_STAGE_VERTEX | FG_STAGE_FRAGMENT | FG_STAGE_TASK | FG_STAGE_MESH
} FgStageBits;

typedef uint32_t FgStageFlags;

typedef struct FgImageUse {
    FgImage      image;
    FgAccess     access;
    FgStageFlags stages;
    uint32_t     mip;
    uint32_t     mip_count;   // 0 = all remaining mips
    uint32_t     layer;
    uint32_t     layer_count; // 0 = all remaining layers
} FgImageUse;

typedef struct FgBufferUse {
    FgBuffer     buffer;
    FgAccess     access;
    FgStageFlags stages;
} FgBufferUse;

typedef struct FgAttach {
    FgImage  image;
    FgImage  resolve;
    uint8_t  resolve_mode;
    Load     load;
    float    clear[4];
    bool     read_only;
    uint32_t mip;
    uint32_t layer;
} FgAttach;

typedef void (*FgRecordFn)(Pass *p, void *user);

typedef struct FgPassDesc {
    const char *name;
    bool        graphics;
    Pipe        compute_pipe;
    uint32_t    width, height;
    FgAttach    colors[MAX_COLOR_ATTACHMENTS];
    uint32_t    color_count;
    FgAttach    depth;
    bool        has_depth;
    FgImageUse  images[MAX_IMAGE_USES];
    uint32_t    image_count;
    FgBufferUse buffers[MAX_BUFFER_USES];
    uint32_t    buffer_count;
    FgRecordFn  record;
    void       *user;
    bool        has_side_effects;
} FgPassDesc;

typedef struct FgStats {
    uint32_t passes_submitted;
    uint32_t passes_culled;
    uint32_t barrier_batches;
    uint32_t image_barriers;
    uint32_t buffer_barriers;
    uint32_t transient_allocations;
    uint32_t transient_reuses;
} FgStats;

Fg *fg_create(Gpu *g);
void fg_destroy(Fg *fg);

void fg_begin(Fg *fg);
FgImage  fg_import_image(Fg *fg, Image img, VkImageLayout initial_layout,
                         VkImageLayout final_layout, bool is_depth);
FgImage  fg_transient_image(Fg *fg, const ImageDesc *desc);
FgBuffer fg_import_buffer(Fg *fg, Buffer buf, VkPipelineStageFlags2 initial_stage,
                          VkAccessFlags2 initial_access);

// Resolve compiled handles and bindless IDs (valid inside record callbacks).
Image    fg_image_handle(const Fg *fg, FgImage img);
Buffer   fg_buffer_handle(const Fg *fg, FgBuffer buf);
uint32_t fg_sampled_id(const Fg *fg, FgImage img);
uint32_t fg_storage_id(const Fg *fg, FgImage img);

bool fg_add_pass(Fg *fg, const FgPassDesc *desc);
bool fg_compile_and_execute(Fg *fg, FgStats *out_stats);

#ifdef __cplusplus
}
#endif
