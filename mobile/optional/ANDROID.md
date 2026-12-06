# Reusable Android Kit (`mobile/`)

`mobile/` includes reusable C runtime helpers, an NDK static library target, and a single-command APK packager so Android Vulkan apps need zero copy-pasted boilerplate and emit zero `.o` files into source directories.

## Components

| Path | Purpose |
| --- | --- |
| `optional/android_app.h`, `optional/android_app.c` | Reusable `NativeActivity` lifecycle (`mugfx_android_init`, `mugfx_android_poll`, `mugfx_android_shutdown`), Vulkan surface init/suspend/resume/resize, multi-touch + back-key snapshot (`MugfxAndroidInput`), APK `AAssetManager` shader/binary loader (`mugfx_android_load_asset`, `mugfx_android_load_shader_asset`), `internalDataPath` helper, and `MUGFX_LOG*` macros. |
| `optional/pipeline_cache_file.h`, `.c` | Optional POSIX pipeline-cache persistence for Android internal storage (`mugfx_cache_file_load` / `save`). |
| `tools/android_apk.sh` | Single-command NDK (`arm64-v8a`) compiler, `glslangValidator` shader-to-asset packer, auto `AndroidManifest.xml` generator, Khronos validation layer bundler, `aapt2`/`zipalign`/`apksigner` packager, and `adb` runner. Caches objects & keystore under `mobile/build/android/`. |
| `make -C mobile android-lib` | Builds cached `mobile/build/android/arm64-v8a/libvk_mobile_android.a` (`vk_mobile.o`, `fg_mobile.o`, `android_app.o`, `android_native_app_glue.o`). |

## Starting a New Android App

1. Write `my_app.c` including `"android_app.h"`:

```c
#include "android_app.h"

static void on_ready(MugfxAndroidApp *ctx) {
    /* load shaders with mugfx_android_load_shader_asset(ctx->gpu, ctx->native, "shaders/...", ...) */
}

void android_main(struct android_app *native_app) {
    MugfxAndroidApp ctx = {0};
    mugfx_android_init(&ctx, native_app, NULL);
    ctx.on_gpu_ready = on_ready;

    while (mugfx_android_poll(&ctx)) {
        if (!ctx.ready || !frame_begin(ctx.gpu)) continue;
        fg_begin(ctx.fg);
        FgImage swap = fg_import_swapchain(ctx.fg, frame_image(ctx.gpu));
        Pass *p = fg_pass(ctx.fg, &(FgPassDesc){
            .name   = "main",
            .colors = { fg_attach_clear(swap, 0.1f, 0.1f, 0.14f, 1.0f) },
        });
        /* bind_pipe(p, ...); draw(p, ...); */
        pass_end(p);
        fg_execute(ctx.fg, NULL);
        frame_end(ctx.gpu);
    }
    mugfx_android_shutdown(&ctx);
}
```

2. Build, package shaders, sign, install, and launch on device:

```sh
bash mobile/tools/android_apk.sh \
    --name my_game \
    --package com.example.mygame \
    --label "My Game" \
    --src path/to/my_app.c \
    --shaders path/to/shaders_dir \
    --pipeline-cache-file \
    --validation \
    --run
```
