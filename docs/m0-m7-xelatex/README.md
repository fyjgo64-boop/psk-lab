# M0–M7 程序设计与通信原理

正文从比特、码元和样点讲起。每个模块沿着真实的代码片段，解释 DSP 运算怎样完成课堂 BPSK、文件、语音、视频、摄像头或直播链路中的一个步骤。原始行号、公式和运行数据在同一处对照。两份 PDF 共用一份正文。

新增的 M8 章节从一次主动制造的录像停顿开始，按分组、帧号和单调时钟回溯 4.654 秒的画面间隔。两幅波形取自同一实验相邻两包的公用训练序列。图中没有录像内容。打开[实验复现操作说明](../../README.md#m8-实验复现)可以按相同方法取自己的记录。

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

也可用 `-Python` 与 `-XeLaTeX` 传入已安装的完整可执行文件路径。XeLaTeX 从本次构建所复制的工程源码中直接截取正文代码片段。完整参考本另按 `source-index.json` 核对原始源码的文本哈希、行数与函数注释覆盖。源码调整行号时，需核对正文片段和注释位置。

## 复绘测量图

PDF 构建读取已核验的矢量图和归档截图。复绘时，使用支持 Qt 的本机构建。以下示例使用 `build/release`，可以改成已完成的构建目录。单载波和固定 OFDM 均使用 2 MS/s、23 dB 与 QPSK，固定 OFDM 额外启用 0.45 回波。

运行前确认 Python 已安装 Matplotlib、NumPy。以下命令将文件暂存于 D 盘项目目录。

~~~powershell
$measurements = '.local/m0-m7-dsp/measurements'
New-Item -ItemType Directory -Path $measurements -Force | Out-Null
$check = '.\build\release\psklab_check.exe'
& $check --course-waveforms 3199 | Set-Content "$measurements/waveforms.csv" -Encoding utf8
& $check --nyquist | Set-Content "$measurements/nyquist.csv" -Encoding utf8
& $check --sweep | Set-Content "$measurements/ber.csv" -Encoding utf8
& $check --sync | Set-Content "$measurements/sync.csv" -Encoding utf8
python -B -c "from pathlib import Path; import random; Path('.local/m0-m7-dsp/measurements/payload.bin').write_bytes(random.Random(3199).randbytes(1024))"
$labApp = '.\build\release\PSKLab.exe'
& $labApp --transfer "$measurements/payload.bin" "$measurements/single-rx.bin" raw 0 0 0 single 'psk=4' "instrument=$measurements/single.json" | Out-Null
& $labApp --transfer "$measurements/payload.bin" "$measurements/fixed-rx.bin" raw 0 0 0 fixed echo 'psk=4' "instrument=$measurements/fixed.json" | Out-Null
Get-FileHash "$measurements/payload.bin", "$measurements/single-rx.bin", "$measurements/fixed-rx.bin"
python -B .\docs\m0-m7-xelatex\render-design-figures.py $measurements
~~~

检查三份文件的 SHA-256 一致。复绘程序以导出数据核对一个 FIR 卷积输出和一段 OFDM 循环前缀，并逐载波比较复算的 FFT 与程序保存的复数值。预览计数图取自 [录像复检记录](../data/course-defense/preview-window-recheck.json)。
