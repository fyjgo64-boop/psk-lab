# PSK Lab 数字通信系统仿真平台

Windows 本机 C++17、Qt 6.12 桌面实验软件。打开 `build/release/PSKLab.exe` 即可运行。默认用 8 kHz 采样、5 ms 码元、1 kHz 载波和 128 阶频率采样 FIR，以 200 bit/s BPSK 收发学号 `3199` 的 16 位 BCD。默认输出目录为可执行文件旁的 `results`。当前交付版本为 1.1.1。

## 使用

| 页面 | 操作 |
| --- | --- |
| 通带链路 | 修改学号后四位、调制、采样率、滤波器、带宽与噪声，点击 **运行仿真**。点击信号节点查看波形和频谱，切换到滤波器响应可检查目标和实际频响。 |
| 星座与同步 | 打开 **信道与同步设置**，加设初相、频偏、定时或多径，再分别运行理想判决和前导同步。眼图基于接收低通 I 分量。 |
| 误码实验 | 选每点比特数，扫描 Eb/N₀。空心数据点显示零误码的 95% 单侧上限。四种采样率完成后可打开 Qt Graphs 三维对照。 |
| 文件传输 | 选源文件和接收路径，选择单载波 PSK、固定 OFDM 或自适应 OFDM。摄像头可录制成发送片段。HEVC 或 AV1 模式使用 PATH 中的 FFmpeg 进行 NVENC 编码和 NVDEC 验证。 |
| 连续视频 | 选本机视频或从实时摄像头列表选择设备，指定分辨率、目标帧率、编码码率和链路。接收端边解调边播放，通过完整性校验的流保存为 MKV。文件输入可单独测量 PSNR 与 SSIM。 |

通带、同步与 BER 数据可导出 CSV。连续视频 JSON 记录输入尺寸与实测采集帧率、限速与覆盖帧、编码、解码和 Qt 绘制帧数、通信延迟、CRC/BER、收发 SHA-256、净空口与墙钟吞吐、工作集及显存峰值。时域使用毫秒，频域使用 Hz，滤波器相位使用角度。

## 在 D 盘构建

需要 CMake 3.24+、Ninja、Visual Studio 2022 x64 工具链和 Qt 6.12 MSVC x64。Qt Graphs Widgets 与 Qt Multimedia Widgets 启用其对应视图。CUDA 版本使用本机 CUDA 12.4 和 cuFFT，默认以 RTX 4060 的 SM 8.9 为目标之一。Windows 需具备 x64 MSVC 运行库。

```powershell
.\build.ps1 -Deploy
```

`-Package` 生成 `build/release/PSKLab-1.1.1-Windows-x64.zip`。解压后直接运行 `PSKLab.exe`，或从包内运行 `Install.ps1 -Destination 'D:\PSKLab\1.1.1'` 安装到 D 盘。启用硬件视频实验时，准备可由 `PATH` 找到的 FFmpeg 和 FFprobe，以及支持所选编解码的 NVIDIA GPU 与驱动。

使用 `-Package -PackageLabel M7` 生成包含 M7 测量工具与日志的 `PSKLab-1.1.1-M7-Windows-x64.zip`。

脚本默认查找 `D:\Qt\6.12*\msvc2022_64`，可用 `-QtRoot` 指定其他已安装位置。`-BuildDir` 使用 D 盘绝对路径或工作区相对路径。含中文的构建路径使用 D 盘的 ASCII 目录联接访问原工程。若 CMake 缓存来自不同的源码路径，使用新的构建目录。

已安装 CUDA 的环境可用 `-CudaCompiler (Get-Command nvcc.exe).Source` 指定 `nvcc`。本机新构建目录的自动探测在 MSVC CUDA 探测中遇到 `C1902`，显式指定后使用 Release 配置验证。

```powershell
.\build.ps1 -CpuOnly -BuildDir build/cpu -Deploy
.\build.ps1 -CoreOnly -CpuOnly -BuildDir build/cpu-core-release
```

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
```

验证脚本使用 PowerShell 7。`-Sustained` 运行 720p60 五分钟和 4K120 两分钟，并逐项校验 MKV 的编码、尺寸、包数与落盘 SHA-256。`-Offscreen` 使用 Qt 离屏绘制，结果 JSON 的 `qt_platform` 标明环境。原生预览应在可见的 Windows 桌面运行。`-Camera` 先导出 Qt 能见到的设备与格式，再测指定设备。实测数据、验收条件与未通过项见 [节点验收与实验记录](docs/实验报告.md)。理论、波形和思考题见 [课程设计报告](docs/PSK_Lab_课程设计报告.docx)。

### M7 启动与显示复测

```powershell
.\scripts\verify-m7.ps1 -Startup -Source .\startup-source.mp4 -OutputDir .local/verify-m7-startup
.\scripts\verify-m7.ps1 -Display -Preset 2160p120 -OutputDir .local/verify-m7-display
.\scripts\verify-m7.ps1 -Display -Preset 2160p120 -MonitorTiming -OutputDir .local/verify-m7-timing
```

`-Startup` 用已准备的 360p30 HEVC 视频连续启动两个新进程，首跑前不预热。`-Display` 在主屏可见窗口中运行，使用 DXGI 采样呈现的帧编号，并验证可见帧速与缺帧。`-MonitorTiming` 采样主屏垂直消隐时序并记录可见窗口的 Qt 绘制量。每轮指定新的 `-OutputDir`。源码构建和 M7 ZIP 均提供 `psklab_display_probe.exe`，其他安装位置可用 `-AppDir` 指定。

## Git 迭代发布

每项迭代完成相应验证后，审查并提交本次改动。从干净的工作区执行以下命令，脚本会重新构建和运行基础测试，然后推送当前分支并核对 GitHub 上的提交。发布正式版本时加上 `-Tag v<版本>`。需要指定 CUDA 编译器时可传入 `-CudaCompiler`。推送遇到错误时，修复问题后可用同一命令重试。

```powershell
.\scripts\publish-iteration.ps1
```

Git 管理源码、项目文档和实验记录。构建产物、运行输出及临时文件由 `.gitignore` 排除。
