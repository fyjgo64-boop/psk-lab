# PowerShell 7. Use a fresh output directory so previous measurements remain available.
[CmdletBinding(DefaultParameterSetName = 'Startup')]
param(
    [string]$AppDir,
    [Parameter(Mandatory)]
    [string]$OutputDir,
    [Parameter(Mandatory, ParameterSetName = 'Startup')]
    [switch]$Startup,
    [Parameter(Mandatory, ParameterSetName = 'Startup')]
    [string]$Source,
    [Parameter(Mandatory, ParameterSetName = 'Display')]
    [switch]$Display,
    [Parameter(ParameterSetName = 'Display')]
    [ValidateSet('720p60', '2160p120')]
    [string]$Preset = '720p60',
    [Parameter(ParameterSetName = 'Display')]
    [switch]$MonitorTiming,
    [Parameter(ParameterSetName = 'Display')]
    [ValidateRange(4, 300)]
    [int]$Seconds
)

$ErrorActionPreference = 'Stop'
$labRoot = Split-Path -Path $PSScriptRoot -Parent
if (-not $AppDir) {
    $AppDir = if (Test-Path -LiteralPath (Join-Path $labRoot 'PSKLab.exe')) { $labRoot } else { Join-Path $labRoot 'build/release' }
}
$labBin = (Resolve-Path -LiteralPath $AppDir).Path
$labApp = (Resolve-Path -LiteralPath (Join-Path $labBin 'PSKLab.exe')).Path
$labFfprobe = (Get-Command ffprobe -ErrorAction Stop).Source
$labOutput = [IO.Path]::GetFullPath($OutputDir, (Get-Location).Path)
$null = New-Item -Path $labOutput -ItemType Directory -ErrorAction Stop

function Invoke-RecordedProcess([string]$Executable, [string[]]$Arguments, [string]$Name, [int]$Timeout, [string]$Platform = '') {
    $info = [Diagnostics.ProcessStartInfo]::new($Executable)
    $info.WorkingDirectory = $labOutput
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.Environment['TEMP'] = $labOutput
    $info.Environment['TMP'] = $labOutput
    $info.Environment['CUDA_CACHE_DISABLE'] = '1'
    if ($Platform) { $info.Environment['QT_QPA_PLATFORM'] = $Platform }
    if ($Platform -ne 'windows') { $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden }
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $started = [DateTimeOffset]::Now
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $timedOut = -not $process.WaitForExit($Timeout * 1000)
        if ($timedOut) { $process.Kill($true); $process.WaitForExit() }
        $clock.Stop()
        $output = $stdout.GetAwaiter().GetResult()
        $output | Set-Content -LiteralPath (Join-Path $labOutput "$Name.stdout.txt")
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $labOutput "$Name.stderr.txt")
        [pscustomobject]@{
            Started = $started.ToString('o'); WallMs = [Math]::Round($clock.Elapsed.TotalMilliseconds, 3)
            Exit = $process.ExitCode; TimedOut = $timedOut; Stdout = $output
        }
    }
    finally { $process.Dispose() }
}

