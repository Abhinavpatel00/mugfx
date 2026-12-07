# Descriptor management on mobile

Measured on the reference device: CPH2495, Mali-G57 MC2 (2 shader cores),
Android 15, Vulkan 1.3.278, `minUniformBufferOffsetAlignment` 16, timestamps
unavailable on the only queue family. Benchmarks: `bench/desc_mgmt/bench.c`
(raw Vulkan, one variable changed at a time) and `bench/desc_mgmt/api_bench.c`
(the real `vk_mobile` bindful path). Both build and push with
`sh bench/desc_mgmt/build.sh`.

## 1. Bindless is removed and must not come back

Descriptor indexing is gone from the mobile API: no `VK_EXT_descriptor_indexing`
request, no runtime descriptor arrays, no `image_sampled_id()`, no
`bind_bindless_resources()`. Sets 0-8 are fixed bindings.

GPU cost of the same texture-fetch work (one dispatch, 4096 invocations x 4096
fetches, median of 3 runs):

| path | ms |
|---|---|
| bindful, texture fixed in the set | 5.6 |
| bindful, descriptor updated per dispatch | 5.6 |
| bindless, dynamically uniform index | 6.0 |
| bindless, non-uniform (per-invocation) index | 13.6 |

Uniform-index bindless is at parity, non-uniform bindless is 2.3x slower. A
non-uniform index makes the shader fetch a descriptor per invocation instead of
one per draw, and Mali's descriptor path does not hide that. On the CPU side
bindless saves nothing either (record 447 us vs 382 us for 256 dispatches).

## 2. Dynamic offsets for set 3 (implemented)

Set 3 uses `UNIFORM_BUFFER_DYNAMIC`/`STORAGE_BUFFER_DYNAMIC`: one descriptor set
is allocated per pass with `range = VK_WHOLE_SIZE`, and `bind_uniform_buffer` /
`bind_storage_buffer` only pass `range.offset` at bind time. A rebinding draw now
does one `vkCmdBindDescriptorSets` with two offsets and no descriptor write or
pool allocation. A different *buffer* (not offset) still takes a fresh snapshot
so earlier commands keep the descriptors they were recorded with.

A/B on the device, `bench/desc_mgmt/api_bench.c`, 256 dispatches, 6 alternating
passes per binary, per-draw cost = median across passes of the fastest run in
each pass:

| per dispatch | before | after |
|---|---|---|
| dispatch + fixed binds (no rebind) | 4.03 us | 3.78 us |
| dispatch + uniform rebind | 5.58 us | 4.39 us |
| **rebind overhead** | **1.56 us** | **0.62 us** |

So a per-draw uniform rebind drops 60%: 1.56 us -> 0.62 us, about 0.47 ms/frame
at 500 rebinding draws (~2.8% of a 16.6 ms frame), and the descriptor pool no
longer grows with the draw count.

Correctness on device: every uniform slice holds a distinct tint and the
readback must equal `texture * tint[last slice]`; `api_bench` prints `ok` for
the static, rebind and same-range compute modes at 64 and 256 dispatches, and
for the graphics modes (`gfx_static`, `gfx_rebind`) at 256 and 1024 draws. A
swapped or truncated offset fails that check. The graphics case draws a
full-screen triangle into an offscreen RGBA8 target and reads the pixel back:
`32 64 128` for tint 1.0 and `40 80 161` for the last of 256 slices, which is
`texture * 1.255` -- the offset reached the draw.

Per-draw cost for draws is much smaller than for dispatches and sits in the
device noise band: 1024 full-screen draws at 64x64 record 835-1815 ns/draw with
the uniform bound once and 877-1410 ns/draw with a rebind per draw (median of 4
alternating passes: 993 vs 1145 ns/draw). Treat the ~0.15 us/draw difference as
an upper bound, not a measurement.

## 3. What not to do

- Do not add a bindless fallback "for later": it changes the shader ABI for every
  application and buys nothing on this hardware.
- Do not pool descriptor sets per draw instead of using dynamic offsets. That
  keeps `vkUpdateDescriptorSets` on the hot path for a ~0.15 us/draw gain.
- Indirect/multi-draw only helps if the draw count itself is the CPU problem.
  Measure with `api_bench` first: the dispatch-only floor here is ~2.5 us/draw.

## 4. BGMI reverse engineering: blocked, not done

No BGMI (or any UE4 title) is installed on the device and every APK mirror
reachable from this machine returned an error (apkpure/apkmirror 403,
apkcombo/apkcombo-dl and uptodown no route/404). Nothing was downloaded, so no
claim is made about how BGMI manages descriptors.

To unblock, provide one of:

- a BGMI arm64 APK (`com.pubg.imobile`) somewhere local, or
- the device with the game installed (`adb pull` of `libUE4.so`/`libUnreal.so`).

With the `.so` files, the analysis is: `readelf --dyn-syms` for the Vulkan entry
points it imports (`vkCreateDescriptorSetLayout`, `vkUpdateDescriptorSets`,
`vkCmdBindDescriptorSets`, push-descriptor variants), `strings` for
`VK_EXT_descriptor_indexing`/`VK_KHR_push_descriptor` and `runtimeDescriptorArray`
markers, then a Ghidra pass over the descriptor-cache call sites. Imported
symbols alone only prove which entry points are reachable, not the per-draw
strategy.
