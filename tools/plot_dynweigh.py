#!/usr/bin/env python3
"""Draw the figures in docs/DYNAMIC_WEIGHING.md from firmware/test/dynweigh_plotdata.

    firmware/test/plots.sh             (the normal way: builds, runs, draws)
    tools/plot_dynweigh.py <csv-dir> <out-dir>

Every figure is written twice, <name>.svg and <name>-dark.svg, so the doc can
pick one with <picture> to match the reader's GitHub theme. Output is
deterministic (fixed hash salt, no timestamp): re-running on unchanged code
changes no bytes, so a figure diff in a commit means the estimator changed.

Needs matplotlib (pip install matplotlib).
"""
import csv
import math
import os
import sys

import matplotlib
matplotlib.use("svg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.ticker import FuncFormatter, LogLocator, NullFormatter  # noqa: E402

# Validated with the dataviz palette checker (CVD + normal-vision separation),
# light against #ffffff, dark against GitHub's #0d1117. Light orange sits under
# 3:1 contrast, so every series also carries a direct label.
THEMES = {
    "light": dict(surface="#ffffff", ink="#191919", ink2="#666666", grid="#e7e7e7",
                  axis="#c2c2c2", blue="#257de0", orange="#f47230", raw="#9a9a9a",
                  wash="#191919", good="#0aac23", bad="#dc3c3d", warn="#d28e05", bandA=0.08),
    "dark": dict(surface="#0d1117", ink="#efefef", ink2="#9c9c9c", grid="#262b33",
                 axis="#474747", blue="#338ced", orange="#e76624", raw="#6b6f75",
                 wash="#efefef", good="#0aac23", bad="#eb6263", warn="#d28e05", bandA=0.18),
}
W_IN = 9.0          # ~900 px wide: GitHub's readable column


def load(path):
    with open(path) as f:
        rows = list(csv.DictReader(f))
    out = {}
    for k in rows[0]:
        col = []
        for r in rows:
            try:
                col.append(float(r[k]))
            except ValueError:
                col.append(r[k])
        out[k] = col
    return out


def style(t):
    plt.rcParams.update({
        "figure.facecolor": t["surface"], "axes.facecolor": t["surface"],
        "savefig.facecolor": t["surface"],
        "axes.edgecolor": t["axis"], "axes.linewidth": 0.8,
        "axes.labelcolor": t["ink2"], "axes.titlecolor": t["ink"],
        "axes.titlesize": 12.5, "axes.titleweight": "bold", "axes.titlelocation": "left",
        "axes.titlepad": 10, "axes.labelsize": 10.5,
        "axes.spines.top": False, "axes.spines.right": False,
        "axes.grid": True, "grid.color": t["grid"], "grid.linewidth": 0.8,
        "xtick.color": t["ink2"], "ytick.color": t["ink2"],
        "xtick.labelsize": 9.5, "ytick.labelsize": 9.5,
        "xtick.major.size": 0, "ytick.major.size": 0,
        "xtick.minor.size": 0, "ytick.minor.size": 0,
        "font.family": "DejaVu Sans", "font.size": 10.5, "text.color": t["ink"],
        "legend.frameon": False, "legend.fontsize": 9.5, "legend.labelcolor": t["ink"],
        "lines.solid_capstyle": "round", "lines.solid_joinstyle": "round",
        "svg.hashsalt": "dynweigh", "svg.fonttype": "path",
    })


def note(ax, t, x, y, s, **kw):
    kw.setdefault("color", t["ink2"])
    kw.setdefault("fontsize", 9.5)
    kw.setdefault("bbox", dict(boxstyle="round,pad=0.2", fc=t["surface"], ec="none", alpha=0.88))
    return ax.annotate(s, (x, y), **kw)


def grams(v, _pos=None):
    return f"{v:,.0f}"


def spans(ts, flags):
    """[start, end) runs where flags is truthy."""
    out, start = [], None
    for i, f in enumerate(flags):
        if f and start is None:
            start = ts[i]
        if not f and start is not None:
            out.append((start, ts[i]))
            start = None
    if start is not None:
        out.append((start, ts[-1]))
    return out


# ---------------------------------------------------------------------------
def fig_trace(d, t):
    W = 3200
    ts, raw = d["t"], d["raw"]
    fig, (a1, a2) = plt.subplots(2, 1, figsize=(W_IN, 6.4), sharex=True,
                                 gridspec_kw=dict(height_ratios=[1.15, 1], hspace=0.42))
    a1.plot(ts, raw, color=t["raw"], lw=1.0)
    a1.axhline(W, color=t["ink"], lw=1.2, ls=(0, (4, 3)))
    a1.set_title("What the load cell reads under a kicking baby", pad=22)
    a1.text(0, 1.03, "The pad reports force, F = W + (W/g)·a(t). It never holds still, so a "
            "“±3 g for 1.2 s” stability rule never fires.",
            transform=a1.transAxes, color=t["ink2"], fontsize=9.5)
    a1.set_ylabel("reading (g)")
    a1.yaxis.set_major_formatter(FuncFormatter(grams))
    # Record pressed somewhere around 9 s: the worst reading in that second
    k = max((i for i in range(len(ts)) if 9.0 <= ts[i] <= 10.0), key=lambda i: abs(raw[i] - W))
    a1.plot([ts[k]], [raw[k]], "o", ms=7, color=t["orange"], mec=t["surface"], mew=2, zorder=5)
    err = raw[k] - W
    note(a1, t, ts[k], raw[k], f"Record pressed at {ts[k]:.1f} s:\nthe snapshot is {err:+,.0f} g off".replace("-", "−"),
         xytext=(14, 0), textcoords="offset points", va="center", color=t["ink"])
    note(a1, t, 19.9, W, f"true weight {W:,} g", xytext=(0, 6), textcoords="offset points",
         ha="right", color=t["ink"])

    # bottom: the estimate, zoomed
    v = [i for i in range(len(ts)) if d["valid"][i]]
    tv = [ts[i] for i in v]
    est = [d["est"][i] for i in v]
    lo = [d["est"][i] - d["conf"][i] for i in v]
    hi = [d["est"][i] + d["conf"][i] for i in v]
    a2.fill_between(tv, lo, hi, color=t["blue"], alpha=0.14, lw=0)
    a2.plot(tv, est, color=t["blue"], lw=2)
    a2.axhline(W, color=t["ink"], lw=1.2, ls=(0, (4, 3)))
    a2.set_ylim(W - 60, W + 60)
    a2.set_title("What the estimator reports: tapered average ± its own error bar", pad=8)
    a2.set_ylabel("estimate (g)")
    a2.set_xlabel("seconds on the pad")
    a2.yaxis.set_major_formatter(FuncFormatter(grams))
    r = next(i for i in range(len(ts)) if d["ready"][i])
    a2.axvline(ts[r], color=t["ink2"], lw=1)
    note(a2, t, ts[r], W + 60,
         f"settled at {ts[r]:.1f} s: {d['est'][r]:,.0f} g ± {d['conf'][r]:.0f} g",
         xytext=(6, -14), textcoords="offset points", color=t["ink"])
    note(a2, t, 1.2, W - 52, "± error bar (shaded) — wide while it has seen little,\n"
         "and it says so instead of guessing", va="bottom")
    a2.set_xlim(0, 20)
    return fig


def fig_taper(d, t):
    T, f, h = d["T"], d["rms_flat"], d["rms_hann"]
    fig, ax = plt.subplots(figsize=(W_IN, 5.0))
    ax.axvspan(T[0], 1.5, color=t["wash"], alpha=0.05, lw=0)
    ax.plot(T, f, "o-", color=t["orange"], lw=2, ms=5, mec=t["surface"], mew=1.5)
    ax.plot(T, h, "o-", color=t["blue"], lw=2, ms=5, mec=t["surface"], mew=1.5)
    ax.set_xscale("log", base=2)
    ax.set_yscale("log")
    ax.set_xlim(T[0] * 0.9, T[-1] * 1.15)
    ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g} s"))
    ax.yaxis.set_major_locator(LogLocator(base=10, subs=(1.0, 2.0, 5.0)))
    ax.yaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g} g"))
    ax.yaxis.set_minor_formatter(NullFormatter())
    ax.set_xlabel("averaging window length T")
    ax.set_ylabel("RMS error of the window mean")
    ax.set_title("Tapering the window turns a 1/T error into 1/T²", pad=22)
    ax.text(0, 1.03, f"{int(d['windows'][0])} windows of each length dropped at random on a "
            "30-minute kicking session; true weight known exactly.",
            transform=ax.transAxes, color=t["ink2"], fontsize=9.5)
    # slope guides through the 4 s points
    i4 = T.index(4.0)
    for y0, p, lbl in ((f[i4], 1, "∝ 1/T"), (h[i4], 2, "∝ 1/T²")):
        xs = [1.0, 16.0]
        ax.plot(xs, [y0 * (4.0 / x) ** p * 1.9 for x in xs], color=t["ink2"], lw=0.9,
                ls=(0, (2, 3)))
        ax.annotate(lbl, (16.0, y0 * (4.0 / 16.0) ** p * 1.9), xytext=(4, 0),
                    textcoords="offset points", color=t["ink2"], va="center", fontsize=9.5)
    i11 = min(range(len(T)), key=lambda i: abs(T[i] - 11.3))
    note(ax, t, T[i11], f[i11], "flat mean", xytext=(0, 13), textcoords="offset points",
         ha="center", color=t["ink"])
    note(ax, t, T[i11], h[i11], "Hann-tapered mean", xytext=(-8, -16), textcoords="offset points",
         ha="right", color=t["ink"])
    ax.text(0.27, 1.4, "shorter than any\nsub-window used\n(< 1.5 s): here the\ntaper costs more\n"
            "than it buys", color=t["ink2"], fontsize=9, va="bottom")
    return fig


