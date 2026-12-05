// Test runtime cache invalidation after async submissions and swapchain resize.
#define VK_USE_PLATFORM_XCB_KHR
#include <vulkan/vulkan.h>
#include "vk_mobile.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <xcb/xcb.h>

typedef struct FramebufferEvent {
    VkFramebuffer handle;
    uint32_t width, height;
    unsigned created, destroyed, idle_at_destroy;
} FramebufferEvent;
static FramebufferEvent events[64];
static unsigned event_count, idle_count;

VKAPI_ATTR VkResult VKAPI_CALL __real_vkDeviceWaitIdle(VkDevice);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkDeviceWaitIdle(VkDevice d) {
    VkResult result = __real_vkDeviceWaitIdle(d);
    if (result == VK_SUCCESS) ++idle_count;
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL __real_vkCreateFramebuffer(VkDevice, const VkFramebufferCreateInfo *,
                                                          const VkAllocationCallbacks *, VkFramebuffer *);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkCreateFramebuffer(VkDevice d, const VkFramebufferCreateInfo *info,
                                                          const VkAllocationCallbacks *allocator, VkFramebuffer *out) {
    VkResult result = __real_vkCreateFramebuffer(d, info, allocator, out);
    if (result == VK_SUCCESS) {
        assert(event_count < sizeof events / sizeof events[0]);
        events[event_count++] = (FramebufferEvent){.handle = *out, .width = info->width,
            .height = info->height, .created = 1};
    }
    return result;
}
VKAPI_ATTR void VKAPI_CALL __real_vkDestroyFramebuffer(VkDevice, VkFramebuffer, const VkAllocationCallbacks *);
VKAPI_ATTR void VKAPI_CALL __wrap_vkDestroyFramebuffer(VkDevice d, VkFramebuffer fb, const VkAllocationCallbacks *allocator) {
    if (fb) {
        unsigned i;
        for (i = 0; i < event_count; ++i) if (events[i].handle == fb && !events[i].destroyed) break;
        assert(i < event_count);
        events[i].destroyed = 1; events[i].idle_at_destroy = idle_count;
    }
    __real_vkDestroyFramebuffer(d, fb, allocator);
}

int main(int argc, char **argv) {
    assert(argc == 3);
    xcb_connection_t *connection = xcb_connect(NULL, NULL);
    assert(connection && !xcb_connection_has_error(connection));
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(connection)).data;
    xcb_window_t window = xcb_generate_id(connection);
    xcb_create_window(connection, XCB_COPY_FROM_PARENT, window, screen->root, 0, 0, 64, 64, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, 0, NULL);
    xcb_map_window(connection, window); xcb_flush(connection);
    Gpu *g = gpu_create(&(GpuDesc){.width = 64, .height = 64, .vsync = true,
        .enable_validation = true, .enable_async_frames = true}); assert(g && gpu_info(g).async_frames);
    VkXcbSurfaceCreateInfoKHR create = {.sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
        .connection = connection, .window = window};
    VkSurfaceKHR surface;
    PFN_vkCreateXcbSurfaceKHR make = (PFN_vkCreateXcbSurfaceKHR)vkGetInstanceProcAddr(gpu_raw_instance(g), "vkCreateXcbSurfaceKHR");
    assert(make && make(gpu_raw_instance(g), &create, NULL, &surface) == VK_SUCCESS);
    assert(gpu_set_surface(g, surface));
    ShaderId vs = shader_load_path(g, argv[1], STAGE_VERTEX), fs = shader_load_path(g, argv[2], STAGE_FRAGMENT);
    assert(vs && fs);
    DrawState state = draw_state_opaque(SC_1, CULL_NONE);
    Pipe frame_pipe = pipe_create(g, &(PipeDesc){.vertex = vs, .fragment = fs, .state = state,
        .format = {.colors = {frame_format(g)}, .color_count = 1}});
    Pipe image_pipe = pipe_create(g, &(PipeDesc){.vertex = vs, .fragment = fs, .state = state,
        .format = {.colors = {FMT_RGBA8_UNORM}, .color_count = 1}});
    assert(HANDLE_VALID(frame_pipe) && HANDLE_VALID(image_pipe));
    ImageDesc image_desc = {.format = FMT_RGBA8_UNORM, .usage = IMG_ATTACH | IMG_SAMPLED | IMG_XFER_SRC};
    Image image = image_create(g, &image_desc); assert(HANDLE_VALID(image));

    // Submit an async frame that uses the frame-sized image and swapchain.
    unsigned idle_before = idle_count, fb_before = event_count;
    assert(frame_begin(g));
    PassDesc d = {.kind = PASS_GRAPHICS, .pipe = image_pipe, .state = state, .width = 64, .height = 64,
        .color_count = 1, .colors = {attach_clear(image, 0, 1, 0, 1)}};
    Pass *p = begin_pass(g, &d); assert(p); end_pass(p);
    unsigned image_fb = fb_before; assert(event_count == fb_before + 1);
    d.pipe = frame_pipe; d.colors[0] = attach_clear(frame_image(g), 0, 0, 0, 1);
    p = begin_pass(g, &d); assert(p); end_pass(p);
    unsigned swap_fb = fb_before + 1; assert(event_count == fb_before + 2);
    frame_end(g);
    assert(idle_count == idle_before && !events[image_fb].destroyed && !events[swap_fb].destroyed);

    // Destruction has to wait for the queued work before invalidating its view/framebuffer.
    image_destroy(g, image);
    assert(idle_count > idle_before && events[image_fb].destroyed);
    assert(events[image_fb].idle_at_destroy > idle_before && !events[swap_fb].destroyed);
    image = image_create(g, &image_desc); assert(HANDLE_VALID(image));

    // Submit again, then resize while the frame slot still has outstanding work.
    assert(frame_begin(g));
    d.pipe = image_pipe; d.colors[0] = attach_clear(image, 0, 1, 0, 1);
    unsigned old_image_fb = event_count;
    p = begin_pass(g, &d); assert(p); end_pass(p); assert(event_count == old_image_fb + 1);
    d.pipe = frame_pipe; d.colors[0] = attach_clear(frame_image(g), 0, 0, 0, 1);
    p = begin_pass(g, &d); assert(p); end_pass(p); frame_end(g);
    unsigned before_resize = idle_count;
    uint32_t dimensions[2] = {80, 48};
    xcb_configure_window(connection, window, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, dimensions);
    xcb_get_geometry_reply_t *geometry = xcb_get_geometry_reply(connection, xcb_get_geometry(connection, window), NULL);
    assert(geometry && geometry->width == 80 && geometry->height == 48); free(geometry);
    assert(gpu_resize(g, 80, 48));
    GpuInfo info = gpu_info(g); assert(info.width == 80 && info.height == 48);
    assert(idle_count > before_resize && events[old_image_fb].destroyed && events[swap_fb].destroyed);
    assert(events[old_image_fb].idle_at_destroy > before_resize && events[swap_fb].idle_at_destroy > before_resize);

    // Resized frame-sized images retain their public handle but need a new framebuffer.
    assert(frame_begin(g));
    d.width = 80; d.height = 48; d.pipe = image_pipe; d.colors[0] = attach_clear(image, 0, 0, 1, 1);
    unsigned resized_image_fb = event_count;
    p = begin_pass(g, &d); if (!p) fprintf(stderr, "resized image: %s\n", gpu_error(g)); assert(p); end_pass(p);
    assert(event_count == resized_image_fb + 1 && events[resized_image_fb].width == 80 && events[resized_image_fb].height == 48);
    p = begin_pass(g, &d); assert(p); end_pass(p); assert(event_count == resized_image_fb + 1);
    d.pipe = frame_pipe; d.colors[0] = attach_clear(frame_image(g), 0, 0, 0, 1);
    unsigned resized_swap_fb = event_count;
    p = begin_pass(g, &d); assert(p); end_pass(p);
    assert(event_count == resized_swap_fb + 1 && events[resized_swap_fb].width == 80 && events[resized_swap_fb].height == 48);
    frame_end(g);
    Readback *rb = readback_image_sync(g, SUB(image)); assert(rb);
    DataSpan data = readback_data(g, rb); assert(data.size == 80 * 48 * 4);
    const uint8_t *pixels = data.data;
    for (unsigned i = 0; i < 80 * 48; ++i)
        assert(pixels[4*i] == 0 && pixels[4*i+1] == 0 && pixels[4*i+2] == 255 && pixels[4*i+3] == 255);
    readback_destroy(g, rb);
    image_destroy(g, image); pipe_destroy(g, image_pipe); pipe_destroy(g, frame_pipe);
    gpu_suspend(g); vkDestroySurfaceKHR(gpu_raw_instance(g), surface, NULL); gpu_destroy(g);
    for (unsigned i = 0; i < event_count; ++i) assert(events[i].created && events[i].destroyed);
    xcb_destroy_window(connection, window); xcb_disconnect(connection);
    puts("runtime cache async invalidation and swapchain resize passed");
    return 0;
}
