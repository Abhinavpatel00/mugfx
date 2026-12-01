# mu — one repo, two renderers: laptop or mobile

This repository ships two Vulkan renderers side by side. Pick the one you need:

| Target | Directory | What it is | Build |
|--------|-----------|------------|-------|
| **laptop / desktop** | `desktop/` | A small Vulkan 1.3 layer (`vk.h`/`vk.c`) plus a toon renderer (`main.c`) with an X11/Wayland window via GLFW. | `make` → `./desktop/toon` |
| **mobile** | `mobile/` | `vk_mobile`, a mobile-first Vulkan API (`vk_mobile.h`/`vk_mobile.c`) with a pass compiler (`pass_cache.c`) and regression tests. | `make TARGET=mobile` → `mobile/libvk_mobile.a` |
| **visualizer** | `mobile/visualizer/` | Pulse — Android music visualizer built on `vk_mobile` (bindful path) + `mu_lib/mu_audio` (AAudio synth + FFT). | `sh mobile/visualizer/build_apk.sh` → `pulse.apk` |

The two targets share nothing at build time except the vendored libraries under
`desktop/external/`; the mobile library reads `mu_lib`'s arena headers from
there.

## Build what you need

### Laptop (desktop)

```sh
make               # ./desktop/toon, X11
make WAYLAND=1     # ./desktop/toon, Wayland only
make run           # open a window
make shot          # render to a file, no window or display
make check         # headless end-to-end test of vk.c
```

See `desktop/README.md` and `desktop/AGENTS.md` (the C style rules).

### Mobile

```sh
make TARGET=mobile             # mobile/libvk_mobile.a
make -C mobile syntax          # compile with -Werror, no link
make -C mobile test            # pass-cache self-test (no device)
make -C mobile smoke           # vk_mobile smoke test (needs a Vulkan device)
bash mobile/tests/run_all.sh   # full regression suite (needs a Vulkan device)
```

The library needs the Vulkan headers in `desktop/external/vulkan/include` and
`mu_lib`'s arena headers in `desktop/external/mu_lib`, both vendored here. See
`mobile/README.md` and `mobile/VK_MOBILE_BACKEND.md` for the API, build details,
validation coverage and limitations.

## Layout

```
desktop/   the laptop renderer: vk.h/vk.c, main.c, platform.c, shaders, tests,
           and external/ (GLFW, mu_lib, Nuklear, volk, Vulkan headers)
mobile/    vk_mobile.h/vk_mobile.c, pass_cache.c, tests/, docs, experimental/
```

## Notes

- The old `mg` API and its demo were removed; `vk_mobile` is the supported
  mobile API. `mg` design documents are preserved under
  `mobile/experimental/mg-docs/` for reference only.
- `mobile/experimental/` holds earlier, non-shipped work (`mu` API, standalone
  barrier/tracker helpers). It is not part of the library build.



 # notice to the mugfx mobile api

  • Handle all window events in onAppCmd (like handle_cmd):
      • APP_CMD_INIT_WINDOW: build() once, or create_vk_surface() + gpu_resume() on resume.
      • APP_CMD_TERM_WINDOW: gpu_suspend() + vkDestroySurfaceKHR() and mark have_surface = false.
      • APP_CMD_CONFIG_CHANGED / APP_CMD_WINDOW_REDRAW_NEEDED: gpu_resize().
  • Keep the ALooper_pollOnce loop non-blocking once ready: Use timeout = -1 only while !have_surface || !built, and set timeout = 0 inside the
  while (ALooper_pollOnce(...) >= 0) drain loop (see android_main).
  • Use per-instance state + singleTask: Allocate App per android_main call (calloc) and set android:launchMode="singleTask" in
  AndroidManifest.xml:25.
  • Follow vk_mobile pass & binding contracts:
      • Call frame_begin(g) before frame_image(g).
      • Declare every buffer and image used in the pass inside PassDesc.buffers / PassDesc.images with matching stage flags.
      • Use vk_mobile's fixed descriptor sets in GLSL (set = 0 sampled image, set = 1 sampler, set = 3 std430 storage buffer).
      • Pre-warm every (Pipe, DrawState, PassFormat) combination via pipe_warm, and call bind_pipe before set_state when switching pipelines.
  • Log gpu_error(s->g) during bring-up: Log failures from gpu_create, gpu_set_surface, gpu_resume, frame_begin, and begin_pass (and check
  gpu_error(s->g) after end_pass if a pass renders black) via adb logcat.
- `AGENTS.md` (repository root) and `desktop/AGENTS.md` describe the C style
  rules used throughout.
# mugfx
# mugfx
