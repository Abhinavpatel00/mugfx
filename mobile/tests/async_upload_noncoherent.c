#include "vk_mobile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int fail_next;
static unsigned flushes;
VkResult __real_vkFlushMappedMemoryRanges(VkDevice, uint32_t, const VkMappedMemoryRange *);
VkResult __wrap_vkFlushMappedMemoryRanges(VkDevice d, uint32_t n, const VkMappedMemoryRange *ranges) {
    ++flushes; if (fail_next) { fail_next=0; return VK_ERROR_OUT_OF_HOST_MEMORY; }
    return __real_vkFlushMappedMemoryRanges(d,n,ranges);
}
int main(void) {
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
#ifdef TEST_REQUIRE_VULKAN_11
    assert(VK_API_VERSION_MAJOR(gpu_info(g).vulkan_api_version)==1 && VK_API_VERSION_MINOR(gpu_info(g).vulkan_api_version)==1);
#endif
    Buffer b=buffer_device(g,16); assert(HANDLE_VALID(b)); Range r=RANGE_AT(b,0,16);
    uint32_t bytes[4]={1,2,3,4}; fail_next=1;
    assert(!HANDLE_VALID(upload_buffer_async(g,r,bytes))); assert(strstr(gpu_error(g),"flush failed"));
    UploadTicket t=upload_buffer_async(g,r,bytes); assert(HANDLE_VALID(t) && flushes==2);
    assert(upload_ticket_wait(g,t,UINT64_MAX)==UPLOAD_TICKET_COMPLETE); assert(upload_ticket_release(g,t));
    Readback *rb=readback_buffer_sync(g,r); assert(rb && !memcmp(readback_data(g,rb).data,bytes,sizeof bytes));
    readback_destroy(g,rb); buffer_destroy(g,b); assert(gpu_try_destroy(g));
    puts("simulated noncoherent staging flush and failure passed"); return 0;
}
