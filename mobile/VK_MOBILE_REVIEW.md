> **Status: this review is now historical.** The user preferred the `vk_mobile.h` design, and `mu.h` was
> rewritten to match it. Two corrections to what follows, made after re-reading `begin_pass`:
> (a) `MuPassDesc`/`PassDesc` is passed to `begin_pass` **at the call site every frame**, so it is not a
> startup declaration and I was wrong to call it one — the cost is verbosity and hand-maintained
> dependency lists, not deferral; (b) `MAX_PASSES 64` is unused in their header, so the "64 declared
> passes" point does not apply. The measurements, the driver-report correction, and the adopt list stand.

# Review: the pasted `vk_mobile.h`, against this repo's `mu.h`

Short version: it is **right about the mechanism and wrong about the structure**. The single best idea in
it — pipeline state is static PSO key, not `VkDynamicState` — is the one I applied to `mu.h` in the
previous turn. The rest of it re-introduces, usually verbatim, the four things you rejected an hour ago:
a declared pass graph, a warm function, a closed set with a ceiling, and an API object whose name means
several things to several people.

So: adopt three ideas, refuse six. Detail below, then the adopt list in concrete `mu` terms.

---

## 1. The one factual claim worth correcting

> "`VK_EXT_extended_dynamic_state3` ... **does not exist** [on mobile], and even basic extended dynamic
> state prevents the shader compiler from inlining blend states"

"Does not exist" is too strong, and it matters because it's the load-bearing sentence. From driver
reports in the wild, two different GPUs and driver versions:

| Device | Driver | `VK_EXT_extended_dynamic_state3` |
|---|---|---|
| Mali-G925-Immortalis MC12 | v1.r49p1 | **yes** |
| Mali-G720-Immortalis MC12 | v1.r44p1 | **no** |

Both are Vulkan 1.3, both conformance 1.3.x, both report `VK_EXT_descriptor_indexing: yes`. So EDS3 is
**present in one report and absent in the other**, not universally absent. This comparison does not isolate the driver version.

That makes the *conclusion* stronger, not weaker: you cannot build a pipeline strategy on an extension
whose availability changes with a driver string on the same silicon. Bake state into the PSO. But the
reason is portability, not non-existence, and the second half of the sentence is the important half —
state affects **shader codegen** on every GPU: blend folds into the fragment epilogue, a zero write mask
lets the compiler delete the output entirely, sample count changes the shader's own sample handling.
That is true on desktop too. Desktop APIs agree with you; they keep state inside the pipeline object.

**Where `mu.h` already matches:** `MuPipeDesc` carries `blend`, `depth_test`, `cmp`, `cull`,
`write_mask`, `samples`, `alpha_to_coverage`, and the attachment formats. `mu_pipe()` compiles the whole
object. There is no `set_state`, no variant cache, no warm step. The pasted header is *behind* our
header here, because it keeps a separate `set_state()` and therefore needs `pipe_warm()` to fill the
variant space — the exact machinery deleted last turn.

---

## 2. What the pasted header gets right, and `mu` already does

| Its mechanism | Why it's right | Where `mu` already has it |
|---|---|---|
| viewport/scissor as the only dynamic state | tile-based rasterisers fix the tile grid; nothing else benefits from being dynamic | `mu_pass_begin` sets both; no other dynamic state exists |
| IDVS two-stream vertex layout | tiling pass fetches positions only; attributes fetched for surviving vertices | `MuPipeDesc.streams`, `MuMeshDesc.attribute_stride` — separate position and attribute arenas, always |
| AFBC: never `STORAGE` on a colour attachment | storage images cannot be AFBC-compressed; costs bandwidth | `MuTexFlags` comment: `MU_TEX_STORAGE // never with MU_TEX_RENDER: it costs AFBC` |
| `transient` / `LAZILY_ALLOCATED` | tile-only attachments never touch LPDDR | `MuPassOpen.transient[]` |
| `Load`/`Store` per attachment | `LOAD` stalls to read tiles back from external memory | `MU_LOAD_*` / `MU_STORE_*` at the pass open |
| pre-rotation in the vertex shader | avoids a full-frame DPU/blit pass | `mu_rotate()` + `MuDesc` |
| no separate Z-prepass | doubles vertex + tile-list traffic; use Early-Z/FPK instead | we never had one |
| subpass merging for on-chip G-buffer | keeps attachments in tile SRAM | `MuSubpass` (declared; multi-attachment not yet wired) |

That's eight of its ten headline points. They are not controversial, and they were already in.

