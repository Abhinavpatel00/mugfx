#include "vk_mobile.h"
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc == 4);
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    Buffer b=buffer_host(g,256); assert(HANDLE_VALID(b)); Range r=RANGE(b,256);
    Buffer indirect=buffer_create(g,&(BufferDesc){.size=128,.usage=BUF_DEVICE|BUF_INDEX|BUF_INDIRECT}); assert(HANDLE_VALID(indirect));
    Range ir=RANGE_AT(indirect,0,6), dr=RANGE_AT(indirect,16,32), idr=RANGE_AT(indirect,48,40), cr=RANGE_AT(indirect,96,16);
    uint32_t zero[64]={0}, count[4]={0,1,2,7}; uint16_t indices[3]={0,1,2};
    VkDrawIndirectCommand draws[2]={{3,1,0,0},{3,1,0,0}};
    VkDrawIndexedIndirectCommand indexed[2]={{3,1,0,0,0},{3,1,0,0,0}};
    Upload *u=upload_begin(g); assert(u); upload_buffer(u, r, (DataSpan){ zero, (uint32_t)(r).size }); upload_buffer(u, ir, (DataSpan){ indices, (uint32_t)(ir).size });
    upload_buffer(u, dr, (DataSpan){ draws, (uint32_t)(dr).size }); upload_buffer(u, idr, (DataSpan){ indexed, (uint32_t)(idr).size }); upload_buffer(u, cr, (DataSpan){ count, (uint32_t)(cr).size }); upload_end(g, u);
    ShaderId generator=shader_load_path(g,argv[3],STAGE_COMPUTE); assert(generator);
    Pipe count_pipe=pipe_compute(g,generator); assert(HANDLE_VALID(count_pipe));
    Range whole=RANGE(indirect,128);
    PassDesc make_counts={.kind=PASS_COMPUTE,.pipe=count_pipe,.buffer_count=1,
        .buffers={use_storage_buffer(whole,ACC_WRITE,STAGE_COMPUTE)}};
    Pass *make=begin_pass(g,&make_counts); assert(make); bind_storage_buffer(make,whole);
    dispatch(make,SPAN_NIL,1,1,1); end_pass(make);
    ShaderId v=shader_load_path(g,argv[1],STAGE_VERTEX), f=shader_load_path(g,argv[2],STAGE_FRAGMENT); assert(v&&f);
    DrawState state=draw_state_opaque(SC_1,CULL_NONE);
    Pipe pipe=pipe_create(g,&(PipeDesc){.vertex=v,.fragment=f,.state=state,.format={.colors={FMT_RGBA8_UNORM},.color_count=1}}); assert(HANDLE_VALID(pipe));
    Image img=image_create(g,&(ImageDesc){.width=8,.height=8,.format=FMT_RGBA8_UNORM,.usage=IMG_ATTACH|IMG_SAMPLED|IMG_XFER_SRC}); assert(HANDLE_VALID(img));
    char pass_name[]="storage test";
    PassDesc d={.name=pass_name,.kind=PASS_GRAPHICS,.pipe=pipe,.state=state,.width=8,.height=8,.color_count=1,
        .colors={attach_clear(img,0,0,0,1)},.buffer_count=5,.buffers={use_storage_buffer(r,ACC_RW,STAGE_FRAGMENT),
            use_index_read(ir),use_indirect_read(dr),use_indirect_read(idr),use_indirect_read(cr)}};
    Pass *p=begin_pass(g,&d); if(!p){fprintf(stderr,"%s\n",gpu_error(g));return 1;}
    pass_name[0]='X'; // diagnostic name is owned by the backend, not this caller buffer
    bind_storage_buffer(p,r); bind_index_buffer(p,ir,INDEX_U16);
    draw(p,SPAN_NIL,3,1); draw(p,SPAN_NIL,3,1); draw_indirect(p,SPAN_NIL,dr,2,sizeof draws[0]);
    draw_indexed(p,SPAN_NIL,3,1,0,0); draw_indexed_indirect(p,SPAN_NIL,idr,2,sizeof indexed[0]);
    unsigned expected=7;
    if (gpu_info(g).draw_indirect_count) {
        draw_indexed_indirect_count(p,SPAN_NIL,idr,RANGE_AT(indirect,96,4),2,sizeof indexed[0]);
        draw_indexed_indirect_count(p,SPAN_NIL,idr,RANGE_AT(indirect,100,4),2,sizeof indexed[0]);
        draw_indexed_indirect_count(p,SPAN_NIL,idr,RANGE_AT(indirect,104,4),2,sizeof indexed[0]);
        draw_indexed_indirect_count(p,SPAN_NIL,idr,RANGE_AT(indirect,108,4),2,sizeof indexed[0]);
        expected += 5;
    }
    end_pass(p);
    FrameStats stats=frame_stats(g);
    unsigned expansions=gpu_info(g).draw_indirect_count ? 4 : 0;
    unsigned storage_splits=6 + (expansions ? 4 : 0);
    assert(stats.pass_splits == storage_splits + expansions && stats.split_pass_count == 1 && !stats.split_passes_dropped);
    SplitPassStats detail=stats.split_passes[0];
    assert(strcmp(detail.name,"storage test")==0 && detail.width==8 && detail.height==8 && detail.samples==SC_1);
    assert(detail.storage_splits==storage_splits && detail.indirect_count_splits==expansions);
    assert(detail.color_count==1 && detail.colors[0].format==FMT_RGBA8_UNORM && detail.colors[0].load==VM_CLEAR &&
        detail.colors[0].store==VM_STORE && !detail.colors[0].resolve && !detail.has_depth);
    Readback *rb=readback_buffer_sync(g,r); assert(rb); const uint32_t *x=readback_data(g,rb).data;
    for(int i=0;i<64;i++) if(x[i]!=expected){fprintf(stderr,"storage %d: %u\n",i,x[i]);return 2;}
    readback_destroy(g,rb); rb=readback_image_sync(g,SUB(img)); assert(rb);
    const unsigned char *pixels=readback_data(g,rb).data;
    for(int i=0;i<64;i++) if(pixels[4*i] || pixels[4*i+1]!=255 || pixels[4*i+2] || pixels[4*i+3]!=255) {
        fprintf(stderr,"pixel %d: %u %u %u %u\n",i,pixels[4*i],pixels[4*i+1],pixels[4*i+2],pixels[4*i+3]);return 3;
    }
    readback_destroy(g,rb);
    // Failed passes never enter the submitted-work counters, even if they
    // recorded a split before a later invalid command.
    p=begin_pass(g,&d); assert(p); bind_storage_buffer(p,r);
    draw(p,SPAN_NIL,3,1); draw(p,SPAN_NIL,3,1);
    uint32_t bad_push=0; draw(p,(DataSpan){&bad_push,3},3,1); end_pass(p);
    assert(frame_stats(g).pass_splits==stats.pass_splits && frame_stats(g).split_pass_count==1);
    // Detail overflow keeps the total and reports omitted passes.
    for (unsigned i=0;i<MAX_SPLIT_PASS_STATS+2;i++) {
        p=begin_pass(g,&d); assert(p); bind_storage_buffer(p,r);
        draw(p,SPAN_NIL,3,1); draw(p,SPAN_NIL,3,1); end_pass(p);
    }
    stats=frame_stats(g);
    assert(stats.pass_splits==storage_splits+expansions+MAX_SPLIT_PASS_STATS+2);
    assert(stats.split_pass_count==MAX_SPLIT_PASS_STATS && stats.split_passes_dropped==3);
    image_destroy(g,img); pipe_destroy(g,pipe); pipe_destroy(g,count_pipe); buffer_destroy(g,b); buffer_destroy(g,indirect); gpu_destroy(g);
    puts("graphics storage multi-draw synchronization and split telemetry passed"); return 0;
}
