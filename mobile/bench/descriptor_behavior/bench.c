#define _POSIX_C_SOURCE 200809L
#include "vk_mobile.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct Counts {
    uint64_t pool_create, pool_destroy, alloc_attempt, alloc_success, alloc_overflow, alloc_other_failure;
    uint64_t update_calls, writes, bind_calls, submits, set3_pools, sampled_pools, sampler_pools;
    uint64_t largest_pool_max_sets, sampled_pool_descriptors, sampler_pool_descriptors, injected;
} Counts;
static Counts c;
static int active, inject_at;
VkResult __real_vkCreateDescriptorPool(VkDevice,const VkDescriptorPoolCreateInfo*,const VkAllocationCallbacks*,VkDescriptorPool*);
VkResult __wrap_vkCreateDescriptorPool(VkDevice d,const VkDescriptorPoolCreateInfo *i,const VkAllocationCallbacks *a,VkDescriptorPool *p) {
    VkResult r=__real_vkCreateDescriptorPool(d,i,a,p);
    if (active && r==VK_SUCCESS) {
        ++c.pool_create; if (i->maxSets>c.largest_pool_max_sets) c.largest_pool_max_sets=i->maxSets;
        for (uint32_t j=0;j<i->poolSizeCount;++j) {
            if (i->pPoolSizes[j].type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) ++c.set3_pools;
            if (i->pPoolSizes[j].type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) { ++c.sampled_pools; c.sampled_pool_descriptors=i->pPoolSizes[j].descriptorCount; }
            if (i->pPoolSizes[j].type==VK_DESCRIPTOR_TYPE_SAMPLER) { ++c.sampler_pools; c.sampler_pool_descriptors=i->pPoolSizes[j].descriptorCount; }
        }
    }
    return r;
}
void __real_vkDestroyDescriptorPool(VkDevice,VkDescriptorPool,const VkAllocationCallbacks*);
void __wrap_vkDestroyDescriptorPool(VkDevice d,VkDescriptorPool p,const VkAllocationCallbacks *a) {
    if (active) ++c.pool_destroy;
    __real_vkDestroyDescriptorPool(d,p,a);
}
VkResult __real_vkAllocateDescriptorSets(VkDevice,const VkDescriptorSetAllocateInfo*,VkDescriptorSet*);
VkResult __wrap_vkAllocateDescriptorSets(VkDevice d,const VkDescriptorSetAllocateInfo *i,VkDescriptorSet *s) {
    if (active) ++c.alloc_attempt;
    VkResult r;
    if (active && inject_at && c.alloc_attempt==(uint64_t)inject_at) { r=VK_ERROR_OUT_OF_POOL_MEMORY; ++c.injected; }
    else r=__real_vkAllocateDescriptorSets(d,i,s);
    if (active) {
        if (r==VK_SUCCESS) c.alloc_success+=i->descriptorSetCount;
        else if (r==VK_ERROR_OUT_OF_POOL_MEMORY || r==VK_ERROR_FRAGMENTED_POOL) ++c.alloc_overflow;
        else ++c.alloc_other_failure;
    }
    return r;
}
void __real_vkUpdateDescriptorSets(VkDevice,uint32_t,const VkWriteDescriptorSet*,uint32_t,const VkCopyDescriptorSet*);
void __wrap_vkUpdateDescriptorSets(VkDevice d,uint32_t n,const VkWriteDescriptorSet *w,uint32_t copies,const VkCopyDescriptorSet *cp) {
    if (active) { ++c.update_calls; c.writes+=n; }
    __real_vkUpdateDescriptorSets(d,n,w,copies,cp);
}
void __real_vkCmdBindDescriptorSets(VkCommandBuffer,VkPipelineBindPoint,VkPipelineLayout,uint32_t,uint32_t,const VkDescriptorSet*,uint32_t,const uint32_t*);
void __wrap_vkCmdBindDescriptorSets(VkCommandBuffer cb,VkPipelineBindPoint bp,VkPipelineLayout l,uint32_t first,uint32_t n,const VkDescriptorSet *sets,uint32_t dc,const uint32_t *offsets) {
    if (active) ++c.bind_calls;
    __real_vkCmdBindDescriptorSets(cb,bp,l,first,n,sets,dc,offsets);
}
VkResult __real_vkQueueSubmit(VkQueue,uint32_t,const VkSubmitInfo*,VkFence);
VkResult __wrap_vkQueueSubmit(VkQueue q,uint32_t n,const VkSubmitInfo *i,VkFence f) {
    VkResult result=__real_vkQueueSubmit(q,n,i,f);
    if (active && result==VK_SUCCESS) ++c.submits;
    return result;
}
static uint64_t now(clockid_t clock) {
    struct timespec t; if (clock_gettime(clock,&t)) abort();
    return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;
}
static void reset(void) { c=(Counts){0}; }
static void report(const char *name, uint64_t cpu, uint64_t wall, uint64_t binds) {
    assert(c.alloc_success<=binds && c.alloc_other_failure==0);
    assert(c.writes==c.alloc_success && c.update_calls==c.alloc_success);
    printf("%s\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\t%" PRIu64 "\n",
        name,cpu,wall,binds,binds-c.alloc_success,c.pool_create,c.pool_destroy,c.alloc_attempt,c.alloc_success,c.alloc_overflow,c.update_calls,c.writes,c.bind_calls,c.submits,c.set3_pools,c.sampled_pools,c.sampler_pools,c.largest_pool_max_sets,c.sampled_pool_descriptors,c.sampler_pool_descriptors);
}
static void pulse_pair(Gpu *g, Pipe a, Pipe b, Image scene, Image out, Sampler sampler, Range audio) {
    DrawState state=draw_state_opaque(SC_1,CULL_NONE);
    PassDesc sd={.kind=PASS_GRAPHICS,.pipe=a,.state=state,.width=8,.height=8,.color_count=1,
        .colors={attach_clear(scene,0,0,0,1)},.buffer_count=1,.buffers={use_storage_buffer(audio,ACC_READ,STAGE_FRAGMENT)}};
    Pass *p=begin_pass(g,&sd); if (!p) { fprintf(stderr,"scene: %s\n",gpu_error(g)); exit(1); }
    bind_storage_buffer(p,audio); draw(p,SPAN_NIL,3,1); end_pass(p);
    PassDesc cd={.kind=PASS_GRAPHICS,.pipe=b,.state=state,.width=8,.height=8,.color_count=1,
        .colors={attach_clear(out,0,0,0,1)},.image_count=1,
        .images={use_image(SUB(scene),ACC_READ,IMAGE_SAMPLED,STAGE_FRAGMENT)},.buffer_count=1,
        .buffers={use_storage_buffer(audio,ACC_READ,STAGE_FRAGMENT)}};
    p=begin_pass(g,&cd); if (!p) { fprintf(stderr,"composite: %s\n",gpu_error(g)); exit(1); }
    bind_sampled_image(p,SUB(scene)); bind_sampler(p,sampler); bind_storage_buffer(p,audio);
    draw(p,SPAN_NIL,3,1); end_pass(p);
}
static void stress(Gpu *g, Pipe pipe, Buffer b, uint64_t stride, const char *name, unsigned num_binds, unsigned unique, unsigned expected_allocs, int inject) {
    Range all=RANGE_AT(b,0,stride*(unique-1)+4);
    PassDesc d={.kind=PASS_COMPUTE,.pipe=pipe,.buffer_count=1,.buffers={use_storage_buffer(all,ACC_READ,STAGE_COMPUTE)}};
    reset(); inject_at=inject; active=1; uint64_t wall=now(CLOCK_MONOTONIC), cpu=now(CLOCK_THREAD_CPUTIME_ID);
    Pass *p=begin_pass(g,&d); if (!p) { fprintf(stderr,"stress begin: %s\n",gpu_error(g)); exit(1); }
    for (unsigned i=0;i<num_binds;++i) bind_storage_buffer(p,RANGE_AT(b,(uint64_t)(i%unique)*stride,4));
    end_pass(p);
    cpu=now(CLOCK_THREAD_CPUTIME_ID)-cpu; wall=now(CLOCK_MONOTONIC)-wall; active=0; inject_at=0;
    if (c.submits!=1 || c.pool_create!=c.pool_destroy) { fprintf(stderr,"stress failed: %s\n",gpu_error(g)); exit(1); }
    if (c.alloc_success!=expected_allocs) { fprintf(stderr,"%s unexpected allocations: %" PRIu64 "\n",name,c.alloc_success); exit(1); }
    if (inject && (c.injected!=1 || c.alloc_overflow<1 || c.pool_create<2)) { fprintf(stderr,"injected overflow not handled\n"); exit(1); }
    report(name,cpu,wall,num_binds);
}
int main(int argc, char **argv) {
    if (argc!=7) { fprintf(stderr,"usage: bench vertex scene composite compute iterations validation\n"); return 1; }
    unsigned count=(unsigned)strtoul(argv[5],NULL,10), validation=(unsigned)strtoul(argv[6],NULL,10);
    if (!count || count>10000 || validation>1) return 1;
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=validation!=0}); assert(g);
    GpuInfo info=gpu_info(g);
    ShaderId vs=shader_load_path(g,argv[1],STAGE_VERTEX), scene_fs=shader_load_path(g,argv[2],STAGE_FRAGMENT),
             comp_fs=shader_load_path(g,argv[3],STAGE_FRAGMENT), cs=shader_load_path(g,argv[4],STAGE_COMPUTE);
    assert(vs && scene_fs && comp_fs && cs);
    DrawState state=draw_state_opaque(SC_1,CULL_NONE); PassFormat fmt={.colors={FMT_RGBA8_UNORM},.color_count=1};
    Pipe scene_pipe=pipe_create(g,&(PipeDesc){.vertex=vs,.fragment=scene_fs,.state=state,.format=fmt});
    Pipe comp_pipe=pipe_create(g,&(PipeDesc){.vertex=vs,.fragment=comp_fs,.state=state,.format=fmt});
    Pipe compute=pipe_compute(g,cs); assert(HANDLE_VALID(scene_pipe)&&HANDLE_VALID(comp_pipe)&&HANDLE_VALID(compute));
    Image scene=image_create(g,&(ImageDesc){.width=8,.height=8,.format=FMT_RGBA8_UNORM,.usage=IMG_ATTACH|IMG_SAMPLED});
    Image out=image_create(g,&(ImageDesc){.width=8,.height=8,.format=FMT_RGBA8_UNORM,.usage=IMG_ATTACH|IMG_SAMPLED|IMG_XFER_SRC});
    Sampler sampler=sampler_nearest_clamp(g); Buffer audio=buffer_host(g,16);
    assert(HANDLE_VALID(scene)&&HANDLE_VALID(out)&&HANDLE_VALID(sampler)&&HANDLE_VALID(audio));
    float tint[4]={1.0f,0.5f,0.25f,1.0f};
    Upload *u=upload_begin(g); assert(u); upload_buffer(u, RANGE_AT(audio, (DataSpan){ 0,16, (uint32_t)(RANGE_AT(audio).size }),tint); upload_end(g, u);
    for (unsigned i=0;i<10;++i) pulse_pair(g,scene_pipe,comp_pipe,scene,out,sampler,RANGE_AT(audio,0,16));
    reset(); active=1; uint64_t wall=now(CLOCK_MONOTONIC), cpu=now(CLOCK_THREAD_CPUTIME_ID);
    for (unsigned i=0;i<count;++i) pulse_pair(g,scene_pipe,comp_pipe,scene,out,sampler,RANGE_AT(audio,0,16));
    cpu=now(CLOCK_THREAD_CPUTIME_ID)-cpu; wall=now(CLOCK_MONOTONIC)-wall; active=0;
    if (c.alloc_success!=4u*count || c.submits!=2u*count || c.pool_create!=4u*count || c.pool_create!=c.pool_destroy) { fprintf(stderr,"pulse-like passes failed: %s\n",gpu_error(g)); return 1; }
    printf("device\t%s\t%u\t%d\t%u\n",info.name,info.vulkan_api_version,(int)info.descriptor_indexing,info.min_storage_buffer_offset_alignment);
    report("pulse_like",cpu,wall,4u*count);
    Readback *rb=readback_image_sync(g,SUB(out)); assert(rb); const uint8_t *pix=readback_data(g,rb).data;
    // scene tint times composite tint: roughly 1, .25, .0625, 1.
    assert(pix[0]>=253 && pix[1]>=62 && pix[1]<=65 && pix[2]>=14 && pix[2]<=17 && pix[3]==255);
    readback_destroy(g,rb);
    uint64_t stride=info.min_storage_buffer_offset_alignment; if (stride<4) stride=4;
    if (stride>65536) { fprintf(stderr,"storage alignment too large for synthetic stress\n"); return 1; }
    Buffer buffer=buffer_device(g,stride*1100); assert(HANDLE_VALID(buffer));
    stress(g,compute,buffer,stride,"hot",1000,1,1,0);
    stress(g,compute,buffer,stride,"alternating",1000,2,2,0);
    stress(g,compute,buffer,stride,"churn_80",320,80,80,0);
    stress(g,compute,buffer,stride,"churn_160",640,160,256,0);
    stress(g,compute,buffer,stride,"spill_1100",1100,1100,1100,0);
    stress(g,compute,buffer,stride,"injected_overflow",16,16,16,9);
    buffer_destroy(g,buffer); buffer_destroy(g,audio); sampler_destroy(g,sampler); image_destroy(g,scene); image_destroy(g,out);
    pipe_destroy(g,scene_pipe); pipe_destroy(g,comp_pipe); pipe_destroy(g,compute); assert(gpu_try_destroy(g));
    return 0;
}
