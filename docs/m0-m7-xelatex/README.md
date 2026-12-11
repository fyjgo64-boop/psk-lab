# M0–M7 程序设计与通信原理

正文从比特、码元和样点讲起，按课堂 BPSK 与真实文件、语音、视频、摄像头和直播的业务约束解释程序设计。图中的标记对应实际输出、原理和函数位置。两份 PDF 共用一份正文。

- [程序设计与通信原理讲义](../PSK_Lab_M0-M7_程序设计与通信原理.pdf)
- [完整参考本及源码附录](../PSK_Lab_M0-M7_带注释源码与通信原理.pdf)
- [TeX 主文档](main.tex) 和 [业务正文](theory.tex)
- [文件归属与职责](files.txt) 和 [函数及关键语句的注释](notes.txt)

## 在本机重建

从工程根目录在 PowerShell 7 中执行下列命令。该入口使用本机 MiKTeX 的 XeLaTeX、Python 3 和 Windows 字体。缓存、编译日志及临时 PDF 位于 D 盘工程的 `.local/m0-m7-xelatex/design` 和 `.local/m0-m7-xelatex/build`。源码清单随完整参考本生成。

~~~powershell
.\docs\m0-m7-xelatex\build-pdf.ps1 -DesignOnly
.\docs\m0-m7-xelatex\build-pdf.ps1
~~~

也可用 `-Python` 与 `-XeLaTeX` 传入已安装的完整可执行文件路径。构建时按 `source-index.json` 核对原始源码的文本哈希、行数与函数注释覆盖。源代码更新后，需同步核查相应清单和注释位置。

## 复绘测量图

PDF 构建直接读取已核验的矢量图和项目归档图像。更新曲线时，将 `psklab_check --course-waveforms 3199`、`--sweep` 与 `--sync` 分别导出到同一目录下的 `waveforms.csv`、`ber.csv` 和 `sync.csv`。OFDM 图取固定 QPSK-OFDM 的原文件传输快照。试验使用一个 1024 字节二进制测试块、默认 2 MS/s 与 23 dB，开启回波系数 0.45。`--transfer` 传入 `raw 0 0 0 fixed echo instrument=<ofdm.json 的路径>`，并校对发送和接收哈希。预览计数图读取原有录像复检 JSON。

使用具备 Matplotlib、NumPy 的 Python 复绘。

~~~powershell
python -B .\docs\m0-m7-xelatex\render-design-figures.py .local\m0-m7-design\measurements
~~~
