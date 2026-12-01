#!/usr/bin/env python3
"""Paired host-only A/B benchmark. Never edits the checked-in backend."""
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
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BENCH = Path(__file__).resolve().parent


def baseline_source(source):
    # These exact replacements make a temporary control with the same struct
    # layout and synchronization, minus ONLY the split-diagnostic writes.
    # Fail closed if the backend changes; do not silently benchmark a stale
    # or different transformation.
    sections = [
        ('''    snprintf(p->split_stats.name, sizeof p->split_stats.name, "%s", d->name ? d->name : "<unnamed>");
    p->split_stats.width = d->width; p->split_stats.height = d->height; p->split_stats.samples = d->state.samples;
    p->split_stats.color_count = d->color_count; p->split_stats.has_depth = d->has_depth;
    for (uint32_t i = 0; i < d->color_count; ++i)
        p->split_stats.colors[i] = (SplitAttachmentStats){format.colors[i], d->colors[i].load,
            d->colors[i].store, HANDLE_VALID(d->colors[i].resolve.image)};
    if (d->has_depth) p->split_stats.depth = (SplitAttachmentStats){format.depth, d->depth.load,
        d->depth.store, HANDLE_VALID(d->depth.resolve.image)};
''', ''),
        ('''    if (indirect_count) ++p->split_stats.indirect_count_splits;
    else ++p->split_stats.storage_splits;
''', '    (void)indirect_count;\n'),
        ('''        uint32_t splits = p->split_stats.storage_splits + p->split_stats.indirect_count_splits;
        g->stats.pass_splits += splits;
        if (splits) {
            if (g->stats.split_pass_count < MAX_SPLIT_PASS_STATS)
                g->stats.split_passes[g->stats.split_pass_count++] = p->split_stats;
            else ++g->stats.split_passes_dropped;
        }
''', ''),
    ]
    for old, new in sections:
        if source.count(old) != 1:
            raise RuntimeError('backend split diagnostics changed: audit baseline_source before benchmarking')
        source = source.replace(old, new, 1)
    if 'p->split_stats' in source:
        raise RuntimeError('unexpected split diagnostic access: audit baseline_source')
    return source


