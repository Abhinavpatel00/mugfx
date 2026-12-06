#ifndef VK_MOBILE_H
#define VK_MOBILE_H

// ============================================================
// vk_mobile.h -- a mobile-first Vulkan API.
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
// Implementation status: Vulkan 1.1 core minimum, single-queue submissions.
// Optional asynchronous presentation uses frame fences and deferred pass-object
// retirement. Timestamp profiling can use async frames; pipeline statistics
// still force synchronous frames. Vulkan 1.2/1.3 features are used only when supported. Without
// descriptor indexing, bindless resources are unavailable; ordinary uniform
// and input-attachment sets also depend on maxBoundDescriptorSets and other
// descriptor limits. Buffer device address and indirect-count draws require
// Vulkan 1.2 features; depth resolve requires Vulkan 1.2. Synchronization uses
// core 1.1 barriers when synchronization2 is unavailable. Caller-provided
// SPIR-V must target the negotiated Vulkan version and enabled capabilities;
// the backend checks only some requirements, not full shader reflection.
// An optional VK_MOBILE_WITH_SPIRV_REFLECT build checks additional selected
// entry-point/layout compatibility before public pipeline creation. Reflection
// is not full SPIR-V validation or a substitute for validation layers.
// Pass descriptions drive conservative resource barriers; every actual shader
// and buffer use must be declared. Pipelines and variants are compiled ahead
// of use. A write-only storage image declaration promises that recorded work
// initializes its whole declared subresource before later reads. CPU storage
// uses mu_lib's mu_vm_arena; include its root when building.
// GPU device and staging arenas are monotonic; each asynchronous frame slot
// has its own transient arena, recycled after the slot fence signals. Buffers
// currently use host-visible backing even when public mapping is not exposed;
// buffer_device does not guarantee dedicated device-local memory. A Gpu and
// its operations require external synchronization between host threads.
//
// Graphics storage writes split render passes between draws, preserving
// attachments at a potential tile-memory, allocation and bandwidth cost.
// Indexed indirect-count expansion uses a GPU scratch buffer and a lazily
// compiled internal compute pipeline; large counts can exceed device limits.
// DrawIndex multi-draws cannot be combined with storage writes requiring
// inter-draw synchronization, or split on devices without multiDrawIndirect.
// GLSL source and defines require building with VK_MOBILE_WITH_SHADERC and shaderc.
// Multiview uses one mask for all subpasses, up to 16 views. Indirect multiview
// draw commands must respect max_multiview_instance_index.
// Image transfers operate on a whole
// mip aspect and array layer or a whole 3-D mip, require matching transfer usage
// and sufficient staging capacity. Readback/VM_LOAD needs defined contents (a
// whole attachment VM_CLEAR or VM_LOAD); a draw does not prove full coverage.
// Compressed formats and anisotropy require corresponding device features.
// Android hardware-buffer imports and external-format conversion copies have
// restrictions documented at their declarations and need Android device tests.
//
// Embedded smoke test (Linux): cc -std=c11 -DVK_MOBILE_TEST -I<Vulkan include>
// -I<mu_lib root> vk_mobile.c -Wl,-l:libvulkan.so.1 -o vk_mobile_test
// Optional graphics smoke test: define VK_MOBILE_TEST_GRAPHICS_VERT and
// VK_MOBILE_TEST_GRAPHICS_FRAG to paths to SPIR-V full-screen triangle shaders
// (vertex indexed by gl_VertexIndex; fragment produces opaque red).
// Optional compute descriptor smoke tests: define VK_MOBILE_TEST_FIXED_BUFFER_COMP
// and/or VK_MOBILE_TEST_FIXED_IMAGE_COMP to paths to compatible SPIR-V shaders;
// see the tests in vk_mobile.c for their exact bindings and operations.
// VK_MOBILE_TEST_MULTIVIEW_VERT and VK_MOBILE_TEST_MULTIVIEW_FRAG enable the
// sparse-view test; their shader behavior is described in that test.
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
#define MAX_SPLIT_PASS_STATS   8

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

// Index + generation enables stale-handle detection.
typedef struct Buffer  { uint32_t index, gen; } Buffer;
typedef struct Image   { uint32_t index, gen; } Image;
typedef struct Sampler { uint32_t index, gen; } Sampler;
typedef struct Pipe    { uint32_t index, gen; } Pipe;
typedef struct UploadTicket { uint32_t index, gen; } UploadTicket;

#define HANDLE_NIL(T) ((T){0, 0})

