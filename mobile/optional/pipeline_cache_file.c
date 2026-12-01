#define _POSIX_C_SOURCE 200809L
#include "pipeline_cache_file.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>

#define HEADER_SIZE 72u
static const uint8_t magic[8] = {'M','U','G','F','X','P','C','1'};
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint64_t get64(const uint8_t *p) { return get32(p) | ((uint64_t)get32(p + 4) << 32); }
static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (i * 8));
}
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
// FNV-1a detects common accidental corruption. It is not a MAC or signature.
static uint64_t hash(const uint8_t *p, size_t n) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; ++i) {
        // Checksum field is treated as zero, including while verifying.
        uint8_t b = (i >= 56 && i < 64) ? 0 : p[i];
        h = (h ^ b) * UINT64_C(1099511628211);
    }
    return h;
}
static uint32_t endian_tag(void) { uint32_t n = 1; return *(const uint8_t *)&n ? 1u : 2u; }
static bool driver_header(const uint8_t *p, size_t n, const GpuPipelineCacheIdentity *id) {
    if (n < 32) return false;
    return get32(p) == 32 && get32(p + 4) == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
        get32(p + 8) == id->vendor_id && get32(p + 12) == id->device_id &&
        !memcmp(p + 16, id->pipeline_cache_uuid, VK_UUID_SIZE);
}
static bool read_all(int fd, uint8_t *p, size_t n) {
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += (size_t)r; n -= (size_t)r;
    }
    return true;
}
static bool write_all(int fd, const uint8_t *p, size_t n) {
    while (n) {
        ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += (size_t)r; n -= (size_t)r;
    }
    return true;
}
MugfxCacheFileResult mugfx_cache_file_load(Gpu *g, const char *path, uint64_t app_tag) {
    GpuPipelineCacheIdentity id;
    if (!g || !path || !*path || !gpu_pipeline_cache_identity(g, &id)) return MUGFX_CACHE_FILE_INVALID_ARGUMENT;
    // O_NONBLOCK prevents a FIFO at the cache path from hanging before fstat.
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? MUGFX_CACHE_FILE_NOT_FOUND : MUGFX_CACHE_FILE_IO_ERROR;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); return MUGFX_CACHE_FILE_IO_ERROR; }
    if (st.st_size < (off_t)(HEADER_SIZE + 32) || st.st_size > (off_t)(HEADER_SIZE + MUGFX_CACHE_FILE_MAX_PAYLOAD)) {
        close(fd); return MUGFX_CACHE_FILE_CORRUPT;
    }
    size_t n = (size_t)st.st_size;
    uint8_t *data = malloc(n);
    if (!data) { close(fd); return MUGFX_CACHE_FILE_OUT_OF_MEMORY; }
    bool read_ok = read_all(fd, data, n);
    uint8_t extra;
    ssize_t tail;
    do { tail = read(fd, &extra, 1); } while (tail < 0 && errno == EINTR);
    if (close(fd) || !read_ok || tail != 0) { free(data); return MUGFX_CACHE_FILE_IO_ERROR; }
    MugfxCacheFileResult result = MUGFX_CACHE_FILE_CORRUPT;
    if (memcmp(data, magic, 8) || get32(data + 8) != 1 || get32(data + 12) != n - HEADER_SIZE ||
        get32(data + 36) != 0 || hash(data, n) != get64(data + 56)) goto done;
    if (get32(data + 16) != id.vendor_id || get32(data + 20) != id.device_id ||
        get32(data + 24) != id.driver_version || get32(data + 28) != sizeof(void *) ||
        get32(data + 32) != endian_tag() || memcmp(data + 40, id.pipeline_cache_uuid, VK_UUID_SIZE) ||
        get64(data + 64) != app_tag || !driver_header(data + HEADER_SIZE, n - HEADER_SIZE, &id)) {
        result = MUGFX_CACHE_FILE_INCOMPATIBLE; goto done;
    }
    result = gpu_merge_pipeline_cache(g, (DataSpan){data + HEADER_SIZE, (uint32_t)(n - HEADER_SIZE)}) ?
        MUGFX_CACHE_FILE_OK : MUGFX_CACHE_FILE_GPU_ERROR;
