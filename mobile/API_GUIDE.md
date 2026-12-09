# `vk_mobile` API guide

This is the practical, end-to-end guide to building an Android app with
`vk_mobile` and `fg_mobile`. It is written so a new agent or developer can read
one file, understand the moving parts, and make a first frame without reading
the 1,700-line header first.

Read these alongside it:

| Document | Why |
|---|---|
| [`README.md`](README.md) | Short overview and build targets. |
| [`vk_mobile.h`](vk_mobile.h) | The authoritative API, limits and ownership rules. |
| [`VK_MOBILE_BACKEND.md`](VK_MOBILE_BACKEND.md) | Execution model, async frames, profiling caveats and Android lifecycle details. |
| [`DESCRIPTOR_MANAGEMENT.md`](DESCRIPTOR_MANAGEMENT.md) | The fixed descriptor ABI and measured bind costs. |
| [`optional/ANDROID.md`](optional/ANDROID.md) | The reusable Android kit and packager. |
| [`examples/android_triangle.c`](examples/android_triangle.c) | The smallest complete Android app. |
| `../dawnlings` | A production game using this API (scene, bloom, composite, input, output scaling, adaptive resolution). |

The guide assumes **Android 11 / API 30 or newer** and **Vulkan 1.0 or newer**.
Vulkan 1.1/1.2/1.3 features are optional and negotiated at runtime.
`vk_mobile` also runs on desktop Vulkan, but the Android lifecycle, assets and
surface rules below are Android-specific.

## Contents

