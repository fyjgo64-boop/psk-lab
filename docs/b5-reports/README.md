# 数字通信计算机仿真课程设计 · B5 四份报告

[分册和裁切图](../../output/pdf/B5课设报告/) ｜ [打印说明](打印说明.txt)

四份都采用本组的 BPSK 与频率采样法。封面取自学校提供的《数字通信课设报告封面》，个人栏留空。依据教师指导书第 2–5 页与秋季课件第 52–54 页排版。学校要求波形图以外手写。图文版提供格式和实验参考，手写时按本人复现实验补充分析和结论。

| 分册 | 输入示例 | 图 13 的独立计算 | 向业务延伸的问题 |
| --- | --- | --- | --- |
| A | 3199 | 保留卷积尾部，追踪首中心后移 192 点 | 接收、解码、提交和实际呈现如何计时 |
| B | 2026 | 在同一码串上把发送带宽改成 0.5 和 1.5 倍 | 拖尾超过保护间隔时如何影响交付 |
| C | 5555 | 用同一噪声样本复算 12 与 0 dB | 从第 15 位越过门限追到 CRC 和播放期限 |
| D | 8008 | 同一载波在 8 和 2 kHz 下的采样 | 样本、帧数和独立信息有何区别 |

## 核对依据

- 图 2–12 来自本项目 `psklab_check --course-waveforms` 的九个信号节点与两组 FIR。频谱按 640 个有效样点归一化，1024 点变换。图 13 在 Python 中单独计算。示例序列不是成员身份信息。
- [通带实验](../data/continuous-bpsk/README.md)与[奈奎斯特边界勘误](../data/passband-dsp/nyquist-after.csv)给出四种采样率、六种阶数、窗函数和误码统计。实际电压输入的例子见[独立 WAV 样例](../../src/samples/README.md)。
- [实验报告](../实验报告.md)记录五档整片、摄像头协商、旧预览队列与多业务工况。[回波短包](../data/ofdm37/echo.csv)、[直播矢量诊断](../data/vector-analysis/README.md)及[调度实验](../data/m9-services.csv)保留分组和仪器统计。30130 字节 PDF 数据源为组内文件传输测量截图。引用以往实验时不将不同场次合并为一次实测。

## 在 D 盘重建

使用 PowerShell 7.2 以上、项目检查程序、含 NumPy、Matplotlib 和 PyMuPDF 的 Python、含 xeCJK 的 MiKTeX XeLaTeX，以及宋体、微软雅黑、Cambria。在项目根目录执行

```powershell
pwsh -NoProfile -File docs/b5-reports/render.ps1 -Python 'D:\python3.11.9\python.exe' -Check build/studio/psklab_check.exe
```

脚本将临时文件和 TeX 源放进 `.local/b5reports`，在 `output/pdf/B5课设报告` 生成各分册，并在其下的“合订与源码”目录本地生成合订本和 ZIP。源码包解压后可单独用 XeLaTeX 编译任一根目录下的 .tex 文件，保留同级 cover.pdf 和 fig 文件夹。正文修改入口是 A.txt 至 D.txt。若改变示例，须同时重跑图、重算数字并修订分析。

程序检查信道逐点相加、频谱、中心判决及重建，检查排版行宽、缺字、页数、贴图编号、50 mm 标尺及每个框的实际坐标。JIS B5 采用 182 × 257 mm。正文书写线相距 9 mm，图框采用 146 × 63 mm。电子版几何校验不能代替打印机的纸面校准。
