# mobile — `vk_mobile`, a mobile-first Vulkan API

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
`mu_lib`'s arena headers in `../desktop/external/mu_lib`; both are in this
repository. Override `VULKAN=` / `MU_LIB=` to point elsewhere.

To use the library in your own program, compile `vk_mobile.c` and
`pass_cache.c` with:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror \
  -I path/to/mobile \
  -I path/to/desktop/external/vulkan/include \
  -I path/to/desktop/external/mu_lib \
  your_app.c vk_mobile.c pass_cache.c -lvulkan -lm
```

Vulkan 1.1 core is the minimum; newer optional capabilities are negotiated and
reported through `gpu_info()`. GLSL source compilation (instead of precompiled
SPIR-V) requires `VK_MOBILE_WITH_SHADERC` and shaderc at build and link time.
The optional runtime-reflection build and its limitations are described in
[`VK_MOBILE_BACKEND.md`](VK_MOBILE_BACKEND.md#optional-runtime-shader-reflection).
For best-effort, app-private pipeline cache persistence, see the optional
[POSIX cache helper](optional/README.md). The optional
[asynchronous buffer-upload tickets](VK_MOBILE_BACKEND.md#optional-asynchronous-buffer-upload-tickets)
use the existing queue; synchronous uploads remain available. Optional
[memory allocation accounting](VK_MOBILE_BACKEND.md#optional-memory-allocation-accounting)
reports selected Vulkan memory types and backend allocation counts without changing allocation policy.

## Layout

| Path | What it is |
|---|---|
| `vk_mobile.h` / `vk_mobile.c` | The API and its Vulkan backend. |
| `pass_cache.c` | Independent pass-cache sketch and host-only self-test; not used by `vk_mobile.c`. |
| `draw_count_expand_spv.inc`, `android_ycbcr_spv.inc` | Embedded SPIR-V used by the backend. |
| `tests/` | Regression tests (`bash tests/run_all.sh`; needs a Vulkan device). `run_runtime_cache.sh` and `run_runtime_cache_frames.sh` test runtime caches; `run_async_profile.sh` tests asynchronous timestamp profiling. |
| `tools/` | Optional [offline SPIR-V ABI checker](tools/README.md); conservative checks do not replace device validation. |
| `optional/` | Opt-in POSIX pipeline-cache file helper for trusted app-private storage. |
| `external/spirv-reflect/` | Minimal Apache-licensed SPIRV-Reflect source, used only by the optional runtime-reflection build. |
| `bench/split_telemetry/` | Host-only A/B benchmark for split-diagnostic writes; its software Vulkan results are not Android performance measurements. |
| `bench/runtime_reflection/` | Synthetic host A/B benchmark for opt-in reflection startup and executable size; not an Android performance measurement. |
| `VK_MOBILE_BACKEND.md` | Build, validation coverage and limitations. |
| `MOBILE_VK_RESEARCH.md` | Hardware model, bandwidth ledger, driver behaviour and port plan. |
| `MOBILE_PORT_CHECKLIST.md` | Port checklist. |
| `VK_MOBILE_REVIEW.md` | API review notes. |
| `experimental/` | Older, non-shipped work (`mu` API, barrier/tracker helpers, `mg` design docs). Not part of the library. |
| `visualizer/` | Pulse — Android music visualizer (`vk_mobile` bindful path + `mu_audio` FFT analysis). Built without Gradle via `build_apk.sh`. |

## Music visualizer (`visualizer/`)

**Pulse** is an Android NativeActivity music visualizer that uses `vk_mobile`
as its rendering library and `mu_lib`/`mu_audio` for audio analysis. It runs on
the Mali-G57 MC2 (Xiaomi 23128PC33I, Vulkan 1.3) at ~50 fps.

- **Audio**: `mu_audio` (AAudio output) plays a built-in synth from the speaker,
  so you hear music immediately. Tap toggles the analysis source between the
  synth (what you hear) and the microphone (ambient sound; needs `RECORD_AUDIO`).
  A radix-2 2048-point FFT feeds 128 log-spaced spectrum bands, a waveform,
  RMS/levels and beat detection.
- **Render**: two fullscreen Vulkan passes — a half-res scene pass (nebula,
  plasma orb, radial spectrum ring, waveform ring, orbiting particles, beat
  shockwave) composited to the swapchain with chromatic aberration, 8-tap bloom,
  vignette, grain and filmic tonemap.
- **API**: purely the **bindful** path (`bind_sampled_image`, `bind_sampler`,
  `bind_storage_buffer`, `bind_uniform_buffer`). No per-pixel bindless descriptor
  indices. See the bindless measurement notes below.
- **Shaders**: embedded SPIR-V via `shader_load_code` / `ShaderDesc.code`, so the
  APK carries its shaders without runtime temp files.
- **Package**: built without Gradle (`aapt2` + `zip` + `zipalign` + `apksigner`),
  linked at API 30 (API-26 `libvulkan.so` lacks the Vulkan 1.1 symbols `vk_mobile`
  needs), `minSdk 30`, portrait-locked, `hasCode="false"`, `extractNativeLibs="false"`.

```sh
cd mobile/visualizer
sh build_apk.sh            # -> pulse.apk (arm64-v8a)
adb install -r -t pulse.apk
adb shell pm grant dev.mu.pulse android.permission.RECORD_AUDIO
adb shell am start -n dev.mu.pulse/android.app.NativeActivity
```

## Bindless vs bindful (measured on Mali-G57 MC2)

A fair benchmark (power-of-two texture masks, no `%` inside loops) measured per
dispatch on the actual device:

| Path | ms | vs fixed |
|---|---|---|
| fixed (uniform indices) | 27.94 | — |
| uniform bindless | 29.21 | +4.6% |
| constant-index bindless | 28.22 | +1.0% |
| non-uniform (1 tex) | 41.40 | +48% |
| non-uniform (256 tex) | 1500.21 | +5270% |

Bindful is fastest, and non-uniform bindless is catastrophic on Mali. So `vk_mobile`
is bindful-first: sets 0–8 are explicit fixed bindings (sampled images, samplers,
storage images, storage buffer, uniform buffer, input attachments), push constants
≤ 128 bytes, and descriptor-indexing bindless is available only as an opt-in path
(non-uniform is strongly discouraged). The visualizer uses the bindful path.

```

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
