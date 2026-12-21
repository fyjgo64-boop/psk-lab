[CmdletBinding()]
param(
    [string]$AppDir,
    [string]$OutputDir = '.local/verify-signal',
    [string]$FixtureDir,
    [string]$Python = 'python.exe',
    [switch]$Coverage,
    [switch]$Sustained,
    [ValidateSet('all', '720p60', '2160p120')]
    [string]$Preset = 'all',
    [ValidateRange(4, 3600)]
    [int]$RoutineSeconds = 300,
    [ValidateRange(4, 3600)]
    [int]$ChallengeSeconds = 120
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (-not $AppDir) {
    $AppDir = if (Test-Path -LiteralPath (Join-Path $root 'PSKLab.exe')) { $root } else { 'build/signal-release' }
}
$app = Join-Path ([IO.Path]::GetFullPath([IO.Path]::Combine($root, $AppDir))) 'PSKLab.exe'
$output = [IO.Path]::GetFullPath([IO.Path]::Combine($root, $OutputDir))
if ($output -notlike 'D:\*') { throw 'Store verification outputs on D:.' }
if (Test-Path -LiteralPath $output) { throw 'Choose a new OutputDir to preserve prior results.' }
if (-not (Test-Path -LiteralPath $app -PathType Leaf)) { throw "PSKLab.exe not found at $app." }
if (-not ($Coverage -or $Sustained)) { $Coverage = $true }
$ffmpeg = (Get-Command ffmpeg -ErrorAction Stop).Source
$ffprobe = (Get-Command ffprobe -ErrorAction Stop).Source
$validator = Join-Path $PSScriptRoot 'verify-signal.py'
[void](Get-Command $Python -ErrorAction Stop)
[void](New-Item -ItemType Directory -Path $output)
$env:TEMP = $output
$env:TMP = $output
$env:QT_QPA_PLATFORM = 'offscreen'
if (-not $env:QT_QPA_FONTDIR) { $env:QT_QPA_FONTDIR = Join-Path $env:WINDIR 'Fonts' }

function Invoke-Lab([string]$Name, [string[]]$Arguments, [int]$TimeoutSeconds = 60) {
    $info = [Diagnostics.ProcessStartInfo]::new($app)
    $info.UseShellExecute = $false
    $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $info.RedirectStandardError = $true
    foreach ($item in $Arguments) { $info.ArgumentList.Add($item) }
    $process = [Diagnostics.Process]::Start($info)
    $stderr = $process.StandardError.ReadToEndAsync()
    try {
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            $process.Kill($true)
            $process.WaitForExit()
            throw "Timed out in $Name."
        }
        return $process.ExitCode
    } finally {
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $output "$Name.stderr.txt") -Encoding utf8
        $process.Dispose()
    }
}

function Test-Snapshot([string]$File, [string]$Business, [string]$Mode, $Rate, $Packets, [switch]$Rejected) {
    if (-not (Test-Path -LiteralPath $File -PathType Leaf)) { return $false }
    $flags = @()
    if ($Rejected) { $flags += '--rejected' }
    & $Python $validator snapshot $File $Business $Mode $Rate $Packets @flags | Out-Host
    return $LASTEXITCODE -eq 0
}

function Read-Json([string]$Path) {
    Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
}

