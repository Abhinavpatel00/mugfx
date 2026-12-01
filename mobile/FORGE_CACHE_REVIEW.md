# The Forge Vulkan cache and runtime reflection review

Reference: the single-file snapshot at `../../forge_reference/Vulkan.c`, The
Forge commit `cd5046893faba2dc7869243873bf01f02a6f0df9`. Its license is beside
it. Line references below refer to that snapshot and the current `vk_mobile.c`.
This is a code comparison, not a benchmark or Android-device validation.

## Shader reflection at pipeline creation

The user's proposal is reasonable: reflect shaders when they are loaded, keep
compact per-entry-point metadata, and compare it to the real device-enabled
layout and pipeline description before `vkCreate*Pipelines`. This can catch
layout and stage mistakes even for shaders generated or loaded after the build.
The default `shader_load` only scans selected SPIR-V requirements and set
numbers; it does not fully reflect descriptor types, bindings, entry points, or
push-constant block sizes. An optional SPIRV-Reflect build now performs partial
pipeline compatibility checks; see `VK_MOBILE_BACKEND.md` for its exact scope
and conservative rejections. Pipeline creation must not rely on a driver to
validate invalid Vulkan input. Vulkan validation layers are a separate,
optional development diagnostic, not a runtime API correctness guarantee.

SPIRV-Reflect is a C library suitable for this purpose and exposes descriptor,
entry-point, push-constant and stage interface information:
https://github.com/KhronosGroup/SPIRV-Reflect. Reflection is **not** full
SPIR-V validation. `spirv-val` and validation layers still cover different
rules and are incomplete as well. A successful check does not verify actual
pass resource declarations, synchronization, or every device-specific feature.

The opt-in build reflects once per module and retains the SPIRV-Reflect module
until GPU destruction. At `pipe_create` and `pipe_warm` it checks selected
entry points, used descriptors and push constants against the layout, as well
as selected feature requirements. `PipeDesc` entry-point overrides are covered.
Unsupported specialization forms are rejected conservatively; the checker is
not comprehensive device validation. Host tests exercise the fixed path and
synthetic bindless cases. Measure startup, binary-size and allocation impact
before choosing a default, and expand feature coverage only with tests.

Pipelines are often created during loading, as the user notes, but the API also
allows later `pipe_create`/`pipe_warm`; the internal indirect-count expansion
pipeline is created lazily on first use (`ensure_count_pipeline`). No general
claim that all compilation happens outside the frame loop is justified. Keep
`tools/check_spirv.py` as a separate build/CI option: it catches problems
before running and avoids shipping dependencies, while runtime reflection sees
the actual layout and dynamically supplied shaders. Neither replaces the other.

## Cache comparison and decision

| Cache | Forge snapshot | Current mobile backend | Decision |
|---|---|---|---|
| Descriptor **set layouts** | Per-thread hash maps (`GetOrAddDescriptorSetLayout`, around 6255); handles retained to renderer destruction. | Fixed ABI layouts created once per `Gpu` (`vk_mobile.c:715–768`); special internal paths create separate layouts. | **Do not add a general map now.** There are no per-pipeline public layout descriptions to deduplicate. Reconsider if configurable layouts are introduced. |
| Pipeline layouts | Per-thread map keyed from set layouts (`GetOrAddPipelineLayout`, around 6283). | One shared public `VkPipelineLayout` per `Gpu` (`vk_mobile.c:769–776`), plus specialized internal layouts. | **Do not add a general map now.** A cache adds little when public pipelines already share a layout. If layouts become configurable, key/compare all layout-affecting state, including push ranges and stage flags. |
| Descriptor **sets/content** | `addDescriptorSet` creates a pool and a caller-owned array of sets; `updateDescriptorSet` updates them, `removeDescriptorSet` destroys the pool (around 6402–6565). This is explicit reuse, not the layout map above. | Per-pass content caches use resource handle generation, subresource/range and type; identical binds reuse snapshots, pools chain on overflow. Pass pools survive until the async frame fence retires (`vk_mobile.c:1619–1648, 4784–5028`). They are not shared across passes. | **Potential improvement, not yet justified:** measure allocations, writes, hits, overflow and CPU time first. If material, prototype immutable/reusable groups or frame-slot pool reuse with generation-aware invalidation and fence-protected lifetimes. Do not update or reset a set/pool still referenced by recorded or in-flight commands. |
| Render passes/framebuffers | Per-renderer/thread maps keyed by render-target properties and attachment identities (`cmdBindRenderTargets`, around 8000–8187). | Per-`Gpu` bounded render-pass, framebuffer and image-view caches (`vk_mobile.c:56–95, 3137–3270`), generation-aware invalidation and host regression tests. | **Already present.** Keep current complete key equality and invalidation; do not transplant hash-only lookup or per-thread maps. |
| Image views | Texture/render-target creation stores SRV/UAV/attachment views for reuse (around 5744–5777, 5966). | Bounded cross-pass view cache; uncached views have pass/fence lifetime (`cached_image_view`, `copy_pass_lifetime`). | **Already present.** Measure hit rates and misses before tuning capacity. |
| Static samplers | A per-thread map reuses samplers for immutable sampler layout declarations (`GetOrAddSampler`, around 6196). | Each `sampler_create` creates a Vulkan sampler; caller may reuse the returned handle. | **Optional later**, only if duplicate creation is measured. Dedup requires semantic keys, handle generations, refcounts, deferred destruction and bindless lifetime handling. |
| Driver pipeline cache | Wraps `VkPipelineCache` create/get/destroy (`addPipelineCache`, around 7510). | `GpuDesc.initial_pipeline_cache` seeds the cache, and `gpu_save_pipeline_cache` exports it (`vk_mobile.c:708, 2599`). `pipe_warm` separately stores live variants. | **Keep the planned optional app-side disk helper:** validate cache header/compatibility, bounded I/O, atomic replacement and clean fallback. Benchmark cold/warm startup on Android later; no speedup assumed. |

Forge uses per-thread maps because its command/pipeline creation supports a
broader multithreaded abstraction. `Gpu` operations in mobile require external
host synchronization, so duplicating that machinery does not create safe
parallel recording. Cache keys need collision-safe full comparison and must
cover all Vulkan-relevant fields and resource generations. GPU completion and
object lifetime matter independently of hashing. Retain the single-queue,
Vulkan 1.1 and bindful-first defaults; do not weaken barriers to get cache hits.
