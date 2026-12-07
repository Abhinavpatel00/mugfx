// Descriptor-management benchmark: what does each way of getting a different
// resource to a dispatch actually cost on this device?
//
//   bench <shader-dir> [max-textures] [iters] [runs]
//
// Six strategies issue the same N dispatches with identical shader work:
//
//   base      bind once, then N dispatches with nothing rebound (pure submit)
//   upd       per dispatch: vkUpdateDescriptorSets(UBO slot) + bind
//             <- exactly what vk_mobile bind_uniform_buffer() does (offset baked)
//   dyn       per dispatch: vkCmdBindDescriptorSets with a dynamic offset,
//             zero descriptor writes            <- the dynamic-offset proposal
//   upd_tex   per dispatch: vkUpdateDescriptorSets(combined image) + bind
//   sets_tex  per dispatch: bind to a pre-written descriptor set
//   bindless  per dispatch: push constant only; one set bound for the whole run
//
// CPU time = wall time to record the dispatch loop. GPU time = timestamps
// around the loop. Output is read back per variant so nothing is optimized out.

#define _POSIX_C_SOURCE 200809L

#include <vulkan/vulkan.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAXN      1024
#define TEX_W     8
#define TEX_H     8
#define DISPATCH  64
#define DEF_ITERS 8
#define DEF_RUNS  15
#define DEF_REPS  8

static void fail(const char *what, VkResult r) {
    fprintf(stderr, "FAIL %s: VkResult %d\n", what, (int)r);
    exit(1);
}
#define CK(x) do { VkResult _r = (x); if (_r != VK_SUCCESS) fail(#x, _r); } while (0)

typedef struct {
    VkInstance       inst;
    VkPhysicalDevice phys;
    VkDevice         dev;
    VkQueue          queue;
    uint32_t         qfam;
    VkCommandPool    pool;
    VkCommandBuffer  cb;
    VkFence          fence;
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t         ubo_align;
    float            ts_ns;
    bool             timed;
} Ctx;

typedef struct { VkBuffer buf; VkDeviceMemory mem; VkDeviceSize size; void *map; } Buf;
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; } Tex;

static Ctx ctx;
static VkDescriptorSetLayout L_tex, L_ubo, L_ubodyn, L_out, L_btex, L_bsmp;
static VkPipelineLayout      pl_fixed, pl_dyn, pl_bind;
static VkPipeline            pipe_fixed, pipe_dyn, pipe_bind, pipe_bind_nu;
static VkDescriptorPool      dpool;
static VkSampler             samp;
static Tex                   tex[MAXN];
static Buf                   ubo, out;
static VkDescriptorSet       set_tex[MAXN];
static VkDescriptorSet       set_fixed, set_ubo, set_dyn, set_bind, set_smp, set_out;
static VkQueryPool           qpool;
static uint32_t              g_maxn;

