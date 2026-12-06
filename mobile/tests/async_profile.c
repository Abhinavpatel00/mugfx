#define VK_USE_PLATFORM_XCB_KHR
#include <vulkan/vulkan.h>
#include "vk_mobile.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <xcb/xcb.h>

static unsigned idle_calls, queue_idle_calls, device_idle_calls, fence_calls, acquire_calls, present_calls;
static unsigned query_waits, force_not_ready, force_query_error, fail_submit_after;
static unsigned fail_fence, fail_device_idle, force_acquire_outdated;
VKAPI_ATTR VkResult VKAPI_CALL __real_vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkQueueSubmit(VkQueue q, uint32_t count, const VkSubmitInfo *submits, VkFence fence) {
    if (fail_submit_after && !--fail_submit_after) return VK_ERROR_OUT_OF_HOST_MEMORY;
    return __real_vkQueueSubmit(q, count, submits, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL __real_vkQueueWaitIdle(VkQueue);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkQueueWaitIdle(VkQueue q) { ++idle_calls; ++queue_idle_calls; return __real_vkQueueWaitIdle(q); }
VKAPI_ATTR VkResult VKAPI_CALL __real_vkDeviceWaitIdle(VkDevice);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkDeviceWaitIdle(VkDevice d) {
    ++idle_calls; ++device_idle_calls;
    if (fail_device_idle) { --fail_device_idle; return VK_ERROR_DEVICE_LOST; }
    return __real_vkDeviceWaitIdle(d);
}
VKAPI_ATTR VkResult VKAPI_CALL __real_vkWaitForFences(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkWaitForFences(VkDevice d, uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout) {
    ++fence_calls;
    if (fail_fence) { --fail_fence; return VK_ERROR_DEVICE_LOST; }
    return __real_vkWaitForFences(d, count, fences, all, timeout);
}
VKAPI_ATTR VkResult VKAPI_CALL __real_vkAcquireNextImageKHR(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t *);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkAcquireNextImageKHR(VkDevice d, VkSwapchainKHR swapchain, uint64_t timeout,
                                                           VkSemaphore sem, VkFence fence, uint32_t *index) {
    ++acquire_calls;
    if (force_acquire_outdated) { --force_acquire_outdated; return VK_ERROR_OUT_OF_DATE_KHR; }
    return __real_vkAcquireNextImageKHR(d, swapchain, timeout, sem, fence, index);
}
VKAPI_ATTR VkResult VKAPI_CALL __real_vkQueuePresentKHR(VkQueue, const VkPresentInfoKHR *);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkQueuePresentKHR(VkQueue q, const VkPresentInfoKHR *info) {
    ++present_calls; return __real_vkQueuePresentKHR(q, info);
}
VKAPI_ATTR VkResult VKAPI_CALL __real_vkGetQueryPoolResults(VkDevice, VkQueryPool, uint32_t, uint32_t,
                                                            size_t, void *, VkDeviceSize, VkQueryResultFlags);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkGetQueryPoolResults(VkDevice d, VkQueryPool pool, uint32_t first, uint32_t count,
                                                            size_t size, void *data, VkDeviceSize stride, VkQueryResultFlags flags) {
    if (flags & VK_QUERY_RESULT_WAIT_BIT) ++query_waits;
    if (force_query_error) { --force_query_error; return VK_ERROR_DEVICE_LOST; }
    if (force_not_ready) { --force_not_ready; return VK_NOT_READY; }
    return __real_vkGetQueryPoolResults(d, pool, first, count, size, data, stride, flags);
}

int main(int argc, char **argv) {
    assert(argc == 4);
    xcb_connection_t *c = xcb_connect(NULL, NULL); assert(c && !xcb_connection_has_error(c));
    xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
    xcb_window_t window = xcb_generate_id(c);
    xcb_create_window(c, XCB_COPY_FROM_PARENT, window, screen->root, 0, 0, 64, 64, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, 0, NULL);
    xcb_map_window(c, window); xcb_flush(c);
    Gpu *g = gpu_create(&(GpuDesc){.width = 64, .height = 64, .vsync = true, .enable_validation = true,
        .enable_async_frames = true, .enable_graphics_profiler = true});
    assert(g && gpu_info(g).async_frames);
    VkXcbSurfaceCreateInfoKHR create = {.sType = VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
        .connection = c, .window = window};
    VkSurfaceKHR surface;
    PFN_vkCreateXcbSurfaceKHR make = (PFN_vkCreateXcbSurfaceKHR)vkGetInstanceProcAddr(gpu_raw_instance(g), "vkCreateXcbSurfaceKHR");
    assert(make && make(gpu_raw_instance(g), &create, NULL, &surface) == VK_SUCCESS);
    assert(gpu_set_surface(g, surface));
    ShaderId vs = shader_load_path(g, argv[1], STAGE_VERTEX), fs = shader_load_path(g, argv[2], STAGE_FRAGMENT); assert(vs && fs);
    DrawState state = draw_state_opaque(SC_1, CULL_NONE);
    Pipe pipe = pipe_create(g, &(PipeDesc){.vertex = vs, .fragment = fs, .state = state,
        .format = {.colors = {frame_format(g)}, .color_count = 1}}); assert(HANDLE_VALID(pipe));
    GpuProfileResult result; assert(!gpu_profile_result(g, &result));
    unsigned idle_before = idle_calls, query_before = query_waits;
    for (unsigned frame = 1; frame <= 10; ++frame) {
        unsigned q0 = queue_idle_calls, d0 = device_idle_calls, f0 = fence_calls;
        unsigned a0 = acquire_calls, p0 = present_calls, w0 = query_waits;
        assert(frame_begin(g));
        FrameStats stats = frame_stats(g); assert(stats.frame_id == frame && !stats.frame_gpu_valid);
        assert(!stats.pipeline_stats_valid && !stats.external_tile_load_valid && !stats.external_tile_store_valid);
        assert(stats.waits.queue_idle_calls == queue_idle_calls - q0 && stats.waits.device_idle_calls == device_idle_calls - d0);
        assert(stats.waits.frame_fence_calls == fence_calls - f0 && stats.waits.acquire_calls == acquire_calls - a0);
        assert(stats.waits.query_wait_calls == query_waits - w0 && stats.waits.present_calls == present_calls - p0);
        if (frame <= FRAMES_IN_FLIGHT) assert(!gpu_profile_result(g, &result));
        else {
            assert(gpu_profile_result(g, &result) && result.frame_id == frame - FRAMES_IN_FLIGHT);
            char expected[32]; snprintf(expected, sizeof expected, "outer-%llu", (unsigned long long)result.frame_id);
            assert(result.frame_gpu_valid && isfinite(result.frame_gpu_ms) && result.frame_gpu_ms >= 0);
            assert(result.scope_count == 2 && !strcmp(result.scopes[0].name, expected));
            assert(result.scopes[0].gpu_valid && result.scopes[1].gpu_valid &&
                   result.scopes[0].cpu_valid && result.scopes[1].cpu_valid);
            assert(isfinite(result.scopes[0].gpu_ms) && result.scopes[0].gpu_ms >= 0);
            assert(!strcmp(result.scopes[1].name, "inner"));
        }
        char name[32]; snprintf(name, sizeof name, "outer-%u", frame);
        profile_begin(g, name); profile_begin(g, "inner");
        PassDesc d = {.kind = PASS_GRAPHICS, .pipe = pipe, .state = state, .width = 64, .height = 64,
            .color_count = 1, .colors = {attach_clear(frame_image(g), 0, 0, 0, 1)}};
        Pass *p = begin_pass(g, &d); assert(p); draw(p, SPAN_NIL, 3, 1); end_pass(p);
        profile_end(g); profile_end(g);
        stats = frame_stats(g); assert(stats.scope_count == 2 && !stats.scopes[0].gpu_valid && !stats.scopes[1].gpu_valid);
        frame_end(g);
        stats = frame_stats(g);
        assert(stats.waits.queue_idle_calls == queue_idle_calls - q0 && stats.waits.device_idle_calls == device_idle_calls - d0);
        assert(stats.waits.frame_fence_calls == fence_calls - f0 && stats.waits.acquire_calls == acquire_calls - a0);
        assert(stats.waits.query_wait_calls == query_waits - w0 && stats.waits.present_calls == present_calls - p0);
        assert(stats.waits.acquire_calls == 1 && stats.waits.present_calls == 1);
        assert(stats.waits.frame_fence_calls == (frame > FRAMES_IN_FLIGHT ? 1u : 0u));
        assert(idle_calls == idle_before && query_waits == query_before);
    }
    // Standalone scopes use a separate query range even with frame slots still
    // pending. This synchronous path may wait, unlike in-frame profiling.
    profile_begin(g, "standalone with pending frames"); profile_end(g);
    assert(frame_stats(g).scopes[2].gpu_valid);
    // Draining several slots in slot order must publish the newest frame, not
    // whichever slot happens to be visited last. Between-frame waits remain in
    // the current stats interval until the next frame_begin reset.
    uint64_t device_before = frame_stats(g).waits.device_idle_calls;
    gpu_wait_idle(g);
    assert(frame_stats(g).waits.device_idle_calls == device_before + 1);
    assert(gpu_profile_result(g, &result) && result.frame_id == 10 && result.frame_gpu_valid);
    assert(!strcmp(result.scopes[0].name, "outer-10") && result.scopes[0].gpu_valid);
    GpuProfileResult snapshot = result;

    // An unclosed scope remains unavailable; do not wait for an unwritten query.
    assert(frame_begin(g)); assert(frame_stats(g).frame_id == 11);
    profile_begin(g, "unclosed"); frame_end(g);
    assert(strstr(gpu_error(g), "unclosed profile scope"));
    gpu_wait_idle(g);
    assert(gpu_profile_result(g, &result) && result.frame_id == 11 && result.frame_gpu_valid);
    assert(result.scope_count == 1 && !result.scopes[0].gpu_valid && !result.scopes[0].cpu_valid);
    assert(snapshot.frame_id == 10 && !strcmp(snapshot.scopes[0].name, "outer-10"));

    // Mock an unavailable frame query after the fence: publish an invalid flag,
    // never a fabricated valid zero. Other scope queries can still be valid.
    assert(frame_begin(g)); profile_begin(g, "available scope"); profile_end(g); frame_end(g);
    force_not_ready = 1; gpu_wait_idle(g);
    assert(gpu_profile_result(g, &result) && result.frame_id == 12 && !result.frame_gpu_valid);
    assert(result.scope_count == 1 && result.scopes[0].gpu_valid && result.scopes[0].cpu_valid);

    // Standalone scopes keep their synchronous semantics and must not reset
    // any in-flight slot query range. A scope cannot cross frame_begin.
    profile_begin(g, "standalone");
    assert(!frame_begin(g));
    profile_end(g);
    FrameStats stats = frame_stats(g);
    assert(stats.scope_count == 2 && stats.scopes[1].gpu_valid);
    assert(gpu_profile_result(g, &result) && result.frame_id == 12);
    assert(frame_begin(g)); profile_begin(g, "after standalone"); profile_end(g); frame_end(g);
    gpu_wait_idle(g); assert(gpu_profile_result(g, &result) && result.frame_id == 13 && result.scopes[0].gpu_valid);

    // Idle midway through an active frame retires timestamp command buffers,
    // but the eventual frame profile must still use the same slot queries.
    assert(frame_begin(g)); profile_begin(g, "before idle"); gpu_wait_idle(g);
    profile_begin(g, "after idle"); profile_end(g); profile_end(g); frame_end(g); gpu_wait_idle(g);
    assert(gpu_profile_result(g, &result) && result.frame_id == 14 && result.frame_gpu_valid);
    assert(result.scope_count == 2 && result.scopes[0].gpu_valid && result.scopes[1].gpu_valid);

    // Failed timestamp submissions leave those scope timings unavailable.
    assert(frame_begin(g)); fail_submit_after = 1; profile_begin(g, "failed start"); profile_end(g);
    profile_begin(g, "failed end"); fail_submit_after = 1; profile_end(g); frame_end(g); gpu_wait_idle(g);
    assert(gpu_profile_result(g, &result) && result.frame_id == 15 && result.frame_gpu_valid);
    assert(result.scope_count == 2 && !result.scopes[0].gpu_valid && !result.scopes[1].gpu_valid);
    assert(result.scopes[0].cpu_valid && result.scopes[1].cpu_valid);

    // All 64 query pairs fit; unwritten extra queries are never read.
    assert(frame_begin(g));
    for (unsigned i = 0; i < MAX_PROFILE_SCOPES; ++i) { profile_begin(g, "scope"); profile_end(g); }
    frame_end(g); gpu_wait_idle(g);
    assert(gpu_profile_result(g, &result) && result.frame_id == 16 && result.scope_count == MAX_PROFILE_SCOPES);
    for (unsigned i = 0; i < MAX_PROFILE_SCOPES; ++i) assert(result.scopes[i].gpu_valid && result.scopes[i].cpu_valid);

    // Failure when submitting frame-start timestamps must release the acquired
    // swapchain cleanly. The failed frame is not assigned an ID.
    fail_submit_after = 2; assert(!frame_begin(g));
    assert(strstr(gpu_error(g), "profile command submission failed"));
    assert(gpu_resume(g, surface, 64, 64));
    assert(frame_begin(g)); assert(frame_stats(g).frame_id == 17);
    profile_begin(g, "abandoned"); gpu_suspend(g);
    assert(gpu_resume(g, surface, 64, 64));
    assert(frame_begin(g)); assert(frame_stats(g).frame_id == 18); frame_end(g); gpu_wait_idle(g);
    assert(gpu_profile_result(g, &result) && result.frame_id == 18 && result.frame_gpu_valid && !result.scope_count);

    // Failed waits are counted. Early frame_begin failure leaves the previous
    // stats interval in place; a later successful begin starts a fresh one.
    uint64_t prev_device = frame_stats(g).waits.device_idle_calls;
    fail_device_idle = 1; gpu_wait_idle(g);
    assert(frame_stats(g).waits.device_idle_calls == prev_device + 1);
    uint64_t prev_fence = frame_stats(g).waits.frame_fence_calls;
    fail_fence = 1; assert(!frame_begin(g));
    assert(frame_stats(g).frame_id == 18 && frame_stats(g).waits.frame_fence_calls == prev_fence + 1);
    force_acquire_outdated = 1; assert(frame_begin(g)); stats = frame_stats(g);
    assert(stats.frame_id == 19 && stats.waits.frame_fence_calls == 1 && stats.waits.acquire_calls == 2);
    assert(stats.waits.device_idle_calls >= 1 && !stats.waits.present_calls);
    frame_end(g); assert(frame_stats(g).waits.present_calls == 1);

    pipe_destroy(g, pipe); gpu_suspend(g); vkDestroySurfaceKHR(gpu_raw_instance(g), surface, NULL); gpu_destroy(g);

    // Existing synchronous GPU profiling still returns current frame timings.
    g = gpu_create(&(GpuDesc){.width = 64, .height = 64, .vsync = true,
        .enable_validation = true, .enable_graphics_profiler = true}); assert(g && !gpu_info(g).async_frames);
    make = (PFN_vkCreateXcbSurfaceKHR)vkGetInstanceProcAddr(gpu_raw_instance(g), "vkCreateXcbSurfaceKHR");
    assert(make && make(gpu_raw_instance(g), &create, NULL, &surface) == VK_SUCCESS);
    assert(gpu_set_surface(g, surface));
    unsigned q0 = queue_idle_calls, d0 = device_idle_calls, f0 = fence_calls;
    unsigned a0 = acquire_calls, p0 = present_calls, w0 = query_waits;
    assert(frame_begin(g)); profile_begin(g, "sync"); profile_end(g); frame_end(g);
    stats = frame_stats(g); assert(stats.frame_id == 1 && stats.frame_gpu_valid && stats.scopes[0].gpu_valid);
    assert(stats.waits.queue_idle_calls == queue_idle_calls - q0 && stats.waits.device_idle_calls == device_idle_calls - d0);
    assert(stats.waits.frame_fence_calls == fence_calls - f0 && stats.waits.acquire_calls == acquire_calls - a0);
    assert(stats.waits.query_wait_calls == query_waits - w0 && stats.waits.present_calls == present_calls - p0);
    assert(stats.waits.queue_idle_calls == 5 && stats.waits.query_wait_calls == 2);
    assert(!stats.pipeline_stats_valid && !stats.external_tile_load_valid && !stats.external_tile_store_valid);
    assert(!gpu_profile_result(g, &result));
    gpu_suspend(g); vkDestroySurfaceKHR(gpu_raw_instance(g), surface, NULL); gpu_destroy(g);
    g = gpu_create(&(GpuDesc){.enable_validation = true, .enable_async_frames = true,
        .enable_graphics_profiler = true, .enable_pipeline_stats = true});
    if (g) {
        assert(!gpu_info(g).async_frames && frame_stats(g).pipeline_stats_valid);
        assert(!frame_stats(g).compute_shader_invocations); // enabled, no submitted passes
        profile_begin(g, "pipeline stats fallback"); profile_end(g);
        assert(frame_stats(g).scopes[0].gpu_valid);
        Buffer buffer = buffer_host(g, 64); assert(HANDLE_VALID(buffer));
        Range range = RANGE(buffer, 64); uint32_t zero[16] = {0};
        Upload *upload = upload_begin(g); assert(upload); upload_buffer(upload, range, (DataSpan){ zero, (uint32_t)(range).size }); upload_end(g, upload);
        ShaderId cs = shader_load_path(g, argv[3], STAGE_COMPUTE); assert(cs);
        Pipe compute = pipe_compute(g, cs); assert(HANDLE_VALID(compute));
        PassDesc desc = {.kind = PASS_COMPUTE, .pipe = compute, .buffer_count = 1,
            .buffers = {use_storage_buffer(range, ACC_RW, STAGE_COMPUTE)}};
        uint64_t query_before_stats = frame_stats(g).waits.query_wait_calls;
        Pass *pass = begin_pass(g, &desc); assert(pass); bind_storage_buffer(pass, range);
        dispatch(pass, SPAN_NIL, 16, 1, 1); end_pass(pass);
        stats = frame_stats(g); assert(stats.pipeline_stats_valid && stats.compute_shader_invocations >= 16);
        assert(stats.waits.query_wait_calls == query_before_stats + 1);
        pass = begin_pass(g, &desc); assert(pass); bind_storage_buffer(pass, range);
        dispatch(pass, SPAN_NIL, 16, 1, 1); force_query_error = 1; end_pass(pass);
        assert(!frame_stats(g).pipeline_stats_valid && strstr(gpu_error(g), "pipeline statistics read failed"));
        pass = begin_pass(g, &desc); assert(pass); bind_storage_buffer(pass, range);
        dispatch(pass, SPAN_NIL, 16, 1, 1); end_pass(pass);
        assert(!frame_stats(g).pipeline_stats_valid); // a later success cannot repair a partial total
        make = (PFN_vkCreateXcbSurfaceKHR)vkGetInstanceProcAddr(gpu_raw_instance(g), "vkCreateXcbSurfaceKHR");
        assert(make && make(gpu_raw_instance(g), &create, NULL, &surface) == VK_SUCCESS);
        assert(gpu_set_surface(g, surface) && frame_begin(g));
        stats = frame_stats(g); assert(stats.pipeline_stats_valid && !stats.compute_shader_invocations);
        pass = begin_pass(g, &desc); assert(pass); bind_storage_buffer(pass, range); dispatch(pass, SPAN_NIL, 16, 1, 1);
        uint64_t q_before_fail = frame_stats(g).waits.queue_idle_calls;
        uint64_t query_before_fail = frame_stats(g).waits.query_wait_calls;
        fail_submit_after = 1; end_pass(pass);
        stats = frame_stats(g); assert(!stats.pipeline_stats_valid && strstr(gpu_error(g), "pass submission failed"));
        assert(stats.waits.queue_idle_calls == q_before_fail && stats.waits.query_wait_calls == query_before_fail);
        frame_end(g);
        assert(frame_begin(g) && frame_stats(g).pipeline_stats_valid); frame_end(g);
        gpu_suspend(g); vkDestroySurfaceKHR(gpu_raw_instance(g), surface, NULL);
        pipe_destroy(g, compute); buffer_destroy(g, buffer); gpu_destroy(g);
    } else puts("SKIP: pipeline statistics unavailable");
    xcb_destroy_window(c, window); xcb_disconnect(c);
    puts("async profiling frame association, retirement, unavailable results and standalone scopes passed");
    return 0;
}
