// Exercises the private YCbCr conversion machinery with a core multi-planar
// Vulkan image. It does NOT exercise AHardwareBuffer, sync_file, or Android.
#define __ANDROID__ 1
#include "../vk_mobile.c"
#include <assert.h>
#include <stdio.h>
void AHardwareBuffer_describe(const struct AHardwareBuffer *buffer, HardwareBufferDescription *desc) { (void)buffer; (void)desc; }
int main(void) {
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    if (!g->external_ycbcr_copy) { puts("SKIP: push-descriptor/YCbCr capability unavailable"); gpu_destroy(g); return 0; }
    VkFormat format=VK_FORMAT_G8_B8R8_2PLANE_420_UNORM; VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(g->physical,format,&props);
    if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) { puts("SKIP: core multi-planar format unavailable"); gpu_destroy(g); return 0; }
    VkImage image=VK_NULL_HANDLE; VkDeviceMemory mem=VK_NULL_HANDLE;
    VkImageCreateInfo ci={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.imageType=VK_IMAGE_TYPE_2D,.format=format,
        .extent={4,4,1},.mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,
        .usage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,.sharingMode=VK_SHARING_MODE_EXCLUSIVE};
    assert(vkCreateImage(g->device,&ci,NULL,&image)==VK_SUCCESS); VkMemoryRequirements req; vkGetImageMemoryRequirements(g->device,image,&req);
    uint32_t type=0; while(type<g->memory_properties.memoryTypeCount && !(req.memoryTypeBits&(1u<<type))) ++type;
    assert(type<g->memory_properties.memoryTypeCount);
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=req.size,.memoryTypeIndex=type};
    assert(vkAllocateMemory(g->device,&ai,NULL,&mem)==VK_SUCCESS); assert(vkBindImageMemory(g->device,image,mem,0)==VK_SUCCESS);
    Buffer staging=buffer_create(g,&(BufferDesc){.size=24,.usage=BUF_XFER_SRC,.host_visible=true}); assert(HANDLE_VALID(staging));
    uint8_t *samples = buffer_info(g,staging).mapped;
    memset(samples,128,16); for (unsigned i=16;i<24;i+=2) { samples[i]=64; samples[i+1]=192; }
    VkCommandBuffer command=transfer_begin(g); assert(command);
    VkImageMemoryBarrier2 barrier={.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .dstStageMask=VK_PIPELINE_STAGE_2_COPY_BIT,.dstAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .oldLayout=VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,
        .image=image,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
    VkDependencyInfo dep={.sType=VK_STRUCTURE_TYPE_DEPENDENCY_INFO,.imageMemoryBarrierCount=1,.pImageMemoryBarriers=&barrier};
    pipeline_barrier(g,command,&dep);
    VkBufferImageCopy regions[2]={
        {.bufferOffset=0,.imageSubresource={VK_IMAGE_ASPECT_PLANE_0_BIT,0,0,1},.imageExtent={4,4,1}},
        {.bufferOffset=16,.imageSubresource={VK_IMAGE_ASPECT_PLANE_1_BIT,0,0,1},.imageExtent={2,2,1}}};
    vkCmdCopyBufferToImage(command,g->buf_hot[staging.index].buffer,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,2,regions);
    assert(transfer_submit(g,command));
    VkChromaLocation loc=(props.optimalTilingFeatures & VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT) ? VK_CHROMA_LOCATION_MIDPOINT : VK_CHROMA_LOCATION_COSITED_EVEN;
    VkSamplerYcbcrConversionCreateInfo conversion={.sType=VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO,
        .format=format,.ycbcrModel=VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601,.ycbcrRange=VK_SAMPLER_YCBCR_RANGE_ITU_FULL,
        .xChromaOffset=loc,.yChromaOffset=loc,.chromaFilter=VK_FILTER_NEAREST};
    Image converted=copy_ycbcr_image(g,image,4,4,&conversion,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if(!HANDLE_VALID(converted)){fprintf(stderr,"%s\n",gpu_error(g));return 1;}
    Readback *rb=readback_image_sync(g,SUB(converted)); assert(rb); const uint8_t *v=readback_data(g,rb).data;
    for(unsigned i=0;i<16;i++) {
        const uint8_t expected[4]={218,104,15,255};
        for(unsigned j=0;j<4;j++) if(v[4*i+j]+3<expected[j] || v[4*i+j]>expected[j]+3) {
            fprintf(stderr,"bad pixel %u channel %u: %u\n",i,j,v[4*i+j]); return 2;
        }
    }
    readback_destroy(g,rb); image_destroy(g,converted); buffer_destroy(g,staging);
    vkDestroyImage(g->device,image,NULL); vkFreeMemory(g->device,mem,NULL); gpu_destroy(g);
    puts("core multi-planar YCbCr push-descriptor conversion passed (not Android AHB)"); return 0;
}