enum { V_BASE, V_UPD, V_DYN, V_UPD_TEX, V_SETS_TEX, V_BINDLESS, V_BINDLESS_NU, V_COUNT };
static const char *VNAME[V_COUNT] = { "base", "upd", "dyn", "upd_tex", "sets_tex", "bindless", "bindless_nu" };

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int cmp_d(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static uint32_t mem_type(uint32_t mask, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < ctx.mp.memoryTypeCount; i++)
        if ((mask & (1u << i)) && (ctx.mp.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "FAIL: no memory type for flags 0x%x\n", (unsigned)want);
    exit(1);
}

static Buf buf_create(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags) {
    Buf b = { 0 };
    b.size = size;
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                              .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    CK(vkCreateBuffer(ctx.dev, &bi, NULL, &b.buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(ctx.dev, b.buf, &req);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = req.size,
                                .memoryTypeIndex = mem_type(req.memoryTypeBits, flags) };
    CK(vkAllocateMemory(ctx.dev, &ai, NULL, &b.mem));
    CK(vkBindBufferMemory(ctx.dev, b.buf, b.mem, 0));
    if (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        CK(vkMapMemory(ctx.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map));
    return b;
}

static VkDescriptorSetLayout one_binding(VkDescriptorType type, uint32_t count,
                                        VkDescriptorBindingFlags flags, uint32_t stage) {
    VkDescriptorSetLayoutBinding b = { 0, type, count, stage, NULL };
    VkDescriptorBindingFlags fb = flags;
    VkDescriptorSetLayoutBindingFlagsCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                                                        .bindingCount = 1, .pBindingFlags = &fb };
    VkDescriptorSetLayoutCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 1, .pBindings = &b };
    if (flags) ci.pNext = &fci;
    VkDescriptorSetLayout l;
    CK(vkCreateDescriptorSetLayout(ctx.dev, &ci, NULL, &l));
    return l;
}

static void tex_create(uint32_t index) {
    const uint8_t px[4] = { (uint8_t)(index & 0xff), (uint8_t)(index >> 8), 0x40, 0xff };
    uint8_t data[TEX_W * TEX_H * 4];
    for (uint32_t i = 0; i < TEX_W * TEX_H; i++) memcpy(data + i * 4, px, 4);

    Buf stage = buf_create(sizeof data, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    memcpy(stage.map, data, sizeof data);

    VkImageCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                             .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { TEX_W, TEX_H, 1 },
                             .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    CK(vkCreateImage(ctx.dev, &ii, NULL, &tex[index].img));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(ctx.dev, tex[index].img, &req);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                                .memoryTypeIndex = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    CK(vkAllocateMemory(ctx.dev, &ai, NULL, &tex[index].mem));
    CK(vkBindImageMemory(ctx.dev, tex[index].img, tex[index].mem, 0));

    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                               .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                               .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = tex[index].img,
                               .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(ctx.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy region = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { TEX_W, TEX_H, 1 } };
    vkCmdCopyBufferToImage(ctx.cb, stage.buf, tex[index].img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(ctx.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);

    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = tex[index].img,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    CK(vkCreateImageView(ctx.dev, &vi, NULL, &tex[index].view));
    vkDestroyBuffer(ctx.dev, stage.buf, NULL);
    vkFreeMemory(ctx.dev, stage.mem, NULL);
}

static VkShaderModule mod(const char *dir, const char *file) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "FAIL: cannot open %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *code = malloc((size_t)n);
    if (fread(code, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "FAIL: read %s\n", path); exit(1); }
    fclose(f);
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = (size_t)n, .pCode = code };
    VkShaderModule m;
    CK(vkCreateShaderModule(ctx.dev, &ci, NULL, &m));
    free(code);
    return m;
}

static VkPipeline pipe_create(VkPipelineLayout pl, VkShaderModule m) {
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                  .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                  .module = m, .pName = "main" },
                                       .layout = pl };
    VkPipeline p;
    CK(vkCreateComputePipelines(ctx.dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
    return p;
}

static void device_pick(void) {
    uint32_t n = 0;
    CK(vkEnumeratePhysicalDevices(ctx.inst, &n, NULL));
    if (!n) { fprintf(stderr, "FAIL: no Vulkan device\n"); exit(1); }
    VkPhysicalDevice *list = malloc(n * sizeof *list);
    CK(vkEnumeratePhysicalDevices(ctx.inst, &n, list));
    ctx.phys = list[0];
    free(list);

    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(ctx.phys, &p);
    ctx.ts_ns = p.limits.timestampPeriod;
    printf("device        : %s\n", p.deviceName);
    printf("api           : %u.%u.%u\n", VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion),
           VK_VERSION_PATCH(p.apiVersion));
    printf("timestamp     : %.3f ns/tick\n", ctx.ts_ns);
    ctx.ubo_align = p.limits.minUniformBufferOffsetAlignment ? p.limits.minUniformBufferOffsetAlignment : 16;
    printf("ubo align     : %u\n", ctx.ubo_align);
    printf("limits        : sampled/stage %u  storage/stage %u  samplers/stage %u  ubo range %u\n",
           p.limits.maxPerStageDescriptorSampledImages, p.limits.maxPerStageDescriptorStorageImages,
           p.limits.maxPerStageDescriptorSamplers, p.limits.maxUniformBufferRange);

    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(ctx.phys, &qn, NULL);
    VkQueueFamilyProperties *q = malloc(qn * sizeof *q);
    vkGetPhysicalDeviceQueueFamilyProperties(ctx.phys, &qn, q);
    if (getenv("DEBUG_Q")) for (uint32_t i = 0; i < qn; i++)
        printf("family %u: flags 0x%x  timestampValidBits %u\n", i, q[i].queueFlags, q[i].timestampValidBits);
    ctx.qfam = UINT32_MAX;
    for (uint32_t i = 0; i < qn; i++)
        if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && q[i].timestampValidBits) {
            ctx.qfam = i; ctx.timed = true; break;
        }
    if (ctx.qfam == UINT32_MAX)
        for (uint32_t i = 0; i < qn; i++)
            if (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { ctx.qfam = i; break; }
    free(q);
    if (ctx.qfam == UINT32_MAX) { fprintf(stderr, "FAIL: no compute queue\n"); exit(1); }
    printf("queue family  : %u (timestamps %s)\n\n", ctx.qfam, ctx.timed ? "on" : "off");
}

