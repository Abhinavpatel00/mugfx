#include "vk_mobile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned compute_creations, graphics_creations, shader_creations;
static int reject_next_module;
VkResult __real_vkCreateShaderModule(VkDevice, const VkShaderModuleCreateInfo *, const VkAllocationCallbacks *, VkShaderModule *);
VkResult __wrap_vkCreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *i, const VkAllocationCallbacks *a, VkShaderModule *m) {
    ++shader_creations;
    if (reject_next_module) { reject_next_module = 0; return VK_ERROR_OUT_OF_HOST_MEMORY; }
    return __real_vkCreateShaderModule(d, i, a, m);
}
VkResult __real_vkCreateComputePipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo *, const VkAllocationCallbacks *, VkPipeline *);
VkResult __real_vkCreateGraphicsPipelines(VkDevice, VkPipelineCache, uint32_t, const VkGraphicsPipelineCreateInfo *, const VkAllocationCallbacks *, VkPipeline *);
VkResult __wrap_vkCreateComputePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *i, const VkAllocationCallbacks *a, VkPipeline *p) {
    ++compute_creations; return __real_vkCreateComputePipelines(d, c, n, i, a, p);
}
VkResult __wrap_vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *i, const VkAllocationCallbacks *a, VkPipeline *p) {
    ++graphics_creations; return __real_vkCreateGraphicsPipelines(d, c, n, i, a, p);
}

