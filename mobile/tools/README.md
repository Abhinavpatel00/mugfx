# Offline mobile SPIR-V ABI checker

`check_spirv.py` is an optional development tool; it does not change shader
loading, runtime behavior, the Vulkan 1.1 minimum, or bindful-first usage. It
requires Python 3, SPIRV-Tools (`spirv-val`, `spirv-dis`) and the SPIRV-Cross
CLI (`spirv-cross`). Tests additionally need `spirv-as` and
`glslangValidator`. Install these tools separately; they are not runtime
library dependencies.

```sh
# From mobile/, compile the GLSL and then check its actual binary.
glslangValidator -V --target-env vulkan1.1 tests/compute_indirect.comp -o /tmp/example.spv
python3 tools/check_spirv.py /tmp/example.spv --stage comp
make shader-check-test
```

The checker runs `spirv-val` for the requested Vulkan target (default
`vulkan1.1`), then SPIRV-Cross reflection for the selected `--stage` and
`--entry` (default `main`). It checks public descriptor categories, binding 0,
sets 0–3 for sampled image, sampler, storage image and storage buffer, set 4
for uniform buffer, and sets 5–9 for fragment input attachments. Combined image
samplers and texel buffers are not part of this public ABI. It rejects grouped
decorations and `OpDecorateId` because the backend's shader loader rejects
them. Reflected push-constant blocks must fit within 128 bytes; for arrays and
matrices their declared strides are used as a conservative upper bound, which
can reject a block whose final padding would fit. Unsupported or unrecognized
forms are rejected, not silently treated as valid.

By default, set availability is conservatively limited to **four sets**, and
each descriptor has one element. Extra sets depend on the actual layout the
backend creates, not merely the physical device's `maxBoundDescriptorSets`:
input attachment and per-stage resource limits also reduce it. When the
application has verified the effective backend layout count, pass it explicitly:

```sh
python3 tools/check_spirv.py input.frag.spv --stage frag --max-bound-sets 6
```

For a shader requiring bindless descriptor arrays, specify the actual enabled
capacities, target Vulkan 1.2 or newer, and explicitly allow its optional
capabilities after auditing them against the target:

```sh
python3 tools/check_spirv.py shader.spv --stage frag --target vulkan1.2 \
  --bindless-capacities 64 32 32 \
  --allow-capability ShaderNonUniform --allow-capability RuntimeDescriptorArray \
  --allow-capability SampledImageArrayNonUniformIndexing
```

Repeat `--allow-capability` only for the known optional capabilities actually
required and supported/enabled on the target. The conservative default allows
only `Shader`, `Matrix`, and `InputAttachment`; the CLI help and source list the
optional names. Capacities and optional capability flags are assertions supplied
by the caller, **not** device queries, feature enablement, or proof of support.
For example, allowing `Int64` does not make a device support it. Some device
requirements are not expressed as a distinct SPIR-V capability (for example,
storage writes in graphics stages and certain dynamic indexing features).

**A passing check is not a complete Vulkan or application validation.** It
does not verify the real device's enabled features and extensions, descriptor
limits or formats, correct input-attachment indices/subpass mapping, push data
actually supplied by commands, stage interface compatibility, vertex layouts,
attachment formats, specialization values, resource lifetimes or pass resource
declarations. The shader must still be tested with the actual pipeline, device,
and Vulkan validation. Runtime `shader_load()` performs its own limited checks;
this offline tool neither replaces them nor guarantees a pipeline will work.

The integration tests compile real positive and negative shaders in a temporary
directory. The checker is deliberately a conservative profile, so rejection can
mean “not established by this tool,” rather than universally invalid SPIR-V.
