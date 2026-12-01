# mui — retained-mode UI toolkit for mugfx

C17, Vulkan-first through `vk_mobile`, platform seam = GLFW (desktop) +
NativeActivity (Android). **No SDL3, no C++, no GC, no runtime CSS.**

Full architecture: [`DESIGN.md`](DESIGN.md) — all 14 deliverables (architecture
diagrams, module graph, frame lifecycle, input flow, layout/render pipelines,
memory model, GPU lifetime, folder structure, headers, example, performance,
tradeoffs vs Flutter/Compose/Qt Quick/ImGui/React Native).

## Status

| Piece | State |
|---|---|
| Architecture design | ✅ `DESIGN.md` (14 deliverables) |
| Public headers (`include/mui/*.h`) | ✅ 8 headers — complete C17 API surface |
| Internal headers (`src/internal/*.h`) | ✅ SoA context, layout, text, paint/render, SPIR-V |
| Core runtime (`src/mui_*.c`) | ✅ 11 modules (`libmui.a`, ~188 KB, zero warnings under `-Werror`) |
| Vulkan 1.1 shaders (`shaders/ui.{vert,frag}`) | ✅ SDF rounded-clip + atlas/image batching via `vk_mobile` |
| Platform backends (`src/platform/`) | ✅ `mui_glfw.c` (desktop) + `mui_android.c` (NDK NativeActivity) |
| Text & glyph atlas (`src/mui_text.c`) | ✅ FreeType (`MUI_WITH_SHAPING=1`) + built-in 5×7 ASCII fallback (`=0`) |
| Example (`examples/gallery.c`) | ✅ Responsive two-pane gallery, virtualized 500-row list, custom widget |
| Automated test suite (`tests/test_mui.c`) | ✅ 9 end-to-end subsystem + Vulkan validation render suites |

## Build & Test

Desktop builds need Vulkan, GLFW and FreeType 2 (`freetype2` from pkg-config).
`MUI_WITH_SHAPING=0` removes the FreeType dependency.

```sh
make -C mui syntax                  # -std=c17 -Wall -Wextra -Werror check across all TUs
make -C mui -j4                     # builds ../mobile/libvk_mobile.a, libmui.a, and gallery
make -C mui test                    # builds and runs tests/test_mui.c (9 suites)
make -C mui shaders                 # regenerates src/internal/mui_shaders_spv.h via glslangValidator
make -C mui MUI_WITH_SHAPING=0      # zero-FreeType build using built-in 5x7 ASCII rasterizer
make -C mui run                     # launches ./gallery
```

Android: `src/platform/mui_android.c` replaces inline glue behind `MuiPlatform` —
same `android_main` shape, `hasCode=false` `aapt2` packaging unchanged, `minSdk 30`
(`vk_mobile` targets Vulkan 1.1). See `DESIGN.md` §17.

## Frame loop (the whole integration)

```c
mui_new_frame(ui, dt);   /* events -> gestures -> animations */
app_update(ui);          /* mutate the retained tree        */
mui_layout(ui);          /* O(1) no-op unless dirty         */
mui_paint(ui);           /* O(1) no-op unless dirty         */
if (frame_begin(gpu)) {  /* vk_mobile                       */
    mui_render(ui);
    frame_end(gpu);
}
mui_end_frame(ui);
```

## Hard decisions (one line each)

1. No SDL3 — narrow `MuiPlatform` seam, GLFW + NativeActivity; commit-only IME in v1.
2. No stencil clipping — `DrawState` cannot express it; rounded clips are
   fragment-shader SDF masks in 48-byte push constants.
3. No inheritance — `static const MuiWidgetClass` tables + tree composition.
4. No per-frame allocation — fixed SoA pools, `mu_frame_allocator` ring,
   `FRAMES_IN_FLIGHT`-slot mapped GPU geometry ring.
5. No runtime CSS — styles are C struct tables + token themes.
6. Everything measured — `mui_stats()` + `vk_mobile` `frame_stats` in v1
   (0 steady-state layout passes, 0 paint rebuilds, 0 heap allocs/frame,
   0 Khronos Vulkan validation errors).
