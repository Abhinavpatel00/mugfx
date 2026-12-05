// Exercises vk_mobile.c's actual render-pass/framebuffer caches, not the
// separate pass_cache.c sketch. Linker wrappers observe Vulkan object lifetime.
#include "vk_mobile.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static unsigned render_pass_created, framebuffer_created, framebuffer_destroyed;

VKAPI_ATTR VkResult VKAPI_CALL __real_vkCreateRenderPass(VkDevice, const VkRenderPassCreateInfo *,
                                                         const VkAllocationCallbacks *, VkRenderPass *);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkCreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *info,
                                                         const VkAllocationCallbacks *allocator, VkRenderPass *out) {
    VkResult result = __real_vkCreateRenderPass(d, info, allocator, out);
    if (result == VK_SUCCESS) ++render_pass_created;
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL __real_vkCreateFramebuffer(VkDevice, const VkFramebufferCreateInfo *,
                                                          const VkAllocationCallbacks *, VkFramebuffer *);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkCreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo *info,
                                                          const VkAllocationCallbacks *allocator, VkFramebuffer *out) {
    VkResult result = __real_vkCreateFramebuffer(d, info, allocator, out);
    if (result == VK_SUCCESS) ++framebuffer_created;
    return result;
}

VKAPI_ATTR void VKAPI_CALL __real_vkDestroyFramebuffer(VkDevice, VkFramebuffer, const VkAllocationCallbacks *);
VKAPI_ATTR void VKAPI_CALL __wrap_vkDestroyFramebuffer(VkDevice d, VkFramebuffer fb, const VkAllocationCallbacks *allocator) {
    if (fb) ++framebuffer_destroyed;
    __real_vkDestroyFramebuffer(d, fb, allocator);
}

int main(int argc, char **argv) {
    assert(argc == 3);
    Gpu *g = gpu_create(&(GpuDesc){.enable_validation = true}); assert(g);
    ShaderId vs = shader_load_path(g, argv[1], STAGE_VERTEX);
    ShaderId fs = shader_load_path(g, argv[2], STAGE_FRAGMENT); assert(vs && fs);
    DrawState state = draw_state_opaque(SC_1, CULL_NONE);
    Pipe pipe = pipe_create(g, &(PipeDesc){.vertex = vs, .fragment = fs, .state = state,
        .format = {.colors = {FMT_RGBA8_UNORM}, .color_count = 1}}); assert(HANDLE_VALID(pipe));
    ImageDesc image_desc = {.width = 8, .height = 8, .format = FMT_RGBA8_UNORM,
        .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC};
    Image a = image_create(g, &image_desc), b = image_create(g, &image_desc);
    assert(HANDLE_VALID(a) && HANDLE_VALID(b));
    PassDesc desc = {.kind = PASS_GRAPHICS, .pipe = pipe, .state = state,
        .width = 8, .height = 8, .color_count = 1};

    unsigned rp0 = render_pass_created, fb0 = framebuffer_created, destroyed0 = framebuffer_destroyed;
    desc.colors[0] = attach_clear(a, 1, 0, 0, 1);
    Pass *p = begin_pass(g, &desc); if (!p) fprintf(stderr, "%s\n", gpu_error(g)); assert(p); end_pass(p);
    assert(render_pass_created == rp0 + 1 && framebuffer_created == fb0 + 1);
    p = begin_pass(g, &desc); assert(p); end_pass(p);
    assert(render_pass_created == rp0 + 1 && framebuffer_created == fb0 + 1);

    // Same pass key with a different image reuses the pass, not the framebuffer.
    desc.colors[0] = attach_clear(b, 0, 1, 0, 1);
    p = begin_pass(g, &desc); assert(p); end_pass(p);
    assert(render_pass_created == rp0 + 1 && framebuffer_created == fb0 + 2);
    image_destroy(g, a);
    assert(framebuffer_destroyed == destroyed0 + 1);
    p = begin_pass(g, &desc); assert(p); end_pass(p);
    assert(render_pass_created == rp0 + 1 && framebuffer_created == fb0 + 2);

    // Reused slot, new generation: never reuse the destroyed image's framebuffer.
    Image c = image_create(g, &image_desc); assert(HANDLE_VALID(c));
    assert(c.index == a.index && c.gen != a.gen);
    desc.colors[0] = attach_clear(c, 0, 0, 1, 1);
    p = begin_pass(g, &desc); assert(p); end_pass(p);
    assert(render_pass_created == rp0 + 1 && framebuffer_created == fb0 + 3);
    Readback *rb = readback_image_sync(g, SUB(c)); assert(rb);
    DataSpan data = readback_data(g, rb); assert(data.size == 8 * 8 * 4);
    const uint8_t *pixels = data.data;
    for (unsigned i = 0; i < 64; ++i)
        assert(pixels[4*i] == 0 && pixels[4*i+1] == 0 && pixels[4*i+2] == 255 && pixels[4*i+3] == 255);
    readback_destroy(g, rb);

    // VM_LOAD/VM_STORE topology is part of the pass key and must not alias VM_CLEAR.
    desc.colors[0] = attach_keep(c);
    p = begin_pass(g, &desc); assert(p); end_pass(p);
    assert(render_pass_created == rp0 + 2 && framebuffer_created == fb0 + 4);
    p = begin_pass(g, &desc); assert(p); end_pass(p);
    assert(render_pass_created == rp0 + 2 && framebuffer_created == fb0 + 4);

    image_destroy(g, c);
    assert(framebuffer_destroyed == destroyed0 + 3);
    image_destroy(g, b);
    assert(framebuffer_destroyed == destroyed0 + 4);
    pipe_destroy(g, pipe); gpu_destroy(g);
    puts("runtime render-pass/framebuffer cache reuse and image invalidation passed");
    return 0;
}
