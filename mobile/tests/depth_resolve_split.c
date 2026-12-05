#include "vk_mobile.h"
#include <assert.h>
#include <stdio.h>
int main(int argc, char **argv) {
    assert(argc==2); Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    GpuInfo info=gpu_info(g);
    if (!(info.sample_counts&SC_4) || !(info.depth_resolve_modes&VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) || !info.vertex_storage_writes) {
        puts("SKIP: depth resolve, 4x MSAA, or vertex storage unavailable"); gpu_destroy(g); return 0;
    }
    ShaderId vs=shader_load_path(g,argv[1],STAGE_VERTEX); assert(vs);
    DrawState st=draw_state_depth(SC_4); st.cull=CULL_NONE;
    PassFormat fmt={.depth=FMT_D32F,.depth_resolve_mode=RESOLVE_SAMPLE_0,.subpass_count=2};
    Pipe a=pipe_create(g,&(PipeDesc){.vertex=vs,.state=st,.format=fmt}); fmt.subpass_index=1;
    Pipe b=pipe_create(g,&(PipeDesc){.vertex=vs,.state=st,.format=fmt}); assert(HANDLE_VALID(a)&&HANDLE_VALID(b));
    Image ms=image_transient(g,8,8,FMT_D32F,SC_4);
    Image out=image_create(g,&(ImageDesc){.width=8,.height=8,.format=FMT_D32F,.usage=IMG_ATTACH|IMG_XFER_SRC});
    Buffer dummy=buffer_host(g,64); assert(HANDLE_VALID(ms)&&HANDLE_VALID(out)&&HANDLE_VALID(dummy));
    Attach depth=attach_transient_depth(ms,0.375f); depth.resolve=SUB(out); depth.resolve_mode=RESOLVE_SAMPLE_0;
    PassDesc desc={.kind=PASS_GRAPHICS,.pipe=a,.state=st,.width=8,.height=8,.has_depth=true,.depth=depth,
        .subpass_count=2,.subpasses={{.pipe=a,.state=st},{.pipe=b,.state=st}},
        .buffer_count=1,.buffers={use_storage_buffer(RANGE(dummy,64),ACC_WRITE,STAGE_VERTEX)}};
    Pass *p=begin_pass(g,&desc); if(!p) { puts(gpu_error(g)); return 1; }
    draw(p,SPAN_NIL,3,1); draw(p,SPAN_NIL,3,1); next_subpass(p); draw(p,SPAN_NIL,3,1); draw(p,SPAN_NIL,3,1); end_pass(p);
    Readback *rb=readback_image_sync(g,SUB(out)); if(!rb){puts(gpu_error(g));return 2;}
    const float *pixels=readback_data(g,rb).data;
    for(unsigned i=0;i<64;i++) if(pixels[i]!=0.0f) {fprintf(stderr,"depth %u: %f\n",i,pixels[i]);return 3;}
    readback_destroy(g,rb); image_destroy(g,ms); image_destroy(g,out); buffer_destroy(g,dummy);
    pipe_destroy(g,a); pipe_destroy(g,b); gpu_destroy(g); puts("split multi-subpass depth resolve passed"); return 0;
}
