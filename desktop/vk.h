
#ifndef MU_VK_H
#define MU_VK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

// ============================================================
// 1. CONFIGURATION
// ============================================================

#define MAX_FRAMES_IN_FLIGHT 3
#define MAX_COLOR_ATTACHMENTS 8
#define MAX_IMAGE_USES       16
#define MAX_BUFFER_USES      16
#define MAX_PASSES           64
#define MAX_PROFILE_SCOPES   64
#define MAX_PUSH_CONSTANTS   256
#define MAX_BINDLESS_TEXTURES 65536
#define MAX_BINDLESS_SAMPLERS 256
#define MAX_BINDLESS_STORAGE 16384
#define MAX_MIPS             13
#define MAX_PIPELINES        256

#define PUSH_ALIGN 16

#ifndef ALIGNAS
    #define ALIGNAS(x) __attribute__((aligned(x)))
#endif

// Attach an arbitrary object to a command.
typedef struct DataSpan {
    const void *data;
    uint32_t size;
} DataSpan;

#define BYTE_SPAN(x) ((DataSpan){ &(x), (uint32_t)sizeof(x) })
#define SPAN_NIL     ((DataSpan){ NULL, 0 })

// ============================================================
// 2. HANDLES
// ============================================================

typedef struct Gpu       Gpu;
typedef struct Pass      Pass;
typedef struct Upload    Upload;
typedef struct Readback  Readback;

typedef struct Buffer {    uint32_t index, gen; } Buffer;

typedef struct Image {    uint32_t index, gen;} Image;

typedef struct Sampler {    uint32_t index, gen;} Sampler;

typedef struct Pipe {    uint32_t index, gen;} Pipe;

#define HANDLE_NIL(T) ((T){0, 0})

#define BUFFER_NIL  HANDLE_NIL(Buffer)
#define IMAGE_NIL   HANDLE_NIL(Image)
#define SAMPLER_NIL HANDLE_NIL(Sampler)
#define PIPE_NIL    HANDLE_NIL(Pipe)

#define HANDLE_VALID(h) ((h).index != 0)

// ============================================================
// 3. TYPES
// ============================================================

typedef enum Format {
    FMT_NONE = 0,

    FMT_RGBA8_UNORM,
    FMT_RGBA8_SRGB,
    FMT_BGRA8_UNORM,
    FMT_BGRA8_SRGB,

    FMT_RGBA16F,
    FMT_RGBA32F,
    FMT_RG16F,
    FMT_RG8_UNORM,
    FMT_R32F,
    FMT_R16F,
    FMT_R8_UNORM,

    FMT_RGB10A2_UNORM,
    FMT_R11G11B10F,

    FMT_D16_UNORM,
    FMT_D24S8,
    FMT_D32F,

    FMT_R32_UINT,
    FMT_RGBA8_UINT,
    FMT_RGBA8_SNORM,

    FMT_ETC2_RGB8_UNORM,
    FMT_ETC2_RGB8_SRGB,
    FMT_ETC2_RGBA8_UNORM,
    FMT_ETC2_RGBA8_SRGB,
    FMT_EAC_R11_UNORM,
    FMT_EAC_RG11_UNORM,

    FMT_ASTC_4x4_UNORM,
    FMT_ASTC_4x4_SRGB,
    FMT_ASTC_5x5_UNORM,
    FMT_ASTC_5x5_SRGB,
    FMT_ASTC_6x6_UNORM,
    FMT_ASTC_6x6_SRGB,
    FMT_ASTC_8x8_UNORM,
    FMT_ASTC_8x8_SRGB,

    FMT_COUNT
} Format;

