# Loaded by verify-hardware.ps1. All outputs belong to the current run directory.

function Get-AudioInventory {
    if (-not (Test-Path -LiteralPath $voice -PathType Leaf)) { return Result BLOCKED '缺少音频探针' }
    $filename = Join-Path $run 'qt-audio-endpoints.json'
    $job = Run-Tool $voice @('--audio-endpoints', $filename) 'audio-inventory' 20
    $devices = Read-Json $filename
    $record = [ordered]@{ process = $job; inventory = $devices; capture_attempted = $false }
    if ($job.exit -ne 0 -or $job.timed_out -or -not $devices) { return Result BLOCKED '端点或 Windows 音效枚举未完成' $record }
    $inputCount = @($devices.inputs | Where-Object { $_.realtek }).Count
    $outputCount = @($devices.outputs | Where-Object { $_.realtek }).Count
    if (-not $inputCount -or -not $outputCount) { return Result BLOCKED 'Qt 缺少 Realtek 输入或输出端点' $record }
    $captureChains = @($devices.windows_effects.capture.realtek_endpoints | ForEach-Object { $_.chains })
    $renderChains = @($devices.windows_effects.render.realtek_endpoints | ForEach-Object { $_.chains })
    if (-not $captureChains.Count -or -not $renderChains.Count -or
        @($captureChains + $renderChains | Where-Object { $_.error_hresult }).Count) {
        return Result BLOCKED '已枚举 Qt 端点，Windows 效果查询部分或全部不可用' $record
    }
    $aecCount = @($captureChains | Where-Object { $_.aec_reported }).Count
    Result PASS "Realtek 输入 $inputCount 个、输出 $outputCount 个，$aecCount 条采集处理链报告 AEC" $record
}

function Get-CameraInventory([string]$Platform, [string]$Name = 'inventory', [switch]$SummaryOnly) {
    if (-not (Test-Path -LiteralPath $app -PathType Leaf)) { return Result BLOCKED '缺少 PSKLab.exe' }
    $filename = Join-Path $run "qt-cameras-$Name.json"
    $job = Run-Tool $app @('--list-cameras', $filename) "qt-cameras-$Name" 20 $Platform -SummaryOnly:$SummaryOnly
    $pnp = if (-not $SummaryOnly) { Get-Tool 'pnputil.exe' }
    $pnpProbe = if ($pnp) { Run-Tool $pnp @('/enum-devices', '/connected', '/class', 'Camera') "windows-camera-pnp-$Name" 15 }
    try { $devices = Read-Json $filename }
    finally { if ($SummaryOnly) { [IO.File]::Delete($filename) } }
    $record = [ordered]@{ qt = $devices; qt_process = $job; pnp = $pnpProbe; capture_attempted = $false }
    if ($job.exit -ne 0 -or $job.timed_out -or -not $devices -or $devices.version -ne $version) {
        return Result BLOCKED '未取得 1.3.1 的 Qt 设备枚举结果' $record
    }
    if ($devices.error) { return Result BLOCKED $devices.error $record }
    if ($devices.camera_permission -eq 'denied' -or $devices.microphone_permission -eq 'denied') {
        return Result BLOCKED 'Qt 检查到摄像头或麦克风权限被拒绝' $record
    }
    if (-not $devices.devices.Count) {
        return Result BLOCKED "Qt 在 $Platform 会话中枚举到 0 个摄像头" $record
    }
    if (-not $devices.microphones.Count) { return Result BLOCKED 'Qt 未枚举到麦克风' $record }
    Result PASS "Qt 枚举到 $($devices.devices.Count) 个摄像头和 $($devices.microphones.Count) 个麦克风" $record
}

