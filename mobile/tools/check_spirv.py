#!/usr/bin/env python3
"""Conservative offline checker for vk_mobile's public shader ABI."""
import argparse
import json
import re
import subprocess
import sys


class CheckError(Exception):
    pass


def tool(*args):
    try:
        result = subprocess.run(args, capture_output=True, text=True, check=False)
    except OSError as exc:
        raise CheckError(f'cannot run {args[0]}: {exc}') from exc
    if result.returncode:
        raise CheckError(f"{' '.join(args[:2])} failed:\n{result.stderr.strip() or result.stdout.strip()}")
    return result.stdout


def checked_array(item):
    dims = item.get('array', [])
    literal = item.get('array_size_is_literal', [])
    if len(dims) != len(literal) or any(not lit or n <= 0 for n, lit in zip(dims, literal)):
        raise CheckError('runtime or specialization-sized array cannot be sized conservatively')
    return dims


def member_size(member, types, stack):
    typename = member['type']
    dims = checked_array(member)
    if dims:
        # The outer stride accounts for nested arrays and struct/matrix padding.
        # SPIRV-Cross lists innermost dimension first.
        stride = member.get('array_stride')
        if not isinstance(stride, int) or stride <= 0:
            raise CheckError('array without a reflected positive stride')
        return stride * dims[-1]
    if typename in types:
        if typename in stack:
            raise CheckError('recursive push-constant type')
        return struct_size(types[typename], types, stack | {typename})
    scalar = {'bool': 4, 'int': 4, 'uint': 4, 'float': 4,
              'int64_t': 8, 'uint64_t': 8, 'double': 8,
              'int16_t': 2, 'uint16_t': 2, 'float16_t': 2,
              'int8_t': 1, 'uint8_t': 1}
    if typename in scalar:
        return scalar[typename]
    vec = re.fullmatch(r'(d|i|u|b|i64|u64|f16|i16|u16|i8|u8)?vec([2-4])', typename)
    if vec:
        width = {'d': 8, 'i64': 8, 'u64': 8, 'f16': 2, 'i16': 2, 'u16': 2, 'i8': 1, 'u8': 1}.get(vec[1], 4)
        return width * int(vec[2])
    matrix = re.fullmatch(r'(?:d|f16)?mat([2-4])(?:x([2-4]))?', typename)
    if matrix:
        stride = member.get('matrix_stride')
        if not isinstance(stride, int) or stride <= 0:
            raise CheckError('matrix without a reflected positive stride')
        columns = int(matrix[1]); rows = int(matrix[2] or matrix[1])
        return stride * (rows if member.get('row_major') else columns)
    raise CheckError(f'unsupported push-constant type {typename!r}')


def struct_size(struct, types, stack):
    members = struct.get('members')
    if not isinstance(members, list) or not members:
        raise CheckError('push-constant structure has no reflected members')
    end = 0
    for member in members:
        offset = member.get('offset')
        if not isinstance(offset, int) or offset < 0:
            raise CheckError('push-constant member has no valid offset')
        end = max(end, offset + member_size(member, types, stack))
    return end


