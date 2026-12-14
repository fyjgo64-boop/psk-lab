# 载波同步与锁相环实测

2026-12-14，Windows 桌面。使用本地屏幕录像及 B 站短链解析出的直播间 21622811。实验从已经取得的媒体字节开始模拟无线传输。直播网站与本机之间的 HTTP 传输不受这里的仿真频偏控制。

## 先看一包

![B 站直播在第 652 包的锁相状态和鉴相误差](live-pll.png)

在连续音视频页选自适应 PSK/QAM-OFDM、8 MS/s、37 dB、Hamming 纠错。按 **Ctrl+L**，选 **非理想 · 开启恢复**，设频偏 +12 000 Hz、初相 35°。运行时将 **包内相跳** 从 0 调至 65°，按 **冻结快照**。上图为锁相状态，下图的横坐标与上图一一对应。切换节点可查看频偏估计、数控振荡器（NCO）相位、观测质量及定时偏移。

| 直播通信包 652 内的位置 | 接收机看到的量 | 发生的事 |
|---|---|---|
| 前导结束，横轴 0 | 粗估 +12 005.90 Hz | 进入捕获，开始逐符号确认 |
| 符号 4 | 鉴相误差 +0.12° | 连续四次合格，进入跟踪 |
| 符号 9 | +64.97° | 触发失锁，可靠导频为本块提供相位校正，并使下一块的 NCO 重新对准 |
| 符号 13 | −0.02° | 符号 10–13 连续四次合格，标记重新锁定 |
| 符号 14 | −0.18° | 返回跟踪 |

**为什么失锁时画面仍能连贯？** 此实验的相跳发生在 OFDM 块边界。鉴相器看到的是本块校正前的残差。接收机在判决前还能用该块的导频修正公共相位，状态机则多观察四个符号才宣布重新锁定。两者的时间不同。真正被拒收的分组不会被锁相环补回，已破坏的媒体流也无法靠重新锁定保证恢复播放。

把相跳设成 0 后保留频偏，可以观察稳定跟踪。改为 **非理想 · 关闭恢复** 可查看未经反馈校正的误差。强频偏下可能无法解码，请保留独立输出路径。**理想同步** 保留原有基线和信道均衡，旁路新增的振荡器扰动与恢复，不生成锁定事件。

## 从信道到判决

1. **施加扰动。** [BurstOscillator](../../../include/psklab/carrier.hpp) 逐样点旋转接收复数，采样钟偏差通过插值改变抽样位置。相噪是随机游走，参数为每毫秒相位增量的均方根。频漂单位 Hz/s，时变信道用已累积的仿真空口时间定位。包内相跳在各包的前八个数据符号后施加一次，并保持到该包结束。将它保持为 65° 就会反复触发，不能把次数解释为自然故障率。
2. **粗捕获。** [OFDM 接收机](../../../src/link.cpp) 用四个重复训练块，跳过每块的循环前缀，累加相距 80 样点的共轭乘积。令该和为 R，粗估频偏为 Fs × arg(R) / (2π × 80)。8 MS/s 下相邻块相距 10 μs，12 kHz 产生 43.2° 相差，代回可得 12 000 Hz。主值无模糊范围约为 ±50 kHz。超出范围可能发生频偏混叠。
3. **闭环跟踪。** 接收端先按估计相位逐样点去旋，再做 64 点 FFT。子载波 −17、−7、7、17 的导频给出公共鉴相误差 e。以弧度为单位，普通更新为 ω ← ω + Ki × e / 80，θ ← θ + 80ω + Kp × e。ω 表示每样点的旋转角。Kp 调相，Ki 累积残余频偏。误差很大且导频可靠时直接重新对准相位。导频相位随子载波索引的斜率另用于定时跟踪。
4. **判定状态。** 训练相关度至少 0.68、观测质量至少 0.70，OFDM 绝对误差不超过 0.24 rad，连续四次才锁定。已跟踪后，绝对误差超过 0.78 rad、质量低于 0.30 或连续三次不合格会失锁。首次捕获失败不会凭空多出一次失锁。锁相判据不读发送数据、真实频偏或 CRC。跨包统计按交付顺序合并，支持前包失锁、后包重新捕获。
5. **核验交付。** 单独对判决结果进行纠错、帧头、序号、长度和 CRC 检查，再校验收发压缩流的 SHA-256。锁定、收到有效分组、完整恢复媒体和按时播放是四项独立检查。