1. [The 60-second mental model](#1-the-60-second-mental-model)
2. [What to compile and link](#2-what-to-compile-and-link)
3. [Android manifest and packaging](#3-android-manifest-and-packaging)
4. [Startup: the optional Android glue](#4-startup-the-optional-android-glue)
5. [The GPU description](#5-the-gpu-description)
6. [The frame loop and swapchain](#6-the-frame-loop-and-swapchain)
7. [Drawing with `fg_mobile`](#7-drawing-with-fg_mobile-recommended)
8. [Raw `vk_mobile` pass API](#8-raw-vk_mobile-pass-api)
9. [Buffers, images and samplers](#9-buffers-images-and-samplers)
10. [Uploads, readback and textures](#10-uploads-readback-and-textures)
11. [Shaders, pipelines and the descriptor ABI](#11-shaders-pipelines-and-the-descriptor-abi)
12. [Pipeline cache persistence](#12-pipeline-cache-persistence)
13. [Input and coordinate spaces](#13-input-and-coordinate-spaces)
14. [Profiling and adaptive resolution](#14-profiling-and-adaptive-resolution)
15. [Errors, validation and debugging](#15-errors-validation-and-debugging)
16. [Common pitfalls](#16-common-pitfalls)
17. Task → API index
18. [Reference app: Dawnlings](#18-reference-app-dawnlings)
19. [Glossary](#19-glossary)
20. [Further reading](#20-further-reading)

---

## 1. The 60-second mental model

An app has four layers:

```
android_native_app_glue (or your own Activity glue)
        |
        v
AndroidApp (optional)  -- surface, lifecycle, input, assets
        |
        v
Gpu / vk_mobile        -- device, swapchain, passes, buffers, images, pipelines
        |
        v
Fg / fg_mobile         -- frame graph that records passes and inserts barriers
        |
        v
your game / renderer
```

The recommended high-level loop is:

```
app_start()                         // once: Gpu + Fg + first surface
while (app_poll(&app)) {            // Android events, resize, suspend/resume
    if (!app_begin(&app)) continue; // frame_begin(), acquire swapchain image
    fg_begin(app.fg);               // start a new frame graph
    FG_PASS(...) { ...draw... }     // record one or more passes
    fg_execute(app.fg, &stats);     // compile, insert barriers, submit
    app_end(&app);                  // frame_end(), present
}
app_quit(&app);
```

Key rules to remember before writing code:

1. **Pipelines are precompiled.** `pipe_create` compiles one variant for its
   `(DrawState, PassFormat)`. `pipe_warm` compiles every additional variant you
   will use. `bind_pipe`/`set_state` only look up existing variants; they do not
   compile. Missing a variant is a runtime failure.
2. **The frame graph does not compile pipelines either.** It only records,
   schedules, inserts barriers and submits. Warm all variants at load.
3. **Only viewport and scissor are dynamic.** Blend, depth, cull, topology,
   samples and write mask are part of the static pipeline key.
4. **`vk_mobile` is bindful.** Descriptor sets are fixed; there is no bindless
   indexing. See the ABI table in §11.
5. **The GPU is single-queue.** Host access to a `Gpu` must be externally
   synchronized. Do not touch it from two threads without a lock.
6. **The swapchain is not the window.** `gpu_info().width/height` are the
   swapchain dimensions. Window/input dimensions may differ when output scaling
   is used. See §13.

---

## 2. What to compile and link

You can compile the sources directly (recommended for a game) or link the
prebuilt Android archive.

### Direct source build (recommended)

Minimum for a windowed app using the optional Android glue:

```
your_app.c
mugfx/mobile/vk_mobile.c
mugfx/mobile/fg_mobile.c
mugfx/mobile/optional/android_app.c
mugfx/mobile/optional/fallback_screen.c
$NDK/sources/android/native_app_glue/android_native_app_glue.c
```

Optional:

```
mugfx/mobile/optional/pipeline_cache_file.c   # persistent VkPipelineCache
```

Do **not** add `pass_cache.c` for new code. It is a legacy, independent sketch
kept in the archive; `vk_mobile.c` contains the runtime caches.

Include paths:

```
-I mugfx/mobile
-I mugfx/mobile/optional
-I mugfx/mu_lib
-I mugfx/desktop/external/vulkan/include
-I "$(dirname $NDK/sources/android/native_app_glue/android_native_app_glue.c)"
```

The backend includes `../desktop/external/stb_image.h` and the headers under
`mu_lib`. Build from a path where those relative includes resolve, or mirror the
layout in your tree.

### Android static archive

```sh
make -C mugfx/mobile android-lib ANDROID_API=30
```

This builds `mobile/build/android/arm64-v8a/libvk_mobile_android.a` containing
`vk_mobile`, `fg_mobile`, `android_app`, `fallback_screen` and the native glue.
The archive is convenient for `arm64-v8a`; the Dawnlings build compiles the
sources directly for both `arm64-v8a` and `armeabi-v7a`.

### Link flags

For a 64-bit Android library:

```sh
NDK=${ANDROID_NDK_HOME:-$ANDROID_HOME/ndk/27.0.12077973}
TC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$TC/aarch64-linux-android30-clang"
GLUE="$NDK/sources/android/native_app_glue/android_native_app_glue.c"

INC="-I mugfx/mobile -I mugfx/mobile/optional -I mugfx/mu_lib \
  -I mugfx/desktop/external/vulkan/include -I \"$(dirname "$GLUE")\""

CFLAGS="-std=c11 -O2 -fPIC -Wall -Wextra -Werror \
  -D_GNU_SOURCE -DVK_USE_PLATFORM_ANDROID_KHR"

$CC $CFLAGS $INC -c your_app.c
$CC $CFLAGS $INC -c mugfx/mobile/vk_mobile.c
$CC $CFLAGS $INC -c mugfx/mobile/fg_mobile.c
$CC $CFLAGS $INC -c mugfx/mobile/optional/android_app.c
$CC $CFLAGS $INC -c mugfx/mobile/optional/fallback_screen.c
$CC -std=c11 -O2 -fPIC -I"$(dirname "$GLUE")" -c "$GLUE" -o glue.o

$CC -shared -Wl,--no-undefined \
  -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384 \
  -o libyourgame.so *.o \
  -lm -landroid -llog -lvulkan -ldl -u ANativeActivity_onCreate
```

For `armeabi-v7a`, use `armv7a-linux-androideabi30-clang` and
`-Wl,-z,max-page-size=4096` (32-bit devices do not use 16 KB pages). The
`dawnlings/build_apk.sh` script is a known-good dual-ABI example.

`-DVK_USE_PLATFORM_ANDROID_KHR` is required for `vkCreateAndroidSurfaceKHR` and
`VK_KHR_android_surface` support. `-u ANativeActivity_onCreate` keeps the
NativeActivity entry point when linking a shared library.

> **Note:** If you use `app_start()`/`app_start_desc()` you need
> `android_app.c` **and** `fallback_screen.c`; the fallback is referenced by the
> lifecycle code. If you write your own lifecycle, you can omit both.

---

## 3. Android manifest and packaging

The minimum supported version is **Android 11 (API 30)**. `vk_mobile` treats
**Vulkan 1.0** as the baseline; newer core versions and extensions are optional
and negotiated. The correct feature version for a 1.0 baseline is **`0x400000`**
(`VK_MAKE_VERSION(1,0,0)`). Use `0x401000` only if your app genuinely requires
Vulkan 1.1 core features.

```xml
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="com.example.mygame"
    android:versionCode="1"
    android:versionName="1.0">

    <uses-sdk android:minSdkVersion="30" android:targetSdkVersion="35" />

    <!-- 0x400000 == Vulkan 1.0.0, the vk_mobile baseline. -->
    <uses-feature android:name="android.hardware.vulkan.version"
        android:version="0x400000" android:required="true" />

    <application
        android:label="My Game"
        android:hasCode="false"
        android:extractNativeLibs="false"
        android:allowBackup="false">

        <activity
            android:name="android.app.NativeActivity"
            android:exported="true"
            android:launchMode="singleTask"
            android:screenOrientation="sensorLandscape"
            android:resizeableActivity="true"
            android:configChanges="orientation|screenSize|screenLayout|smallestScreenSize|keyboardHidden|uiMode"
            android:theme="@android:style/Theme.NoTitleBar.Fullscreen">
            <meta-data android:name="android.app.lib_name" android:value="yourgame" />
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
```

Packaging rules that matter:

- `android:hasCode="false"` because the app is pure native + `NativeActivity`.
- `android:extractNativeLibs="false"` and uncompressed, page-aligned native
  libraries. Use `zip -0` (or the Gradle equivalent) and
  `zipalign -p 4`; 64-bit arm libraries should be linked with
  `-Wl,-z,max-page-size=16384` for 16 KB page devices.
- `configChanges` should include orientation and screen size so Android does
  not recreate the activity for a rotation; `app_poll` handles the resize and
  `gpu_resize`.
- `uses-feature required="true"` filters stores and some installers. It does
  **not** guarantee that a sideloaded device has Vulkan 1.0. `vk_mobile` checks
  the loader and physical device at runtime and logs a clear failure.
- Keep the target SDK current (35 at the time of writing). `minSdk 30` is the
  hard floor.
- Android 10+ uses v3 APK signatures. v2 + v3 is fine.

`aapt2 link --min-sdk-version 30 --target-sdk-version 35` (or the equivalent
Gradle settings) must agree with the manifest. The Dawnlings `build_apk.sh`
uses `--min-sdk-version 30`, `zipalign -p 4`, and `apksigner --v2-signing-enabled
true --v3-signing-enabled true`.

The example manifest at `examples/AndroidManifest.xml` uses `minSdkVersion 30`
and `targetSdkVersion 35`. If you use the packager's generated manifest instead,
pass `--min-sdk 30`.

---

## 4. Startup: the optional Android glue

`optional/android_app.h` provides a small, linear `NativeActivity` wrapper. It
is optional, but it handles the Android details most apps get wrong: surface
creation, suspend/resume, resize, multi-touch, APK assets, and a CPU fallback
screen.

```c
#include "android_app.h"

#define TAG "mygame"

void android_main(struct android_app *native) {
    AndroidApp app = {0};
    if (!app_start(&app, native, "mygame")) return;

    GpuInfo info = gpu_info(app.gpu);
    LOGI(TAG, "Vulkan %u.%u.%u on %s, swapchain %ux%u",
         VK_API_VERSION_MAJOR(info.vulkan_api_version),
         VK_API_VERSION_MINOR(info.vulkan_api_version),
         VK_API_VERSION_PATCH(info.vulkan_api_version),
         info.name, info.width, info.height);

    /* ...create resources and pipelines... */

    while (app_poll(&app)) {
        if (!app_begin(&app)) continue;

        /* ...record and submit one frame... */

        app_end(&app);
    }

    app_quit(&app);
}
```

`app_start` defaults:

```c
GpuDesc desc = {
    .name = name,
    .vsync = true,
    .enable_async_frames = true,
#ifdef ENABLE_VALIDATION
    .enable_validation = true,
#endif
};
```

Use `app_start_desc` when you want to control the `GpuDesc`:

```c
GpuDesc desc = {
    .name = "mygame",
    .vsync = true,
    .prefer_srgb_swapchain = true,
    .enable_async_frames = true,
    .handle_surface_pre_rotation = false,
    .size_of_cpu_pool = 4u << 20,
    .size_of_gpu_pool = 32u << 20,
    .size_of_transient_pool = 8u << 20,
    .size_of_staging_pool = 8u << 20,
#ifdef ENABLE_VALIDATION
    .enable_validation = true,
#endif
};
if (!app_start_desc(&app, native, &desc)) return;
```

`app_start_desc` fills in `desc.width`/`desc.height` from the first window, so
you normally do not set them yourself.

### 4.1 Minimal complete app

This is the working example from `examples/android_triangle.c`. It draws a
full-screen triangle, loads shaders from APK assets, and persists the pipeline
cache. The shaders must be packaged at `shaders/triangle.vert.spv` and
`shaders/triangle.frag.spv` (the example packager does this for you).

```c
#include "android_app.h"
#include "pipeline_cache_file.h"

#define TAG "vk_mobile_tri"

void android_main(struct android_app *native) {
    AndroidApp app = {0};
    if (!app_start(&app, native, "vk_mobile_tri")) return;

    char cache_path[512];
    if (app_data_path(native, "triangle_pipeline.bin",
                      cache_path, sizeof cache_path))
        (void)mugfx_cache_file_load(app.gpu, cache_path, 1);

    Pipe tri_pipe = pipe_gfx(app.gpu,
        app_shader(app.gpu, native, "shaders/triangle.vert.spv", STAGE_VERTEX),
        app_shader(app.gpu, native, "shaders/triangle.frag.spv", STAGE_FRAGMENT),
        frame_format(app.gpu));

    GpuInfo info = gpu_info(app.gpu);
    LOGI(TAG, "initialized on %s (%ux%u, fmt=%d)",
         info.name, app.width, app.height, (int)frame_format(app.gpu));

    while (app_poll(&app)) {
        if (!app_begin(&app)) continue;

        fg_begin(app.fg);
        FG_PASS(app.fg, p, .name = "triangle", .pipe = tri_pipe,
                .colors = { rt_clear(fg_swapchain(app.fg, frame_image(app.gpu)),
                                    0.08f, 0.09f, 0.12f, 1.0f) }) {
            draw_n(p, 3);
        }

        FgStats stats = {0};
        if (!fg_execute(app.fg, &stats)) {
            LOGE(TAG, "fg_execute failed: %s", gpu_error(app.gpu));
            break;
        }
        app_end(&app);

        if (app.frames == 1 || (app.frames % 60) == 0) {
            LOGI(TAG, "frame %u: passes=%u culled=%u batches=%u barriers=%u cache=%s",
                 app.frames, stats.passes_submitted, stats.passes_culled,
                 stats.barrier_batches, stats.image_barriers,
                 stats.plan_cache_hit ? "HIT" : "MISS");
        }
    }

    if (app.gpu) {
        if (app_data_path(native, "triangle_pipeline.bin",
                          cache_path, sizeof cache_path))
            (void)mugfx_cache_file_save(app.gpu, cache_path, 1);
        pipe_destroy(app.gpu, tri_pipe);
    }
    app_quit(&app);
}
```

Build/run it with the example packager:

```sh
bash mugfx/mobile/examples/run_android_triangle.sh --min-sdk 30
```

The script discovers the NDK, compiles `vk_mobile.c`, `fg_mobile.c`,
`android_app.c`, `fallback_screen.c`, the app and the native glue, compiles the
GLSL shaders, and installs/runs the APK. For a real game, use the dual-ABI
recipe in §2 and the manifest in §3.

### What each lifecycle function does

| Function | Behavior |
|---|---|
| `app_start` / `app_start_desc` | Installs the event/input handlers, pumps Android events until the first window exists, creates `Gpu`, creates the Android surface, attaches it, and creates `Fg`. On failure it shows the fallback screen and waits for Retry/Exit. Returns false only if the activity is destroyed before a window. |
| `app_poll` | Drains Android events. While backgrounded or without a ready surface it **blocks** in `ALooper_pollOnce(-1)` instead of busy-spinning. Returns false when `destroyRequested` is set. |
| `app_begin` | `app.ready && !exit_requested && frame_begin(app.gpu)`. Returns false when the surface is not ready or the swapchain acquire failed; `continue` your loop. |
| `app_end` | `frame_end(app.gpu)` and increments `app.frames`. `frame_end` presents; with async frames it may return before GPU completion. |
| `app_quit` | Releases the surface, destroys `Fg`, destroys `Gpu`. Call once at the end. |

`AndroidApp` also has optional hooks:

```c
app.on_surface_lost = my_surface_lost; // called before gpu_suspend()
app.on_resize       = my_resize;       // called after gpu_resize()
```

Use `on_surface_lost` to drop resources that reference the old surface or
swapchain-sized images. `vk_mobile` pipelines survive suspend/resume, so you do
not need to rebuild all pipelines.

### Failure/fallback

If Vulkan, the surface, a shader, or an asset cannot be set up, call:

```c
if (!app_fallback(&app, "TITLE", "detail text")) {
    /* player chose Exit; app_poll() will return false */
}
```

`app_asset_required` does this automatically for assets. A shader or texture
failure should also use `app_fallback` rather than leaving a black screen.

### Diagnostic builds

For remote support, build a separate diagnostic APK with
`mobile/tools/android_apk.sh --diagnostics`. It leaves normal builds unchanged
and adds a startup log plus a Java failure window with **Share logs**, **Save**
and **Close** actions. `AndroidApp` writes checkpoints automatically; custom
code can include `diagnostics.h` and use `MUGFX_DLOG` / `MUGFX_DERR`, or call
`mugfx_diag_start` and `mugfx_diag_show_failure` from a raw lifecycle. The log
lives at `<internalDataPath>/mugfx-diagnostics.log`. See
[`optional/ANDROID.md`](optional/ANDROID.md#diagnostic-apks) for the full
workflow.

### Raw lifecycle (no `AndroidApp`)

If you use your own `ANativeActivity` glue, the sequence is:

```c
GpuDesc desc = { .name = "mygame", .width = w, .height = h, .vsync = true };
Gpu *g = gpu_create(&desc);
if (!g) {
    LOGE(TAG, "gpu_create failed: %s", gpu_last_error());
    return;
}

VkAndroidSurfaceCreateInfoKHR sci = {
    .sType  = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
    .window = native->window,
};
VkSurfaceKHR surface = VK_NULL_HANDLE;
if (vkCreateAndroidSurfaceKHR(gpu_raw_instance(g), &sci, NULL, &surface) != VK_SUCCESS) {
    gpu_destroy(g);
    return;
}
if (!gpu_set_surface(g, surface)) {
    LOGI(TAG, "surface failed: %s", gpu_error(g));
    vkDestroySurfaceKHR(gpu_raw_instance(g), surface, NULL);
    gpu_destroy(g);
    return;
}

/* window lost / backgrounded */
gpu_suspend(g);
vkDestroySurfaceKHR(gpu_raw_instance(g), surface, NULL);
surface = VK_NULL_HANDLE;

/* window returned */
sci.window = native->window;    /* the new window, not the old one */
vkCreateAndroidSurfaceKHR(gpu_raw_instance(g), &sci, NULL, &surface);
gpu_resume(g, surface, w, h);   /* new surface + swapchain dimensions */

/* size changed while the surface stays alive */
gpu_resize(g, new_w, new_h);    /* before frame_begin(), never inside a pass */
```

`gpu_suspend` releases the swapchain and clears the attached surface; it does
not destroy the device or pipelines. `gpu_resume` reattaches with a new surface
and recreates swapchain-sized images. `gpu_resize` recreates the swapchain and
frame-sized images while keeping pipelines.

All of these are forbidden while a pass or upload batch is open. `frame_begin`,
`frame_end`, `gpu_suspend`, `gpu_resume`, `gpu_resize`, `upload_begin`,
`upload_end`, `image_create`/`buffer_create` (for some paths), and pass
recording must be properly nested and serialized.

---

## 5. The GPU description

`GpuDesc` fields you are likely to touch:

| Field | Meaning |
|---|---|
| `name` | Debug name, also used in logs. |
| `width`, `height` | Initial swapchain size. `app_*` fills these from the window. |
| `enable_validation` | Enables the Vulkan validation layer (also implicit for the two options below). |
| `enable_gpu_based_validation` | Enables GPU-assisted validation; mutually exclusive with `enable_debug_printf`; both enable validation. |
| `enable_debug_printf` | Vulkan 1.3 non-semantic shader `DebugPrintfEXT` support. |
| `enable_pipeline_stats` | Enables pipeline statistics queries (forces synchronous frames). |
| `enable_graphics_profiler` | Enables timestamp queries when the device supports them. |
| `size_of_cpu_pool` | Persistent host arena; default 2 MiB. |
| `size_of_gpu_pool` | Device buffer arena; default 16 MiB. |
| `size_of_transient_pool` | Per-frame transient arena; default 4 MiB. |
| `size_of_staging_pool` | Staging buffer arena; default 8 MiB. |
| `initial_pipeline_cache` | Optional serialized `VkPipelineCache` bytes. |
| `vsync` | `true` selects FIFO; `false` prefers mailbox when available. |
| `prefer_srgb_swapchain` | Chooses an `*_SRGB` surface format when available. |
| `handle_surface_pre_rotation` | Uses the surface's current transform for the swapchain instead of forcing identity. |
| `enable_async_frames` | Queues up to three frames without waiting after each pass. |
| `enable_memory_tracking` | Bounded backend `VkDeviceMemory` accounting; adds overhead. |

`gpu_info()` returns the negotiated state. Useful fields:

```c
GpuInfo info = gpu_info(g);
info.name;                  /* physical device name */
info.width, info.height;    /* current swapchain dimensions */
info.vulkan_api_version;    /* negotiated version, VK_MAKE_API_VERSION */
info.unified_memory;        /* at least one host-visible device-local heap */
info.lazy_transient_memory; /* LAZILY_ALLOCATED support */
info.synchronization2;      /* sync2 available; backend lowers otherwise */
info.async_frames;          /* actual async mode (stats can force sync) */
info.max_push_constants_size;
info.max_sampled_images, info.max_storage_images, info.max_samplers;
info.sample_counts;         /* bitmask: if (sample_counts & SC_4) ... */
info.texture_etc2, info.texture_astc;
info.draw_indirect_count, info.multi_draw_indirect;
info.vertex_storage_writes, info.fragment_storage_writes;
```

Do not assume Vulkan 1.1/1.2/1.3 features. Vulkan 1.0 core is the baseline;
optional features are negotiated and exposed through `GpuInfo`. Some advanced
paths (for example multiview, hardware-buffer import, depth tile input and
descriptor-set input attachments) are unavailable or restricted on 1.0.

### Checking the Vulkan version and optional features

At startup:

- `vkEnumerateInstanceVersion` may be absent on a Vulkan 1.0 loader; in that
  case the backend assumes `VK_API_VERSION_1_0`.
- If present, the loader version caps the instance version.
- The selected physical device must report at least `VK_API_VERSION_1_0`.
- `gpu_info().vulkan_api_version` reports the negotiated version, and the
  `GpuInfo` booleans report which optional features are actually enabled.

If no suitable device is found, `gpu_create` returns `NULL` and logs the reason.
On Android, also make sure `VK_KHR_android_surface` is available (it normally
is). The manifest's `uses-feature` is the store filter; the runtime check is the
real protection for sideloaded devices.

---

## 6. The frame loop and swapchain

A frame is:

```c
if (!frame_begin(g)) {
    /* no swapchain, acquire timeout, or device issue */
    LOGI(TAG, "frame_begin: %s", gpu_error(g));
    return;
}

/* record passes; frame_image(g) is valid now */
Image  swap   = frame_image(g);
Format swapfmt = frame_format(g);

/* ...record and submit... */

frame_end(g);   /* present */
```

Important details:

- `frame_image` is only valid inside an active frame.
- `frame_format` is the selected surface format (`FMT_RGBA8_UNORM`,
  `FMT_RGBA8_SRGB`, `FMT_BGRA8_UNORM`, `FMT_BGRA8_SRGB`, ...), or `FMT_NONE`
  without a swapchain. Use it for the final composite pipeline's colour format.
- `frame_transform` reports the current surface transform. If you enable
  `handle_surface_pre_rotation`, use `frame_pre_rotation_matrix` to orient your
  geometry; otherwise the backend prefers identity where supported.
- With `enable_async_frames`, `frame_end` queues presentation and may return
  before the GPU finishes. Reusing a frame slot waits for that slot. Do not
  read mapped memory that may still be in use without `gpu_wait_idle` or an
  explicit synchronization point.
- `frame_begin` can fail when the surface is out of date. `app_poll`/`app_begin`
  handle the common resize/suspend cases; in a custom loop, recreate the
  surface and call `gpu_resume`/`gpu_resize`, then retry.
- `VK_SUBOPTIMAL_KHR` from acquire/present is a success code, not an error. The
  backend records it and, when the surface extent or (with pre-rotation) the
  transform actually changed, recreates the swapchain at the next `frame_begin`.
  The old swapchain is retired through `oldSwapchain`, and image allocation is
  deferred when `VK_EXT_swapchain_maintenance1`/`VK_KHR_swapchain_maintenance1`
  is available.
- `gpu_resize` must be called before `frame_begin`, never during a pass or a
  frame.

---

## 7. Drawing with `fg_mobile` (recommended)

`fg_mobile` is a bindful, TBDR-friendly frame graph. You declare each pass and
its resource uses; the graph culls dead passes, fuses compatible subpasses,
inserts barriers, aliases transients, and submits.

### 7.1 Create the graph

`app_start` already does this. If you are not using it:

```c
Fg *fg = fg_create(g);
if (!fg) { /* handle */ }
```

`fg_destroy(fg)` before destroying the `Gpu`.

### 7.2 Begin a frame

```c
fg_begin(app.fg);
/* or */
fg_begin_desc(app.fg, &(FgDesc){
    .name = "main",
    .sched_mode = FG_SCHED_DECLARED,
    .disable_aliasing = false,
    .disable_subpass_fusion = false,
});
```

Scheduling modes:

| Mode | Behavior |
|---|---|
| `FG_SCHED_DECLARED` | User FIFO order + dead-pass culling + subpass fusion + barriers + aliasing. The default. |
| `FG_SCHED_OPT` | Dead-pass culling + critical-path/fusion reorder + barriers + aliasing. |
| `FG_SCHED_EXPLICIT` | Exact user pass order, no culling/reordering; still inserts barriers and aliases. |

### 7.3 Create or import images and buffers

Within the graph, resources are graph handles:

```c
FgImage  scene = fg_rt(app.fg, w, h, FMT_RGBA8_UNORM);
FgImage  depth = fg_depth_rt(app.fg, w, h, FMT_D24S8);
FgImage  tile  = fg_tile(app.fg, w, h, FMT_RGBA8_UNORM); /* attach + input attachment */
FgImage  swap  = fg_swapchain(app.fg, frame_image(app.gpu));
FgBuffer ubo   = fg_buf(app.fg, my_buffer);
```

Helpers:

| Helper | Usage |
|---|---|
| `fg_rt(fg, w, h, fmt)` | Transient colour render target, sampled afterwards (`IMG_ATTACH | IMG_SAMPLED`). |
| `fg_rt_msaa(fg, w, h, fmt, sc)` | Transient MSAA colour target (attach only). |
| `fg_depth_rt(fg, w, h, fmt)` | Transient depth target, sampled afterwards. |
| `fg_tile(fg, w, h, fmt)` | Transient attachment + input attachment for on-chip subpass reads. |
| `fg_swapchain(fg, frame_image(g))` | Import the current swapchain image with `UNDEFINED -> PRESENT_SRC` layout. |
| `fg_history(fg, img)` | Import a persistent image as shader-read in and out. |
| `fg_import(fg, img)` | Import an image using its tracked layout; good for static textures. |
| `fg_import_ex(fg, img, initial, final, is_depth)` | Import with explicit layouts. |
| `fg_buf(fg, buf)` | Import a buffer for graph tracking. |
| `fg_transient(fg, &ImageDesc)` | General transient with explicit usage. |

`fg_transient` caches reserved image slots by resolved descriptor. Changing
dimensions or `frame_shift` every frame discards and reallocates the slot; use
hysteresis or fixed resolution tiers for adaptive scaling.

### 7.4 Declare a pass

The shortest form is the `FG_PASS` macro:

```c
FG_PASS(app.fg, p, .name = "scene", .pipe = scene_pipe, .state = state_opaque,
        .colors = { rt_clear(scene, 0.02f, 0.03f, 0.05f, 1.0f) },
        .depth  = depth_clear(depth, 1.0f)) {
    bind_vertex_buffers(p, vbo, RANGE_NIL);
    draw_n(p, 3);
}
```

`FG_PASS` opens a deferred pass, runs the block, and closes it. The block is a
`for` loop body, so `break`/`continue` behave normally; use `p` as the `Pass *`.

Attachment helpers:

| Helper | Meaning |
|---|---|
| `rt_clear(img, r,g,b,a)` | Load `CLEAR`, store `KEEP`. |
| `rt_write(img)` | Load `DISCARD`, store `KEEP` (use when the pass writes every pixel). |
| `rt_load(img)` | Load `KEEP`, store `KEEP` (blend on top of previous contents). |
| `rt_msaa(msaa, resolve, r,g,b,a)` | MSAA attachment with an average resolve. |
| `rt_msaa_dc(msaa, resolve)` | MSAA attachment, load `DISCARD`. |
| `rt_mip(img, mip, load)` | Select a mip level and load mode. |
| `depth_clear(img, depth)` | Clear depth (and stencil to 0). |
| `depth_load(img)` | Load existing depth. |
| `depth_read(img)` | Load depth as read-only (no depth writes). |

A pass descriptor also supports resource uses:

```c
FG_PASS(app.fg, p, .name = "composite", .pipe = comp_pipe, .state = state_opaque,
        .colors  = { rt_write(swap) },
        .images  = { tex(scene), tex(bloom), tex(atlas) },
        .buffers = { ubo_stages(frame_ubo, STAGE_FRAGMENT),
                     { .buffer = vtx_buf, .access = FG_READ_VERTEX, .stages = STAGE_VERTEX_INPUT } }) {
    bind_uniform_buffer(p, frame_ubo_range);
    fg_bind_sampler_at(p, 0, samp_linear);
    fg_bind_tex_at(app.fg, p, 0, scene);
    fg_bind_tex_at(app.fg, p, 1, bloom);
    fg_bind_tex_at(app.fg, p, 2, atlas);
    draw_n(p, 3);
}
```

Image use helpers:

| Helper | Access |
|---|---|
| `tex(img)` | Sampled read. |
| `tex_mip(img, mip, count)` | Sampled read of a mip range. |
| `tex_stages(img, stages)` | Sampled read with explicit stages. |
| `tex_region(img)` | Region-scoped sampled read (fragment). |
| `tile_in(img)` | Input attachment read (`subpassLoad`). |
| `img_r(img)` / `img_w(img)` / `img_rw(img)` | Storage image read/write/read-write. |
| `img_use(img, access, stages)` | Explicit access/stages. |
| `ubo(buf)`, `ubo_stages(buf, stages)` | Uniform buffer. |
| `ssbo_r(buf)`, `ssbo_w(buf)`, `ssbo_rw(buf)` | Storage buffer. |
| `indirect_buf(buf)` | Indirect draw/dispatch data. |

Declare **every** resource use. Undeclared use is not synchronized by the graph.
If a pass has side effects (for example a compute pass writing an imported image
that is read later), set `has_side_effects = true` or declare the use; otherwise
dead-pass culling may remove it.

The pass format used by the graph is derived from the attachments: colour
count/formats, depth format, samples, subpass topology, input masks, resolve and
depth read-only state. The `Pipe` you give the pass must have a precompiled
variant for that exact format and the requested `DrawState`. See §11.

### 7.5 Bindings inside a pass

Binding is lazy; the backend flushes descriptor state before each draw or
dispatch. Bind order that is easy to reason about:

```c
bind_pipe(p, pipe);                    /* or set_state + bind_pipe for a variant */
bind_vertex_buffers(p, positions, attributes);
bind_index_buffer(p, indices, INDEX_U16);
bind_uniform_buffer(p, ubo_range);
bind_storage_buffer(p, ssbo_range);
bind_sampled_image_at(p, 0, SUB(image));
bind_sampler_at(p, 0, sampler);
bind_storage_image_at(p, 0, SUB(storage_image));
bind_tile_input(p, 0, SUB(tile_image));
draw_push(p, push_data, 3, 1);
```

`fg_bind_tex`, `fg_bind_tex_at`, `fg_bind_sampler_at`, `fg_bind_img`,
`fg_bind_img_at`, and `fg_bind_tile` are convenience wrappers that resolve
`FgImage`/`FgBuffer` to real handles immediately. You can also use the raw
`bind_*` functions with `fg_image(fg, fg_img)`/`fg_buffer(fg, fg_buf)`.

If you bind a different texture or uniform after a draw, it applies to the next
draw. The backend does not implicitly re-bind old state.

### 7.6 Execute

```c
FgStats stats = {0};
if (!fg_execute(app.fg, &stats)) {
    LOGE(TAG, "frame graph failed: %s", gpu_error(app.gpu));
    /* tear down or show fallback; do not keep presenting */
}
```

`fg_execute` compiles the plan (if needed) and submits the command buffer. It
does **not** call `frame_end`; that is your job (or `app_end`). `fg_compile`
can be called separately to compile without submitting.

Inspect the plan:

```c
const FgStats *s = fg_plan_stats(app.fg);
fg_dump_plan(app.fg, stderr);       /* human-readable */
fg_dump_json(app.fg, "/data/...");   /* JSON */
fg_emit_c(app.fg, "/data/...");      /* C plan description */
```

`FgStats` includes submitted/culled/reordered pass counts, merged subpasses,
wave and barrier-batch counts, image/buffer barrier counts, transient
allocations/reuses, aliasing bytes, and `plan_cache_hit`.

### 7.7 Offscreen scene + composite example

A common mobile structure: render the scene at a reduced resolution, then
composite to the swapchain and draw UI at full resolution.

```c
/* Create pipes once, after the surface exists. */
PassFormat scene_fmt = {
    .color_count = 1,
    .colors = { FMT_RGBA8_UNORM },
    .depth  = FMT_D24S8,
};
DrawState st_scene = draw_state_opaque(SC_1, CULL_BACK);
DrawState st_ui    = draw_state_alpha(SC_1, CULL_NONE);

Pipe scene_pipe = pipe_create(g, &(PipeDesc){
    .vertex = vs_scene, .fragment = fs_scene,
    .state = st_scene, .format = scene_fmt,
});
Pipe comp_pipe = pipe_create(g, &(PipeDesc){
    .vertex = vs_fullscreen, .fragment = fs_composite,
    .state = st_ui,
    .format = { .color_count = 1, .colors = { frame_format(g) } },
});

/* Each frame, after fg_begin: */
uint32_t sw = info.width, sh = info.height;
uint32_t scene_w = sw * 2u / 3u;
uint32_t scene_h = sh * 2u / 3u;
if (scene_w < 320u) scene_w = 320u;
if (scene_h < 180u) scene_h = 180u;

FgImage scene = fg_rt(app.fg, scene_w, scene_h, FMT_RGBA8_UNORM);
FgImage depth = fg_depth_rt(app.fg, scene_w, scene_h, FMT_D24S8);
FgImage swap  = fg_swapchain(app.fg, frame_image(g));

FG_PASS(app.fg, p, .name = "scene", .pipe = scene_pipe, .state = st_scene,
        .colors = { rt_clear(scene, 0.02f, 0.03f, 0.05f, 1.0f) },
        .depth  = depth_clear(depth, 1.0f),
        .images = { tex(paper), tex(palette) },
        .buffers = { ubo_stages(frame_ubo, STAGE_FRAGMENT) }) {
    bind_uniform_buffer(p, frame_ubo_range);
    fg_bind_sampler_at(p, 0, samp_linear);
    fg_bind_tex_at(app.fg, p, 0, paper);
    fg_bind_tex_at(app.fg, p, 1, palette);
    bind_vertex_buffers(p, vbo, RANGE_NIL);
    draw_n(p, 3);
}

FG_PASS(app.fg, p, .name = "composite", .pipe = comp_pipe, .state = st_ui,
        .colors = { rt_write(swap) },
        .images = { tex(scene), tex(ui_atlas) },
        .buffers = { ubo_stages(frame_ubo, STAGE_FRAGMENT) }) {
    bind_uniform_buffer(p, frame_ubo_range);
    fg_bind_sampler_at(p, 0, samp_linear);
    fg_bind_tex_at(app.fg, p, 0, scene);
    fg_bind_tex_at(app.fg, p, 1, ui_atlas);
    draw_n(p, 3);
}
```

The composite pipe is created with the **actual** swapchain format. If the
surface format can change across devices (for example sRGB vs UNORM), create the
composite pipe after the first surface and recreate it if `frame_format`
changes. The scene pipe uses `FMT_RGBA8_UNORM` because it renders to an offscreen
UNORM image; the composite shader decides how to encode to the swapchain.

### 7.8 Compute pass example

```c
FgImage out = fg_transient(app.fg, &(ImageDesc){
    .width = w, .height = h,
    .format = FMT_RGBA8_UNORM,
    .usage = IMG_STORAGE | IMG_SAMPLED,
});

FG_PASS(app.fg, p, .name = "compute", .kind = PASS_COMPUTE,
        .pipe = compute_pipe,
        .images = { img_w(out) },
        .buffers = { ssbo_rw(data) }) {
    fg_bind_img_at(app.fg, p, 0, out);
    bind_storage_buffer(p, data_range);
    dispatch_push(p, push_data, (w + 7u) / 8u, (h + 7u) / 8u, 1u);
}

FG_PASS(app.fg, p, .name = "draw", .pipe = draw_pipe, .state = st_opaque,
        .colors = { rt_write(swap) },
        .images = { tex(out) }) {
    fg_bind_tex_at(app.fg, p, 0, out);
    fg_bind_sampler_at(p, 0, samp_linear);
    draw_n(p, 3);
}
```

Compute pipelines have no `PassFormat`; `pipe_compute(g, cs)` is enough.
The graph inserts the storage-write -> sampled-read barrier because `img_w` and
`tex` are both declared.

### 7.9 Subpasses and on-chip reads (advanced)

TBDR phones are happiest when all reads of an attachment stay on tile. Use
`fg_tile` for an attachment you also read as an input attachment:

```c
FgImage tile = fg_tile(app.fg, w, h, FMT_RGBA8_UNORM);

FG_PASS(app.fg, p, .name = "base", .pipe = base_pipe, .state = st_opaque,
        .colors = { rt_clear(tile, 0, 0, 0, 1) }) {
    /* draw base geometry */
}

FG_PASS(app.fg, p, .name = "lighting", .pipe = light_pipe, .state = st_opaque,
        .images = { tile_in(tile) }) {
    /* subpassLoad() the tile image; do not sample it from external memory */
}
```

The graph may fuse these into one render pass with multiple subpasses if the
attachment topology and dimensions match. A fused pass needs a pipeline variant
whose `PassFormat` describes the full subpass topology (`subpass_count`,
`subpass_color_masks`, `subpass_input_masks`, `depth_read_only_mask`, and
`resolve_mask`). This is the most error-prone part of the API; start without
subpass fusion, get the frame correct, then warm the multi-subpass variants and
enable fusion.

---

## 8. Raw `vk_mobile` pass API

Use `fg_mobile` unless you need explicit control. The raw API has two levels.

### 8.1 Declarative pass (`GpuGraphicsPass`)

```c
GpuCmd *cmd = gpu_cmd_begin(g);
if (!cmd) return;

GPU_GFX(cmd, p, .name = "scene", .pipe = scene_pipe, .state = st_scene,
        .width = w, .height = h,
        .colors = { gpu_attach_clear(color, 0.02f, 0.03f, 0.05f, 1.0f) },
        .depth  = gpu_attach_depth_clear(depth, 1.0f), .has_depth = true,
        .img_barriers = { gpu_bar_color_to_sampled(prev, STAGE_FRAGMENT) }) {
    bind_vertex_buffers(p, vbo, RANGE_NIL);
    draw_n(p, 3);
}

if (!gpu_cmd_end_and_submit(g, cmd)) {
    LOGE(TAG, "submit failed: %s", gpu_error(g));
}
frame_end(g);
```

`GPU_GFX`/`GPU_COMP` are convenience `for` loops that open a pass and close it
automatically. `gpu_pass_graphics`/`gpu_pass_compute` emit the declared
`img_barriers`/`buf_barriers` before the pass; the pass itself handles
attachment load/store/layouts. Use `gpu_attach_present` for a swapchain image
whose final layout must be `PRESENT_SRC_KHR` (or build a custom
`GpuRenderPassAttach` with `.load = LOAD_CLEAR` and `.final_layout =
VK_IMAGE_LAYOUT_PRESENT_SRC_KHR`).

`GpuGraphicsPass` fields:

```c
.name, .pipe, .state, .width, .height,
.colors[], .color_count, .depth, .has_depth,
.subpasses[], .subpass_count, .view_mask,
.img_barriers[], .img_barrier_count,
.buf_barriers[], .buf_barrier_count
```

If you use multiple subpasses, fill `SubpassDesc` with the pipe, state, colour
write mask, input attachment mask, and depth read-only flag for each subpass.
The pipeline variant must be compatible.

### 8.2 Explicit HAL (`GpuRenderPassDesc`, manual barriers)

This is the lowest-level path: no implicit barriers at all.

```c
GpuCmd *cmd = gpu_cmd_begin(g);
GpuImgBarrier bars[] = { gpu_bar_color_to_sampled(prev, STAGE_FRAGMENT) };
gpu_cmd_barriers(cmd, bars, 1, NULL, 0);

Pass *p = gpu_cmd_begin_graphics(cmd, &(GpuRenderPassDesc){
    .name = "scene", .width = w, .height = h,
    .colors = { gpu_attach_clear(color, 0, 0, 0, 1) }, .color_count = 1,
    .depth = gpu_attach_depth_clear(depth, 1.0f), .has_depth = true,
});
if (!p) { /* failed */ }
/* bind, draw, ... */
pass_end(p);
gpu_cmd_end_and_submit(g, cmd);
```

`gpu_cmd_barriers` batches arbitrary image/buffer barriers; use it between
passes or before a pass when the declarative path does not fit. `gpu_cmd_barrier`
accepts a full `VkDependencyInfo`. Split barriers are available through
`gpu_event_create` + `gpu_cmd_signal_event`/`gpu_cmd_wait_event`.

You are responsible for every layout transition, stage/access mask and
read-after-write dependency in this mode. Prefer the declarative path or
`fg_mobile` unless you have a specific reason.

---

## 9. Buffers, images and samplers

### 9.1 Buffers

```c
BufferDesc bd = {
    .name = "vertices",
    .size = vertex_count * sizeof(Vertex),
    .usage = BUF_VERTEX | BUF_XFER_DST,
    .host_visible = false,
};
Buffer vbo = buffer_create(g, &bd);
```

Usage flags: `BUF_DEVICE`, `BUF_UNIFORM`, `BUF_INDIRECT`, `BUF_VERTEX`,
`BUF_INDEX`, `BUF_XFER_SRC`, `BUF_XFER_DST`.

Convenience:

```c
Buffer vb = buffer_device(g, bytes); /* BUF_DEVICE */
Buffer ub = buffer_host(g, bytes);   /* host-visible persistent buffer */
```

`buffer_info(g, b)` returns `{ address, size, mapped }`. Buffers currently use
host-visible backing even for `buffer_device`; `host_visible` controls public
mapping, not the backing type. Direct mapped access must not race queued GPU
work. Use `gpu_wait_idle` unless you know the range is free.

### 9.2 Images

```c
ImageDesc id = {
    .name = "scene",
    .width = w, .height = h,
    .format = FMT_RGBA8_UNORM,
    .usage = IMG_ATTACH | IMG_SAMPLED,
    .samples = SC_1,
};
Image img = image_create(g, &id);
```

Usage flags: `IMG_SAMPLED`, `IMG_STORAGE`, `IMG_ATTACH`, `IMG_INPUT_ATTACH`,
`IMG_XFER_SRC`, `IMG_XFER_DST`.

- Avoid `IMG_STORAGE` unless needed; on some Mali configurations storage usage
  can prevent AFBC compression.
- `transient = true` requests lazily allocated tile memory where supported.
- `frame_shift` with `width = height = 0` means "frame size shifted right by N"
  (1 = half, 2 = quarter).
- `image_color`, `image_storage`, `image_depth`, `image_transient` are helpers.
- `image_from_bytes(g, w, h, fmt, data, size)` creates and uploads one mip.
- Android `AHardwareBuffer` import is available through
  `image_from_hardware_buffer*`; it is Android-only, single-layer, known
  non-depth format, and requires the caller to manage producer fences, foreign
  ownership and `GENERAL` layout. See the header comments before using it.

### 9.3 Samplers

```c
Sampler linear = sampler_linear_clamp(g);
Sampler repeat = sampler_linear_repeat(g);
Sampler nearest = sampler_nearest_clamp(g);
Sampler shadow = sampler_shadow(g);
```

Or build a `SamplerDesc` directly. Helpers set `max_lod = 1000` (except shadow)
so mip chains work automatically.

### 9.4 Destruction

```c
buffer_destroy(g, b);
image_destroy(g, img);
sampler_destroy(g, s);
```

Destruction waits for device idle and is forbidden while a pass is active.
Validated pass resources and pipelines stay alive until `pass_end`. Destroy
resources only outside a frame/pass/upload scope.

### 9.5 Arenas

Per-frame data should come from the transient arena:

```c
Range r = arena_alloc(g, ARENA_TRANSIENT, sizeof(FrameData), 16);
FrameData *fd = (FrameData *)((uint8_t *)buffer_info(g, r.buffer).mapped + r.offset);
*fd = ...;
```

- `ARENA_DEVICE` and `ARENA_STAGING` are monotonic GPU buffer arenas released at
  `gpu_destroy`.
- `ARENA_TRANSIENT` ranges are usable in the frame where they are allocated;
  backing is recycled after that frame slot completes. You must be inside a
  frame to allocate.
- `arena_alias(g, arena, previous, size, alignment)` allocates over a known-free
  previous range, useful for ring-buffer constants.
- `arena_mark` / `arena_reset_to` / `arena_stats` are available for manual
  management.

A common pattern is one transient UBO range per frame, written through
`buffer_info(...).mapped`, then bound with `bind_uniform_buffer(p, range)` and
declared in the pass with `ubo(fg_buf)`.

---

## 10. Uploads, readback and textures

### 10.1 Synchronous upload batch

```c
Upload *u = upload_begin(g);
if (!u) return;

upload_buffer(u, RANGE(vbo, bytes), (DataSpan){ vertices, bytes });
upload_image(u, SUB(image), (DataSpan){ pixels, pixel_bytes });
generate_mips(u, image);
upload_end(g, u);
```

Rules:

- `upload_begin`/`upload_end` cannot nest and cannot be used inside a pass.
- `image_create` is forbidden while an upload batch is open.
- `upload_image` copies whole mip/layer (or 3-D mip) data; the size must match.
- `generate_mips` requires transfer source/destination usage and initialized
  base mip per layer.
- `upload_buffer` writes mapped memory and flushes; `upload_image` submits a
  transfer command. `upload_end` closes the batch and flushes. It is not a
  promise that the GPU has completed the transfer; subsequent declared uses are
  ordered by the backend, and readback/`gpu_wait_idle` are the explicit waits.

### 10.2 Asynchronous buffer upload tickets

For standalone buffers (not arena backing buffers) you can avoid waiting:

```c
UploadTicket t = upload_buffer_async(g, RANGE(vbo, bytes), data);
if (!HANDLE_VALID(t)) { /* error */ }

/* later */
UploadTicketStatus st = upload_ticket_poll(g, t);
if (st == UPLOAD_TICKET_COMPLETE) upload_ticket_release(g, t);
```

The source data is copied into dedicated staging before return. Keep the
destination alive. There are at most 16 live tickets and 256 MiB in flight.
`upload_ticket_wait(g, t, timeout_ns)` waits with a timeout (`UINT64_MAX` =
infinite). Async image upload is not provided.

### 10.3 Readback (synchronous)

```c
Readback *r = readback_buffer_sync(g, range);
if (r) {
    DataSpan bytes = readback_data(g, r);
    /* use bytes.data / bytes.size */
    readback_destroy(g, r);
}
```

`readback_buffer_sync` and `readback_image_sync` wait for queued GPU work and
copy into host memory before returning. Image readback requires initialized
contents and a whole mip/layer (or 3-D mip). These calls are useful for tests,
screenshots, and debugging, but they are not a per-frame path.

### 10.4 Textures from APK assets

```c
/* once, after app_start and before loading textures */
assets_set_android_manager(native->activity->assetManager);

uint32_t w = 0, h = 0, mips = 0;
Image tex = upload_texture(g, "art/atlas.ktx2", "art/atlas.png", &w, &h, &mips);
if (!HANDLE_VALID(tex)) {
    /* gpu_error(g) has the reason; show fallback or use a placeholder */
}
```

`upload_texture` tries KTX2 first, then PNG. KTX2 can carry compressed formats
and mip chains; PNG is decoded to `FMT_RGBA8_UNORM` with one mip. `load_file_bytes`
returns malloc'd bytes and uses the Android asset manager if it was set;
`app_asset` also loads from the APK and returns a `DataSpan` you free with
`app_asset_free`.

For shaders in the APK, `app_shader` loads a `.spv` asset and calls
`shader_load_code`:

```c
ShaderId vs = app_shader(g, native, "shaders/scene.vert.spv", STAGE_VERTEX);
```

The asset bytes are copied into the backend and freed after the call. If you
embed SPIR-V as a generated `.inc` (Dawnlings does this), call
`shader_load_code(g, (DataSpan){ words, sizeof words }, STAGE_VERTEX)` directly.

---

## 11. Shaders, pipelines and the descriptor ABI

### 11.1 Shader loading

```c
ShaderId vs = shader_load_path(g, "shaders/scene.vert.spv", STAGE_VERTEX);
ShaderId fs = shader_load_path(g, "shaders/scene.frag.spv", STAGE_FRAGMENT);
ShaderId cs = shader_load_code(g, (DataSpan){ spv_words, spv_bytes }, STAGE_COMPUTE);
```

Or use `ShaderDesc` for an entry point or GLSL defines:

```c
ShaderId vs = shader_load(g, &(ShaderDesc){
    .path = "shaders/scene.vert.spv",
    .entry = "main",
    .stage = STAGE_VERTEX,
});
```

SPIR-V is the shipping format. GLSL source compilation requires
`VK_MOBILE_WITH_SHADERC` and shaderc at build/link time; binary SPIR-V cannot be
preprocessed. Use `ShaderDesc.entry` to select an entry point; if your toolchain
emits one module per stage/entry, keep the module entry names in sync.

### 11.2 Descriptor ABI

`vk_mobile` is bindful. The sets and bindings are fixed:

| Set | Binding | Resource | API |
|---|---|---|---|
| 0 | 0..7 | Sampled images (8) | `bind_sampled_image_at(p, slot, SUB(img))` / `fg_bind_tex_at` |
| 1 | 0..3 | Samplers (4) | `bind_sampler_at(p, slot, sampler)` / `fg_bind_sampler_at` |
| 2 | 0..3 | Storage images (4) | `bind_storage_image_at(p, slot, SUB(img))` / `fg_bind_img_at` |
| 3 | 0 | Storage buffer | `bind_storage_buffer(p, range)` |
| 3 | 1 | Uniform buffer | `bind_uniform_buffer(p, range)` |
| 5..8 | 0 | Input attachments | `bind_tile_input(p, slot, SUB(img))` / `fg_bind_tile` |
| push | - | Push constants, max 128 bytes | `draw(p, BYTE_SPAN(push), ...)`, `PUSH` macro |

Set 3 shares the storage buffer (binding 0) and uniform buffer (binding 1) so
4-set Vulkan 1.0/1.1 GPUs can use UBOs without a fifth set.

Sets 5–8 are created only when the device exposes enough descriptor sets
(`maxBoundDescriptorSets`). Many Vulkan 1.0 devices expose only four sets, so
they use sets 0–3 and do not support descriptor-set input attachments. Do not
rely on tile inputs there; gate that path on the negotiated version/limits.

A GLSL/Slang fragment using separate images and samplers:

```glsl
#version 450

layout(set = 0, binding = 0) uniform texture2D g_t0;
layout(set = 1, binding = 0) uniform sampler   g_samp0;

layout(set = 3, binding = 1) uniform FrameData {
    vec4 cam;
    vec4 view;
} frame;

layout(push_constant) uniform Push {
    vec4 tint;
} push;

layout(location = 0) in  vec2 uv;
layout(location = 0) out vec4 out_color;

void main() {
    vec4 c = texture(sampler2D(g_t0, g_samp0), uv);
    out_color = c * push.tint;
}
```

Push constants must match the exact struct size, be a multiple of 4 bytes, and
not exceed 128 bytes. The `PUSH` macro enforces the 16-byte alignment and size:

```c
PUSH(PushData, {
    float tint[4];
    float uv_scale[2];
    float pad[2];
});

PushData push = { .tint = { 1, 1, 1, 1 }, .uv_scale = { 1, 1 } };
draw_push(p, push, 3, 1);
```

### 11.3 Draw state is a static pipeline key

Only viewport and scissor are dynamic. Everything else is baked into the
pipeline:

```c
typedef struct DrawState {
    uint8_t  samples;
    uint8_t  blend;
    uint8_t  depth_compare;
    uint8_t  depth_write;
    uint8_t  cull;
    uint8_t  topology;
    uint16_t write_mask;
} DrawState;
```

Helpers:

```c
DrawState opaque = draw_state_opaque(SC_1, CULL_BACK);
DrawState alpha  = draw_state_alpha(SC_1, CULL_NONE);
DrawState depth  = draw_state_depth(SC_1);
```

`draw_state_opaque` sets `CMP_LESS`, depth write on, `BLEND_OPAQUE`,
`TOPO_TRI`, write mask 15. `draw_state_alpha` turns off depth write and uses
`BLEND_ALPHA`. `draw_state_depth` keeps depth write but writes no colour.

If you need a custom blend/topology/cull/depth combination, construct a
`DrawState` yourself; it is an 8-byte key. The backend does not expose dynamic
blend/depth state.

### 11.4 `PassFormat` must match the pass

```c
typedef struct PassFormat {
    Format colors[MAX_COLOR_ATTACHMENTS];
    uint8_t color_count;
    Format depth;
    uint8_t subpass_index;
    uint8_t input_attachment_mask;
    uint8_t subpass_count;
    uint8_t subpass_color_masks[MAX_SUBPASSES];
    uint8_t subpass_input_masks[MAX_SUBPASSES];
    uint8_t depth_read_only_mask;
    uint8_t resolve_mask;
    ResolveMode depth_resolve_mode;
    uint16_t view_mask;
} PassFormat;
```

`pipe_create` validates and compiles the initial pipeline for `desc.state` and
`desc.format`. The format must describe at least one colour attachment or a
depth attachment. `pipe_gfx(g, vs, fs, color_fmt)` is a shortcut for one colour
attachment and `draw_state_opaque(SC_1, CULL_NONE)`.

The format used at draw time is the actual pass topology: colour count and
formats, depth format, sample count, subpass index/count, input attachment
masks, depth read-only mask, resolve mask, and view mask. A mismatch means
`bind_pipe` cannot find a variant and the pass fails with
`"pipeline variant is incompatible with active pass"`.

### 11.5 Warm every variant before use

```c
PassFormat scene_fmt = {
    .color_count = 1,
    .colors = { FMT_RGBA8_UNORM },
    .depth = FMT_D24S8,
};
DrawState st_opaque = draw_state_opaque(SC_1, CULL_BACK);
DrawState st_alpha  = draw_state_alpha(SC_1, CULL_BACK);

Pipe scene = pipe_create(g, &(PipeDesc){
    .name = "scene",
    .vertex = vs_scene,
    .fragment = fs_scene,
    .state = st_opaque,
    .format = scene_fmt,
});

/* same pipe, same format, different state */
pipe_warm(g, scene, st_alpha, scene_fmt);

/* same shaders, different format (for example composite to swapchain) */
pipe_warm(g, scene, st_opaque, (PassFormat){
    .color_count = 1, .colors = { frame_format(g) },
});
```

Rules:

- Call `pipe_warm` outside an active pass and outside an upload batch.
- Warm before the frame loop; pipeline compilation during a frame can stutter
  and may fail if the backend is in a restricted scope.
- `MAX_PIPELINES` is 512 variant slots. Budget them; do not create a variant for
  every arbitrary state combination at runtime.
- `bind_pipe` and `set_state` only find existing variants. They do **not**
  compile. `fg_mobile` also only replays `bind_pipe`/`set_state`; it does not
  compile variants for you.
- A pipeline created for a colour-only pass cannot be used in a pass with depth
  unless you warmed the depth variant.
- A pipeline created with `samples = SC_4` cannot be used in an `SC_1` pass.

A useful pattern is one pipe per shader pair and a small set of warmed states
(opaque, alpha, depth, additive) for each pass format you actually use.

### 11.6 Vertex layout (IDVS)

`VertexLayout` separates positions (binding 0) from other attributes (binding
1), which is friendly to IDVS GPUs:

```c
VertexLayout layout = {
    .strides = { sizeof(float) * 3, sizeof(VertexAttr) },
    .attribs = {
        { .location = 0, .binding = 0, .offset = 0, .format = ATTR_FLOAT32x3 },
        { .location = 1, .binding = 1, .offset = 0, .format = ATTR_FLOAT32x2 },
        { .location = 2, .binding = 1, .offset = 8, .format = ATTR_UNORM8x4 },
    },
    .attrib_count = 3,
};
```

`bind_vertex_buffers(p, positions, attributes)` binds stream 0 and stream 1;
pass `RANGE_NIL` for a stream you do not use. `bind_index_buffer` accepts
`INDEX_U16` (preferred) or `INDEX_U32`.

### 11.7 Draw and dispatch calls

```c
draw_n(p, 3);                         /* draw(p, SPAN_NIL, 3, 1) */
draw_inst(p, 3, 10);
draw_push(p, push, 3, 1);
draw_idx_n(p, 6, 1);
draw_idx_push(p, push, 6, 1);
draw_indexed(p, push, index_count, instances, first_index, vertex_offset);
draw_indirect(p, push, range, draw_count, stride);
draw_indexed_indirect(p, push, range, draw_count, stride);
draw_indexed_indirect_count(p, push, range, count_range, max_count, stride);
dispatch_n(p, gx, gy, gz);
dispatch_push(p, push, gx, gy, gz);
dispatch_indirect(p, push, range);
```

Indirect-count draws, buffer device addresses, multiview and shader draw
parameters depend on the device. Check `GpuInfo` and the resource creation
result. The backend may split multi-draws or storage-writing draws; that is
normal.

### 11.8 Viewport and scissor

The backend sets a full-pass viewport/scissor by default. Override if needed:

```c
set_viewport(p, 0, 0, (float)w, (float)h);
set_scissor(p, 0, 0, w, h);
```

These are the only dynamic states. If you render a partial pass, set the
viewport/scissor before drawing; they do not persist across passes.

---

## 12. Pipeline cache persistence

`vk_mobile` exposes the raw `VkPipelineCache`:

```c
/* query size, then save */
size_t n = gpu_save_pipeline_cache(g, NULL, 0);
void *buf = malloc(n);
n = gpu_save_pipeline_cache(g, buf, n);
/* write buf/n to app-private storage */
free(buf);

/* load before creating/warming pipelines */
GpuDesc d = { ... .initial_pipeline_cache = (DataSpan){ bytes, size } ... };
/* or, after gpu_create: */
gpu_merge_pipeline_cache(g, (DataSpan){ bytes, size });
```

`gpu_pipeline_cache_identity(g, &id)` fills vendor/device/driver and
pipelineCacheUUID for app-side compatibility checks. `gpu_merge_pipeline_cache`
expects trusted, unmodified driver-produced bytes; it is not an untrusted-data
parser.

The optional POSIX helper is easier and safer for app-private storage:

```c
#include "optional/pipeline_cache_file.h"

char path[512];
if (app_data_path(native, "pipeline.bin", path, sizeof path))
    (void)mugfx_cache_file_load(g, path, 1 /* app/cache tag */);

/* create and warm pipelines here */

if (app_data_path(native, "pipeline.bin", path, sizeof path))
    (void)mugfx_cache_file_save(g, path, 1);
```

Load after `gpu_create` and **before** `pipe_create`/`pipe_warm`; save before
`gpu_destroy`. A miss or failure leaves the `Gpu` usable. The helper writes
atomically via a same-directory temporary file and does not create parent
directories. The `app_tag` invalidates caches across app/engine changes.

---

## 13. Input and coordinate spaces

`AndroidApp` exposes multi-touch through `app.input`:

```c
typedef struct TouchPoint {
    int32_t id;
    float   x, y;          /* current position, in window pixels */
    float   dx, dy;        /* movement since the last poll */
    bool    down;          /* currently held */
    bool    pressed;       /* went down this poll */
    bool    released;      /* went up this poll */
} TouchPoint;

typedef struct AppInput {
    TouchPoint touches[APP_MAX_TOUCHES];
    uint32_t   touch_count;
    bool       back_pressed; /* consumed Android back key this poll */
} AppInput;
```

`app_poll` resets `dx`, `dy`, `pressed`, and `released` at the start of each
poll. Use `down` for held state and `pressed`/`released` for edges. Call
`app_poll` before reading input; do not read it from another thread.

### 13.1 Window vs swapchain vs offscreen

There are three coordinate spaces:

1. **Window/input space** — what `AMotionEvent_getX/Y` returns. Touch positions
   live here.
2. **Swapchain space** — `gpu_info().width/height`; what your final composite
   writes to.
3. **Offscreen space** — your scene render target; may be smaller than the
   swapchain for performance.

If you render the swapchain at native size and only shrink the offscreen scene,
input stays in window space and maps to the scene with a simple scale/offset.
If you use `ANativeWindow_setBuffersGeometry` to make the swapchain itself
smaller, the window and swapchain spaces differ and you must scale input.

### 13.2 Output scaling with `ANativeWindow_setBuffersGeometry`

A known-good pattern (from Dawnlings):

```c
/* Capture the natural window size before changing buffer geometry. */
int32_t nw = ANativeWindow_getWidth(win);
int32_t nh = ANativeWindow_getHeight(win);
natural_w = nw;
natural_h = nh;

float out_scale = 0.7f;
int32_t ow = (int32_t)((float)nw * out_scale + 0.5f);
int32_t oh = (int32_t)((float)nh * out_scale + 0.5f);

if (ow >= 640 && oh >= 360) {
    if (ANativeWindow_setBuffersGeometry(win, ow, oh, 0) != 0)
        out_scale = 1.0f;
} else {
    out_scale = 1.0f;
}

/* The swapchain must use the buffer size, not the natural size. */
gpu_resize(g, (uint32_t)ANativeWindow_getWidth(win),
              (uint32_t)ANativeWindow_getHeight(win));
```

Then map touches from natural window pixels to swapchain pixels:

```c
GpuInfo info = gpu_info(g);
float sx = (float)info.width  / (float)natural_w;
float sy = (float)info.height / (float)natural_h;
float x = touch.x * sx;
float y = touch.y * sy;
```

Important:

- `app.width/height` come from `ANativeWindow_getWidth/Height` at that moment.
  After `setBuffersGeometry` they may be the scaled buffer size, not the natural
  window size. Keep your own `natural_w/natural_h` for input if you scale.
- Do not compare `ANativeWindow_getWidth` to `gpu_info().width` when output
  scaling is active; they may legitimately differ. Reapply the geometry after a
  config change / `APP_CMD_INIT_WINDOW`.
- `gpu_resize` must use the desired swapchain dimensions and must run before
  `frame_begin`, never inside a pass.
- If you use the stock `AndroidApp` glue and do not change buffer geometry,
  `app.width/height` are the native window/swapchain size and input mapping is
  simpler.

### 13.3 Pre-rotation

If `GpuDesc.handle_surface_pre_rotation` is true, the swapchain uses the
surface's current transform instead of forcing identity. The app is responsible
for orienting its projection; `frame_transform(g)` reports the transform and
`frame_pre_rotation_matrix(g, mat4)` provides a matrix you can multiply into
your vertex/projection transform. A landscape-locked game often keeps this
false and lets the backend prefer identity where supported. Test on a device
that actually rotates the panel; the emulator may not exercise the same path.

### 13.4 Back key

`app.input.back_pressed` is set when Android delivered a back-key down event.
The stock glue returns 1 for that event, so Android does not immediately finish
the activity. Handle it as "pause/menu/back" in your game and then finish the
activity yourself if needed. `app.quit`/`app_quit` should be used for a clean
teardown.

---

## 14. Profiling and adaptive resolution

### 14.1 `FrameStats`

```c
FrameStats st = frame_stats(g); /* or gpu_stats(g) */
LOGI(TAG, "frame %llu: gpu=%.2fms cpu=%.2fms draws=%u binds=%u barriers=%u",
     (unsigned long long)st.frame_id,
     st.frame_gpu_valid ? st.frame_gpu_ms : -1.0f,
     st.frame_cpu_ms, st.draw_calls, st.pipeline_binds, st.barriers_emitted);
```

Fields include:

- `frame_id`: 1-based successful `frame_begin` sequence; 0 before the first
  frame.
- `frame_gpu_ms`, `frame_cpu_ms`, `frame_gpu_valid`: with async frames, GPU
  timings are pending here and appear in `gpu_profile_result` later.
- `waits`: call counts for device idle, queue idle, frame fences, query waits,
  acquire/present, upload fences. Counts are calls, not wait durations.
- `draw_calls`, `dispatches`, `pipeline_binds`, `barriers_emitted`.
- `pass_splits`, `split_pass_count`, `split_passes_dropped`, and
  `split_passes[]` details when a pass was split for storage writes or
  indirect-count expansion.
- `pipeline_stats_valid` and shader invocation counters when pipeline statistics
  are enabled; they force synchronous frames.
- `scopes[]`/`scope_count` from `profile_begin`/`profile_end`.

Counters reset at `frame_begin`; outside a frame they accumulate. Failed
submissions/queries invalidate the interval.

### 14.2 Timestamp scopes

```c
profile_begin(g, "scene");
/* record/submit scene work */
profile_end(g);
```

Scopes nest and must close before `frame_begin`/`frame_end`. Without async
frames, GPU timings use the synchronous path and appear in `frame_stats`.
With async frames, timings are pending in `frame_stats` and become available
through the nonblocking `gpu_profile_result`:

```c
GpuProfileResult pr;
if (gpu_profile_result(g, &pr)) {
    for (uint32_t i = 0; i < pr.scope_count; ++i) {
        const GpuProfileScope *s = &pr.scopes[i];
        LOGI(TAG, "%s: gpu=%.2fms (valid=%d)", s->name,
             s->gpu_ms, s->gpu_valid);
    }
}
```

`gpu_ms`/`cpu_ms` are never represented as a valid zero when unavailable; check
the `gpu_valid`/`cpu_valid` flags. GPU time excludes presentation; CPU frame
time includes the present call. `enable_pipeline_stats` forces synchronous
frames. On some Mali devices timestamp queries are unavailable
(`timestampValidBits == 0`); do not interpret missing timing as 0 ms.

### 14.3 Adaptive resolution recipe

1. Start with a scene target around 0.6–0.7 of the swapchain (a good 60 fps
   starting point on Mali-G57-class hardware at 1080p).
2. Measure a moving average of CPU frame time and, if available, GPU frame time.
3. Use hysteresis: lower the scale if the average is above ~18.5 ms, raise it if
   below ~15 ms. Change at most every ~0.5 s and in fixed steps
   (for example 1.0, 0.85, 0.7, 0.6).
4. Prefer fixed tiers over arbitrary per-frame dimensions. `fg_transient`
   caches by descriptor; changing width/height/frame_shift every frame causes
   slot release and reallocation. If you need continuous scaling, use persistent
   images per tier and import them.
5. Keep UI/composite at full swapchain resolution if crisp text matters; scale
   only the 3D scene.
6. Remember that output scaling (`setBuffersGeometry`) scales the whole
   swapchain, including UI, and changes the input mapping. Scene-only scaling
   avoids both issues.

A simple tier switch:

```c
static const float tiers[] = { 1.0f, 0.85f, 0.7f, 0.6f };
static int tier = 2;

float avg_ms = ...; /* moving average */
if (avg_ms > 18.5f && tier < 3) ++tier;
else if (avg_ms < 15.0f && tier > 0) --tier;

uint32_t scene_w = (uint32_t)((float)info.width  * tiers[tier]);
uint32_t scene_h = (uint32_t)((float)info.height * tiers[tier]);
```

Do not rebuild pipelines when only the scene image size changes; pipeline
formats stay the same.

---

## 15. Errors, validation and debugging

### 15.1 Logging

Use the centralized `mu_log` macros so native diagnostics reach Android logcat.
Define `MU_LOG_TAG` before including the header:

```c
#define MU_LOG_TAG "mygame"
#include "mu/mu_log.h"

LOGI("started: %s", app_name);
LOGW("optional feature unavailable; using fallback");
LOGE("texture load failed: %s", path);
```

On Android `LOGI`/`LOGW`/`LOGE` call `__android_log_print`; on desktop they
write to stdout/stderr. `vk_mobile` uses the same header with `MU_LOG_TAG` set
to `"vk_mobile"`, so its startup and failure messages appear in:

```sh
adb logcat -s vk_mobile mygame
```

`optional/android_app.h` also defines convenience `LOGI(tag, ...)` macros with
a **tag argument**. Those are a different signature from the tagless `mu_log`
macros. Pick one family per translation unit: either include `mu_log.h` and use
`LOGI(...)` with `MU_LOG_TAG`, or include `android_app.h` and use
`LOGI(TAG, ...)`. Do not mix both forms in the same file.

`mu_log.h`'s `log_info`/`log_error` family adds file/line/function formatting,
but its default logger writes to stderr rather than logcat. Use the terse
`LOGI`/`LOGW`/`LOGE` macros when the message must be visible in Android logcat.

### 15.2 Error reporting

`gpu_error(g)` returns the most recent failure with its source function and
line. Every failure is also logged immediately, so a later unrelated error does
not erase the original cause. `gpu_create` returns `NULL` on failure and logs
the reason; when there is no `Gpu` to query, `gpu_last_error()` returns that
same last backend message, including early `gpu_create` failures. It is not
thread-safe.

Define `VK_MOBILE_FAIL_FAST` at compile time to abort on the first failure
instead of returning a nil handle. This is useful during bring-up; do not ship
it in a player build.

### 15.3 Validation

- `GpuDesc.enable_validation = true` enables the Khronos validation layer when
  present.
- `enable_gpu_based_validation` or `enable_debug_printf` implicitly enable
  validation and are mutually exclusive.
- `enable_debug_printf` requires Vulkan 1.3 non-semantic shader info; do not
  rely on it on a 1.0/1.1 device.
- For the optional Android packager, `--validation` (or `VK_VALIDATION=1` in
  Dawnlings) bundles/loads the layer.

Validation output goes to logcat (or stderr on desktop). Use:

```sh
adb logcat -s vk_mobile mygame
```

### 15.4 Frame graph diagnostics

```c
fg_dump_plan(fg, stderr);
fg_dump_json(fg, "/data/data/com.example.mygame/files/fg.json");
```

The dump shows pass order, culling, subpass fusion, barriers, and transient
aliasing. If a pass is missing, check that it writes a resource that something
reads or sets `has_side_effects`; otherwise dead-pass culling removes it.

### 15.5 Memory and resource accounting

`gpu_memory_stats(g, &stats)` reports backend `VkDeviceMemory` allocation
counts/bytes, peak values, per-type/heap details, and optional
`VK_EXT_memory_budget` budget/usage. Enable `enable_memory_tracking` to collect
dynamic counters. These are allocation sizes, not residency or free memory.
`gpu_trim(g)` releases idle cached memory without stalling active GPU work.

---

## 16. Common pitfalls

1. **Missing pipeline variant.** `pipe_create` only compiles its own
   `(state, format)`. Warm every other state/format with `pipe_warm` before the
   frame. `fg_mobile` does not compile variants. The failure is a runtime
   `"pipeline variant is incompatible with active pass"`.
2. **Wrong `PassFormat`.** A colour-only pipe cannot render into a depth pass; a
   pipe without the right subpass/resolve/read-only masks cannot be used with
   subpass fusion. Match the actual pass topology exactly.
3. **Creating or destroying resources inside a pass/upload.** `image_create`,
   `buffer_create`, `image_destroy`, `buffer_destroy`, `pipe_destroy` and
   `gpu_resize`/`gpu_suspend` have scope rules. Do them outside the frame.
4. **Assuming Vulkan 1.1/1.2/1.3.** The baseline is 1.0. Check `GpuInfo` and
   `gpu_error`; do not use optional features or extensions unconditionally.
5. **Using an unnecessarily high manifest version.** `0x400003` is Vulkan 1.0.3,
   `0x400000` is 1.0.0 and `0x401000` is 1.1.0. Use `0x400000` for a 1.0
   baseline; raise it only if the app genuinely requires newer core features.
6. **Treating `uses-feature` as a security check.** It filters stores/installers
   but does not stop sideloading. Keep the runtime loader/device checks and a
   fallback.
7. **Confusing window and swapchain sizes.** `gpu_info().width/height` is the
   swapchain; `ANativeWindow_getWidth/Height` may be a different buffer size
   after `setBuffersGeometry`. Capture the natural window size for input.
8. **Calling `gpu_resize` during a frame.** Resize before `frame_begin`.
9. **Reading mapped buffers while the GPU may still use them.** Buffers are
   host-visible; not every write is safe. Use transient ranges/upload paths,
   `gpu_wait_idle`, or explicit synchronization.
10. **Treating `frame_end` as "GPU finished".** With async frames it may return
    before completion. Reusing a frame slot waits; use `gpu_profile_result` for
    delayed timings.
11. **Treating an invalid GPU time as 0 ms.** Check `gpu_valid`/`cpu_valid`;
    some devices have no timestamp support.
12. **Binding after a draw and expecting the old state.** Bindings and state
    changes apply to subsequent draws/dispatches.
13. **Using the wrong descriptor slots.** Set 0 is sampled images, set 1 is
    samplers, set 2 is storage images, set 3 binding 0 is SSBO and binding 1 is
    UBO, sets 5–8 are input attachments. Push constants are at most 128 bytes.
14. **Forgetting `assets_set_android_manager`.** Without it, `load_file_bytes`
    and `upload_texture` will not open APK assets.
15. **Creating pipeline variants at runtime.** It can compile on the render
    thread and stutter, and it is forbidden in some scopes. Warm at load.
16. **Assuming `fg_import` resets an image's contents.** It imports the tracked
    layout; use `rt_clear`/`rt_write` in the pass to define the new contents.
17. **Assuming a pass with no readers is kept.** Dead-pass culling removes it
    unless it has side effects. Mark external writes or declare a use.
18. **Ignoring `gpu_try_destroy`/`gpu_destroy` return values.** A false result
    means the idle wait did not prove work retired; the `Gpu` is still alive and
    destruction may be retried. On device loss, teardown is permitted but does
    not imply successful work.
19. **Multithreading a `Gpu`.** Host access must be externally synchronized.
    The backend is single-queue and not internally thread-safe for host calls.
20. **Shipping validation or fail-fast.** Use them during development, not in
    release builds.

---

## 17. Task → API index

| I want to... | Use |
|---|---|
| Open a Vulkan device | `gpu_create` (or `app_start`) |
| Query features/limits | `gpu_info` |
| Log to logcat | `LOGI`, `LOGW`, `LOGE` with `mu/mu_log.h` and `MU_LOG_TAG` |
| Read the last backend error | `gpu_error`, `gpu_last_error` (before/without a `Gpu`) |
| Create an Android surface | `vkCreateAndroidSurfaceKHR(gpu_raw_instance(g), ...)` |
| Attach the first surface | `gpu_set_surface` |
| Background/foreground | `gpu_suspend`, `gpu_resume` |
| Resize the swapchain | `gpu_resize` (before `frame_begin`) |
| Start/end a frame | `frame_begin`, `frame_end` |
| Get the swapchain image/format | `frame_image`, `frame_format` |
| Create a frame graph | `fg_create`, `fg_destroy` |
| Start a graph frame | `fg_begin`, `fg_begin_desc` |
| Create a transient render target | `fg_rt`, `fg_depth_rt`, `fg_tile`, `fg_transient` |
| Import a persistent image/buffer | `fg_import`, `fg_import_ex`, `fg_buf`, `fg_swapchain` |
| Declare a pass | `FG_PASS`, `fg_pass`, `fg_add_pass` |
| Submit the graph | `fg_execute`, `fg_compile` |
| Inspect the graph | `fg_plan_stats`, `fg_dump_plan`, `fg_dump_json`, `fg_emit_c` |
| Create a graphics pipeline | `pipe_create`, `pipe_gfx` |
| Create a compute pipeline | `pipe_compute` |
| Precompile another state/format | `pipe_warm` |
| Bind a pipeline/state | `bind_pipe`, `set_state` |
| Set viewport/scissor | `set_viewport`, `set_scissor` |
| Bind vertex/index data | `bind_vertex_buffers`, `bind_index_buffer` |
| Bind uniforms/storage | `bind_uniform_buffer`, `bind_storage_buffer` |
| Bind textures/samplers | `bind_sampled_image_at`, `bind_sampler_at`, `bind_storage_image_at` |
| Bind an input attachment | `bind_tile_input` |
| Draw | `draw`, `draw_indexed`, `draw_indirect`, `draw_indexed_indirect*` |
| Dispatch | `dispatch`, `dispatch_indirect` |
| Create a buffer | `buffer_create`, `buffer_device`, `buffer_host` |
| Create an image | `image_create`, `image_color`, `image_depth`, `image_storage`, `image_transient` |
| Create a sampler | `sampler_create`, `sampler_linear_clamp`, `sampler_linear_repeat`, `sampler_nearest_clamp`, `sampler_shadow` |
| Upload data | `upload_begin`, `upload_buffer`, `upload_image`, `generate_mips`, `upload_end` |
| Async buffer upload | `upload_buffer_async`, `upload_ticket_poll/wait/release` |
| Read back data | `readback_buffer_sync`, `readback_image_sync`, `readback_data`, `readback_destroy` |
| Load a texture from APK | `assets_set_android_manager`, `upload_texture`, `upload_png`, `try_upload_ktx2` |
| Load a shader | `app_shader`, `shader_load_path`, `shader_load_code`, `shader_load` |
| Allocate per-frame data | `arena_alloc(ARENA_TRANSIENT, ...)`, `arena_alias` |
| Profile | `profile_begin/end`, `frame_stats`, `gpu_profile_result` |
| Save/load pipeline cache | `gpu_save_pipeline_cache`, `gpu_merge_pipeline_cache`, `mugfx_cache_file_load/save` |
| Query memory | `gpu_memory_stats`, `gpu_trim` |
| Report an error | `gpu_error`, `gpu_last_error`, `app_fallback` |
| Get Android input | `AndroidApp.input`, `TouchPoint` |
| Get an app-private path | `app_data_path` |

---

## 18. Reference app: Dawnlings

`../dawnlings/src/dawnlings.c` is a full game using this API. Useful places to
read:

- **Startup/build:** `build_app`, `create_vk_surface`, pipeline creation around
  the `pipe_create` block, `pipe_warm` calls, and `assets_set_android_manager`.
- **Frame loop:** the `for (;;)` loop around `frame_begin`/`frame_end`, with
  `fg_begin`, scene/bloom/composite `FG_PASS` blocks, and `fg_execute`.
- **Output scaling:** the `ANativeWindow_setBuffersGeometry` setup in
  `APP_CMD_INIT_WINDOW`, `input_to_output_space`, and the `out_scale` checks in
  `draw_frame`. This is the real-world pattern for keeping input correct while
  reducing the swapchain resolution.
- **Adaptive resolution:** the `frame_ms` ring and the `scene_scale`/`out_scale`
  logging. Dawnlings reduces the offscreen scene resolution while keeping the
  final composite and UI responsive.
- **Pipeline state:** `st_opaque`, `st_premul`, `st_add`, `pipe_warm` for the
  alternate state/format variants, and `set_state`/`bind_pipe` inside passes.
- **Input:** the touch roles, `update_touch_actions`, and `input_to_output_space`
  mapping from window pixels to swapchain pixels.
- **Profiling:** `gpu_stats`/`frame_stats` logs, `fg_dump_plan`, and the optional
  per-pass timing loops in `main`.

The Dawnlings `build_apk.sh` is also a known-good Android 11+/Vulkan 1.0 build:
`minSdk 30`, `targetSdk 35`, `0x400000` Vulkan feature, dual ABI, 16 KB page
alignment, `zipalign -p 4`, and v2+v3 signing.

---

## 19. Glossary

- **Pass** — a render or compute pass with a set of attachments/resources.
- **Subpass** — a stage inside one render pass; can read tile-resident inputs.
- **TBDR** — tile-based deferred rendering; mobile GPUs keep attachments on
  chip and pay for external loads/stores. Subpass fusion and `LOAD_CLEAR` /
  `STORE_DISCARD` matter here.
- **Pipeline variant** — a compiled `VkPipeline` for one `(Pipe, DrawState,
  PassFormat)` key.
- **`PassFormat`** — the colour/depth/sample/subpass/resolve compatibility
  description used to compile a variant.
- **Transient** — a graph image valid for the current frame; may alias other
  transients after their last use.
- **Bindful** — descriptor sets with fixed bindings; no descriptor indexing.
- **IDVS** — index-driven vertex shading; the position stream is separate from
  the attribute stream.
- **Async frames** — up to three frames in flight without a wait after each
  pass; timings may be pending.
- **Frame slot** — one of the rotating per-frame command/fence/arena sets.

---

## 20. Further reading

- [`README.md`](README.md) — overview, build, tests.
- [`VK_MOBILE_BACKEND.md`](VK_MOBILE_BACKEND.md) — execution/limitations,
  asynchronous timestamp profiles, Android surface transitions, caching.
- [`DESCRIPTOR_MANAGEMENT.md`](DESCRIPTOR_MANAGEMENT.md) — descriptor ABI and
  measured costs.
- [`MOBILE_VK_RESEARCH.md`](MOBILE_VK_RESEARCH.md) — hardware/bandwidth model.
- [`MOBILE_PORT_CHECKLIST.md`](MOBILE_PORT_CHECKLIST.md) — port checklist.
- [`optional/ANDROID.md`](optional/ANDROID.md) — reusable Android kit.
- [`optional/README.md`](optional/README.md) — pipeline-cache file helper.
- [`examples/android_triangle.c`](examples/android_triangle.c) — minimal app.
- [`tests/`](tests/) — host regression tests and feature examples.
