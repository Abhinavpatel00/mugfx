#ifndef GRAPHICS_BARRIER_H
#define GRAPHICS_BARRIER_H

#include "mu.h"

// Low-level single-queue synchronization2 building blocks. These functions do
// not track resources or submit work. Callers must provide all outstanding
// prior accesses, layouts, valid stage/access pairs, and queue synchronization.
// A VkDependencyInfo is valid only while its supplied arrays remain alive.
typedef struct BarrierScope {
    VkPipelineStageFlags2 stages;
    VkAccessFlags2 read_access;
    VkAccessFlags2 write_access;
} BarrierScope;

typedef struct BarrierPrior {
    VkPipelineStageFlags2 read_stages;
    VkPipelineStageFlags2 write_stages;
    VkAccessFlags2 write_access;
} BarrierPrior;

typedef enum BarrierResult {
    BARRIER_INVALID = -1,
    BARRIER_NONE = 0,
    BARRIER_NEEDED = 1
} BarrierResult;

// Maps the explicit BufferUse access kind into a Vulkan synchronization2 scope.
// Rejects invalid combinations and unsupported access kinds. It does not
// validate enabled Vulkan features such as task or mesh shaders.
bool buffer_use_scope(BufferUse use, BarrierScope *out);

// Builds a buffer dependency for the exact range. prior must include every
// outstanding overlapping reader and writer, not merely the latest command.
BarrierResult buffer_barrier(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                             BarrierPrior prior, BarrierScope next,
                             VkBufferMemoryBarrier2 *out);

// Builds a dependency/transition for a subresource range. Supplying UNDEFINED
// discards contents but prior accesses STILL need to be accurately supplied.
// Queue ownership transfers, aliasing and render-pass dependencies are outside
// this helper. The caller chooses valid layouts and Vulkan feature support.
BarrierResult image_barrier(VkImage image, VkImageSubresourceRange range,
                            VkImageLayout old_layout, VkImageLayout new_layout,
                            BarrierPrior prior, BarrierScope next,
                            VkImageMemoryBarrier2 *out);

// Submits the already-built barriers using the loaded Vulkan 1.3/KHR function.
// No call is made for an empty batch. Not valid inside arbitrary render passes.
bool emit_barriers(PFN_vkCmdPipelineBarrier2 cmd_barrier, VkCommandBuffer command_buffer,
                   const VkBufferMemoryBarrier2 *buffers, uint32_t buffer_count,
                   const VkImageMemoryBarrier2 *images, uint32_t image_count);

#endif
