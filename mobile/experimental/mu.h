#ifndef GRAPHICS_API_H
#define GRAPHICS_API_H

// ============================================================
// mu.h -- a mobile-first Vulkan API.
//
// Intended design: exactly TWO Vulkan dynamic states
// (viewport and scissor), and everything else -- blend, depth compare,
// depth write, cull, topology, sample count, colour write mask -- is baked
// into a static VkPipeline that is compiled ahead of time.
//
// Static state can permit driver-specific blend and output optimizations.
// VK_EXT_extended_dynamic_state3 support varies by GPU and driver; the design
// intentionally uses a static PSO key rather than relying on that extension.
//
// Consequences that shape the rest of the API:
//   - a pass states its attachments, load/stores, dependencies at the site
//   - state is a field of the pipeline, so switching it is a pipeline bind
//   - the position stream is separate from the attribute stream (IDVS)
//   - transient attachments may avoid external memory traffic on tile GPUs
//   - pre-rotation can be applied in the vertex shader
//
// Declarations only. There is no mu.c. Nothing here has been run on a device;
// See MU_API.md for evidence, limitations, and unverified design assumptions.
// ============================================================

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

// ============================================================
// 1. CONFIGURATION
// ============================================================

// Three frames in flight is a policy choice, not a performance guarantee.
#define FRAMES_IN_FLIGHT   3

// API limit; actual tile-memory budgets and attachment support vary by device.
#define MAX_COLOR_ATTACHMENTS 4
#define MAX_SUBPASSES         4
#define MAX_VERTEX_BUFFERS    2   // stream 0: positions (IDVS), stream 1: attributes
#define MAX_VERTEX_ATTRIBS    8

#define MAX_IMAGE_USES        16
#define MAX_BUFFER_USES       16
#define MAX_PROFILE_SCOPES    64

// API budget; Vulkan guarantees at least 128 bytes of push constants.
#define MAX_PUSH_CONSTANTS    128

#define MAX_BINDLESS_TEXTURES 16384
#define MAX_BINDLESS_SAMPLERS 256
#define MAX_BINDLESS_STORAGE  4096
#define MAX_PIPELINES         512
#define MAX_SPEC_CONSTANTS    8

#ifndef ALIGNAS
#define ALIGNAS(x) __attribute__((aligned(x)))
#endif

// An arbitrary object attached to a command.
typedef struct DataSpan {
    const void *data;
    uint32_t size;
} DataSpan;

#define BYTE_SPAN(x) ((DataSpan){ &(x), (uint32_t)sizeof(x) })
#define SPAN_NIL     ((DataSpan){ NULL, 0 })

// ============================================================
// 2. HANDLES
// ============================================================

typedef struct Gpu      Gpu;
typedef struct Pass     Pass;
typedef struct Upload   Upload;
typedef struct Readback Readback;

// Index + generation enables stale-handle detection in a future backend.
typedef struct Buffer  { uint32_t index, gen; } Buffer;
typedef struct Image   { uint32_t index, gen; } Image;
typedef struct Sampler { uint32_t index, gen; } Sampler;
typedef struct Pipe    { uint32_t index, gen; } Pipe;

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

    // Packed formats: they fit inside a 32-bit tile register on Mali.
    FMT_RGB10A2_UNORM,
    FMT_R11G11B10F,
    FMT_B5G6R5_UNORM,
    FMT_BGR5A1_UNORM,

    // Depth. Prefer D16 or D24S8 on mobile; D32F is 32 bits of tile per pixel.
    FMT_D16_UNORM,
    FMT_D24S8,
    FMT_D32F,

    FMT_R32_UINT,
    FMT_RGBA8_UINT,
    FMT_RGBA8_SNORM,

    // Check device features and format support for compressed textures.
    FMT_ETC2_RGB8_UNORM,
    FMT_ETC2_RGB8_SRGB,
    FMT_ETC2_RGBA8_UNORM,
    FMT_ETC2_RGBA8_SRGB,
    FMT_EAC_R11_UNORM,
    FMT_EAC_RG11_UNORM,

    // ASTC block size trades quality for memory; assess the content.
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

// Narrow vertex formats can reduce vertex bandwidth.
typedef enum VertexFormat {
    ATTR_NONE = 0,
    ATTR_FLOAT32x2,
    ATTR_FLOAT32x3,
    ATTR_FLOAT32x4,
    ATTR_FLOAT16x2,
    ATTR_FLOAT16x4,
    ATTR_SNORM16x2,
    ATTR_SNORM16x4,
    ATTR_UNORM16x2,
    ATTR_UNORM8x4,
    ATTR_SNORM8x4,
    ATTR_UINT8x4
} VertexFormat;

