"""Generate the four course figures from a verified continuous BPSK run."""
from pathlib import Path
import csv
import sys

import matplotlib as mpl
mpl.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.font_manager import FontProperties
from matplotlib.ticker import PercentFormatter
import numpy as np

root = Path(sys.argv[1])
font = FontProperties(fname=sys.argv[2]).get_name() if len(sys.argv) > 2 else "Microsoft YaHei"
mpl.rcParams.update({"font.family": font, "font.size": 10, "axes.unicode_minus": False,
                     "axes.spines.top": False, "axes.spines.right": False, "axes.labelcolor": "#345169",
                     "axes.edgecolor": "#a6b8c7", "text.color": "#16334b", "xtick.color": "#435f75",
                     "ytick.color": "#435f75", "lines.linewidth": 1.9})


def read(leaf):
    with (root/leaf).open(encoding="utf-8-sig", newline="") as fd:
        return list(csv.DictReader(fd))


grid, trials = read("measurements.csv"), read("trials.csv")
base = [r for r in grid if (r["fs"], r["order"], r["method"], r["width"]) == ("8000", "128", "0", "1")]
coefficients = {k: [] for k in (32, 64, 128)}
for r in read("coefficients.csv"):
    if r["fs"] == "8000" and r["method"] == "0" and r["width"] == "1" and r["kind"] == "0":
        if int(r["order"]) in coefficients:
            coefficients[int(r["order"])].append(float(r["h"]))
teal, blue, orange = "#087f76", "#3263b3", "#c05b13"
fig, axes = plt.subplots(2, 2, figsize=(13.6, 8.6))
fig.subplots_adjust(left=.076, bottom=.107, right=.97, top=.852, wspace=.24, hspace=.52)
fig.text(.037, .94, "BPSK   /   从滤波器响应到整帧交付", size=20, weight="bold")
fig.text(.037, .902, "8 kHz 采样     ·     1 kHz 载波     ·     200 Baud     ·     频率采样法     ·     除图中所示变量外采用基准参数", size=11)
for ax in axes.ravel():
    ax.grid(axis="y", color="#e1e9ee", linewidth=.8)
    ax.set_axisbelow(True)
a, b, c, d = axes.ravel()
a.set_title("01    低通频响  /  实际系数与设计目标", loc="left", pad=10, weight="bold")
f = np.fft.rfftfreq(32768, 1/8000)
a.plot(f, np.clip((300-f)/200, 0, 1), "--", color="#526475", label="目标")
for (order, h), col in zip(coefficients.items(), (orange, blue, teal)):
    a.plot(f, abs(np.fft.rfft(h, 32768)), color=col, label=str(order)+" 阶")
a.set(xlim=(0, 500), ylim=(-.02, 1.2), xlabel="频率 / Hz", ylabel="幅度")
a.legend(ncol=2, frameon=False, loc="upper right")
b.set_title("02    带宽与码间干扰  /  128 阶", loc="left", pad=10, weight="bold")
widths = [.5, 1., 1.5]
values = [float(next(r["isi_rms_ratio"] for r in grid if r["fs"] == "8000" and r["method"] == "0"
                     and r["order"] == "128" and float(r["width"]) == w)) for w in widths]
bars = b.bar(["0.5 ×", "1.0 ×", "1.5 ×"], values, width=.54, color=[orange, teal, blue])
b.bar_label(bars, labels=[f"{x:.2%}" for x in values], padding=4)
b.set(ylim=(0, .55), xlabel="目标带宽倍率", ylabel="旁抽样点平方和开方 / 主抽样点")
b.yaxis.set_major_formatter(PercentFormatter(1))
c.set_title("03    同一噪声下的判决  /  每档 8,192 位", loc="left", pad=10, weight="bold")
x = [float(r["eb_db"]) for r in base[:4]]
for method, marker, col, title in (("sinc", "o", blue, "中心"), ("mean", "s", teal, "平均"),
                                    ("matched", "^", orange, "匹配"), ("theory", "", "#526475", "理想相干 BPSK")):
    y = [float(r["ideal_bpsk_awgn"]) if method == "theory" else
         int(r[method+"_errors"])/int(r[method+"_n"]) for r in base[:4]]
    c.semilogy(x, y, "--" if method == "theory" else "-", color=col, marker=marker, label=title)
c.set(xticks=x, xlabel="映射比特 $E_b/N_0$ / dB", ylabel="未编码 BER")
c.legend(frameon=False, fontsize=9)
d.set_title("04    工程接收  /  未捕获与未交付", loc="left", pad=10, weight="bold")
test = [r for r in trials if r["fs"] == "8000" and r["method"] == "0" and r["adc_bits"] == "0"]
x = np.arange(len(test))
for shift, key, col, title in [(-.18, "miss_rate", blue, "未捕获"), (.18, "fer", orange, "未正确交付")]:
    d.bar(x+shift, [float(r[key]) for r in test], width=.36, label=title, color=col)
for i, r in enumerate(test):
    d.text(i, float(r["fer"])+.038, f'{r["frame_errors"]}/{r["frames"]}', ha="center", size=9)
d.set_xticks(x, [r["eb_db"] for r in test])
d.set(ylim=(0, 1.21), xlabel="标称映射比特 $E_b/N_0$ / dB", ylabel="占发送帧比例")
d.set_yticks(np.linspace(0, 1, 6))
d.yaxis.set_major_formatter(PercentFormatter(1))
d.legend(frameon=False, loc="upper right")
fig.text(.037, .024, "图 03 使用原题的已知时钟。图 04 使用独立收发时钟、前导、回波、纠错和 CRC。未捕获帧计入帧失败，未判决位不进入 BER。", size=10)
fig.savefig(root/"measurements.png", dpi=125)
