#define _POSIX_C_SOURCE 200809L
#include "vk_mobile.h"
#include "optional/pipeline_cache_file.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static unsigned creates, merges, destroys;
static int fail_create, fail_merge;
VkResult __real_vkCreatePipelineCache(VkDevice, const VkPipelineCacheCreateInfo *, const VkAllocationCallbacks *, VkPipelineCache *);
VkResult __wrap_vkCreatePipelineCache(VkDevice d, const VkPipelineCacheCreateInfo *i, const VkAllocationCallbacks *a, VkPipelineCache *p) {
    ++creates; if (fail_create) { fail_create=0; return VK_ERROR_OUT_OF_HOST_MEMORY; }
    return __real_vkCreatePipelineCache(d,i,a,p);
}
VkResult __real_vkMergePipelineCaches(VkDevice, VkPipelineCache, uint32_t, const VkPipelineCache *);
VkResult __wrap_vkMergePipelineCaches(VkDevice d, VkPipelineCache dst, uint32_t n, const VkPipelineCache *src) {
    ++merges; if (fail_merge) { fail_merge=0; return VK_ERROR_OUT_OF_HOST_MEMORY; }
    return __real_vkMergePipelineCaches(d,dst,n,src);
}
void __real_vkDestroyPipelineCache(VkDevice, VkPipelineCache, const VkAllocationCallbacks *);
void __wrap_vkDestroyPipelineCache(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks *a) {
    ++destroys; __real_vkDestroyPipelineCache(d,c,a);
}
static void build(Gpu *g, const char *shader) {
    ShaderId s=shader_load_path(g,shader,STAGE_COMPUTE); assert(s);
    Pipe p=pipe_compute(g,s);
    if (!HANDLE_VALID(p)) { fprintf(stderr,"pipeline: %s\n",gpu_error(g)); assert(0); }
    pipe_destroy(g,p);
}
int main(int argc, char **argv) {
    assert(argc==3);
    const char *path=argv[2]; unlink(path);
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
#ifdef TEST_REQUIRE_VULKAN_11
    assert(VK_API_VERSION_MAJOR(gpu_info(g).vulkan_api_version)==1 && VK_API_VERSION_MINOR(gpu_info(g).vulkan_api_version)==1);
#endif
    GpuPipelineCacheIdentity id; assert(gpu_pipeline_cache_identity(g,&id));
    assert(mugfx_cache_file_load(g,path,7)==MUGFX_CACHE_FILE_NOT_FOUND);
    build(g,argv[1]);
    assert(mugfx_cache_file_save(g,path,7)==MUGFX_CACHE_FILE_OK);
    gpu_destroy(g);
    g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    unsigned c=creates, m=merges, d=destroys;
    assert(mugfx_cache_file_load(g,path,8)==MUGFX_CACHE_FILE_INCOMPATIBLE);
    assert(creates==c && merges==m && destroys==d);
    uint32_t invalid[8]={0};
    assert(!gpu_merge_pipeline_cache(g,(DataSpan){invalid,sizeof invalid}));
    assert(strstr(gpu_error(g),"incompatible")); assert(creates==c);
    fail_create=1;
    assert(mugfx_cache_file_load(g,path,7)==MUGFX_CACHE_FILE_GPU_ERROR);
    assert(creates==c+1 && merges==m && destroys==d);
    fail_merge=1;
    assert(mugfx_cache_file_load(g,path,7)==MUGFX_CACHE_FILE_GPU_ERROR);
    assert(creates==c+2 && merges==m+1 && destroys==d+1);
    assert(mugfx_cache_file_load(g,path,7)==MUGFX_CACHE_FILE_OK);
    assert(creates==c+3 && merges==m+2 && destroys==d+2);
    build(g,argv[1]);
    gpu_destroy(g);
    assert(!unlink(path));
    puts("pipeline cache persistence and Vulkan failure paths passed");
    return 0;
}
