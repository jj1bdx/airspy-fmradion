"""Frequency response of the PilotLockDetector decimation filter."""
import pathlib

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

FS, R = 384000.0, 384
# The figure is written next to this script.
OUT = pathlib.Path(__file__).resolve().with_name("pilot-lock-detector-cic-response.png")

# Window exactly as in push(), oldest sample first.
n = np.arange(R)
u = n * (1.0 / R)
v = 1 - (n + 1) * (1.0 / R)
w0, w1, w2 = 0.5 * v * v, 0.5 * (1 + 2 * u * v), 0.5 * u * u
h = np.concatenate([w2, w1, w0]) * (2.0 / R)
dc = h.sum()

# Exact 3rd-order CIC, aligned to the nonzero support of h (h[0] = h[-1] = 0).
box = np.ones(R)
b3 = np.convolve(np.convolve(box, box), box)          # length 3R-2
cic = np.concatenate([[0.0], b3, [0.0]])
cic *= dc / cic.sum()


def mag(x, f):
    """|X(f)| / |X(0)|, evaluated directly at the frequencies f (Hz)."""
    f = np.atleast_1d(np.asarray(f, float))
    t = np.arange(len(x))
    return np.array([abs(np.exp(-2j * np.pi * fi / FS * t) @ x) for fi in f]) / x.sum()


def db(a):
    return 20 * np.log10(np.maximum(a, 1e-20))


NFFT = 768000                                          # 0.5 Hz step
f = np.fft.rfftfreq(NFFT, 1 / FS)
keep = f <= 80000
f = f[keep]
H = np.abs(np.fft.rfft(h, NFFT))[keep] / dc
C = np.abs(np.fft.rfft(cic, NFFT))[keep] / dc


def crossing(level_db):
    lo, hi = 0.0, 999.0
    for _ in range(50):
        mid = 0.5 * (lo + hi)
        lo, hi = (mid, hi) if db(mag(h, mid))[0] > level_db else (lo, mid)
    return lo


def peak(x, a, b):
    s = (f >= a) & (f <= b)
    i = np.argmax(x[s])
    return f[s][i], db(x[s][i])


print("symmetry max|h-h[::-1]|", np.abs(h - h[::-1]).max(), "h max", h.max())
print("max|h-cic|", np.abs(h - cic).max(), "relative to peak", np.abs(h - cic).max() / h.max())
s40 = f <= 40000
d = np.abs(db(H) - db(C))[s40]
print("dB diff <40k: max", d.max(), "at", f[s40][np.argmax(d)])
for floor in (-60, -80, -100):
    m = s40 & (db(C) > floor)
    dd = np.abs(db(H) - db(C))[m]
    print(f"  where CIC > {floor} dB: max diff {dd.max():.4f} dB at {f[m][np.argmax(dd)]} Hz")
print("first f with diff > 0.01 dB", f[s40][np.argmax(d > 0.01)])
print("max linear diff", np.abs(H - C).max(), db(np.abs(H - C).max()))
print("DC", dc, "analytic", 1 + (1 - 1 / R) ** 2, "err dB", db(dc / 2))
print("-3 dB", crossing(-3), "-3.0103", crossing(db(np.sqrt(0.5))), "-6 dB", crossing(-6))
for fr in (1000, 2000, 4000, 34000, 38000, 72000, 76000):
    print("null", fr, "h", db(mag(h, fr))[0], "cic", db(mag(cic, fr))[0])
for off in (1, 10, 100):
    for base in (1000, 38000):
        print("near", base, off, "h", db(mag(h, [base - off, base + off])), "cic", db(mag(cic, [base - off, base + off])))
for a in (1000, 2000, 3000):
    print("sidelobe", a, "h", peak(H, a, a + 1000), "cic", peak(C, a, a + 1000))
for a, b in ((4000, 34000), (34000, 72000), (42000, 72000), (37900, 38100), (75900, 76100)):
    print("worst", a, b, "h", peak(H, a, b), "cic", peak(C, a, b))
for name, x in (("h", h), ("cic", cic)):
    print("ENBW", name, (x ** 2).sum() / x.sum() ** 2 * FS, "500 Hz", db(mag(x, 500))[0])

