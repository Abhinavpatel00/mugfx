#include "vk_mobile.h"
#include <stdint.h>
#include <stdio.h>
#include <assert.h>

int main(int argc, char **argv) {
    assert(argc == 3);
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    Buffer b=buffer_host(g,256); assert(HANDLE_VALID(b)); Range r=RANGE(b,256);
    Buffer indirect=buffer_create(g,&(BufferDesc){.size=128,.usage=BUF_INDEX|BUF_INDIRECT}); assert(HANDLE_VALID(indirect));
    Range ir=RANGE_AT(indirect,0,6), dr=RANGE_AT(indirect,16,32), idr=RANGE_AT(indirect,48,40), cr=RANGE_AT(indirect,96,4);
    uint32_t zero[64]={0}, count=1; uint16_t indices[3]={0,1,2};
    VkDrawIndirectCommand draws[2]={{3,1,0,0},{3,1,0,0}};
    VkDrawIndexedIndirectCommand indexed[2]={{3,1,0,0,0},{3,1,0,0,0}};
    Upload *u=upload_begin(g); assert(u); upload_buffer(u, r, (DataSpan){ zero, (uint32_t)(r).size }); upload_buffer(u, ir, (DataSpan){ indices, (uint32_t)(ir).size });
    upload_buffer(u, dr, (DataSpan){ draws, (uint32_t)(dr).size }); upload_buffer(u, idr, (DataSpan){ indexed, (uint32_t)(idr).size }); upload_buffer(u, cr, (DataSpan){ &count, (uint32_t)(cr).size }); upload_end(g, u);
    ShaderId v=shader_load_path(g,argv[1],STAGE_VERTEX), f=shader_load_path(g,argv[2],STAGE_FRAGMENT); assert(v&&f);
    DrawState state=draw_state_opaque(SC_1,CULL_NONE);
    PassFormat fmt={.colors={FMT_RGBA8_UNORM},.color_count=1,.subpass_count=2,.subpass_color_masks={1,1}};
    Pipe pipe=pipe_create(g,&(PipeDesc){.vertex=v,.fragment=f,.state=state,.format=fmt});
    fmt.subpass_index=1; Pipe pipe2=pipe_create(g,&(PipeDesc){.vertex=v,.fragment=f,.state=state,.format=fmt});
    assert(HANDLE_VALID(pipe) && HANDLE_VALID(pipe2));
    Image img=image_create(g,&(ImageDesc){.width=8,.height=8,.format=FMT_RGBA8_UNORM,.usage=IMG_ATTACH|IMG_SAMPLED|IMG_XFER_SRC}); assert(HANDLE_VALID(img));
    PassDesc d={.kind=PASS_GRAPHICS,.pipe=pipe,.state=state,.width=8,.height=8,.color_count=1,
        .colors={attach_clear(img,0,0,0,1)},.subpass_count=2,
        .subpasses={{.pipe=pipe,.state=state,.color_write_mask=1},{.pipe=pipe2,.state=state,.color_write_mask=1}},.buffer_count=5,.buffers={use_storage_buffer(r,ACC_RW,STAGE_FRAGMENT),
            use_index_read(ir),use_indirect_read(dr),use_indirect_read(idr),use_indirect_read(cr)}};
    Pass *p=begin_pass(g,&d); if(!p){fprintf(stderr,"%s\n",gpu_error(g));return 1;}
    bind_storage_buffer(p,r); draw(p,SPAN_NIL,3,1); draw(p,SPAN_NIL,3,1);
    next_subpass(p); draw(p,SPAN_NIL,3,1); draw(p,SPAN_NIL,3,1);
    unsigned expected=4;
    end_pass(p);
    Readback *rb=readback_buffer_sync(g,r); assert(rb); const uint32_t *x=readback_data(g,rb).data;
    for(int i=0;i<64;i++) if(x[i]!=expected){fprintf(stderr,"storage %d: %u\n",i,x[i]);return 2;}
    readback_destroy(g,rb); rb=readback_image_sync(g,SUB(img)); assert(rb);
    const unsigned char *pixels=readback_data(g,rb).data;
    for(int i=0;i<64;i++) if(pixels[4*i] || pixels[4*i+1]!=255 || pixels[4*i+2] || pixels[4*i+3]!=255) {
        fprintf(stderr,"pixel %d: %u %u %u %u\n",i,pixels[4*i],pixels[4*i+1],pixels[4*i+2],pixels[4*i+3]);return 3;
    }
    readback_destroy(g,rb); image_destroy(g,img); pipe_destroy(g,pipe); pipe_destroy(g,pipe2); buffer_destroy(g,b); buffer_destroy(g,indirect); gpu_destroy(g);
    puts("graphics storage multi-draw synchronization passed"); return 0;
}
