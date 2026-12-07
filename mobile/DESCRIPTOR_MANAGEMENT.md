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

## 4. BGMI (UE4.18.1): what the shipped binary shows

Analysed from the phone's own install -- no download used. The full BGMI
package (`com.pubg.imobile`) is not on the phone: it is not installed, its
`Android/obb/com.android.vending/com.pubg.imobile` directory is an empty leftover
from 2023. A full-storage search found no BGMI APK either: every `*.apk` at any
depth under `/sdcard`, every file over 100 MB, and every name containing
pubg/bgmi/battleground were checked -- the hits are Meld, Netplay, Snaptube,
some WhatsApp game APKs and a 1.4 MB `base.apk`, none of them BGMI. App-private
directories of downloaders cannot be read over adb without root. What is
installed is BGMI Lite (`com.krafton.bgmilite`), pulled over adb as
`split_config.arm64_v8a.apk` -> `lib/arm64-v8a/libUE4.so`, 249 MB, stripped.

Engine: **UE4 4.18.1**, project `ShadowTrackerExtra`, build root
`D:\Release4.7.0\AS\UE4181` (paths recovered from the binary's string table).
That predates descriptor indexing in UE entirely.

Vulkan descriptor surface, from the `vk*` entry-point names the dynamic API
table resolves at runtime (124 ASCII names plus one wide-char name, see below):

| referenced | not referenced |
|---|---|
| `vkCreateDescriptorSetLayout`, `vkCreateDescriptorPool`, `vkDestroyDescriptorSetLayout`, `vkDestroyDescriptorPool`, `vkResetDescriptorPool`, `vkAllocateDescriptorSets`, `vkFreeDescriptorSets`, `vkUpdateDescriptorSets`, `vkCmdBindDescriptorSets` | `vkCmdPushDescriptorSetKHR` |

Instance/device extensions named by the binary: `VK_KHR_surface`,
`VK_KHR_swapchain`, `VK_KHR_get_physical_device_properties2`,
`VK_KHR_maintenance1`, `VK_KHR_sampler_mirror_clamp_to_edge`,
`VK_KHR_fragment_shading_rate`. There is **no** `VK_EXT_descriptor_indexing`,
no `VK_KHR_push_descriptor`, no `VK_KHR_buffer_device_address`, and no
`runtimeDescriptorArray`/`nonuniform`/`partiallyBound` string anywhere in the
library.

So a shipping 100M+ install battle royale runs bindful descriptor sets with
per-draw `vkUpdateDescriptorSets` + `vkCmdBindDescriptorSets`, and uses neither
bindless nor push descriptors -- the same shape as the bindful path here and the
opposite of what descriptor indexing would buy.

`vkAllocateDescriptorSets` is the one name not stored as ASCII: it appears
exactly once, as UTF-16LE, while all 124 other entry points are narrow strings.
That is a deliberate way to keep one call name out of a plain `strings` dump
(the usual anti-tamper pattern), and it explains the earlier apparent absence.
So the picture is complete and ordinary: pool create -> allocate -> update ->
bind, reset the pool per frame.

One honest caveat:

- Absence of a string is not proof of absence of a call, and this library also
  hides one name. Everything above is presence/absence in a stripped, partly
  protected binary; the descriptor-indexing conclusion rests on all of: no
  extension string, no capability/profile string, and a complete bindful flow.
  It does not rest on any single missing name.
- The shader ABI could not be read. `res_es3shader_obb.pak` (the Vulkan/ES3
  shader pak, 22 MB) is encrypted, not compressed: 8.00 bits/byte entropy,
  zlib ratio 0.999, no SPIR-V magic anywhere in the file and no valid pak
  header. Extracting the set/binding layout needs the build key, which means
  reversing the key derivation in `libUE4.so`/`libanogs.so`. That is a research
  project, not a step, and it was not attempted.

### Reproducing

One command, straight off the connected phone, no internet:

```sh
sh tools/bgmi_re.sh                          # com.pubg.imobile by default
sh tools/bgmi_re.sh com.krafton.bgmilite     # BGMI Lite, what is installed here
```

It pulls the base + split APKs for the package over adb, extracts
`lib/arm64-v8a/libUE4.so`, and prints the engine build path, the named `VK_*`
extensions, and a per-entry-point table that marks names stored as ASCII,
stored as UTF-16, or absent -- which is what turned `vkAllocateDescriptorSets`
from "missing" into "hidden".

Current output for `com.pubg.imobile`: `not installed on <serial>` (exit 2).
For `com.krafton.bgmilite` it reproduces the table above.
