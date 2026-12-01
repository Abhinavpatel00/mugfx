# Can `mg` build Minecraft?

**Short answer: yes — and as of the current revision the two blockers below are closed.** A
phone-sized Minecraft-like is a better fit for this API than most games are; it is now buildable,
which it was not when this document was first written.

> **Status update.** Gaps 1 and 2 are implemented and in the shipped APK:
> `mg_mesh_update()` / `mg_destroy_mesh()` / `mg_mesh_reserve()` with a deferred-free arena
> allocator (`mg_pool.h`, proven by `mg_pool_test.c` on the host), and mip chains plus real
> per-material samplers (`mg_sampler()`, `maxLod`, anisotropy, repeat/mirror wrap).
> What follows is kept as the argument that justified the work, with the gaps annotated.

Below: what fits (with the code that proves it), the three gaps, the budget arithmetic, and what it
would take. Written against `demo/mg.c` as it stands.

---

## 1. What fits — and it fits unusually well

Minecraft's renderer is, structurally, a chunk loop:

> for each visible section: bind its vertex range, bind the terrain material, push its origin, draw.

That is `mg`'s draw model exactly. Not "close to" — the same shape. One arena bound per pass, a
`vertexOffset` per draw, one material, one push. Voxel terrain is the workload this API was drawn
around without me noticing it while writing it.

| Minecraft needs | `mg` has | Verdict |
|---|---|---|
| One draw per chunk section, one bound VBO region | one vertex arena bound once per pass, `firstIndex`/`vertexOffset` per draw-command | **exact match** |
| Block atlas + lightmap = 2 textures | material = 4 texture slots, empty slots bind white | **exact match** (and 2 spare for overlay/fog) |
| Render layers: opaque, cutout, translucent, water, entity, hand, UI | 16 states, part of the sort key, pre-warmed at startup | **fits** (7 needed) |
| Opaque first, then cutout, then translucent back-to-front | sort by state for opaque; `MG_DRAW_ORDERED` for the translucent stack | **exact match** |
| Per-chunk origin, light level, animation phase | 16-byte param slot per draw | **exact match** — origin (3 floats) + light (1 float) is precisely 16 B |
| Depth test/write, cull, alpha blend | `MgStateDesc` (blend, depth, cmp, cull, write_mask) | **fits** |
| Cutout (leaves, grass, vines) | no fixed-function alpha-test flag — *use `discard` in the fragment shader* | **workaround is free** |
| Distant terrain on a tiler | front-to-back opaque + hidden-surface removal | **favourable** — a tiler eats this |
| CPU meshing | no compute; mesher belongs on the CPU anyway | **correct by design** |

The one that makes me confident: **the two-texture material**. Minecraft uses an atlas and a lightmap
and essentially nothing else. An API that says "a material is 4 textures, no bindless, no arrays" was
criticised as austere for a general engine; for a voxel game it is exactly the right size, with two
slots spare.

---

## 2. The three gaps

### Gap 1 — geometry cannot be streamed (**closed**)

`mg_mesh()` **copies once, at creation, into a fixed arena, and never again.** In the backend:

- there is no upload path for meshes: `mg_upload()` is declared in `mg.h` and **not implemented**;
- there is no free path: `mg_destroy_mesh()` is declared and **not implemented**;
- there is no CPU-writable mapping for arenas: `mg_malloc()` is declared and **not implemented**;
- `mg_mesh()` only appends (`d->pos_verts += desc->vertex_count`), so the arena is monotonic.

A voxel world is the opposite of this: walk eight blocks and several sections must be re-meshed and
re-uploaded, every second, forever. Under the current backend you would hit `"vertex arena full"`
after a few hundred chunk generations, as a fatal, and there is no API to recycle a byte.

This is the one honest "no". Not because the GPU can't do it — because the API has no way to say
"replace this mesh's vertices".

**What it became:** `mg_mesh_update(f, mesh, desc)` re-uploads geometry, `mg_destroy_mesh(d, mesh)`
releases the ranges and the handle slot, and `mg_mesh_reserve()` reports the headroom left.

The design that made it cheap: the arena is **one coherent mapping**, so no staging buffer and no
barrier are needed — provided a range is never written while a submission might still read it.
That is exactly what deferred frees give you. `pool_defer()` tags a range with the frame serial;
`pool_retire()` hands it back once `MG_FRAMES_IN_FLIGHT` frames have completed. An update therefore
consumes a *fresh* range and retires the old one, which is why growth, shrink and same-size all take
one path.

