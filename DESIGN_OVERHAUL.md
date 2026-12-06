# mugfx Overhaul Design, Decision Rationale & Zero-Overhead Guarantees

This document records the exact architecture synthesized from the audit of `vk_desktop` / `vk_mobile`, the `dawnlings` ergonomics style, the `ipotrick` render-graph compiler techniques, and our constraints (Human + AI + GPU Profiler + Sync Validation + **No Bindless on Mobile**).

---

## 1. Current Implementation Status

What the code does today. The desktop and mobile backends are deliberately kept as two separate
implementations (`desktop/fg.c` and `mobile/fg_mobile.c`); fixes are made to each one on its own.

| Area | Implemented | Known limits / still open |
| --- | --- | --- |
| **Manual HAL (`desktop/vk.h`, [`desktop/vk.c`](desktop/vk.c))** | `StageFlags` bitmask, unified `Load`/`Store`, unpadded `PUSH(...)`, `gpu_bar_*` Sync2 presets, `gpu_attach_*`, `GpuGraphicsPass`/`GpuComputePass`, universal `pass_end(Pass*)`, `GpuEvent` split barriers, copy/mip helpers, `shader_load_code`, arena marks, `GpuAliasHeap`. `gpu_cmd_barriers()` takes any number of barriers in one batch; `gpu_image_layers()` returns an image's layer count. | Pass descriptors still take at most `MAX_IMAGE_USES`/`MAX_BUFFER_USES` barriers; use `gpu_cmd_barriers()` for more. |
| **Desktop Frame Graph (`desktop/fg.h`, `fg.c`)** | Inline `fg_pass`/`pass_end`, immediate bindless IDs for transients (per frame in flight), dead-pass culling, `STORE_DISCARD`, 3 schedule modes, Read Access Groups for images and buffers, barriers that track each mip and each array layer, one barrier batch per wave, cross-format `GpuAliasHeap` aliasing over wave lifetimes, steady-state plan cache, barrier blame (`fg_dump_plan`/`fg_dump_json`), `fg_emit_c()`, no allocation in `fg_execute`. | Layers are tracked one by one up to `FG_MAX_LAYERS` (8); images with more share one state. Waves never reorder passes; they group passes in the order the scheduler chose. `FG_SCHED_OPT` ranks by depth from the sources, not by the longest path to the end. |
| **Mobile HAL (`mobile/vk_mobile.h`, `vk_mobile.c`)** | Explicit HAL (`GpuGraphicsPass`, `GpuComputePass`, `GpuEvent`), Sync2 with a Vulkan 1.1 fallback, debug labels, `LAZILY_ALLOCATED`, unified profiler, `GpuAliasHeap` without bindless, deferred `GpuPassCmd` replay with `bind_sampled_image`/`bind_tile_input`, `gpu_cmd_barriers()`, `gpu_image_layers()`. | Same descriptor limit as desktop. |
| **Mobile Frame Graph (`mobile/fg_mobile.h`, `fg_mobile.c`)** | No bindless: `fg_image(fg, h)` returns a handle right away. Inline `fg_pass`/`pass_end`, subpass fusion through `FG_READ_TILE_INPUT`, Read Access Groups, barriers per mip and per layer, one barrier batch per wave of render passes, 3 schedule modes, aliasing over wave lifetimes, plan cache, `fg_emit_c()`. | Fusion needs identical colour attachments in every subpass. A union of attachments, as in Granite, would fuse more and the render-pass code already supports it. Transient packing is sorted by first use, then size. |
| **`mui/`** | Retained-mode UI on `vk_mobile`. | `make -C mui syntax` fails: `src/mui_render.c` still uses the removed `PassDesc` API. |

---

## 2. Where Every Design Choice Came From (Traceability to Audits & Constraints)

### A. From the 7-Wart Cross-Header Audit (`vk_desktop.h` & `vk_mobile.h`)
1. **Unified `StageFlags` bitmask (`STAGE_INDIRECT`, `STAGE_VERTEX`, `STAGE_FRAGMENT`, `STAGE_COMPUTE`, ...):**
   - *Problem solved:* Desktop previously used sequential enum indices (`STAGE_VERTEX = 0, STAGE_FRAGMENT = 1`), where `STAGE_VERTEX | STAGE_FRAGMENT` silently evaluated to `STAGE_FRAGMENT`. Meanwhile `fg.h` had to invent a third `FG_STAGE_*` bitmask.
   - *Decision:* One `StageFlags` bitmask shared across `shader_load`, `gpu_bar_*`, and `fg_use_*`. Zero translation mismatch when moving between manual barriers, frame graph, Desktop, and Mobile.
