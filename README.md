# mugfx

`mugfx` is a small C Vulkan rendering library with two backends:

| Target | Directory | What it is | Build |
|--------|-----------|------------|-------|
| **desktop** | `desktop/` | A Vulkan 1.3 layer (`vk.h`/`vk.c`) with an X11/Wayland GLFW platform layer and a toon demo. | `make` → `./desktop/toon` |
| **mobile** | `mobile/` | `vk_mobile`, a mobile-first Vulkan API (`vk_mobile.h`/`vk_mobile.c`) plus regression tests. | `make TARGET=mobile` → `mobile/libvk_mobile.a` |
| **UI toolkit** | `mui/` | Optional retained-mode UI toolkit built on `vk_mobile`, with a gallery example and tests. | `make -C mui` |
| **example** | `desktop/main.c`, `mui/examples/` | The only demos kept in this repository. | see above |

Applications are separate repositories. This repo does not ship an Android APK,
an app launcher, or app-specific assets. Little Garden is the reference launcher
and consumes `mugfx` as a submodule.

## Build what you need

Initialize the vendored submodule first:

```sh
git submodule update --init --recursive
```

### Desktop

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
`mu_lib`'s arena headers in `mu_lib`, both vendored here. See
`mobile/API_GUIDE.md` for the end-to-end Android usage guide, and
`mobile/README.md` / `mobile/VK_MOBILE_BACKEND.md` for the API, build details,
validation coverage and limitations.

### mui

```sh
make -C mui            # libmui.a + gallery
make -C mui test       # subsystem and Vulkan validation suites
make -C mui syntax     # headers and all translation units with -Werror
```

## Use it from another project

Add `mugfx` as a submodule and point the compiler at the headers:

```sh
git submodule add https://github.com/Abhinavpatel00/mugfx.git mugfx
git submodule update --init --recursive
```

For the mobile backend, compile and link the library:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror \
  -I mugfx/mobile \
  -I mugfx/desktop/external/vulkan/include \
  -I mugfx/mu_lib \
  your_app.c mugfx/mobile/vk_mobile.c mugfx/mobile/pass_cache.c \
  -lvulkan -lm
```

Or build `mugfx/mobile/libvk_mobile.a` once and link it. For the desktop
backend, include `desktop/vk.h` and compile `desktop/vk.c` with a
`platform.h` implementation, or use `desktop/platform.c` with GLFW.

## Layout

```
desktop/   vk.h/vk.c, platform.c, the toon example, shaders, tests
mobile/    vk_mobile.h/vk_mobile.c, pass_cache.c, tests, bench, docs
mui/       optional retained-mode UI toolkit, gallery example, tests
```

Vendored build-time dependencies stay under `desktop/external/` and
`mobile/external/`; `mu_lib` is a git submodule.

## Notes

- The old `mg` API and its demo were removed; `vk_mobile` is the supported
  mobile API. `mg` design documents are preserved under
  `mobile/experimental/mg-docs/` for reference only.
- `mobile/experimental/` holds earlier, non-shipped work (`mu` API, standalone
  barrier/tracker helpers). It is not part of the library build.
- `AGENTS.md` (repository root) and `desktop/AGENTS.md` describe the C style
  rules used throughout.
# latextemp
# latextemp
# latextemp
