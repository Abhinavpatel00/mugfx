#include "vk_mobile.h"
#include <assert.h>
#include <stdio.h>
int main(int argc,char **argv){assert(argc==3);
 Gpu *g=gpu_create(&(GpuDesc){0});assert(g);if(!gpu_info(g).multiview || gpu_info(g).max_multiview_views < 3 || !gpu_info(g).fragment_storage_writes){puts("SKIP: multiview/storage unavailable");gpu_destroy(g);return 0;}if(!(gpu_info(g).sample_counts&SC_4)){puts("SKIP: 4x unavailable");gpu_destroy(g);return 0;}
 ShaderId vs=shader_load_path(g,argv[1],STAGE_VERTEX), fs=shader_load_path(g,argv[2],STAGE_FRAGMENT);assert(vs&&fs);
 DrawState state=draw_state_opaque(SC_4,CULL_NONE);PassFormat fmt={.colors={FMT_RGBA8_UNORM},.color_count=1,.subpass_count=2,.subpass_color_masks={1,0},.resolve_mask=1}; Pipe pipe=pipe_create(g,&(PipeDesc){.vertex=vs,.fragment=fs,.state=state,.format=fmt,.view_mask=3});if(!HANDLE_VALID(pipe)){puts(gpu_error(g));return 1;}
 fmt.subpass_index=1; Pipe pipe2=pipe_create(g,&(PipeDesc){.vertex=vs,.fragment=fs,.state=state,.format=fmt,.view_mask=3}); if(!HANDLE_VALID(pipe2)){puts(gpu_error(g));return 1;}
 Image msaa=image_create(g,&(ImageDesc){.width=8,.height=8,.layers=2,.format=FMT_RGBA8_UNORM,.samples=SC_4,.usage=IMG_ATTACH,.transient=true}), out=image_create(g,&(ImageDesc){.width=8,.height=8,.layers=2,.format=FMT_RGBA8_UNORM,.usage=IMG_ATTACH|IMG_SAMPLED|IMG_XFER_SRC});assert(HANDLE_VALID(msaa)&&HANDLE_VALID(out));
 Attach attachment=attach_msaa_transient(msaa,out,0,0,0,1);attachment.image=SUB_LAYERS(msaa,0,2);attachment.resolve=SUB_LAYERS(out,0,2);Buffer dummy=buffer_host(g,64);assert(HANDLE_VALID(dummy));Range dr=RANGE(dummy,64);PassDesc d={.kind=PASS_GRAPHICS,.pipe=pipe,.state=state,.width=8,.height=8,.view_mask=3,.color_count=1,.colors={attachment},.buffer_count=1,.buffers={use_storage_buffer(dr,ACC_RW,STAGE_FRAGMENT)},.subpass_count=2,.subpasses={{.pipe=pipe,.state=state,.color_write_mask=1},{.pipe=pipe2,.state=state,.color_write_mask=0}}};
 Pass *p=begin_pass(g,&d);if(!p){puts(gpu_error(g));return 1;}draw(p,SPAN_NIL,3,1);draw(p,SPAN_NIL,3,1);next_subpass(p);draw(p,SPAN_NIL,3,1);draw(p,SPAN_NIL,3,1);end_pass(p);
 for(int layer=0;layer<2;layer++){ Readback *rb=readback_image_sync(g,SUB_LAYERS(out,layer,1));if(!rb){puts(gpu_error(g));return 1;}const unsigned char *bytes=readback_data(g,rb).data;
 for(int i=0;i<64;i++)if(bytes[4*i]!=255||bytes[4*i+1]!=0){fprintf(stderr,"bad %d %d %d\n",i,bytes[4*i],bytes[4*i+1]);return 2;}
 readback_destroy(g,rb);}buffer_destroy(g,dummy);image_destroy(g,out);image_destroy(g,msaa);pipe_destroy(g,pipe2);pipe_destroy(g,pipe);gpu_destroy(g);puts("multiview multi-subpass color resolve passed");
}
