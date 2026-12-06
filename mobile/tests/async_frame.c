#define VK_USE_PLATFORM_XCB_KHR
#include <vulkan/vulkan.h>
#include "vk_mobile.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <xcb/xcb.h>

static unsigned idle_calls, fence_waits;
VkResult __real_vkQueueWaitIdle(VkQueue queue);
VkResult __real_vkDeviceWaitIdle(VkDevice device);
VkResult __real_vkWaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout);
VkResult __wrap_vkQueueWaitIdle(VkQueue queue) { ++idle_calls; return __real_vkQueueWaitIdle(queue); }
VkResult __wrap_vkDeviceWaitIdle(VkDevice device) { ++idle_calls; return __real_vkDeviceWaitIdle(device); }
VkResult __wrap_vkWaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout) {
    ++fence_waits; return __real_vkWaitForFences(device,count,fences,all,timeout);
}

int main(int argc, char **argv) {
    assert(argc == 6);
    xcb_connection_t *c = xcb_connect(NULL, NULL); assert(c && !xcb_connection_has_error(c));
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
    xcb_window_t window = xcb_generate_id(c); uint32_t mask = XCB_EVENT_MASK_EXPOSURE;
    xcb_create_window(c, XCB_COPY_FROM_PARENT, window, screen->root, 0, 0, 64, 64, 0,
        XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, XCB_CW_EVENT_MASK, &mask);
    xcb_map_window(c, window); xcb_flush(c);
    Gpu *g = gpu_create(&(GpuDesc){.width=64, .height=64, .vsync=true, .enable_validation=true,
        .enable_async_frames=true, .size_of_gpu_pool=4096}); assert(g);
    VkXcbSurfaceCreateInfoKHR create = {.sType=VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
        .connection=c, .window=window}; VkSurfaceKHR surface;
    PFN_vkCreateXcbSurfaceKHR make = (PFN_vkCreateXcbSurfaceKHR)vkGetInstanceProcAddr(gpu_raw_instance(g), "vkCreateXcbSurfaceKHR");
    assert(make && make(gpu_raw_instance(g), &create, NULL, &surface) == VK_SUCCESS);
    if (!gpu_set_surface(g, surface)) { fprintf(stderr, "%s\n", gpu_error(g)); return 1; }
    ShaderId vs=shader_load_path(g,argv[1],STAGE_VERTEX), fs=shader_load_path(g,argv[2],STAGE_FRAGMENT);
    ShaderId cs=shader_load_path(g,argv[3],STAGE_COMPUTE), ims=shader_load_path(g,argv[4],STAGE_COMPUTE);
    ShaderId storage_fs=shader_load_path(g,argv[5],STAGE_FRAGMENT);
    assert(vs && fs && cs && ims && storage_fs);
    DrawState state=draw_state_opaque(SC_1,CULL_NONE);
    PassFormat fmt={.colors={frame_format(g)},.color_count=1};
    Pipe gp=pipe_create(g,&(PipeDesc){.vertex=vs,.fragment=fs,.state=state,.format=fmt});
    Pipe storage_gp=pipe_create(g,&(PipeDesc){.vertex=vs,.fragment=storage_fs,.state=state,.format=fmt});
    Pipe cp=pipe_compute(g,cs), ip=pipe_compute(g,ims); assert(HANDLE_VALID(gp)&&HANDLE_VALID(storage_gp)&&HANDLE_VALID(cp)&&HANDLE_VALID(ip));
    assert(gpu_info(g).async_frames && gpu_info(g).fragment_storage_writes);
    Buffer b=buffer_host(g,64); assert(HANDLE_VALID(b)); Range r=RANGE_AT(b,0,64);
    Image in=image_create(g,&(ImageDesc){.width=4,.height=4,.format=FMT_RGBA8_UNORM,.usage=IMG_SAMPLED|IMG_XFER_DST});
    Image out=image_create(g,&(ImageDesc){.width=4,.height=4,.format=FMT_RGBA8_UNORM,.usage=IMG_STORAGE|IMG_XFER_SRC});
    Sampler sampler=sampler_nearest_clamp(g); assert(HANDLE_VALID(in)&&HANDLE_VALID(out)&&HANDLE_VALID(sampler));
    Buffer frag=buffer_host(g,256), commands=buffer_create(g,&(BufferDesc){.size=64,.usage=BUF_INDEX|BUF_INDIRECT});
    assert(HANDLE_VALID(frag)&&HANDLE_VALID(commands));
    Range fr=RANGE(frag,256), index=RANGE_AT(commands,0,6), draws=RANGE_AT(commands,8,40), count=RANGE_AT(commands,48,4);
    uint16_t indices[3]={0,1,2}; VkDrawIndexedIndirectCommand args[2]={{3,1,0,0,0},{3,1,0,0,0}};
    uint32_t two=2, frag_zero[64]={0};
    uint32_t zero[16]={0}; unsigned char pixels[64]; for (unsigned i=0;i<64;i++) pixels[i]=(unsigned char)(i*3);
    Upload *u=upload_begin(g); assert(u); upload_buffer(u, r, (DataSpan){ zero, (uint32_t)(r).size }); upload_buffer(u, fr, (DataSpan){ frag_zero, (uint32_t)(fr).size }); upload_buffer(u, index, (DataSpan){ indices, (uint32_t)(index).size });
    upload_buffer(u, draws, (DataSpan){ args, (uint32_t)(draws).size }); upload_buffer(u, count, (DataSpan){ &two, (uint32_t)(count).size }); upload_image(u, SUB(in), (DataSpan){ pixels, sizeof pixels }); upload_end(g, u);
    unsigned before=idle_calls, before_fences=fence_waits; Buffer old[FRAMES_IN_FLIGHT]={0};
    for (unsigned i=0;i<60;i++) {
        if (!frame_begin(g)) { fprintf(stderr,"begin %u: %s\n",i,gpu_error(g)); return 2; }
        FrameStats fresh=frame_stats(g);
        assert(!fresh.pass_splits && !fresh.split_pass_count && !fresh.split_passes_dropped);
        unsigned expected_waits=i<FRAMES_IN_FLIGHT ? 0 : i-FRAMES_IN_FLIGHT+1;
        assert(fence_waits-before_fences == expected_waits);
        Range tmp=arena_alloc(g,ARENA_TRANSIENT,64,16); assert(HANDLE_VALID(tmp.buffer));
        unsigned slot=i%FRAMES_IN_FLIGHT;
        if (i>=FRAMES_IN_FLIGHT) { assert(tmp.buffer.index==old[slot].index); assert(tmp.buffer.gen!=old[slot].gen); }
        else for (unsigned j=0;j<i;j++) assert(tmp.buffer.index!=old[j].index);
        old[slot]=tmp.buffer;
        PassDesc d={.kind=PASS_COMPUTE,.pipe=cp,.buffer_count=1,.buffers={use_storage_buffer(r,ACC_RW,STAGE_COMPUTE)}};
        Pass *p=begin_pass(g,&d); assert(p); bind_storage_buffer(p,r); dispatch(p,SPAN_NIL,16,1,1); end_pass(p);
        PassDesc images={.kind=PASS_COMPUTE,.pipe=ip,.image_count=2,
            .images={use_image(SUB(in),ACC_READ,IMAGE_SAMPLED,STAGE_COMPUTE),use_image(SUB(out),ACC_WRITE,IMAGE_STORAGE,STAGE_COMPUTE)}};
        p=begin_pass(g,&images); assert(p); bind_sampled_image(p,SUB(in)); bind_sampler(p,sampler);
        bind_storage_image(p,SUB(out)); dispatch(p,SPAN_NIL,4,4,1); end_pass(p);
        Image frame=frame_image(g);
        PassDesc drawdesc={.kind=PASS_GRAPHICS,.pipe=gp,.state=state,.width=64,.height=64,
            .color_count=1,.colors={attach_clear(frame,0,0,0,1)}};
        p=begin_pass(g,&drawdesc); if(!p){fprintf(stderr,"draw: %s\n",gpu_error(g));return 3;}
        draw(p,SPAN_NIL,3,1); end_pass(p);
        drawdesc.colors[0]=attach_keep(frame);
        p=begin_pass(g,&drawdesc); if(!p){fprintf(stderr,"draw keep: %s\n",gpu_error(g));return 3;}
        draw(p,SPAN_NIL,3,1); end_pass(p);
        PassDesc write={.name="async-storage",.kind=PASS_GRAPHICS,.pipe=storage_gp,.state=state,.width=64,.height=64,.color_count=1,
            .colors={attach_keep(frame)},.buffer_count=4,.buffers={use_storage_buffer(fr,ACC_RW,STAGE_FRAGMENT),
                use_index_read(index),use_indirect_read(draws),use_indirect_read(count)}};
        p=begin_pass(g,&write); if(!p){fprintf(stderr,"storage pass: %s\n",gpu_error(g));return 3;}
        bind_storage_buffer(p,fr); bind_index_buffer(p,index,INDEX_U16); set_scissor(p,0,0,8,8);
        if (gpu_info(g).draw_indirect_count) draw_indexed_indirect_count(p,SPAN_NIL,draws,count,2,sizeof args[0]);
        else { draw_indexed(p,SPAN_NIL,3,1,0,0); draw_indexed(p,SPAN_NIL,3,1,0,0); }
        end_pass(p); frame_end(g);
        FrameStats stats=frame_stats(g); unsigned count_split=gpu_info(g).draw_indirect_count ? 1 : 0;
        assert(stats.pass_splits==1+count_split && stats.split_pass_count==1 && !stats.split_passes_dropped);
        assert(strcmp(stats.split_passes[0].name,"async-storage")==0 && stats.split_passes[0].storage_splits==1 &&
            stats.split_passes[0].indirect_count_splits==count_split);
        if (idle_calls != before) { fprintf(stderr,"unexpected idle call in frame %u\n",i); return 4; }
    }
    Readback *rb=readback_buffer_sync(g,r); assert(rb); const uint32_t *v=readback_data(g,rb).data;
    for(unsigned i=0;i<16;i++) if(v[i]!=60){fprintf(stderr,"bad result %u: %u\n",i,v[i]);return 5;}
    readback_destroy(g,rb); rb=readback_buffer_sync(g,fr); assert(rb); v=readback_data(g,rb).data;
    for(unsigned i=0;i<64;i++) if(v[i]!=120){fprintf(stderr,"bad fragment count %u: %u\n",i,v[i]);return 5;}
    readback_destroy(g,rb); rb=readback_image_sync(g,SUB(out)); assert(rb);
    assert(memcmp(readback_data(g,rb).data,pixels,64)==0); readback_destroy(g,rb);
    // Destroying resources and swapchain after queued frames must retire all references.
    assert(frame_begin(g));
    PassDesc extra={.kind=PASS_COMPUTE,.pipe=cp,.buffer_count=1,.buffers={use_storage_buffer(r,ACC_RW,STAGE_COMPUTE)}};
    Pass *pending=begin_pass(g,&extra); assert(pending); bind_storage_buffer(pending,r); dispatch(pending,SPAN_NIL,16,1,1); end_pass(pending);
    u=upload_begin(g); assert(u); upload_end(g, u); // idle and retire in the middle of an active frame
    pending=begin_pass(g,&extra); assert(pending); bind_storage_buffer(pending,r); dispatch(pending,SPAN_NIL,16,1,1); end_pass(pending);
    frame_end(g);
    // Suspend with an acquired frame and a submitted pass; resume must not
    // reuse an outstanding acquire semaphore or destroy in-flight objects.
    assert(frame_begin(g)); pending=begin_pass(g,&extra); assert(pending); bind_storage_buffer(pending,r);
    dispatch(pending,SPAN_NIL,16,1,1); end_pass(pending); gpu_suspend(g);
    assert(gpu_resume(g,surface,64,64)); assert(frame_begin(g)); frame_end(g);
    image_destroy(g,in); sampler_destroy(g,sampler);
    image_destroy(g,out); buffer_destroy(g,b); buffer_destroy(g,frag); buffer_destroy(g,commands);
    pipe_destroy(g,ip); pipe_destroy(g,cp); pipe_destroy(g,gp); pipe_destroy(g,storage_gp);
    gpu_suspend(g); vkDestroySurfaceKHR(gpu_raw_instance(g),surface,NULL); gpu_destroy(g);
    xcb_destroy_window(c,window); xcb_disconnect(c);
    puts("async frames, retirement, per-frame arenas and GPU dependencies passed"); return 0;
}