def fig_step(d, t):
    ts, raw = d["t"], d["raw"]
    fig, (a1, a2) = plt.subplots(2, 1, figsize=(W_IN, 6.2), sharex=True,
                                 gridspec_kw=dict(height_ratios=[1.5, 1], hspace=0.38))
    for a in (a1, a2):
        a.axvspan(4, 11, color=t["wash"], alpha=0.06, lw=0)
    a1.plot(ts, raw, color=t["raw"], lw=1.0)
    for lvl, lbl in ((3400, "baby 3,400 g"), (4100, "baby + resting hand 4,100 g")):
        a1.axhline(lvl, color=t["ink"], lw=1.0, ls=(0, (4, 3)))
        note(a1, t, 23.9, lvl, lbl, xytext=(0, 5), textcoords="offset points", ha="right",
             color=t["ink"])
    v = [i for i in range(len(ts)) if d["valid"][i]]
    a1.plot([ts[i] for i in v], [d["est"][i] for i in v], color=t["blue"], lw=2)
    a1.set_ylim(2600, 5000)
    a1.yaxis.set_major_formatter(FuncFormatter(grams))
    a1.set_ylabel("grams")
    a1.set_title("A kick is averaged; a load step restarts the average", pad=36)
    a1.text(0, 1.03, "A hand rests on the pad from 4 s to 11 s (shaded). A step is cut only once "
            "it has held long enough not to be a kick;\nuntil then the estimate is a blend, and it "
            "says so: no “settled” (green) until the level is clean.",
            transform=a1.transAxes, color=t["ink2"], fontsize=9.5, va="bottom")
    for s0, s1 in spans(ts, [bool(x) for x in d["ready"]]):
        a1.broken_barh([(s0, s1 - s0)], (2640, 90), color=t["good"], lw=0)
    note(a1, t, 0.2, 2690, "settled", va="center", color=t["ink"], xytext=(0, 0),
         textcoords="offset points")
    a2.plot(ts, d["window_s"], color=t["blue"], lw=2)
    a2.set_ylabel("window (s)")
    a2.set_xlabel("seconds")
    a2.set_title("How much signal the estimate is averaging over", pad=8)
    # the two cuts: where the window collapses
    w = d["window_s"]
    cuts = [i for i in range(1, len(w)) if w[i] < w[i - 1] - 1.0]
    for i in cuts:
        note(a2, t, ts[i], w[i], f"cut at {ts[i]:.1f} s", xytext=(5, 14), textcoords="offset points",
             color=t["ink"])
    note(a2, t, 2.0, max(w) * 0.92, "grows while the level holds;\nkicks never cut it",
         va="top")
    a2.set_xlim(0, 24)
    a2.set_ylim(0, max(w) * 1.15)
    return fig