def check(reflect, stage, entry, max_sets, bindless):
    categories_seen = {'entryPoints', 'types', 'inputs', 'outputs', 'specialization_constants',
                       'push_constants', 'separate_images', 'separate_samplers', 'images',
                       'ssbos', 'ubos', 'subpass_inputs', 'textures', 'atomic_counters',
                       'acceleration_structures', 'storage_texel_buffers', 'uniform_texel_buffers',
                       'gl_plain_uniforms', 'shader_record_buffers'}
    unexpected = sorted(set(reflect) - categories_seen)
    if unexpected:
        raise CheckError('unrecognized reflection categories: ' + ', '.join(unexpected))
    entries = reflect.get('entryPoints', [])
    if not any(e.get('name') == entry and e.get('mode') == stage for e in entries):
        raise CheckError(f'entry {entry!r} with stage {stage!r} not found')
    categories = {
        'separate_images': 0, 'separate_samplers': 1, 'images': 2,
        'ssbos': 3, 'ubos': 3, 'subpass_inputs': None,
    }
    unsupported = ('textures', 'atomic_counters', 'acceleration_structures',
                   'storage_texel_buffers', 'uniform_texel_buffers', 'gl_plain_uniforms',
                   'shader_record_buffers')
    for kind in unsupported:
        if reflect.get(kind):
            raise CheckError(f'unsupported descriptor category: {kind}')
    seen = set()
    for kind, expected in categories.items():
        for resource in reflect.get(kind, []):
            set_no = resource.get('set'); binding = resource.get('binding')
            if not isinstance(set_no, int) or not isinstance(binding, int):
                raise CheckError(f'{kind} missing descriptor set or binding')
            if set_no < 0 or set_no >= max_sets or set_no >= 10:
                raise CheckError(f'set {set_no} unavailable (max bound sets {max_sets}, backend limit 10)')
            want_binding = 1 if (kind == 'ubos' and set_no == 3) else 0
            if binding != want_binding or (expected is not None and set_no != expected) or (expected is None and not 5 <= set_no <= 9):
                raise CheckError(f'{kind} at set {set_no}, binding {binding}: incompatible with mobile descriptor ABI')
            if (set_no, binding) in seen:
                raise CheckError(f'multiple resources at set {set_no}, binding {binding}')
            seen.add((set_no, binding))
            if kind == 'subpass_inputs':
                if stage != 'frag':
                    raise CheckError('input attachments are only available to fragment shaders')
                if 'input_attachment_index' not in resource:
                    raise CheckError('input attachment has no reflected input attachment index')
            image_type = resource.get('type', '')
            if kind in ('separate_images', 'images') and ('Buffer' in image_type or 'buffer' in image_type):
                raise CheckError('texel buffer descriptors are not supported')
            dims = resource.get('array', [])
            literal = resource.get('array_size_is_literal', [])
            if len(dims) != len(literal):
                raise CheckError('array reflection is incomplete')
            if dims:
                if len(dims) != 1 or not literal[0]:
                    raise CheckError('multidimensional or specialization-sized descriptor arrays are unsupported by this checker')
                n = dims[0]
                if set_no < 3 and bindless:
                    if n < 0 or (n and n > bindless[set_no]):
                        raise CheckError(f'descriptor array size {n} exceeds set {set_no} capacity {bindless[set_no]}')
                elif n != 1:
                    raise CheckError('descriptor arrays require bindless sets 0–2 and explicit capacities')
    pushes = reflect.get('push_constants', [])
    if len(pushes) > 1:
        raise CheckError('multiple push-constant blocks')
    for push in pushes:
        typ = push.get('type'); types = reflect.get('types', {})
        if typ not in types:
            raise CheckError('push-constant block type missing from reflection')
        size = struct_size(types[typ], types, {typ})
        if size > 128:
            raise CheckError(f'push-constant block upper bound {size} exceeds 128 bytes')
    return len(seen)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('spirv', help='compiled SPIR-V file')
    p.add_argument('--stage', required=True, choices=('vert', 'frag', 'comp'))
    p.add_argument('--entry', default='main')
    p.add_argument('--target', choices=('vulkan1.1', 'vulkan1.2', 'vulkan1.3'), default='vulkan1.1')
    p.add_argument('--max-bound-sets', type=int, default=4, help='verified effective layout count, default 4 (not physical limit alone)')
    p.add_argument('--bindless-capacities', type=int, nargs=3, metavar=('SAMPLED', 'SAMPLER', 'STORAGE'), help='actual enabled descriptor-indexing capacities')
    optional_caps = ('Int64', 'DrawParameters', 'MultiView', 'Float16', 'PhysicalStorageBufferAddresses',
                     'ShaderNonUniform', 'RuntimeDescriptorArray', 'SampledImageArrayNonUniformIndexing',
                     'StorageImageArrayNonUniformIndexing')
    p.add_argument('--allow-capability', action='append', default=[], choices=optional_caps, metavar='NAME',
                   help='allow a known optional capability (does not enable or verify it): ' + ', '.join(optional_caps))
    args = p.parse_args()
    if not 1 <= args.max_bound_sets <= 10:
        p.error('--max-bound-sets must be 1..10')
    if args.bindless_capacities and (args.target == 'vulkan1.1' or any(n < 2 for n in args.bindless_capacities) or
                                     any(n > limit for n, limit in zip(args.bindless_capacities, (16384, 256, 4096)))):
        p.error('bindless needs Vulkan 1.2+ and capacities 2..16384, 2..256, 2..4096')
    if not args.entry or len(args.entry.encode('utf-8')) >= 128 or '\x00' in args.entry:
        p.error('--entry must be nonempty and shorter than 128 UTF-8 bytes')
    bindless_caps = {'ShaderNonUniform', 'RuntimeDescriptorArray', 'SampledImageArrayNonUniformIndexing', 'StorageImageArrayNonUniformIndexing'}
    if bindless_caps.intersection(args.allow_capability) and not args.bindless_capacities:
        p.error('descriptor-indexing capabilities require --bindless-capacities')
    if args.target == 'vulkan1.1' and {'Float16', 'PhysicalStorageBufferAddresses'}.intersection(args.allow_capability):
        p.error('Float16 and buffer device address require the backend Vulkan 1.2+ path')
    tool('spirv-val', '--target-env', args.target, args.spirv)
    dis = tool('spirv-dis', args.spirv)
    if re.search(r'\b(?:OpDecorationGroup|OpGroupDecorate|OpGroupMemberDecorate|OpDecorateId)\b', dis):
        raise CheckError('decoration groups and OpDecorateId are rejected by the backend')
    for set_no in re.findall(r'^\s*OpDecorate\s+\S+\s+DescriptorSet\s+(\d+)', dis, re.M):
        if int(set_no) >= args.max_bound_sets:
            raise CheckError(f'set {set_no} unavailable (max bound sets {args.max_bound_sets})')
    caps = re.findall(r'^\s*OpCapability\s+(\S+)', dis, re.M)
    baseline = {'Shader', 'Matrix', 'InputAttachment'}
    unknown = sorted(set(caps) - baseline - set(args.allow_capability))
    if unknown:
        raise CheckError('capabilities outside conservative profile: ' + ', '.join(unknown) +
                         ' (audit device/backend support before --allow-capability)')
    try:
        reflect = json.loads(tool('spirv-cross', args.spirv, '--entry', args.entry, '--stage', args.stage, '--reflect'))
    except json.JSONDecodeError as exc:
        raise CheckError(f'invalid SPIRV-Cross reflection JSON: {exc}') from exc
    count = check(reflect, args.stage, args.entry, args.max_bound_sets, args.bindless_capacities)
    print(f'OK: {args.spirv}: {args.stage} {args.entry}, {args.target}, {count} descriptor(s); capabilities: {", ".join(caps)}')
    print('Device features, effective set count, pass declarations, resources and pipeline interfaces must still be checked by the application.')


if __name__ == '__main__':
    try:
        main()
    except (CheckError, KeyError, TypeError, ValueError) as exc:
        print(f'SPIR-V check failed: {exc}', file=sys.stderr)
        sys.exit(1)
