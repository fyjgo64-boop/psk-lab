"""Render the handbook's annotated figures from PSK Lab exports and recorded runs."""

import argparse
from collections import defaultdict
import csv
import json
import os
from pathlib import Path


PROJECT = Path(__file__).resolve().parent
ROOT = PROJECT.parents[1]
RUNS = ROOT / ".local/m0-m7-design"
CACHE = RUNS / "matplotlib"
CACHE.mkdir(parents=True, exist_ok=True)
os.environ["MPLCONFIGDIR"] = str(CACHE)

import matplotlib
import numpy as np

matplotlib.use("Agg")
from matplotlib import font_manager, pyplot as plt


INK = "#193049"
BLUE = "#286c9e"
GREEN = "#087e71"
ORANGE = "#b34c26"
GRAY = "#6a7c8a"


def read_csv(path):
    with path.open(encoding="utf-8-sig", newline="") as source:
        return list(csv.DictReader(source))


def numbers(rows, field):
    return np.array([float(row[field]) for row in rows])


def axes_style(axis):
    axis.spines[["top", "right"]].set_visible(False)
    axis.spines[["bottom", "left"]].set_color("#9bacb9")
    axis.grid(True, color="#dce5ec", linewidth=0.7, linestyle=":")
    axis.set_axisbelow(True)
    axis.tick_params(length=3, colors=INK)


def save(figure, destination, filename):
    figure.savefig(destination / filename, metadata={"CreationDate": None})
    plt.close(figure)


def fir_figure(series, destination):
    figure, (low, band) = plt.subplots(1, 2, figsize=(8.3, 3.25), layout="constrained")
    for axis, name, span, edges, center in [
        (low, "LPF", (0, 550), (100, 300), None),
        (band, "BPF", (490, 1510), (700, 900, 1100, 1300), 1000),
    ]:
        response = series["response", name]
        f = numbers(response, "x")
        axis.plot(f, numbers(response, "magnitude"), color=BLUE, lw=2.1, label="实际 FIR")
        axis.plot(f, numbers(response, "target"), color=ORANGE, ls="--", lw=1.3, label="目标")
        for edge in edges:
            axis.axvline(edge, color=GRAY, ls=":", lw=0.9, zorder=0)
        axis.set(xlim=span, ylim=(-0.04, 1.19), xlabel="频率 / Hz", ylabel="幅度 |H(f)|")
        axis.set_title(f"{name}  designFir() → spectrum()", loc="left", color=INK)
        if center is None:
            axis.annotate("保留低频", xy=(62, 1.00), xytext=(145, 1.10),
                          arrowprops={"arrowstyle": "->", "color": GRAY})
            axis.annotate("100–300 Hz 过渡", xy=(203, .49), xytext=(275, .67),
                          arrowprops={"arrowstyle": "->", "color": GRAY})
        else:
            axis.annotate("1 kHz 载波附近", xy=(center, 1.0), xytext=(740, 1.10),
                          arrowprops={"arrowstyle": "->", "color": GRAY})
            axis.legend(loc="center right", frameon=False)
        axes_style(axis)
    save(figure, destination, "fir-response.pdf")


def sample_trace(series, axis, node, color, label, xlim=None, step=False):
    data = series["time", node]
    time = numbers(data, "x")
    value = numbers(data, "i")
    if xlim:
        include = (time >= xlim[0]) & (time <= xlim[1])
        time, value = time[include], value[include]
    if step:
        axis.step(time, value, where="post", color=color, label=label, lw=1.55)
    else:
        axis.plot(time, value, color=color, label=label, lw=1.4)