#define BUFFER_NIL  HANDLE_NIL(Buffer)
#define IMAGE_NIL   HANDLE_NIL(Image)
#define SAMPLER_NIL HANDLE_NIL(Sampler)
#define PIPE_NIL    HANDLE_NIL(Pipe)
#define UPLOAD_TICKET_NIL HANDLE_NIL(UploadTicket)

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
// Callers must declare every actual use; undeclared use cannot be synchronized.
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

// VM_CLEAR or VM_DONT_CARE can avoid loading prior attachment contents.
typedef enum VmLoad {
    VM_LOAD,
    VM_CLEAR,
    VM_DONT_CARE
} VmLoad;

// Attachment store/final-layout policy:
// VM_STORE: preserve for sampling; swapchain images transition to PRESENT.
// VM_STORE_ATTACH: preserve in an appropriate attachment layout.
// VM_STORE_DISCARD: contents need not be preserved. This does not remove
// dependencies on prior readers/writers or guarantee zero external traffic.
// Render-pass finalLayout does not replace memory dependencies. Transition
// costs and supported layouts depend on device, format, and usage.
typedef enum VmStore {
    VM_STORE,
    VM_STORE_ATTACH,
    VM_STORE_DISCARD
} VmStore;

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
    // Both options implicitly enable validation and are mutually exclusive.
    bool enable_gpu_based_validation;
    bool enable_debug_printf;       // Vulkan 1.3 non-semantic shader information

    uint32_t bindless_sampled_image_count;
    uint32_t bindless_sampler_count;
    uint32_t bindless_storage_image_count;

    bool enable_pipeline_stats;
    bool enable_graphics_profiler;

    VkDeviceSize size_of_cpu_pool;      // persistent host arena; 0 defaults to 2 MiB
    VkDeviceSize size_of_gpu_pool;      // device buffer arena; 0 defaults to 16 MiB
    VkDeviceSize size_of_transient_pool;// per-frame transient arena; 0 defaults to 4 MiB
    VkDeviceSize size_of_staging_pool;  // staging buffer arena; 0 defaults to 8 MiB

    // Optional serialized VkPipelineCache. A cache may reduce compilation cost.
    DataSpan initial_pipeline_cache;

    bool vsync;
    bool handle_surface_pre_rotation;   // rotate in the vertex shader
    // Queue up to FRAMES_IN_FLIGHT frames without waiting after each pass.
    // Pipeline statistics force synchronous frames. Uploads/readbacks,
    // resource destruction and swapchain changes may wait for the GPU.
    bool enable_async_frames;
    // Optional bounded accounting of backend VkDeviceMemory allocations.
    // Adds CPU/memory overhead; does not query driver heap budgets.
    bool enable_memory_tracking;
} GpuDesc;

typedef struct GpuInfo {
    char name[64];

    uint32_t width, height;
    uint32_t vulkan_api_version;   // negotiated version, as VK_MAKE_API_VERSION
    uint32_t subgroup_size;
    VkResolveModeFlags depth_resolve_modes; // supported depth modes; zero on Vulkan 1.1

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

    bool unified_memory;            // at least one memory type is host-visible and device-local
    bool lazy_transient_memory;     // LAZILY_ALLOCATED tile-only memory
    bool descriptor_indexing;
    bool synchronization2;
    bool multiview;
    bool android_hardware_buffer_import;
    bool android_external_format_copy; // YCbCr conversion copy; needs optional push descriptors
    bool async_frames;              // actual mode; pipeline statistics force synchronous mode
    bool vertex_storage_writes;
    bool fragment_storage_writes;
    uint32_t max_multiview_views;
    uint32_t max_multiview_instance_index;
    bool dynamic_rendering;         // true only when this backend uses dynamic rendering
    bool shader_float16;            // shader float16 feature enabled; throughput varies
    bool draw_indirect_count;
    bool draw_indirect_first_instance;
    bool shader_draw_parameters;    // SPIR-V DrawParameters, Vulkan 1.1 feature
    bool multi_draw_indirect;
    bool texture_etc2;
    bool texture_astc;
} GpuInfo;

Gpu *gpu_create(const GpuDesc *desc);
// False means the idle wait failed without proving work had retired: Gpu is
// still alive and destruction may be retried. On true Gpu is destroyed (or
// was NULL) and must not be accessed. Device loss permits teardown after the
// idle wait reports it, but does not imply successful work.
bool   gpu_try_destroy(Gpu *g);
// Same checked teardown behavior as gpu_try_destroy.
bool   gpu_destroy(Gpu *g);

GpuInfo gpu_info(const Gpu *g);