int main(int argc, char **argv) {
    assert(argc == 17);
    Gpu *g = gpu_create(&(GpuDesc){.enable_validation = true}); assert(g);
    unsigned modules_before = shader_creations;
    assert(!shader_load_path(g, argv[10], STAGE_COMPUTE));
    assert(strstr(gpu_error(g), "shaderFloat64"));
    assert(shader_creations == modules_before); // invalid capability never reaches the driver
    reject_next_module = 1;
    assert(!shader_load_path(g, argv[1], STAGE_COMPUTE));
    assert(strstr(gpu_error(g), "vkCreateShaderModule"));
    ShaderId good = shader_load_path(g, argv[1], STAGE_COMPUTE);
    ShaderId bad_binding = shader_load_path(g, argv[2], STAGE_COMPUTE);
    ShaderId bad_type = shader_load_path(g, argv[3], STAGE_COMPUTE);
    ShaderId bad_push = shader_load_path(g, argv[4], STAGE_COMPUTE);
    ShaderId spec = shader_load_path(g, argv[5], STAGE_COMPUTE);
    ShaderId vert = shader_load_path(g, argv[6], STAGE_VERTEX);
    ShaderId frag = shader_load_path(g, argv[7], STAGE_FRAGMENT);
    ShaderId input = shader_load_path(g, argv[8], STAGE_FRAGMENT);
    ShaderId multi = shader_load_path(g, argv[9], STAGE_COMPUTE);
    ShaderId wrong_stage = shader_load_path(g, argv[7], STAGE_COMPUTE);
    assert(good && bad_binding && bad_type && bad_push && spec && vert && frag && input && multi && wrong_stage);
    Pipe p = pipe_compute(g, good); assert(HANDLE_VALID(p)); assert(compute_creations == 1);
    pipe_destroy(g, p);
    unsigned before = compute_creations;
    assert(!HANDLE_VALID(pipe_compute(g, bad_binding))); assert(strstr(gpu_error(g), "descriptor set 3 binding 1"));
    assert(!HANDLE_VALID(pipe_compute(g, bad_type))); assert(strstr(gpu_error(g), "incompatible descriptor"));
    assert(!HANDLE_VALID(pipe_compute(g, bad_push))); assert(strstr(gpu_error(g), "push-constant"));
    assert(!HANDLE_VALID(pipe_create(g, &(PipeDesc){.compute = good, .compute_entry = "not_an_entry"})));
    assert(strstr(gpu_error(g), "entry point"));
    assert(!HANDLE_VALID(pipe_compute(g, wrong_stage))); assert(strstr(gpu_error(g), "stage mismatch"));
    assert(compute_creations == before);
    assert(!HANDLE_VALID(pipe_compute(g, multi))); assert(strstr(gpu_error(g), "binding 1"));
    assert(compute_creations == before);
    p = pipe_create(g, &(PipeDesc){.compute = multi, .compute_entry = "other"});
    if (!HANDLE_VALID(p)) { fprintf(stderr, "entry override: %s\n", gpu_error(g)); return 1; }
    assert(compute_creations == before + 1); pipe_destroy(g, p); before = compute_creations;
    PipeDesc sc = {.compute = spec, .spec_count = 1, .spec_constants = {{.id = 0, .value = 2}}};
    assert(!HANDLE_VALID(pipe_create(g, &sc))); assert(strstr(gpu_error(g), "descriptor array"));
    assert(compute_creations == before);
    sc.spec_constants[0].value = 1;
    p = pipe_create(g, &sc); if (!HANDLE_VALID(p)) { fprintf(stderr, "valid spec: %s\n", gpu_error(g)); return 1; }
    assert(compute_creations == before + 1); pipe_destroy(g, p);
    DrawState state = draw_state_opaque(SC_1, CULL_NONE);
    PipeDesc graphics = {.vertex = vert, .fragment = frag, .state = state,
        .format = {.colors = {FMT_RGBA8_UNORM}, .color_count = 1}};
    ShaderId attr_float = shader_load_path(g, argv[11], STAGE_VERTEX);
    ShaderId attr_uint = shader_load_path(g, argv[12], STAGE_VERTEX); assert(attr_float && attr_uint);
    ShaderId interface_vertex = shader_load_path(g, argv[13], STAGE_VERTEX);
    ShaderId interface_match = shader_load_path(g, argv[14], STAGE_FRAGMENT);
    ShaderId interface_location = shader_load_path(g, argv[15], STAGE_FRAGMENT);
    ShaderId interface_type = shader_load_path(g, argv[16], STAGE_FRAGMENT);
    assert(interface_vertex && interface_match && interface_location && interface_type);
    PipeDesc va = graphics; va.vertex = attr_float;
    before = graphics_creations;
    assert(!HANDLE_VALID(pipe_create(g, &va))); assert(strstr(gpu_error(g), "missing vertex attribute"));
    va.vertex_layout.strides[0] = 8; va.vertex_layout.attrib_count = 1;
    va.vertex_layout.attribs[0] = (VertexAttrib){.location=0, .binding=0, .format=ATTR_UINT8x4};
    assert(!HANDLE_VALID(pipe_create(g, &va))); assert(strstr(gpu_error(g), "incompatible vertex attribute"));
    assert(graphics_creations == before);
    va.vertex_layout.attribs[0].format = ATTR_FLOAT32x2;
    p = pipe_create(g, &va); assert(HANDLE_VALID(p)); pipe_destroy(g, p);
    va.vertex = attr_uint; before = graphics_creations;
    assert(!HANDLE_VALID(pipe_create(g, &va))); assert(strstr(gpu_error(g), "incompatible vertex attribute"));
    assert(graphics_creations == before);
    va.vertex_layout.attribs[0].format = ATTR_UINT8x4;
    p = pipe_create(g, &va); assert(HANDLE_VALID(p)); pipe_destroy(g, p);
    PipeDesc interface_pipe = graphics;
    interface_pipe.vertex = interface_vertex;
    interface_pipe.fragment = interface_match;
    p = pipe_create(g, &interface_pipe); assert(HANDLE_VALID(p)); pipe_destroy(g, p);
    before = graphics_creations;
    interface_pipe.fragment = interface_location;
    assert(!HANDLE_VALID(pipe_create(g, &interface_pipe)));
    assert(strstr(gpu_error(g), "missing vertex output at location 1"));
    assert(graphics_creations == before);
    interface_pipe.fragment = interface_type;
    assert(!HANDLE_VALID(pipe_create(g, &interface_pipe)));
    assert(strstr(gpu_error(g), "interface mismatch at location 0"));
    assert(graphics_creations == before);
    p = pipe_create(g, &graphics); if (!HANDLE_VALID(p)) { fprintf(stderr, "graphics: %s\n", gpu_error(g)); return 1; }
    before = graphics_creations;
    graphics.fragment_entry = "missing";
    assert(!HANDLE_VALID(pipe_create(g, &graphics))); assert(graphics_creations == before);
    assert(strstr(gpu_error(g), "entry point"));
    graphics.fragment_entry = NULL;
    pipe_warm(g, p, draw_state_alpha(SC_1, CULL_NONE), graphics.format);
    assert(graphics_creations == before + 1);
    pipe_destroy(g, p);
    graphics.fragment = input;
    assert(!HANDLE_VALID(pipe_create(g, &graphics)));
    if (strstr(gpu_error(g), "input attachment")) {
        graphics.format = (PassFormat){.colors = {FMT_RGBA8_UNORM, FMT_RGBA8_UNORM}, .color_count = 2,
            .subpass_count = 2, .subpass_index = 1, .input_attachment_mask = 1,
            .subpass_color_masks = {1, 2}, .subpass_input_masks = {0, 1}};
        p = pipe_create(g, &graphics);
        if (!HANDLE_VALID(p)) { fprintf(stderr, "valid input attachment: %s\n", gpu_error(g)); return 1; }
        before = graphics_creations;
        PassFormat invalid = graphics.format;
        invalid.input_attachment_mask = 0; invalid.subpass_input_masks[1] = 0;
        pipe_warm(g, p, state, invalid);
        assert(graphics_creations == before && strstr(gpu_error(g), "input attachment"));
        pipe_destroy(g, p);
    } else {
        assert(strstr(gpu_error(g), "descriptor set 5"));
        puts("SKIP: input attachment descriptor set unavailable");
    }
    gpu_destroy(g);
    puts("runtime SPIR-V reflection integration checks passed");
    return 0;
}