function Test-AvFixture {
    if (-not (Test-Path -LiteralPath $app -PathType Leaf) -or -not $ffmpeg) { return Result BLOCKED '缺少 PSKLab 或 FFmpeg' }
    $target = Join-Path $run 'av-fixture.mkv'
    $options = @('--live','synthetic',$target,'hevc','360','30','6','900','4','preview','fixed','test-capture',
        'audio','headless-audio','av-timing','metrics-only','capture-jitter')
    $job = Run-Tool $app $options 'av-fixture' 40 'offscreen'
    $metrics = Read-Json "$target.json"
    $media = @(Get-ChildItem -LiteralPath $run -File -Force | Where-Object Name -like 'av-fixture.mkv*' |
        Where-Object Name -notin 'av-fixture.mkv.json','av-fixture.mkv.av-timing.csv' | Select-Object -ExpandProperty Name)
    $record = @{ process = $job; metrics = $metrics; unexpected_media_files = $media; physical_devices_used = $false }
    if ($job.exit -eq 0 -and -not $job.timed_out -and -not $media.Count -and $metrics.recovered -and
        $metrics.written -eq $false -and $metrics.metrics_only -and $metrics.source_kind -eq 'synthetic-capture' -and
        $metrics.version -eq $version -and $metrics.qt_platform -eq 'offscreen' -and
        $metrics.audio.sink -eq 'paced-null' -and $metrics.playback_kept_up -and
        $metrics.capture_warmup_discarded_video_frames -gt 0 -and $metrics.capture_frames -eq 180 -and
        $metrics.capture_rate_limited_frames -eq 0 -and $metrics.capture_video_timestamps.received_pts.count -eq 180 -and
        $metrics.capture_video_timestamps.intervals_over_one_and_half_frame_periods -gt 0 -and
        $metrics.decoded_frames -eq 180 -and $metrics.capture_discarded_at_close_frames -eq 0 -and
        $metrics.audio.capture_samples -eq 288000 -and $metrics.audio.played_sample_frames -eq 288000 -and
        $metrics.audio.silence_sample_frames -eq 0 -and $metrics.video_first_pts_ms -eq 0 -and
        $metrics.video_last_pts_ms -eq 5967) {
        return Result PASS '合成音视频通过正常链路，仅生成指标与时间戳' $record
    }
    Result FAIL '合成双轨链路或仅输出指标的检查未通过' $record
}

function Select-Endpoint($Devices, [string]$Prompt) {
    $items = @($Devices | Where-Object { $_ -and $_.name })
    if ($items.Count -eq 0) { return $null }
    if ($items.Count -eq 1) {
        Write-Host "$Prompt  $($items[0].name)"
        return $items[0]
    }
    for ($i = 0; $i -lt $items.Count; ++$i) { Write-Host "$($i + 1)  $($items[$i].name)" }
    $index = 0
    if ([int]::TryParse((Read-Host "$Prompt，输入序号或回车跳过"), [ref]$index) -and
        $index -ge 1 -and $index -le $items.Count) { return $items[$index - 1] }
    return $null
}

function Start-Countdown {
    foreach ($second in 3,2,1) {
        Write-Host $second
        Start-Sleep -Seconds 1
    }
}

