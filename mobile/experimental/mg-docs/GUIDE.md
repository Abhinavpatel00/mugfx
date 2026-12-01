# Using `mg`

A practical guide to the API in `mg.h`. It assumes you know what a draw call and a render target
are, and nothing about Vulkan. Every signature here is copied from the header; every behavioural
claim is checked against `demo/mg.c`.

If you want the *why* behind a rule, the design document is `MOBILE_API_DESIGN.md`; if you want the
measurement behind it, `MOBILE_TALKS.md` and `MOBILE_API_RESEARCH_2.md`. This file is the one you
keep open while typing.

---

## 0. Read this before you write a line

`mg` is a **mobile-first API with a deliberately incomplete surface**. Some functions are declared in
`mg.h` and not yet implemented in `mg.c`. They are:

| Declared, not implemented | Use instead, today |
|---|---|
| `mg_upload()`, `mg_readback()` | pass `data` to `mg_texture()`; it uploads at creation |
| `mg_malloc()`, `mg_free()` | ordinary `malloc`, or let `mg_mesh()` copy for you |
| `mg_draw_indirect()` | `mg_draw()` — it is the measured-faster path on mobile anyway |
| `mg_destroy_tex/mat()` | they are freed by `mg_destroy()` (`mg_destroy_mesh()` **is** implemented) |
| `mg_dump()`, `mg_raw_device()`, `mg_raw_cmd()` | nothing; they are debug escapes |

Calling one is a **link error**, not a silent crash, because the backend is linked with
`-Wl,--no-undefined`. That is deliberate: the compiler tells you, not the device.

Streaming geometry, mip chains and per-texture-set samplers **are** implemented — see §7 and §6.

Two more limits that are real today:

- **`MgMeshDesc.indices_u32` is not honoured.** The backend binds the index buffer as `UINT16`.
  Pass `false`. (Drawn geometry with >65 535 vertices in one mesh needs splitting.)
- **Multi-attachment pipelines are not wired up.** A pass may declare up to 4 colour attachments, but
  the pipeline's blend state is built with `attachmentCount = 1`. Use one colour attachment.

Everything else below works.

---

## 1. The shape of the API

Three objects and a flat array:

```
MgDevice        the GPU, the arenas, the swapchain, every created object
  └─ MgFrame    one frame in flight: a pointer, valid only inside mg_frame()..mg_frame_end()
       └─ draws appended to a flat list, sorted at the end, recorded once
```

Nine handle types — `MgPass`, `MgPipe`, `MgTexSet`, `MgMesh`, `MgTex`, `MgState` — are generational
indices, not pointers:

```c
MgTexSet m = mg_texset(d, &desc);
if (!MG_OK(m)) { /* index == 0: creation failed */ }
```

Handles are **opaque**. Do not do arithmetic on `.index`, do not store them in a `uint32_t`, do not
assume they are dense. `MG_NONE(T)` is the null handle; the `MG_*_NONE` macros are the common ones.

The doctrine, in the order it will bite you:

1. **Nothing in a frame calls the driver per draw.** `mg_draw()` appends 24 bytes. Creating objects
   calls the driver; drawing does not.
2. **You declare, the frame disposes.** Passes, pipes and states are declared once at startup.
   A frame records draws into them.
3. **The frame sorts itself.** Submission order does not have to be correct order, except for draws
   you mark `MG_DRAW_ORDERED`.
4. **A pass is a promise about memory**, not a scope. Its `load`/`store` words decide whether the
   hardware touches a single byte of DRAM for that attachment.

---

## 2. Startup, in the order that works

```c
#include "mg.h"

MgDevice *d = mg_create(&(MgDesc){
    .name  = "myapp",        // also names the pipeline cache file
    .vsync = true,
    .frames_in_flight = MG_FRAMES_IN_FLIGHT,
    .arena_bytes = 32u << 20,   // vertex/index/constant pools
});
if (!d) return 1;            // mg_create has already logged why

// on APP_CMD_INIT_WINDOW, and again after every TERM_WINDOW/INIT_WINDOW pair:
mg_surface(d, app->window);   // ANativeWindow*; mg owns the swapchain

// ... declare passes, states, pipes, texture sets, meshes, textures ...
mg_warm(d, true);             // compile every pipeline now, not on frame 1
```

