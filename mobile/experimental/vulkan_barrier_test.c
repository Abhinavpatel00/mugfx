// Real Vulkan smoke test: fill -> synchronized copy -> host readback.
// Exercises the buffer tracker and synchronization2, not the renderer.
#include "buffer_tracker.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)
#define VK_OK(x) REQUIRE((x) == VK_SUCCESS)

typedef struct TestBuffer { VkBuffer buffer; VkDeviceMemory memory; } TestBuffer;
static bool make_buffer(VkPhysicalDevice physical, VkDevice device, TestBuffer *out) {
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 256, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    if (vkCreateBuffer(device, &info, NULL, &out->buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, out->buffer, &req);
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) &&
            (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) { type = i; break; }
    if (type == UINT32_MAX) return false;
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = req.size, .memoryTypeIndex = type };
    if (vkAllocateMemory(device, &alloc, NULL, &out->memory) != VK_SUCCESS) return false;
    return vkBindBufferMemory(device, out->buffer, out->memory, 0) == VK_SUCCESS;
}
int main(void) {
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                               .pApplicationName = "barrier smoke test", .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance instance;
    VK_OK(vkCreateInstance(&create, NULL, &instance));
    uint32_t count = 0;
    VK_OK(vkEnumeratePhysicalDevices(instance, &count, NULL));
    REQUIRE(count > 0);
    VkPhysicalDevice *devices = calloc(count, sizeof(*devices)); REQUIRE(devices);
    VK_OK(vkEnumeratePhysicalDevices(instance, &count, devices));
    VkPhysicalDevice physical = devices[0]; free(devices);
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    REQUIRE(props.apiVersion >= VK_API_VERSION_1_3);
    VkPhysicalDeviceSynchronization2Features sync = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &sync };
    vkGetPhysicalDeviceFeatures2(physical, &features);
    REQUIRE(sync.synchronization2);
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(physical, &nq, NULL);
    VkQueueFamilyProperties *qprops = calloc(nq, sizeof(*qprops)); REQUIRE(qprops);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &nq, qprops);
    uint32_t family = UINT32_MAX;
    for (uint32_t i = 0; i < nq; ++i)
        if (qprops[i].queueCount && (qprops[i].queueFlags & VK_QUEUE_TRANSFER_BIT)) { family = i; break; }
    free(qprops); REQUIRE(family != UINT32_MAX);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    VkPhysicalDeviceSynchronization2Features enable = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,
                                                         .synchronization2 = VK_TRUE };
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &enable,
                               .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi };
    VkDevice device; VK_OK(vkCreateDevice(physical, &di, NULL, &device));
    PFN_vkCmdPipelineBarrier2 barrier = (PFN_vkCmdPipelineBarrier2)vkGetDeviceProcAddr(device, "vkCmdPipelineBarrier2");
    REQUIRE(barrier);
    VkQueue queue; vkGetDeviceQueue(device, family, 0, &queue);
    TestBuffer src = {0}, dst = {0};
    REQUIRE(make_buffer(physical, device, &src) && make_buffer(physical, device, &dst));
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    VkCommandPool pool; VK_OK(vkCreateCommandPool(device, &pi, NULL, &pool));
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb; VK_OK(vkAllocateCommandBuffers(device, &ai, &cb));
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VK_OK(vkBeginCommandBuffer(cb, &begin));
    BufferTracker *t = buffer_tracker_create(); REQUIRE(t);
    REQUIRE(buffer_tracker_register(t, src.buffer, 256) && buffer_tracker_register(t, dst.buffer, 256));
    BarrierScope transfer_write = { .stages = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                    .write_access = VK_ACCESS_2_TRANSFER_WRITE_BIT };
    BarrierScope transfer_read = { .stages = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                   .read_access = VK_ACCESS_2_TRANSFER_READ_BIT };
    BarrierScope host_read = { .stages = VK_PIPELINE_STAGE_2_HOST_BIT, .read_access = VK_ACCESS_2_HOST_READ_BIT };
    REQUIRE(buffer_tracker_use(t, cb, barrier, src.buffer, 0, 256, transfer_write));
    vkCmdFillBuffer(cb, src.buffer, 0, 256, 0x5a7ecafeu);
    REQUIRE(buffer_tracker_use(t, cb, barrier, src.buffer, 0, 256, transfer_read));
    REQUIRE(buffer_tracker_use(t, cb, barrier, dst.buffer, 0, 256, transfer_write));
    VkBufferCopy copy = { .size = 256 };
    vkCmdCopyBuffer(cb, src.buffer, dst.buffer, 1, &copy);
    REQUIRE(buffer_tracker_use(t, cb, barrier, dst.buffer, 0, 256, host_read));
    VK_OK(vkEndCommandBuffer(cb));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    VK_OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VK_OK(vkQueueWaitIdle(queue));
    void *mapped; VK_OK(vkMapMemory(device, dst.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    VkMappedMemoryRange invalidate = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                                       .memory = dst.memory, .offset = 0, .size = VK_WHOLE_SIZE };
    VK_OK(vkInvalidateMappedMemoryRanges(device, 1, &invalidate));
    for (unsigned i = 0; i < 64; ++i) REQUIRE(((uint32_t *)mapped)[i] == 0x5a7ecafeu);
    vkUnmapMemory(device, dst.memory);
    printf("Real Vulkan fill/copy/readback passed on %s (Vulkan %u.%u).\n", props.deviceName,
           VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion));
    buffer_tracker_destroy(t);
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyBuffer(device, src.buffer, NULL); vkFreeMemory(device, src.memory, NULL);
    vkDestroyBuffer(device, dst.buffer, NULL); vkFreeMemory(device, dst.memory, NULL);
    vkDestroyDevice(device, NULL); vkDestroyInstance(instance, NULL);
    return 0;
}
