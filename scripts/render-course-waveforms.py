"""Render the eleven PPT test points from psklab_check --course-waveforms."""

import argparse
import csv
from collections import defaultdict
from pathlib import Path

import matplotlib
import numpy as np

matplotlib.use("Agg")
from matplotlib import font_manager, pyplot as plt
from matplotlib.backends.backend_pdf import PdfPages


PAGES = [
    ("基带、发送低通与调制", [
        ("s", "图 2   双极性基带", 500), ("LPF", "图 3   低通滤波器", 600),
        ("b", "图 4   发送低通输出", 500), ("c", "图 5   BPSK 已调信号", 1800),
    ]),
    ("加噪信道与接收带通", [
        ("w", "图 6   独立白噪声", 4000), ("d", "图 7   加噪信道输出", 4000),
        ("BPF", "图 8   带通滤波器", 1900), ("e", "图 9   接收带通输出", 1800),
    ]),
    ("相干解调、抽样与判决重建", [
        ("f", "图 10   相干混频输出", 3000), ("g", "图 11   接收低通与实际判决点", 500),
        ("r", "图 12   判决重建", 500),
    ]),
]


def read_waveforms(csv_path):
    series = defaultdict(list)
    with csv_path.open(encoding="utf-8-sig", newline="") as source:
        for row in csv.DictReader(source):
            series[row["kind"], row["node"]].append(row)
    return series


def values(rows, key):
    return [float(row[key]) for row in rows]


def plot_stage(left, right, series, node, title, limit):
    is_filter = node in {"LPF", "BPF"}
    left.set_title(title, loc="left", fontsize=11, color="#152c3a", weight="bold", pad=7)
    if is_filter:
        taps = series["impulse", node]
        left.vlines(values(taps, "x"), 0, values(taps, "i"), color="#184b68", linewidth=0.65)
        left.set(xlabel="抽头序号 n", ylabel="h[n]")
        bins = series["response", node]
        hz = values(bins, "x")
        right.plot(hz, values(bins, "magnitude"), color="#184b68", label="实际 FIR")
        right.plot(hz, values(bins, "target"), color="#944916", linestyle="--", linewidth=1, label="目标")
        right.set(xlim=(0, limit), ylim=(-0.03, 1.18), xlabel="频率 / Hz", ylabel="幅度 |H(f)|")
        right.legend(loc="upper right", fontsize=7, frameon=False)
    else:
        samples = series["time", node]
        x, y = values(samples, "x"), values(samples, "i")
        if node in {"s", "r"}:
            left.step(x + [80], y + [y[-1]], where="post", color="#184b68", linewidth=1.0)
        else:
            left.plot(x, y, color="#184b68", linewidth=0.8)
        left.set(xlim=(0, 80), xlabel="时间 / ms", ylabel="幅度")
        if node == "g":
            decisions = series["decision", "g"]
            left.scatter(values(decisions, "x"), values(decisions, "i"), s=14, zorder=4, edgecolors="#944916",
                         marker="o", facecolors="white", linewidths=0.85)
        bins = series["spectrum", node]
        right.plot(values(bins, "x"), values(bins, "magnitude"), color="#184b68", linewidth=0.9)
        right.set(xlim=(-limit, limit), xlabel="频率 / Hz", ylabel="单帧 FFT 幅度")
        right.set_ylim(bottom=0)
    for axis in (left, right):
        axis.axhline(0, color="#a9b1b8", linewidth=0.6, zorder=0)
        axis.grid(True, alpha=0.32, linewidth=0.55, linestyle=":")
        axis.spines[["top", "right"]].set_visible(False)
        axis.spines[["left", "bottom"]].set_color("#617684")
        axis.tick_params(length=2.5, pad=2, labelsize=8)