function Invoke-Udp {
    $socket = [ordered]@{ host = '127.0.0.1'; receive_timeout_ms = 1500; port = $null; sender_port = $null }
    $sender = $receiver = $null
    try {
        $local = [Net.IPEndPoint]::new([Net.IPAddress]::Loopback, 0)
        $receiver = [Net.Sockets.UdpClient]::new($local)
        $sender = [Net.Sockets.UdpClient]::new($local)
        $socket.port = $receiver.Client.LocalEndPoint.Port
        $socket.sender_port = $sender.Client.LocalEndPoint.Port
        $receiver.Client.ReceiveTimeout = $socket.receive_timeout_ms
        $cookie = [guid]::NewGuid().ToByteArray()
        $socket.sent_bytes = $sender.Send($cookie, $cookie.Length, $receiver.Client.LocalEndPoint)
        $from = [Net.IPEndPoint]::new([Net.IPAddress]::Any, 0)
        $packet = $receiver.Receive([ref]$from)
        $socket.received_bytes = $packet.Length
        $socket.received_from = "$from"
        $socket.passed = [Convert]::ToHexString($packet) -eq [Convert]::ToHexString($cookie) -and $from.Port -eq $socket.sender_port
    } catch {
        $errorInfo = $_.Exception.GetBaseException()
        $socket.error = $errorInfo.Message
        $socket.passed = $false
        if ($errorInfo -is [Net.Sockets.SocketException]) {
            $socket.native_error = $errorInfo.NativeErrorCode
            $socket.socket_error = "$($errorInfo.SocketErrorCode)"
        }
    } finally {
        if ($sender) { $sender.Dispose() }
        if ($receiver) { $receiver.Dispose() }
        Write-Json 'udp-socket-metrics.json' $socket
    }
    if (-not $socket.passed) {
        $denied = $socket.native_error -eq 10013 -or (Test-PermissionError $socket.error)
        return Result $(if ($denied) { 'BLOCKED' } else { 'FAIL' }) "本机 UDP 数据报未通过 $($socket.socket_error)" $socket
    }
    if (-not $ffprobe -or -not $Python) { return Result BLOCKED 'UDP 数据报通过，双轨核对需要 FFprobe 和 Python 3.11+' $socket }
    $output = Join-Path $run 'udp-av'
    $params = @('-NoProfile','-File',(Join-Path $PSScriptRoot 'verify-av.ps1'),'-LiveFixture',
        '-AppDir',$appPath,'-OutputDir',$output,'-Python',$Python)
    $job = Run-Tool $pwsh $params 'udp-av-case' 90
    $transport = Read-Json (Join-Path $output 'udp-transport.json')
    $appMetrics = Read-Json (Join-Path $output 'udp-live-source.mkv.json')
    $validator = Read-Json (Join-Path $output 'udp-live-source.mkv.verify.json')
    $senderLog = Join-Path $output 'udp-live-source-sender.stderr.txt'
    $senderError = if (Test-Path -LiteralPath $senderLog -PathType Leaf) {
        Get-Content -LiteralPath $senderLog -Raw -Encoding utf8
    }
    $summaryPath = Join-Path $output 'av-summary.csv'
    $summary = if (Test-Path -LiteralPath $summaryPath -PathType Leaf) {
        Import-Csv -LiteralPath $summaryPath | Where-Object Case -eq 'udp-live-source'
    }
    $failed = @($validator.checks.Keys | Where-Object { $validator.checks[$_] -eq $false })
    $record = @{ datagram = $socket; transport = $transport; recovery = $appMetrics
        independent_av_verification = $validator; failed_checks = $failed
        summary = $summary; process = $job; sender_stderr = $senderError }
    if ($job.exit -eq 0 -and -not $job.timed_out -and $summary.Pass -eq 'True' -and $validator) {
        return Result PASS '本机 MPEG-TS 实时源及音视频恢复通过' $record
    }
    if ($transport.socket_native_error -eq 10013 -or (Test-PermissionError "$($appMetrics.status) $($job.stderr) $senderError")) {
        return Result BLOCKED 'UDP 接收或发送访问被拒绝' $record
    }
    Result FAIL 'UDP 双轨用例超时、输入失败或恢复未达到既定验收指标' $record
}

