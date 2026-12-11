[CmdletBinding()]
param(
    [string]$AppDir,
    [string]$OutputDir = '.local/verify-av',
    [string]$Python = 'python.exe',
    [switch]$Short,
    [switch]$PairedShort,
    [switch]$LiveFixture,
    [switch]$HttpBurst,
    [ValidateRange(4, 10)]
    [int]$LiveSeconds = 8,
    [switch]$Sustained,
    [switch]$DeviceAudio,
    [switch]$Instrument,
    [string]$SourceFile,
    [ValidateRange(1, 20)]
    [int]$PairRounds = 3,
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
    $AppDir = if (Test-Path -LiteralPath (Join-Path $root 'PSKLab.exe')) { '.' } else { 'build/av-release' }
}
$app = Join-Path ([IO.Path]::GetFullPath([IO.Path]::Combine($root, $AppDir))) 'PSKLab.exe'
$output = [IO.Path]::GetFullPath([IO.Path]::Combine($root, $OutputDir))
if ($output -notlike 'D:\*') { throw 'Store the verification output on D:.' }
if (-not (Test-Path -LiteralPath $app -PathType Leaf)) { throw "PSKLab.exe not found at $app." }
if (-not ($Short -or $PairedShort -or $Sustained -or $LiveFixture -or $HttpBurst)) { $Short = $true }
if ($SourceFile) {
    if ($Short -or $LiveFixture -or $HttpBurst -or ($Sustained -and ($PairedShort -or $Preset -eq 'all'))) {
        throw 'Use SourceFile with PairedShort or Sustained with one preset.'
    }
    $SourceFile = (Get-Item -LiteralPath ([IO.Path]::Combine($root, $SourceFile))).FullName
    if (-not (Test-Path -LiteralPath $SourceFile -PathType Leaf)) { throw 'SourceFile must be a media file.' }
}
$ffmpeg = (Get-Command ffmpeg -ErrorAction Stop).Source
$ffprobe = (Get-Command ffprobe -ErrorAction Stop).Source
$validator = Join-Path $PSScriptRoot 'verify-av.py'
[void](Get-Command $Python -ErrorAction Stop)
if (Test-Path -LiteralPath (Join-Path $output 'av-summary.csv')) { throw 'Choose a fresh OutputDir for each run.' }
[void](New-Item -ItemType Directory -Path $output -Force)
$env:TEMP = $output
$env:TMP = $output
$env:QT_QPA_PLATFORM = if ($DeviceAudio) { 'windows' } else { 'offscreen' }
if (($Instrument -or $PairedShort) -and -not $DeviceAudio -and -not $env:QT_QPA_FONTDIR) {
    $env:QT_QPA_FONTDIR = Join-Path $env:WINDIR 'Fonts'
}

$routine = @{ key = '720p60'; width = 1280; height = 720; fps = 60; kbps = 1800; fs = 8; codec = 'hevc' }
$challenge = @{ key = '2160p120'; width = 3840; height = 2160; fps = 120; kbps = 8000; fs = 24; codec = 'av1' }
$smoke = @{ key = '360p30'; width = 640; height = 360; fps = 30; kbps = 900; fs = 4; codec = 'hevc' }

function Start-LoggedProcess([string]$Exe, [string[]]$Arguments, [bool]$Visible = $false) {
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    $info.UseShellExecute = $false
    $info.RedirectStandardError = $true
    if (-not $Visible) {
        $info.CreateNoWindow = $true
        $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    }
    foreach ($item in $Arguments) { $info.ArgumentList.Add($item) }
    $process = [Diagnostics.Process]::Start($info)
    return @{ Process = $process; ErrorText = $process.StandardError.ReadToEndAsync() }
}

function Stop-LoggedProcess($Job, [string]$Name, [int]$TimeoutSeconds) {
    try {
        if (-not $Job.Process.WaitForExit($TimeoutSeconds * 1000)) {
            $Job.Process.Kill($true)
            $Job.Process.WaitForExit()
            if ($TimeoutSeconds) { throw "Timed out in $Name." }
        }
        return $Job.Process.ExitCode
    } finally {
        $Job.ErrorText.GetAwaiter().GetResult() |
            Set-Content -LiteralPath (Join-Path $output "$Name.stderr.txt") -Encoding utf8
        $Job.Process.Dispose()
    }
}