function Read-StreamResult([string]$Name, [string]$Target, [hashtable]$Profile, [int]$Duration, $Run, [string]$Platform) {
    if (-not (Test-Path -LiteralPath "$Target.json" -PathType Leaf)) { return }
    $metrics = Get-Content -LiteralPath "$Target.json" -Raw | ConvertFrom-Json
    $hash = $null
    $track = $null
    if ($metrics.written -and (Test-Path -LiteralPath $Target -PathType Leaf)) {
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $Target).Hash.ToLowerInvariant()
        $inspect = Invoke-RecordedProcess $labFfprobe @('-v', 'error', '-select_streams', 'v:0', '-count_packets',
            '-show_entries', 'stream=codec_name,width,height,r_frame_rate,nb_read_packets', '-of', 'json', $Target) "$Name.ffprobe" 45
        if ($inspect.Exit -eq 0 -and -not $inspect.TimedOut) { $track = ($inspect.Stdout | ConvertFrom-Json).streams | Select-Object -First 1 }
    }
    $expected = $Profile.Fps * $Duration
    $hashOk = $hash -and $hash -eq $metrics.sha256 -and $hash -eq $metrics.tx_sha256 -and $hash -eq $metrics.rx_sha256
    $mkvOk = $track -and $track.codec_name -eq $Profile.Codec -and $track.width -eq $Profile.Width `
        -and $track.height -eq $Profile.Height -and $track.r_frame_rate -eq "$($Profile.Fps)/1" -and $track.nb_read_packets -eq $expected
    $integrity = $hashOk -and $mkvOk -and $metrics.encoded_frames -eq $expected -and $metrics.decoded_frames -eq $expected `
        -and $metrics.packet_errors -eq 0 -and $metrics.submitted_packet_frames -eq $metrics.packet_frames
    [ordered]@{
        Case = $Name; Start = $Run.Started; LauncherExit = $Run.Exit; LauncherWallMs = $Run.WallMs; Platform = $metrics.qt_platform
        ExpectedFrames = $expected; Encoded = $metrics.encoded_frames; Decoded = $metrics.decoded_frames; Painted = $metrics.presented_frames
        MkvPackets = $track.nb_read_packets; SHA256 = $hash; SHA256Verified = [bool]$hashOk; OutputVerified = [bool]$mkvOk
        IntegrityPassed = [bool]$integrity; RejectedPackets = $metrics.packet_errors; PreviewQueueDrops = $metrics.preview_dropped_frames
        EncodeFirstMs = $metrics.encoded_first_bytes_ms; LinkToFirstDecodeMs = $metrics.first_bytes_to_first_picture_ms
        FirstPaintMs = $metrics.first_presented_ms; CommunicationP95Ms = $metrics.packet_p95_ms; PlaybackFps = $metrics.presentation_fps
        DecodedFps = $metrics.decoded_fps_span; StreamWallMs = $metrics.wall_ms; ApplicationRealtime = $metrics.playback_kept_up
        RealtimePassed = $Run.Exit -eq 0 -and -not $Run.TimedOut -and $integrity -and $metrics.playback_kept_up -and $metrics.qt_platform -eq $Platform
    }
}