/* IEEE-754 float32 -> float16 (round-towards-zero, clamp overflow to +/-inf). */
static inline uint16_t f32_to_f16(float f) {
    union { float f; uint32_t u; } v = { f };
    uint32_t x    = v.u;
    uint32_t sign = (x >> 16) & 0x8000u;
    int32_t  exp  = (int32_t)((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return (uint16_t)sign;
        mant = (mant | 0x00800000u) >> (1 - exp);
        return (uint16_t)(sign | (mant >> 13));
    }
    if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
    return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

typedef enum Access {
    ACC_READ,
    ACC_WRITE,
    ACC_RW
} Access;

typedef enum Load {
    LOAD_KEEP = 0,
    LOAD_CLEAR,
    LOAD_DISCARD,
    LOAD = LOAD_KEEP,
    CLEAR = LOAD_CLEAR,
    DONT_CARE = LOAD_DISCARD
} Load;

typedef enum Store {
    STORE_KEEP = 0,
    STORE_ATTACH,
    STORE_DISCARD,
    STORE = STORE_KEEP
} Store;

typedef enum Filter {
    FILT_NEAREST,
    FILT_LINEAR
} Filter;

typedef enum Address {
    ADDR_REPEAT,
    ADDR_CLAMP,
    ADDR_MIRROR,
    ADDR_CLAMP_BORDER
} Address;

typedef enum Compare {
    CMP_NONE,
    CMP_NEVER,
    CMP_LESS,
    CMP_EQUAL,
    CMP_LEQUAL,
    CMP_GREATER,
    CMP_GEQUAL,
    CMP_ALWAYS
} Compare;

typedef enum Blend {
    BLEND_OPAQUE,
    BLEND_ALPHA,
    BLEND_PREMUL,
    BLEND_ADD
} Blend;

typedef enum Cull {
    CULL_NONE,
    CULL_FRONT,
    CULL_BACK
} Cull;

typedef enum Topology {
    TOPO_TRI,
    TOPO_TRI_STRIP,
    TOPO_LINE,
    TOPO_POINT
} Topology;

typedef enum SampleCount {
    SC_1 = 1,
    SC_2 = 2,
    SC_4 = 4,
    SC_8 = 8
} SampleCount;

typedef enum PassKind {
    PASS_GRAPHICS,
    PASS_COMPUTE
} PassKind;

typedef enum ImageType {
    IMAGE_SAMPLED,
    IMAGE_STORAGE
} ImageType;

typedef enum StageFlags {
    STAGE_NONE         = 0,
    STAGE_INDIRECT     = 1u << 0,
    STAGE_VERTEX_INPUT = 1u << 1,
    STAGE_VERTEX       = 1u << 2,
    STAGE_FRAGMENT     = 1u << 3,
    STAGE_COMPUTE      = 1u << 4,
    STAGE_TRANSFER     = 1u << 5,
    STAGE_COLOR_OUT    = 1u << 6,
    STAGE_EARLY_Z      = 1u << 7,
    STAGE_LATE_Z       = 1u << 8,
    STAGE_TASK         = 1u << 9,
    STAGE_MESH         = 1u << 10,
    STAGE_ALL_GRAPHICS = STAGE_VERTEX | STAGE_FRAGMENT | STAGE_TASK | STAGE_MESH,
    STAGE_ALL_SHADERS  = STAGE_ALL_GRAPHICS | STAGE_COMPUTE
} StageFlags;

typedef StageFlags ShaderStage;

// ============================================================
// 4. RANGES
// ============================================================

// A byte range inside a buffer.
typedef struct Range {
    Buffer buffer;
    uint64_t offset;
    uint64_t size;
} Range;

#define RANGE(b, n) \
    ((Range){ (b), 0, (uint64_t)(n) })

#define RANGE_AT(b, off, n) \
    ((Range){ (b), (off), (n) })

#define RANGE_NIL ((Range){ BUFFER_NIL, 0, 0 })

// An image subresource range.
typedef struct ImageSub {
    Image image;
    uint16_t mip, mip_count;
    uint16_t layer, layer_count;
    bool stencil_only;
} ImageSub;

#define SUB(img) \
    ((ImageSub){ .image = (img), .mip_count = 1, .layer_count = 1 })

#define SUB_MIP(img, m, n) \
    ((ImageSub){ .image = (img), .mip = (m), .mip_count = (n), .layer_count = 1 })

#define SUB_LAYERS(img, l, n) \
    ((ImageSub){ .image = (img), .layer = (l), .layer_count = (n), .mip_count = 1 })

// ============================================================
// 5. GPU
// ============================================================

typedef struct GpuDesc {
    const char *name;
    uint32_t width, height;
    bool     enable_validation;
    bool     enable_gpu_based_validation;
    bool              enable_debug_printf; /* Enable VK_KHR_shader_non_semantic_info for shader
                                              debug printf */
    uint32_t bindless_sampled_image_count;
    uint32_t bindless_sampler_count;
    uint32_t bindless_storage_image_count;
    bool     enable_pipeline_stats;
    bool     enable_graphics_profiler;

    VkDeviceSize size_of_cpu_pool;

    VkDeviceSize size_of_gpu_pool;

    VkDeviceSize size_of_staging_pool;


    bool vsync;
} GpuDesc;

typedef struct GpuInfo {
    char name[64];

    uint32_t width, height;
    uint32_t subgroup_size;

    uint64_t device_memory;
    uint64_t visible_device_memory;

    uint32_t max_compute_workgroup_invocations;
    uint32_t max_compute_shared_memory_size;

    uint32_t min_storage_buffer_offset_alignment;
    uint64_t non_coherent_atom_size;

    uint32_t max_push_constants_size;
    uint32_t max_sampled_images;
    uint32_t max_storage_images;
    uint32_t max_samplers;

    // The SampleCount values an attachment can have, or-ed together:
    // (sample_counts & SC_8) != 0. Every device has SC_1 and SC_4.
    // Integer formats may offer fewer.
    uint32_t sample_counts;

    bool buffer_device_address;
    bool descriptor_indexing;
    bool synchronization2;
    bool dynamic_rendering;
    bool draw_indirect_count;
    bool texture_etc2;
    bool texture_astc;
} GpuInfo;

Gpu *gpu_create(const GpuDesc *desc);
void gpu_destroy(Gpu *g);

GpuInfo gpu_info(const Gpu *g);

VkInstance gpu_raw_instance(const Gpu *g);
bool gpu_set_surface(Gpu *g, VkSurfaceKHR surface);

// The window's size in pixels, given whenever it may have changed. Where a
// surface has no size of its own (Wayland) the frame image takes this one.
// Where it has (X11, Win32) the surface's size is used and this does nothing.
void gpu_resize(Gpu *g, uint32_t width, uint32_t height);

const char *gpu_error(const Gpu *g);
void gpu_wait_idle(Gpu *g);

// ============================================================
// 6. RESOURCES
// ============================================================

typedef enum BufferUsage {
    BUF_DEVICE   = 1u << 0,
    BUF_INDIRECT = 1u << 1,
    BUF_VERTEX   = 1u << 2,
    BUF_INDEX    = 1u << 3,
    BUF_XFER_SRC = 1u << 4,
    BUF_XFER_DST = 1u << 5
} BufferUsage;

typedef enum ImageUsage {
    IMG_SAMPLED  = 1u << 0,
    IMG_STORAGE  = 1u << 1,
    IMG_ATTACH   = 1u << 2,
    IMG_XFER_SRC = 1u << 3,
    IMG_XFER_DST = 1u << 4
} ImageUsage;

typedef struct BufferDesc {
    const char *name;
    uint64_t size;
    BufferUsage usage;
    bool host_visible;
} BufferDesc;

typedef struct ImageDesc {
    const char *name;

    uint32_t width, height;
    uint32_t depth;
    uint32_t layers;
    uint32_t mips;

    Format format;
    uint32_t usage;
    SampleCount samples;

    bool transient;

    // An image as large as the frame: leave width and height 0. frame_shift
    // halves that size so many times (1 is half the frame), down to one pixel,
    // and of `mips` the image has the ones its size has. When the frame
    // changes size the backend makes the image again under the same handle:
    // its shader indices stay as they are, what it held is gone, and so are
    // the indices of a mip the new size does not have. That happens inside
    // frame_begin() and gpu_set_surface(), never between frame_begin() and
    // frame_end().
    uint8_t frame_shift;
} ImageDesc;

typedef struct SamplerDesc {
    Filter min_filter, mag_filter, mip_filter;
    Address addr_u, addr_v, addr_w;

    float max_lod;
    float min_lod;
    float lod_bias;
    float max_aniso;

    Compare compare;
} SamplerDesc;

// General creation. Must be called outside an open pass or upload batch.
Buffer buffer_create(Gpu *g, const BufferDesc *desc);
Image image_create(Gpu *g, const ImageDesc *desc);
Sampler sampler_create(Gpu *g, const SamplerDesc *desc);

// Common creation helpers.
Buffer buffer_device(Gpu *g, uint64_t size);
Buffer buffer_host(Gpu *g, uint64_t size);

Image image_color(Gpu *g, uint32_t w, uint32_t h, Format fmt);
Image image_storage(Gpu *g, uint32_t w, uint32_t h, Format fmt);
Image image_depth(Gpu *g, uint32_t w, uint32_t h);

Image image_from_bytes(
    Gpu *g,
    uint32_t w,
    uint32_t h,
    Format fmt,
    const void *data,
    uint64_t size
);

// Resource destruction is deferred internally using the GPU timeline.
void buffer_destroy(Gpu *g, Buffer b);
void image_destroy(Gpu *g, Image img);
void sampler_destroy(Gpu *g, Sampler s);

// ============================================================
// 7. BINDLESS
// ============================================================

// Shader-visible descriptor indices.
// Sampled and storage images are separate descriptor arrays.
uint32_t image_sampled_id(const Gpu *g, Image img);
uint32_t image_storage_id(const Gpu *g, Image img);
uint32_t sampler_id(const Gpu *g, Sampler sampler);

// The sampled index of part of an image: one mip, or a range of mips or
// layers. image_sampled_id() reaches every mip of an image, so a pass that
// renders into one mip reads the others through this.
uint32_t image_sub_sampled_id(Gpu *g, ImageSub sub);

// The storage index of part of an image. A storage index reaches one mip,
// the first of its range: image_storage_id() is mip 0, and a compute pass
// that writes mip n takes the index of SUB_MIP(img, n, 1).
uint32_t image_sub_storage_id(Gpu *g, ImageSub sub);

// Buffer device address and host mapping.
typedef struct BufferInfo {
    uint64_t address;
    uint64_t size;
    void *mapped;
} BufferInfo;

BufferInfo buffer_info(const Gpu *g, Buffer b);

// Shader ABI.
enum {
    BIND_SAMPLED_IMAGES = 0,
    BIND_SAMPLERS       = 1,
    BIND_STORAGE_IMAGES = 2,
    BIND_STORAGE_BUFFER = 3
};

// ============================================================
// 8. SAMPLER HELPERS
// ============================================================

static inline Sampler sampler_linear_clamp(Gpu *g) {
    return sampler_create(g, &(SamplerDesc) {
        .min_filter = FILT_LINEAR,
        .mag_filter = FILT_LINEAR,
        .mip_filter = FILT_LINEAR,
        .addr_u = ADDR_CLAMP,
        .addr_v = ADDR_CLAMP,
        .addr_w = ADDR_CLAMP,
        .max_lod = 1000.0f
    });
}

static inline Sampler sampler_linear_repeat(Gpu *g) {
    return sampler_create(g, &(SamplerDesc) {
        .min_filter = FILT_LINEAR,
        .mag_filter = FILT_LINEAR,
        .mip_filter = FILT_LINEAR,
        .addr_u = ADDR_REPEAT,
        .addr_v = ADDR_REPEAT,
        .addr_w = ADDR_REPEAT,
        .max_lod = 1000.0f
    });
}

static inline Sampler sampler_nearest_clamp(Gpu *g) {
    return sampler_create(g, &(SamplerDesc) {
        .min_filter = FILT_NEAREST,
        .mag_filter = FILT_NEAREST,
        .mip_filter = FILT_NEAREST,
        .addr_u = ADDR_CLAMP,
        .addr_v = ADDR_CLAMP,
        .addr_w = ADDR_CLAMP,
        .max_lod = 1000.0f
    });
}

static inline Sampler sampler_shadow(Gpu *g) {
    return sampler_create(g, &(SamplerDesc) {
        .min_filter = FILT_LINEAR,
        .mag_filter = FILT_LINEAR,
        .mip_filter = FILT_NEAREST,
        .addr_u = ADDR_CLAMP,
        .addr_v = ADDR_CLAMP,
        .addr_w = ADDR_CLAMP,
        .compare = CMP_LEQUAL
    });
}

// ============================================================
// 9. ARENAS
// ============================================================

typedef enum Arena {
    ARENA_DEVICE,
    ARENA_TRANSIENT,
    ARENA_STAGING
} Arena;

typedef struct ArenaStats {
    uint64_t reserved;
    uint64_t used;
    uint64_t peak;
    uint32_t allocations;
} ArenaStats;

Range arena_alloc(
    Gpu *g,
    Arena arena,
    uint64_t size,
    uint64_t alignment
);

Range arena_alias(
    Gpu *g,
    Arena arena,
    Range previous,
    uint64_t size,
    uint64_t alignment
);

ArenaStats arena_stats(const Gpu *g, Arena arena);
uint64_t arena_mark(const Gpu *g, Arena arena);
void arena_reset_to(Gpu *g, Arena arena, uint64_t mark);

// ============================================================
// 10. SHADERS AND PIPELINES
// ============================================================

typedef uint16_t ShaderId;

#define SHADER_NONE ((ShaderId)0)

typedef struct ShaderDesc {
    const char *path;
    DataSpan code;
    const char *entry;
    StageFlags stage;

    const char *const *defines;
    uint32_t define_count;
} ShaderDesc;

ShaderId shader_load(Gpu *g, const ShaderDesc *desc);

static inline ShaderId shader_load_path(
    Gpu *g,
    const char *path,
    StageFlags stage
) {
    return shader_load(g, &(ShaderDesc) {
        .path = path,
        .entry = "main",
        .stage = stage
    });
}

static inline ShaderId shader_load_code(
    Gpu *g,
    DataSpan code,
    StageFlags stage
) {
    return shader_load(g, &(ShaderDesc) {
        .code = code,
        .entry = "main",
        .stage = stage
    });
}

typedef struct PipeDesc {
    const char *name;

    ShaderId vertex;
    ShaderId fragment;
    ShaderId compute;

    const char *vertex_entry;
    const char *fragment_entry;
    const char *compute_entry;

    uint16_t view_mask;
} PipeDesc;

// Same pipeline description + same rendering compatibility = cached pipeline.
Pipe pipe_create(Gpu *g, const PipeDesc *desc);
void pipe_destroy(Gpu *g, Pipe p);
bool gpu_pipe_is_graphics(const Gpu *g, Pipe p);

static inline Pipe pipe_graphics(
    Gpu *g,
    ShaderId vs,
    ShaderId fs
) {
    return pipe_create(g, &(PipeDesc) {
        .vertex = vs,
        .fragment = fs
    });
}

static inline Pipe pipe_compute(Gpu *g, ShaderId cs) {
    return pipe_create(g, &(PipeDesc) {
        .compute = cs
    });
}
static inline Pipe pipe_gfx(Gpu *g, ShaderId vs, ShaderId fs, Format color_fmt) {
    (void)color_fmt;
    return pipe_graphics(g, vs, fs);
}

// ============================================================
// 11. DRAW STATE
// ============================================================

typedef struct DrawState {
    uint8_t samples;
    uint8_t blend;
    uint8_t depth_compare;
    uint8_t depth_write;
    uint8_t cull;
    uint8_t topology;
    uint16_t write_mask;
} DrawState;

_Static_assert(sizeof(DrawState) == 8, "DrawState must be 8 bytes");

DrawState draw_state_opaque(uint8_t samples, uint8_t cull);
DrawState draw_state_alpha(uint8_t samples, uint8_t cull);
DrawState draw_state_depth(uint8_t samples);

static inline uint64_t draw_sort_key(uint32_t pipe_id, DrawState s) {
    uint64_t key = 0;

    key |= (uint64_t)s.samples;
    key |= (uint64_t)s.blend        << 4;
    key |= (uint64_t)s.depth_compare << 8;
    key |= (uint64_t)s.depth_write  << 12;
    key |= (uint64_t)s.cull         << 13;
    key |= (uint64_t)s.topology     << 16;
    key |= (uint64_t)s.write_mask   << 20;

    return ((uint64_t)pipe_id << 40) | key;
}

// ============================================================
// 12. FRAME
// ============================================================

bool frame_begin(Gpu *g);
void frame_end(Gpu *g);

// Acquired swapchain image. Valid only during an active frame.
Image frame_image(Gpu *g);
Format frame_format(const Gpu *g);

// ============================================================
// 13. PASS EXECUTION (EXPLICIT HAL & MANUAL BARRIERS)
// ============================================================

// Explicit command-buffer & manual-barrier HAL (zero implicit barriers).
typedef struct GpuCmd GpuCmd;

static inline VkPipelineStageFlags2 stage_to_vk2(StageFlags s) {
    VkPipelineStageFlags2 out = 0;
    if (s & STAGE_INDIRECT)     out |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
    if (s & STAGE_VERTEX_INPUT) out |= VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
    if (s & STAGE_VERTEX)       out |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (s & STAGE_FRAGMENT)     out |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (s & STAGE_COMPUTE)      out |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    if (s & STAGE_TRANSFER)     out |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    if (s & STAGE_COLOR_OUT)    out |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (s & STAGE_EARLY_Z)      out |= VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT;
    if (s & STAGE_LATE_Z)       out |= VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    if (s & STAGE_TASK)         out |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT;
    if (s & STAGE_MESH)         out |= VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
    return out ? out : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
}

// Compact explicit barrier descriptors (1-to-1 with Vulkan Sync2, zero guessing)
typedef struct GpuImgBarrier {
    Image                 image;
    VkImageLayout         old_layout, new_layout;
    VkPipelineStageFlags2 src_stage, dst_stage;
    VkAccessFlags2        src_access, dst_access;
    uint32_t              mip, mip_count, layer, layer_count; // 0 = mip 0 / remaining
    bool                  by_region; // sets VK_DEPENDENCY_BY_REGION_BIT
} GpuImgBarrier;

typedef struct GpuBufBarrier {
    Buffer                buffer;
    VkPipelineStageFlags2 src_stage, dst_stage;
    VkAccessFlags2        src_access, dst_access;
    uint64_t              offset, size; // 0 = VK_WHOLE_SIZE
} GpuBufBarrier;

static inline GpuImgBarrier gpu_img_barrier(
    Image img, VkImageLayout old_l, VkImageLayout new_l,
    VkPipelineStageFlags2 src_s, VkAccessFlags2 src_a,
    VkPipelineStageFlags2 dst_s, VkAccessFlags2 dst_a
) {
    return (GpuImgBarrier) {
        .image = img, .old_layout = old_l, .new_layout = new_l,
        .src_stage = src_s, .dst_stage = dst_s, .src_access = src_a, .dst_access = dst_a
    };
}

static inline GpuImgBarrier gpu_img_barrier_mip(
    Image img, uint32_t mip, uint32_t mip_count, VkImageLayout old_l, VkImageLayout new_l,
    VkPipelineStageFlags2 src_s, VkAccessFlags2 src_a,
    VkPipelineStageFlags2 dst_s, VkAccessFlags2 dst_a
) {
    return (GpuImgBarrier) {
        .image = img, .old_layout = old_l, .new_layout = new_l,
        .src_stage = src_s, .dst_stage = dst_s, .src_access = src_a, .dst_access = dst_a,
        .mip = mip, .mip_count = mip_count
    };
}

static inline GpuImgBarrier gpu_img_barrier_region(
    Image img, VkImageLayout old_l, VkImageLayout new_l,
    VkPipelineStageFlags2 src_s, VkAccessFlags2 src_a,
    VkPipelineStageFlags2 dst_s, VkAccessFlags2 dst_a
) {
    return (GpuImgBarrier) {
        .image = img, .old_layout = old_l, .new_layout = new_l,
        .src_stage = src_s, .dst_stage = dst_s, .src_access = src_a, .dst_access = dst_a,
        .by_region = true
    };
}

static inline GpuImgBarrier gpu_war_barrier(
    Image img, VkImageLayout layout, VkPipelineStageFlags2 src_s, VkPipelineStageFlags2 dst_s
) {
    return (GpuImgBarrier) {
        .image = img, .old_layout = layout, .new_layout = layout,
        .src_stage = src_s, .dst_stage = dst_s
    };
}

static inline GpuBufBarrier gpu_buf_barrier(
    Buffer buf, VkPipelineStageFlags2 src_s, VkAccessFlags2 src_a,
    VkPipelineStageFlags2 dst_s, VkAccessFlags2 dst_a
) {
    return (GpuBufBarrier) {
        .buffer = buf, .src_stage = src_s, .dst_stage = dst_s,
        .src_access = src_a, .dst_access = dst_a
    };
}

// 1-line Sync2 barrier presets (expand inline to raw Sync2 masks).
static inline GpuImgBarrier gpu_bar_color_to_sampled(Image img, StageFlags dst_stages) {
    return gpu_img_barrier(img,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        stage_to_vk2(dst_stages), VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

static inline GpuImgBarrier gpu_bar_color_to_sampled_region(Image img) {
    return gpu_img_barrier_region(img,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

static inline GpuImgBarrier gpu_bar_depth_to_sampled(Image img, StageFlags dst_stages) {
    return gpu_img_barrier(img,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        stage_to_vk2(dst_stages), VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

static inline GpuImgBarrier gpu_bar_to_storage_write(Image img, StageFlags dst_stages) {
    return gpu_img_barrier(img,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
        stage_to_vk2(dst_stages), VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
}

static inline GpuImgBarrier gpu_bar_storage_to_sampled(Image img, StageFlags src_stages, StageFlags dst_stages) {
    return gpu_img_barrier(img,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        stage_to_vk2(src_stages), VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        stage_to_vk2(dst_stages), VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

static inline GpuImgBarrier gpu_bar_storage_to_sampled_region(Image img, StageFlags src_stages, StageFlags dst_stages) {
    return gpu_img_barrier_region(img,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        stage_to_vk2(src_stages), VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        stage_to_vk2(dst_stages), VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

static inline GpuImgBarrier gpu_bar_undefined_to_color(Image img) {
    return gpu_img_barrier(img,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
}

static inline GpuImgBarrier gpu_bar_undefined_to_depth(Image img) {
    return gpu_img_barrier(img,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
}

static inline GpuBufBarrier gpu_bar_compute_to_vertex(Buffer buf) {
    return gpu_buf_barrier(buf,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
        VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT);
}

static inline GpuBufBarrier gpu_bar_compute_to_indirect(Buffer buf) {
    return gpu_buf_barrier(buf,
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
}

typedef struct GpuRenderPassAttach {
    ImageSub      image;
    ImageSub      resolve;
    uint8_t       resolve_mode;
    Load          load;
    Store         store;
    VkImageLayout layout;
    VkImageLayout resolve_layout;
    float         clear[4];
    bool          read_only;
} GpuRenderPassAttach;

static inline GpuRenderPassAttach gpu_attach_clear(Image img, float r, float g, float b, float a) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_CLEAR, .store = STORE_KEEP,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .clear = { r, g, b, a }
    };
}

static inline GpuRenderPassAttach gpu_attach_write(Image img) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_DISCARD, .store = STORE_KEEP,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
}

static inline GpuRenderPassAttach gpu_attach_load(Image img) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_KEEP, .store = STORE_KEEP,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
}

static inline GpuRenderPassAttach gpu_attach_present(Image img) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_DISCARD, .store = STORE_KEEP,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
}

static inline GpuRenderPassAttach gpu_attach_transient(Image img, float r, float g, float b, float a) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_CLEAR, .store = STORE_DISCARD,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .clear = { r, g, b, a }
    };
}

static inline GpuRenderPassAttach gpu_attach_msaa_resolve(Image msaa, Image resolve, float r, float g, float b, float a) {
    return (GpuRenderPassAttach) {
        .image = SUB(msaa), .resolve = SUB(resolve),
        .load = LOAD_CLEAR, .store = STORE_DISCARD,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .resolve_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .clear = { r, g, b, a }
    };
}

static inline GpuRenderPassAttach gpu_attach_depth_clear(Image img, float depth) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_CLEAR, .store = STORE_KEEP,
        .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .clear = { depth, 0.0f, 0.0f, 0.0f }
    };
}

static inline GpuRenderPassAttach gpu_attach_depth_transient(Image img, float depth) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_CLEAR, .store = STORE_DISCARD,
        .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .clear = { depth, 0.0f, 0.0f, 0.0f }
    };
}

static inline GpuRenderPassAttach gpu_attach_depth_read(Image img) {
    return (GpuRenderPassAttach) {
        .image = SUB(img), .load = LOAD_KEEP, .store = STORE_KEEP,
        .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, .read_only = true
    };
}

typedef struct GpuRenderPassDesc {
    const char         *name;
    uint32_t            width, height;
    GpuRenderPassAttach colors[MAX_COLOR_ATTACHMENTS];
    uint32_t            color_count;
    GpuRenderPassAttach depth;
    bool                has_depth;
    uint32_t            view_mask;
} GpuRenderPassDesc;

typedef struct GpuGraphicsPass {
    const char         *name;
    Pipe                pipe;
    DrawState           state;
    uint32_t            width, height;
    GpuRenderPassAttach colors[MAX_COLOR_ATTACHMENTS];
    uint32_t            color_count;        // 0 = auto-count non-nil colors[]
    GpuRenderPassAttach depth;
    bool                has_depth;
    GpuImgBarrier       img_barriers[MAX_IMAGE_USES];
    uint32_t            img_barrier_count;  // 0 = auto-count non-nil img_barriers[]
    GpuBufBarrier       buf_barriers[MAX_BUFFER_USES];
    uint32_t            buf_barrier_count;  // 0 = auto-count non-nil buf_barriers[]
    uint32_t            view_mask;
} GpuGraphicsPass;

typedef struct GpuComputePass {
    const char   *name;
    Pipe          pipe;
    GpuImgBarrier img_barriers[MAX_IMAGE_USES];
    uint32_t      img_barrier_count;        // 0 = auto-count
    GpuBufBarrier buf_barriers[MAX_BUFFER_USES];
    uint32_t      buf_barrier_count;        // 0 = auto-count
} GpuComputePass;

typedef struct GpuEvent { uint32_t index, gen; } GpuEvent;

GpuCmd  *gpu_cmd_begin(Gpu *g);
void     gpu_cmd_barrier(GpuCmd *cmd, const VkDependencyInfo *dep);
// Any number of compact barriers in one batch (no MAX_IMAGE_USES limit); the
// frame graph issues one call per wave.
void     gpu_cmd_barriers(GpuCmd *cmd, const GpuImgBarrier *imgs, uint32_t img_count,
                          const GpuBufBarrier *bufs, uint32_t buf_count);
Pass    *gpu_pass_graphics(GpuCmd *cmd, const GpuGraphicsPass *desc);
Pass    *gpu_pass_compute(GpuCmd *cmd, const GpuComputePass *desc);
void     pass_end(Pass *p);
static inline void gpu_pass_end(GpuCmd *cmd, Pass *p) { (void)cmd; pass_end(p); }
Pass    *gpu_cmd_begin_graphics(GpuCmd *cmd, const GpuRenderPassDesc *desc);
static inline void gpu_cmd_end_graphics(GpuCmd *cmd, Pass *p) { (void)cmd; pass_end(p); }
Pass    *gpu_cmd_begin_compute(GpuCmd *cmd, Pipe pipe);
static inline void gpu_cmd_end_compute(GpuCmd *cmd, Pass *p) { (void)cmd; pass_end(p); }
bool     gpu_cmd_end_and_submit(Gpu *g, GpuCmd *cmd);

// Aliased transient heap + reserved bindless descriptor HAL (used by fg.c).
typedef struct GpuHeapInfo {
    uint64_t size;
    uint64_t alignment;
    uint32_t memory_type_bits;
} GpuHeapInfo;
typedef struct GpuAliasHeap GpuAliasHeap;
GpuHeapInfo   gpu_image_mem_reqs(Gpu *g, const ImageDesc *desc);
GpuAliasHeap *gpu_alias_heap_create(Gpu *g, uint64_t size, uint32_t memory_type_bits, bool prefer_lazy);
void          gpu_alias_heap_destroy(Gpu *g, GpuAliasHeap *heap);
Image         gpu_image_create_aliased(Gpu *g, const ImageDesc *desc, GpuAliasHeap *heap, uint64_t offset);
uint32_t      gpu_reserve_sampled_slot(Gpu *g);
void          gpu_free_sampled_slot(Gpu *g, uint32_t id);
uint32_t      gpu_reserve_storage_slot(Gpu *g);
void          gpu_free_storage_slot(Gpu *g, uint32_t id);
void          gpu_write_sampled_slot(Gpu *g, uint32_t id, ImageSub sub);
void          gpu_write_storage_slot(Gpu *g, uint32_t id, ImageSub sub);

// Split barriers (VkEvent) for overlapping unrelated work between signal & wait.
GpuEvent gpu_event_create(Gpu *g);
void     gpu_event_destroy(Gpu *g, GpuEvent ev);
void     gpu_cmd_signal_event(GpuCmd *cmd, GpuEvent ev,
                              const GpuImgBarrier *imgs, uint32_t img_count,
                              const GpuBufBarrier *bufs, uint32_t buf_count);
void     gpu_cmd_wait_event(GpuCmd *cmd, GpuEvent ev,
                            const GpuImgBarrier *imgs, uint32_t img_count,
                            const GpuBufBarrier *bufs, uint32_t buf_count);

VkImage  gpu_raw_image(const Gpu *g, Image img);
VkBuffer gpu_raw_buffer(const Gpu *g, Buffer b);
uint32_t gpu_image_mips(const Gpu *g, Image img);
uint32_t gpu_image_layers(const Gpu *g, Image img);
bool     gpu_image_is_depth(const Gpu *g, Image img);
void     gpu_image_sync_state(const Gpu *g, Image img, uint32_t mip, VkImageLayout *layout,
                              VkPipelineStageFlags2 *stages, VkAccessFlags2 *access, bool *written);
void     gpu_mark_image_layout(Gpu *g, Image img, VkImageLayout layout,
                               VkPipelineStageFlags2 stages, VkAccessFlags2 access);

// Change pipeline/state within an active pass.
void bind_pipe(Pass *p, Pipe pipe);
void set_state(Pass *p, DrawState state);

// A graphics pass begins with a viewport and a scissor that cover all of it.
// These replace them for the draws that follow, until the pass ends. Both
// are in pixels, with (0,0) at the top left. The scissor is cut down to the
// pass, so its rectangle may start or end outside.
void set_viewport(Pass *p, float x, float y, float width, float height);
void set_scissor(Pass *p, int32_t x, int32_t y, uint32_t width, uint32_t height);

// ============================================================
// 16. COMMANDS
// ============================================================

// Push constants are part of the work command.
void draw(
    Pass *p,
    DataSpan push,
    uint32_t vertices,
    uint32_t instances
);

void draw_indexed(
    Pass *p,
    DataSpan push,
    uint32_t indices,
    uint32_t instances
);

void draw_indirect(
    Pass *p,
    DataSpan push,
    Range arguments,
    uint32_t max_draws,
    uint32_t stride
);

void draw_indirect_count(
    Pass *p,
    DataSpan push,
    Range arguments,
    Range counter,
    uint32_t max_draws,
    uint32_t stride
);

void dispatch(
    Pass *p,
    DataSpan push,
    uint32_t x,
    uint32_t y,
    uint32_t z
);

void dispatch_indirect(
    Pass *p,
    DataSpan push,
    Range arguments
);

// Push-free / typed-push shortcuts & scoped manual pass blocks (zero overhead)
static inline void draw_n(Pass *p, uint32_t vertices)                                    { draw(p, SPAN_NIL, vertices, 1u); }
static inline void draw_inst(Pass *p, uint32_t vertices, uint32_t instances)             { draw(p, SPAN_NIL, vertices, instances); }
#define            draw_push(p, push_val, verts, inst)                                     draw((p), BYTE_SPAN(push_val), (verts), (inst))
static inline void draw_idx_n(Pass *p, uint32_t indices, uint32_t instances)             { draw_indexed(p, SPAN_NIL, indices, instances); }
#define            draw_idx_push(p, push_val, indices, inst)                               draw_indexed((p), BYTE_SPAN(push_val), (indices), (inst))
static inline void dispatch_n(Pass *p, uint32_t x, uint32_t y, uint32_t z)               { dispatch(p, SPAN_NIL, x, y, z); }
#define            dispatch_push(p, push_val, x, y, z)                                     dispatch((p), BYTE_SPAN(push_val), (x), (y), (z))

#define GPU_GFX(cmd_, p_, ...) \
    for (Pass *p_ = gpu_pass_graphics((cmd_), &(GpuGraphicsPass){ __VA_ARGS__ }); p_; pass_end(p_), p_ = NULL)
#define GPU_COMP(cmd_, p_, ...) \
    for (Pass *p_ = gpu_pass_compute((cmd_), &(GpuComputePass){ __VA_ARGS__ }); p_; pass_end(p_), p_ = NULL)

// ============================================================
// 17. PUSH CONSTANT ABI
// ============================================================

// Push constants validate exact size <= MAX_PUSH_CONSTANTS without 256B padding.
#define PUSH(name, BODY)                                            \
    typedef struct ALIGNAS(PUSH_ALIGN) name { BODY } name;          \
    _Static_assert(sizeof(name) <= MAX_PUSH_CONSTANTS,              \
                   #name " exceeds push constant capacity");        \
    _Static_assert((sizeof(name) & 3u) == 0u,                       \
                   #name " push size must be a multiple of 4 bytes")

// Example:
//
// PUSH(ScenePush,
//     float view_projection[16];
//     uint32_t texture_id;
//     uint32_t sampler_id;
// );

// ============================================================
// 18. UPLOADS & COPIES
// ============================================================
// Resource creation (image_create) is forbidden while an upload batch is open.

Upload *upload_begin(Gpu *g);

void upload_buffer(
    Upload *u,
    Range dst,
    DataSpan src
);

void upload_image(
    Upload *u,
    ImageSub dst,
    DataSpan src
);

void copy_buffer(
    Upload *u,
    Range dst,
    Range src
);

void copy_image(
    Upload *u,
    ImageSub dst,
    ImageSub src
);

void generate_mips(
    Upload *u,
    Image img
);

void upload_end(Gpu *g, Upload *u);

// ============================================================
// 19. READBACK
// ============================================================

Readback *readback_buffer(
    Gpu *g,
    Range src,
    DataSpan dst
);

Readback *readback_image(
    Gpu *g,
    ImageSub src,
    DataSpan dst
);

bool readback_ready(
    Gpu *g,
    Readback *r,
    bool wait
);

void readback_release(Gpu *g, Readback *r);

// ============================================================
// 20. PROFILING
// ============================================================

// What the application knows about a pass's work and the backend cannot see.
// It is recorded and reported beside the pass's measured time, and never
// checked or enforced. Zero means "not supplied".
typedef struct PassNote {
    uint32_t samples;           // N: samples taken per pixel
    uint32_t effective_samples; // N_eff: how many of them are independent
    uint32_t steps_per_pixel;   // loop or march steps per pixel
    uint32_t workgroup[3];      // compute: the shader's local size
    uint32_t tile_size;         // compute: pixels along the edge of one group's tile
} PassNote;

// Compact deferred command-stream hook (used by fg.h for callback-free passes).
typedef enum GpuPassOp {
    GPU_OP_BIND_PIPE = 1,
    GPU_OP_SET_STATE,
    GPU_OP_SET_VIEWPORT,
    GPU_OP_SET_SCISSOR,
    GPU_OP_DRAW,
    GPU_OP_DRAW_INDEXED,
    GPU_OP_DRAW_INDIRECT,
    GPU_OP_DRAW_INDIRECT_COUNT,
    GPU_OP_DISPATCH,
    GPU_OP_DISPATCH_INDIRECT,
    GPU_OP_PASS_NOTE,
    GPU_OP_PASS_SCOPE
} GpuPassOp;

typedef struct GpuPassCmd {
    GpuPassOp   op;
    Pipe        pipe;
    DrawState   state;
    PassNote    note;
    float       vp[4];
    int32_t     sc[4];
    Range       ranges[2];
    uint32_t    u[3];
    DataSpan    push;
    const char *label;
} GpuPassCmd;

typedef void (*PassDeferFn)(void *user, const GpuPassCmd *cmd);
typedef void (*PassEndFn)(Pass *p, void *user);
Pass *pass_open_deferred(Gpu *g, PassKind kind, uint32_t width, uint32_t height,
                         PassDeferFn emit, PassEndFn on_end, void *user);
void  pass_close_deferred(Pass *p);
void  pass_replay_cmd(Pass *dst, const GpuPassCmd *cmd);

typedef struct PassStat {
    char name[48];
    double gpu_ms;
    uint64_t declared_bytes;
    uint32_t draws;
    uint32_t dispatches;
    uint32_t barriers;
    PassNote note;
} PassStat;

// A named stretch of one pass: see pass_scope().
typedef struct ScopeStat {
    char name[48];
    double gpu_ms;
    uint32_t pass; // the pass it is part of: an index into FrameStats.passes
} ScopeStat;

typedef struct FrameStats {
    double cpu_ms;
    double gpu_ms;

    uint32_t pass_count;
    uint32_t scope_count;
    uint32_t draws;
    // Stretches of draws inside a pass with no change of pipeline, state,
    // viewport or scissor in between. draws / state_runs says how well a
    // frame is sorted.
    uint32_t state_runs;
    uint32_t dispatches;
    uint32_t barriers;
    uint32_t descriptor_writes;
    uint32_t layout_transitions;

    uint64_t upload_bytes;
    uint64_t transient_peak;

    PassStat passes[MAX_PASSES];
    // In the order they were opened, so the scopes of one pass are together.
    ScopeStat scopes[MAX_PROFILE_SCOPES];
} FrameStats;

const FrameStats *gpu_stats(const Gpu *g);

// Replaces the note of the open pass.
void pass_note(Pass *p, PassNote note);

// Charges GPU time from here to the next pass_scope() or end_pass() to
// `name`: one row of FrameStats.scopes, which gpu_dump_stats() prints under
// the pass. Scopes follow one another and do not nest. What a pass does
// before its first scope and as it ends (clear, resolve, store) is in the
// pass's time and in no scope's. A frame keeps MAX_PROFILE_SCOPES scopes;
// a call beyond that does nothing. The split is as good as the driver's
// timestamps inside a pass: one that bins a pass and draws it later
// (lavapipe) charges a scope with work of the scope after it.
void pass_scope(Pass *p, const char *name);

void gpu_profile(Gpu *g, bool enabled);
void gpu_dump_stats(const Gpu *g, const char *path);

// ============================================================
// 20b. ASSET / FILE / TEXTURE LOADING
// ============================================================
// On Android, pass ANativeActivity->assetManager once at startup before loading assets.
void     assets_set_android_manager(void *mgr);
uint8_t *load_file_bytes(const char *path, size_t *out_sz);
Format   ktx2_to_format(uint32_t vk_fmt);
bool     try_upload_ktx2(Gpu *g, const char *path, Image *out_img,
                         uint32_t *out_w, uint32_t *out_h, uint32_t *out_mips);
Image    upload_png_format(Gpu *g, const char *path, Format fmt, uint32_t *out_w, uint32_t *out_h);
Image    upload_png(Gpu *g, const char *path, uint32_t *out_w, uint32_t *out_h);
Image    upload_texture(Gpu *g, const char *ktx_path, const char *png_path,
                        uint32_t *out_w, uint32_t *out_h, uint32_t *out_mips);

// ============================================================
// 21. OPTIONAL VULKAN ESCAPE
// ============================================================

#ifdef MU_ESCAPE

VkDevice gpu_raw_device(Gpu *g);
VkCommandBuffer pass_raw_cmd(Pass *p);

#endif

// ============================================================
// 22. STATIC ASSERTIONS
// ============================================================

_Static_assert(sizeof(Buffer) == 8, "Buffer handle ABI");
_Static_assert(sizeof(Image) == 8, "Image handle ABI");
_Static_assert(sizeof(Sampler) == 8, "Sampler handle ABI");
_Static_assert(sizeof(Pipe) == 8, "Pipe handle ABI");

_Static_assert(MAX_PUSH_CONSTANTS == 256, "Push ABI");
_Static_assert(PUSH_ALIGN == 16, "Push alignment");

#endif // MU_VK_H

