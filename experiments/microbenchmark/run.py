#!/usr/bin/env python3
"""Run one of four programs; CXL ratios apply only to the *_cxl versions."""
import argparse
from datetime import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import statistics
import subprocess
import tempfile
import time
from zoneinfo import ZoneInfo

BASE = Path(__file__).resolve().parent
HZ = os.sysconf('SC_CLK_TCK')


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def snapshot():
    rows = {}
    for path in Path('/proc').iterdir():
        if not path.name.isdigit():
            continue
        try:
            if not (path / 'cmdline').read_bytes():
                continue
            data = (path / 'stat').read_text()
            end = data.rindex(')')
            fields = data[end + 2:].split()
            rows[int(path.name)] = dict(parent=int(fields[1]), ticks=int(fields[11]) + int(fields[12]),
                                       start=int(fields[19]), name=data[data.index('(') + 1:end])
        except (FileNotFoundError, ProcessLookupError, PermissionError):
            pass
    return time.monotonic(), rows


def foreign(before, after, root_pid, threshold):
    ta, old = before
    tb, new = after
    excluded = {os.getpid(), root_pid}
    for rows in (old, new):
        while True:
            parents = {pid for pid, row in rows.items() if row['parent'] in excluded}
            if parents <= excluded:
                break
            excluded |= parents
    busy = []
    for pid, row in new.items():
        if pid in excluded or pid not in old or old[pid]['start'] != row['start']:
            continue
        cores = (row['ticks'] - old[pid]['ticks']) / HZ / (tb - ta)
        if cores > threshold:
            busy.append(dict(pid=pid, name=row['name'], cpu_cores=cores))
    return busy


def wait_quiet(seconds, threshold):
    steady = 0
    before = snapshot()
    deadline = time.monotonic() + 600
    while steady < seconds:
        time.sleep(1)
        after = snapshot()
        busy = foreign(before, after, None, threshold)
        steady = 0 if busy else steady + 1
        before = after
        if busy:
            print('Waiting for quiet host:', busy, flush=True)
        if time.monotonic() > deadline:
            raise RuntimeError('Host remained busy for 10 minutes; no measurement accepted')


def fields(line):
    return dict(re.findall(r'(\w+)=([^\s]+)', line))


def single(log, prefix):
    lines = [line for line in log.splitlines() if line.startswith(prefix)]
    if len(lines) != 1:
        raise ValueError(f'Expected exactly one {prefix!r} line, got {len(lines)}')
    return fields(lines[0])


def validate(log, config, percent, build):
    result = single(log, 'result: ')
    workload = single(log, 'config: ')
    sizes = single(log, '  table_size=')
    ops = int(result['total_ops'])
    seconds = float(result['elapsed'].removesuffix('s'))
    assert ops > 0 and ops % 64 == 0
    assert abs(seconds - config['duration']) <= max(.5, config['duration'] * .05)
    family = build.get('family', build['variant'].removesuffix('_cxl'))
    expected_layout = (32, 0) if family == 'original' else (64, 1)
    assert (build['entry_bytes'], build['epoch_store']) == expected_layout
    if family == 'modified':
        layout = single(log, 'layout: ')
        assert (int(layout['entry_bytes']), int(layout['epoch_store'])) == expected_layout
        assert int(layout['table_alignment']) == 0
        assert single(log, 'validation: ')['status'] == 'ok'
    mode, noise = config.get('mode', 'none'), config.get('noise', 0)
    n_maint = noise if mode in ('maint', 'combined') else 0
    n_spin = noise if mode == 'spin' else int(mode == 'combined')
    assert int(workload['victims']) == config['workers'] and workload['mode'] == mode
    assert workload['noise'] == f'{n_maint + n_spin}(maint={n_maint},spin={n_spin})'
    assert workload['duration'] == f"{config['duration']}s"
    assert int(sizes['table_size']) == config['entries'] and sizes['ballast'] == f"{config['ballast_mib']}MB"
    assert int(sizes['read_pct']) == config['read_percent']
    measured = dict(operations=ops, seconds=seconds, mops=ops / seconds / 1e6)
    # Historical records called the CXL versions original/modified, so old
    # manifests without the explicit cxl field still use placement validation.
    if not build.get('cxl', True):
        assert 'experiment: ' not in log and percent == 0
        return measured
    options = single(log, 'experiment: ')
    for name in ['local_node', 'cxl_node', 'table_node']:
        assert int(options[name]) == config[name]
    assert int(options['ballast_cxl_percent']) == percent
    assert int(options.get('stripe_pages', 0)) == config['stripe_pages']
    assert 'fallback_allocations=0' in log and 'query_error_pages=0' in log and 'mincore_error_batches=0' in log
    plan = single(log, 'arbiter-placement-site site=5 ')
    assert int(plan['target_percent']) == percent and int(plan['target_node']) == config['cxl_node']
    pages = {}
    for line in log.splitlines():
        if line.startswith('pages: '):
            row = fields(line)
            key = (row['phase'], row['object'])
            assert key not in pages
            pages[key] = row
    for name, size in [('table', config['entries'] * build['entry_bytes']), ('ballast', config['ballast_mib'] << 20)]:
        row = pages['after', name]
        total, local, cxl = (int(row[key]) for key in ['pages', 'local_pages', 'cxl_pages'])
        assert int(row['bytes']) == size and total == local + cxl and total > 0
        if name == 'table':
            assert (cxl if config['table_node'] == config['cxl_node'] else local) == total
        elif percent in (0, 100):
            assert (local if percent == 0 else cxl) == total
        else:
            assert abs(cxl - total * percent / 100) <= (config['stripe_pages'] or 1)
    return dict(**measured,
                table_cxl_pages=int(pages['after', 'table']['cxl_pages']),
                ballast_pages=int(pages['after', 'ballast']['pages']),
                ballast_cxl_pages=int(pages['after', 'ballast']['cxl_pages']),
                observed_ballast_percent=100 * int(pages['after', 'ballast']['cxl_pages']) / int(pages['after', 'ballast']['pages']))