`mg_warm(d, blocking)` is the loading screen. It compiles every pipeline the declared
pass × state × pipe combinations can form, so the first frame does not spend 400 ms in the driver
while the splash screen is up. Call it after declaring objects and **after every surface
recreation** (the backend does the latter for you, but your own re-created objects need a second
call).

`mg_caps()` returns a struct to branch on once at setup. Nothing in the mandatory path needs any
field of it:

```c
MgCaps c = mg_caps(d);
LOGI("store_op_none=%d pre_rotate=%d astc=%d",
     c.store_op_none, c.pre_rotate, c.astc);
```

---

## 3. Passes: the one concept to get right

A pass is a set of attachments and the two words that decide their fate:

```c
MgPass scene = mg_pass(d, &(MgPassDesc){
    .name        = "scene",
    .color       = { { .fmt = MG_RGBA8, .load = MG_CLEAR, .store = MG_STORE_NONE } },
    .color_count = 1,
    .depth       = MG_D24S8,
    .depth_load  = MG_CLEAR,
    .depth_store = MG_STORE_NONE,   // never leaves tile memory
    .samples     = 4,
    .resolve     = true,            // resolved in-pass, never vkCmdResolveImage
    .subpass_count = 1,
});
```

### The load/store table

Pick a row per attachment. This is the highest-leverage decision in the whole API — on a tile-based
GPU it decides whether the tile is ever fetched or written.

| Situation | `load` | `store` |
|---|---|---|
| First use of a colour target this frame | `MG_CLEAR` | `MG_STORE` if a later pass reads it, else `MG_STORE_NONE` |
| Depth you only test against (most opaque geometry) | `MG_CLEAR` | `MG_STORE_NONE` |
| Depth carried over from an earlier pass | `MG_LOAD` | `MG_STORE_NONE` |
| Attachment nothing wrote to, contents must survive | `MG_LOAD` | `MG_STORE_READONLY` |
| The swapchain | `MG_DONT_CARE` | `MG_STORE` |

`MG_STORE_NONE` says *this tile is garbage, throw it away*. `MG_STORE_READONLY` says *nothing wrote
here, so there is nothing to write back, but do not invalidate the tile*. They are not synonyms; the
second becomes `VK_ATTACHMENT_STORE_OP_NONE` where the extension exists (check `caps.store_op_none`)
and falls back to `DONT_CARE` where it does not. Use it for a depth buffer that survives a pass you
only tested in.

### Rules the backend enforces, and why

- **A multisampled attachment is never stored.** Set `store = MG_STORE_NONE` on an MSAA colour
  attachment; only the resolve is stored. Storing 4× samples and then resolving costs 4× the
  bandwidth for nothing.
- **`MG_TEX_RENDER | MG_TEX_STORAGE` is fatal** at `mg_texture()`. Both flags are fine alone; together
  they cost AFBC on the whole surface, which is ~half the framebuffer bandwidth.
- **A packed `MG_D24S8` depth attachment is attached, cleared and invalidated as a unit.** There is no
  per-aspect API and there will not be one — that is how you end up losing the packed saving.

### Reading a pass's output

```c
MgTex scene_tex = mg_pass_output(d, scene);   // resolve target, or the colour attachment
```

That handle is the **only** way to read what a pass wrote, it is usable in any texture set, and it stays
valid across surface recreation. Calling it on a pass whose colour is `MG_SWAPCHAIN` is a fatal: that
pass has no readable output.

### Subpasses