---

## 3. What it gets wrong

### 3.1 `PassDesc` is the declarative pass graph you rejected

```c
typedef struct PassDesc {
    ...
    Attach   colors[4];      uint32_t color_count;
    Attach   depth;          bool has_depth;
    SubpassDesc subpasses[4]; uint32_t subpass_count;
    ImageUse images[16];      uint32_t image_count;
    BufferUse buffers[16];    uint32_t buffer_count;
} PassDesc;
```

Every image and buffer the pass touches, listed by hand, so the backend can derive barriers. That is a
frame graph written as a table, and it is where `mg`'s three real drift bugs came from: blend modes
collapsed to ALPHA, `indices_u32` ignored, pass width/height ignored at record time. All three were a
hand-maintained declaration that stopped matching the code that used it.

Sizes, from the declarations (C11 ABI): `ImageSub` 20 B, `Attach` 68 B, `ImageUse` 28 B,
`BufferUse` 32 B, `PassDesc` **~1.4 KB and ~40 fields**, of which `images[16]` and `buffers[16]` are
**ceilings you restructure past** — the `MG_MAX_STATES 16` argument, multiplied by two.

`mu` emits the barrier from what you actually bound inside the pass, so it cannot drift: no list to keep
in sync, no cap, no declaration.

### 3.2 `pipe_warm()` — deleted by your instruction one message ago

```c
void pipe_warm(Gpu *g, Pipe p, DrawState state, PassFormat format);
// "Pre-compiles an additional static VkPipeline variant ... at load time"
```

This is the same shape as `mu_prewarm(d, pipes, states, n, n)`, which existed only because state was a
separate value. `mu.h` no longer has either, because state is a field of the pipe and `mu_pipe()` is the
only compile site. Same reasoning you gave for `mg_warm`: if creating a pipeline compiles it, there is
nothing to warm and no `bool blocking` that changes your control flow.

### 3.3 `set_state()` + hidden variant cache

`set_state(Pass*, DrawState)` hashes `(pipe, state, pass_format)` into a `VkPipeline` and binds it. The
`Pipe` handle therefore owns an unbounded set of compiled pipelines, populated by a *different* verb, so
`pipe_destroy` has to sweep them and the set's contents depend on history. That is exactly the
"when does the driver compile" question being answered by a cache instead of by a line of your code.
`mu` answers it with the line.

### 3.4 Bindless as the only texture path

`MAX_BINDLESS_TEXTURES 16384`, `image_sampled_id()` as the sole way to give a shader a texture. The
measured number this repo already uses (§3 row 3 of `MU_API.md`): **40.5 vs 12.1 cycles** for an indexed
descriptor fetch versus a fixed offset. `MU_TEXSET` binds four textures at fixed offsets precisely so
that fetch is a constant. Descriptor indexing is *available* on both Mali devices above — available is
not the same as free, and the header optimises for availability.

### 3.5 A public C header with no namespace

`enum Load { LOAD, CLEAR, DONT_CARE }`, `enum Above { DISCARD, KEEP }`, `enum Store { STORE, ... }`,
plus types named `Range`, `Image`, `Buffer`, `Pipe`, `Sampler`, `Arena`, `Filter`, `Compare`, `Blend`,
`Access`, `Format`. Every one of those is now in the global namespace at every include site. `KEEP`,
`CLEAR`, `LOAD` and `DISCARD` are the kind of name a second library defines, and then the header cannot
be included next to it. `mu.h` prefixes everything (`MU_LOAD_CLEAR`); the enum `Above` is declared and
never used at all.

### 3.6 Contradictions inside the header

- `attach_clear_depth()` returns `store = STORE` — the header's own §4 rule says depth should be
  `STORE_DISCARD`, and `attach_transient_depth()` does it right. Two helpers, opposite advice.
- Depth-read-only is expressible three ways: `Attach.read_only`, `SubpassDesc.depth_read_only`, and
  `DrawState.depth_write`. State is expressible three ways: `PassDesc.state`, `SubpassDesc.state`,
  `set_state()`.
- `draw_sort_key_depth()` packs `write_mask & 0xFF` but the field is `uint16_t`; bits 23–38 hold state,
  `pipe_id` starts at bit 40, leaving bit 39 a hole. Harmless, but the packing isn't checked.

---

## 4. What is genuinely worth taking — three things `mu` does not have

These are real omissions in our design, found by reading someone else's header. Credit where due.

### 4.1 Serialized `VkPipelineCache` across launches — take it