def summarize(rows):
    summary = []
    baseline = {r['round']: r for r in rows if r['ballast_percent'] == 0}
    for percent in sorted({r['ballast_percent'] for r in rows} - {0}):
        treatment = {r['round']: r for r in rows if r['ballast_percent'] == percent}
        rounds = sorted(baseline.keys() & treatment.keys())
        if rounds:
            changes = [(treatment[i]['mops'] / baseline[i]['mops'] - 1) * 100 for i in rounds]
            summary.append(dict(ballast_percent=percent, pairs=len(rounds),
                                baseline_mops=statistics.mean(baseline[i]['mops'] for i in rounds),
                                treatment_mops=statistics.mean(treatment[i]['mops'] for i in rounds),
                                paired_change_percent=statistics.mean(changes),
                                host_contaminated=any(baseline[i]['host_contaminated'] or treatment[i]['host_contaminated'] for i in rounds)))
    return summary


def command_for(binary, config, percent):
    command = ['systemd-run', '--user', '--scope', '--quiet', '-p', 'MemoryMax=64G', '-p', 'MemorySwapMax=0', '--',
               'timeout', '--kill-after=10', str(max(180, config['duration'] + 120)),
               'numactl', '--cpunodebind=' + str(config['cpu_node']), '--membind=' + str(config['local_node']),
               str(binary), '--victims', str(config['workers']), '--noise', str(config.get('noise', 0)),
               '--mode', config.get('mode', 'none'),
               '--duration', str(config['duration']), '--table-size', str(config['entries']),
               '--ballast-mb', str(config['ballast_mib']), '--read-pct', str(config['read_percent'])]
    environment = {'ARBITER_ARENA_REPORT': '1'} if config['variant'].endswith('_cxl') else {}
    if config['variant'] == 'original_cxl':
        environment.update(MICRO_LOCAL_NODE=str(config['local_node']), MICRO_CXL_NODE=str(config['cxl_node']),
                           MICRO_TABLE_NODE=str(config['table_node']), MICRO_BALLAST_CXL_PERCENT=str(percent),
                           MICRO_CHECK_PAGES_AFTER='1', MICRO_PLACEMENT_STRIPE_PAGES=str(config['stripe_pages']))
    elif config['variant'] == 'modified_cxl':
        command += ['--local-node', str(config['local_node']), '--cxl-node', str(config['cxl_node']),
                    '--table-node', str(config['table_node']), '--ballast-cxl-percent', str(percent),
                    '--stripe-pages', str(config['stripe_pages']), '--check-pages-after']
    return command, environment


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.ArgumentDefaultsHelpFormatter)
    p.add_argument('variant', choices=['original', 'original_cxl', 'modified', 'modified_cxl'], nargs='?', default='modified_cxl')
    p.add_argument('--percent', type=int, nargs='+', help='*_cxl: 0 10 ... 100; ordinary versions: 0 only')
    p.add_argument('--rounds', type=int, default=1, help='Attempts per percentage; no automatic retries')
    p.add_argument('--duration', type=int, default=30, help='Timed seconds per attempt')
    p.add_argument('--entries', type=int, default=16)
    p.add_argument('--workers', type=int, default=32)
    p.add_argument('--mode', type=str.lower, choices=['none', 'spin', 'maint', 'combined'], default='none')
    p.add_argument('--noise', type=int, default=2, help='Noise threads; none uses 0; combined uses N maintenance threads plus 1 spin thread')
    p.add_argument('--ballast-mib', type=int, default=8192)
    p.add_argument('--read-percent', type=int, default=50)
    p.add_argument('--cpu-node', type=int, default=0)
    p.add_argument('--local-node', type=int, default=0)
    p.add_argument('--cxl-node', type=int, default=2)
    table = p.add_mutually_exclusive_group()
    table.add_argument('--table-placement', choices=['dram', 'cxl'],
                       help='Place the entire table independently of --percent (ballast only); default: cxl for *_cxl, dram otherwise')
    table.add_argument('--table-node', type=int, help='Explicit table NUMA node; alternative to --table-placement')
    p.add_argument('--stripe-pages', type=int, help='*_cxl: 512; 0 selects historical page interleave')
    p.add_argument('--quiet-seconds', type=int, default=5)
    p.add_argument('--max-foreign-cpu-cores', type=float, default=1.0)
    p.add_argument('--build-dir', type=Path, default=BASE / 'build')
    p.add_argument('--output', type=Path, help='New JSON file; default: build/runs/<variant>-<timestamp>.json')
    p.add_argument('--dry-run', action='store_true', help='Print commands without running benchmarks or writing results')
    args = p.parse_args()
    if not 0 <= args.noise <= 256:
        p.error('noise must be 0..256')
    if args.mode == 'none':
        args.noise = 0
    cxl = args.variant.endswith('_cxl')
    if args.table_node is None:
        if args.table_placement is None:
            args.table_placement = 'cxl' if cxl else 'dram'
        args.table_node = args.cxl_node if args.table_placement == 'cxl' else args.local_node
    else:
        args.table_placement = 'cxl' if args.table_node == args.cxl_node else 'dram'
    if args.stripe_pages is None:
        args.stripe_pages = 512 if cxl else 0
    config = {k: v for k, v in vars(args).items() if k not in ('build_dir', 'output', 'dry_run')}
    if config['percent'] is None:
        config['percent'] = list(range(0, 101, 10)) if cxl else [0]
    if args.rounds < 1 or args.duration < 1 or args.entries < 1 or args.ballast_mib < 1:
        p.error('rounds, duration, entries and ballast-mib must be positive')
    if not 1 <= args.workers <= 256 or not 0 <= args.read_percent <= 100:
        p.error('workers must be 1..256 and read-percent 0..100')
    if min(args.cpu_node, args.local_node, args.cxl_node, args.table_node) < 0 or args.local_node == args.cxl_node or args.table_node not in (args.local_node, args.cxl_node):
        p.error('Use distinct local/CXL nodes; table-node must be one of them')
    if not 0 <= args.quiet_seconds <= 60 or not args.max_foreign_cpu_cores > 0:
        p.error('quiet-seconds must be 0..60 and max-foreign-cpu-cores positive')
    stripe, percentages = config['stripe_pages'], config['percent']
    if not cxl and (percentages != [0] or stripe != 0 or args.table_node != args.local_node):
        p.error('CXL placement options require original_cxl or modified_cxl')
    if stripe != 0 and not 16 <= stripe <= 4096:
        p.error('stripe-pages must be 0 or 16..4096')
    if len(set(percentages)) != len(percentages) or any(not 0 <= n <= 100 for n in percentages):
        p.error('Percentages must be unique integers in 0..100')
    if not stripe and not set(percentages) <= {0, 50, 100}:
        p.error('Historical interleave supports only 0, 50 and 100 percent')
    binary = args.build_dir.resolve() / args.variant
    build = json.loads(binary.with_suffix('.json').read_text())
    assert build['variant'] == args.variant and sha(binary) == build['binary_sha256'], 'Rebuild this variant first'
    for path, expected in build['source_hashes'].items():
        assert sha(BASE / path) == expected, 'Rebuild after source change: ' + path
    if args.dry_run:
        print(json.dumps(dict(config=config, commands=[dict(percent=n, command=command_for(binary, config, n)[0],
                              environment=command_for(binary, config, n)[1]) for n in percentages]), indent=2))
        return
    now = datetime.now(ZoneInfo('Asia/Seoul'))
    out = (args.output or BASE / 'build/runs' / f"{args.variant}-{now:%Y%m%d-%H%M%S}.json").resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    manifest = dict(recorded_at=now.isoformat(), config=config, build=build, binary=str(binary),
                    runner_sha256=sha(Path(__file__)), single_attempt_per_condition=True,
                    protocol='Configured percentage order, reversed on even rounds. Placement queries after timing; no migration or automatic retries.')
    for name, command in [('numa', ['numactl', '--hardware']), ('cpu', ['lscpu']), ('kernel', ['uname', '-a'])]:
        manifest[name] = subprocess.check_output(command, text=True)
    for key, path in [('numa_balancing', '/proc/sys/kernel/numa_balancing'),
                      ('thp', '/sys/kernel/mm/transparent_hugepage/enabled'),
                      ('governor', '/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor')]:
        manifest[key] = Path(path).read_text().strip() if Path(path).exists() else None
    data = dict(variant=args.variant, manifest=manifest, runs=[], attempts=[], summary=[])
    with out.open('x') as f:
        f.write(json.dumps(data, indent=2) + '\n')
    env = {k: v for k, v in os.environ.items() if not k.startswith(('ARBITER_', 'MICRO_', 'XINDEX_', 'MALLOC_CONF'))}
    print('Results:', out, flush=True)
    print(f'Table: {args.table_placement.upper()} (node {args.table_node}); --percent controls ballast only.', flush=True)
    for round_id in range(1, args.rounds + 1):
        for percent in (percentages if round_id % 2 else list(reversed(percentages))):
            wait_quiet(args.quiet_seconds, args.max_foreign_cpu_cores)
            command, placement_env = command_for(binary, config, percent)
            assert sha(binary) == build['binary_sha256'], 'Executable changed during suite'
            print(f'{args.variant}: round {round_id}, ballast {percent}% (one attempt)', flush=True)
            start, before, busy = time.monotonic(), snapshot(), []
            with tempfile.TemporaryFile(mode='w+') as log_file:
                process = subprocess.Popen(command, env={**env, **placement_env}, stdout=log_file,
                                           stderr=subprocess.STDOUT, start_new_session=True)
                try:
                    while process.poll() is None:
                        time.sleep(.5)
                        after = snapshot()
                        busy += foreign(before, after, process.pid, args.max_foreign_cpu_cores)
                        before = after
                    code = process.wait()
                finally:
                    if process.poll() is None:
                        os.killpg(process.pid, signal.SIGTERM)
                        try:
                            process.wait(timeout=20)
                        except subprocess.TimeoutExpired:
                            os.killpg(process.pid, signal.SIGKILL)
                            process.wait()
                log_file.seek(0)
                log = log_file.read()
            attempt = dict(round=round_id, ballast_percent=percent, command=command, environment=placement_env,
                           returncode=code, wall_seconds=time.monotonic() - start,
                           host=dict(contaminated=bool(busy), foreign_processes=busy), log=log)
            data['attempts'].append(attempt)
            # Preserve raw evidence even when validation fails; never retry the condition.
            out.write_text(json.dumps(data, indent=2) + '\n')
            if code:
                raise RuntimeError(f'Benchmark failed ({code}); see {out}\n' + log[-2500:])
            measured = validate(log, config, percent, build)
            data['runs'].append(dict(round=round_id, ballast_percent=percent, **measured, host_contaminated=bool(busy)))
            data['summary'] = summarize(data['runs'])
            out.write_text(json.dumps(data, indent=2) + '\n')
            detail = f"CXL ballast {measured['observed_ballast_percent']:.5f}%" if cxl else 'ordinary allocations'
            print(f"  {measured['mops']:.3f} Mops/s; {detail}", flush=True)
            if busy:
                print('  Concurrent CPU load recorded; no rerun.', flush=True)
    for row in data['summary']:
        print(f"{row['ballast_percent']}%: {row['baseline_mops']:.3f} -> {row['treatment_mops']:.3f} Mops/s; "
              f"{row['paired_change_percent']:+.2f}% ({row['pairs']} pair(s))", flush=True)


if __name__ == '__main__':
    main()
