#include "vk_mobile.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

typedef struct RefRecord { VkDeviceMemory memory; VkDeviceSize bytes; uint32_t type; } RefRecord;
static RefRecord records[GPU_MEMORY_TRACK_CAPACITY];
static uint64_t calls, failures, live_count, live_bytes, peak_count, peak_bytes;
static uint64_t type_calls[VK_MAX_MEMORY_TYPES], type_failures[VK_MAX_MEMORY_TYPES];
static uint64_t type_live[VK_MAX_MEMORY_TYPES], type_bytes[VK_MAX_MEMORY_TYPES];
static int fail_alloc, fail_bind, fail_map;
VkResult __real_vkAllocateMemory(VkDevice,const VkMemoryAllocateInfo*,const VkAllocationCallbacks*,VkDeviceMemory*);
VkResult __wrap_vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *i,const VkAllocationCallbacks *a,VkDeviceMemory *m) {
    assert(i->memoryTypeIndex<VK_MAX_MEMORY_TYPES);
    ++calls; ++type_calls[i->memoryTypeIndex];
    VkResult r;
    if (fail_alloc) { fail_alloc=0; r=VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    else r=__real_vkAllocateMemory(d,i,a,m);
    if (r!=VK_SUCCESS) { ++failures; ++type_failures[i->memoryTypeIndex]; return r; }
    uint32_t k=0; while (k<GPU_MEMORY_TRACK_CAPACITY && records[k].memory) ++k;
    assert(k<GPU_MEMORY_TRACK_CAPACITY);
    records[k]=(RefRecord){*m,i->allocationSize,i->memoryTypeIndex};
    ++live_count; ++type_live[i->memoryTypeIndex];
    live_bytes+=i->allocationSize; type_bytes[i->memoryTypeIndex]+=i->allocationSize;
    if (live_count>peak_count) peak_count=live_count;
    if (live_bytes>peak_bytes) peak_bytes=live_bytes;
    return r;
}
void __real_vkFreeMemory(VkDevice,VkDeviceMemory,const VkAllocationCallbacks*);
void __wrap_vkFreeMemory(VkDevice d,VkDeviceMemory m,const VkAllocationCallbacks *a) {
    uint32_t k=0; while (k<GPU_MEMORY_TRACK_CAPACITY && records[k].memory!=m) ++k;
    assert(k<GPU_MEMORY_TRACK_CAPACITY && m);
    RefRecord r=records[k]; records[k]=(RefRecord){0};
    assert(live_count && type_live[r.type] && live_bytes>=r.bytes && type_bytes[r.type]>=r.bytes);
    --live_count; --type_live[r.type]; live_bytes-=r.bytes; type_bytes[r.type]-=r.bytes;
    __real_vkFreeMemory(d,m,a);
}
VkResult __real_vkBindBufferMemory(VkDevice,VkBuffer,VkDeviceMemory,VkDeviceSize);
VkResult __wrap_vkBindBufferMemory(VkDevice d,VkBuffer b,VkDeviceMemory m,VkDeviceSize o) {
    if (fail_bind) { fail_bind=0; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    return __real_vkBindBufferMemory(d,b,m,o);
}
VkResult __real_vkMapMemory(VkDevice,VkDeviceMemory,VkDeviceSize,VkDeviceSize,VkMemoryMapFlags,void**);
VkResult __wrap_vkMapMemory(VkDevice d,VkDeviceMemory m,VkDeviceSize o,VkDeviceSize s,VkMemoryMapFlags f,void **p) {
    if (fail_map) { fail_map=0; return VK_ERROR_MEMORY_MAP_FAILED; }
    return __real_vkMapMemory(d,m,o,s,f,p);
}
static GpuMemoryStats check(Gpu *g) {
    GpuMemoryStats s; assert(gpu_memory_stats(g,&s));
    assert(s.tracking_enabled && s.counters_valid && s.memory_type_count && s.memory_heap_count);
    assert(s.max_memory_allocation_count);
    assert(s.allocation_calls==calls && s.allocation_failures==failures);
    assert(s.live_allocations==live_count && s.live_bytes==live_bytes);
    assert(s.peak_allocations==peak_count && s.peak_bytes==peak_bytes);
    uint64_t sum_live=0,sum_bytes=0;
    for (uint32_t i=0;i<s.memory_type_count;++i) {
        GpuMemoryTypeStats t=s.types[i]; assert(t.heap_index<s.memory_heap_count);
        assert(t.allocation_calls==type_calls[i] && t.allocation_failures==type_failures[i]);
        assert(t.live_allocations==type_live[i] && t.live_bytes==type_bytes[i]);
        assert(t.peak_allocations>=t.live_allocations && t.peak_bytes>=t.live_bytes);
        sum_live+=t.live_allocations; sum_bytes+=t.live_bytes;
    }
    assert(sum_live==s.live_allocations && sum_bytes==s.live_bytes);
    return s;
}
int main(void) {
    GpuMemoryStats s;
    assert(!gpu_memory_stats(NULL,&s));
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    assert(!gpu_memory_stats(g,NULL)); assert(gpu_memory_stats(g,&s));
    assert(!s.tracking_enabled && !s.counters_valid && s.memory_type_count && s.memory_heap_count);
    Buffer disabled=buffer_host(g,256); assert(HANDLE_VALID(disabled));
    assert(gpu_memory_stats(g,&s) && !s.counters_valid);
    buffer_destroy(g,disabled); assert(gpu_try_destroy(g)); assert(!live_count && !live_bytes);
    calls=failures=peak_count=peak_bytes=0;
    memset(type_calls,0,sizeof type_calls); memset(type_failures,0,sizeof type_failures);
    g=gpu_create(&(GpuDesc){.enable_validation=true,.enable_async_frames=true,.enable_memory_tracking=true}); assert(g);
#ifdef TEST_REQUIRE_VULKAN_11
    assert(VK_API_VERSION_MAJOR(gpu_info(g).vulkan_api_version)==1 && VK_API_VERSION_MINOR(gpu_info(g).vulkan_api_version)==1);
#endif
    check(g);
    Buffer host=buffer_host(g,256), device=buffer_device(g,4096);
    assert(HANDLE_VALID(host) && HANDLE_VALID(device)); s=check(g);
    assert(s.live_allocations>=1 && s.live_bytes>=4352);
    for (uint32_t i=0;i<s.memory_type_count;++i) if (s.types[i].live_allocations)
        assert(s.types[i].property_flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    Image image=image_create(g,&(ImageDesc){.width=8,.height=8,.format=FMT_RGBA8_UNORM,.usage=IMG_SAMPLED|IMG_XFER_DST});
    assert(HANDLE_VALID(image)); check(g);
    uint8_t bytes[256]; memset(bytes,42,sizeof bytes);
    UploadTicket ticket=upload_buffer_async(g,RANGE_AT(device,0,sizeof bytes),bytes); assert(HANDLE_VALID(ticket));
    s=check(g); assert(s.live_allocations>=2);
    assert(upload_ticket_wait(g,ticket,UINT64_MAX)==UPLOAD_TICKET_COMPLETE); check(g);
    assert(upload_ticket_release(g,ticket)); check(g);
    fail_alloc=1; assert(!HANDLE_VALID(buffer_host(g,16u*1024u*1024u))); assert(!fail_alloc); check(g);
    fail_bind=1; assert(!HANDLE_VALID(buffer_host(g,64))); assert(!fail_bind); check(g);
    fail_map=1; assert(!HANDLE_VALID(buffer_host(g,16u*1024u*1024u))); assert(!fail_map); check(g);
    image_destroy(g,image); buffer_destroy(g,host); buffer_destroy(g,device);
    s=check(g); assert(s.live_allocations>=1);
    gpu_trim(g);
    s=check(g); assert(!s.live_allocations && !s.live_bytes && s.allocation_failures==1);
    printf("memory tracking: calls=%" PRIu64 ", failures=%" PRIu64 ", peak bytes=%" PRIu64 ", types=%u\n",
           s.allocation_calls,s.allocation_failures,s.peak_bytes,s.memory_type_count);
    assert(gpu_try_destroy(g)); assert(!live_count && !live_bytes);
    return 0;
}
