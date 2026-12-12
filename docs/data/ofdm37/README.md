# 37 dB 自适应 OFDM 复测

本组以 `721e4e1` 为修正前的版本。新版代码提交号在 [results.json](results.json) 的 `modem` 字段。完整经过和图表见[实验报告](../../实验报告.md#37-db-自适应-ofdm-整片复测)。本目录只保留工程参数、计数和受控短包的判决样点。

## 整片传输

使用本机提供的同一段 2560×1394、30 fps 录像。原视频轨长 374.7333 秒，11,242 帧。从原片读取，不循环，不设秒数上限。五档串行执行，随后按各自的接收视频复算画质。除分辨率、目标帧率、视频码率与复基带采样率外，五档沿用相同的链路参数。设 `$app` 为 D 盘上已部署的 PSKLab.exe，`$source` 为原片，`$out` 为新建的空目录。以下示例在 PowerShell 7 执行。

```powershell
$env:TMP = $env:TEMP = $out
$env:CUDA_CACHE_DISABLE = '1'
$env:QT_QPA_PLATFORM = 'offscreen'
foreach ($profile in @(
    @('360p30',360,30,900,4), @('720p60',720,60,1800,8),
    @('1080p60',1080,60,3500,8), @('4K60',2160,60,6500,16), @('4K120',2160,120,8000,24)
)) {
    $key,$height,$fps,$br,$msps = $profile
    $rx = Join-Path $out "$key.mkv"
    & $app --live $source $rx hevc $height $fps 0 $br $msps preview gpu-input adaptive preview-native preview-size=1280x720 "instrument=$out/$key-signal.json"
    if ($LASTEXITCODE) { throw "Transmission failed for $key" }
    & $app --quality $source $rx "$out/$key-quality.json"
    if ($LASTEXITCODE) { throw "Quality measurement failed for $key" }
}
```

- 在 `recordings` 中核对 `snr_db=37`、`link=2`、`seed=3199`、`fec=true`、零回波和请求时长 0。使用三个 CPU 调制工作线程、GPU 源解码、HEVC 硬编码和全尺寸 NVDEC 离屏预览。视频录屏实际按原始纵横比缩放。
- `packet_frames` 是通信分组数，`wire_bits` 应为每包 14,560 位乘分组数。`tone_counts` 依次对应 BPSK、QPSK、8PSK、16QAM、64QAM、256QAM。每包 36 条数据载波只统计一次分配。除以总分配次数得到占比。`last_observed_packet` 是仪器最后一次采样的分组，不能代替整场统计。
- 信号仪器的 `snr_db` 在单条自适应载波上表示计入训练和导频校正损失后的有效 SNR，尚未扣除 1 dB 选阶余量。流报告顶层的同名字段为采样信噪比。净空口速率为恢复字节数乘 8、乘采样率、除总样点数。
- 对落盘文件重新计算 SHA-256，与发送、恢复和流摘要三项核对。用 FFprobe 逐包取视频 PTS，每个 PTS 扣除起点后乘目标帧率，四舍五入应依次得到从 0 开始的连续编号。再核对解码宽高、GPU 完整画幅交接次数、提交数、预览丢帧与整片 PSNR/SSIM 的测量帧数。此处的时序检查针对容器，未做显示器物理呈现测量。
- 先前的自适应结果见 [course-retest](../course-retest/results.json) 中的 `recording_complete`。部分旧运行提前终止，分组切分还会受编码输出时序影响。两次整片复测只控制工况，不作同一分组逐位重放的假设。

## 短包复现与单项对照

每次用 `psk::transmit` 传入非尾帧、16 MS/s、种子 3199、37 dB、Hamming(7,4)，无回波及衰落，载荷第 n 个字节为 (73n + 19) mod 256，n 从 0 起。用 16 或 1,024 字节。分别测试序号 587 和序号 0 到 4,095。二者均从同一组序号派生噪声种子。

- `controls.before` 保留单次训练和原始选阶。只加扰的 `pn-only` 在新代码中令训练次数和估计损失因子均为 1。只改估计与选阶的 `estimate-only` 保留四次训练和新公式，省去发收两处加扰。两项合用为 `after`。四个版本均执行相同的分帧、实际加噪、判决、解交织、纠错和 CRC 校验。
- 在 `frameBits` 输出副本上分别翻转从 0 计的位序 767 + 2,080 × i，i 为 0 到 6，调用 `parseFrame` 核验。再分别同时翻转 2,847 与 4,928（不同码字），以及 2,847 与 4,927（同一码字）。统计 `single`、`separated` 和 `same-word-rejected`。该试验直接验证译码能力，独立于噪声试验。
- [decisions.csv](decisions.csv) 是序号 587、16 字节、零回波的双版本测量。两个版本恰好都为全 256QAM，每组 51 块 × 36 条载波。记录包含最后一块的填充符号。I/Q 的图中横纵坐标分别取 (rx − tx) × √170。EVM 为 100 × √(误差能量和 / 参考能量和)。
- [tone-study.csv](tone-study.csv) 在两个计算后端分别测量序号 0 与 587，并给 587 加入增益 0.6、延迟 3 点的回波。[compare.csv](compare.csv) 来自 `psklab_check --compare` 的 18 组对照。CUDA 后端只加速已实现的算子，OFDM 的 FFT 仍由 CPU 执行。

## 相同 SNR 下的回波压力实验

[echo.csv](echo.csv) 单独扫回波延迟。沿用上面的 16 字节测试包、37 dB、16 MS/s、种子 3199 和自适应模式。回波增益 0.6，相位 0.4 rad。每次将 `LinkConfig::echoSamples` 设为 3、17、18、20、24 之一，对每种 `fec` 状态发序号 0 至 255。比较 `Delivery::valid`、`bitErrors`、`correctedWords`，有效时逐字节核对原负载，无效时要求 `payload` 为空。该组含人为加入的多径，与零回波的整片复测分开统计。关闭 FEC 会改变帧长和发送波形，两个状态下的纠错前误码总数不能直接相减来计算纠错增益。