function Invoke-CameraAv {
    $inventoryResult = Get-CameraInventory 'windows' 'before-capture' -SummaryOnly
    $inventory = $inventoryResult.evidence.qt
    $record = [ordered]@{ inventory = @{
            verdict = $inventoryResult.verdict; reason = $inventoryResult.reason; camera_permission = $inventory.camera_permission
            microphone_permission = $inventory.microphone_permission; camera_count = $inventory.devices.Count
            microphone_count = $inventory.microphones.Count }; user_confirmed_at = $null
        capture_requested = $false; retained_raw_media = $false; physical_latency_ms = $null }
    if ($inventoryResult.verdict -ne 'PASS') { return Result BLOCKED $inventoryResult.reason $record }
    $cameras = @($inventory.devices | Where-Object { @($_.formats | Where-Object { $_.max_fps -ge 29.1 }).Count -gt 0 })
    if (-not $cameras.Count) { return Result BLOCKED '当前 Qt 摄像头没有接近或达到 30 fps 的枚举格式' $record }
    $camera = Select-Endpoint $cameras '摄像头'
    $mic = Select-Endpoint $inventory.microphones '麦克风'
    $output = @($inventory.audio_outputs | Where-Object { $_.default })
    if (-not $camera -or -not $mic -or -not $output.Count) { return Result BLOCKED '未选摄像头、麦克风，或没有默认音频输出' $record }
    Write-Host "默认音频输出  $($output[0].name)"
    Write-Host '只将镜头对准无隐私的清晰图卡。准备移动图卡和拍手标记。使用低音量耳机监听恢复声音。'
    if ((Read-Host '确认场景和耳机已就绪，输入 CAPTURE 手动开始，回车跳过') -cne 'CAPTURE') {
        return Result BLOCKED '用户未确认无隐私场景和监听条件' $record
    }
    $record.user_confirmed_at = [DateTimeOffset]::Now.ToString('o')
    $record.capture_requested = $true
    Write-Host '倒数后设备先暖机，双轨就绪后有效窗口为 8 秒。请持续缓慢移动图卡并拍手，关闭预览可停止。'
    Start-Countdown
    $target = Join-Path $run 'camera-mic.mkv'
    $params = @('--live',$camera.name,$target,'hevc','360','30','8','900','4','preview','fixed','camera',
        'audio','metrics-only',"mic=$($mic.name)")
    $record.process = Run-Tool $app $params 'camera-av-session' 35 'windows' -Visible -SummaryOnly
    try { $metrics = Read-Json "$target.json" }
    finally { [IO.File]::Delete("$target.json") }
    $record.metrics = $metrics
    $unexpectedFiles = @(Get-ChildItem -LiteralPath $run -Force -File | Where-Object Name -like 'camera-mic.mkv*' |
        Where-Object Name -ne 'camera-mic.mkv.json')
    $record.unexpected_media_files = @($unexpectedFiles | Select-Object -ExpandProperty Name)
    foreach ($file in $unexpectedFiles) { [IO.File]::Delete($file.FullName) }
    if ($unexpectedFiles.Count) { return Result FAIL '检测并清理了非预期的采集文件' $record }
    if ($metrics.audio.sink_error -match '默认音频输出不可用|启动音频输出失败|未启用 Qt Multimedia') {
        return Result BLOCKED $metrics.audio.sink_error $record
    }
    if ($metrics.capture_error -or (Test-PermissionError "$($metrics.status) $($metrics.audio.sink_error)")) {
        $lostCapture = $metrics.audio.capture_failure_reason -in @('source_ring_overrun','source_stopped',
            'source_read','invalid_pcm','partial_pcm_frame','capture_fifo_overrun','capture_window_incomplete')
        $unavailable = !$lostCapture -and ((Test-PermissionError $metrics.capture_error) -or
            ($metrics.capture_input_frames -eq 0 -or $metrics.audio.capture_samples -eq 0))
        return Result $(if ($unavailable) { 'BLOCKED' } else { 'FAIL' }) "摄像头或麦克风采集未完成 $($metrics.capture_error)" $record
    }
    if ($metrics.stopped) { return Result BLOCKED '采集由用户提前结束' $record }
    $audio = $metrics.audio
    $inputPcm = $audio.capture_input
    $captureFifo = $audio.capture_fifo
    $record.evidence_limits = @{ minimum_capture_frames = 180; minimum_capture_fps = 29.1; maximum_reported_capture_window_ms = 8250
        minimum_capture_audio_seconds = 6; minimum_recovered_audio_seconds = 6; packet_p95_ms = 250; software_av_p95_ms = 80 }
    $integrity = $metrics.recovered -and $metrics.metrics_only -and $metrics.written -eq $false -and
        $metrics.source_kind -eq 'qt-camera' -and $metrics.qt_platform -eq 'windows' -and $metrics.tx_sha256 -and
        $metrics.tx_sha256 -eq $metrics.rx_sha256 -and $metrics.packet_frames -gt 0 -and $metrics.packet_errors -eq 0 -and
        $metrics.submitted_packet_frames -eq $metrics.packet_frames
    $picture = $metrics.playback_kept_up -and $metrics.capture_device_window_ms -gt 0 -and $metrics.capture_device_window_ms -le 8250 -and
        $metrics.capture_input_frames -ge 180 -and $metrics.capture_frames -ge 180 -and $metrics.capture_input_fps -ge 29.1 -and
        $metrics.capture_input_width -gt 0 -and $metrics.capture_input_height -gt 0 -and $metrics.capture_overwritten_frames -eq 0 -and
        $metrics.capture_rate_limited_frames -eq 0 -and $metrics.video_nonmonotonic_pts_count -eq 0 -and
        $metrics.capture_video_timestamps.boundary_frames -eq 1 -and $metrics.capture_input_frames -eq $metrics.capture_frames -and
        $metrics.capture_video_timestamps.received_pts.count -eq $metrics.decoded_frames -and
        $metrics.capture_discarded_at_close_frames -eq 0 -and $metrics.capture_frames -eq $metrics.encoded_frames -and
        $metrics.encoded_frames -eq $metrics.decoded_frames -and
        $metrics.decoded_frames -eq $metrics.presented_frames -and $metrics.decoded_preview_width -gt 0 -and $metrics.decoded_preview_height -gt 0
    $sound = $audio.sink -eq 'qt-audio-output' -and $audio.capture_samples -ge (6 * $audio.capture_rate_hz) -and
        $audio.capture_target_samples -eq (8 * $audio.capture_rate_hz) -and $audio.capture_samples -eq $audio.capture_target_samples -and
        $audio.decoded_sample_frames -ge (6 * $audio.sample_rate_hz) -and $audio.decoded_sample_frames -eq $audio.played_sample_frames -and
        $audio.sink_processed_sample_frames -eq $audio.decoded_sample_frames -and
        $audio.decoded_pcm_sha256 -and $audio.decoded_pcm_sha256 -eq $audio.played_pcm_sha256 -and
        $audio.underruns -eq 0 -and $audio.missing_timestamp_samples -eq 0 -and $audio.overlap_timestamp_samples -eq 0 -and
        $audio.dropped_sample_frames -eq 0 -and $audio.silence_sample_frames -eq 0 -and
        $audio.sync_samples -gt 0 -and $audio.sync_absolute_p95_ms -le 80
    $capturePcm = $inputPcm.source -eq 'qt-audio-source' -and !$audio.capture_failure_reason -and
        $inputPcm.overrun_events -eq 0 -and $inputPcm.partial_frame_bytes -eq 0 -and $inputPcm.qt_error -eq 0 -and
        $inputPcm.frames_read -eq $captureFifo.submitted_frames -and
        $captureFifo.admitted_frames -eq $audio.capture_samples -and $captureFifo.dequeued_frames -eq $audio.capture_samples -and
        $captureFifo.encoder_accepted_frames -eq $audio.capture_samples -and
        $captureFifo.rejected_frames -eq 0 -and $captureFifo.discarded_at_close_frames -eq 0
    $packetDelay = $metrics.packet_p95_ms -le 250
    $record.acceptance_checks = @{ integrity = $integrity; picture = $picture; sound = $sound; capture_pcm = $capturePcm; packet_p95 = $packetDelay }
    if ($metrics.capture_sustained_overrate) {
        return Result FAIL "摄像头输入持续超过当前配置的 $($metrics.capture_rate_ceiling_fps) fps 上限" $record
    }
    if ($record.process.exit -ne 0 -or $record.process.timed_out -or -not ($integrity -and $picture -and $sound -and $capturePcm -and $packetDelay)) {
        return Result FAIL '实际双轨恢复、覆盖、连续性或软件时序未通过' $record
    }
    $confirm = Read-Host '看到图卡移动且耳机里听到标记输入 BOTH，少一项输入 FAIL，回车留待确认'
    $record.marker_confirmation = $confirm
    $record.marker_response_at = [DateTimeOffset]::Now.ToString('o')
    if ($confirm -ceq 'BOTH') { return Result PASS '实体双轨指标通过，用户确认画面与声音标记' $record }
    if ($confirm -ceq 'FAIL') { return Result FAIL '用户未看到画面标记或未听到恢复标记' $record }
    Result BLOCKED '实体双轨指标通过，现场图卡和声音标记待确认' $record
}