def waveform_figure(series, destination):
    figure, panels = plt.subplots(4, 1, figsize=(8.35, 7.25), layout="constrained")
    s, c, d, g = panels
    sample_trace(series, s, "s", GRAY, "数字基带 s[n]", (0, 25), step=True)
    sample_trace(series, s, "b", GREEN, "发送低通 b[n]", (0, 25))
    s.axvspan(0, 5, color=BLUE, alpha=.08)
    s.text(0.65, .47, "一个码元 / 5 ms", color=BLUE)
    s.set_title("(a) modulateBits() → alignedFir()   码元保持与发送成形", loc="left")
    s.set_xlim(0, 25)
    s.legend(frameon=False, ncol=2, loc="upper right")
    sample_trace(series, c, "c", BLUE, "已调实通带", (6, 15))
    c.axvline(10, color=ORANGE, ls="--", lw=1)
    c.text(10.3, .98, "异号码元在 10 ms 交界", color=ORANGE)
    c.set_title("(b) mix()   载波保留 1 kHz，符号正负改变相位", loc="left")
    c.set(xlim=(6, 15), ylim=(-1.6, 1.6))
    sample_trace(series, d, "c", GRAY, "加噪前 c[n]", (6, 15))
    sample_trace(series, d, "d", ORANGE, "加噪后 d[n]", (6, 15))
    d.set_title("(c) addNoise()   同一组采样时刻的加噪前后", loc="left")
    d.set_xlim(6, 15)
    d.legend(frameon=False, ncol=2, loc="upper right")
    sample_trace(series, g, "g", GREEN, "接收低通 g[n]")
    points = series["decision", "g"]
    timing, decisions = numbers(points, "x"), numbers(points, "i")
    g.scatter(timing, decisions, facecolors="white", edgecolors=ORANGE, label="程序实际判决点", s=28, zorder=5)
    g.annotate(f"首点 {timing[0]:.4f} ms", xy=(timing[0], decisions[0]), xytext=(12, -1.36),
               arrowprops={"arrowstyle": "->", "color": GRAY}, fontsize=9)
    g.axhline(0, color=GRAY, lw=0.8)
    g.set_title("(d) alignedFir() → recover()   回到基带后取中心样点", loc="left")
    g.set(xlim=(0, 80), ylim=(-1.7, 1.655), xlabel="时间 / ms")
    g.legend(frameon=False, ncol=2, loc="upper right")
    for axis in panels:
        axis.set_ylabel("幅度")
        axis.xaxis.set_label_text("时间 / ms")
        axes_style(axis)
    save(figure, destination, "bpsk-walk.pdf")


def spectra_figure(series, destination):
    waveform = series["time", "c"]
    samples = numbers(waveform, "i")
    time = numbers(waveform, "x")
    fs = 1000 / (time[1] - time[0])
    recorded = series["spectrum", "c"]
    measured_hz, measured_amplitude = numbers(recorded, "x"), numbers(recorded, "magnitude")
    dense_size = 16384
    dense_freq = np.fft.rfftfreq(dense_size, 1 / fs)
    dense = np.abs(np.fft.rfft(samples, dense_size)) / len(samples)
    stems_freq = np.fft.rfftfreq(len(samples), 1 / fs)
    stems = np.abs(np.fft.rfft(samples)) / len(samples)
    zoom = (780, 1220)
    filter_center = (measured_hz >= zoom[0]) & (measured_hz <= zoom[1])
    dense_center = (dense_freq >= zoom[0]) & (dense_freq <= zoom[1])
    peak = max(dense[dense_center].max(), stems.max())
    # Match studyPassbandSpectra(): pad one symbol to capture both FIR tails,
    # remove the group delay, then modulate it with the same carrier phase.
    taps = numbers(series["impulse", "LPF"], "i")
    margin = len(taps) - 1
    width = int(round(.005 * fs))
    pulse = np.pad(np.ones(width), margin)
    shaped = np.convolve(pulse, taps)
    center = margin // 2
    aligned = shaped[center:center + len(pulse)].copy()
    if margin % 2:
        aligned = .5 * (aligned + shaped[center + 1:center + 1 + len(pulse)])
    passband = aligned * np.cos(2 * np.pi * 1000 * (np.arange(len(pulse)) - margin) / fs)
    pulse_bins = max(2048, 1 << (len(pulse) - 1).bit_length())
    psd_hz = np.fft.rfftfreq(pulse_bins, 1 / fs)
    psd = np.abs(np.fft.rfft(passband, pulse_bins)) ** 2 / (width * fs)

    figure, ((translated, single), (periodic, random)) = plt.subplots(
        2, 2, figsize=(8.35, 5.38), layout="constrained")
    translated.plot(measured_hz, measured_amplitude, color=BLUE, lw=1.3)
    for center in (-1000, 1000):
        translated.axvline(center, color=ORANGE, ls=":", lw=1)
    translated.set(xlim=(-1600, 1600), ylabel="幅度", xlabel="频率 / Hz")
    translated.set_title("(a) mix() + spectrum()   双边频谱", loc="left")
    single.plot(dense_freq, dense, color=BLUE, lw=1.5, label="加密频点")
    single.scatter(measured_hz[filter_center], measured_amplitude[filter_center],
                   s=13, color=ORANGE, zorder=4, label="程序 FFT 点")
    single.set_title("(b) 单帧 DTFT 与 FFT 抽样", loc="left")
    single.legend(loc="upper right", frameon=False, fontsize=8.6)
    periodic.vlines(stems_freq, 0, stems, color=GREEN, lw=1.45)
    periodic.text(1120, .231, "间隔 12.5 Hz", color=GREEN, ha="center", fontsize=8.7)
    periodic.set_title("(c) 重复 80 ms 帧的谱线", loc="left")
    random.plot(psd_hz, 1000 * psd, color=BLUE, lw=1.7)
    random.set(xlim=zoom, ylim=(0, None), ylabel="功率谱密度 × 1000", xlabel="频率 / Hz")
    random.set_title("(d) 等概随机码流的 PSD", loc="left")
    for axis in (single, periodic):
        axis.set(xlim=zoom, ylim=(0, 1.1 * peak), ylabel="归一化幅度", xlabel="频率 / Hz")
    for axis in (translated, single, periodic, random):
        axes_style(axis)
    save(figure, destination, "dsb-views.pdf")


