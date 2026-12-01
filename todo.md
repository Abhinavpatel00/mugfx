# Mobile backend improvement checklist

This checklist is ordered by dependency and risk. Preserve the Vulkan 1.1 baseline, the single-queue/bindful-first defaults, and existing public behavior unless a change explicitly says otherwise.

**Sandbox constraint:** Android device access is unavailable. Tasks marked **[Future: Android access]** are deferred and do not block host-side implementation. Software Vulkan, Xvfb, and mocked Android tests can check host behavior but do not establish Android device correctness or performance. Do not make device-specific performance claims until measured on real hardware.

## 1. Establish a trustworthy baseline

- [x] Clarify the relationship between `mobile/pass_cache.c` and the caches used by `vk_mobile.c`; document why the independent sketch remains in the archive.
- [x] Add a headless regression test for runtime render-pass/framebuffer reuse, attachment-key separation and invalidation on image destruction.
- [x] Add host runtime-cache coverage for swapchain resize and invalidation after asynchronous frame submissions, including wait-before-destruction and resized-image readback (Xvfb + lavapipe). Actual GPU overlap is not guaranteed by this test.
- [x] Run the host and Vulkan regression tests on Mesa lavapipe with synchronization validation. The forced Vulkan 1.1 run skipped one depth-resolve case because the required feature combination was unavailable. Android-named mock tests are not real Android coverage.
- [x] Correct recent cache-file and async-upload test runners: `MESA_VK_VERSION_OVERRIDE=1.1` was ignored on this lavapipe build, so earlier second runs were actually 1.3. Rerun both against a temporary backend forced to request 1.1, with assertions on the negotiated version; they passed.
- [ ] **[Future: Android access]** Create and run a repeatable Android device test/reporting harness for GPU/driver capabilities, validation results, explicit skips, rendering/readback, and lifecycle transitions.
- [ ] **[Future: Android access]** Test AHardwareBuffer import and real sync-file ownership on Android hardware; host mocks do not count as device coverage.

## 2. Measure without changing the workload

- [x] Add per-frame-slot GPU timestamp query ranges and deferred result collection so timestamp profiling can coexist with asynchronous frames on supported devices. Pipeline statistics still force synchronous frames.
- [x] Report CPU/GPU timings and frame association with explicit GPU-availability flags; host tests cover query/frame-slot lifetimes, failure paths, and the synchronous fallback.
- [x] Add wait-call telemetry and explicit availability flags for pipeline statistics and the unmeasured tile-bandwidth fields; cover success, errors, retries, reset boundaries, and sync/async modes on the host.
- [x] Add bounded pass-split diagnostics and caller-declared attachment metadata without weakening synchronization; report overflow and separate split reasons. No bandwidth estimate is supplied.
- [x] Measure split-diagnostic incremental write overhead with a repeatable headless host A/B benchmark (`mobile/bench/split_telemetry`). The lavapipe samples were noisy and inconclusive; do not extrapolate to phones or attribute all structural overhead to the benchmark.
- [ ] **[Future: Android access]** Measure split-diagnostic overhead on representative Android devices and workloads; no performance benefit is claimed.
- [ ] **[Future: Android access]** Measure Pulse with existing synchronous and asynchronous modes on real hardware before changing Android presentation.
- [ ] **[Future: Android access]** Validate asynchronous profiling, query lifetimes, pass-split diagnostics and their overhead on real Android GPUs.

## 3. Improve correctness and startup

