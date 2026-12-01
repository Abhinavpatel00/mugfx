# Optional POSIX pipeline-cache file helper

`pipeline_cache_file.c` is app-side code for Linux/Android POSIX filesystems;
it is **not** included in the default backend archive. Compile it into an app
that wants persistence, with the same `-I` paths as `vk_mobile.c`. The backend
provides `gpu_pipeline_cache_identity()` and `gpu_merge_pipeline_cache()`;
ordinary apps can continue using the existing `GpuDesc.initial_pipeline_cache`
and `gpu_save_pipeline_cache()` APIs without this helper.

```c
#include "vk_mobile.h"
#include "optional/pipeline_cache_file.h"

GpuDesc desc = {0}; /* plus the app's usual settings; leave initial cache empty */
Gpu *g = gpu_create(&desc);
if (!g) return; /* handle GPU creation failure in the surrounding function */

/* path is in an app-private directory; change tag to invalidate app caches */
uint64_t app_cache_version = 1;
MugfxCacheFileResult r = mugfx_cache_file_load(g, path, app_cache_version);
if (r != MUGFX_CACHE_FILE_OK) {
    /* Optionally log mugfx_cache_file_result_string(r), then continue normally. */
}

/* Create/warm and use pipelines. Later, before gpu_destroy: */
r = mugfx_cache_file_save(g, path, app_cache_version);
if (r != MUGFX_CACHE_FILE_OK) { /* Optionally log; persistence is best effort. */ }
if (!gpu_try_destroy(g)) { /* Gpu is still alive; handle and retry teardown. */ }
```

Loading after device creation checks the **actual selected physical device**,
then creates a temporary Vulkan cache and merges it into the existing cache;
it does not create a second GPU. Call it before creating pipelines if you want
the saved data available to their compilation. Missing, incompatible, corrupt,
oversized, unreadable or driver-rejected files do not make `gpu_create()` fail.
A Vulkan merge error leaves a valid destination cache, but Vulkan does not
promise its contents were unmodified on failure. The app may continue without
persistence. A successful import does **not** mean the driver used any entries
or that startup improved. Vulkan or a driver may ignore cache data.

The helper caps the payload at 16 MiB, verifies its version-one Vulkan header
(size, version, vendor, device and pipeline-cache UUID), and checks its own
versioned envelope against the current driver version, pointer size, endian,
application tag, length and a 64-bit checksum. The Vulkan header uses
little-endian fields. Unsupported future headers and sizes outside the limit
are skipped conservatively. The checksum detects many accidental corruptions,
**not deliberate tampering**. A matching header and checksum cannot prove
that the bytes originated unmodified from the driver. Only use files written by
this helper in trusted, app-private storage; do not import downloaded or
attacker-controlled cache data. Vulkan requires original cache data returned by
`vkGetPipelineCacheData`, and drivers may not safely handle arbitrary blobs.

Writes use a unique mode-0600 temporary file in the destination directory,
write all bytes, `fsync` the file, close, and rename over the destination.
Failures before rename remove the temporary file and leave the previous file
unchanged. The parent directory is not created or synced; atomic replacement
is not a guarantee of crash/power-loss durability. Concurrent writers are
last-rename-wins, not merged; apps should serialize or use distinct paths.
Symlink inputs and non-regular files are refused. The OS may evict cache files;
always treat persistence as optional. Save only during a lifecycle point where
Vulkan state is healthy, not after suspected device faults. All `Gpu` access
requires external host synchronization.

Run `make pipeline-cache-file-test` on Linux with glslangValidator, spirv-val,
the Vulkan loader, and validation layers. Unit tests cover file corruption,
compatibility and injected I/O errors, including preservation of the previous
file; integration tests round-trip real driver bytes and inject Vulkan cache
creation/merge failures in default and reflection builds, native and forced
Vulkan 1.1 on lavapipe. This is **not** Android-device validation. Cold/warm
Android startup and any actual benefit remain unmeasured.