function Test-DisplayMode([switch]$SummaryOnly) {
    if (-not (Test-Path -LiteralPath $probe -PathType Leaf)) { return Result BLOCKED '缺少 DXGI 显示探针' }
    $csv = Join-Path $run 'primary-vblank.csv'
    $job = Run-Tool $probe @('refresh',$csv,'3') 'display-refresh' 12 'windows' -SummaryOnly:$SummaryOnly
    $info = if ($job.stdout) { ConvertFrom-StringData $job.stdout }
    $record = [ordered]@{ display = $info; measurement = $job; sampled_vblank_hz = $null }
    try {
        $samples = @(if (Test-Path -LiteralPath $csv -PathType Leaf) { Import-Csv -LiteralPath $csv })
    } finally {
        if ($SummaryOnly) { [IO.File]::Delete($csv) }
    }
    if ($job.exit -ne 0 -or $job.timed_out -or $info.RemoteSession -ne '0') {
        return Result BLOCKED 'DXGI 本机主屏、直接桌面或垂直消隐数据不可用' $record
    }
    if ($samples.Count -lt 2 -or [double]$info.QpcFrequency -le 0 -or [long]$samples[-1].vblank_qpc -le [long]$samples[0].vblank_qpc) {
        return Result BLOCKED '显示时钟采样不足' $record
    }
    $record.sampled_vblank_hz = [Math]::Round(($samples.Count - 1) * [double]$info.QpcFrequency /
        ([long]$samples[-1].vblank_qpc - [long]$samples[0].vblank_qpc), 3)
    $record.active_refresh_hz = if ([double]$info.TargetRefreshDenominator -gt 0) {
        [double]$info.TargetRefreshNumerator / [double]$info.TargetRefreshDenominator
    } else { [double]$info.DisplayHz }
    Result PASS "主屏 $($info.DisplayWidth)×$($info.DisplayHeight)，垂直消隐采样 $($record.sampled_vblank_hz) Hz" $record
}

