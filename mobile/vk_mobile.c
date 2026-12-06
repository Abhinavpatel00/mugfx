// Vulkan implementation; see vk_mobile.h for current constraints.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "vk_mobile.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mu/mu_vm_arena.h"
#include "mu/mu_perf.h"
#include "mu/mu_offset_allocator.h"
#ifndef VK_MOBILE_EXTERNAL_OA
#include "mu/mu_offset_allocator.c"
#endif
#ifdef VK_MOBILE_WITH_SHADERC
#include <shaderc/shaderc.h>
#endif
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
#include "external/spirv-reflect/spirv_reflect.h"
#endif
#ifdef __ANDROID__
#include <android/asset_manager.h>
#include <android/log.h>
#endif
#ifdef __ANDROID__
#include <vulkan/vulkan_android.h>
#include <errno.h>
#include <poll.h>
typedef struct HardwareBufferDescription {
    uint32_t width, height, layers, format;
    uint64_t usage;
    uint32_t stride, reserved0;
    uint64_t reserved1;
} HardwareBufferDescription;
extern void AHardwareBuffer_describe(const struct AHardwareBuffer *, HardwareBufferDescription *);
#endif

// Use mu_lib's virtual-memory arena for persistent, temporary and frame
// lifetimes. Vulkan and the loader manage their own internal allocations.
// Internal arena pointers are always non-null. Marks come from the same live
// arena and are rewound in LIFO order; allocation failure is still checked.
typedef mu_vm_arena HostArena;
static bool host_arena_create(HostArena *arena, size_t capacity) {
    size_t page = mu_vm_page_size();
    if (capacity > SIZE_MAX - (page - 1)) return false;
    return mu_vm_arena_init(arena, capacity, 64u << 10);
}
static void host_arena_destroy(HostArena *arena) {
    mu_vm_arena_destroy(arena);
}
static void *host_arena_push(HostArena *arena, size_t size) {
    const size_t align = _Alignof(max_align_t);
    if (arena->head > SIZE_MAX - (align - 1)) return NULL;
    void *p = mu_vm_arena_alloc(arena, size, align);
    if (p) memset(p, 0, size);
    return p;
}
static void host_arena_reset_to(HostArena *arena, size_t mark) {
    arena->head = mark;
}

#define BUFFER_CAPACITY 1024u
#define SHADER_CAPACITY 256u
#define IMAGE_CAPACITY 512u
#define SAMPLER_CAPACITY 256u
#define BUFFER_SEGMENT_CAPACITY 64u
#define VIEW_CACHE_CAP 512u
#define RP_CACHE_CAP 64u
#define FB_CACHE_CAP 64u
#define PASS_IMG_CACHE_CAP 128u
#define PASS_SAMP_CACHE_CAP 64u
#define PASS_BUF_CACHE_CAP 128u
#define PROFILE_QUERIES (2u + 2u * MAX_PROFILE_SCOPES)

typedef struct ViewCacheKey {
    uint32_t img_index, img_gen;
    uint16_t mip, mips, layer, layers;
    uint32_t aspect, view_type;
} ViewCacheKey;
typedef struct ViewCacheEntry {
    ViewCacheKey key;
    VkImageView view;
    uint8_t occupied;
} ViewCacheEntry;
typedef struct RpCacheKey {
    PassFormat format;
    SampleCount samples;
    VkAttachmentDescription attachments[2 * MAX_COLOR_ATTACHMENTS + 2];
    uint32_t attachment_count;
    uint8_t any_resolve, depth_read_only;
} RpCacheKey;
typedef struct RpCacheEntry {
    RpCacheKey key;
    VkRenderPass pass;
    uint8_t occupied;
} RpCacheEntry;
typedef struct FbCacheKey {
    VkRenderPass render_pass;
    uint32_t width, height, view_count;
    VkImageView views[2 * MAX_COLOR_ATTACHMENTS + 2];
} FbCacheKey;
typedef struct FbCacheEntry {
    FbCacheKey key;
    VkFramebuffer framebuffer;
    uint8_t occupied;
} FbCacheEntry;
typedef struct PassExtraPool {
    VkDescriptorPool pool;
    struct PassExtraPool *next;
} PassExtraPool;
typedef struct PassImgKey {
    uint32_t img_index, img_gen;
    uint16_t mip, mips, layer, layers;
    uint8_t storage;
} PassImgKey;
typedef struct PassImgBind {
    PassImgKey key;
    VkDescriptorSet set;
    uint8_t used;
} PassImgBind;
typedef struct PassSampKey {
    uint32_t index, gen;
} PassSampKey;
typedef struct PassSampBind {
    PassSampKey key;
    VkDescriptorSet set;
    uint8_t used;
} PassSampBind;
typedef struct PassBufKey {
    uint32_t buf_index, buf_gen;
    uint64_t offset, size;
    uint8_t storage;
} PassBufKey;
typedef struct PassBufBind {
    PassBufKey key;
    VkDescriptorSet set;
    uint8_t used;
} PassBufBind;
typedef struct ImageState {
    VkImageLayout layout;
    VkPipelineStageFlags2 stages;
    VkAccessFlags2 access;
    bool defined;
} ImageState;
#define OA_POOL_CAPACITY      64u
#define OA_DEFAULT_BLOCK_SIZE (16u * 1024u * 1024u)
#define OA_MAX_ALLOCS_PER_POOL 4096u
#define OA_EMPTY_POOL_KEEP    4u

typedef struct OaPool {
    VkDeviceMemory memory;
    void *mapped;
    uint32_t size;
    uint32_t memory_type;
    uint32_t live_allocs;
    uint64_t last_empty_seq;
    bool is_linear;
    bool needs_map;
    bool coherent;
    bool active;
    OA_Allocator oa;
} OaPool;

typedef struct OaAllocHandle {
    VkDeviceMemory memory;
    VkDeviceSize offset;
    VkDeviceSize size;
    VkDeviceSize pool_size;
    void *mapped;
    uint32_t pool_index;
    OA_Allocation oa_alloc;
    bool dedicated;
    bool coherent;
} OaAllocHandle;

typedef struct ImageSlot {
    VkImage image;
    OaAllocHandle alloc;
    char name[40];
    uint32_t generation;
    uint32_t width, height, depth, layers, mips, usage;
    Format format;
    SampleCount samples;
    bool swapchain_image, frame_sized, imported;
    ImageDesc desc;
    HostArena state_arena;
    ImageState *states;
} ImageSlot;
typedef struct SamplerSlot { VkSampler sampler; uint32_t generation; uint32_t descriptor_id; } SamplerSlot;
typedef struct DescriptorImage { VkImageView view; ImageSub sub; } DescriptorImage;
typedef struct PassImageView { VkImageView view; struct PassImageView *next; } PassImageView;

typedef struct ShaderSlot {
    VkShaderModule module;
    StageFlags stage;
    bool draw_index;
    char entry[128];
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
    SpvReflectShaderModule reflect;
#endif
} ShaderSlot;
typedef struct PipeSlot {
    VkPipeline pipeline;
    uint32_t generation;
    bool graphics, draw_index;
    DrawState state;
    PassFormat format;
    uint32_t vertex_bindings;
    PipeDesc desc;
    char vertex_entry[128], fragment_entry[128];
} PipeSlot;
typedef struct PipeVariant {
    VkPipeline pipeline;
    Pipe owner;
    DrawState state;
    PassFormat format;
} PipeVariant;

typedef struct BufferSegment {
    uint64_t begin, end;
    VkPipelineStageFlags2 stages;
    VkAccessFlags2 access;
} BufferSegment;
typedef struct BufferSlot {
    VkBuffer buffer;
    OaAllocHandle alloc;
    VkDeviceSize size;
    VkBufferUsageFlags usage;
    VkPipelineStageFlags2 writer_stages;
    VkAccessFlags2 writer_access;
    HostArena state_arena;
    BufferSegment *segments;
    uint32_t segment_count;
    void *mapped;
    uint32_t generation;
    bool coherent;
    bool expose_mapping;
    bool flush_pending;
    uint64_t flush_lo, flush_hi;
} BufferSlot;

typedef struct PassScratch {
    HostArena arena;
    struct PassScratch *next;
    VkBuffer buffer;
    VkDeviceMemory memory;
    VkDescriptorPool pool;
    VkDescriptorSet set;
} PassScratch;
typedef struct RetiredPass {
    HostArena arena;
    struct RetiredPass *next;
    VkCommandBuffer command;
    VkRenderPass render_pass, continuation_pass;
    VkFramebuffer framebuffer;
    VkDescriptorPool pools[6];
    PassExtraPool *extra_pools;
    PassScratch *scratch;
    uint32_t view_count;
    VkImageView *views;
} RetiredPass;
typedef struct RetiredDestroy {
    HostArena arena;
    struct RetiredDestroy *next;
    VkBuffer buffer;
    VkImage image;
    OaAllocHandle alloc;
    HostArena state_arena;
    uint32_t view_count, fb_count;
    VkImageView *views;
    VkFramebuffer *fbs;
} RetiredDestroy;
typedef struct FrameSlot {
    VkFence fence;
    VkSemaphore acquire;
    VkCommandBuffer final_command;
    VkCommandBuffer profile_commands[PROFILE_QUERIES];
    uint32_t profile_command_count;
    RetiredPass *passes;
    RetiredDestroy *retired_destroys;
    Buffer transient;
    bool submitted, profile_pending;
    uint64_t profile_started, profile_closed, profile_cpu_closed;
    GpuProfileResult profile;
} FrameSlot;

typedef struct MemoryRecord {
    VkDeviceMemory memory;
    VkDeviceSize bytes;
    uint32_t type;
} MemoryRecord;

typedef struct UploadTicketSlot {
    VkBuffer staging;
    OaAllocHandle alloc;
    VkCommandBuffer command;
    VkFence fence;
    Buffer dst_buffer;
    uint64_t bytes;
    uint32_t generation;
    // 0 free; 1 pending; 2 complete; 3 failed/orphan after device loss.
    uint8_t state;
} UploadTicketSlot;

struct Gpu {
    HostArena persistent_arena;
    HostArena scratch_arena;
    HostArena frame_arena;
    HostArena memory_tracking_arena;
    MemoryRecord *memory_records;
    GpuMemoryStats *memory_stats;
    Readback *readbacks;
    Buffer arena_buffers[3];
    Buffer transfer_staging;
    UploadTicketSlot upload_tickets[MAX_UPLOAD_TICKETS];
    uint64_t upload_in_flight_bytes;
    bool upload_device_lost;
    VkResult last_idle_result;
    uint64_t arena_capacities[3];
    ArenaStats arena_counters[3];
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkSemaphore image_available, render_complete;
    VkSemaphore present_semaphores[16];
    FrameSlot frames[FRAMES_IN_FLIGHT];
    uint32_t frame_slot, next_frame_slot;
    bool async_frames;
    Image swap_images[16];
    uint32_t swap_count, swap_index;
    VkSurfaceTransformFlagBitsKHR swap_transform;
    bool frame_active, surface_enabled, swapchain_enabled, vsync, pre_rotate, resizing_images;
    bool hardware_buffer_enabled, sampler_anisotropy, texture_etc2, texture_astc, has_memory_budget;
    uint64_t oa_pool_seq;
#ifdef __ANDROID__
    bool external_ycbcr_copy;
    PFN_vkCmdPushDescriptorSetKHR cmd_push_descriptor;
#endif
    bool vertex_stores, fragment_stores;
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
    VkPhysicalDeviceFeatures shader_features;
#endif
    VkCommandPool command_pool;
    VkPipelineLayout pipeline_layout;
    VkDescriptorSetLayout descriptor_layouts[10];
    uint32_t descriptor_layout_count;
    VkDescriptorPool descriptor_pool;
    VkDescriptorSet descriptor_sets[3];
    DescriptorImage *sampled_descriptors, *storage_descriptors;
    uint32_t *sampler_descriptors;
    uint32_t sampled_capacity, storage_capacity, sampler_capacity;
    bool bindless;
    uint32_t api_version;
    PFN_vkCmdPipelineBarrier2 cmd_barrier2;
    PFN_vkCreateRenderPass2 create_render_pass2;
    PFN_vkCmdDrawIndexedIndirectCount cmd_draw_indexed_indirect_count;
    VkPipelineCache pipeline_cache;
    VkDescriptorSetLayout count_set_layout;
    VkPipelineLayout count_pipeline_layout;
    VkPipeline count_pipeline;
    VkQueryPool timestamp_pool, pipeline_stats_pool;
    uint32_t timestamp_bits, profile_depth;
    uint32_t profile_stack[MAX_PROFILE_SCOPES];
    uint64_t profile_start[MAX_PROFILE_SCOPES], frame_start, profile_started;
    char profile_names[MAX_PROFILE_SCOPES][128];
    uint64_t next_frame_id;
    bool standalone_query_ready, completed_profile_valid;
    GpuProfileResult completed_profile;
    ShaderSlot shaders[SHADER_CAPACITY];
    PipeSlot pipes[MAX_PIPELINES];
    PipeVariant variants[MAX_PIPELINES];
    ImageSlot images[IMAGE_CAPACITY];
    SamplerSlot samplers[SAMPLER_CAPACITY];
    Pass *active_pass;
    FrameStats stats;
    uint32_t queue_family;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceMemoryProperties memory_properties;
    OaPool oa_pools[OA_POOL_CAPACITY];
    BufferSlot buffers[BUFFER_CAPACITY];
    ViewCacheEntry view_cache[VIEW_CACHE_CAP];
    RpCacheEntry rp_cache[RP_CACHE_CAP];
    FbCacheEntry fb_cache[FB_CACHE_CAP];
    uint32_t view_cache_count, rp_cache_count, fb_cache_count;
    char error[320];
    GpuInfo info;
    bool upload_open;
    bool multi_draw_indirect;
};

struct Pass {
    Gpu *gpu;
    VkCommandBuffer command;
    Pipe pipe;
    DrawState state;
    PassFormat format;
    uint32_t dispatches, draws, pipeline_binds, barriers, subpass_first_draw;
    SplitPassStats split_stats;
    bool failed, graphics, depth_read_only, graphics_storage_write, compute_indirect_read, manual_mode;
    bool owns_render_pass, owns_continuation_pass, owns_framebuffer;
    uint32_t width, height;
    VkRenderPass render_pass, continuation_pass;
    VkFramebuffer framebuffer;
    VkDescriptorPool uniform_pool, storage_pool, input_pool, image_pools[3];
    PassExtraPool *extra_pools;
    PassImageView *extra_views;
    PassScratch *scratch;
    SubpassDesc subpasses[MAX_SUBPASSES];
    uint32_t subpass_count, subpass_index;
    VkImageView views[2 * MAX_COLOR_ATTACHMENTS + 3];
    bool view_cached[2 * MAX_COLOR_ATTACHMENTS + 3];
    uint32_t view_count;
    ImageState *tracked_states[256];
    ImageState final_states[256];
    uint32_t tracked_count;
    uint32_t attachment_start[2 * MAX_COLOR_ATTACHMENTS + 2];
    uint32_t attachment_count[2 * MAX_COLOR_ATTACHMENTS + 2];
    BufferUse buffer_uses[MAX_BUFFER_USES];
    ImageUse image_uses[MAX_IMAGE_USES];
    uint32_t buffer_use_count, image_use_count;
    uint32_t bound_vertex_bindings;
    Range vertex_ranges[MAX_VERTEX_BUFFERS];
    VkDescriptorSet bound_sets[10];
    PassImgBind img_binds[PASS_IMG_CACHE_CAP];
    PassSampBind samp_binds[PASS_SAMP_CACHE_CAP];
    PassBufBind buf_binds[PASS_BUF_CACHE_CAP];
    VkViewport viewport;
    VkRect2D scissor;
    Range index_range;
    IndexType index_type;
};
struct Upload { Gpu *gpu; };
struct Readback {
    Gpu *owner;
    Readback *next;
    HostArena arena;
    void *bytes;
    size_t size;
};

// Opt-in, bounded bookkeeping only; Vulkan allocation policy and return
// values are unchanged. Once incomplete, freeze counters and expose them as
// unavailable instead of reporting misleading partial totals.
static void memory_account_allocation(Gpu *g, const VkMemoryAllocateInfo *info,
                                      VkResult result, VkDeviceMemory memory) {
    GpuMemoryStats *s = g->memory_stats;
    if (!s->counters_valid) return;
    if (info->memoryTypeIndex >= g->memory_properties.memoryTypeCount) {
        s->counters_valid = false; return;
    }
    GpuMemoryTypeStats *t = &s->types[info->memoryTypeIndex];
    if (s->allocation_calls == UINT64_MAX || t->allocation_calls == UINT64_MAX ||
        (result != VK_SUCCESS && (s->allocation_failures == UINT64_MAX || t->allocation_failures == UINT64_MAX))) {
        s->counters_valid = false; return;
    }
    ++s->allocation_calls; ++t->allocation_calls;
    if (result != VK_SUCCESS) { ++s->allocation_failures; ++t->allocation_failures; return; }
    uint32_t index = 0;
    while (index < GPU_MEMORY_TRACK_CAPACITY && g->memory_records[index].memory) ++index;
    if (!memory || index == GPU_MEMORY_TRACK_CAPACITY || s->live_allocations == UINT64_MAX ||
        t->live_allocations == UINT64_MAX || s->live_bytes > UINT64_MAX - info->allocationSize ||
        t->live_bytes > UINT64_MAX - info->allocationSize) {
        s->counters_valid = false; return;
    }
    g->memory_records[index] = (MemoryRecord){memory, info->allocationSize, info->memoryTypeIndex};
    ++s->live_allocations; ++t->live_allocations;
    s->live_bytes += info->allocationSize; t->live_bytes += info->allocationSize;
    if (s->peak_allocations < s->live_allocations) s->peak_allocations = s->live_allocations;
    if (t->peak_allocations < t->live_allocations) t->peak_allocations = t->live_allocations;
    if (s->peak_bytes < s->live_bytes) s->peak_bytes = s->live_bytes;
    if (t->peak_bytes < t->live_bytes) t->peak_bytes = t->live_bytes;
}
static void memory_account_free(Gpu *g, VkDeviceMemory memory) {
    GpuMemoryStats *s = g->memory_stats;
    if (!s->counters_valid || !memory) return;
    uint32_t index = 0;
    while (index < GPU_MEMORY_TRACK_CAPACITY && g->memory_records[index].memory != memory) ++index;
    if (index == GPU_MEMORY_TRACK_CAPACITY) { s->counters_valid = false; return; }
    MemoryRecord rec = g->memory_records[index];
    GpuMemoryTypeStats *t = &s->types[rec.type];
    if (!s->live_allocations || !t->live_allocations || s->live_bytes < rec.bytes || t->live_bytes < rec.bytes) {
        s->counters_valid = false; return;
    }
    --s->live_allocations; --t->live_allocations;
    s->live_bytes -= rec.bytes; t->live_bytes -= rec.bytes;
    g->memory_records[index] = (MemoryRecord){0};
}
static VkResult backend_allocate_memory(Gpu *g, const VkMemoryAllocateInfo *info, VkDeviceMemory *memory) {
    VkResult result = vkAllocateMemory(g->device, info, NULL, memory);
    if (g->memory_stats && g->memory_stats->counters_valid)
        memory_account_allocation(g, info, result, result == VK_SUCCESS ? *memory : VK_NULL_HANDLE);
    return result;
}
static void backend_free_memory(Gpu *g, VkDeviceMemory memory) {
    if (g->memory_stats && g->memory_stats->counters_valid) memory_account_free(g, memory);
    vkFreeMemory(g->device, memory, NULL);
}

static void log_failure(const char *message, const char *func, int line) {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_ERROR, "vk_mobile", "%s (%s:%d)", message, func, line);
#else
    fprintf(stderr, "vk_mobile: %s (%s:%d)\n", message, func, line);
    fflush(stderr);
#endif
}

// The message is logged where the failure happens, with its source location,
// before any caller can overwrite gpu_error(). Build with VK_MOBILE_FAIL_FAST
// to turn the first recorded failure into an immediate abort.
static void fail_impl(Gpu *g, const char *func, int line, const char *fmt, ...) {
    char message[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof message, fmt, args);
    va_end(args);
    log_failure(message, func, line);
    if (g) snprintf(g->error, sizeof g->error, "%s (%s:%d)", message, func, line);
#ifdef VK_MOBILE_FAIL_FAST
    abort();
#endif
}
#define fail(g, ...) fail_impl((g), __func__, __LINE__, __VA_ARGS__)

static const char *image_label(const Gpu *g, ImageSub sub) {
    if (!sub.image.index || sub.image.index >= IMAGE_CAPACITY) return "invalid";
    const ImageSlot *s = &g->images[sub.image.index];
    if (!s->image || s->generation != sub.image.gen) return "stale";
    return s->name[0] ? s->name : "unnamed";
}

// Synchronization2 scopes used internally are lowered to Vulkan 1.1 scopes
// when synchronization2 is unavailable. Extended split stages/accesses map
// to their conservative legacy equivalents. Each batch is a complete memory
// dependency, keeping temporary storage bounded even for large passes.
static VkPipelineStageFlags legacy_stage(VkPipelineStageFlags2 stage, bool source) {
    VkPipelineStageFlags result = (VkPipelineStageFlags)(stage & UINT32_MAX);
    if (stage & (VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT |
                 VK_PIPELINE_STAGE_2_RESOLVE_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT))
        result |= VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (stage & (VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT))
        result |= VK_PIPELINE_STAGE_VERTEX_INPUT_BIT;
    const VkPipelineStageFlags2 known = (VkPipelineStageFlags2)UINT32_MAX |
        VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT | VK_PIPELINE_STAGE_2_RESOLVE_BIT |
        VK_PIPELINE_STAGE_2_CLEAR_BIT | VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
    if (stage & ~known) result |= VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    return result ? result : source ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
}
static VkAccessFlags legacy_access(VkAccessFlags2 access) {
    VkAccessFlags result = (VkAccessFlags)(access & UINT32_MAX);
    if (access & (VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT)) result |= VK_ACCESS_SHADER_READ_BIT;
    if (access & VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT) result |= VK_ACCESS_SHADER_WRITE_BIT;
    const VkAccessFlags2 known = (VkAccessFlags2)UINT32_MAX | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT |
        VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    if (access & ~known) result |= VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    return result;
}
static void pipeline_barrier(Gpu *g, VkCommandBuffer command, const VkDependencyInfo *info) {
    if (g->cmd_barrier2) { g->cmd_barrier2(command, info); return; }
    enum { BATCH = 32 };
    uint32_t mi = 0, bi = 0, ii = 0;
    while (mi < info->memoryBarrierCount || bi < info->bufferMemoryBarrierCount || ii < info->imageMemoryBarrierCount) {
        VkMemoryBarrier memory[BATCH]; VkBufferMemoryBarrier buffers[BATCH]; VkImageMemoryBarrier images[BATCH];
        uint32_t nm = 0, nb = 0, ni = 0;
        VkPipelineStageFlags src = 0, dst = 0;
        while (mi < info->memoryBarrierCount && nm < BATCH) {
            const VkMemoryBarrier2 *b = &info->pMemoryBarriers[mi++];
            src |= legacy_stage(b->srcStageMask, true); dst |= legacy_stage(b->dstStageMask, false);
            memory[nm++] = (VkMemoryBarrier){.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = legacy_access(b->srcAccessMask), .dstAccessMask = legacy_access(b->dstAccessMask)};
        }
        while (bi < info->bufferMemoryBarrierCount && nb < BATCH) {
            const VkBufferMemoryBarrier2 *b = &info->pBufferMemoryBarriers[bi++];
            src |= legacy_stage(b->srcStageMask, true); dst |= legacy_stage(b->dstStageMask, false);
            buffers[nb++] = (VkBufferMemoryBarrier){.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                .srcAccessMask = legacy_access(b->srcAccessMask), .dstAccessMask = legacy_access(b->dstAccessMask),
                .srcQueueFamilyIndex = b->srcQueueFamilyIndex, .dstQueueFamilyIndex = b->dstQueueFamilyIndex,
                .buffer = b->buffer, .offset = b->offset, .size = b->size};
        }
        while (ii < info->imageMemoryBarrierCount && ni < BATCH) {
            const VkImageMemoryBarrier2 *b = &info->pImageMemoryBarriers[ii++];
            src |= legacy_stage(b->srcStageMask, true); dst |= legacy_stage(b->dstStageMask, false);
            images[ni++] = (VkImageMemoryBarrier){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .srcAccessMask = legacy_access(b->srcAccessMask), .dstAccessMask = legacy_access(b->dstAccessMask),
                .oldLayout = b->oldLayout, .newLayout = b->newLayout, .srcQueueFamilyIndex = b->srcQueueFamilyIndex,
                .dstQueueFamilyIndex = b->dstQueueFamilyIndex, .image = b->image, .subresourceRange = b->subresourceRange};
        }
        vkCmdPipelineBarrier(command, src, dst, info->dependencyFlags, nm, memory, nb, buffers, ni, images);
    }
}

// Frame submissions may overlap on the host. A conservative inter-pass
// dependency orders all GPU reads and writes, including WAR hazards that the
// range tracker (which records writers) cannot otherwise represent.
static void async_pass_dependency(Gpu *g, VkCommandBuffer command) {
    if (!g->async_frames) return;
    VkMemoryBarrier2 barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1, .pMemoryBarriers = &barrier};
    pipeline_barrier(g, command, &dep);
}

static bool has_layer(Gpu *g, const char *name) {
    uint32_t n = 0;
    if (vkEnumerateInstanceLayerProperties(&n, NULL) != VK_SUCCESS) return false;
    size_t mark = g->scratch_arena.head;
    if (n > g->scratch_arena.region.reserved / sizeof(VkLayerProperties)) return false;
    VkLayerProperties *layers = n ? host_arena_push(&g->scratch_arena, (size_t)n * sizeof *layers) : NULL;
    if (n && !layers) return false;
    VkResult result = vkEnumerateInstanceLayerProperties(&n, layers);
    bool found = false;
    if (result == VK_SUCCESS)
        for (uint32_t i = 0; i < n; ++i) if (strcmp(layers[i].layerName, name) == 0) found = true;
    host_arena_reset_to(&g->scratch_arena, mark);
    return found;
}

static bool find_graphics_queue(Gpu *g, VkPhysicalDevice physical, uint32_t *out) {
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    size_t mark = g->scratch_arena.head;
    if (count > g->scratch_arena.region.reserved / sizeof(VkQueueFamilyProperties)) return false;
    VkQueueFamilyProperties *families = count ? host_arena_push(&g->scratch_arena, (size_t)count * sizeof *families) : NULL;
    if (count && !families) return false;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        if (families[i].queueCount && (families[i].queueFlags & required) == required) {
            *out = i; found = true; break;
        }
    }
    host_arena_reset_to(&g->scratch_arena, mark);
    return found;
}

Gpu *gpu_create(const GpuDesc *desc) {
    if (!desc || (desc->enable_gpu_based_validation && desc->enable_debug_printf) ||
        (desc->initial_pipeline_cache.size && !desc->initial_pipeline_cache.data)) return NULL;
    if (desc->size_of_cpu_pool > SIZE_MAX) return NULL;
    size_t persistent_capacity = desc->size_of_cpu_pool ? (size_t)desc->size_of_cpu_pool : (2u << 20);
    HostArena root = {0};
    if (!host_arena_create(&root, persistent_capacity)) return NULL;
    Gpu *g = host_arena_push(&root, sizeof *g);
    if (!g) { host_arena_destroy(&root); return NULL; }
    g->persistent_arena = root;
    g->async_frames = desc->enable_async_frames && !desc->enable_pipeline_stats;
    g->arena_capacities[ARENA_DEVICE] = desc->size_of_gpu_pool ? desc->size_of_gpu_pool : (16u << 20);
    g->arena_capacities[ARENA_TRANSIENT] = desc->size_of_transient_pool ? desc->size_of_transient_pool : (4u << 20);
    g->arena_capacities[ARENA_STAGING] = desc->size_of_staging_pool ? desc->size_of_staging_pool : (8u << 20);
    if (!host_arena_create(&g->frame_arena, 1u << 20) ||
        !host_arena_create(&g->scratch_arena, 64u << 20)) goto error;
    if (desc->enable_memory_tracking) {
        size_t record_bytes = GPU_MEMORY_TRACK_CAPACITY * sizeof *g->memory_records;
        size_t bytes = record_bytes + sizeof *g->memory_stats + _Alignof(max_align_t);
        if (!host_arena_create(&g->memory_tracking_arena, bytes) ||
            !(g->memory_stats = host_arena_push(&g->memory_tracking_arena, sizeof *g->memory_stats)) ||
            !(g->memory_records = host_arena_push(&g->memory_tracking_arena, record_bytes))) goto error;
        g->memory_stats->tracking_enabled = true;
        g->memory_stats->counters_valid = true;
    }
    bool validation = desc->enable_validation || desc->enable_gpu_based_validation || desc->enable_debug_printf;
    if (validation && !has_layer(g, "VK_LAYER_KHRONOS_validation")) goto error;
    uint32_t loader_version = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion(&loader_version) != VK_SUCCESS || loader_version < VK_API_VERSION_1_1) goto error;
    uint32_t instance_version = loader_version < VK_API_VERSION_1_3 ? loader_version : VK_API_VERSION_1_3;
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = desc->name ? desc->name : "vk_mobile", .apiVersion = instance_version };
    const char *layer = "VK_LAYER_KHRONOS_validation";
    const char *wanted_extensions[] = { VK_KHR_SURFACE_EXTENSION_NAME, "VK_KHR_android_surface",
        "VK_KHR_xcb_surface", "VK_KHR_xlib_surface", "VK_KHR_wayland_surface",
        "VK_KHR_win32_surface", "VK_EXT_metal_surface", "VK_EXT_headless_surface" };
    const char *instance_extensions[sizeof wanted_extensions / sizeof wanted_extensions[0] + 1];
    uint32_t extension_count = 0, property_count = 0;
    if (vkEnumerateInstanceExtensionProperties(NULL, &property_count, NULL) != VK_SUCCESS) goto error;
    VkExtensionProperties *extension_props = property_count ? host_arena_push(&g->scratch_arena,
        property_count * sizeof *extension_props) : NULL;
    if (property_count && !extension_props) goto error;
    if (vkEnumerateInstanceExtensionProperties(NULL, &property_count, extension_props) != VK_SUCCESS) goto error;
    for (size_t i = 0; i < sizeof wanted_extensions / sizeof wanted_extensions[0]; ++i)
        for (uint32_t j = 0; j < property_count; ++j)
            if (!strcmp(wanted_extensions[i], extension_props[j].extensionName)) {
                instance_extensions[extension_count++] = wanted_extensions[i]; break;
            }
    g->surface_enabled = extension_count && !strcmp(instance_extensions[0], VK_KHR_SURFACE_EXTENSION_NAME);
    VkValidationFeatureEnableEXT requested_features[2]; uint32_t requested_count = 0;
    if (desc->enable_gpu_based_validation) requested_features[requested_count++] = VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_EXT;
    if (desc->enable_debug_printf) requested_features[requested_count++] = VK_VALIDATION_FEATURE_ENABLE_DEBUG_PRINTF_EXT;
    if (requested_count) requested_features[requested_count++] = VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_RESERVE_BINDING_SLOT_EXT;
    if (requested_count) {
        uint32_t count = 0;
        if (vkEnumerateInstanceExtensionProperties(layer, &count, NULL) != VK_SUCCESS) goto error;
        VkExtensionProperties *props = count ? host_arena_push(&g->scratch_arena, count * sizeof *props) : NULL;
        if (count && !props) goto error;
        if (vkEnumerateInstanceExtensionProperties(layer, &count, props) != VK_SUCCESS) goto error;
        bool found = false;
        for (uint32_t i = 0; i < count; ++i) if (!strcmp(props[i].extensionName, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME)) found = true;
        if (!found) goto error;
        instance_extensions[extension_count++] = VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME;
    }
    VkValidationFeaturesEXT validation_features = { .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
        .enabledValidationFeatureCount = requested_count, .pEnabledValidationFeatures = requested_features };
    g->vsync = desc->vsync; g->pre_rotate = desc->handle_surface_pre_rotation;
    VkInstanceCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pNext = requested_count ? &validation_features : NULL,
        .pApplicationInfo = &app, .enabledLayerCount = validation ? 1u : 0u,
        .ppEnabledLayerNames = validation ? &layer : NULL,
        .enabledExtensionCount = extension_count, .ppEnabledExtensionNames = instance_extensions };
    if (vkCreateInstance(&ic, NULL, &g->instance) != VK_SUCCESS) goto error;
    uint32_t n = 0;
    if (vkEnumeratePhysicalDevices(g->instance, &n, NULL) != VK_SUCCESS || !n) goto error;
    if (n > g->scratch_arena.region.reserved / sizeof(VkPhysicalDevice)) goto error;
    VkPhysicalDevice *devices = host_arena_push(&g->scratch_arena, (size_t)n * sizeof *devices);
    if (!devices) goto error;
    if (vkEnumeratePhysicalDevices(g->instance, &n, devices) != VK_SUCCESS) goto error;
    for (uint32_t i = 0; i < n; ++i) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(devices[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_1) continue;
        if (find_graphics_queue(g, devices[i], &g->queue_family)) {
            g->physical = devices[i]; g->properties = p;
            g->api_version = p.apiVersion < instance_version ? p.apiVersion : instance_version;
            break;
        }
    }
    host_arena_reset_to(&g->scratch_arena, 0);
    if (!g->physical) goto error;
    if (desc->enable_debug_printf && g->api_version < VK_API_VERSION_1_3) goto error;
    uint32_t device_extension_count = 0;
    if (vkEnumerateDeviceExtensionProperties(g->physical, NULL, &device_extension_count, NULL) != VK_SUCCESS) goto error;
    VkExtensionProperties *device_extensions = device_extension_count ? host_arena_push(&g->scratch_arena,
        device_extension_count * sizeof *device_extensions) : NULL;
    if (device_extension_count && !device_extensions) goto error;
    if (vkEnumerateDeviceExtensionProperties(g->physical, NULL, &device_extension_count, device_extensions) != VK_SUCCESS) goto error;
    bool foreign_memory = false, android_memory = false;
#ifdef __ANDROID__
    bool push_descriptor = false;
#endif
    for (uint32_t i = 0; i < device_extension_count; ++i) {
        if (g->surface_enabled && !strcmp(device_extensions[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) g->swapchain_enabled = true;
        if (!strcmp(device_extensions[i].extensionName, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) foreign_memory = true;
        if (!strcmp(device_extensions[i].extensionName, "VK_ANDROID_external_memory_android_hardware_buffer")) android_memory = true;
        if (!strcmp(device_extensions[i].extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) g->has_memory_budget = true;
#ifdef __ANDROID__
        if (!strcmp(device_extensions[i].extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) push_descriptor = true;
#endif
    }
    host_arena_reset_to(&g->scratch_arena, 0);
    const char *enabled_device_extensions[8]; uint32_t enabled_device_extension_count = 0;
    if (g->swapchain_enabled) enabled_device_extensions[enabled_device_extension_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (g->has_memory_budget) enabled_device_extensions[enabled_device_extension_count++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
#ifdef __ANDROID__
    g->hardware_buffer_enabled = foreign_memory && android_memory;
    if (g->hardware_buffer_enabled) {
        enabled_device_extensions[enabled_device_extension_count++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
        enabled_device_extensions[enabled_device_extension_count++] = VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME;
        if (push_descriptor) enabled_device_extensions[enabled_device_extension_count++] = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    }
#else
    (void)foreign_memory; (void)android_memory;
#endif
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qc = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = g->queue_family, .queueCount = 1, .pQueuePriorities = &priority };
    VkPhysicalDeviceVulkan12Features supported12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceSynchronization2Features supported_sync = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES };
    if (g->api_version >= VK_API_VERSION_1_3) supported12.pNext = &supported_sync;
    VkPhysicalDeviceSamplerYcbcrConversionFeatures supported_ycbcr = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES,
        .pNext = g->api_version >= VK_API_VERSION_1_2 ? &supported12 : NULL };
    VkPhysicalDeviceShaderDrawParametersFeatures supported_draw_parameters = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES, .pNext = &supported_ycbcr };
    VkPhysicalDeviceMultiviewFeatures supported_multiview = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES,
        .pNext = &supported_draw_parameters };
    VkPhysicalDeviceFeatures2 supported = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &supported_multiview };
    vkGetPhysicalDeviceFeatures2(g->physical, &supported);
    VkPhysicalDeviceVulkan12Features enabled12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .drawIndirectCount = supported12.drawIndirectCount,
        .shaderFloat16 = supported12.shaderFloat16 };
    g->bindless = supported12.runtimeDescriptorArray && supported12.descriptorBindingPartiallyBound &&
        supported12.shaderSampledImageArrayNonUniformIndexing && supported12.shaderStorageImageArrayNonUniformIndexing &&
        g->properties.limits.maxBoundDescriptorSets >= 5;
    if (!g->bindless && (desc->bindless_sampled_image_count || desc->bindless_sampler_count || desc->bindless_storage_image_count)) goto error;
    if (g->bindless) {
        enabled12.descriptorIndexing = supported12.descriptorIndexing;
        enabled12.runtimeDescriptorArray = VK_TRUE;
        enabled12.descriptorBindingPartiallyBound = VK_TRUE;
        enabled12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        enabled12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
        g->sampled_capacity = desc->bindless_sampled_image_count ? desc->bindless_sampled_image_count : 64;
        g->sampler_capacity = desc->bindless_sampler_count ? desc->bindless_sampler_count : 32;
        g->storage_capacity = desc->bindless_storage_image_count ? desc->bindless_storage_image_count : 32;
        if (g->sampled_capacity < 2 || g->sampler_capacity < 2 || g->storage_capacity < 2 ||
            g->sampled_capacity > MAX_BINDLESS_TEXTURES || g->sampler_capacity > MAX_BINDLESS_SAMPLERS ||
            g->storage_capacity > MAX_BINDLESS_STORAGE ||
            g->sampled_capacity > g->properties.limits.maxPerStageDescriptorSampledImages ||
            g->sampler_capacity > g->properties.limits.maxPerStageDescriptorSamplers ||
            g->storage_capacity > g->properties.limits.maxPerStageDescriptorStorageImages ||
            (uint64_t)g->sampled_capacity + g->sampler_capacity + g->storage_capacity > g->properties.limits.maxPerStageResources) goto error;
        g->sampled_descriptors = host_arena_push(&g->persistent_arena, g->sampled_capacity * sizeof *g->sampled_descriptors);
        g->storage_descriptors = host_arena_push(&g->persistent_arena, g->storage_capacity * sizeof *g->storage_descriptors);
        g->sampler_descriptors = host_arena_push(&g->persistent_arena, g->sampler_capacity * sizeof *g->sampler_descriptors);
        if (!g->sampled_descriptors || !g->storage_descriptors || !g->sampler_descriptors) goto error;
    }
    VkPhysicalDeviceSynchronization2Features sync = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,
        .pNext = &enabled12, .synchronization2 = supported_sync.synchronization2 };
    VkPhysicalDeviceFeatures enabled = { .robustBufferAccess = supported.features.robustBufferAccess,
        .multiDrawIndirect = supported.features.multiDrawIndirect,
        .drawIndirectFirstInstance = supported.features.drawIndirectFirstInstance,
        .pipelineStatisticsQuery = desc->enable_pipeline_stats ? supported.features.pipelineStatisticsQuery : VK_FALSE,
        .samplerAnisotropy = supported.features.samplerAnisotropy,
        .textureCompressionETC2 = supported.features.textureCompressionETC2,
        .textureCompressionASTC_LDR = supported.features.textureCompressionASTC_LDR,
        .shaderInt64 = supported.features.shaderInt64,
        .fragmentStoresAndAtomics = supported.features.fragmentStoresAndAtomics,
        .vertexPipelineStoresAndAtomics = supported.features.vertexPipelineStoresAndAtomics };
    if (desc->enable_pipeline_stats && !enabled.pipelineStatisticsQuery) goto error;
    if (desc->enable_debug_printf && (!enabled.fragmentStoresAndAtomics || !enabled.vertexPipelineStoresAndAtomics)) goto error;
    g->multi_draw_indirect = enabled.multiDrawIndirect;
    g->sampler_anisotropy = enabled.samplerAnisotropy;
    g->texture_etc2 = enabled.textureCompressionETC2;
    g->texture_astc = enabled.textureCompressionASTC_LDR;
    g->vertex_stores = enabled.vertexPipelineStoresAndAtomics;
    g->fragment_stores = enabled.fragmentStoresAndAtomics;
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
    g->shader_features = enabled;
#endif
    VkPhysicalDeviceSamplerYcbcrConversionFeatures enabled_ycbcr = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES,
        .pNext = supported_sync.synchronization2 ? (void *)&sync :
            (g->api_version >= VK_API_VERSION_1_2 ? (void *)&enabled12 : NULL),
        .samplerYcbcrConversion = supported_ycbcr.samplerYcbcrConversion };
    VkPhysicalDeviceShaderDrawParametersFeatures enabled_draw_parameters = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
        .pNext = &enabled_ycbcr, .shaderDrawParameters = supported_draw_parameters.shaderDrawParameters };
    VkPhysicalDeviceMultiviewFeatures enabled_multiview = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES,
        .pNext = &enabled_draw_parameters, .multiview = supported_multiview.multiview };
    VkDeviceCreateInfo dc = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &enabled_multiview, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc, .pEnabledFeatures = &enabled,
        .enabledExtensionCount = enabled_device_extension_count,
        .ppEnabledExtensionNames = enabled_device_extensions };
    if (vkCreateDevice(g->physical, &dc, NULL, &g->device) != VK_SUCCESS) goto error;
#ifdef __ANDROID__
    if (g->hardware_buffer_enabled && push_descriptor && enabled_ycbcr.samplerYcbcrConversion) {
        g->cmd_push_descriptor = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(g->device, "vkCmdPushDescriptorSetKHR");
        g->external_ycbcr_copy = g->cmd_push_descriptor != NULL;
    }
#endif
    if (g->async_frames) {
        VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        VkSemaphoreCreateInfo semaphore = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
            if (vkCreateFence(g->device, &fence, NULL, &g->frames[i].fence) != VK_SUCCESS ||
                vkCreateSemaphore(g->device, &semaphore, NULL, &g->frames[i].acquire) != VK_SUCCESS) goto error;
        }
    }
    if (supported_sync.synchronization2) {
        g->cmd_barrier2 = (PFN_vkCmdPipelineBarrier2)vkGetDeviceProcAddr(g->device, "vkCmdPipelineBarrier2");
        if (!g->cmd_barrier2) goto error;
    }
    if (g->api_version >= VK_API_VERSION_1_2) {
        g->create_render_pass2 = (PFN_vkCreateRenderPass2)vkGetDeviceProcAddr(g->device, "vkCreateRenderPass2");
        g->cmd_draw_indexed_indirect_count = (PFN_vkCmdDrawIndexedIndirectCount)vkGetDeviceProcAddr(g->device, "vkCmdDrawIndexedIndirectCount");
        if (!g->create_render_pass2 ||
            (enabled12.drawIndirectCount && !g->cmd_draw_indexed_indirect_count)) goto error;
    }
    uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g->physical, &family_count, NULL);
    VkQueueFamilyProperties *families = host_arena_push(&g->scratch_arena, family_count * sizeof *families);
    if (!families) goto error;
    vkGetPhysicalDeviceQueueFamilyProperties(g->physical, &family_count, families);
    g->timestamp_bits = families[g->queue_family].timestampValidBits;
    host_arena_reset_to(&g->scratch_arena, 0);
    if (desc->enable_pipeline_stats) {
        VkQueryPoolCreateInfo stats = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = 1,
            .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT |
                VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT |
                VK_QUERY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS_BIT };
        if (vkCreateQueryPool(g->device, &stats, NULL, &g->pipeline_stats_pool) != VK_SUCCESS) goto error;
    }
    if (desc->enable_graphics_profiler) {
        if (!g->timestamp_bits) goto error;
        VkQueryPoolCreateInfo query = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = PROFILE_QUERIES * (g->async_frames ? FRAMES_IN_FLIGHT + 1u : 1u) };
        if (vkCreateQueryPool(g->device, &query, NULL, &g->timestamp_pool) != VK_SUCCESS) goto error;
    }
    vkGetDeviceQueue(g->device, g->queue_family, 0, &g->queue);
    VkPipelineCacheCreateInfo cache = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = desc->initial_pipeline_cache.size, .pInitialData = desc->initial_pipeline_cache.data };
    if (vkCreatePipelineCache(g->device, &cache, NULL, &g->pipeline_cache) != VK_SUCCESS) goto error;
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = g->queue_family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    if (vkCreateCommandPool(g->device, &pool, NULL, &g->command_pool) != VK_SUCCESS) goto error;
    if (g->bindless) {
        VkDescriptorType types[3] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE };
        uint32_t counts[3] = {g->sampled_capacity, g->sampler_capacity, g->storage_capacity};
        VkDescriptorPoolSize sizes[3];
        for (uint32_t i = 0; i < 3; ++i) {
            VkDescriptorSetLayoutBinding binding = { .binding = 0, .descriptorType = types[i], .descriptorCount = counts[i],
                .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT };
            VkDescriptorBindingFlags flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
            VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags = {
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = 1, .pBindingFlags = &flags };
            VkDescriptorSetLayoutCreateInfo lc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .pNext = &binding_flags, .bindingCount = 1, .pBindings = &binding };
            if (vkCreateDescriptorSetLayout(g->device, &lc, NULL, &g->descriptor_layouts[i]) != VK_SUCCESS) goto error;
            sizes[i] = (VkDescriptorPoolSize){types[i], counts[i]};
        }
        VkDescriptorPoolCreateInfo pc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 3, .poolSizeCount = 3, .pPoolSizes = sizes };
        if (vkCreateDescriptorPool(g->device, &pc, NULL, &g->descriptor_pool) != VK_SUCCESS) goto error;
        VkDescriptorSetAllocateInfo da = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = g->descriptor_pool, .descriptorSetCount = 3, .pSetLayouts = g->descriptor_layouts };
        if (vkAllocateDescriptorSets(g->device, &da, g->descriptor_sets) != VK_SUCCESS) goto error;
    } else {
        // Fixed single descriptors provide the same set ABI on 1.1 devices.
        VkDescriptorType types[3] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
        for (uint32_t i = 0; i < 3; ++i) {
            VkDescriptorSetLayoutBinding binding = {.binding = 0, .descriptorType = types[i], .descriptorCount = 1,
                .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT};
            VkDescriptorSetLayoutCreateInfo info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                .bindingCount = 1, .pBindings = &binding};
            if (vkCreateDescriptorSetLayout(g->device, &info, NULL, &g->descriptor_layouts[i]) != VK_SUCCESS) goto error;
        }
    }
    g->descriptor_layout_count = g->properties.limits.maxBoundDescriptorSets < 10 ?
        g->properties.limits.maxBoundDescriptorSets : 10;
    // Input-attachment layouts share the per-stage and per-layout limits.
    uint32_t input_limit = g->properties.limits.maxPerStageDescriptorInputAttachments;
    if (input_limit > g->properties.limits.maxDescriptorSetInputAttachments)
        input_limit = g->properties.limits.maxDescriptorSetInputAttachments;
    uint32_t resources = g->bindless ? g->sampled_capacity + g->sampler_capacity + g->storage_capacity : 3;
    uint32_t fixed = g->descriptor_layout_count > 4 ? 2 : 1;
    uint32_t budget = g->properties.limits.maxPerStageResources;
    if (resources > budget || fixed > budget - resources) goto error;
    if (input_limit > budget - resources - fixed) input_limit = budget - resources - fixed;
    if (g->descriptor_layout_count > 5 && g->descriptor_layout_count - 5 > input_limit)
        g->descriptor_layout_count = 5 + input_limit;
    for (uint32_t i = 3; i < g->descriptor_layout_count; ++i) {
        VkDescriptorSetLayoutBinding binding = { .binding = 0,
            .descriptorType = i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER :
                i == 4 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT,
            .descriptorCount = 1, .stageFlags = i >= 5 ? VK_SHADER_STAGE_FRAGMENT_BIT :
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT };
        VkDescriptorSetLayoutCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 1, .pBindings = &binding };
        if (vkCreateDescriptorSetLayout(g->device, &info, NULL, &g->descriptor_layouts[i]) != VK_SUCCESS) goto error;
    }
    VkPushConstantRange pushes[1] = {
        { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
          .offset = 0, .size = MAX_PUSH_CONSTANTS }
    };
    VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = g->descriptor_layout_count, .pSetLayouts = g->descriptor_layouts,
        .pushConstantRangeCount = 1, .pPushConstantRanges = pushes };
    if (vkCreatePipelineLayout(g->device, &layout, NULL, &g->pipeline_layout) != VK_SUCCESS) goto error;
    vkGetPhysicalDeviceMemoryProperties(g->physical, &g->memory_properties);
    GpuInfo *info = &g->info;
    snprintf(info->name, sizeof info->name, "%.63s", g->properties.deviceName);
    info->width = desc->width; info->height = desc->height;
    info->vulkan_api_version = g->api_version;
    if (g->api_version >= VK_API_VERSION_1_2) {
        VkPhysicalDeviceDepthStencilResolveProperties resolve = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES };
        VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &resolve };
        vkGetPhysicalDeviceProperties2(g->physical, &props);
        info->depth_resolve_modes = resolve.supportedDepthResolveModes;
    }
    VkPhysicalDeviceSubgroupProperties subgroup = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES };
    VkPhysicalDeviceProperties2 subgroup_properties = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &subgroup };
    vkGetPhysicalDeviceProperties2(g->physical, &subgroup_properties);
    info->subgroup_size = subgroup.subgroupSize;
    info->multiview = enabled_multiview.multiview;
    info->android_hardware_buffer_import = g->hardware_buffer_enabled;
#ifdef __ANDROID__
    info->android_external_format_copy = g->external_ycbcr_copy;
#endif
    info->async_frames = g->async_frames;
    info->vertex_storage_writes = g->vertex_stores;
    info->fragment_storage_writes = g->fragment_stores;
    if (info->multiview) {
        VkPhysicalDeviceMultiviewProperties multiview = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES};
        VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &multiview};
        vkGetPhysicalDeviceProperties2(g->physical, &props);
        info->max_multiview_views = multiview.maxMultiviewViewCount;
        info->max_multiview_instance_index = multiview.maxMultiviewInstanceIndex;
    }
    info->max_compute_workgroup_invocations = g->properties.limits.maxComputeWorkGroupInvocations;
    info->max_compute_shared_memory_size = g->properties.limits.maxComputeSharedMemorySize;
    info->min_storage_buffer_offset_alignment = (uint32_t)g->properties.limits.minStorageBufferOffsetAlignment;
    info->min_uniform_buffer_offset_alignment = (uint32_t)g->properties.limits.minUniformBufferOffsetAlignment;
    info->non_coherent_atom_size = g->properties.limits.nonCoherentAtomSize;
    info->max_push_constants_size = g->properties.limits.maxPushConstantsSize;
    info->max_sampled_images = g->properties.limits.maxDescriptorSetSampledImages;
    info->max_storage_images = g->properties.limits.maxDescriptorSetStorageImages;
    info->max_samplers = g->properties.limits.maxDescriptorSetSamplers;
    info->sample_counts = g->properties.limits.framebufferColorSampleCounts &
                          g->properties.limits.framebufferDepthSampleCounts;
    info->synchronization2 = g->cmd_barrier2 != NULL;
    info->draw_indirect_count = enabled12.drawIndirectCount;
    info->draw_indirect_first_instance = enabled.drawIndirectFirstInstance;
    info->shader_draw_parameters = enabled_draw_parameters.shaderDrawParameters;
    info->multi_draw_indirect = enabled.multiDrawIndirect;
    info->shader_float16 = enabled12.shaderFloat16;
    info->descriptor_indexing = g->bindless;
    info->texture_etc2 = g->texture_etc2;
    info->texture_astc = g->texture_astc;
    for (uint32_t i = 0; i < g->memory_properties.memoryHeapCount; ++i)
        if (g->memory_properties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            info->device_memory += g->memory_properties.memoryHeaps[i].size;
    bool visible_heap[VK_MAX_MEMORY_HEAPS] = {false};
    for (uint32_t i = 0; i < g->memory_properties.memoryTypeCount; ++i) {
        VkMemoryType m = g->memory_properties.memoryTypes[i];
        if ((m.propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            info->unified_memory = true;
        if (m.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) visible_heap[m.heapIndex] = true;
        if (m.propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) info->lazy_transient_memory = true;
    }
    info->dynamic_rendering = false;
    for (uint32_t i = 0; i < g->memory_properties.memoryHeapCount; ++i)
        if (visible_heap[i]) info->visible_device_memory += g->memory_properties.memoryHeaps[i].size;
    g->stats.pipeline_stats_valid = g->pipeline_stats_pool != VK_NULL_HANDLE;
    return g;
error:
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        if (g->frames[i].acquire) vkDestroySemaphore(g->device, g->frames[i].acquire, NULL);
        if (g->frames[i].fence) vkDestroyFence(g->device, g->frames[i].fence, NULL);
    }
    if (g->pipeline_stats_pool) vkDestroyQueryPool(g->device, g->pipeline_stats_pool, NULL);
    if (g->timestamp_pool) vkDestroyQueryPool(g->device, g->timestamp_pool, NULL);
    if (g->pipeline_cache) vkDestroyPipelineCache(g->device, g->pipeline_cache, NULL);
    if (g->pipeline_layout) vkDestroyPipelineLayout(g->device, g->pipeline_layout, NULL);
    if (g->descriptor_pool) vkDestroyDescriptorPool(g->device, g->descriptor_pool, NULL);
    for (uint32_t i = 0; i < 10; ++i) if (g->descriptor_layouts[i]) vkDestroyDescriptorSetLayout(g->device, g->descriptor_layouts[i], NULL);
    if (g->command_pool) vkDestroyCommandPool(g->device, g->command_pool, NULL);
    if (g->device) vkDestroyDevice(g->device, NULL);
    if (g->instance) vkDestroyInstance(g->instance, NULL);
    host_arena_destroy(&g->memory_tracking_arena);
    host_arena_destroy(&g->scratch_arena);
    host_arena_destroy(&g->frame_arena);
    { HostArena persistent = g->persistent_arena; host_arena_destroy(&persistent); }
    return NULL;
}

// Public entry points check Gpu once; internal lookups receive a live Gpu.
static BufferSlot *slot(Gpu *g, Buffer b) {
    if (!b.index || b.index >= BUFFER_CAPACITY) return NULL;
    BufferSlot *s = &g->buffers[b.index];
    return s->buffer && s->generation == b.gen ? s : NULL;
}

#ifdef __ANDROID__
static bool release_imported_image(Gpu *g, ImageSlot *image);
#endif
static void oa_suballoc_free(Gpu *g, OaAllocHandle *h);
static void invalidate_image_caches(Gpu *g, uint32_t img_index, uint32_t img_gen);
static void destroy_gpu_caches(Gpu *g);

static void destroy_pass_scratch(Gpu *g, PassScratch *scratch) {
    while (scratch) {
        PassScratch *next = scratch->next;
        if (scratch->pool) vkDestroyDescriptorPool(g->device, scratch->pool, NULL);
        if (scratch->buffer) vkDestroyBuffer(g->device, scratch->buffer, NULL);
        if (scratch->memory) backend_free_memory(g, scratch->memory);
        HostArena arena = scratch->arena; host_arena_destroy(&arena); scratch = next;
    }
}
static void retire_frame(Gpu *g, FrameSlot *frame) {
    // This function is called only after the frame fence or device idle. Query
    // ranges belong to the slot and cannot be reset until this collection.
    if (frame->profile_pending) {
        GpuProfileResult *profile = &frame->profile;
        uint32_t base = (uint32_t)(frame - g->frames + 1) * PROFILE_QUERIES;
        uint64_t values[2], mask = g->timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << g->timestamp_bits) - 1;
        VkResult result = vkGetQueryPoolResults(g->device, g->timestamp_pool, base, 2, sizeof values, values,
                                               sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
        if (result == VK_SUCCESS) {
            profile->frame_gpu_ms = (float)(((values[1] - values[0]) & mask) * g->properties.limits.timestampPeriod / 1000000.0);
            profile->frame_gpu_valid = true;
        } else if (result != VK_NOT_READY) fail(g, "frame timestamp read failed");
        for (uint32_t i = 0; i < profile->scope_count; ++i) {
            if (!(frame->profile_started & frame->profile_closed & (UINT64_C(1) << i))) continue;
            result = vkGetQueryPoolResults(g->device, g->timestamp_pool, base + 2 + 2 * i, 2, sizeof values, values,
                                           sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
            if (result == VK_SUCCESS) {
                profile->scopes[i].gpu_ms = (float)(((values[1] - values[0]) & mask) * g->properties.limits.timestampPeriod / 1000000.0);
                profile->scopes[i].gpu_valid = true;
            } else if (result != VK_NOT_READY) fail(g, "scope timestamp read failed");
        }
        if (!g->completed_profile_valid || profile->frame_id > g->completed_profile.frame_id) {
            g->completed_profile = *profile;
            g->completed_profile_valid = true;
        }
        frame->profile_pending = false;
    }
    if (frame->profile_command_count) {
        vkFreeCommandBuffers(g->device, g->command_pool, frame->profile_command_count, frame->profile_commands);
        frame->profile_command_count = 0;
    }
    RetiredPass *pass = frame->passes;
    while (pass) {
        RetiredPass *next = pass->next;
        if (pass->command) vkFreeCommandBuffers(g->device, g->command_pool, 1, &pass->command);
        for (uint32_t i = 0; i < 6; ++i) if (pass->pools[i]) vkDestroyDescriptorPool(g->device, pass->pools[i], NULL);
        for (PassExtraPool *ep = pass->extra_pools; ep; ep = ep->next)
            if (ep->pool) vkDestroyDescriptorPool(g->device, ep->pool, NULL);
        destroy_pass_scratch(g, pass->scratch);
        if (pass->framebuffer) vkDestroyFramebuffer(g->device, pass->framebuffer, NULL);
        for (uint32_t i = 0; i < pass->view_count; ++i) vkDestroyImageView(g->device, pass->views[i], NULL);
        if (pass->continuation_pass) vkDestroyRenderPass(g->device, pass->continuation_pass, NULL);
        if (pass->render_pass) vkDestroyRenderPass(g->device, pass->render_pass, NULL);
        HostArena arena = pass->arena; host_arena_destroy(&arena); pass = next;
    }
    frame->passes = NULL;
    if (frame->final_command) {
        vkFreeCommandBuffers(g->device, g->command_pool, 1, &frame->final_command);
        frame->final_command = VK_NULL_HANDLE;
    }
    RetiredDestroy *rd = frame->retired_destroys;
    while (rd) {
        RetiredDestroy *next = rd->next;
        for (uint32_t i = 0; i < rd->fb_count; ++i) vkDestroyFramebuffer(g->device, rd->fbs[i], NULL);
        for (uint32_t i = 0; i < rd->view_count; ++i) vkDestroyImageView(g->device, rd->views[i], NULL);
        if (rd->buffer) vkDestroyBuffer(g->device, rd->buffer, NULL);
        if (rd->image) vkDestroyImage(g->device, rd->image, NULL);
        if (rd->alloc.memory) oa_suballoc_free(g, &rd->alloc);
        host_arena_destroy(&rd->state_arena);
        HostArena arena = rd->arena; host_arena_destroy(&arena);
        rd = next;
    }
    frame->retired_destroys = NULL;
}
static void upload_retire_resources(Gpu *g, UploadTicketSlot *s) {
    if (s->command) vkFreeCommandBuffers(g->device, g->command_pool, 1, &s->command);
    if (s->fence) vkDestroyFence(g->device, s->fence, NULL);
    if (s->staging) vkDestroyBuffer(g->device, s->staging, NULL);
    if (s->alloc.memory) oa_suballoc_free(g, &s->alloc);
    g->upload_in_flight_bytes -= s->bytes;
    s->command = VK_NULL_HANDLE; s->fence = VK_NULL_HANDLE;
    s->staging = VK_NULL_HANDLE; s->dst_buffer = BUFFER_NIL; s->bytes = 0;
}
static bool wait_and_retire(Gpu *g) {
    ++g->stats.waits.device_idle_calls;
    VkResult result = vkDeviceWaitIdle(g->device);
    g->last_idle_result = result;
    if (result == VK_SUCCESS || result == VK_ERROR_DEVICE_LOST) {
        if (result == VK_ERROR_DEVICE_LOST) g->upload_device_lost = true;
        for (uint32_t i = 0; i < MAX_UPLOAD_TICKETS; ++i) {
            UploadTicketSlot *s = &g->upload_tickets[i];
            if (!s->command) continue;
            upload_retire_resources(g, s);
            if (s->state == 1) s->state = result == VK_SUCCESS ? 2 : 3;
        }
        if (g->async_frames) for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) retire_frame(g, &g->frames[i]);
    }
    if (result != VK_SUCCESS) { fail(g, "vkDeviceWaitIdle failed"); return false; }
    return true;
}
void gpu_wait_idle(Gpu *g) { if (g) (void)wait_and_retire(g); }
bool gpu_try_destroy(Gpu *g) {
    if (!g) return true;
    // Only success or device loss from an idle wait establishes that Vulkan
    // resources are no longer in use. Retain the Gpu on other wait failures.
    if (!wait_and_retire(g) && g->last_idle_result != VK_ERROR_DEVICE_LOST) return false;
    if (g->active_pass) { g->active_pass->failed = true; end_pass(g->active_pass); }
    destroy_gpu_caches(g);
    while (g->readbacks) readback_destroy(g, g->readbacks);
    for (uint32_t i = 1; i < MAX_PIPELINES; ++i)
        if (g->pipes[i].pipeline) vkDestroyPipeline(g->device, g->pipes[i].pipeline, NULL);
    for (uint32_t i = 0; i < MAX_PIPELINES; ++i)
        if (g->variants[i].pipeline) vkDestroyPipeline(g->device, g->variants[i].pipeline, NULL);
    for (uint32_t i = 1; i < SHADER_CAPACITY; ++i) if (g->shaders[i].module) {
        vkDestroyShaderModule(g->device, g->shaders[i].module, NULL);
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
        spvReflectDestroyShaderModule(&g->shaders[i].reflect);
#endif
    }
    if (g->pipeline_stats_pool) vkDestroyQueryPool(g->device, g->pipeline_stats_pool, NULL);
    if (g->timestamp_pool) vkDestroyQueryPool(g->device, g->timestamp_pool, NULL);
    if (g->count_pipeline) vkDestroyPipeline(g->device, g->count_pipeline, NULL);
    if (g->count_pipeline_layout) vkDestroyPipelineLayout(g->device, g->count_pipeline_layout, NULL);
    if (g->count_set_layout) vkDestroyDescriptorSetLayout(g->device, g->count_set_layout, NULL);
    if (g->pipeline_cache) vkDestroyPipelineCache(g->device, g->pipeline_cache, NULL);
    if (g->pipeline_layout) vkDestroyPipelineLayout(g->device, g->pipeline_layout, NULL);
    if (g->descriptor_pool) vkDestroyDescriptorPool(g->device, g->descriptor_pool, NULL);
    for (uint32_t i = 0; i < 10; ++i) if (g->descriptor_layouts[i]) vkDestroyDescriptorSetLayout(g->device, g->descriptor_layouts[i], NULL);
    for (uint32_t i = 1; i < g->sampled_capacity; ++i)
        if (g->sampled_descriptors[i].view) vkDestroyImageView(g->device, g->sampled_descriptors[i].view, NULL);
    for (uint32_t i = 1; i < g->storage_capacity; ++i)
        if (g->storage_descriptors[i].view) vkDestroyImageView(g->device, g->storage_descriptors[i].view, NULL);
    for (uint32_t i = 1; i < IMAGE_CAPACITY; ++i) {
#ifdef __ANDROID__
        if (g->images[i].image && g->images[i].imported) (void)release_imported_image(g, &g->images[i]);
#endif
        if (g->images[i].image && !g->images[i].swapchain_image) vkDestroyImage(g->device, g->images[i].image, NULL);
        if (g->images[i].alloc.memory) oa_suballoc_free(g, &g->images[i].alloc);
        host_arena_destroy(&g->images[i].state_arena);
    }
    if (g->swapchain) vkDestroySwapchainKHR(g->device, g->swapchain, NULL);
    for (uint32_t i = 0; i < 16; ++i) if (g->present_semaphores[i]) vkDestroySemaphore(g->device, g->present_semaphores[i], NULL);
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        if (g->frames[i].acquire) vkDestroySemaphore(g->device, g->frames[i].acquire, NULL);
        if (g->frames[i].fence) vkDestroyFence(g->device, g->frames[i].fence, NULL);
    }
    if (g->image_available) vkDestroySemaphore(g->device, g->image_available, NULL);
    if (g->render_complete) vkDestroySemaphore(g->device, g->render_complete, NULL);
    for (uint32_t i = 1; i < SAMPLER_CAPACITY; ++i)
        if (g->samplers[i].sampler) vkDestroySampler(g->device, g->samplers[i].sampler, NULL);
    for (uint32_t i = 1; i < BUFFER_CAPACITY; ++i) {
        BufferSlot *s = &g->buffers[i];
        host_arena_destroy(&s->state_arena);
        if (s->buffer) vkDestroyBuffer(g->device, s->buffer, NULL);
        if (s->alloc.memory) oa_suballoc_free(g, &s->alloc);
    }
    for (uint32_t i = 0; i < OA_POOL_CAPACITY; ++i) {
        OaPool *pool = &g->oa_pools[i];
        if (!pool->active) continue;
        oa_destroy(&pool->oa);
        if (pool->mapped) vkUnmapMemory(g->device, pool->memory);
        if (pool->memory) backend_free_memory(g, pool->memory);
        memset(pool, 0, sizeof *pool);
    }
    if (g->command_pool) vkDestroyCommandPool(g->device, g->command_pool, NULL);
    if (g->device) vkDestroyDevice(g->device, NULL);
    if (g->instance) vkDestroyInstance(g->instance, NULL);
    host_arena_destroy(&g->memory_tracking_arena);
    host_arena_destroy(&g->scratch_arena);
    host_arena_destroy(&g->frame_arena);
    { HostArena persistent = g->persistent_arena; host_arena_destroy(&persistent); }
    return true;
}
bool gpu_destroy(Gpu *g) { return gpu_try_destroy(g); }
GpuInfo gpu_info(const Gpu *g) { return g ? g->info : (GpuInfo){0}; }
bool gpu_memory_stats(const Gpu *g, GpuMemoryStats *out) {
    if (!g || !out) return false;
    *out = g->memory_stats ? *g->memory_stats : (GpuMemoryStats){0};
    out->memory_type_count = g->memory_properties.memoryTypeCount;
    out->memory_heap_count = g->memory_properties.memoryHeapCount;
    out->max_memory_allocation_count = g->properties.limits.maxMemoryAllocationCount;
    out->memory_budget_supported = g->has_memory_budget;
    for (uint32_t i = 0; i < out->memory_type_count; ++i) {
        out->types[i].property_flags = g->memory_properties.memoryTypes[i].propertyFlags;
        out->types[i].heap_index = g->memory_properties.memoryTypes[i].heapIndex;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT
    };
    if (g->has_memory_budget) {
        VkPhysicalDeviceMemoryProperties2 props2 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
            .pNext = &budget
        };
        vkGetPhysicalDeviceMemoryProperties2(g->physical, &props2);
    }
    for (uint32_t i = 0; i < out->memory_heap_count; ++i) {
        out->heaps[i].size = g->memory_properties.memoryHeaps[i].size;
        out->heaps[i].flags = g->memory_properties.memoryHeaps[i].flags;
        if (g->has_memory_budget) {
            out->heaps[i].budget = budget.heapBudget[i];
            out->heaps[i].usage = budget.heapUsage[i];
        }
    }
    return true;
}
void gpu_trim(Gpu *g) {
    if (!g) return;
    for (uint32_t i = 0; i < MAX_UPLOAD_TICKETS; ++i) {
        UploadTicketSlot *s = &g->upload_tickets[i];
        if (s->state == 1 && s->fence && vkGetFenceStatus(g->device, s->fence) == VK_SUCCESS) {
            upload_retire_resources(g, s);
            s->state = 2;
        }
    }
    bool any_frame_submitted = false;
    if (g->async_frames && !g->frame_active) {
        for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
            FrameSlot *f = &g->frames[i];
            if (!f->submitted) continue;
            if (vkGetFenceStatus(g->device, f->fence) == VK_SUCCESS) {
                if (vkResetFences(g->device, 1, &f->fence) == VK_SUCCESS) {
                    retire_frame(g, f);
                    f->submitted = false;
                } else {
                    any_frame_submitted = true;
                }
            } else {
                any_frame_submitted = true;
            }
        }
    }
    if (!g->frame_active && !any_frame_submitted && !g->upload_open && HANDLE_VALID(g->transfer_staging)) {
        Buffer b = g->transfer_staging;
        g->transfer_staging = BUFFER_NIL;
        buffer_destroy(g, b);
    }
    for (uint32_t i = 0; i < OA_POOL_CAPACITY; ++i) {
        OaPool *pool = &g->oa_pools[i];
        if (!pool->active || pool->live_allocs > 0) continue;
        oa_destroy(&pool->oa);
        if (pool->mapped) vkUnmapMemory(g->device, pool->memory);
        if (pool->memory) backend_free_memory(g, pool->memory);
        memset(pool, 0, sizeof *pool);
    }
}
VkInstance gpu_raw_instance(const Gpu *g) { return g ? g->instance : VK_NULL_HANDLE; }
const char *gpu_error(const Gpu *g) { return g ? g->error : "invalid GPU"; }

// All buffers require HOST_VISIBLE on mobile UMA so every pool can be mapped once
// and written directly; a future discrete-heap SoC can add a BUF_DEVICE_LOCAL opt-in.
static uint32_t memory_type(const Gpu *g, uint32_t supported, bool *coherent) {
    uint32_t uma_coherent = UINT32_MAX;
    uint32_t host_coherent = UINT32_MAX;
    uint32_t fallback = UINT32_MAX;
    for (uint32_t i = 0; i < g->memory_properties.memoryTypeCount; ++i) {
        VkMemoryPropertyFlags flags = g->memory_properties.memoryTypes[i].propertyFlags;
        if (!(supported & (1u << i)) || !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
        if (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) {
            if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && uma_coherent == UINT32_MAX) uma_coherent = i;
            if (host_coherent == UINT32_MAX) host_coherent = i;
        }
        if (fallback == UINT32_MAX) fallback = i;
    }
    if (uma_coherent != UINT32_MAX) { *coherent = true; return uma_coherent; }
    if (host_coherent != UINT32_MAX) { *coherent = true; return host_coherent; }
    *coherent = false;
    return fallback;
}

static VkDeviceSize oa_align_up_size(VkDeviceSize v, VkDeviceSize align) {
    if (align <= 1u) return v;
    return (v + align - 1u) & ~(align - 1u);
}

static void oa_suballoc_free(Gpu *g, OaAllocHandle *h) {
    if (!g || !h || !h->memory) return;
    if (h->dedicated) {
        if (h->mapped) vkUnmapMemory(g->device, h->memory);
        backend_free_memory(g, h->memory);
    } else if (h->pool_index < OA_POOL_CAPACITY) {
        OaPool *pool = &g->oa_pools[h->pool_index];
        if (pool->active) {
            oa_free(&pool->oa, h->oa_alloc);
            if (pool->live_allocs > 0) --pool->live_allocs;
            if (pool->live_allocs == 0) {
                pool->last_empty_seq = ++g->oa_pool_seq;
                uint32_t empty_count = 0;
                uint32_t oldest_idx = OA_POOL_CAPACITY;
                uint64_t oldest_seq = UINT64_MAX;
                for (uint32_t i = 0; i < OA_POOL_CAPACITY; ++i) {
                    OaPool *p = &g->oa_pools[i];
                    if (!p->active || p->live_allocs > 0) continue;
                    ++empty_count;
                    if (p->last_empty_seq < oldest_seq) {
                        oldest_seq = p->last_empty_seq;
                        oldest_idx = i;
                    }
                }
                if (empty_count > OA_EMPTY_POOL_KEEP && oldest_idx < OA_POOL_CAPACITY) {
                    OaPool *evict = &g->oa_pools[oldest_idx];
                    oa_destroy(&evict->oa);
                    if (evict->mapped) vkUnmapMemory(g->device, evict->memory);
                    if (evict->memory) backend_free_memory(g, evict->memory);
                    memset(evict, 0, sizeof *evict);
                }
            }
        }
    }
    memset(h, 0, sizeof *h);
}

static bool oa_suballoc_memory(Gpu *g, const VkMemoryRequirements *req, uint32_t mem_type,
                               bool is_linear, bool needs_map, bool is_lazy,
                               bool force_dedicated, VkImage dedicated_image,
                               OaAllocHandle *out) {
    memset(out, 0, sizeof *out);
    if (!req->size) return false;
    bool is_coherent = (g->memory_properties.memoryTypes[mem_type].propertyFlags &
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    VkDeviceSize align = req->alignment ? req->alignment : 1u;
    if (!is_linear && g->properties.limits.bufferImageGranularity > align) {
        align = g->properties.limits.bufferImageGranularity;
    }
    VkDeviceSize atom = g->properties.limits.nonCoherentAtomSize ? g->properties.limits.nonCoherentAtomSize : 1u;
    if (!is_coherent && needs_map && atom > align) {
        align = atom;
    }
    VkDeviceSize alloc_size = req->size;
    if (!is_coherent && needs_map) {
        alloc_size = oa_align_up_size(alloc_size, atom);
    }

    if (is_lazy || force_dedicated || alloc_size > (OA_DEFAULT_BLOCK_SIZE / 2u) || align > OA_DEFAULT_BLOCK_SIZE) {
    dedicated:;
        VkMemoryDedicatedAllocateInfo ded_info = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
            .image = dedicated_image
        };
        VkMemoryAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .pNext = dedicated_image ? (const void *)&ded_info : NULL,
            .allocationSize = req->size,
            .memoryTypeIndex = mem_type
        };
        VkDeviceMemory mem = VK_NULL_HANDLE;
        void *mapped = NULL;
        if (backend_allocate_memory(g, &alloc, &mem) != VK_SUCCESS) return false;
        if (needs_map && vkMapMemory(g->device, mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
            backend_free_memory(g, mem);
            return false;
        }
        out->memory = mem;
        out->offset = 0;
        out->size = req->size;
        out->pool_size = req->size;
        out->mapped = mapped;
        out->dedicated = true;
        out->coherent = is_coherent;
        return true;
    }

    for (uint32_t i = 0; i < OA_POOL_CAPACITY; ++i) {
        OaPool *pool = &g->oa_pools[i];
        if (!pool->active || pool->memory_type != mem_type || pool->is_linear != is_linear ||
            pool->needs_map != needs_map) {
            continue;
        }
        OA_Allocation a = oa_allocate_aligned(&pool->oa, (oa_uint32)alloc_size, (oa_uint32)align);
        if (a.offset != OA_NO_SPACE) {
            ++pool->live_allocs;
            out->memory = pool->memory;
            out->offset = a.offset;
            out->size = req->size;
            out->pool_size = pool->size;
            out->mapped = pool->mapped ? (void *)((char *)pool->mapped + a.offset) : NULL;
            out->pool_index = i;
            out->oa_alloc = a;
            out->dedicated = false;
            out->coherent = pool->coherent;
            return true;
        }
    }

    uint32_t free_idx = OA_POOL_CAPACITY;
    for (uint32_t i = 0; i < OA_POOL_CAPACITY; ++i) {
        if (!g->oa_pools[i].active) { free_idx = i; break; }
    }
    if (free_idx == OA_POOL_CAPACITY) goto dedicated;

    VkMemoryAllocateInfo pool_alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = OA_DEFAULT_BLOCK_SIZE,
        .memoryTypeIndex = mem_type
    };
    VkDeviceMemory pool_mem = VK_NULL_HANDLE;
    void *pool_mapped = NULL;
    if (backend_allocate_memory(g, &pool_alloc, &pool_mem) != VK_SUCCESS) return false;
    if (needs_map && vkMapMemory(g->device, pool_mem, 0, VK_WHOLE_SIZE, 0, &pool_mapped) != VK_SUCCESS) {
        backend_free_memory(g, pool_mem);
        return false;
    }

    OaPool *pool = &g->oa_pools[free_idx];
    memset(pool, 0, sizeof *pool);
    oa_init(&pool->oa, OA_DEFAULT_BLOCK_SIZE, OA_MAX_ALLOCS_PER_POOL);
    if (!pool->oa.nodes || !pool->oa.free_nodes) {
        oa_destroy(&pool->oa);
        if (pool_mapped) vkUnmapMemory(g->device, pool_mem);
        backend_free_memory(g, pool_mem);
        memset(pool, 0, sizeof *pool);
        return false;
    }
    pool->memory = pool_mem;
    pool->mapped = pool_mapped;
    pool->size = OA_DEFAULT_BLOCK_SIZE;
    pool->memory_type = mem_type;
    pool->is_linear = is_linear;
    pool->needs_map = needs_map;
    pool->coherent = is_coherent;
    pool->active = true;

    OA_Allocation a = oa_allocate_aligned(&pool->oa, (oa_uint32)alloc_size, (oa_uint32)align);
    if (a.offset == OA_NO_SPACE) {
        oa_destroy(&pool->oa);
        if (pool_mapped) vkUnmapMemory(g->device, pool_mem);
        backend_free_memory(g, pool_mem);
        memset(pool, 0, sizeof *pool);
        return false;
    }
    pool->live_allocs = 1;
    out->memory = pool->memory;
    out->offset = a.offset;
    out->size = req->size;
    out->pool_size = pool->size;
    out->mapped = pool->mapped ? (void *)((char *)pool->mapped + a.offset) : NULL;
    out->pool_index = free_idx;
    out->oa_alloc = a;
    out->dedicated = false;
    out->coherent = pool->coherent;
    return true;
}

Buffer buffer_create(Gpu *g, const BufferDesc *desc) {
    if (!g || !desc || !desc->size) { fail(g, "invalid buffer description"); return BUFFER_NIL; }
    uint32_t index;
    for (index = 1; index < BUFFER_CAPACITY && g->buffers[index].buffer; ++index) {}
    if (index == BUFFER_CAPACITY) { fail(g, "buffer capacity exceeded"); return BUFFER_NIL; }
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (desc->usage & BUF_DEVICE) {
        usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    if (desc->usage & BUF_UNIFORM) usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (desc->usage & BUF_INDIRECT) usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (desc->usage & BUF_VERTEX) usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (desc->usage & BUF_INDEX) usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    VkBufferCreateInfo bc = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = desc->size,
                               .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    BufferSlot *s = &g->buffers[index];
    if (vkCreateBuffer(g->device, &bc, NULL, &s->buffer) != VK_SUCCESS) {
        fail(g, "vkCreateBuffer failed"); return BUFFER_NIL;
    }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g->device, s->buffer, &req);
    uint32_t type = memory_type(g, req.memoryTypeBits, &s->coherent);
    if (type == UINT32_MAX) { fail(g, "no host-visible memory type for buffer"); goto bad; }
    if (desc->host_visible && !s->coherent) {
        fail(g, "public mapping requires host-coherent memory"); goto bad;
    }
    if (!oa_suballoc_memory(g, &req, type, true, true, false, false, VK_NULL_HANDLE, &s->alloc) ||
        vkBindBufferMemory(g->device, s->buffer, s->alloc.memory, s->alloc.offset) != VK_SUCCESS) {
        fail(g, "buffer allocation, binding, or mapping failed"); goto bad;
    }
    s->mapped = s->alloc.mapped;
    s->coherent = s->alloc.coherent;
    s->size = desc->size; s->usage = usage; s->expose_mapping = desc->host_visible;
    if (!host_arena_create(&s->state_arena, BUFFER_SEGMENT_CAPACITY * sizeof(BufferSegment)) ||
        !(s->segments = host_arena_push(&s->state_arena, BUFFER_SEGMENT_CAPACITY * sizeof(BufferSegment)))) {
        fail(g, "buffer state arena exhausted"); goto bad;
    }
    s->segment_count = 1; s->segments[0] = (BufferSegment){.begin = 0, .end = s->size};
    s->writer_stages = VK_PIPELINE_STAGE_2_HOST_BIT; s->writer_access = VK_ACCESS_2_HOST_WRITE_BIT;
    if (!s->generation) s->generation = 1;
    return (Buffer){index, s->generation};
bad:
    host_arena_destroy(&s->state_arena);
    if (s->buffer) vkDestroyBuffer(g->device, s->buffer, NULL);
    if (s->alloc.memory) oa_suballoc_free(g, &s->alloc);
    { uint32_t gen = s->generation; memset(s, 0, sizeof *s); s->generation = gen; }
    return BUFFER_NIL;
}
Buffer buffer_device(Gpu *g, uint64_t size) {
    return buffer_create(g, &(BufferDesc){ .size = size, .usage = BUF_DEVICE });
}
Buffer buffer_host(Gpu *g, uint64_t size) {
    return buffer_create(g, &(BufferDesc){ .size = size, .usage = BUF_DEVICE, .host_visible = true });
}
static UploadTicketStatus upload_ticket_result(Gpu *g, UploadTicket ticket, bool wait, uint64_t timeout_ns);
void buffer_destroy(Gpu *g, Buffer b) {
    if (!g) return;
    if (g->active_pass) { fail(g, "cannot destroy a buffer during a pass"); return; }
    BufferSlot *s = slot(g, b);
    if (!s) { fail(g, "invalid buffer handle"); return; }
    if (g->transfer_staging.index == b.index && g->transfer_staging.gen == b.gen) {
        fail(g, "internal transfer staging buffer is owned by the GPU"); return;
    }
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i)
        if (g->frames[i].transient.index == b.index && g->frames[i].transient.gen == b.gen) {
            fail(g, "arena backing buffers are owned by the GPU"); return;
        }
    for (unsigned i = 0; i < 3; ++i) {
        if (g->arena_buffers[i].index == b.index && g->arena_buffers[i].gen == b.gen) {
            fail(g, "arena backing buffers are owned by the GPU"); return;
        }
    }
    if (g->async_frames) {
        for (uint32_t i = 0; i < MAX_UPLOAD_TICKETS; ++i) {
            UploadTicketSlot *ut = &g->upload_tickets[i];
            if (ut->state == 1 && ut->dst_buffer.index == b.index && ut->dst_buffer.gen == b.gen) {
                (void)upload_ticket_result(g, (UploadTicket){i + 1u, ut->generation}, true, UINT64_MAX);
            }
        }
        if (g->frame_active || g->frames[g->frame_slot].submitted) {
            HostArena arena = {0};
            RetiredDestroy *rd = host_arena_create(&arena, sizeof *rd) ? host_arena_push(&arena, sizeof *rd) : NULL;
            if (rd) {
                rd->arena = arena;
                rd->buffer = s->buffer;
                rd->alloc = s->alloc;
                rd->state_arena = s->state_arena;
                FrameSlot *frame = &g->frames[g->frame_slot];
                rd->next = frame->retired_destroys;
                frame->retired_destroys = rd;
                uint32_t next = s->generation + 1u; if (!next) next = 1u;
                memset(s, 0, sizeof *s); s->generation = next;
                return;
            }
            host_arena_destroy(&arena);
        }
    } else if (!wait_and_retire(g)) {
        return;
    }
    host_arena_destroy(&s->state_arena);
    vkDestroyBuffer(g->device, s->buffer, NULL);
    oa_suballoc_free(g, &s->alloc);
    uint32_t next = s->generation + 1u; if (!next) next = 1u;
    memset(s, 0, sizeof *s); s->generation = next;
}
BufferInfo buffer_info(const Gpu *g, Buffer b) {
    if (!g) return (BufferInfo){0};
    BufferSlot *s = slot((Gpu *)g, b);
    if (!s) return (BufferInfo){0};
    return (BufferInfo){ .size = s->size, .mapped = s->expose_mapping ? s->mapped : NULL };
}

static bool range_slot(Gpu *g, Range r, BufferSlot **out) {
    BufferSlot *s = slot(g, r.buffer);
    if (!s || !r.size || r.offset > s->size || r.size > s->size - r.offset ||
        r.offset > SIZE_MAX || r.size > SIZE_MAX || r.offset > SIZE_MAX - r.size) {
        fail(g, "invalid buffer range"); return false;
    }
    *out = s; return true;
}
// Writer intervals are exact until the bounded table fills; overflow falls
// back to a conservative whole-buffer union rather than dropping a dependency.
static void buffer_record_write(BufferSlot *s, Range range, VkPipelineStageFlags2 stages, VkAccessFlags2 access) {
    BufferSegment temp[BUFFER_SEGMENT_CAPACITY + 2]; uint32_t n = 0;
    uint64_t end = range.offset + range.size; bool inserted = false;
    for (uint32_t i = 0; i < s->segment_count; ++i) {
        BufferSegment seg = s->segments[i];
        if (seg.end <= range.offset || seg.begin >= end) { temp[n++] = seg; continue; }
        if (seg.begin < range.offset) { BufferSegment left = seg; left.end = range.offset; temp[n++] = left; }
        if (!inserted) { temp[n++] = (BufferSegment){range.offset, end, stages, access}; inserted = true; }
        if (seg.end > end) { BufferSegment right = seg; right.begin = end; temp[n++] = right; }
    }
    if (n <= BUFFER_SEGMENT_CAPACITY) { memcpy(s->segments, temp, n * sizeof *temp); s->segment_count = n; return; }
    VkPipelineStageFlags2 all_stages = stages; VkAccessFlags2 all_access = access;
    for (uint32_t i = 0; i < s->segment_count; ++i) { all_stages |= s->segments[i].stages; all_access |= s->segments[i].access; }
    s->segments[0] = (BufferSegment){0, s->size, all_stages, all_access}; s->segment_count = 1;
}
static uint32_t buffer_barriers(BufferSlot *s, Range range, VkPipelineStageFlags2 dst_stages,
                                VkAccessFlags2 dst_access, VkBufferMemoryBarrier2 *out) {
    uint32_t n = 0; uint64_t end = range.offset + range.size;
    for (uint32_t i = 0; i < s->segment_count; ++i) {
        BufferSegment seg = s->segments[i];
        if (seg.end <= range.offset || seg.begin >= end) continue;
        VkPipelineStageFlags2 stages = seg.stages | (s->expose_mapping ? VK_PIPELINE_STAGE_2_HOST_BIT : 0);
        VkAccessFlags2 access = seg.access | (s->expose_mapping ? VK_ACCESS_2_HOST_WRITE_BIT : 0);
        if (!stages) continue;
        uint64_t lo = seg.begin > range.offset ? seg.begin : range.offset;
        uint64_t hi = seg.end < end ? seg.end : end;
        out[n++] = (VkBufferMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
            .srcStageMask = stages, .srcAccessMask = access, .dstStageMask = dst_stages, .dstAccessMask = dst_access,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = s->buffer, .offset = lo, .size = hi - lo};
    }
    return n;
}
static VkMappedMemoryRange buffer_flush_range(const Gpu *g, const BufferSlot *s) {
    VkDeviceSize atom = g->properties.limits.nonCoherentAtomSize ? g->properties.limits.nonCoherentAtomSize : 1u;
    VkDeviceSize start = s->alloc.offset & ~(atom - 1u);
    VkDeviceSize end = oa_align_up_size(s->alloc.offset + s->alloc.size, atom);
    if (end > s->alloc.pool_size) end = s->alloc.pool_size;
    return (VkMappedMemoryRange){ .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                                  .memory = s->alloc.memory, .offset = start, .size = end - start };
}
static bool flush(Gpu *g, BufferSlot *s) {
    if (s->coherent) return true;
    VkMappedMemoryRange r = buffer_flush_range(g, s);
    if (vkFlushMappedMemoryRanges(g->device, 1, &r) == VK_SUCCESS) return true;
    fail(g, "vkFlushMappedMemoryRanges failed"); return false;
}
static bool invalidate(Gpu *g, BufferSlot *s) {
    if (s->coherent) return true;
    VkMappedMemoryRange r = buffer_flush_range(g, s);
    if (vkInvalidateMappedMemoryRanges(g->device, 1, &r) == VK_SUCCESS) return true;
    fail(g, "vkInvalidateMappedMemoryRanges failed"); return false;
}
static VkCommandBuffer transfer_begin(Gpu *g);
static UploadTicketSlot *upload_ticket_slot(Gpu *g, UploadTicket ticket) {
    if (!ticket.index || ticket.index > MAX_UPLOAD_TICKETS) return NULL;
    UploadTicketSlot *s = &g->upload_tickets[ticket.index - 1];
    return s->state && s->generation == ticket.gen ? s : NULL;
}
UploadTicket upload_buffer_async(Gpu *g, Range dst, const void *data) {
    BufferSlot *target;
    if (!g || !data || g->active_pass || g->upload_open || g->upload_device_lost) {
        fail(g, "invalid asynchronous upload or active scope"); return UPLOAD_TICKET_NIL;
    }
    if (!range_slot(g, dst, &target)) return UPLOAD_TICKET_NIL;
    for (unsigned i = 0; i < 3; ++i)
        if (g->arena_buffers[i].index == dst.buffer.index && g->arena_buffers[i].gen == dst.buffer.gen) {
            fail(g, "asynchronous uploads require a standalone destination buffer"); return UPLOAD_TICKET_NIL;
        }
    for (unsigned i = 0; i < FRAMES_IN_FLIGHT; ++i)
        if (g->frames[i].transient.index == dst.buffer.index && g->frames[i].transient.gen == dst.buffer.gen) {
            fail(g, "asynchronous uploads require a standalone destination buffer"); return UPLOAD_TICKET_NIL;
        }
    if (g->transfer_staging.index == dst.buffer.index && g->transfer_staging.gen == dst.buffer.gen) {
        fail(g, "asynchronous uploads require a standalone destination buffer"); return UPLOAD_TICKET_NIL;
    }
    if (dst.size > MAX_UPLOAD_IN_FLIGHT_BYTES - g->upload_in_flight_bytes) {
        fail(g, "asynchronous upload byte capacity exceeded"); return UPLOAD_TICKET_NIL;
    }
    uint32_t index = 0;
    while (index < MAX_UPLOAD_TICKETS && g->upload_tickets[index].state) ++index;
    if (index == MAX_UPLOAD_TICKETS) { fail(g, "asynchronous upload ticket capacity exceeded"); return UPLOAD_TICKET_NIL; }
    UploadTicketSlot *s = &g->upload_tickets[index];
    if (!s->generation) s->generation = 1;
    VkBufferCreateInfo bc = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = dst.size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(g->device, &bc, NULL, &s->staging) != VK_SUCCESS) {
        fail(g, "asynchronous upload staging buffer creation failed"); goto bad;
    }
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(g->device, s->staging, &req);
    bool coherent = false; uint32_t type = memory_type(g, req.memoryTypeBits, &coherent);
    if (type == UINT32_MAX) { fail(g, "no host-visible upload staging memory"); goto bad; }
    if (!oa_suballoc_memory(g, &req, type, true, true, false, false, VK_NULL_HANDLE, &s->alloc) ||
        vkBindBufferMemory(g->device, s->staging, s->alloc.memory, s->alloc.offset) != VK_SUCCESS) {
        fail(g, "asynchronous upload staging allocation failed"); goto bad;
    }
    memcpy(s->alloc.mapped, data, (size_t)dst.size);
    if (!coherent || !s->alloc.coherent) {
        VkDeviceSize atom = g->properties.limits.nonCoherentAtomSize ? g->properties.limits.nonCoherentAtomSize : 1u;
        VkDeviceSize start = s->alloc.offset & ~(atom - 1u);
        VkDeviceSize end = oa_align_up_size(s->alloc.offset + dst.size, atom);
        if (end > s->alloc.pool_size) end = s->alloc.pool_size;
        VkMappedMemoryRange range = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
            .memory = s->alloc.memory, .offset = start, .size = end - start};
        if (vkFlushMappedMemoryRanges(g->device, 1, &range) != VK_SUCCESS) {
            fail(g, "asynchronous upload staging flush failed"); goto bad;
        }
    }
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateFence(g->device, &fi, NULL, &s->fence) != VK_SUCCESS) {
        fail(g, "asynchronous upload fence creation failed"); goto bad;
    }
    s->command = transfer_begin(g);
    if (!s->command) goto bad;
    // Order prior GPU reads and writes before overwriting this range, and
    // make host-written staging bytes available to the copy.
    VkMemoryBarrier2 before = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &before};
    pipeline_barrier(g, s->command, &dep);
    VkBufferCopy copy = {.srcOffset = 0, .dstOffset = dst.offset, .size = dst.size};
    vkCmdCopyBuffer(s->command, s->staging, target->buffer, 1, &copy);
    VkBufferMemoryBarrier2 after = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = target->buffer, .offset = dst.offset, .size = dst.size};
    dep = (VkDependencyInfo){.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &after};
    pipeline_barrier(g, s->command, &dep);
    if (vkEndCommandBuffer(s->command) != VK_SUCCESS) { fail(g, "asynchronous upload command end failed"); goto bad; }
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s->command};
    VkResult r = vkQueueSubmit(g->queue, 1, &submit, s->fence);
    if (r != VK_SUCCESS) {
        fail(g, "asynchronous upload submission failed");
        // Out-of-memory submit failures leave the referenced resources
        // unaffected. Device loss or an unexpected error may leave work in
        // flight: retain the resources until an idle/lost-device wait.
        if (r != VK_ERROR_OUT_OF_HOST_MEMORY && r != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
            s->state = 3; s->bytes = dst.size; g->upload_in_flight_bytes += dst.size;
            g->upload_device_lost = true; return UPLOAD_TICKET_NIL;
        }
        goto bad;
    }
    s->state = 1; s->dst_buffer = dst.buffer; s->bytes = dst.size; g->upload_in_flight_bytes += dst.size;
    target->writer_stages |= VK_PIPELINE_STAGE_2_COPY_BIT;
    target->writer_access |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
    buffer_record_write(target, dst, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    g->stats.barriers_emitted += 2;
    return (UploadTicket){index + 1, s->generation};
bad:
    upload_retire_resources(g, s);
    return UPLOAD_TICKET_NIL;
}
static UploadTicketStatus upload_ticket_result(Gpu *g, UploadTicket ticket, bool wait, uint64_t timeout_ns) {
    UploadTicketSlot *s = g ? upload_ticket_slot(g, ticket) : NULL;
    if (!s) { fail(g, "invalid upload ticket"); return UPLOAD_TICKET_ERROR; }
    if (s->state == 2) return UPLOAD_TICKET_COMPLETE;
    if (s->state != 1) { fail(g, "upload ticket failed"); return UPLOAD_TICKET_ERROR; }
    if (wait) ++g->stats.waits.upload_fence_calls;
    VkResult r = wait ? vkWaitForFences(g->device, 1, &s->fence, VK_TRUE, timeout_ns) : vkGetFenceStatus(g->device, s->fence);
    if (r == VK_SUCCESS) { upload_retire_resources(g, s); s->state = 2; return UPLOAD_TICKET_COMPLETE; }
    if (r == VK_NOT_READY || r == VK_TIMEOUT) return UPLOAD_TICKET_PENDING;
    if (r == VK_ERROR_DEVICE_LOST) { s->state = 3; g->upload_device_lost = true; }
    fail(g, "upload ticket fence check failed"); return UPLOAD_TICKET_ERROR;
}
UploadTicketStatus upload_ticket_poll(Gpu *g, UploadTicket ticket) { return upload_ticket_result(g, ticket, false, 0); }
UploadTicketStatus upload_ticket_wait(Gpu *g, UploadTicket ticket, uint64_t timeout_ns) { return upload_ticket_result(g, ticket, true, timeout_ns); }
bool upload_ticket_release(Gpu *g, UploadTicket ticket) {
    UploadTicketSlot *s = g ? upload_ticket_slot(g, ticket) : NULL;
    if (!s || s->state != 2) { fail(g, "upload ticket must be complete before release"); return false; }
    uint32_t generation = s->generation + 1u; if (!generation) generation = 1;
    *s = (UploadTicketSlot){.generation = generation}; return true;
}
Upload *upload_begin(Gpu *g) {
    if (!g || g->upload_open || g->active_pass) { fail(g, "upload or pass already open"); return NULL; }
    if (!wait_and_retire(g)) return NULL;
    host_arena_reset_to(&g->frame_arena, 0);
    Upload *u = host_arena_push(&g->frame_arena, sizeof *u);
    if (!u) { fail(g, "out of memory"); return NULL; }
    u->gpu = g; g->upload_open = true; return u;
}
void upload_end(Gpu *g, Upload *u) {
    if (!u) { (void)g; return; }
    g = u->gpu;
    VkMappedMemoryRange ranges[64];
    uint32_t range_count = 0;
    VkDeviceSize atom = g->properties.limits.nonCoherentAtomSize ? g->properties.limits.nonCoherentAtomSize : 1u;
    for (uint32_t i = 1; i < BUFFER_CAPACITY; ++i) {
        BufferSlot *s = &g->buffers[i];
        if (!s->buffer || !s->flush_pending) continue;
        s->flush_pending = false;
        if (s->coherent) continue;
        VkDeviceSize start = (s->alloc.offset + s->flush_lo) & ~(atom - 1u);
        VkDeviceSize end = oa_align_up_size(s->alloc.offset + s->flush_hi, atom);
        if (end > s->alloc.pool_size) end = s->alloc.pool_size;
        ranges[range_count++] = (VkMappedMemoryRange){
            .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
            .memory = s->alloc.memory, .offset = start, .size = end - start
        };
        if (range_count == 64u) {
            if (vkFlushMappedMemoryRanges(g->device, range_count, ranges) != VK_SUCCESS)
                fail(g, "vkFlushMappedMemoryRanges failed");
            range_count = 0;
        }
    }
    if (range_count > 0 && vkFlushMappedMemoryRanges(g->device, range_count, ranges) != VK_SUCCESS) {
        fail(g, "vkFlushMappedMemoryRanges failed");
    }
    g->upload_open = false;
    host_arena_reset_to(&g->frame_arena, 0);
}
void upload_buffer(Upload *u, Range dst, DataSpan src) {
    if (!u) return;
    Gpu *g = u->gpu; BufferSlot *s;
    if (!src.data || !range_slot(g, dst, &s) || src.size > dst.size) {
        if (!src.data) fail(g, "null upload data");
        else if (src.size > dst.size) fail(g, "buffer upload exceeds destination range");
        return;
    }
    memcpy((char *)s->mapped + (size_t)dst.offset, src.data, (size_t)src.size);
    if (!s->coherent) {
        uint64_t hi = dst.offset + src.size;
        if (!s->flush_pending) { s->flush_lo = dst.offset; s->flush_hi = hi; s->flush_pending = true; }
        else { if (dst.offset < s->flush_lo) s->flush_lo = dst.offset; if (hi > s->flush_hi) s->flush_hi = hi; }
    }
    s->writer_stages |= VK_PIPELINE_STAGE_2_HOST_BIT;
    s->writer_access |= VK_ACCESS_2_HOST_WRITE_BIT;
    buffer_record_write(s, dst, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT);
}
void copy_buffer(Upload *u, Range src, Range dst) {
    if (!u) return;
    Gpu *g = u->gpu; BufferSlot *a, *b;
    if (src.size != dst.size) { fail(g, "copy range sizes differ"); return; }
    if (!range_slot(g, src, &a) || !range_slot(g, dst, &b) || !invalidate(g, a)) return;
    memmove((char *)b->mapped + (size_t)dst.offset,
            (char *)a->mapped + (size_t)src.offset, (size_t)src.size);
    if (!b->coherent) {
        uint64_t hi = dst.offset + dst.size;
        if (!b->flush_pending) { b->flush_lo = dst.offset; b->flush_hi = hi; b->flush_pending = true; }
        else { if (dst.offset < b->flush_lo) b->flush_lo = dst.offset; if (hi > b->flush_hi) b->flush_hi = hi; }
    }
    b->writer_stages |= VK_PIPELINE_STAGE_2_HOST_BIT;
    b->writer_access |= VK_ACCESS_2_HOST_WRITE_BIT;
    buffer_record_write(b, dst, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_WRITE_BIT);
}
Readback *readback_buffer_sync(Gpu *g, Range src) {
    BufferSlot *s;
    if (!g || !range_slot(g, src, &s)) return NULL;
    if (g->active_pass || g->upload_open) { fail(g, "cannot read back inside an active scope"); return NULL; }
    if (src.size > UINT32_MAX || src.size > SIZE_MAX - sizeof(Readback) - _Alignof(max_align_t)) {
        fail(g, "readback exceeds capacity"); return NULL;
    }
    if (!wait_and_retire(g) || !invalidate(g, s)) {
        fail(g, "readback synchronization failed"); return NULL;
    }
    HostArena arena = {0};
    if (!host_arena_create(&arena, sizeof(Readback) + (size_t)src.size + _Alignof(max_align_t))) {
        fail(g, "readback arena allocation failed"); return NULL;
    }
    Readback *r = host_arena_push(&arena, sizeof *r);
    void *bytes = host_arena_push(&arena, (size_t)src.size);
    if (!r || !bytes) { host_arena_destroy(&arena); fail(g, "readback arena exhausted"); return NULL; }
    r->owner = g; r->arena = arena; r->bytes = bytes; r->size = (size_t)src.size;
    memcpy(r->bytes, (char *)s->mapped + (size_t)src.offset, r->size);
    r->next = g->readbacks; g->readbacks = r;
    return r;
}
DataSpan readback_data(const Gpu *g, const Readback *r) {
    if (!g || !r || r->owner != g) return (DataSpan){0};
    return (DataSpan){r->bytes, (uint32_t)r->size};
}
void readback_destroy(Gpu *g, Readback *r) {
    if (!g || !r || r->owner != g) { fail(g, "invalid readback owner"); return; }
    Readback **link = &g->readbacks;
    while (*link && *link != r) link = &(*link)->next;
    if (!*link) { fail(g, "invalid readback"); return; }
    *link = r->next;
    HostArena arena = r->arena;
    host_arena_destroy(&arena);
}

DrawState draw_state_opaque(uint8_t samples, uint8_t cull) {
    return (DrawState){ .samples = samples, .blend = BLEND_OPAQUE, .depth_compare = CMP_LESS,
                         .depth_write = 1, .cull = cull, .topology = TOPO_TRI, .write_mask = 15 };
}
DrawState draw_state_alpha(uint8_t samples, uint8_t cull) {
    DrawState s = draw_state_opaque(samples, cull); s.blend = BLEND_ALPHA; s.depth_write = 0; return s;
}
DrawState draw_state_depth(uint8_t samples) {
    DrawState s = draw_state_opaque(samples, CULL_BACK); s.write_mask = 0; return s;
}

// Validate the instruction stream and obvious unsupported ABI requirements.
// This is not full shader reflection: callers must supply compatible shaders.
static bool spirv_supported(const Gpu *g, const uint32_t *code, size_t words, bool *draw_index) {
    *draw_index = false;
    if (words < 5 || code[0] != 0x07230203u) return false;
    uint32_t max_version = g->api_version >= VK_API_VERSION_1_3 ? 0x00010600u :
        g->api_version >= VK_API_VERSION_1_2 ? 0x00010500u : 0x00010300u;
    if (code[1] > max_version) return false;
    for (size_t i = 5; i < words;) {
        uint32_t instruction = code[i], length = instruction >> 16, opcode = instruction & 0xffffu;
        if (!length || length > words - i) return false;
        // OpCapability PhysicalStorageBufferAddresses is unsupported (BDA disabled).
        if (opcode == 17 && length >= 2 &&
            ((code[i + 1] == 4427 && !g->info.shader_draw_parameters) ||
             (code[i + 1] == 5347) ||
             (code[i + 1] == 9 && !g->info.shader_float16) ||
             (code[i + 1] == 4439 && !g->info.multiview) ||
             (code[i + 1] >= 5301 && code[i + 1] <= 5312 && !g->bindless))) return false;
        // DrawIndex must remain a single Vulkan multi-draw command. Decoration
        // groups are rejected below; conservative per-module detection is safe.
        if ((opcode == 71 && length >= 4 && code[i + 2] == 11 && code[i + 3] == 4426) ||
            (opcode == 72 && length >= 5 && code[i + 3] == 11 && code[i + 4] == 4426))
            *draw_index = true;
        // Direct DescriptorSet decorations must reference available layouts.
        if (opcode == 71 && length >= 4 && code[i + 2] == 34 &&
            code[i + 3] >= g->descriptor_layout_count) return false;
        if (opcode == 73 || opcode == 74 || opcode == 75 || opcode == 332) return false;
        i += length;
    }
    return true;
}
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
// These capabilities have a single core feature requirement. Check the actual
// enabled features, not merely physical support, before vkCreateShaderModule.
static bool reflected_capabilities_supported(Gpu *g, const SpvReflectShaderModule *module) {
    static const struct { SpvCapability capability; size_t offset; const char *feature; } requirements[] = {
#define CAP_FEATURE(cap, field) {SpvCapability##cap, offsetof(VkPhysicalDeviceFeatures, field), #field}
        CAP_FEATURE(Geometry, geometryShader),
        CAP_FEATURE(Tessellation, tessellationShader),
        CAP_FEATURE(Float64, shaderFloat64),
        CAP_FEATURE(Int64, shaderInt64),
        CAP_FEATURE(Int16, shaderInt16),
        CAP_FEATURE(TessellationPointSize, shaderTessellationAndGeometryPointSize),
        CAP_FEATURE(GeometryPointSize, shaderTessellationAndGeometryPointSize),
        CAP_FEATURE(ImageGatherExtended, shaderImageGatherExtended),
        CAP_FEATURE(StorageImageMultisample, shaderStorageImageMultisample),
        CAP_FEATURE(UniformBufferArrayDynamicIndexing, shaderUniformBufferArrayDynamicIndexing),
        CAP_FEATURE(SampledImageArrayDynamicIndexing, shaderSampledImageArrayDynamicIndexing),
        CAP_FEATURE(StorageBufferArrayDynamicIndexing, shaderStorageBufferArrayDynamicIndexing),
        CAP_FEATURE(StorageImageArrayDynamicIndexing, shaderStorageImageArrayDynamicIndexing),
        CAP_FEATURE(ClipDistance, shaderClipDistance),
        CAP_FEATURE(CullDistance, shaderCullDistance),
        CAP_FEATURE(ImageCubeArray, imageCubeArray),
        CAP_FEATURE(SampledCubeArray, imageCubeArray),
        CAP_FEATURE(SampleRateShading, sampleRateShading),
        CAP_FEATURE(InterpolationFunction, sampleRateShading),
        CAP_FEATURE(ImageMSArray, shaderStorageImageMultisample),
        CAP_FEATURE(SparseResidency, shaderResourceResidency),
        CAP_FEATURE(MinLod, shaderResourceMinLod),
        CAP_FEATURE(MultiViewport, multiViewport),
#undef CAP_FEATURE
    };
    for (uint32_t i = 0; i < module->capability_count; ++i) {
        for (size_t j = 0; j < sizeof requirements / sizeof requirements[0]; ++j) {
            if (module->capabilities[i].value != requirements[j].capability) continue;
            VkBool32 enabled;
            memcpy(&enabled, (const char *)&g->shader_features + requirements[j].offset, sizeof enabled);
            if (!enabled) {
                snprintf(g->error, sizeof g->error, "reflection: capability requires disabled feature %s", requirements[j].feature);
                return false;
            }
            break;
        }
    }
    return true;
}
#endif
ShaderId shader_load(Gpu *g, const ShaderDesc *desc) {
    if (!g || !desc || (!desc->path && (!desc->code.data || !desc->code.size)) ||
        (desc->stage != STAGE_COMPUTE && desc->stage != STAGE_VERTEX && desc->stage != STAGE_FRAGMENT) ||
        (desc->define_count && !desc->defines)) {
        fail(g, "invalid shader description"); return SHADER_NONE;
    }
    const char *entry = desc->entry ? desc->entry : "main";
    if (!*entry || strlen(entry) >= sizeof g->shaders[0].entry) {
        fail(g, "invalid shader entry point"); return SHADER_NONE;
    }
    unsigned index;
    for (index = 1; index < SHADER_CAPACITY && g->shaders[index].module; ++index) {}
    if (index == SHADER_CAPACITY) { fail(g, "shader capacity exceeded"); return SHADER_NONE; }
    size_t mark = g->scratch_arena.head;
    uint32_t *code = NULL;
    long size = 0;
    bool ok = true;
    if (desc->code.data) {
        if (!desc->code.size || (desc->code.size & 3) || desc->code.size > 64u * 1024u * 1024u ||
            ((uintptr_t)desc->code.data & 3)) {
            fail(g, "invalid embedded SPIR-V"); return SHADER_NONE;
        }
        code = (uint32_t *)(uintptr_t)desc->code.data;
        size = (long)desc->code.size;
    } else {
        FILE *f = fopen(desc->path, "rb");
        if (!f) { fail(g, "unable to open shader file"); return SHADER_NONE; }
        if (fseek(f, 0, SEEK_END) != 0) { fclose(f); fail(g, "unable to seek shader"); return SHADER_NONE; }
        size = ftell(f);
        if (size <= 0 || size > 64 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
            fclose(f); fail(g, "invalid shader file size"); return SHADER_NONE;
        }
        code = host_arena_push(&g->scratch_arena, (size_t)size);
        if (!code) { fclose(f); fail(g, "shader scratch arena exhausted"); return SHADER_NONE; }
        ok = fread(code, 1, (size_t)size, f) == (size_t)size;
        fclose(f);
        if (!ok) { host_arena_reset_to(&g->scratch_arena, mark); fail(g, "shader read failed"); return SHADER_NONE; }
    }
    bool binary = size >= 4 && code[0] == 0x07230203u;
    if (binary && desc->define_count) {
        host_arena_reset_to(&g->scratch_arena, mark); fail(g, "defines cannot be applied to SPIR-V"); return SHADER_NONE;
    }
    if (!binary) {
#ifdef VK_MOBILE_WITH_SHADERC
        shaderc_compiler_t compiler = shaderc_compiler_initialize();
        shaderc_compile_options_t options = shaderc_compile_options_initialize();
        if (!compiler || !options) {
            if (options) shaderc_compile_options_release(options);
            if (compiler) shaderc_compiler_release(compiler);
            host_arena_reset_to(&g->scratch_arena, mark); fail(g, "shader compiler initialization failed"); return SHADER_NONE;
        }
        shaderc_env_version target = g->api_version >= VK_API_VERSION_1_3 ? shaderc_env_version_vulkan_1_3 :
            g->api_version >= VK_API_VERSION_1_2 ? shaderc_env_version_vulkan_1_2 : shaderc_env_version_vulkan_1_1;
        shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, target);
        for (uint32_t i = 0; i < desc->define_count; ++i) {
            const char *definition = desc->defines[i];
            if (!definition || !*definition || *definition == '=') { ok = false; break; }
            const char *equals = strchr(definition, '=');
            size_t name_size = equals ? (size_t)(equals - definition) : strlen(definition);
            const char *value = equals ? equals + 1 : "1";
            shaderc_compile_options_add_macro_definition(options, definition, name_size, value, strlen(value));
        }
        shaderc_shader_kind kind = desc->stage == STAGE_VERTEX ? shaderc_vertex_shader :
            desc->stage == STAGE_FRAGMENT ? shaderc_fragment_shader : shaderc_compute_shader;
        shaderc_compilation_result_t compiled = ok ? shaderc_compile_into_spv(compiler, (const char *)code, (size_t)size,
            kind, desc->path, entry, options) : NULL;
        if (!compiled || shaderc_result_get_compilation_status(compiled) != shaderc_compilation_status_success) {
            fail(g, "%s", compiled ? shaderc_result_get_error_message(compiled) : "invalid shader define or compilation failed");
            if (compiled) shaderc_result_release(compiled);
            shaderc_compile_options_release(options); shaderc_compiler_release(compiler);
            host_arena_reset_to(&g->scratch_arena, mark); return SHADER_NONE;
        }
        size_t compiled_size = shaderc_result_get_length(compiled);
        uint32_t *compiled_code = host_arena_push(&g->scratch_arena, compiled_size);
        if (!compiled_code || compiled_size > 64 * 1024 * 1024) {
            shaderc_result_release(compiled); shaderc_compile_options_release(options); shaderc_compiler_release(compiler);
            host_arena_reset_to(&g->scratch_arena, mark); fail(g, "compiled shader scratch arena exhausted"); return SHADER_NONE;
        }
        memcpy(compiled_code, shaderc_result_get_bytes(compiled), compiled_size);
        code = compiled_code; size = (long)compiled_size;
        shaderc_result_release(compiled); shaderc_compile_options_release(options); shaderc_compiler_release(compiler);
#else
        host_arena_reset_to(&g->scratch_arena, mark);
        fail(g, "GLSL compilation requires VK_MOBILE_WITH_SHADERC and shaderc"); return SHADER_NONE;
#endif
    }
    bool draw_index = false;
    if (size < 20 || (size & 3) || !spirv_supported(g, code, (size_t)size / 4, &draw_index)) {
        host_arena_reset_to(&g->scratch_arena, mark); fail(g, "invalid SPIR-V or descriptor bindings unsupported"); return SHADER_NONE;
    }
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
    SpvReflectShaderModule reflected = {0};
    if (spvReflectCreateShaderModule((size_t)size, code, &reflected) != SPV_REFLECT_RESULT_SUCCESS) {
        host_arena_reset_to(&g->scratch_arena, mark); fail(g, "SPIR-V reflection failed"); return SHADER_NONE;
    }
    if (!reflected_capabilities_supported(g, &reflected)) {
        spvReflectDestroyShaderModule(&reflected); host_arena_reset_to(&g->scratch_arena, mark); return SHADER_NONE;
    }
#endif
    VkShaderModuleCreateInfo create = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                         .codeSize = (size_t)size, .pCode = code };
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult result = vkCreateShaderModule(g->device, &create, NULL, &module);
    host_arena_reset_to(&g->scratch_arena, mark);
    if (result != VK_SUCCESS) {
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
        spvReflectDestroyShaderModule(&reflected);
#endif
        fail(g, "vkCreateShaderModule failed"); return SHADER_NONE;
    }
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
    g->shaders[index].reflect = reflected;
#endif
    g->shaders[index].module = module;
    g->shaders[index].stage = desc->stage;
    g->shaders[index].draw_index = draw_index;
    memcpy(g->shaders[index].entry, entry, strlen(entry) + 1);
    return (ShaderId)index;
}
static PipeSlot *pipe_slot(Gpu *g, Pipe p) {
    if (!p.index || p.index >= MAX_PIPELINES) return NULL;
    PipeSlot *s = &g->pipes[p.index];
    return s->pipeline && s->generation == p.gen ? s : NULL;
}
static Pipe create_graphics_pipeline(Gpu *g, const PipeDesc *desc);
static Pass *begin_graphics_pass(Gpu *g, const PassDesc *desc);
static bool pass_format_matches(const PassFormat *a, const PassFormat *b);
static bool prepare_pass_images(Pass *p, const PassDesc *desc);
static VkPipeline find_pipeline_variant(Gpu *g, PipeSlot *slot, Pipe pipe, DrawState state, PassFormat format);
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
// Specialization-sized push members cannot be reliably sized from the
// reflected default block size; reject them rather than undercount.
static bool reflected_push_has_specialization(const SpvReflectBlockVariable *block, uint32_t depth) {
    if (depth > 32 || (block->flags & SPV_REFLECT_VARIABLE_FLAGS_PHYSICAL_POINTER_COPY)) return true;
    for (uint32_t i = 0; i < block->array.dims_count; ++i)
        if (block->array.spec_constant_op_ids[i] != UINT32_MAX || !block->array.dims[i]) return true;
    for (uint32_t i = 0; i < block->member_count; ++i)
        if (reflected_push_has_specialization(&block->members[i], depth + 1)) return true;
    return false;
}

// Checks the selected entry against the actual fixed pipeline layout. Reflection
// is not a SPIR-V validator and does not prove pass/resource synchronization.
static bool reflected_shader_compatible(Gpu *g, ShaderSlot *shader, const char *name,
                                        SpvReflectShaderStageFlagBits stage, const PipeDesc *desc) {
    const SpvReflectShaderModule *module = &shader->reflect;
    const SpvReflectEntryPoint *entry = NULL;
    for (uint32_t i = 0; i < module->entry_point_count; ++i) if (!strcmp(module->entry_points[i].name, name)) {
        if (entry) { fail(g, "reflection: ambiguous entry point name"); return false; }
        entry = &module->entry_points[i];
    }
    if (!entry || entry->shader_stage != stage) {
        fail(g, "reflection: shader entry point or stage mismatch"); return false;
    }
    // Only flat scalar/vector vertex inputs are classified here. Matrices,
    // arrays and interface blocks need multi-location handling and remain the
    // caller's responsibility.
    if (stage == SPV_REFLECT_SHADER_STAGE_VERTEX_BIT) {
        for (uint32_t i = 0; i < entry->input_variable_count; ++i) {
            const SpvReflectInterfaceVariable *v = entry->input_variables[i];
            if (v->built_in >= 0 || (v->decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN) ||
                v->member_count || v->array.dims_count || !v->type_description ||
                (v->type_description->type_flags & SPV_REFLECT_TYPE_FLAG_MATRIX)) continue;
            SpvReflectTypeFlags type = v->type_description->type_flags;
            if (!(type & (SPV_REFLECT_TYPE_FLAG_FLOAT | SPV_REFLECT_TYPE_FLAG_INT))) continue;
            const VertexAttrib *attribute = NULL;
            for (uint32_t j = 0; j < desc->vertex_layout.attrib_count; ++j)
                if (desc->vertex_layout.attribs[j].location == v->location) { attribute = &desc->vertex_layout.attribs[j]; break; }
            if (!attribute) {
                snprintf(g->error, sizeof g->error, "reflection: missing vertex attribute at location %u", v->location); return false;
            }
            bool shader_uint = (type & SPV_REFLECT_TYPE_FLAG_INT) && !v->numeric.scalar.signedness;
            bool shader_float = (type & SPV_REFLECT_TYPE_FLAG_FLOAT) != 0;
            bool attribute_uint = attribute->format == ATTR_UINT8x4;
            if (v->numeric.scalar.width == 64 || (!shader_uint && !shader_float) || shader_uint != attribute_uint) {
                snprintf(g->error, sizeof g->error, "reflection: incompatible vertex attribute type at location %u", v->location); return false;
            }
        }
    }
    bool spec_operation = false;
    const uint32_t *words = module->_internal->spirv_code;
    size_t word_count = module->_internal->spirv_word_count;
    for (size_t i = 5; i < word_count; i += words[i] >> 16)
        if ((words[i] & 0xffffu) == SpvOpSpecConstantOp) spec_operation = true;
    static const SpvReflectDescriptorType types[5] = {
        SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE, SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLER,
        SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_IMAGE, SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER };
    for (uint32_t i = 0; i < entry->descriptor_set_count; ++i) {
        const SpvReflectDescriptorSet *set = &entry->descriptor_sets[i];
        for (uint32_t j = 0; j < set->binding_count; ++j) {
            const SpvReflectDescriptorBinding *binding = set->bindings[j];
            uint32_t n = binding->set;
            if (n >= g->descriptor_layout_count || binding->binding != 0 ||
                binding->descriptor_type != (n < 5 ? types[n] : SPV_REFLECT_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) ||
                (n >= 5 && stage != SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT)) {
                snprintf(g->error, sizeof g->error, "reflection: incompatible descriptor set %u binding %u type %u",
                         n, binding->binding, (unsigned)binding->descriptor_type); return false;
            }
            uint64_t count = 1;
            bool runtime = false;
            const SpvReflectArrayTraits *array = &binding->type_description->traits.array;
            if (array->dims_count && spec_operation) {
                fail(g, "reflection: descriptor array specialization expressions unsupported"); return false;
            }
            for (uint32_t k = 0; k < array->dims_count; ++k) {
                uint32_t dim = array->dims[k], id = array->spec_constant_op_ids[k];
                if (id != UINT32_MAX) for (uint32_t z = 0; z < desc->spec_count; ++z)
                    if (desc->spec_constants[z].id == id) dim = desc->spec_constants[z].value;
                if (!dim && id == UINT32_MAX) { runtime = true; continue; }
                if (!dim || count > UINT32_MAX / dim) {
                    fail(g, "reflection: invalid descriptor array size"); return false;
                }
                count *= dim;
            }
            uint32_t capacity = n == 0 && g->bindless ? g->sampled_capacity :
                n == 1 && g->bindless ? g->sampler_capacity :
                n == 2 && g->bindless ? g->storage_capacity : 1;
            if ((runtime && (!g->bindless || n >= 3 || array->dims_count != 1)) || count > capacity) {
                snprintf(g->error, sizeof g->error, "reflection: descriptor array exceeds set %u capacity %u", n, capacity);
                return false;
            }
            if (n >= 5) {
                uint32_t index = n - 5;
                uint8_t mask = index < desc->format.color_count ? (uint8_t)(1u << index) : 0x80u;
                if (index > desc->format.color_count || (index == desc->format.color_count && desc->format.depth == FMT_NONE) ||
                    binding->input_attachment_index != index || !(desc->format.input_attachment_mask & mask)) {
                    fail(g, "reflection: input attachment does not match pipeline subpass"); return false;
                }
            }
        }
    }
    uint32_t push_count = 0;
    if (spvReflectEnumerateEntryPointPushConstantBlocks(module, name, &push_count, NULL) != SPV_REFLECT_RESULT_SUCCESS || push_count > 1) {
        fail(g, "reflection: unsupported push-constant blocks"); return false;
    }
    if (push_count) {
        SpvReflectBlockVariable *push = NULL;
        if (spvReflectEnumerateEntryPointPushConstantBlocks(module, name, &push_count, &push) != SPV_REFLECT_RESULT_SUCCESS ||
            !push || spec_operation || reflected_push_has_specialization(push, 0) || !push->size || push->size > MAX_PUSH_CONSTANTS) {
            fail(g, "reflection: push-constant range unsupported or exceeds 128 bytes"); return false;
        }
    }
    return true;
}

static bool reflected_graphics_interfaces_compatible(Gpu *g, ShaderSlot *vertex, const char *vertex_name,
                                                      ShaderSlot *fragment, const char *fragment_name) {
    const SpvReflectEntryPoint *vertex_entry = NULL, *fragment_entry = NULL;
    for (uint32_t i = 0; i < vertex->reflect.entry_point_count; ++i)
        if (!strcmp(vertex->reflect.entry_points[i].name, vertex_name)) vertex_entry = &vertex->reflect.entry_points[i];
    for (uint32_t i = 0; i < fragment->reflect.entry_point_count; ++i)
        if (!strcmp(fragment->reflect.entry_points[i].name, fragment_name)) fragment_entry = &fragment->reflect.entry_points[i];
    if (!vertex_entry || !fragment_entry) {
        fail(g, "reflection: graphics entry point unavailable for interface validation"); return false;
    }
    for (uint32_t i = 0; i < fragment_entry->input_variable_count; ++i) {
        const SpvReflectInterfaceVariable *input = fragment_entry->input_variables[i];
        if (input->built_in >= 0 || (input->decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN) ||
            (input->component != UINT32_MAX && input->component != 0) || input->member_count ||
            input->array.dims_count || !input->type_description ||
            (input->type_description->type_flags & SPV_REFLECT_TYPE_FLAG_MATRIX)) continue;
        uint32_t input_component = input->component == UINT32_MAX ? 0 : input->component;
        SpvReflectTypeFlags input_type = input->type_description->type_flags;
        if (!(input_type & (SPV_REFLECT_TYPE_FLAG_FLOAT | SPV_REFLECT_TYPE_FLAG_INT)) ||
            input->type_description->traits.numeric.scalar.width == 64) continue;
        const SpvReflectInterfaceVariable *output = NULL;
        for (uint32_t j = 0; j < vertex_entry->output_variable_count; ++j) {
            const SpvReflectInterfaceVariable *candidate = vertex_entry->output_variables[j];
            if (candidate->built_in < 0 && !(candidate->decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN) &&
                candidate->location == input->location &&
                (candidate->component == UINT32_MAX ? 0 : candidate->component) == input_component) {
                output = candidate; break;
            }
        }
        if (!output || output->member_count || output->array.dims_count || !output->type_description ||
            (output->type_description->type_flags & SPV_REFLECT_TYPE_FLAG_MATRIX)) {
            snprintf(g->error, sizeof g->error, "reflection: missing vertex output at location %u",
                     input->location); return false;
        }
        SpvReflectTypeFlags output_type = output->type_description->type_flags;
        if (!(output_type & (SPV_REFLECT_TYPE_FLAG_FLOAT | SPV_REFLECT_TYPE_FLAG_INT)) ||
            output->type_description->traits.numeric.scalar.width == 64) continue;
        uint32_t input_components = (input_type & SPV_REFLECT_TYPE_FLAG_VECTOR) ? input->numeric.vector.component_count : 1;
        uint32_t output_components = (output_type & SPV_REFLECT_TYPE_FLAG_VECTOR) ? output->numeric.vector.component_count : 1;
        if ((input_type & (SPV_REFLECT_TYPE_FLAG_FLOAT | SPV_REFLECT_TYPE_FLAG_INT)) !=
                (output_type & (SPV_REFLECT_TYPE_FLAG_FLOAT | SPV_REFLECT_TYPE_FLAG_INT)) ||
            input->type_description->traits.numeric.scalar.width != output->type_description->traits.numeric.scalar.width ||
            input->type_description->traits.numeric.scalar.signedness != output->type_description->traits.numeric.scalar.signedness ||
            input_components != output_components) {
            snprintf(g->error, sizeof g->error, "reflection: vertex/fragment interface mismatch at location %u",
                     input->location); return false;
        }
    }
    return true;
}
#endif
Pipe pipe_create(Gpu *g, const PipeDesc *desc) {
    if (!g || !desc) { fail(g, "invalid pipeline description"); return PIPE_NIL; }
    if (!desc->compute && desc->vertex) return create_graphics_pipeline(g, desc);
    if (desc->vertex || desc->fragment || !desc->compute ||
        desc->compute >= SHADER_CAPACITY || !g->shaders[desc->compute].module || g->shaders[desc->compute].stage != STAGE_COMPUTE ||
        desc->spec_count > MAX_SPEC_CONSTANTS || desc->view_mask) {
        fail(g, "invalid compute pipeline description"); return PIPE_NIL;
    }
    uint32_t index;
    for (index = 1; index < MAX_PIPELINES && g->pipes[index].pipeline; ++index) {}
    if (index == MAX_PIPELINES) { fail(g, "pipeline capacity exceeded"); return PIPE_NIL; }
    VkSpecializationMapEntry maps[MAX_SPEC_CONSTANTS];
    uint32_t values[MAX_SPEC_CONSTANTS];
    for (uint32_t i = 0; i < desc->spec_count; ++i) {
        for (uint32_t j = 0; j < i; ++j)
            if (desc->spec_constants[i].id == desc->spec_constants[j].id) {
                fail(g, "duplicate specialization constant"); return PIPE_NIL;
            }
        maps[i] = (VkSpecializationMapEntry){ .constantID = desc->spec_constants[i].id,
                                               .offset = i * sizeof(uint32_t), .size = sizeof(uint32_t) };
        values[i] = desc->spec_constants[i].value;
    }
    VkSpecializationInfo spec = { .mapEntryCount = desc->spec_count, .pMapEntries = maps,
                                   .dataSize = desc->spec_count * sizeof(uint32_t), .pData = values };
    const char *entry = desc->compute_entry ? desc->compute_entry : g->shaders[desc->compute].entry;
    if (!*entry) { fail(g, "missing compute entry point"); return PIPE_NIL; }
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
    if (!reflected_shader_compatible(g, &g->shaders[desc->compute], entry, SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT, desc)) return PIPE_NIL;
#endif
    VkComputePipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = g->shaders[desc->compute].module,
                   .pName = entry, .pSpecializationInfo = desc->spec_count ? &spec : NULL },
        .layout = g->pipeline_layout };
    PipeSlot *s = &g->pipes[index];
    if (vkCreateComputePipelines(g->device, g->pipeline_cache, 1, &create, NULL, &s->pipeline) != VK_SUCCESS) {
        fail(g, "vkCreateComputePipelines failed"); return PIPE_NIL;
    }
    if (!s->generation) s->generation = 1;
    return (Pipe){index, s->generation};
}
void pipe_destroy(Gpu *g, Pipe p) {
    if (!g) return;
    PipeSlot *s = pipe_slot(g, p);
    if (!s) { fail(g, "invalid pipeline handle"); return; }
    if (g->active_pass) { fail(g, "cannot destroy a pipeline during a pass"); return; }
    if (!wait_and_retire(g)) return;
    vkDestroyPipeline(g->device, s->pipeline, NULL);
    for (uint32_t i = 0; i < MAX_PIPELINES; ++i) {
        PipeVariant *variant = &g->variants[i];
        if (variant->pipeline && variant->owner.index == p.index && variant->owner.gen == p.gen) {
            vkDestroyPipeline(g->device, variant->pipeline, NULL);
            *variant = (PipeVariant){0};
        }
    }
    uint32_t generation = s->generation + 1u; if (!generation) generation = 1;
    *s = (PipeSlot){ .generation = generation };
}
Pass *begin_pass(Gpu *g, const PassDesc *desc) {
    if (!g || !desc) { fail(g, "invalid pass description"); return NULL; }
    if (desc->kind == PASS_GRAPHICS) return begin_graphics_pass(g, desc);
    const char *pass = desc->name ? desc->name : "unnamed";
    if (g->active_pass || g->upload_open || desc->kind != PASS_COMPUTE ||
        desc->color_count || desc->has_depth || desc->subpass_count || desc->view_mask || desc->image_count > MAX_IMAGE_USES ||
        desc->buffer_count > MAX_BUFFER_USES) {
        fail(g, "pass '%s': unsupported compute pass", pass); return NULL;
    }
    PipeSlot *pipe = pipe_slot(g, desc->pipe);
    if (!pipe || pipe->graphics) { fail(g, "pass '%s': invalid compute pipeline", pass); return NULL; }
    host_arena_reset_to(&g->frame_arena, 0);
    Pass *p = host_arena_push(&g->frame_arena, sizeof *p);
    if (!p) { fail(g, "pass '%s': frame arena exhausted", pass); return NULL; }
    p->gpu = g; p->pipe = desc->pipe;
    VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = g->command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    if (vkAllocateCommandBuffers(g->device, &alloc, &p->command) != VK_SUCCESS) {
        host_arena_reset_to(&g->frame_arena, 0); fail(g, "pass '%s': command buffer allocation failed", pass); return NULL;
    }
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (vkBeginCommandBuffer(p->command, &begin) != VK_SUCCESS) {
        vkFreeCommandBuffers(g->device, g->command_pool, 1, &p->command);
        host_arena_reset_to(&g->frame_arena, 0); fail(g, "pass '%s': vkBeginCommandBuffer failed", pass); return NULL;
    }
    async_pass_dependency(g, p->command);
    if (g->pipeline_stats_pool) {
        vkCmdResetQueryPool(p->command, g->pipeline_stats_pool, 0, 1);
        vkCmdBeginQuery(p->command, g->pipeline_stats_pool, 0, 0);
    }
    VkBufferMemoryBarrier2 *barriers = desc->buffer_count ? host_arena_push(&g->frame_arena,
        MAX_BUFFER_USES * BUFFER_SEGMENT_CAPACITY * sizeof *barriers) : NULL;
    uint32_t barrier_count = 0;
    if (desc->buffer_count && !barriers) {
        fail(g, "pass '%s': buffer barrier arena exhausted", pass); vkFreeCommandBuffers(g->device, g->command_pool, 1, &p->command);
        host_arena_reset_to(&g->frame_arena, 0); return NULL;
    }
    for (uint32_t i = 0; i < desc->buffer_count; ++i) {
        BufferUse use = desc->buffers[i]; BufferSlot *buffer;
        bool indirect = use.kind == BUFFER_ACCESS_INDIRECT;
        bool shader = use.kind == BUFFER_ACCESS_STORAGE || use.kind == BUFFER_ACCESS_UNIFORM ||
                      use.kind == BUFFER_ACCESS_SHADER;
        if ((!indirect && !shader) ||
            (indirect ? use.stages != STAGE_INDIRECT :
                (!(use.stages & STAGE_COMPUTE) || (use.stages & ~(STAGE_VERTEX | STAGE_FRAGMENT | STAGE_COMPUTE)))) ||
            (use.access != ACC_READ && use.access != ACC_WRITE && use.access != ACC_RW) ||
            (use.kind != BUFFER_ACCESS_STORAGE && use.access != ACC_READ) ||
            !range_slot(g, use.range, &buffer) || !(buffer->usage & (indirect ? VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT :
                use.kind == BUFFER_ACCESS_UNIFORM ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : use.kind == BUFFER_ACCESS_SHADER ?
                (VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))) {
            fail(g, "pass '%s' buffer[%u]: invalid declaration {index %u, gen %u, kind %d, access %d, stages 0x%x}",
                 pass, i, use.range.buffer.index, use.range.buffer.gen,
                 (int)use.kind, (int)use.access, (unsigned)use.stages);
            vkFreeCommandBuffers(g->device, g->command_pool, 1, &p->command);
            host_arena_reset_to(&g->frame_arena, 0); return NULL;
        }
        for (uint32_t j = 0; j < i; ++j) {
            BufferUse previous = desc->buffers[j];
            bool indirect_storage = (indirect && previous.kind == BUFFER_ACCESS_STORAGE) ||
                                    (use.kind == BUFFER_ACCESS_STORAGE && previous.kind == BUFFER_ACCESS_INDIRECT);
            if (!indirect_storage && previous.range.buffer.index == use.range.buffer.index && previous.range.buffer.gen == use.range.buffer.gen &&
                previous.range.offset < use.range.offset + use.range.size && use.range.offset < previous.range.offset + previous.range.size) {
                fail(g, "pass '%s' buffer[%u]: overlaps buffer[%u] {index %u}",
                     pass, i, j, use.range.buffer.index);
                vkFreeCommandBuffers(g->device, g->command_pool, 1, &p->command);
                host_arena_reset_to(&g->frame_arena, 0); return NULL;
            }
        }
        VkAccessFlags2 access = indirect ? VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT :
            use.kind == BUFFER_ACCESS_UNIFORM ? VK_ACCESS_2_UNIFORM_READ_BIT :
            use.kind == BUFFER_ACCESS_SHADER ?
                (((buffer->usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ? VK_ACCESS_2_UNIFORM_READ_BIT : 0) |
                 ((buffer->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ? VK_ACCESS_2_SHADER_STORAGE_READ_BIT : 0)) :
            ((use.access != ACC_WRITE ? VK_ACCESS_2_SHADER_STORAGE_READ_BIT : 0) |
             (use.access != ACC_READ ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : 0));
        VkPipelineStageFlags2 stage = indirect ? VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier_count += buffer_barriers(buffer, use.range, stage, access, barriers + barrier_count);
        p->buffer_uses[p->buffer_use_count++] = use;
    }
    if (barrier_count) {
        VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .bufferMemoryBarrierCount = barrier_count, .pBufferMemoryBarriers = barriers };
        pipeline_barrier(p->gpu, p->command, &dep); ++p->barriers;
    }
    if (!prepare_pass_images(p, desc)) {
        vkFreeCommandBuffers(g->device, g->command_pool, 1, &p->command);
        host_arena_reset_to(&g->frame_arena, 0); return NULL;
    }
    vkCmdBindPipeline(p->command, VK_PIPELINE_BIND_POINT_COMPUTE, pipe->pipeline);
    if (g->bindless) vkCmdBindDescriptorSets(p->command, VK_PIPELINE_BIND_POINT_COMPUTE, g->pipeline_layout,
                                               0, 3, g->descriptor_sets, 0, NULL);
    ++p->pipeline_binds; g->active_pass = p; return p;
}
void bind_pipe(Pass *p, Pipe pipe) {
    if (!p) return;
    PipeSlot *s = pipe_slot(p->gpu, pipe);
    if (!s || s->graphics != p->graphics) {
        fail(p->gpu, "pipeline variant is incompatible with active pass"); p->failed = true; return;
    }
    if (p->manual_mode && p->graphics && !HANDLE_VALID(p->pipe) && s->state.samples == p->state.samples)
        p->state = s->state;
    VkPipeline pipeline = p->graphics ? find_pipeline_variant(p->gpu, s, pipe, p->state, p->format) : s->pipeline;
    if (!pipeline || ((p->depth_read_only || (p->format.depth_read_only_mask & (1u << p->subpass_index))) && p->state.depth_write)) {
        fail(p->gpu, "pipeline variant is incompatible with active pass"); p->failed = true; return;
    }
    vkCmdBindPipeline(p->command, p->graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    p->pipe = pipe; ++p->pipeline_binds;
}
static void compute_work_barrier(Pass *p) {
    if (!p->dispatches) return;
    // An indirect command reads its arguments before its compute work begins.
    // A later dispatch may overwrite them, so order the indirect read before
    // subsequent shader writes even if the argument range was not declared.
    if (p->compute_indirect_read) {
        VkMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT };
        VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
            .memoryBarrierCount = 1, .pMemoryBarriers = &barrier };
        pipeline_barrier(p->gpu, p->command, &dep); ++p->barriers;
        p->compute_indirect_read = false;
    }
    VkBufferMemoryBarrier2 barriers[MAX_BUFFER_USES]; uint32_t n = 0;
    for (uint32_t i = 0; i < p->buffer_use_count; ++i) {
        BufferUse use = p->buffer_uses[i];
        if (use.access == ACC_READ) continue;
        BufferSlot *buffer = &p->gpu->buffers[use.range.buffer.index];
        barriers[n++] = (VkBufferMemoryBarrier2){ .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = buffer->buffer, .offset = use.range.offset, .size = use.range.size };
    }
    if (n) {
        VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .bufferMemoryBarrierCount = n, .pBufferMemoryBarriers = barriers };
        pipeline_barrier(p->gpu, p->command, &dep); ++p->barriers;
    }
    VkImageMemoryBarrier2 image_barriers[MAX_IMAGE_USES]; uint32_t image_count = 0;
    for (uint32_t i = 0; i < p->image_use_count; ++i) {
        ImageUse use = p->image_uses[i];
        if (use.type != IMAGE_STORAGE || use.access == ACC_READ) continue;
        ImageSlot *image = &p->gpu->images[use.image.image.index];
        image_barriers[image_count++] = (VkImageMemoryBarrier2){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, use.image.mip,
                use.image.mip_count ? use.image.mip_count : 1, use.image.layer, use.image.layer_count ? use.image.layer_count : 1} };
    }
    if (image_count) {
        VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = image_count,
                                 .pImageMemoryBarriers = image_barriers };
        pipeline_barrier(p->gpu, p->command, &dep); ++p->barriers;
    }
}
void dispatch(Pass *p, DataSpan push, uint32_t x, uint32_t y, uint32_t z) {
    if (!p || p->failed) return;
    Gpu *g = p->gpu;
    if (p->graphics) { fail(g, "dispatch requires a compute pass"); p->failed = true; return; }
    if (push.size > MAX_PUSH_CONSTANTS || (push.size & 3u) || (push.size && !push.data) ||
        x > g->properties.limits.maxComputeWorkGroupCount[0] ||
        y > g->properties.limits.maxComputeWorkGroupCount[1] ||
        z > g->properties.limits.maxComputeWorkGroupCount[2]) {
        fail(g, "invalid dispatch or push constants"); p->failed = true; return;
    }
    compute_work_barrier(p);
    if (push.size) vkCmdPushConstants(p->command, g->pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                      0, push.size, push.data);
    vkCmdDispatch(p->command, x, y, z); ++p->dispatches;
}
static RetiredPass *copy_pass_lifetime(Pass *p) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < p->view_count; ++i) if (!p->view_cached[i]) ++count;
    for (PassImageView *v = p->extra_views; v; v = v->next) ++count;
    uint32_t pool_count = 0;
    for (PassExtraPool *ep = p->extra_pools; ep; ep = ep->next) ++pool_count;
    HostArena arena = {0};
    if (!host_arena_create(&arena, sizeof(RetiredPass) + (size_t)count * sizeof(VkImageView) +
                                   (size_t)pool_count * sizeof(PassExtraPool) + 128))
        return NULL;
    RetiredPass *retired = host_arena_push(&arena, sizeof *retired);
    VkImageView *views = count ? host_arena_push(&arena, (size_t)count * sizeof *views) : NULL;
    if (!retired || (count && !views)) { host_arena_destroy(&arena); return NULL; }
    retired->arena = arena; retired->command = p->command;
    retired->render_pass = p->owns_render_pass ? p->render_pass : VK_NULL_HANDLE;
    retired->continuation_pass = p->owns_continuation_pass ? p->continuation_pass : VK_NULL_HANDLE;
    retired->scratch = p->scratch;
    retired->framebuffer = p->owns_framebuffer ? p->framebuffer : VK_NULL_HANDLE;
    retired->view_count = count; retired->views = views;
    retired->pools[0] = p->uniform_pool; retired->pools[1] = p->storage_pool; retired->pools[2] = p->input_pool;
    for (uint32_t i = 0; i < 3; ++i) retired->pools[3 + i] = p->image_pools[i];
    for (PassExtraPool *ep = p->extra_pools; ep; ep = ep->next) {
        PassExtraPool *copy = host_arena_push(&retired->arena, sizeof *copy);
        if (copy) { copy->pool = ep->pool; copy->next = retired->extra_pools; retired->extra_pools = copy; }
    }
    uint32_t index = 0;
    for (uint32_t i = 0; i < p->view_count; ++i) if (!p->view_cached[i]) views[index++] = p->views[i];
    for (PassImageView *v = p->extra_views; v; v = v->next) views[index++] = v->view;
    return retired;
}
void end_pass(Pass *p) {
    if (!p) return;
    Gpu *g = p->gpu;
    if (p->graphics) {
        if (p->subpass_index + 1 < p->subpass_count) {
            fail(g, "render pass ended before its final subpass"); p->failed = true;
            while (++p->subpass_index < p->subpass_count) vkCmdNextSubpass(p->command, VK_SUBPASS_CONTENTS_INLINE);
        }
        vkCmdEndRenderPass(p->command);
    }
    if (g->pipeline_stats_pool) vkCmdEndQuery(p->command, g->pipeline_stats_pool, 0);
    if (!p->failed) {
        VkBufferMemoryBarrier2 barriers[MAX_BUFFER_USES]; uint32_t n = 0;
        for (uint32_t i = 0; i < p->buffer_use_count; ++i) {
            BufferUse use = p->buffer_uses[i];
            if (use.access == ACC_READ) continue;
            BufferSlot *buffer = &g->buffers[use.range.buffer.index];
            VkPipelineStageFlags2 stages = p->graphics ?
                (((use.stages & STAGE_VERTEX) ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT : 0) |
                 ((use.stages & STAGE_FRAGMENT) ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0)) : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            barriers[n++] = (VkBufferMemoryBarrier2){ .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                .srcStageMask = stages, .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .buffer = buffer->buffer, .offset = use.range.offset, .size = use.range.size };
        }
        if (n) {
            VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .bufferMemoryBarrierCount = n, .pBufferMemoryBarriers = barriers };
            pipeline_barrier(p->gpu, p->command, &dep); ++p->barriers;
        }
    }
    VkResult r = vkEndCommandBuffer(p->command);
    RetiredPass *retired = NULL;
    if (r == VK_SUCCESS && !p->failed) {
        if (g->async_frames && g->frame_active) retired = copy_pass_lifetime(p);
        VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                 .commandBufferCount = 1, .pCommandBuffers = &p->command };
        r = vkQueueSubmit(g->queue, 1, &submit, VK_NULL_HANDLE);
        if (r == VK_SUCCESS && retired) {
            FrameSlot *frame = &g->frames[g->frame_slot];
            retired->next = frame->passes; frame->passes = retired;
        } else {
            if (retired) { HostArena arena = retired->arena; host_arena_destroy(&arena); retired = NULL; }
            if (r == VK_SUCCESS) { ++g->stats.waits.queue_idle_calls; r = vkQueueWaitIdle(g->queue); }
        }
    }
    if (r != VK_SUCCESS) {
        if (g->pipeline_stats_pool) g->stats.pipeline_stats_valid = false;
        fail(g, "pass submission failed");
    }
    if (r == VK_SUCCESS && !p->failed) {
        for (uint32_t i = 0; i < p->buffer_use_count; ++i) {
            BufferUse use = p->buffer_uses[i];
            if (use.kind == BUFFER_ACCESS_STORAGE && use.access != ACC_READ) {
                BufferSlot *buffer = &g->buffers[use.range.buffer.index];
                VkPipelineStageFlags2 stages = p->graphics ?
                    (((use.stages & STAGE_VERTEX) ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT : 0) |
                     ((use.stages & STAGE_FRAGMENT) ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0)) : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                buffer->writer_stages |= stages;
                buffer->writer_access |= VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
                buffer_record_write(buffer, use.range, stages, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
            }
        }
        if (g->pipeline_stats_pool) {
            uint64_t counters[3] = {0};
            ++g->stats.waits.query_wait_calls;
            if (vkGetQueryPoolResults(g->device, g->pipeline_stats_pool, 0, 1, sizeof counters,
                    counters, sizeof counters, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
                g->stats.vertex_shader_invocations += counters[0];
                g->stats.fragment_shader_invocations += counters[1];
                g->stats.compute_shader_invocations += counters[2];
            } else { g->stats.pipeline_stats_valid = false; fail(g, "pipeline statistics read failed"); }
        }
        g->stats.dispatches += p->dispatches;
        g->stats.draw_calls += p->draws;
        if (p->draws || p->dispatches) for (uint32_t i = 0; i < p->image_use_count; ++i) {
            ImageUse use = p->image_uses[i];
            if (use.type != IMAGE_STORAGE || use.access == ACC_READ) continue;
            ImageSlot *image = &g->images[use.image.image.index];
            uint32_t layers = use.image.layer_count ? use.image.layer_count : 1;
            uint32_t mips = use.image.mip_count ? use.image.mip_count : 1;
            for (uint32_t layer = 0; layer < layers; ++layer) for (uint32_t mip = 0; mip < mips; ++mip) {
                ImageState *state = &image->states[(size_t)(use.image.layer + layer) * image->mips + use.image.mip + mip];
                for (uint32_t j = 0; j < p->tracked_count; ++j)
                    if (p->tracked_states[j] == state) { p->final_states[j].defined = true; break; }
            }
        }
        for (uint32_t i = 0; i < p->tracked_count; ++i) *p->tracked_states[i] = p->final_states[i];
        g->stats.pipeline_binds += p->pipeline_binds;
        g->stats.barriers_emitted += p->barriers;
        uint32_t splits = p->split_stats.storage_splits + p->split_stats.indirect_count_splits;
        g->stats.pass_splits += splits;
        if (splits) {
            if (g->stats.split_pass_count < MAX_SPLIT_PASS_STATS)
                g->stats.split_passes[g->stats.split_pass_count++] = p->split_stats;
            else ++g->stats.split_passes_dropped;
        }
    }
    if (!retired) {
        vkFreeCommandBuffers(g->device, g->command_pool, 1, &p->command);
        destroy_pass_scratch(g, p->scratch);
        if (p->input_pool) vkDestroyDescriptorPool(g->device, p->input_pool, NULL);
        if (p->uniform_pool) vkDestroyDescriptorPool(g->device, p->uniform_pool, NULL);
        if (p->storage_pool) vkDestroyDescriptorPool(g->device, p->storage_pool, NULL);
        for (uint32_t i = 0; i < 3; ++i) if (p->image_pools[i]) vkDestroyDescriptorPool(g->device, p->image_pools[i], NULL);
        for (PassExtraPool *ep = p->extra_pools; ep; ep = ep->next)
            if (ep->pool) vkDestroyDescriptorPool(g->device, ep->pool, NULL);
        for (PassImageView *v = p->extra_views; v; v = v->next) vkDestroyImageView(g->device, v->view, NULL);
        if (p->owns_framebuffer && p->framebuffer) vkDestroyFramebuffer(g->device, p->framebuffer, NULL);
        for (uint32_t i = 0; i < p->view_count; ++i) if (!p->view_cached[i]) vkDestroyImageView(g->device, p->views[i], NULL);
        if (p->owns_continuation_pass && p->continuation_pass) vkDestroyRenderPass(g->device, p->continuation_pass, NULL);
        if (p->owns_render_pass && p->render_pass) vkDestroyRenderPass(g->device, p->render_pass, NULL);
    }
    g->active_pass = NULL;
    host_arena_reset_to(&g->frame_arena, 0);
}
FrameStats frame_stats(const Gpu *g) { return g ? g->stats : (FrameStats){0}; }
bool gpu_profile_result(const Gpu *g, GpuProfileResult *out) {
    if (!g || !out || !g->completed_profile_valid) return false;
    *out = g->completed_profile;
    return true;
}

static VkFormat image_format(Format f) {
    static const VkFormat formats[FMT_COUNT] = {
        [FMT_RGBA8_UNORM] = VK_FORMAT_R8G8B8A8_UNORM, [FMT_RGBA8_SRGB] = VK_FORMAT_R8G8B8A8_SRGB,
        [FMT_BGRA8_UNORM] = VK_FORMAT_B8G8R8A8_UNORM, [FMT_BGRA8_SRGB] = VK_FORMAT_B8G8R8A8_SRGB,
        [FMT_RGBA16F] = VK_FORMAT_R16G16B16A16_SFLOAT, [FMT_RGBA32F] = VK_FORMAT_R32G32B32A32_SFLOAT,
        [FMT_RG16F] = VK_FORMAT_R16G16_SFLOAT, [FMT_RG8_UNORM] = VK_FORMAT_R8G8_UNORM,
        [FMT_R32F] = VK_FORMAT_R32_SFLOAT, [FMT_R16F] = VK_FORMAT_R16_SFLOAT,
        [FMT_R8_UNORM] = VK_FORMAT_R8_UNORM, [FMT_RGB10A2_UNORM] = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
        [FMT_R11G11B10F] = VK_FORMAT_B10G11R11_UFLOAT_PACK32,
        [FMT_B5G6R5_UNORM] = VK_FORMAT_B5G6R5_UNORM_PACK16,
        [FMT_BGR5A1_UNORM] = VK_FORMAT_B5G5R5A1_UNORM_PACK16,
        [FMT_D16_UNORM] = VK_FORMAT_D16_UNORM, [FMT_D24S8] = VK_FORMAT_D24_UNORM_S8_UINT,
        [FMT_D32F] = VK_FORMAT_D32_SFLOAT, [FMT_R32_UINT] = VK_FORMAT_R32_UINT,
        [FMT_RGBA8_UINT] = VK_FORMAT_R8G8B8A8_UINT, [FMT_RGBA8_SNORM] = VK_FORMAT_R8G8B8A8_SNORM,
        [FMT_ETC2_RGB8_UNORM] = VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,
        [FMT_ETC2_RGB8_SRGB] = VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,
        [FMT_ETC2_RGBA8_UNORM] = VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
        [FMT_ETC2_RGBA8_SRGB] = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,
        [FMT_EAC_R11_UNORM] = VK_FORMAT_EAC_R11_UNORM_BLOCK,
        [FMT_EAC_RG11_UNORM] = VK_FORMAT_EAC_R11G11_UNORM_BLOCK,
        [FMT_ASTC_4x4_UNORM] = VK_FORMAT_ASTC_4x4_UNORM_BLOCK, [FMT_ASTC_4x4_SRGB] = VK_FORMAT_ASTC_4x4_SRGB_BLOCK,
        [FMT_ASTC_5x5_UNORM] = VK_FORMAT_ASTC_5x5_UNORM_BLOCK, [FMT_ASTC_5x5_SRGB] = VK_FORMAT_ASTC_5x5_SRGB_BLOCK,
        [FMT_ASTC_6x6_UNORM] = VK_FORMAT_ASTC_6x6_UNORM_BLOCK, [FMT_ASTC_6x6_SRGB] = VK_FORMAT_ASTC_6x6_SRGB_BLOCK,
        [FMT_ASTC_8x8_UNORM] = VK_FORMAT_ASTC_8x8_UNORM_BLOCK, [FMT_ASTC_8x8_SRGB] = VK_FORMAT_ASTC_8x8_SRGB_BLOCK
    };
    return f > FMT_NONE && f < FMT_COUNT ? formats[f] : VK_FORMAT_UNDEFINED;
}
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../desktop/external/stb_image.h"
#pragma GCC diagnostic pop

static bool depth_format(Format f) { return f == FMT_D16_UNORM || f == FMT_D24S8 || f == FMT_D32F; }
Image image_create(Gpu *g, const ImageDesc *desc) {
    if (!g || !desc) { fail(g, "image_create: missing description"); return IMAGE_NIL; }
    const char *name = desc->name ? desc->name : "unnamed";
    if (g->active_pass || g->upload_open || image_format(desc->format) == VK_FORMAT_UNDEFINED || !desc->usage ||
        (desc->usage & ~(IMG_SAMPLED | IMG_STORAGE | IMG_ATTACH | IMG_INPUT_ATTACH | IMG_XFER_SRC | IMG_XFER_DST)) ||
        (desc->transient && (desc->usage & (IMG_SAMPLED | IMG_STORAGE | IMG_XFER_SRC | IMG_XFER_DST))) ||
        (desc->transient && !(desc->usage & (IMG_ATTACH | IMG_INPUT_ATTACH))) || desc->frame_shift >= 32 ||
        (desc->format >= FMT_ETC2_RGB8_UNORM && desc->format <= FMT_EAC_RG11_UNORM && !g->texture_etc2) ||
        (desc->format >= FMT_ASTC_4x4_UNORM && desc->format <= FMT_ASTC_8x8_SRGB && !g->texture_astc)) {
        fail(g, "image '%s': unsupported description (format %d, usage 0x%x, samples %d)",
             name, (int)desc->format, desc->usage, (int)desc->samples);
        return IMAGE_NIL;
    }
    uint32_t w = desc->width ? desc->width : (g->info.width >> desc->frame_shift);
    uint32_t h = desc->height ? desc->height : (g->info.height >> desc->frame_shift);
    if (!w && !desc->width && g->info.width) w = 1;
    if (!h && !desc->height && g->info.height) h = 1;
    uint32_t depth = desc->depth ? desc->depth : 1;
    uint32_t layers = desc->layers ? desc->layers : 1;
    uint32_t mips = desc->mips ? desc->mips : 1;
    SampleCount samples = desc->samples ? desc->samples : SC_1;
    if (!w || !h || (depth > 1 && layers != 1) ||
        (samples != SC_1 && samples != SC_2 && samples != SC_4 && samples != SC_8) ||
        (samples != SC_1 && (mips != 1 || depth != 1))) {
        fail(g, "image '%s': invalid dimensions %ux%ux%u, %u layers, %u mips, samples %d",
             name, w, h, depth, layers, mips, (int)samples);
        return IMAGE_NIL;
    }
    uint32_t max_dimension = w > h ? w : h;
    if (depth > max_dimension) max_dimension = depth;
    uint32_t max_mips = 0;
    for (uint32_t d = max_dimension; d; d >>= 1) ++max_mips;
    if (mips > max_mips) {
        fail(g, "image '%s' %ux%u: %u mip levels requested, maximum is %u",
             name, w, h, mips, max_mips);
        return IMAGE_NIL;
    }
    VkImageUsageFlags usage = 0;
    if (desc->usage & IMG_SAMPLED) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (desc->usage & IMG_STORAGE) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (desc->usage & IMG_ATTACH) usage |= depth_format(desc->format)
        ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (desc->usage & IMG_INPUT_ATTACH) usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    if (desc->usage & IMG_XFER_SRC) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (desc->usage & IMG_XFER_DST) usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (desc->transient) usage |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    VkImageType type = depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    VkImageFormatProperties props;
    if (vkGetPhysicalDeviceImageFormatProperties(g->physical, image_format(desc->format), type,
            VK_IMAGE_TILING_OPTIMAL, usage, 0, &props) != VK_SUCCESS ||
        w > props.maxExtent.width || h > props.maxExtent.height || depth > props.maxExtent.depth ||
        mips > props.maxMipLevels || layers > props.maxArrayLayers || !(props.sampleCounts & (uint32_t)samples)) {
        fail(g, "image '%s': format %d not supported at %ux%u, %u mips, %u layers, samples %d",
             name, (int)desc->format, w, h, mips, layers, (int)samples);
        return IMAGE_NIL;
    }
    uint32_t index;
    for (index = 1; index < IMAGE_CAPACITY && g->images[index].image; ++index) {}
    if (index == IMAGE_CAPACITY) { fail(g, "image '%s': image capacity exceeded", name); return IMAGE_NIL; }
    VkImageCreateInfo create = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = type,
        .format = image_format(desc->format), .extent = {w, h, depth}, .mipLevels = mips,
        .arrayLayers = layers, .samples = (VkSampleCountFlagBits)samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    ImageSlot *s = &g->images[index];
    VkResult created = vkCreateImage(g->device, &create, NULL, &s->image);
    if (created != VK_SUCCESS) {
        fail(g, "image '%s' %ux%u: vkCreateImage failed (%d)", name, w, h, (int)created);
        return IMAGE_NIL;
    }
    VkMemoryDedicatedRequirements ded_req = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS
    };
    VkMemoryRequirements2 req2 = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
        .pNext = &ded_req
    };
    VkImageMemoryRequirementsInfo2 req_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
        .image = s->image
    };
    vkGetImageMemoryRequirements2(g->device, &req_info, &req2);
    VkMemoryRequirements req = req2.memoryRequirements;
    uint32_t memory = UINT32_MAX; int best = -1;
    for (uint32_t i = 0; i < g->memory_properties.memoryTypeCount; ++i) {
        if (!(req.memoryTypeBits & (1u << i))) continue;
        VkMemoryPropertyFlags f = g->memory_properties.memoryTypes[i].propertyFlags;
        if (!desc->transient && (f & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) continue;
        int score = ((f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? 1 : 0) +
                    ((desc->transient && (f & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) ? 4 : 0);
        if (score > best) { best = score; memory = i; }
    }
    if (memory == UINT32_MAX) { fail(g, "image '%s': no compatible memory type", name); goto bad_image; }
    bool is_lazy = (g->memory_properties.memoryTypes[memory].propertyFlags &
                    VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) != 0;
    bool force_dedicated = ded_req.requiresDedicatedAllocation || ded_req.prefersDedicatedAllocation;
    if (!oa_suballoc_memory(g, &req, memory, false, false, is_lazy,
                            force_dedicated, force_dedicated ? s->image : VK_NULL_HANDLE, &s->alloc) ||
        vkBindImageMemory(g->device, s->image, s->alloc.memory, s->alloc.offset) != VK_SUCCESS) {
        fail(g, "image '%s': allocation or binding failed", name);
        goto bad_image;
    }
    if (layers > SIZE_MAX / mips || (size_t)layers * mips > SIZE_MAX / sizeof(ImageState)) {
        fail(g, "image '%s': state size overflow", name); goto bad_image;
    }
    size_t state_bytes = (size_t)layers * mips * sizeof(ImageState);
    if (!host_arena_create(&s->state_arena, state_bytes) ||
        !(s->states = host_arena_push(&s->state_arena, state_bytes))) {
        fail(g, "image '%s': state arena exhausted (%zu bytes)", name, state_bytes);
        goto bad_image;
    }
    s->width = w; s->height = h; s->depth = depth; s->layers = layers;
    s->mips = mips; s->usage = desc->usage; s->format = desc->format; s->samples = samples;
    snprintf(s->name, sizeof s->name, "%s", desc->name ? desc->name : "");
    s->desc = *desc; s->desc.name = NULL; s->frame_sized = !desc->width || !desc->height;
    if (!s->generation) s->generation = 1;
    Image result = {index, s->generation};
    if (g->bindless && !g->resizing_images && (((s->usage & IMG_SAMPLED) && !image_sampled_id(g, result)) ||
        ((s->usage & IMG_STORAGE) && !image_storage_id(g, result)))) {
        image_destroy(g, result); return IMAGE_NIL;
    }
    return result;
bad_image:
    host_arena_destroy(&s->state_arena);
    if (s->image) vkDestroyImage(g->device, s->image, NULL);
    if (s->alloc.memory) oa_suballoc_free(g, &s->alloc);
    { uint32_t gen = s->generation; *s = (ImageSlot){.generation = gen}; }
    return IMAGE_NIL;
}
static bool destroy_image(Gpu *g, Image img) {
    if (!g || !img.index || img.index >= IMAGE_CAPACITY || !g->images[img.index].image ||
        g->images[img.index].generation != img.gen) { fail(g, "invalid image handle"); return false; }
    if (g->active_pass) { fail(g, "cannot destroy an image during a pass"); return false; }
    ImageSlot *s = &g->images[img.index];
    if (s->swapchain_image) { fail(g, "swapchain images are owned by the GPU"); return false; }
    if (g->async_frames && !s->imported && (g->frame_active || g->frames[g->frame_slot].submitted)) {
        uint32_t view_count = 0, fb_count = 0;
        for (uint32_t i = 1; i < g->sampled_capacity; ++i)
            if (g->sampled_descriptors[i].view && g->sampled_descriptors[i].sub.image.index == img.index &&
                g->sampled_descriptors[i].sub.image.gen == img.gen) ++view_count;
        for (uint32_t i = 1; i < g->storage_capacity; ++i)
            if (g->storage_descriptors[i].view && g->storage_descriptors[i].sub.image.index == img.index &&
                g->storage_descriptors[i].sub.image.gen == img.gen) ++view_count;
        for (uint32_t i = 0; i < VIEW_CACHE_CAP; ++i) {
            ViewCacheEntry *ve = &g->view_cache[i];
            if (ve->occupied != 1 || ve->key.img_index != img.index || ve->key.img_gen != img.gen) continue;
            ++view_count;
            for (uint32_t j = 0; j < FB_CACHE_CAP; ++j) {
                FbCacheEntry *fe = &g->fb_cache[j];
                if (fe->occupied != 1) continue;
                for (uint32_t k = 0; k < fe->key.view_count; ++k)
                    if (fe->key.views[k] == ve->view) { ++fb_count; break; }
            }
        }
        size_t need = sizeof(RetiredDestroy) + view_count * sizeof(VkImageView) + fb_count * sizeof(VkFramebuffer) + 32u;
        HostArena arena = {0};
        RetiredDestroy *rd = host_arena_create(&arena, need) ? host_arena_push(&arena, sizeof *rd) : NULL;
        VkImageView *views = (rd && view_count) ? host_arena_push(&arena, view_count * sizeof *views) : NULL;
        VkFramebuffer *fbs = (rd && fb_count) ? host_arena_push(&arena, fb_count * sizeof *fbs) : NULL;
        if (rd && (!view_count || views) && (!fb_count || fbs)) {
            rd->arena = arena; rd->image = s->image; rd->alloc = s->alloc; rd->state_arena = s->state_arena;
            rd->views = views; rd->fbs = fbs;
            for (uint32_t i = 1; i < g->sampled_capacity; ++i) {
                DescriptorImage *d = &g->sampled_descriptors[i];
                if (d->view && d->sub.image.index == img.index && d->sub.image.gen == img.gen) {
                    rd->views[rd->view_count++] = d->view; *d = (DescriptorImage){0};
                }
            }
            for (uint32_t i = 1; i < g->storage_capacity; ++i) {
                DescriptorImage *d = &g->storage_descriptors[i];
                if (d->view && d->sub.image.index == img.index && d->sub.image.gen == img.gen) {
                    rd->views[rd->view_count++] = d->view; *d = (DescriptorImage){0};
                }
            }
            for (uint32_t i = 0; i < VIEW_CACHE_CAP; ++i) {
                ViewCacheEntry *ve = &g->view_cache[i];
                if (ve->occupied != 1 || ve->key.img_index != img.index || ve->key.img_gen != img.gen) continue;
                VkImageView dead = ve->view;
                for (uint32_t j = 0; j < FB_CACHE_CAP; ++j) {
                    FbCacheEntry *fe = &g->fb_cache[j];
                    if (fe->occupied != 1) continue;
                    bool match = false;
                    for (uint32_t k = 0; k < fe->key.view_count; ++k)
                        if (fe->key.views[k] == dead) { match = true; break; }
                    if (match) {
                        rd->fbs[rd->fb_count++] = fe->framebuffer;
                        memset(&fe->key, 0, sizeof fe->key); fe->framebuffer = VK_NULL_HANDLE; fe->occupied = 2;
                        if (g->fb_cache_count) g->fb_cache_count--;
                    }
                }
                rd->views[rd->view_count++] = dead;
                memset(&ve->key, 0, sizeof ve->key); ve->view = VK_NULL_HANDLE; ve->occupied = 2;
                if (g->view_cache_count) g->view_cache_count--;
            }
            FrameSlot *frame = &g->frames[g->frame_slot];
            rd->next = frame->retired_destroys;
            frame->retired_destroys = rd;
            uint32_t gen = s->generation + 1u; if (!gen) gen = 1;
            *s = (ImageSlot){.generation = gen};
            return true;
        }
        host_arena_destroy(&arena);
    }
    if ((!g->async_frames || s->imported) && !wait_and_retire(g)) return false;
#ifdef __ANDROID__
    if (s->imported && !release_imported_image(g, s)) return false;
#endif
    for (uint32_t i = 1; i < g->sampled_capacity; ++i) {
        DescriptorImage *d = &g->sampled_descriptors[i];
        if (d->view && d->sub.image.index == img.index && d->sub.image.gen == img.gen) {
            vkDestroyImageView(g->device, d->view, NULL); *d = (DescriptorImage){0};
        }
    }
    for (uint32_t i = 1; i < g->storage_capacity; ++i) {
        DescriptorImage *d = &g->storage_descriptors[i];
        if (d->view && d->sub.image.index == img.index && d->sub.image.gen == img.gen) {
            vkDestroyImageView(g->device, d->view, NULL); *d = (DescriptorImage){0};
        }
    }
    invalidate_image_caches(g, img.index, img.gen);
    vkDestroyImage(g->device, s->image, NULL); oa_suballoc_free(g, &s->alloc);
    host_arena_destroy(&s->state_arena);
    uint32_t gen = s->generation + 1u; if (!gen) gen = 1;
    *s = (ImageSlot){.generation = gen};
    return true;
}
void image_destroy(Gpu *g, Image img) { (void)destroy_image(g, img); }
bool image_release_hardware_buffer(Gpu *g, Image img) {
    if (!g || !img.index || img.index >= IMAGE_CAPACITY || !g->images[img.index].image ||
        g->images[img.index].generation != img.gen || !g->images[img.index].imported) {
        fail(g, "image is not an imported hardware buffer"); return false;
    }
    if (g->upload_open) { fail(g, "cannot release hardware buffer during an upload"); return false; }
    return destroy_image(g, img);
}
Image image_color(Gpu *g, uint32_t w, uint32_t h, Format fmt) {
    return image_create(g, &(ImageDesc){ .width = w, .height = h, .format = fmt,
                                        .usage = IMG_ATTACH | IMG_SAMPLED, .samples = SC_1 });
}
Image image_storage(Gpu *g, uint32_t w, uint32_t h, Format fmt) {
    return image_create(g, &(ImageDesc){ .width = w, .height = h, .format = fmt,
                                        .usage = IMG_STORAGE | IMG_SAMPLED, .samples = SC_1 });
}
Image image_depth(Gpu *g, uint32_t w, uint32_t h) {
    return image_create(g, &(ImageDesc){ .width = w, .height = h, .format = FMT_D16_UNORM,
                                        .usage = IMG_ATTACH | IMG_SAMPLED, .samples = SC_1 });
}
Image image_transient(Gpu *g, uint32_t w, uint32_t h, Format fmt, SampleCount samples) {
    return image_create(g, &(ImageDesc){ .width = w, .height = h, .format = fmt,
                                        .usage = IMG_ATTACH, .samples = samples, .transient = true });
}

static VkSamplerAddressMode address_mode(Address a) {
    switch (a) {
    case ADDR_REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case ADDR_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case ADDR_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case ADDR_CLAMP_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: return VK_SAMPLER_ADDRESS_MODE_MAX_ENUM;
    }
}
static VkCompareOp compare_op(Compare c) {
    switch (c) {
    case CMP_NEVER: return VK_COMPARE_OP_NEVER;
    case CMP_LESS: return VK_COMPARE_OP_LESS;
    case CMP_EQUAL: return VK_COMPARE_OP_EQUAL;
    case CMP_LEQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case CMP_GREATER: return VK_COMPARE_OP_GREATER;
    case CMP_GEQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case CMP_ALWAYS: return VK_COMPARE_OP_ALWAYS;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}
Sampler sampler_create(Gpu *g, const SamplerDesc *d) {
    if (!g || !d || g->active_pass || g->upload_open || (d->min_filter != FILT_NEAREST && d->min_filter != FILT_LINEAR) ||
        (d->mag_filter != FILT_NEAREST && d->mag_filter != FILT_LINEAR) ||
        (d->mip_filter != FILT_NEAREST && d->mip_filter != FILT_LINEAR) ||
        address_mode(d->addr_u) == VK_SAMPLER_ADDRESS_MODE_MAX_ENUM ||
        address_mode(d->addr_v) == VK_SAMPLER_ADDRESS_MODE_MAX_ENUM ||
        address_mode(d->addr_w) == VK_SAMPLER_ADDRESS_MODE_MAX_ENUM ||
        d->compare < CMP_NONE || d->compare > CMP_ALWAYS ||
        d->max_aniso != d->max_aniso || d->max_aniso < 0.0f ||
        (d->max_aniso > 1.0f && (!g->sampler_anisotropy || d->max_aniso > g->properties.limits.maxSamplerAnisotropy)) ||
        d->min_lod != d->min_lod || d->max_lod != d->max_lod || d->lod_bias != d->lod_bias ||
        d->max_lod < d->min_lod || d->lod_bias > g->properties.limits.maxSamplerLodBias ||
        d->lod_bias < -g->properties.limits.maxSamplerLodBias) {
        fail(g, "invalid sampler or anisotropy unsupported"); return SAMPLER_NIL;
    }
    uint32_t index;
    for (index = 1; index < SAMPLER_CAPACITY && g->samplers[index].sampler; ++index) {}
    if (index == SAMPLER_CAPACITY) { fail(g, "sampler capacity exceeded"); return SAMPLER_NIL; }
    VkSamplerCreateInfo c = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = d->mag_filter == FILT_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = d->min_filter == FILT_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = d->mip_filter == FILT_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = address_mode(d->addr_u), .addressModeV = address_mode(d->addr_v),
        .addressModeW = address_mode(d->addr_w), .mipLodBias = d->lod_bias,
        .anisotropyEnable = d->max_aniso > 1.0f,
        .maxAnisotropy = d->max_aniso > 1.0f ? d->max_aniso : 1.0f, .compareEnable = d->compare != CMP_NONE,
        .compareOp = compare_op(d->compare), .minLod = d->min_lod, .maxLod = d->max_lod,
        .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK };
    SamplerSlot *s = &g->samplers[index];
    if (vkCreateSampler(g->device, &c, NULL, &s->sampler) != VK_SUCCESS) {
        fail(g, "vkCreateSampler failed"); return SAMPLER_NIL;
    }
    if (!s->generation) s->generation = 1;
    Sampler result = {index, s->generation};
    if (g->bindless && !sampler_id(g, result)) { sampler_destroy(g, result); return SAMPLER_NIL; }
    return result;
}
void sampler_destroy(Gpu *g, Sampler sampler) {
    if (!g || !sampler.index || sampler.index >= SAMPLER_CAPACITY ||
        !g->samplers[sampler.index].sampler || g->samplers[sampler.index].generation != sampler.gen) {
        fail(g, "invalid sampler handle"); return;
    }
    if (g->active_pass) { fail(g, "cannot destroy a sampler during a pass"); return; }
    SamplerSlot *s = &g->samplers[sampler.index]; if (!wait_and_retire(g)) return;
    if (s->descriptor_id) g->sampler_descriptors[s->descriptor_id] = 0;
    vkDestroySampler(g->device, s->sampler, NULL);
    uint32_t gen = s->generation + 1u; if (!gen) gen = 1;
    *s = (SamplerSlot){.generation = gen};
}

// Persistent arenas are monotonic. Each asynchronous frame slot owns a
// transient backing buffer that is rewound only after its fence has signaled.
Range arena_alloc(Gpu *g, Arena arena, uint64_t size, uint64_t alignment) {
    if (!g || (arena != ARENA_DEVICE && arena != ARENA_STAGING && arena != ARENA_TRANSIENT) ||
        (arena == ARENA_TRANSIENT && !g->frame_active) || !size ||
        !alignment || (alignment & (alignment - 1))) {
        fail(g, "invalid GPU arena allocation or inactive transient frame"); return RANGE_NIL;
    }
    ArenaStats *stats = &g->arena_counters[arena];
    uint64_t capacity = g->arena_capacities[arena];
    if (stats->used > UINT64_MAX - (alignment - 1)) { fail(g, "arena alignment overflow"); return RANGE_NIL; }
    uint64_t offset = (stats->used + alignment - 1) & ~(alignment - 1);
    if (offset > capacity || size > capacity - offset || stats->allocations == UINT32_MAX) {
        fail(g, "arena exhausted"); return RANGE_NIL;
    }
    if (!HANDLE_VALID(g->arena_buffers[arena])) {
        BufferDesc d = { .size = capacity,
            .usage = (BufferUsage)(BUF_DEVICE | BUF_UNIFORM | BUF_INDIRECT | BUF_VERTEX | BUF_INDEX),
            .host_visible = arena == ARENA_STAGING };
        Buffer backing = buffer_create(g, &d);
        if (!HANDLE_VALID(backing)) return RANGE_NIL;
        g->arena_buffers[arena] = backing;
        if (arena == ARENA_TRANSIENT && g->async_frames) g->frames[g->frame_slot].transient = backing;
        stats->reserved = capacity;
    }
    stats->used = offset + size;
    if (stats->used > stats->peak) stats->peak = stats->used;
    ++stats->allocations;
    return (Range){ .buffer = g->arena_buffers[arena], .offset = offset, .size = size };
}
Range arena_alias(Gpu *g, Arena arena, Range previous, uint64_t size, uint64_t alignment) {
    if (!g || (arena != ARENA_DEVICE && arena != ARENA_STAGING && arena != ARENA_TRANSIENT) ||
        (arena == ARENA_TRANSIENT && !g->frame_active) || !HANDLE_VALID(g->arena_buffers[arena]) || previous.buffer.index != g->arena_buffers[arena].index ||
        previous.buffer.gen != g->arena_buffers[arena].gen || !size || size > previous.size ||
        !alignment || (alignment & (alignment - 1)) || (previous.offset & (alignment - 1)) ||
        previous.offset > g->arena_counters[arena].used ||
        previous.size > g->arena_counters[arena].used - previous.offset) {
        fail(g, "invalid arena alias"); return RANGE_NIL;
    }
    // The caller must establish that the previous use is finished before aliasing.
    return (Range){ .buffer = previous.buffer, .offset = previous.offset, .size = size };
}
ArenaStats arena_stats(const Gpu *g, Arena arena) {
    if (!g || arena < ARENA_DEVICE || arena > ARENA_STAGING) return (ArenaStats){0};
    return g->arena_counters[arena];
}
uint64_t arena_mark(const Gpu *g, Arena arena) {
    if (!g || arena < ARENA_DEVICE || arena > ARENA_STAGING) return 0;
    return g->arena_counters[arena].used;
}
bool arena_reset_to(Gpu *g, Arena arena, uint64_t mark) {
    if (!g || arena < ARENA_DEVICE || arena > ARENA_STAGING) return false;
    if (arena == ARENA_TRANSIENT && !g->frame_active) {
        fail(g, "transient arena reset outside an active frame"); return false;
    }
    if (mark > g->arena_counters[arena].used) {
        fail(g, "invalid arena mark"); return false;
    }
    g->arena_counters[arena].used = mark;
    return true;
}

#ifdef VK_MOBILE_TEST
#include <assert.h>
int main(void) {
    assert(!gpu_create(&(GpuDesc){ .size_of_cpu_pool = 1 }));
    Gpu *g = gpu_create(&(GpuDesc){ .width = 64, .height = 64,
                                    .size_of_gpu_pool = 4096, .size_of_staging_pool = 4096 });
    assert(g);
    Range a = arena_alloc(g, ARENA_DEVICE, 64, 16);
    Range b = arena_alloc(g, ARENA_DEVICE, 32, 64);
    assert(HANDLE_VALID(a.buffer) && a.offset == 0 && b.offset == 64);
    assert(arena_stats(g, ARENA_DEVICE).used == 96);
    Range alias = arena_alias(g, ARENA_DEVICE, a, 32, 16);
    assert(alias.buffer.index == a.buffer.index && alias.offset == a.offset && alias.size == 32);
    uint64_t mark = arena_mark(g, ARENA_DEVICE); assert(mark == 96);
    Range tmp_r = arena_alloc(g, ARENA_DEVICE, 64, 16);
    assert(HANDLE_VALID(tmp_r.buffer) && arena_stats(g, ARENA_DEVICE).used == 160);
    assert(arena_reset_to(g, ARENA_DEVICE, mark) && arena_stats(g, ARENA_DEVICE).used == 96);
    assert(!arena_reset_to(g, ARENA_DEVICE, 160));
    GpuMemoryStats mstats = {0};
    assert(gpu_memory_stats(g, &mstats));
    if (mstats.memory_budget_supported) assert(mstats.heaps[0].budget > 0);
    gpu_trim(g);
    assert(!HANDLE_VALID(arena_alloc(g, ARENA_TRANSIENT, 16, 16).buffer));
    Range staging = arena_alloc(g, ARENA_STAGING, 16, 16);
    assert(HANDLE_VALID(staging.buffer));
    for (unsigned i = 0; i < 1000; ++i) {
        uint32_t values[4] = {i, i + 1, i + 2, i + 3};
        Upload *u = upload_begin(g); assert(u);
        upload_buffer(u, staging, (DataSpan){ values, (uint32_t)sizeof values }); upload_end(g, u);
        Readback *r = readback_buffer_sync(g, staging); assert(r);
        DataSpan bytes = readback_data(g, r);
        assert(bytes.size == sizeof values && !memcmp(bytes.data, values, sizeof values));
        readback_destroy(g, r);
    }
    unsigned char pixels[64], small[16];
    for (unsigned j = 0; j < sizeof pixels; ++j) pixels[j] = (unsigned char)(j * 3);
    for (unsigned j = 0; j < sizeof small; ++j) small[j] = (unsigned char)(j + 17);
    Image texture = image_create(g, &(ImageDesc){ .width = 4, .height = 4, .layers = 2, .mips = 2,
        .format = FMT_RGBA8_UNORM, .usage = IMG_SAMPLED | IMG_XFER_SRC | IMG_XFER_DST, .samples = SC_1 });
    assert(HANDLE_VALID(texture));
    ImageSub mip0 = SUB_MIP(texture, 0, 1), mip1 = SUB_MIP(texture, 1, 1);
    ImageSub layer1 = { .image = texture, .mip_count = 1, .layer = 1, .layer_count = 1 };
    assert(!readback_image_sync(g, mip0)); // uninitialized subresource
    Upload *u = upload_begin(g); assert(u);
    upload_image(u, mip0, (DataSpan){ pixels, sizeof pixels });
    upload_image(u, mip1, (DataSpan){ small, sizeof small });
    copy_image(u, mip0, layer1);
    upload_end(g, u);
    Readback *ir0 = readback_image_sync(g, mip0), *ir1 = readback_image_sync(g, mip1), *ir2 = readback_image_sync(g, layer1);
    assert(ir0 && ir1 && ir2);
    assert(readback_data(g, ir0).size == sizeof pixels && !memcmp(readback_data(g, ir0).data, pixels, sizeof pixels));
    assert(readback_data(g, ir1).size == sizeof small && !memcmp(readback_data(g, ir1).data, small, sizeof small));
    assert(readback_data(g, ir2).size == sizeof pixels && !memcmp(readback_data(g, ir2).data, pixels, sizeof pixels));
    readback_destroy(g, ir0); readback_destroy(g, ir1); readback_destroy(g, ir2);
    image_destroy(g, texture);
    unsigned char solid[64]; memset(solid, 73, sizeof solid);
    Image mipped = image_create(g, &(ImageDesc){ .width = 4, .height = 4, .mips = 3,
        .format = FMT_RGBA8_UNORM, .usage = IMG_SAMPLED | IMG_XFER_SRC | IMG_XFER_DST, .samples = SC_1 });
    assert(HANDLE_VALID(mipped));
    u = upload_begin(g); assert(u); upload_image(u, SUB(mipped), (DataSpan){ solid, sizeof solid });
    generate_mips(u, mipped); upload_end(g, u);
    Readback *last_mip = readback_image_sync(g, SUB_MIP(mipped, 2, 1));
    assert(last_mip && readback_data(g, last_mip).size == 4);
    assert(!memcmp(readback_data(g, last_mip).data, solid, 4));
    readback_destroy(g, last_mip); image_destroy(g, mipped);
    Image volume = image_create(g, &(ImageDesc){ .width = 4, .height = 4, .depth = 4, .mips = 3,
        .format = FMT_RGBA8_UNORM, .usage = IMG_SAMPLED | IMG_XFER_SRC | IMG_XFER_DST });
    assert(HANDLE_VALID(volume));
    unsigned char voxels[256]; memset(voxels, 42, sizeof voxels);
    u = upload_begin(g); assert(u); upload_image(u, SUB(volume), (DataSpan){ voxels, sizeof voxels });
    generate_mips(u, volume); upload_end(g, u);
    Readback *volume_read = readback_image_sync(g, SUB_MIP(volume, 2, 1));
    assert(volume_read && readback_data(g, volume_read).size == 4 &&
        !memcmp(readback_data(g, volume_read).data, voxels, 4));
    readback_destroy(g, volume_read); image_destroy(g, volume);
    Image depth_image = image_create(g, &(ImageDesc){ .width = 4, .height = 4, .format = FMT_D32F,
        .usage = IMG_SAMPLED | IMG_XFER_SRC | IMG_XFER_DST });
    assert(HANDLE_VALID(depth_image));
    float depth_values[16]; for (unsigned i = 0; i < 16; ++i) depth_values[i] = .25f;
    u = upload_begin(g); assert(u); upload_image(u, SUB(depth_image), (DataSpan){ depth_values, sizeof depth_values }); upload_end(g, u);
    Readback *depth_read = readback_image_sync(g, SUB(depth_image));
    assert(depth_read && readback_data(g, depth_read).size == sizeof depth_values &&
        !memcmp(readback_data(g, depth_read).data, depth_values, sizeof depth_values));
    readback_destroy(g, depth_read); image_destroy(g, depth_image);
    Image from_bytes = image_from_bytes(g, 4, 4, FMT_RGBA8_UNORM, solid, sizeof solid);
    assert(HANDLE_VALID(from_bytes));
    Readback *from_read = readback_image_sync(g, SUB(from_bytes));
    assert(from_read && !memcmp(readback_data(g, from_read).data, solid, sizeof solid));
    readback_destroy(g, from_read); image_destroy(g, from_bytes);
    Readback *first = readback_buffer_sync(g, staging);
    Readback *second = readback_buffer_sync(g, staging);
    assert(first && second);
    readback_destroy(g, first);
    Image image = image_color(g, 16, 16, FMT_RGBA8_UNORM); assert(HANDLE_VALID(image));
    Sampler sampler = sampler_linear_clamp(g); assert(HANDLE_VALID(sampler));
    sampler_destroy(g, sampler); image_destroy(g, image);
#if defined(VK_MOBILE_TEST_GRAPHICS_VERT) && defined(VK_MOBILE_TEST_GRAPHICS_FRAG)
    // The optional shaders draw a full-screen triangle with solid red output.
    ShaderId vertex = shader_load_path(g, VK_MOBILE_TEST_GRAPHICS_VERT, STAGE_VERTEX);
    ShaderId fragment = shader_load_path(g, VK_MOBILE_TEST_GRAPHICS_FRAG, STAGE_FRAGMENT);
    assert(vertex && fragment);
    DrawState state = draw_state_opaque(SC_1, CULL_NONE);
    Pipe pipeline = pipe_create(g, &(PipeDesc){ .vertex = vertex, .fragment = fragment,
        .state = state, .format = { .colors = { FMT_RGBA8_UNORM }, .color_count = 1, .depth = FMT_D32F } });
    assert(HANDLE_VALID(pipeline));
    Image target = image_create(g, &(ImageDesc){ .width = 8, .height = 8, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC });
    Image depth_target = image_create(g, &(ImageDesc){ .width = 8, .height = 8, .format = FMT_D32F,
        .usage = IMG_ATTACH | IMG_SAMPLED });
    assert(HANDLE_VALID(target) && HANDLE_VALID(depth_target));
    PassDesc pass_desc = { .kind = PASS_GRAPHICS, .pipe = pipeline, .state = state,
        .width = 8, .height = 8, .color_count = 1, .colors = { attach_clear(target, 0, 0, 0, 1) },
        .has_depth = true, .depth = attach_clear_depth(depth_target, 1) };
    Pass *pass = begin_pass(g, &pass_desc); assert(pass);
    uint32_t push_value = 42;
    draw(pass, (DataSpan){.data = &push_value, .size = sizeof push_value}, 3, 1);
    end_pass(pass);
    Readback *render = readback_image_sync(g, SUB(target)); assert(render);
    const unsigned char *rendered = readback_data(g, render).data;
    for (uint32_t i = 0; i < 64; ++i)
        assert(rendered[4*i] == 255 && rendered[4*i+1] == 0 && rendered[4*i+2] == 0 && rendered[4*i+3] == 255);
    readback_destroy(g, render);
    pass_desc.colors[0] = attach_keep(target); pass_desc.depth = attach_keep(depth_target);
    pass = begin_pass(g, &pass_desc); assert(pass); end_pass(pass);
    render = readback_image_sync(g, SUB(target)); assert(render);
    rendered = readback_data(g, render).data; assert(rendered[0] == 255 && rendered[1] == 0);
    readback_destroy(g, render);
    pass_desc.colors[0] = attach_transient(target, 0, 0, 0, 1);
    pass = begin_pass(g, &pass_desc); assert(pass); end_pass(pass);
    assert(!readback_image_sync(g, SUB(target)));
    pass_desc.colors[0] = attach_keep(target);
    assert(!begin_pass(g, &pass_desc));
    image_destroy(g, depth_target); image_destroy(g, target); pipe_destroy(g, pipeline);
    printf("graphics draw, attachment load/store and readback smoke tests passed\n");
#endif
#ifdef VK_MOBILE_TEST_FIXED_BUFFER_COMP
    // Shader: local_size_x=1; set 3 binding 0 std430 uint[]; increment
    // element gl_GlobalInvocationID.x. Exercise rebinding and dependencies.
    uint32_t alignment = gpu_info(g).min_storage_buffer_offset_alignment;
    if (alignment < 64) alignment = 64;
    Buffer storage = buffer_host(g, (uint64_t)alignment + 64); assert(HANDLE_VALID(storage));
    Range left = RANGE_AT(storage, 0, 64), right = RANGE_AT(storage, alignment, 64);
    uint32_t zeroes[16] = {0};
    u = upload_begin(g); assert(u); upload_buffer(u, left, (DataSpan){ zeroes, (uint32_t)sizeof zeroes }); upload_buffer(u, right, (DataSpan){ zeroes, (uint32_t)sizeof zeroes }); upload_end(g, u);
    ShaderId storage_shader = shader_load_path(g, VK_MOBILE_TEST_FIXED_BUFFER_COMP, STAGE_COMPUTE); assert(storage_shader);
    Pipe storage_pipe = pipe_compute(g, storage_shader); assert(HANDLE_VALID(storage_pipe));
    PassDesc storage_desc = {.kind = PASS_COMPUTE, .pipe = storage_pipe, .buffer_count = 2,
        .buffers = {use_storage_buffer(left, ACC_RW, STAGE_COMPUTE), use_storage_buffer(right, ACC_RW, STAGE_COMPUTE)}};
    Pass *storage_pass = begin_pass(g, &storage_desc); assert(storage_pass);
    bind_storage_buffer(storage_pass, left); dispatch(storage_pass, SPAN_NIL, 16, 1, 1);
    dispatch(storage_pass, SPAN_NIL, 16, 1, 1);
    bind_storage_buffer(storage_pass, right); dispatch(storage_pass, SPAN_NIL, 16, 1, 1); end_pass(storage_pass);
    Readback *storage_left = readback_buffer_sync(g, left), *storage_right = readback_buffer_sync(g, right);
    assert(storage_left && storage_right);
    const uint32_t *left_values = readback_data(g, storage_left).data;
    const uint32_t *right_values = readback_data(g, storage_right).data;
    for (uint32_t i = 0; i < 16; ++i) assert(left_values[i] == 2 && right_values[i] == 1);
    readback_destroy(g, storage_left); readback_destroy(g, storage_right);
    pipe_destroy(g, storage_pipe); buffer_destroy(g, storage);
    printf("fixed storage buffer and descriptor snapshot smoke test passed\n");
#endif
#ifdef VK_MOBILE_TEST_FIXED_IMAGE_COMP
    // Shader: local_size 1x1; texelFetch from set 0 texture and set 1
    // sampler; imageStore to rgba8 storage image at set 2, binding 0.
    Image input = image_create(g, &(ImageDesc){.width = 4, .height = 4, .format = FMT_RGBA8_UNORM,
        .usage = IMG_SAMPLED | IMG_XFER_DST});
    Image outputs[2] = {
        image_create(g, &(ImageDesc){.width = 4, .height = 4, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_XFER_SRC}),
        image_create(g, &(ImageDesc){.width = 4, .height = 4, .format = FMT_RGBA8_UNORM, .usage = IMG_STORAGE | IMG_XFER_SRC})};
    assert(HANDLE_VALID(input) && HANDLE_VALID(outputs[0]) && HANDLE_VALID(outputs[1]));
    u = upload_begin(g); assert(u); upload_image(u, SUB(input), (DataSpan){ pixels, sizeof pixels }); upload_end(g, u);
    Sampler point = sampler_nearest_clamp(g); assert(HANDLE_VALID(point));
    ShaderId image_shader = shader_load_path(g, VK_MOBILE_TEST_FIXED_IMAGE_COMP, STAGE_COMPUTE); assert(image_shader);
    Pipe image_pipe = pipe_compute(g, image_shader); assert(HANDLE_VALID(image_pipe));
    PassDesc image_desc = {.kind = PASS_COMPUTE, .pipe = image_pipe, .image_count = 3,
        .images = {use_image(SUB(input), ACC_READ, IMAGE_SAMPLED, STAGE_COMPUTE),
            use_image(SUB(outputs[0]), ACC_WRITE, IMAGE_STORAGE, STAGE_COMPUTE),
            use_image(SUB(outputs[1]), ACC_WRITE, IMAGE_STORAGE, STAGE_COMPUTE)}};
    Pass *image_pass = begin_pass(g, &image_desc); assert(image_pass);
    bind_sampled_image(image_pass, SUB(input)); bind_sampler(image_pass, point);
    bind_storage_image(image_pass, SUB(outputs[0])); dispatch(image_pass, SPAN_NIL, 4, 4, 1);
    bind_storage_image(image_pass, SUB(outputs[1])); dispatch(image_pass, SPAN_NIL, 4, 4, 1); end_pass(image_pass);
    for (uint32_t i = 0; i < 2; ++i) {
        Readback *copy = readback_image_sync(g, SUB(outputs[i]));
        assert(copy && readback_data(g, copy).size == sizeof pixels && !memcmp(readback_data(g, copy).data, pixels, sizeof pixels));
        readback_destroy(g, copy); image_destroy(g, outputs[i]);
    }
    pipe_destroy(g, image_pipe); sampler_destroy(g, point); image_destroy(g, input);
    printf("fixed image and sampler descriptor smoke test passed\n");
#endif
#if defined(VK_MOBILE_TEST_MULTIVIEW_VERT) && defined(VK_MOBILE_TEST_MULTIVIEW_FRAG)
    // Vertex uses gl_ViewIndex and forwards it as a flat integer; fragment
    // produces red for view 0 and blue for view 2. Layer 1 remains green.
    if (gpu_info(g).multiview && gpu_info(g).max_multiview_views >= 3) {
        ShaderId mv_vertex = shader_load_path(g, VK_MOBILE_TEST_MULTIVIEW_VERT, STAGE_VERTEX);
        ShaderId mv_fragment = shader_load_path(g, VK_MOBILE_TEST_MULTIVIEW_FRAG, STAGE_FRAGMENT);
        assert(mv_vertex && mv_fragment);
        DrawState mv_state = draw_state_opaque(SC_1, CULL_NONE);
        Pipe mv_pipe = pipe_create(g, &(PipeDesc){.vertex = mv_vertex, .fragment = mv_fragment,
            .state = mv_state, .view_mask = 5, .format = {.colors = {FMT_RGBA8_UNORM}, .color_count = 1}});
        assert(HANDLE_VALID(mv_pipe));
        Image mv_image = image_create(g, &(ImageDesc){.width = 8, .height = 8, .layers = 3, .format = FMT_RGBA8_UNORM,
            .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC | IMG_XFER_DST});
        assert(HANDLE_VALID(mv_image));
        uint8_t green[8 * 8 * 4];
        for (uint32_t i = 0; i < 64; ++i) { green[i*4] = 0; green[i*4+1] = 255; green[i*4+2] = 0; green[i*4+3] = 255; }
        u = upload_begin(g); assert(u); upload_image(u, SUB_LAYERS(mv_image, 1, 1), (DataSpan){ green, sizeof green }); upload_end(g, u);
        Attach attachment = attach_clear(mv_image, 0, 0, 0, 1); attachment.image = SUB_LAYERS(mv_image, 0, 3);
        PassDesc mv_desc = {.kind = PASS_GRAPHICS, .pipe = mv_pipe, .state = mv_state, .view_mask = 5,
            .width = 8, .height = 8, .color_count = 1, .colors = {attachment}};
        Pass *mv_pass = begin_pass(g, &mv_desc); assert(mv_pass); draw(mv_pass, SPAN_NIL, 3, 1); end_pass(mv_pass);
        for (uint32_t layer = 0; layer < 3; ++layer) {
            Readback *mv_read = readback_image_sync(g, SUB_LAYERS(mv_image, layer, 1)); assert(mv_read);
            const uint8_t *v = readback_data(g, mv_read).data;
            for (uint32_t i = 0; i < 64; ++i) {
                assert(v[i*4] == (layer == 0 ? 255 : 0));
                assert(v[i*4+1] == (layer == 1 ? 255 : 0));
                assert(v[i*4+2] == (layer == 2 ? 255 : 0));
                assert(v[i*4+3] == 255);
            }
            readback_destroy(g, mv_read);
        }
        pipe_destroy(g, mv_pipe); image_destroy(g, mv_image);
        printf("sparse multiview and layer preservation smoke test passed\n");
    } else printf("multiview smoke test skipped: feature or view count unavailable\n");
#endif
    printf("arena, buffer and image transfer smoke tests passed on %s\n", gpu_info(g).name);
    gpu_destroy(g); // also destroys the still-live second readback arena
    return 0;
}
#endif

// Transfers operate on a whole image aspect/mip/layer (or a whole 3-D mip).
// Metadata is per (mip, layer), and each command is submitted synchronously.
static ImageSlot *transfer_image(Gpu *g, ImageSub sub, uint32_t required_usage,
                                 uint32_t *width, uint32_t *height, size_t *bytes) {
    if (!g || !sub.image.index || sub.image.index >= IMAGE_CAPACITY) {
        fail(g, "image transfer: invalid handle {index %u, gen %u}",
             sub.image.index, sub.image.gen);
        return NULL;
    }
    ImageSlot *s = &g->images[sub.image.index];
    if (!s->image || s->generation != sub.image.gen || s->samples != SC_1 ||
        (sub.stencil_only && s->format != FMT_D24S8) || sub.mip >= s->mips || sub.layer >= s->layers ||
        sub.mip_count > 1 || sub.layer_count > 1 || !(s->usage & required_usage)) {
        fail(g, "image transfer '%s' mip %u layer %u: unsupported subresource or missing usage 0x%x",
             image_label(g, sub), sub.mip, sub.layer, required_usage);
        return NULL;
    }
    size_t pixel_size; uint32_t block_width = 1, block_height = 1;
    switch (s->format) {
    case FMT_RGBA32F: pixel_size = 16; break;
    case FMT_RGBA16F: pixel_size = 8; break;
    case FMT_RGBA8_UNORM: case FMT_RGBA8_SRGB: case FMT_BGRA8_UNORM: case FMT_BGRA8_SRGB:
    case FMT_RG16F: case FMT_R32F: case FMT_RGB10A2_UNORM: case FMT_R11G11B10F:
    case FMT_R32_UINT: case FMT_RGBA8_UINT: case FMT_RGBA8_SNORM: pixel_size = 4; break;
    case FMT_RG8_UNORM: case FMT_R16F: case FMT_B5G6R5_UNORM: case FMT_BGR5A1_UNORM:
        pixel_size = 2; break;
    case FMT_R8_UNORM: pixel_size = 1; break;
    case FMT_D16_UNORM: pixel_size = 2; break;
    case FMT_D32F: pixel_size = 4; break;
    case FMT_D24S8: pixel_size = sub.stencil_only ? 1 : 4; break;
    case FMT_ETC2_RGB8_UNORM: case FMT_ETC2_RGB8_SRGB: case FMT_EAC_R11_UNORM:
        pixel_size = 8; block_width = block_height = 4; break;
    case FMT_ETC2_RGBA8_UNORM: case FMT_ETC2_RGBA8_SRGB: case FMT_EAC_RG11_UNORM:
    case FMT_ASTC_4x4_UNORM: case FMT_ASTC_4x4_SRGB:
        pixel_size = 16; block_width = block_height = 4; break;
    case FMT_ASTC_5x5_UNORM: case FMT_ASTC_5x5_SRGB:
        pixel_size = 16; block_width = block_height = 5; break;
    case FMT_ASTC_6x6_UNORM: case FMT_ASTC_6x6_SRGB:
        pixel_size = 16; block_width = block_height = 6; break;
    case FMT_ASTC_8x8_UNORM: case FMT_ASTC_8x8_SRGB:
        pixel_size = 16; block_width = block_height = 8; break;
    default: fail(g, "image transfer format unsupported"); return NULL;
    }
    *width = s->width >> sub.mip; if (!*width) *width = 1;
    *height = s->height >> sub.mip; if (!*height) *height = 1;
    size_t blocks_x = ((size_t)*width + block_width - 1) / block_width;
    size_t blocks_y = ((size_t)*height + block_height - 1) / block_height;
    if (blocks_x > SIZE_MAX / blocks_y || blocks_x * blocks_y > SIZE_MAX / pixel_size) {
        fail(g, "image transfer size overflow"); return NULL;
    }
    size_t depth = s->depth >> sub.mip; if (!depth) depth = 1;
    size_t slice = blocks_x * blocks_y * pixel_size;
    if (depth > SIZE_MAX / slice) { fail(g, "image transfer size overflow"); return NULL; }
    *bytes = slice * depth;
    return s;
}
static ImageState *image_state(ImageSlot *s, ImageSub sub) {
    return &s->states[(size_t)sub.layer * s->mips + sub.mip];
}
static BufferSlot *transfer_staging(Gpu *g, size_t bytes, uint64_t *offset_out) {
    *offset_out = 0;
    if (!bytes || bytes > g->arena_capacities[ARENA_STAGING]) {
        fail(g, "image transfer exceeds staging arena capacity"); return NULL;
    }
    VkDeviceSize atom = g->properties.limits.nonCoherentAtomSize ? g->properties.limits.nonCoherentAtomSize : 1u;
    VkDeviceSize align = atom > 16u ? atom : 16u;
    uint64_t used = (g->arena_counters[ARENA_STAGING].used + align - 1u) & ~(align - 1u);
    if (used <= g->arena_capacities[ARENA_STAGING] &&
        bytes <= g->arena_capacities[ARENA_STAGING] - used) {
        if (!HANDLE_VALID(g->arena_buffers[ARENA_STAGING])) {
            BufferDesc d = { .size = g->arena_capacities[ARENA_STAGING],
                .usage = (BufferUsage)(BUF_DEVICE | BUF_UNIFORM | BUF_INDIRECT | BUF_VERTEX | BUF_INDEX),
                .host_visible = true };
            Buffer backing = buffer_create(g, &d);
            if (HANDLE_VALID(backing)) {
                g->arena_buffers[ARENA_STAGING] = backing;
                g->arena_counters[ARENA_STAGING].reserved = g->arena_capacities[ARENA_STAGING];
            }
        }
        if (HANDLE_VALID(g->arena_buffers[ARENA_STAGING])) {
            *offset_out = used;
            return &g->buffers[g->arena_buffers[ARENA_STAGING].index];
        }
    }
    if (!HANDLE_VALID(g->transfer_staging)) {
        Buffer b = buffer_create(g, &(BufferDesc){ .size = g->arena_capacities[ARENA_STAGING],
            .usage = (BufferUsage)(BUF_XFER_SRC | BUF_XFER_DST), .host_visible = false });
        if (!HANDLE_VALID(b)) return NULL;
        g->transfer_staging = b;
    }
    return &g->buffers[g->transfer_staging.index];
}
static VkCommandBuffer transfer_begin(Gpu *g) {
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = g->command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    if (vkAllocateCommandBuffers(g->device, &alloc, &command) != VK_SUCCESS) {
        fail(g, "transfer command allocation failed"); return VK_NULL_HANDLE;
    }
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (vkBeginCommandBuffer(command, &begin) != VK_SUCCESS) {
        vkFreeCommandBuffers(g->device, g->command_pool, 1, &command);
        fail(g, "transfer command begin failed"); return VK_NULL_HANDLE;
    }
    return command;
}
static bool transfer_submit(Gpu *g, VkCommandBuffer command) {
    VkResult result = vkEndCommandBuffer(command);
    if (result == VK_SUCCESS) {
        VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                .commandBufferCount = 1, .pCommandBuffers = &command };
        result = vkQueueSubmit(g->queue, 1, &submit, VK_NULL_HANDLE);
        if (result == VK_SUCCESS) { ++g->stats.waits.queue_idle_calls; result = vkQueueWaitIdle(g->queue); }
    }
    vkFreeCommandBuffers(g->device, g->command_pool, 1, &command);
    if (result != VK_SUCCESS) { fail(g, "transfer submission failed"); return false; }
    return true;
}
// Timestamp commands inside an async frame share its queue and retire with its
// fence. Outside that case preserve the existing synchronous transfer path.
static bool profile_submit(Gpu *g, VkCommandBuffer command) {
    if (!g->async_frames || !g->frame_active) return transfer_submit(g, command);
    FrameSlot *frame = &g->frames[g->frame_slot];
    if (frame->profile_command_count == PROFILE_QUERIES) {
        vkFreeCommandBuffers(g->device, g->command_pool, 1, &command);
        fail(g, "profile command capacity exceeded"); return false;
    }
    VkResult result = vkEndCommandBuffer(command);
    if (result == VK_SUCCESS) {
        VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command};
        result = vkQueueSubmit(g->queue, 1, &submit, VK_NULL_HANDLE);
    }
    if (result != VK_SUCCESS) {
        vkFreeCommandBuffers(g->device, g->command_pool, 1, &command);
        fail(g, "profile command submission failed"); return false;
    }
    frame->profile_commands[frame->profile_command_count++] = command;
    return true;
}
static void transfer_transition(Gpu *g, VkCommandBuffer command, ImageSlot *image, ImageSub sub,
                                VkImageLayout target, VkPipelineStageFlags2 stage, VkAccessFlags2 access) {
    ImageState *state = image_state(image, sub);
    const bool read_after_read = state->layout == target && state->access == VK_ACCESS_2_TRANSFER_READ_BIT &&
                                 access == VK_ACCESS_2_TRANSFER_READ_BIT;
    if (read_after_read) return;
    VkImageAspectFlags aspect = depth_format(image->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    if (image->format == FMT_D24S8) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
    VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = state->stages, .srcAccessMask = state->access,
        .dstStageMask = stage, .dstAccessMask = access,
        .oldLayout = state->layout, .newLayout = target,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image->image, .subresourceRange = { aspect, sub.mip, 1, sub.layer, 1 } };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier };
    pipeline_barrier(g, command, &info); ++g->stats.barriers_emitted;
}
static bool transfer_write_image(Gpu *g, ImageSub dst, const void *data, uint64_t size) {
    uint32_t width, height; size_t bytes;
    ImageSlot *image = transfer_image(g, dst, IMG_XFER_DST, &width, &height, &bytes);
    if (!image || !data || size != bytes) { if (image) fail(g, "image upload size mismatch"); return false; }
    if (image->format == FMT_D24S8 && !image_state(image, dst)->defined) {
        fail(g, "D24S8 aspect uploads require initialized depth and stencil contents"); return false;
    }
    uint64_t staging_offset = 0;
    BufferSlot *staging = transfer_staging(g, bytes, &staging_offset);
    if (!staging) return false;
    memcpy((char *)staging->mapped + (size_t)staging_offset, data, bytes);
    if (!flush(g, staging)) return false;
    VkCommandBuffer command = transfer_begin(g);
    if (!command) return false;
    transfer_transition(g, command, image, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageAspectFlags aspect = dst.stencil_only ? VK_IMAGE_ASPECT_STENCIL_BIT :
        depth_format(image->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkBufferImageCopy region = { .bufferOffset = staging_offset,
                                  .imageSubresource = { aspect, dst.mip, dst.layer, 1 },
                                  .imageExtent = {width, height, (image->depth >> dst.mip) ? (image->depth >> dst.mip) : 1} };
    vkCmdCopyBufferToImage(command, staging->buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    if (!transfer_submit(g, command)) return false;
    *image_state(image, dst) = (ImageState){ VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, true };
    return true;
}
void upload_image(Upload *u, ImageSub dst, DataSpan src) {
    if (u) (void)transfer_write_image(u->gpu, dst, src.data, src.size);
}
Image image_from_bytes(Gpu *g, uint32_t w, uint32_t h, Format format, const void *data, uint64_t size) {
    if (!g || g->active_pass || g->upload_open) { fail(g, "image creation inside an active scope"); return IMAGE_NIL; }
    Image img = image_create(g, &(ImageDesc){ .width = w, .height = h, .format = format,
        .usage = IMG_SAMPLED | IMG_XFER_SRC | IMG_XFER_DST, .samples = SC_1 });
    if (!HANDLE_VALID(img)) return IMAGE_NIL;
    Upload *u = upload_begin(g);
    if (!u) { image_destroy(g, img); return IMAGE_NIL; }
    bool ok = transfer_write_image(g, SUB(img), data, size);
    upload_end(g, u);
    if (!ok) { image_destroy(g, img); return IMAGE_NIL; }
    return img;
}
Readback *readback_image_sync(Gpu *g, ImageSub src) {
    if (!g || g->active_pass || g->upload_open) { fail(g, "cannot read image in an active scope"); return NULL; }
    uint32_t width, height; size_t bytes;
    ImageSlot *image = transfer_image(g, src, IMG_XFER_SRC, &width, &height, &bytes);
    if (!image || bytes > UINT32_MAX) { if (image) fail(g, "image readback exceeds DataSpan capacity"); return NULL; }
    if (!image_state(image, src)->defined) { fail(g, "image contents undefined"); return NULL; }
    uint64_t staging_offset = 0;
    BufferSlot *staging = transfer_staging(g, bytes, &staging_offset);
    if (!staging) return NULL;
    VkCommandBuffer command = transfer_begin(g);
    if (!command) return NULL;
    transfer_transition(g, command, image, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkImageAspectFlags aspect = src.stencil_only ? VK_IMAGE_ASPECT_STENCIL_BIT :
        depth_format(image->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkBufferImageCopy region = { .bufferOffset = staging_offset,
                                  .imageSubresource = {aspect, src.mip, src.layer, 1},
                                  .imageExtent = {width, height, (image->depth >> src.mip) ? (image->depth >> src.mip) : 1} };
    vkCmdCopyImageToBuffer(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging->buffer, 1, &region);
    VkBufferMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = staging->buffer, .offset = staging_offset, .size = bytes };
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &barrier };
    pipeline_barrier(g, command, &dep); ++g->stats.barriers_emitted;
    if (!transfer_submit(g, command)) return NULL;
    *image_state(image, src) = (ImageState){ VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, true };
    if (!invalidate(g, staging)) return NULL;
    if (bytes > SIZE_MAX - sizeof(Readback) - _Alignof(max_align_t)) { fail(g, "readback size overflow"); return NULL; }
    HostArena arena = {0};
    if (!host_arena_create(&arena, sizeof(Readback) + bytes + _Alignof(max_align_t))) {
        fail(g, "readback arena allocation failed"); return NULL;
    }
    Readback *r = host_arena_push(&arena, sizeof *r);
    void *data = host_arena_push(&arena, bytes);
    if (!r || !data) { host_arena_destroy(&arena); fail(g, "readback arena exhausted"); return NULL; }
    r->owner = g; r->arena = arena; r->bytes = data; r->size = bytes;
    memcpy(data, (char *)staging->mapped + (size_t)staging_offset, bytes);
    r->next = g->readbacks; g->readbacks = r;
    return r;
}
void copy_image(Upload *u, ImageSub src, ImageSub dst) {
    if (!u) return;
    Gpu *g = u->gpu;
    uint32_t sw, sh, dw, dh; size_t sb, db;
    ImageSlot *a = transfer_image(g, src, IMG_XFER_SRC, &sw, &sh, &sb);
    ImageSlot *b = transfer_image(g, dst, IMG_XFER_DST, &dw, &dh, &db);
    if (!a || !b) return;
    if (a->format != b->format || src.stencil_only != dst.stencil_only || sw != dw || sh != dh || sb != db ||
        (b->format == FMT_D24S8 && !image_state(b, dst)->defined) ||
        (a == b && src.mip == dst.mip && src.layer == dst.layer) ||
        !image_state(a, src)->defined) {
        fail(g, "invalid or uninitialized image copy"); return;
    }
    VkCommandBuffer command = transfer_begin(g); if (!command) return;
    transfer_transition(g, command, a, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    transfer_transition(g, command, b, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    uint32_t depth = a->depth >> src.mip; if (!depth) depth = 1;
    VkImageAspectFlags aspect = src.stencil_only ? VK_IMAGE_ASPECT_STENCIL_BIT :
        depth_format(a->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageCopy region = { .srcSubresource = {aspect, src.mip, src.layer, 1},
        .dstSubresource = {aspect, dst.mip, dst.layer, 1}, .extent = {sw, sh, depth} };
    vkCmdCopyImage(command, a->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   b->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    if (!transfer_submit(g, command)) return;
    *image_state(a, src) = (ImageState){VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, true};
    *image_state(b, dst) = (ImageState){VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, true};
}

void generate_mips(Upload *u, Image img) {
    if (!u) return;
    Gpu *g = u->gpu;
    uint32_t w, h; size_t bytes;
    ImageSub base = SUB(img);
    ImageSlot *image = transfer_image(g, base, IMG_XFER_SRC, &w, &h, &bytes);
    if (!image) return;
    if (depth_format(image->format)) { fail(g, "depth mip generation is unsupported"); return; }
    if (!(image->usage & IMG_XFER_DST)) { fail(g, "mip generation needs transfer source and destination usage"); return; }
    if (image->mips <= 1) return;
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(g->physical, image_format(image->format), &props);
    const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                          VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((props.optimalTilingFeatures & required) != required || w > INT32_MAX || h > INT32_MAX || image->depth > INT32_MAX) {
        fail(g, "linear mip generation unsupported for this format or extent"); return;
    }
    for (uint32_t layer = 0; layer < image->layers; ++layer)
        if (!image->states[(size_t)layer * image->mips].defined) {
            fail(g, "mip generation requires initialized base mip for every layer"); return;
        }
    size_t count = (size_t)image->layers * image->mips;
    size_t mark = g->scratch_arena.head;
    ImageState *working = host_arena_push(&g->scratch_arena, count * sizeof *working);
    if (!working) { fail(g, "mip generation scratch arena exhausted"); return; }
    ImageState *original = image->states;
    memcpy(working, original, count * sizeof *working);
    VkCommandBuffer command = transfer_begin(g);
    if (!command) { host_arena_reset_to(&g->scratch_arena, mark); return; }
    image->states = working;
    for (uint32_t layer = 0; layer < image->layers; ++layer) {
        for (uint32_t mip = 1; mip < image->mips; ++mip) {
            ImageSub src = { .image = img, .mip = (uint16_t)(mip - 1), .mip_count = 1,
                             .layer = (uint16_t)layer, .layer_count = 1 };
            ImageSub dst = { .image = img, .mip = (uint16_t)mip, .mip_count = 1,
                             .layer = (uint16_t)layer, .layer_count = 1 };
            transfer_transition(g, command, image, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            transfer_transition(g, command, image, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            uint32_t sw = image->width >> (mip - 1), sh = image->height >> (mip - 1);
            uint32_t dw = image->width >> mip, dh = image->height >> mip;
            if (!sw) sw = 1;
            if (!sh) sh = 1;
            if (!dw) dw = 1;
            if (!dh) dh = 1;
            uint32_t sd = image->depth >> (mip - 1), dd = image->depth >> mip;
            if (!sd) sd = 1;
            if (!dd) dd = 1;
            VkImageBlit region = { .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip - 1, layer, 1},
                .srcOffsets = {{0,0,0},{(int32_t)sw,(int32_t)sh,(int32_t)sd}},
                .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1},
                .dstOffsets = {{0,0,0},{(int32_t)dw,(int32_t)dh,(int32_t)dd}} };
            vkCmdBlitImage(command, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);
            *image_state(image, src) = (ImageState){VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, true};
            *image_state(image, dst) = (ImageState){VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, true};
        }
    }
    bool ok = transfer_submit(g, command);
    image->states = original;
    if (ok) memcpy(original, working, count * sizeof *working);
    host_arena_reset_to(&g->scratch_arena, mark);
}

size_t gpu_save_pipeline_cache(Gpu *g, void *out_buf, size_t capacity) {
    if (!g) return 0;
    size_t required = 0;
    if (vkGetPipelineCacheData(g->device, g->pipeline_cache, &required, NULL) != VK_SUCCESS) {
        fail(g, "pipeline cache size query failed"); return 0;
    }
    if (!out_buf) return required;
    if (capacity < required) { fail(g, "pipeline cache output buffer too small"); return required; }
    size_t written = required;
    if (vkGetPipelineCacheData(g->device, g->pipeline_cache, &written, out_buf) != VK_SUCCESS) {
        fail(g, "pipeline cache serialization failed"); return 0;
    }
    return written;
}
bool gpu_pipeline_cache_identity(const Gpu *g, GpuPipelineCacheIdentity *out) {
    if (!g || !out) return false;
    *out = (GpuPipelineCacheIdentity){ .vendor_id = g->properties.vendorID,
        .device_id = g->properties.deviceID, .driver_version = g->properties.driverVersion };
    memcpy(out->pipeline_cache_uuid, g->properties.pipelineCacheUUID, VK_UUID_SIZE);
    return true;
}
bool gpu_merge_pipeline_cache(Gpu *g, DataSpan blob) {
    if (!g || !blob.data || blob.size < 32) { fail(g, "invalid pipeline cache data"); return false; }
    const uint8_t *bytes = blob.data;
    // Vulkan's version-one cache header uses little-endian byte order.
    uint32_t fields[4];
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t *p = bytes + i * 4;
        fields[i] = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    }
    uint32_t header_size = fields[0], version = fields[1], vendor = fields[2], device = fields[3];
    if (header_size != 32 || version != VK_PIPELINE_CACHE_HEADER_VERSION_ONE ||
        vendor != g->properties.vendorID || device != g->properties.deviceID ||
        memcmp(bytes + 16, g->properties.pipelineCacheUUID, VK_UUID_SIZE)) {
        fail(g, "incompatible pipeline cache header"); return false;
    }
    VkPipelineCache temporary = VK_NULL_HANDLE;
    VkPipelineCacheCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
        .initialDataSize = blob.size, .pInitialData = blob.data };
    if (vkCreatePipelineCache(g->device, &ci, NULL, &temporary) != VK_SUCCESS) {
        fail(g, "pipeline cache import failed"); return false;
    }
    VkResult result = vkMergePipelineCaches(g->device, g->pipeline_cache, 1, &temporary);
    vkDestroyPipelineCache(g->device, temporary, NULL);
    if (result != VK_SUCCESS) { fail(g, "pipeline cache merge failed"); return false; }
    return true;
}
void pipe_warm(Gpu *g, Pipe pipe, DrawState state, PassFormat format) {
    if (!g) return;
    PipeSlot *s = pipe_slot(g, pipe);
    if (!s || !s->graphics || g->active_pass || g->upload_open) {
        fail(g, "pipeline warming requires an idle graphics pipeline"); return;
    }
    format.view_mask = s->desc.view_mask;
    if (find_pipeline_variant(g, s, pipe, state, format)) return;
    uint32_t i;
    for (i = 0; i < MAX_PIPELINES && g->variants[i].pipeline; ++i) {}
    if (i == MAX_PIPELINES) { fail(g, "pipeline variant capacity exhausted"); return; }
    PipeDesc desc = s->desc;
    format.view_mask = s->desc.view_mask;
    desc.state = state; desc.format = format;
    Pipe compiled = create_graphics_pipeline(g, &desc);
    if (!HANDLE_VALID(compiled)) return;
    PipeSlot *temporary = &g->pipes[compiled.index];
    g->variants[i] = (PipeVariant){ temporary->pipeline, pipe, state, format };
    uint32_t generation = temporary->generation;
    *temporary = (PipeSlot){.generation = generation};
}
void dispatch_indirect(Pass *p, DataSpan push, Range indirect) {
    if (!p || p->failed) return;
    Gpu *g = p->gpu; BufferSlot *buffer;
    if (p->graphics) { fail(g, "indirect dispatch requires a compute pass"); p->failed = true; return; }
    if (!range_slot(g, indirect, &buffer) || !(buffer->usage & VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) ||
        (indirect.offset & 3u) || indirect.size < sizeof(VkDispatchIndirectCommand) ||
        push.size > MAX_PUSH_CONSTANTS || (push.size & 3u) || (push.size && !push.data)) {
        fail(g, "invalid indirect dispatch buffer or push constants"); p->failed = true; return;
    }
    compute_work_barrier(p);
    VkBufferMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = buffer->writer_stages | (p->dispatches ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0) |
                        (buffer->expose_mapping ? VK_PIPELINE_STAGE_2_HOST_BIT : 0),
        .srcAccessMask = buffer->writer_access | (p->dispatches ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : 0) |
                         (buffer->expose_mapping ? VK_ACCESS_2_HOST_WRITE_BIT : 0),
        .dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, .dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buffer->buffer, .offset = indirect.offset, .size = sizeof(VkDispatchIndirectCommand) };
    VkDependencyInfo dependency = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &barrier };
    pipeline_barrier(p->gpu, p->command, &dependency); ++p->barriers;
    if (push.size) vkCmdPushConstants(p->command, g->pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                      0, push.size, push.data);
    vkCmdDispatchIndirect(p->command, buffer->buffer, indirect.offset);
    p->compute_indirect_read = true; ++p->dispatches;
}

static bool pass_format_matches(const PassFormat *a, const PassFormat *b) {
    uint32_t ac = a->subpass_count ? a->subpass_count : 1, bc = b->subpass_count ? b->subpass_count : 1;
    if (a->color_count != b->color_count || a->depth != b->depth || ac != bc ||
        a->subpass_index != b->subpass_index || a->input_attachment_mask != b->input_attachment_mask ||
        a->depth_read_only_mask != b->depth_read_only_mask || a->depth_resolve_mode != b->depth_resolve_mode ||
        a->view_mask != b->view_mask) return false;
    for (uint32_t i = 0; i < a->color_count; ++i) if (a->colors[i] != b->colors[i]) return false;
    if (ac > 1 && a->resolve_mask != b->resolve_mask) return false;
    if (ac > 1) for (uint32_t i = 0; i < ac; ++i)
        if (a->subpass_color_masks[i] != b->subpass_color_masks[i] ||
            a->subpass_input_masks[i] != b->subpass_input_masks[i]) return false;
    return true;
}
// The caller has already resolved and validated the graphics pipeline handle.
static VkPipeline find_pipeline_variant(Gpu *g, PipeSlot *s, Pipe pipe, DrawState state, PassFormat format) {
    if (memcmp(&s->state, &state, sizeof state) == 0 && pass_format_matches(&s->format, &format)) return s->pipeline;
    for (uint32_t i = 0; i < MAX_PIPELINES; ++i) {
        PipeVariant *v = &g->variants[i];
        if (v->pipeline && v->owner.index == pipe.index && v->owner.gen == pipe.gen &&
            memcmp(&v->state, &state, sizeof state) == 0 && pass_format_matches(&v->format, &format)) return v->pipeline;
    }
    return VK_NULL_HANDLE;
}
static VkFormat vertex_format(VertexFormat f) {
    static const VkFormat values[] = { VK_FORMAT_UNDEFINED, VK_FORMAT_R32G32_SFLOAT,
        VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R16G16_SFLOAT,
        VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16A16_SNORM,
        VK_FORMAT_R16G16_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM,
        VK_FORMAT_R8G8B8A8_UINT };
    return f > ATTR_NONE && (unsigned)f < sizeof values / sizeof values[0] ? values[f] : VK_FORMAT_UNDEFINED;
}
static VkCompareOp graphics_compare(Compare c) {
    switch (c) {
    case CMP_NEVER: return VK_COMPARE_OP_NEVER;
    case CMP_LESS: return VK_COMPARE_OP_LESS;
    case CMP_EQUAL: return VK_COMPARE_OP_EQUAL;
    case CMP_LEQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case CMP_GREATER: return VK_COMPARE_OP_GREATER;
    case CMP_GEQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}
static VkSubpassDependency graphics_external_dependency(void) {
    return (VkSubpassDependency){ .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                         VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
}
typedef struct RenderShape {
    VkAttachmentDescription attachments[2 * MAX_COLOR_ATTACHMENTS + 2];
    VkAttachmentReference colors[MAX_SUBPASSES][MAX_COLOR_ATTACHMENTS];
    VkAttachmentReference inputs[MAX_SUBPASSES][MAX_COLOR_ATTACHMENTS + 1];
    VkInputAttachmentAspectReference input_aspects[MAX_SUBPASSES];
    VkRenderPassInputAttachmentAspectCreateInfo input_aspect_info;
    uint32_t input_aspect_count;
    VkAttachmentReference resolves[MAX_SUBPASSES][MAX_COLOR_ATTACHMENTS];
    VkAttachmentReference depth[MAX_SUBPASSES];
    uint32_t preserves[MAX_SUBPASSES][2 * MAX_COLOR_ATTACHMENTS];
    VkSubpassDescription subpasses[MAX_SUBPASSES];
    VkSubpassDependency dependencies[MAX_SUBPASSES * MAX_SUBPASSES];
    uint32_t attachment_count, subpass_count, dependency_count;
} RenderShape;
static bool render_shape_init(RenderShape *shape, const PassFormat *format, SampleCount samples) {
    memset(shape, 0, sizeof *shape);
    uint32_t count = format->subpass_count ? format->subpass_count : 1;
    if (count > MAX_SUBPASSES || format->subpass_index >= count) return false;
    uint8_t valid = (uint8_t)((1u << format->color_count) - 1u);
    if ((count == 1 && (format->subpass_index || format->input_attachment_mask)) ||
        (count > 1 && format->input_attachment_mask != format->subpass_input_masks[format->subpass_index]) ||
        (format->depth_read_only_mask & ~((1u << count) - 1u)) ||
        (format->resolve_mask & ~valid) || (format->resolve_mask && samples == SC_1) ||
        (format->depth_resolve_mode != RESOLVE_NONE &&
         (format->depth == FMT_NONE || samples == SC_1 ||
          (format->depth_resolve_mode != RESOLVE_SAMPLE_0 && format->depth_resolve_mode != RESOLVE_AVERAGE)))) return false;
    shape->subpass_count = count;
    if (count > 1 && format->resolve_mask) {
        uint8_t writes = 0;
        for (uint32_t sub = 0; sub < count; ++sub) writes |= format->subpass_color_masks[sub];
        if (format->resolve_mask & ~writes) return false;
    }
    for (uint32_t i = 0; i < format->color_count; ++i) {
        shape->attachments[i] = (VkAttachmentDescription){ .format = image_format(format->colors[i]),
            .samples = (VkSampleCountFlagBits)samples, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    }
    shape->attachment_count = format->color_count;
    if (format->depth != FMT_NONE) {
        shape->attachments[shape->attachment_count++] = (VkAttachmentDescription){ .format = image_format(format->depth),
            .samples = (VkSampleCountFlagBits)samples, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    }
    uint32_t resolve_indices[MAX_COLOR_ATTACHMENTS];
    for (uint32_t i = 0; i < format->color_count; ++i) {
        resolve_indices[i] = VK_ATTACHMENT_UNUSED;
        if (format->resolve_mask & (1u << i)) {
            resolve_indices[i] = shape->attachment_count++;
            shape->attachments[resolve_indices[i]] = (VkAttachmentDescription){
                .format = image_format(format->colors[i]), .samples = VK_SAMPLE_COUNT_1_BIT,
                .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        }
    }
    if (format->depth_resolve_mode != RESOLVE_NONE) {
        shape->attachments[shape->attachment_count++] = (VkAttachmentDescription){
            .format = image_format(format->depth), .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
            .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    }
    for (uint32_t sub = 0; sub < count; ++sub) {
        uint8_t write_mask = count == 1 ? valid : format->subpass_color_masks[sub];
        uint8_t input_mask = count == 1 ? 0 : format->subpass_input_masks[sub];
        if ((write_mask & ~valid) || (input_mask & ~(valid | 0x80u)) || (write_mask & input_mask) ||
            ((input_mask & 0x80u) && (format->depth == FMT_NONE || !(format->depth_read_only_mask & (1u << sub))))) return false;
        uint32_t input_count = 0, preserve_count = 0;
        for (uint32_t i = 0; i < format->color_count; ++i) {
            shape->colors[sub][i] = (VkAttachmentReference){(write_mask & (1u << i)) ? i : VK_ATTACHMENT_UNUSED,
                                                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            shape->inputs[sub][i] = (VkAttachmentReference){(input_mask & (1u << i)) ? i : VK_ATTACHMENT_UNUSED,
                                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            if (input_mask & (1u << i)) input_count = i + 1;
            if (!((write_mask | input_mask) & (1u << i))) shape->preserves[sub][preserve_count++] = i;
            shape->resolves[sub][i] = (VkAttachmentReference){
                (write_mask & (1u << i)) ? resolve_indices[i] : VK_ATTACHMENT_UNUSED,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            if (resolve_indices[i] != VK_ATTACHMENT_UNUSED && !(write_mask & (1u << i)))
                shape->preserves[sub][preserve_count++] = resolve_indices[i];
        }
        if (input_mask & 0x80u) {
            shape->inputs[sub][format->color_count] = (VkAttachmentReference){format->color_count, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
            input_count = format->color_count + 1;
            shape->input_aspects[shape->input_aspect_count++] = (VkInputAttachmentAspectReference){
                .subpass = sub, .inputAttachmentIndex = format->color_count, .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT };
        }
        VkImageLayout depth_layout = (format->depth_read_only_mask & (1u << sub)) ?
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        shape->depth[sub] = (VkAttachmentReference){ format->color_count, depth_layout };
        shape->subpasses[sub] = (VkSubpassDescription){ .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .inputAttachmentCount = input_count, .pInputAttachments = input_count ? shape->inputs[sub] : NULL,
            .colorAttachmentCount = format->color_count, .pColorAttachments = shape->colors[sub],
            .pResolveAttachments = format->resolve_mask ? shape->resolves[sub] : NULL,
            .pDepthStencilAttachment = format->depth != FMT_NONE ? &shape->depth[sub] : NULL,
            .preserveAttachmentCount = preserve_count, .pPreserveAttachments = preserve_count ? shape->preserves[sub] : NULL };
        for (uint32_t prev = 0; prev < sub; ++prev) {
            shape->dependencies[shape->dependency_count++] = (VkSubpassDependency){ .srcSubpass = prev, .dstSubpass = sub,
                // Pipeline and execution render passes must have compatible
                // dependencies. Use a framebuffer-global dependency for all
                // subpass pairs so arbitrary shader storage hazards are safe.
                .srcStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                .srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                 VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                    VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                .dependencyFlags = 0 };
        }
        VkSubpassDependency external = graphics_external_dependency(); external.srcSubpass = sub;
        shape->dependencies[shape->dependency_count++] = external;
    }
    shape->input_aspect_info = (VkRenderPassInputAttachmentAspectCreateInfo){
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO,
        .aspectReferenceCount = shape->input_aspect_count, .pAspectReferences = shape->input_aspects };
    return true;
}
// Render pass 2 carries depth/stencil resolve state. The ordinary render-pass
// path remains in use when no depth resolve is requested.
static VkResult create_depth_resolve_pass(Gpu *g, const VkRenderPassCreateInfo *old,
                                          ResolveMode mode, uint32_t view_mask, VkRenderPass *result) {
    if (!g->create_render_pass2 || !old->subpassCount || old->subpassCount > MAX_SUBPASSES || !old->attachmentCount) {
        fail(g, "depth resolve requires Vulkan 1.2"); return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkPhysicalDeviceDepthStencilResolveProperties props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES };
    VkPhysicalDeviceProperties2 query = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &props };
    vkGetPhysicalDeviceProperties2(g->physical, &query);
    VkResolveModeFlagBits vk_mode = mode == RESOLVE_SAMPLE_0 ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT;
    bool stencil = old->pAttachments[old->attachmentCount - 1].format == VK_FORMAT_D24_UNORM_S8_UINT;
    VkResolveModeFlagBits stencil_mode = VK_RESOLVE_MODE_NONE;
    if (!(props.supportedDepthResolveModes & vk_mode)) { fail(g, "depth resolve mode unsupported"); return VK_ERROR_FEATURE_NOT_PRESENT; }
    if (stencil) {
        if (!(props.supportedStencilResolveModes & vk_mode)) { fail(g, "matching stencil resolve mode unsupported"); return VK_ERROR_FEATURE_NOT_PRESENT; }
        stencil_mode = vk_mode;
    }
    VkAttachmentDescription2 attachments[2 * MAX_COLOR_ATTACHMENTS + 2];
    for (uint32_t i = 0; i < old->attachmentCount; ++i) {
        const VkAttachmentDescription *a = &old->pAttachments[i];
        attachments[i] = (VkAttachmentDescription2){ .sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
            .flags = a->flags, .format = a->format, .samples = a->samples, .loadOp = a->loadOp,
            .storeOp = a->storeOp, .stencilLoadOp = a->stencilLoadOp, .stencilStoreOp = a->stencilStoreOp,
            .initialLayout = a->initialLayout, .finalLayout = a->finalLayout };
    }
    VkAttachmentReference2 colors[MAX_SUBPASSES][MAX_COLOR_ATTACHMENTS];
    VkAttachmentReference2 resolves[MAX_SUBPASSES][MAX_COLOR_ATTACHMENTS];
    VkAttachmentReference2 inputs[MAX_SUBPASSES][MAX_COLOR_ATTACHMENTS + 1];
    VkAttachmentReference2 depths[MAX_SUBPASSES], depth_resolves[MAX_SUBPASSES];
    VkSubpassDescriptionDepthStencilResolve resolve[MAX_SUBPASSES];
    VkSubpassDescription2 subpasses[MAX_SUBPASSES];
    for (uint32_t sub = 0; sub < old->subpassCount; ++sub) {
        const VkSubpassDescription *s = &old->pSubpasses[sub];
        for (uint32_t i = 0; i < s->colorAttachmentCount; ++i) {
            colors[sub][i] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
                .attachment = s->pColorAttachments[i].attachment, .layout = s->pColorAttachments[i].layout };
            if (s->pResolveAttachments) resolves[sub][i] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
                .attachment = s->pResolveAttachments[i].attachment, .layout = s->pResolveAttachments[i].layout };
        }
        for (uint32_t i = 0; i < s->inputAttachmentCount; ++i) {
            const VkAttachmentReference *ref = &s->pInputAttachments[i];
            inputs[sub][i] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
                .attachment = ref->attachment, .layout = ref->layout,
                .aspectMask = ref->attachment == s->pDepthStencilAttachment->attachment ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT};
        }
        depths[sub] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
            .attachment = s->pDepthStencilAttachment->attachment, .layout = s->pDepthStencilAttachment->layout };
        depth_resolves[sub] = (VkAttachmentReference2){.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2,
            .attachment = old->attachmentCount - 1, .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
        resolve[sub] = (VkSubpassDescriptionDepthStencilResolve){.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE,
            .depthResolveMode = vk_mode, .stencilResolveMode = stencil_mode, .pDepthStencilResolveAttachment = &depth_resolves[sub] };
        subpasses[sub] = (VkSubpassDescription2){ .sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, .pNext = &resolve[sub],
            .pipelineBindPoint = s->pipelineBindPoint, .viewMask = view_mask, .inputAttachmentCount = s->inputAttachmentCount,
            .pInputAttachments = s->inputAttachmentCount ? inputs[sub] : NULL,
            .colorAttachmentCount = s->colorAttachmentCount, .pColorAttachments = colors[sub],
            .pResolveAttachments = s->pResolveAttachments ? resolves[sub] : NULL, .pDepthStencilAttachment = &depths[sub],
            .preserveAttachmentCount = s->preserveAttachmentCount, .pPreserveAttachments = s->pPreserveAttachments };
    }
    VkSubpassDependency2 dependencies[MAX_SUBPASSES * MAX_SUBPASSES];
    for (uint32_t i = 0; i < old->dependencyCount; ++i) {
        const VkSubpassDependency *d = &old->pDependencies[i];
        dependencies[i] = (VkSubpassDependency2){.sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2,
            .srcSubpass = d->srcSubpass, .dstSubpass = d->dstSubpass, .srcStageMask = d->srcStageMask,
            .dstStageMask = d->dstStageMask, .srcAccessMask = d->srcAccessMask, .dstAccessMask = d->dstAccessMask,
            .dependencyFlags = d->dependencyFlags };
    }
    VkRenderPassCreateInfo2 info = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2,
        .attachmentCount = old->attachmentCount, .pAttachments = attachments, .subpassCount = old->subpassCount,
        .pSubpasses = subpasses, .dependencyCount = old->dependencyCount, .pDependencies = dependencies };
    return g->create_render_pass2(g->device, &info, NULL, result);
}
static VkRenderPass graphics_prototype(Gpu *g, const PassFormat *format, SampleCount samples) {
    RenderShape shape;
    if (!render_shape_init(&shape, format, samples)) { fail(g, "invalid render pass topology"); return VK_NULL_HANDLE; }
    uint32_t view_masks[MAX_SUBPASSES];
    for (uint32_t i = 0; i < shape.subpass_count; ++i) view_masks[i] = format->view_mask;
    VkRenderPassMultiviewCreateInfo multiview = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO,
        .pNext = shape.input_aspect_count ? &shape.input_aspect_info : NULL,
        .subpassCount = shape.subpass_count, .pViewMasks = view_masks};
    VkRenderPassCreateInfo create = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .pNext = format->view_mask ? (void *)&multiview : shape.input_aspect_count ? (void *)&shape.input_aspect_info : NULL,
        .attachmentCount = shape.attachment_count, .pAttachments = shape.attachments,
        .subpassCount = shape.subpass_count, .pSubpasses = shape.subpasses,
        .dependencyCount = shape.dependency_count, .pDependencies = shape.dependencies };
    VkRenderPass render = VK_NULL_HANDLE;
    VkResult result = format->depth_resolve_mode != RESOLVE_NONE ?
        create_depth_resolve_pass(g, &create, format->depth_resolve_mode, format->view_mask, &render) :
        vkCreateRenderPass(g->device, &create, NULL, &render);
    if (result != VK_SUCCESS) {
        if (result != VK_ERROR_FEATURE_NOT_PRESENT) fail(g, "graphics compatibility render-pass creation failed");
        return VK_NULL_HANDLE;
    }
    return render;
}
static Pipe create_graphics_pipeline(Gpu *g, const PipeDesc *d) {
    PipeDesc normalized = *d;
    normalized.format.view_mask = d->view_mask;
    d = &normalized;
    uint32_t views = 0;
    for (uint32_t mask = d->view_mask; mask; mask >>= 1) ++views;
    if ((d->view_mask && (!g->info.multiview || views > g->info.max_multiview_views))) {
        fail(g, "multiview feature or view count unsupported"); return PIPE_NIL;
    }
    if (!d->vertex || d->vertex >= SHADER_CAPACITY || !g->shaders[d->vertex].module ||
        g->shaders[d->vertex].stage != STAGE_VERTEX || d->compute ||
        (d->fragment && (d->fragment >= SHADER_CAPACITY || !g->shaders[d->fragment].module ||
                         g->shaders[d->fragment].stage != STAGE_FRAGMENT)) ||
        (d->format.color_count && !d->fragment) || d->format.color_count > MAX_COLOR_ATTACHMENTS ||
        (!d->format.color_count && d->format.depth == FMT_NONE) ||
        d->format.subpass_count > MAX_SUBPASSES || d->format.subpass_index >= MAX_SUBPASSES ||
        (d->state.samples != SC_1 && d->state.samples != SC_2 && d->state.samples != SC_4 && d->state.samples != SC_8) ||
        d->state.blend > BLEND_ADD || d->state.cull > CULL_BACK || d->state.topology > TOPO_POINT ||
        d->state.depth_compare > CMP_ALWAYS || d->state.depth_write > 1 || d->state.write_mask > 15 ||
        (d->state.depth_write && (d->format.depth_read_only_mask & (1u << d->format.subpass_index))) ||
        d->spec_count > MAX_SPEC_CONSTANTS || d->vertex_layout.attrib_count > MAX_VERTEX_ATTRIBS) {
        fail(g, "invalid graphics pipeline description"); return PIPE_NIL;
    }
    if ((d->format.color_count && !(g->properties.limits.framebufferColorSampleCounts & d->state.samples)) ||
        (d->format.depth != FMT_NONE && !(g->properties.limits.framebufferDepthSampleCounts & d->state.samples))) {
        fail(g, "graphics sample count unsupported"); return PIPE_NIL;
    }
    for (uint32_t i = 0; i < d->format.color_count; ++i) {
        VkFormat format = image_format(d->format.colors[i]);
        VkFormatProperties props;
        if (format == VK_FORMAT_UNDEFINED || depth_format(d->format.colors[i]) ||
            d->format.colors[i] == FMT_R32_UINT || d->format.colors[i] == FMT_RGBA8_UINT) {
            fail(g, "invalid or unsupported color attachment format"); return PIPE_NIL;
        }
        vkGetPhysicalDeviceFormatProperties(g->physical, format, &props);
        VkFormatFeatureFlags required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
            (d->state.blend != BLEND_OPAQUE ? VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT : 0);
        if ((props.optimalTilingFeatures & required) != required) {
            fail(g, "color attachment format or blending unsupported"); return PIPE_NIL;
        }
    }
    if (d->format.depth != FMT_NONE && !depth_format(d->format.depth)) {
        fail(g, "invalid depth attachment format"); return PIPE_NIL;
    }
    uint32_t index;
    for (index = 1; index < MAX_PIPELINES && g->pipes[index].pipeline; ++index) {}
    if (index == MAX_PIPELINES) { fail(g, "pipeline capacity exceeded"); return PIPE_NIL; }
    VkVertexInputBindingDescription bindings[MAX_VERTEX_BUFFERS];
    VkVertexInputAttributeDescription attrs[MAX_VERTEX_ATTRIBS];
    bool used[MAX_VERTEX_BUFFERS] = {false}; uint32_t binding_count = 0;
    for (uint32_t i = 0; i < d->vertex_layout.attrib_count; ++i) {
        VertexAttrib a = d->vertex_layout.attribs[i];
        if (a.binding >= MAX_VERTEX_BUFFERS || !d->vertex_layout.strides[a.binding] ||
            vertex_format(a.format) == VK_FORMAT_UNDEFINED) {
            fail(g, "invalid vertex layout"); return PIPE_NIL;
        }
        for (uint32_t j = 0; j < i; ++j) if (d->vertex_layout.attribs[j].location == a.location) {
            fail(g, "duplicate vertex location"); return PIPE_NIL;
        }
        attrs[i] = (VkVertexInputAttributeDescription){a.location, a.binding, vertex_format(a.format), a.offset};
        used[a.binding] = true;
    }
    for (uint32_t i = 0; i < MAX_VERTEX_BUFFERS; ++i) if (used[i])
        bindings[binding_count++] = (VkVertexInputBindingDescription){i, d->vertex_layout.strides[i], VK_VERTEX_INPUT_RATE_VERTEX};
    VkSpecializationMapEntry maps[MAX_SPEC_CONSTANTS]; uint32_t values[MAX_SPEC_CONSTANTS];
    for (uint32_t i = 0; i < d->spec_count; ++i) {
        for (uint32_t j = 0; j < i; ++j) if (d->spec_constants[i].id == d->spec_constants[j].id) {
            fail(g, "duplicate specialization constant"); return PIPE_NIL;
        }
        maps[i] = (VkSpecializationMapEntry){d->spec_constants[i].id, i * sizeof(uint32_t), sizeof(uint32_t)};
        values[i] = d->spec_constants[i].value;
    }
    VkSpecializationInfo spec = { .mapEntryCount = d->spec_count, .pMapEntries = maps,
                                   .dataSize = d->spec_count * sizeof(uint32_t), .pData = values };
    VkPipelineShaderStageCreateInfo stages[2] = {{0}}; uint32_t stage_count = 1;
    stages[0] = (VkPipelineShaderStageCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g->shaders[d->vertex].module,
        .pName = d->vertex_entry ? d->vertex_entry : g->shaders[d->vertex].entry,
        .pSpecializationInfo = d->spec_count ? &spec : NULL };
    if (d->fragment) stages[stage_count++] = (VkPipelineShaderStageCreateInfo){
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
        .module = g->shaders[d->fragment].module,
        .pName = d->fragment_entry ? d->fragment_entry : g->shaders[d->fragment].entry,
        .pSpecializationInfo = d->spec_count ? &spec : NULL };
    if (!*stages[0].pName || strlen(stages[0].pName) >= sizeof g->pipes[0].vertex_entry ||
        (d->fragment && (!*stages[1].pName || strlen(stages[1].pName) >= sizeof g->pipes[0].fragment_entry))) {
        fail(g, "invalid graphics shader entry"); return PIPE_NIL;
    }
#ifdef VK_MOBILE_WITH_SPIRV_REFLECT
    if (!reflected_shader_compatible(g, &g->shaders[d->vertex], stages[0].pName, SPV_REFLECT_SHADER_STAGE_VERTEX_BIT, d) ||
        (d->fragment && !reflected_shader_compatible(g, &g->shaders[d->fragment], stages[1].pName,
                                                      SPV_REFLECT_SHADER_STAGE_FRAGMENT_BIT, d))) return PIPE_NIL;
    if (d->fragment && !reflected_graphics_interfaces_compatible(g, &g->shaders[d->vertex], stages[0].pName,
                                                                  &g->shaders[d->fragment], stages[1].pName)) return PIPE_NIL;
#endif
    VkPrimitiveTopology topology = d->state.topology == TOPO_TRI ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST :
        d->state.topology == TOPO_TRI_STRIP ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP :
        d->state.topology == TOPO_LINE ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    VkPipelineVertexInputStateCreateInfo vertex = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = binding_count, .pVertexBindingDescriptions = bindings,
        .vertexAttributeDescriptionCount = d->vertex_layout.attrib_count, .pVertexAttributeDescriptions = attrs };
    VkPipelineInputAssemblyStateCreateInfo assembly = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = topology };
    VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                  .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo raster = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = d->state.cull == CULL_BACK ? VK_CULL_MODE_BACK_BIT :
        d->state.cull == CULL_FRONT ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo multisample = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                         .rasterizationSamples = (VkSampleCountFlagBits)d->state.samples };
    VkPipelineDepthStencilStateCreateInfo depth = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = d->format.depth != FMT_NONE && d->state.depth_compare != CMP_NONE,
        .depthWriteEnable = d->format.depth != FMT_NONE && d->state.depth_write,
        .depthCompareOp = graphics_compare((Compare)d->state.depth_compare), .minDepthBounds = 0, .maxDepthBounds = 1 };
    VkPipelineColorBlendAttachmentState blend[MAX_COLOR_ATTACHMENTS] = {{0}};
    for (uint32_t i = 0; i < d->format.color_count; ++i) {
        blend[i].colorWriteMask = d->state.write_mask;
        blend[i].blendEnable = d->state.blend != BLEND_OPAQUE;
        blend[i].colorBlendOp = VK_BLEND_OP_ADD; blend[i].alphaBlendOp = VK_BLEND_OP_ADD;
        blend[i].srcColorBlendFactor = d->state.blend == BLEND_ALPHA ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
        blend[i].dstColorBlendFactor = d->state.blend == BLEND_ADD ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend[i].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend[i].dstAlphaBlendFactor = d->state.blend == BLEND_ADD ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    }
    VkPipelineColorBlendStateCreateInfo blend_state = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = d->format.color_count, .pAttachments = blend };
    VkDynamicState dynamic_values[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dynamic_values };
    VkRenderPass render = graphics_prototype(g, &d->format, (SampleCount)d->state.samples); if (!render) return PIPE_NIL;
    VkGraphicsPipelineCreateInfo create = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = stage_count, .pStages = stages, .pVertexInputState = &vertex,
        .pInputAssemblyState = &assembly, .pViewportState = &viewport, .pRasterizationState = &raster,
        .pMultisampleState = &multisample, .pDepthStencilState = &depth, .pColorBlendState = &blend_state,
        .pDynamicState = &dynamic, .layout = g->pipeline_layout, .renderPass = render, .subpass = d->format.subpass_index };
    PipeSlot *s = &g->pipes[index];
    VkResult r = vkCreateGraphicsPipelines(g->device, g->pipeline_cache, 1, &create, NULL, &s->pipeline);
    vkDestroyRenderPass(g->device, render, NULL);
    if (r != VK_SUCCESS) { fail(g, "vkCreateGraphicsPipelines failed"); return PIPE_NIL; }
    s->graphics = true; s->draw_index = g->shaders[d->vertex].draw_index ||
        (d->fragment && g->shaders[d->fragment].draw_index);
    s->state = d->state; s->format = d->format;
    s->desc = *d; s->desc.name = NULL;
    memcpy(s->vertex_entry, stages[0].pName, strlen(stages[0].pName) + 1);
    s->desc.vertex_entry = s->vertex_entry;
    if (d->fragment) {
        memcpy(s->fragment_entry, stages[1].pName, strlen(stages[1].pName) + 1);
        s->desc.fragment_entry = s->fragment_entry;
    }
    for (uint32_t i = 0; i < MAX_VERTEX_BUFFERS; ++i) if (used[i]) s->vertex_bindings |= 1u << i;
    if (!s->generation) s->generation = 1;
    return (Pipe){index, s->generation};
}

static uint32_t hash_bytes(const void *data, size_t n) {
    const uint8_t *b = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 16777619u; }
    return h;
}

static void invalidate_image_caches(Gpu *g, uint32_t img_index, uint32_t img_gen) {
    for (uint32_t i = 0; i < VIEW_CACHE_CAP; ++i) {
        ViewCacheEntry *ve = &g->view_cache[i];
        if (ve->occupied != 1 || ve->key.img_index != img_index || ve->key.img_gen != img_gen) continue;
        VkImageView dead = ve->view;
        for (uint32_t j = 0; j < FB_CACHE_CAP; ++j) {
            FbCacheEntry *fe = &g->fb_cache[j];
            if (fe->occupied != 1) continue;
            bool match = false;
            for (uint32_t k = 0; k < fe->key.view_count; ++k) {
                if (fe->key.views[k] == dead) { match = true; break; }
            }
            if (match) {
                vkDestroyFramebuffer(g->device, fe->framebuffer, NULL);
                memset(&fe->key, 0, sizeof fe->key);
                fe->framebuffer = VK_NULL_HANDLE;
                fe->occupied = 2;
                if (g->fb_cache_count) g->fb_cache_count--;
            }
        }
        vkDestroyImageView(g->device, dead, NULL);
        memset(&ve->key, 0, sizeof ve->key);
        ve->view = VK_NULL_HANDLE;
        ve->occupied = 2;
        if (g->view_cache_count) g->view_cache_count--;
    }
}

static void destroy_gpu_caches(Gpu *g) {
    for (uint32_t i = 0; i < FB_CACHE_CAP; ++i) {
        if (g->fb_cache[i].occupied == 1 && g->fb_cache[i].framebuffer)
            vkDestroyFramebuffer(g->device, g->fb_cache[i].framebuffer, NULL);
        memset(&g->fb_cache[i], 0, sizeof g->fb_cache[i]);
    }
    g->fb_cache_count = 0;
    for (uint32_t i = 0; i < RP_CACHE_CAP; ++i) {
        if (g->rp_cache[i].occupied == 1 && g->rp_cache[i].pass)
            vkDestroyRenderPass(g->device, g->rp_cache[i].pass, NULL);
        memset(&g->rp_cache[i], 0, sizeof g->rp_cache[i]);
    }
    g->rp_cache_count = 0;
    for (uint32_t i = 0; i < VIEW_CACHE_CAP; ++i) {
        if (g->view_cache[i].occupied == 1 && g->view_cache[i].view)
            vkDestroyImageView(g->device, g->view_cache[i].view, NULL);
        memset(&g->view_cache[i], 0, sizeof g->view_cache[i]);
    }
    g->view_cache_count = 0;
}

static VkImageView cached_image_view(Gpu *g, const ImageSlot *s, Image img,
                                     uint32_t mip, uint32_t mips, uint32_t layer, uint32_t layers,
                                     VkImageViewType view_type, VkImageAspectFlags aspect, bool *cached_out) {
    ViewCacheKey key;
    memset(&key, 0, sizeof key);
    key.img_index = img.index; key.img_gen = img.gen;
    key.mip = (uint16_t)mip; key.mips = (uint16_t)mips;
    key.layer = (uint16_t)layer; key.layers = (uint16_t)layers;
    key.aspect = (uint32_t)aspect; key.view_type = (uint32_t)view_type;

    uint32_t mask = VIEW_CACHE_CAP - 1u;
    uint32_t h = hash_bytes(&key, sizeof key) & mask;
    uint32_t first_tomb = UINT32_MAX;
    for (uint32_t step = 0; step < VIEW_CACHE_CAP; ++step) {
        uint32_t idx = (h + step) & mask;
        ViewCacheEntry *e = &g->view_cache[idx];
        if (e->occupied == 0) {
            uint32_t dst = first_tomb != UINT32_MAX ? first_tomb : idx;
            VkImageViewCreateInfo ci = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = s->image,
                .viewType = view_type, .format = image_format(s->format),
                .subresourceRange = {aspect, mip, mips, layer, layers},
            };
            VkImageView view = VK_NULL_HANDLE;
            if (vkCreateImageView(g->device, &ci, NULL, &view) != VK_SUCCESS) {
                *cached_out = false;
                return VK_NULL_HANDLE;
            }
            if (g->view_cache_count < (VIEW_CACHE_CAP * 3u) / 4u) {
                g->view_cache[dst].key = key;
                g->view_cache[dst].view = view;
                g->view_cache[dst].occupied = 1;
                g->view_cache_count++;
                *cached_out = true;
            } else {
                *cached_out = false;
            }
            return view;
        }
        if (e->occupied == 2) {
            if (first_tomb == UINT32_MAX) first_tomb = idx;
            continue;
        }
        if (memcmp(&e->key, &key, sizeof key) == 0) {
            *cached_out = true;
            return e->view;
        }
    }
    VkImageViewCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = s->image,
        .viewType = view_type, .format = image_format(s->format),
        .subresourceRange = {aspect, mip, mips, layer, layers},
    };
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(g->device, &ci, NULL, &view) != VK_SUCCESS) {
        *cached_out = false;
        return VK_NULL_HANDLE;
    }
    *cached_out = false;
    return view;
}

static VkResult cached_render_pass(Gpu *g, const RpCacheKey *key, const VkRenderPassCreateInfo *render,
                                     VkRenderPass *out, bool *owned_out) {
    uint32_t mask = RP_CACHE_CAP - 1u;
    uint32_t h = hash_bytes(key, sizeof *key) & mask;
    uint32_t first_tomb = UINT32_MAX;
    for (uint32_t step = 0; step < RP_CACHE_CAP; ++step) {
        uint32_t idx = (h + step) & mask;
        RpCacheEntry *e = &g->rp_cache[idx];
        if (e->occupied == 0) {
            uint32_t dst = first_tomb != UINT32_MAX ? first_tomb : idx;
            VkResult res = key->format.depth_resolve_mode != RESOLVE_NONE ?
                create_depth_resolve_pass(g, render, key->format.depth_resolve_mode, key->format.view_mask, out) :
                vkCreateRenderPass(g->device, render, NULL, out);
            if (res != VK_SUCCESS) { *owned_out = false; return res; }
            if (g->rp_cache_count < (RP_CACHE_CAP * 3u) / 4u) {
                g->rp_cache[dst].key = *key;
                g->rp_cache[dst].pass = *out;
                g->rp_cache[dst].occupied = 1;
                g->rp_cache_count++;
                *owned_out = false;
            } else {
                *owned_out = true;
            }
            return VK_SUCCESS;
        }
        if (e->occupied == 2) {
            if (first_tomb == UINT32_MAX) first_tomb = idx;
            continue;
        }
        if (memcmp(&e->key, key, sizeof *key) == 0) {
            *out = e->pass;
            *owned_out = false;
            return VK_SUCCESS;
        }
    }
    VkResult res = key->format.depth_resolve_mode != RESOLVE_NONE ?
        create_depth_resolve_pass(g, render, key->format.depth_resolve_mode, key->format.view_mask, out) :
        vkCreateRenderPass(g->device, render, NULL, out);
    *owned_out = (res == VK_SUCCESS);
    return res;
}

static bool cached_framebuffer(Gpu *g, VkRenderPass render_pass, uint32_t width, uint32_t height,
                               uint32_t count, const VkImageView *views,
                               VkFramebuffer *out, bool *owned_out) {
    FbCacheKey key;
    memset(&key, 0, sizeof key);
    key.render_pass = render_pass; key.width = width; key.height = height; key.view_count = count;
    if (count) memcpy(key.views, views, (size_t)count * sizeof *views);

    uint32_t mask = FB_CACHE_CAP - 1u;
    uint32_t h = hash_bytes(&key, sizeof key) & mask;
    uint32_t first_tomb = UINT32_MAX;
    for (uint32_t step = 0; step < FB_CACHE_CAP; ++step) {
        uint32_t idx = (h + step) & mask;
        FbCacheEntry *e = &g->fb_cache[idx];
        if (e->occupied == 0) {
            uint32_t dst = first_tomb != UINT32_MAX ? first_tomb : idx;
            VkFramebufferCreateInfo fb = {
                .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                .renderPass = render_pass, .attachmentCount = count, .pAttachments = views,
                .width = width, .height = height, .layers = 1,
            };
            if (vkCreateFramebuffer(g->device, &fb, NULL, out) != VK_SUCCESS) {
                *owned_out = false;
                return false;
            }
            if (g->fb_cache_count < (FB_CACHE_CAP * 3u) / 4u) {
                g->fb_cache[dst].key = key;
                g->fb_cache[dst].framebuffer = *out;
                g->fb_cache[dst].occupied = 1;
                g->fb_cache_count++;
                *owned_out = false;
            } else {
                *owned_out = true;
            }
            return true;
        }
        if (e->occupied == 2) {
            if (first_tomb == UINT32_MAX) first_tomb = idx;
            continue;
        }
        if (memcmp(&e->key, &key, sizeof key) == 0) {
            *out = e->framebuffer;
            *owned_out = false;
            return true;
        }
    }
    VkFramebufferCreateInfo fb = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = render_pass, .attachmentCount = count, .pAttachments = views,
        .width = width, .height = height, .layers = 1,
    };
    if (vkCreateFramebuffer(g->device, &fb, NULL, out) != VK_SUCCESS) {
        *owned_out = false;
        return false;
    }
    *owned_out = true;
    return true;
}

static void discard_graphics_setup(Gpu *g, Pass *p) {
    if (p->command) vkFreeCommandBuffers(g->device, g->command_pool, 1, &p->command);
    if (p->input_pool) vkDestroyDescriptorPool(g->device, p->input_pool, NULL);
    if (p->uniform_pool) vkDestroyDescriptorPool(g->device, p->uniform_pool, NULL);
    if (p->storage_pool) vkDestroyDescriptorPool(g->device, p->storage_pool, NULL);
    for (uint32_t i = 0; i < 3; ++i) if (p->image_pools[i]) vkDestroyDescriptorPool(g->device, p->image_pools[i], NULL);
    for (PassExtraPool *ep = p->extra_pools; ep; ep = ep->next)
        if (ep->pool) vkDestroyDescriptorPool(g->device, ep->pool, NULL);
    for (PassImageView *v = p->extra_views; v; v = v->next) vkDestroyImageView(g->device, v->view, NULL);
    if (p->owns_framebuffer && p->framebuffer) vkDestroyFramebuffer(g->device, p->framebuffer, NULL);
    for (uint32_t i = 0; i < p->view_count; ++i) if (!p->view_cached[i]) vkDestroyImageView(g->device, p->views[i], NULL);
    if (p->owns_continuation_pass && p->continuation_pass) vkDestroyRenderPass(g->device, p->continuation_pass, NULL);
    if (p->owns_render_pass && p->render_pass) vkDestroyRenderPass(g->device, p->render_pass, NULL);
    host_arena_reset_to(&g->frame_arena, 0);
}
// Track every layer in the attachment view. Multiview only modifies selected
// layers; unselected layers retain their defined contents. Transitioning all
// layers to the same attachment layout avoids mixed-layout attachment views.
static bool track_attachment_layers(Pass *p, ImageSlot *image, ImageSub sub, uint32_t mask,
                                    VkImageMemoryBarrier2 prototype, ImageState result,
                                    bool require_defined, VkImageMemoryBarrier2 *barriers, uint32_t *barrier_count,
                                    uint32_t attachment) {
    uint32_t span = 0;
    for (uint32_t bits = mask; bits; bits >>= 1) ++span;
    if (!span) span = 1;
    p->attachment_start[attachment] = p->tracked_count;
    for (uint32_t layer = 0; layer < span; ++layer) {
        bool selected = !mask || (mask & (1u << layer));
        ImageState *state = &image->states[(size_t)(sub.layer + layer) * image->mips + sub.mip];
        if (selected && require_defined && !state->defined) { fail(p->gpu, "VM_LOAD requires preserved attachment contents"); return false; }
        for (uint32_t j = 0; j < p->tracked_count; ++j)
            if (p->tracked_states[j] == state) { fail(p->gpu, "duplicate attachment subresource"); return false; }
        if (p->tracked_count >= 256 || *barrier_count >= 256) { fail(p->gpu, "attachment tracking capacity exceeded"); return false; }
        prototype.srcStageMask = state->stages; prototype.srcAccessMask = state->access;
        prototype.oldLayout = state->layout; prototype.subresourceRange.baseArrayLayer = sub.layer + layer;
        barriers[(*barrier_count)++] = prototype;
        p->tracked_states[p->tracked_count] = state;
        ImageState final = result;
        if (!selected) final.defined = state->defined;
        p->final_states[p->tracked_count++] = final;
        ++p->attachment_count[attachment];
    }
    return true;
}

static Pass *begin_graphics_pass(Gpu *g, const PassDesc *d) {
    const char *pass = d->name ? d->name : "unnamed";
    PipeSlot *pipe = pipe_slot(g, d->pipe);
    if (g->active_pass || g->upload_open || !pipe || !pipe->graphics ||
        d->subpass_count > MAX_SUBPASSES || d->image_count > MAX_IMAGE_USES || d->buffer_count > MAX_BUFFER_USES ||
        d->color_count > MAX_COLOR_ATTACHMENTS || (!d->color_count && !d->has_depth) ||
        d->width > g->properties.limits.maxFramebufferWidth || d->height > g->properties.limits.maxFramebufferHeight ||
        !d->width || !d->height) {
        fail(g, "pass '%s': unsupported or incompatible graphics pass (pipe %u/%u, %ux%u, %u colors, %u buffers)",
             pass, d->pipe.index, d->pipe.gen, d->width, d->height, d->color_count,
             d->buffer_count);
        return NULL;
    }
    PassFormat format = { .color_count = (uint8_t)d->color_count, .view_mask = d->view_mask,
        .depth_resolve_mode = d->has_depth && HANDLE_VALID(d->depth.resolve.image) ? d->depth.resolve_mode : RESOLVE_NONE };
    if (d->subpass_count > 1) {
        format.subpass_count = (uint8_t)d->subpass_count;
        for (uint32_t i = 0; i < d->subpass_count; ++i) {
            format.subpass_color_masks[i] = d->subpasses[i].color_write_mask;
            format.subpass_input_masks[i] = d->subpasses[i].input_attach_mask;
            if (d->subpasses[i].depth_read_only) format.depth_read_only_mask |= 1u << i;
        }
        format.input_attachment_mask = format.subpass_input_masks[0];
    }
    if (d->subpass_count > 1)
        for (uint32_t i = 0; i < d->color_count; ++i)
            if (HANDLE_VALID(d->colors[i].resolve.image)) format.resolve_mask |= 1u << i;
    for (uint32_t i = 0; i < d->color_count + (d->has_depth ? 1u : 0u); ++i) {
        bool is_depth = i == d->color_count;
        Image image = is_depth ? d->depth.image.image : d->colors[i].image.image;
        if (!image.index || image.index >= IMAGE_CAPACITY || !g->images[image.index].image ||
            g->images[image.index].generation != image.gen) {
            fail(g, "pass '%s' %s attachment: invalid handle {index %u, gen %u}",
                 pass, is_depth ? "depth" : "color", image.index, image.gen);
            return NULL;
        }
        if (is_depth) format.depth = g->images[image.index].format;
        else format.colors[i] = g->images[image.index].format;
    }
    VkPipeline pipeline = find_pipeline_variant(g, pipe, d->pipe, d->state, format);
    if (!pipeline) {
        fail(g, "pass '%s': graphics pipeline variant not warmed (pipe %u/%u)",
             pass, d->pipe.index, d->pipe.gen);
        return NULL;
    }
    host_arena_reset_to(&g->frame_arena, 0);
    Pass *p = host_arena_push(&g->frame_arena, sizeof *p);
    if (!p) { fail(g, "frame arena exhausted"); return NULL; }
    p->gpu = g; p->pipe = d->pipe; p->graphics = true; p->width = d->width; p->height = d->height;
    p->state = d->state; p->format = format; p->depth_read_only = d->has_depth && d->depth.read_only;
    p->subpass_count = d->subpass_count > 1 ? d->subpass_count : 1;
    snprintf(p->split_stats.name, sizeof p->split_stats.name, "%s", d->name ? d->name : "<unnamed>");
    p->split_stats.width = d->width; p->split_stats.height = d->height; p->split_stats.samples = d->state.samples;
    p->split_stats.color_count = d->color_count; p->split_stats.has_depth = d->has_depth;
    for (uint32_t i = 0; i < d->color_count; ++i)
        p->split_stats.colors[i] = (SplitAttachmentStats){format.colors[i], d->colors[i].load,
            d->colors[i].store, HANDLE_VALID(d->colors[i].resolve.image)};
    if (d->has_depth) p->split_stats.depth = (SplitAttachmentStats){format.depth, d->depth.load,
        d->depth.store, HANDLE_VALID(d->depth.resolve.image)};
    // Storage-writing passes can be segmented between draws. Find the need
    // before creating attachment descriptions.
    for (uint32_t i = 0; i < d->buffer_count; ++i)
        if (d->buffers[i].kind == BUFFER_ACCESS_STORAGE && d->buffers[i].access != ACC_READ) p->graphics_storage_write = true;
    for (uint32_t i = 0; i < d->image_count; ++i)
        if (d->images[i].type == IMAGE_STORAGE && d->images[i].access != ACC_READ) p->graphics_storage_write = true;
    bool split_storage = p->graphics_storage_write;
    if (d->subpass_count > 1) memcpy(p->subpasses, d->subpasses, d->subpass_count * sizeof *d->subpasses);
    VkAttachmentDescription attachments[2 * MAX_COLOR_ATTACHMENTS + 2] = {0};
    VkAttachmentReference colors[MAX_COLOR_ATTACHMENTS] = {0}, depth_ref = {0};
    VkAttachmentReference resolves[MAX_COLOR_ATTACHMENTS];
    for (uint32_t i = 0; i < MAX_COLOR_ATTACHMENTS; ++i)
        resolves[i] = (VkAttachmentReference){ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkClearValue clears[2 * MAX_COLOR_ATTACHMENTS + 2] = {0};
    VkImageMemoryBarrier2 barriers[256] = {0};
    uint32_t barrier_count = 0, view_span = 0;
    for (uint32_t mask = format.view_mask; mask; mask >>= 1) ++view_span;
    if (!view_span) view_span = 1;
    uint32_t count = d->color_count + (d->has_depth ? 1u : 0u);
    uint32_t primary_count = count;
    bool any_resolve = false;
    for (uint32_t i = 0; i < count; ++i) {
        bool is_depth = i == d->color_count;
        const Attach *attach = is_depth ? &d->depth : &d->colors[i];
        ImageSub sub = attach->image;
        if (!sub.image.index || sub.image.index >= IMAGE_CAPACITY) { fail(g, "invalid attachment image"); goto bad; }
        ImageSlot *s = &g->images[sub.image.index];
        Format expected = is_depth ? format.depth : format.colors[i];
        if (!s->image || s->generation != sub.image.gen || s->format != expected ||
            !(s->usage & IMG_ATTACH) || s->depth != 1 || s->samples != (SampleCount)d->state.samples ||
            sub.stencil_only || sub.mip >= s->mips || sub.layer >= s->layers ||
            sub.mip_count > 1 || (sub.layer_count ? sub.layer_count : 1) < view_span ||
            view_span > s->layers - sub.layer ||
            (!format.view_mask && sub.layer_count > 1) ||
            (attach->read_only && (!is_depth || attach->load != VM_LOAD || d->state.depth_write ||
             (p->subpass_count > 1 && format.depth_read_only_mask != ((1u << p->subpass_count) - 1u)))) ||
            (is_depth && HANDLE_VALID(attach->resolve.image) &&
             (d->state.samples == SC_1 || (attach->resolve_mode != RESOLVE_SAMPLE_0 && attach->resolve_mode != RESOLVE_AVERAGE))) ||
            (!is_depth && HANDLE_VALID(attach->resolve.image) &&
             (d->state.samples == SC_1 || attach->resolve_mode != RESOLVE_AVERAGE)) ||
            (!HANDLE_VALID(attach->resolve.image) && attach->resolve_mode != RESOLVE_NONE) ||
            attach->load < VM_LOAD || attach->load > VM_DONT_CARE ||
            attach->store < VM_STORE || attach->store > VM_STORE_DISCARD ||
            (attach->store == VM_STORE && !s->swapchain_image && !(s->usage & (IMG_SAMPLED | IMG_INPUT_ATTACH)))) {
            fail(g, "unsupported graphics attachment"); goto bad;
        }
        if (is_depth && attach->load == VM_CLEAR &&
            (!(attach->clear[0] >= 0.0f) || !(attach->clear[0] <= 1.0f))) {
            fail(g, "invalid depth clear value"); goto bad;
        }
        uint32_t width = s->width >> sub.mip, height = s->height >> sub.mip;
        if (!width) width = 1;
        if (!height) height = 1;
        if (d->width > width || d->height > height) { fail(g, "render area exceeds attachment"); goto bad; }
        VkImageAspectFlags aspect = is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        if (is_depth && s->format == FMT_D24S8) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
        VkImageLayout attachment_layout = is_depth ?
            (attach->read_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) :
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkImageLayout final_layout = attach->store == VM_STORE
            ? (s->swapchain_image ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR :
                (is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL))
            : attachment_layout;
        if (format.view_mask || split_storage) final_layout = attachment_layout;
        bool vc = false;
        p->views[p->view_count] = cached_image_view(
            g, s, sub.image, sub.mip, 1, sub.layer, view_span,
            format.view_mask ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
            aspect, &vc);
        if (!p->views[p->view_count]) {
            fail(g, "attachment image view creation failed"); goto bad;
        }
        p->view_cached[p->view_count] = vc;
        ++p->view_count;
        VkPipelineStageFlags2 dst_stage = is_depth
            ? VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT
            : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkAccessFlags2 dst_access = is_depth ?
            (attach->read_only ? (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                ((attach->store == VM_STORE_DISCARD || g->api_version < VK_API_VERSION_1_3 || split_storage) ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : 0)) :
                VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        if (is_depth && format.depth_resolve_mode != RESOLVE_NONE) {
            dst_stage |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            dst_access |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
        }
        if (attach->read_only) for (uint32_t u = 0; u < d->image_count; ++u) {
            ImageUse use = d->images[u];
            if (use.type == IMAGE_SAMPLED && use.access == ACC_READ && use.image.image.index == sub.image.index &&
                use.image.image.gen == sub.image.gen && use.image.mip == sub.mip && use.image.mip_count <= 1 &&
                use.image.layer < (uint32_t)sub.layer + view_span && sub.layer < (uint32_t)use.image.layer + (use.image.layer_count ? use.image.layer_count : 1)) {
                if (use.stages & STAGE_VERTEX) dst_stage |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
                if (use.stages & STAGE_FRAGMENT) dst_stage |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                dst_access |= VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            }
        }
        if (attach->load == VM_LOAD) dst_access |= is_depth ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT : VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
        VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .dstStageMask = dst_stage, .dstAccessMask = dst_access, .newLayout = attachment_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->image, .subresourceRange = {aspect, sub.mip, 1, sub.layer, 1} };
        VkAttachmentLoadOp load = attach->load == VM_LOAD ? VK_ATTACHMENT_LOAD_OP_LOAD :
            attach->load == VM_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        VkAttachmentStoreOp store = split_storage ? VK_ATTACHMENT_STORE_OP_STORE :
            attach->store == VM_STORE_DISCARD ? VK_ATTACHMENT_STORE_OP_DONT_CARE :
            attach->read_only && g->api_version >= VK_API_VERSION_1_3 ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        attachments[i] = (VkAttachmentDescription){ .format = image_format(s->format), .samples = (VkSampleCountFlagBits)s->samples,
            .loadOp = load, .storeOp = store, .stencilLoadOp = is_depth ? load : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = is_depth ? store : VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = attachment_layout, .finalLayout = final_layout };
        if (is_depth) {
            depth_ref = (VkAttachmentReference){i, attachment_layout};
            clears[i].depthStencil.depth = attach->clear[0];
        } else {
            colors[i] = (VkAttachmentReference){i, attachment_layout};
            memcpy(clears[i].color.float32, attach->clear, sizeof attach->clear);
        }
        ImageState final_state = {final_layout, dst_stage,
            attach->read_only ? dst_access : (is_depth ? (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                (format.depth_resolve_mode != RESOLVE_NONE ? VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT : 0)) : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT),
            attach->store != VM_STORE_DISCARD && (attach->load == VM_LOAD ||
                (attach->load == VM_CLEAR && d->width == width && d->height == height))};
        if (!track_attachment_layers(p, s, sub, format.view_mask, barrier, final_state,
                attach->load == VM_LOAD, barriers, &barrier_count, i)) goto bad;
    }
    for (uint32_t i = 0; i < d->color_count; ++i) {
        const Attach *attach = &d->colors[i]; ImageSub sub = attach->resolve;
        if (!HANDLE_VALID(sub.image)) continue;
        if (sub.image.index >= IMAGE_CAPACITY) { fail(g, "invalid resolve image"); goto bad; }
        ImageSlot *s = &g->images[sub.image.index];
        if (!s->image || s->generation != sub.image.gen || s->format != format.colors[i] ||
            !(s->usage & IMG_ATTACH) || s->depth != 1 || s->samples != SC_1 || sub.stencil_only ||
            sub.mip >= s->mips || sub.layer >= s->layers || sub.mip_count > 1 ||
            (sub.layer_count ? sub.layer_count : 1) < view_span || view_span > s->layers - sub.layer ||
            (!format.view_mask && sub.layer_count > 1)) {
            fail(g, "invalid resolve attachment"); goto bad;
        }
        uint32_t width = s->width >> sub.mip, height = s->height >> sub.mip;
        if (!width) width = 1;
        if (!height) height = 1;
        if (d->width > width || d->height > height) { fail(g, "render area exceeds resolve image"); goto bad; }
        bool vc = false;
        p->views[p->view_count] = cached_image_view(
            g, s, sub.image, sub.mip, 1, sub.layer, view_span,
            format.view_mask ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
            VK_IMAGE_ASPECT_COLOR_BIT, &vc);
        if (!p->views[p->view_count]) {
            fail(g, "resolve image view creation failed"); goto bad;
        }
        p->view_cached[p->view_count] = vc;
        ++p->view_count;
        VkImageLayout final_layout = s->swapchain_image ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR :
            (s->usage & (IMG_SAMPLED | IMG_INPUT_ATTACH)) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if (format.view_mask || split_storage) final_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, sub.mip, 1, sub.layer, 1} };
        attachments[count] = (VkAttachmentDescription){ .format = image_format(s->format), .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .finalLayout = final_layout };
        resolves[i] = (VkAttachmentReference){count, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        ImageState final_state = { final_layout, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, d->width == width && d->height == height &&
            (attach->load == VM_LOAD || attach->load == VM_CLEAR) };
        if (!track_attachment_layers(p, s, sub, format.view_mask, barrier, final_state, false,
                barriers, &barrier_count, count)) goto bad;
        ++count; any_resolve = true;
    }
    if (format.depth_resolve_mode != RESOLVE_NONE) {
        ImageSub sub = d->depth.resolve;
        if (!sub.image.index || sub.image.index >= IMAGE_CAPACITY) { fail(g, "invalid depth resolve image"); goto bad; }
        ImageSlot *s = &g->images[sub.image.index];
        if (!s->image || s->generation != sub.image.gen || s->format != format.depth || !(s->usage & IMG_ATTACH) ||
            s->depth != 1 || s->samples != SC_1 || sub.stencil_only || sub.mip >= s->mips || sub.layer >= s->layers ||
            sub.mip_count > 1 || (sub.layer_count ? sub.layer_count : 1) < view_span ||
            view_span > s->layers - sub.layer || (!format.view_mask && sub.layer_count > 1)) { fail(g, "invalid depth resolve attachment"); goto bad; }
        uint32_t width = s->width >> sub.mip, height = s->height >> sub.mip;
        if (!width) width = 1;
        if (!height) height = 1;
        if (d->width > width || d->height > height) { fail(g, "depth resolve render area too large"); goto bad; }
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT | (s->format == FMT_D24S8 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        bool vc = false;
        p->views[p->view_count] = cached_image_view(
            g, s, sub.image, sub.mip, 1, sub.layer, view_span,
            format.view_mask ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
            aspect, &vc);
        if (!p->views[p->view_count]) {
            fail(g, "depth resolve view creation failed"); goto bad;
        }
        p->view_cached[p->view_count] = vc;
        ++p->view_count;
        VkImageLayout final_layout = (s->usage & (IMG_SAMPLED | IMG_INPUT_ATTACH)) ?
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        if (format.view_mask || split_storage) final_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkAccessFlags2 depth_write = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        VkImageMemoryBarrier2 barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .dstStageMask = stages, .dstAccessMask = depth_write,
            .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->image, .subresourceRange = {aspect, sub.mip, 1, sub.layer, 1}};
        attachments[count] = (VkAttachmentDescription){.format = image_format(s->format), .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
            .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, .finalLayout = final_layout};
        ImageState final_state = {final_layout, stages, depth_write,
            d->width == width && d->height == height && (d->depth.load == VM_LOAD || d->depth.load == VM_CLEAR)};
        if (!track_attachment_layers(p, s, sub, format.view_mask, barrier, final_state, false,
                barriers, &barrier_count, count)) goto bad;
        ++count;
    }
    (void)primary_count; (void)colors; (void)depth_ref;
    for (uint32_t sub = 0; sub < p->subpass_count; ++sub)
        for (uint32_t i = 0; i < d->color_count; ++i) if (format.subpass_input_masks[sub] & (1u << i)) {
            for (uint32_t k = p->attachment_start[i]; k < p->attachment_start[i] + p->attachment_count[i]; ++k) {
                p->final_states[k].stages |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                p->final_states[k].access |= VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
            }
        }
    if (d->has_depth) for (uint32_t sub = 0; sub < p->subpass_count; ++sub)
        if (format.subpass_input_masks[sub] & 0x80u) {
            for (uint32_t k = p->attachment_start[d->color_count]; k < p->attachment_start[d->color_count] + p->attachment_count[d->color_count]; ++k) {
                p->final_states[k].stages |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                p->final_states[k].access |= VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT;
            }
        }
    RenderShape shape;
    if (!render_shape_init(&shape, &format, (SampleCount)d->state.samples)) { fail(g, "invalid subpass topology"); goto bad; }
    if (any_resolve && p->subpass_count == 1) shape.subpasses[0].pResolveAttachments = resolves;
    if (p->depth_read_only)
        for (uint32_t sub = 0; sub < shape.subpass_count; ++sub) shape.depth[sub].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    uint32_t view_masks[MAX_SUBPASSES];
    for (uint32_t i = 0; i < shape.subpass_count; ++i) view_masks[i] = format.view_mask;
    VkRenderPassMultiviewCreateInfo multiview = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO,
        .pNext = shape.input_aspect_count ? &shape.input_aspect_info : NULL,
        .subpassCount = shape.subpass_count, .pViewMasks = view_masks};
    VkRenderPassCreateInfo render = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .pNext = format.view_mask ? (void *)&multiview : shape.input_aspect_count ? (void *)&shape.input_aspect_info : NULL,
        .attachmentCount = count, .pAttachments = attachments, .subpassCount = shape.subpass_count, .pSubpasses = shape.subpasses,
        .dependencyCount = shape.dependency_count, .pDependencies = shape.dependencies };
    RpCacheKey rp_key;
    memset(&rp_key, 0, sizeof rp_key);
    rp_key.format = format;
    rp_key.samples = (SampleCount)d->state.samples;
    rp_key.attachment_count = count;
    memcpy(rp_key.attachments, attachments, (size_t)count * sizeof *attachments);
    rp_key.any_resolve = any_resolve ? 1 : 0;
    rp_key.depth_read_only = p->depth_read_only ? 1 : 0;
    VkResult render_result = cached_render_pass(g, &rp_key, &render, &p->render_pass, &p->owns_render_pass);
    if (render_result != VK_SUCCESS) {
        if (render_result != VK_ERROR_FEATURE_NOT_PRESENT) fail(g, "graphics render pass creation failed");
        goto bad;
    }
    if (split_storage) {
        // Preserve the primary attachments at each split, regardless of the
        // user's final discard policy. Resolve attachments are rewritten.
        for (uint32_t i = 0; i < primary_count; ++i) {
            attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            if (i == d->color_count && d->has_depth) attachments[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        memcpy(rp_key.attachments, attachments, (size_t)count * sizeof *attachments);
        render_result = cached_render_pass(g, &rp_key, &render, &p->continuation_pass, &p->owns_continuation_pass);
        if (render_result != VK_SUCCESS) { fail(g, "continuation render pass creation failed"); goto bad; }
    }
    if (!cached_framebuffer(g, p->render_pass, d->width, d->height, count, p->views,
                            &p->framebuffer, &p->owns_framebuffer)) {
        fail(g, "graphics framebuffer creation failed"); goto bad;
    }
    VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = g->command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    if (vkAllocateCommandBuffers(g->device, &alloc, &p->command) != VK_SUCCESS) {
        fail(g, "graphics command allocation failed"); goto bad;
    }
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (vkBeginCommandBuffer(p->command, &begin) != VK_SUCCESS) { fail(g, "graphics command begin failed"); goto bad; }
    async_pass_dependency(g, p->command);
    VkBufferMemoryBarrier2 *graphics_barriers = d->buffer_count ? host_arena_push(&g->frame_arena,
        MAX_BUFFER_USES * BUFFER_SEGMENT_CAPACITY * sizeof *graphics_barriers) : NULL;
    uint32_t graphics_barrier_count = 0;
    if (d->buffer_count && !graphics_barriers) { fail(g, "frame buffer barrier arena exhausted"); goto bad; }
    for (uint32_t i = 0; i < d->buffer_count; ++i) {
        BufferUse use = d->buffers[i];
        BufferSlot *buffer;
        VkPipelineStageFlags2 stage;
        VkAccessFlags2 access;
        VkBufferUsageFlags usage;
        if (use.kind == BUFFER_ACCESS_VERTEX && use.stages == STAGE_VERTEX_INPUT) {
            stage = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT;
            access = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT; usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        } else if (use.kind == BUFFER_ACCESS_INDEX && use.stages == STAGE_VERTEX_INPUT) {
            stage = VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
            access = VK_ACCESS_2_INDEX_READ_BIT; usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        } else if (use.kind == BUFFER_ACCESS_INDIRECT && use.stages == STAGE_INDIRECT) {
            stage = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
            access = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT; usage = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        } else if ((use.kind == BUFFER_ACCESS_UNIFORM || use.kind == BUFFER_ACCESS_SHADER || use.kind == BUFFER_ACCESS_STORAGE) &&
                   (use.stages & (STAGE_VERTEX | STAGE_FRAGMENT)) && !(use.stages & ~(STAGE_VERTEX | STAGE_FRAGMENT | STAGE_COMPUTE))) {
            stage = ((use.stages & STAGE_VERTEX) ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT : 0) |
                    ((use.stages & STAGE_FRAGMENT) ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0);
            access = use.kind == BUFFER_ACCESS_UNIFORM ? VK_ACCESS_2_UNIFORM_READ_BIT :
                     use.kind == BUFFER_ACCESS_STORAGE ?
                        ((use.access != ACC_WRITE ? VK_ACCESS_2_SHADER_STORAGE_READ_BIT : 0) |
                         (use.access != ACC_READ ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : 0)) :
                     VK_ACCESS_2_UNIFORM_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            usage = use.kind == BUFFER_ACCESS_UNIFORM ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT :
                    use.kind == BUFFER_ACCESS_STORAGE ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT :
                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        } else { fail(g, "unsupported graphics buffer use"); goto bad; }
        if ((use.access != ACC_READ && (use.kind != BUFFER_ACCESS_STORAGE ||
             (use.access != ACC_WRITE && use.access != ACC_RW) ||
             ((use.stages & STAGE_VERTEX) && !g->vertex_stores) ||
             ((use.stages & STAGE_FRAGMENT) && !g->fragment_stores))) ||
            !range_slot(g, use.range, &buffer) || !(buffer->usage & usage)) {
            fail(g, "invalid graphics buffer declaration"); goto bad;
        }
        if (use.kind == BUFFER_ACCESS_STORAGE && use.access != ACC_READ) p->graphics_storage_write = true;
        if (use.kind == BUFFER_ACCESS_SHADER) {
            if (!(buffer->usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) access &= ~VK_ACCESS_2_UNIFORM_READ_BIT;
            if (!(buffer->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) access &= ~VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        }
        p->buffer_uses[p->buffer_use_count++] = use;
        graphics_barrier_count += buffer_barriers(buffer, use.range, stage, access, graphics_barriers + graphics_barrier_count);
    }
    VkDependencyInfo dependency = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = barrier_count, .pImageMemoryBarriers = barriers,
        .bufferMemoryBarrierCount = graphics_barrier_count, .pBufferMemoryBarriers = graphics_barriers };
    pipeline_barrier(p->gpu, p->command, &dependency); ++p->barriers;
    if (!prepare_pass_images(p, d)) goto bad;
    uint8_t input_mask = 0;
    for (uint32_t i = 0; i < p->subpass_count; ++i) input_mask |= format.subpass_input_masks[i];
    if (input_mask) {
        if (g->descriptor_layout_count <= 5) { fail(g, "input attachments require additional descriptor sets"); goto bad; }
        VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, MAX_COLOR_ATTACHMENTS + 1};
        VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = MAX_COLOR_ATTACHMENTS + 1, .poolSizeCount = 1, .pPoolSizes = &size };
        if (vkCreateDescriptorPool(g->device, &pool, NULL, &p->input_pool) != VK_SUCCESS) {
            fail(g, "input descriptor pool creation failed"); goto bad;
        }
        for (uint32_t i = 0; i < d->color_count; ++i) if (input_mask & (1u << i)) {
            Image img = d->colors[i].image.image;
            if (!(g->images[img.index].usage & IMG_INPUT_ATTACH) || 5u + i >= g->descriptor_layout_count) {
                fail(g, "input attachment usage or descriptor set unsupported"); goto bad;
            }
            VkDescriptorSet set;
            VkDescriptorSetAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = p->input_pool, .descriptorSetCount = 1, .pSetLayouts = &g->descriptor_layouts[5 + i] };
            if (vkAllocateDescriptorSets(g->device, &allocate, &set) != VK_SUCCESS) { fail(g, "input descriptor allocation failed"); goto bad; }
            VkDescriptorImageInfo info = {.imageView = p->views[i], .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
                .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, .pImageInfo = &info };
            vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
            p->bound_sets[5 + i] = set;
        }
        if (input_mask & 0x80u) {
            ImageSub sub = d->depth.image;
            ImageSlot *image = &g->images[sub.image.index];
            uint32_t set_index = 5 + d->color_count;
            if (!(image->usage & IMG_INPUT_ATTACH) || set_index >= g->descriptor_layout_count) {
                fail(g, "depth input attachment or descriptor set unsupported"); goto bad;
            }
            VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = image->image, .viewType = format.view_mask ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, .format = image_format(image->format),
                .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, sub.mip, 1, sub.layer, view_span} };
            if (vkCreateImageView(g->device, &view, NULL, &p->views[p->view_count]) != VK_SUCCESS) {
                fail(g, "depth input view creation failed"); goto bad;
            }
            VkImageView depth_view = p->views[p->view_count++];
            VkDescriptorSet set;
            VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                .descriptorPool = p->input_pool, .descriptorSetCount = 1, .pSetLayouts = &g->descriptor_layouts[set_index] };
            if (vkAllocateDescriptorSets(g->device, &alloc, &set) != VK_SUCCESS) { fail(g, "depth input descriptor allocation failed"); goto bad; }
            VkDescriptorImageInfo info = {.imageView = depth_view, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
                .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, .pImageInfo = &info };
            vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
            p->bound_sets[set_index] = set;
        }
    }
    if (g->pipeline_stats_pool) {
        vkCmdResetQueryPool(p->command, g->pipeline_stats_pool, 0, 1);
        vkCmdBeginQuery(p->command, g->pipeline_stats_pool, 0, 0);
    }
    VkRenderPassBeginInfo render_begin = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = p->render_pass, .framebuffer = p->framebuffer,
        .renderArea = {{0,0},{d->width,d->height}}, .clearValueCount = count, .pClearValues = clears };
    vkCmdBeginRenderPass(p->command, &render_begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline); ++p->pipeline_binds;
    if (g->bindless) memcpy(p->bound_sets, g->descriptor_sets, sizeof g->descriptor_sets);
    for (uint32_t i = 0; i < g->descriptor_layout_count; ++i) if (p->bound_sets[i])
        vkCmdBindDescriptorSets(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pipeline_layout, i, 1, &p->bound_sets[i], 0, NULL);
    p->viewport = (VkViewport){0, 0, (float)d->width, (float)d->height, 0, 1};
    p->scissor = (VkRect2D){{0, 0}, {d->width, d->height}};
    vkCmdSetViewport(p->command, 0, 1, &p->viewport); vkCmdSetScissor(p->command, 0, 1, &p->scissor);
    g->active_pass = p; return p;
bad:
    discard_graphics_setup(g, p); return NULL;
}
void set_viewport(Pass *p, float x, float y, float width, float height) {
    if (!p || p->failed) return;
    if (!p->graphics || width <= 0 || height <= 0 || x != x || y != y || width != width || height != height ||
        x < 0 || y < 0 || x > (float)p->width || y > (float)p->height ||
        width > (float)p->width - x || height > (float)p->height - y ||
        width > (float)p->gpu->properties.limits.maxViewportDimensions[0] ||
        height > (float)p->gpu->properties.limits.maxViewportDimensions[1] ||
        x + width > p->gpu->properties.limits.viewportBoundsRange[1] ||
        y + height > p->gpu->properties.limits.viewportBoundsRange[1]) {
        fail(p->gpu, "invalid graphics viewport"); p->failed = true; return;
    }
    p->viewport = (VkViewport){x, y, width, height, 0, 1}; vkCmdSetViewport(p->command, 0, 1, &p->viewport);
}
void set_scissor(Pass *p, int32_t x, int32_t y, uint32_t width, uint32_t height) {
    if (!p || p->failed) return;
    if (!p->graphics || x < 0 || y < 0 || (uint32_t)x > p->width || (uint32_t)y > p->height ||
        width > p->width - (uint32_t)x || height > p->height - (uint32_t)y) {
        fail(p->gpu, "invalid graphics scissor"); p->failed = true; return;
    }
    p->scissor = (VkRect2D){{x, y}, {width, height}}; vkCmdSetScissor(p->command, 0, 1, &p->scissor);
}
static bool graphics_command_valid(Pass *p, DataSpan push, bool indexed);
static bool graphics_prepare_draw(Pass *p, DataSpan push);
void draw(Pass *p, DataSpan push, uint32_t vertices, uint32_t instances) {
    if (!p || p->failed || !graphics_command_valid(p, push, false)) return;
    if (p->format.view_mask && instances && (uint64_t)instances - 1 > p->gpu->info.max_multiview_instance_index) {
        fail(p->gpu, "multiview instance count exceeds device limit"); p->failed = true; return;
    }
    if (!graphics_prepare_draw(p, push)) return;
    vkCmdDraw(p->command, vertices, instances, 0, 0); ++p->draws;
}
void set_state(Pass *p, DrawState state) {
    if (!p || p->failed) return;
    VkPipeline pipeline = p->graphics ? find_pipeline_variant(p->gpu, &p->gpu->pipes[p->pipe.index], p->pipe, state, p->format) : VK_NULL_HANDLE;
    if (!pipeline || ((p->depth_read_only || (p->format.depth_read_only_mask & (1u << p->subpass_index))) && state.depth_write)) { fail(p->gpu, "graphics state permutation was not compiled or writes read-only depth"); p->failed = true; return; }
    if (memcmp(&p->state, &state, sizeof state) != 0) {
        vkCmdBindPipeline(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        p->state = state; ++p->pipeline_binds;
    }
}

static bool declared_buffer(Pass *p, Range range, BufferAccessKind kind, BufferSlot **slot_out) {
    BufferSlot *buffer;
    if (!range_slot(p->gpu, range, &buffer)) return false;
    if (p->manual_mode) { *slot_out = buffer; return true; }
    for (uint32_t i = 0; i < p->buffer_use_count; ++i) {
        BufferUse use = p->buffer_uses[i];
        if ((use.kind == kind || (use.kind == BUFFER_ACCESS_SHADER &&
             ((kind == BUFFER_ACCESS_UNIFORM && (buffer->usage & VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) ||
              (kind == BUFFER_ACCESS_STORAGE && (buffer->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))))) && use.range.buffer.index == range.buffer.index &&
            use.range.buffer.gen == range.buffer.gen && range.offset >= use.range.offset &&
            range.offset - use.range.offset <= use.range.size &&
            range.size <= use.range.size - (range.offset - use.range.offset)) {
            *slot_out = buffer; return true;
        }
    }
    fail(p->gpu, "buffer range not declared in pass"); return false;
}

void bind_vertex_buffers(Pass *p, Range positions, Range attributes) {
    if (!p || p->failed) return;
    if (!p->graphics) { fail(p->gpu, "vertex binding requires graphics pass"); p->failed = true; return; }
    Range ranges[MAX_VERTEX_BUFFERS] = {positions, attributes};
    for (uint32_t i = 0; i < MAX_VERTEX_BUFFERS; ++i) {
        if (!HANDLE_VALID(ranges[i].buffer)) continue;
        BufferSlot *buffer;
        if (!declared_buffer(p, ranges[i], BUFFER_ACCESS_VERTEX, &buffer)) { p->failed = true; return; }
        VkDeviceSize offset = ranges[i].offset;
        vkCmdBindVertexBuffers(p->command, i, 1, &buffer->buffer, &offset);
        p->bound_vertex_bindings |= 1u << i;
        p->vertex_ranges[i] = ranges[i];
    }
}

void bind_index_buffer(Pass *p, Range indices, IndexType type) {
    if (!p || p->failed) return;
    BufferSlot *buffer;
    uint64_t align = type == INDEX_U16 ? 2u : 4u;
    if (!p->graphics || (type != INDEX_U16 && type != INDEX_U32) || (indices.offset & (align - 1u)) ||
        !declared_buffer(p, indices, BUFFER_ACCESS_INDEX, &buffer)) {
        fail(p->gpu, "invalid or undeclared index buffer"); p->failed = true; return;
    }
    vkCmdBindIndexBuffer(p->command, buffer->buffer, indices.offset,
                         type == INDEX_U16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    p->index_range = indices; p->index_type = type;
}

static bool graphics_command_valid(Pass *p, DataSpan push, bool indexed) {
    // Active passes hold their pipeline and declared buffers alive; destruction
    // is rejected until end_pass, so no handle revalidation is needed here.
    PipeSlot *pipe = &p->gpu->pipes[p->pipe.index];
    if (!p->graphics || (p->graphics_storage_write && p->draws > p->subpass_first_draw && !p->continuation_pass) ||
        (p->bound_vertex_bindings & pipe->vertex_bindings) != pipe->vertex_bindings ||
        (indexed && !HANDLE_VALID(p->index_range.buffer)) || push.size > MAX_PUSH_CONSTANTS ||
        (push.size & 3u) || (push.size && !push.data)) {
        fail(p->gpu, "invalid graphics command state"); p->failed = true; return false;
    }
    return true;
}

static void graphics_suspend(Pass *p, bool indirect_count) {
    if (indirect_count) ++p->split_stats.indirect_count_splits;
    else ++p->split_stats.storage_splits;
    // Complete later subpasses with no draws so the render pass can end.
    // Their attachment loads are preserved and not repeated by continuation.
    for (uint32_t i = p->subpass_index + 1; i < p->subpass_count; ++i)
        vkCmdNextSubpass(p->command, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdEndRenderPass(p->command);
    VkMemoryBarrier2 barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1, .pMemoryBarriers = &barrier};
    pipeline_barrier(p->gpu, p->command, &dep); ++p->barriers;
}
static void graphics_resume(Pass *p) {
    Gpu *g = p->gpu;
    VkRenderPassBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = p->continuation_pass, .framebuffer = p->framebuffer,
        .renderArea = {{0, 0}, {p->width, p->height}}};
    vkCmdBeginRenderPass(p->command, &begin, VK_SUBPASS_CONTENTS_INLINE);
    // Replay preceding subpasses empty, then restore the current subpass state.
    for (uint32_t i = 0; i < p->subpass_index; ++i)
        vkCmdNextSubpass(p->command, VK_SUBPASS_CONTENTS_INLINE);
    PipeSlot *pipe = &g->pipes[p->pipe.index];
    VkPipeline pipeline = find_pipeline_variant(g, pipe, p->pipe, p->state, p->format);
    vkCmdBindPipeline(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline); ++p->pipeline_binds;
    for (uint32_t i = 0; i < g->descriptor_layout_count; ++i) if (p->bound_sets[i])
        vkCmdBindDescriptorSets(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pipeline_layout, i, 1, &p->bound_sets[i], 0, NULL);
    vkCmdSetViewport(p->command, 0, 1, &p->viewport);
    vkCmdSetScissor(p->command, 0, 1, &p->scissor);
    for (uint32_t i = 0; i < MAX_VERTEX_BUFFERS; ++i) if (p->bound_vertex_bindings & (1u << i)) {
        Range range = p->vertex_ranges[i]; VkBuffer buffer = g->buffers[range.buffer.index].buffer; VkDeviceSize offset = range.offset;
        vkCmdBindVertexBuffers(p->command, i, 1, &buffer, &offset);
    }
    if (HANDLE_VALID(p->index_range.buffer))
        vkCmdBindIndexBuffer(p->command, g->buffers[p->index_range.buffer.index].buffer, p->index_range.offset,
            p->index_type == INDEX_U16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    p->subpass_first_draw = p->draws;
}
static bool graphics_prepare_draw(Pass *p, DataSpan push) {
    Gpu *g = p->gpu;
    if (p->graphics_storage_write && p->draws > p->subpass_first_draw) {
        if (!p->continuation_pass) { fail(g, "storage-write continuation render pass is unavailable"); p->failed = true; return false; }
        graphics_suspend(p, false); graphics_resume(p);
    }
    if (push.size) vkCmdPushConstants(p->command, g->pipeline_layout,
        VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        0, push.size, push.data);
    return true;
}

void draw_indexed(Pass *p, DataSpan push, uint32_t indices, uint32_t instances,
                  uint32_t first_index, int32_t vertex_offset) {
    if (!p || p->failed || !graphics_command_valid(p, push, true)) return;
    if (p->format.view_mask && instances && (uint64_t)instances - 1 > p->gpu->info.max_multiview_instance_index) {
        fail(p->gpu, "multiview instance count exceeds device limit"); p->failed = true; return;
    }
    uint64_t index_size = p->index_type == INDEX_U16 ? 2u : 4u;
    if (((uint64_t)first_index + indices) * index_size > p->index_range.size) {
        fail(p->gpu, "indexed draw exceeds bound index range"); p->failed = true; return;
    }
    if (!graphics_prepare_draw(p, push)) return;
    vkCmdDrawIndexed(p->command, indices, instances, first_index, vertex_offset, 0); ++p->draws;
}

static bool indirect_graphics_valid(Pass *p, DataSpan push, Range range, uint32_t count, uint32_t stride,
                                    bool indexed, BufferSlot **buffer) {
    uint32_t command_size = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
    if (!graphics_command_valid(p, push, indexed)) return false;
    if (!declared_buffer(p, range, BUFFER_ACCESS_INDIRECT, buffer) || (range.offset & 3u) ||
        (stride & 3u) || stride < command_size ||
        (count && ((uint64_t)(count - 1u) * stride + command_size > range.size)) ||
        count > p->gpu->properties.limits.maxDrawIndirectCount) {
        fail(p->gpu, "invalid indirect draw range"); p->failed = true; return false;
    }
    return true;
}

void draw_indirect(Pass *p, DataSpan push, Range range, uint32_t count, uint32_t stride) {
    BufferSlot *buffer;
    if (!p || p->failed || !indirect_graphics_valid(p, push, range, count, stride, false, &buffer)) return;
    if (count > 1 && p->gpu->pipes[p->pipe.index].draw_index) {
        if (p->graphics_storage_write || !p->gpu->multi_draw_indirect) {
            fail(p->gpu, "DrawIndex multi-draw cannot be split"); p->failed = true; return;
        }
        if (!graphics_prepare_draw(p, push)) return;
        vkCmdDrawIndirect(p->command, buffer->buffer, range.offset, count, stride);
        p->draws += count; return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!graphics_prepare_draw(p, push)) return;
        vkCmdDrawIndirect(p->command, buffer->buffer, range.offset + (uint64_t)i * stride, 1, stride);
        ++p->draws;
    }
}
void draw_indexed_indirect(Pass *p, DataSpan push, Range range, uint32_t count, uint32_t stride) {
    BufferSlot *buffer;
    if (!p || p->failed || !indirect_graphics_valid(p, push, range, count, stride, true, &buffer)) return;
    if (count > 1 && p->gpu->pipes[p->pipe.index].draw_index) {
        if (p->graphics_storage_write || !p->gpu->multi_draw_indirect) {
            fail(p->gpu, "DrawIndex multi-draw cannot be split"); p->failed = true; return;
        }
        if (!graphics_prepare_draw(p, push)) return;
        vkCmdDrawIndexedIndirect(p->command, buffer->buffer, range.offset, count, stride);
        p->draws += count; return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!graphics_prepare_draw(p, push)) return;
        vkCmdDrawIndexedIndirect(p->command, buffer->buffer, range.offset + (uint64_t)i * stride, 1, stride);
        ++p->draws;
    }
}
static const uint32_t draw_count_expand_spv[] = {
#include "draw_count_expand_spv.inc"
};
static bool ensure_count_pipeline(Gpu *g) {
    if (g->count_pipeline) return true;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkShaderModule shader = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorSetLayoutBinding binding = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding};
    if (vkCreateDescriptorSetLayout(g->device, &set_info, NULL, &set_layout) != VK_SUCCESS) goto bad;
    VkPushConstantRange push = {.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
    if (vkCreatePipelineLayout(g->device, &layout_info, NULL, &pipeline_layout) != VK_SUCCESS) goto bad;
    VkShaderModuleCreateInfo module_info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof draw_count_expand_spv, .pCode = draw_count_expand_spv};
    if (vkCreateShaderModule(g->device, &module_info, NULL, &shader) != VK_SUCCESS) goto bad;
    VkComputePipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main"}, .layout = pipeline_layout};
    if (vkCreateComputePipelines(g->device, g->pipeline_cache, 1, &info, NULL, &pipeline) != VK_SUCCESS) goto bad;
    vkDestroyShaderModule(g->device, shader, NULL);
    g->count_set_layout = set_layout; g->count_pipeline_layout = pipeline_layout; g->count_pipeline = pipeline;
    return true;
bad:
    if (shader) vkDestroyShaderModule(g->device, shader, NULL);
    if (pipeline) vkDestroyPipeline(g->device, pipeline, NULL);
    if (pipeline_layout) vkDestroyPipelineLayout(g->device, pipeline_layout, NULL);
    if (set_layout) vkDestroyDescriptorSetLayout(g->device, set_layout, NULL);
    fail(g, "indirect-count expansion pipeline creation failed"); return false;
}
static PassScratch *make_count_scratch(Pass *p, uint32_t maximum) {
    Gpu *g = p->gpu;
    uint64_t bytes = ((uint64_t)maximum + 1) * sizeof(uint32_t);
    uint64_t groups = ((uint64_t)maximum + 63) / 64;
    if (maximum == UINT32_MAX || bytes > g->properties.limits.maxStorageBufferRange ||
        groups > g->properties.limits.maxComputeWorkGroupCount[0]) {
        fail(g, "indirect-count expansion exceeds device limits"); return NULL;
    }
    if (!ensure_count_pipeline(g)) return NULL;
    HostArena arena = {0};
    if (!host_arena_create(&arena, sizeof(PassScratch))) { fail(g, "indirect-count scratch arena allocation failed"); return NULL; }
    PassScratch *scratch = host_arena_push(&arena, sizeof *scratch);
    if (!scratch) { host_arena_destroy(&arena); fail(g, "indirect-count scratch allocation failed"); return NULL; }
    scratch->arena = arena;
    VkBufferCreateInfo buffer = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(g->device, &buffer, NULL, &scratch->buffer) != VK_SUCCESS) goto bad;
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(g->device, scratch->buffer, &req);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < g->memory_properties.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) && !(g->memory_properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)) {
            type = i;
            if (g->memory_properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) break;
        }
    if (type == UINT32_MAX) goto bad;
    VkMemoryAllocateInfo memory = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type};
    if (backend_allocate_memory(g, &memory, &scratch->memory) != VK_SUCCESS ||
        vkBindBufferMemory(g->device, scratch->buffer, scratch->memory, 0) != VK_SUCCESS) goto bad;
    VkDescriptorPoolSize size = {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1};
    VkDescriptorPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size};
    if (vkCreateDescriptorPool(g->device, &pool, NULL, &scratch->pool) != VK_SUCCESS) goto bad;
    VkDescriptorSetAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = scratch->pool, .descriptorSetCount = 1, .pSetLayouts = &g->count_set_layout};
    if (vkAllocateDescriptorSets(g->device, &alloc, &scratch->set) != VK_SUCCESS) goto bad;
    VkDescriptorBufferInfo info = {.buffer = scratch->buffer, .offset = 0, .range = bytes};
    VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = scratch->set,
        .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &info};
    vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
    scratch->next = p->scratch; p->scratch = scratch; return scratch;
bad:
    destroy_pass_scratch(g, scratch); fail(g, "indirect-count scratch resource creation failed"); return NULL;
}
static void expand_indirect_count(Pass *p, PassScratch *scratch, BufferSlot *source, Range count, uint32_t maximum) {
    Gpu *g = p->gpu;
    graphics_suspend(p, true);
    VkBufferCopy copy = {.srcOffset = count.offset, .dstOffset = 0, .size = sizeof(uint32_t)};
    vkCmdCopyBuffer(p->command, source->buffer, scratch->buffer, 1, &copy);
    VkBufferMemoryBarrier2 barrier = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = scratch->buffer, .offset = 0, .size = VK_WHOLE_SIZE};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &barrier};
    pipeline_barrier(g, p->command, &dep); ++p->barriers;
    vkCmdBindPipeline(p->command, VK_PIPELINE_BIND_POINT_COMPUTE, g->count_pipeline);
    vkCmdBindDescriptorSets(p->command, VK_PIPELINE_BIND_POINT_COMPUTE, g->count_pipeline_layout, 0, 1, &scratch->set, 0, NULL);
    vkCmdPushConstants(p->command, g->count_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof maximum, &maximum);
    vkCmdDispatch(p->command, (uint32_t)(((uint64_t)maximum + 63) / 64), 1, 1);
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT; barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT; barrier.dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
    pipeline_barrier(g, p->command, &dep); ++p->barriers;
    graphics_resume(p);
}
void draw_indexed_indirect_count(Pass *p, DataSpan push, Range range, Range counts, uint32_t max_count,
                                 uint32_t stride) {
    BufferSlot *buffer, *count_buffer;
    if (!p || p->failed || !indirect_graphics_valid(p, push, range, max_count, stride, true, &buffer)) return;
    if (!p->gpu->info.draw_indirect_count || (max_count > 1 && !p->graphics_storage_write && !p->gpu->multi_draw_indirect) ||
        !declared_buffer(p, counts, BUFFER_ACCESS_INDIRECT, &count_buffer) ||
        (counts.offset & 3u) || counts.size < sizeof(uint32_t)) {
        fail(p->gpu, "indirect-count feature or count buffer unsupported"); p->failed = true; return;
    }
    if (p->graphics_storage_write && max_count > 1) {
        if (p->gpu->pipes[p->pipe.index].draw_index) {
            fail(p->gpu, "DrawIndex indirect-count multi-draw cannot be split"); p->failed = true; return;
        }
        if (!p->continuation_pass) { fail(p->gpu, "indirect-count continuation render pass is unavailable"); p->failed = true; return; }
        PassScratch *scratch = make_count_scratch(p, max_count);
        if (!scratch) { p->failed = true; return; }
        expand_indirect_count(p, scratch, count_buffer, counts, max_count);
        for (uint32_t i = 0; i < max_count; ++i) {
            if (!graphics_prepare_draw(p, push)) return;
            p->gpu->cmd_draw_indexed_indirect_count(p->command, buffer->buffer, range.offset + (uint64_t)i * stride,
                scratch->buffer, ((uint64_t)i + 1) * sizeof(uint32_t), 1, stride);
            ++p->draws;
        }
        return;
    }
    if (!max_count) return;
    if (!graphics_prepare_draw(p, push)) return;
    p->gpu->cmd_draw_indexed_indirect_count(p->command, buffer->buffer, range.offset, count_buffer->buffer,
                                  counts.offset, max_count, stride);
    ++p->draws;
}

static bool resize_frame_images(Gpu *g);
static bool swapchain_release(Gpu *g) {
    if (!wait_and_retire(g)) return false;
    for (uint32_t i = 0; i < 16; ++i) {
        if (g->present_semaphores[i]) vkDestroySemaphore(g->device, g->present_semaphores[i], NULL);
        g->present_semaphores[i] = VK_NULL_HANDLE;
    }
    for (uint32_t i = 0; i < g->swap_count; ++i) {
        Image img = g->swap_images[i];
        ImageSlot *s = &g->images[img.index];
        invalidate_image_caches(g, img.index, img.gen);
        host_arena_destroy(&s->state_arena);
        uint32_t generation = s->generation + 1u;
        if (!generation) generation = 1;
        *s = (ImageSlot){.generation = generation};
        g->swap_images[i] = IMAGE_NIL;
    }
    g->swap_count = 0;
    if (g->swapchain) vkDestroySwapchainKHR(g->device, g->swapchain, NULL);
    g->swapchain = VK_NULL_HANDLE;
    if (g->frame_active) g->profile_depth = 0;
    g->frame_active = false;
    return true;
}

static bool swapchain_create(Gpu *g) {
    VkSurfaceCapabilitiesKHR caps;
    VkBool32 supported = VK_FALSE;
    if (!g->surface || !g->surface_enabled || !g->swapchain_enabled ||
        vkGetPhysicalDeviceSurfaceSupportKHR(g->physical, g->queue_family, g->surface, &supported) != VK_SUCCESS ||
        !supported || vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g->physical, g->surface, &caps) != VK_SUCCESS ||
        !(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        fail(g, "surface or queue does not support presentation"); return false;
    }
    uint32_t count = 0;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(g->physical, g->surface, &count, NULL) != VK_SUCCESS || !count) {
        fail(g, "surface has no formats"); return false;
    }
    size_t mark = g->scratch_arena.head;
    VkSurfaceFormatKHR *formats = host_arena_push(&g->scratch_arena, (size_t)count * sizeof *formats);
    if (!formats || vkGetPhysicalDeviceSurfaceFormatsKHR(g->physical, g->surface, &count, formats) != VK_SUCCESS) {
        host_arena_reset_to(&g->scratch_arena, mark); fail(g, "surface format query failed"); return false;
    }
    VkSurfaceFormatKHR chosen = {0}; Format public_format = FMT_NONE;
    for (uint32_t i = 0; i < count; ++i) {
        Format format = formats[i].format == VK_FORMAT_B8G8R8A8_UNORM ? FMT_BGRA8_UNORM :
            formats[i].format == VK_FORMAT_B8G8R8A8_SRGB ? FMT_BGRA8_SRGB :
            formats[i].format == VK_FORMAT_R8G8B8A8_UNORM ? FMT_RGBA8_UNORM :
            formats[i].format == VK_FORMAT_R8G8B8A8_SRGB ? FMT_RGBA8_SRGB : FMT_NONE;
        if (format != FMT_NONE) { chosen = formats[i]; public_format = format; break; }
    }
    if (count == 1 && formats[0].format == VK_FORMAT_UNDEFINED) {
        chosen = (VkSurfaceFormatKHR){ VK_FORMAT_B8G8R8A8_UNORM, formats[0].colorSpace }; public_format = FMT_BGRA8_UNORM;
    }
    host_arena_reset_to(&g->scratch_arena, mark);
    if (public_format == FMT_NONE) { fail(g, "unsupported swapchain format"); return false; }
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = g->info.width; extent.height = g->info.height;
        if (extent.width < caps.minImageExtent.width) extent.width = caps.minImageExtent.width;
        if (extent.width > caps.maxImageExtent.width) extent.width = caps.maxImageExtent.width;
        if (extent.height < caps.minImageExtent.height) extent.height = caps.minImageExtent.height;
        if (extent.height > caps.maxImageExtent.height) extent.height = caps.maxImageExtent.height;
    }
    if (!extent.width || !extent.height) { fail(g, "surface has zero extent"); return false; }
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!g->vsync) {
        count = 0;
        if (vkGetPhysicalDeviceSurfacePresentModesKHR(g->physical, g->surface, &count, NULL) == VK_SUCCESS && count) {
            VkPresentModeKHR *modes = host_arena_push(&g->scratch_arena, (size_t)count * sizeof *modes);
            if (modes && vkGetPhysicalDeviceSurfacePresentModesKHR(g->physical, g->surface, &count, modes) == VK_SUCCESS)
                for (uint32_t i = 0; i < count; ++i) if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) { mode = modes[i]; break; }
            host_arena_reset_to(&g->scratch_arena, mark);
        }
    }
    uint32_t desired = caps.minImageCount + 1;
    if (caps.maxImageCount && desired > caps.maxImageCount) desired = caps.maxImageCount;
    if (desired > 16) { fail(g, "swapchain image count exceeds limit"); return false; }
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) {
        uint32_t bits = caps.supportedCompositeAlpha;
        alpha = (VkCompositeAlphaFlagBitsKHR)(bits & (~bits + 1u));
    }
    VkSurfaceTransformFlagBitsKHR transform = (!g->pre_rotate && (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR))
        ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        (caps.supportedUsageFlags & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    if (!swapchain_release(g)) return false;
    VkSwapchainCreateInfoKHR create = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = g->surface, .minImageCount = desired, .imageFormat = chosen.format, .imageColorSpace = chosen.colorSpace,
        .imageExtent = extent, .imageArrayLayers = 1, .imageUsage = usage, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = transform, .compositeAlpha = alpha, .presentMode = mode, .clipped = VK_TRUE };
    if (vkCreateSwapchainKHR(g->device, &create, NULL, &g->swapchain) != VK_SUCCESS) {
        fail(g, "swapchain creation failed"); return false;
    }
    VkImage images[16]; count = 16;
    if (vkGetSwapchainImagesKHR(g->device, g->swapchain, &count, images) != VK_SUCCESS || !count || count > 16) {
        fail(g, "swapchain image query failed"); swapchain_release(g); return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t index;
        for (index = 1; index < IMAGE_CAPACITY && g->images[index].image; ++index) {}
        if (index == IMAGE_CAPACITY) { fail(g, "swapchain image slots exhausted"); swapchain_release(g); return false; }
        ImageSlot *slot_image = &g->images[index];
        if (!host_arena_create(&slot_image->state_arena, sizeof(ImageState)) ||
            !(slot_image->states = host_arena_push(&slot_image->state_arena, sizeof(ImageState)))) {
            host_arena_destroy(&slot_image->state_arena); fail(g, "swapchain state allocation failed"); swapchain_release(g); return false;
        }
        if (!slot_image->generation) slot_image->generation = 1;
        slot_image->image = images[i]; slot_image->swapchain_image = true;
        slot_image->width = extent.width; slot_image->height = extent.height; slot_image->depth = 1;
        slot_image->layers = 1; slot_image->mips = 1; slot_image->format = public_format; slot_image->samples = SC_1;
        slot_image->usage = IMG_ATTACH | ((usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ? IMG_XFER_SRC : 0) |
            ((usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ? IMG_XFER_DST : 0);
        g->swap_images[g->swap_count++] = (Image){index, slot_image->generation};
    }
    if (g->async_frames) {
        VkSemaphoreCreateInfo semaphore = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t i = 0; i < g->swap_count; ++i)
            if (vkCreateSemaphore(g->device, &semaphore, NULL, &g->present_semaphores[i]) != VK_SUCCESS) {
                fail(g, "per-image presentation semaphore creation failed"); swapchain_release(g); return false;
            }
    }
    if (!g->image_available || !g->render_complete) {
        VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if ((!g->image_available && vkCreateSemaphore(g->device, &sem, NULL, &g->image_available) != VK_SUCCESS) ||
            (!g->render_complete && vkCreateSemaphore(g->device, &sem, NULL, &g->render_complete) != VK_SUCCESS)) {
            fail(g, "presentation semaphore creation failed"); swapchain_release(g); return false;
        }
    }
    g->info.width = extent.width; g->info.height = extent.height; g->swap_transform = transform;
    if (!resize_frame_images(g)) { swapchain_release(g); return false; }
    return true;
}

bool gpu_set_surface(Gpu *g, VkSurfaceKHR surface) {
    if (!g || !surface || g->active_pass || g->upload_open || g->frame_active) {
        fail(g, "cannot set surface during an active scope"); return false;
    }
    if (!swapchain_release(g)) return false;
    g->surface = surface;
    return swapchain_create(g);
}
void gpu_suspend(Gpu *g) {
    if (!g || g->active_pass || g->upload_open) { fail(g, "cannot suspend during an active scope"); return; }
    if (swapchain_release(g)) g->surface = VK_NULL_HANDLE;
}
bool gpu_resume(Gpu *g, VkSurfaceKHR surface, uint32_t width, uint32_t height) {
    if (!g || !width || !height) { fail(g, "invalid resume dimensions"); return false; }
    g->info.width = width; g->info.height = height; return gpu_set_surface(g, surface);
}
bool gpu_resize(Gpu *g, uint32_t width, uint32_t height) {
    if (!g || !width || !height || g->active_pass || g->upload_open || g->frame_active) {
        fail(g, "invalid resize or active scope"); return false;
    }
    g->info.width = width; g->info.height = height;
    if (g->surface) return swapchain_create(g);
    if (!wait_and_retire(g)) return false;
    return resize_frame_images(g);
}
bool frame_begin(Gpu *g) {
    if (!g || !g->swapchain || g->frame_active || g->active_pass || g->upload_open || g->profile_depth) {
        fail(g, "frame requires an available swapchain and no active scope"); return false;
    }
    WaitStats before = g->stats.waits;
    if (g->async_frames) {
        g->frame_slot = g->next_frame_slot;
        FrameSlot *frame = &g->frames[g->frame_slot];
        if (frame->submitted) {
            ++g->stats.waits.frame_fence_calls;
            if (vkWaitForFences(g->device, 1, &frame->fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
                fail(g, "frame fence wait failed"); return false;
            }
        }
        retire_frame(g, frame); frame->submitted = false;
        g->arena_buffers[ARENA_TRANSIENT] = frame->transient;
    }
    VkSemaphore acquire = g->async_frames ? g->frames[g->frame_slot].acquire : g->image_available;
    ++g->stats.waits.acquire_calls;
    VkResult result = vkAcquireNextImageKHR(g->device, g->swapchain, UINT64_MAX,
                                             acquire, VK_NULL_HANDLE, &g->swap_index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        if (!swapchain_create(g)) return false;
        ++g->stats.waits.acquire_calls;
        result = vkAcquireNextImageKHR(g->device, g->swapchain, UINT64_MAX, acquire,
                                       VK_NULL_HANDLE, &g->swap_index);
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) { fail(g, "swapchain image acquire failed"); return false; }
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo wait = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1,
                          .pWaitSemaphores = &acquire, .pWaitDstStageMask = &stage };
    VkResult wait_result = vkQueueSubmit(g->queue, 1, &wait, VK_NULL_HANDLE);
    if (wait_result == VK_SUCCESS && !g->async_frames) {
        ++g->stats.waits.queue_idle_calls; wait_result = vkQueueWaitIdle(g->queue);
    }
    if (wait_result != VK_SUCCESS) {
        fail(g, "swapchain acquisition wait failed"); swapchain_release(g); return false;
    }
    WaitStats after = g->stats.waits;
    g->stats = (FrameStats){0};
    g->stats.waits = (WaitStats){
        .device_idle_calls = after.device_idle_calls - before.device_idle_calls,
        .queue_idle_calls = after.queue_idle_calls - before.queue_idle_calls,
        .frame_fence_calls = after.frame_fence_calls - before.frame_fence_calls,
        .query_wait_calls = after.query_wait_calls - before.query_wait_calls,
        .acquire_calls = after.acquire_calls - before.acquire_calls,
        .present_calls = after.present_calls - before.present_calls,
    };
    g->stats.pipeline_stats_valid = g->pipeline_stats_pool != VK_NULL_HANDLE;
    g->profile_depth = 0; g->frame_start = mu_time_now(); g->frame_active = true;
    g->standalone_query_ready = false; g->profile_started = 0;
    if (g->async_frames) {
        FrameSlot *frame = &g->frames[g->frame_slot];
        frame->profile_started = frame->profile_closed = frame->profile_cpu_closed = 0;
        frame->profile = (GpuProfileResult){0};
    }
    if (HANDLE_VALID(g->arena_buffers[ARENA_TRANSIENT])) {
        Buffer *handle = &g->arena_buffers[ARENA_TRANSIENT]; BufferSlot *buffer = &g->buffers[handle->index];
        ++buffer->generation; if (!buffer->generation) buffer->generation = 1;
        handle->gen = buffer->generation;
        if (g->async_frames) g->frames[g->frame_slot].transient = *handle;
    }
    g->arena_counters[ARENA_TRANSIENT].used = 0;
    g->arena_counters[ARENA_TRANSIENT].allocations = 0;
    if (g->timestamp_pool) {
        uint32_t base = g->async_frames ? (g->frame_slot + 1u) * PROFILE_QUERIES : 0;
        VkCommandBuffer timestamp = transfer_begin(g);
        if (!timestamp) { (void)swapchain_release(g); return false; }
        vkCmdResetQueryPool(timestamp, g->timestamp_pool, base, PROFILE_QUERIES);
        vkCmdWriteTimestamp(timestamp, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g->timestamp_pool, base);
        if (!profile_submit(g, timestamp)) { (void)swapchain_release(g); return false; }
    }
    g->stats.frame_id = ++g->next_frame_id;
    return true;
}
Image frame_image(Gpu *g) {
    if (!g || !g->frame_active || g->swap_index >= g->swap_count) { fail(g, "no acquired frame image"); return IMAGE_NIL; }
    return g->swap_images[g->swap_index];
}
void frame_end(Gpu *g) {
    if (!g || !g->frame_active || g->active_pass || g->upload_open) { fail(g, "cannot present an inactive or open frame"); return; }
    Image img = g->swap_images[g->swap_index]; ImageSlot *image = &g->images[img.index]; ImageState *state = image->states;
    VkCommandBuffer command = transfer_begin(g);
    if (!command) { if (g->async_frames) swapchain_release(g); else g->frame_active = false; return; }
    if (state->layout != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
        VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = state->stages, .srcAccessMask = state->access,
            .dstStageMask = VK_PIPELINE_STAGE_2_NONE, .dstAccessMask = VK_ACCESS_2_NONE,
            .oldLayout = state->layout, .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1} };
        VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier };
        pipeline_barrier(g, command, &dep); ++g->stats.barriers_emitted;
    }
    if (g->timestamp_pool) {
        uint32_t base = g->async_frames ? (g->frame_slot + 1u) * PROFILE_QUERIES : 0;
        vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g->timestamp_pool, base + 1);
    }
    VkResult result = vkEndCommandBuffer(command);
    if (g->async_frames) {
        FrameSlot *frame = &g->frames[g->frame_slot];
        VkSemaphore complete = g->present_semaphores[g->swap_index];
        if (result == VK_SUCCESS) result = vkResetFences(g->device, 1, &frame->fence);
        if (result == VK_SUCCESS) {
            VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
                .pCommandBuffers = &command, .signalSemaphoreCount = 1, .pSignalSemaphores = &complete};
            result = vkQueueSubmit(g->queue, 1, &submit, frame->fence);
        }
        if (result != VK_SUCCESS) {
            (void)wait_and_retire(g);
            vkFreeCommandBuffers(g->device, g->command_pool, 1, &command);
            fail(g, "frame submission failed"); swapchain_release(g); return;
        }
        frame->submitted = true; frame->final_command = command;
        state->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        state->stages = VK_PIPELINE_STAGE_2_NONE; state->access = VK_ACCESS_2_NONE;
        VkPresentInfoKHR present = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .waitSemaphoreCount = 1, .pWaitSemaphores = &complete, .swapchainCount = 1,
            .pSwapchains = &g->swapchain, .pImageIndices = &g->swap_index};
        ++g->stats.waits.present_calls;
        result = vkQueuePresentKHR(g->queue, &present);
        g->frame_active = false; g->next_frame_slot = (g->frame_slot + 1) % FRAMES_IN_FLIGHT;
        g->stats.frame_cpu_ms = (float)((mu_time_now() - g->frame_start) * (1000.0 / mu_time_freq()));
        if (g->timestamp_pool) {
            GpuProfileResult *profile = &frame->profile;
            profile->frame_id = g->stats.frame_id; profile->frame_cpu_ms = g->stats.frame_cpu_ms;
            profile->scope_count = g->stats.scope_count;
            for (uint32_t i = 0; i < profile->scope_count; ++i) {
                snprintf(profile->scopes[i].name, sizeof profile->scopes[i].name, "%s", g->profile_names[i]);
                profile->scopes[i].cpu_ms = g->stats.scopes[i].cpu_ms;
                profile->scopes[i].cpu_valid = (frame->profile_cpu_closed & (UINT64_C(1) << i)) != 0;
            }
            frame->profile_pending = true;
        }
        if (g->profile_depth) { fail(g, "unclosed profile scope"); g->profile_depth = 0; }
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) (void)swapchain_create(g);
        else if (result != VK_SUCCESS) { fail(g, "presentation failed"); swapchain_release(g); }
        return;
    }
    if (result == VK_SUCCESS) {
        VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command,
                                .signalSemaphoreCount = 1, .pSignalSemaphores = &g->render_complete };
        result = vkQueueSubmit(g->queue, 1, &submit, VK_NULL_HANDLE);
    }
    if (result == VK_SUCCESS) {
        VkPresentInfoKHR present = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
            .pWaitSemaphores = &g->render_complete, .swapchainCount = 1, .pSwapchains = &g->swapchain, .pImageIndices = &g->swap_index };
        ++g->stats.waits.present_calls;
        result = vkQueuePresentKHR(g->queue, &present);
    }
    ++g->stats.waits.queue_idle_calls;
    vkQueueWaitIdle(g->queue);
    vkFreeCommandBuffers(g->device, g->command_pool, 1, &command);
    state->layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; state->stages = VK_PIPELINE_STAGE_2_NONE; state->access = VK_ACCESS_2_NONE;
    g->frame_active = false;
    g->stats.frame_cpu_ms = (float)((mu_time_now() - g->frame_start) * (1000.0 / mu_time_freq()));
    if (g->timestamp_pool && result == VK_SUCCESS) {
        uint64_t values[2];
        ++g->stats.waits.query_wait_calls;
        if (vkGetQueryPoolResults(g->device, g->timestamp_pool, 0, 2, sizeof values, values, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
            uint64_t mask = g->timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << g->timestamp_bits) - 1;
            g->stats.frame_gpu_ms = (float)(((values[1] - values[0]) & mask) * g->properties.limits.timestampPeriod / 1000000.0);
            g->stats.frame_gpu_valid = true;
        }
    }
    if (g->profile_depth) { fail(g, "unclosed profile scope"); g->profile_depth = 0; }
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) (void)swapchain_create(g);
    else if (result != VK_SUCCESS) fail(g, "presentation failed");
}
Format frame_format(const Gpu *g) {
    if (!g || !g->swap_count) return FMT_NONE;
    return g->images[g->swap_images[0].index].format;
}
SurfaceTransform frame_transform(const Gpu *g) {
    if (!g) return TRANSFORM_IDENTITY;
    switch (g->swap_transform) {
    case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: return TRANSFORM_ROTATE_90;
    case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: return TRANSFORM_ROTATE_180;
    case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: return TRANSFORM_ROTATE_270;
    default: return TRANSFORM_IDENTITY;
    }
}
void frame_pre_rotation_matrix(const Gpu *g, float out[16]) {
    if (!out) return;
    memset(out, 0, 16 * sizeof(float)); out[10] = 1.0f; out[15] = 1.0f;
    switch (frame_transform(g)) {
    case TRANSFORM_ROTATE_90: out[1] = 1.0f; out[4] = -1.0f; break;
    case TRANSFORM_ROTATE_180: out[0] = -1.0f; out[5] = -1.0f; break;
    case TRANSFORM_ROTATE_270: out[1] = -1.0f; out[4] = 1.0f; break;
    default: out[0] = 1.0f; out[5] = 1.0f; break;
    }
}

static uint32_t descriptor_image(Gpu *g, ImageSub sub, bool storage) {
    if (!g || !g->bindless || !sub.image.index || sub.image.index >= IMAGE_CAPACITY) {
        fail(g, "bindless image requires an idle descriptor-indexing device"); return 0;
    }
    ImageSlot *image = &g->images[sub.image.index];
    uint32_t mips = sub.mip_count ? sub.mip_count : 1, layers = sub.layer_count ? sub.layer_count : 1;
    if (!image->image || image->generation != sub.image.gen ||
        !(image->usage & (storage ? IMG_STORAGE : IMG_SAMPLED)) ||
        sub.mip >= image->mips || mips > image->mips - sub.mip ||
        sub.layer >= image->layers || layers > image->layers - sub.layer ||
        (storage && (mips != 1 || depth_format(image->format))) ||
        (sub.stencil_only && image->format != FMT_D24S8)) {
        fail(g, "invalid bindless image subresource"); return 0;
    }
    DescriptorImage *descriptors = storage ? g->storage_descriptors : g->sampled_descriptors;
    uint32_t capacity = storage ? g->storage_capacity : g->sampled_capacity;
    sub.mip_count = (uint16_t)mips; sub.layer_count = (uint16_t)layers;
    uint32_t available = 0;
    for (uint32_t i = 1; i < capacity; ++i) {
        DescriptorImage *d = &descriptors[i];
        if (!d->view) { if (!available) available = i; continue; }
        ImageSub x = d->sub;
        if (x.image.index == sub.image.index && x.image.gen == sub.image.gen && x.mip == sub.mip &&
            x.mip_count == sub.mip_count && x.layer == sub.layer && x.layer_count == sub.layer_count &&
            x.stencil_only == sub.stencil_only) return i;
    }
    if (!available) { fail(g, "bindless image descriptor capacity exceeded"); return 0; }
    if (g->active_pass || g->upload_open) { fail(g, "create subresource descriptors outside an active scope"); return 0; }
    if (g->async_frames && !wait_and_retire(g)) return 0;
    VkImageAspectFlags aspect = depth_format(image->format) ?
        (sub.stencil_only ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageViewCreateInfo create = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image->image, .viewType = image->depth > 1 ? VK_IMAGE_VIEW_TYPE_3D :
            layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
        .format = image_format(image->format), .subresourceRange = {aspect, sub.mip, mips, sub.layer, layers} };
    VkImageView view;
    if (vkCreateImageView(g->device, &create, NULL, &view) != VK_SUCCESS) { fail(g, "descriptor image view creation failed"); return 0; }
    VkDescriptorImageInfo info = { .imageView = view, .imageLayout = storage ? VK_IMAGE_LAYOUT_GENERAL :
        (depth_format(image->format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = g->descriptor_sets[storage ? 2 : 0], .dstBinding = 0, .dstArrayElement = available, .descriptorCount = 1,
        .descriptorType = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &info };
    vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
    descriptors[available] = (DescriptorImage){view, sub}; return available;
}
uint32_t image_sub_sampled_id(Gpu *g, ImageSub sub) { return descriptor_image(g, sub, false); }
uint32_t image_sub_storage_id(Gpu *g, ImageSub sub) { return descriptor_image(g, sub, true); }
uint32_t image_sampled_id(const Gpu *g, Image img) {
    if (!g || !img.index || img.index >= IMAGE_CAPACITY || !g->images[img.index].image ||
        g->images[img.index].generation != img.gen) return 0;
    const ImageSlot *s = &g->images[img.index];
    if (s->mips > UINT16_MAX || s->layers > UINT16_MAX) return 0;
    ImageSub sub = {.image = img, .mip_count = (uint16_t)s->mips, .layer_count = (uint16_t)s->layers};
    return descriptor_image((Gpu *)g, sub, false);
}
uint32_t image_storage_id(const Gpu *g, Image img) {
    if (!g || !img.index || img.index >= IMAGE_CAPACITY || !g->images[img.index].image ||
        g->images[img.index].generation != img.gen || g->images[img.index].layers > UINT16_MAX) return 0;
    ImageSub sub = {.image = img, .mip_count = 1, .layer_count = (uint16_t)g->images[img.index].layers};
    return descriptor_image((Gpu *)g, sub, true);
}
uint32_t sampler_id(const Gpu *gpu, Sampler sampler) {
    Gpu *g = (Gpu *)gpu;
    if (!g || !g->bindless || !sampler.index ||
        sampler.index >= SAMPLER_CAPACITY || !g->samplers[sampler.index].sampler ||
        g->samplers[sampler.index].generation != sampler.gen) { fail(g, "invalid bindless sampler"); return 0; }
    SamplerSlot *slot_sampler = &g->samplers[sampler.index];
    if (slot_sampler->descriptor_id) return slot_sampler->descriptor_id;
    if (g->active_pass || g->upload_open) { fail(g, "create sampler descriptors outside an active scope"); return 0; }
    if (g->async_frames && !wait_and_retire(g)) return 0;
    uint32_t id;
    for (id = 1; id < g->sampler_capacity && g->sampler_descriptors[id]; ++id) {}
    if (id == g->sampler_capacity) { fail(g, "bindless sampler capacity exceeded"); return 0; }
    VkDescriptorImageInfo info = {.sampler = slot_sampler->sampler};
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = g->descriptor_sets[1], .dstBinding = 0, .dstArrayElement = id, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &info };
    vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
    g->sampler_descriptors[id] = sampler.index; slot_sampler->descriptor_id = id; return id;
}

static bool prepare_pass_images(Pass *p, const PassDesc *desc) {
    Gpu *g = p->gpu;
    if (!desc->image_count) return true;
    const char *pass = desc->name ? desc->name : "unnamed";
    VkImageMemoryBarrier2 *barriers = host_arena_push(&g->frame_arena, 256 * sizeof *barriers);
    if (!barriers) { fail(g, "pass '%s': image barrier capacity exhausted", pass); return false; }
    uint32_t n = 0;
    for (uint32_t i = 0; i < desc->image_count; ++i) {
        ImageUse use = desc->images[i]; ImageSub sub = use.image;
        if (use.type == IMAGE_INPUT_ATTACH) {
            bool found = false;
            if (p->graphics && use.access == ACC_READ && use.stages == STAGE_FRAGMENT &&
                sub.mip_count <= 1 && !sub.stencil_only &&
                (!p->format.view_mask ? sub.layer_count <= 1 : true)) {
                for (uint32_t a = 0; a < desc->color_count; ++a) {
                    ImageSub attachment = desc->colors[a].image;
                    if (attachment.image.index != sub.image.index || attachment.image.gen != sub.image.gen ||
                        attachment.mip != sub.mip || attachment.layer != sub.layer) continue;
                    for (uint32_t sp = 0; sp < p->subpass_count; ++sp)
                        if (p->format.subpass_input_masks[sp] & (1u << a)) found = true;
                }
                if (desc->has_depth) {
                    ImageSub attachment = desc->depth.image;
                    if (attachment.image.index == sub.image.index && attachment.image.gen == sub.image.gen &&
                        attachment.mip == sub.mip && attachment.layer == sub.layer)
                        for (uint32_t sp = 0; sp < p->subpass_count; ++sp)
                            if (p->format.subpass_input_masks[sp] & 0x80u) found = true;
                }
            }
            if (!found) {
                fail(g, "pass '%s' image[%u] '%s': input image must match an input in the subpass topology",
                     pass, i, image_label(g, sub));
                return false;
            }
            continue;
        }
        if (!sub.image.index || sub.image.index >= IMAGE_CAPACITY) {
            fail(g, "pass '%s' image[%u]: invalid handle {index %u, gen %u} (nil or out of range)",
                 pass, i, sub.image.index, sub.image.gen);
            return false;
        }
        ImageSlot *image = &g->images[sub.image.index];
        uint32_t mips = sub.mip_count ? sub.mip_count : 1, layers = sub.layer_count ? sub.layer_count : 1;
        StageFlags allowed = p->graphics ? (STAGE_VERTEX | STAGE_FRAGMENT) : STAGE_COMPUTE;
        StageFlags effective = use.stages & allowed;
        if (!image->image || image->generation != sub.image.gen || !effective ||
            (use.stages & ~(STAGE_VERTEX | STAGE_FRAGMENT | STAGE_COMPUTE)) ||
            (use.type != IMAGE_SAMPLED && use.type != IMAGE_STORAGE) ||
            use.access < ACC_READ || use.access > ACC_RW || (use.type == IMAGE_SAMPLED && use.access != ACC_READ) ||
            !(image->usage & (use.type == IMAGE_SAMPLED ? IMG_SAMPLED : IMG_STORAGE)) ||
            (use.type == IMAGE_STORAGE && depth_format(image->format)) || sub.stencil_only ||
            sub.mip >= image->mips || mips > image->mips - sub.mip ||
            sub.layer >= image->layers || layers > image->layers - sub.layer ||
            (uint64_t)mips * layers > 256 - p->tracked_count) {
            fail(g, "pass '%s' image[%u] '%s': unsupported use (type %d, access %d, mips %u, layers %u)",
                 pass, i, image_label(g, sub), (int)use.type, (int)use.access, mips, layers);
            return false;
        }
        VkPipelineStageFlags2 stage = ((effective & STAGE_VERTEX) ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT : 0) |
            ((effective & STAGE_FRAGMENT) ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : 0) |
            ((effective & STAGE_COMPUTE) ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0);
        VkAccessFlags2 access = use.type == IMAGE_SAMPLED ? VK_ACCESS_2_SHADER_SAMPLED_READ_BIT :
            ((use.access != ACC_WRITE ? VK_ACCESS_2_SHADER_STORAGE_READ_BIT : 0) |
             (use.access != ACC_READ ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : 0));
        VkImageLayout layout = use.type == IMAGE_STORAGE ? VK_IMAGE_LAYOUT_GENERAL :
            (depth_format(image->format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        VkImageAspectFlags aspect = depth_format(image->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        if (image->format == FMT_D24S8) aspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
        for (uint32_t l = 0; l < layers; ++l) for (uint32_t m = 0; m < mips; ++m) {
            ImageState *state = &image->states[(size_t)(sub.layer + l) * image->mips + sub.mip + m];
            bool already_read_only_depth = false;
            for (uint32_t j = 0; j < p->tracked_count; ++j) if (p->tracked_states[j] == state) {
                if (p->graphics && p->depth_read_only &&
                    j >= p->attachment_start[desc->color_count] &&
                    j < p->attachment_start[desc->color_count] + p->attachment_count[desc->color_count] &&
                    use.type == IMAGE_SAMPLED && use.access == ACC_READ && mips == 1) {
                    if (!p->final_states[j].defined) {
                        fail(g, "pass '%s' '%s': reading undefined depth layer", pass,
                             image_label(g, sub));
                        return false;
                    }
                    already_read_only_depth = true; break;
                }
                fail(g, "pass '%s' '%s': overlapping image uses (mip %u, layer %u)",
                     pass, image_label(g, sub), sub.mip + m, sub.layer + l);
                return false;
            }
            if (already_read_only_depth) continue;
            if (use.access != ACC_WRITE && !state->defined) {
                fail(g, "pass '%s' '%s': reading undefined content (mip %u, layer %u)",
                     pass, image_label(g, sub), sub.mip + m, sub.layer + l);
                return false;
            }
            barriers[n++] = (VkImageMemoryBarrier2){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = state->stages, .srcAccessMask = state->access,
                .dstStageMask = stage, .dstAccessMask = access, .oldLayout = state->layout, .newLayout = layout,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image->image, .subresourceRange = {aspect, sub.mip + m, 1, sub.layer + l, 1} };
            p->tracked_states[p->tracked_count] = state;
            p->final_states[p->tracked_count++] = (ImageState){ layout, stage, access, state->defined };
        }
        if (p->graphics && use.type == IMAGE_STORAGE && use.access != ACC_READ) {
            if (((effective & STAGE_VERTEX) && !g->vertex_stores) || ((effective & STAGE_FRAGMENT) && !g->fragment_stores)) {
                fail(g, "pass '%s' '%s': graphics storage writes unsupported by device",
                     pass, image_label(g, sub));
                return false;
            }
            p->graphics_storage_write = true;
        }
        p->image_uses[p->image_use_count++] = use;
    }
    VkDependencyInfo dependency = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = n, .pImageMemoryBarriers = barriers };
    pipeline_barrier(p->gpu, p->command, &dependency); ++p->barriers; return true;
}

void profile_begin(Gpu *g, const char *name) {
    if (!g || !name || g->active_pass || g->upload_open || g->profile_depth == MAX_PROFILE_SCOPES ||
        g->stats.scope_count == MAX_PROFILE_SCOPES) { fail(g, "invalid profile scope"); return; }
    uint32_t index = g->stats.scope_count++;
    snprintf(g->profile_names[index], sizeof g->profile_names[index], "%s", name);
    g->stats.scopes[index].name = g->profile_names[index];
    g->profile_start[index] = mu_time_now(); g->profile_stack[g->profile_depth++] = index;
    if (g->timestamp_pool) {
        bool async = g->async_frames && g->frame_active;
        uint32_t base = async ? (g->frame_slot + 1u) * PROFILE_QUERIES : 0;
        VkCommandBuffer command = transfer_begin(g);
        if (!command) return;
        if (!g->frame_active && !g->standalone_query_ready)
            vkCmdResetQueryPool(command, g->timestamp_pool, base, PROFILE_QUERIES);
        vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g->timestamp_pool, base + 2 + 2 * index);
        if (profile_submit(g, command)) {
            if (async) g->frames[g->frame_slot].profile_started |= UINT64_C(1) << index;
            else {
                g->profile_started |= UINT64_C(1) << index;
                if (!g->frame_active) g->standalone_query_ready = true;
            }
        }
    }
}
void profile_end(Gpu *g) {
    if (!g || !g->profile_depth || g->active_pass || g->upload_open) { fail(g, "profile scope mismatch"); return; }
    uint32_t index = g->profile_stack[--g->profile_depth];
    if (g->timestamp_pool) {
        bool async = g->async_frames && g->frame_active;
        uint32_t base = async ? (g->frame_slot + 1u) * PROFILE_QUERIES : 0;
        VkCommandBuffer command = transfer_begin(g);
        if (command) {
            vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g->timestamp_pool, base + 3 + 2 * index);
            if (profile_submit(g, command)) {
                if (async) g->frames[g->frame_slot].profile_closed |= UINT64_C(1) << index;
                else if (g->profile_started & (UINT64_C(1) << index)) {
                    uint64_t values[2];
                    ++g->stats.waits.query_wait_calls;
                    if (vkGetQueryPoolResults(g->device, g->timestamp_pool, base + 2 + 2 * index, 2, sizeof values, values,
                        sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
                        uint64_t mask = g->timestamp_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << g->timestamp_bits) - 1;
                        g->stats.scopes[index].gpu_ms = (float)(((values[1] - values[0]) & mask) *
                            g->properties.limits.timestampPeriod / 1000000.0);
                        g->stats.scopes[index].gpu_valid = true;
                    }
                }
            }
        }
    }
    g->stats.scopes[index].cpu_ms = (float)((mu_time_now() - g->profile_start[index]) * (1000.0 / mu_time_freq()));
    if (g->async_frames && g->frame_active) g->frames[g->frame_slot].profile_cpu_closed |= UINT64_C(1) << index;
}

static bool resize_frame_images(Gpu *g) {
    typedef struct ReplacementView { DescriptorImage *descriptor; VkImageView view; bool storage; uint32_t id; } ReplacementView;
    for (uint32_t i = 1; i < IMAGE_CAPACITY; ++i) {
        ImageSlot *old = &g->images[i];
        if (!old->image || !old->frame_sized || old->swapchain_image) continue;
        uint32_t width = old->desc.width ? old->desc.width : g->info.width >> old->desc.frame_shift;
        uint32_t height = old->desc.height ? old->desc.height : g->info.height >> old->desc.frame_shift;
        if (!width) width = 1;
        if (!height) height = 1;
        if (old->width == width && old->height == height) continue;
        g->resizing_images = true;
        Image replacement = image_create(g, &old->desc);
        g->resizing_images = false;
        if (!HANDLE_VALID(replacement)) return false;
        ImageSlot *fresh = &g->images[replacement.index];
        size_t mark = g->scratch_arena.head;
        size_t cap = (size_t)g->sampled_capacity + g->storage_capacity;
        ReplacementView *views = cap ? host_arena_push(&g->scratch_arena, cap * sizeof *views) : NULL;
        if (cap && !views) { image_destroy(g, replacement); fail(g, "resize view arena exhausted"); return false; }
        uint32_t count = 0; bool ok = true;
        for (uint32_t kind = 0; kind < 2 && ok; ++kind) {
            DescriptorImage *table = kind ? g->storage_descriptors : g->sampled_descriptors;
            uint32_t capacity = kind ? g->storage_capacity : g->sampled_capacity;
            for (uint32_t id = 1; id < capacity; ++id) {
                DescriptorImage *d = &table[id]; ImageSub sub = d->sub;
                if (!d->view || sub.image.index != i || sub.image.gen != old->generation) continue;
                VkImageAspectFlags aspect = depth_format(fresh->format) ?
                    (sub.stencil_only ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
                VkImageViewCreateInfo create = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = fresh->image,
                    .viewType = fresh->depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : sub.layer_count > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                    .format = image_format(fresh->format), .subresourceRange = {aspect, sub.mip, sub.mip_count, sub.layer, sub.layer_count} };
                VkImageView view;
                if (vkCreateImageView(g->device, &create, NULL, &view) != VK_SUCCESS) { ok = false; break; }
                views[count++] = (ReplacementView){d, view, kind != 0, id};
            }
        }
        if (!ok) {
            for (uint32_t k = 0; k < count; ++k) vkDestroyImageView(g->device, views[k].view, NULL);
            host_arena_reset_to(&g->scratch_arena, mark); image_destroy(g, replacement);
            fail(g, "frame image resize view creation failed"); return false;
        }
        uint32_t old_generation = old->generation, new_generation = fresh->generation;
        invalidate_image_caches(g, i, old_generation);
        ImageSlot previous = *old; *old = *fresh; old->generation = old_generation;
        *fresh = previous; fresh->generation = new_generation;
        for (uint32_t k = 0; k < count; ++k) {
            ReplacementView entry = views[k];
            vkDestroyImageView(g->device, entry.descriptor->view, NULL);
            entry.descriptor->view = entry.view;
            VkDescriptorImageInfo info = { .imageView = entry.view, .imageLayout = entry.storage ? VK_IMAGE_LAYOUT_GENERAL :
                (depth_format(old->format) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) };
            VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = g->descriptor_sets[entry.storage ? 2 : 0], .dstArrayElement = entry.id, .descriptorCount = 1,
                .descriptorType = entry.storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &info };
            vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
        }
        host_arena_reset_to(&g->scratch_arena, mark);
        image_destroy(g, replacement);
    }
    return true;
}

static VkDescriptorSet alloc_descriptor_with_overflow(Pass *p, VkDescriptorPool *pool_slot,
                                                      VkDescriptorType type, uint32_t max_sets,
                                                      uint32_t desc_per_set, VkDescriptorSetLayout layout) {
    Gpu *g = p->gpu;
    if (!*pool_slot) {
        VkDescriptorPoolSize size = {type, desc_per_set * max_sets};
        VkDescriptorPoolCreateInfo create = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = max_sets, .poolSizeCount = 1, .pPoolSizes = &size};
        if (vkCreateDescriptorPool(g->device, &create, NULL, pool_slot) != VK_SUCCESS) {
            fail(g, "descriptor pool creation failed"); p->failed = true; return VK_NULL_HANDLE;
        }
    }
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = *pool_slot, .descriptorSetCount = 1, .pSetLayouts = &layout};
    VkResult res = vkAllocateDescriptorSets(g->device, &alloc, &set);
    if (res == VK_SUCCESS) return set;
    if (res == VK_ERROR_OUT_OF_POOL_MEMORY || res == VK_ERROR_FRAGMENTED_POOL) {
        PassExtraPool *ep = host_arena_push(&g->frame_arena, sizeof *ep);
        if (!ep) { fail(g, "frame arena exhausted for descriptor pool"); p->failed = true; return VK_NULL_HANDLE; }
        ep->pool = *pool_slot; ep->next = p->extra_pools; p->extra_pools = ep;
        *pool_slot = VK_NULL_HANDLE;
        VkDescriptorPoolSize size = {type, desc_per_set * max_sets};
        VkDescriptorPoolCreateInfo create = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = max_sets, .poolSizeCount = 1, .pPoolSizes = &size};
        if (vkCreateDescriptorPool(g->device, &create, NULL, pool_slot) != VK_SUCCESS) {
            fail(g, "overflow descriptor pool creation failed"); p->failed = true; return VK_NULL_HANDLE;
        }
        alloc.descriptorPool = *pool_slot;
        if (vkAllocateDescriptorSets(g->device, &alloc, &set) == VK_SUCCESS) return set;
    }
    fail(g, "image descriptor snapshot capacity exhausted");
    p->failed = true;
    return VK_NULL_HANDLE;
}

void bind_uniform_buffer(Pass *p, Range range) {
    if (!p || p->failed) return;
    Gpu *g = p->gpu; BufferSlot *buffer;
    if (g->descriptor_layout_count <= 4 || !declared_buffer(p, range, BUFFER_ACCESS_UNIFORM, &buffer) ||
        range.offset % g->properties.limits.minUniformBufferOffsetAlignment ||
        range.size > g->properties.limits.maxUniformBufferRange) {
        fail(g, "invalid or undeclared uniform buffer"); p->failed = true; return;
    }
    PassBufKey bkey;
    memset(&bkey, 0, sizeof bkey);
    bkey.buf_index = range.buffer.index; bkey.buf_gen = range.buffer.gen;
    bkey.offset = range.offset; bkey.size = range.size; bkey.storage = 0;
    uint32_t bh = hash_bytes(&bkey, sizeof bkey) & (PASS_BUF_CACHE_CAP - 1u);
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t bslot = UINT32_MAX;
    for (uint32_t step = 0; step < PASS_BUF_CACHE_CAP; ++step) {
        uint32_t idx = (bh + step) & (PASS_BUF_CACHE_CAP - 1u);
        if (!p->buf_binds[idx].used) { bslot = idx; break; }
        if (memcmp(&p->buf_binds[idx].key, &bkey, sizeof bkey) == 0) {
            set = p->buf_binds[idx].set;
            break;
        }
    }
    if (!set) {
        set = alloc_descriptor_with_overflow(p, &p->uniform_pool, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                             1024u, 1u, g->descriptor_layouts[4]);
        if (!set) return;
        VkDescriptorBufferInfo info = { .buffer = buffer->buffer, .offset = range.offset, .range = range.size };
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &info};
        vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
        if (bslot != UINT32_MAX) {
            p->buf_binds[bslot].key = bkey;
            p->buf_binds[bslot].set = set;
            p->buf_binds[bslot].used = 1;
        }
    }
    if (p->bound_sets[4] != set) {
        p->bound_sets[4] = set;
        vkCmdBindDescriptorSets(p->command, p->graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
                                g->pipeline_layout, 4, 1, &set, 0, NULL);
    }
}

// Descriptor snapshots keep earlier commands bound to their original range.
void bind_storage_buffer(Pass *p, Range range) {
    if (!p || p->failed) return;
    Gpu *g = p->gpu; BufferSlot *buffer;
    if (g->descriptor_layout_count <= BIND_STORAGE_BUFFER ||
        !declared_buffer(p, range, BUFFER_ACCESS_STORAGE, &buffer) ||
        !(buffer->usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
        range.offset % g->properties.limits.minStorageBufferOffsetAlignment ||
        range.size > g->properties.limits.maxStorageBufferRange) {
        fail(g, "invalid or undeclared storage buffer"); p->failed = true; return;
    }
    PassBufKey bkey;
    memset(&bkey, 0, sizeof bkey);
    bkey.buf_index = range.buffer.index; bkey.buf_gen = range.buffer.gen;
    bkey.offset = range.offset; bkey.size = range.size; bkey.storage = 1;
    uint32_t bh = hash_bytes(&bkey, sizeof bkey) & (PASS_BUF_CACHE_CAP - 1u);
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t bslot = UINT32_MAX;
    for (uint32_t step = 0; step < PASS_BUF_CACHE_CAP; ++step) {
        uint32_t idx = (bh + step) & (PASS_BUF_CACHE_CAP - 1u);
        if (!p->buf_binds[idx].used) { bslot = idx; break; }
        if (memcmp(&p->buf_binds[idx].key, &bkey, sizeof bkey) == 0) {
            set = p->buf_binds[idx].set;
            break;
        }
    }
    if (!set) {
        set = alloc_descriptor_with_overflow(p, &p->storage_pool, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                             1024u, 1u, g->descriptor_layouts[BIND_STORAGE_BUFFER]);
        if (!set) return;
        VkDescriptorBufferInfo info = {.buffer = buffer->buffer, .offset = range.offset, .range = range.size};
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &info};
        vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
        if (bslot != UINT32_MAX) {
            p->buf_binds[bslot].key = bkey;
            p->buf_binds[bslot].set = set;
            p->buf_binds[bslot].used = 1;
        }
    }
    if (p->bound_sets[BIND_STORAGE_BUFFER] != set) {
        p->bound_sets[BIND_STORAGE_BUFFER] = set;
        vkCmdBindDescriptorSets(p->command, p->graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
            g->pipeline_layout, BIND_STORAGE_BUFFER, 1, &set, 0, NULL);
    }
}

static VkDescriptorSet pass_image_descriptor(Pass *p, uint32_t set_index) {
    Gpu *g = p->gpu;
    static const VkDescriptorType types[3] = {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    // A snapshot owns the whole layout, including unused array elements on a
    // bindless device. Those elements are legal only when partially bound.
    uint32_t count = !g->bindless ? 1 : set_index == 0 ? g->sampled_capacity :
        set_index == 1 ? g->sampler_capacity : g->storage_capacity;
    uint32_t max_sets = g->bindless ? 64u : 256u;
    return alloc_descriptor_with_overflow(p, &p->image_pools[set_index], types[set_index],
                                        max_sets, count, g->descriptor_layouts[set_index]);
}
static void bind_fixed_image(Pass *p, ImageSub sub, bool storage) {
    if (!p || p->failed) return;
    Gpu *g = p->gpu;
    if (!sub.image.index || sub.image.index >= IMAGE_CAPACITY) {
        fail(g, "pass '%s': invalid image descriptor handle {index %u, gen %u}",
             p->split_stats.name, sub.image.index, sub.image.gen);
        p->failed = true; return;
    }
    ImageSlot *image = &g->images[sub.image.index];
    uint32_t mips = sub.mip_count ? sub.mip_count : 1, layers = sub.layer_count ? sub.layer_count : 1;
    bool declared = p->manual_mode;
    for (uint32_t i = 0; i < p->image_use_count; ++i) {
        ImageUse use = p->image_uses[i];
        uint32_t um = use.image.mip_count ? use.image.mip_count : 1;
        uint32_t ul = use.image.layer_count ? use.image.layer_count : 1;
        if (use.type == (storage ? IMAGE_STORAGE : IMAGE_SAMPLED) &&
            use.image.image.index == sub.image.index && use.image.image.gen == sub.image.gen &&
            sub.mip >= use.image.mip && (uint32_t)(sub.mip - use.image.mip) < um && mips <= um - (sub.mip - use.image.mip) &&
            sub.layer >= use.image.layer && (uint32_t)(sub.layer - use.image.layer) < ul && layers <= ul - (sub.layer - use.image.layer)) {
            declared = true; break;
        }
    }
    if (!declared || !image->image || image->generation != sub.image.gen || sub.stencil_only ||
        sub.mip >= image->mips || mips > image->mips - sub.mip ||
        sub.layer >= image->layers || layers > image->layers - sub.layer ||
        (storage && (mips != 1 || depth_format(image->format)))) {
        fail(g, "pass '%s' image '%s': invalid or undeclared descriptor (mip %u, mips %u, layer %u, layers %u)",
             p->split_stats.name, image_label(g, sub), sub.mip, mips, sub.layer, layers);
        p->failed = true; return;
    }
    uint32_t index = storage ? BIND_STORAGE_IMAGES : BIND_SAMPLED_IMAGES;
    PassImgKey ikey;
    memset(&ikey, 0, sizeof ikey);
    ikey.img_index = sub.image.index; ikey.img_gen = sub.image.gen;
    ikey.mip = (uint16_t)sub.mip; ikey.mips = (uint16_t)mips;
    ikey.layer = (uint16_t)sub.layer; ikey.layers = (uint16_t)layers;
    ikey.storage = storage ? 1 : 0;
    uint32_t ih = hash_bytes(&ikey, sizeof ikey) & (PASS_IMG_CACHE_CAP - 1u);
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t islot = UINT32_MAX;
    for (uint32_t step = 0; step < PASS_IMG_CACHE_CAP; ++step) {
        uint32_t ci = (ih + step) & (PASS_IMG_CACHE_CAP - 1u);
        if (!p->img_binds[ci].used) { islot = ci; break; }
        if (memcmp(&p->img_binds[ci].key, &ikey, sizeof ikey) == 0) {
            set = p->img_binds[ci].set;
            break;
        }
    }
    if (!set) {
        VkImageViewType vtype = image->depth > 1 ? VK_IMAGE_VIEW_TYPE_3D :
            layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        VkImageAspectFlags aspect = depth_format(image->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        bool view_cached = false;
        VkImageView view = cached_image_view(g, image, sub.image, sub.mip, mips, sub.layer, layers,
                                             vtype, aspect, &view_cached);
        if (!view) {
            fail(g, "image descriptor view creation failed"); p->failed = true; return;
        }
        if (!view_cached) {
            PassImageView *node = host_arena_push(&g->frame_arena, sizeof *node);
            if (!node) { vkDestroyImageView(g->device, view, NULL); fail(g, "image view allocation failed"); p->failed = true; return; }
            node->view = view; node->next = p->extra_views; p->extra_views = node;
        }
        set = pass_image_descriptor(p, index); if (!set) return;
        VkDescriptorImageInfo info = {.imageView = view,
            .imageLayout = storage ? VK_IMAGE_LAYOUT_GENERAL : depth_format(image->format) ?
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .descriptorCount = 1, .descriptorType = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
            .pImageInfo = &info};
        vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
        if (islot != UINT32_MAX) {
            p->img_binds[islot].key = ikey;
            p->img_binds[islot].set = set;
            p->img_binds[islot].used = 1;
        }
    }
    if (p->bound_sets[index] != set) {
        p->bound_sets[index] = set;
        vkCmdBindDescriptorSets(p->command, p->graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
            g->pipeline_layout, index, 1, &set, 0, NULL);
    }
}
void bind_sampled_image(Pass *p, ImageSub sub) { bind_fixed_image(p, sub, false); }
void bind_storage_image(Pass *p, ImageSub sub) { bind_fixed_image(p, sub, true); }
void bind_sampler(Pass *p, Sampler sampler) {
    if (!p || p->failed) return;
    Gpu *g = p->gpu;
    if (!sampler.index || sampler.index >= SAMPLER_CAPACITY || !g->samplers[sampler.index].sampler ||
        g->samplers[sampler.index].generation != sampler.gen) {
        fail(g, "invalid sampler descriptor"); p->failed = true; return;
    }
    PassSampKey skey = { sampler.index, sampler.gen };
    uint32_t sh = hash_bytes(&skey, sizeof skey) & (PASS_SAMP_CACHE_CAP - 1u);
    VkDescriptorSet set = VK_NULL_HANDLE;
    uint32_t sslot = UINT32_MAX;
    for (uint32_t step = 0; step < PASS_SAMP_CACHE_CAP; ++step) {
        uint32_t idx = (sh + step) & (PASS_SAMP_CACHE_CAP - 1u);
        if (!p->samp_binds[idx].used) { sslot = idx; break; }
        if (memcmp(&p->samp_binds[idx].key, &skey, sizeof skey) == 0) {
            set = p->samp_binds[idx].set;
            break;
        }
    }
    if (!set) {
        set = pass_image_descriptor(p, BIND_SAMPLERS); if (!set) return;
        VkDescriptorImageInfo info = {.sampler = g->samplers[sampler.index].sampler};
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &info};
        vkUpdateDescriptorSets(g->device, 1, &write, 0, NULL);
        if (sslot != UINT32_MAX) {
            p->samp_binds[sslot].key = skey;
            p->samp_binds[sslot].set = set;
            p->samp_binds[sslot].used = 1;
        }
    }
    if (p->bound_sets[BIND_SAMPLERS] != set) {
        p->bound_sets[BIND_SAMPLERS] = set;
        vkCmdBindDescriptorSets(p->command, p->graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
            g->pipeline_layout, BIND_SAMPLERS, 1, &set, 0, NULL);
    }
}
void bind_bindless_resources(Pass *p) {
    if (!p || p->failed) return;
    if (!p->gpu->bindless) { fail(p->gpu, "bindless descriptors unavailable"); p->failed = true; return; }
    memcpy(p->bound_sets, p->gpu->descriptor_sets, sizeof p->gpu->descriptor_sets);
    vkCmdBindDescriptorSets(p->command, p->graphics ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE,
        p->gpu->pipeline_layout, 0, 3, p->gpu->descriptor_sets, 0, NULL);
}

void next_subpass(Pass *p) {
    if (!p || p->failed) return;
    if (!p->graphics || p->subpass_index + 1 >= p->subpass_count) {
        fail(p->gpu, "no next subpass"); p->failed = true; return;
    }
    uint32_t index = p->subpass_index + 1;
    SubpassDesc next = p->subpasses[index];
    PassFormat format = p->format;
    format.subpass_index = (uint8_t)index;
    format.input_attachment_mask = format.subpass_input_masks[index];
    if (p->manual_mode && !HANDLE_VALID(next.pipe)) {
        vkCmdNextSubpass(p->command, VK_SUBPASS_CONTENTS_INLINE);
        p->subpass_index = index; p->subpass_first_draw = p->draws;
        p->pipe = PIPE_NIL; p->state = (DrawState){ .samples = p->state.samples }; p->format = format;
        return;
    }
    PipeSlot *slot = pipe_slot(p->gpu, next.pipe);
    VkPipeline pipeline = slot && slot->graphics ? find_pipeline_variant(p->gpu, slot, next.pipe, next.state, format) : VK_NULL_HANDLE;
    if (!pipeline || ((p->depth_read_only || (format.depth_read_only_mask & (1u << index))) && next.state.depth_write)) { fail(p->gpu, "next subpass pipeline variant not warmed or writes read-only depth"); p->failed = true; return; }
    vkCmdNextSubpass(p->command, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    if (format.view_mask) {
        Gpu *g = p->gpu;
        for (uint32_t i = 0; i < g->descriptor_layout_count; ++i) if (p->bound_sets[i])
            vkCmdBindDescriptorSets(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pipeline_layout, i, 1, &p->bound_sets[i], 0, NULL);
        vkCmdSetViewport(p->command, 0, 1, &p->viewport);
        vkCmdSetScissor(p->command, 0, 1, &p->scissor);
        for (uint32_t i = 0; i < MAX_VERTEX_BUFFERS; ++i) if (p->bound_vertex_bindings & (1u << i)) {
            Range range = p->vertex_ranges[i]; VkBuffer buffer = g->buffers[range.buffer.index].buffer; VkDeviceSize offset = range.offset;
            vkCmdBindVertexBuffers(p->command, i, 1, &buffer, &offset);
        }
        if (HANDLE_VALID(p->index_range.buffer))
            vkCmdBindIndexBuffer(p->command, g->buffers[p->index_range.buffer.index].buffer, p->index_range.offset,
                p->index_type == INDEX_U16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    }
    p->subpass_index = index; p->subpass_first_draw = p->draws;
    p->pipe = next.pipe; p->state = next.state; p->format = format; ++p->pipeline_binds;
}

#ifdef __ANDROID__
// This private conversion uses a push-descriptor set, avoiding the unknown
// external-format descriptor pool consumption on Vulkan 1.1 implementations.
static const uint32_t android_ycbcr_copy_spv[] = {
#include "android_ycbcr_spv.inc"
};
static Image copy_ycbcr_image(Gpu *g, VkImage source, uint32_t width, uint32_t height,
                              VkSamplerYcbcrConversionCreateInfo *conversion_info,
                              VkImageLayout old_layout, uint32_t source_family,
                              VkPipelineStageFlags2 source_stages, VkAccessFlags2 source_access) {
    VkSamplerYcbcrConversion conversion = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkImageView source_view = VK_NULL_HANDLE, target_view = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkShaderModule shader = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    Image output = IMAGE_NIL;
    bool submitted = false;
    uint32_t groups_x = (width + 7u) / 8u, groups_y = (height + 7u) / 8u;
    if (!width || !height || width > UINT32_MAX - 7u || height > UINT32_MAX - 7u ||
        groups_x > g->properties.limits.maxComputeWorkGroupCount[0] ||
        groups_y > g->properties.limits.maxComputeWorkGroupCount[1]) {
        fail(g, "external image dimensions exceed conversion limits"); return IMAGE_NIL;
    }
    output = image_create(g, &(ImageDesc){.width = width, .height = height, .format = FMT_RGBA8_UNORM,
        .usage = IMG_SAMPLED | IMG_STORAGE | IMG_XFER_SRC, .samples = SC_1});
    if (!HANDLE_VALID(output)) goto cleanup;
    ImageSlot *target = &g->images[output.index];
    if (vkCreateSamplerYcbcrConversion(g->device, conversion_info, NULL, &conversion) != VK_SUCCESS) goto cleanup;
    VkSamplerYcbcrConversionInfo conversion_link = {.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO,
        .conversion = conversion};
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .pNext = &conversion_link,
        .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .minLod = 0, .maxLod = 0, .maxAnisotropy = 1};
    if (vkCreateSampler(g->device, &sampler_info, NULL, &sampler) != VK_SUCCESS) goto cleanup;
    VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .pNext = &conversion_link,
        .image = source, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = conversion_info->format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g->device, &view, NULL, &source_view) != VK_SUCCESS) goto cleanup;
    view.pNext = NULL; view.image = target->image; view.format = VK_FORMAT_R8G8B8A8_UNORM;
    if (vkCreateImageView(g->device, &view, NULL, &target_view) != VK_SUCCESS) goto cleanup;
    VkDescriptorSetLayoutBinding bindings[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .pImmutableSamplers = &sampler},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = bindings};
    if (vkCreateDescriptorSetLayout(g->device, &layout, NULL, &set_layout) != VK_SUCCESS) goto cleanup;
    VkPipelineLayoutCreateInfo pipeline_layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout};
    if (vkCreatePipelineLayout(g->device, &pipeline_layout_info, NULL, &pipeline_layout) != VK_SUCCESS) goto cleanup;
    VkShaderModuleCreateInfo module = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof android_ycbcr_copy_spv, .pCode = android_ycbcr_copy_spv};
    if (vkCreateShaderModule(g->device, &module, NULL, &shader) != VK_SUCCESS) goto cleanup;
    VkComputePipelineCreateInfo pipe = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = shader, .pName = "main"}, .layout = pipeline_layout};
    if (vkCreateComputePipelines(g->device, g->pipeline_cache, 1, &pipe, NULL, &pipeline) != VK_SUCCESS) goto cleanup;
    VkCommandBuffer command = transfer_begin(g);
    if (!command) goto cleanup;
    VkImageMemoryBarrier2 barriers[2] = {
        {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = source_stages,
         .srcAccessMask = source_access, .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
         .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, .oldLayout = old_layout,
         .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .srcQueueFamilyIndex = source_family,
         .dstQueueFamilyIndex = source_family == VK_QUEUE_FAMILY_IGNORED ? VK_QUEUE_FAMILY_IGNORED : g->queue_family,
         .image = source, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}},
        {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
         .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = target->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}};
    VkDependencyInfo dependency = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 2, .pImageMemoryBarriers = barriers};
    pipeline_barrier(g, command, &dependency);
    VkDescriptorImageInfo source_descriptor = {.imageView = source_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo target_descriptor = {.imageView = target_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet writes[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &source_descriptor},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &target_descriptor}};
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    g->cmd_push_descriptor(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 2, writes);
    vkCmdDispatch(command, groups_x, groups_y, 1);
    if (source_family != VK_QUEUE_FAMILY_IGNORED) {
        VkImageMemoryBarrier2 release = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_NONE, .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = g->queue_family, .dstQueueFamilyIndex = source_family,
            .image = source, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkDependencyInfo release_dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &release};
        pipeline_barrier(g, command, &release_dep);
    }
    if (!transfer_submit(g, command)) goto cleanup;
    submitted = true;
    target->states[0] = (ImageState){VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                     VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, true};
cleanup:
    if (pipeline) vkDestroyPipeline(g->device, pipeline, NULL);
    if (shader) vkDestroyShaderModule(g->device, shader, NULL);
    if (pipeline_layout) vkDestroyPipelineLayout(g->device, pipeline_layout, NULL);
    if (set_layout) vkDestroyDescriptorSetLayout(g->device, set_layout, NULL);
    if (target_view) vkDestroyImageView(g->device, target_view, NULL);
    if (source_view) vkDestroyImageView(g->device, source_view, NULL);
    if (sampler) vkDestroySampler(g->device, sampler, NULL);
    if (conversion) vkDestroySamplerYcbcrConversion(g->device, conversion, NULL);
    if (!submitted) {
        if (HANDLE_VALID(output)) image_destroy(g, output);
        fail(g, "external YCbCr conversion failed; producer ownership may be indeterminate");
        return IMAGE_NIL;
    }
    return output;
}
#endif

#ifdef __ANDROID__
static bool wait_android_sync_fd(int fd) {
    if (fd == -1) return true;
    if (fd < 0) return false;
    struct pollfd fence = {.fd = fd, .events = POLLIN};
    int result;
    do { result = poll(&fence, 1, -1); } while (result < 0 && errno == EINTR);
    return result == 1 && (fence.revents & POLLIN) && !(fence.revents & (POLLERR | POLLNVAL));
}
#endif
Image image_from_hardware_buffer_fenced(Gpu *g, void *native_hw_buffer, const char *name, int acquire_fence_fd) {
#ifndef __ANDROID__
    (void)native_hw_buffer; (void)name; (void)acquire_fence_fd;
    fail(g, "Android hardware buffers require an Android device"); return IMAGE_NIL;
#else
    if (!g || !native_hw_buffer || !g->hardware_buffer_enabled || g->active_pass || g->upload_open) {
        fail(g, "hardware-buffer import unavailable or an active scope exists"); return IMAGE_NIL;
    }
    if (!wait_android_sync_fd(acquire_fence_fd)) { fail(g, "producer acquire fence wait failed"); return IMAGE_NIL; }
    return image_from_hardware_buffer(g, native_hw_buffer, name);
#endif
}

Image image_copy_hardware_buffer_rgba_fenced(Gpu *g, void *native_hw_buffer, const char *name,
                                             int acquire_fence_fd, const AndroidYcbcrConversion *options) {
    (void)name;
#ifndef __ANDROID__
    (void)native_hw_buffer; (void)acquire_fence_fd; (void)options;
    fail(g, "Android hardware buffers require an Android device"); return IMAGE_NIL;
#else
    if (!g || !native_hw_buffer || !g->external_ycbcr_copy || g->active_pass || g->upload_open) {
        fail(g, "external-format conversion requires Android YCbCr and push-descriptor support outside a pass"); return IMAGE_NIL;
    }
    struct AHardwareBuffer *buffer = native_hw_buffer;
    HardwareBufferDescription description = {0}; AHardwareBuffer_describe(buffer, &description);
    if (!description.width || !description.height || description.layers != 1 ||
        !(description.usage & (UINT64_C(1) << 8)) || (description.usage & (UINT64_C(1) << 14))) {
        fail(g, "external copy requires an unprotected, single-layer GPU-sampled hardware buffer"); return IMAGE_NIL;
    }
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_properties =
        (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(g->device, "vkGetAndroidHardwareBufferPropertiesANDROID");
    VkAndroidHardwareBufferFormatPropertiesANDROID format = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
    VkAndroidHardwareBufferPropertiesANDROID props = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, .pNext = &format};
    if (!get_properties || get_properties(g->device, buffer, &props) != VK_SUCCESS || !format.externalFormat ||
        !(format.formatFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) || !props.memoryTypeBits || !props.allocationSize) {
        fail(g, "hardware buffer has no supported external sampling format"); return IMAGE_NIL;
    }
    VkSamplerYcbcrModelConversion model = options ? options->model : format.suggestedYcbcrModel;
    VkSamplerYcbcrRange range = options ? options->range : format.suggestedYcbcrRange;
    VkChromaLocation x = options ? options->x_chroma : format.suggestedXChromaOffset;
    VkChromaLocation y = options ? options->y_chroma : format.suggestedYChromaOffset;
    VkFormatFeatureFlags xflag = x == VK_CHROMA_LOCATION_MIDPOINT ? VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT : VK_FORMAT_FEATURE_COSITED_CHROMA_SAMPLES_BIT;
    VkFormatFeatureFlags yflag = y == VK_CHROMA_LOCATION_MIDPOINT ? VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT : VK_FORMAT_FEATURE_COSITED_CHROMA_SAMPLES_BIT;
    if ((unsigned)model > VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020 ||
        (unsigned)range > VK_SAMPLER_YCBCR_RANGE_ITU_NARROW ||
        (x != VK_CHROMA_LOCATION_COSITED_EVEN && x != VK_CHROMA_LOCATION_MIDPOINT) ||
        (y != VK_CHROMA_LOCATION_COSITED_EVEN && y != VK_CHROMA_LOCATION_MIDPOINT) ||
        !(format.formatFeatures & xflag) || !(format.formatFeatures & yflag)) {
        fail(g, "unsupported YCbCr conversion parameters"); return IMAGE_NIL;
    }
    if (!wait_android_sync_fd(acquire_fence_fd)) { fail(g, "producer acquire fence wait failed"); return IMAGE_NIL; }
    VkExternalFormatANDROID external_format = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID,
        .externalFormat = format.externalFormat};
    VkExternalMemoryImageCreateInfo external_memory = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .pNext = &external_format, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkImageCreateInfo create = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &external_memory,
        .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_UNDEFINED, .extent = {description.width, description.height, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; Image output = IMAGE_NIL;
    if (vkCreateImage(g->device, &create, NULL, &image) != VK_SUCCESS) { fail(g, "external image creation failed"); return IMAGE_NIL; }
    uint32_t type = 0;
    while (type < g->memory_properties.memoryTypeCount &&
           (!(props.memoryTypeBits & (1u << type)) ||
            (g->memory_properties.memoryTypes[type].propertyFlags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)))) ++type;
    if (type == g->memory_properties.memoryTypeCount) { fail(g, "external image memory type unavailable"); goto done; }
    VkImportAndroidHardwareBufferInfoANDROID import = {.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .buffer = buffer};
    VkMemoryDedicatedAllocateInfo dedicated = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = &import, .image = image};
    VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dedicated,
        .allocationSize = props.allocationSize, .memoryTypeIndex = type};
    if (backend_allocate_memory(g, &allocate, &memory) != VK_SUCCESS ||
        vkBindImageMemory(g->device, image, memory, 0) != VK_SUCCESS) {
        fail(g, "external hardware-buffer memory import failed"); goto done;
    }
    VkSamplerYcbcrConversionCreateInfo conversion = {.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO,
        .pNext = &external_format, .format = VK_FORMAT_UNDEFINED, .ycbcrModel = model, .ycbcrRange = range,
        .xChromaOffset = x, .yChromaOffset = y, .chromaFilter = VK_FILTER_NEAREST};
    output = copy_ycbcr_image(g, image, description.width, description.height, &conversion,
        VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_FOREIGN_EXT, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE);
done:
    if (image) vkDestroyImage(g->device, image, NULL);
    if (memory) backend_free_memory(g, memory);
    return output;
#endif
}

Image image_from_hardware_buffer(Gpu *g, void *native_hw_buffer, const char *name) {
    (void)name;
#ifndef __ANDROID__
    (void)native_hw_buffer; fail(g, "Android hardware buffers require an Android device"); return IMAGE_NIL;
#else
    if (!g || !native_hw_buffer || !g->hardware_buffer_enabled || g->active_pass || g->upload_open) {
        fail(g, "hardware-buffer import unavailable or an active scope exists"); return IMAGE_NIL;
    }
    struct AHardwareBuffer *buffer = native_hw_buffer;
    HardwareBufferDescription description = {0}; AHardwareBuffer_describe(buffer, &description);
    if (!description.width || !description.height || description.layers != 1 ||
        !(description.usage & (UINT64_C(1) << 8)) || (description.usage & (UINT64_C(1) << 14))) {
        fail(g, "hardware buffer must be an unprotected, single-layer GPU-sampled image"); return IMAGE_NIL;
    }
    PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_properties =
        (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(g->device, "vkGetAndroidHardwareBufferPropertiesANDROID");
    VkAndroidHardwareBufferFormatPropertiesANDROID format_properties = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID };
    VkAndroidHardwareBufferPropertiesANDROID properties = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, .pNext = &format_properties };
    if (!get_properties || get_properties(g->device, buffer, &properties) != VK_SUCCESS ||
        !properties.memoryTypeBits || !properties.allocationSize) {
        fail(g, "hardware buffer properties unavailable"); return IMAGE_NIL;
    }
    Format format = FMT_NONE;
    for (uint32_t i = 1; i < FMT_COUNT; ++i)
        if (image_format((Format)i) == format_properties.format && !depth_format((Format)i)) { format = (Format)i; break; }
    if (format == FMT_NONE || format_properties.format == VK_FORMAT_UNDEFINED) {
        fail(g, "external/YUV hardware-buffer format is unsupported"); return IMAGE_NIL;
    }
    uint32_t index;
    for (index = 1; index < IMAGE_CAPACITY && g->images[index].image; ++index) {}
    if (index == IMAGE_CAPACITY) { fail(g, "image capacity exceeded"); return IMAGE_NIL; }
    // AHB formatFeatures describes the external format, not necessarily the
    // known Vulkan format chosen for this image.
    VkFormatProperties known_format;
    vkGetPhysicalDeviceFormatProperties(g->physical, format_properties.format, &known_format);
    if (!(known_format.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        fail(g, "known hardware-buffer image format cannot be sampled"); return IMAGE_NIL;
    }
    VkImageUsageFlags vk_usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    uint32_t usage = IMG_SAMPLED;
    if ((description.usage & (UINT64_C(1) << 9)) && (known_format.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
        vk_usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; usage |= IMG_ATTACH;
    }
    VkPhysicalDeviceExternalImageFormatInfo external_query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID };
    VkPhysicalDeviceImageFormatInfo2 format_query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, .pNext = &external_query,
        .format = format_properties.format, .type = VK_IMAGE_TYPE_2D,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = vk_usage };
    VkExternalImageFormatProperties external_properties = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES };
    VkImageFormatProperties2 image_properties = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
        .pNext = &external_properties };
    if (vkGetPhysicalDeviceImageFormatProperties2(g->physical, &format_query, &image_properties) != VK_SUCCESS ||
        !(external_properties.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
        !(external_properties.externalMemoryProperties.compatibleHandleTypes & VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID) ||
        description.width > image_properties.imageFormatProperties.maxExtent.width ||
        description.height > image_properties.imageFormatProperties.maxExtent.height ||
        !(image_properties.imageFormatProperties.sampleCounts & VK_SAMPLE_COUNT_1_BIT)) {
        fail(g, "hardware-buffer image parameters are not importable"); return IMAGE_NIL;
    }
    VkExternalMemoryImageCreateInfo external = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID };
    VkImageCreateInfo create = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = &external,
        .imageType = VK_IMAGE_TYPE_2D, .format = format_properties.format,
        .extent = {description.width, description.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = vk_usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    ImageSlot *s = &g->images[index];
    if (vkCreateImage(g->device, &create, NULL, &s->image) != VK_SUCCESS) { fail(g, "hardware-buffer image creation failed"); return IMAGE_NIL; }
    uint32_t memory = 0;
    while (memory < g->memory_properties.memoryTypeCount &&
           (!(properties.memoryTypeBits & (1u << memory)) ||
            (g->memory_properties.memoryTypes[memory].propertyFlags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)))) ++memory;
    if (memory == g->memory_properties.memoryTypeCount) { fail(g, "hardware buffer has no compatible memory type"); goto bad_import; }
    VkImportAndroidHardwareBufferInfoANDROID import = { .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .buffer = buffer };
    VkMemoryDedicatedAllocateInfo dedicated = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = &import, .image = s->image };
    VkMemoryAllocateInfo allocate = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dedicated,
        .allocationSize = properties.allocationSize, .memoryTypeIndex = memory };
    if (backend_allocate_memory(g, &allocate, &s->alloc.memory) != VK_SUCCESS ||
        vkBindImageMemory(g->device, s->image, s->alloc.memory, 0) != VK_SUCCESS ||
        !host_arena_create(&s->state_arena, sizeof(ImageState)) ||
        !(s->states = host_arena_push(&s->state_arena, sizeof(ImageState)))) {
        fail(g, "hardware-buffer memory import failed"); goto bad_import;
    }
    s->alloc.dedicated = true;
    s->alloc.size = properties.allocationSize;
    s->alloc.pool_size = properties.allocationSize;
    s->width = description.width; s->height = description.height; s->depth = s->layers = s->mips = 1;
    s->format = format; s->usage = usage; s->samples = SC_1;
    if (!s->generation) s->generation = 1;
    VkCommandBuffer command = transfer_begin(g);
    if (!command) goto bad_import;
    VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .srcAccessMask = VK_ACCESS_2_NONE,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT, .dstQueueFamilyIndex = g->queue_family,
        .image = s->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1} };
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier };
    pipeline_barrier(g, command, &dep);
    if (!transfer_submit(g, command)) goto bad_import;
    s->states[0] = (ImageState){VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, true};
    s->imported = true;
    Image result = {index, s->generation};
    if (g->bindless && !image_sampled_id(g, result)) { image_destroy(g, result); return IMAGE_NIL; }
    return result;
bad_import:
    host_arena_destroy(&s->state_arena);
    if (s->image) vkDestroyImage(g->device, s->image, NULL);
    if (s->alloc.memory) oa_suballoc_free(g, &s->alloc);
    { uint32_t generation = s->generation; *s = (ImageSlot){.generation = generation}; }
    return IMAGE_NIL;
#endif
}
#ifdef __ANDROID__
static bool release_imported_image(Gpu *g, ImageSlot *image) {
    VkCommandBuffer command = transfer_begin(g);
    if (!command) return false;
    ImageState *state = image->states;
    VkImageMemoryBarrier2 barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = state->stages, .srcAccessMask = state->access,
        .dstStageMask = VK_PIPELINE_STAGE_2_NONE, .dstAccessMask = VK_ACCESS_2_NONE,
        .oldLayout = state->layout, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = g->queue_family, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT,
        .image = image->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1} };
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier };
    pipeline_barrier(g, command, &dep);
    return transfer_submit(g, command);
}
#endif

struct GpuCmd {
    Gpu *gpu;
    VkCommandBuffer command;
    HostArena arena;
    RetiredPass *passes;
    Pass *active_subpass;
    Pass scratch_pass;
    bool failed;
};

VkImage gpu_raw_image(const Gpu *g, Image img) {
    if (!g || !img.index || img.index >= IMAGE_CAPACITY) return VK_NULL_HANDLE;
    const ImageSlot *s = &g->images[img.index];
    return s->image && s->generation == img.gen ? s->image : VK_NULL_HANDLE;
}
VkBuffer gpu_raw_buffer(const Gpu *g, Buffer b) {
    if (!g || !b.index || b.index >= BUFFER_CAPACITY) return VK_NULL_HANDLE;
    const BufferSlot *s = &g->buffers[b.index];
    return s->buffer && s->generation == b.gen ? s->buffer : VK_NULL_HANDLE;
}
uint32_t gpu_image_mips(const Gpu *g, Image img) {
    if (!g || !img.index || img.index >= IMAGE_CAPACITY) return 1u;
    const ImageSlot *s = &g->images[img.index];
    return s->image && s->generation == img.gen && s->mips ? s->mips : 1u;
}
void gpu_mark_image_layout(Gpu *g, Image img, VkImageLayout layout,
                           VkPipelineStageFlags2 stages, VkAccessFlags2 access) {
    if (!g || !img.index || img.index >= IMAGE_CAPACITY) return;
    ImageSlot *s = &g->images[img.index];
    if (!s->image || s->generation != img.gen || !s->states) return;
    for (uint32_t i = 0; i < s->mips * s->layers; ++i) {
        s->states[i].layout = layout;
        s->states[i].stages = stages;
        s->states[i].access = access;
    }
}
GpuCmd *gpu_cmd_begin(Gpu *g) {
    if (!g || g->active_pass || g->upload_open) {
        fail(g, "cannot begin explicit command buffer during active pass or upload");
        return NULL;
    }
    HostArena arena = {0};
    if (!host_arena_create(&arena, sizeof(GpuCmd) + 256u)) { fail(g, "command arena allocation failed"); return NULL; }
    GpuCmd *cmd = host_arena_push(&arena, sizeof *cmd);
    if (!cmd) { host_arena_destroy(&arena); fail(g, "command arena exhausted"); return NULL; }
    cmd->gpu = g;
    cmd->arena = arena;
    cmd->command = transfer_begin(g);
    if (!cmd->command) { host_arena_destroy(&arena); return NULL; }
    return cmd;
}
void gpu_cmd_barrier(GpuCmd *cmd, const VkDependencyInfo *dep) {
    if (!cmd || cmd->failed || !dep || cmd->active_subpass) return;
    pipeline_barrier(cmd->gpu, cmd->command, dep);
    ++cmd->gpu->stats.barriers_emitted;
}
Pass *gpu_cmd_begin_compute(GpuCmd *cmd, Pipe pipe) {
    if (!cmd || cmd->failed || cmd->active_subpass) return NULL;
    Gpu *g = cmd->gpu;
    PipeSlot *ps = pipe_slot(g, pipe);
    if (!ps || ps->graphics) { fail(g, "invalid compute pipeline"); cmd->failed = true; return NULL; }
    Pass *p = &cmd->scratch_pass;
    memset(p, 0, sizeof *p);
    p->gpu = g; p->command = cmd->command; p->manual_mode = true; p->graphics = false; p->pipe = pipe;
    vkCmdBindPipeline(p->command, VK_PIPELINE_BIND_POINT_COMPUTE, ps->pipeline);
    if (g->bindless) vkCmdBindDescriptorSets(p->command, VK_PIPELINE_BIND_POINT_COMPUTE, g->pipeline_layout,
                                               0, 3, g->descriptor_sets, 0, NULL);
    ++p->pipeline_binds;
    cmd->active_subpass = p;
    return p;
}
void gpu_cmd_end_compute(GpuCmd *cmd, Pass *p) {
    if (!cmd || !p || cmd->active_subpass != p) return;
    Gpu *g = cmd->gpu;
    if (p->failed) cmd->failed = true;
    VkCommandBuffer saved = p->command;
    p->command = VK_NULL_HANDLE;
    RetiredPass *retired = copy_pass_lifetime(p);
    p->command = saved;
    if (retired) { retired->next = cmd->passes; cmd->passes = retired; }
    g->stats.dispatches += p->dispatches;
    g->stats.pipeline_binds += p->pipeline_binds;
    cmd->active_subpass = NULL;
}
Pass *gpu_cmd_begin_graphics(GpuCmd *cmd, const GpuRenderPassDesc *d) {
    if (!cmd || cmd->failed || cmd->active_subpass || !d) return NULL;
    Gpu *g = cmd->gpu;
    if (!d->width || !d->height || d->color_count > MAX_COLOR_ATTACHMENTS || (!d->color_count && !d->has_depth)) {
        fail(g, "invalid explicit render pass dimensions or attachments"); cmd->failed = true; return NULL;
    }
    Pass *p = &cmd->scratch_pass;
    memset(p, 0, sizeof *p);
    p->gpu = g; p->command = cmd->command; p->manual_mode = true; p->graphics = true;
    p->width = d->width; p->height = d->height;
    p->subpass_count = d->subpass_count ? d->subpass_count : 1u;
    if (p->subpass_count > MAX_SUBPASSES) { fail(g, "too many subpasses"); cmd->failed = true; return NULL; }
    if (d->subpass_count) memcpy(p->subpasses, d->subpasses, d->subpass_count * sizeof(SubpassDesc));

    PassFormat format = { .color_count = (uint8_t)d->color_count, .view_mask = d->view_mask };
    uint32_t view_span = 1u;
    if (d->view_mask) {
        uint32_t m = d->view_mask;
        while (m >>= 1u) ++view_span;
    }
    VkAttachmentDescription attachments[2 * MAX_COLOR_ATTACHMENTS + 2];
    VkAttachmentReference resolves[MAX_COLOR_ATTACHMENTS];
    VkClearValue clears[2 * MAX_COLOR_ATTACHMENTS + 2];
    uint32_t count = 0; bool any_resolve = false;
    SampleCount pass_samples = 0;

    for (uint32_t i = 0; i < d->color_count; ++i) {
        const GpuRenderPassAttach *a = &d->colors[i];
        ImageSlot *s = (a->image.image.index && a->image.image.index < IMAGE_CAPACITY) ? &g->images[a->image.image.index] : NULL;
        if (!s || !s->image || s->generation != a->image.image.gen) {
            fail(g, "invalid explicit color attachment"); cmd->failed = true; return NULL;
        }
        if (!pass_samples) pass_samples = s->samples;
        format.colors[i] = s->format;
        if (a->resolve_mode != RESOLVE_NONE) format.resolve_mask |= (uint8_t)(1u << i);
        bool vc = false;
        p->views[p->view_count] = cached_image_view(g, s, a->image.image, a->image.mip, 1, a->image.layer, view_span,
            d->view_mask ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, &vc);
        if (!p->views[p->view_count]) { fail(g, "color attachment view creation failed"); cmd->failed = true; return NULL; }
        p->view_cached[p->view_count++] = vc;
        VkAttachmentLoadOp load = a->load == VM_LOAD ? VK_ATTACHMENT_LOAD_OP_LOAD :
            a->load == VM_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        VkAttachmentStoreOp store = a->store == VM_STORE_DISCARD ? VK_ATTACHMENT_STORE_OP_DONT_CARE :
            a->read_only && g->api_version >= VK_API_VERSION_1_3 ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        attachments[count] = (VkAttachmentDescription){
            .format = image_format(s->format), .samples = (VkSampleCountFlagBits)s->samples,
            .loadOp = load, .storeOp = store,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = a->initial_layout, .finalLayout = a->final_layout
        };
        clears[count] = (VkClearValue){ .color = { .float32 = { a->clear[0], a->clear[1], a->clear[2], a->clear[3] } } };
        ++count;
    }
    if (d->has_depth) {
        const GpuRenderPassAttach *a = &d->depth;
        ImageSlot *s = (a->image.image.index && a->image.image.index < IMAGE_CAPACITY) ? &g->images[a->image.image.index] : NULL;
        if (!s || !s->image || s->generation != a->image.image.gen) {
            fail(g, "invalid explicit depth attachment"); cmd->failed = true; return NULL;
        }
        if (!pass_samples) pass_samples = s->samples;
        format.depth = s->format;
        p->depth_read_only = a->read_only;
        if (a->read_only) format.depth_read_only_mask = (uint8_t)((1u << p->subpass_count) - 1u);
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT | (s->format == FMT_D24S8 ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        bool vc = false;
        p->views[p->view_count] = cached_image_view(g, s, a->image.image, a->image.mip, 1, a->image.layer, view_span,
            d->view_mask ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, aspect, &vc);
        if (!p->views[p->view_count]) { fail(g, "depth attachment view creation failed"); cmd->failed = true; return NULL; }
        p->view_cached[p->view_count++] = vc;
        VkAttachmentLoadOp load = a->load == VM_LOAD ? VK_ATTACHMENT_LOAD_OP_LOAD :
            a->load == VM_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        VkAttachmentStoreOp store = a->store == VM_STORE_DISCARD ? VK_ATTACHMENT_STORE_OP_DONT_CARE :
            a->read_only && g->api_version >= VK_API_VERSION_1_3 ? VK_ATTACHMENT_STORE_OP_NONE : VK_ATTACHMENT_STORE_OP_STORE;
        attachments[count] = (VkAttachmentDescription){
            .format = image_format(s->format), .samples = (VkSampleCountFlagBits)s->samples,
            .loadOp = load, .storeOp = store,
            .stencilLoadOp = s->format == FMT_D24S8 ? load : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = s->format == FMT_D24S8 ? store : VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = a->initial_layout, .finalLayout = a->final_layout
        };
        clears[count] = (VkClearValue){ .depthStencil = { .depth = a->clear[0], .stencil = 0 } };
        ++count;
    }
    for (uint32_t i = 0; i < MAX_COLOR_ATTACHMENTS; ++i) resolves[i] = (VkAttachmentReference){ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    for (uint32_t i = 0; i < d->color_count; ++i) {
        if (d->colors[i].resolve_mode == RESOLVE_NONE) continue;
        const GpuRenderPassAttach *a = &d->colors[i];
        ImageSlot *s = (a->resolve.image.index && a->resolve.image.index < IMAGE_CAPACITY) ? &g->images[a->resolve.image.index] : NULL;
        if (!s || !s->image || s->generation != a->resolve.image.gen) {
            fail(g, "invalid explicit resolve attachment"); cmd->failed = true; return NULL;
        }
        bool vc = false;
        p->views[p->view_count] = cached_image_view(g, s, a->resolve.image, a->resolve.mip, 1, a->resolve.layer, view_span,
            d->view_mask ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, &vc);
        if (!p->views[p->view_count]) { fail(g, "resolve view creation failed"); cmd->failed = true; return NULL; }
        p->view_cached[p->view_count++] = vc;
        attachments[count] = (VkAttachmentDescription){
            .format = image_format(s->format), .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = a->initial_layout, .finalLayout = a->final_layout
        };
        resolves[i] = (VkAttachmentReference){ count, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        ++count; any_resolve = true;
    }
    if (d->subpass_count) {
        format.subpass_count = (uint8_t)p->subpass_count;
        for (uint32_t s = 0; s < p->subpass_count; ++s) {
            format.subpass_color_masks[s] = p->subpasses[s].color_write_mask;
            format.subpass_input_masks[s] = p->subpasses[s].input_attach_mask;
            if (p->subpasses[s].depth_read_only) format.depth_read_only_mask |= (uint8_t)(1u << s);
        }
        format.input_attachment_mask = format.subpass_input_masks[0];
    }
    RenderShape shape;
    if (!render_shape_init(&shape, &format, pass_samples)) { fail(g, "invalid subpass topology"); cmd->failed = true; return NULL; }
    if (any_resolve && p->subpass_count == 1) shape.subpasses[0].pResolveAttachments = resolves;
    if (p->depth_read_only)
        for (uint32_t sub = 0; sub < shape.subpass_count; ++sub) shape.depth[sub].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    uint32_t view_masks[MAX_SUBPASSES];
    for (uint32_t i = 0; i < shape.subpass_count; ++i) view_masks[i] = format.view_mask;
    VkRenderPassMultiviewCreateInfo multiview = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO,
        .pNext = shape.input_aspect_count ? &shape.input_aspect_info : NULL,
        .subpassCount = shape.subpass_count, .pViewMasks = view_masks };
    VkRenderPassCreateInfo render = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .pNext = format.view_mask ? (void *)&multiview : shape.input_aspect_count ? (void *)&shape.input_aspect_info : NULL,
        .attachmentCount = count, .pAttachments = attachments, .subpassCount = shape.subpass_count, .pSubpasses = shape.subpasses,
        .dependencyCount = shape.dependency_count, .pDependencies = shape.dependencies };
    RpCacheKey rp_key = { .format = format, .samples = pass_samples, .attachment_count = count,
        .any_resolve = any_resolve ? 1 : 0, .depth_read_only = p->depth_read_only ? 1 : 0 };
    memcpy(rp_key.attachments, attachments, (size_t)count * sizeof *attachments);
    if (cached_render_pass(g, &rp_key, &render, &p->render_pass, &p->owns_render_pass) != VK_SUCCESS ||
        !cached_framebuffer(g, p->render_pass, d->width, d->height, count, p->views, &p->framebuffer, &p->owns_framebuffer)) {
        fail(g, "explicit render pass or framebuffer creation failed"); cmd->failed = true; return NULL;
    }
    p->format = format;
    p->state.samples = (uint8_t)pass_samples;
    VkRenderPassBeginInfo rp_begin = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = p->render_pass, .framebuffer = p->framebuffer,
        .renderArea = { {0, 0}, {d->width, d->height} }, .clearValueCount = count, .pClearValues = clears };
    vkCmdBeginRenderPass(p->command, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);
    p->viewport = (VkViewport){ 0.0f, 0.0f, (float)d->width, (float)d->height, 0.0f, 1.0f };
    p->scissor = (VkRect2D){ {0, 0}, {d->width, d->height} };
    vkCmdSetViewport(p->command, 0, 1, &p->viewport);
    vkCmdSetScissor(p->command, 0, 1, &p->scissor);
    if (g->bindless) vkCmdBindDescriptorSets(p->command, VK_PIPELINE_BIND_POINT_GRAPHICS, g->pipeline_layout,
                                               0, 3, g->descriptor_sets, 0, NULL);
    cmd->active_subpass = p;
    return p;
}
void gpu_cmd_end_graphics(GpuCmd *cmd, Pass *p) {
    if (!cmd || !p || cmd->active_subpass != p) return;
    Gpu *g = cmd->gpu;
    if (p->subpass_index + 1 < p->subpass_count) {
        fail(g, "render pass ended before its final subpass"); p->failed = true;
        while (++p->subpass_index < p->subpass_count) vkCmdNextSubpass(p->command, VK_SUBPASS_CONTENTS_INLINE);
    }
    vkCmdEndRenderPass(p->command);
    if (p->failed) cmd->failed = true;
    VkCommandBuffer saved = p->command;
    p->command = VK_NULL_HANDLE;
    RetiredPass *retired = copy_pass_lifetime(p);
    p->command = saved;
    if (retired) { retired->next = cmd->passes; cmd->passes = retired; }
    g->stats.draw_calls += p->draws;
    g->stats.pipeline_binds += p->pipeline_binds;
    cmd->active_subpass = NULL;
}
bool gpu_cmd_end_and_submit(Gpu *g, GpuCmd *cmd) {
    if (!g || !cmd || cmd->gpu != g) return false;
    bool ok = !cmd->failed && !cmd->active_subpass && vkEndCommandBuffer(cmd->command) == VK_SUCCESS;
    if (ok) {
        VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd->command };
        VkResult r = vkQueueSubmit(g->queue, 1, &submit, VK_NULL_HANDLE);
        if (r != VK_SUCCESS) { fail(g, "explicit command submission failed"); ok = false; }
    } else {
        fail(g, "explicit command buffer recording failed");
    }
    if (ok && g->async_frames && g->frame_active) {
        FrameSlot *frame = &g->frames[g->frame_slot];
        HostArena cmd_arena = {0};
        RetiredPass *cmd_ret = host_arena_create(&cmd_arena, sizeof *cmd_ret) ? host_arena_push(&cmd_arena, sizeof *cmd_ret) : NULL;
        if (cmd_ret) {
            memset(cmd_ret, 0, sizeof *cmd_ret);
            cmd_ret->arena = cmd_arena;
            cmd_ret->command = cmd->command;
            cmd_ret->next = cmd->passes;
            cmd->passes = cmd_ret;
            RetiredPass *tail = cmd->passes;
            while (tail->next) tail = tail->next;
            tail->next = frame->passes;
            frame->passes = cmd->passes;
            HostArena arena = cmd->arena;
            host_arena_destroy(&arena);
            return true;
        }
        host_arena_destroy(&cmd_arena);
    }
    if (ok) { ++g->stats.waits.queue_idle_calls; (void)vkQueueWaitIdle(g->queue); }
    if (cmd->command) vkFreeCommandBuffers(g->device, g->command_pool, 1, &cmd->command);
    RetiredPass *rp = cmd->passes;
    while (rp) {
        RetiredPass *next = rp->next;
        for (uint32_t i = 0; i < 6; ++i) if (rp->pools[i]) vkDestroyDescriptorPool(g->device, rp->pools[i], NULL);
        for (PassExtraPool *ep = rp->extra_pools; ep; ep = ep->next)
            if (ep->pool) vkDestroyDescriptorPool(g->device, ep->pool, NULL);
        destroy_pass_scratch(g, rp->scratch);
        if (rp->framebuffer) vkDestroyFramebuffer(g->device, rp->framebuffer, NULL);
        for (uint32_t i = 0; i < rp->view_count; ++i) vkDestroyImageView(g->device, rp->views[i], NULL);
        if (rp->continuation_pass) vkDestroyRenderPass(g->device, rp->continuation_pass, NULL);
        if (rp->render_pass) vkDestroyRenderPass(g->device, rp->render_pass, NULL);
        HostArena a = rp->arena; host_arena_destroy(&a); rp = next;
    }
    HostArena arena = cmd->arena;
    host_arena_destroy(&arena);
    return ok;
}

// ============================================================
// ASSET / FILE / TEXTURE LOADING
// ============================================================

#ifdef __ANDROID__
static AAssetManager *g_asset_mgr = NULL;
void assets_set_android_manager(void *mgr) { g_asset_mgr = (AAssetManager *)mgr; }

uint8_t *load_file_bytes(const char *path, size_t *out_sz) {
    if (g_asset_mgr) {
        AAsset *a = AAssetManager_open(g_asset_mgr, path, AASSET_MODE_BUFFER);
        if (a) {
            off_t len = AAsset_getLength(a);
            uint8_t *buf = (uint8_t *)malloc((size_t)len + 1u);
            if (buf) {
                AAsset_read(a, buf, (size_t)len);
                buf[len] = '\0';
                *out_sz = (size_t)len;
            }
            AAsset_close(a);
            if (buf) return buf;
        }
    }
    return NULL;
}
#else
void assets_set_android_manager(void *mgr) { (void)mgr; }

uint8_t *load_file_bytes(const char *path, size_t *out_sz) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (buf) {
        size_t n = fread(buf, 1, (size_t)sz, f);
        buf[n] = '\0';
        *out_sz = n;
    }
    fclose(f);
    return buf;
}
#endif

Format ktx2_to_format(uint32_t vk_fmt) {
    switch (vk_fmt) {
        case 157u: return FMT_ASTC_4x4_UNORM;   /* VK_FORMAT_ASTC_4x4_UNORM_BLOCK */
        case 158u: return FMT_ASTC_4x4_SRGB;    /* VK_FORMAT_ASTC_4x4_SRGB_BLOCK */
        case 159u: return FMT_ASTC_5x5_UNORM;   /* VK_FORMAT_ASTC_5x5_UNORM_BLOCK */
        case 161u: return FMT_ASTC_6x6_UNORM;   /* VK_FORMAT_ASTC_6x6_UNORM_BLOCK */
        case 165u: return FMT_ASTC_8x8_UNORM;   /* VK_FORMAT_ASTC_8x8_UNORM_BLOCK */
        case 151u: return FMT_ETC2_RGBA8_UNORM; /* VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK */
        default:   return FMT_NONE;
    }
}

bool try_upload_ktx2(Gpu *g, const char *path, Image *out_img,
                     uint32_t *out_w, uint32_t *out_h, uint32_t *out_mips) {
    static const uint8_t KTX2_MAGIC[12] = { 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };
    size_t sz = 0;
    uint8_t *bytes = load_file_bytes(path, &sz);
    if (!bytes) return false;
    if (sz < 104u || memcmp(bytes, KTX2_MAGIC, 12u) != 0) {
        free(bytes);
        return false;
    }

    uint32_t vk_fmt = 0, w = 0, h = 0, levels = 0, supercomp = 0;
    memcpy(&vk_fmt,    bytes + 12u, 4u);
    memcpy(&w,         bytes + 20u, 4u);
    memcpy(&h,         bytes + 24u, 4u);
    memcpy(&levels,    bytes + 36u, 4u);
    memcpy(&supercomp, bytes + 40u, 4u);
    if (levels == 0u) levels = 1u;

    Format fmt = ktx2_to_format(vk_fmt);
    GpuInfo gi = gpu_info(g);
    bool is_astc = (fmt >= FMT_ASTC_4x4_UNORM && fmt <= FMT_ASTC_8x8_SRGB);
    bool is_etc2 = (fmt >= FMT_ETC2_RGB8_UNORM && fmt <= FMT_EAC_RG11_UNORM);
    if (supercomp != 0u || fmt == FMT_NONE || (is_astc && !gi.texture_astc) || (is_etc2 && !gi.texture_etc2) ||
        sz < 80u + (size_t)levels * 24u) {
        free(bytes);
        return false;
    }

    Image img = image_create(g, &(ImageDesc){
        .name   = path,
        .width  = w,
        .height = h,
        .mips   = levels,
        .format = fmt,
        .usage  = IMG_SAMPLED | IMG_XFER_DST,
    });
    if (!HANDLE_VALID(img)) {
        free(bytes);
        return false;
    }

    Upload *u = upload_begin(g);
    if (!u) {
        image_destroy(g, img);
        free(bytes);
        return false;
    }
    for (uint32_t lv = 0; lv < levels; lv++) {
        uint64_t byte_off = 0, byte_len = 0;
        memcpy(&byte_off, bytes + 80u + lv * 24u, 8u);
        memcpy(&byte_len, bytes + 88u + lv * 24u, 8u);
        if (byte_off + byte_len <= sz) {
            upload_image(u, SUB_MIP(img, (uint16_t)lv, 1u), (DataSpan){ bytes + byte_off, (uint32_t)byte_len });
        }
    }
    upload_end(g, u);
    free(bytes);
    *out_img = img;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (out_mips) *out_mips = levels;
    return true;
}

Image upload_png_format(Gpu *g, const char *path, Format fmt, uint32_t *out_w, uint32_t *out_h) {
    size_t sz = 0;
    uint8_t *bytes = load_file_bytes(path, &sz);
    int w = 0, h = 0, ch = 0;
    uint8_t *px = bytes ? stbi_load_from_memory(bytes, (int)sz, &w, &h, &ch, 4) : NULL;
    free(bytes);
    if (!px || w <= 0 || h <= 0) {
        if (px) stbi_image_free(px);
        fail(g, "upload_png: failed to load '%s'", path ? path : "(null)");
        return IMAGE_NIL;
    }
    Image img = image_create(g, &(ImageDesc){
        .name   = path,
        .width  = (uint32_t)w,
        .height = (uint32_t)h,
        .format = fmt,
        .usage  = IMG_SAMPLED | IMG_XFER_DST,
    });
    if (!HANDLE_VALID(img)) {
        stbi_image_free(px);
        return IMAGE_NIL;
    }
    Upload *u = upload_begin(g);
    if (!u) {
        image_destroy(g, img);
        stbi_image_free(px);
        return IMAGE_NIL;
    }
    upload_image(u, SUB(img), (DataSpan){ px, (uint32_t)(w * h * 4) });
    upload_end(g, u);
    stbi_image_free(px);
    if (out_w) *out_w = (uint32_t)w;
    if (out_h) *out_h = (uint32_t)h;
    return img;
}

Image upload_png(Gpu *g, const char *path, uint32_t *out_w, uint32_t *out_h) {
    return upload_png_format(g, path, FMT_RGBA8_UNORM, out_w, out_h);
}

Image upload_texture(Gpu *g, const char *ktx_path, const char *png_path,
                     uint32_t *out_w, uint32_t *out_h, uint32_t *out_mips) {
    Image ktx_img = IMAGE_NIL;
    if (ktx_path && try_upload_ktx2(g, ktx_path, &ktx_img, out_w, out_h, out_mips))
        return ktx_img;
    if (out_mips) *out_mips = 1u;
    return upload_png(g, png_path, out_w, out_h);
}
