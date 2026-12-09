# Reusable Android Kit (`mobile/`)

> For a full walkthrough of the mobile API (startup, frame loop, resources,
> shaders, input scaling, profiling and pitfalls), read
> [`../API_GUIDE.md`](../API_GUIDE.md) first. This file is the kit/build summary.

`mobile/` provides reusable NDK runtime helpers, a cached `arm64-v8a` archive target, and a single-command APK packager. All `.o`, `.a`, keystore, and APK artifacts live under `mobile/build/android/`.

## Components

| Path | Purpose |
| --- | --- |
| `optional/android_app.h`, `optional/android_app.c` | Linear `NativeActivity` lifecycle (`app_start`, `app_poll`, `app_begin`, `app_end`, `app_quit`), automatic surface suspend/resume/resize, multi-touch + back-key snapshot (`AppInput`), APK `AAssetManager` loader (`app_asset`, `app_shader`), internal storage helper (`app_data_path`), and `LOGI`/`LOGW`/`LOGE`. |
| `optional/diagnostics.h`, `.c`, `optional/diagnostics_java/` | Opt-in startup log and failure window. Build with `--diagnostics`; automatic checkpoints are written by `android_app.c`. The Java helper offers Share logs, Save to Downloads, and Close. |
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

## Diagnostic APKs

Every app built with the Android kit can add a separate diagnostic APK. The
normal release APK is unchanged; diagnostic builds are opt-in so shipping games
do not gain a log file, a debuggable manifest, or Java code by accident.

```sh
bash mobile/tools/android_apk.sh \
    --name my_game \
    --package com.example.mygame \
    --label "My Game" \
    --src path/to/my_app.c \
    --shaders path/to/shaders_dir \
    --diagnostics
```

`--diagnostics`:

- builds `mobile/build/android/<name>-diag.apk` by default
- sets `android:hasCode="true"` and `android:debuggable="true"` in a copy of the manifest
- compiles `optional/diagnostics.c` and packages the shared
  `com.mugfx.diagnostics.Diagnostics` Java helper as `classes.dex`
- defines `MUGFX_DIAGNOSTICS` for the app sources
- leaves `android_app.c`'s normal object and every normal APK unchanged

When an app uses `AndroidApp`, startup checkpoints are written automatically:
activity/window lifecycle, GPU creation, Android surface, swapchain, frame
graph, shaders, and assets. If setup fails, the native fallback screen is still
shown and a separate Java `Dialog` appears above it with the log and three
actions:

- **Share logs** — sends the log as `ACTION_SEND` `text/plain`; it does not use
  a file URI, so no `FileProvider` is required.
- **Save** — writes a copy through `MediaStore` to `Downloads` (and the helper
  also makes one automatic copy the first time the window opens).
- **Close** — dismisses the dialog so the native fallback's Retry/Exit controls
  remain usable.

The log path is:

```text
/data/user/0/<package>/files/mugfx-diagnostics.log
```

For a connected debuggable build:

```sh
adb shell run-as com.example.mygame cat files/mugfx-diagnostics.log
```

Add app-specific checkpoints with the same module:

```c
#include "diagnostics.h"

/* ... */
MUGFX_DLOG("loading level %d", level);
MUGFX_DERR("custom setup failed: %s", reason);
```

`MUGFX_DLOG` / `MUGFX_DERR` are no-ops unless the app is compiled with
`MUGFX_DIAGNOSTICS`. For a raw `ANativeActivity` app that does not use
`AndroidApp`, call `mugfx_diag_start(native, "My Game")` first and
`mugfx_diag_show_failure(native, title, detail)` for custom failures.

The failure dialog reads at most the last 256 KiB of the log, so it remains
usable on old devices; the full file stays in the app-private directory. The
helper is generic and reusable by every mugfx Android app, but diagnostic
builds are intentionally separate APKs.
