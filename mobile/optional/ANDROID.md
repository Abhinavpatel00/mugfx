# Reusable Android Kit (`mobile/`)

> For a full walkthrough of the mobile API (startup, frame loop, resources,
> shaders, input scaling, profiling and pitfalls), read
> [`../API_GUIDE.md`](../API_GUIDE.md) first. This file is the kit/build summary.

`mobile/` provides reusable NDK runtime helpers, a cached `arm64-v8a` archive target, and a single-command APK packager. All `.o`, `.a`, keystore, and APK artifacts live under `mobile/build/android/`.

## Components

| Path | Purpose |
| --- | --- |
| `optional/android_app.h`, `optional/android_app.c` | Linear `NativeActivity` lifecycle (`app_start`, `app_poll`, `app_begin`, `app_end`, `app_quit`), automatic surface suspend/resume/resize, multi-touch + back-key snapshot (`AppInput`), APK `AAssetManager` loader (`app_asset`, `app_shader`), internal storage helper (`app_data_path`), and `LOGI`/`LOGW`/`LOGE`. |
| `optional/pipeline_cache_file.h`, `.c` | Optional POSIX pipeline-cache persistence for Android internal storage (`mugfx_cache_file_load` / `save`). |
| `tools/android_apk.sh` | Single-command NDK (`arm64-v8a`) compiler, `glslangValidator` shader-to-asset packer, auto `AndroidManifest.xml` generator, Khronos validation layer bundler, `aapt2`/`zipalign`/`apksigner` packager, and `adb` runner. |
| `make -C mobile android-lib` | Builds cached `mobile/build/android/arm64-v8a/libvk_mobile_android.a`. |

## Starting a New Android App

1. Write `my_app.c` including `"android_app.h"`:

```c
#include "android_app.h"

void android_main(struct android_app *native) {
    AndroidApp app = {0};
    if (!app_start(&app, native, "my_game")) return;

    Pipe pipe = pipe_gfx(app.gpu,
        app_shader(app.gpu, native, "shaders/tri.vert.spv", STAGE_VERTEX),
        app_shader(app.gpu, native, "shaders/tri.frag.spv", STAGE_FRAGMENT),
        frame_format(app.gpu));

    while (app_poll(&app)) {
        if (!app_begin(&app)) continue;
        FG_PASS(app.fg, p, .name = "main", .pipe = pipe,
                .colors = { rt_clear(fg_swapchain(app.fg, frame_image(app.gpu)), 0.08f, 0.09f, 0.12f, 1) }) {
            draw_n(p, 3);
        }
        fg_execute(app.fg, NULL);
        app_end(&app);
    }
    pipe_destroy(app.gpu, pipe);
    app_quit(&app);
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