2. **Unified `Load` / `Store` enums (`LOAD_KEEP`/`LOAD_CLEAR`/`LOAD_DISCARD`, `STORE_KEEP`/`STORE_ATTACH`/`STORE_DISCARD`):**
   - *Problem solved:* Mobile used `VM_LOAD`/`VM_STORE_ATTACH`; Desktop used `LOAD`/`STORE` + unused `enum Above`.
   - *Decision:* Canonical `LOAD_*` and `STORE_*` names with inline enum aliases for backward compatibility (`LOAD`, `CLEAR`, `DONT_CARE`, `STORE`, `VM_*`). Removing `Above` eliminates a dead concept.
3. **Unpadded `PUSH(name, BODY)`:**
   - *Problem solved:* Desktop forced `_Static_assert(sizeof(name) == 256)`, bloating token streams and exceeding Mobile's 128-byte push constant limit.
   - *Decision:* Only assert `sizeof(name) <= MAX_PUSH_CONSTANTS` and 4-byte alignment; send exact `sizeof(name)` bytes. Cuts push copy/command traffic by **4x–16x** (16–64B instead of 256B).
4. **Universal `pass_end(Pass *p)` + Smart Defaults:**
   - *Problem solved:* Having `gpu_cmd_end_graphics`, `gpu_cmd_end_compute`, `gpu_pass_end`, and `fg_end_pass` added API clutter. Forcing `.width`, `.height`, `.state`, `.has_depth`, and `*_count` on every 90% standard pass caused noise.
   - *Decision:* `Pass` knows its owner (`GpuCmd` graphics, `GpuCmd` compute, or `FrameGraph` deferred), so one `pass_end(p)` closes all of them. Omitting `.width`/`.height` infers from `colors[0]` or `depth`; omitting `.state` defaults to opaque; omitting `*_count` stops at the first nil entry.
5. **1-Line Sync2 Presets (`gpu_bar_*`) Over Raw Flags:**
   - *Problem solved:* Raw 7-line `VkImageMemoryBarrier2` structs make human/AI reading noisy and invite stage/access typos.
   - *Decision:* `static inline` presets (`gpu_bar_color_to_sampled`, `gpu_bar_storage_to_sampled_region`, `gpu_bar_compute_to_indirect`, etc.) expand inline to exact raw `VkPipelineStageFlags2`/`VkAccessFlags2` fields.
6. **Feature Parity (`copy_buffer`, `copy_image`, `generate_mips`, `shader_load_code`, `frame_format`, `arena_mark`/`arena_reset_to`):**
   - *Decision:* Port Mobile's missing transfer/arena/SPIR-V conveniences to Desktop so renderers share identical setup/upload helpers.
7. **Unified Profiler (`gpu_stats`, `PassStat`, `pass_scope`, `pass_note`, `gpu_dump_stats`):**
   - *Decision:* One profiler schema everywhere so AI tools and scripts parse both Desktop (Intel/NVIDIA/AMD) and Android (Mali/Adreno) identically.

### B. From `dawnlings` Ergonomics + `ipotrick` Render-Graph Engineering
1. **Inline 1-Loop Recording (`fg_pass` ... `pass_end`) + Optional `.record` Callback:**
   - Matches `dawnlings`'s clean single-function flow (`Pass *p = fg_pass(fg, &desc); draw(p, ...); pass_end(p);`) with no boilerplate context structs per pass, while still allowing `.record` callbacks for passes with thousands of draws.
2. **Read Access Groups:**
   - Instead of emitting redundant Read-After-Read (`RAR`) barriers or stalling on every writer-to-reader edge, consecutive passes reading the same resource are grouped into one read interval: the initial barrier waits once for the union of all reader stages/accesses (`dstStageMask = VERTEX | FRAGMENT | COMPUTE`), subsequent readers skip barriers completely (`0` RAR barriers), and the next writer waits cleanly on the unioned `srcStageMask` (`WAR`).
3. **3 Schedule Modes (`FgSchedMode`):**
   - `FG_SCHED_DECLARED`: exact user FIFO order.
   - `FG_SCHED_OPT`: Kahn topological sort ranked by depth from the sources, producer->consumer locality, and TBDR tile-fusion opportunity (without reordering passes with `has_side_effects`). Passes are then grouped into waves (see §3.4).
   - `FG_SCHED_EXPLICIT`: bypasses optimization heuristics while still deriving minimal barriers and memory aliasing.
4. **Cross-Format `VkDeviceMemory` Transient Heap Aliasing:**
   - Computes `[first_use, last_use]` lifetime intervals, measured in waves, on culled/scheduled passes and packs non-overlapping images (even different formats/extents/samples) onto shared `GpuAliasHeap` (`VkDeviceMemory` + `VK_IMAGE_CREATE_ALIAS_BIT`).
   - On Mobile, single-pass discardable targets (`MSAA` resolve sources, tile-fused intermediates) use `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` for zero DRAM allocation.