def run_binary(binary, shader_paths, iterations, warmup, enabled, validation, env):
    cmd = [str(binary), *map(str, shader_paths), str(iterations), str(warmup), str(int(enabled)), str(int(validation))]
    p = subprocess.run(cmd, cwd=ROOT, env=env, text=True, capture_output=True)
    if p.returncode == 77:
        raise RuntimeError('device does not support the fragment storage workload: ' + p.stderr.strip())
    if p.returncode:
        raise RuntimeError(f'{binary.name} failed ({p.returncode}):\n{p.stdout}{p.stderr}')
    if re.search(r'validation error|SYNC-HAZARD|VUID-', p.stdout + p.stderr, re.I):
        raise RuntimeError('Vulkan validation reported an error:\n' + p.stdout + p.stderr)
    lines = p.stdout.splitlines()
    if len(lines) != 3:
        raise RuntimeError(f'unexpected benchmark output: {p.stdout!r} {p.stderr!r}')
    device = lines[0].split('\t')
    if len(device) != 3 or device[0] != 'device':
        raise RuntimeError('unexpected device output: ' + lines[0])
    data = {'device': device[1], 'api_version': int(device[2])}
    for line in lines[1:]:
        fields = line.split('\t')
        if len(fields) != 4 or fields[0] not in ('plain', 'split'):
            raise RuntimeError('unexpected workload output: ' + line)
        data[fields[0]] = {'cpu_ns': int(fields[1]), 'wall_ns': int(fields[2]), 'split_count': int(fields[3])}
    if 'plain' not in data or 'split' not in data:
        raise RuntimeError('missing workload')
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--iterations', type=int, default=500, help='measured passes per workload and run')
    parser.add_argument('--warmup', type=int, default=100, help='warm-up passes per workload and run')
    parser.add_argument('--repeats', type=int, default=7, help='paired A/B runs; order alternates')
    parser.add_argument('--json', type=Path, help='optional destination for machine-readable raw results')
    args = parser.parse_args()
    if not 1 <= args.iterations <= 1000000 or not 0 <= args.warmup <= 1000000 or not 2 <= args.repeats <= 100:
        parser.error('iterations must be 1..1000000, warmup 0..1000000, repeats 2..100')
    if not shutil.which('glslangValidator'):
        raise RuntimeError('glslangValidator is required')
    cc = shlex.split(os.environ.get('CC', 'cc'))
    if not cc or not shutil.which(cc[0]):
        raise RuntimeError('C compiler not found')
    flags = ['-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I.',
             '-I../desktop/external/vulkan/include', '-I../desktop/external/mu_lib']
    env = os.environ.copy()
    # Benchmark without validation: it can dominate measurements. Validate
    # each binary separately first, with the same workload and small counts.
    env.pop('VK_INSTANCE_LAYERS', None)
    env.pop('VK_LAYER_ENABLES', None)
    validate_env = dict(env, VK_LAYER_ENABLES='VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT')
    with tempfile.TemporaryDirectory(prefix='mugfx-split-bench-') as temp:
        temp = Path(temp)
        baseline = temp / 'vk_mobile_control.c'
        baseline.write_text(baseline_source((ROOT / 'vk_mobile.c').read_text()))
        shaders = []
        for filename in ('async_frame.vert', 'async_frame.frag', 'graphics_storage_multi.frag'):
            out = temp / (filename + '.spv')
            subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', str(ROOT / 'tests' / filename), '-o', str(out)],
                           cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
            shaders.append(out)
        binaries = {'enabled': temp / 'with_telemetry', 'control': temp / 'without_telemetry'}
        for mode, source in [('enabled', ROOT / 'vk_mobile.c'), ('control', baseline)]:
            subprocess.run([*cc, *flags, str(source), str(BENCH / 'bench.c'), '-l:libvulkan.so.1', '-lm', '-o', str(binaries[mode])],
                           cwd=ROOT, check=True)
        verified = {}
        for mode in ('enabled', 'control'):
            verified[mode] = run_binary(binaries[mode], shaders, 4, 2, mode == 'enabled', True, validate_env)
        if (verified['enabled']['device'], verified['enabled']['api_version']) != (verified['control']['device'], verified['control']['api_version']):
            raise RuntimeError('A/B runs selected different devices')
        pairs = []
        for i in range(args.repeats):
            order = ('control', 'enabled') if i % 2 == 0 else ('enabled', 'control')
            pair = {}
            for mode in order:
                pair[mode] = run_binary(binaries[mode], shaders, args.iterations, args.warmup, mode == 'enabled', False, env)
                if (pair[mode]['device'], pair[mode]['api_version']) != (verified['enabled']['device'], verified['enabled']['api_version']):
                    raise RuntimeError('device changed between benchmark runs')
            pairs.append({'order': list(order), **pair})
    summary = {}
    for workload in ('plain', 'split'):
        enabled_cpu = [p['enabled'][workload]['cpu_ns'] / args.iterations for p in pairs]
        control_cpu = [p['control'][workload]['cpu_ns'] / args.iterations for p in pairs]
        ratios = [(p['enabled'][workload]['cpu_ns'] / p['control'][workload]['cpu_ns'] - 1) * 100 for p in pairs]
        enabled_wall = [p['enabled'][workload]['wall_ns'] / args.iterations for p in pairs]
        control_wall = [p['control'][workload]['wall_ns'] / args.iterations for p in pairs]
        summary[workload] = {
            'enabled_median_cpu_ns_per_pass': statistics.median(enabled_cpu),
            'control_median_cpu_ns_per_pass': statistics.median(control_cpu),
            'paired_cpu_delta_percent_median': statistics.median(ratios),
            'paired_cpu_delta_percent_min': min(ratios),
            'paired_cpu_delta_percent_max': max(ratios),
            'enabled_median_wall_ns_per_pass': statistics.median(enabled_wall),
            'control_median_wall_ns_per_pass': statistics.median(control_wall),
        }
    try:
        cpu = next(line.split(':', 1)[1].strip() for line in Path('/proc/cpuinfo').read_text().splitlines()
                   if line.lower().startswith('model name'))
    except (OSError, StopIteration):
        cpu = platform.processor() or 'unknown'
    hashes = {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest()
              for path in (ROOT / 'vk_mobile.c', ROOT / 'vk_mobile.h', BENCH / 'bench.c', BENCH / 'run.py')}
    result = {
        'timestamp_utc': datetime.now(timezone.utc).isoformat(),
        'device': verified['enabled']['device'], 'vulkan_api_version_raw': verified['enabled']['api_version'],
        'os': platform.platform(), 'machine': platform.machine(), 'cpu': cpu, 'python': platform.python_version(),
        'source_sha256': hashes,
        'compiler': subprocess.run([*cc, '--version'], text=True, capture_output=True, check=True).stdout.splitlines()[0],
        'shader_compiler': subprocess.run(['glslangValidator', '--version'], text=True, capture_output=True, check=True).stdout.splitlines()[0],
        'flags': flags, 'icd_env': env.get('VK_ICD_FILENAMES'), 'driver_files_env': env.get('VK_DRIVER_FILES'), 'iterations': args.iterations,
        'warmup': args.warmup, 'repeats': args.repeats, 'validation_smoke': 'both variants passed',
        'notes': 'Single calling thread CPU and elapsed wall time; headless synchronous 8x8 passes; validation disabled for timed runs. GPU/driver work, blocking and scheduling affect results. Not Android performance.',
        'summary': summary, 'pairs': pairs,
    }
    print('Device:', result['device'], '|', result['compiler'])
    print(f"{args.repeats} alternating A/B pairs; {args.warmup} warm-up + {args.iterations} timed passes per workload")
    print('Validation smoke: both variants passed; timed runs: validation off')
    for workload, s in summary.items():
        print(f"{workload}: CPU median enabled {s['enabled_median_cpu_ns_per_pass']:.0f} ns/pass, "
              f"control {s['control_median_cpu_ns_per_pass']:.0f} ns/pass; paired delta median "
              f"{s['paired_cpu_delta_percent_median']:+.2f}% (range {s['paired_cpu_delta_percent_min']:+.2f}% to "
              f"{s['paired_cpu_delta_percent_max']:+.2f}%).")
    print('Host synthetic result only; this is not a phone or general workload measurement.')
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(result, indent=2) + '\n')
        print('Raw results:', args.json)


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, subprocess.CalledProcessError, OSError) as exc:
        print('benchmark failed:', exc, file=sys.stderr)
        sys.exit(1)