**单载波与通带。** 分组单载波用 48 个已知码元的相位斜率估频，匹配滤波后做判决反馈与早迟定时。两种非理想模式均每八个数据码元插入跟踪导频，消除 PSK 周跳后的相位模糊，开销计入发送样点。课程通带走[原有前导与判决反馈环](../../../src/simulation.cpp)，频偏按 200 Baud 量级设置。短 BCD 帧留给重捕获的符号可能不足，推荐用误码实验的长序列看全过程。通带模式和参数改动触发重算，已启动的 BER 扫描会在当前点结束后重新扫描，避免曲线混用两套参数。

**适用边界。** 分组实验已知包边界，各包重新训练，恒定频偏可独立并行求解。仿真没有验证真实射频设备之间的盲搜帧和持续相干性。全局仪器按约 4 Hz 刷新波形，包内锁相记录由接收机逐符号计算。长序列会抽稀显示并优先保留状态跳变，每份快照最多 2048 点。累计计数覆盖本段全部有序分组，导出的事件摘要保留开头和近期事件，最多 96 条。截图中的通信帧号对应冻结的双图，最近事件栏可以晚于该帧。短文件请先打开仪器再发送。M8 按录制参数重算选中包，可改参对照，原有记录画面保持原样。

## 接收实测

两路长测都用 720p30 档、HEVC NVENC、1800 kbit/s、NVDEC、全分辨率 GPU 预览、CPU 调制解调、8 MS/s、自适应 OFDM、37 dB 和 Hamming 纠错。初相 35°、频偏 +12 kHz，Kp = 0.18，Ki = 0.014，每包注入 65° 相跳。录屏源为 2560×1394，按比例缩入 1280×720。实测帧数为应用提交画面和 FFprobe 统计的接收 MKV 视频包数。显示器的实际扫描输出未独立测量。音频使用静音计时输出。

| 输入 | 接收像素 | 编码 / 解码 / 窗口提交 | 拒包 / 总包 | 失锁 / 重新锁定 | PCM 解码和播放采样帧 |
|---|---|---|---|---|---|
| 完整录像，374.73 秒 | 1280×698 | 11242 / 11242 / 11242 | 0 / 66554 | 66554 / 66554 | 17998848 |
| B 站 HTTP-FLV，设定 310 秒 | 1280×720 | 9296 / 9296 / 9296 | 0 / 68932 | 68932 / 68932 | 14880000 |

两路均通过实时判据，分组处理延迟 P95 为 17 ms，预览零丢帧、音频零欠载且无丢弃，接收文件与发送压缩流的 SHA-256 相同。直播计数以实际编码帧为起点，不能根据时长乘以目标帧率认定直播源交付了 9300 帧。曾有一次启动因上游 HTTP 403 未收到媒体，重新解析同一短链后完成测试。该失败未计为无线拒包。

| 对照 | 条件 | 实测结果 |
|---|---|---|
| 录像稳定跟踪 | +12 kHz，35°，相跳 0°，10 秒 | 1654 包全锁定，失锁 0 次，300 帧全部提交 |
| 录像开环 | 同长测扰动，关闭恢复，5 秒 | 770 包全拒，解码 0 帧，未提交损坏文件 |
| 直播开环 | 同长测扰动，关闭恢复，6 秒 | 1300 包全拒，解码 0 帧，未提交损坏文件 |
| [录像在线改参](recording-pll.png) | 360p30 档，15 秒 | 455 帧，1643 包，200 次失锁全部重锁，纠错前错 7 位，拒包 0 |
| [直播在线改参](live-pll.png) | 360p30 档，15 秒 | 460 帧，1780 包，215 次失锁全部重锁，纠错前错 21 位，拒包 0 |
| 合成采集 | 720p30，含音频，7 秒 | 210 帧，158 包全部恢复。本次未启用真实摄像头 |

