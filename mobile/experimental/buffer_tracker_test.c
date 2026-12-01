#include "buffer_tracker.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static unsigned calls, barrier_count;
static VkBufferMemoryBarrier2 captured[16];
static VKAPI_ATTR void VKAPI_CALL capture(VkCommandBuffer cb, const VkDependencyInfo *dep) {
    assert(cb != VK_NULL_HANDLE);
    assert(dep->bufferMemoryBarrierCount <= 16);
    assert(dep->imageMemoryBarrierCount == 0);
    ++calls;
    barrier_count = dep->bufferMemoryBarrierCount;
    for (unsigned i = 0; i < barrier_count; ++i) captured[i] = dep->pBufferMemoryBarriers[i];
}
int main(void) {
    VkBuffer b = (VkBuffer)(uintptr_t)1;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)2;
    BarrierScope write = { .stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .write_access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT };
    BarrierScope frag = { .stages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                          .read_access = VK_ACCESS_2_UNIFORM_READ_BIT };
    BarrierScope vert = { .stages = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                          .read_access = VK_ACCESS_2_UNIFORM_READ_BIT };
    BufferTracker *t = buffer_tracker_create(); assert(t);
    assert(buffer_tracker_register(t, b, 1024));
    assert(!buffer_tracker_register(t, b, 1024));
    assert(buffer_tracker_use(t, cb, capture, b, 0, 512, write));
    assert(calls == 0);
    assert(buffer_tracker_use(t, cb, capture, b, 0, 256, frag));
    assert(calls == 1 && barrier_count == 1);
    assert(captured[0].offset == 0 && captured[0].size == 256);
    assert(captured[0].srcStageMask == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    assert(captured[0].dstStageMask == VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    assert(buffer_tracker_use(t, cb, capture, b, 0, 256, frag));
    assert(calls == 1); // identical read scope already made visible
    assert(buffer_tracker_use(t, cb, capture, b, 0, 256, vert));
    assert(calls == 2); // vertex scope was not made visible
    assert(buffer_tracker_use(t, cb, capture, b, 512, 512, frag));
    assert(calls == 2); // disjoint untouched range
    assert(buffer_tracker_use(t, cb, capture, b, 0, 256, write));
    assert(calls == 3);
    assert(captured[0].srcStageMask & VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    assert(captured[0].srcStageMask & VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT);
    assert(captured[0].srcAccessMask == VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    assert(!buffer_tracker_use(t, cb, capture, b, 1000, 25, frag));
    assert(calls == 3);
    assert(buffer_tracker_forget(t, b));
    assert(!buffer_tracker_forget(t, b));
    buffer_tracker_destroy(t);
    puts("Buffer tracker interval and hazard tests passed.");
}
