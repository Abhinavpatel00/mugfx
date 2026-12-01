#include "barrier.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static unsigned calls;
static VKAPI_ATTR void VKAPI_CALL record(VkCommandBuffer cb, const VkDependencyInfo *info) {
    assert(cb != VK_NULL_HANDLE);
    assert(info->bufferMemoryBarrierCount == 1);
    assert(info->imageMemoryBarrierCount == 1);
    assert(info->pBufferMemoryBarriers[0].dstStageMask == VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT);
    assert(info->pImageMemoryBarriers[0].dstStageMask == VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    ++calls;
}

int main(void) {
    Range range = RANGE(((Buffer){1, 1}), 1024);
    BarrierScope index, vertex, uniform, storage, indirect;
    assert(buffer_use_scope(use_index_read(range), &index));
    assert(index.stages == VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT);
    assert(index.read_access == VK_ACCESS_2_INDEX_READ_BIT);
    assert(buffer_use_scope(use_vertex_input(range), &vertex));
    assert(vertex.read_access == VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT);
    assert(buffer_use_scope(use_uniform_read(range, STAGE_VERTEX), &uniform));
    assert(uniform.read_access == VK_ACCESS_2_UNIFORM_READ_BIT);
    assert(buffer_use_scope(use_write(range), &storage));
    assert(storage.write_access == VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    assert(buffer_use_scope(use_indirect_read(range), &indirect));
    BufferUse invalid = use_index_read(range);
    invalid.access = ACC_WRITE;
    assert(!buffer_use_scope(invalid, &index));
    assert(!buffer_use_scope(use_uniform_read(range, STAGE_INDIRECT), &uniform));

    VkBuffer buffer = (VkBuffer)(uintptr_t)1;
    VkImage image = (VkImage)(uintptr_t)2;
    VkCommandBuffer cb = (VkCommandBuffer)(uintptr_t)3;
    BarrierPrior compute_write = { .write_stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                   .write_access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT };
    BarrierPrior previous_read = { .read_stages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT };
    VkBufferMemoryBarrier2 b;
    assert(buffer_barrier(buffer, 16, 64, compute_write, indirect, &b) == BARRIER_NEEDED);
    assert(b.srcStageMask == VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    assert(b.srcAccessMask == VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    assert(b.dstAccessMask == VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
    assert(b.offset == 16 && b.size == 64);
    assert(buffer_barrier(buffer, 0, 64, previous_read, indirect, &b) == BARRIER_NONE);
    assert(buffer_barrier(buffer, 0, 64, previous_read, storage, &b) == BARRIER_NEEDED);
    assert(b.srcAccessMask == 0 && b.dstAccessMask == 0); // WAR: execution only
    assert(buffer_barrier(buffer, UINT64_MAX - 1, 4, previous_read, storage, &b) == BARRIER_INVALID);
    assert(buffer_barrier(buffer, 16, 64, compute_write, indirect, &b) == BARRIER_NEEDED);

    BarrierPrior depth_write = { .write_stages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                                 VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                 .write_access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT };
    BarrierScope sampled = { .stages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                             .read_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT };
    VkImageSubresourceRange sub = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                    .levelCount = 1, .layerCount = 1 };
    VkImageMemoryBarrier2 i;
    assert(image_barrier(image, sub, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                         depth_write, sampled, &i) == BARRIER_NEEDED);
    assert(i.srcStageMask == depth_write.write_stages);
    assert(i.dstStageMask == VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
    assert(i.srcAccessMask == VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    assert(image_barrier(image, sub, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                         previous_read, sampled, &i) == BARRIER_NEEDED);
    assert(i.srcStageMask == previous_read.read_stages); // UNDEFINED doesn't remove WAR
    assert(emit_barriers(record, cb, &b, 1, &i, 1));
    assert(calls == 1);
    assert(emit_barriers(record, cb, NULL, 0, NULL, 0));
    assert(calls == 1);
    assert(!emit_barriers(record, cb, NULL, 1, NULL, 0));
    puts("Barrier construction tests passed (mock command recorder; no GPU validation).");
}
