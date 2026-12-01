# Split telemetry: host A/B benchmark

This is a **synthetic host benchmark**, not an Android performance test. It
compares the current `vk_mobile.c` with a temporary control source made by
removing only the split-diagnostic metadata copies, reason counts, and result
aggregation. The `Pass` and `FrameStats` layouts and their zero-initialization
remain the same in both binaries. It therefore measures the incremental work
of those writes, **not** the cost of larger structures or all telemetry.
The temporary source is checked against exact expected code; the script fails
closed if the instrumentation changes, so re-audit the comparison when that
happens. No checked-in backend source is modified.

## Run

Requires Python 3, a C11 compiler, `glslangValidator`, Vulkan headers and the
loader, Khronos validation layer, a Vulkan device/driver with fragment storage
writes, and the initialized `mu_lib` submodule. No display is needed.

```sh
# Run from the repository root. Set VK_ICD_FILENAMES only to select a driver;
# this example forces Mesa software Vulkan rather than real GPU hardware.
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json \
  python3 mobile/bench/split_telemetry/run.py \
  --iterations 2000 --warmup 200 --repeats 11 \
  --json mobile/bench/split_telemetry/host_results.json
```

Each run executes two 8×8, single-attachment workloads: `plain` has two draws
without storage writes; `split` has two storage-writing draws, forcing a
continuation between them. Both variants render and read back expected pixels
and buffer results; they also check whether the split telemetry is present or
absent as expected. A short validation/synchronization-validation run precedes
the measurements for **both** binaries. The timed runs disable validation.

Each sample records both the calling thread's CPU time and elapsed wall time,
with setup, readbacks, and warm-up outside the timed loop. The backend's
headless passes are synchronous, so these numbers also include command
recording, Vulkan/driver calls and waits. Thread CPU does not include CPU work
on llvmpipe's other threads. This is not an isolated measurement of just a few
instructions, a production frame, or a mobile GPU. CPU scheduling, frequency,
cache effects and driver behavior may dominate the small difference.

The runner alternates control/enabled order by pair, reports medians and the
minimum/maximum paired percentage difference, and optionally writes all raw
samples, source hashes and environment information to JSON. A wide range or a
range crossing zero is evidence of noise, not a demonstrated win or loss.
For a strong conclusion, repeat under controlled conditions and use a workload
that resembles the application. Real Android profiling remains future work.

## Recorded sandbox run

`host_results.json` records one sandbox run on llvmpipe (LLVM 19.1.7), with
2,000 timed passes and 200 warm-up passes per workload in each of 11 pairs.
Median calling-thread CPU times were 27.09 µs/pass with diagnostics and
27.07 µs/pass without for the plain workload, and 52.92 µs/pass with and
51.73 µs/pass without for the split workload. The median *paired* differences
were +1.12% and +2.04%, respectively, but the paired ranges were -6.68% to
+133.41% and -20.39% to +21.45%. The spread is much larger than the median
signals: the results are inconclusive, not a portable performance guarantee.