typedef enum IndexType {
    INDEX_U16 = 0,   // always prefer 16-bit: half the index bandwidth
    INDEX_U32
} IndexType;

typedef enum Access {
    ACC_READ,
    ACC_WRITE,
    ACC_RW
} Access;

// Declared resource stages enable narrower dependencies. On some TBDR GPUs,
// a fragment-to-fragment dependency can allow subsequent vertex work to overlap
// earlier fragment work; actual scheduling is implementation dependent.
// The tracker is not implemented. Callers must declare every actual use.
typedef enum StageFlags {
    STAGE_NONE         = 0,
    STAGE_INDIRECT     = 1u << 0,   // DRAW_INDIRECT
    STAGE_VERTEX_INPUT = 1u << 1,   // VBO / IBO fetch
    STAGE_VERTEX       = 1u << 2,   // vertex shader
    STAGE_FRAGMENT     = 1u << 3,   // fragment shader
    STAGE_COMPUTE      = 1u << 4,   // compute shader
    STAGE_TRANSFER     = 1u << 5,
    STAGE_TASK         = 1u << 6,
    STAGE_MESH         = 1u << 7
} StageFlags;

_Static_assert(STAGE_MESH <= 0xFF, "defined stage bits fit in one byte");

// CLEAR or DONT_CARE can avoid loading prior attachment contents.
typedef enum Load {
    LOAD,
    CLEAR,
    DONT_CARE
} Load;

// Intended attachment store/final-layout policy for a future backend:
// STORE: preserve for sampling; swapchain images transition to PRESENT.
// STORE_ATTACH: preserve in an appropriate attachment layout.
// STORE_DISCARD: contents need not be preserved. This does not remove
// dependencies on prior readers/writers or guarantee zero external traffic.
// Render-pass finalLayout does not replace memory dependencies. Transition
// costs and supported layouts depend on device, format, and usage.
typedef enum Store {
    STORE,
    STORE_ATTACH,
    STORE_DISCARD
} Store;

typedef enum ResolveMode {
    RESOLVE_NONE = 0,
    RESOLVE_AVERAGE,     // may resolve on tile; resolved output is stored
    RESOLVE_SAMPLE_0
} ResolveMode;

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
    SC_4 = 4,    // cost and support are device-dependent
    SC_8 = 8
} SampleCount;

typedef enum PassKind {
    PASS_GRAPHICS,
    PASS_COMPUTE
} PassKind;

typedef enum ImageType {
    IMAGE_SAMPLED,
    IMAGE_STORAGE,
    IMAGE_INPUT_ATTACH   // read on-tile: subpassLoad()
} ImageType;

// Panel orientation for optional pre-rotation.
typedef enum SurfaceTransform {
    TRANSFORM_IDENTITY = 0,
    TRANSFORM_ROTATE_90,
    TRANSFORM_ROTATE_180,
    TRANSFORM_ROTATE_270
} SurfaceTransform;

// ============================================================
// 4. RANGES
// ============================================================

// A byte range inside a buffer.
typedef struct Range {
    Buffer buffer;
    uint64_t offset;
    uint64_t size;
} Range;

#define RANGE(b, n)        ((Range){ (b), 0, (uint64_t)(n) })
#define RANGE_AT(b, o, n)  ((Range){ (b), (o), (n) })
#define RANGE_NIL          ((Range){ BUFFER_NIL, 0, 0 })

// An image subresource range.
typedef struct ImageSub {
    Image  image;
    uint16_t mip, mip_count;
    uint16_t layer, layer_count;
    bool     stencil_only;
} ImageSub;

#define SUB(img) \
    ((ImageSub){ .image = (img), .mip_count = 1, .layer_count = 1 })

#define SUB_MIP(img, m, n) \
    ((ImageSub){ .image = (img), .mip = (m), .mip_count = (n), .layer_count = 1 })

#define SUB_LAYERS(img, l, n) \
    ((ImageSub){ .image = (img), .layer = (l), .layer_count = (n), .mip_count = 1 })

// ============================================================
// 5. GPU AND MOBILE LIFECYCLE
// ============================================================