static void device_create(void) {
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueFamilyIndex = ctx.qfam, .queueCount = 1, .pQueuePriorities = &prio };
    const char *exts[] = { VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME };
    VkPhysicalDeviceDescriptorIndexingFeatures di = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES,
        .runtimeDescriptorArray = VK_TRUE,
        .descriptorBindingPartiallyBound = VK_TRUE,
    };
    VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &di };
    VkDeviceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f2,
                              .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
                              .enabledExtensionCount = 1, .ppEnabledExtensionNames = exts };
    CK(vkCreateDevice(ctx.phys, &ci, NULL, &ctx.dev));
    vkGetDeviceQueue(ctx.dev, ctx.qfam, 0, &ctx.queue);
    vkGetPhysicalDeviceMemoryProperties(ctx.phys, &ctx.mp);

    VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                    .queueFamilyIndex = ctx.qfam };
    CK(vkCreateCommandPool(ctx.dev, &cpi, NULL, &ctx.pool));
    VkCommandBufferAllocateInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = ctx.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 };
    CK(vkAllocateCommandBuffers(ctx.dev, &cbi, &ctx.cb));
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    CK(vkCreateFence(ctx.dev, &fi, NULL, &ctx.fence));
    VkQueryPoolCreateInfo qpi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                  .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 };
    if (ctx.timed) CK(vkCreateQueryPool(ctx.dev, &qpi, NULL, &qpool));
}

static void submit_wait(void) {
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
                        .pCommandBuffers = &ctx.cb };
    CK(vkQueueSubmit(ctx.queue, 1, &si, ctx.fence));
    CK(vkWaitForFences(ctx.dev, 1, &ctx.fence, VK_TRUE, UINT64_MAX));
    CK(vkResetFences(ctx.dev, 1, &ctx.fence));
}

static void begin(void) {
    CK(vkResetCommandBuffer(ctx.cb, 0));
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CK(vkBeginCommandBuffer(ctx.cb, &bi));
}
static void end(void) { CK(vkEndCommandBuffer(ctx.cb)); }

static const char *g_dir = ".";