def receiver_figure(data, destination):
    sync = [row for row in read_csv(data / "sync.csv") if row["modulation"] == "4"]
    ber = read_csv(data / "ber.csv")
    figure, (training, error_rate) = plt.subplots(1, 2, figsize=(8.45, 3.75), layout="constrained")
    positions = np.arange(3)
    off = [int(row["errors"]) for row in sync if row["enabled"] == "0"]
    on = [int(row["errors"]) for row in sync if row["enabled"] == "1"]
    for shifts, values, color, label in [(-.18, off, GRAY, "固定取样"), (.18, on, GREEN, "搜索与跟踪")]:
        bars = training.bar(positions + shifts, values, width=.34, color=color, label=label)
        training.bar_label(bars, padding=3, fontsize=9)
    training.set(xticks=positions, xticklabels=["无噪", "12 dB", "-14 dB"], ylim=(0, 1190), ylabel="错误位数 / 2048")
    training.set_title("(a) acquire() + recover()   QPSK 同一失真", loc="left")
    training.legend(loc="upper left", frameon=False, ncol=2)
    for rate, color, marker in [(8000, BLUE, "o"), (6400, GREEN, "s"), (4000, GRAY, "D"), (2000, ORANGE, "x")]:
        group = [row for row in ber if int(row["fs_hz"]) == rate]
        good = [row for row in group if int(row["errors"]) > 0]
        none = [row for row in group if int(row["errors"]) == 0]
        error_rate.semilogy(numbers(good, "eb_n0_db"), numbers(good, "ber"), color=color,
                           lw=1.0, marker=marker, markersize=4, label=f"{rate} Hz")
        if none:
            error_rate.semilogy(numbers(none, "eb_n0_db"), numbers(none, "zero_error_upper95"),
                               color=color, marker="v", linestyle="none", fillstyle="none", markersize=5)
    reference = [row for row in ber if row["fs_hz"] == "8000"]
    error_rate.semilogy(numbers(reference, "eb_n0_db"), numbers(reference, "ideal_bpsk"),
                       color=INK, ls=":", lw=1.3, label="理想相干 BPSK")
    error_rate.set(xlabel="Eb/N0 / dB", ylabel="BER", ylim=(3e-5, .65))
    error_rate.set_yticks([.1, .01, .001, .0001], ["0.1", "0.01", "0.001", "0.0001"])
    error_rate.set_title("(b) sweep()   仿真 BER 与零错误上限", loc="left")
    error_rate.text(-7.6, 5.1e-5, "空心三角表示零错误试验的上限", color=INK, fontsize=8.5)
    error_rate.legend(loc="upper right", frameon=False, fontsize=8.1)
    for axis in (training, error_rate):
        axes_style(axis)
    save(figure, destination, "sync-and-ber.pdf")