typedef struct GpuDesc {
    const char *name;
    uint32_t width, height;

    bool enable_validation;
    bool enable_gpu_based_validation;
    bool enable_debug_printf;       // VK_KHR_shader_non_semantic_info

    uint32_t bindless_sampled_image_count;
    uint32_t bindless_sampler_count;
    uint32_t bindless_storage_image_count;

    bool enable_pipeline_stats;
    bool enable_graphics_profiler;

    VkDeviceSize size_of_cpu_pool;
    VkDeviceSize size_of_gpu_pool;
    VkDeviceSize size_of_staging_pool;

    // Optional serialized VkPipelineCache. A cache may reduce compilation cost.
    DataSpan initial_pipeline_cache;

    bool vsync;
    bool handle_surface_pre_rotation;   // rotate in the vertex shader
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
    uint32_t min_uniform_buffer_offset_alignment;
    uint64_t non_coherent_atom_size;

    uint32_t max_push_constants_size;
    uint32_t max_sampled_images;
    uint32_t max_storage_images;
    uint32_t max_samplers;

    // The sample counts an attachment may use, or-ed together:
    // (sample_counts & SC_4) != 0. Query format-specific support too.
    uint32_t sample_counts;

    bool unified_memory;            // CPU and GPU share physical LPDDR
    bool lazy_transient_memory;     // LAZILY_ALLOCATED tile-only memory
    bool buffer_device_address;
    bool descriptor_indexing;
    bool synchronization2;
    bool dynamic_rendering;         // if false the backend keeps a VkRenderPass cache
    bool shader_float16;            // 2x-rate FP16 ALU
    bool draw_indirect_count;
} GpuInfo;

Gpu *gpu_create(const GpuDesc *desc);
void   gpu_destroy(Gpu *g);

GpuInfo gpu_info(const Gpu *g);

// The raw instance, for platform surface creation (vkCreateAndroidSurfaceKHR,
// vkCreateWin32SurfaceKHR, ...). The API does not own your window.
VkInstance gpu_raw_instance(const Gpu *g);
bool       gpu_set_surface(Gpu *g, VkSurfaceKHR surface);

// Mobile lifecycle: Android and iOS destroy the surface when the app is
// backgrounded while the device stays alive. Suspend, then resume with a new
// surface; swapchain-sized images are recreated, pipelines are not.
void gpu_suspend(Gpu *g);
bool gpu_resume(Gpu *g, VkSurfaceKHR surface, uint32_t width, uint32_t height);

// Extracts the serialized VkPipelineCache to save to disk.
// Pass out_buf = NULL to query the size.
size_t gpu_save_pipeline_cache(Gpu *g, void *out_buf, size_t buf_capacity);

void gpu_resize(Gpu *g, uint32_t width, uint32_t height);

const char *gpu_error(const Gpu *g);
void        gpu_wait_idle(Gpu *g);

// ============================================================
// 6. RESOURCES
// ============================================================

typedef enum BufferUsage {
    BUF_DEVICE   = 1u << 0,
    BUF_UNIFORM  = 1u << 1,  // promoted to FAU registers on Mali
    BUF_INDIRECT = 1u << 2,
    BUF_VERTEX   = 1u << 3,
    BUF_INDEX    = 1u << 4,
    BUF_XFER_SRC = 1u << 5,
    BUF_XFER_DST = 1u << 6
} BufferUsage;

// Avoid requesting IMG_STORAGE unless needed: on some Mali configurations
// storage usage can prevent AFBC. Compression and bandwidth are device-specific.
typedef enum ImageUsage {
    IMG_SAMPLED      = 1u << 0,
    IMG_STORAGE      = 1u << 1,  // may affect compression on some devices
    IMG_ATTACH       = 1u << 2,
    IMG_INPUT_ATTACH = 1u << 3,  // read on-tile via subpassLoad
    IMG_XFER_SRC     = 1u << 4,
    IMG_XFER_DST     = 1u << 5
} ImageUsage;

typedef struct BufferDesc {
    const char  *name;
    uint64_t     size;
    BufferUsage usage;
    bool         host_visible;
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

    // Intended: TRANSIENT_ATTACHMENT with LAZILY_ALLOCATED where supported.
    // With clear/discard this may avoid external backing or traffic; not guaranteed.
    bool transient;

    // Leave width and height 0 for "as large as the frame". frame_shift halves
    // that size that many times (1 = half the frame), down to one pixel.
    uint8_t frame_shift;
} ImageDesc;

typedef struct SamplerDesc {
    Filter min_filter, mag_filter, mip_filter;
    Address addr_u, addr_v, addr_w;

    float max_lod;
    float min_lod;
    float lod_bias;
    // Anisotropy has device- and workload-dependent cost.
    float max_aniso;

    Compare compare;
} SamplerDesc;

Buffer  buffer_create(Gpu *g, const BufferDesc *desc);
Image   image_create(Gpu *g, const ImageDesc *desc);
Sampler sampler_create(Gpu *g, const SamplerDesc *desc);

// Intended native-buffer import; platform support and copy behavior are TBD.
Image image_from_hardware_buffer(Gpu *g, void *native_hw_buffer, const char *name);

Buffer buffer_device(Gpu *g, uint64_t size);
Buffer buffer_host(Gpu *g, uint64_t size);