`MgPassDesc.subpass` exists for inputs read from tile memory: `MgSubpass.inputs` lists the colour
attachments a subpass reads without a round trip.
For everything else, **use two passes, not two subpasses**. A second pass that reads the first
costs a round trip; a subpass costs nothing, but the routing is only implemented for the single-subpass
case today. If you need a fused chain, that is the place to extend the backend.

### MSAA

`samples = 4` plus `resolve = true` gives you 4× MSAA with in-pass resolve: the multisampled colour
and depth never leave tile memory (28 MB of traffic saved at 720p4×). The pipe must declare the same
`samples` and the same colour format as the pass, or `mg_warm` fails loudly.

---

## 4. Pipes and the shader ABI

```c
MgPipe pipe = mg_pipe(d, &(MgPipeDesc){
    .pass    = scene,                 // the pass it draws into, known up front
    .vs      = { spirv_scene_vert, sizeof spirv_scene_vert / 4 },
    .fs      = { spirv_scene_frag, sizeof spirv_scene_frag / 4 },
    .streams = 2,                     // positions + attribute stream
    .color   = { MG_RGBA8 }, .color_count = 1,
    .depth   = MG_D24S8, .samples = 4, .topology = MG_TRIANGLES,
});
```

`spirv` is compiled **words**, not a path. No file IO happens inside a frame.

The shader ABI is fixed. Every shader writes to these declarations, and `mg` fills them:

```glsl
// set 0, binding 0 — per-frame constants (camera, time, resolution). <= 256 bytes.
layout(set = 0, binding = 0) uniform Frame { mat4 viewproj; vec4 time; } fr;

// set 0, binding 1 — the param arena. This is where per-draw data lives.
layout(std430, set = 0, binding = 1) readonly buffer Params { vec4 p[]; };

// set 1, binding 0 — the texture set: exactly 4 samplers, immutable.
layout(set = 1, binding = 0) uniform sampler2D u_tex[4];

// 8 bytes of push, filled per draw by the backend
layout(push_constant) uniform Push { uint const_off; uint flags; } pc;
```

Three consequences worth internalising:

- **`pc.flags` is the state index.** The backend writes `MgPush{ .const_off, .flags = state_index }`.
  Use it to branch cheaply in the shader (alpha-test on/off, shading variant) without a new pipe.
- **`pc.const_off` is a byte offset into `Params`; index it with `>> 4`**, because a slot is 16 bytes:

  ```glsl
  uint b = pc.const_off >> 4;
  vec4 x = p[b + 0];
  vec4 c = p[b + 1];
  ```
- **Geometry offsets are not in the push.** `firstIndex` and `vertexOffset` are draw-command arguments
  the hardware adds itself. This is why 8 bytes is enough — the push carries an index, not data.

### `streams`

| value | what the pipe fetches | vertex shader inputs |
|---|---|---|
| `0` | nothing — generate from `gl_VertexIndex` | none |
| `1` | positions only | `layout(location = 0) in vec3 in_pos;` |
| `2` | positions + attribute stream | plus `layout(location = 1) in vec2 in_uv;` |

Use `0` for fullscreen passes. The demo's composite vertex shader is the canonical form:

```glsl
void main() {
    vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
```

### `pull` — do not use it unless you have to

`MgPipeDesc.pull` switches the pipe from fixed-function vertex fetch to pulling vertices through the
storage buffer. It exists for geometry the CPU cannot describe (GPU-compacted output, procedural
meshes) and for nothing else. Both mobile vendors execute the vertex shader more than once per frame,
so pulling multiplies the cost of the fetch you were handed for free. If you think you need it, read
§5.5 of the design document first and bring a measurement.

---

## 5. States: a closed set of 16

```c
MgState opaque = mg_state(d, &(MgStateDesc){
    .blend = MG_BLEND_NONE, .depth = MG_DEPTH_READ_WRITE,
    .cmp = MG_CMP_LESS, .cull = MG_CULL_NONE, .write_mask = 0xf });
MgState alpha = mg_state(d, &(MgStateDesc){
    .blend = MG_BLEND_ALPHA, .depth = MG_DEPTH_READ,
    .cmp = MG_CMP_LESS, .cull = MG_CULL_NONE, .write_mask = 0xf });
```