def fig_forearm(d, band, t):
    ts, raw = d["t"], d["raw"]
    lo, hi = band["lo"][0], band["hi"][0]
    fig, (a1, a2) = plt.subplots(2, 1, figsize=(W_IN, 6.0), sharex=True,
                                 gridspec_kw=dict(height_ratios=[2.3, 1], hspace=0.32))
    a1.axhspan(lo, hi, color=t["blue"], alpha=t["bandA"], lw=0)
    a1.plot(ts, raw, color=t["raw"], lw=0.8)
    v = [i for i in range(len(ts)) if d["off_valid"][i]]
    a1.plot([ts[i] for i in v], [d["off_est"][i] for i in v], color=t["blue"], lw=2)
    a1.axhline(3200, color=t["ink"], lw=1.0, ls=(0, (4, 3)))
    a1.axvline(6, color=t["ink2"], lw=1)
    a1.set_ylim(1500, 6200)
    a1.yaxis.set_major_formatter(FuncFormatter(grams))
    a1.set_ylabel("grams")
    a1.set_title("A forearm lands during a kicking fit: steady, self-consistent, and wrong",
                 pad=22)
    a1.text(0, 1.03, "+900 g from 6 s. Under this much motion a 900 g step is the size of a kick, "
            "and the average converges on baby + arm.",
            transform=a1.transAxes, color=t["ink2"], fontsize=9.5)
    note(a1, t, 0.3, hi, f"what a 2-week-old can weigh: {lo:,.0f}–{hi:,.0f} g", xytext=(0, -13),
         textcoords="offset points", color=t["ink"])
    note(a1, t, 29.7, 3200, "true weight 3,200 g", xytext=(0, -13), textcoords="offset points",
         ha="right", color=t["ink"])
    end = d["off_est"][-1]
    note(a1, t, 29.7, end, f"estimate {end:,.0f} g", xytext=(0, 7), textcoords="offset points",
         ha="right", color=t["ink"])
    note(a1, t, 6, 6100, "forearm on", xytext=(5, -2), textcoords="offset points", va="top")

    # bottom: what each version tells the user, over time
    rows = [("band off", [bool(x) for x in d["off_ready"]], t["bad"],
             "says “settled” — on a number 900 g wrong"),
            ("band on", [x == 3 for x in d["on_reason"]], t["warn"],
             "says “too heavy — hands off the pad”, never settled")]
    for y, (name, flags, col, msg) in zip((1, 0), rows):
        for s, e in spans(ts, flags):
            a2.broken_barh([(s, e - s)], (y - 0.18, 0.36), color=col, lw=0)
        first = next((ts[i] for i, f in enumerate(flags) if f), None)
        if first is not None:
            a2.text(first if first < 15 else 0.2, y + 0.26, f"from {first:.1f} s: {msg}",
                    va="bottom", color=t["ink"], fontsize=9.5)
    a2.set_yticks([1, 0], [r[0] for r in rows])
    a2.set_ylim(-0.4, 1.75)
    a2.grid(False, axis="y")
    a2.spines["left"].set_visible(False)
    a2.set_xlabel("seconds")
    a2.set_xlim(0, 30)
    return fig