- [x] Add optional offline SPIR-V checks for the public descriptor ABI, shader stages, push constants, and a conservative capability profile, with positive and negative host tests. Real device features, resource declarations and pipeline compatibility still require application/device validation.
- [x] Compare The Forge's Vulkan descriptor, pipeline-layout, render-pass, framebuffer, sampler and pipeline caches with the mobile implementation; record decisions in `mobile/FORGE_CACHE_REVIEW.md`.
- [x] Add an opt-in runtime SPIRV-Reflect build with partial shader/pipeline compatibility checks, preserving default behavior. Host tests cover entry overrides, fixed layouts, specialization-sized descriptor arrays, push ranges, shader-module creation failure, input attachments and warmed variants; bindless and Int64 branches have synthetic tests only. Document limitations.
- [x] Extend opt-in reflection with selected module-wide core-feature capability checks before Vulkan shader-module creation, and flat scalar/vector vertex input location/type checks before pipeline creation. Cover positive/negative and cleanup paths on the host; document limitations.
- [x] Validate flat scalar/vector vertex-to-fragment interfaces by location and type in the opt-in reflection path; aggregates remain outside this check, and reflection is not full validation.
- [ ] Extend reflection coverage to complex vertex inputs (matrices, arrays, and interface blocks) where reliably verifiable; many feature requirements remain the caller's responsibility.
- [ ] **[Future: Android access]** Validate runtime reflection and failure paths on real Android devices.
- [x] Measure runtime reflection startup and binary-size impact with a reproducible host A/B benchmark (`mobile/bench/runtime_reflection`). The synthetic llvmpipe results are workload-specific; overall startup differences were noisy. Keep offline validation and validation-layer testing as complementary checks.
- [ ] **[Future: Android access]** Measure runtime reflection startup, binary size and memory on representative Android apps/devices.
- [x] Add an optional POSIX app-side persistent pipeline-cache helper with bounded I/O, compatibility/corruption checks, atomic replacement, and best-effort fallback. Host unit and Vulkan integration tests cover failures; trusted app-private files only. No cache-hit or performance claim.
- [ ] **[Future: Android access]** Validate the persistent cache helper on Android storage and drivers, including lifecycle and driver updates.
- [ ] **[Future: Android access]** Benchmark pipeline-cache cold/warm startup on Android devices.
- [ ] **[Future: Android access]** Evaluate optional Android frame pacing against a measured baseline; preserve plain Vulkan presentation and test Android lifecycle/swapchain changes.

## 4. Scale deliberately

- [x] Add opt-in single-queue completion tickets for standalone buffer uploads, with copied source staging, bounded resources, destination barriers/lifetimes and checked teardown. Host tests cover a 20 MiB-plus upload, frame interleaving and injected failures; no Android or performance claim.
- [x] Evaluate image, copy and arena-backed upload-ticket extensions and record required lifetimes, dependencies, failure semantics and tests in `mobile/ASYNC_TRANSFER_REVIEW.md`. No Pulse workload or measurement currently justifies an extension; preserve the synchronous paths. Host tests now cover rejection of persistent/transient arena aliases and stale frame ranges.
- [ ] **[Future: demonstrated need]** Reconsider specific async transfer extensions only with a concrete workload and the corresponding design and tests; Android performance/device validation requires Android access.
- [ ] **[Future: Android access]** Validate asynchronous buffer-upload tickets, noncoherent memory and device-loss/teardown behavior on real Android drivers.
- [x] Decide against a generic GPU policy layer: Pulse uses bindful bindings, so this abstraction adds unnecessary choices and has been removed. Keep the application bindful; use direct capability checks only when a concrete feature needs them.
- [x] Measure host bindful descriptor allocations, updates, inferred pass-local cache hits and overflow handling (`mobile/bench/descriptor_behavior`); native and forced Vulkan 1.1 lavapipe validation passed. Synthetic workloads and timings do not establish descriptor-only cost or Android performance. No cross-pass cache or allocation change justified yet.
- [x] Add opt-in bounded per-memory-type allocation accounting and always-available heap/type metadata (`gpu_memory_stats()`); preserve allocation selection/defaults. Native and forced-1.1 lavapipe validation covers buffers, images, upload retirement, injected allocation/bind/map failures and frame interleaving; synthetic tests cover table/counter overflow. Driver budget/residency and Android imports remain unmeasured.
- [ ] **[Future: Android access]** Measure upload performance, bindful descriptor behavior, and memory policies on Android hardware; compare UMA and discrete devices where available before changing defaults.

## 5. Defer unless measurements justify complexity

- [ ] Evaluate multiple queues and parallel command recording only for a demonstrated bottleneck, with a Vulkan 1.1 fallback and explicit ownership/synchronization tests.
- [ ] **[Future: Android access]** Verify any queue or synchronization changes on real Android devices before claiming mobile performance or correctness.
- [ ] Do not replace the mobile API with The Forge's cross-platform abstraction, force bindless, or remove conservative synchronization without proof of correctness and measured benefit.
