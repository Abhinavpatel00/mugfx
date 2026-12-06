#define VK_USE_PLATFORM_XCB_KHR
#include <vulkan/vulkan.h>
#include "vk_mobile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <xcb/xcb.h>

static unsigned idle_calls;
VkResult __real_vkQueueWaitIdle(VkQueue);
VkResult __real_vkDeviceWaitIdle(VkDevice);
VkResult __wrap_vkQueueWaitIdle(VkQueue q) { ++idle_calls; return __real_vkQueueWaitIdle(q); }
VkResult __wrap_vkDeviceWaitIdle(VkDevice d) { ++idle_calls; return __real_vkDeviceWaitIdle(d); }
int main(int argc, char **argv) {
    assert(argc==2);
    xcb_connection_t *c=xcb_connect(NULL,NULL); assert(c && !xcb_connection_has_error(c));
    xcb_screen_t *screen=xcb_setup_roots_iterator(xcb_get_setup(c)).data;
    xcb_window_t window=xcb_generate_id(c);
    xcb_create_window(c,XCB_COPY_FROM_PARENT,window,screen->root,0,0,32,32,0,
        XCB_WINDOW_CLASS_INPUT_OUTPUT,screen->root_visual,0,NULL);
    xcb_map_window(c,window); xcb_flush(c);
    Gpu *g=gpu_create(&(GpuDesc){.width=32,.height=32,.vsync=true,.enable_validation=true,
                                .enable_async_frames=true,.enable_memory_tracking=true});
    assert(g && gpu_info(g).async_frames);
#ifdef TEST_REQUIRE_VULKAN_11
    assert(VK_API_VERSION_MAJOR(gpu_info(g).vulkan_api_version)==1 && VK_API_VERSION_MINOR(gpu_info(g).vulkan_api_version)==1);
#endif
    VkXcbSurfaceCreateInfoKHR ci={.sType=VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,.connection=c,.window=window};
    PFN_vkCreateXcbSurfaceKHR make=(PFN_vkCreateXcbSurfaceKHR)vkGetInstanceProcAddr(gpu_raw_instance(g),"vkCreateXcbSurfaceKHR");
    VkSurfaceKHR surface; assert(make && make(gpu_raw_instance(g),&ci,NULL,&surface)==VK_SUCCESS);
    assert(gpu_set_surface(g,surface));
    Buffer b=buffer_host(g,64); assert(HANDLE_VALID(b)); Range all=RANGE_AT(b,0,64), value=RANGE_AT(b,12,4);
    uint32_t zero[16]={0}; Upload *u=upload_begin(g); assert(u); upload_buffer(u, all, (DataSpan){ zero, (uint32_t)(all).size }); upload_end(g, u);
    ShaderId shader=shader_load_path(g,argv[1],STAGE_COMPUTE); assert(shader);
    Pipe pipe=pipe_compute(g,shader); assert(HANDLE_VALID(pipe));
    PassDesc desc={.kind=PASS_COMPUTE,.pipe=pipe,.buffer_count=1,.buffers={use_storage_buffer(all,ACC_RW,STAGE_COMPUTE)}};
    UploadTicket tickets[12]; Range prior[FRAMES_IN_FLIGHT]={0}; unsigned before=idle_calls;
    for (unsigned i=0; i<6; ++i) {
        assert(frame_begin(g));
        Range transient=arena_alloc(g,ARENA_TRANSIENT,4,4); assert(HANDLE_VALID(transient.buffer));
        Range alias=arena_alias(g,ARENA_TRANSIENT,transient,4,4); assert(HANDLE_VALID(alias.buffer));
        assert(!HANDLE_VALID(upload_buffer_async(g,transient,zero)) && strstr(gpu_error(g),"standalone"));
        assert(!HANDLE_VALID(upload_buffer_async(g,alias,zero)) && strstr(gpu_error(g),"standalone"));
        if (i>=FRAMES_IN_FLIGHT) {
            Range stale=prior[i%FRAMES_IN_FLIGHT];
            assert(stale.buffer.index==transient.buffer.index && stale.buffer.gen!=transient.buffer.gen);
            assert(!HANDLE_VALID(upload_buffer_async(g,stale,zero)) && strstr(gpu_error(g),"invalid buffer range"));
        }
        prior[i%FRAMES_IN_FLIGHT]=transient;
        for (unsigned j=0; j<2; ++j) {
            uint32_t x=i+100*j;
            tickets[i*2+j]=upload_buffer_async(g,value,&x); assert(HANDLE_VALID(tickets[i*2+j]));
            Pass *p=begin_pass(g,&desc); assert(p); bind_storage_buffer(p,all);
            uint32_t mode=0; dispatch(p,BYTE_SPAN(mode),1,1,1); end_pass(p);
        }
        frame_end(g); assert(idle_calls==before);
        // Even before slot reuse, a transient range must not escape its frame.
        assert(!HANDLE_VALID(upload_buffer_async(g,transient,zero)) && strstr(gpu_error(g),"standalone"));
        assert(idle_calls==before);
    }
    GpuMemoryStats pending, retired;
    assert(gpu_memory_stats(g,&pending) && pending.counters_valid && pending.live_allocations>=12);
    assert(idle_calls==before); // querying statistics does not wait for the GPU
    for (unsigned i=0; i<12; ++i) {
        assert(upload_ticket_wait(g,tickets[i],UINT64_MAX)==UPLOAD_TICKET_COMPLETE);
        assert(upload_ticket_release(g,tickets[i]));
    }
    assert(gpu_memory_stats(g,&retired) && retired.counters_valid);
    assert(pending.live_allocations==retired.live_allocations+12);
    assert(pending.live_bytes>retired.live_bytes && retired.peak_bytes>=pending.live_bytes);
    Readback *rb=readback_buffer_sync(g,all); assert(rb);
    const uint32_t *out=readback_data(g,rb).data;
    assert(out[3]==106); readback_destroy(g,rb);
    pipe_destroy(g,pipe); buffer_destroy(g,b); gpu_suspend(g);
    vkDestroySurfaceKHR(gpu_raw_instance(g),surface,NULL); gpu_destroy(g);
    xcb_destroy_window(c,window); xcb_disconnect(c);
    puts("async upload, passes, and frame-slot retirement passed"); return 0;
}
