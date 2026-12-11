#!/usr/bin/env python3
"""Run paired placements using one binary; retain commands, logs and page checks."""
import argparse
import csv
from datetime import datetime
import hashlib
import itertools
import json
import os
from pathlib import Path
import re
import shutil
import signal
import statistics
import subprocess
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


def validate(log, config, case, percent, diagnostic, build):
    result = single(log, 'result: ')
    check = single(log, 'validation: ')
    layout = single(log, 'layout: ')
    options = single(log, 'experiment: ')
    workload = single(log, 'config: ')
    sizes = single(log, '  table_size=')
    ops = int(result['total_ops'])
    seconds = float(result['elapsed'].removesuffix('s'))
    assert ops > 0 and ops % 64 == 0
    assert abs(seconds - case['seconds']) <= max(.5, case['seconds'] * .05)
    assert check['status'] == 'ok' and int(check['writes']) == int(check['versions'])
    assert int(check['reads']) + int(check['writes']) == ops
    if config['read_percent'] in (0, 100):
        assert int(check['reads' if config['read_percent'] == 0 else 'writes']) == 0
    else:
        assert abs(int(check['reads']) / ops - config['read_percent'] / 100) < .02
    assert int(layout['entry_bytes']) == build['entry_bytes'] and layout['table_alignment'] == '0'
    assert int(layout['epoch_store']) == build['epoch_store']
    for name in ['local_node', 'cxl_node', 'table_node']:
        assert int(options[name]) == config[name]
    assert int(options['ballast_cxl_percent']) == percent
    assert int(workload['victims']) == config['victims'] and workload['mode'] == 'none'
    assert workload['noise'].startswith('0(')
    assert int(sizes['table_size']) == case['table_size'] and sizes['ballast'] == f"{config['ballast_mib']}MB"
    assert int(sizes['read_pct']) == config['read_percent']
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
    for name, size in [('table', case['table_size'] * build['entry_bytes']), ('ballast', config['ballast_mib'] << 20)]:
        row = pages['after', name]
        total, local, cxl = (int(row[key]) for key in ['pages', 'local_pages', 'cxl_pages'])
        assert int(row['bytes']) == size and total == local + cxl
        if name == 'table':
            assert (cxl if config['table_node'] == config['cxl_node'] else local) == total
        elif percent in (0, 100):
            assert (local if percent == 0 else cxl) == total
        else:
            assert abs(cxl - total / 2) <= 1
        if diagnostic:
            for key in ['pages', 'local_pages', 'cxl_pages', 'order_hash']:
                assert pages['before', name][key] == row[key], 'Page placement changed'
    return dict(operations=ops, seconds=seconds, mops=ops / seconds / 1e6,
                reads=int(check['reads']), writes=int(check['writes']),
                table_cxl_pages=int(pages['after', 'table']['cxl_pages']),
                ballast_pages=int(pages['after', 'ballast']['pages']),
                ballast_cxl_pages=int(pages['after', 'ballast']['cxl_pages']),
                target_assigned_bytes=int(plan['target_assigned_bytes']), valid=True)


def summarize(rows):
    summary = []
    for name in dict.fromkeys(r['case'] for r in rows):
        subset = [r for r in rows if r['case'] == name]
        baseline = {r['round']: r for r in subset if r['ballast_percent'] == 0}
        for percent in sorted({r['ballast_percent'] for r in subset} - {0}):
            treatment = {r['round']: r for r in subset if r['ballast_percent'] == percent}
            rounds = sorted(baseline.keys() & treatment.keys())
            if not rounds:
                continue
            changes = [(treatment[i]['mops'] / baseline[i]['mops'] - 1) * 100 for i in rounds]
            samples = sorted(statistics.mean(s) for s in itertools.product(changes, repeat=len(changes)))
            summary.append(dict(case=name, ballast_percent=percent, pairs=len(rounds),
                                baseline_mops=statistics.mean(baseline[i]['mops'] for i in rounds),
                                treatment_mops=statistics.mean(treatment[i]['mops'] for i in rounds),
                                paired_change_percent=statistics.mean(changes), positive_pairs=sum(x > 0 for x in changes),
                                min_pair_percent=min(changes), max_pair_percent=max(changes),
                                bootstrap95_low=samples[int(len(samples) * .025)],
                                bootstrap95_high=samples[min(len(samples) - 1, int(len(samples) * .975))]))
    return summary