`MG_MAX_STATES` is 16 and it is a hard limit. Declare the distinct combinations your game actually
uses at startup, give each a name in your code, and never build one at runtime. The state index is
part of the draw record and of the sort key, so it must be a small closed set — that is what lets
`mg_warm` compile every pipeline up front and lets the sort group by it.

Blend modes, exactly as implemented:

| `MgBlend` | Colour result |
|---|---|
| `MG_BLEND_NONE` | `src` |
| `MG_BLEND_ALPHA` | `src*a + dst*(1-a)` — straight alpha, the usual choice |
| `MG_BLEND_PREMUL` | `src + dst*(1-a)` — textures already premultiplied |
| `MG_BLEND_ADD` | `src + dst` — additive |
| `MG_BLEND_MUL` | `src*dst` — multiplicative |

Depth modes:

| `MgDepth` | Meaning |
|---|---|
| `MG_DEPTH_NONE` | no depth attachment work |
| `MG_DEPTH_READ` | test, no write — what blended geometry wants |
| `MG_DEPTH_READ_WRITE` | test and write — opaque |
| `MG_DEPTH_EQUAL` | the sky / decal case: no write, no clear |

`write_mask` is RGBA bits; `0` means all four (it is normalised for you).

---

## 6. Textures and texture sets

```c
MgTex tex = mg_texture(d, &(MgTexDesc){
    .width = 128, .height = 128, .layers = 1, .mips = 1,
    .format = MG_RGBA8, .flags = 0,
}, pixels, sizeof(uint32_t) * 128 * 128);      // data is copied at creation
```

`mips` = **0** builds the full chain at creation (a blit per level, once, behind your
loading screen), 1 means none, N means N levels. The built-in samplers read every level a
texture has, so a mipmapped texture minifies correctly with no sampler setup. Need something
else — repeat wrap, anisotropy, a LOD bias? `mg_sampler()` returns an index to put in
`MgTexSetDesc.samplers[]`:

```c
uint8_t aniso = mg_sampler(d, &(MgSamplerDesc){
    .filter = MG_ANISO_4, .wrap = MG_WRAP_REPEAT, .max_lod = 0.0f });
MgTexSet mat = mg_texset(d, &(MgTexSetDesc){ .tex = { atlas }, .samplers = { aniso }, .slots = 1 });
```

Indices 0 (linear/clamp) and 1 (point/clamp) exist before you ask. A comparison sampler is
rejected: the 4-slot texture-set ABI has no shadow descriptor layout.

**A texture set is up to 4 textures plus 4 samplers. There is no "material" type in this API**, and
that is deliberate: the word means an artist's texture stack to one person, a shader plus parameters to
another, and a blend mode plus tint to a third. A type carrying that word would promise all three and
deliver one. The three things people fold into it are separate here — the shader pair is `MgPipe`, the
blend/depth/cull behaviour is `MgState`, the parameter values are the `mg_const()` ring, and the
textures are `MgTexSet`. An engine that wants a `Material` builds one from those four; that definition
is then the engine's, and honest.

What the type covers, and nothing more: there is no bindless, no
descriptor indexing, no unbounded array, because none of that is in the Android Baseline profiles and
because an indexed descriptor is a dependent load in the shader.

```c
MgTexSet mat = mg_texset(d, &(MgTexSetDesc){
    .tex    = { tex, MG_TEX_NONE, MG_TEX_NONE, MG_TEX_NONE },
    .slots  = 1,
});
```

Every texture set's set 1 is `sampler2D u_tex[4]` of that size, always. An empty slot binds a 1×1 white
texture, so `u_tex[3]` is always safe to sample — you never need a null-texture branch.

Flags that matter:

| flag | effect |
|---|---|
| `MG_TEX_RENDER` | also usable as an attachment |
| `MG_TEX_SRGB` | sample with sRGB decode |
| `MG_TEX_ARRAY` | a texture-set slot may be a 2D array |
| `MG_TEX_STORAGE` | raster storage image — **never with `MG_TEX_RENDER`** |

Formats: `MG_RGBA8`, `MG_RGBA8_SRGB`, `MG_BGRA8`, `MG_R8`, `MG_R8G8`, `MG_RGBA8_SNORM`,
`MG_R11G11B10`, `MG_RGBA16F`, `MG_R16F`, `MG_R32F`, `MG_RGB10A2`, `MG_A2B10G10R10`, `MG_D16`,
`MG_D24S8`, `MG_D32F`, `MG_ASTC_4x4`, `MG_ASTC_6x6`, `MG_ETC2_RGB`, `MG_ETC2_RGBA`, and
`MG_SWAPCHAIN` (pass attachments only).

---

## 7. Meshes

A mesh is two ranges in two arenas, not a set of buffers:

```c
MgMesh m = mg_mesh(d, &(MgMeshDesc){
    .positions        = pos,      // R32G32B32, 12 B/vertex
    .vertex_count     = 4,
    .attributes       = uv,       // its own stream, its own stride
    .attribute_stride = 8,
    .indices          = idx,      // uint16, local to this mesh
    .index_count      = 6,
    .indices_u32      = false,    // must be false today
});
```

`mg_mesh()` **copies immediately** into the device arenas. You can `free()` your arrays the moment it
returns. There is no per-draw vertex buffer bind: one arena is bound once per pass, and each mesh
carries its own `vertexOffset` and `firstIndex`.

Positions and attributes are **separate streams, always**. The tiler reads only positions during
binning; interleaving them doubles its read traffic for nothing.

Passing `positions = NULL` names an existing index range without uploading anything — that is how the
fullscreen triangle is declared:

```c
MgMesh fullscreen = mg_mesh(d, &(MgMeshDesc){ .positions = NULL, .indices_u32 = false,
                                              .index_count = 3 });
```

Arenas are sized by `MgDesc.arena_bytes`, split three-eighths positions, three-eighths
attributes, one quarter indices.

### Streaming geometry

`mg_mesh()` copies once and never again — right for terrain that never changes, wrong for a
voxel world where a section is re-meshed as the player moves. For that:

```c
// each frame, outside any pass
mg_mesh_update(f, chunk_mesh, &(MgMeshDesc){ .positions = pos, .vertex_count = n,
                                             .attributes = attr, .attribute_stride = 8,
                                             .indices = idx, .index_count = m });
mg_destroy_mesh(d, chunk_mesh);      // when the chunk leaves the world
uint32_t fv, fi;
mg_mesh_reserve(d, &fv, &fi);        // budget before you hit the wall
```

Three things worth knowing:

- **The old range is not overwritten.** A frame still in flight may be reading it, so the
  update takes a fresh range and the old one retires once `MG_FRAMES_IN_FLIGHT` frames have
  completed. That is what makes it safe with no staging buffer and no stall.
- **A destroyed mesh's slot is reused**, with a bumped generation, so a stale handle is
  detected rather than silently drawing a different mesh. A voxel world therefore does not
  exhaust `MG_MAX_MESHES` over a session.
- **`mg_mesh_update` returns `false`** if the arena is full — it is the one creation-time
  call that can fail at runtime, and you may want to drop a distant chunk rather than die.

---

## 8. Recording a frame

```c
MgFrame *f;
if (!mg_frame(d, &f)) return;      // surface is gone; the backend already reset it

mg_frame_const(f, &camera, sizeof camera);      // <= 256 B, once per frame

mg_pass_begin(f, scene);
for (uint32_t i = 0; i < n; i++) {
    uint32_t off = mg_const(f, &params[i], 16);  // 16-byte aligned slot in the ring
    mg_draw(f, &(MgDrawDesc){
        .pipe = pipe, .texset = mat, .mesh = mesh[i], .state = state,
        .params = off, .instances = 1,
    });
}
mg_pass_end(f);

mg_pass_begin(f, post);
mg_draw(f, &(MgDrawDesc){ .pipe = pipe_post, .texset = mat_post,
                          .mesh = fullscreen, .state = st_post,
                          .params = mg_const(f, &post_params, 16) });
mg_pass_end(f);

mg_frame_end(d, f);                 // sort, record, submit once, present once
```

