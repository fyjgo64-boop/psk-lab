# PSK Lab 全工程原理与答辩

[打开 54 页 PDF](../../output/pdf/PSK_Lab_全工程原理与答辩.pdf) · [项目主页](https://github.com/fyjgo64-boop/psk-lab) · [讲义所读的实现](https://github.com/fyjgo64-boop/psk-lab/tree/2a6fe56ce4ca3c43c79a1319ab25d0d1e3f3d896)

第 3 页给出十分钟讲述顺序，第 50 页是五个上机步骤。第 51 页可单独打印，手算完成再对照第 52 页。页眉标明主题，页脚可返回导读、路线和证据索引。

## 修改讲义

离线源码压缩包保留已生成的插图和表格。将整个包解压到 D 盘新目录，在支持 XeLaTeX 的编辑器中选择 `main.tex` 作为主文件，连续编译两次。用 Windows 的 Cambria、Consolas、微软雅黑等字体。包内有图的 PDF、PNG 和表格所需的 `plots/profiles.tex`，无需访问网站即可排版。页末源码链接指向仓库中已发布的实现。

| 源文件 | 对应内容 |
| --- | --- |
| main.tex | 字体、色彩、版心、书签、封面与各章顺序 |
| opening.tex、software.tex | 复习路线、分层设计、程序调用关系 |
| course.tex | 实通带、频谱、FIR、判决、误码和指导书五问 |
| receiver.tex | I/Q、同步、锁相、匹配滤波、眼图与测量 |
| modem.tex | 分帧、文件、纠错、OFDM、移动传播 |
| media.tex、voice.tex | 并行计算、仪器、音视频与窗口复测 |
| lab.tex | M8 复现、系统资源、M9 调度 |
| defense.tex | 上机、练习、答案和来源索引 |

## 从仓库重新生成插图和核验 PDF

完整构建需保留仓库目录结构。使用 PowerShell 7.2 以上、Python 3.11、NumPy、Matplotlib、PyMuPDF 和含 xeCJK、TikZ、booktabs、hyperref 等宏包的 MiKTeX。项目根目录位于 D 盘，运行

```powershell
pwsh -NoProfile -File .\docs\defense\build.ps1 -Python 'D:\python3.11.9\python.exe'
```

脚本把临时目录与 MiKTeX、Matplotlib 的工作数据放在 `.local/defense-book`。生成的 PDF 在 `output/pdf`，离线编辑包放在构建目录。Git 保留可重新生成插图的 Python 脚本和 TeX 源稿。更新材料时同步核对 `verify.py` 中的每页一个主题、章节数、页数和数值检查。

## 图与数据的来源

- 封面、九节点、判决权重、带宽与 BER 图用 [通带复算表](../data/passband-primer/README.md)。按真实系数和接收样点做线性卷积并在半点插值，检查 16 位、发送通带与第 15 位的等效内积。
- PSK 星座按源码的 Gray 规则描绘。课设频响、窗口、眼图、OFDM 与预览图引用 [早期讲义的向量图](../m0-m7-xelatex/figures)。另有 [锁相仪器](../data/carrier-sync/live-pll.png) 和 [信号快照](../figures/signal-instrument.png)。
- [37 dB 录像](../data/ofdm37/results.json)、[八组窗口实验](../data/live-device/trials.csv) 与 [无线业务记录](../data/m9-services.csv) 分别生成五档表格、恢复时间和调度对照图。
- `loss-window.csv` 来自 [低速莱斯独立复测](../data/live-device/presentmon.md) 中修正采样时机后那一轮的 `carrier_trial`。只保留 184.100–184.830 秒范围内的计数。ms 是实验时钟，stage 是扰动阶段，packets、rejected、lost、relocked 分别为通信尝试、拒收、失锁与重锁累计值，decoded、video 分别为解码和应用提交累计帧数，pcm、processed 为 PCM 解码与设备处理的累计采样帧数。表格不含节目音视频。时间图使用观测点的阶梯连接，精确呈现结论另看原记录。

讲义整合多个版本已经留档的设备实验。重新编译不会开启摄像头、访问直播间或重做长测。