# Plot
BLUE, ORANGE, AQUA = "#2a78d6", "#eb6834", "#1baf7a"
INK, MUTED, GRID, SURF = "#0b0b0b", "#52514e", "#e4e3df", "#fcfcfb"
plt.rcParams.update({
    "font.size": 9, "axes.titlesize": 10, "text.color": INK, "axes.labelcolor": MUTED,
    "xtick.color": MUTED, "ytick.color": MUTED, "axes.edgecolor": "#b5b4ae",
    "figure.facecolor": SURF, "axes.facecolor": SURF, "axes.spines.top": False,
    "axes.spines.right": False, "grid.color": GRID, "grid.linewidth": 0.6,
})
fig = plt.figure(figsize=(10, 6.9), dpi=160, layout="constrained")
gs = fig.add_gridspec(2, 2, height_ratios=[1, 1.9], width_ratios=[1.35, 1])
ax = fig.add_subplot(gs[0, 0])
zm = fig.add_subplot(gs[0, 1])
bx = fig.add_subplot(gs[1, :])
fig.suptitle("PilotLockDetector decimation filter (3rd-order CIC, R = 384, fs = 384 kHz)", fontsize=11.5)

ax.plot(np.arange(3 * R), h * 1000, color=BLUE, lw=2)
for x in (R, 2 * R):
    ax.axvline(x, color=MUTED, lw=0.9, ls=":")
top = h.max() * 1000
for i, label in enumerate(("oldest block: w2", "middle block: w1", "newest block: w0")):
    ax.text((i + 0.5) * R, top * 1.14, label, ha="center", va="bottom", color=MUTED, fontsize=8.5)
ax.set(xlim=(0, 3 * R - 1), ylim=(0, top * 1.32), xlabel="t (input samples, oldest first)",
       ylabel="h[t] (x 0.001)", title="Window h[t] (length 3R = 1152)")
ax.set_xticks([0, R, 2 * R, 3 * R - 1])

z = f <= 5000
zm.plot(f[z] / 1000, db(H[z]), color=BLUE, lw=1.5)
for x, txt in ((0.5, "500 Hz"),):
    y = db(mag(h, 500))[0]
    zm.plot(x, y, "o", color=ORANGE, ms=6, mec=SURF, mew=1)
    zm.annotate(f"{txt}: {y:.1f} dB", (x, y), (1.15, -6), color=INK, fontsize=8,
                arrowprops=dict(arrowstyle="-", color=MUTED, lw=0.7))
for a in (1000, 2000, 3000):
    fp, p = peak(H, a, a + 1000)
    zm.text(fp / 1000, p + 3, f"{p:.1f}", ha="center", va="bottom", fontsize=8, color=INK)
zm.set(xlim=(0, 5), ylim=(-100, 5), xlabel="Frequency (kHz)", ylabel="Magnitude (dB)",
       title="Zoom: 0 to 5 kHz (sidelobe peaks in dB)")
zm.grid(True)

bx.axvspan(4, 34, color=AQUA, alpha=0.13, lw=0)
bx.axvspan(42, 72, color=ORANGE, alpha=0.12, lw=0)
bx.plot(f / 1000, db(H), color=BLUE, lw=0.8)
for x in (38, 76):
    bx.axvline(x, color=INK, lw=0.9, ls="--")
box_kw = dict(fontsize=8.5, va="top", ha="center", color=INK,
              bbox=dict(facecolor=SURF, edgecolor="none", pad=2))
bx.text(19, 1, "4 to 34 kHz: L+R (mono) and\nL-R subcarrier after mixing", **box_kw)
bx.text(57, 1, "42 to 72 kHz: L-R subcarrier\nafter mixing", **box_kw)
bx.text(38, -18, "38 kHz: pilot\nmixing image, RDS", **box_kw)
bx.text(76, -18, "76 kHz: RDS", **box_kw)
f3 = crossing(-3)
bx.plot(f3 / 1000, -3, "o", color=ORANGE, ms=6, mec=SURF, mew=1, zorder=5)
bx.annotate(f"-3 dB at {f3:.0f} Hz\nPilot: 0 Hz (wanted)", (f3 / 1000, -3), (3.2, -12),
            fontsize=8.5, va="top", arrowprops=dict(arrowstyle="-", color=MUTED, lw=0.7), zorder=6,
            bbox=dict(facecolor=SURF, edgecolor="none", pad=2))
for a, b in ((4000, 34000), (42000, 72000)):
    fp, p = peak(H, a, b)
    bx.plot([a / 1000, b / 1000], [p, p], color=MUTED, lw=0.9)
    bx.text(b / 1000 - 0.5, p + 2, f"maximum in band: {p:.1f} dB", ha="right", va="bottom", fontsize=8, color=INK)
bx.set(xlim=(0, 80), ylim=(-160, 5), xlabel="Frequency at the filter input, after mixing with 19 kHz (kHz)",
       ylabel="Magnitude relative to DC (dB)", title="Magnitude response, 0 to 80 kHz (nulls every 1 kHz)")
bx.set_xticks(np.arange(0, 81, 4))
bx.grid(True, axis="y")
fig.savefig(OUT, dpi=160)