The allocator is `mg_pool.h`, deliberately Vulkan-free so it can be tested on the host:
`mg_pool_test.c` runs 200 000 randomized alloc/free operations and asserts, every third operation,
that `free + pending + live == capacity`, that no two live spans overlap, that nothing is allocated
past the cap, and that the pool coalesces back to a single span covering `[0, top)` afterwards.
That test found two real defects while it was being written (a full free list dropping a span, and a
refused defer leaking one), both now fixed and covered.

### Gap 2 — no mipmaps, and no mip sampling either (**closed**)

`MgTexDesc.mips` must be 1, and the samplers are created with `maxLod = 0.0f`:

```c
VkSamplerCreateInfo sci = { ..., .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                            .maxLod = 0.0f };
```

So a block atlas minified at distance will alias and shimmer. Bedrock uses mips and anisotropic
filtering for exactly this reason; without it, distant terrain crawls and looks several years older
than it should. Also note the samplers are **two** — point and linear, chosen by one bit
(`m->samplers[i] & 1`) — so `MgSamplerDesc`'s filter/wrap/aniso is not yet wired up, and wrap is
clamped, not repeated.

**What it became:** `MgTexDesc.mips = 0` builds the full chain at creation (a blit per level, one
shot, behind the loading screen); `N` asks for N levels. The built-in samplers now use
`maxLod = VK_LOD_CLAMP_NONE`, which is safe on a texture with no chain because the LOD clamps to the
levels that exist — so a mipmapped texture minifies correctly with no setup at all.

Samplers became real: `mg_sampler()` creates one and returns an index for `MgTexSetDesc.samplers[]`,
with filter (including 2×/4× anisotropy, feature-gated), wrap (repeat/clamp/mirror) and an explicit
`max_lod`. `samplerAnisotropy` is now enabled at device creation when the hardware offers it —
without that, an anisotropic sampler is undefined behaviour. Comparison samplers are refused with a
fatal, because the 4-slot material ABI has no shadow descriptor layout.

### Gap 3 — no depth-texture sampling

`mg_pass_output()` returns the colour resolve. There is no way to sample a depth attachment, so a
shadow map must be packed into an `MG_RGBA8` colour target (depth in a channel) — which is the classic
pre-depth-texture trick and works fine. Shadows are therefore *possible but manual*, and shadow
quality will be limited to whatever you can encode in 8 bits + a bias.

**Verdict: not a blocker.** Packed depth, one extra pass, done.

---

## 3. The budget, with numbers

Take a Bedrock-like phone configuration: 16×16 columns, per-section draws, per-face meshing at ~4 000
vertices per visible section.

| Resource | Limit in `mg` | What it buys |
|---|---|---|
| Vertices per pass | ~2 M (Mali post-transform memory, ~180 MB, else `DEVICE_LOST`) | **render distance 6** at ~4 k verts/section ≈ 1.4 M; **RD 8 needs greedy meshing** to stay under |
| Indices per mesh | 65 535 (backend binds `UINT16`, always — `indices_u32` is accepted and ignored) | fine for a section; never for a whole column |
| **Draws with per-draw data** | **1 024 param slots of 16 B per frame** | RD 6–8 with per-section draws (~350–600 sections) plus mobs, particles and UI fits; **RD 12 (~1 700 sections) does not** |
| Total draws per frame | `MG_MAX_DRAWS` = 16 384 | not the binding limit — the param ring is |
| Meshes | 4 096 handles | ~600 resident sections fits; a whole world does not |
| Vertex arena | `MgDesc.arena_bytes`, one allocation | ~55 MB for 600 sections (12 B pos + 8 B attr); allocate 64 MB |
| Materials | 1 024 | 6–10 needed |
| States | **16** | 7 needed — comfortable, and the limit is a feature (all pre-warmed) |

Two of those deserve emphasis because they are not the limits people expect:

- **The 1 024-slot param ring is the real draw ceiling**, not the 16 384 draw records. Every chunk
  draw wants its own origin, so every chunk draw wants its own slot. That is a design consequence
  worth knowing before you pick a render distance.
