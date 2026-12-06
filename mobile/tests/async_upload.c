#include "vk_mobile.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail_submit, fail_fence, fail_alloc, fail_map, fail_end, fail_begin, fail_buffer;
static int fake_poll, fake_wait, fail_idle;
static unsigned submits, idle_waits, queue_waits, frees, buffer_destroys;
VkResult __real_vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);
VkResult __wrap_vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    ++submits; if (fail_submit) { int r=fail_submit; fail_submit=0; return r==2 ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY; }
    return __real_vkQueueSubmit(q,n,s,f);
}
VkResult __real_vkDeviceWaitIdle(VkDevice);
VkResult __wrap_vkDeviceWaitIdle(VkDevice d) {
    ++idle_waits;
    if (fail_idle) {
        int r=fail_idle; fail_idle=0;
        if (r==2) { assert(__real_vkDeviceWaitIdle(d)==VK_SUCCESS); return VK_ERROR_DEVICE_LOST; }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return __real_vkDeviceWaitIdle(d);
}
VkResult __real_vkQueueWaitIdle(VkQueue);
VkResult __wrap_vkQueueWaitIdle(VkQueue q) { ++queue_waits; return __real_vkQueueWaitIdle(q); }
VkResult __real_vkCreateFence(VkDevice, const VkFenceCreateInfo *, const VkAllocationCallbacks *, VkFence *);
VkResult __wrap_vkCreateFence(VkDevice d, const VkFenceCreateInfo *i, const VkAllocationCallbacks *a, VkFence *f) {
    if (fail_fence) { fail_fence=0; return VK_ERROR_OUT_OF_HOST_MEMORY; } return __real_vkCreateFence(d,i,a,f);
}
VkResult __real_vkAllocateMemory(VkDevice, const VkMemoryAllocateInfo *, const VkAllocationCallbacks *, VkDeviceMemory *);
VkResult __wrap_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    if (fail_alloc) { fail_alloc=0; return VK_ERROR_OUT_OF_HOST_MEMORY; } return __real_vkAllocateMemory(d,i,a,m);
}
VkResult __real_vkMapMemory(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void **);
VkResult __wrap_vkMapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize s, VkMemoryMapFlags f, void **p) {
    if (fail_map) { fail_map=0; return VK_ERROR_MEMORY_MAP_FAILED; } return __real_vkMapMemory(d,m,o,s,f,p);
}
VkResult __real_vkCreateBuffer(VkDevice, const VkBufferCreateInfo *, const VkAllocationCallbacks *, VkBuffer *);
VkResult __wrap_vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a, VkBuffer *b) {
    if (fail_buffer) { fail_buffer=0; return VK_ERROR_OUT_OF_HOST_MEMORY; } return __real_vkCreateBuffer(d,i,a,b);
}
VkResult __real_vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo *);
VkResult __wrap_vkBeginCommandBuffer(VkCommandBuffer b, const VkCommandBufferBeginInfo *i) {
    if (fail_begin) { fail_begin=0; return VK_ERROR_OUT_OF_HOST_MEMORY; } return __real_vkBeginCommandBuffer(b,i);
}
VkResult __real_vkEndCommandBuffer(VkCommandBuffer);
VkResult __wrap_vkEndCommandBuffer(VkCommandBuffer b) {
    if (fail_end) { fail_end=0; return VK_ERROR_OUT_OF_HOST_MEMORY; } return __real_vkEndCommandBuffer(b);
}
VkResult __real_vkGetFenceStatus(VkDevice, VkFence);
VkResult __wrap_vkGetFenceStatus(VkDevice d, VkFence f) {
    if (fake_poll) { int r=fake_poll; fake_poll=0; return r==3 ? VK_ERROR_DEVICE_LOST : r==2 ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_NOT_READY; }
    return __real_vkGetFenceStatus(d,f);
}
VkResult __real_vkWaitForFences(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t);
VkResult __wrap_vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) {
    if (fake_wait) { int r=fake_wait; fake_wait=0; return r==2 ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_TIMEOUT; }
    return __real_vkWaitForFences(d,n,f,all,t);
}
void __real_vkFreeCommandBuffers(VkDevice, VkCommandPool, uint32_t, const VkCommandBuffer *);
void __wrap_vkFreeCommandBuffers(VkDevice d, VkCommandPool p, uint32_t n, const VkCommandBuffer *b) {
    frees += n; __real_vkFreeCommandBuffers(d,p,n,b);
}
void __real_vkDestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks *);
void __wrap_vkDestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks *a) {
    ++buffer_destroys; __real_vkDestroyBuffer(d,b,a);
}
static void check_readback(Gpu *g, Range r, const void *expected) {
    Readback *rb=readback_buffer_sync(g,r); assert(rb);
    DataSpan data=readback_data(g,rb); assert(data.size==r.size && !memcmp(data.data,expected,data.size));
    readback_destroy(g,rb);
}
int main(int argc, char **argv) {
    assert(argc==2);
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true, .enable_async_frames=true}); assert(g);
#ifdef TEST_REQUIRE_VULKAN_11
    assert(VK_API_VERSION_MAJOR(gpu_info(g).vulkan_api_version)==1 && VK_API_VERSION_MINOR(gpu_info(g).vulkan_api_version)==1);
