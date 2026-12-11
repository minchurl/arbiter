#!/usr/bin/env python3
"""Build the original workload with allocation-only changes; no LLVM plugin."""
import argparse
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

BASE = Path(__file__).resolve().parent
ROOT = BASE.parents[1]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def worker(source):
    return source.split('static void victim_thread(', 1)[1].split('// ---- noise threads ----', 1)[0]


def allocation_variant(original):
    replacements = {
        '#include <atomic>': '#include "allocation.h"\n#include <atomic>',
        'g_table = new Entry[g_table_size]();': 'g_table = new (micro_new_site(g_table_size * sizeof(Entry), 4)) Entry[g_table_size]();',
        'g_ballast = new uint64_t[g_ballast_elems];': 'g_ballast = new (micro_new_site(g_ballast_elems * sizeof(uint64_t), 5)) uint64_t[g_ballast_elems];',
        'delete[] g_table;': 'micro_delete_array(g_table);',
        'delete[] g_ballast;': 'micro_delete_array(g_ballast);',
    }
    for before, after in replacements.items():
        if original.count(before) != 1:
            raise RuntimeError('Expected one allocation integration point: ' + before)
        original = original.replace(before, after)
    return original


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cxx', default=os.getenv('CXX'))
    p.add_argument('--out', type=Path, default=BASE / 'build')
    args = p.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    bundled = ROOT / '.tools/llvm-18.1.8/bin/clang++'
    cxx = args.cxx or (str(bundled) if bundled.exists() else shutil.which('clang++-18') or shutil.which('clang++') or shutil.which('g++'))
    if not cxx:
        p.error('C++17 compiler required (Clang 18 preferred)')
    # Compatibility libraries belong to this host's preexisting LLVM bundle.
    if str(bundled) == cxx:
        env['LD_LIBRARY_PATH'] = str(ROOT / '.tools/libtinfo5-root/lib/x86_64-linux-gnu') + ':' + env.get('LD_LIBRARY_PATH', '')
        env['LIBRARY_PATH'] = str(ROOT / '.tools/libstdcxx') + ':' + env.get('LIBRARY_PATH', '')
    version = subprocess.check_output([cxx, '--version'], env=env, text=True)
    common = [cxx, '-std=c++17', '-pthread', '-march=native']
    if str(bundled) == cxx:
        gcc = subprocess.check_output(['gcc', '-print-libgcc-file-name'], text=True).strip()
        common.append('--gcc-install-dir=' + str(Path(gcc).parent))
    includes = ['-I' + str(BASE / 'support'), '-I' + str(BASE / 'support/runtime')]
    workload_flags = ['-O2', '-g', '-gdwarf-4']
    commands = []

    def run(command):
        commands.append(command)
        subprocess.run(command, env=env, check=True)

    provenance = json.loads((BASE / 'provenance.json').read_text())
    for path, expected in provenance['frozen_sha256'].items():
        if sha(BASE / path) != expected:
            raise RuntimeError('Frozen source changed: ' + path)
    original = (BASE / 'original/coherence_noise.cpp').read_text()
    baseline = (BASE / 'baseline/coherence_noise.cpp').read_text()
    modified = (BASE / 'modified/coherence_noise.cpp').read_text()
    if baseline != original:
        raise RuntimeError('Baseline must equal the supplied original byte for byte')
    if modified != allocation_variant(original):
        raise RuntimeError('Modified source contains changes outside allocation/free integration')
    assert worker(original) == worker(modified), 'Original timed worker source changed'
    objects = []
    for name in ['arbiter_runtime_site', 'arbiter_jemalloc_arena']:
        obj = out / (name + '.o')
        run([*common, '-O3', '-DNDEBUG', '-fPIC', '-DARBITER_HAS_NUMA_ARENA=1', *includes,
             '-c', str(BASE / 'support/runtime' / (name + '.cpp')), '-o', str(obj)])
        objects.append(str(obj))
    libs = ['-Wl,--no-as-needed', '-ljemalloc', '-lnuma']
    run([*common, *workload_flags, *includes, str(BASE / 'modified/coherence_noise.cpp'),
         str(BASE / 'support/allocation.cpp'), str(BASE / 'support/placement.cpp'),
         *objects, *libs, '-o', str(out / 'microbenchmark')])
    run([*common, *workload_flags, *includes, str(BASE / 'baseline/coherence_noise.cpp'),
         *libs, '-o', str(out / 'original-baseline')])
    for label, old in [('original-to-modified', original),
                       ('baseline-to-modified', baseline)]:
        (out / (label + '.diff')).write_text(''.join(difflib.unified_diff(
            old.splitlines(True), modified.splitlines(True), fromfile=label.split('-to-')[0] + '/coherence_noise.cpp', tofile='modified/coherence_noise.cpp')))
    snapshots = {str(path.relative_to(BASE)): sha(path) for path in BASE.rglob('*')
                 if path.is_file() and path.suffix in ('.cpp', '.h', '.py', '.json')
                 and not any(part in ('build', 'results', 'archive', '__pycache__') for part in path.relative_to(BASE).parts)}
    manifest = dict(variant='original-allocation-only', compiler=version, commands=commands, source_hashes=snapshots,
                    entry_bytes=32, epoch_store=0, baseline_equals_original=True,
                    allocation_only_diff=True, binary_sha256=sha(out / 'microbenchmark'), worker_source_identical=True)
    symbol = '_ZL13victim_threadi6ConfigP12VictimResult'
    assembly = {}
    for name in ['original-baseline', 'microbenchmark']:
        asm = subprocess.check_output(['objdump', '-d', '--no-show-raw-insn', '--disassemble=' + symbol, str(out / name)], text=True)
        (out / (name + '.worker.asm')).write_text(asm)
        lines = []
        for line in asm.splitlines():
            match = re.match(r'\s*[0-9a-f]+:\s*(.*)', line)
            if match:
                code = re.sub(r'-?0x[0-9a-f]+\(%rip\)', 'RIP', match[1])
                lines.append(re.sub(r'\b[0-9a-f]+ (?=<)', 'ADDR ', code))
        assembly[name] = dict(instructions=len(lines), sha256=hashlib.sha256('\n'.join(lines).encode()).hexdigest())
        if not lines:
            raise RuntimeError('Worker disassembly is empty: ' + name)
    manifest['worker_assembly'] = assembly
    manifest['worker_assembly_identical'] = len({x['sha256'] for x in assembly.values()}) == 1
    (out / 'build.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps({'binary': str(out / 'microbenchmark'), 'variant': manifest['variant'], 'entry_bytes': 32,
                      'worker_source_identical': True, 'worker_assembly': assembly}, indent=2))


if __name__ == '__main__':
    main()