def fig_sweep(d, t):
    fig, (a1, a2) = plt.subplots(2, 1, figsize=(W_IN, 6.0), sharex=True,
                                 gridspec_kw=dict(height_ratios=[1.6, 1], hspace=0.35))
    series = (("very active", t["blue"]), ("kicking fit", t["orange"]))
    a1.axhspan(0.05, 1.0, color=t["wash"], alpha=0.05, lw=0)
    for name, col in series:
        idx = [i for i, s in enumerate(d["scene"]) if s == name]
        ts = [d["t"][i] for i in idx]
        e = [d["rms_err"][i] for i in idx]
        FLOOR = 0.12   # RMS 0 = every one of the 40 estimates exact to the gram
        pts = [(x, max(y, FLOOR)) for x, y in zip(ts, e) if isinstance(y, float) and not math.isnan(y)]
        a1.plot([p[0] for p in pts], [p[1] for p in pts], color=col, lw=2)
        z = next((p[0] for p in pts if p[1] == FLOOR), None)
        if z is not None and all(p[1] == FLOOR for p in pts if p[0] >= z):
            note(a1, t, z, FLOOR, f"{name}: every estimate exact to the gram from {z:.0f} s",
                 xytext=(4, 9), textcoords="offset points", color=t["ink"])
        a2.plot(ts, [d["ready_pct"][i] for i in idx], color=col, lw=2)
        lx, ly = pts[0]
        note(a1, t, lx, ly, name, xytext=(8, 0), textcoords="offset points", va="center",
             color=t["ink"])
    a1.set_yscale("log")
    a1.set_ylim(0.1, 400)
    a1.yaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g} g"))
    a1.set_ylabel("RMS error, 40 babies")
    a1.set_title("How long is it worth holding the baby there?", pad=22)
    a1.text(0, 1.03, "Error of the estimate against time on the pad. Nearly all of the gain "
            "lands in the first 6 seconds.",
            transform=a1.transAxes, color=t["ink2"], fontsize=9.5)
    a1.text(29.5, 0.45, "below the load cell's 1 g resolution", ha="right", va="center",
            color=t["ink2"], fontsize=9)
    a2.set_ylabel("“settled” (%)")
    a2.set_ylim(-5, 105)
    a2.set_xlabel("seconds on the pad")
    a2.set_title("Share of babies the estimator calls settled", pad=8)
    a2.set_xlim(0, 30)
    return fig