done:
    free(data); return result;
}
MugfxCacheFileResult mugfx_cache_file_save(Gpu *g, const char *path, uint64_t app_tag) {
    GpuPipelineCacheIdentity id;
    if (!g || !path || !*path || !gpu_pipeline_cache_identity(g, &id)) return MUGFX_CACHE_FILE_INVALID_ARGUMENT;
    size_t n = gpu_save_pipeline_cache(g, NULL, 0);
    if (n < 32 || n > MUGFX_CACHE_FILE_MAX_PAYLOAD) return MUGFX_CACHE_FILE_GPU_ERROR;
    uint8_t *data = calloc(1, HEADER_SIZE + n);
    if (!data) return MUGFX_CACHE_FILE_OUT_OF_MEMORY;
    size_t written = gpu_save_pipeline_cache(g, data + HEADER_SIZE, n);
    if (written != n || !driver_header(data + HEADER_SIZE, n, &id)) { free(data); return MUGFX_CACHE_FILE_GPU_ERROR; }
    memcpy(data, magic, 8); put32(data + 8, 1); put32(data + 12, (uint32_t)n);
    put32(data + 16, id.vendor_id); put32(data + 20, id.device_id); put32(data + 24, id.driver_version);
    put32(data + 28, sizeof(void *)); put32(data + 32, endian_tag());
    memcpy(data + 40, id.pipeline_cache_uuid, VK_UUID_SIZE); put64(data + 64, app_tag);
    put64(data + 56, hash(data, HEADER_SIZE + n));
    size_t path_len = strlen(path);
    if (path_len > SIZE_MAX - sizeof ".tmp.XXXXXX") { free(data); return MUGFX_CACHE_FILE_INVALID_ARGUMENT; }
    char *tmp = malloc(path_len + sizeof ".tmp.XXXXXX");
    if (!tmp) { free(data); return MUGFX_CACHE_FILE_OUT_OF_MEMORY; }
    memcpy(tmp, path, path_len); memcpy(tmp + path_len, ".tmp.XXXXXX", sizeof ".tmp.XXXXXX");
    int fd = mkstemp(tmp);
    if (fd < 0) { free(tmp); free(data); return MUGFX_CACHE_FILE_IO_ERROR; }
    bool ok = fcntl(fd, F_SETFD, FD_CLOEXEC) != -1;
    if (ok) ok = write_all(fd, data, HEADER_SIZE + n);
    if (ok && fsync(fd)) ok = false;
    if (close(fd)) ok = false;
    if (ok && rename(tmp, path)) ok = false;
    if (!ok) unlink(tmp);
    free(tmp); free(data);
    return ok ? MUGFX_CACHE_FILE_OK : MUGFX_CACHE_FILE_IO_ERROR;
}
const char *mugfx_cache_file_result_string(MugfxCacheFileResult r) {
    switch (r) {
    case MUGFX_CACHE_FILE_OK: return "ok";
    case MUGFX_CACHE_FILE_NOT_FOUND: return "not found";
    case MUGFX_CACHE_FILE_INCOMPATIBLE: return "incompatible";
    case MUGFX_CACHE_FILE_CORRUPT: return "corrupt or unsupported file";
    case MUGFX_CACHE_FILE_IO_ERROR: return "file I/O error";
    case MUGFX_CACHE_FILE_OUT_OF_MEMORY: return "out of memory";
    case MUGFX_CACHE_FILE_GPU_ERROR: return "GPU cache error";
    case MUGFX_CACHE_FILE_INVALID_ARGUMENT: return "invalid argument";
    }
    return "unknown result";
}