Image image_color(Gpu *g, uint32_t w, uint32_t h, Format fmt);
Image image_storage(Gpu *g, uint32_t w, uint32_t h, Format fmt);
Image image_depth(Gpu *g, uint32_t w, uint32_t h);

// Intended transient attachment for MSAA, depth, or subpass targets.
Image image_transient(Gpu *g, uint32_t w, uint32_t h, Format fmt, SampleCount samples);

Image image_from_bytes(Gpu *g, uint32_t w, uint32_t h, Format fmt,
                            const void *data, uint64_t size);

// Destruction is deferred internally against the GPU timeline.
void buffer_destroy(Gpu *g, Buffer b);
void image_destroy(Gpu *g, Image img);
void sampler_destroy(Gpu *g, Sampler s);

// ============================================================
// 7. BINDLESS DESCRIPTOR IDS AND THE SHADER ABI
// ============================================================
//
// Sampled images, storage images and samplers are three separate descriptor
// arrays; these return the index a shader uses to reach one of them.

uint32_t image_sampled_id(const Gpu *g, Image img);
uint32_t image_storage_id(const Gpu *g, Image img);
uint32_t sampler_id(const Gpu *g, Sampler sampler);

uint32_t image_sub_sampled_id(Gpu *g, ImageSub sub);
uint32_t image_sub_storage_id(Gpu *g, ImageSub sub);

typedef struct BufferInfo {
    uint64_t address;
    uint64_t size;
    void    *mapped;
} BufferInfo;

BufferInfo buffer_info(const Gpu *g, Buffer b);

// Set numbers the shaders are written against.
enum {
    BIND_SAMPLED_IMAGES = 0,
    BIND_SAMPLERS       = 1,
    BIND_STORAGE_IMAGES = 2,
    BIND_STORAGE_BUFFER = 3,
    BIND_UNIFORM_BUFFER = 4,
    BIND_INPUT_ATTACH_0 = 5   // 5..8
};

// ============================================================
// 8. SAMPLER HELPERS
// ============================================================

static inline Sampler sampler_linear_clamp(Gpu *g) {
    return sampler_create(g, &(SamplerDesc){
        .min_filter = FILT_LINEAR, .mag_filter = FILT_LINEAR,
        .mip_filter = FILT_LINEAR,
        .addr_u = ADDR_CLAMP, .addr_v = ADDR_CLAMP, .addr_w = ADDR_CLAMP,
        .max_lod = 1000.0f,
    });
}

static inline Sampler sampler_linear_repeat(Gpu *g) {
    return sampler_create(g, &(SamplerDesc){
        .min_filter = FILT_LINEAR, .mag_filter = FILT_LINEAR,
        .mip_filter = FILT_LINEAR,
        .addr_u = ADDR_REPEAT, .addr_v = ADDR_REPEAT, .addr_w = ADDR_REPEAT,
        .max_lod = 1000.0f,
    });
}

static inline Sampler sampler_nearest_clamp(Gpu *g) {
    return sampler_create(g, &(SamplerDesc){
        .min_filter = FILT_NEAREST, .mag_filter = FILT_NEAREST,
        .mip_filter = FILT_NEAREST,
        .addr_u = ADDR_CLAMP, .addr_v = ADDR_CLAMP, .addr_w = ADDR_CLAMP,
        .max_lod = 1000.0f,
    });
}