static void resources_create(void) {
    samp = VK_NULL_HANDLE;
    VkSamplerCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                               .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                               .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .maxLod = 0.0f };
    CK(vkCreateSampler(ctx.dev, &si, NULL, &samp));

    L_tex   = one_binding(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, 0, VK_SHADER_STAGE_COMPUTE_BIT);
    L_ubo   = one_binding(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, 0, VK_SHADER_STAGE_COMPUTE_BIT);
    L_ubodyn = one_binding(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, 0, VK_SHADER_STAGE_COMPUTE_BIT);
    L_out   = one_binding(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, 0, VK_SHADER_STAGE_COMPUTE_BIT);
    L_btex  = one_binding(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, MAXN,
                          VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT, VK_SHADER_STAGE_COMPUTE_BIT);
    L_bsmp  = one_binding(VK_DESCRIPTOR_TYPE_SAMPLER, 1, 0, VK_SHADER_STAGE_COMPUTE_BIT);

    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
    VkDescriptorSetLayout fs[3] = { L_tex, L_ubo, L_out };
    VkDescriptorSetLayout ds[3] = { L_tex, L_ubodyn, L_out };
    VkDescriptorSetLayout bs[3] = { L_btex, L_bsmp, L_out };
    VkPipelineLayoutCreateInfo p0 = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 3, .pSetLayouts = fs,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    CK(vkCreatePipelineLayout(ctx.dev, &p0, NULL, &pl_fixed));
    VkPipelineLayoutCreateInfo p1 = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 3, .pSetLayouts = ds,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    CK(vkCreatePipelineLayout(ctx.dev, &p1, NULL, &pl_dyn));
    VkPipelineLayoutCreateInfo p2 = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 3, .pSetLayouts = bs,
                                      .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    CK(vkCreatePipelineLayout(ctx.dev, &p2, NULL, &pl_bind));

    VkShaderModule mu = mod(g_dir, "ubo.spv"), mb = mod(g_dir, "bindless.spv");
    VkShaderModule mn = mod(g_dir, "bindless_nu.spv");
    pipe_fixed = pipe_create(pl_fixed, mu);
    pipe_dyn   = pipe_create(pl_dyn,   mu);
    pipe_bind  = pipe_create(pl_bind,  mb);
    pipe_bind_nu = pipe_create(pl_bind, mn);
    vkDestroyShaderModule(ctx.dev, mu, NULL);
    vkDestroyShaderModule(ctx.dev, mb, NULL);
    vkDestroyShaderModule(ctx.dev, mn, NULL);

    begin();
    for (uint32_t i = 0; i < g_maxn; i++) tex_create(i);
    end();
    submit_wait();

    VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    ubo = buf_create((VkDeviceSize)ctx.ubo_align * g_maxn, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, host);
    for (uint32_t i = 0; i < g_maxn; i++) {
        float *f = (float *)((char *)ubo.map + (size_t)ctx.ubo_align * i);
        f[0] = f[1] = f[2] = f[3] = 1.0f;
    }
    out = buf_create((VkDeviceSize)DISPATCH * DISPATCH * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, host);

    VkDescriptorPoolSize sizes[] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, g_maxn + 4 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         4 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         4 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          MAXN },
        { VK_DESCRIPTOR_TYPE_SAMPLER,                2 },
    };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = g_maxn + 16,
                                       .poolSizeCount = sizeof sizes / sizeof sizes[0],
                                       .pPoolSizes = sizes };
    CK(vkCreateDescriptorPool(ctx.dev, &dpi, NULL, &dpool));

    VkDescriptorSetLayout lays[MAXN + 8];
    uint32_t lc = 0;
    for (uint32_t i = 0; i < g_maxn; i++) lays[lc++] = L_tex;
    lays[lc++] = L_tex;      // 0: set_fixed, updatable texture set
    lays[lc++] = L_ubo;      // 1
    lays[lc++] = L_ubodyn;   // 2
    lays[lc++] = L_btex;     // 3
    lays[lc++] = L_bsmp;     // 4
    lays[lc++] = L_out;      // 5
    VkDescriptorSet sets[MAXN + 8];
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = dpool, .descriptorSetCount = lc, .pSetLayouts = lays };
    CK(vkAllocateDescriptorSets(ctx.dev, &dai, sets));
    for (uint32_t i = 0; i < g_maxn; i++) set_tex[i] = sets[i];
    set_fixed = sets[g_maxn + 0];
    set_ubo = sets[g_maxn + 1];
    set_dyn   = sets[g_maxn + 2];
    set_bind  = sets[g_maxn + 3];
    set_smp   = sets[g_maxn + 4];
    set_out   = sets[g_maxn + 5];

    for (uint32_t i = 0; i < g_maxn; i++) {
        VkDescriptorImageInfo ii = { samp, tex[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set_tex[i],
                                   .dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii };
        vkUpdateDescriptorSets(ctx.dev, 1, &w, 0, NULL);
    }
    {
        VkDescriptorImageInfo ii = { samp, tex[0].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set_fixed,
                                   .dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii };
        vkUpdateDescriptorSets(ctx.dev, 1, &w, 0, NULL);
    }
    {
        VkDescriptorBufferInfo bi = { ubo.buf, 0, ctx.ubo_align };
        VkWriteDescriptorSet w[2] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set_ubo, .dstBinding = 0,
              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set_dyn, .dstBinding = 0,
              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &bi },
        };
        vkUpdateDescriptorSets(ctx.dev, 2, w, 0, NULL);
    }
    {
        VkDescriptorBufferInfo bi = { out.buf, 0, out.size };
        VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set_out,
                                   .dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi };
        vkUpdateDescriptorSets(ctx.dev, 1, &w, 0, NULL);
    }
    {
        VkDescriptorImageInfo smp = { samp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
        VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set_smp,
                                   .dstBinding = 0, .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &smp };
        vkUpdateDescriptorSets(ctx.dev, 1, &w, 0, NULL);
    }
    {
        VkDescriptorImageInfo ii[MAXN];
        for (uint32_t i = 0; i < g_maxn; i++)
            ii[i] = (VkDescriptorImageInfo){ VK_NULL_HANDLE, tex[i].view,
                                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set_bind,
                                   .dstBinding = 0, .descriptorCount = g_maxn,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = ii };
        vkUpdateDescriptorSets(ctx.dev, 1, &w, 0, NULL);
    }
}