function New-VideoSource($Profile) {
    if ($FixtureDir) {
        $existing = [IO.Path]::GetFullPath([IO.Path]::Combine($root, $FixtureDir, "input-$($Profile.key).mp4"))
        if (-not (Test-Path -LiteralPath $existing -PathType Leaf)) { throw "Missing video fixture $existing." }
        return $existing
    }
    $source = Join-Path $output "input-$($Profile.key).mp4"
    $pattern = "testsrc2=size=$($Profile.width)x$($Profile.height):rate=$($Profile.fps)"
    & $ffmpeg -hide_banner -v error -nostdin -y -f lavfi -i $pattern -t $Profile.fixture -an `
        -c:v hevc_nvenc -preset p1 -b:v 14M -g $Profile.fps -bf 0 $source
    if ($LASTEXITCODE) { throw "Could not generate $source." }
    return $source
}

$smoke = @{ key = '360p30'; width = 640; height = 360; fps = 30; kbps = 900; fs = 4; codec = 'hevc'; fixture = 7 }
$routine = @{ key = '720p60'; width = 1280; height = 720; fps = 60; kbps = 1800; fs = 8; codec = 'hevc'; fixture = 10 }
$challenge = @{ key = '2160p120'; width = 3840; height = 2160; fps = 120; kbps = 8000; fs = 24; codec = 'av1'; fixture = 23 }
$videoRows = [Collections.Generic.List[object]]::new()
function Invoke-VideoCase($Profile, [string]$Source, [int]$Seconds, [string]$Mode, [bool]$Instrument, [string]$Name) {
    $target = Join-Path $output "$Name.mkv"
    $snapshotPath = "$target.signal.json"
    $arguments = @('--live', $Source, $target, $Profile.codec, $Profile.height, $Profile.fps, $Seconds, $Profile.kbps,
        $Profile.fs, 'preview', 'gpu-input', 'loop', $Mode)
    if ($Instrument) { $arguments += "instrument=$snapshotPath" }
    if ($Instrument -and $Mode -eq 'single') {
        $arguments += @('eye','sync=closed','phase-deg=90','cfo-hz=1700')
    }
    Write-Host "Running $Name for $Seconds s."
    $exit = Invoke-Lab $Name $arguments ([Math]::Max(60, 2 * $Seconds + 30))
    $run = Read-Json "$target.json"
    $hashOk = $false
    $probeOk = $false
    $packets = 0
    if ($run.written -and (Test-Path -LiteralPath $target -PathType Leaf)) {
        $hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
        $hashOk = $hash -eq $run.tx_sha256 -and $hash -eq $run.rx_sha256 -and $hash -eq $run.sha256
        $probe = & $ffprobe -v error -select_streams v:0 -count_packets `
            -show_entries stream=codec_name,width,height,r_frame_rate,nb_read_packets -of json $target | ConvertFrom-Json
        $track = $probe.streams | Select-Object -First 1
        if ($track.nb_read_packets -match '^\d+$') { $packets = [int]$track.nb_read_packets }
        $probeOk = $LASTEXITCODE -eq 0 -and $track.codec_name -eq $Profile.codec -and $track.width -eq $Profile.width `
            -and $track.height -eq $Profile.height -and $track.r_frame_rate -eq "$($Profile.fps)/1"
    }
    $signalOk = -not (Test-Path -LiteralPath $snapshotPath)
    $captured = 0
    $rendered = 0
    $graphPaintPeak = $null
    if ($Instrument) {
        $modeName = if ($Mode -eq 'single') { 'single-carrier' } else { "$Mode-ofdm" }
        $signalOk = Test-Snapshot $snapshotPath 'continuous-video' $modeName ($Profile.fs * 1e6) $run.packet_frames
        if ($signalOk) {
            $snapshot = Read-Json $snapshotPath
            $captured = $snapshot.source_captures
            $rendered = $snapshot.rendered_snapshots
            $graphPaintPeak = $snapshot.view.graph_paint_peak_ms
            $kind = if ($Mode -eq 'single') { 'eye' } else { 'spectrum' }
            $signalOk = $captured -ge 2 * $Seconds -and $rendered -ge 2 * $Seconds `
                -and $captured -le 4 * ($run.wall_ms / 1000 + 1) -and $snapshot.view.kind -eq $kind
            if ($Mode -eq 'single') {
                $signalOk = $signalOk -and $snapshot.view.centers.Count -gt 512 `
                    -and $snapshot.view.before_carrier.measurements.windows -gt 0
            }
        }
    }
    $expected = $Profile.fps * $Seconds
    $pass = $exit -eq 0 -and $hashOk -and $probeOk -and $signalOk -and $packets -eq $expected `
        -and $run.encoded_frames -eq $expected -and $run.decoded_frames -eq $expected -and $run.presented_frames -eq $expected `
        -and $run.playback_kept_up -and $run.preview_dropped_frames -eq 0 -and $run.packet_p95_ms -le 250 `
        -and $run.packet_errors -eq 0 -and $run.submitted_packet_frames -eq $run.packet_frames
    $videoRows.Add([pscustomobject]@{
        Case = $Name; Preset = $Profile.key; Instrument = $Instrument; Mode = $Mode; Pass = $pass; Exit = $exit
        Seconds = $Seconds; Platform = $run.qt_platform; ExpectedFrames = $expected; Encoded = $run.encoded_frames
        Decoded = $run.decoded_frames; Painted = $run.presented_frames; MkvPackets = $packets; PaintedFps = $run.presentation_fps
        PreviewDrops = $run.preview_dropped_frames; Unpainted = $run.unpresented_frames; Rejected = $run.packet_errors
        WireErrors = $run.wire_errors; CommsPackets = $run.packet_frames; WallMbps = $run.effective_wall_bps / 1e6
        PacketP95Ms = $run.packet_p95_ms; PacketPeakMs = $run.packet_peak_ms; FirstPaintMs = $run.first_presented_ms
        HostPeakMiB = $run.host_working_set_peak_bytes / 1MB; VramPeakMiB = $run.device_vram_peak_bytes / 1MB
        SenderPeakBytes = $run.compressed_queue_peak_bytes; Captured = $captured; Rendered = $rendered; GraphPaintPeakMs = $graphPaintPeak
        VideoVerified = $probeOk; SHA256Verified = $hashOk; SnapshotVerified = $signalOk
    })
    $videoRows | Export-Csv -LiteralPath (Join-Path $output 'video-summary.csv') -Encoding utf8
    Write-Host "$Name pass=$pass, painted=$($run.presented_frames), P95=$($run.packet_p95_ms) ms, rendered snapshots=$rendered."
}

$fileRows = @()
$uiPassed = $true
$shortSource = New-VideoSource $smoke
Invoke-VideoCase $smoke $shortSource 4 'fixed' $false 'warmup'
$warmup = $videoRows[0]
if ($warmup.Exit -ne 0 -or -not $warmup.SHA256Verified) { throw 'NVENC/NVDEC warmup failed.' }

if ($Coverage) {
    $ui = Join-Path $output 'ui'
    $uiExit = Invoke-Lab 'ui' @('--instrument-ui', $ui)
    & $Python $validator ui $ui
    $uiPassed = $uiExit -eq 0 -and $LASTEXITCODE -eq 0

    $text = Join-Path $output '发送文本.txt'
    '数字通信仿真，BCD 3199。' | Set-Content -LiteralPath $text -Encoding utf8
    $image = Join-Path $output 'input.png'
    $audio = Join-Path $output 'input.wav'
    & $ffmpeg -v error -nostdin -y -f lavfi -i 'testsrc2=size=320x180:rate=1' -frames:v 1 -threads 1 $image
    if ($LASTEXITCODE) { throw 'Creating the PNG fixture failed.' }
    & $ffmpeg -v error -nostdin -y -f lavfi -i 'sine=frequency=1000:sample_rate=16000' -t 1 -c:a pcm_s16le $audio
    if ($LASTEXITCODE) { throw 'Creating the WAV fixture failed.' }
    $files = @(
        @{ name = 'text'; source = $text; ext = 'txt'; codec = 'raw'; business = 'text-file'; mode = 'single'; snapshotMode = 'single-carrier' }
        @{ name = 'image-eye'; source = $image; ext = 'png'; codec = 'raw'; business = 'image-file'; mode = 'single'; snapshotMode = 'single-carrier' }
        @{ name = 'audio-eye'; source = $audio; ext = 'wav'; codec = 'raw'; business = 'audio-file'; mode = 'single'; snapshotMode = 'single-carrier' }
        @{ name = 'video-eye'; source = $shortSource; ext = 'mp4'; codec = 'hevc'; business = 'video-file'; mode = 'single'; snapshotMode = 'single-carrier' }
        @{ name = 'image'; source = $image; ext = 'png'; codec = 'raw'; business = 'image-file'; mode = 'fixed'; snapshotMode = 'fixed-ofdm' }
        @{ name = 'audio'; source = $audio; ext = 'wav'; codec = 'raw'; business = 'audio-file'; mode = 'adaptive'; snapshotMode = 'adaptive-ofdm' }
        @{ name = 'video-hevc'; source = $shortSource; ext = 'mp4'; codec = 'hevc'; business = 'video-file'; mode = 'fixed'; snapshotMode = 'fixed-ofdm' }
        @{ name = 'video-av1'; source = $shortSource; ext = 'mp4'; codec = 'av1'; business = 'video-file'; mode = 'adaptive'; snapshotMode = 'adaptive-ofdm' }
        @{ name = 'rejected'; source = $text; ext = 'txt'; codec = 'raw'; business = 'text-file'; mode = 'fixed'; snapshotMode = 'fixed-ofdm'; rejected = $true }
    )
    $fileRows = foreach ($fixture in $files) {
        $target = Join-Path $output "$($fixture.name).$($fixture.ext)"
        $snapshotPath = "$target.signal.json"
        $arguments = @('--transfer', $fixture.source, $target, $fixture.codec, '360', '30', '4',
            $fixture.mode, "instrument=$snapshotPath", 'vector')
        if ($fixture.rejected) { $arguments += 'poor-channel' }
        if ($fixture.mode -eq 'single') { $arguments += 'eye' }
        $exit = Invoke-Lab $fixture.name $arguments
        $run = Read-Json "$target.json"
        $observed = Test-Snapshot $snapshotPath $fixture.business $fixture.snapshotMode `
            $run.sample_rate_hz $run.packet_frames -Rejected:([bool]$fixture.rejected)
        $hashOk = $false
        if ($fixture.rejected) {
            $pass = $exit -eq 1 -and -not $run.written -and $run.crc_failed_frames -gt 0 -and -not (Test-Path -LiteralPath $target)
        } else {
            if ($run.written) {
                $hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
                $hashOk = $hash -eq $run.sha256
                if ($fixture.codec -eq 'raw') { $hashOk = $hashOk -and $hash -eq (Get-FileHash -LiteralPath $fixture.source).Hash }
            }
            $pass = $exit -eq 0 -and $hashOk -and $run.payload_bytes -eq $run.recovered_bytes -and $run.crc_failed_frames -eq 0
            if ($fixture.codec -ne 'raw') { $pass = $pass -and $run.nvdec_ok -and $run.decoded_frames -eq 120 }
        }
        [pscustomobject]@{
            Case = $fixture.name; Business = $fixture.business; Mode = $fixture.snapshotMode; Pass = $pass -and $observed
            Exit = $exit; Packets = $run.packet_frames; Rejected = $run.crc_failed_frames; Decoded = $run.decoded_frames
            SHA256Verified = $hashOk; SnapshotVerified = $observed
        }
    }
    $fileRows | Export-Csv -LiteralPath (Join-Path $output 'file-summary.csv') -Encoding utf8
    # Exercise true receiver observations, including simultaneous events in
    # one packet and a carrier slip that need not destroy the payload.
    $faultSource = Join-Path $output 'vector-input.txt'
    [IO.File]::WriteAllText($faultSource, ('位同步 OFDM 10110010 abcdef' * 191))
    $priorDirectory = $env:PSKLAB_EXPERIMENT_DIR
    try {
        foreach ($trial in @(
            @{ name='slip'; options=@('adaptive','sync=closed','phase-step=65','vector-trigger=loss'); triggers=@('失锁') }
            @{ name='rotated'; options=@('single','psk=4','sync=open','phase-deg=90','vector-trigger=0.1'); triggers=@('码元误判','EVM 超限','首次拒收') }
            @{ name='noisy'; options=@('fixed','poor-channel','vector-trigger=reject'); triggers=@('首次拒收') }
        )) {
            $name = 'vector-' + $trial.name
            $env:PSKLAB_EXPERIMENT_DIR = Join-Path $output "$name-m8"
            $target = Join-Path $output "$name.txt"
            $snapshotPath = Join-Path $output "$name.json"
            $arguments = @('--transfer',$faultSource,$target,'raw','360','30','4','experiment','vector',"instrument=$snapshotPath") + $trial.options
            $exit = Invoke-Lab $name $arguments
            $expectedExit = if ($trial.name -eq 'slip') { 0 } else { 1 }
            if ($exit -ne $expectedExit -or (Test-Path -LiteralPath $target) -ne ($exit -eq 0)) { throw "Unexpected delivery in $name." }
            & $Python $validator vector $snapshotPath
            if ($LASTEXITCODE) { throw "Vector measurements failed in $name." }
            $archive = @(Get-ChildItem -LiteralPath $env:PSKLAB_EXPERIMENT_DIR -Filter '*.pskexp')
            if ($archive.Count -ne 1) { throw "Missing archive in $name." }
            $report = Join-Path $output "$name-replay.json"
            $code = Invoke-Lab "$name-replay" @('--experiment-vector-check',$archive[0].FullName,$report)
            if ($code) { throw "M8 cursor check failed in $name ($code)." }
            $events = @(Read-Json $report)
            foreach ($trigger in $trial.triggers) {
                if ($trigger -notin $events.trigger) { throw "Missing $trigger event in $name." }
            }
        }
    } finally {
        $env:PSKLAB_EXPERIMENT_DIR = $priorDirectory
    }
    Invoke-VideoCase $smoke $shortSource 5 'fixed' $true 'continuous-smoke'
    Invoke-VideoCase $smoke $shortSource 5 'single' $true 'continuous-eye'
}

if ($Sustained) {
    foreach ($profile in @($routine, $challenge)) {
        if ($Preset -ne 'all' -and $Preset -ne $profile.key) { continue }
        $source = New-VideoSource $profile
        $seconds = if ($profile.key -eq '720p60') { $RoutineSeconds } else { $ChallengeSeconds }
        foreach ($active in @($false, $true)) {
            $state = if ($active) { 'on' } else { 'off' }
            Invoke-VideoCase $profile $source $seconds 'fixed' $active "$($profile.key)-$state"
        }
    }
}

if (-not $uiPassed -or ($fileRows | Where-Object { -not $_.Pass }) -or ($videoRows | Where-Object { $_.Case -ne 'warmup' -and -not $_.Pass })) {
    throw "One or more signal instrument cases missed acceptance. See $output."
}