// Statistics cover only VkDeviceMemory allocated/freed directly by this Gpu.
// Counts/bytes are allocation sizes requested from Vulkan, not residency,
// driver-internal usage, free memory, or VK_EXT_memory_budget. Imported memory
// is counted at its Vulkan allocation size, even when backed externally.
// Counters are lifetime totals, not reset at frame boundaries. Peak bytes and
// peak allocation counts may occur at different times. No hidden GPU wait.
#define GPU_MEMORY_TRACK_CAPACITY 4096u

typedef struct GpuMemoryTypeStats {
    VkMemoryPropertyFlags property_flags;
    uint32_t heap_index;
    uint64_t allocation_calls, allocation_failures;
    uint64_t live_allocations, live_bytes, peak_allocations, peak_bytes;
} GpuMemoryTypeStats;
typedef struct GpuMemoryHeapInfo {
    VkDeviceSize size;   // physical heap size
    VkDeviceSize budget; // VK_EXT_memory_budget heapBudget; 0 when unavailable
    VkDeviceSize usage;  // VK_EXT_memory_budget heapUsage; 0 when unavailable
    VkMemoryHeapFlags flags;
} GpuMemoryHeapInfo;
typedef struct GpuMemoryStats {
    bool tracking_enabled;
    // False if disabled or if bounded tracking or integer accounting overflowed.
    // When false, ALL dynamic counts/bytes must be considered unavailable.
    bool counters_valid;
    bool memory_budget_supported;
    uint32_t memory_type_count, memory_heap_count, max_memory_allocation_count;
    uint64_t allocation_calls, allocation_failures;
    uint64_t live_allocations, live_bytes, peak_allocations, peak_bytes;
    GpuMemoryTypeStats types[VK_MAX_MEMORY_TYPES];
    GpuMemoryHeapInfo heaps[VK_MAX_MEMORY_HEAPS];
} GpuMemoryStats;
// Properties are available without tracking. Returns false only for NULL args.
// Externally synchronize with other calls on the same Gpu, as for the rest of
// this API; memory retirement may occur on a later poll/wait or frame reuse.
bool gpu_memory_stats(const Gpu *g, GpuMemoryStats *out);

// The raw instance, for platform surface creation (vkCreateAndroidSurfaceKHR,
// vkCreateWin32SurfaceKHR, ...). The API does not own your window.
VkInstance gpu_raw_instance(const Gpu *g);
bool       gpu_set_surface(Gpu *g, VkSurfaceKHR surface);

// Mobile lifecycle: Android and iOS destroy the surface when the app is
// backgrounded while the device stays alive. Suspend, then resume with a new
// surface; swapchain-sized images are recreated, pipelines are not.
void gpu_suspend(Gpu *g);
bool gpu_resume(Gpu *g, VkSurfaceKHR surface, uint32_t width, uint32_t height);
// Releases idle cached memory (empty pools, completed frame/upload retirements,
// and idle internal staging) without stalling active GPU work.
void gpu_trim(Gpu *g);

// Extracts the serialized VkPipelineCache to save to disk.
// Pass out_buf = NULL to query the size.
size_t gpu_save_pipeline_cache(Gpu *g, void *out_buf, size_t buf_capacity);

// Identity for optional app-side cache persistence. driver_version is the
// opaque VkPhysicalDeviceProperties value; pipeline_cache_uuid is Vulkan's
// pipelineCacheUUID, not a device UUID.
typedef struct GpuPipelineCacheIdentity {
    uint32_t vendor_id, device_id, driver_version;
    uint8_t pipeline_cache_uuid[VK_UUID_SIZE];
} GpuPipelineCacheIdentity;
bool gpu_pipeline_cache_identity(const Gpu *g, GpuPipelineCacheIdentity *out);

// Merge a blob previously returned by gpu_save_pipeline_cache on a compatible
// device into this Gpu's cache. Requires trusted, unmodified driver-produced
// bytes of their original size; header matching alone cannot establish that.
// This is not an untrusted-data validation or security boundary. On failure
// returns false and sets gpu_error(); the cache remains a valid Vulkan object,
// but a failed merge does not promise that its contents are unchanged. As for
// all Gpu operations, callers must externally synchronize host access.
bool gpu_merge_pipeline_cache(Gpu *g, DataSpan blob);

// Returns whether swapchain/frame-sized image recreation succeeded. On failure,
// the requested dimensions remain recorded and resize may be retried.
bool gpu_resize(Gpu *g, uint32_t width, uint32_t height);

