// Synthetic bookkeeping checks, including capacity and arithmetic failure.
#include "../vk_mobile.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned forwarded_allocations, forwarded_frees;
VkResult __wrap_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *i,
                                 const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    (void)d; (void)i; (void)a; ++forwarded_allocations;
    *m=(VkDeviceMemory)(uintptr_t)9000; return VK_SUCCESS;
}
void __wrap_vkFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    (void)d; (void)m; (void)a; ++forwarded_frees;
}

static Gpu *make_tracker(void) {
    Gpu *g=calloc(1,sizeof *g); assert(g);
    g->memory_stats=calloc(1,sizeof *g->memory_stats); assert(g->memory_stats);
    g->memory_records=calloc(GPU_MEMORY_TRACK_CAPACITY,sizeof *g->memory_records); assert(g->memory_records);
    g->memory_properties.memoryTypeCount=2;
    g->memory_stats->tracking_enabled=true; g->memory_stats->counters_valid=true;
    return g;
}
static void dispose(Gpu *g) { free(g->memory_records); free(g->memory_stats); free(g); }
static VkDeviceMemory handle(uintptr_t x) { return (VkDeviceMemory)x; }
int main(void) {
    Gpu *g=make_tracker();
    VkMemoryAllocateInfo a={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=100,.memoryTypeIndex=0};
    memory_account_allocation(g,&a,VK_ERROR_OUT_OF_DEVICE_MEMORY,VK_NULL_HANDLE);
    assert(g->memory_stats->allocation_calls==1 && g->memory_stats->allocation_failures==1);
    memory_account_allocation(g,&a,VK_SUCCESS,handle(1));
    a.allocationSize=200; a.memoryTypeIndex=1;
    memory_account_allocation(g,&a,VK_SUCCESS,handle(2));
    assert(g->memory_stats->live_bytes==300 && g->memory_stats->peak_bytes==300 && g->memory_stats->live_allocations==2);
    assert(g->memory_stats->types[0].allocation_failures==1 && g->memory_stats->types[1].live_bytes==200);
    memory_account_free(g,handle(1));
    assert(g->memory_stats->live_bytes==200 && g->memory_stats->peak_bytes==300 && g->memory_stats->live_allocations==1);
    a.allocationSize=50; a.memoryTypeIndex=0;
    memory_account_allocation(g,&a,VK_SUCCESS,handle(3));
    memory_account_free(g,handle(3)); memory_account_free(g,handle(2));
    assert(g->memory_stats->counters_valid && !g->memory_stats->live_allocations && !g->memory_stats->live_bytes);
    memory_account_free(g,handle(999)); assert(!g->memory_stats->counters_valid);
    dispose(g);

    g=make_tracker(); a.allocationSize=1; a.memoryTypeIndex=0;
    for (uintptr_t i=1;i<=GPU_MEMORY_TRACK_CAPACITY;++i) memory_account_allocation(g,&a,VK_SUCCESS,handle(i));
    assert(g->memory_stats->counters_valid && g->memory_stats->live_allocations==GPU_MEMORY_TRACK_CAPACITY);
    memory_account_allocation(g,&a,VK_SUCCESS,handle(GPU_MEMORY_TRACK_CAPACITY+1));
    assert(!g->memory_stats->counters_valid);
    memory_account_free(g,handle(1)); assert(!g->memory_stats->counters_valid); // invalidity is sticky
    VkDeviceMemory extra=VK_NULL_HANDLE;
    assert(backend_allocate_memory(g,&a,&extra)==VK_SUCCESS && extra==handle(9000));
    backend_free_memory(g,extra);
    assert(forwarded_allocations==1 && forwarded_frees==1); // tracking never blocks Vulkan
    dispose(g);

    g=make_tracker(); g->memory_stats->live_bytes=UINT64_MAX;
    memory_account_allocation(g,&a,VK_SUCCESS,handle(1)); assert(!g->memory_stats->counters_valid);
    dispose(g);
    g=make_tracker(); g->memory_stats->types[0].allocation_calls=UINT64_MAX;
    memory_account_allocation(g,&a,VK_ERROR_OUT_OF_HOST_MEMORY,VK_NULL_HANDLE); assert(!g->memory_stats->counters_valid);
    dispose(g);
    g=make_tracker(); a.memoryTypeIndex=2;
    memory_account_allocation(g,&a,VK_SUCCESS,handle(1)); assert(!g->memory_stats->counters_valid);
    dispose(g);
    assert(!gpu_memory_stats(NULL,NULL));
    puts("memory accounting synthetic checks passed");
    return 0;
}
