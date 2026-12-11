# M0–M7 带注释源码与通信原理

正文沿业务进入 DSP 和通信层，完整清单保留当前版本的原始源码及行号。以图形界面为入口时，可从 PDF 目录进入业务原理，再跳到相应源文件。

- [成品 PDF](../PSK_Lab_M0-M7_带注释源码与通信原理.pdf)
- [TeX 主文档](main.tex) 和 [业务正文](theory.tex)
- [文件归属与职责](files.txt) 和 [函数及关键语句的注释](notes.txt)

## 在本机重建

从工程根目录在 PowerShell 7 中执行下列命令。该入口使用本机 MiKTeX 的 XeLaTeX、Python 3 和 Windows 字体。生成的清单、缓存、编译日志及临时 PDF 位于 D 盘工程的 `.local/m0-m7-xelatex/build`。

~~~powershell
.\docs\m0-m7-xelatex\build-pdf.ps1
~~~

也可用 `-Python` 与 `-XeLaTeX` 传入已安装的完整可执行文件路径。构建时按 `source-index.json` 核对原始源码的文本哈希、行数与函数注释覆盖。源代码更新后，需同步核查相应清单和注释位置。