def fig_band(d, who, t):
    mo = [x / 30.4375 for x in d["day"]]
    kg = lambda xs: [x / 1000.0 for x in xs]  # noqa: E731
    fig, ax = plt.subplots(figsize=(W_IN, 5.6))
    ax.fill_between(who["month"], who["girls_p3"], who["boys_p97"], color=t["wash"], alpha=0.07,
                    lw=0)
    ax.plot(who["month"], who["boys_p50"], color=t["ink2"], lw=1, ls=(0, (4, 3)))
    ax.fill_between(mo, kg(d["env_lo"]), kg(d["env_hi"]), color=t["blue"], alpha=0.14, lw=0)
    ax.plot(mo, kg(d["env_lo"]), color=t["blue"], lw=2)
    ax.plot(mo, kg(d["env_hi"]), color=t["blue"], lw=2)
    a = [i for i in range(len(mo)) if d["anc_lo"][i] > 0]
    ax.fill_between([mo[i] for i in a], [d["anc_lo"][i] / 1000 for i in a],
                    [d["anc_hi"][i] / 1000 for i in a], color=t["blue"], alpha=0.45, lw=0)
    ax.plot(mo, kg(d["old_lo"]), color=t["orange"], lw=2)
    ax.plot(mo, kg(d["old_hi"]), color=t["orange"], lw=2)
    ax.set_xlim(0, 24)
    ax.set_ylim(0, 20)
    ax.set_xticks(range(0, 25, 3))
    ax.xaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g}"))
    ax.yaxis.set_major_formatter(FuncFormatter(lambda v, _: f"{v:g} kg"))
    ax.set_xlabel("age (months)")
    ax.set_title("What the baby can plausibly weigh, from birth weight and age", pad=22)
    ax.text(0, 1.03, "Birth weight 3,110 g. Grey: WHO weight-for-age, girls' P3 to boys' P97, "
            "boys' median dashed.", transform=ax.transAxes, color=t["ink2"], fontsize=9.5)
    # where the old floor rises past a real baby
    cross = next(i for i in range(len(mo)) if d["old_lo"][i] / 1000 > _interp(who["month"],
                                                                                who["boys_p50"], mo[i]))
    ax.plot([mo[cross]], [d["old_lo"][cross] / 1000], "o", ms=7, color=t["orange"],
            mec=t["surface"], mew=2, zorder=5)
    note(ax, t, mo[cross], d["old_lo"][cross] / 1000,
         f"old +15 g/day floor passes the median\nboy at {mo[cross]:.0f} months: every real "
         "weigh-in rejected", xytext=(-10, 26), textcoords="offset points", ha="right",
         color=t["ink"])
    note(ax, t, 5.2, 19.6, "old +60 g/day ceiling: 25 kg by the first birthday", va="top",
         color=t["ink"])
    note(ax, t, 18.5, d["env_hi"][int(18.5 * 30.4375)] / 1000, "envelope (birth weight + age)",
         xytext=(0, 8), textcoords="offset points", ha="center", color=t["ink"])
    i9 = int(9 * 30.4375)
    note(ax, t, 9, d["anc_lo"][i9] / 1000,
         "with a weigh-in 3 days earlier:\nanchor band, about ±0.35 kg", xytext=(10, -34),
         textcoords="offset points", color=t["ink"],
         arrowprops=dict(arrowstyle="-", color=t["ink2"], lw=0.8))
    return fig


def _interp(xs, ys, x):
    for i in range(1, len(xs)):
        if x <= xs[i]:
            f = (x - xs[i - 1]) / (xs[i] - xs[i - 1])
            return ys[i - 1] + f * (ys[i] - ys[i - 1])
    return ys[-1]


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    c = lambda n: load(os.path.join(src, n + ".csv"))  # noqa: E731
    data = dict(trace=c("trace"), taper=c("taper"), step=c("step"), forearm=c("forearm"),
                band_=c("forearm_band"), sweep=c("sweep"), band=c("band"), who=c("who"))
    figs = {
        "trace":   lambda t: fig_trace(data["trace"], t),
        "taper":   lambda t: fig_taper(data["taper"], t),
        "step":    lambda t: fig_step(data["step"], t),
        "forearm": lambda t: fig_forearm(data["forearm"], data["band_"], t),
        "sweep":   lambda t: fig_sweep(data["sweep"], t),
        "band":    lambda t: fig_band(data["band"], data["who"], t),
    }
    for mode, t in THEMES.items():
        style(t)
        for name, make in figs.items():
            fig = make(t)
            suffix = "" if mode == "light" else "-dark"
            fig.savefig(os.path.join(out, f"{name}{suffix}.svg"), bbox_inches="tight",
                        pad_inches=0.25, metadata={"Date": None})
            plt.close(fig)
    print(f"{2 * len(figs)} figures in {out}")


if __name__ == "__main__":
    main()