What each call actually does:

| call | cost |
|---|---|
| `mg_frame` | waits the fence for this frame slot, acquires, begins one command buffer, rewinds `MG_MEM_FRAME` and the param ring |
| `mg_pass_begin/end` | bookkeeping only — records a draw range, touches no Vulkan |
| `mg_const` | a 16-byte `memcpy` into a mapped ring; returns the byte offset |
| `mg_draw` | appends 24 bytes; **never** calls the driver |
| `mg_frame_end` | sorts each pass range, records the command buffer, one `vkQueueSubmit`, one present |

If `mg_frame` returns `false`, just return from your frame function. The surface was lost or
out of date and the backend has already rebuilt it; the next frame will succeed.

### Ordering: two contracts in one frame

By default draws are reordered — sorted by `(pipe, texture set, state)` so that state changes collapse
into a handful of binds. That is correct for opaque geometry, which is order-independent.

It is **wrong** for a painter's-algorithm stack of translucent quads, where order is meaning. For
those, mark the draw:

```c
mg_draw(f, &(MgDrawDesc){ ..., .flags = MG_DRAW_ORDERED });
```

Ordered draws keep submission order, coalesce with each other, and are placed after everything
order-independent. The demo does both in one pass: opaque quads submitted backwards (sorted right),
translucent ones submitted back to front (pinned).

The rule of thumb:

- **opaque geometry** — let it sort
- **blended geometry and all UI** — `MG_DRAW_ORDERED`, submitted in the order you want it drawn

And the consequence: **do not sort your own translucent geometry by state to "help" the API.** Submit
it in draw order and mark it.

---

## 9. Recipes

### 9.1 MSAA → resolve → composite

Two passes. The scene pass never stores its multisampled colour or its depth; the composite pass
samples the resolve.

```c
MgPass scene = mg_pass(d, &(MgPassDesc){
    .color = { { .fmt = MG_RGBA8, .load = MG_CLEAR, .store = MG_STORE_NONE } },
    .color_count = 1, .depth = MG_D24S8,
    .depth_load = MG_CLEAR, .depth_store = MG_STORE_NONE,
    .samples = 4, .resolve = true, .subpass_count = 1,
});
MgPass post = mg_pass(d, &(MgPassDesc){
    .color = { { .fmt = MG_SWAPCHAIN, .load = MG_DONT_CARE, .store = MG_STORE } },
    .color_count = 1, .depth = MG_FMT_NONE, .subpass_count = 1,
});
MgTex scene_tex = mg_pass_output(d, scene);
MgTexSet post_mat  = mg_texset(d, &(MgTexSetDesc){ .tex = { scene_tex }, .slots = 1 });
```

The composite pipe draws one fullscreen triangle with `streams = 0`. Never `vkCmdBlitImage` an
upscale, never clear in-pass, never resolve as a separate pass — each of those is a round trip to
memory that this shape avoids.

### 9.2 UI on top of the 3D, in the same pass

Do not add a second pass that reads the first 1:1. Draw the UI into the scene pass, after the
geometry, with ordered draws:

```c
mg_pass_begin(f, scene);
    /* ... opaque, sorted ... */
    /* ... blended 3D, MG_DRAW_ORDERED, back to front ... */

    /* UI: painted in submission order, last, same pass, same tile */
    for (uint32_t i = 0; i < n_widgets; i++)
        mg_draw(f, &(MgDrawDesc){ .pipe = pipe_ui, .texset = mat_ui[i],
                                  .mesh = quad, .state = st_ui,
                                  .params = mg_const(f, &widgets[i], 16),
                                  .flags = MG_DRAW_ORDERED });
mg_pass_end(f);
```