def write_csv(path, rows):
    if rows:
        with path.open('w', newline='') as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator='\n')
            writer.writeheader()
            writer.writerows(rows)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--config', type=Path, default=BASE / 'configs/confirm.json')
    p.add_argument('--binary', type=Path, default=BASE / 'build/microbenchmark')
    p.add_argument('--output', type=Path)
    p.add_argument('--diagnostic', action='store_true', help='Before/after full page queries; throughput excluded from summaries')
    args = p.parse_args()
    config = json.loads(args.config.read_text())
    binary = args.binary.resolve()
    build = json.loads((binary.parent / 'build.json').read_text())
    assert config['local_node'] != config['cxl_node']
    assert 1 <= config['victims'] <= 256 and 0 <= config['read_percent'] <= 100 and config['ballast_mib'] > 0
    assert config['table_node'] in (config['local_node'], config['cxl_node'])
    assert 0 <= config['quiet_seconds'] <= 60 and config['max_foreign_cpu_cores'] > 0
    assert len({c['name'] for c in config['cases']}) == len(config['cases'])
    for case in config['cases']:
        assert re.fullmatch(r'[a-zA-Z0-9_-]+', case['name'])
        assert case['table_size'] > 0 and case['seconds'] > 0 and 1 <= case['rounds'] <= 6
        assert 0 in case['ballast_percent'] and set(case['ballast_percent']) <= {0, 50, 100}
        assert len(set(case['ballast_percent'])) == len(case['ballast_percent'])
    assert sha(binary) == build['binary_sha256'], 'Binary changed since build'
    # The experiment is source-contained: changing its sources requires a rebuild.
    for path, expected in build['source_hashes'].items():
        if Path(path).suffix in ('.cpp', '.h'):
            assert sha(BASE / path) == expected, 'Rebuild after source change: ' + path
    now = datetime.now(ZoneInfo('Asia/Seoul')).strftime('%Y%m%d-%H%M%S')
    out = (args.output or BASE / 'results' / (now + ('-diagnostic' if args.diagnostic else ''))).resolve()
    out.mkdir(parents=True, exist_ok=False)
    env = {k: v for k, v in os.environ.items() if not k.startswith(('ARBITER_', 'XINDEX_', 'MALLOC_CONF'))}
    env['ARBITER_ARENA_REPORT'] = '1'
    manifest = dict(recorded_at=datetime.now(ZoneInfo('Asia/Seoul')).isoformat(), config=config,
                    diagnostic=args.diagnostic, binary=str(binary), binary_sha256=sha(binary),
                    build=build, runner_sha256=sha(Path(__file__)),
                    placement_check='Exact full-object page query AFTER timing in every run. Diagnostics additionally query before.',
                    protocol='Fixed-duration, alternate forward/reverse order, paired ratios. No migration; no hardware counters.')
    for name, command in [('numa', ['numactl', '--hardware']), ('cpu', ['lscpu']), ('kernel', ['uname', '-a'])]:
        manifest[name] = subprocess.check_output(command, text=True)
    for key, path in [('numa_balancing', '/proc/sys/kernel/numa_balancing'),
                      ('thp', '/sys/kernel/mm/transparent_hugepage/enabled'),
                      ('governor', '/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor')]:
        manifest[key] = Path(path).read_text().strip() if Path(path).exists() else None
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    rows = []
    print('Results:', out, flush=True)
    for case in config['cases']:
        for round_id in range(1, case['rounds'] + 1):
            order = case['ballast_percent'] if round_id % 2 else list(reversed(case['ballast_percent']))
            for percent in order:
                for attempt in range(1, 4):
                    wait_quiet(config['quiet_seconds'], config['max_foreign_cpu_cores'])
                    stem = out / f"{case['name']}-r{round_id}-p{percent}-a{attempt}"
                    command = ['systemd-run', '--user', '--scope', '--quiet', '-p', 'MemoryMax=64G', '-p', 'MemorySwapMax=0', '--',
                               '/usr/bin/time', '-f', '%M %W', '-o', str(stem.with_suffix('.time')),
                               'timeout', '--kill-after=10', str(max(180, case['seconds'] + 120)),
                               'numactl', '--cpunodebind=' + str(config['cpu_node']), '--membind=' + str(config['local_node']),
                               str(binary), '--victims', str(config['victims']), '--noise', '0', '--mode', 'none',
                               '--duration', str(case['seconds']), '--table-size', str(case['table_size']),
                               '--ballast-mb', str(config['ballast_mib']), '--read-pct', str(config['read_percent']),
                               '--local-node', str(config['local_node']), '--cxl-node', str(config['cxl_node']),
                               '--table-node', str(config['table_node']), '--ballast-cxl-percent', str(percent),
                               '--verify-pages' if args.diagnostic else '--check-pages-after']
                    assert sha(binary) == build['binary_sha256'], 'Executable changed during suite'
                    stem.with_suffix('.command.json').write_text(json.dumps(dict(command=command, environment={'ARBITER_ARENA_REPORT': '1'}, binary_sha256=sha(binary)), indent=2) + '\n')
                    print(f"{case['name']} round {round_id} ballast {percent}% (attempt {attempt})", flush=True)
                    start = time.monotonic()
                    before = snapshot()
                    busy = []
                    with stem.with_suffix('.log').open('w') as log_file:
                        process = subprocess.Popen(command, env=env, stdout=log_file, stderr=subprocess.STDOUT, start_new_session=True)
                        try:
                            while process.poll() is None:
                                time.sleep(.5)
                                after = snapshot()
                                busy += foreign(before, after, process.pid, config['max_foreign_cpu_cores'])
                                before = after
                            code = process.wait()
                        finally:
                            if process.poll() is None:
                                os.killpg(process.pid, signal.SIGTERM)
                                process.wait(timeout=20)
                    wall = time.monotonic() - start
                    stem.with_suffix('.host.json').write_text(json.dumps(dict(contaminated=bool(busy), foreign_processes=busy), indent=2) + '\n')
                    log = stem.with_suffix('.log').read_text()
                    if code:
                        raise RuntimeError(f'Benchmark failed ({code}): {stem}.log\n' + log[-2500:])
                    measured = validate(log, config, case, percent, args.diagnostic, build)
                    rss, swaps = map(int, stem.with_suffix('.time').read_text().split())
                    assert swaps == 0, 'Swap during benchmark'
                    if busy:
                        print('Rejected concurrent CPU load; keeping raw attempt:', busy, flush=True)
                        continue
                    row = dict(case=case['name'], table_size=case['table_size'], round=round_id, ballast_percent=percent,
                               attempt=attempt, **measured, wall_seconds=wall, peak_rss_kib=rss, swaps=swaps,
                               diagnostic=args.diagnostic)
                    rows.append(row)
                    write_csv(out / 'runs.csv', rows)
                    print(f"  {row['mops']:.3f} Mops/s; CXL ballast pages {row['ballast_cxl_pages']}/{row['ballast_pages']}; validation OK", flush=True)
                    break
                else:
                    raise RuntimeError('Three contaminated attempts; no accepted result for this condition')
    summary = [] if args.diagnostic else summarize(rows)
    write_csv(out / 'summary.csv', summary)
    (out / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    for row in summary:
        print(f"{row['case']} {row['ballast_percent']}%: {row['baseline_mops']:.3f} -> {row['treatment_mops']:.3f} Mops/s; "
              f"paired {row['paired_change_percent']:+.2f}% ({row['positive_pairs']}/{row['pairs']} positive)", flush=True)


if __name__ == '__main__':
    main()
