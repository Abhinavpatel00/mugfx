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

## 2. Dynamic offsets are worth adding for set 3 only

`vk_mobile` cost per dispatch at 256 dispatches (record time, median of 3
interleaved runs):

| strategy | record us | per dispatch |
|---|---|---|
| uniform range bound once per pass | 1057 | 4.1 |
| `bind_uniform_buffer()` per dispatch, distinct ranges | 1385 | 5.4 |
| `bind_uniform_buffer()` per dispatch, same range | 1148 | 4.5 |

A per-draw uniform rebind costs ~1.3 us: ~0.9 us is allocating and updating a
snapshot descriptor set (`vkAllocateDescriptorSets` +
`vkUpdateDescriptorSets`), ~0.4 us is the key hash plus
`vkCmdBindDescriptorSets`.

Plan (the mechanical change the kernels already expect):

1. Create set 3 layouts with `VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC` and
   `VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC`.
2. Allocate one set 3 per pass with `offset = 0`, `range =
   min(maxUniformBufferRange, maxStorageBufferRange)`; keep the existing range
   validation (`offset % alignment`, `size <= max*Range`) as the source of the
   dynamic offset.
3. Per draw: `vkCmdBindDescriptorSets(..., 3, 1, &set, 1, &offset)` with no
   descriptor writes and no pool allocation.

Expected gain: 1.3 us -> ~0.4 us per rebinding draw, i.e. 0.45 ms/frame at 500
draws. That is ~3% of a 16.6 ms frame, and it also removes descriptor-pool churn
from frame time, which is what makes the cost spike in the tail of the
distribution. Worth ~150 lines; do not extend it to the image sets, where the
measured CPU cost is the image-view write, not the buffer offset.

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
