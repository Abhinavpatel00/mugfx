// Directly exercises optional-layout/feature branches without pretending a
// software Vulkan device supports bindless descriptors.
#define VK_MOBILE_WITH_SPIRV_REFLECT
#include "vk_mobile.c"
#include <assert.h>
#include <stdlib.h>

static void load(ShaderSlot *s, const char *path) {
    FILE *f = fopen(path, "rb"); assert(f);
    assert(fseek(f, 0, SEEK_END) == 0); long n = ftell(f); assert(n > 0);
    assert(fseek(f, 0, SEEK_SET) == 0);
    void *bytes = malloc((size_t)n); assert(bytes);
    assert(fread(bytes, 1, (size_t)n, f) == (size_t)n); fclose(f);
    assert(spvReflectCreateShaderModule((size_t)n, bytes, &s->reflect) == SPV_REFLECT_RESULT_SUCCESS);
    free(bytes);
}
int main(int argc, char **argv) {
    assert(argc == 4);
    Gpu *g = calloc(1, sizeof *g); assert(g); g->descriptor_layout_count = 10;
    struct { SpvCapability capability; size_t offset; const char *feature; } cases[] = {
        {SpvCapabilityFloat64, offsetof(VkPhysicalDeviceFeatures, shaderFloat64), "shaderFloat64"},
        {SpvCapabilityInt16, offsetof(VkPhysicalDeviceFeatures, shaderInt16), "shaderInt16"},
        {SpvCapabilityClipDistance, offsetof(VkPhysicalDeviceFeatures, shaderClipDistance), "shaderClipDistance"},
        {SpvCapabilityGeometry, offsetof(VkPhysicalDeviceFeatures, geometryShader), "geometryShader"},
        {SpvCapabilitySampledImageArrayDynamicIndexing, offsetof(VkPhysicalDeviceFeatures, shaderSampledImageArrayDynamicIndexing), "shaderSampledImageArrayDynamicIndexing"},
        {SpvCapabilityStorageImageMultisample, offsetof(VkPhysicalDeviceFeatures, shaderStorageImageMultisample), "shaderStorageImageMultisample"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        SpvReflectCapability cap = {.value = cases[i].capability};
        SpvReflectShaderModule module = {.capability_count = 1, .capabilities = &cap};
        VkBool32 value = VK_TRUE;
        assert(!reflected_capabilities_supported(g, &module)); assert(strstr(gpu_error(g), cases[i].feature));
        memcpy((char *)&g->shader_features + cases[i].offset, &value, sizeof value);
        assert(reflected_capabilities_supported(g, &module));
        value = VK_FALSE; memcpy((char *)&g->shader_features + cases[i].offset, &value, sizeof value);
    }
    // Core-version and otherwise unclassified capabilities are not rejected by
    // the single-feature table just because a feature bit is disabled.
    SpvReflectCapability core_cap = {.value = SpvCapabilityStorageImageExtendedFormats};
    SpvReflectShaderModule core_module = {.capability_count = 1, .capabilities = &core_cap};
    assert(reflected_capabilities_supported(g, &core_module));
    ShaderSlot runtime = {0}, fixed = {0}, int64 = {0};
    load(&runtime, argv[1]); load(&fixed, argv[2]); load(&int64, argv[3]);
    PipeDesc d = {0};
    assert(!reflected_shader_compatible(g, &runtime, "main", SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT, &d));
    assert(strstr(gpu_error(g), "descriptor array"));
    g->bindless = true; g->sampled_capacity = 4; g->sampler_capacity = 2; g->storage_capacity = 2;
    assert(reflected_shader_compatible(g, &runtime, "main", SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT, &d));
    assert(reflected_shader_compatible(g, &fixed, "main", SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT, &d));
    g->sampled_capacity = 3;
    assert(!reflected_shader_compatible(g, &fixed, "main", SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT, &d));
    assert(strstr(gpu_error(g), "capacity 3"));
    assert(!reflected_capabilities_supported(g, &int64.reflect));
    assert(strstr(gpu_error(g), "shaderInt64"));
    g->shader_features.shaderInt64 = VK_TRUE;
    assert(reflected_capabilities_supported(g, &int64.reflect));
    assert(reflected_shader_compatible(g, &int64, "main", SPV_REFLECT_SHADER_STAGE_COMPUTE_BIT, &d));
    spvReflectDestroyShaderModule(&runtime.reflect); spvReflectDestroyShaderModule(&fixed.reflect);
    spvReflectDestroyShaderModule(&int64.reflect); free(g);
    puts("runtime reflection synthetic bindless and Int64 checks passed (no device coverage)");
}
