# 2026 年 12 月 12 日综合复测

[实验报告](../../实验报告.md#综合复测与勘误)说明每项判据与测量边界。记录只含计数、工况和校验结论。仓库里没有本次的私人录像、摄像头画面、签名直播地址或音轨。

## 数据的读法

- `path_checks` 在独立的临时目录使用测试文件。`hardlink` 和 `source` 指向同一个文件。正常发送到不同文件后按字节核验，再对每组参数核对冲突提示、退出码 2、文件名列表和每个文件的 SHA-256。`timing_8s` 保存同一份 240 帧接收片的原算法、独立时间基与序号对照、程序修正后的自比和原片对比。
- `results.json` 的 `recording_12s` 为同一屏幕录像的五档短测。每档接收文件单独与自身比较，同时使用原片作参考。预期自比 PSNR 为字符串 `inf`，SSIM 为 1。
- `recording_complete` 与 `recording_complete_fixed` 均未设置输入时长上限。前者使用自适应 OFDM，后者使用固定 QPSK-OFDM。两者都以每个实际写出的接收视频包的 PTS 减去首包 PTS，乘目标帧率后四舍五入，从零开始逐个核对。目标帧数由 11,242 个 30 fps 原帧换算。失败时保留 FFmpeg 最后一次报告的编码进度，`encoder_ok=false` 表示进度可能落后于实际解码量。只有成功落盘的文件参与整片画质测量。
- `fixture_live` 为本机 UDP 和 HTTP-FLV。前五条 UDP 为回归组，末尾另有一次带仪器的两协议联测。`live_http` 保留原直播房间一次拒绝、两次成功收发和本地 403 错误提示测试。音频端 `paced-null` 按软件时钟消费 PCM。
- `cameras` 的 `built-in` 和 `usb` 为初始实机组，`usb-final` 为管道调整后的四个完整记录，第五个进程内存持续增长后人工停止，见 `stopped_trial`。表中最终一轮均为 `1806ecc`。`integrated-guard` 为内置设备，`usb-last` 合并 `usb-guard` 的前四档与单独执行的 `usb-guard120`，`run` 指向原行。`monitor` 列出每个进程采样到的内存峰值。原预设通过、实际链路通过和文件完整性是独立字段。最终组用 FFprobe 读回编码尺寸和包数，`InputAccounted` 核对输入总数是否等于编码、主动限速、覆盖和关闭丢弃四项之和。`integrated_720p30` 是内置设备按原生能力单独直测，`directshow` 是限定输入格式的独立短时探测。
- `bpsk.csv` 记录节点 f 在 1,750～2,250 Hz 的 65 个取样点。由相同 640 个复数样点分别直接计算复数正半轴乘二、I 波形单边 DFT，并与当前程序的单边 FFT 比较。完整 FFT 长度为 1,024。
- `hamming.txt` 为独立分组对照。使用默认种子 3199、帧序号 587、非尾帧、无回波、16 MS/s、Hamming(7,4)，负载第 n 字节为 (73n+19) mod 256。模式 1 是固定 QPSK，模式 2 是自适应 OFDM。bit 和 cw 从 0 计，pos 从 1 计。记录取自真实分帧、调制、信道、解调和校验函数。

## 复测入口

Windows PowerShell 7 中在 D 盘项目根目录执行，令 `$app` 指向本机已部署的发布构建。以自有原片路径设置 `$source`，新建独立输出目录 `$out`。示例对应 720p60 整片，将 `adaptive` 换为 `fixed psk=4` 即可做固定 QPSK 对照。

```powershell
$env:TMP = $env:TEMP = $out
$env:QT_QPA_PLATFORM = 'offscreen'
$rx = Join-Path $out 'adaptive-720p60.mkv'
& $app --live $source $rx hevc 720 60 0 1800 8 preview gpu-input adaptive preview-native preview-size=1280x720 "instrument=$out/signal.json"
if ($LASTEXITCODE -eq 0) {
    & $app --quality $source $rx "$out/quality.json"
    & $app --quality $rx $rx "$out/self.json"
}
```

原片纵横比决定实际宽高。将时长 0 换成 12 对应短测。固定模式要使用新的输出文件名，避免覆盖先前的记录。摄像头使用 `scripts/verify-lab.ps1 -CameraPresets -CameraSeconds 310 -CameraName <设备名> -Offscreen`，每次提供独立的 `-OutputDir`。拒帧或降档会使脚本返回非零状态，应检查单项 CSV 与 JSON。