// Returns the most recent failure, with its source function and line. Every
// failure is also logged immediately, so a later follow-on error cannot erase
// the original cause from the log. Define VK_MOBILE_FAIL_FAST at compile time
// to abort on the first failure instead of returning a nil handle.
const char *gpu_error(const Gpu *g);
void        gpu_wait_idle(Gpu *g);

// ============================================================
// 6. RESOURCES
// ============================================================

typedef enum BufferUsage {
    BUF_DEVICE   = 1u << 0,
    BUF_UNIFORM  = 1u << 1,  // register promotion is device- and shader-dependent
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

// General creation. Must be called outside an open pass or upload batch.
Buffer  buffer_create(Gpu *g, const BufferDesc *desc);
Image   image_create(Gpu *g, const ImageDesc *desc);
Sampler sampler_create(Gpu *g, const SamplerDesc *desc);

// Android-only import of an existing single-layer, GPU-sampled AHardwareBuffer
// with a known non-depth Vulkan format. Protected buffers and external/YUV
// formats are not supported.
// Before calling, the caller must wait for the producer's fence, ensure foreign
// ownership and GENERAL layout, and keep other users from accessing the buffer
// until image_destroy completes. This API imports no fence. The Vulkan import
// retains a buffer reference via the imported memory; destruction releases queue
// ownership synchronously. Android runtime behavior has not been device-tested.
Image image_from_hardware_buffer(Gpu *g, void *native_hw_buffer, const char *name);
// Like the import above, but synchronously waits for a borrowed Android sync
// fence fd before acquiring ownership. -1 means already signaled; this function
// never closes the fd. The returned image still has the format restrictions
// above. Use image_release_hardware_buffer() for an explicit success result.
Image image_from_hardware_buffer_fenced(Gpu *g, void *native_hw_buffer, const char *name, int acquire_fence_fd);
// Convert a single-layer, unprotected external/YUV hardware buffer into an
// independent RGBA8_UNORM image. This is a synchronous copy, not zero-copy.
// It uses the driver's suggested model/range/chroma locations unless options
// are supplied. No transfer-function or color-primary conversion is performed;
// select model/range according to the producer's dataspace. The caller must
// ensure foreign ownership and GENERAL layout and hold exclusive access.
// The borrowed fence is waited (and never closed); -1 means already signaled.
// On success the source has been released back to FOREIGN and is safe to reuse;
// destroy the returned ordinary Image with image_destroy(). On failure after
// submission, source ownership may be indeterminate and needs recovery.
// Requires GpuInfo.android_external_format_copy; Android device testing needed.
typedef struct AndroidYcbcrConversion {
    VkSamplerYcbcrModelConversion model;
    VkSamplerYcbcrRange range;
    VkChromaLocation x_chroma, y_chroma;
} AndroidYcbcrConversion;
Image image_copy_hardware_buffer_rgba_fenced(Gpu *g, void *native_hw_buffer, const char *name,
                                             int acquire_fence_fd, const AndroidYcbcrConversion *options);
// Releases foreign ownership and destroys the import synchronously. A true
// result means completion has been waited for, so no release fence is needed;
// on false ownership may be indeterminate; do not hand it back without recovery.
// Not usable during an active scope.
bool image_release_hardware_buffer(Gpu *g, Image image);

Buffer buffer_device(Gpu *g, uint64_t size);
Buffer buffer_host(Gpu *g, uint64_t size);

Image image_color(Gpu *g, uint32_t w, uint32_t h, Format fmt);
Image image_storage(Gpu *g, uint32_t w, uint32_t h, Format fmt);
Image image_depth(Gpu *g, uint32_t w, uint32_t h);

// Intended transient attachment for MSAA, depth, or subpass targets.
Image image_transient(Gpu *g, uint32_t w, uint32_t h, Format fmt, SampleCount samples);

Image image_from_bytes(Gpu *g, uint32_t w, uint32_t h, Format fmt,
                            const void *data, uint64_t size);

// Destruction waits for device idle and is forbidden while a pass is active.
// Validated pass resources and pipelines remain alive until end_pass.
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

// Direct mapped-memory accesses must not race queued GPU work. Call
// gpu_wait_idle() before CPU access unless the application knows the relevant
// range is no longer in use. Publicly mapped allocations are host-coherent.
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

// DEVICE and STAGING are monotonic GPU buffer arenas released at gpu_destroy.
// TRANSIENT ranges are usable in the frame where allocated; backing storage is
// recycled only after that frame slot completes. Allocation requires a frame.
Range arena_alloc(Gpu *g, Arena arena, uint64_t size, uint64_t alignment);

// Allocates over the top of a range that is known to be free by now: the way
// per-frame constants avoid both a buffer per frame and an allocation per frame.
Range arena_alias(Gpu *g, Arena arena, Range previous,
                       uint64_t size, uint64_t alignment);

uint64_t arena_mark(const Gpu *g, Arena arena);
bool     arena_reset_to(Gpu *g, Arena arena, uint64_t mark);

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
    // Optional embedded SPIR-V. When set, path is ignored. This is the way to
    // ship shaders inside an APK: the bytes stay in the library image, so the
    // app never writes temporary files and never depends on the working dir.
    DataSpan code;
    const char *entry;
    StageFlags stage;

    // GLSL macros as NAME or NAME=value. Requires VK_MOBILE_WITH_SHADERC.
    // Binary SPIR-V cannot be preprocessed.
    const char *const *defines;
    uint32_t define_count;
} ShaderDesc;

