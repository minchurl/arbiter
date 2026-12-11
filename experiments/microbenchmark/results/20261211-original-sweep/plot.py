"""Render the single-run sweep from its raw CSV; no interpolation or error bars."""
from pathlib import Path
import csv
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

base = Path(__file__).resolve().parent
rows = sorted(csv.DictReader((base / 'runs.csv').open()), key=lambda r: int(r['ballast_percent']))
x = [int(r['ballast_percent']) for r in rows]
y = [float(r['mops']) for r in rows]
reference = y[x.index(0)]
change = [(v / reference - 1) * 100 for v in y]
contaminated = [r['host_contaminated'] == 'True' for r in rows]
fig, axes = plt.subplots(2, 1, figsize=(11, 7.3), sharex=True, gridspec_kw={'height_ratios': [1.35, 1]})
fig.suptitle('CXL ballast fraction: one 30-second run per point', fontsize=15, fontweight='bold')
axes[0].plot(x, y, color='#2563eb', linewidth=2, marker='o', markersize=6)
axes[0].axhline(reference, color='#64748b', linestyle='--', linewidth=1, label='0% reference')
for percent, mops, dirty in zip(x, y, contaminated):
    axes[0].annotate(f'{mops:.2f}' + ('*' if dirty else ''), (percent, mops), xytext=(0, 10),
                     textcoords='offset points', ha='center', fontsize=9, color='#b91c1c' if dirty else '#0f172a')
axes[0].set_ylabel('Throughput (Mops/s)')
axes[0].set_ylim(0, max(y) * 1.23)
axes[0].legend(frameon=False, loc='lower left')
colors = ['#94a3b8' if i == 0 else '#16a34a' if d > 0 else '#ea580c' for i, d in enumerate(change)]
axes[1].bar(x, change, width=6, color=colors)
axes[1].axhline(0, color='#475569', linewidth=1)
for percent, delta in zip(x, change):
    axes[1].annotate(f'{delta:+.2f}%', (percent, delta), xytext=(0, 5 if delta >= 0 else -13),
                     textcoords='offset points', ha='center', fontsize=9)
axes[1].set_ylim(min(change) - 8, max(change) + 8)
axes[1].set_ylabel('Change vs 0% (%)')
axes[1].set_xlabel('Ballast pages on CXL (%)')
axes[1].set_xticks(x)
for ax in axes:
    ax.grid(axis='y', alpha=.2)
    ax.set_axisbelow(True)
    ax.spines[['top', 'right']].set_visible(False)
fig.text(.5, .015, 'Original loop | 16 x 32 B entries | 32 workers | 8 GiB ballast | table fixed on CXL | weighted 2 MiB windows', ha='center', fontsize=9, color='#475569')
fig.tight_layout(rect=[0, .045, 1, .96])
fig.savefig(base / 'sweep.png', dpi=180)
fig.savefig(base / 'sweep.svg')

# Normalize exporter whitespace for readable, clean Git diffs.
svg = base / 'sweep.svg'
svg.write_text('\n'.join(line.rstrip() for line in svg.read_text().splitlines()) + '\n')
