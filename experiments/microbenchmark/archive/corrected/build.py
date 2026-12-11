#!/usr/bin/env python3
"""Build the vendored microbenchmark without the Arbiter LLVM plugin."""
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


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--cxx', default=os.getenv('CXX'))
    p.add_argument('--out', type=Path, default=BASE / 'build')
    p.add_argument('--entry-bytes', type=int, choices=[32, 64], default=64)
    p.add_argument('--epoch-store', type=int, choices=[0, 1], default=1)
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
    workload_flags = ['-O2', '-g', '-gdwarf-4', '-DARBITER_MICRO_ENTRY_BYTES=' + str(args.entry_bytes),
                      '-DARBITER_MICRO_EPOCH_STORE=' + str(args.epoch_store)]
    commands = []

    def run(command):
        commands.append(command)
        subprocess.run(command, env=env, check=True)

    provenance = json.loads((BASE / 'provenance.json').read_text())
    for path, expected in provenance['frozen_sha256'].items():
        if sha(BASE / path) != expected:
            raise RuntimeError('Frozen source changed: ' + path)
    baseline = (BASE / 'baseline/coherence_noise.cpp').read_text()
    modified = (BASE / 'modified/coherence_noise.cpp').read_text()
    assert worker(baseline) == worker(modified), 'Timed worker source changed'
    objects = []
    for name in ['arbiter_runtime_site', 'arbiter_jemalloc_arena']:
        obj = out / (name + '.o')
        run([*common, '-O3', '-DNDEBUG', '-fPIC', '-DARBITER_HAS_NUMA_ARENA=1', *includes,
             '-c', str(BASE / 'support/runtime' / (name + '.cpp')), '-o', str(obj)])
        objects.append(str(obj))
    libs = ['-Wl,--no-as-needed', '-ljemalloc', '-lnuma']
    run([*common, *workload_flags, *includes, str(BASE / 'modified/coherence_noise.cpp'),
         str(BASE / 'support/placement.cpp'), *objects, *libs, '-o', str(out / 'microbenchmark')])
    run([*common, *workload_flags, *includes, str(BASE / 'baseline/coherence_noise.cpp'),
         *libs, '-o', str(out / 'corrected-baseline')])
    # The unsafe supplied original is built only for source/assembly inspection.
    run([*common, '-O2', '-g', '-gdwarf-4', str(BASE / 'original/coherence_noise.cpp'),
         *libs, '-o', str(out / 'supplied-original')])
    for label, old in [('original-to-modified', (BASE / 'original/coherence_noise.cpp').read_text()),
                       ('baseline-to-modified', baseline)]:
        (out / (label + '.diff')).write_text(''.join(difflib.unified_diff(
            old.splitlines(True), modified.splitlines(True), fromfile=label.split('-to-')[0] + '/coherence_noise.cpp', tofile='modified/coherence_noise.cpp')))
    snapshots = {str(path.relative_to(BASE)): sha(path) for path in BASE.rglob('*')
                 if path.is_file() and path.suffix in ('.cpp', '.h', '.py', '.json')
                 and not any(part in ('build', 'results', '__pycache__') for part in path.relative_to(BASE).parts)}
    manifest = dict(compiler=version, commands=commands, source_hashes=snapshots,
                    entry_bytes=args.entry_bytes, epoch_store=args.epoch_store,
                    binary_sha256=sha(out / 'microbenchmark'), worker_source_identical=True)
    symbol = '_ZL13victim_threadi6ConfigP12VictimResult'
    assembly = {}
    for name in ['corrected-baseline', 'microbenchmark']:
        asm = subprocess.check_output(['objdump', '-d', '--no-show-raw-insn', '--disassemble=' + symbol, str(out / name)], text=True)
        (out / (name + '.worker.asm')).write_text(asm)
        lines = []
        for line in asm.splitlines():
            match = re.match(r'\s*[0-9a-f]+:\s*(.*)', line)
            if match:
                code = re.sub(r'-?0x[0-9a-f]+\(%rip\)', 'RIP', match[1])
                lines.append(re.sub(r'\b[0-9a-f]+ (?=<)', 'ADDR ', code))
        assembly[name] = dict(instructions=len(lines), sha256=hashlib.sha256('\n'.join(lines).encode()).hexdigest())
    manifest['worker_assembly'] = assembly
    manifest['worker_assembly_identical'] = len({x['sha256'] for x in assembly.values()}) == 1
    (out / 'build.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print(json.dumps({'binary': str(out / 'microbenchmark'), 'entry_bytes': args.entry_bytes,
                      'worker_source_identical': True, 'worker_assembly': assembly}, indent=2))


if __name__ == '__main__':
    main()