- **The vertex budget, not the draw budget, decides RD.** Which is the same conclusion Arm's
  "keep a pass under ~2 M vertices" guidance gives, arrived at from the other direction.

Also: render in **camera-relative** space. Frame constants are floats; a world at x = 30 000 000
loses millimetre precision. Subtract the camera on the CPU and push the small offset — standard, and
`mg`'s float-only constant block makes it mandatory rather than optional.

---

## 4. What is legitimately easy, via shaders

Things that look like missing fixed-function state but aren't:

**Cutout rendering.** No alpha-test flag exists, and none is needed:

```glsl
vec4 c = texture(u_tex[0], v_uv);
if (c.a < 0.5) discard;      // leaves, grass, vines, iron bars
```
One pipe, one line, and it is what every modern engine does anyway.

**Skinned mobs.** There are no per-frame vertex uploads and no instanced vertex streams
(`inputRate` is `VERTEX` for both bindings), so animated geometry cannot be fed the usual way. This is
the one place where `MgPipeDesc.pull = true` is genuinely justified: positions live in the param
arena as a storage buffer, the vertex shader fetches and skips skinning for rigid mobs. The design
document's rule is "pull only for geometry the CPU cannot describe" — a GPU-skinned mob is exactly
that. It is not a violation of the doctrine; it is the case the doctrine reserved.

**Sun/moon, weather, fog, hand bob.** Frame constants and a param slot. Free.

---

## 5. So what would it take?

Three additions, in dependency order, all of them already declared in `mg.h`:

| # | Addition | Blocks | Effort |
|---|---|---|---|
| 1 | Streaming arena: `mg_mesh_update()`, `mg_destroy_mesh()`, free list | everything — this is the game | **done** |
| 2 | Mips: full chain at creation, `maxLod`, real sampler objects | terrain at distance, all text | **done** |
| 3 | Packed-depth shadow pass (uses existing passes, no API change) | optional | your shader |

With 1 and 2 done, the honest scope of "Minecraft on `mg`" is: **a Bedrock-class voxel sandbox at
render distance 6–8 on a phone**, which is what Bedrock itself ships at on phones. Not a compromise
version — the same envelope, from a smaller API. What has *not* been done is a device run: the
allocator is proven on the host, the library builds and packages and passes its dlopen audit, but no
chunk has been meshed on a phone yet. That is the next step, and §6 is the spike that does it.

What would still be *worse* than Bedrock, specifically:

- **No mip/aniso quality parity** until #2 lands, and even then aniso is a stretch with the current
  sampler surface.
- **No instanced entity rendering** — instanced input is absent, so 1 000 mobs is 1 000 draws. Bedrock
  batches better. Hundreds of mobs is fine.
- **No compute** — no GPU meshing, no GPU light propagation, no voxel ray tracing. Bedrock doesn't do
  those either on phones, so this is parity, not a deficit; but any ambition beyond Bedrock's mobile
  renderer stops here.
- **No text/UI layer** — building the inventory and crafting screens means building an atlas and a
  mip chain first (gap 2), plus your own layout code.

---

## 6. If you want to test the answer

A weekend-sized spike that settles it, in the order that de-risks most per hour:

1. **One 16×16×16 section**, greedy-meshed, one atlas generated in C, one pipe, `streams = 2`. It
   should look like Minecraft. This is `demo/mobile_main.c` with different geometry.
2. **A 5×5 chunk grid** (25 sections, 25 draws, 25 param slots) with a free camera. Confirms the draw
   model and shows the param-ring arithmetic.
3. **Re-mesh one section on a timer** — the demo now does exactly this, one mesh per frame, and
   logs `remesh N | free A v B i` so you can watch the allocator recycle instead of exhausting.
4. Run it for an hour with a moving camera and watch the free counts stay flat. If they trend down,
   something is deferring without retiring.

Steps 1–3 are maybe 300 lines and one device session. Step 4 is the actual work, and after it the
question stops being "is `mg` capable" and becomes "how far is the render distance".

---

## 7. The one-line answer

> The API's *shape* is an excellent fit for a voxel game — arguably its best fit of any genre — and
> its *lifetime model* (geometry created once, never touched) is the exact opposite of what a voxel
> world needs. That is one subsystem, already declared in the header, standing between "no" and "a
> phone-sized Minecraft".