在线改参顺序为理想 → 零偏差开环 → 闭环 +12 kHz、35° → 增加 65° 相跳 → 取消相跳并改为 −6.5 kHz、Kp 0.20、Ki 0.012 → 理想。两个窗口各自保持一个连续片段。另行做强扰动开环负对照，避免把解码器缺少媒体头归因于显卡。

文件校验使用 +2500 Hz、初相 35°、包内相跳 65°。文本单载波 1 包、图片固定 OFDM 8 包、音频自适应 OFDM 32 包、HEVC 固定 OFDM 1016 包、AV1 自适应 OFDM 966 包均无拒包。两份视频各解码 120 帧。M8 完整实验另用 43 包文件复验，接收文件哈希、选中包 I/Q 和批量复算通过。M9 的界面回归在多业务调度中改变频偏、相跳及采样率，核查真实失锁与重新锁定事件。

## 复查与复跑

[八组测量数据及关键符号](measurements.json) 由 [独立校验脚本](../../../scripts/verify-carrier.py) 从本地测量报告、仪器 JSON 和接收文件提取。脚本依赖 Python 3.11 及 FFprobe。仓库只保存汇总和仪器截图。实际媒体与完整采样留在本机。以下命令在项目根目录使用 PowerShell 7，先将 `$video` 设为本地录像绝对路径，将 `$room` 设为 B 站直播间或短链。

~~~powershell
$app = (Resolve-Path 'build/m9/PSKLab.exe').Path
$d = (New-Item -ItemType Directory -Path (Join-Path $PWD ('.local/pll-' + (Get-Date -Format 'yyyyMMdd-HHmmss')))).FullName
$env:TEMP = $env:TMP = $env:PSKLAB_LOG_DIR = $d
$env:QT_QPA_PLATFORM = 'windows'
function Invoke-CarrierCase($source, $name, $seconds, $mode, $step, $capture = $false) {
    $inputFlags = if ($capture) { 'test-capture' } else { 'gpu-input' }
    $params = @('--live', $source, "$d/$name.mkv", 'hevc', '720', '30', "$seconds", '1800', '8',
        'adaptive', "sync=$mode", 'cfo-hz=12000', 'phase-deg=35', "phase-step=$step", 'preview',
        'preview-native', $inputFlags, 'audio', 'headless-audio', "instrument=$d/$name.scope.json")
    & $app @params | Out-Null
    $expected = if ($mode -eq 'open') { 1 } else { 0 }
    if ($LASTEXITCODE -ne $expected) { throw "$name failed, see $d" }
}
Invoke-CarrierCase $video recording 0 closed 65
Invoke-CarrierCase $room live 310 closed 65
Invoke-CarrierCase $video openVideo 5 open 65
Invoke-CarrierCase $room openLive 6 open 65
Invoke-CarrierCase $video steady 10 closed 0
Invoke-CarrierCase synthetic fixture 7 closed 65 $true
& $app --carrier-ui "$d/uiRecording" $video | Out-Null
if ($LASTEXITCODE) { throw 'Recording controls failed' }
& $app --carrier-ui "$d/uiLive" $room | Out-Null
if ($LASTEXITCODE) { throw 'Live controls failed' }
$checks = @('--long', "$d/recording.mkv", "$d/live.mkv", '--open', "$d/openVideo.mkv", "$d/openLive.mkv",
    '--switch', "$d/uiRecording", "$d/uiLive", '--steady', "$d/steady.mkv", '--fixture', "$d/fixture.mkv")
& python.exe -B scripts/verify-carrier.py @checks
~~~

文件传输与连续收发的命令行入口均支持 `sync=ideal|open|closed`、`cfo-hz`、`phase-deg`、`phase-step`、`clock-ppm`、`phase-noise`、`drift-hz-s`、`pll-kp` 和 `pll-ki`。