One pass, one tile, zero readback.

### 9.3 Pre-rotation

The swapchain is created with `preTransform = IDENTITY` whenever the surface allows it, so the display
processor never rotates a finished frame. You rotate the geometry instead, for free:

```c
const uint32_t rot = mg_display_rotation(d);   // 0, 90, 180 or 270
float c  = (rot == 180) ? -1.f : (rot == 90 || rot == 270) ? 0.f : 1.f;
float sn = (rot == 90) ? 1.f : (rot == 270) ? -1.f : 0.f;
// pre-multiply the display rotation into the projection's 2×2 part:
camera.viewproj[0] = c; camera.viewproj[1] = sn;
camera.viewproj[4] = sn; camera.viewproj[5] = -c;
```

`rot` is 0 on a device whose window orientation matches its panel — which is most phones in portrait.
It becomes 90/270 when it does not, and that is exactly the case that would otherwise cost a
full-screen GPU pass in SurfaceFlinger every frame.

### 9.4 An ordered overlay that must survive a state change

Two overlapping panels with *different* states, where the lower one must stay under the upper one:
mark both `MG_DRAW_ORDERED`. Their state difference will not pull them apart.

---

## 10. Frame lifecycle on Android

```c
case APP_CMD_INIT_WINDOW:
    if (app->window) mg_surface(s->d, app->window);   // creates the swapchain
    break;
case APP_CMD_TERM_WINDOW:
    mg_surface_lost(s->d);                            // window is already gone
    break;
```

`mg_surface()` is the only place a window is ever mentioned. Call it on every `INIT_WINDOW` —
those arrive at arbitrary times, and after a `TERM_WINDOW` the old surface is invalid.

The render loop gets `mg_frame()` returning `false` when the surface is not ready. That is not an
error; return and try next time.

`mg_resize(d, w, h)` is optional: the backend recreates the swapchain on `VK_ERROR_OUT_OF_DATE_KHR`
and `VK_SUBOPTIMAL_KHR` by itself. Pass `0, 0` to mean "follow the surface".

---

## 11. Measuring

```c
const MgStats *st = mg_stats(d);
LOGI("draws=%u passes=%u pipe_binds=%u texset_binds=%u sort=%uus cmd=%lluB cpu=%.2fms gpu=%.2fms",
     st->draws, st->passes, st->pipe_binds, st->texset_binds, st->sort_us,
     (unsigned long long)st->cmd_bytes, st->cpu_ms, st->gpu_ms);
```

The numbers that tell you whether the API is doing its job:

| field | healthy | if it is not |
|---|---|---|
| `pipe_binds` | single digits per pass | your pipes are fragmented; fewer, fatter pipes |
| `texset_binds` | tens, not thousands | texture sets are not coalescing; reorder creation or share |
| `push_count` | equals `draws` | it always will — 8 B per draw is the floor |
| `sort_us` | tens of µs at 10 k draws | you are sorting more records than you draw |
| `arena_used` | well under the ring | params per draw exceed 16 B×slots |

`mg_dump(d, "/data/local/tmp/frame.json")` is declared but not implemented; the stats are the
measurement surface today.

Debugging a crash: the backend and the demo tag logcat with `mg` and `mg-demo`. If `libmobile.so
loaded` is missing, the library never loaded (packaging). If `mg_fatal` logged, the message names the
call and the Vulkan result. Otherwise:

```sh
adb logcat -d -s mg mg-demo DEBUG libc > log.txt
ndk-stack -sym libmobile-arm64-v8a.so -dump log.txt
```

---

## 12. The performance rules, as a checklist

Do these and you are inside the measured envelope. Each one has a source in `MOBILE_TALKS.md` or
`MOBILE_API_RESEARCH_2.md`; none is folklore.

**Passes**

