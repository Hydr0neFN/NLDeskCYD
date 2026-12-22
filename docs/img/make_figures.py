import json
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

HERE = Path(__file__).resolve().parent
D = json.loads((HERE / "figures.json").read_text(encoding="utf-8"))

# Palette shared by all repos. OURS = our result; STOCK = baseline.
OURS, OURS_LIGHT, OURS_PALE = "#f47230", "#f9a77e", "#fcd3be"
STOCK, STOCK_DARK = "#8c8c8c", "#555555"
BLUE, SKY, GREEN, PURPLE = "#0072b2", "#56b4e9", "#009e73", "#cc79a7"
INK, MUTED = "#222222", "#666666"

plt.rcParams.update({
    "font.size": 11, "axes.titlesize": 12, "axes.labelsize": 11,
    "axes.edgecolor": "#cccccc", "axes.labelcolor": MUTED, "text.color": INK,
    "xtick.color": MUTED, "ytick.color": INK, "figure.dpi": 150, "savefig.dpi": 150,
    "axes.spines.top": False, "axes.spines.right": False, "axes.spines.left": False,
    "font.family": "DejaVu Sans",
})


def clean(ax, grid="x"):
    ax.grid(axis=grid, color="#e6e6e6", lw=0.8)
    ax.set_axisbelow(True)
    ax.tick_params(length=0)


def finish(fig, name, source, y=-0.06):
    fig.text(0.01, y, source, fontsize=8.5, color=MUTED, ha="left", va="top")
    fig.savefig(HERE / name, bbox_inches="tight", pad_inches=0.2, facecolor="white")
    plt.close(fig)


def backlight():
    import numpy as np
    d = D["backlight"]
    px = [p[0] for p in d["points"]]
    py = [p[1] for p in d["points"]]
    # The firmware interpolates on log(raw), so sample in log space.
    x = np.logspace(np.log10(px[0]), np.log10(px[-1]), 600)
    y = np.interp(np.log(x), np.log(px), py)
    fig, ax = plt.subplots(figsize=(7.2, 3.4))
    for i, (name, lo, hi) in enumerate(d["bands"]):
        ax.axvspan(lo, hi, color=OURS_PALE if i % 2 == 0 else "#eeeeee", alpha=0.6, lw=0)
        ax.text((lo * hi) ** 0.5, 286, name, ha="center", fontsize=9, color=MUTED)
    ax.plot(x, y, color=OURS, lw=2.5, label="in use")
    ax.plot(x, y / 2, color=STOCK, lw=2, ls="--", label="idle by day (half)")
    ax.set_xscale("log")
    ax.set_xticks([10, 100, 1000, 4095], ["10", "100", "1000", "4095"])
    ax.minorticks_off()
    ax.set_ylim(0, 305)
    ax.set_yticks([0, 32, 64, 128, 255])
    ax.set_xlabel("light sensor reading (raw ADC, higher = darker)")
    ax.set_ylabel("backlight PWM duty")
    clean(ax, "y")
    ax.legend(frameon=False, loc="lower left", fontsize=9)
    ax.set_title("Full backlight in daylight, a quarter in a dim room", loc="left")
    finish(fig, "backlight.png", "Curve from include/config.h and src/main.cpp; room ranges from a 3-day log in the case, 2026-09-27 to 30.")


if __name__ == "__main__":
    backlight()
