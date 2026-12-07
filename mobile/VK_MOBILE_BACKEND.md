# Vulkan mobile backend

`vk_mobile.h` is the public interface and `vk_mobile.c` is its single-queue
Vulkan implementation. The other API designs in this repository are separate
projects; do not combine their headers or assume their documentation describes
this backend. Consult the header for the interface, resource declarations,
shader descriptor ABI, ownership rules and device limits.

## Build

The backend requires Vulkan headers and loader and the `mu_lib` arena headers.
For this workspace on Linux:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror \
  -I. -I../desktop/external/vulkan/include -I../mu_lib \
  -c vk_mobile.c -o vk_mobile.o
# Link vk_mobile.o and your application with the Vulkan loader and -lm.
```

Vulkan 1.1 core is the minimum. Newer optional capabilities are negotiated and
reported through `gpu_info()`, not assumed. The baseline uses SPIR-V binaries;
GLSL source compilation requires `VK_MOBILE_WITH_SHADERC` and shaderc at build
and link time. Every shader and resource use must obey the declared pass and
shader ABI; the backend does not fully reflect or validate arbitrary SPIR-V.
An optional conservative offline checker is documented in `tools/README.md`;
it does not replace validation against the target device and application.

## Optional runtime shader reflection

`make reflect` builds `libvk_mobile_reflect.a` separately from the default
`libvk_mobile.a`. Alternatively, compile `vk_mobile.c` with
`-DVK_MOBILE_WITH_SPIRV_REFLECT` and link
`external/spirv-reflect/spirv_reflect.c` into the application. The included
source subset is Apache-2.0 licensed; see its `README.mobile.md` and `LICENSE`.
The default build adds no reflection code or dependency.

In this build `shader_load()` parses and retains a SPIRV-Reflect module until
`gpu_destroy()`. Before `vkCreateShaderModule`, it checks declared, module-wide
capabilities with unambiguous core-feature requirements against the features
actually enabled on the logical device: geometry/tessellation, Float64, Int64,
Int16, point size, image gather/multisample/cube arrays, four dynamic descriptor
indexing capabilities, clip/cull distance, sample shading/interpolation, sparse
residency, MinLod and multi-viewport. The error names the disabled feature.
Capabilities with core-version/extension alternatives are not rejected by this
check just because a feature bit is off. Other existing shader-load checks still
apply. Load failure frees temporary reflection metadata.

Before public graphics/compute pipeline creation (including `pipe_warm`
variants), the backend checks the selected entry point and stage, used descriptor
set/binding/type, array size versus actual layout capacity, input-attachment
index/mask and reflected push-constant range. For flat scalar/vector vertex
inputs it also checks that each location is supplied and its numeric category
matches the vertex attribute (including 64-bit incompatibility). These checks
occur before Vulkan pipeline creation; failure returns `PIPE_NIL` or leaves the
variant unwarmed and sets `gpu_error()`. Selected entry-point overrides are
checked independently; the module and reflection allocations remain alive
until `gpu_destroy()`.

This is a **partial compatibility check**, not SPIR-V validation. It cannot
prove complete device feature/extension support, all graphics-stage storage or
indexing requirements, matrix/array/interface-block vertex inputs, inter-stage
shader interface matching, attachment formats, push values, bound resource
validity, pass declarations, or synchronization.
Specialization-sized push-constant blocks and descriptor arrays involving any
`OpSpecConstantOp` are conservatively rejected; a module with any such
operation and a used push block is also rejected, even if unrelated. These are
checker limitations, not claims that the shader is invalid. Use trusted
SPIR-V validated offline; do not treat reflection as a security boundary.
Run `spirv-val` and Vulkan validation layers as complementary checks.

Host tests require `glslangValidator`, `spirv-link`, `spirv-val`, a Vulkan
loader and the validation layer: `make runtime-reflect-test`. They cover real
native and forced-1.1 paths on the available implementation, including disabled
Float64 module rejection and flat vertex-input checks, and synthetic
bindless/feature branches; they do not establish Android behavior. A synthetic
host comparison of startup and executable sizes is in
[`bench/runtime_reflection`](bench/runtime_reflection/README.md). Startup,
binary-size and memory impact remain unmeasured on phones.

## Optional pipeline-cache persistence

The backend can export its Vulkan pipeline cache and merge previously exported,
compatible data after device creation. The separate opt-in POSIX file helper in
[`optional/`](optional/README.md) adds bounded file I/O, device/driver and app
version checks, accidental-corruption detection and atomic replacement. It
requires trusted app-private storage; it is not a security boundary. Cache
misses or failures are non-fatal to normal application operation. It has host
integration and injected failure tests, but has not been validated or timed on
Android devices. A successful load does not establish a cache hit or speedup.

## Optional memory allocation accounting

`gpu_memory_stats()` always reports the physical device's Vulkan memory types,
heap indices, property flags, heap sizes and `maxMemoryAllocationCount`.
Enable `.enable_memory_tracking = true` in `GpuDesc` to additionally count this
backend's direct `vkAllocateMemory` calls and failures, live requested bytes
and allocations, and high-water marks, globally and per selected type. Counts
are lifetime totals and are not reset at frame boundaries. Rebuild the backend
and application together after the `GpuDesc` header change.

```c
Gpu *g = gpu_create(&(GpuDesc){ .enable_memory_tracking = true });
if (!g) return; /* handle creation failure */
GpuMemoryStats stats;
if (gpu_memory_stats(g, &stats) && stats.counters_valid) {
    for (uint32_t i = 0; i < stats.memory_type_count; ++i) {
        GpuMemoryTypeStats type = stats.types[i];
        /* inspect type.property_flags, type.heap_index, type.live_bytes,
           type.peak_bytes and type.allocation_failures */
    }
}
```

This is allocation bookkeeping, **not** a driver memory-budget query. Heap size
is not available/free budget; requested `VkDeviceMemory` allocation sizes are
not physical residency or total process/driver usage. They exclude Vulkan driver
internal allocations, swapchain backing, host arenas, descriptor pools and
external application allocations. Imported Android hardware-buffer memory is
counted at the Vulkan allocation size even though its underlying storage is
external and may also be counted elsewhere. The reported Vulkan allocation
limit is device-wide, not a remaining per-application allowance. Failure
counts cover `vkAllocateMemory` results only, not earlier type selection or
later bind/map failures; successful allocations that fail later are counted
until their cleanup frees them.

Tracking adds a separate host arena and linear searches through a bounded
`GPU_MEMORY_TRACK_CAPACITY` (4,096) record table; it is off by default and
its performance overhead has not been measured. It never changes selected
memory types or blocks an allocation when the table fills. If the table fills,
an unexpected free occurs or an integer counter overflows, `counters_valid`
becomes false permanently and **all dynamic counts and bytes are unavailable**;
static memory properties remain available. Creating the Gpu with tracking
requested can fail if the host accounting arena cannot be created. Polling
statistics does not wait for the GPU. Async staging allocations remain live in
these counts until the backend observes completion and frees them, not merely
until the device has finished. Externally synchronize access to the same Gpu.

`make memory-stats-test` exercises bounded bookkeeping, counter invalidation,
allocation/bind/map failure cleanup, type metadata and async upload retirement
on native and forced Vulkan 1.1 lavapipe. The async frame test also checks
tracking across frame slots. Android imports and actual Android memory pressure
remain unvalidated; no memory policy or device performance claim is implied.

## Optional asynchronous buffer-upload tickets

`upload_buffer_async(g, range, bytes)` copies caller data into a dedicated
mapped staging allocation, flushes it if needed, submits a buffer copy on the
existing queue, and returns a generation-checked ticket without calling queue
or device idle. Allocation, mapping and the CPU copy can still take time. The
source may be reused after the call returns; if it points into mapped GPU
memory, it must already be safe for CPU access. Only standalone destination
buffers are supported; arena and internal transfer backing buffers are rejected
because their storage can be recycled. Existing `begin_upload`/`end_upload`
behavior is unchanged; image uploads and copies remain synchronous. The
[transfer-extension review](ASYNC_TRANSFER_REVIEW.md) documents why image,
copy and arena-backed tickets are deferred and what their lifetimes would require.

The submission has a conservative dependency on earlier queue work and records
the transfer write for subsequent declared pass uses. The destination must
stay alive; `buffer_destroy()` waits for idle before destroying it. A later
pass on the same queue can consume the range without first waiting on the
ticket, provided the pass declares its actual use. The ticket means only that
**this upload** has completed; it does not mean later queued work is done.
Mapped CPU access must not race any later GPU work. Tickets belong to the Gpu
that created them and must not be passed to another Gpu.

```c
UploadTicket ticket = upload_buffer_async(g, destination, source);
if (!HANDLE_VALID(ticket)) return; /* report gpu_error(g) in the app */
/* Source may now be reused; declare destination in any later pass. */
UploadTicketStatus status = upload_ticket_poll(g, ticket); /* no GPU wait */
if (status == UPLOAD_TICKET_COMPLETE) {
    upload_ticket_release(g, ticket);
} else if (status == UPLOAD_TICKET_PENDING) {
    /* Keep the ticket; poll later or wait with a nanosecond timeout. */
} else {
    /* Do not assume completion. Handle error/device loss; see gpu_error(g). */
}
```

There are at most `MAX_UPLOAD_TICKETS` (16) unreleased tickets and
`MAX_UPLOAD_IN_FLIGHT_BYTES` (256 MiB) of submitted payload awaiting observed
completion. The latter is not a cap on actual Vulkan allocation overhead.
A successful poll/wait or successful `gpu_wait_idle()` retires the staging,
command and fence; the ticket remains complete until explicitly released.
Work that has completed on the device but has not been polled/waited still
counts toward the byte cap. A wait timeout or other fence error does not free
potentially in-use resources. Device loss makes affected tickets fail rather
than falsely reporting completion. A failed or unexpectedly lost submission
can leave destination contents indeterminate; recover the device rather than
using it as if the upload succeeded. On uncertain submission errors, the
backend retains possible in-flight resources until a device idle/lost-device
wait. `gpu_try_destroy()` reports whether teardown was safe; if it returns
false the Gpu remains alive and may be retried. `gpu_destroy()` returns the same
checked result.

`make async-upload-test` requires the host Vulkan test dependencies, XCB and
Xvfb. It checks a 20 MiB-plus upload, source reuse, readback, range hazards,
frame-slot interleaving, exhaustion, stale tickets and injected failures on
native/forced-1.1 lavapipe with synchronization validation. The noncoherent
flush branch is simulated with coherent memory, not tested on real noncoherent
hardware. These tests do not establish Android correctness or performance.

## Execution and limitations

- Graphics/compute/transfer submissions use one queue. Optional asynchronous
  frames defer destruction until the frame slot fence completes. Timestamp
  profiling supports asynchronous frames; pipeline-statistics profiling still
  forces the synchronous path. Upload/readback and some resource mutations can
  wait; do not assume every operation is non-blocking.
- Buffers currently use host-visible backing, including `buffer_device`;
  `host_visible` controls public mapping, not whether the backing is host-visible.
  This can restrict allocations or performance on discrete GPUs. Access to a
  `Gpu` from multiple host threads must be externally synchronized.
- Indirect-count draws, buffer device addresses, depth
  resolve, multiview, shader draw parameters, and individual format features
  depend on the device and/or negotiated core version. Check `GpuInfo` and the
  resource creation result; no Vulkan 1.2 or 1.3 extension is mandatory.
- Graphics storage writes use conservative barriers and may split a render
  pass between draws. Attachments are stored and reloaded, potentially forcing
  lazy transient allocations and expensive tile-memory traffic. `frame_stats()`
  reports the number of recorded splits in successfully submitted passes and
  up to `MAX_SPLIT_PASS_STATS` per-pass details, with an overflow count. Details
  include the copied pass name, size, samples, caller-declared attachment
  formats/load/store/resolve, and separate storage-barrier and indirect-count
  expansion counts. Counters reset at `frame_begin()` and otherwise accumulate.
  They are not bandwidth measurements or proof of tile-memory traffic. For multi-draw
  shaders using `DrawIndex`, the backend uses a native multi-draw command when
  available and rejects a multi-draw that would need splitting; it does not
  silently change draw IDs. Large indirect-count expansions may exceed limits.
- Android AHardwareBuffer import supports unprotected, single-layer buffers;
  external/YUV copy is optional and uses YCbCr and push descriptors. The
  caller owns producer synchronization and follows the header's ownership
  contract. The external-copy path produces an independent RGBA8 image, not a
  zero-copy texture. Neither Android buffer import nor actual Android sync-file
  behavior has been tested on a device.
- Error handling and lifecycle restrictions are documented in the header.
  Synchronization is only as complete as the resource uses declared by the
  caller. Shader capabilities not explicitly checked remain the caller's duty.

## Wait-call and counter availability telemetry

`frame_stats(g).waits` counts backend calls that can block the calling thread:
`device_idle_calls`, `queue_idle_calls`, `frame_fence_calls`,
`upload_fence_calls` (including zero-timeout waits), query requests made with
`VK_QUERY_RESULT_WAIT_BIT`, `acquire_calls` and `present_calls`. They count
**attempts**, including errors and swapchain acquire retries, not the number of
actual stalls or their duration. Internal driver waits, app-issued Vulkan calls,
and Android producer sync-fd polls are not counted. Non-waiting query reads in
the async profiler are not counted as query waits.

The counters for a frame include its `frame_begin()` fence wait and acquire,
even though these occur before the normal statistics reset. They continue
accumulating after `frame_end()` until the next frame reset, so operations such
as `gpu_wait_idle()` between frames are attributed to the previous interval.
An early failed `frame_begin()` leaves its attempted waits in that previous
interval. If failure happens after acquisition and the reset, the partial
interval has frame ID zero. `frame_cpu_ms` starts later, after acquisition and
its associated setup; the call counters do not change that timing boundary.

`pipeline_stats_valid` is true only when pipeline statistics were enabled and
no pass submission or pipeline-statistics query failed in the current interval.
A zero count with a true flag is a valid count, including an interval with no
submitted passes. A failure makes the accumulated counters incomplete until the
next frame reset. The external tile load/store fields are **not measured**:
their individual validity flags are false and their zeros do not imply zero
traffic. These flags are independent of the timestamp availability flags.
Recompile clients against the updated header because `FrameStats` has changed.

## Asynchronous timestamp profiles

Set both `enable_async_frames` and `enable_graphics_profiler` in `GpuDesc`, then
check `gpu_info(g).async_frames`. Requesting pipeline statistics still forces
synchronous frames; profiler creation also requires queue timestamp support.
The pipeline-statistics counters and timestamp profiler are separate features.

`frame_stats(g)` describes the current/most recently ended frame and assigns it a
1-based `frame_id`. With async profiling its GPU timings remain invalid there:
read the most recent *completed* timing snapshot using
`gpu_profile_result(g, &result)`. This call does not wait or poll the GPU. A
result is collected when a frame slot is retired on reuse, or when an explicit
operation such as `gpu_wait_idle()` waits and retires frames. It returns `false`
until one is collected; results can be skipped when multiple slots retire at
once. Match `result.frame_id` to `FrameStats.frame_id`. The output is a copy,
including names, and is not changed by subsequent frames.

```c
if (frame_begin(g)) {
    uint64_t frame_id = frame_stats(g).frame_id;
    profile_begin(g, "scene");
    /* record and end passes */
    profile_end(g);
    frame_end(g);
    GpuProfileResult done;
    if (gpu_profile_result(g, &done) && done.frame_gpu_valid) {
        /* done.frame_id may be older than frame_id */
        (void)frame_id;
    }
}
```

`frame_gpu_valid` and per-scope `gpu_valid` indicate availability; a zero
number without a valid flag is not a measurement. An unclosed scope has neither
a valid CPU nor GPU scope time in the completed async result. Its frame can
still have a valid frame GPU time. `frame_end` reports an unclosed scope through
`gpu_error()` and clears it; `frame_begin` rejects an open standalone scope.
Synchronous profiling still places timings in `frame_stats`, with validity flags.
Standalone scopes outside an async frame use the synchronous path and can wait.
Scope names in `FrameStats` retain the existing GPU-owned lifetime; completed
result names are copied. Timestamp commands are separate queue submissions;
profiling has overhead and does not promise production-equivalent frame times.
GPU frame timestamps bracket queued GPU work, not display presentation. CPU
frame time includes the queue-present call. The query pool is split by frame
slot and a separate standalone range; query results are read without a query
wait after the slot fence signals or the device is idle.

The async profiler's host regression (`bash tests/run_async_profile.sh`) covers
slot reuse, frame association, nested and unclosed scopes, unavailable results,
submission failures, mid-frame idle, suspend/resume, the synchronous fallback,
and a build forced to request Vulkan 1.1. It uses Xvfb and software Vulkan when
configured that way; no Android hardware behavior or overhead has been verified.

## Surviving Android Auto-Rotate & Surface Transitions

Android configuration changes (auto-rotate, foldable unfold, split-screen resize) can
either recreate the `Activity` or mutate the `ANativeWindow` and `VkSurfaceKHR`
asynchronously across frames. Applications built directly on `vk_mobile` should follow
this lifecycle checklist:

1. **Declare `configChanges` in `AndroidManifest.xml`**:
   Include `android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboardHidden|uiMode"`
   (and `android:resizeableActivity="true"`, without locking `screenOrientation`) so
   Android does not teardown and cold-restart `NativeActivity` on every rotation.

