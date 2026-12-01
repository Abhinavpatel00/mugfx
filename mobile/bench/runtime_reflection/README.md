# Runtime reflection: host startup and binary-size benchmark

This is a **synthetic host comparison**, not an Android benchmark. The runner
compiles the same application and backend twice at `-O2`, once normally and
once with `VK_MOBILE_WITH_SPIRV_REFLECT` and the pinned SPIRV-Reflect source.
It reports both full and stripped executable file sizes. These are sizes of
this particular dynamically linked Linux executable, not APK sizes, library
sizes in every application, resident memory, or peak allocations.

## Run

From the repository root, with Python 3, a C11 compiler, GNU-compatible `strip`,
`glslangValidator`, `spirv-val`, Vulkan headers and loader, the Khronos
validation layer, initialized `mu_lib`, and a Vulkan 1.1+ driver:

```sh
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json \
  python3 mobile/bench/runtime_reflection/run.py --count 80 --repeats 15 \
  --json mobile/bench/runtime_reflection/host_results.json
```

The Linux runner links `libvulkan.so.1`. Each fresh process creates a GPU,
loads **80 copies of one 1,052-byte compute shader from memory**, creates one
compute pipeline per shader, destroys the pipelines, and destroys the GPU.
Inputs are compiled to Vulkan 1.1 SPIR-V and passed through `spirv-val`.
The loads and pipeline creations are timed separately, in aggregate. GPU
creation, the sum of those three startup phases, and destruction are reported
as well. Wall time uses a monotonic clock; thread CPU time excludes work on
other threads. File reading, process launch and shader compilation are outside
the timed regions. The sum of measured phases excludes gaps between them;
it is not an end-to-end application startup measurement.

Each binary first runs a small validation-layer/synchronization-validation
smoke test. The timed runs have validation disabled, after two untimed warm-up
processes per binary. Control/reflection order alternates each pair. A fresh
in-memory Vulkan pipeline cache is created per process, but the repeated shader
can be cached *within* a run. The runner sets `MESA_SHADER_CACHE_DISABLE=true`
to disable Mesa's persistent shader disk cache; other drivers may ignore it or
have other caches. CPU contention, compiler choice, device and driver can all
affect results. The JSON contains raw paired samples, sizes, flags, source and
shader hashes, and environment details. No backend source is modified.

## Recorded sandbox run

The checked-in `host_results.json` records an earlier backend snapshot (see its
source hashes), before the optional pipeline-cache merge and upload-ticket APIs
were added. It
records 15 alternating pairs on llvmpipe
(LLVM 19.1.7) on an Intel Xeon virtual CPU, using GCC 14.2 and the exact
synthetic workload above. Median shader-load wall time for 80 modules was
0.124 ms without reflection and 0.606 ms with it: about 6.0 microseconds
additional per load from the difference of medians in this sample. The median
paired percentage was +375.52% (range +295.67% to +553.08%); the high
percentage reflects a very small control time. Pipeline wall-time medians were
8.023 and 8.193 ms; the paired range was -4.92% to +53.35%, so this run does
not establish a precise pipeline-time overhead. The summed measured startup
phase medians were 50.525 and 50.331 ms, with paired differences from -7.20%
to +21.14%; overall startup impact is inconclusive under this noise.

The stripped executables were 146,696 and 208,176 bytes respectively, a
61,480-byte increase for this build (about 41.9%). Different optimization,
link-time garbage collection, shader complexity, shader count, hardware and
application code can substantially change both time and size. Reflection
metadata memory use was not measured. Do not extrapolate these numbers to
phones; real Android measurements remain future work. Offline validation and
Vulkan validation layers remain complementary to runtime reflection.
