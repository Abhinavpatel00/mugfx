# mobile — `vk_mobile`, a mobile-first Vulkan API

> **New to the mobile API? Start with [`API_GUIDE.md`](API_GUIDE.md).** It is the
> end-to-end guide: build/link recipe, Android 11 / Vulkan 1.0 manifest,
> lifecycle, frame graph, resources, shaders/pipelines, input and resolution
> scaling, profiling, pipeline cache, pitfalls, and a task-to-API index.

`vk_mobile.h` is the public interface and `vk_mobile.c` is its single-queue
Vulkan implementation. Its render-pass, framebuffer, image-view and descriptor
caches are implemented in `vk_mobile.c`. `pass_cache.c` is a separate working
sketch with its own self-test; the backend does not call it. It remains in the
static archive for compatibility, but its self-test does not test the runtime
caches.

The API is designed around two dynamic states (viewport and scissor); blend,
depth, cull, topology, sample count and colour write mask are baked into a
static `VkPipeline`. See the header for the interface, resource declarations,
shader descriptor ABI, ownership rules and device limits, and
[`VK_MOBILE_BACKEND.md`](VK_MOBILE_BACKEND.md) for execution and limitations.

## Build

```sh
make               # libvk_mobile.a  (vk_mobile.o + pass_cache.o)
make syntax        # compile with -Werror, no link
make test          # pass-cache self-test (no device)
make reflect       # optional libvk_mobile_reflect.a, with runtime shader checks
make smoke         # vk_mobile smoke test (needs a Vulkan loader + device)
```

The build needs the Vulkan headers in `../desktop/external/vulkan/include` and
`mu_lib`'s arena headers in `../mu_lib`; both are in this
repository. Override `VULKAN=` / `MU_LIB=` to point elsewhere.

To use the library in your own program, compile `vk_mobile.c` and
`pass_cache.c` with:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror \
  -I path/to/mobile \
  -I path/to/desktop/external/vulkan/include \
  -I path/to/mu_lib \
  your_app.c vk_mobile.c pass_cache.c -lvulkan -lm