function Test-NativeDisplay([string]$Preset, [switch]$Timing, [switch]$SummaryOnly) {
    $scope = if ($Timing) { 'display-timing' } else { 'display-content' }
    $output = Join-Path $run "$scope-run"
    $params = @('-NoProfile','-File',(Join-Path $PSScriptRoot 'verify-m7.ps1'),'-Display','-Preset',$Preset,
        '-Seconds','12','-AppDir',$appPath,'-OutputDir',$output)
    if ($Timing) { $params += '-MonitorTiming' }
    if (Test-Path -LiteralPath $output) { throw "测量目录已存在 $output" }
    try {
        $job = Run-Tool $pwsh $params $scope 480 'windows' -Visible -SummaryOnly:$SummaryOnly
        $summary = Read-Json (Join-Path $output 'summary.json')
    } finally {
        if ($SummaryOnly -and (Test-Path -LiteralPath $output -PathType Container)) {
            $work = Get-Item -LiteralPath $output
            if ($work.Parent.FullName -ne (Get-Item -LiteralPath $run).FullName -or
                ($work.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "测量目录不在当前验收目录 $output" }
            foreach ($file in (Get-ChildItem -LiteralPath $work.FullName -File -Force)) { [IO.File]::Delete($file.FullName) }
            [IO.Directory]::Delete($work.FullName)
        }
    }
    if ($SummaryOnly) { $job.stdout = '' }
    $record = [ordered]@{ preset = $Preset; duration_seconds = 12; application = $summary.Stream
        preview_client_width_px = $summary.Display.ClientWidth; preview_client_height_px = $summary.Display.ClientHeight
        decoded_fixture_ids = $summary.DecodedMarkerCheck; os_composition_or_desktop_ids = if ($Timing) { $summary.MonitorTiming } else { $summary.Observed }
        measurement_verdict = $summary.Verdict; physical_pixels_measured = $false; summary = $summary; process = $job }
    $targetVerdict = if ($Timing) { 'timing-only' } else { 'pass' }
    if ($job.exit -eq 0 -and -not $job.timed_out -and $summary.Verdict -eq $targetVerdict -and
        $summary.Stream.RealtimePassed -and $record.preview_client_width_px -and $record.preview_client_height_px) {
        return Result PASS $(if ($Timing) { '应用绘制及可见窗口中的垂直消隐采样通过' } else { '恢复内容 ID 与桌面采样的逐帧 ID 通过' }) $record
    }
    if ($summary.Stream.RealtimePassed -and $summary.Verdict -eq 'observer-limited') {
        return Result BLOCKED '采样存在合并更新或未读到的编号，桌面内容待复测' $record
    }
    if ((Test-PermissionError "$($summary.ProbeError) $($job.stderr)") -or
        ($summary.Stream.RealtimePassed -and $summary.Verdict -eq 'inconclusive')) {
        return Result BLOCKED 'inconclusive，桌面观测的访问受限、格式不支持或有效采样不足' $record
    }
    Result FAIL '原生应用绘制或指定的显示测量未通过' $record
}

function Invoke-DisplayChecks([switch]$ContentOnly, [switch]$SummaryOnly) {
    $prompt = if ($ContentOnly) { '输入 DISPLAY 启动桌面编号短测，回车跳过' } else { '输入 DISPLAY 启动两段短测，回车跳过' }
    if ((Read-Host "将项目所在主屏清空并保持窗口可见。$prompt") -cne 'DISPLAY') {
        Check 'display-mode' { Result BLOCKED '用户跳过可见桌面测量' }
        return
    }
    Check 'display-mode' { Test-DisplayMode -SummaryOnly:$SummaryOnly }
    $modeInfo = $checks['display-mode'].evidence
    if ($checks['display-mode'].verdict -ne 'PASS') { return }
    $screen = $modeInfo.display
    $eligible4k = [int]$screen.DisplayWidth -ge 3840 -and [int]$screen.DisplayHeight -ge 2160 -and
        [int]$screen.SignalWidth -ge 3840 -and [int]$screen.SignalHeight -ge 2160 -and
        $modeInfo.active_refresh_hz -ge 119 -and $modeInfo.sampled_vblank_hz -ge 116.4
    if (-not $eligible4k) {
        Check 'display-4k120' { Result BLOCKED '当前主屏的桌面模式、有效信号或刷新采样未满足 4K120 条件' $modeInfo }
    }
    $longSide = [Math]::Max([int]$screen.DisplayWidth, [int]$screen.DisplayHeight)
    $shortSide = [Math]::Min([int]$screen.DisplayWidth, [int]$screen.DisplayHeight)
    if (-not $ffmpeg -or -not $ffprobe -or $longSide -lt 1280 -or $shortSide -lt 720 -or
        $modeInfo.active_refresh_hz -lt 59 -or $modeInfo.sampled_vblank_hz -lt 58.2) {
        Check 'display-content' { Result BLOCKED '720p60 当前模式或 FFmpeg/FFprobe 条件不足' $modeInfo }
        return
    }
    $preset = if ($eligible4k) { '2160p120' } else { '720p60' }
    if ($ContentOnly) {
        Check 'display-content' { Test-NativeDisplay $preset -SummaryOnly:$SummaryOnly }
        return
    }
    Check 'display-timing' { Test-NativeDisplay $preset -Timing }
    $timing = $checks['display-timing']
    if ($timing.verdict -eq 'BLOCKED' -and (Test-PermissionError "$($timing.evidence.summary.ProbeError) $($timing.evidence.process.stderr)")) {
        Check 'display-content' { Result BLOCKED '同次会话的显示探针已返回访问拒绝' }
        return
    }
    Check 'display-content' { Test-NativeDisplay $preset }
    if ($eligible4k) {
        Check 'display-4k120' {
            $timing = $checks['display-timing']
            $content = $checks['display-content']
            $verdict = if ('FAIL' -in ($timing.verdict, $content.verdict)) { 'FAIL' } elseif
                ($timing.verdict -eq 'PASS' -and $content.verdict -eq 'PASS') { 'PASS' } else { 'BLOCKED' }
            Result $verdict '4K120 输出模式下的缩放预览测量，含应用绘制、垂直消隐采样与桌面逐帧 ID' @{
                mode = $modeInfo; timing = 'display-timing.json'; content = 'display-content.json'; physical_pixels_measured = $false }
        }
    }
}
