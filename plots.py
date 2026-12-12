import json, os, sys
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.ticker

root, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)

BLUE, ORANGE, GRAY = "#257de0", "#f47230", "#8a8a8a"
INK, INK2, GRID = "#1f1f1f", "#5c5c5c", "#e6e6e6"
plt.rcParams.update({
    "font.size": 8, "axes.edgecolor": INK2, "axes.labelcolor": INK, "xtick.color": INK2,
    "ytick.color": INK2, "axes.spines.top": False, "axes.spines.right": False,
    "axes.grid": True, "axes.grid.axis": "y", "grid.color": GRID, "grid.linewidth": 0.6,
    "axes.axisbelow": True, "pdf.fonttype": 42,
})

def load(name):
    return json.load(open(os.path.join(root, name, "summary.json")))

def err(s, m):
    d = s[m]
    return d["median"], d["median"] - d["min"], d["max"] - d["median"]

main = load("vtx_main")
order = [c for c in ["eevdf", "simple", "full", "noclass", "noslice", "noage", "preempt"] if c in main]
names = {"eevdf": "EEVDF", "simple": "scx_simple", "full": "interactive", "noclass": "-classify",
         "noslice": "-slices", "noage": "-age", "preempt": "+preempt"}
colors = [GRAY if c in ("eevdf", "simple") else (BLUE if c == "full" else "#84b9f3") for c in order]

panels = [("p99", "P99 wakeup latency (ms, log)", 1e-3), ("p999", "P99.9 wakeup latency (ms, log)", 1e-3),
          ("hog_work_s", "Hog throughput (10$^3$ units/s)", 1e-3)]
fig, axes = plt.subplots(1, 3, figsize=(7.0, 2.1))
for ax, (m, title, scale) in zip(axes, panels):
    med, lo, hi = zip(*[err(main[c], m) for c in order])
    x = range(len(order))
    ax.bar(x, [v * scale for v in med], color=colors, width=0.7, edgecolor="white", linewidth=1)
    ax.errorbar(x, [v * scale for v in med], yerr=[[v * scale for v in lo], [v * scale for v in hi]],
                fmt="none", ecolor=INK, elinewidth=0.8, capsize=2)
    ax.set_xticks(list(x)); ax.set_xticklabels([names[c] for c in order], rotation=45, ha="right")
    ax.set_title(title, fontsize=8, color=INK, loc="left")
    if m != "hog_work_s":
        ax.set_yscale("log"); ax.set_ylim(0.02, 100)
        ax.grid(True, which="major", axis="y")
        ax.yaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(lambda v, _: "%g" % v))
        for xi, v, h in zip(x, med, hi):
            ax.text(xi, (v + h) * scale * 1.25, ("%.2f" % (v * scale)) if v < 1000 else ("%.1f" % (v * scale)),
                    ha="center", va="bottom", fontsize=6, color=INK2)
fig.tight_layout()
fig.savefig(os.path.join(out, "main.pdf")); fig.savefig(os.path.join(out, "main.png"), dpi=300)

si, sb = load("vtx_sweep_i"), load("vtx_sweep_b")
fig, axes = plt.subplots(1, 2, figsize=(3.4, 1.8), sharey=True)
for ax, s, pre, lab in ((axes[0], si, "i", "Interactive slice (ms)"), (axes[1], sb, "b", "Batch slice (ms)")):
    keys = sorted(s, key=lambda k: int(k[1:]))
    xs = [int(k[1:]) / 1000 for k in keys]
    for m, col, nm in (("p99", BLUE, "P99"), ("p999", ORANGE, "P99.9")):
        med, lo, hi = zip(*[err(s[k], m) for k in keys])
        ax.errorbar(xs, [v / 1000 for v in med], yerr=[[v / 1000 for v in lo], [v / 1000 for v in hi]],
                    color=col, marker="o", ms=4, lw=1.5, capsize=2, elinewidth=0.7, label=nm)
    ax.set_xscale("log", base=2); ax.set_xticks(xs); ax.set_xticklabels(["%g" % v for v in xs])
    ax.set_xlabel(lab); ax.set_yscale("log")
    ax.yaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(lambda v, _: "%g" % v))
axes[0].set_ylabel("Wakeup latency (ms)")
axes[1].legend(frameon=False, fontsize=7, loc="lower right")
fig.tight_layout()
fig.savefig(os.path.join(out, "sweep.pdf")); fig.savefig(os.path.join(out, "sweep.png"), dpi=300)
print("wrote", out)
