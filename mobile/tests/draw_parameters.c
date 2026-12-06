#include "vk_mobile.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc==3);
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    GpuInfo info=gpu_info(g);
    if (!info.shader_draw_parameters) {
        assert(!shader_load_path(g,argv[1],STAGE_VERTEX));
        puts("unsupported shaderDrawParameters capability rejected"); gpu_destroy(g); return 0;
    }
    ShaderId v=shader_load_path(g,argv[1],STAGE_VERTEX), f=shader_load_path(g,argv[2],STAGE_FRAGMENT); assert(v&&f);
    DrawState state=draw_state_opaque(SC_1,CULL_NONE);
    Pipe pipe=pipe_create(g,&(PipeDesc){.vertex=v,.fragment=f,.state=state,.format={.colors={FMT_RGBA8_UNORM},.color_count=1}}); assert(HANDLE_VALID(pipe));
    Image image=image_create(g,&(ImageDesc){.width=8,.height=8,.format=FMT_RGBA8_UNORM,.usage=IMG_ATTACH|IMG_SAMPLED|IMG_XFER_SRC}); assert(HANDLE_VALID(image));
    Buffer args=buffer_create(g,&(BufferDesc){.size=128,.usage=BUF_INDEX|BUF_INDIRECT}); assert(HANDLE_VALID(args));
    Range index=RANGE_AT(args,0,6), indirect=RANGE_AT(args,16,32), indexed=RANGE_AT(args,48,40), count=RANGE_AT(args,96,4);
    uint16_t indices[3]={0,1,2}; uint32_t n=2;
    uint32_t first=info.draw_indirect_first_instance?1:0;
    VkDrawIndirectCommand d[2]={{3,1,1,first},{3,1,1,first}};
    VkDrawIndexedIndirectCommand di[2]={{3,1,0,1,first},{3,1,0,1,first}};
    Upload *u=upload_begin(g); assert(u); upload_buffer(u, index, (DataSpan){ indices, (uint32_t)(index).size }); upload_buffer(u, indirect, (DataSpan){ d, (uint32_t)(indirect).size }); upload_buffer(u, indexed, (DataSpan){ di, (uint32_t)(indexed).size }); upload_buffer(u, count, (DataSpan){ &n, (uint32_t)(count).size }); upload_end(g, u);
    if (info.multi_draw_indirect) for (int mode=0;mode<(info.draw_indirect_count?3:2);++mode) {
        PassDesc pd={.kind=PASS_GRAPHICS,.pipe=pipe,.state=state,.width=8,.height=8,.color_count=1,
            .colors={attach_clear(image,0,0,0,1)},.buffer_count=3,.buffers={use_index_read(index),use_indirect_read(mode?indexed:indirect),use_indirect_read(count)}};
        Pass *p=begin_pass(g,&pd); assert(p); if(mode) { bind_index_buffer(p,index,INDEX_U16);
            if(mode==2) draw_indexed_indirect_count(p,SPAN_NIL,indexed,count,2,sizeof di[0]);
            else draw_indexed_indirect(p,SPAN_NIL,indexed,2,sizeof di[0]); }
        else { draw_indirect(p,SPAN_NIL,indirect,2,sizeof d[0]); }
        end_pass(p);
        Readback *r=readback_image_sync(g,SUB(image)); assert(r); const uint8_t *b=readback_data(g,r).data;
        for(int y=0;y<8;y++) for(int x=0;x<8;x++) { const uint8_t *px=b+4*(y*8+x);
            if(px[0]!=(x<4?255:0) || px[1]!=(x<4?0:255) || px[2]!=(first?255:0) || px[3]!=255) {
                fprintf(stderr,"mode %d pixel %d,%d: %u %u %u %u\n",mode,x,y,px[0],px[1],px[2],px[3]);return 1; }
        } readback_destroy(g,r);
    }
    if (!info.multi_draw_indirect) {
        PassDesc pd={.kind=PASS_GRAPHICS,.pipe=pipe,.state=state,.width=8,.height=8,.color_count=1,
            .colors={attach_clear(image,0,0,0,1)},.buffer_count=1,.buffers={use_indirect_read(indirect)}};
        Pass *p=begin_pass(g,&pd); assert(p); draw_indirect(p,SPAN_NIL,indirect,2,sizeof d[0]);
        assert(strstr(gpu_error(g),"DrawIndex multi-draw cannot be split")); end_pass(p);
    }
    Buffer storage=buffer_host(g,64); assert(HANDLE_VALID(storage)); Range sr=RANGE(storage,64);
    PassDesc pd={.kind=PASS_GRAPHICS,.pipe=pipe,.state=state,.width=8,.height=8,.color_count=1,
        .colors={attach_clear(image,0,0,0,1)},.buffer_count=2,.buffers={use_storage_buffer(sr,ACC_WRITE,STAGE_FRAGMENT),use_indirect_read(indirect)}};
    Pass *p=begin_pass(g,&pd); assert(p); draw_indirect(p,SPAN_NIL,indirect,2,sizeof d[0]);
    assert(strstr(gpu_error(g),"DrawIndex multi-draw cannot be split")); end_pass(p);
    buffer_destroy(g,storage); buffer_destroy(g,args); image_destroy(g,image); pipe_destroy(g,pipe); gpu_destroy(g);
    puts("DrawIndex multi-draw semantics and split rejection passed"); return 0;
}