def ofdm_figure(snapshot, destination):
    if snapshot["mode"] != "fixed-ofdm" or not snapshot["frame_valid"]:
        raise ValueError("The plot requires a successfully received fixed-OFDM frame")
    decisions = snapshot["decisions"]
    before = np.array([point["fft_before_iq"] for point in decisions])
    after = np.array([point["decision_iq"] for point in decisions])
    reference = np.unique(np.array([point["tx_iq"] for point in decisions]), axis=0)
    limit = max(np.abs(before).max(), np.abs(after).max()) * 1.11
    figure, (raw, equalized) = plt.subplots(1, 2, figsize=(8.15, 4.35), layout="constrained")
    for axis, samples, title, color in [
        (raw, before, "(a) toFrequency()   均衡前的接收子载波", ORANGE),
        (equalized, after, "(b) ofdm()   均衡后的实际判决输入", GREEN),
    ]:
        axis.scatter(samples[:, 0], samples[:, 1], color=color, alpha=.48, s=12, edgecolors="none")
        axis.axhline(0, lw=.7, color=GRAY)
        axis.axvline(0, lw=.7, color=GRAY)
        axis.set(xlim=(-limit, limit), ylim=(-limit, limit), xlabel="同相 I", ylabel="正交 Q", aspect="equal")
        axis.set_title(title, loc="left")
        axes_style(axis)
    equalized.scatter(reference[:, 0], reference[:, 1], color=INK, marker="+", s=79, lw=1.1,
                      label="本帧发送参考")
    equalized.legend(loc="lower center", frameon=False)
    save(figure, destination, "ofdm-equalization.pdf")


def preview_figure(destination):
    evidence = ROOT / "docs/data/course-defense/preview-window-recheck.json"
    runs = json.loads(evidence.read_text(encoding="utf-8"))["runs"]
    picked = [runs[key] for key in ("original_offscreen", "old_window_cold", "fixed_window_cold")]
    labels = ["原离屏\n旧分支", "可见空缓存\n修复前", "可见空缓存\n修复后"]
    indices = np.arange(len(picked))
    figure, axis = plt.subplots(figsize=(8.0, 3.42), layout="constrained")
    for left, field, color, label in [
        (-.21, "decoded_frames", BLUE, "接收解码"),
        (0, "presented_frames", GREEN, "实际绘制"),
        (.21, "preview_queue_drops", ORANGE, "预览队列丢弃"),
    ]:
        bars = axis.bar(indices + left, [row[field] for row in picked], .19, color=color, label=label)
        axis.bar_label(bars, padding=2.5, fontsize=10)
    axis.set(xticks=indices, xticklabels=labels, ylabel="视频帧数", ylim=(0, 222))
    axis.set_title("streamVideo() 解码 → PlaybackBuffer::update() 排队 → Qt 绘制", loc="left")
    axis.legend(loc="upper right", ncol=3, frameon=False)
    axes_style(axis)
    save(figure, destination, "preview-boundaries.pdf")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("measurements", type=Path, help="Actual waveforms.csv, ber.csv, sync.csv, and ofdm.json")
    cli.add_argument("--output", type=Path, default=PROJECT / "figures")
    cli.add_argument("--font", type=Path, default=Path("C:/Windows/Fonts/simhei.ttf"))
    args = cli.parse_args()
    font_manager.fontManager.addfont(args.font)
    plt.rcParams.update({
        "font.family": font_manager.FontProperties(fname=args.font).get_name(),
        "axes.unicode_minus": False, "font.size": 10.2, "axes.titlesize": 11.3,
        "axes.titlecolor": INK, "axes.labelcolor": INK, "pdf.fonttype": 42,
    })
    grouped = defaultdict(list)
    for row in read_csv(args.measurements / "waveforms.csv"):
        grouped[row["kind"], row["node"]].append(row)
    args.output.mkdir(parents=True, exist_ok=True)
    fir_figure(grouped, args.output)
    waveform_figure(grouped, args.output)
    spectra_figure(grouped, args.output)
    receiver_figure(args.measurements, args.output)
    ofdm_figure(json.loads((args.measurements / "ofdm.json").read_text(encoding="utf-8-sig")), args.output)
    preview_figure(args.output)


if __name__ == "__main__":
    main()
