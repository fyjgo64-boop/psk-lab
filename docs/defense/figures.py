"""Regenerate the defense figures from the tracked observations and formulas."""
import csv
import json
from pathlib import Path
import sys
import matplotlib as mpl
mpl.use("pdf")
import matplotlib.pyplot as plt
import numpy as np

data = Path(__file__).resolve().parents[1] / "data"
out = Path(sys.argv[1])
out.mkdir(exist_ok=True, parents=True)
navy, teal, copper, blue = "#153553", "#007E78", "#BC501E", "#4269A4"
mpl.rcParams.update({"font.family": ["Microsoft YaHei", "DejaVu Sans"], "font.size": 10,
                     "pdf.fonttype": 42, "axes.unicode_minus": False, "axes.spines.top": False,
                     "axes.spines.right": False, "axes.edgecolor": "#BCCDD5", "axes.labelcolor": navy,
                     "text.color": navy, "xtick.color": navy, "ytick.color": navy,
                     "xtick.major.size": 2, "ytick.major.size": 2, "legend.frameon": False,
                     "axes.axisbelow": True, "grid.color": "#E0E9EB", "axes.grid": True})

def rows(path):
    with (data / path).open(encoding="utf-8-sig") as f:
        return list(csv.DictReader(f))

def save(fig, name):
    fig.savefig(out / (name + ".pdf"), bbox_inches="tight", pad_inches=.06,
                metadata={"CreationDate": None, "Producer": "PSK Lab"})
    plt.close(fig)

def samples(path):
    return np.genfromtxt(data / "passband-primer" / (path + ".csv"), delimiter=",", names=True)

s, h = samples("decision15"), samples("taps")
t = s["time_ms"]
bits = np.array([int(i) for i in "0011000110011001"])
base = np.repeat(2 * bits - 1, 40)
b = np.convolve(base, h["lpf"], "same")
e = np.convolve(s["d"], h["bpf"], "same")
mixed = 2 * e * np.cos(s["n"] * np.pi / 4)
g = np.convolve(mixed, h["lpf"], "same")
mid = np.arange(16) * 40 + 19.5
z = np.interp(mid, s["n"], g)
assert np.all((z >= 0) == bits) and abs(z[14] + .674647) < 1e-5
assert np.max(abs(b*np.cos(s["n"]*np.pi/4) - s["c"])) < 1e-6
assert np.allclose(np.sum(s["v"]*s["d"]), z[14], atol=1e-6)
fig, ax = plt.subplots(3, 1, figsize=(8.4, 3.4), sharex=True, gridspec_kw={"hspace": .03})
for a, x, name, color in zip(ax, (base, s["c"], g), ("BCD", "BPSK", "I"), (navy, teal, navy)):
    a.set_xlim(0, 80)
    a.set_ylim(-1.65, 1.65)
    a.set_xticks(range(0, 81, 5))
    a.set_ylabel(name, rotation=0, labelpad=21, va="center", fontweight="bold")
    a.set_yticks([])
    a.axhline(0, lw=.7, color="#ADBDC3")
    a.plot(t, x, color=color, lw=1.4)
    a.axvspan(70, 75, color="#FCE5CB", zorder=-2)
for i, bit in enumerate(bits):
    ax[0].text(2.5 + 5*i, 0, str(bit), ha="center", va="center", color=copper, weight="bold",
               bbox=dict(facecolor="white", edgecolor="none", pad=1.3))
ax[2].scatter(mid/8, z, s=26, zorder=3, color=copper)
ax[2].set_xlabel("ms", loc="right")
save(fig, "cover")

fig, axes = plt.subplots(3, 3, figsize=(8.65, 4.8), sharex=True, constrained_layout=True)
for ax, x, name in zip(axes.flat, (base, b, s["c"], s["w"], s["d"], e, mixed, g, np.repeat(np.sign(z),40)),
                       ("s   双极性码", "b   发送低通", "c   实通带", "w   独立噪声", "d   信道输出",
                        "e   接收带通", "f   相干混频 I", "g   接收低通 I", "r   判决重建")):
    ax.set_title(name, loc="left", fontsize=10, color=navy)
    ax.plot(t, x, lw=.85, color=copper if name[0] in "wd" else teal)
    ax.set_xlim(0, 80)
    ax.set_xticks([0, 20, 40, 60, 80])
    ax.axhline(0, color=navy, lw=.45)
    if name.startswith("g"):
        ax.scatter(mid / 8, z, color=copper, s=10, zorder=5)
    if name.startswith(("f", "g", "r")):
        ax.set_xlabel("时间 / ms")