5. **AI Optimization Loop (`fg_dump_plan`, `fg_dump_json`, `fg_emit_c`, `GpuEvent`):**
   - Generic frame graphs can still miss workload-specific wins (e.g., hiding a compute dispatch inside a shadow pass via `GpuEvent` split barriers, or baking steady-state graphs into zero-overhead direct HAL calls).
   - `fg_dump_plan` / `fg_dump_json` attach **barrier blame** (pass, image, `old->new` layout, stage masks, hazard `RAW/WAR/WAW/LAYOUT`), and `fg_emit_c` emits clean C99 `gpu_pass_*` + `gpu_bar_*` HAL code that you or an AI can further hand-tune with split events (`gpu_cmd_signal_event` / `gpu_cmd_wait_event`) and profiler verification.

### C. Why **No Bindless on Mobile**
- Desktop keeps bindless descriptor arrays (`image_sampled_id`, `fg_sampled_id`), which match modern desktop/mesh/indirect pipelines.
- **Mobile intentionally removes bindless:**
  1. Eliminates `descriptor_indexing` / `UPDATE_AFTER_BIND` driver quirks and validation requirements across Adreno/Mali Vulkan 1.1 devices.
  2. Avoids dynamic uniform buffer/bindless descriptor waterfall indexing overhead and extra register pressure in mobile tile fragment shaders.
  3. On `fg_mobile`, `fg_transient_image()` reserves an `Image` slot immediately so `fg_image(fg, h)` returns a valid `Image` handle right away during inline `fg_pass` recording; `bind_sampled_image(p, slot, fg_image(fg, h))`, `bind_storage_image(...)`, and `bind_tile_input(...)` work naturally with zero bindless arrays.

---

## 3. Zero-Overhead Architecture Rules (Verified Hot Paths)

Every abstraction added here was audited so it introduces **zero allocations, zero virtual dispatch on draws, and zero extra Vulkan stalls**:

1. **Zero Per-Frame Graph Compilation on Steady-State Frames (Cached Plan Key):**
   - Topological sort, Read Access Group merging, heap interval packing (`vkGetImageMemoryRequirements`), and descriptor writes **only run when the structural graph hash changes** (startup, resize, or toggled pass).
   - On steady-state frames (`99.9%` of frames), `fg_execute()` hashes `(passes, resources, sizes, access masks, sched_mode)`, hits the cached plan, and executes a flat sequential command list: **0 `vkCreateImage`, 0 `vkAllocateMemory`, 0 `vkUpdateDescriptorSets`, 0 `O(N^2)` graph walks per frame.**
2. **Zero Heap Allocations Inside Frame Recording (`ARENA_TRANSIENT` / Linear Frame Arena):**
   - Manual HAL: **0 allocations, 0 deferred command tokens** (`gpu_pass_*` emits straight into `VkCommandBuffer`).
   - Inline `fg_pass`: `GpuPassCmd` records append to a preallocated linear slice in the frame graph and reset via counter `= 0` on `fg_begin()`. Small push blocks only `memcpy` `sizeof(T)` (not 256B!). For draw-heavy passes (e.g., instanced foliage/UI with thousands of draws), `.record` callback skips even the linear command slice.
3. **1-Instruction Hot-Path Checks & Inline Expansion:**
   - `gpu_bar_*`, `gpu_attach_*`, `fg_use_*`, `fg_attach_*`, `stage_to_vk2`, and forwarding wrappers (`gpu_pass_end`, `fg_end_pass`) are `static inline` in headers — **0 call overhead**.
   - Auto-counting arrays stop at the first nil entry (`1–2` loop iterations when count is omitted, `0` when count is explicit).
   - `DrawState` default check compares the 8-byte struct as a single `uint64_t` (`!= 0` -> 1 compare instruction), NOT byte-by-byte calls or `memset`.
   - `p->defer_emit` inside `draw()`/`bind_pipe()` is statically predictable not-taken on manual HAL paths, adding virtually 0 cycles per draw.
4. **Zero Extra GPU Stalls / Barriers:**
   - Groups consecutive passes that share no written subresource and no subresource in two layouts into a **wave**, and issues the whole wave's barriers as **one batch** before its first pass, so the wave's passes run with no barrier between them. A batch is split only into `BY_REGION` and plain parts if both kinds are present, and inside a fused TBDR render pass on mobile the barriers go into `VkSubpassDependency`. There is no limit on how many barriers a batch holds.
   - Execution-only WAR (`srcAccessMask = 0, dstAccessMask = 0`) ensures writers wait for prior readers to finish executing without unnecessary cache flushes/invalidates.
   - `VK_IMAGE_CREATE_ALIAS_BIT` aliasing barriers only emit transitions from `UNDEFINED` on first use in a pass interval when a different image owned that memory slot earlier.
   - Validation/debug utils labels (`vkCmdBeginDebugUtilsLabelEXT`) and timestamp queries only run when `g->debug_utils` / `gpu_profile(g, true)` are enabled.
