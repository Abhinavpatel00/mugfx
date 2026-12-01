#include "barrier.h"

#define SHADER_STAGES (STAGE_VERTEX | STAGE_FRAGMENT | STAGE_COMPUTE | STAGE_TASK | STAGE_MESH)

static VkPipelineStageFlags2 shader_stages(StageFlags stages) {
    VkPipelineStageFlags2 result = 0;
    if (stages & STAGE_VERTEX)   result |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    if (stages & STAGE_FRAGMENT) result |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    if (stages & STAGE_COMPUTE)  result |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    if (stages & STAGE_TASK)     result |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT;
    if (stages & STAGE_MESH)     result |= VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
    return result;
}

bool buffer_use_scope(BufferUse use, BarrierScope *out) {
    if (!out || use.access < ACC_READ || use.access > ACC_RW) return false;
    BarrierScope scope = {0};
    const bool read = use.access == ACC_READ || use.access == ACC_RW;
    const bool write = use.access == ACC_WRITE || use.access == ACC_RW;
    switch (use.kind) {
    case BUFFER_ACCESS_VERTEX:
    case BUFFER_ACCESS_INDEX:
        if (use.stages != STAGE_VERTEX_INPUT || write) return false;
        scope.stages = use.kind == BUFFER_ACCESS_VERTEX
            ? VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT
            : VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
        scope.read_access = use.kind == BUFFER_ACCESS_VERTEX
            ? VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT : VK_ACCESS_2_INDEX_READ_BIT;
        break;
    case BUFFER_ACCESS_INDIRECT:
        if (use.stages != STAGE_INDIRECT || write) return false;
        scope.stages = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        scope.read_access = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
        break;
    case BUFFER_ACCESS_SHADER:
    case BUFFER_ACCESS_UNIFORM:
    case BUFFER_ACCESS_STORAGE:
        if (!use.stages || ((unsigned)use.stages & ~(unsigned)SHADER_STAGES)) return false;
        if (write && use.kind != BUFFER_ACCESS_STORAGE) return false;
        scope.stages = shader_stages(use.stages);
        if (read && use.kind != BUFFER_ACCESS_STORAGE)
            scope.read_access |= VK_ACCESS_2_UNIFORM_READ_BIT;
        if (read && use.kind != BUFFER_ACCESS_UNIFORM)
            scope.read_access |= VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
        if (write) scope.write_access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        break;
    default: return false;
    }
    *out = scope;
    return true;
}

static bool valid_scopes(BarrierPrior prior, BarrierScope next) {
    if (!next.stages || !(next.read_access | next.write_access)) return false;
    if (!!prior.write_stages != !!prior.write_access) return false;
    return true;
}

BarrierResult buffer_barrier(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                             BarrierPrior prior, BarrierScope next,
                             VkBufferMemoryBarrier2 *out) {
    if (!out || buffer == VK_NULL_HANDLE || !size || !valid_scopes(prior, next))
        return BARRIER_INVALID;
    if (size != VK_WHOLE_SIZE && offset > UINT64_MAX - size) return BARRIER_INVALID;
    const bool raw_waw = prior.write_stages != 0;
    const bool war = prior.read_stages != 0 && next.write_access != 0;
    if (!raw_waw && !war) return BARRIER_NONE;
    *out = (VkBufferMemoryBarrier2){
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = prior.write_stages | (war ? prior.read_stages : 0),
        .srcAccessMask = prior.write_access,
        .dstStageMask = next.stages,
        .dstAccessMask = raw_waw ? next.read_access | next.write_access : 0,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buffer, .offset = offset, .size = size
    };
    return BARRIER_NEEDED;
}

BarrierResult image_barrier(VkImage image, VkImageSubresourceRange range,
                            VkImageLayout old_layout, VkImageLayout new_layout,
                            BarrierPrior prior, BarrierScope next,
                            VkImageMemoryBarrier2 *out) {
    if (!out || image == VK_NULL_HANDLE || !range.aspectMask || !range.levelCount ||
        !range.layerCount || new_layout == VK_IMAGE_LAYOUT_UNDEFINED ||
        new_layout == VK_IMAGE_LAYOUT_PREINITIALIZED || !valid_scopes(prior, next))
        return BARRIER_INVALID;
    const bool transition = old_layout != new_layout;
    const bool raw_waw = prior.write_stages != 0;
    const bool war = prior.read_stages != 0 && (next.write_access != 0 || transition);
    if (!transition && !raw_waw && !war) return BARRIER_NONE;
    *out = (VkImageMemoryBarrier2){
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = prior.write_stages | (war ? prior.read_stages : 0),
        .srcAccessMask = prior.write_access,
        .dstStageMask = next.stages,
        .dstAccessMask = (raw_waw || transition) ? next.read_access | next.write_access : 0,
        .oldLayout = old_layout, .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = range
    };
    return BARRIER_NEEDED;
}

bool emit_barriers(PFN_vkCmdPipelineBarrier2 cmd_barrier, VkCommandBuffer command_buffer,
                   const VkBufferMemoryBarrier2 *buffers, uint32_t buffer_count,
                   const VkImageMemoryBarrier2 *images, uint32_t image_count) {
    if (!cmd_barrier || command_buffer == VK_NULL_HANDLE ||
        (buffer_count && !buffers) || (image_count && !images)) return false;
    if (!buffer_count && !image_count) return true;
    VkDependencyInfo info = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount = buffer_count, .pBufferMemoryBarriers = buffers,
        .imageMemoryBarrierCount = image_count, .pImageMemoryBarriers = images
    };
    cmd_barrier(command_buffer, &info);
    return true;
}
