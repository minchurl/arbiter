#!/usr/bin/env python3
"""Build the four explicit programs: original, original_cxl, modified, modified_cxl."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

BASE = Path(__file__).resolve().parent
ROOT = BASE.parents[1]
PRISTINE_SHA256 = '66416e4a4665d46ac7a1c75305979627c9c354f04e08d050aeb03652b5653072'
ALLOCATION_EDITS = {
    '#include <atomic>': '#include "experiment.h"\n#include <atomic>',
    'g_table = new Entry[g_table_size]();': 'g_table = new (micro_new_site(g_table_size * sizeof(Entry), 4)) Entry[g_table_size]();',
    'g_ballast = new uint64_t[g_ballast_elems];': 'g_ballast = new (micro_new_site(g_ballast_elems * sizeof(uint64_t), 5)) uint64_t[g_ballast_elems];',
    'delete[] g_table;': 'micro_delete_array(g_table);',
    'delete[] g_ballast;': 'micro_delete_array(g_ballast);',
}


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_sources():
    original = (BASE / 'original.cpp').read_text()
    if sha(BASE / 'original.cpp') != PRISTINE_SHA256:
        raise RuntimeError('original.cpp must be the supplied original byte for byte')
    allocation_only = original
    for before, after in ALLOCATION_EDITS.items():
        if allocation_only.count(before) != 1:
            raise RuntimeError('Expected one allocation integration point: ' + before)
        allocation_only = allocation_only.replace(before, after)
    if (BASE / 'original_cxl.cpp').read_text() != allocation_only:
        raise RuntimeError('original_cxl.cpp contains changes outside allocation/free integration')
    def worker(source):
        return source.split('static void victim_thread(', 1)[1].split('// ---- noise threads ----', 1)[0]
    for family in ['original', 'modified']:
        if worker((BASE / (family + '.cpp')).read_text()) != worker((BASE / (family + '_cxl.cpp')).read_text()):
            raise RuntimeError('CXL version must preserve the timed worker: ' + family)


def worker_assembly(binary):
    symbol = '_ZL13victim_threadi6ConfigP12VictimResult'
    asm = subprocess.check_output(['objdump', '-d', '--no-show-raw-insn', '--disassemble=' + symbol, str(binary)], text=True)
    lines = []
    for line in asm.splitlines():
        match = re.match(r'\s*[0-9a-f]+:\s*(.*)', line)
        if match:
            code = re.sub(r'-?0x[0-9a-f]+\(%rip\)', 'RIP', match[1])
            lines.append(re.sub(r'\b[0-9a-f]+ (?=<)', 'ADDR ', code))
    if not lines:
        raise RuntimeError('Worker disassembly is empty: ' + str(binary))
    return dict(instructions=len(lines), sha256=hashlib.sha256('\n'.join(lines).encode()).hexdigest())


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('variant', choices=['original', 'original_cxl', 'modified', 'modified_cxl', 'all'], nargs='?', default='modified_cxl')
    p.add_argument('--cxx', default=os.getenv('CXX'))
    p.add_argument('--out', type=Path, default=BASE / 'build')
    args = p.parse_args()
    variants = ['original', 'original_cxl', 'modified', 'modified_cxl'] if args.variant == 'all' else [args.variant]
    check_sources()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    bundled = ROOT / '.tools/llvm-18.1.8/bin/clang++'
    cxx = args.cxx or (str(bundled) if bundled.exists() else shutil.which('clang++-18') or shutil.which('clang++') or shutil.which('g++'))
    if not cxx:
        p.error('C++17 compiler required (Clang 18 preferred)')
    if str(bundled) == cxx:
        env['LD_LIBRARY_PATH'] = str(ROOT / '.tools/libtinfo5-root/lib/x86_64-linux-gnu') + ':' + env.get('LD_LIBRARY_PATH', '')
        env['LIBRARY_PATH'] = str(ROOT / '.tools/libstdcxx') + ':' + env.get('LIBRARY_PATH', '')
    version = subprocess.check_output([cxx, '--version'], env=env, text=True)
    common = [cxx, '-std=c++17', '-pthread', '-march=native']
    if str(bundled) == cxx:
        gcc = subprocess.check_output(['gcc', '-print-libgcc-file-name'], text=True).strip()
        common.append('--gcc-install-dir=' + str(Path(gcc).parent))
    includes = ['-I' + str(BASE), '-I' + str(ROOT / 'runtime/include')]
    runtime_commands, runtime_sources = [], []
    runtime_library = out / 'libarbiter_runtime.a'
    if any(variant.endswith('_cxl') for variant in variants):
        # Compile the actual Arbiter runtime sources, never a private copy.
        objects = []
        for name in ['arbiter_runtime_site', 'arbiter_jemalloc_arena']:
            source = ROOT / 'runtime/src' / (name + '.cpp')
            obj = out / (name + '.o')
            command = [*common, '-O3', '-DNDEBUG', '-fPIC', '-DARBITER_HAS_NUMA_ARENA=1',
                       *includes, '-c', str(source), '-o', str(obj)]
            subprocess.run(command, env=env, check=True)
            runtime_commands.append(command)
            runtime_sources.append(source)
            objects.append(str(obj))
        command = ['ar', 'rcs', str(runtime_library), *objects]
        subprocess.run(command, check=True)
        runtime_commands.append(command)
        runtime_sources.append(ROOT / 'runtime/src/arbiter_jemalloc_arena.h')
    for variant in variants:
        family = variant.removesuffix('_cxl')
        cxl = variant.endswith('_cxl')
        source = BASE / (variant + '.cpp')
        sources = [source] + ([BASE / 'experiment.h', ROOT / 'runtime/include/arbiter_runtime_site.h'] if variant != 'original' else [])
        if cxl:
            sources += runtime_sources
        defines = ['-DARBITER_MICRO_ENTRY_BYTES=64', '-DARBITER_MICRO_EPOCH_STORE=1'] if family == 'modified' else []
        binary = out / variant
        command = [*common, '-O2', '-g', '-gdwarf-4', *defines, *includes, str(source),
                   *([str(runtime_library)] if cxl else []), '-Wl,--no-as-needed', '-ljemalloc', '-lnuma', '-o', str(binary)]
        subprocess.run(command, env=env, check=True)
        manifest = dict(variant=variant, family=family, cxl=cxl, compiler=version,
                        commands=[*(runtime_commands if cxl else []), command],
                        source_hashes={os.path.relpath(path, BASE): sha(path) for path in sources},
                        entry_bytes=32 if family == 'original' else 64,
                        epoch_store=0 if family == 'original' else 1,
                        allocation_only_diff=variant == 'original_cxl', binary_sha256=sha(binary),
                        worker_assembly=worker_assembly(binary))
        (out / (variant + '.json')).write_text(json.dumps(manifest, indent=2) + '\n')
        print(json.dumps(dict(binary=str(binary), variant=variant, entry_bytes=manifest['entry_bytes'],
                              worker_assembly=manifest['worker_assembly']), indent=2))


if __name__ == '__main__':
    main()