ShaderId shader_load(Gpu *g, const ShaderDesc *desc);

static inline ShaderId shader_load_path(Gpu *g, const char *path, StageFlags stage) {
    return shader_load(g, &(ShaderDesc){ .path = path, .entry = "main", .stage = stage });
}

static inline ShaderId shader_load_code(Gpu *g, DataSpan code, StageFlags stage) {
    return shader_load(g, &(ShaderDesc){ .code = code, .entry = "main", .stage = stage });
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
    // For multiple subpasses, provide the complete compatibility topology.
    // Zero subpass_count is shorthand for one subpass writing all colors.
    uint8_t  subpass_count;
    uint8_t  subpass_color_masks[MAX_SUBPASSES];
    // Low bits select colors; bit 7 selects depth. Shader input_attachment_index
    // for depth is color_count, at descriptor set 5 + color_count, binding 0.
    uint8_t  subpass_input_masks[MAX_SUBPASSES];
    uint8_t  depth_read_only_mask;
    // For multi-subpass compatibility, mark colors with resolve attachments.
    uint8_t  resolve_mask;
    // Required when the pass resolves depth (RESOLVE_SAMPLE_0 or RESOLVE_AVERAGE).
    ResolveMode depth_resolve_mode;
    uint16_t view_mask; // pipe_warm uses the owning PipeDesc.view_mask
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

    uint16_t view_mask; // multiview mask, 0 disables; must match PassDesc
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

// With enable_async_frames, frame_end queues presentation and may return
// before GPU completion. Reusing a frame slot waits for its completion.
bool frame_begin(Gpu *g);
void frame_end(Gpu *g);

// The acquired swapchain image. Valid only inside an active frame.
Image frame_image(Gpu *g);
// Surface format currently selected for the swapchain, or FMT_NONE without one.
Format frame_format(const Gpu *g);

SurfaceTransform frame_transform(const Gpu *g);
void frame_pre_rotation_matrix(const Gpu *g, float out_mat4[16]);

// ============================================================
// 13. PASS DESCRIPTION AND ON-CHIP SUBPASS MERGING
// ============================================================

typedef struct Attach {
    ImageSub image;

    VmLoad  load;
    VmStore store;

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
    uint8_t     input_attach_mask;  // colors in low bits; bit 7 selects depth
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
    // Same nonzero mask as the pipeline. Attachment ImageSub ranges must
    // cover through the highest active view; bit n addresses layer+n.
    uint16_t view_mask;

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
    return (Attach){ .image = SUB(img), .load = VM_CLEAR, .store = VM_STORE,
                       .clear = { r, g, b, a } };
}

// Describes a transient MSAA attachment and resolve; on-tile execution is
// an optimization opportunity, not a guarantee.
static inline Attach attach_msaa_transient(Image msaa, Image resolve_img,
                                                float r, float g, float b, float a) {
    return (Attach){ .image = SUB(msaa), .load = VM_CLEAR, .store = VM_STORE_DISCARD,
                       .clear = { r, g, b, a },
                       .resolve = SUB(resolve_img), .resolve_mode = RESOLVE_AVERAGE };
}

// Transient attachment intended for subpass G-buffer use; merging may vary.
static inline Attach attach_transient(Image transient_img,
                                           float r, float g, float b, float a) {
    return (Attach){ .image = SUB(transient_img), .load = VM_CLEAR,
                       .store = VM_STORE_DISCARD, .clear = { r, g, b, a } };
}

static inline Attach attach_write(Image img) {
    return (Attach){ .image = SUB(img), .load = VM_DONT_CARE, .store = VM_STORE };
}

// Loads what is already there and leaves it ready to be attached again. Using
// VM_STORE here would push the image to SHADER_READ_ONLY and make the next pass
// transition it straight back.
static inline Attach attach_keep(Image img) {
    return (Attach){ .image = SUB(img), .load = VM_LOAD, .store = VM_STORE_ATTACH };
}

// Clears depth and KEEPS it, because a depth image that a later pass samples
// (a shadow map) has to survive the pass. When nothing reads it afterwards, use
// attach_transient_depth to express that its contents are disposable.
static inline Attach attach_clear_depth(Image img, float depth) {
    return attach_clear(img, depth, 0, 0, 0);
}

static inline Attach attach_transient_depth(Image transient_depth, float depth) {
    return (Attach){ .image = SUB(transient_depth), .load = VM_CLEAR,
                       .store = VM_STORE_DISCARD, .clear = { depth, 0, 0, 0 } };
}

// Intended read-only depth attachment. Sampling simultaneously also requires
// compatible layouts and valid Vulkan synchronization; backend work is TBD.
static inline Attach attach_depth_read(Image img) {
    return (Attach){ .image = SUB(img), .load = VM_LOAD, .store = VM_STORE,
                       .read_only = true };
}

static inline Attach attach_sub(ImageSub sub, VmLoad load, VmStore store) {
    return (Attach){ .image = sub, .load = load, .store = store };
}

// The default includes both FRAGMENT and COMPUTE, matching the pasted API.
// For an exact fragment-only declaration use use_image(..., STAGE_FRAGMENT).
// The implementation intersects the mask with the active pass kind.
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

// Declare a color input also named by the subpass topology. Subpass dependencies
// use VK_DEPENDENCY_BY_REGION_BIT; merging is not guaranteed.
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
// Compute and graphics indirect argument read. In a compute pass this may
// overlap a storage declaration when a dispatch generates its own arguments.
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

// Explicit command-buffer & manual-barrier HAL (zero implicit barriers).
typedef struct GpuCmd GpuCmd;

typedef struct GpuRenderPassAttach {
    ImageSub      image;
    ImageSub      resolve;
    ResolveMode   resolve_mode;
    VmLoad        load;
    VmStore       store;
    VkImageLayout initial_layout;
    VkImageLayout final_layout;
    float         clear[4];
    bool          read_only;
} GpuRenderPassAttach;

typedef struct GpuRenderPassDesc {
    uint32_t            width, height;
    GpuRenderPassAttach colors[MAX_COLOR_ATTACHMENTS];
    uint32_t            color_count;
    GpuRenderPassAttach depth;
    bool                has_depth;
    SubpassDesc         subpasses[MAX_SUBPASSES];
    uint32_t            subpass_count;
    uint32_t            view_mask;
} GpuRenderPassDesc;

GpuCmd  *gpu_cmd_begin(Gpu *g);
void     gpu_cmd_barrier(GpuCmd *cmd, const VkDependencyInfo *dep);
Pass    *gpu_cmd_begin_graphics(GpuCmd *cmd, const GpuRenderPassDesc *desc);
void     gpu_cmd_end_graphics(GpuCmd *cmd, Pass *p);
Pass    *gpu_cmd_begin_compute(GpuCmd *cmd, Pipe pipe);
void     gpu_cmd_end_compute(GpuCmd *cmd, Pass *p);
bool     gpu_cmd_end_and_submit(Gpu *g, GpuCmd *cmd);
VkImage  gpu_raw_image(const Gpu *g, Image img);
VkBuffer gpu_raw_buffer(const Gpu *g, Buffer b);
uint32_t gpu_image_mips(const Gpu *g, Image img);
void     gpu_mark_image_layout(Gpu *g, Image img, VkImageLayout layout,
                               VkPipelineStageFlags2 stages, VkAccessFlags2 access);

// Resolves (pipe, state, pass format) to a cached static VkPipeline and binds
// it. This never emits a vkCmdSet*EXT call.
void bind_pipe(Pass *p, Pipe pipe);
void set_state(Pass *p, DrawState state);

// Stream 0 carries positions for IDVS, stream 1 everything else.
void bind_vertex_buffers(Pass *p, Range stream0_positions, Range stream1_attributes);
void bind_index_buffer(Pass *p, Range indices, IndexType index_type);

// Binds a uniform range; hardware behavior is device-dependent.
void bind_uniform_buffer(Pass *p, Range uniform_range);
// Set 3, binding 0. The range must be declared with use_storage_buffer(),
// or as a generic shader read for read-only access. Rebinding snapshots the
// descriptor for prior commands; writes must be declared as ACC_WRITE/RW.
void bind_storage_buffer(Pass *p, Range storage_range);
// Fixed set-0 sampled image, set-1 sampler and set-2 storage image bindings
// work without descriptor indexing. Images must have a matching ImageUse.
// Each bind snapshots element 0; up to 64 snapshots per set per pass.
// On a bindless device these replace that set until bind_bindless_resources().
void bind_sampled_image(Pass *p, ImageSub image);
void bind_sampler(Pass *p, Sampler sampler);
void bind_storage_image(Pass *p, ImageSub image);
void bind_bindless_resources(Pass *p);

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

// Indirect commands require firstInstance == 0 unless
// GpuInfo.draw_indirect_first_instance is true. Multi-draws may be split into individual commands. DrawIndex shaders need multi_draw_indirect for multi-draw and
// cannot use split storage-writing multi-draws. BaseVertex/BaseInstance are
// supported when shader_draw_parameters is true.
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

// Optional single-queue buffer upload. Unlike the synchronous Upload API,
// this copies source bytes into dedicated staging before return and submits
// without waiting for the queue. Supports standalone buffers only (not arena
// backing buffers), at most 16 live tickets and 256 MiB of in-flight payload.
// The source pointer can be reused after return; if it aliases mapped GPU
// memory, the caller must first ensure that range is safe for CPU access. Keep
// the destination alive; its destruction waits for device idle. Same-queue
// later pass uses must be declared as usual and are ordered by backend
// barriers. Direct mapped CPU access must not race this or any other GPU work.
// Poll/wait or gpu_wait_idle retires completed staging; tickets occupy slots
// until released. Not valid inside an open pass/upload. On submission/device
// loss the destination contents may be indeterminate; recover the device
// rather than assuming an upload succeeded. No async image upload is provided.
#define MAX_UPLOAD_TICKETS 16u
#define MAX_UPLOAD_IN_FLIGHT_BYTES (UINT64_C(256) * 1024u * 1024u)
typedef enum UploadTicketStatus {
    UPLOAD_TICKET_ERROR = 0, UPLOAD_TICKET_PENDING, UPLOAD_TICKET_COMPLETE
} UploadTicketStatus;
UploadTicket upload_buffer_async(Gpu *g, Range dst, const void *data);
// Poll does not wait for GPU completion; wait uses a nanosecond timeout
// (UINT64_MAX = infinite). Poll may perform host-side resource destruction.
// ERROR includes invalid/stale handles and Vulkan failures; see gpu_error().
UploadTicketStatus upload_ticket_poll(Gpu *g, UploadTicket ticket);
UploadTicketStatus upload_ticket_wait(Gpu *g, UploadTicket ticket, uint64_t timeout_ns);
// Release requires a completed ticket and invalidates the handle. A pending or
// failed ticket cannot be released. The ticket is scoped to the Gpu that made
// it; never use it with another Gpu. Checked Gpu teardown retires all resources.
bool upload_ticket_release(Gpu *g, UploadTicket ticket);

// Existing synchronous Upload behavior is unchanged.
// Resource creation (image_create) is forbidden while an upload batch is open.
Upload *upload_begin(Gpu *g);
void    upload_end(Gpu *g, Upload *u);

void upload_buffer(Upload *u, Range dst, DataSpan src);
// Whole mip/layer or 3-D mip; depth or stencil aspect is selected by ImageSub.
// D24S8 aspect uploads/copies require the destination already initialized.
void upload_image(Upload *u, ImageSub dst, DataSpan src);
void copy_buffer(Upload *u, Range src, Range dst);
void copy_image(Upload *u, ImageSub src, ImageSub dst);
// Requires transfer source/destination usage and initialized base mip per layer.
void generate_mips(Upload *u, Image img);

// These calls wait for queued GPU work and copy into host memory before return.
// The sync suffix is explicit because this API currently has no async readback.
Readback *readback_buffer_sync(Gpu *g, Range src);
// Whole initialized mip aspect/layer or 3-D mip.
Readback *readback_image_sync(Gpu *g, ImageSub src);
DataSpan  readback_data(const Gpu *g, const Readback *r);
void        readback_destroy(Gpu *g, Readback *r);

// ============================================================
// 18. PROFILING AND BANDWIDTH TELEMETRY
// ============================================================

typedef struct ProfileScope {
    const char *name;
    float gpu_ms;
    float cpu_ms;
    bool gpu_valid; // false when disabled, pending, unclosed, or unavailable
} ProfileScope;

// Completed async frame profile: names are copied, and an unavailable timing
// is never represented as a valid zero. GPU time excludes presentation; CPU
// frame time includes the queue-present call.
typedef struct GpuProfileScope {
    char name[128];
    float gpu_ms, cpu_ms;
    bool gpu_valid, cpu_valid;
} GpuProfileScope;
typedef struct GpuProfileResult {
    uint64_t frame_id;
    float frame_gpu_ms, frame_cpu_ms;
    bool frame_gpu_valid;
    uint32_t scope_count;
    GpuProfileScope scopes[MAX_PROFILE_SCOPES];
} GpuProfileResult;

// Details for one successfully submitted pass that was split. Attachment
// operations are what the caller declared, not proof of on-chip execution.
// Names are copied and truncated; no attachment bandwidth is measured here.
typedef struct SplitAttachmentStats {
    Format format;
    VmLoad load;
    VmStore store;
    bool resolve;
} SplitAttachmentStats;

typedef struct SplitPassStats {
    char name[64];
    uint32_t width, height;
    SampleCount samples;
    uint32_t storage_splits;       // barriers between storage-writing draws
    uint32_t indirect_count_splits; // suspend for indirect-count expansion
    uint32_t color_count;
    SplitAttachmentStats colors[MAX_COLOR_ATTACHMENTS];
    bool has_depth;
    SplitAttachmentStats depth;
} SplitPassStats;

// Counts calls made by vk_mobile, including failed calls. These potentially
// blocking operations may return immediately; counts are not wait durations.
// Driver-internal waits, application Vulkan calls and Android sync-fd polls are
// not included. Query calls count only VK_QUERY_RESULT_WAIT_BIT requests.
typedef struct WaitStats {
    uint64_t device_idle_calls;
    uint64_t queue_idle_calls;
    uint64_t frame_fence_calls;
    uint64_t query_wait_calls;
    uint64_t acquire_calls;
    uint64_t present_calls;
    uint64_t upload_fence_calls; // upload_ticket_wait calls, including zero timeout and failures
} WaitStats;

typedef struct FrameStats {
    uint64_t frame_id;            // 1-based successful frame_begin sequence; 0 before the first frame
    float frame_gpu_ms;
    float frame_cpu_ms;
    bool frame_gpu_valid;         // async results use gpu_profile_result instead
    // Starts with frame_begin's fence/acquire work and accumulates until the
    // next frame_begin reset, including calls between frames. Failed attempts
    // are counted; no timing or assertion that the call actually blocked.
    WaitStats waits;

    uint32_t draw_calls;
    uint32_t dispatches;
    uint32_t pipeline_binds;
    uint32_t barriers_emitted;      // number of recorded dependency commands
    // Successful submitted graphics passes only. Totals include passes omitted
    // from split_passes when the fixed detail capacity is exceeded. Like other
    // FrameStats counters, reset at frame_begin; outside a frame they accumulate.
    uint32_t pass_splits;
    uint32_t split_pass_count;
    uint32_t split_passes_dropped;
    SplitPassStats split_passes[MAX_SPLIT_PASS_STATS];
    // True when enabled and every pass submission/query in this stats interval
    // succeeded; zero is valid if no passes were submitted. A submission or
    // query failure invalidates all accumulated counters until the next reset.
    bool pipeline_stats_valid;
    uint64_t vertex_shader_invocations;
    uint64_t fragment_shader_invocations;
    uint64_t compute_shader_invocations;

    // Not currently measured. The independent validity flags are false, so
    // zero must not be interpreted as actual external tile traffic.
    bool external_tile_load_valid, external_tile_store_valid;
    uint64_t external_tile_load_bytes;
    uint64_t external_tile_store_bytes;

    ProfileScope scopes[MAX_PROFILE_SCOPES];
    uint32_t scope_count;
} FrameStats;

// Scopes nest and must close before frame_begin/frame_end. Outside an async
// frame, GPU profiling uses the synchronous path. During an async frame, GPU
// timings are pending in frame_stats and appear in gpu_profile_result later.
void profile_begin(Gpu *g, const char *name);
void profile_end(Gpu *g);

FrameStats frame_stats(const Gpu *g);
// Nonblocking snapshot of the newest completed async profile. Results become
// available when a frame slot is retired (reuse or gpu_wait_idle); false means
// none has completed. The copy remains valid across later frames. Intermediate
// results may be superseded; this is not a queue of every frame.
bool gpu_profile_result(const Gpu *g, GpuProfileResult *out);

// ============================================================
// 20. ASSET / FILE / TEXTURE LOADING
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

#endif // VK_MOBILE_H