save(fig, "nodes")

fig, ax = plt.subplots(2, 1, figsize=(8.6, 3.45), sharex=True, constrained_layout=True)
ax[0].plot(t, s["v"], lw=1.3, color=teal)
ax[0].set_ylabel("等效权重")
ax[0].axvline(579.5/8, lw=1, color=copper, ls="--")
for short, col, lab in zip("cwd", (navy, copper, teal), ("信号", "噪声", "合计")):
    y = np.cumsum(s["v_times_"+short])
    ax[1].plot(t, y, color=col, lw=1.55, label=f"{lab}  {y[-1]:+.4f}")
ax[1].set_ylabel("累计内积")
ax[1].set_xlabel("参与第 15 位判决的输入时刻 / ms")
ax[1].set_xlim(56, 80)
ax[1].legend(loc="lower left", fontsize=9)
save(fig, "weights")

fig, ax = plt.subplots(1, 2, figsize=(8.55, 2.95), constrained_layout=True)
m = samples("measures")
for a, sub, x, xlab in ((ax[0],m[:6],np.arange(6),"FIR 阶数"),(ax[1],m[-5:],m["bw"][-5:],"带宽倍率")):
    a.plot(x, sub["eye"],"o-",color=teal)
    a.axhline(0, lw=.7, color=copper)
    a.set_xlabel(xlab)
    a.set_xticks(x, [str(int(v)) for v in sub["order"]] if a==ax[0] else [str(v) for v in x])
    a.set_ylim(-.23, 2.36)
    a.set_ylabel("I 路眼高")
    for u,v in zip(x,sub["eye"]):
        a.annotate(f"{v:.2f}",(u,v),xytext=(0,7),textcoords="offset points",ha="center",fontsize=8)
save(fig,"trade")

sweep = samples("sweep")
fig, ax = plt.subplots(figsize=(8.3,3.25), constrained_layout=True)
ref = sweep[:7]
ax.semilogy(ref["eb_n0_db"],ref["ideal_bpsk"],"--",color=navy,label="理想相干 BPSK")
for offset, (fs, col) in enumerate(zip((8000,6400,4000,2000),(teal,blue,copper,"#86457D"))):
    r=sweep[sweep["fs_hz"]==fs]
    ok=r["errors"]>0
    ax.semilogy(r["eb_n0_db"][ok], r["ber"][ok], "o-", lw=1.15, ms=4, color=col, label=str(fs)+" Hz")
    ax.scatter(r["eb_n0_db"][~ok]+(offset-1.5)*.18, r["zero_error_upper95"][~ok],
               marker="v", facecolor="none", edgecolor=col, s=27)
ax.set_xticks(ref["eb_n0_db"])
ax.set_ylim(1e-5,1)
ax.set_ylabel("BER  /  单侧上界")
ax.set_xlabel("每比特信噪比  Eb/N0  (dB)")
ax.legend(ncol=2,fontsize=9,loc="upper right")
save(fig,"ber")

fig, axes = plt.subplots(1,3,figsize=(8.6,2.8),constrained_layout=True)
for idx,(a,M) in enumerate(zip(axes,(2,4,8))):
    a.set_aspect("equal")
    a.set_xlim(-1.46,1.46)
    a.set_ylim(-1.46,1.46)
    a.set_xticks([-1,0,1])
    a.set_yticks([-1,0,1])
    a.set_title(["BPSK","QPSK","8PSK"][idx])
    a.add_patch(plt.Circle((0,0),1,fill=False,color="#B5D3D5"))
    for k in range(M):
        theta = k*np.pi if M==2 else (2*k+1)*np.pi/M
        word = 1-k if M==2 else k^(k>>1)
        p,q=np.cos(theta),np.sin(theta)
        a.plot(p,q,"o",color=teal)
        a.text(1.28*p,1.23*q,format(word,"0"+str(idx+1)+"b"), fontsize=8, ha="center", va="center")
        edge=theta+np.pi/M
        a.plot([0,1.11*np.cos(edge)],[0,1.11*np.sin(edge)],"--",color=copper,lw=.9)
save(fig,"psk")