function Wait-UdpReceiver($Job, [Net.IPEndPoint]$Endpoint) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Milliseconds 100
    while (-not $Job.Process.HasExited -and $clock.ElapsedMilliseconds -lt 5000) {
        try {
            $listener = [Net.Sockets.UdpClient]::new($Endpoint)
            $listener.Dispose()
        } catch {
            $cause = $_.Exception.GetBaseException()
            if ($cause -is [Net.Sockets.SocketException] -and $cause.SocketErrorCode -eq 'AddressAlreadyInUse') {
                return $clock.ElapsedMilliseconds
            }
            throw
        }
        Start-Sleep -Milliseconds 40
    }
    throw 'The FFmpeg UDP receiver did not bind the reserved loopback port.'
}

function Wait-HttpPublisher($Job, [int]$Port) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $network = [Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties()
    while (-not $Job.Process.HasExited -and $clock.ElapsedMilliseconds -lt 5000) {
        if ($network.GetActiveTcpListeners() | Where-Object { $_.Port -eq $Port -and $_.Address.Equals([Net.IPAddress]::Loopback) }) { return }
        Start-Sleep -Milliseconds 40
    }
    throw 'The FFmpeg HTTP publisher did not bind the loopback port.'
}

function New-SyncSource($Profile, [int]$Seconds, [switch]$Silent, [switch]$ForHttp) {
    $suffix = if ($ForHttp) { '-http' } elseif ($Silent) { '-silent' } else { '' }
    $target = Join-Path $output ("input-{0}-{1}s{2}.mov" -f $Profile.key, $Seconds, $suffix)
    $boxWidth = [int]($Profile.width / 8)
    $boxHeight = [int]($Profile.height / 4)
    $video = "testsrc2=size=$($Profile.width)x$($Profile.height):rate=$($Profile.fps),drawbox=x=0:y=0:w=$($boxWidth):h=$($boxHeight):color=black:t=fill,drawbox=x=0:y=0:w=$($boxWidth):h=$($boxHeight):color=white:t=fill:enable='between(mod(t,1),0.25,0.375)'"
    $audio = 'aevalsrc=if(between(mod(t\,1)\,0.25\,0.375)\,0.4*sin(2*PI*1000*t)\,0):s=48000'
    $inputs = @('-hide_banner','-loglevel','error','-nostdin','-y','-f','lavfi','-i',$video)
    $audioCodec = if ($ForHttp) { 'aac' } else { 'pcm_s16le' }
    $videoCodec = if ($ForHttp) { 'h264_nvenc' } else { 'hevc_nvenc' }
    $videoTag = if ($ForHttp) { 'avc1' } else { 'hvc1' }
    if (-not $Silent) { $inputs += @('-f','lavfi','-i',$audio,'-map','0:v:0','-map','1:a:0','-c:a',$audioCodec) }
    $encoding = @('-t',$Seconds,'-c:v',$videoCodec,'-preset','p1','-b:v','14M','-g',$Profile.fps,
        '-bf','0','-tag:v',$videoTag,'-video_track_timescale','120000',$target)
    & $ffmpeg @inputs @encoding
    if ($LASTEXITCODE) { throw "Generating $target failed." }
    return $target
}