2. **Poll `ANativeWindow_getWidth` / `ANativeWindow_getHeight` before `frame_begin()`**:
   Android NDK frequently delivers `APP_CMD_CONFIG_CHANGED` *before* WindowManagerService
   updates the underlying `ANativeWindow` dimensions, and does not always emit
   `APP_CMD_WINDOW_RESIZED`. Each frame when `app->window != NULL`:
   ```c
   int32_t ww = ANativeWindow_getWidth(app->window);
   int32_t wh = ANativeWindow_getHeight(app->window);
   GpuInfo info = gpu_info(gpu);
   if (ww > 0 && wh > 0 && ((uint32_t)ww != info.width || (uint32_t)wh != info.height)) {
       if (!gpu_resize(gpu, (uint32_t)ww, (uint32_t)wh)) {
           /* Handle gpu_error(gpu); retry after the surface is usable. */
       }
   }
   ```
   Call `gpu_resize()` *before* updating your projection/UI layout and *before* `frame_begin()`,
   so vertices, swapchain extent, and `frame_transform()` stay synchronized on the rotated frame
   (avoiding stretched half-width/aspect-warped frames).

3. **Suspend and resume across `APP_CMD_TERM_WINDOW` / `APP_CMD_INIT_WINDOW`**:
   Never destroy and recreate `Gpu` when Android temporarily destroys the window surface
   during transitions or sleep. Instead:
   - When `app->window` becomes `NULL` (`APP_CMD_TERM_WINDOW`): call `gpu_suspend(gpu);`
     and `vkDestroySurfaceKHR(gpu_raw_instance(gpu), surface, NULL);`. Pipelines, cached
     render passes, images, buffers, and state remain intact.
   - When `app->window` returns (`APP_CMD_INIT_WINDOW`): create the new `VkSurfaceKHR` and
     call `gpu_resume(gpu, surface, ww, wh)`. Swapchain and `frame_sized` images are rebuilt
     without stalling on shader/pipeline recompilation.

