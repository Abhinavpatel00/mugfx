#!/usr/bin/env python3
"""Alternating host A/B benchmark of opt-in runtime shader reflection."""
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


def call(args, **kw):
    return subprocess.run(args, check=True, text=True, **kw)


def measure(binary, shader, count, validation, env):
    p = call([str(binary), str(shader), str(count), str(int(validation))],
             cwd=ROOT, env=env, capture_output=True)
    if re.search(r'validation error|SYNC-HAZARD|VUID-', p.stdout + p.stderr, re.I):
        raise RuntimeError('Vulkan validation error:\n' + p.stdout + p.stderr)
    lines = p.stdout.splitlines()
    if len(lines) != 2:
        raise RuntimeError('unexpected output: ' + p.stdout + p.stderr)
    device, times = (line.split('\t') for line in lines)
    if len(device) != 3 or device[0] != 'device' or len(times) != 8 or times[0] != 'times':
        raise RuntimeError('unexpected output: ' + p.stdout)
    names = ('gpu_create_wall_ns', 'shader_wall_ns', 'shader_thread_cpu_ns',
             'pipeline_wall_ns', 'pipeline_thread_cpu_ns', 'destroy_wall_ns', 'destroy_thread_cpu_ns')
    result = {'device': device[1], 'api_version': int(device[2]), **dict(zip(names, map(int, times[1:])))}
    result['startup_phases_wall_ns'] = (result['gpu_create_wall_ns'] + result['shader_wall_ns'] + result['pipeline_wall_ns'])
    return result


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--count', type=int, default=80, help='duplicate shaders and pipelines per process (1..200)')
    ap.add_argument('--repeats', type=int, default=11, help='alternating paired processes (2..100)')
    ap.add_argument('--json', type=Path, help='optional output path')
    args = ap.parse_args()
    if not 1 <= args.count <= 200 or not 2 <= args.repeats <= 100:
        ap.error('count must be 1..200 and repeats 2..100')
    cc = shlex.split(os.environ.get('CC', 'cc'))
    for tool in (cc[0], 'glslangValidator', 'spirv-val', 'strip'):
        if not shutil.which(tool): raise RuntimeError(f'missing required tool: {tool}')
    flags = ['-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I.',
             '-I../desktop/external/vulkan/include', '-I../desktop/external/mu_lib']
    env = os.environ.copy()
    env.pop('VK_INSTANCE_LAYERS', None); env.pop('VK_LAYER_ENABLES', None)
    # For Mesa, prevent persistent disk-cache hits; other drivers may ignore it.
    env['MESA_SHADER_CACHE_DISABLE'] = 'true'
    validate_env = dict(env, VK_LAYER_ENABLES='VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT')
    with tempfile.TemporaryDirectory(prefix='mugfx-reflect-bench-') as d:
        temp = Path(d); shader = temp / 'shader.spv'
        call(['glslangValidator', '-V', '--target-env', 'vulkan1.1',
              str(ROOT / 'tests/compute_indirect.comp'), '-o', str(shader)], stdout=subprocess.DEVNULL)
        call(['spirv-val', '--target-env', 'vulkan1.1', str(shader)])
        binaries = {}
        sizes = {}
        for mode in ('control', 'reflection'):
            binary = temp / mode
            extra = ['-DVK_MOBILE_WITH_SPIRV_REFLECT', 'external/spirv-reflect/spirv_reflect.c'] if mode == 'reflection' else []
            call([*cc, *flags, *extra, 'vk_mobile.c', str(BENCH / 'bench.c'), '-l:libvulkan.so.1', '-lm', '-o', str(binary)], cwd=ROOT)
            copy = temp / (mode + '.stripped'); shutil.copyfile(binary, copy); call(['strip', '--strip-all', str(copy)])
            sizes[mode] = {'executable_bytes': binary.stat().st_size, 'stripped_executable_bytes': copy.stat().st_size}
            binaries[mode] = binary
        smoke = {mode: measure(binary, shader, 4, True, validate_env) for mode, binary in binaries.items()}
        device = (smoke['control']['device'], smoke['control']['api_version'])
        if (smoke['reflection']['device'], smoke['reflection']['api_version']) != device:
            raise RuntimeError('validation runs selected different devices')
        pairs = []
        # Two untimed processes per build warm system libraries, not the timed process's device or pipeline cache.
        for mode in ('control', 'reflection'):
            for _ in range(2): measure(binaries[mode], shader, args.count, False, env)
        for i in range(args.repeats):
            order = ('control', 'reflection') if i % 2 == 0 else ('reflection', 'control')
            pair = {'order': order}
            for mode in order:
                result = measure(binaries[mode], shader, args.count, False, env)
                if (result['device'], result['api_version']) != device: raise RuntimeError('device changed')
                pair[mode] = result
            pairs.append(pair)
        spv = {'bytes': shader.stat().st_size, 'sha256': hashlib.sha256(shader.read_bytes()).hexdigest()}
    summary = {}
    for metric in ('gpu_create_wall_ns', 'shader_wall_ns', 'shader_thread_cpu_ns', 'pipeline_wall_ns',
                   'pipeline_thread_cpu_ns', 'startup_phases_wall_ns', 'destroy_wall_ns', 'destroy_thread_cpu_ns'):
        control = [p['control'][metric] for p in pairs]; reflection = [p['reflection'][metric] for p in pairs]
        ratios = [(r / c - 1) * 100 for c, r in zip(control, reflection)]
        summary[metric] = {'control_median_ns': statistics.median(control), 'reflection_median_ns': statistics.median(reflection),
                           'paired_delta_percent_median': statistics.median(ratios),
                           'paired_delta_percent_min': min(ratios), 'paired_delta_percent_max': max(ratios)}
    paths = ['vk_mobile.c', 'vk_mobile.h', 'tests/compute_indirect.comp',
             'external/spirv-reflect/spirv_reflect.c', 'external/spirv-reflect/spirv_reflect.h',
             'bench/runtime_reflection/bench.c', 'bench/runtime_reflection/run.py']
    try:
        cpu_model = next(line.split(':', 1)[1].strip() for line in Path('/proc/cpuinfo').read_text().splitlines()
                         if line.lower().startswith('model name'))
    except (OSError, StopIteration):
        cpu_model = platform.processor() or 'unknown'
    result = {'timestamp_utc': datetime.now(timezone.utc).isoformat(), 'device': device[0], 'api_version': device[1],
              'platform': platform.platform(), 'machine': platform.machine(), 'cpu': cpu_model,
              'compiler': call([*cc, '--version'], capture_output=True).stdout.splitlines()[0],
              'glslang': call(['glslangValidator', '--version'], capture_output=True).stdout.splitlines()[0],
              'flags': flags, 'icd_env': env.get('VK_ICD_FILENAMES'), 'driver_files_env': env.get('VK_DRIVER_FILES'),
              'mesa_shader_cache_disable': env['MESA_SHADER_CACHE_DISABLE'], 'validation_smoke': 'both variants passed',
              'count': args.count, 'repeats': args.repeats, 'shader': spv, 'sizes': sizes, 'summary': summary, 'pairs': pairs,
              'source_sha256': {p: hashlib.sha256((ROOT / p).read_bytes()).hexdigest() for p in paths},
              'notes': 'Duplicate one small compute shader per fresh process, in-memory input; one fresh pipeline cache per process. Pipeline compiler caching within a run is expected. Validation off when timed. Not Android or representative of all workloads.'}
    print(f"Device: {device[0]}, {args.repeats} alternating A/B pairs, {args.count} duplicate shaders and pipelines")
    for metric, s in summary.items():
        print(f"{metric}: control {s['control_median_ns'] / 1e6:.3f} ms, reflection {s['reflection_median_ns'] / 1e6:.3f} ms; "
              f"paired delta median {s['paired_delta_percent_median']:+.2f}% "
              f"(range {s['paired_delta_percent_min']:+.2f}% to {s['paired_delta_percent_max']:+.2f}%)")
    print('Executable sizes:', sizes)
    print('Host synthetic only; no Android performance claim.')
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True); args.json.write_text(json.dumps(result, indent=2) + '\n')

if __name__ == '__main__': main()