```

Vulkan 1.0 core is the minimum; newer optional capabilities are negotiated and
reported through `gpu_info()`. GLSL source compilation (instead of precompiled
SPIR-V) requires `VK_MOBILE_WITH_SHADERC` and shaderc at build and link time.
The optional runtime-reflection build and its limitations are described in
[`VK_MOBILE_BACKEND.md`](VK_MOBILE_BACKEND.md#optional-runtime-shader-reflection).
For best-effort, app-private pipeline cache persistence, see the optional
[POSIX cache helper](optional/README.md). For remote startup diagnostics, build
a separate APK with `mobile/tools/android_apk.sh --diagnostics`; see
[`optional/ANDROID.md`](optional/ANDROID.md#diagnostic-apks). The optional
[asynchronous buffer-upload tickets](VK_MOBILE_BACKEND.md#optional-asynchronous-buffer-upload-tickets)
use the existing queue; synchronous uploads remain available. Optional
[memory allocation accounting](VK_MOBILE_BACKEND.md#optional-memory-allocation-accounting)
reports selected Vulkan memory types and backend allocation counts without changing allocation policy.

## Layout

| Path | What it is |
|---|---|
| `API_GUIDE.md` | **Start here.** End-to-end usage guide for Android apps. |
| `vk_mobile.h` / `vk_mobile.c` | The API and its Vulkan backend. |
| `pass_cache.c` | Independent pass-cache sketch and host-only self-test; not used by `vk_mobile.c`. |
| `draw_count_expand_spv.inc`, `android_ycbcr_spv.inc` | Embedded SPIR-V used by the backend. |
| `tests/` | Regression tests (`bash tests/run_all.sh`; needs a Vulkan device). `run_runtime_cache.sh` and `run_runtime_cache_frames.sh` test runtime caches; `run_async_profile.sh` tests asynchronous timestamp profiling. |
| `tools/` | Optional [offline SPIR-V ABI checker](tools/README.md); conservative checks do not replace device validation. |
| `optional/` | Opt-in helpers: POSIX pipeline-cache persistence and reusable diagnostic startup logs / failure sharing window (`--diagnostics`). |
| `external/spirv-reflect/` | Minimal Apache-licensed SPIRV-Reflect source, used only by the optional runtime-reflection build. |
| `bench/split_telemetry/` | Host-only A/B benchmark for split-diagnostic writes; its software Vulkan results are not Android performance measurements. |
| `bench/runtime_reflection/` | Synthetic host A/B benchmark for opt-in reflection startup and executable size; not an Android performance measurement. |
| `VK_MOBILE_BACKEND.md` | Build, validation coverage and limitations. |
| `MOBILE_VK_RESEARCH.md` | Hardware model, bandwidth ledger, driver behaviour and port plan. |
| `MOBILE_PORT_CHECKLIST.md` | Port checklist. |
| `VK_MOBILE_REVIEW.md` | API review notes. |
| `experimental/` | Older, non-shipped work (`mu` API, barrier/tracker helpers, `mg` design docs). Not part of the library. |

Android applications live in their own repositories and consume `vk_mobile` as
a library. Little Garden is the reference launcher and is not shipped here.

## Descriptors: bindful only (measured on Mali-G57 MC2)

`vk_mobile` is bindful only; descriptor indexing is never requested, so the
shader ABI is identical on every device. Sets 0-8 are explicit fixed bindings
(sampled images, samplers, storage images, storage buffer, uniform buffer, input
attachments) and push constants are capped at 128 bytes.

Measurements on the reference device (CPH2495, Mali-G57 MC2, Android 15,
Vulkan 1.3.278), reproducible with `bench/desc_mgmt`:

GPU cost, one dispatch of 4096 invocations x 4096 texture fetches (median of 3):

| path | ms | vs bindful |
|---|---|---|
| bindful, texture fixed in the set | 5.6 | - |
| bindful, update + bind per dispatch | 5.6 | - |
| bindless, dynamically uniform index | 6.0 | +7% (noise) |
| bindless, non-uniform (per-invocation) index | 13.6 | **+143%** |

CPU record cost for 256 dispatches, raw Vulkan (median of 3, us):

| strategy | record |
|---|---|
| nothing rebound (dispatch only) | 382 |
| update descriptor + bind, per dispatch | 420 |
| bind with a dynamic offset, per dispatch | 404 |
| bind a pre-written set, per dispatch | 649 |

Set 3 (`UNIFORM_BUFFER_DYNAMIC`/`STORAGE_BUFFER_DYNAMIC`) was changed to match
the dynamic-offset row. Per-dispatch cost in the real backend, 256 dispatches,
6 alternating A/B passes on the reference device:

| per dispatch | before | after |
|---|---|---|
| dispatch + fixed binds | 4.03 us | 3.78 us |
| dispatch + uniform rebind | 5.58 us | 4.39 us |
| rebind overhead | 1.56 us | 0.62 us |

The same path is verified for draws: a full-screen triangle with a per-draw
uniform rebind reads back `texture * tint[last slice]` at 256 and 1024 draws, and
costs 993 ns/draw with the uniform bound once vs 1145 ns/draw with a rebind per
draw (median of 4 alternating passes, inside the device's noise band).

Details and the measurement protocol: `DESCRIPTOR_MANAGEMENT.md`.

## Tests

On Linux, install a Vulkan loader and implementation, the Khronos validation
layer, `glslangValidator`, Xvfb, XCB development libraries and Python 3, then:

```sh
bash tests/run_all.sh
```

The GPU tests enable synchronization validation and run on the native device and
on a build forced to request Vulkan 1.1 paths. `tests/run_runtime_cache.sh` wraps
Vulkan object creation/destruction to check runtime cache reuse, attachment-key
separation and invalidation on image destruction. It runs headlessly.
`tests/run_runtime_cache_frames.sh` uses Xvfb to check cache invalidation after
asynchronous submissions and across swapchain resize, including the wait before
framebuffer destruction and a resized image readback. These are host tests, not
Android lifecycle or GPU coverage. Some feature-dependent tests print `SKIP`
when the device lacks the feature. The Android-named host test uses
a core multi-planar Vulkan image and mocked input checks; it is not an
AHardwareBuffer, an Android runtime, or a real sync-file test.

## Legacy

The `mg` API and its demo were removed: `vk_mobile` is the supported API. The
old `mg` design documents are kept under `experimental/mg-docs/` for reference
only.