typedef struct { uint32_t iters, seed, index, mask; } PC;

// Records one frame of `n` dispatches for the given strategy.
static void record_frame(int variant, uint32_t n, uint32_t iters) {
    const VkPipelineBindPoint BP = VK_PIPELINE_BIND_POINT_COMPUTE;
    PC pc = { iters, 1u, 0u, 0u };
    uint32_t group = DISPATCH / 8;
    bool bindless = (variant == V_BINDLESS || variant == V_BINDLESS_NU);
    VkPipeline pipe = (variant == V_DYN) ? pipe_dyn
                    : (variant == V_BINDLESS) ? pipe_bind
                    : (variant == V_BINDLESS_NU) ? pipe_bind_nu : pipe_fixed;
    VkPipelineLayout pl = (variant == V_DYN) ? pl_dyn : (bindless ? pl_bind : pl_fixed);
    uint32_t mask = 1;
    while (mask * 2 <= n) mask *= 2;
    pc.mask = mask;

    vkCmdBindPipeline(ctx.cb, BP, pipe);
    if (bindless) {
        vkCmdBindDescriptorSets(ctx.cb, BP, pl, 0, 1, &set_bind, 0, NULL);
        vkCmdBindDescriptorSets(ctx.cb, BP, pl, 1, 1, &set_smp, 0, NULL);
        vkCmdBindDescriptorSets(ctx.cb, BP, pl, 2, 1, &set_out, 0, NULL);
    } else {
        vkCmdBindDescriptorSets(ctx.cb, BP, pl, 0, 1, &set_fixed, 0, NULL);
        if (variant == V_DYN) {
            uint32_t zero = 0;
            vkCmdBindDescriptorSets(ctx.cb, BP, pl, 1, 1, &set_dyn, 1, &zero);
        } else {
            vkCmdBindDescriptorSets(ctx.cb, BP, pl, 1, 1, &set_ubo, 0, NULL);
        }
        vkCmdBindDescriptorSets(ctx.cb, BP, pl, 2, 1, &set_out, 0, NULL);
        vkCmdPushConstants(ctx.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, &pc);
    }

    for (uint32_t i = 0; i < n; i++) {
        switch (variant) {
        case V_BASE:
            break;                       // nothing rebound: pure submit cost
        case V_UPD: {
            VkDescriptorBufferInfo bi = { ubo.buf, (VkDeviceSize)ctx.ubo_align * i, ctx.ubo_align };
            VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                       .dstSet = set_ubo, .dstBinding = 0, .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                       .pBufferInfo = &bi };
            vkUpdateDescriptorSets(ctx.dev, 1, &w, 0, NULL);
            vkCmdBindDescriptorSets(ctx.cb, BP, pl, 1, 1, &set_ubo, 0, NULL);
            break;
        }
        case V_DYN: {
            uint32_t off = ctx.ubo_align * i;
            vkCmdBindDescriptorSets(ctx.cb, BP, pl, 1, 1, &set_dyn, 1, &off);
            break;
        }
        case V_UPD_TEX: {
            VkDescriptorImageInfo ii = { samp, tex[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                       .dstSet = set_fixed, .dstBinding = 0, .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = &ii };
            vkUpdateDescriptorSets(ctx.dev, 1, &w, 0, NULL);
            vkCmdBindDescriptorSets(ctx.cb, BP, pl, 0, 1, &set_fixed, 0, NULL);
            break;
        }
        case V_SETS_TEX: {
            VkDescriptorSet s = set_tex[i];
            vkCmdBindDescriptorSets(ctx.cb, BP, pl, 0, 1, &s, 0, NULL);
            break;
        }
        case V_BINDLESS:
        case V_BINDLESS_NU: {
            pc.index = i;
            if (variant == V_BINDLESS_NU) pc.mask = mask;  // working set stays under mask
            vkCmdPushConstants(ctx.cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, &pc);
            break;
        }
        default: break;
        }
        vkCmdDispatch(ctx.cb, group, group, 1);
    }
}