def save_spectrum_comparison(series, destination):
    samples = series["time", "c"]
    waveform = values(samples, "i")
    sample_rate = 1000 / (float(samples[1]["x"]) - float(samples[0]["x"]))
    count = len(waveform)
    period_ms = 1000 * count / sample_rate
    # A denser DTFT grid retains the original frame's amplitude normalization.
    dense_size = 16384
    dense_hz = np.fft.rfftfreq(dense_size, 1 / sample_rate)
    dense = np.abs(np.fft.rfft(waveform, dense_size)) / count
    harmonics = np.fft.rfftfreq(count, 1 / sample_rate)
    coefficients = np.abs(np.fft.rfft(waveform)) / count
    scope = (780, 1220)
    top = 1.1 * max(dense[(dense_hz >= scope[0]) & (dense_hz <= scope[1])])
    fig, (single, repeating) = plt.subplots(2, 1, figsize=(5.6, 3.65), layout="constrained")
    single.plot(dense_hz, dense, color="#184b68", linewidth=1.05)
    fft = series["spectrum", "c"]
    fft_points = [row for row in fft if scope[0] <= float(row["x"]) <= scope[1]]
    single.scatter(values(fft_points, "x"), values(fft_points, "magnitude"), s=10, color="#944916",
                   label="程序 FFT 采样点", zorder=3)
    single.legend(loc="upper right", frameon=False, fontsize=8)
    single.set_title(f"单帧 {period_ms:g} ms：连续 DTFT 幅度", loc="left", fontsize=10)
    single.set_ylabel("归一化幅度")
    repeating.vlines(harmonics, 0, coefficients, color="#184b68", linewidth=1.0)
    repeating.set_title(f"同帧无限重复：谱线间隔 {sample_rate / count:g} Hz", loc="left", fontsize=10)
    repeating.set(xlabel="频率 / Hz", ylabel="级数系数幅度")
    for axis in (single, repeating):
        axis.set(xlim=scope, ylim=(0, top))
        axis.grid(True, alpha=.32, linestyle=":", linewidth=.55)
    fig.savefig(destination, dpi=220)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("pdf", type=Path)
    parser.add_argument("--images", type=Path, help="Also save page images for the Word report")
    parser.add_argument("--font", type=Path, default=Path("C:/Windows/Fonts/simhei.ttf"))
    args = parser.parse_args()
    series = read_waveforms(args.csv)
    sent = series["summary", "sent_id"][0]["x"]
    received = series["summary", "recovered_id"][0]["x"]
    bit_errors = series["summary", "bit_errors"][0]["x"]
    font_manager.fontManager.addfont(args.font)
    plt.rcParams.update({"font.family": font_manager.FontProperties(fname=args.font).get_name(),
                         "axes.unicode_minus": False, "axes.labelsize": 8.4, "pdf.fonttype": 42})
    if args.images:
        args.images.mkdir(parents=True, exist_ok=True)
        save_spectrum_comparison(series, args.images / "dsb-spectrum-models.png")
        window_response = series["response", "BPF-Hamming"]
        fig, axis = plt.subplots(figsize=(5.2, 1.55), layout="constrained")
        hz = values(window_response, "x")
        axis.plot(hz, values(window_response, "magnitude"), color="#184b68", label="Hamming 实测")
        axis.step([350, 600, 1400, 1650], [0, 1, 0, 0], where="post", color="#944916", linestyle="--", label="理想目标")
        axis.set(xlim=(350, 1650), ylim=(-0.03, 1.16), xticks=[600, 1000, 1400], xlabel="频率 / Hz", ylabel="幅度 |H(f)|")
        axis.grid(True, alpha=.32, linewidth=.55, linestyle=":")
        axis.legend(loc="lower center", ncol=2, fontsize=8, frameon=False)
        fig.savefig(args.images / "window-bpf.png", dpi=205)
        plt.close(fig)
    with PdfPages(args.pdf, metadata={"Title": "PSK Lab 课设波形图", "Author": "PSK Lab"}) as pdf:
        for page, (title, stages) in enumerate(PAGES, start=1):
            fig, axes = plt.subplots(len(stages), 2, figsize=(182 / 25.4, 257 / 25.4), squeeze=False)
            fig.subplots_adjust(left=0.12, right=0.95, top=0.86, bottom=0.075, hspace=0.82, wspace=0.45)
            fig.text(0.1, 0.965, "PSK Lab 课设波形图", fontsize=10, color="#455f6d")
            fig.text(0.1, 0.929, title, fontsize=18, color="#152c3a", weight="bold")
            fig.text(0.1, 0.896, f"输入 {sent}   BPSK   8 kHz   128 阶频率采样 FIR   $E_b/N_0$ 12 dB   种子 3199",
                     fontsize=9, color="#394a53")
            for (left, right), stage in zip(axes, stages):
                plot_stage(left, right, series, *stage)
            footer = f"恢复 {received}，位错 {bit_errors}/16" if page == 3 else "源数据由 PSK Lab 通带仿真导出"
            fig.text(0.1, 0.025, footer, fontsize=8.5, color="#455f6d")
            fig.text(0.95, 0.025, f"{page} / {len(PAGES)}", fontsize=8.5, ha="right", color="#455f6d")
            pdf.savefig(fig)
            if args.images:
                fig.savefig(args.images / f"waveforms-{page}.png", dpi=205)
            plt.close(fig)


if __name__ == "__main__":
    main()
