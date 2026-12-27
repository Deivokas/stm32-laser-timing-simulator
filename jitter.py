import sys, numpy as np, matplotlib.pyplot as plt

TS = 1e9 / 24e6                          # ns per sample (41.67 ns)
x = np.fromfile(sys.argv[1], dtype=np.uint8)

def rising(bit):
    b = (x >> bit) & 1
    return np.flatnonzero(np.diff(b) == 1) + 1

osc = rising(0)
results = {}
for name, bit in [("hardware trigger (D9)", 1), ("software trigger (D7)", 3)]:
    e = rising(bit)
    idx = np.searchsorted(osc, e) - 1          # last oscillator edge before each trigger
    ok = idx >= 0
    d = (e[ok] - osc[idx[ok]]) * TS
    results[name] = d
    print(f"{name}: n={len(d)}  mean={d.mean():.1f} ns  sd={d.std():.1f} ns  "
          f"min={d.min():.0f}  max={d.max():.0f} ns")

fig, ax = plt.subplots(figsize=(8, 4))
bins = np.arange(0, 3000, TS)
for name, d in results.items():
    ax.hist(d, bins=bins, alpha=0.7, label=name)
ax.set_yscale("log"); ax.set_xlabel("delay after oscillator edge (ns)")
ax.set_ylabel("count"); ax.legend(); ax.grid(alpha=0.3)
plt.tight_layout(); plt.savefig("jitter.png", dpi=120); plt.show()