static inline Sampler sampler_shadow(Gpu *g) {
    return sampler_create(g, &(SamplerDesc){
        .min_filter = FILT_LINEAR, .mag_filter = FILT_LINEAR,
        .mip_filter = FILT_NEAREST,
        .addr_u = ADDR_CLAMP, .addr_v = ADDR_CLAMP, .addr_w = ADDR_CLAMP,
        .compare = CMP_LEQUAL,
        .max_lod = 0.0f,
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

Range arena_alloc(Gpu *g, Arena arena, uint64_t size, uint64_t alignment);

// Allocates over the top of a range that is known to be free by now: the way
// per-frame constants avoid both a buffer per frame and an allocation per frame.
Range arena_alias(Gpu *g, Arena arena, Range previous,
                       uint64_t size, uint64_t alignment);

ArenaStats arena_stats(const Gpu *g, Arena arena);

// ============================================================
// 10. DRAW STATE -- A STATIC PSO KEY, NEVER VK_DYNAMIC_STATE
// ============================================================
//
// The design bakes blend, depth, cull, topology, samples and write mask.
// Static state can enable driver optimizations, but does not guarantee them.
//
// DrawState is an 8-byte key that selects a pre-compiled static VkPipeline.

typedef struct DrawState {
    uint8_t  samples;
    uint8_t  blend;
    uint8_t  depth_compare;
    uint8_t  depth_write;
    uint8_t  cull;
    uint8_t  topology;
    uint16_t write_mask;
} DrawState;

_Static_assert(sizeof(DrawState) == 8, "DrawState must be 8 bytes");

DrawState draw_state_opaque(uint8_t samples, uint8_t cull);
DrawState draw_state_alpha(uint8_t samples, uint8_t cull);
DrawState draw_state_depth(uint8_t samples);

// A depth prepass may add geometry work; benchmark it per workload.
// The optional opaque sort prioritizes state, then depth:
//   1. (pipe, DrawState) so VkPipeline switches collapse
//   2. then depth, near to far, to feed early-Z / FPK / LRZ
//
// Key layout: bits 63..40 pipe index (24 bits), 39 unused, 38..16 the packed
// DrawState (23 bits), 15..0 depth.
static inline uint64_t draw_sort_key_depth(uint32_t pipe_id, DrawState s,
                                              uint16_t depth_u16) {
    uint64_t state_bits = 0;
    state_bits |= (uint64_t)(s.samples       & 0xF);
    state_bits |= (uint64_t)(s.blend         & 0x7) << 4;
    state_bits |= (uint64_t)(s.depth_compare & 0x7) << 7;
    state_bits |= (uint64_t)(s.depth_write   & 0x1) << 10;
    state_bits |= (uint64_t)(s.cull          & 0x3) << 11;
    state_bits |= (uint64_t)(s.topology      & 0x3) << 13;
    state_bits |= (uint64_t)(s.write_mask    & 0xF) << 15;

    return ((uint64_t)(pipe_id & 0xFFFFFFu) << 40) | (state_bits << 16) | (uint64_t)depth_u16;
}

static inline uint64_t draw_sort_key(uint32_t pipe_id, DrawState s) {
    return draw_sort_key_depth(pipe_id, s, 0);
}

// ============================================================
// 11. SHADERS, VERTEX LAYOUT (IDVS), PIPELINES
// ============================================================

typedef uint16_t ShaderId;

#define SHADER_NONE ((ShaderId)0)

typedef struct SpecConst {
    uint32_t id;
    uint32_t value;
} SpecConst;

typedef struct ShaderDesc {
    const char *path;
    const char *entry;
    StageFlags stage;

    const char *const *defines;
    uint32_t define_count;
} ShaderDesc;

ShaderId shader_load(Gpu *g, const ShaderDesc *desc);

static inline ShaderId shader_load_path(Gpu *g, const char *path, StageFlags stage) {
    return shader_load(g, &(ShaderDesc){ .path = path, .entry = "main", .stage = stage });
}

// IDVS-friendly layout: separate positions and other attributes. Actual fetch
// behavior depends on shader, GPU and driver.
typedef struct VertexAttrib {
    uint8_t        location;
    uint8_t        binding;   // 0 = position stream, 1 = attribute stream
    uint16_t       offset;
    VertexFormat format;
} VertexAttrib;

typedef struct VertexLayout {
    uint16_t       strides[MAX_VERTEX_BUFFERS];
    VertexAttrib attribs[MAX_VERTEX_ATTRIBS];
    uint32_t       attrib_count;
} VertexLayout;

// The attachment formats a pipe will render into. This is what lets
// pipe_create compile a real static VkPipeline immediately, instead of
// waiting to see which pass it ends up in.
typedef struct PassFormat {
    Format colors[MAX_COLOR_ATTACHMENTS];
    uint8_t  color_count;
    Format depth;
    uint8_t  subpass_index;
    uint8_t  input_attachment_mask;
} PassFormat;

typedef struct PipeDesc {
    const char *name;

    ShaderId vertex;
    ShaderId fragment;
    ShaderId compute;

    const char      *vertex_entry;
    const char      *fragment_entry;
    const char      *compute_entry;

    // With a format declared here, pipe_create compiles the static pipeline
    // for this (state, format); compilation and cache behavior are TBD.
    DrawState   state;
    PassFormat  format;
    VertexLayout vertex_layout;

    SpecConst spec_constants[MAX_SPEC_CONSTANTS];
    uint32_t    spec_count;

    uint16_t view_mask;
} PipeDesc;

// Same description + same rendering compatibility = the same cached pipeline.
Pipe pipe_create(Gpu *g, const PipeDesc *desc);
void   pipe_destroy(Gpu *g, Pipe p);

// Compiles one more static variant for (pipe, state, format) ahead of time, so
// that set_state() during play is a hash lookup and a bind. Call it at load for
// every combination you actually use; nothing here compiles on its own.
void pipe_warm(Gpu *g, Pipe p, DrawState state, PassFormat format);

static inline Pipe pipe_graphics(Gpu *g, ShaderId vs, ShaderId fs) {
    return pipe_create(g, &(PipeDesc){ .vertex = vs, .fragment = fs });
}

static inline Pipe pipe_compute(Gpu *g, ShaderId cs) {
    return pipe_create(g, &(PipeDesc){ .compute = cs });
}

// ============================================================
// 12. FRAME AND PRE-ROTATION
// ============================================================

bool frame_begin(Gpu *g);
void frame_end(Gpu *g);

// The acquired swapchain image. Valid only inside an active frame.
Image frame_image(Gpu *g);

SurfaceTransform frame_transform(const Gpu *g);
void frame_pre_rotation_matrix(const Gpu *g, float out_mat4[16]);

// ============================================================
// 13. PASS DESCRIPTION AND ON-CHIP SUBPASS MERGING
// ============================================================

typedef struct Attach {
    ImageSub image;

    Load  load;
    Store store;

    float clear[4];

    ImageSub    resolve;
    ResolveMode resolve_mode;

    // Depth only: tested, never written. See attach_depth_read().
    bool read_only;
} Attach;

typedef struct ImageUse {
    ImageSub   image;
    Access     access;
    ImageType  type;
    StageFlags stages;    // stages actually using this image
} ImageUse;

// Access kind is separate from shader stage: index, vertex, uniform and
// storage reads have different Vulkan access masks.
typedef enum BufferAccessKind {
    BUFFER_ACCESS_SHADER,   // conservative uniform + storage read for old helpers
    BUFFER_ACCESS_UNIFORM,
    BUFFER_ACCESS_STORAGE,
    BUFFER_ACCESS_VERTEX,
    BUFFER_ACCESS_INDEX,
    BUFFER_ACCESS_INDIRECT
} BufferAccessKind;

typedef struct BufferUse {
    Range      range;
    Access     access;
    StageFlags stages;
    BufferAccessKind kind;
} BufferUse;

// Subpass merging may keep intermediate attachments on tile; the driver
// decides whether to merge, and memory traffic is device/workload dependent.
typedef struct SubpassDesc {
    Pipe      pipe;
    DrawState state;
    uint8_t     color_write_mask;   // bitmask over PassDesc.colors[]
    uint8_t     input_attach_mask;  // bitmask over PassDesc.colors[] (bit 7 = depth)
    bool        depth_read_only;
} SubpassDesc;

// A fixed-size value object, built at the call site each time the pass is
// opened: no heap, no builder chain, no pointer lifetime to get wrong.
//
// Where state comes from, in order: PassDesc.state applies when the pass
// begins, SubpassDesc.state applies at next_subpass(), and set_state()
// changes it mid-subpass.
typedef struct PassDesc {
    const char *name;

    PassKind  kind;
    Pipe      pipe;
    DrawState state;

    uint32_t width, height;

    Attach colors[MAX_COLOR_ATTACHMENTS];
    uint32_t color_count;

    Attach depth;
    bool     has_depth;

    // Optional on-chip subpasses. subpass_count == 0 means a single subpass.
    SubpassDesc subpasses[MAX_SUBPASSES];
    uint32_t      subpass_count;

    // Intended cross-pass resource uses beyond attachments. An implementation
    // must validate or conservatively synchronize incomplete declarations.
    ImageUse  images[MAX_IMAGE_USES];
    uint32_t    image_count;

    BufferUse buffers[MAX_BUFFER_USES];
    uint32_t    buffer_count;
} PassDesc;

// ============================================================
// 14. PASS HELPERS
// ============================================================

static inline Attach attach_clear(Image img, float r, float g, float b, float a) {
    return (Attach){ .image = SUB(img), .load = CLEAR, .store = STORE,
                       .clear = { r, g, b, a } };
}

// Describes a transient MSAA attachment and resolve; on-tile execution is
// an optimization opportunity, not a guarantee.
static inline Attach attach_msaa_transient(Image msaa, Image resolve_img,
                                                float r, float g, float b, float a) {
    return (Attach){ .image = SUB(msaa), .load = CLEAR, .store = STORE_DISCARD,
                       .clear = { r, g, b, a },
                       .resolve = SUB(resolve_img), .resolve_mode = RESOLVE_AVERAGE };
}

// Transient attachment intended for subpass G-buffer use; merging may vary.
static inline Attach attach_transient(Image transient_img,
                                           float r, float g, float b, float a) {
    return (Attach){ .image = SUB(transient_img), .load = CLEAR,
                       .store = STORE_DISCARD, .clear = { r, g, b, a } };
}

static inline Attach attach_write(Image img) {
    return (Attach){ .image = SUB(img), .load = DONT_CARE, .store = STORE };
}

// Loads what is already there and leaves it ready to be attached again. Using
// STORE here would push the image to SHADER_READ_ONLY and make the next pass
// transition it straight back.
static inline Attach attach_keep(Image img) {
    return (Attach){ .image = SUB(img), .load = LOAD, .store = STORE_ATTACH };
}

// Clears depth and KEEPS it, because a depth image that a later pass samples
// (a shadow map) has to survive the pass. When nothing reads it afterwards, use
// attach_transient_depth to express that its contents are disposable.
static inline Attach attach_clear_depth(Image img, float depth) {
    return attach_clear(img, depth, 0, 0, 0);
}

static inline Attach attach_transient_depth(Image transient_depth, float depth) {
    return (Attach){ .image = SUB(transient_depth), .load = CLEAR,
                       .store = STORE_DISCARD, .clear = { depth, 0, 0, 0 } };
}

// Intended read-only depth attachment. Sampling simultaneously also requires
// compatible layouts and valid Vulkan synchronization; backend work is TBD.
static inline Attach attach_depth_read(Image img) {
    return (Attach){ .image = SUB(img), .load = LOAD, .store = STORE,
                       .read_only = true };
}

static inline Attach attach_sub(ImageSub sub, Load load, Store store) {
    return (Attach){ .image = sub, .load = load, .store = store };
}

// The default includes both FRAGMENT and COMPUTE, matching the pasted API.
// For an exact fragment-only declaration use use_image(..., STAGE_FRAGMENT).
// A future tracker may specialize the default only when it can prove the use.
static inline ImageUse use_sampled(Image img) {
    return (ImageUse){ .image = SUB(img), .access = ACC_READ,
                         .type = IMAGE_SAMPLED,
                         .stages = STAGE_FRAGMENT | STAGE_COMPUTE };
}

// The exception: a texture read in the vertex shader (terrain displacement,
// heightmap lookup). Spelling it out is what keeps the default above tight.
static inline ImageUse use_sampled_vert(Image img) {
    return (ImageUse){ .image = SUB(img), .access = ACC_READ,
                         .type = IMAGE_SAMPLED, .stages = STAGE_VERTEX };
}

// Intended for a later subpass input attachment. A suitable framebuffer-space
// dependency may use VK_DEPENDENCY_BY_REGION_BIT; merging is not guaranteed.
static inline ImageUse use_input_attach(Image attach_img) {
    return (ImageUse){ .image = SUB(attach_img), .access = ACC_READ,
                         .type = IMAGE_INPUT_ATTACH, .stages = STAGE_FRAGMENT };
}

static inline ImageUse use_storage(Image img) {
    return (ImageUse){ .image = SUB(img), .access = ACC_WRITE,
                         .type = IMAGE_STORAGE, .stages = STAGE_COMPUTE };
}

static inline ImageUse use_storage_rw(Image img) {
    return (ImageUse){ .image = SUB(img), .access = ACC_RW,
                         .type = IMAGE_STORAGE, .stages = STAGE_COMPUTE };
}

static inline ImageUse use_image(ImageSub sub, Access access,
                                      ImageType type, StageFlags stages) {
    return (ImageUse){ .image = sub, .access = access, .type = type, .stages = stages };
}

// The generic shader read is conservative (uniform + storage). Use the
// explicit uniform/storage helpers to supply the narrowest access type.
static inline BufferUse use_read_stages(Range range, StageFlags stages) {
    return (BufferUse){ .range = range, .access = ACC_READ, .stages = stages,
                        .kind = BUFFER_ACCESS_SHADER };
}
static inline BufferUse use_uniform_read(Range range, StageFlags stages) {
    return (BufferUse){ .range = range, .access = ACC_READ, .stages = stages,
                        .kind = BUFFER_ACCESS_UNIFORM };
}
static inline BufferUse use_storage_buffer(Range range, Access access, StageFlags stages) {
    return (BufferUse){ .range = range, .access = access, .stages = stages,
                        .kind = BUFFER_ACCESS_STORAGE };
}
static inline BufferUse use_frag_read(Range range) {
    return use_read_stages(range, STAGE_FRAGMENT);
}
static inline BufferUse use_vert_read(Range range) {
    return use_read_stages(range, STAGE_VERTEX);
}
static inline BufferUse use_vertex_input(Range range) {
    return (BufferUse){ .range = range, .access = ACC_READ, .stages = STAGE_VERTEX_INPUT,
                        .kind = BUFFER_ACCESS_VERTEX };
}
static inline BufferUse use_index_read(Range range) {
    return (BufferUse){ .range = range, .access = ACC_READ, .stages = STAGE_VERTEX_INPUT,
                        .kind = BUFFER_ACCESS_INDEX };
}
static inline BufferUse use_indirect_read(Range range) {
    return (BufferUse){ .range = range, .access = ACC_READ, .stages = STAGE_INDIRECT,
                        .kind = BUFFER_ACCESS_INDIRECT };
}
static inline BufferUse use_read(Range range) {
    return use_read_stages(range, STAGE_FRAGMENT | STAGE_COMPUTE);
}
static inline BufferUse use_write(Range range) {
    return use_storage_buffer(range, ACC_WRITE, STAGE_COMPUTE);
}
static inline BufferUse use_rw(Range range) {
    return use_storage_buffer(range, ACC_RW, STAGE_COMPUTE);
}

// ============================================================
// 15. PASS EXECUTION
// ============================================================

// pass description -> barriers -> render pass -> static pipeline bind
Pass *begin_pass(Gpu *g, const PassDesc *desc);

// Intended to advance to the next subpass and bind its pipeline. Whether
// attachments remain on tile is implementation-dependent.
void next_subpass(Pass *p);

void end_pass(Pass *p);

// Resolves (pipe, state, pass format) to a cached static VkPipeline and binds
// it. This never emits a vkCmdSet*EXT call.
void bind_pipe(Pass *p, Pipe pipe);
void set_state(Pass *p, DrawState state);

// Stream 0 carries positions for IDVS, stream 1 everything else.
void bind_vertex_buffers(Pass *p, Range stream0_positions, Range stream1_attributes);
void bind_index_buffer(Pass *p, Range indices, IndexType index_type);

// Binds a uniform range; hardware behavior is device-dependent.
void bind_uniform_buffer(Pass *p, Range uniform_range);

// Viewport and scissor are the only dynamic states in this API. A graphics pass
// opens with both covering the whole pass, so you only touch them when you
// actually want a different region.
void set_viewport(Pass *p, float x, float y, float width, float height);
void set_scissor(Pass *p, int32_t x, int32_t y, uint32_t width, uint32_t height);

// ============================================================
// 16. COMMANDS
// ============================================================

// Push constants travel with the work, never as a separate state change.
void draw(Pass *p, DataSpan push, uint32_t vertices, uint32_t instances);

void draw_indexed(Pass *p, DataSpan push, uint32_t indices, uint32_t instances,
                     uint32_t first_index, int32_t vertex_offset);

void draw_indirect(Pass *p, DataSpan push, Range indirect_buffer,
                      uint32_t draw_count, uint32_t stride);

void draw_indexed_indirect(Pass *p, DataSpan push, Range indirect_buffer,
                              uint32_t draw_count, uint32_t stride);

void draw_indexed_indirect_count(Pass *p, DataSpan push, Range indirect_buffer,
                                    Range count_buffer, uint32_t max_draw_count,
                                    uint32_t stride);

// Compute. Valid only when PassKind == PASS_COMPUTE.
void dispatch(Pass *p, DataSpan push, uint32_t gx, uint32_t gy, uint32_t gz);
void dispatch_indirect(Pass *p, DataSpan push, Range indirect_buffer);

// ============================================================
// 17. UPLOADS, COPIES, READBACK
// ============================================================

// Batching uploads can reduce synchronization and scheduling overhead.
Upload *begin_upload(Gpu *g);
void      end_upload(Upload *u);

void upload_buffer(Upload *u, Range dst, const void *data);
void upload_image(Upload *u, ImageSub dst, const void *data, uint64_t size);
void copy_buffer(Upload *u, Range src, Range dst);
void copy_image(Upload *u, ImageSub src, ImageSub dst);
void generate_mips(Upload *u, Image img);

// Intended asynchronous GPU -> CPU readback; readiness is not guaranteed by frame count.
Readback *readback_buffer(Gpu *g, Range src);
Readback *readback_image(Gpu *g, ImageSub src);
bool        readback_ready(const Gpu *g, const Readback *r);
DataSpan  readback_data(const Gpu *g, const Readback *r);
void        readback_destroy(Gpu *g, Readback *r);

// ============================================================
// 18. PROFILING AND BANDWIDTH TELEMETRY
// ============================================================

typedef struct ProfileScope {
    const char *name;
    float gpu_ms;
    float cpu_ms;
} ProfileScope;

typedef struct FrameStats {
    float frame_gpu_ms;
    float frame_cpu_ms;

    uint32_t draw_calls;
    uint32_t dispatches;
    uint32_t pipeline_binds;
    uint32_t barriers_emitted;      // intended metric; counting semantics TBD

    // Intended telemetry; availability, measurement and attribution are TBD.
    uint64_t external_tile_load_bytes;
    uint64_t external_tile_store_bytes;

    ProfileScope scopes[MAX_PROFILE_SCOPES];
    uint32_t scope_count;
} FrameStats;

void profile_begin(Gpu *g, const char *name);
void profile_end(Gpu *g);

FrameStats frame_stats(const Gpu *g);

#endif // GRAPHICS_API_H
