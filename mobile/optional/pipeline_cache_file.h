#ifndef MUGFX_PIPELINE_CACHE_FILE_H
#define MUGFX_PIPELINE_CACHE_FILE_H

#include "vk_mobile.h"

// Optional POSIX (Linux/Android) app-side helper, not linked by the default
// backend. Files must live in a trusted, app-private directory. This is not
// authentication or a parser for attacker-controlled driver cache blobs.
#define MUGFX_CACHE_FILE_MAX_PAYLOAD (16u * 1024u * 1024u)
typedef enum MugfxCacheFileResult {
    MUGFX_CACHE_FILE_OK = 0,
    MUGFX_CACHE_FILE_NOT_FOUND,
    MUGFX_CACHE_FILE_INCOMPATIBLE,
    MUGFX_CACHE_FILE_CORRUPT,
    MUGFX_CACHE_FILE_IO_ERROR,
    MUGFX_CACHE_FILE_OUT_OF_MEMORY,
    MUGFX_CACHE_FILE_GPU_ERROR,
    MUGFX_CACHE_FILE_INVALID_ARGUMENT
} MugfxCacheFileResult;

// Load after gpu_create() and before warming pipelines. A miss or failure
// leaves the Gpu usable; ignore the result to proceed with the existing cache.
// The app_tag can invalidate caches across app/engine changes. Only a file
// written by this helper, from trusted unchanged driver-produced bytes, is a
// valid input. Host access to Gpu must be externally synchronized.
MugfxCacheFileResult mugfx_cache_file_load(Gpu *g, const char *path, uint64_t app_tag);
// Save when convenient, before gpu_destroy(). Replaces the file atomically on
// success via a same-directory temp file; parent directories are not created.
MugfxCacheFileResult mugfx_cache_file_save(Gpu *g, const char *path, uint64_t app_tag);
const char *mugfx_cache_file_result_string(MugfxCacheFileResult result);
#endif