function New-MarkedSource([hashtable]$Profile) {
    $width = $Profile.Width
    $height = $Profile.Height
    $fps = $Profile.Fps
    $pattern = "testsrc2=size=${width}x${height}:rate=$fps"
    # 32 cells encode the 0xA6 prefix, 16-bit frame number, and an 8-bit check value.
    $bits = 'if(lt(X,8),mod(floor(166/pow(2,7-X)),2),if(lt(X,24),mod(floor(N/pow(2,23-X)),2),mod(floor(mod(N*73+floor(N/256)*29+199,256)/pow(2,31-X)),2)))'
    $marker = "nullsrc=size=32x2:rate=$fps,geq=lum='16+219*$bits':cb=128:cr=128"
    $graph = '[0:v]format=nv12,hwupload[base];[1:v]scale={0}:{1}:flags=neighbor,format=nv12,hwupload[tag];[base][tag]overlay_cuda=x={2}:y={3}[marked]' -f `
        ($width * 2 / 5), ($height / 15), ($width / 20), ($height / 20)
    $target = Join-Path $labOutput 'marked-source.mp4'
    $run = Invoke-RecordedProcess $labFfmpeg @('-hide_banner', '-loglevel', 'error', '-nostdin', '-init_hw_device', 'cuda=psk:0',
        '-filter_hw_device', 'psk', '-f', 'lavfi', '-i', $pattern, '-f', 'lavfi', '-i', $marker, '-filter_complex', $graph,
        '-map', '[marked]', '-t', $Profile.FixtureSeconds, '-an', '-c:v', 'hevc_nvenc', '-preset', 'p1', '-b:v', '14M',
        '-g', $fps, '-bf', '0', $target) 'fixture' 240
    if ($run.Exit -ne 0 -or $run.TimedOut) { throw "Creating the marked video failed. See $labOutput\fixture.stderr.txt." }
    return $target
}

function Test-RecoveredMarkers([string]$Target, [int]$Period, [int]$Expected) {
    $raw = Join-Path $labOutput 'decoded-marker-strips.gray'
    $filter = 'scale_cuda=480:270:format=nv12,hwdownload,format=nv12,crop=192:2:24:22,format=gray'
    $run = Invoke-RecordedProcess $labFfmpeg @('-hide_banner', '-loglevel', 'error', '-nostdin',
        '-hwaccel', 'cuda', '-hwaccel_output_format', 'cuda', '-i', $Target,
        '-an', '-vf', $filter, '-fps_mode', 'passthrough', '-c:v', 'rawvideo', '-threads', '1', '-f', 'rawvideo', $raw) 'decoded-markers' 180
    if ($run.Exit -ne 0 -or $run.TimedOut) { return [ordered]@{ Frames = 0; Errors = $null; Passed = $false } }
    $data = [IO.File]::ReadAllBytes($raw)
    $stride = 192 * 2
    $frames = [int][Math]::Floor($data.Length / $stride)
    $errors = 0
    for ($frame = 0; $frame -lt $frames; ++$frame) {
        $id = $frame % $Period
        $checkByte = ($id * 73 + ($id -shr 8) * 29 + 199) -band 255
        $code = (0xA6L -shl 24) -bor ($id -shl 8) -bor $checkByte
        for ($cell = 0; $cell -lt 32; ++$cell) {
            $value = $data[$frame * $stride + 3 + 6 * $cell]
            $bit = ($code -shr (31 - $cell)) -band 1
            if (($bit -eq 0 -and $value -ge 64) -or ($bit -eq 1 -and $value -le 192)) { ++$errors; break }
        }
    }
    [ordered]@{ Frames = $frames; Errors = $errors; Passed = $errors -eq 0 -and $data.Length -eq $Expected * $stride }
}

function Read-DisplayResult([string]$Log, [int]$Period, [int]$Expected, [double]$QpcFrequency) {
    $capture = @(Import-Csv -LiteralPath $Log)
    $valid = @($capture | Where-Object { [int]$_.marker_id -ge 0 -and [int]$_.marker_id -lt $Period })
    if ($valid.Length -lt 2 -or $QpcFrequency -le 0) { return }
    $first = $valid[0]
    $last = $valid[-1]
    $previous = [int]$first.marker_id
    $position = $previous
    $lastTick = [long]$first.qpc_ticks
    $gaps = [Collections.Generic.List[double]]::new()
    $extraUpdates = 0
    $invalid = 0
    $start = [long]$first.qpc_ticks
    $end = [long]$last.qpc_ticks
    $ordered = $true
    foreach ($row in $capture) {
        $tick = [long]$row.qpc_ticks
        $id = [int]$row.marker_id
        # Retain an upper bound even for updates around the first and last observed markers.
        $extraUpdates += [Math]::Max(0, [int]$row.accumulated_frames - 1)
        if ($tick -le $start -or $tick -gt $end) { continue }
        if ($id -lt 0 -or $id -ge $Period) { ++$invalid; continue }
        if ($id -eq $previous) { continue }
        $jump = ($id - $previous + $Period) % $Period
        if ($jump -gt $Period / 2 -or $tick -le $lastTick) { $ordered = $false; break }
        $position += $jump
        $gaps.Add(1000 * ($tick - $lastTick) / $QpcFrequency)
        $lastTick = $tick
        $previous = $id
    }
    if ($gaps.Count -eq 0 -or $position -ge $Expected -or -not $ordered) { return }
    $gaps.Sort()
    $observed = $gaps.Count + 1
    $missing = $Expected - $observed
    [ordered]@{
        FirstMarkerMs = [double]$first.process_elapsed_ms; Observed = $observed; Missing = $missing
        BeforeFirst = [int]$first.marker_id; Within = $position - [int]$first.marker_id + 1 - $observed; AfterLast = $Expected - 1 - $position
        ExtraDesktopUpdates = $extraUpdates; InvalidBetweenMarkers = $invalid
        MissingBeyondObserverBacklog = [Math]::Max(0, $missing - $extraUpdates - $invalid)
        Fps = [Math]::Round($gaps.Count * $QpcFrequency / ($lastTick - $start), 3)
        GapP95Ms = [Math]::Round($gaps[[Math]::Ceiling(0.95 * $gaps.Count) - 1], 3)
        GapMaxMs = [Math]::Round($gaps[$gaps.Count - 1], 3)
    }
}

function Read-DisplayTiming([string]$Log, [double]$QpcFrequency) {
    $samples = @(Import-Csv -LiteralPath $Log)
    if ($samples.Count -lt 2 -or $QpcFrequency -le 0) { return }
    $refreshes = $samples.Count - 1
    $elapsed = ([long]$samples[-1].vblank_qpc - [long]$samples[0].vblank_qpc) / $QpcFrequency
    if ($elapsed -le 0) { return }
    $timing = [ordered]@{
        Samples = $samples.Count; VBlankIntervals = $refreshes; Seconds = [Math]::Round($elapsed, 3)
        SampledVBlankHz = [Math]::Round($refreshes / $elapsed, 3)
    }
    if ($samples[0].PSObject.Properties['window_state']) {
        $stateNames = 'unavailable', 'visible', 'minimized', 'cloaked'
        $timing.WindowTransitions = @(for ($i = 0; $i -lt $samples.Count; ++$i) {
            $row = $samples[$i]
            if ($i -gt 0 -and $row.window_state -eq $samples[$i - 1].window_state `
                -and $row.preview_foreground -eq $samples[$i - 1].preview_foreground) { continue }
            [ordered]@{ AtMs = [double]$row.process_elapsed_ms; State = $stateNames[[int]$row.window_state]; Foreground = $row.preview_foreground -eq '1' }
        })
    }
    return $timing
}

