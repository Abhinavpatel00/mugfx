// Host-only mocks: validates early rejection and borrowed-fd behavior, NOT
// actual AHardwareBuffer, Android external ownership, or sync_file semantics.
#define __ANDROID__ 1
#include "../vk_mobile.c"
#include <assert.h>
#include <unistd.h>
#include <sys/wait.h>
static HardwareBufferDescription description;
void AHardwareBuffer_describe(const struct AHardwareBuffer *buffer, HardwareBufferDescription *out) {
    (void)buffer; *out=description;
}
int main(void) {
    assert(wait_android_sync_fd(-1)); assert(!wait_android_sync_fd(-2));
    int fds[2]; assert(!pipe(fds)); int closed=fds[0]; close(fds[0]); assert(!wait_android_sync_fd(closed)); close(fds[1]);
    assert(!pipe(fds)); pid_t child=fork(); assert(child>=0);
    if(!child){close(fds[0]); char b='x'; if(write(fds[1],&b,1)!=1)_exit(1); close(fds[1]);_exit(0);}
    close(fds[1]); assert(wait_android_sync_fd(fds[0])); char b; assert(read(fds[0],&b,1)==1 && b=='x');
    close(fds[0]); int status; assert(waitpid(child,&status,0)==child && WIFEXITED(status) && !WEXITSTATUS(status));
    Gpu *g=gpu_create(&(GpuDesc){.enable_validation=true}); assert(g);
    g->hardware_buffer_enabled=true; g->external_ycbcr_copy=true;
    description=(HardwareBufferDescription){.width=4,.height=4,.layers=1,.usage=(UINT64_C(1)<<8)|(UINT64_C(1)<<14)};
    void *fake=&description;
    assert(!HANDLE_VALID(image_from_hardware_buffer(g,fake,"protected")));
    assert(strstr(gpu_error(g),"unprotected"));
    assert(!HANDLE_VALID(image_copy_hardware_buffer_rgba_fenced(g,fake,"protected",-1,NULL)));
    assert(strstr(gpu_error(g),"unprotected"));
    description.usage=UINT64_C(1)<<8; description.layers=2;
    assert(!HANDLE_VALID(image_from_hardware_buffer(g,fake,"layers")));
    assert(strstr(gpu_error(g),"single-layer"));
    assert(!HANDLE_VALID(image_copy_hardware_buffer_rgba_fenced(g,fake,"layers",-1,NULL)));
    assert(strstr(gpu_error(g),"single-layer"));
    gpu_destroy(g); puts("Android import early-rejection and borrowed-fd mock tests passed (not Android)"); return 0;
}
