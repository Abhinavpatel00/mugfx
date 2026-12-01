# Host bindful descriptor behavior

This is a reproducible Linux host-side *measurement*, not a proposed descriptor cache or an Android benchmark. It does not change `vk_mobile` or Pulse. The benchmark links the unmodified backend with GNU linker `--wrap` counters for the backend's direct Vulkan calls, then uses the existing always-bindful public API. No production telemetry is added.

## Run

Requires Python 3, a C compiler and GNU-compatible linker, glslangValidator, the Vulkan loader (`libvulkan.so.1`), a Vulkan device/ICD, and `VK_LAYER_KHRONOS_validation` with synchronization validation support. From the repository root, for example:

```sh
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json \
  python3 mobile/bench/descriptor_behavior/run.py --iterations 100 --repeats 5 \
  --json mobile/bench/descriptor_behavior/my_results.json
```

Or run `make -C mobile descriptor-bench` for the defaults without saving results. The script compiles temporary shaders and both the native backend and a temporary copy forced to request Vulkan 1.1. It asserts that the latter negotiated 1.1. It first runs each binary with validation and synchronization validation enabled, checks output for validation errors, and then measures separately without validation. It records raw results, source hashes, ICD and environment metadata in JSON. The validation layers must be installed; failure to create a validation-enabled GPU fails the run. A successful validation run is not a proof of correctness on other drivers.

## Workloads and interpretation

* `pulse_like`: 10 warm-up pairs followed by the requested measured pairs. One 8×8 offscreen scene pass binds a storage buffer, then a composite pass binds the scene image, sampler and same storage buffer; each draws once. A final image readback checks rendering. This mirrors Pulse's binding *pattern*, not its shaders, resolution, swapchain, frame loop, audio upload, pacing, or async frame mode. Passes are synchronous and each submits and waits, so CPU/wall times encompass pass setup, resource state tracking, Vulkan recording, submission, waiting and teardown—not descriptor cost alone. Ten warm-ups exclude initial graphics/pipeline creation.
* `hot` and `alternating`: one compute pass repeatedly binds one or two ranges; `churn_80` and `churn_160` cycle through 80 and 160 aligned ranges four times. `spill_1100` binds 1,100 distinct ranges once. These are synthetic recording stressors, **not Pulse**; they issue no dispatch. The current pass buffer cache has 128 entries and does not evict when full; the benchmark verifies expected allocation counts. The low hit rate above 128 is not a claim about real workloads.
* `injected_overflow` intercepts the ninth allocation and returns `VK_ERROR_OUT_OF_POOL_MEMORY` without calling the driver. The benchmark verifies a second pool and a successful submit; this tests the retry path under deterministic injection, not a natural driver allocation failure. `spill_1100` measures what the driver actually does; it does not assume `maxSets` exhaustion is enforced.

`app_bind_calls` is known from the workload; `inferred_cache_hits = app_bind_calls - successful descriptor-set allocations` only applies to these successful workloads, which assert the expected allocations and submissions. It is not a direct internal cache counter and includes repeated binds skipped because the same set is already bound. Descriptor writes and updates are wrapper counts; all workload writes here contain one descriptor. `vk_bind_calls` includes backend bindless-table setup where enabled, not just the app's bindful calls. Pool counts and sizes are create-info requests, not actual driver memory use. Pool destroys are measured within these synchronous passes and cannot establish asynchronous retirement behavior.

Timing uses calling-thread CPU time and elapsed monotonic time. Both include the instrumented wrappers, while wall time can include waits, scheduling and software rendering. There is no uninstrumented control, no timing decomposition and no randomized paired A/B; native and forced-1.1 are different configurations, not a controlled comparison. Do not interpret timings as a descriptor-only cost, a measured optimization opportunity, or a GPU/mobile performance result.

## Saved sample and decision

`host_results.json` contains five unvalidated measurement runs per mode, each with 100 measured pairs, preceded by validation runs. It is a source-hashed historical snapshot from before the opt-in memory-accounting API was added. On llvmpipe (LLVM 19.1.7), native negotiated 1.3 and enabled descriptor indexing; forced mode negotiated 1.1 and did not. In both modes each pair created and destroyed four pools (two storage, one sampled image, one sampler), allocated four sets, wrote four descriptors and had zero inferred cache hits. No natural pool exhaustion was observed, including 1,100 sets requested from a pool with `maxSets=1024`; the injected path reported one overflow and two pools. In the native configuration the sampled and sampler pool requests were 4,096 and 2,048 descriptors respectively, versus 256 each in forced 1.1; these are configured pool capacities, not actual memory consumption.

For those 100 pairs the median calling-thread CPU time was 9.01 ms native and 8.38 ms forced 1.1; median wall time was 32.83 ms and 30.21 ms respectively. The five runs were noisy (native CPU 7.15–9.91 ms; forced CPU 6.81–8.53 ms), and the two modes are not a paired experiment. No improvement or cross-device ranking follows. Raw per-run stress timings and all count fields are in the JSON.

**Decision:** Do not introduce cross-pass descriptor reuse or change pool/allocation strategy from these synthetic counts. Reuse would require bounded ownership, GPU-completion retirement, handle generation and image resize invalidation, and failure handling, plus tests for synchronous and asynchronous frames. First profile actual Pulse on Android; the application remains bindful regardless of backend indexing capability.