4. **Pre-rotation & safe-area insets**:
   - Either keep `handle_surface_pre_rotation = false` (default; SurfaceFlinger composes
     upright) or set `handle_surface_pre_rotation = true` and multiply clip coordinates by
     `frame_pre_rotation_matrix(gpu, mat4)` using the logical dimensions swapped according to
     `frame_transform(gpu)` (`TRANSFORM_ROTATE_90` / `270`).
   - Re-query `WindowInsets` for ~15–20 frames after a rotation, as Android animates system
     navigation bars onto the new screen edge slightly after `ANativeWindow` resizes.

## Caching Inside `vk_mobile.c`

`vk_mobile.c` hashes and caches repeating Vulkan objects internally across frames and passes:
- `VkRenderPass`, `VkFramebuffer`, and `VkImageView` handles are hashed on `Gpu` and
  invalidated automatically on `image_destroy()`, `swapchain_release()`, `gpu_resize()`, and
  `gpu_destroy()`.
- Per-pass descriptor sets (`bind_sampled_image`, `bind_storage_image`, `bind_sampler`)
  are hashed per `Pass` with redundant-bind elision and automatic descriptor-pool overflow
  chaining. Set 3 is one `*_DYNAMIC` set per pass: `bind_uniform_buffer` and
  `bind_storage_buffer` only pass `range.offset`, so no descriptor write and no pool
  allocation sits on the per-draw path. Descriptor indexing (bindless) is not used at all:
  measured 2.3x slower for non-uniform texture indexing on Mali-G57 and no faster than
  bindful for uniform indexing (see `DESCRIPTOR_MANAGEMENT.md`).

## Regression tests

On Linux, install a Vulkan loader and implementation, Khronos validation layer,
`glslangValidator`, Xvfb, XCB development libraries and Python 3. Then run:

```sh
bash tests/run_all.sh
```

The GPU tests enable synchronization validation and run on the native device
and on a build forced to request Vulkan 1.1 paths. The latter tests code paths
on the available driver, **not** a physical Vulkan 1.1 GPU. The Android-named
host test uses a core multi-planar Vulkan image and mocked input checks; it is
not an AHardwareBuffer, an Android runtime, or a real sync-file test. Some
feature-dependent tests print `SKIP` when the device lacks the feature. The
separate barrier/tracker helpers and their `check.sh` now live under
`experimental/`; they are not part of the library or its test run.
