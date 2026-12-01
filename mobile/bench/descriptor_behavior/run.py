#!/usr/bin/env python3
"""Host-only bindful descriptor accounting; leaves backend source untouched."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import statistics
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BENCH = Path(__file__).resolve().parent
FIELDS = ('cpu_ns', 'wall_ns', 'app_bind_calls', 'inferred_cache_hits', 'pool_create',
          'pool_destroy', 'allocation_attempts', 'allocation_success_sets', 'overflow_returns',
          'update_calls', 'descriptor_writes', 'vk_bind_calls', 'queue_submits', 'storage_pools',
          'sampled_pools', 'sampler_pools', 'largest_pool_max_sets',
          'sampled_pool_descriptors', 'sampler_pool_descriptors')
WORKLOADS = ('pulse_like', 'hot', 'alternating', 'churn_80', 'churn_160', 'spill_1100', 'injected_overflow')


def invoke(binary, shaders, count, validation, env):
    proc = subprocess.run([str(binary), *map(str, shaders), str(count), str(int(validation))],
                          cwd=ROOT, env=env, text=True, capture_output=True)
    if proc.returncode or re.search(r'validation error|SYNC-HAZARD|VUID-', proc.stdout + proc.stderr, re.I):
        raise RuntimeError(f'benchmark or validation failed ({proc.returncode}):\n{proc.stdout}{proc.stderr}')
    lines = proc.stdout.splitlines()
    if len(lines) != 1 + len(WORKLOADS):
        raise RuntimeError(f'unexpected benchmark output: {proc.stdout!r} {proc.stderr!r}')
    dev = lines[0].split('\t')
    if len(dev) != 5 or dev[0] != 'device':
        raise RuntimeError(f'unexpected device output: {lines[0]}')
    result = {'device': dev[1], 'api_version': int(dev[2]), 'descriptor_indexing_enabled': bool(int(dev[3])),
              'storage_offset_alignment': int(dev[4]), 'workloads': {}}
    for name, line in zip(WORKLOADS, lines[1:]):
        fields = line.split('\t')
        if len(fields) != len(FIELDS) + 1 or fields[0] != name:
            raise RuntimeError(f'unexpected workload output: {line}')
        result['workloads'][name] = dict(zip(FIELDS, map(int, fields[1:])))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--iterations', type=int, default=100, help='measured Pulse-like pass pairs')
    parser.add_argument('--repeats', type=int, default=5)
    parser.add_argument('--json', type=Path, help='save raw timing and count data')
    args = parser.parse_args()
    if not 1 <= args.iterations <= 10000 or not 1 <= args.repeats <= 100:
        parser.error('iterations must be 1..10000, repeats 1..100')
    cc = shlex.split(os.environ.get('CC', 'cc'))
    if not cc or not shutil.which(cc[0]) or not shutil.which('glslangValidator'):
        raise RuntimeError('C compiler and glslangValidator required')
    env = os.environ.copy()
    env.pop('VK_INSTANCE_LAYERS', None)
    env.pop('VK_LAYER_ENABLES', None)
    validation_env = dict(env, VK_LAYER_VALIDATE_SYNC='1')
    with tempfile.TemporaryDirectory(prefix='mugfx-descriptor-bench-') as tmp:
        tmp = Path(tmp)
        shaders = []
        for i, source in enumerate((ROOT / 'tests/async_frame.vert', BENCH / 'scene.frag',
                                     BENCH / 'composite.frag', ROOT / 'tests/compute_indirect.comp')):
            dest = tmp / f'{i}.spv'
            subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', str(source), '-o', str(dest)],
                           cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
            shaders.append(dest)
        forced = tmp / 'forced11.c'
        subprocess.run(['python3', 'tests/force_vulkan11.py', str(forced)], cwd=ROOT, check=True)
        binaries = {}
        flags = ['-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I.',
                 '-I../desktop/external/vulkan/include', '-I../desktop/external/mu_lib']
        wrappers = ['vkCreateDescriptorPool', 'vkDestroyDescriptorPool', 'vkAllocateDescriptorSets',
                    'vkUpdateDescriptorSets', 'vkCmdBindDescriptorSets', 'vkQueueSubmit']
        for mode, source in [('native', ROOT / 'vk_mobile.c'), ('forced11', forced)]:
            binary = tmp / mode
            subprocess.run([*cc, *flags, str(source), str(BENCH / 'bench.c'),
                            '-Wl,' + ','.join('--wrap=' + f for f in wrappers),
                            '-l:libvulkan.so.1', '-lm', '-o', str(binary)], cwd=ROOT, check=True)
            binaries[mode] = binary
        validated = {mode: invoke(binary, shaders, 3, True, validation_env) for mode, binary in binaries.items()}
        if validated['forced11']['api_version'] >> 12 != (1 << 10 | 1):
            raise RuntimeError('forced backend did not negotiate Vulkan 1.1')
        runs = {mode: [invoke(binary, shaders, args.iterations, False, env) for _ in range(args.repeats)]
                for mode, binary in binaries.items()}
    for mode in runs:
        for result in runs[mode]:
            if (result['device'], result['api_version'], result['descriptor_indexing_enabled']) != (
                validated[mode]['device'], validated[mode]['api_version'], validated[mode]['descriptor_indexing_enabled']):
                raise RuntimeError('device or features changed between validation and measurement')
        print(f"{mode}: {runs[mode][0]['device']}, API {runs[mode][0]['api_version']}, indexing={runs[mode][0]['descriptor_indexing_enabled']}")
        for workload in WORKLOADS:
            rows = [r['workloads'][workload] for r in runs[mode]]
            cpu = statistics.median(r['cpu_ns'] for r in rows) / 1000
            wall = statistics.median(r['wall_ns'] for r in rows) / 1000
            print(f"  {workload}: CPU {cpu:.1f} us, wall {wall:.1f} us, allocs {rows[0]['allocation_success_sets']}, inferred hits {rows[0]['inferred_cache_hits']}, overflows {rows[0]['overflow_returns']}")
    data = {'created_utc': datetime.now(timezone.utc).isoformat(), 'platform': platform.platform(),
            'iterations': args.iterations, 'repeats': args.repeats,
            'icd': env.get('VK_ICD_FILENAMES'), 'compiler': cc,
            'sha256': {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in
                       (ROOT / 'vk_mobile.c', ROOT / 'vk_mobile.h', BENCH / 'bench.c', BENCH / 'scene.frag',
                        BENCH / 'composite.frag', ROOT / 'tests/async_frame.vert', ROOT / 'tests/compute_indirect.comp')},
            'validation': validated, 'runs': runs}
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(data, indent=2) + '\n')


if __name__ == '__main__':
    main()