- [ ] `MG_CLEAR` or `MG_DONT_CARE` on load — never `MG_LOAD` unless the algorithm needs the old
      contents (measured: −36 % external read bytes on Roblox)
- [ ] `MG_STORE_NONE` on anything transient — never `MG_STORE` on an MSAA attachment (−62 % write bytes)
- [ ] `MG_STORE_READONLY` on a depth buffer you only tested
- [ ] one pass that does 3D *and* UI, not two
- [ ] no in-pass clear, no shader-clear, no blit-upscale, no separate resolve pass

**Draws**

- [ ] draws per frame in the thousands are fine; keep them on the order-independent side of the sort
- [ ] blended and UI geometry marked `MG_DRAW_ORDERED`
- [ ] parametric variation in the 16-byte param slot, not in a new pipe or a new state
- [ ] instance where the mesh is genuinely repeated: `instances > 1`, not N draws

**Geometry**

- [ ] positions and attributes in separate streams
- [ ] `pull = false` — always, unless you have a measurement that beats the exit criterion in §5.5
- [ ] a single pass under ~2 M vertices (Mali's post-transform memory is ~180 MB; overflow is a
      `DEVICE_LOST`, not a warning)

**Everything else**

- [ ] `mg_warm(d, true)` behind the loading screen
- [ ] `MG_MAX_STATES` used as a budget: 16 named states, declared at startup
- [ ] benchmark against a **sustained** clock (`adb shell` lock the GPU), for 30 minutes, not 30 seconds

---

## 13. Common mistakes

| Symptom | Cause |
|---|---|
| `mg_draw outside a pass` | `mg_draw` between `mg_pass_end` and the next `mg_pass_begin` |
| `a frame with no passes` | `mg_frame_end` with nothing recorded |
| `this pass writes to the swapchain: it has no readable output` | `mg_pass_output` on the composite pass |
| `MG_TEX_RENDER\|MG_TEX_STORAGE: ...` | you asked for a render target that is also a storage image |
| `const ring exhausted` | more than 1024 slots of 16 B in one frame; consolidate params |
| `vertex arena full` | raise `MgDesc.arena_bytes` |
| translucent geometry in the wrong order | it was not marked `MG_DRAW_ORDERED` |
| `mg_mesh_update: stale or foreign mesh handle` | the mesh was destroyed and its slot reused |
| geometry flickers while streaming | you re-used the *old* range; let the API allocate |
| nothing on screen, no crash | check the 12 `step N/12` lines in logcat, then `ndk-stack` |
| frame time 3× a desktop port | an `MG_LOAD`/`MG_STORE` pair is pulling a tile through DRAM |

---

## 14. Building against it

The library is two C files and no dependencies beyond the NDK:

```sh
mg.h            the whole public API — includes no Vulkan
demo/mg.c       the backend: the only file that knows what a descriptor set is
mg_draw.c       the collector: sort + coalesce, testable with -DMG_TEST
demo/shaders/   gen_spirv.sh turns GLSL into spirv.h (uint32_t arrays)
```

Compile the backend at `-std=c11 -O2 -Wall -Wextra -Werror`, link with `-Wl,--no-undefined`. That
last flag is not decoration: it is what turns "a function you called was never implemented" into a
build error instead of a `dlopen` failure on the device.

APK, without Gradle — the full script is `demo/build_apk.sh`, and `demo/README.md` documents each
step, the signing key and the packaging invariants (`.so` must be *stored* and 16 KB page-aligned for
`extractNativeLibs="false"`).

```sh
cd demo && sh build_apk.sh
adb install -r mg-demo.apk
adb logcat -c && adb logcat -d -s mg mg-demo | head -20
```

Read `demo/mobile_main.c` next. It is a complete application in ~500 lines and it exercises every part
of this guide: two passes, MSAA with resolve, 3 072 meshes from one arena, an 8-byte push per draw,
both ordering contracts, live `MgStats`, and the Android lifecycle done the way Android delivers it.