$summary = [ordered]@{
    Created = [DateTimeOffset]::Now.ToString('o'); WindowsBootAgeSeconds = [Math]::Round([Environment]::TickCount64 / 1000)
    App = $labApp; AppSHA256 = (Get-FileHash -LiteralPath $labApp).Hash.ToLowerInvariant()
}
$summaryFile = Join-Path $labOutput 'summary.json'
if ($Startup) {
    $inputPath = (Resolve-Path -LiteralPath $Source).Path
    $profile = @{ Width = 640; Height = 360; Fps = 30; Codec = 'hevc' }
    $summary.Source = $inputPath
    $summary.SourceSHA256 = (Get-FileHash -LiteralPath $inputPath).Hash.ToLowerInvariant()
    $summary.Protocol = 'Two new processes, no explicit warmup before the first, Qt offscreen'
    $trials = foreach ($trial in 'first', 'repeat') {
        $target = Join-Path $labOutput "startup-$trial.mkv"
        $run = Invoke-RecordedProcess $labApp @('--live', $inputPath, $target, 'hevc', '360', '30', '4', '900', '4',
            'preview', 'gpu-input', 'fixed') "startup-$trial" 45 'offscreen'
        @{ Name = $trial; Target = $target; Run = $run }
    }
    $summary.Trials = @(foreach ($trial in $trials) {
        $row = Read-StreamResult $trial.Name $trial.Target $profile 4 $trial.Run 'offscreen'
        if ($row) { $row } else {
            @{ Case = $trial.Name; LauncherExit = $trial.Run.Exit; Start = $trial.Run.Started; RealtimePassed = $false; ReportMissing = $true }
        }
    })
    $summary | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $summaryFile
    if ($summary.Trials | Where-Object { -not $_.RealtimePassed }) { throw "A startup trial missed the existing realtime criteria. See $summaryFile." }
    Get-Content -LiteralPath $summaryFile
    return
}

