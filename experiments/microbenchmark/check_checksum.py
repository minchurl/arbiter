#!/usr/bin/env python3
"""Check archived invariants and compare the measured executable to a serial oracle.

Single-worker replay uses the actual completed operation count, not wall time.
These runs diagnose correctness and must never enter performance summaries.
"""
import argparse
import csv
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import subprocess
from zoneinfo import ZoneInfo

import run as benchmark

BASE = Path(__file__).resolve().parent
ROOT = BASE.parents[1]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def check_archives():
    checked = []
    for name, expected in [('20261211-confirm', 10), ('20261211-boundaries', 12)]:
        directory = BASE / 'results' / name
        manifest = json.loads((directory / 'manifest.json').read_text())
        rows = list(csv.DictReader((directory / 'runs.csv').open()))
        if len(rows) != expected:
            raise RuntimeError('Incomplete archived suite: ' + name)
        for row in rows:
            stem = directory / f"{row['case']}-r{row['round']}-p{row['ballast_percent']}-a{row['attempt']}"
            log = stem.with_suffix('.log').read_text()
            case = next(c for c in manifest['config']['cases'] if c['name'] == row['case'])
            result = benchmark.validate(log, manifest['config'], case, int(row['ballast_percent']), False, manifest['build'])
            for key in ['operations', 'reads', 'writes', 'ballast_cxl_pages']:
                if result[key] != int(row[key]):
                    raise RuntimeError('CSV differs from raw log: ' + str(stem))
            checksum = int(benchmark.single(log, 'result: ')['checksum'], 16)
            if not 0 <= checksum < (1 << 64):
                raise RuntimeError('Invalid checksum format: ' + str(stem))
            checked.append(dict(suite=name, case=row['case'], round=int(row['round']),
                                ballast_percent=int(row['ballast_percent']), checksum=hex(checksum),
                                invariant_checks='pass', checksum_oracle='unavailable: concurrent mixed reads/writes',
                                raw_log_sha256=sha(stem.with_suffix('.log'))))
    return checked


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--build-dir', type=Path, default=BASE / 'build')
    parser.add_argument('--local-node', type=int, default=0)
    parser.add_argument('--cxl-node', type=int, default=2)
    args = parser.parse_args()
    build_dir = args.build_dir.resolve()
    binary = build_dir / 'microbenchmark'
    build = json.loads((build_dir / 'build.json').read_text())
    if sha(binary) != build['binary_sha256']:
        raise RuntimeError('Measured executable differs from build manifest')
    for path, digest in build['source_hashes'].items():
        if Path(path).suffix in ('.cpp', '.h') and sha(BASE / path) != digest:
            raise RuntimeError('Measured source has changed: ' + path)
    if args.local_node == args.cxl_node:
        parser.error('local and CXL nodes must differ')
    now = datetime.now(ZoneInfo('Asia/Seoul')).strftime('%Y%m%d-%H%M%S')
    output = (args.output or BASE / 'results' / (now + '-checksum')).resolve()
    output.mkdir(parents=True, exist_ok=False)
    archived = check_archives()
    (output / 'archived-invariants.json').write_text(json.dumps(archived, indent=2) + '\n')
    print(f'Archived checks: {len(archived)}/22 passed. Concurrent checksums have no recorded oracle.', flush=True)

    env = {k: v for k, v in os.environ.items() if not k.startswith(('ARBITER_', 'XINDEX_', 'MALLOC_CONF'))}
    env['ARBITER_ARENA_REPORT'] = '1'
    compiler = build['commands'][0][0]
    bundled = ROOT / '.tools/llvm-18.1.8/bin/clang++'
    if compiler == str(bundled):
        env['LD_LIBRARY_PATH'] = str(ROOT / '.tools/libtinfo5-root/lib/x86_64-linux-gnu') + ':' + env.get('LD_LIBRARY_PATH', '')
        env['LIBRARY_PATH'] = str(ROOT / '.tools/libstdcxx') + ':' + env.get('LIBRARY_PATH', '')
    source = BASE / 'diagnostics/serial_reference.cpp'
    oracle = build_dir / 'checksum-reference'
    compiler_args = [arg for arg in build['commands'][0] if arg.startswith('--gcc-install-dir=')]
    compile_command = [compiler, '-std=c++17', '-O2', *compiler_args, str(source), '-o', str(oracle)]
    subprocess.run(compile_command, env=env, check=True)
    manifest = dict(recorded_at=datetime.now(ZoneInfo('Asia/Seoul')).isoformat(),
                    benchmark_sha256=sha(binary), reference_sha256=sha(oracle),
                    source_sha256=sha(source), checker_sha256=sha(Path(__file__)),
                    compile_command=compile_command, local_node=args.local_node, cxl_node=args.cxl_node,
                    scope='Single-worker exact checksum replay; diagnostic only. Historical 32-worker mixed checksums cannot be replayed.')
    (output / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')

    # Read-only, write-only and mixed branches; both reported table sizes.
    cases = [(16, 32, read, percent) for read in (0, 50, 100) for percent in (0, 50, 100)]
    cases += [(256, 32, 50, percent) for percent in (0, 50, 100)]
    # Also use the actual performance workload's 8 GiB payload.
    cases += [(16, 8192, 50, percent) for percent in (0, 50, 100)]
    results = []

    def capture(command, path):
        scoped = ['systemd-run', '--user', '--scope', '--quiet', '-p', 'MemoryMax=64G', '-p', 'MemorySwapMax=0', '--',
                  'timeout', '--kill-after=10', '180', 'numactl', '--cpunodebind=' + str(args.local_node),
                  '--membind=' + str(args.local_node), *command]
        path.with_suffix('.command.json').write_text(json.dumps(scoped, indent=2) + '\n')
        with path.open('w') as log:
            process = subprocess.run(scoped, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=200)
        if process.returncode:
            raise RuntimeError(f'Failed ({process.returncode}): {path}\n' + path.read_text()[-2000:])
        return path.read_text()

    for entries, ballast_mib, read, percent in cases:
        label = f'h{entries}-mb{ballast_mib}-read{read}-p{percent}'
        print(label, flush=True)
        if sha(binary) != manifest['benchmark_sha256']:
            raise RuntimeError('Measured executable changed during checksum audit')
        log = capture([str(binary), '--victims', '1', '--noise', '0', '--mode', 'none', '--duration', '1',
                       '--table-size', str(entries), '--ballast-mb', str(ballast_mib), '--read-pct', str(read),
                       '--local-node', str(args.local_node), '--cxl-node', str(args.cxl_node), '--table-node', str(args.cxl_node),
                       '--ballast-cxl-percent', str(percent), '--check-pages-after'], output / (label + '.actual.log'))
        config = dict(victims=1, ballast_mib=ballast_mib, read_percent=read, local_node=args.local_node,
                      cxl_node=args.cxl_node, table_node=args.cxl_node)
        actual = benchmark.validate(log, config, dict(table_size=entries, seconds=1), percent, False, build)
        checksum = int(benchmark.single(log, 'result: ')['checksum'], 16)
        reference = benchmark.single(capture([str(oracle), str(entries), str(ballast_mib), str(read),
                                             str(actual['operations'])], output / (label + '.reference.log')), 'reference: ')
        expected = int(reference['checksum'], 16)
        if checksum != expected or actual['writes'] != int(reference['writes']):
            raise RuntimeError(f'Checksum/reference mismatch: {label}, observed={checksum:#x}, expected={expected:#x}')
        row = dict(case=label, workers=1, table_size=entries, ballast_mib=ballast_mib, read_percent=read,
                   ballast_percent=percent, operations=actual['operations'], writes=actual['writes'],
                   checksum=hex(checksum), expected_checksum=hex(expected),
                   expected_table_sum=reference['table_sum'], expected_ballast_sum=reference['ballast_sum'],
                   ballast_cxl_pages=actual['ballast_cxl_pages'], status='pass', diagnostic=True)
        results.append(row)
        benchmark.write_csv(output / 'checks.csv', results)
        print(f'  {checksum:#x} == {expected:#x}; writes={actual["writes"]}; PASS', flush=True)
    summary = dict(archived_invariant_checks=len(archived), exact_checksum_checks=len(results),
                   mismatches=0, benchmark_sha256_unchanged=sha(binary) == manifest['benchmark_sha256'],
                   all_diagnostic=True, results=results)
    (output / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    print(f'PASS: {len(results)} exact checksum checks; existing performance executable unchanged. {output}', flush=True)


if __name__ == '__main__':
    main()