```c
DataSpan initial_pipeline_cache;             // in GpuDesc
size_t gpu_save_pipeline_cache(Gpu*, void*, size_t);
```

Every `mu_pipe()` compiles a real pipeline. Without a persisted cache, an app pays that compile on
**every launch**, forever, including on a device where nothing changed. Loading the blob at startup and
saving it on pause is driver state, not a declaration — it does not reintroduce a warm phase and adds
no line to the frame.

In `mu` terms: `MuDesc.pipeline_cache` (blob in) and `mu_pipeline_cache(d, void *out, uint64_t *bytes)`
(blob out). One field, one verb, zero call-site cost.

### 4.2 Front-to-back depth in the sort key — take it, carefully

The header is right that opaque draws should be sorted front-to-back to feed Mali's Forward Pixel Kill
and Adreno's LRZ, and that Arm prefers this to a Z-prepass. `mu`'s sort region currently orders by
`(pipe, texset)`, so it *destroys* any front-to-back order the app had. That is a real gap and I have
annotated it in `mu.h` rather than silently leaving it.

The `mu`-shaped form, since it must not become sticky state:

```c
MU_SORT_BEGIN(f);
    for (i...) MU_DRAW_MESH_Z(f, chunk[i], depth_u16[i]);   // depth is a sort key, not state
MU_SORT_END(f);
```

One extra verb, legal only inside a sort region, no per-draw sticky value. The alternative — a
`set_depth()` that applies to the next draw — is the leakage bug this API exists to avoid.

### 4.3 `AHardwareBuffer` / `IOSurface` import — take it, later

`image_from_hardware_buffer()` is the one path to zero-copy camera/video/compositor textures, and no
amount of our arena work substitutes for it. One verb, used only where needed.

`Readback` (async GPU→CPU, ready after `MAX_FRAMES_IN_FLIGHT`) is the fourth: `mg_readback` is declared
and unimplemented today, and the async shape in the pasted header is the right one.

---

## 5. The call site, side by side

Their API, one opaque draw inside a pass:

```c
Pass *p = begin_pass(g, &(PassDesc){ /* ~40 fields: attachments, subpasses,
                                       16 image uses, 16 buffer uses */ });
bind_pipe(p, pipe);
set_state(p, draw_state_opaque(1, CULL_BACK));
bind_vertex_buffers(p, RANGE(stream0, n), RANGE(stream1, m));
bind_index_buffer(p, RANGE(idx, n), INDEX_U16);
draw_indexed(p, BYTE_SPAN(params), count, 1, 0, 0);
end_pass(p);
```

`mu`, the same draw:

```c
MU_PASS_BEGIN(f, &(MuPassOpen){ .color = { t_scene }, .color_count = 1,
                                .depth = MU_D24S8, .depth_store = MU_STORE_NONE, .samples = 4 });
MU_PIPE_BIND(f, pipe_scene);        // deduped: free inside a loop
MU_TEXSET_BIND(f, ts_scene);
MU_MESH_BIND(f, chunk);
MU_PUSH(f, off, MU_PUSH_NONE);
MU_DRAW_MESH(f, chunk);
MU_PASS_END(f);
```

The difference that matters is not line count, it is **where the surprises are**. In theirs, the
pipeline you bind is *not* necessarily the pipeline that was compiled at `pipe_create` — it depends on
whether `pipe_warm` was called for that `(state, format)`, which depends on the pass you ended up in.
In ours, the pipeline bound is the pipeline created, and the pass open is five fields at the line that
opens it rather than a table declared somewhere else.

---

## 6. Verdict

| | |
|---|---|
| **Adopt** | pipeline-cache persistence, `AHardwareBuffer` import, async readback, depth-in-sort-key (FPK/LRZ) |
| **Already have** | static PSO state, IDVS streams, AFBC guard, transient attachments, load/store at the site, pre-rotation, no Z-prepass, subpass merging |
| **Refuse** | `PassDesc` dependency declaration, `pipe_warm`, `set_state` variant cache, bindless-only texturing, unprefixed global names, duplicated state/depth-read-only mechanisms |
| **Correct one claim** | EDS3 is not universally absent on mobile; these reports are different GPUs as well as driver versions |

`mu.h` compiles at `-std=c11 -Wall -Wextra -Werror`; `mu_frame_demo.c` compiles at the same flags and is
one `main()`. **No backend exists**, so nothing here is measured on a device; the performance figures
quoted are Arm's and Roblox's, not ours.