#endif
    Buffer b=buffer_create(g,&(BufferDesc){.size=128,.usage=BUF_DEVICE,.host_visible=true}); assert(HANDLE_VALID(b));
    Range all=RANGE_AT(b,0,128), small=RANGE_AT(b,12,4); uint32_t values[32]={0};
    Upload *u=upload_begin(g); assert(u); upload_buffer(u, all, (DataSpan){ values, (uint32_t)(all).size });
    assert(!HANDLE_VALID(upload_buffer_async(g,small,values))); upload_end(g, u);
    ShaderId shader=shader_load_path(g,argv[1],STAGE_COMPUTE); assert(shader);
    Pipe pipe=pipe_compute(g,shader); assert(HANDLE_VALID(pipe));
    unsigned qi=queue_waits, di=idle_waits, su=submits;
    values[3]=41;
    UploadTicket t=upload_buffer_async(g,small,&values[3]); assert(HANDLE_VALID(t));
    assert(submits==su+1 && queue_waits==qi && idle_waits==di); // submit did not wait
    values[3]=99; // source copied before the API returned
    unsigned pending_frees=frees, pending_destroys=buffer_destroys;
    fake_poll=1; assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_PENDING);
    assert(!upload_ticket_release(g,t));
    uint64_t prior_waits=frame_stats(g).waits.upload_fence_calls;
    fake_wait=1; assert(upload_ticket_wait(g,t,1)==UPLOAD_TICKET_PENDING);
    fake_wait=2; assert(upload_ticket_wait(g,t,1)==UPLOAD_TICKET_ERROR);
    fake_poll=2; assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_ERROR);
    assert(frame_stats(g).waits.upload_fence_calls==prior_waits+2);
    assert(frees==pending_frees && buffer_destroys==pending_destroys);
    // A consuming pass is submitted before waiting on the ticket.
    PassDesc d={.kind=PASS_COMPUTE,.pipe=pipe,.buffer_count=1,
        .buffers={use_storage_buffer(all,ACC_RW,STAGE_COMPUTE)}};
    Pass *p=begin_pass(g,&d); assert(p);
    assert(!HANDLE_VALID(upload_buffer_async(g,small,values)));
    bind_storage_buffer(p,all);
    uint32_t mode=0; dispatch(p,BYTE_SPAN(mode),1,1,1); end_pass(p);
    assert(upload_ticket_wait(g,t,UINT64_MAX)==UPLOAD_TICKET_COMPLETE);
    assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_COMPLETE);
    assert(upload_ticket_release(g,t)); assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_ERROR);
    values[3]=42; check_readback(g,all,values);
    // Repeated overlapping transfers are ordered; completed tickets stay valid
    // until explicit release, including after device idle.
    UploadTicket tickets[MAX_UPLOAD_TICKETS];
    for (uint32_t i=0; i<MAX_UPLOAD_TICKETS; ++i) {
        uint32_t x=100+i; tickets[i]=upload_buffer_async(g,small,&x); assert(HANDLE_VALID(tickets[i]));
    }
    assert(!HANDLE_VALID(upload_buffer_async(g,small,values))); assert(strstr(gpu_error(g),"ticket capacity"));
    gpu_wait_idle(g);
    for (uint32_t i=0; i<MAX_UPLOAD_TICKETS; ++i) {
        assert(upload_ticket_poll(g,tickets[i])==UPLOAD_TICKET_COMPLETE);
        assert(upload_ticket_release(g,tickets[i]));
    }
    values[3]=100+MAX_UPLOAD_TICKETS-1; check_readback(g,all,values);
    assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(b,127,2),values)));
    assert(!HANDLE_VALID(upload_buffer_async(g,small,NULL)));
    Range arena=arena_alloc(g,ARENA_DEVICE,4,4), staging=arena_alloc(g,ARENA_STAGING,4,4);
    assert(HANDLE_VALID(arena.buffer) && HANDLE_VALID(staging.buffer));
    Range arena_alias_range=arena_alias(g,ARENA_DEVICE,arena,4,4);
    Range staging_alias_range=arena_alias(g,ARENA_STAGING,staging,4,4);
    assert(HANDLE_VALID(arena_alias_range.buffer) && HANDLE_VALID(staging_alias_range.buffer));
    unsigned rejected_submits=submits, rejected_idle=idle_waits, rejected_queue=queue_waits;
    fail_buffer=1; // a rejected range must not even create staging
    Range forbidden[]={arena,arena_alias_range,staging,staging_alias_range};
    for (unsigned i=0;i<sizeof forbidden/sizeof forbidden[0];++i) {
        assert(!HANDLE_VALID(upload_buffer_async(g,forbidden[i],values)));
        assert(strstr(gpu_error(g),"standalone"));
    }
    assert(fail_buffer && submits==rejected_submits && idle_waits==rejected_idle && queue_waits==rejected_queue);
    assert(!HANDLE_VALID(upload_buffer_async(g,small,values))); // consumes the injected creation failure
    assert(!fail_buffer);
    fail_fence=1; assert(!HANDLE_VALID(upload_buffer_async(g,small,values)));
    fail_begin=1; assert(!HANDLE_VALID(upload_buffer_async(g,small,values)));
    fail_end=1; assert(!HANDLE_VALID(upload_buffer_async(g,small,values)));
    fail_submit=1; assert(!HANDLE_VALID(upload_buffer_async(g,small,values)));
    check_readback(g,all,values); // failed submissions did not alter destination
    t=upload_buffer_async(g,small,&values[3]); assert(HANDLE_VALID(t));
    assert(upload_ticket_wait(g,t,UINT64_MAX)==UPLOAD_TICKET_COMPLETE); assert(upload_ticket_release(g,t));
    // The fence and copy-to-host barrier allow direct coherent CPU reads when
    // no later GPU work uses this range, without a device-wide idle wait.
    assert(((const uint32_t *)buffer_info(g,b).mapped)[3]==values[3]);
    // Large upload exceeds default 8 MiB synchronous image staging capacity.
    size_t n=20u*1024u*1024u+3; uint8_t *bytes=malloc(n), *expected=malloc(n); assert(bytes && expected);
    for (size_t i=0; i<n; ++i) bytes[i]=(uint8_t)(i*13u+7u);
    memcpy(expected,bytes,n);
    Buffer large=buffer_create(g,&(BufferDesc){.size=n+5,.usage=BUF_DEVICE}); assert(HANDLE_VALID(large));
    fail_alloc=1; assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(large,2,n),bytes))); assert(!fail_alloc);
    fail_map=1; assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(large,2,n),bytes))); assert(!fail_map);
    t=upload_buffer_async(g,RANGE_AT(large,2,n),bytes); assert(HANDLE_VALID(t)); memset(bytes,0,n);
    assert(upload_ticket_wait(g,t,UINT64_MAX)==UPLOAD_TICKET_COMPLETE); assert(upload_ticket_release(g,t));
    check_readback(g,RANGE_AT(large,2,n),expected);
    free(bytes); free(expected); buffer_destroy(g,large);
    // Destroying a destination waits and retires tickets; ticket stays complete.
    t=upload_buffer_async(g,small,&values[3]); assert(HANDLE_VALID(t));
    buffer_destroy(g,b); assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_COMPLETE); assert(upload_ticket_release(g,t));
    pipe_destroy(g,pipe); gpu_destroy(g);
    // An idle error cannot free potentially in-flight upload resources. The
    // caller retains Gpu and can retry destruction.
    g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    b=buffer_host(g,16); assert(HANDLE_VALID(b)); t=upload_buffer_async(g,RANGE_AT(b,0,4),values); assert(HANDLE_VALID(t));
    unsigned f=frees, bd=buffer_destroys; fail_idle=1; assert(!gpu_try_destroy(g));
    assert(frees==f && buffer_destroys==bd); assert(strstr(gpu_error(g),"vkDeviceWaitIdle"));
    assert(gpu_try_destroy(g));
    // A device-lost submission retains potentially pending objects until idle,
    // rejects further async submissions, and never publishes a success ticket.
    g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    b=buffer_host(g,16); assert(HANDLE_VALID(b)); f=frees; bd=buffer_destroys;
    fail_submit=2; assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(b,0,4),values)));
    assert(frees==f && buffer_destroys==bd);
    assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(b,0,4),values)));
    gpu_wait_idle(g); assert(frees==f+1 && buffer_destroys==bd+1); gpu_destroy(g);
    // A fence device-loss result never becomes a successful ticket; resources
    // remain until the real idle wait establishes completion.
    g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    b=buffer_host(g,16); assert(HANDLE_VALID(b)); t=upload_buffer_async(g,RANGE_AT(b,0,4),values); assert(HANDLE_VALID(t));
    f=frees; bd=buffer_destroys; fake_poll=3;
    assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_ERROR);
    assert(!upload_ticket_release(g,t)); assert(frees==f && buffer_destroys==bd);
    assert(!HANDLE_VALID(upload_buffer_async(g,RANGE_AT(b,0,4),values)));
    gpu_wait_idle(g); assert(frees==f+1 && buffer_destroys==bd+1);
    assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_ERROR); assert(gpu_try_destroy(g));
    // The device-lost idle result retires resources but never reports success.
    g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    b=buffer_host(g,16); assert(HANDLE_VALID(b)); t=upload_buffer_async(g,RANGE_AT(b,0,4),values); assert(HANDLE_VALID(t));
    f=frees; bd=buffer_destroys; fail_idle=2; gpu_wait_idle(g);
    assert(frees==f+1 && buffer_destroys==bd+1);
    assert(upload_ticket_poll(g,t)==UPLOAD_TICKET_ERROR); assert(gpu_try_destroy(g));
    puts("asynchronous buffer upload ticket checks passed");
    return 0;
}