$labProbe = (Resolve-Path -LiteralPath (Join-Path $labBin 'psklab_display_probe.exe')).Path
$labFfmpeg = (Get-Command ffmpeg -ErrorAction Stop).Source
$profile = if ($Preset -eq '2160p120') {
    @{ Width = 3840; Height = 2160; Fps = 120; Codec = 'av1'; Kbps = 8000; MSps = 24; FixtureSeconds = 23; Duration = 120 }
} else {
    @{ Width = 1280; Height = 720; Fps = 60; Codec = 'hevc'; Kbps = 1800; MSps = 8; FixtureSeconds = 10; Duration = 60 }
}
if (-not $Seconds) { $Seconds = $profile.Duration }
$period = $profile.Fps * $profile.FixtureSeconds
$expected = $profile.Fps * $Seconds
$inputPath = New-MarkedSource $profile
$target = Join-Path $labOutput 'received.mkv'
$probeMode = if ($MonitorTiming) { 'timing' } else { 'desktop' }
$desktopLog = Join-Path $labOutput "$probeMode.csv"
$timeout = [Math]::Max(45, 2 * $Seconds + 30)
Write-Host "Measuring $Preset on the primary Windows display for $Seconds seconds. Keep the preview visible."
$run = Invoke-RecordedProcess $labProbe @($probeMode, $desktopLog, $timeout, $labApp, '--live', $inputPath, $target,
    $profile.Codec, $profile.Height, $profile.Fps, $Seconds, $profile.Kbps, $profile.MSps, 'preview', 'gpu-input', 'loop', 'fixed') `
    'display-probe' ($timeout + 10) 'windows'
$metadata = ConvertFrom-StringData $run.Stdout
$summary.Protocol = if ($MonitorTiming) { 'DXGI WaitForVBlank, DWM refresh ratio, and visible Qt preview without desktop capture' } else {
    'Windows DXGI desktop duplication, numbered frames embedded in the source video'
}
$summary.Preset = $Preset
$summary.Seconds = $Seconds
$summary.SourceSHA256 = (Get-FileHash -LiteralPath $inputPath).Hash.ToLowerInvariant()
$summary.ProbeSHA256 = (Get-FileHash -LiteralPath $labProbe).Hash.ToLowerInvariant()
$summary.ProbeExit = $run.Exit
$summary.ProbeTimedOut = $run.TimedOut
$summary.ProbeError = (Get-Content -LiteralPath (Join-Path $labOutput 'display-probe.stderr.txt') -Raw).Trim()
$summary.Display = $metadata
$summary.Stream = if ($metadata.ContainsKey('ChildExit')) {
    $streamRun = [pscustomobject]@{
        Started = $run.Started; WallMs = [double]$metadata.ProcessWallMs
        Exit = [long]$metadata.ChildExit; TimedOut = $run.TimedOut -or $metadata.ChildExit -eq '124'
    }
    Read-StreamResult 'native-stream' $target $profile $Seconds $streamRun 'windows'
}
$summary.DecodedMarkerCheck = if ($summary.Stream -and $summary.Stream.IntegrityPassed) { Test-RecoveredMarkers $target $period $expected }
if ($run.Exit -eq 0 -and (Test-Path -LiteralPath $desktopLog -PathType Leaf)) {
    if ($MonitorTiming) { $summary.MonitorTiming = Read-DisplayTiming $desktopLog ([double]$metadata.QpcFrequency) }
    else { $summary.Observed = Read-DisplayResult $desktopLog $period $expected ([double]$metadata.QpcFrequency) }
}
$summary.Verdict = if ($metadata.RemoteSession -ne '0' -or -not $summary.DecodedMarkerCheck.Passed) {
    'inconclusive'
} elseif ($MonitorTiming -and $summary.MonitorTiming) {
    'timing-only'
} elseif (-not $summary.Observed) {
    'inconclusive'
} elseif ($summary.Observed.Missing -eq 0 -and $summary.Observed.Fps -ge 0.97 * $profile.Fps -and $summary.Observed.Fps -le 1.05 * $profile.Fps) {
    'pass'
} elseif ($summary.Observed.MissingBeyondObserverBacklog -gt 0 -or $summary.Observed.Missing -eq 0) {
    'missed-display-target'
} else {
    'inconclusive'
}
$summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $summaryFile
Get-Content -LiteralPath $summaryFile
$expectedVerdict = if ($MonitorTiming) { 'timing-only' } else { 'pass' }
if ($summary.Verdict -ne $expectedVerdict -or -not $summary.Stream.RealtimePassed) { throw "The native stream or requested display measurement missed acceptance. See $summaryFile." }