static double median(double *v, uint32_t n) {
    qsort(v, n, sizeof *v, cmp_d);
    return v[n / 2];
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <shader-dir> [max-textures] [iters] [runs]\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    g_dir = argv[1];
    g_maxn = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 256;
    uint32_t iters = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 10) : DEF_ITERS;
    uint32_t runs = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 10) : DEF_RUNS;
    uint32_t reps = argc > 5 ? (uint32_t)strtoul(argv[5], NULL, 10) : DEF_REPS;
    if (reps < 1) reps = 1;
    if (g_maxn > MAXN) g_maxn = MAXN;
    if (g_maxn < 1) g_maxn = 1;
    if (runs < 3) runs = 3;

    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "desc_mgmt", .apiVersion = VK_API_VERSION_1_2 };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    CK(vkCreateInstance(&ici, NULL, &ctx.inst));
    fprintf(stderr, "stage: instance\n");
    device_pick();
    device_create();
    fprintf(stderr, "stage: device\n");
    resources_create();
    fprintf(stderr, "stage: resources\n");
    printf("textures: %u   iters/dispatch: %u   runs: %u   dispatch grid: %ux%u\n\n",
           g_maxn, iters, runs, DISPATCH, DISPATCH);

    uint32_t sizes[] = { 1, 4, 16, 64, 256, 1024 };
    printf("%-12s %6s %10s %10s %10s %9s %8s\n",
           "strategy", "draws", "record_us", "submit_us", "total_us", "ns/draw", "out");
    printf("--------------------------------------------------------------------------\n");

    for (int v = 0; v < V_COUNT; v++) {
        double outsum = 0.0;
        for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) {
            uint32_t n = sizes[si];
            if (n > g_maxn) break;
            double rec[128], sub[128];
            uint32_t measured = 0;
            for (uint32_t r = 0; r < runs + 2; r++) {
                begin();
                double t0 = now_ns();
                for (uint32_t k = 0; k < reps; k++) record_frame(v, n, iters);
                double t1 = now_ns();
                end();
                double t2 = now_ns();
                submit_wait();
                double t3 = now_ns();
                if (r < 2) continue;
                rec[measured] = (t1 - t0) / reps;
                sub[measured] = (t3 - t2) / reps;
                measured++;
            }
            double a = median(rec, measured) / 1000.0;
            double b = median(sub, measured) / 1000.0;
            printf("%-12s %6u %10.1f %10.1f %10.1f %9.0f", VNAME[v], n, a, b, a + b,
                   (a + b) * 1000.0 / n);
            if (si == 0) {
                double sum = 0.0;
                for (int i = 0; i < 64; i++) sum += ((const float *)out.map)[i];
                outsum = sum;
                printf(" %8.2f", sum);
            }
            printf("\n");
        }
        printf("\n");
        if (!(outsum > 0.0)) printf("  ! %s wrote nothing to the output buffer\n\n", VNAME[v]);
    }

    // Sanity: the last frame's output must be finite and non-zero.
    float f = ((const float *)out.map)[0];
    printf("\noutput[0] = %g (%s)\n", f, (f > 0.0f && f < 1e9f) ? "ok" : "SUSPECT");
    return 0;
}
