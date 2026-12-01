#define _POSIX_C_SOURCE 200809L
#include "../optional/pipeline_cache_file.c"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>

struct Gpu { int unused; };
static Gpu fake;
static GpuPipelineCacheIdentity identity = {.vendor_id=123, .device_id=456, .driver_version=789,
    .pipeline_cache_uuid={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16}};
static uint8_t blob[64];
static int merge_count, reject_merge, fail_gpu_save, fail_gpu_second_save, oversize_gpu_save, fail_write, fail_sync, fail_rename, short_writes, interrupted_write;
static int short_reads, interrupted_read, fail_read;
static void make_blob(void) {
    put32(blob,32); put32(blob+4,1);
    put32(blob+8,identity.vendor_id); put32(blob+12,identity.device_id);
    memcpy(blob+16,identity.pipeline_cache_uuid,16);
    for (unsigned i=32; i<sizeof blob; ++i) blob[i]=(uint8_t)i;
}
bool gpu_pipeline_cache_identity(const Gpu *g, GpuPipelineCacheIdentity *out) {
    if (g != &fake || !out) return false;
    *out = identity; return true;
}
size_t gpu_save_pipeline_cache(Gpu *g, void *out, size_t cap) {
    assert(g == &fake);
    if (fail_gpu_save) return 0;
    if (!out) return oversize_gpu_save ? (size_t)MUGFX_CACHE_FILE_MAX_PAYLOAD+1 : sizeof blob;
    if (fail_gpu_second_save) return 0;
    if (cap < sizeof blob) return sizeof blob;
    memcpy(out,blob,sizeof blob); return sizeof blob;
}
bool gpu_merge_pipeline_cache(Gpu *g, DataSpan input) {
    assert(g==&fake && input.size==sizeof blob && !memcmp(input.data,blob,sizeof blob));
    ++merge_count; return !reject_merge;
}
ssize_t __real_read(int, void *, size_t);
ssize_t __wrap_read(int fd, void *b, size_t n) {
    if (fail_read) { errno=EIO; return -1; }
    if (interrupted_read) { interrupted_read=0; errno=EINTR; return -1; }
    if (short_reads && n>3) n=3;
    return __real_read(fd,b,n);
}
ssize_t __real_write(int, const void *, size_t);
ssize_t __wrap_write(int fd, const void *b, size_t n) {
    if (fail_write) { errno=ENOSPC; return -1; }
    if (interrupted_write) { interrupted_write=0; errno=EINTR; return -1; }
    if (short_writes && n>3) n=3;
    return __real_write(fd,b,n);
}
int __real_fsync(int);
int __wrap_fsync(int fd) { if (fail_sync) { errno=EIO; return -1; } return __real_fsync(fd); }
int __real_rename(const char *, const char *);
int __wrap_rename(const char *a, const char *b) { if (fail_rename) { errno=EIO; return -1; } return __real_rename(a,b); }
static void no_temps(const char *dir) {
    DIR *d=opendir(dir); assert(d); struct dirent *entry;
    while ((entry=readdir(d))) assert(!strstr(entry->d_name, ".tmp."));
    closedir(d);
}
static void get_file(const char *path, uint8_t *p, size_t n) {
    FILE *f=fopen(path,"rb"); assert(f); assert(fread(p,1,n,f)==n); assert(fgetc(f)==EOF); assert(!fclose(f));
}
static void set_file(const char *path, const uint8_t *p, size_t n) {
    FILE *f=fopen(path,"wb"); assert(f); assert(fwrite(p,1,n,f)==n); assert(!fclose(f));
}
int main(void) {
    char dir[]="/tmp/mugfx-cache-test-XXXXXX"; assert(mkdtemp(dir));
    char path[256], linkpath[256], missing[256];
    snprintf(path,sizeof path,"%s/cache",dir); snprintf(linkpath,sizeof linkpath,"%s/link",dir);
    snprintf(missing,sizeof missing,"%s/missing",dir); make_blob();
    assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_NOT_FOUND);
    assert(mugfx_cache_file_load(NULL,path,42)==MUGFX_CACHE_FILE_INVALID_ARGUMENT);
    assert(mugfx_cache_file_save(&fake,missing,42)==MUGFX_CACHE_FILE_OK); assert(!unlink(missing));
    short_writes=1; interrupted_write=1;
    assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_OK);
    short_writes=0; no_temps(dir);
    uint8_t original[HEADER_SIZE+sizeof blob], data[sizeof original]; get_file(path,original,sizeof original);
    short_reads=1; interrupted_read=1;
    assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_OK && merge_count==1);
    short_reads=0; fail_read=1;
    assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_IO_ERROR); fail_read=0;
    assert(mugfx_cache_file_load(&fake,path,43)==MUGFX_CACHE_FILE_INCOMPATIBLE && merge_count==1);
    ++identity.driver_version; assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_INCOMPATIBLE); --identity.driver_version;
    identity.pipeline_cache_uuid[0]^=1; assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_INCOMPATIBLE); identity.pipeline_cache_uuid[0]^=1;
    const unsigned identity_offsets[] = {16,20,24,28,32,40,64};
    for (size_t i=0; i<sizeof identity_offsets/sizeof identity_offsets[0]; ++i) {
        memcpy(data,original,sizeof data); data[identity_offsets[i]] ^= 1;
        put64(data+56,hash(data,sizeof data)); set_file(path,data,sizeof data);
        assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_INCOMPATIBLE);
    }
    set_file(path,original,sizeof original);
    reject_merge=1; assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_GPU_ERROR); reject_merge=0;
    memcpy(data,original,sizeof data); data[HEADER_SIZE+40]^=1; set_file(path,data,sizeof data);
    assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_CORRUPT);
    memcpy(data,original,sizeof data); data[HEADER_SIZE+8]^=1; put64(data+56,hash(data,sizeof data)); set_file(path,data,sizeof data);
    assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_INCOMPATIBLE);
    memcpy(data,original,sizeof data); data[8]=2; put64(data+56,hash(data,sizeof data)); set_file(path,data,sizeof data);
    assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_CORRUPT);
    set_file(path,original,10); assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_CORRUPT);
    set_file(path,original,sizeof original); assert(symlink(path,linkpath)==0);
    assert(mugfx_cache_file_load(&fake,linkpath,42)==MUGFX_CACHE_FILE_IO_ERROR); assert(!unlink(linkpath));
    assert(!mkfifo(linkpath,0600));
    assert(mugfx_cache_file_load(&fake,linkpath,42)==MUGFX_CACHE_FILE_IO_ERROR); assert(!unlink(linkpath));
    int fd=open(missing,O_CREAT|O_RDWR,0600); assert(fd>=0);
    assert(!ftruncate(fd,(off_t)MUGFX_CACHE_FILE_MAX_PAYLOAD+HEADER_SIZE+1)); assert(!close(fd));
    assert(mugfx_cache_file_load(&fake,missing,42)==MUGFX_CACHE_FILE_CORRUPT); assert(!unlink(missing));
    fail_write=1; assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_IO_ERROR); fail_write=0;
    get_file(path,data,sizeof data); assert(!memcmp(data,original,sizeof data)); no_temps(dir);
    fail_sync=1; assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_IO_ERROR); fail_sync=0;
    get_file(path,data,sizeof data); assert(!memcmp(data,original,sizeof data)); no_temps(dir);
    fail_rename=1; assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_IO_ERROR); fail_rename=0;
    get_file(path,data,sizeof data); assert(!memcmp(data,original,sizeof data)); no_temps(dir);
    fail_gpu_save=1; assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_GPU_ERROR); fail_gpu_save=0;
    fail_gpu_second_save=1; assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_GPU_ERROR); fail_gpu_second_save=0;
    oversize_gpu_save=1; assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_GPU_ERROR); oversize_gpu_save=0;
    blob[0]^=1; assert(mugfx_cache_file_save(&fake,path,42)==MUGFX_CACHE_FILE_GPU_ERROR); blob[0]^=1;
    no_temps(dir); get_file(path,data,sizeof data); assert(!memcmp(data,original,sizeof data));
    assert(mugfx_cache_file_load(&fake,path,42)==MUGFX_CACHE_FILE_OK);
    assert(!unlink(path)); assert(!rmdir(dir));
    puts("pipeline cache file unit checks passed");
    return 0;
}
