# PSKLab · Digital Communications Lab

**可观察、可复现的数字通信系统仿真平台**  
An interactive digital communications and DSP laboratory built with C++17 and Qt 6, with optional CUDA acceleration.

[查看源码标签 v1.3.1](https://github.com/fyjgo64-boop/psk-lab/tree/v1.3.1) · [实验指南](docs/user-guide/) · [完整演示视频文件](output/video/PSK_Lab_Full_Demo.mp4) · [反馈问题](https://github.com/fyjgo64-boop/psk-lab/issues)

<img src="docs/user-guide/figures/lab.png" alt="PSKLab 通带链路真实软件界面：BPSK、时域波形和频谱" width="960">

这不是只画波形的调制演示。你可以沿着收发链路检查每一级真实计算结果，从比特映射、FIR 成形、载波混频到接收滤波、同步和判决，再对照频谱、眼图、星座图与误码统计。

### What you can explore / 主要能力

| 模块 | 内容 |
| --- | --- |
| 基础通带收发 | BPSK / QPSK / 8PSK，发送和接收 FIR、带噪信道、相干解调 |
| DSP 分析 | 时域 I/Q、FFT 频谱、滤波器响应、眼图、星座图与判决 |
| 扩展数字通信 | 帧传输、CRC、信道编码、单载波与 OFDM、自适应调制 |
| 工程实验 | 文件与音视频仿真链路、实验记录与复现、CPU / CUDA 后端 |

<img src="docs/figures/signal-instrument.png" alt="全局信号分析仪：均衡后的 OFDM 星座图" width="740">

### 第一次运行 / Quick start

Windows 环境需 Visual Studio 2022 x64 工具链、CMake 3.24+、Ninja、Qt 6.12 MSVC x64（Qt Graphs、Qt Multimedia 相关模块）。CPU 构建不要求 CUDA。


**路径要求 / Path requirement:** 当前构建脚本要求源码与构建目录均在 `D:` 盘；默认从 `D:\Qt\6.12*\msvc2022_64` 查找 Qt。若 Qt 安装在其他目录，请追加 `-QtRoot '实际 Qt MSVC x64 路径'`。仅有 C: 盘的电脑暂未验证支持，请勿为此重新分区。

The current build script requires both source and build directories on `D:`. Use `-QtRoot` if Qt is installed elsewhere; C:-only setups are not verified.

```powershell
Set-Location D:\
git clone https://github.com/fyjgo64-boop/psk-lab.git
cd psk-lab
.\build.ps1 -CpuOnly -BuildDir build/cpu -Deploy
```

运行构建出的 `PSKLab.exe`。先打开通带链路，选择 BPSK、8 kHz 采样、128 阶 FIR、1 kHz 载波、200 Bd，运行默认实验，再观察不同信号节点及眼图。结果中的 0 次错误仅表示该次有限实验没有观察到错误。

[下载 v1.3.1 源码 ZIP](https://github.com/fyjgo64-boop/psk-lab/archive/refs/tags/v1.3.1.zip)。目前 GitHub Release 尚未提供独立 Windows 安装包；按照下方完整构建说明可自行编译。截图来自仓库已有的软件实验，不代表实际无线射频设备的空口测量。

### Detailed documentation / 完整工程说明


---

# PSK Lab 数字通信系统仿真平台

**第一次试用**　点击顶栏「测试样例」或按 `Ctrl+J`，可直接运行 [13 个内置实验](src/samples/README.md)。推荐先看「坏帧之后重新捕获」，再用「中文遥测记录」检查最后一包的 `OK`。文件和连续音视频也能只载入素材，保留当前链路。

**配色主题**　右上角可随时切换「暮光紫」（默认）、「晴空白」和「深海青」。主题同步作用于六个工作区、仪器和已绘制的曲线。原始音视频及采样数据保持不变。手动选择保存在程序目录的 `PSKLab.ini` 中。运行 `PSKLab.exe --test-themes <空目录>` 可导出三套主题的界面对照，测试时不改变已保存的偏好。

**工程模式 · 连续 BPSK**　普通启动默认进入通带工程页。输入多组四位 BCD，可持续收发、逐块验证或独立读取实电压 WAV。查看[连续接收验收、五道思考题和定量结果](docs/data/continuous-bpsk/README.md)。2 kHz、90° 无噪声的旧版“0 误码”结果已作废，接收能量或判决轴无效时不生成接收位。

**指导书与单帧对照**　保留原题九路波形和对齐等长模式。「FIR 验算」可检查每个抽头的输入、乘积、累加值和块间拖尾。参见[逐点验算、独立报文接收及 45 组分组链路对照](docs/data/passband-dsp/README.md)。

Windows 本机 C++17、Qt 6.12 桌面实验软件。打开 `PSKLab.exe` 即可运行。默认用 8 kHz 采样、5 ms 码元、1 kHz 载波和 128 阶频率采样 FIR，以 200 bit/s BPSK 收发示例 `3199` 的 16 位 BCD。默认输出目录为可执行文件旁的 `results`。当前源码版本为 1.3.1，按 M0–M7 验收。 [项目实施指导书](docs/项目实施指导书.md)

**开始操作**　打开 [PSK Lab 使用说明书 · Windows 1.3.1](output/pdf/PSK_Lab_使用说明书.pdf) 或 [在线图文版](docs/user-guide/README.md)。第 4 页核对第一次发送，第 11–16 页操作文件、录像、摄像头和直播，第 17–24 页看信号仪器与无线多业务，第 25–30 页复现故障、排查卡顿并完成一次可复查的实验。

**查 DSP 和通信原理术语**　[离线检索版 HTML](docs/user-guide/PSK_Lab_DSP与通信原理术语.html) · [打印版 PDF](output/pdf/PSK_Lab_DSP与通信原理术语.pdf)。全册按业务和处理流程整理了 24 个主题、288 个中英词条。第 13 页讲训练、信道估计和自适应选阶，第 15–17 页对照锁相环、眼图与星座。下载 HTML 后可按业务筛选，也可直接搜中文、英文或缩写。

**跟写 C++ 业务代码**　[20 分钟中文视频](output/video/PSK_Lab_CPP_Workshop.mp4) · [按源码和讲解跳转](output/video/PSK_Lab_CPP_Workshop.html) · [实验讲义和练习答案](output/video/PSK_Lab_CPP_Workshop.md) · [可编译示例](examples/receiver_workshop.cpp) · [字幕](output/video/PSK_Lab_CPP_Workshop.zh-CN.srt)。用两帧连续 BPSK 写出独立接收、拒收和恢复测试，再跟到文件提交、直播码率、多业务排队、M8 音画对齐与 CUDA 卷积。示例的 CTest 名称为 `receiver_workshop`。

**跟着视频做实验**　[全功能演示与业务讲解 MP4](output/video/PSK_Lab_Full_Demo.mp4) · [15 章时间表与实测口径](output/video/PSK_Lab_Full_Demo.md) · [离线检索页](output/video/PSK_Lab_Full_Demo.html) · [中文字幕](output/video/PSK_Lab_Full_Demo.zh-CN.srt)。约 27 分 13 秒，普通话合成旁白。将 MP4、HTML 和 SRT 放在同一目录，打开 HTML 可检索 107 段操作与讲稿。第 14 章从 22:37 开始，演示如何由接收画面停顿追到第 456 号分组，再用原参数和对照参数复算。

**准备答辩**　打开 [全工程原理与答辩 · M0–M9](output/pdf/PSK_Lab_全工程原理与答辩.pdf)。第 3 页是十分钟讲述路线，第 6–17 页从 3199 手推到误码率，第 18–31 页讲同步、纠错、OFDM 与移动信道，第 32–49 页把真实音视频、实验回放和多业务调度连起来。第 50–54 页可做现场演示、纸笔自测和追问练习。[XeLaTeX 源稿、实测图和复算方法](docs/defense/README.md)

基础课题可细读 [原指导书精读 · 从 3199 到抽样判决](output/pdf/PSK_Lab_原指导书精读.pdf)。第 3–18 页拆解原题和收发链路，第 19–30 页用五道思考题、分段滤波和相位实验定位误码。第 31–40 页可跟着纸笔推导，第 42–45 页是分开的习题与解答。[第 15 位逐点复算及对照数据](docs/data/passband-primer/README.md)

[程序执行版三维动画《机器怎样收回 3199》](output/video/PSK_Lab_3199_Machine.mp4)（17 分 20 秒）。从点击运行跟到第 15 位判决，逐格看输入、乘加、插值与写回。画面标注 C++ 源文件和行号。[按时间码查源码和手算步骤](docs/signal-film/README.md) · [746 行乘加明细](docs/signal-film/trace.csv) · [首版概览](output/video/PSK_Lab_3199_3D.mp4)（8 分 13 秒）

[后续四部业务动画与手推练习](docs/signal-film/business/README.md)（44 分 33 秒）。跟着一对比特、一份文件、一帧画面和一条告警，沿代码推到接收结果。[按 56 个问题查时间码和源码](docs/signal-film/business/index.md) · [五部连播清单](output/video/PSK_Lab_Course.m3u8)

复习时可在 [M0–M7 程序设计与通信原理讲义](docs/PSK_Lab_M0-M7_程序设计与通信原理.pdf) 沿真实源码读采样、FIR、同步、FFT、均衡和音视频重采样。新增的 [M8 实验复现](#m8-实验复现) 结合实际接收时间轴与训练波形，解释相邻帧之间的 4.654 秒停顿。 [完整参考本与注释附录](docs/PSK_Lab_M0-M7_带注释源码与通信原理.pdf) · [代码导航](docs/M0-M7代码讲解.md) · [TeX 工程](docs/m0-m7-xelatex/README.md)

[课程设计报告 · Word](docs/PSK_Lab_课程设计报告_综合复测版.docx) · [课程设计报告 · PDF](docs/PSK_Lab_课程设计报告_综合复测版.pdf) · [十项核验、整片对照和摄像头实测](docs/实验报告.md#综合复测与勘误) · [测量数据](docs/data/course-retest/results.json)

[37 dB 自适应 OFDM 复测](docs/实验报告.md#37-db-自适应-ofdm-整片复测) · [五档数据与复现步骤](docs/data/ofdm37/README.md)

[通用性交付审查与复现实验](docs/data/delivery-audit/README.md) · 对照固定回波点数与固定物理时延，检查清晰度联动、调制门限、设备降档和直播恢复条件。

## 使用

| 页面 | 操作 |
| --- | --- |
| 通带链路 | 修改学号后四位、调制、采样率、滤波器、带宽与噪声，点击 **运行仿真**。查看各节点波形和滤波器响应。点 **频谱辨析**，切换单帧 FFT 幅度、同帧周期延拓谱线、等概率随机 BPSK 理论 PSD。 |
| 星座与同步 | 在 **信道与同步设置** 加设初相、频偏、定时或多径。默认眼图和星座取同一批判决输入。可切换处理节点及 I/Q，勾选 **连续随机码** 观察开口随参数变化。 |
| 误码实验 | 选每点比特数，扫描 Eb/N₀。空心数据点显示零误码的 95% 单侧上限。四种采样率扫描完成后，Qt Graphs 三维对照自动出现在二维曲线旁。 |
| 文件传输 | 选源文件和接收路径，选择单载波 PSK、固定 OFDM 或自适应 OFDM。通过校验的 PDF 可在 Windows 接收端直接预览和翻页。接收视频可在暂停或播放时拖动进度条。摄像头可录制成发送片段。HEVC 或 AV1 模式使用 PATH 中的 FFmpeg 进行 NVENC 编码和 NVDEC 验证。 |
| 连续音视频 | 选本机视频、实时流 URL 或摄像头，指定档位、码率和链路。粘贴 B 站直播间链接或 `b23.tv` 短链会自动切到实时流。文件输入时长选「完整视频」会读到文件结尾。「原片与接收片」可从同一时间轴回放对照，也可单独测量 PSNR 与 SSIM。勾选「传输并播放音轨（Opus）」启用双轨收发，摄像头模式需选择麦克风。 |
| 无线多业务 | 将遥测、音频、视频和后台数据放进同一条无线链路。可一边运行一边调节负载、调度、采样率、噪声与衰落。打开 **信号分析** 查看当前通信包，停止后可导出测量结果并用 M8 复算。[实验说明和对照数据](docs/实验报告.md#m9-无线多业务) |

连续收发期间，链路、复基带采样率、SNR、回波和 Hamming 纠错从后续通信帧生效。输入时长按本次收发累计的媒体时间计算。调整编码、码率、分辨率、音轨、源解码或接收预览时，程序保存当前 MKV 并自动接续新片段。视频文件从原片时间轴续传，直播会自动重新接入。导出的测量记录包含各片段的源时间和通信参数变化位置。

基础通带实验可单独查看白噪声和判决重建，导出 CSV 时一并写入 `w`、`r` 节点。在「频谱辨析」视图可导出三种频谱模型及各自的量纲。窗函数带通在默认倍率下以 1000 Hz 为中心，理想边缘为 600 和 1400 Hz。报告采用课程统一 B5 封面，独立波形 PDF 按课件第 10 至 20 页的顺序编排。 [课程设计报告（含预览复测）](docs/PSK_Lab_课程设计报告_预览复测版.docx) [课设波形图](docs/PSK_Lab_课设波形图.pdf)

### 跨业务信道与码元链路

左侧 **信道与同步设置** 或无线多业务页顶部的同名按钮打开公共设置。选好传播模型、噪声、定时和载波同步，点 **应用到全部业务**。同一组参数用于通带、误码扫描、文件、录像、摄像头、实时流和无线多业务。运行中的分组业务从下一个尚未提交的分组开始使用新值，在途包保留原参数。各页仍可单独微调。实验复现页打开实验后，在该页应用公共设置可做改参对照，点 **原参数** 恢复记录中的分组参数。不会重写原包、录像或音频。

- **信道量纲**　通带用 Eb/N₀，分组业务用归一化发射功率下的采样 SNR。关闭高斯白噪声会停用噪声注入。误码扫描始终按横轴的 Eb/N₀ 逐点加噪。回波延时以样点为单位，物理延时为点数除以该业务采样率。周期衰落沿用通带 3 Hz、分组每 64 帧一周期的模型。
- **时间基准**　通带的 T 是 1/200 秒。复基带单载波每个 T 有 2 点，OFDM 每个 T 有 64 点加 16 点循环前缀。理想同步旁路定时和振荡器损伤。开启恢复时，接收机用训练序列搜索帧起点，再解调跟踪。关闭恢复时按名义时刻抽样。接收搜索窗口不计入发送时长。
- **文件传输**　选好文件和采样率，点「发送并恢复文件」。收发设置自动收起，点「收发设置」可重新展开。传输过程直接显示分帧、信道编码、映射、波形成形、无线传播、接收同步和判决恢复。上方是正在发送的整文件统计，图中各节点属于同一帧、同一观察位置。下方保留接收预览和测量表，可拖动分隔条调整空间。
- **沿链路读一个码元**　点「负载」定位首个负载字节参与的编码位。点击波形、拖动样点游标或用左右键逐点查看。两个三角按钮按码元或 OFDM 块移动。「位」选择当前映射字中要追溯的位。Hamming (7,4) 按列交织，映射字的相邻位可能来自不同字节。图下方给出原字节、所在半字、码位、伴随式和译码字节。自适应 OFDM 另有扰码与解扰，末块映射补零不计为有效编码位。
- **如何对照波形**　四行使用相同横轴和幅度尺度，依次是成形或 IFFT 加前缀后的发射信号、加噪前的传播结果、加噪后的信道输出和接收处理结果。前两路信道观测保留物理延迟，接收处理一行已按接收机的估计对齐。纵向游标给出各行同一索引的复数读数。单载波在匹配滤波后按接收时钟抽样，右图展示校正前后星座。OFDM 的单个时域样点是多路叠加，右图的一个频域判决取自去掉前缀后的整个 64 点 FFT 窗口。
- **并行子载波**　点下方的子载波格或选 k。每块 36 路数据和 4 路导频同时传输，空出直流。格内上行为带符号的子载波号，下行为每个映射字的位数。T 表示训练，P 表示导频，G 表示单载波保护间隔。选阶反馈按 108 个等效 BPSK 位计时，未合成反向 I/Q，波形在此处留空。
- **连续演示（默认）**　游标从一帧的第一个位置走到最后一个位置，再从头循环。分组业务一轮固定一个真实分组，期间只缓存最新候选包，走完帧尾才换包。没有新包就重复当前帧。新信道版本的首个可用观测到达时立即从新帧头重走，不混用两套参数。短训练、反馈和保护段会放慢显示。
- **观察速度**　默认约 4 秒演示一帧，也可选 2 秒或 8 秒。整帧演示沿实际样点索引抽取显示位置，覆盖各段首尾，长帧会跳过中间样点。选 1、5 或 20 格/s 逐码元、逐 OFDM 块或逐反馈位观察。真实空口耗时按样点和采样率计算，收发速度与演示速度相互独立。
- **追踪与单帧冻结**　追踪按当前业务的接收结果定位，位置可能跳变。拖动游标或手动选取位、子载波、首错时，仪器转入单帧冻结，收发继续。切回连续演示从最新可用帧的帧头开始。
- **文件回看**　分组追踪定位最近实采帧的负载。点「从头」从首帧开始跨帧慢放。「首错」定位已发分组中首个判决错位，随后可检查是否经纠错恢复。切换帧号时用发送数据或已恢复文件核对分组摘要，再按该帧参数、种子和累计空口时间复算。首个异常帧额外在内存保留最多 1 KiB 原始负载。帧长度、误码数、修正数或接收结果不匹配时不显示复算波形。原数据不可用时给出提示。需长期保存现场可开启 M8 记录。
- **复算例子**　发送 1,025 字节，选 BPSK、固定 OFDM、Hamming、闭环恢复、4 MS/s。两帧各有 12 字节头、1,024 字节补齐负载和 4 字节 CRC。编码后每帧 14,560 位，需向上取整为 405 个数据块，加 4 个训练块。第 337 点是第一个数据块去前缀后的起点。两帧合计 65,440 点，空口时间为 16.36 ms。拒收也消耗空口时间，文件只有校验成功后才保存。导出测量 JSON 的 `transmission` 对象可核对统计。

#### 如何对照接收画面和空口

在 **连续音视频** 选择视频文件、实时流 URL 或摄像头并启动收发。左侧是接收解码画面，右侧默认打开 **码元链路**。启动后自动收起路径和录制选项，点 **路径与录制** 可展开。窗口较矮时点 **传输设置** 可切换参数区。链路测量和系统资源仍在右侧相邻页签。 选择 **画面追踪** 后可切换下表中的观察来源。

| 观察来源 | 游标如何定位 | 适合检查 |
|---|---|---|
| 随接收画面 | 用接收端已提交画面的时间戳查找视频块。无时间戳的纯视频省资源预览使用无 B 帧编码的帧序。再从块末字节反查接收包、交织位、实际调制码元和子载波 | 一幅图最后由哪个包补齐，选中位经过信道后判成了什么 |
| 随接收音轨 | 启用音轨后，取画面时间戳之前或同时的最近音频块，用同样的方法追到码元 | 同一播放时刻的音视频是否落在不同分组。这里使用媒体时钟，未测量扬声器的物理发声时刻 |
| 当前空口 | 从实际调制解调过程抽取完整物理帧，按空口交付顺序发布 | 调整 SNR、回波、移动衰落、频偏、相跳、纠错、采样率或链路方式后，新分组的波形与判决怎样变化 |

画面与音轨联动每约 100 ms 选取一次已提交画面。帧号、包号和包内字节偏移从 0 开始。每路在内存保留最近 512 个媒体块对应的分组索引及所需负载，按该包实际参数、种子与时刻复算。比较样点数、误码数、纠错数、验收结果和负载，再从所选码元反查末字节。每次只显示一个完整分组，画面可以跨多个分组。图上分别标出实采和复算。

改参时先显示待生效版本。新参数的分组到达后，状态行切到在用版本。在画面追踪模式下，若画面仍来自旧版本、暂未匹配或者发生拒收，图中先展示空口情况。图像追上新版本后恢复联动。冻结时请分别看上方在用版本和下方冻结包版本。导出 JSON 的 `symbol_sync` 包含观察方式 `mode`、完成轮数 `cycles_completed`、从零计的样点 `cursor_sample`、观察包号和版本、联动次数、复算不一致次数和最后一次匹配结果。`last_match.selected_byte + 1 == last_match.block_end` 可核对末字节，`start_byte <= selected_byte < end_byte` 可核对分组归属。联动统计按观察次数计，显示吞吐量以接收端提交帧统计为准。

#### 其他业务

- **通带链路**　打开 **码元链路**，按本次运行结果从前导（如有）到末个数据码元循环显示七级波形。前导按名义时刻观察，数据判决使用接收机的实际分数抽样时刻。判决追踪定位首个错判，无误码时定位末个数据码元。各行独立归一。原题模式补偿 FIR 群延时并裁成等长，因果和分块模式保留各级延时与拖尾。
- **误码实验**　打开 **码元链路** 并扫描，点选表格任一行查看整帧。按该点的参数、种子和总位数复算并核对误码数，判决追踪和首错查找覆盖全部数据。
- **无线多业务**　默认从当前空口抽帧演示。业务追踪可定位最近完整 JPEG 的交付末字节，也可指定遥测、音频、视频或后台数据。等待新画面时先显示最近实采业务。点 **展开各业务统计** 查看排队和交付。
- **实验复现**　导入 M8 实验包，在分组与媒体的仪器菜单里选 **码元链路**。可循环演示复算整包，或切换到回放追踪。选择分组、拖动时间轴或改参复算时，原始画面仍属录制现场。

#### 复测码元演示

在 Windows 桌面使用带视频和音轨的本地录像，给每条命令指定独立的 D 盘输出目录。

```powershell
& $app --test-business-symbols 'D:\PSK-tests\symbols'
& $app --test-business-symbols 'D:\PSK-tests\av' $video audio
& $app --test-business-symbols 'D:\PSK-tests\raster' $video economy
```

`$app` 为本次构建的 PSKLab.exe 路径，`$video` 为源视频路径。第一条检查三种物理链路的帧边界、通带和误码实验。后两条在实际窗口设定 13 秒输入，按顺序验证两次整帧循环、运行中将采样 SNR 从 37 dB 调到 35 dB 并将回波增益从 0 调到 0.06、冻结时继续播放、切回追踪后核对媒体块末字节。报告保存在 `session.json` 中。可用 `cuda` 测 CUDA 通信链路，或将输入换成 HTTP 直播地址或 `camera:设备名关键词` 并选 `gpu`。只有本地文件测试保存窗口截图。

预览验收分别统计解码、应用提交和队列丢帧。Windows 上的定时文件预览优先使用高精度时钟。省资源模式积压时缩短相邻绘制的最小间隔，按原顺序追赶媒体时钟。应用提交帧数不能证明显示器逐帧呈现，最终上屏应单独做桌面呈现测试。

### M9 移动信道

在公共设置或分组页的 **移动衰落** 中选关闭、瑞利或莱斯。默认关闭，基础通带默认使用指导书规定的 AWGN。复基带采样 SNR 以归一化发射功率为基准，接收噪声不会随瞬时衰减一起变小。射频频率只用于计算最大多普勒频移 `fD = v fc / c`，速度需换算成 m/s。例如 2400 MHz、36 km/h 对应 80.055 Hz。速度为零时同一种子保持同一个静态复增益。

模型用 32 条均匀分区随机入射方向的复高斯散射分量近似各向同性散射。瑞利增益的总体均方值为 1。莱斯模型叠加与移动方向平行的直射分量，按直射与散射功率比 K 合成，总体平均功率仍为 1。每个包的训练、反馈占用时间与数据共享一个仿真时钟。按采样时刻施加包内变化的复增益，快速分量相邻插值节点相位差最多约 0.02 rad，采样较稀时逐点求值。开启回波时两径共用移动增益。每段按实际累计空口时长计算，切段时从零开始。这里没有分别模拟多条独立移动散射簇，也没有引入路径损耗或蜂窝切换。模型背景可参阅 [MathWorks 的衰落信道说明](https://www.mathworks.com/help/comm/ug/fading-channels.html)。

连续收发中可调速度、射频、K 与衰落模型。已提交的分组保留原参数。自适应 OFDM 包长随选阶变化，开启移动衰落后按序等待前一包确定空口时长，可能降低处理吞吐。建议先从低码率开始，观察拒帧、均衡前后星座与子载波选阶。深衰落下可能无法交付完整文件，接收校验与原有保护仍生效。M8 分组保留信道参数和起始时间，可对照同一时刻的 I/Q。

**移动信道选阶**　自适应 OFDM 在四个训练符号的前后两半估计幅度变化，结合最大多普勒、莱斯 K 和预计包长计算选阶余量。降阶会延长包长，分配器会按新的空口时长重新计算。信号分析面板显示当前包的移动余量，JSON 保留子载波原始估计与 `mobile_margin_db`。关闭衰落或速度为零时不附加这项余量。旧 M8 实验保留当时的选阶方式。

**直播拒收与补发**　实时流 URL 遇到拒收会暂停后续字节交付，用新的通信帧序号按序补发同一段负载。每个缺口最多补发 3 次，从首次拒收起最多等 250 ms，恢复缓冲限制为 8 MiB。失败时不保存残缺的 MKV。界面已经出画且用户未停止时，每次会话最多重新接入一次，报告保留失败片段和 `live_restart_after_gap`。命令行单段实验在超限时返回失败。摄像头仍使用原来的 3 秒窗口。

**补发时的移动信道**　第一次拒收后等 2 ms，再失败就多等 20 ms，最后一次尝试留到首次拒收后约 200 ms。播放中修改链路参数可以提前唤醒补发。静默等待期间接收机仍在移动，信道时钟累加实际发射时长和协议退避时间，空口占用不含退避。M8 用 `retry_of` 指向首个被拒的分组，`backoff_ns` 记录本次补发前的退避。发送字节导出和参考解码只接收一份原始负载。

**如何读结果**　`packet_errors` 统计所有空口拒收，`rf_without_rejections` 表示空口是否全程零拒收，`carrier_recovery` 记录补回量、累计退避 `backoff_ms` 和跨参数变更的恢复事件。`playback_kept_up` 另行检查交付、帧序、时延及音频等条件。参阅[直播短测和五种子对照](docs/data/live-fading/README.md)及[实际窗口和本机声音输出的八组长测](docs/data/live-device/README.md)。

**直播显示复核**　低速莱斯 BPSK 可用 `scripts/verify-live-device.py run` 加 `--profile single-rician-3 --presentmon <控制台程序路径>` 单测。通过进程号和高精度时钟对齐 GPU 提交、DXGI、PresentMon 和桌面读号，分别记录丢弃标志、漏记与遮挡。详见[启动阶段和长缺口的对照实验](docs/data/live-device/presentmon.md)。

`--transfer` 和 `--live` 可加 `fading=rayleigh` 或 `fading=rician rf-mhz=2400 speed-kmh=3 k-db=8`。范围为 100–6000 MHz、0–500 km/h 和 −20–40 dB。K 仅对莱斯有效。

### M9 无线多业务

1. 进入 **无线多业务**，先用默认设置运行。点 **模拟高温** 会给发送传感器加 18 °C。接收端仅依据解调成功的 12 字节读数更新温度与本进程实测工作集。35 °C 为示范告警线。关闭某个业务或信道拒收后，最后一个值及其时间会保留。
2. 设 0.5 MS/s、后台 6000 kbit/s、遥测 10 Hz，分别试先到先发、逐包轮转、遥测与音频优先。每包发送期间其他业务仍产生消息。切换时累计计数沿用，做公平对照应分别重新开始。关闭业务会清空该队列。开启移动衰落后观察 **分组时延**、**移动衰落包络** 和 **信道幅频响应**，区分排队与信道损伤。
3. 可以用本机录像前 4 秒作为循环测试源。FFmpeg 抽取 192×108、10 fps 的 JPEG 帧和 8 kHz 单声道 PCM，音轨不可用会明确退回扫频音。默认使用动态测试图和扫频音。停止后可将最近最多 30 秒已恢复的 PCM 导出为 WAV，块间缺口补静音。完整视频和高清播放请用 **连续音视频**。
4. **选取文件** 用一个 1 字节至 16 MiB 的文件替代持续后台负载。后台速率是提供给队列的应用数据速率。每段只发送一次，整份接收内容逐字节核对成功后才允许保存。测量 JSON、音频和收件均使用 D 盘新文件。选择 **恢复测试源** 还原默认输入。
5. 底部 **M8 记录** 选择标准复现或更高档后开始，结束后按 **M8 复算**。M9 记录的是分组、业务头和选定的 I/Q，能逐包检查收发值与调制判决。M9 不生成连续音视频页的双轨播放器时间轴。包内可能含选取的文件、声音与画面，请保留在本机。轻量模式不写复现实验包。

**统计口径**　M9 在 CPU 上按空口时间调度并按墙钟节拍运行。每个物理帧有 1024 字节业务区，含 24 字节复用头，小分组也占一整帧。遥测、音频、视频、后台的排队上限分别为 12、12、96、160 包，排队有效期分别为 100、120、350、1000 ms。分组已发出后可能在有效期之后才到达，另计入 `late`。时延 P95 统计最近 512 个通过校验的分组从消息产生到发送完成的仿真时间，包括排队，不含电脑处理耗时。空口占用计入训练、前缀和自适应反馈，速率按完整交付的业务字节计算。导出保留累计计数、最近 256 次配置以及每条曲线最近至多 512 点。

### 运行日志与首次拒帧复算

主窗口底部的 **运行日志** 在收发期间也可打开。面板显示本次启动最近 100 条记录，最新一条在上方。点击 **打开日志目录** 查看完整 JSONL。默认在程序旁的 `results/diagnostics`，也可用环境变量 `PSKLAB_LOG_DIR` 指定 D 盘绝对路径。每次启动独立命名，出现首条事件时才建文件。每条记录写入后立即刷新，并打印到标准错误流。无终端时可直接查看面板。写入失败会显示未写入条数。

1. 根据文件或连续收发测量 JSON 的 `run_id` 查找日志中的 `details.run_id`。连续收发切段后各段分别编号。时间为 UTC，`sequence` 从 0 开始，表示通信分组序号，与视频帧号分开计数。
2. 查看 `link.reject` 的 `observed.reason`。依次区分帧头、序号、CRC32、有效长度和结束标志。检查 `link` 内的当帧采样 SNR、回波、采样率、FEC、种子和后端，结合 `revision` 判断中途调参的影响。子载波计数依次对应 BPSK、QPSK、8PSK、16QAM、64QAM、256QAM。
3. 每次传输或每段首次拒帧时，程序在内存中用原分组和当帧参数调用一次 `psk::transmit`。查看紧接着的 `link.replay`。当 `matched=true` 时，两次接收判定、拒收原因、误码数、非零综合征数、位数、样点数和调制分配计数一致。复算不重发、不写接收文件、不更新仪器或交付计数。为控制开销，后续在累计拒帧 2、4、8、16……时抽样，结束记录保留总数。
4. 实时性告警与校验失败分别标注。Qt 普通警告每次启动最多记录 100 条。日志不保存原始分组、录音或输入 URL，不自动上传。强制结束进程可能缺少结束记录。

### 导入日志看接收端现场

在 **运行日志 → 导入日志回放…** 选择一份 `.jsonl`，也可以点 **回放本次日志**。程序优先定位带画面的首次拒帧，停在最接近该事件的采样。点击 **播放采样** 或拖动滑块看接收进度、帧号和相对时间。点击 **片段结果** 可以查看同一段结束时的累计拒帧、预览丢帧和最长提交间隔。命令行入口为 `PSKLab.exe --replay-log "D:\实验\现场.jsonl"`。

连续收发页的 **异常时将接收画面存入日志** 对本机录像默认开启，切换到摄像头或直播时默认关闭。命令行 `--live` 需要同时指定 `preview replay-frames`。开启后从接收预览约每 250 ms 取一张，内存只保留最近 12 张。首次拒帧以及片段异常或告警结束时，把至多 960×540 的 JPEG 嵌入本地日志。画面可能含隐私，分享前请检查。终端和实时文本面板不输出图片数据。

回放使用接收应用已提交的画面采样，无法代表显示器每次刷新，也无法还原被拒收分组中未解码的内容。滑块覆盖所选事件的采样时段。接收进度优先使用媒体时间戳，省资源模式关闭音频时按视频帧号和目标帧率估算。帧间隔过长时回放单次等待最多 60 秒。旧日志、未开启采样、首帧前故障以及普通文件传输只显示已有记录。导入不会打开日志中的媒体路径、访问网络或重新发送。单次最多读取末尾 48 MiB 和最近 2000 条事件。

用至少 7 秒且有动态画面的本机录像执行 `./scripts/verify-replay.ps1 -AppDir build/visual-log -Source 'D:\实验\录像.mp4' -OutputDir .local/replay-check`。脚本在 GPU 和省资源预览中分别等到提交 180 帧，再把采样 SNR 从 37 dB 调至 −8 dB 主动制造拒帧。第二个进程只读日志，验证定位、画面变化、拖动和片段结果，截图保留在新建的实验目录。另可为 `verify-preview.ps1` 加上 `-ReplayFrames` 检查采样开启时的正常预览。

### 系统资源与卡顿定位

在 **连续音视频** 的接收画面右侧选择 **系统资源**。文件、摄像头和直播都会在收发期间自动采样。每个片段单独计时，停止后保留最后一次结果。曲线显示最近 60 秒内的 CPU 和 NVIDIA GPU 负载，橙线标出出现异常的采样窗。悬停表格可查看测量口径，横线表示当前取不到数据。

1. 先看 **提交间隔峰值**、**UI 迟到**、**音频欠载** 和 **预览队列**。目标帧周期的 2.5 倍和 50 ms 取较大值，达到这个间隔计一次长间隔。按应用实际提交或绘制统计，显示器物理呈现仍需单独测量。UI 迟到取 100 ms 界面定时器的延迟峰值，采样等待记录后台任务入队至获得线程的时间。
2. 再看采集回调、编码、压缩排队和主机负载。系统 CPU 取逻辑处理器忙碌比例的均值，应用 CPU 按整机逻辑处理器数归一化。NVML 读取首块 NVIDIA 设备的总体活跃、编解码和显存。Windows 通过[性能计数器](https://learn.microsoft.com/en-us/windows/win32/api/pdh/nf-pdh-pdhaddenglishcounterw)读取逻辑处理器、D 盘及 GPU 引擎，同一物理引擎先合计各进程，再取各显卡同类引擎的最大值。驱动未单列 Compute 或 CUDA 时该项留空。相机像素量只按已知未压缩格式、尺寸和实测帧率估算，实际 USB 传输量可能不同。
3. 真实收发速率由 IPv4 默认接口的[字节计数](https://learn.microsoft.com/en-us/windows/win32/api/netioapi/nf-netioapi-getifentry2)求差，包含其他程序流量，与仿真空口吞吐分开。**探测网关** 默认关闭。开启后约每秒向默认私网网关发一次 ICMP 回显，往返达到 100 ms 标记为慢应答，超时设置为 800 ms。面板显示最近 30 次有效探测的超时比例。切换网关或接口后重新计数。路由器可能禁用或限制回显，超时本身不足以证明互联网丢包。采样不存 IP、SSID 或网卡名称，导入旧记录不会发送探测。
4. **繁忙时降低仪表刷新率** 默认开启。系统 CPU 达到 90%、播放轮询间隔达到 80 ms 或出现采集覆盖、预览丢帧、长间隔、音频欠载时，链路表刷新由每秒 5 次降至 1 次，连续 3 个正常采样窗后恢复。这个选项只影响仪表刷新。自动码率仍按原有链路逻辑独立运行。

轻量诊断的异常日志保留最长提交间隔所在采样窗和最近一次异常。导出测量 JSON 时，每段的 `system_resources` 留下最近 60 个采样窗及整段统计。完整时间轴需在开始前启用 **M8 记录**，摄像头和直播还需勾选原始音视频保存许可。导入后打开 **实验复现 → 系统资源**，拖动进度条或从事件列表选择异常。每段最多标记 300 个异常窗，所有已保存的采样仍可随进度查看。旧包没有这项记录时隐藏该标签。

命令行 `--live` 使用 `preview resources` 开启，追加 `probe-gateway` 可探测私网网关。带预览的 M8 录制自动包含采样。用 `--test-resources-ui` 检查故意延迟的画面回调和队列溢出。使用 `--experiment-sync-check 日志.jsonl 新报告.json 原录像.mp4` 验证本地录像时，请给出录制时的原片，检查会比对大小和 SHA-256。摄像头和直播仍按实验包中的采集记录核验，省略原片参数。

### M8 实验复现

1. 在主窗口底部把 **M8 记录** 从默认的 **轻量诊断** 切到 **标准复现**。设置对下一次文件传输或连续收发片段生效。摄像头和直播另需勾选 **允许 M8 保存摄像头或直播原始音视频**。切换来源会撤销勾选。轻量模式沿用上面的日志策略。
2. 结束收发后，进入 **实验复现 → 最近一次**，也可以用 **导入实验** 打开本地 `.pskexp`，或从有关联实验包的日志进入 **打开 M8**。命令行入口为 `PSKLab.exe --experiment "D:\实验\现场.pskexp"`。导入会核对包结构和 SHA-256，在本机读取随包保存的数据。旧 JSONL 无法补出当时没有录下的样本。
3. 先选择 **收发时刻** 看发送端是否还在前进，再切换 **码流同 PTS** 或 **原片同 PTS** 对比相同媒体进度。右侧保留实际提交的最后一帧，并显示距该次更新多久。拖动时间轴、逐帧、逐包或跳到首次拒收都可以定位故障。接收音轨可在 1 倍速下按需开启。
4. 先点 **原参数** 逐包核对判决、纠错、接收字节与已存 I/Q，再改采样 SNR、回波、时延、调制、纠错或计算后端，使用 **改参复算** 或 **整段复算**。图表展示复算产生的信号，原始画面与时间不变。可导出对照 JSON、分组字节、当前包 I/Q、音频、采集数据和带偏移的时间索引。I/Q 是按已选节点顺序排列的小端 float32 复数，每个样点依次为 I 和 Q，节点长度见对照 JSON。

**记录范围**　标准和完整模式都保留限额内的逐包参数、发送和有效接收负载。标准模式围绕首次拒收保留接收画面、音频及采集数据前后各约 10 秒、所选 I/Q 前后各约 100 ms，无拒收保留末段。完整实验从头记录所选节点。高采样率建议先选择单个节点，24 MS/s 的单路连续复数 float32 每秒约 192 MB。队列、各路缓存和磁盘预算都有限，遇到缺口或截断会提示，模拟传输继续。每段默认 1024 MiB，可设 16–8192 MiB，D 盘预留 1 GiB。

**长时同步**　摄像头和直播需要从头看到尾时，在底部选此模式，再勾选保存许可。默认容量为 6144 MiB。容量内持续记录通信分组、调制前码流参考、实际提交的接收预览和解码 PCM。摄像头还会保存编码前逐帧预览和麦克风采样。全尺寸摄像头像素与 I/Q 只保留首次拒收前后各约 100 ms，无拒收则保留末尾约 100 ms。直播保存最多 1 GiB 的输入转封装，导入后用本地 FFmpeg 提取源画面，无须重新访问直播间。

导入长时日志后点 **打开 M8**，默认选中 **帧与分组联动**。右图定位实际提交帧，左图对齐采集时间戳，分组区选中覆盖视频块末字节的通信分组。摄像头严格匹配同一 PTS，直播转帧率时选取相距不超过 80 ms 的最近源帧并显示其原始 PTS。找不到时显示缺口。勾选接收音轨，以 1 倍速播放。音频设备时钟驱动进度，跳转后从相应 PCM 块内的采样位置继续。复查现场卡顿可切换到 **收发时刻**。

**画面与隐私**　本机录像记录原文件哈希及按目标帧率抽取的原片参考，编码后参考来自调制前码流。长时同步的摄像头和直播源图最多 320×180，接收预览最多 384×216。标准和完整模式的接收预览最多 640×360，直播转封装最多 256 MiB。全分辨率质量评估仍需原片和接收码流。应用提交与屏幕实际扫描分开验收。实验包没有加密，默认保存在程序目录下的 `results/experiments`，可通过 `PSKLAB_EXPERIMENT_DIR` 指定 D 盘目录。请只在本地保管，程序不会自动上传。[硬件实测与复查步骤](docs/M8长时同步验收.md)

命令行在 `--transfer` 或 `--live` 后的选项中加入 `experiment` 或 `experiment-full`。实际摄像头与直播还需 `record-private`，仅统计的 `metrics-only` 与实验包互斥。用 `./scripts/verify-experiment.ps1 -App build/m8/PSKLab.exe -Source 'D:\实验\录像.mp4' -OutputDir .local/m8-check` 复验两个预览模式。使用至少 8 秒的动态录像和全新的输出目录。脚本在已提交 180 帧时主动降至 −8 dB，独立进程再导入复算。省略 `-Source` 可验证普通文件、拒收、损坏包及录制权限。

### 在终端查看事件

在 PowerShell 中可实时读取最新的一份日志。将示例目录改成实际使用的构建目录。

~~~powershell
$latest = Get-ChildItem '.\build\runlog\results\diagnostics\*.jsonl' |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($latest) {
    Get-Content -LiteralPath $latest.FullName -Wait -Encoding utf8 |
        ForEach-Object { $_ | ConvertFrom-Json | Select-Object utc, level, stage, message, details }
}
~~~

### 载波同步与锁相环

顶部 **锁相环** 或 **Ctrl+L** 打开状态和鉴相误差双图。初始为 **理想同步**。在连续音视频页启动收发后，选 **非理想 · 开启恢复**，设频偏 **12000 Hz**、初相 **35°**、包内相跳 **65°**。在自适应 OFDM、8 MS/s、37 dB 下，先看第 9 个符号的误差尖峰，再看第 13 个符号恢复锁定。把相跳改回 0 观察稳定跟踪。选择 **非理想 · 关闭恢复** 可以对照同样的扰动，严重失步会导致拒收，接收文件仍须通过完整性校验。

**环路参数** 提供采样钟偏差、相噪、频漂、Kp 和 Ki。文件、连续流与无线多业务按分组边界更新。通带和误码实验通过左侧 **载波同步** 及 **信道与同步设置** 重算。实验复现页按 **Ctrl+L** 进入所选分组的锁相图。[原理、实测截图、录像和 B 站对照结果](docs/data/carrier-sync/README.md)

**区分衰落与失锁**　在锁相环面板切换 **相对幅度** 和 **鉴相误差**。单载波按判决输入的模长统计，OFDM 按导频相对训练的均方根幅度统计。小于 0.5 的观测单独计数。PSK 的失锁判据结合训练相关性、相位误差和相位观测质量，幅度单独变化不会直接触发失锁。相位观测接近消失或相位突变仍可能失锁。一次失锁可以在包内恢复，拒包数应另看帧校验。

**摄像头失锁恢复**　开启音轨后选择麦克风和 **声音输出**。播放中可切换输出设备，状态表显示实际设备、补交采样帧、重传次数和补回分组。输入强频偏时观察锁相环和拒帧计数，再将频偏调回捕获范围。短时失步优先重传缺失分组，长时间中断可能耗尽播放缓冲。开环没有自动跟踪，需撤掉扰动才能恢复。详见 [内置与 DECXIN 双机实测、声卡测试和复验命令](docs/data/camera-carrier/README.md)。

### 全局信号分析

点击顶部 **信号分析** 或按 **Ctrl+I** 切换仪器。在连续音视频页可启动收发后再打开仪器，自动跟随当前收发，随时切换视图、节点或关闭采样。对短文件提前打开面板可捕获首个通信帧。已完成的通带仿真可查看最近一次运行结果，开启前导同步的运行归入「专业接收机」。

选择本机视频后，从 **原片与接收片** 可以完整播放原片。成功收发后会加入接收片，播放和拖动进度条以原片时间为准。接收片较短时，原片可以播放到结尾。播放索引存放在临时副本，接收 MKV 继续保留原有 CRC 和 SHA-256 核验所对应的字节。

选择时域 I/Q、双边 FFT 频谱、单载波眼图、判决星座或判决 EVM。OFDM 的时域波形叠加了多个子载波，眼图视图会提示改看均衡前后星座、数据子载波 SNR、RMS EVM 或实际调制阶数。

### 怎样读星座图

按 **Ctrl+I → 判决星座 → 冻结快照**，切换节点时就能比较同一帧。实心点是该节点实际样点，橙色空心圈是发送映射表中的全部标称位置。短报文可能只用到其中一部分。I、Q 两轴每单位长度相同，滚轮同时缩放两轴，双击复位。

- **单载波**　在通带页的「星座与同步」切换眼图节点，两图共用同一阶段与抽样时刻。发送成形和接收滤波用标称时钟，载波校正前用接收机恢复的时钟，判决输入取送入判决器的复数。连续随机码的星座显示当前帧，眼图可保留多帧余辉。
- **OFDM**　均衡前显示数据子载波 FFT 输出。均衡后可与标称点比较。自适应模式按子载波分色，可单选一种调制。比如 [这个实测快照](docs/figures/constellation-probe.png) 的 12 个 OFDM 符号中，每个都有 11 个 8PSK 和 25 个 16QAM 数据子载波，合计 132 + 300 = 432 个点。8PSK 的 (0.924, 0.383) 与 16QAM 的 (0.949, 0.316) 很接近，叠加时可能看成一簇。
- **逐点复核**　悬停可读符号序号、子载波 k、I/Q。判决端还显示同位置发送符号和误差向量长度。原始 EVM 为 100 × √(Σ|r−s|² / Σ|s|²) %，r 是判决输入，s 是实际发送符号。通带拟合 EVM 用公共复增益 g 乘 s 作参考，可能掩盖整组旋转。结合误码和锁相状态判断同步。

页顶 EVM 统计当前快照全部判决点，误码统计整帧。图内原始 EVM 只统计所选阶数的判决输入。导出 JSON 中，观测曲线的 `view.traces[].decision_indices` 是原始 `decisions` 数组下标。`role=nominal` 的曲线只含标称点。单载波快照最多 512 个判决点，OFDM 最多 12 个数据符号，校正前只显示波形窗口覆盖的抽样时刻。

### 矢量诊断与事件回放

按 **Ctrl+I → 矢量诊断**，或单击判决星座里的实测点。左侧选点后仪器冻结，右侧显示同一时刻的眼图、局部频谱、锁相状态。用 **继续采样** 返回实时状态，业务收发始终独立运行。通带、误码扫描、文件、录像、网络直播、摄像头与无线多业务共用这套测量。M8 导入已有实验后，在「分组与媒体」的图表选择器里选择矢量诊断。

1. 先看 **星座与判决域**。橙圈标出全部理想位置，白线从发送点连到判决输入，红点表示实际判决字出错。自适应 OFDM 依据每个子载波的真实阶数判决，虚线只画当前点所在阶数的边界，其他阶数用紫色。切换 **概率密度** 可查看格内计数的对数着色。**余辉** 最多叠加 12 次兼容快照。统计值只算当前快照和当前筛选条件。
2. 选 **真实 IQ 轨迹** 检查采样顺序。单载波取抽样时刻前后各 6 T 范围内的连续原样点，缺少的两端截断。OFDM 取所选符号去掉循环前缀的 64 个时域采样，所有子载波共用这个窗口。可换成发送成形、信道输出、校正前或接收采样。实通带只有实部的节点会落在 I 轴上。轨迹不以判决点插值，黄色圈标记邻近采样，眼图中心则使用接收机实际的定时和旋转校正。
3. **峰值、最小裕量、下个误判** 分别定位三个不同的问题。裕量是到发送符号判决域最近边界的带符号距离，负值表示越界。可检查幅度差、相位差、逐点 EVM 及各自的直方图。收发比特表显示映射字与硬判决字，位置按编码后比特流计算。自适应 OFDM 含扰码，末尾填充单独标明。出现误判后纠错仍可能恢复完整负载。
4. 单载波可切换 I/Q 眼图。OFDM 右上显示同一符号各数据子载波的 EVM，左侧 **时频 EVM** 横轴为符号、纵轴为子载波，留空直流与导频。单击格子、频谱中的数据子载波或锁相曲线可改变选点。理想同步显示旁路，开环显示观测，闭环显示跟踪状态与失锁区间。局部 FFT 用矩形窗，按需补零到 2 的幂，幅度除以实际样点数，绘图取相对窗内峰值的 0 至 −70 dB。补零只用于计算频谱。
5. 仪器可按 EVM 超限、误判、失锁或分组拒收触发。保留最多前 4 次、触发当次和后 3 次快照。**定位触发 → 送入 M8 → 仪器快照** 可拖动或逐快照回看。手动送入时保留当前选点。这里是内存快照，每步 0.5 秒，无媒体轨。仪器刷新约 4 Hz，短事件可能只发生在两次快照之间。
6. 需要逐包检查时，先在底部 **M8 记录** 选标准复现、长时同步或完整实验，指定触发条件和 I/Q 节点。逐包计算全包 RMS EVM，分别记录各类首发位置，按首次命中保留原始窗口。标准和长时同步的 I/Q 窗口为前后各 100 ms，受起止时间、队列和容量限制。导入实验后点事件会恢复原参数并定位到分组内的相应判决窗口。可用时间轴对照已记录的媒体。未留存 I/Q 时界面明确标示为分组复算。

令发送符号为 $s_i$，判决输入为 $r_i$，参考幅度 $A=\sqrt{\sum |s_i|^2/N}$。逐点 EVM 为 $100|r_i-s_i|/A$，带符号幅差为 $100(|r_i|-|s_i|)/A$，相差为 $\arg(r_i s_i^*)$ 的主值，零幅度不计入角度。RMS 对逐点数值平方求平均后开根号。当前窗口的标称 EVM、通带页拟合公共增益后的 EVM 和 M8 录制整包 EVM 各有独立标识。

导出 JSON 的 `view.vector.linked` 保存游标、节点名、起始采样号、连续 I/Q、局部 FFT 以及可用的眼图中心和环路读数。`decision` 是当前窗口下标，`absolute_decision` 是分组内从零算起的判决序号。用 `python -B scripts/verify-signal.py vector <快照.json>` 独立核对。命令行 `--transfer` 和 `--live ... preview` 支持 `vector instrument=<快照.json>`，加 `experiment vector-trigger=15` 启用任一异常触发，15 为整包 EVM 百分比阈值，单项可用 `wrong`、`loss` 或 `reject`。`--experiment-vector-check <记录.pskexp> <新报告.json>` 验证事件定位和首个触发包的原始 IQ。参见[实测与复核方法](docs/data/vector-analysis/README.md)。

### 实时眼图与判决测量

在 **信号分析 → 眼图** 选择 **判决输入**，默认并排显示载波校正前和判决端，横轴以接收机实际抽样时刻为零。通带、误码扫描、文件、连续音视频、摄像头、实时流和无线多业务共用测量代码。分组业务需选择单载波 PSK。M8 的 **同步前后眼图** 可按回放进度检查每个分组，**眼图与 EVM** 将判决端眼图与误差并列。

1. 在 **通带链路 → 星座与同步** 用默认 BPSK、3199、8 kHz 做对照。关闭白噪声，把初相改为 90°，启用闭环恢复。信号主要落在 Q 路，校正前的 I 路近乎为零。接收机按估计相位旋转后，I 路眼高约为 2.008，16 位全部恢复。开环时不施加环路校正。
2. 勾选 **连续随机码**，程序约每 250 ms 发一帧 48 个随机码元，逐帧改变比特和噪声种子。调整带宽、噪声和同步参数，观察眼图开合。取消后回到学号帧。学号帧和每个 BER 扫描点单独测量。
3. 选择 **发送成形** 或 **接收滤波 · 标称时钟** 观察定时恢复之前的波形。**定时后 · 载波校正前** 与判决端使用同一组恢复时刻，保留校正前的幅度和相位。分组接收机在判决前还会消除训练估计的复增益，左右幅度刻度可能不同。
4. 选择 **余辉累积** 最多保留最近 1024 个中心，亮度代表该位置经过的轨迹数。切换业务、节点、分量、链路参数或采集会话会重新统计。**清除余辉** 只保留当前快照。每次最多保留 512 个判决，常规节点最多 2048 个原始样点。长通带序列的发送成形、信道和接收低通节点按每符号样点数扩展，覆盖末尾可见判决。实际进入统计的中心数和完整轨迹数显示在图上。

橙点是所选节点的中心值。通带链路用接收低通复样点和判决时使用的 NCO 旋转因子。分组单载波另保存粗频偏校正前的匹配滤波输出，并记录导频和数据处的定时、残余相位及增益校正。码元之间按相邻接收时刻与短弧相位插值，发送参考只用于测量分组和判决裕量。2 点/T 的单载波可用 16 倍窗化 sinc 插值显示为 32 点/T，取消重建可查定时网格上的 5 个点。插值保留原网格与判决值，不提高实际采样率。眼宽及过零时刻属于波形估计。

| 指标 | 计算和解释 |
| --- | --- |
| 极性眼高 | 按发送 I 或 Q 正负分组，正组最小中心值减负组最大中心值。含帧边缘有效中心，轨迹只画完整的两码元窗口。BPSK 的 Q 路无两组参考，8PSK 只度量中央开口。 |
| 零门限裕量与眼宽 | 以发送分量符号乘实测分量，取最小值。围绕中心向两侧找所有完整轨迹仍在正确半轴上的公共区间，过零点用相邻值线性插值。中心裕量非正时眼宽为零。 |
| 最佳偏移 | 在 ±0.5 T 内按显示时间网格寻找最差零门限裕量最大的正开口，平局优先靠近当前时刻。仅提供测量建议，不改变判决时钟。 |
| 交叉与 RMS 抖动 | 在右半窗统计单次过零且两端异号的边沿。交叉为过零时刻平均值，抖动为相对平均值的总体标准差，包含数据相关展宽。闭眼时不估计，少于两次有效过零不报抖动。 |
| PSK 判决裕量 | 令 z 为实际判决样点乘发送单位符号的共轭。对 M-PSK 取所有中心中 Re(z) sin(π/M) − abs(Im(z)) cos(π/M) 的最小值，负值表示有样点越过正确判决扇区边界。 |

时间指标以码元周期 T 为单位。缺少必要的极性、完整窗口或过零数据时显示「—」，JSON 写入 null。导出的 `view.centers` 与 `view.traces` 带采集编号，可复核余辉历史。原始 I/Q 和逐点判决属于最新一次快照。左右测量分别见 `view.before_carrier.measurements` 和 `view.measurements`。

滚轮缩放坐标，双击图或点击 **复位尺度**。**冻结快照** 暂停取样，仍可切换当前快照的视图和节点。继续采样可以跟随运行中的业务。面板关闭期间停止取样，各业务留存最近一次采样。**导出 JSON** 保存帧序号、UTC 时刻、业务、节点、采样率、逐点 I/Q、判决、子载波参数和当前图的坐标数据。连续流序号是分帧链路的通信序号。 [全局仪器验收](docs/实验报告.md#130-全局信号分析)

通带、同步与 BER 数据可导出 CSV。连续流 JSON 记录采集、编码、解码和 Qt 绘制帧数、通信延迟、CRC/BER、收发 SHA-256、净空口与墙钟吞吐、工作集及显存峰值。双轨模式另记 PCM 解码与播放采样帧数、时间戳缺口、音频欠载、声音和画面时间偏差。时域使用毫秒，频域使用 Hz，滤波器相位使用角度。

实时流地址支持 FFmpeg 可读取的 HTTP(S)、RTSP、RTMP、SRT 和 UDP 源。双轨模式要求输入含音轨，通过硬件 HEVC／AV1 和 96 kbit/s Opus 发送。接收 PCM 由系统默认 48 kHz 双声道音频设备播放。摄像头与麦克风使用 Qt Multimedia，启动采集时按操作系统权限处理。

自适应 OFDM 对交织后的位序列加扰，用四个训练符号以及导频误差估计逐载波选阶。接收端先解扰再执行原有纠错与 CRC 检查。流报告中的 `tone_counts` 依次记录 BPSK、QPSK、8PSK、16QAM、64QAM、256QAM 的分配次数。信号仪器的子载波 SNR 表示选阶余量扣除之前的有效信噪比。

连续收发默认勾选 **自动码率**，输入的码率作为上限。程序按通过校验的数据和实测空口时间估算净速率，给视频突发、容器和 Opus 音轨留出余量。发送缓冲持续积压时会降码率，排空并保存当前 MKV，再自动接续。切换到容量更高的链路并确认队列稳定后，码率可回升到设定上限。取消勾选可直接指定手动码率，两种模式都支持在运行中切换。本机文件从原片时间轴接续，摄像头和实时流会短暂重新连接。

## 在 D 盘构建

需要 CMake 3.24+、Ninja、Visual Studio 2022 x64 工具链和 Qt 6.12 MSVC x64。Qt Graphs Widgets 与 Qt Multimedia Widgets 启用其对应视图。CUDA 版本使用本机 CUDA 12.4 和 cuFFT，默认以 RTX 4060 的 SM 8.9 为目标之一。Windows 需具备 x64 MSVC 运行库。

```powershell
.\build.ps1 -Deploy
```

`-Package` 生成 `build/release/PSKLab-1.3.1-Windows-x64.zip`。解压后直接运行 `PSKLab.exe`，或从包内运行 `Install.ps1 -Destination 'D:\PSKLab\1.3.1'` 安装到 D 盘。启用硬件视频实验时，准备可由 `PATH` 找到的 FFmpeg 8.1 或兼容版本、FFprobe，以及支持所选编解码的 NVIDIA GPU 与驱动。双轨模式需要 FFmpeg 的 `libopus` 编码器。

交付使用 `-BuildDir build/av-stability -Package -PackageLabel M7-AV`，生成 `build/av-stability/PSKLab-1.3.1-M7-AV-Windows-x64.zip`。ZIP 中文路径采用 UTF-8，包内包含测量工具和实验记录。

脚本默认查找 `D:\Qt\6.12*\msvc2022_64`，可用 `-QtRoot` 指定其他已安装位置。`-BuildDir` 使用 D 盘绝对路径或工作区相对路径。含中文的构建路径使用 D 盘的 ASCII 目录联接访问原工程。若 CMake 缓存来自不同的源码路径，使用新的构建目录。

已安装 CUDA 的环境可用 `-CudaCompiler (Get-Command nvcc.exe).Source` 指定 `nvcc`。本机新构建目录的自动探测在 MSVC CUDA 探测中遇到 `C1902`，显式指定后使用 Release 配置验证。

```powershell
.\build.ps1 -CpuOnly -BuildDir build/cpu -Deploy
.\build.ps1 -CoreOnly -CpuOnly -BuildDir build/cpu-core-release
```

### 从 VS Code 运行

在 VS Code 安装微软 C/C++ 和 CMake Tools。编辑 `cuda_backend.cu` 时还可安装 NVIDIA Nsight Visual Studio Code Edition。先按上文构建，再对已有的 Qt + MSVC + Ninja 构建目录执行一次配置。举例使用默认的 `build/release`。

```powershell
.\scripts\vscode.ps1 -BuildDir build/release
```

重新打开工程根目录或 `src`，按 `Ctrl+Shift+B` 构建全部目标，按 `F5` 启动 MSVC 调试，按 `Ctrl+F5` 直接运行。「任务 → 运行测试任务」运行 CTest。要用源码断点，请传入带 PDB 的 `RelWithDebInfo` 构建目录。此处的 F5 调试针对主机 C++，不包含 GPU 内核断点。

脚本读取 CMake 缓存和编译参数，在两个目录的 `.vscode` 中分别生成本机配置。已存在的非生成配置会保留。编译器沿用 D 盘英文目录联接，IntelliSense 也会识别原中文路径。切换 Qt、编译器或构建目录后重新执行配置。

#### 用 VS Code 断在 GPU 内核中

Windows 窗口调试 Qt 和主机 C++。设备调试窗口通过 WSL 2 和 NVIDIA Nsight 启动 Linux 版 `psklab_check --cuda-debug`，直接编译同一份 `psk_core` 和 `src/cuda_backend.cu`。它运行一次可复现的 BPSK 收发，不会附加到正在运行的 Windows GUI。

1. 使用装在 D 盘的专用 WSL 2 发行版，按 [NVIDIA 的 WSL 2 调试说明](https://docs.nvidia.com/nsight-visual-studio-code-edition/latest/install-setup/) 确认 GPU 可用于调试。Windows 端安装 VS Code 的 WSL 扩展，WSL 端安装 NVIDIA Nsight Visual Studio Code Edition 和 Microsoft C/C++。本机项目扩展目录为 `.local/vscode/extensions`。
2. WSL 需要 CMake 3.24 以上、Ninja、G++、CUDA Toolkit（含 nvcc 和 cuFFT 开发库）、CUDA-GDB 和可从 PATH 运行的 nvdisasm。本机用 Ubuntu 22.04、CUDA 12.4 编译，CUDA-GDB 和 nvdisasm 用 13.1。脚本要求此专用发行版的用户能执行 `mount --bind`。在项目根目录执行

   ```powershell
   .\scripts\vscode-cuda.ps1 -Distro PSKLab-CUDA -Debugger /usr/local/cuda-13.1/bin/cuda-gdb -Open
   ```

   默认使用 `D:\Microsoft VS Code\Code.exe`，可用 `-Code` 指定其他 D 盘位置。脚本把当前源码映射到 WSL 的英文路径，让 CUDA-GDB 找到正确行号。Linux 编辑器配置保存在 `.local/vscode/wsl`，构建在 `build/nsight`。WSL 关机后用同一命令重新打开即可恢复映射。
3. 打开 `src/cuda_backend.cu`，在 `firKernel` 的 `output[i] = sum;` 处按 F9。选择 **PSKLab CUDA kernels (WSL 2)**，按 F5。展开 Local、CUDA Built-ins，或在 Watch 添加 `blockIdx.x`、`threadIdx.x`、`i`、`count`、`tapCount` 和 `sum.x`。F10 单步执行写回。
4. 同一行可能被多个线程束、三次 FIR 计算先后命中。例如再次停在这一行时，`i` 可能已经由 0 变为 32。要直接看最终结果，可在 Breakpoints 面板临时取消勾选该断点，再按 F5。运行结束后重新勾选即可。

调试例使用可见设备 0、默认 BCD 3199、8 kHz、128 阶因果 FIR 和固定种子的信道。第一段卷积的输入长度为 640，抽头数为 129，故有 768 个输出点。线程 0 只做一次乘法，`sum.x = taps[0] * signal[0].x`。程序检查七个节点的长度 `640 → 768 → 768 → 768 → 896 → 896 → 1024`、CPU/GPU 逐点最大误差低于 `1e-9` 和 16 位恢复结果。没有可用 CUDA 设备时命令明确失败。调试构建使用 `-g -G`，耗时不用于性能验收。

#### Windows 调试输出中的“库没有注册”

启动时若看到 `OLEAUT32.dll`、`ups.cpp` 和 `0x8002801D`，先看实际调用结果和进程退出状态。该码表示 [COM 类型库未注册](https://learn.microsoft.com/en-us/windows/win32/com/com-error-codes-2)。本机在纯 Win32 程序创建 `CUIAutomation` 和查询窗口时也观察到了该输出。程序成功获得窗口名称，PSK Lab 的窗口和按钮也能被辅助功能接口读取。该现象可在没有 Qt 和 CUDA 的进程中复现。

若窗口无法打开、辅助功能调用失败或出现未处理异常，请保留失败接口的 HRESULT 和调用栈，按失败位置继续定位。单凭调试输出不能确定缺失的具体类型库，不应据此批量注册 DLL、覆盖 Office 注册项或关闭辅助功能。

## 验证

```powershell
ctest --test-dir build/release --output-on-failure
.\build\release\psklab_check.exe
.\build\release\psklab_check.exe --sweep
.\build\release\psklab_check.exe --benchmark
.\build\release\psklab_check.exe --compare
.\scripts\verify-lab.ps1 -Files -Video -Offscreen -OutputDir .local/verify-short
.\scripts\verify-lab.ps1 -Sustained -Offscreen -OutputDir .local/verify-sustained
.\scripts\verify-lab.ps1 -Camera -CameraName 'Integrated Camera' -OutputDir .local/verify-camera
.\scripts\verify-lab.ps1 -CameraPresets -CameraName 'Integrated Camera' -OutputDir .local/verify-camera-presets
```

验证脚本使用 PowerShell 7。`-Sustained` 运行 720p60 五分钟和 4K120 两分钟，并逐项校验 MKV 的编码、尺寸、包数与落盘 SHA-256。`-Offscreen` 使用 Qt 离屏绘制，结果 JSON 的 `qt_platform` 标明环境。原生预览应在可见的 Windows 桌面运行。`-Camera` 先导出 Qt 能见到的设备与格式，再测指定设备。实测数据、验收条件与未通过项见 [节点验收与实验记录](docs/实验报告.md)。理论、波形与扩展现象见 [课程设计报告（含预览复测）](docs/PSK_Lab_课程设计报告_预览复测版.docx)。

`-CameraPresets` 对指定设备顺序测试五个档位，每档默认 310 秒。使用固定 QPSK-OFDM 和 GPU 接收预览，记录实际采集尺寸、接收文件尺寸、预览尺寸、帧数及链路完整性。验收后保留测量报告与 FFprobe 结果，清理该轮生成的接收视频。可用 `-CameraName` 指定 USB 摄像头在 Qt 枚举中的设备名。补测时可加 `-CameraPreset 360p30` 并指定新输出目录。实际协商的收发链路通过时记录 PipelinePassed，原预设的尺寸和实测速率也符合时才记 TargetMet。降档记作 fallback，脚本返回未通过。五分钟长测同时要求墙钟时长和媒体时长均不少于 300 秒。

1.2.1 为高于 60 fps 的纯视频文件采用 1 倍输入节拍和较小的 NVENC 码率缓冲，并通过有界的 Windows 编码器输出管道应对短时通信积压。压缩发送队列的保护阈值为 512 KiB。JSON 中 `compressed_queue_peak_bytes` 记录该队列峰值，`compressed_in_flight_peak_bytes` 还包含已提交给通信线程的帧。 [4K120 回归记录](docs/实验报告.md#121-纯视频-4k120-回归)

### 仪器回归与长测

```powershell
$appDir = 'build/av-stability'
.\build.ps1 -BuildDir $appDir -Deploy -CudaCompiler (Get-Command nvcc.exe).Source
.\scripts\verify-signal.ps1 -Coverage -AppDir $appDir -OutputDir .local/verify-signal-coverage
.\scripts\verify-signal.ps1 -Sustained -AppDir $appDir -OutputDir .local/verify-signal-sustained
```

回归脚本独立复算 FFT、EVM、眼图中心、眼高和判决裕量。`-Coverage` 还验证单载波文件及带 90° 初相和 1700 Hz 频偏的连续视频。长测逐档用同一源片运行两次，依次关闭和打开仪器，开启时让独立面板实时绘制信道 FFT。默认档位为 720p60 五分钟、4K120 两分钟，判据与原视频实验一致。另记仪器采样和绘图更新次数，输出在各自的 `video-summary.csv` 与快照 JSON。用 `-Preset 720p60` 或 `-Preset 2160p120` 可只复测一档。用 `-FixtureDir` 指向前次输出目录，可沿用同一批源片。

在 `--transfer` 或 `--live ... preview` 中追加 `single eye instrument=<快照.json>` 导出同步前后眼图。`PSKLab.exe --experiment-eye-check <已有实验.pskexp>` 从原记录取首、中、尾分组，分别按理想 BPSK、开环 QPSK、闭环 8PSK 改参复算并核对 I/Q 眼图，最后恢复原参数。该检查不导出录像画面。

也可在 `--live ... preview` 后附加 `instrument=<快照.json>`，或在 `--transfer <输入> <输出> <编码> <高度> <帧率> <秒数>` 后附加同一选项。采样文件和接收文件使用不同路径。命令行的 `psk=2`、`psk=4`、`psk=8` 可用于单载波或固定 OFDM 的 BPSK、QPSK、8PSK 对照。脚本需要 PowerShell 7、Python 3.11+、FFmpeg 和 FFprobe。通过 `-AppDir` 可核验解包或安装版，通过 `-Python` 可指定解释器。

### 双轨音视频

```powershell
$appDir = 'build/av-stability'
.\scripts\verify-av.ps1 -Short -Instrument -AppDir $appDir -OutputDir .local/verify-av-short
.\scripts\verify-av.ps1 -PairedShort -AppDir $appDir -OutputDir .local/verify-av-paired
.\scripts\verify-av.ps1 -Sustained -Instrument -AppDir $appDir -OutputDir .local/verify-av-sustained
.\scripts\verify-av.ps1 -LiveFixture -AppDir $appDir -OutputDir .local/verify-av-live
.\scripts\verify-av.ps1 -HttpBurst -AppDir $appDir -OutputDir .local/verify-av-http
```

脚本需要 PowerShell 7、Python 3.11+、FFmpeg 和 FFprobe。可用 `-Python` 指定解释器。合成源同时产生闪光和音脉冲。脚本用 FFprobe 核对双轨和包数，独立解码接收 MKV 的音轨并与实际交给接收端播放时钟的 PCM 比较。输出含每帧时序 CSV、收发 JSON、独立核验 JSON 和汇总 CSV。`-LiveFixture` 使用本机 UDP 回环发送带 SMPTE 302M PCM 音轨的 MPEG-TS，独立核对恢复流的首尾时间戳和完整帧数。默认测 8 秒，用 `-LiveSeconds 4` 可复查短段边界。

`-HttpBurst` 通过本机 HTTP-FLV 一次推送开头 4 秒，随后按实时节拍发送。它在 Windows 桌面以 4K120 档运行 GPU 接收预览，核对帧序、丢帧、PCM 连续性和音画同步。

可用 `PSKLab.exe --live-controls-ui <D盘输出目录> <带音轨的源视频>` 核对运行中的参数切换。该用例在 Windows 桌面切换三段视频，并记录帧级链路参数、文件时间位置和实际接收设置。

用 `PSKLab.exe --auto-bitrate-ui <D盘输出目录> <带音轨的源视频> [秒数]` 验证 8000 kbit/s 在单载波 BPSK、24 MS/s 下自动降码率，提升到 32 MS/s 后回升，再切回手动。默认运行 18 秒，源视频需至少达到测试时长。`auto-bitrate.json` 中每段的 `requested_video_kbps` 是实际编码目标，`video_bitrate_change` 记录触发原因、实测空口净速率和触发时的压缩积压。

`-PairedShort` 默认交替开关顺序，使用同一 360p30 合成文件做三轮对照。`-Sustained -Instrument` 默认验证 720p60 五分钟及 4K120 两分钟的双轨文件。文件工况要求帧数、PCM 采样帧数精确达到目标时长，零通信错帧、零预览丢帧、零欠载和零补静音，MKV 与 PCM 的 SHA-256 一致。通信和软件音画偏差的 P95 上限分别为 250 ms 和 80 ms。使用 `-SourceFile` 可给短配对或指定单档的长测复用同一测试源，汇总记录输入的 SHA-256。 [复现与实测](docs/实验报告.md#131-双轨连续性复验)

默认用 Qt 离屏预览和按实际时间消耗 PCM 的软件时钟测量。用 `-DeviceAudio` 在可见的 Windows 桌面测试默认音频设备。若仅需检查摄像头及麦克风的 Qt 枚举结果，传入 `--list-cameras <输出.json>`。启动实体采集前请在界面选定设备。实测条件与待验项见 [节点验收与实测](docs/实验报告.md)。

摄像头双轨合成回归分别用 CPU-only 和 CUDA 构建测空编解码缓存冷启动与 120 秒变帧率。使用 Python 3.11+、Qt `bin` 目录和带 NVENC、`hevc_cuvid`、`av1_cuvid` 的 FFmpeg。结果保存逐帧 PTS、队列和管道时序、CRC/SHA 与独立解码判定。合成媒体核验完成后清理。 [复现实验](docs/实验报告.md#摄像头双轨连续性复验)

```powershell
python .\scripts\verify-camera-pipeline.py --cpu-app build/microphone-capture-cpu/PSKLab.exe `
    --cuda-app build/microphone-capture-cuda/PSKLab.exe --qt-bin 'D:\Qt\6.12.1\msvc2022_64\bin' `
    --output .local/verify-camera-pipeline
```

`PacketP95Ms` 统计压缩发送队列到校验交付的通信帧延迟。`PresentationOffsetP95Ms` 统计 Qt 绘制时刻减媒体 PTS，含会话启动及接收预缓冲。物理端到端延迟需用同一外部时钟采样源事件与屏幕、扬声器输出。 [延迟与音画同步测量](docs/实验报告.md#延迟与音画同步测量)

### 全分辨率接收预览

Windows 上的「自动」预览会为本机文件、摄像头和 B 站直播优先使用 GPU 全分辨率。恢复的 HEVC 或 AV1 经 NVDEC 输出完整 NV12 有效画面，D3D11 将原尺寸纹理缩放到当前视口。「省资源（480×270）」由 NVDEC 直接缩放，再将小帧送到 Qt 绘制。报告的 `preview_decoder` 和 `preview_renderer` 记录尺寸、格式、拷贝方式和提交帧数。 [冷启动窗口复测](docs/实验报告.md#真实录像的可见窗口冷启动复测)

摄像头会优先匹配所选清晰度。编码高度和帧率受实际选用的摄像头格式限制，测量表同时显示采集、编码和接收预览的尺寸。首次出帧前发生摄像头启动错误时，程序会按原采集格式重试一次。

B 站直播间链接会在每次开始收发时解析当前公开流，测量报告保存直播间编号和协议。HTTP-FLV 和 HLS 按输入媒体时钟向编码端交付音视频，控制开流积压对接收播放队列的冲击。

以下命令使用 PowerShell 7、Python 3.11+、NumPy 和带 NVENC/NVDEC 的 FFmpeg。测试源包含逐帧编号、条纹、细节、色阶、运动区域和配对音脉冲。两个 120 秒实验使用同一源片。为每次运行选择新的输出目录。

```powershell
$python = 'D:\python3.11.9\python.exe'
& $python .\scripts\verify-preview.py fixture .local/task12/source-2160p120.mov
& $python .\scripts\verify-preview.py fixture .local/task12/source-720p60.mov --width 1280 --height 720 --fps 60 --seconds 12
foreach ($state in 'off', 'on') {
    .\scripts\verify-preview.ps1 -AppDir build/task12-cuda -Python $python `
        -Source .local/task12/source-2160p120.mov -OutputDir ".local/task12/retest-4k-$state" -Instrument:($state -eq 'on')
}
.\scripts\verify-preview.ps1 -AppDir build/task12-cuda -Python $python -Preset 720p60 -Seconds 12 `
    -Source .local/task12/source-720p60.mov -OutputDir .local/task12/retest-720p -Instrument
```

脚本默认使用 2560×1440 D3D11 离屏目标和接收 PCM 软件时钟。`gpu-frames.csv.decode.csv` 记录每个 NVDEC 映射与纹理移交，`gpu-frames.csv` 记录 GPU 缩放及应用提交。`-Desktop` 记录实际桌面编号和 DXGI 翻转统计。桌面采样读不出编号的刷新需要匹配该帧的实际呈现 ID，原始读号与复核结果均保存在 `evidence.json`。`-PresentMon` 补采独立 CSV，可用 `-RequirePresentMon` 将 CSV 列为通过条件。现场步骤、目标采样范围及结果见 [任务 12 验收](docs/实验报告.md#任务-12-4k120-全分辨率解码与-2k-高刷显示)。

### 麦克风采集连续性

麦克风输入在独立线程读取 Qt 环形缓冲，按连续采样帧计数对齐暖机后的摄像头窗口。双轨报告中的 `audio.capture_input` 记录输入缓冲实际容量、峰值、读通知及读取间隔、读入帧数和设备错误。`audio.capture_fifo` 记录应用采集队列的峰值、入队、出队和编码器接收帧数。播放端的 `audio.pcm_queue_peak_frames` 和 `audio.underruns` 仍按原口径记录。 [麦克风软件复验](docs/实验报告.md#真实麦克风采集溢出修复与复验)

用无设备的有限环形缓冲模型重放 605.411／1093.938 ms 的输入读取停顿和不规则音频周期。两种通信后端均跑空编解码缓存的 8 秒冷启动和 120 秒长测。输出保留二进制哈希、逐帧 PTS、采集与播放水位、通信指标和独立核验。

```powershell
.\build.ps1 -CpuOnly -BuildDir build/microphone-capture-cpu -Deploy
.\build.ps1 -BuildDir build/microphone-capture-cuda -Deploy -CudaCompiler (Get-Command nvcc.exe).Source
python .\scripts\verify-camera-pipeline.py --microphone-stress `
    --cpu-app build/microphone-capture-cpu/PSKLab.exe --cuda-app build/microphone-capture-cuda/PSKLab.exe `
    --qt-bin 'D:\Qt\6.12.1\msvc2022_64\bin' --output .local/verify-microphone-capture
```

### M7 启动与显示复测

```powershell
.\scripts\verify-m7.ps1 -Startup -Source .local/startup-source.mp4 -OutputDir .local/verify-m7-startup
.\scripts\verify-m7.ps1 -Display -Preset 2160p120 -OutputDir .local/verify-m7-display
.\scripts\verify-m7.ps1 -Display -Preset 2160p120 -MonitorTiming -OutputDir .local/verify-m7-timing
.\build\release\psklab_display_probe.exe refresh .local/primary-refresh.csv 15
```

`-Startup` 使用预先准备的 360p30 HEVC 源片连续启动两个新进程，记录每次开机时长、进程耗时及编解码缓存文件数。测空缓存首跑时通过 `-AppDir` 指定刚解包或安装的目录，并在运行其他视频实验前启动。测系统开机首跑时先准备源片，重启后优先运行此命令。

`-Display` 使用 DXGI 桌面采样验证主屏可见预览的帧号、速率与缺帧。`-MonitorTiming` 记录长测期间的主屏垂直消隐与 Qt 绘制数据。运行显示实验时保持预览可见，并指定新的 `-OutputDir`。`refresh` 子命令单独采样主屏垂直消隐，可直接运行 M7 ZIP 内的 `psklab_display_probe.exe`。

现场摄像头加麦克风仍待人工。dot 审核软件证据后，在直接登录的 Windows 桌面和 PowerShell 7 安排一次摄像头单项复验。准备好图卡和低音量耳机后，用户输入 `CAPTURE` 开始。指标通过且确认看见图卡移动、听到拍手后输入 `BOTH`。 [本机验收清单](docs/实机验收清单.md)

```powershell
.\scripts\verify-hardware.ps1 -Mode Retest -RetestItem Camera -AppDir build/microphone-capture-cuda -RunId 20261211T033953Z-0d0e84817fe2
```

HDR 桌面已观测全部 720 个编号。真人语音、UDP、Word 原生 PDF、Windows 重启和软件 4K120 引用已有通过证据。声学回环为独立可选诊断。 [实验报告](docs/实验报告.md#m5-m7-实机补验与交付)

### 手动麦克风语音传输

在 Windows 上用 Qt Multimedia 构建 `psklab_manual_voice.exe`，并将带 `libopus` 的 FFmpeg 加入 `PATH`。在项目根目录用 PowerShell 运行以下命令。设备预检读取 Realtek 输入设备、格式和系统权限，同时用合成静音核查 Opus 管道。合成自测使用五秒 PCM 经过完整通信链路。这两项均无需启动麦克风。

```powershell
.\build.ps1 -CpuOnly -BuildDir build/manual-voice -Deploy
New-Item -ItemType Directory -Force -Path .local/manual-voice | Out-Null
.\build\manual-voice\psklab_manual_voice.exe --preflight .local\manual-voice\preflight.json
.\build\manual-voice\psklab_manual_voice.exe --self-test .local\manual-voice\self-test.json
```

准备好后，在前台终端手动运行下面一行。看到 3、2、1 和「开始」后，读「数字通信系统语音测试，一二三四五」。采集到五秒自动停止。需要试听时，在命令末尾加 `--listen`，结果保存后按 Y 播放一次。

```powershell
.\build\manual-voice\psklab_manual_voice.exe --record .local\manual-voice\manual-voice.json
```

采集使用单一 Realtek 设备，优先选 48 kHz 单声道 16 位 PCM，也支持同采样率的双声道。本机仅保存指标 JSON，PCM、Opus 和恢复 PCM 通过内存及本机管道流转。JSON 包含有效 PCM 帧数、RMS、峰值、静音和削波比例。静音比例按低于 −50 dBFS 的 20 ms 窗口计算，削波比例按达到 16 位端点的采样值计算。

编码后的 Opus 经固定 QPSK-OFDM 仿真链路分帧传输。结果记录 CRC、纠错前后 BER 和收发 Opus SHA-256，并对采集和恢复 PCM 逐样本计算 Pearson 相关性。采集至少 4.75 秒、静音比例至多 95%、削波比例至多 1%、通信帧全部通过且收发字节相等、恢复帧数一致、PCM 相关性至少 0.90 时判为通过。

`frame_tx_to_crc_p95_ms` 和 `link_wall_ms` 使用本机单调时钟。前者统计分帧调制至 CRC 校验的 P95，后者统计整段 Opus 传输及重组。 `capture_stop_to_recovered_pcm_ms` 包含编码、通信和解码。 `simulated_air_ms` 表示按仿真采样率换算的空口时间。扬声器声学闭环有独立验收结果。

## Git 迭代发布

每项迭代完成相应验证后，审查并提交本次改动。从干净的工作区执行以下命令，脚本会重新构建和运行基础测试，然后推送当前分支并核对 GitHub 上的提交。发布正式版本时加上 `-Tag v<版本>`。需要指定 CUDA 编译器时可传入 `-CudaCompiler`。推送遇到错误时，修复问题后可用同一命令重试。

```powershell
.\scripts\publish-iteration.ps1
```

Git 管理源码、项目文档和实验记录。构建产物、运行输出及临时文件由 `.gitignore` 排除。