$rows = [Collections.Generic.List[object]]::new()
function Invoke-AvCase([string]$Name, [string]$Source, $Profile, [int]$Seconds, [string[]]$Options,
                       [string]$ExpectedFailure, [string]$RelaySource, [bool]$Observe = $Instrument.IsPresent,
                       [string]$HttpSource) {
    $target = Join-Path $output "$Name.mkv"
    $kind = if ($Options -contains 'test-capture') { 'capture' } elseif ($RelaySource -or $HttpSource) { 'live' } else { 'file' }
    $relay = $null
    $transport = $null
    if ($HttpSource) {
        $portProbe = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
        $portProbe.Start()
        try { $port = $portProbe.LocalEndpoint.Port } finally { $portProbe.Stop() }
        $Source = "http://127.0.0.1:$port/source.flv"
    } elseif ($RelaySource) {
        $transportFile = Join-Path $output 'udp-transport.json'
        $transport = [ordered]@{ host = '127.0.0.1'; port = $null; io_timeout_ms = 5000
            started_at = [DateTimeOffset]::Now.ToString('o'); reservation_error = $null; receiver_exit = $null }
        try {
            $local = [Net.IPEndPoint]::new([Net.IPAddress]::Loopback, 0)
            $portProbe = [Net.Sockets.UdpClient]::new($local)
            try { $port = $portProbe.Client.LocalEndPoint.Port } finally { $portProbe.Dispose() }
            $transport.port = $port
        } catch {
            $cause = $_.Exception.GetBaseException()
            $transport.reservation_error = $cause.Message
            if ($cause -is [Net.Sockets.SocketException]) { $transport.socket_native_error = $cause.NativeErrorCode }
            throw
        } finally { $transport | ConvertTo-Json | Set-Content -LiteralPath $transportFile -Encoding utf8 }
        $loopback = "udp://127.0.0.1:$port"
        $Source = $loopback + '?fifo_size=4096&overrun_nonfatal=0&timeout=5000000&reuse=0'
    }
    $arguments = @('--live', $Source, $target, $Profile.codec, [string]$Profile.height, [string]$Profile.fps,
        [string]$Seconds, [string]$Profile.kbps, [string]$Profile.fs, 'preview', 'audio', 'av-timing') + $Options
    if (-not $DeviceAudio) { $arguments += 'headless-audio' }
    $signalFile = "$target.signal.json"
    if ($Observe) { $arguments += "instrument=$signalFile" }
    Write-Host "Running $Name ($Seconds s)."
    $job = $null
    try {
        if ($HttpSource) {
            $relay = Start-LoggedProcess $ffmpeg @('-v','error','-nostdin','-readrate','1','-readrate_initial_burst','4',
                '-readrate_catchup','1','-i',$HttpSource,'-c','copy','-flush_packets','1','-f','flv',
                '-flvflags','no_duration_filesize','-listen','1',$Source)
            Wait-HttpPublisher $relay $port
        }
        $job = Start-LoggedProcess $app $arguments ($DeviceAudio.IsPresent -or $HttpSource)
        if ($RelaySource) {
            $transport.receiver_bind_wait_ms = Wait-UdpReceiver $job ([Net.IPEndPoint]::new([Net.IPAddress]::Loopback, $port))
            $transport.sender_audio_codec = 's302m'
            $transport.sender_started_at = [DateTimeOffset]::Now.ToString('o')
            # SMPTE 302M in MPEG-TS carries PCM without the one AAC priming packet before video PTS zero.
            $relay = Start-LoggedProcess $ffmpeg @('-v','error','-nostdin','-re','-i',$RelaySource,
                '-map','0:v:0','-map','0:a:0','-c:v','copy','-c:a','s302m','-strict','-2','-ac','2',
                '-muxdelay','0','-flush_packets','1','-f','mpegts',($loopback + '?pkt_size=1316'))
        }
        $receiver = $job
        $job = $null
        $exit = Stop-LoggedProcess $receiver $Name ([Math]::Max(45, 2 * $Seconds + 20))
        if ($transport) { $transport.receiver_exit = $exit }
    } catch {
        if ($transport) {
            $cause = $_.Exception.GetBaseException()
            $transport.launch_or_wait_error = $cause.Message
            if ($cause -is [Net.Sockets.SocketException]) { $transport.socket_native_error = $cause.NativeErrorCode }
        }
        throw
    } finally {
        try {
            if ($job) { $null = Stop-LoggedProcess $job $Name 0 }
            if ($relay) {
                if ($transport) { $transport.sender_running_at_receiver_exit = -not $relay.Process.HasExited }
                $senderExit = Stop-LoggedProcess $relay "$Name-sender" 0
                if ($transport) { $transport.sender_exit = $senderExit }
            }
        } finally {
            if ($transport) {
                $transport.finished_at = [DateTimeOffset]::Now.ToString('o')
                $transport | ConvertTo-Json | Set-Content -LiteralPath $transportFile -Encoding utf8
            }
        }
    }
    $metrics = Get-Content -Raw -LiteralPath "$target.json" | ConvertFrom-Json
    $verification = $null
    if ($ExpectedFailure) {
        $pass = $exit -eq 1 -and -not $metrics.written -and -not (Test-Path -LiteralPath $target) -and
            $metrics.audio.played_sample_frames -eq 0
        if ($ExpectedFailure -eq 'crc') { $pass = $pass -and $metrics.packet_errors -gt 0 }
        if ($ExpectedFailure -eq 'no-track') { $pass = $pass -and $metrics.status -match 'matches no streams' }
    } elseif ($exit -eq 0 -and $metrics.written) {
        $verify = @($target,$Seconds,$Profile.width,$Profile.height,$Profile.fps,$Profile.codec,$kind,
            '--ffmpeg',$ffmpeg,'--ffprobe',$ffprobe)
        if ($RelaySource) { $verify += '--live-fixture-boundaries' }
        & $Python $validator @verify
        $pass = $LASTEXITCODE -eq 0
        $verification = Get-Content -Raw -LiteralPath "$target.verify.json" | ConvertFrom-Json
    } else { $pass = $false }
    $signalPass = $null
    if ($Observe) {
        if ($ExpectedFailure -eq 'no-track') {
            $signalPass = -not (Test-Path -LiteralPath $signalFile)
        } elseif (Test-Path -LiteralPath $signalFile) {
            $sourceName = switch ($kind) {
                'capture' { 'capture-fixture' }
                'live' { 'live-url' }
                default { 'continuous-av' }
            }
            $modeName = if ($Options -contains 'single') { 'single-carrier' }
                elseif ($Options -contains 'fixed') { 'fixed-ofdm' } else { 'adaptive-ofdm' }
            $signalOptions = @('snapshot', $signalFile, $sourceName, $modeName, ($Profile.fs * 1e6), $metrics.packet_frames)
            if ($ExpectedFailure -eq 'crc') { $signalOptions += '--rejected' }
            & $Python (Join-Path $PSScriptRoot 'verify-signal.py') @signalOptions
            $signal = Get-Content -Raw -LiteralPath $signalFile | ConvertFrom-Json
            $signalPass = $LASTEXITCODE -eq 0 -and $signal.includes_audio_track -and $signal.rendered_snapshots -gt 0
        } else { $signalPass = $false }
        $pass = $pass -and $signalPass
    }
    $rows.Add([pscustomobject]@{
        Case = $Name; Pass = $pass; Exit = $exit; Seconds = $Seconds; Source = $kind; Platform = $metrics.qt_platform
        Version = $metrics.version; Instrument = $Observe
        SourceSHA256 = if ($kind -eq 'file') { (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash }
        Sink = $metrics.audio.sink; VideoEncoded = $metrics.encoded_frames; VideoDecoded = $metrics.decoded_frames
        VideoPainted = $metrics.presented_frames; VideoFps = $metrics.presentation_fps; VideoQueueDrops = $metrics.preview_dropped_frames
        AudioDecodedSamples = $metrics.audio.decoded_sample_frames; AudioPlayedSamples = $metrics.audio.played_sample_frames
        AudioGapSamples = $metrics.audio.missing_timestamp_samples; AudioOverlapSamples = $metrics.audio.overlap_timestamp_samples
        AudioDroppedSamples = $metrics.audio.dropped_sample_frames; AudioUnderruns = $metrics.audio.underruns
        AudioSilenceSamples = $metrics.audio.silence_sample_frames; WallSeconds = $metrics.wall_ms / 1000
        PacketErrors = $metrics.packet_errors; Packets = $metrics.packet_frames; WireErrors = $metrics.wire_errors
        WallMbps = $metrics.effective_wall_bps / 1e6; AirMbps = $metrics.effective_air_bps / 1e6
        FirstPaintMs = $metrics.first_presented_ms; PacketP95Ms = $metrics.packet_p95_ms; PacketPeakMs = $metrics.packet_peak_ms
        PaintSkewP95Ms = $metrics.audio.sync_absolute_p95_ms; MarkerSkewP95Ms = $verification.content_sync_absolute_p95_ms
        PresentationOffsetP95Ms = $verification.launch_to_paint_minus_pts_p95_ms; MarkerPairs = $verification.paired_markers
        HostPeakMiB = $metrics.host_working_set_peak_bytes / 1MB; VRAMPeakMiB = $metrics.device_vram_peak_bytes / 1MB
        MkvSha256 = $verification.checks.file_sha256; PcmSha256 = $verification.checks.pcm_sha256
        SignalSnapshotVerified = $signalPass
        Status = $metrics.status
    })
    $rows | Export-Csv -Encoding utf8 -LiteralPath (Join-Path $output 'av-summary.csv')
    Write-Host "$Name pass=$pass, picture=$($metrics.presented_frames), audio=$($metrics.audio.played_sample_frames), marker P95=$($verification.content_sync_absolute_p95_ms) ms."
}

if ($Short -or $LiveFixture) { $source = New-SyncSource $smoke 12 }
if ($Short) {
    Invoke-AvCase 'file-fixed' $source $smoke 8 @('gpu-input','fixed')
    Invoke-AvCase 'file-single' $source $smoke 8 @('gpu-input','single')
    Invoke-AvCase 'file-adaptive' $source $smoke 8 @('gpu-input')
    Invoke-AvCase 'synthetic-capture' 'synthetic' $smoke 12 @('test-capture','fixed')
    Invoke-AvCase 'rejected-channel' $source $smoke 3 @('gpu-input','fixed','poor-channel') 'crc'
    $silent = New-SyncSource $smoke 4 -Silent
    Invoke-AvCase 'missing-track' $silent $smoke 3 @('gpu-input','fixed') 'no-track'
}
if ($PairedShort) {
    $pairSource = if ($SourceFile) { $SourceFile } elseif ($Short -or $LiveFixture) { $source } else { New-SyncSource $smoke 12 }
    foreach ($round in 1..$PairRounds) {
        $states = if ($round % 2) { 'off', 'on' } else { 'on', 'off' }
        foreach ($state in $states) {
            Invoke-AvCase "pair-$round-$state" $pairSource $smoke 8 @('gpu-input','fixed') -Observe ($state -eq 'on')
        }
    }
}
if ($LiveFixture) {
    Invoke-AvCase 'udp-live-source' '' $smoke $LiveSeconds @('live-url','gpu-input','fixed') '' $source
}
if ($HttpBurst) {
    $httpProfile = $challenge.Clone()
    $httpProfile.codec = 'hevc'
    $httpInput = New-SyncSource $routine ($LiveSeconds + 4) -ForHttp
    $previousPlatform = $env:QT_QPA_PLATFORM
    $env:QT_QPA_PLATFORM = 'windows'
    try {
        Invoke-AvCase 'http-flv-burst' '' $httpProfile $LiveSeconds @('live-url','gpu-input','preview-native') -HttpSource $httpInput
    } finally {
        $env:QT_QPA_PLATFORM = $previousPlatform
    }
}
if ($Sustained) {
    if ($Preset -ne '2160p120') {
        $source = if ($SourceFile) { $SourceFile } else { New-SyncSource $routine 10 }
        Invoke-AvCase 'sustained-720p60' $source $routine $RoutineSeconds @('gpu-input','fixed','loop')
    }
    if ($Preset -ne '720p60') {
        $source = if ($SourceFile) { $SourceFile } else { New-SyncSource $challenge 23 }
        Invoke-AvCase 'sustained-2160p120' $source $challenge $ChallengeSeconds @('gpu-input','fixed','loop')
    }
}
if ($rows | Where-Object { -not $_.Pass }) {
    throw "One or more A/V cases missed acceptance. See $output."
}