live=rows("live-device/trials.csv")
assert sum(int(r["frames"]) for r in live)==74360
fig,axes=plt.subplots(1,2,figsize=(8.5,3.6),sharey=True,constrained_layout=True,gridspec_kw={"width_ratios":[1,2]})
y=np.arange(len(live))
axes[0].set_yticks(y,[f'{"BPSK" if r["link"]=="single" else "OFDM"}   {"瑞利" if r["model"]=="rayleigh" else "莱斯"}   {r["kmh"]:>2}' for r in live])
axes[0].invert_yaxis()
for a,keys in zip(axes,[[("relock_ms",navy,"重新锁定")],[("picture_ms",teal,"新画面"),("audio_ms",copper,"新音频")]]):
    for key,col,lab in keys:
        v=np.array([int(r[key]) for r in live])
        a.scatter(v,y,color=col,s=26,label=lab)
        for i,u in enumerate(v):
            a.annotate(str(u),(u,i),xytext=(5,0),textcoords="offset points",va="center",fontsize=8)
    a.set_xlim(0,52 if a==axes[0] else 1440)
    a.legend(loc="lower left",bbox_to_anchor=(0,1.0),ncol=2)
    a.set_xlabel("解除干扰后 / ms")
save(fig,"live")

# A separate run with desktop instrumentation, not one of the eight main trials.
tlog=np.genfromtxt(Path(__file__).with_name("loss-window.csv"),delimiter=",",names=True)
xs=tlog["ms"]-184200
assert list(tlog["decoded"][np.isin(xs,[0,136,169])])==[5541,5541,5542]
assert list(tlog["video"][np.isin(xs,[0,136,169])])==[5527,5531,5532]
fig,axes=plt.subplots(2,1,figsize=(8.55,3.8),sharex=True,constrained_layout=True,gridspec_kw={"height_ratios":[2.2,1]})
for a in axes:
    a.axvspan(0,136,color="#FBE5CC")
    a.axvline(169,color=copper,ls="--",lw=1.1)
    a.set_xlim(xs.min(),xs.max())
axes[0].step(xs,tlog["decoded"],where="post",color=teal,lw=1.8,label="已解码")
axes[0].step(xs,tlog["video"],where="post",color=navy,lw=1.8,label="窗口提交")
axes[0].set_ylabel("累计视频帧")
axes[0].text(68,5551,"强扰动",color=copper,ha="center")
axes[0].text(183,5551,"观测到重锁",color=copper)
axes[0].legend(loc="lower right",ncol=2)
axes[1].step(xs,tlog["decoded"]-tlog["video"],where="post",color=blue,lw=1.5)
axes[1].set_ylabel("帧数差")
axes[1].set_xlabel("相对 184.200 s 的墙钟时间 / ms")
axes[1].set_xticks([0,100,200,300,400,500,600])
save(fig,"loss")

fig,axes=plt.subplots(1,2,figsize=(8.45,3.1), constrained_layout=True)
cases=rows("m9-services.csv")
for a,key,lab in zip(axes,("valid","messages"),("通过校验的分组数","交付的完整消息数")):
    for i,(case,legend,col) in enumerate(zip(("fifo","round_robin","priority"),("先到先发","轮询","实时优先"),(blue,teal,copper))):
        v=[int(r[key]) for r in cases if r["case"]==case]
        bars=a.bar(np.arange(4)+(i-1)*.26,v,width=.25,color=col,label=legend)
        a.bar_label(bars,fontsize=7,padding=1)
    a.set_xticks(range(4),["遥测","音频","视频","后台"])
    a.set_ylim(0,344)
    a.set_title(lab,loc="left")
    a.legend(fontsize=8,loc="upper left")
save(fig,"services")

rec=json.loads((data/"ofdm37/results.json").read_text(encoding="utf-8-sig"))
assert rec["totals"]["packet_frames"] == sum(r["packet_frames"] for r in rec["recordings"]) == 854705
with (out/"profiles.tex").open("w",encoding="utf-8") as f:
    print(r"\def\profileRows{%", file=f)
    for r in rec["recordings"]:
        assert r["sha_ok"] and r["pts_ok"] and r["packet_errors"]==0
        q=r["quality"]
        values=[r["preset"],str(r["sample_rate_hz"]//1000000),str(r["packet_frames"]),
                str(r["decoded_frames"]),f'{r["qam256_percent"]:.2f}',f'{q["psnr_db"]:.2f}',f'{q["ssim"]:.4f}']
        print(" & ".join(values)+r" \\%",file=f)
    print("}",file=f)
