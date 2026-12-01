# `mu.h`: mobile-first Vulkan API design

**Status: renderer declarations and inline value helpers, plus a standalone synchronization2 barrier construction module.** There is no `mu.c` or renderer backend. A standalone single-queue buffer tracker exists; it is not integrated with `begin_pass`. The example is illustrative, does not link, and needs a platform integration and shaders. No GPU measurements or synchronization validation have been performed. Descriptions below are design intent, not claims of implemented behavior.

## Pipeline and pass model

The intended graphics pipeline uses only viewport and scissor as Vulkan dynamic state; blend, depth, cull, topology, samples and write mask are baked into static pipeline permutations. `DrawState` is an eight-byte key; `pipe_create` is intended to compile the initial permutation, `pipe_warm` additional permutations, and `set_state` to bind a matching cached pipeline. Static state can enable compiler optimizations; the benefit depends on the driver. Extended dynamic state 3 exists on some mobile drivers, but availability varies: [G925/r49](https://github.com/Droid-Deck/DroidDeck/issues/447), [G720/r44](https://github.com/Droid-Deck/DroidDeck/issues/218). These are different GPUs and drivers, not a controlled comparison on the same hardware.

Each `PassDesc` contains attachments, optional subpasses and explicit image and buffer use lists. A pass is intended to execute where `begin_pass` is called, not be reordered by a frame graph. `PassDesc.state` supplies the initial state, a `SubpassDesc.state` supplies the next subpass state, and `set_state` requests a mid-subpass change. `mu_frame_demo.c` puts setup, the loop and cleanup in a single `main()`.

`draw_sort_key_depth` groups by pipeline and draw state before sorting depth within that group. It is not a global front-to-back sort when pipeline or state differs. The caller must retain an independent object index; the low 16 bits are depth, not an object ID.

## Synchronization design and limits

`ImageUse` and `BufferUse` have explicit `StageFlags`; narrow stage masks can preserve overlap that over-broad masks may prevent. On Mali, Arm describes fragment-to-fragment dependencies that allow subsequent geometry work to overlap previous fragment work; the actual scheduling and benefit depend on the device and workload. [Arm: Vulkan samples](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-samples), [Arm: synchronization](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-synchronization-how-pipeline-barriers-map-to-mali-gpu-hardware).

| Helper | Stage flags actually returned | Intended use |
|---|---|---|
| `use_sampled(img)` | `STAGE_FRAGMENT \| STAGE_COMPUTE` | Generic graphics/compute sampling |
| `use_sampled_vert(img)` | `STAGE_VERTEX` | Vertex-stage sampling |
| `use_image(SUB(img), ACC_READ, IMAGE_SAMPLED, STAGE_FRAGMENT)` | `STAGE_FRAGMENT` | Explicit fragment-only sampling |
| `use_input_attach(img)` | `STAGE_FRAGMENT` | Input attachment in a subpass |
| `use_read(range)` | `STAGE_FRAGMENT \| STAGE_COMPUTE` | Generic buffer read |
| `use_frag_read`, `use_vert_read` | Named shader stage | Conservative uniform + storage read |
| `use_uniform_read`, `use_storage_buffer` | Declared shader stages | Explicit uniform or storage access |
| `use_vertex_input`, `use_index_read`, `use_indirect_read` | Corresponding input stage | Explicit vertex, index, or indirect access |
| `use_write`, `use_rw` | `STAGE_COMPUTE` | Compute buffer writes |

The default flags above deliberately match the pasted code, even though the accompanying prose describes `use_sampled` as fragment-only. A compute stage in a mask cannot automatically be assumed to cost nothing: pass kind does not prohibit compute work elsewhere in a queue, and the tracker does not exist to prove a specialization is safe. Use the explicit helper for a truly fragment-only declaration.

For a color attachment write followed by a fragment sample, a dependency can use `COLOR_ATTACHMENT_OUTPUT`/`COLOR_ATTACHMENT_WRITE` to `FRAGMENT_SHADER`/`SHADER_READ`. For a **depth** shadow map, the producer is `EARLY_FRAGMENT_TESTS` and/or `LATE_FRAGMENT_TESTS` with depth-stencil attachment write access, not color attachment output. Correct layout transitions and visibility still matter. [Khronos: depth](https://docs.vulkan.org/guide/latest/depth.html), [Khronos: synchronization2](https://docs.vulkan.org/guide/latest/extensions/VK_KHR_synchronization2.html).

**Stages alone do not prove optimal or even correct barriers.** `BufferUse.kind` now distinguishes index, vertex-attribute, uniform, storage and indirect access. The generic shader read remains conservative. Caller declarations can omit an actual use. An implementation also needs to track outstanding reads and writes, overlapping ranges and image subresources/aspects, layouts, render-pass/subpass dependencies, aliasing, queue ownership and submission synchronization. Capabilities and legal stage/access combinations must be checked. The standalone buffer tracker handles buffer intervals on one queue; image and renderer tracking are not implemented.

A `BY_REGION` dependency can express a framebuffer-local subpass dependency; it neither guarantees driver subpass merging nor makes unrelated accesses tile-local. Likewise, a single barrier call per pass is not inherently optimal: merging unrelated stage masks can introduce a false fragment-to-vertex dependency, as [Arm explains](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-synchronization-how-pipeline-barriers-map-to-mali-gpu-hardware). `barriers_emitted` is an intended counter; its unit and collection mechanism are not yet specified.

## Attachment store intent

| `Store` | Intended backend policy |
|---|---|
| `STORE` | Preserve contents for sampling; use a suitable read-only final layout. A swapchain image instead needs a presentation layout. |
| `STORE_ATTACH` | Preserve contents in an appropriate attachment layout for a later attachment use. |
| `STORE_DISCARD` | Contents need not be preserved at pass end. |

`attach_clear` and `attach_write` select `STORE`, while `attach_keep` selects `STORE_ATTACH`. A clear does not itself say whether the next use is sampling or another attachment: choose the intended store explicitly with `attach_sub` where the default is unsuitable. `attach_msaa_transient` specifies the multisample attachment and resolve target, but the future backend must define a valid resolve-target store/final layout.

Choosing a render-pass `finalLayout` may avoid a separate later layout transition; it is not necessarily free and does not replace a memory dependency. `STORE_DISCARD` does not guarantee zero bandwidth, zero physical allocation or zero barriers. `UNDEFINED` can discard previous contents, but it does **not** eliminate synchronization with outstanding accesses, and indiscriminate use may harm metadata optimizations such as transaction elimination. The eventual backend must select legal layouts, preserve required contents, and synchronize correctly. [Khronos: image layouts](https://docs.vulkan.org/tutorial/latest/06_Texture_mapping/00_Images.html), [Arm: synchronization and layout metadata](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-synchronization-how-pipeline-barriers-map-to-mali-gpu-hardware).

## Mobile techniques and evidence

These are opportunities, not promises from this header:

- Render-pass clear/discard and transient attachments can reduce tile traffic; lazily allocated memory may avoid backing storage when supported. [Khronos: render passes](https://docs.vulkan.org/samples/latest/samples/performance/render_passes/README.html).
- Input attachments and subpasses can reduce bandwidth when the driver merges them, but merging and speedups are implementation-dependent. [Khronos: subpasses](https://docs.vulkan.org/samples/latest/samples/performance/subpasses/README.html), [Arm: subpass tradeoffs](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-subpasses-the-good-the-bad-and-the-ugly).
- In-render-pass MSAA resolve can avoid storing multisampled data on tilers, but cost varies. [Khronos: MSAA](https://docs.vulkan.org/samples/latest/samples/performance/msaa/README.html).
- Avoid unnecessary storage-image usage where it harms compression; AFBC behavior varies by device and usage. The header's dual-stream vertex layout, sort key and pre-rotation are design intentions; their impact has **not** been measured here. Validate on target Mali and Adreno devices.

## Verification and open work

Run `./check.sh` from this directory. It uses vendored Vulkan-Headers 1.3.290 by default; set `VULKAN_HEADERS` to another include directory to override. The checks compile the standalone header and the single-main example using C11, `-Wall -Wextra -Werror`; they also compile the Android conditional with a stub `ANativeWindow` header. This is **not** an NDK build, link, runtime test, synchronization validation, or performance test.

On the tested host, `DrawState` is 8 bytes, `ImageUse` 32, `BufferUse` 40 and `PassDesc` 1656. Layouts may differ by ABI. A backend, resource lifetime management, shader ABI, platform integration, validation and real device tests remain to be implemented. `mg` and the archived procedural design are separate and unchanged.

## Implemented synchronization2 building blocks

`barrier.h` and `barrier.c` provide `buffer_use_scope`, `buffer_barrier`,
`image_barrier`, and `emit_barriers`. They map explicit buffer access kinds,
construct range-specific Vulkan synchronization2 barriers, and submit a batch
through a supplied `vkCmdPipelineBarrier2` function pointer. `barrier_test.c`
checks masks and a mock command callback, including WAR and depth-image cases.

**The low-level barrier helper is not an automatic tracker or a renderer implementation.** The caller
must supply *all* outstanding prior readers/writers and image layouts, ensure
valid Vulkan stage/access pairs and resource ranges, synchronize queue ownership,
handle aliases, and place barriers outside render-pass restrictions. Image
subpasses and attachments are not wired to these helpers. A prior write supplied
for every use can cause redundant barriers; skip only after a real tracker has
proved the relevant visibility. The helper does not validate enabled features,
run synchronization validation, or establish device-level optimality.

### Standalone buffer tracker

`buffer_tracker.c` tracks non-aliasing buffer intervals, their outstanding
reads and latest write, and limited exact-pair read visibility. It emits
synchronization2 buffer barriers before declared uses, batching the affected
intervals with separate per-resource masks. It operates on one queue and assumes
recording and submission in tracker order. Register only externally synchronized
buffers; lifetime, host accesses, aliases, multi-queue ownership, images, render
passes and `PassDesc` integration are not handled. Scope stage/access pairs must
be supplied accurately by the caller and enabled features are not validated.

`./check.sh` runs the mock-recorder tests. On Linux with a Vulkan 1.3 loader and
device, `VULKAN_TEST=1 ./check.sh` additionally runs a fill/copy/readback test.
The test passed with the llvmpipe software Vulkan device. No Vulkan validation
layer was installed, and no Android or physical Mali/Adreno test was performed.
There is no guarantee of optimality or general race freedom.
