#ifndef GRAPHICS_BUFFER_TRACKER_H
#define GRAPHICS_BUFFER_TRACKER_H
#include "barrier.h"

// Single-queue, single-thread, recording-order tracker for non-aliasing
// VkBuffers. Record and submit in exactly tracker order. It does not handle
// host access, queue ownership transfers, aliases, render passes or images.
typedef struct BufferTracker BufferTracker;

BufferTracker *buffer_tracker_create(void);
void buffer_tracker_destroy(BufferTracker *tracker);
// Buffers must be newly created or externally synchronized before registration.
bool buffer_tracker_register(BufferTracker *tracker, VkBuffer buffer, VkDeviceSize size);
// The caller must ensure the GPU no longer uses the buffer before forgetting it.
bool buffer_tracker_forget(BufferTracker *tracker, VkBuffer buffer);

// Call immediately BEFORE recording the operation that accesses this range.
// The tracker records any necessary dependency on cb; it updates state only if
// successful. scope must accurately describe the command and use valid Vulkan
// stage/access masks. This is not valid inside a render pass in general.
bool buffer_tracker_use(BufferTracker *tracker, VkCommandBuffer cb,
                        PFN_vkCmdPipelineBarrier2 cmd_barrier,
                        VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                        BarrierScope scope);
#endif
