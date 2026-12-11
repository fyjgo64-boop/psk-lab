# PowerShell 7. Run after building and deploying the local application.
param(
    [string]$BuildDir = 'build/release',
    [string]$OutputDir = '.local/experiments',
    [switch]$Video,
    [switch]$Files,
    [switch]$Sustained,
    [switch]$CaptureFixture,
    [switch]$Camera,
    [switch]$CameraPresets,
    [ValidateSet('360p30','720p60','1080p60','2160p60','2160p120')]
    [string[]]$CameraPreset,
    [switch]$Offscreen,
    [string]$CameraName = 'default',
    [ValidateRange(3, 3600)]
    [int]$VideoSeconds = 8,
    [ValidateRange(3, 3600)]
    [int]$ChallengeSeconds = 20,
    [ValidateRange(3, 3600)]
    [int]$SustainedSeconds = 300,
    [ValidateRange(3, 3600)]
    [int]$SustainedChallengeSeconds = 120,
    [ValidateRange(3, 3600)]
    [int]$CameraSeconds = 10
)

$ErrorActionPreference = 'Stop'
if ($CameraPresets -and -not $PSBoundParameters.ContainsKey('CameraSeconds')) { $CameraSeconds = 310 }
$sourceRoot = Split-Path -Path $PSScriptRoot -Parent
$labBin = [IO.Path]::GetFullPath([IO.Path]::Combine($sourceRoot, $BuildDir))
$labOutput = [IO.Path]::GetFullPath([IO.Path]::Combine($sourceRoot, $OutputDir))
if ($labOutput -notlike 'D:\*') { throw 'Place verification files on drive D:.' }
[void](New-Item -ItemType Directory -Force -Path $labOutput)
$env:TEMP = $labOutput
$env:TMP = $labOutput
$env:CUDA_CACHE_DISABLE = '1'
if ($Offscreen) { $env:QT_QPA_PLATFORM = 'offscreen' }
$labCheck = Join-Path $labBin 'psklab_check.exe'
$labApp = Join-Path $labBin 'PSKLab.exe'

& ctest --test-dir $labBin --output-on-failure
if ($LASTEXITCODE) { throw 'CTest verification failed.' }
& $labCheck | Set-Content -Encoding utf8 -LiteralPath (Join-Path $labOutput 'checks.txt')
if ($LASTEXITCODE) { throw 'DSP verification failed.' }
foreach ($labMode in 'sweep', 'filters', 'nyquist', 'sync', 'compare', 'benchmark-cpu', 'benchmark-cuda') {
    & $labCheck "--$labMode" | Set-Content -Encoding utf8 -LiteralPath (Join-Path $labOutput "$labMode.csv")
    if ($LASTEXITCODE -ne 0) {
        if ($labMode -eq 'benchmark-cuda') { Write-Output 'CUDA benchmark unavailable in this build.' }
        else { throw "The $labMode measurement failed." }
    }
}
if (-not ($Video -or $Files -or $Sustained -or $CaptureFixture -or $Camera -or $CameraPresets)) { return }

function Invoke-LabApp([string[]]$Arguments, [string]$LogName, [int]$TimeoutSeconds = 45) {
    $processInfo = [Diagnostics.ProcessStartInfo]::new()
    $processInfo.FileName = $labApp
    $processInfo.UseShellExecute = $false
    if ($Arguments[0] -ne '--live' -or $env:QT_QPA_PLATFORM -eq 'offscreen') {
        $processInfo.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    }
    $processInfo.RedirectStandardError = $true
    foreach ($argument in $Arguments) { $processInfo.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($processInfo)
    try {
        $stderr = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            $process.Kill($true)
            $process.WaitForExit()
            throw "PSK Lab timed out in $LogName."
        }
        return $process.ExitCode
    }
    finally {
        $stderr.GetAwaiter().GetResult() | Set-Content -Encoding utf8 -LiteralPath (Join-Path $labOutput "$LogName.stderr.log")
        $process.Dispose()
    }
}

$labFfmpeg = (Get-Command ffmpeg -ErrorAction Stop).Source
$labFfprobe = (Get-Command ffprobe -ErrorAction Stop).Source
$labVideoCases = @(
    @{ key = '360p30'; width = 640; height = 360; fps = 30; kbps = 900; fs = 4; codec = 'hevc'; seconds = $VideoSeconds }
    @{ key = '720p60'; width = 1280; height = 720; fps = 60; kbps = 1800; fs = 8; codec = 'hevc'; seconds = $VideoSeconds }
    @{ key = '1080p60'; width = 1920; height = 1080; fps = 60; kbps = 3500; fs = 8; codec = 'av1'; seconds = $VideoSeconds }
    @{ key = '2160p60'; width = 3840; height = 2160; fps = 60; kbps = 6500; fs = 16; codec = 'hevc'; seconds = $VideoSeconds }
    @{ key = '2160p120'; width = 3840; height = 2160; fps = 120; kbps = 8000; fs = 24; codec = 'av1'; seconds = $ChallengeSeconds }
)
function New-VideoSource([hashtable]$Profile, [int]$Seconds) {
    $source = Join-Path $labOutput ('input-{0}-{1}s.mp4' -f $Profile.key, $Seconds)
    $filter = 'testsrc2=size={0}x{1}:rate={2}' -f $Profile.width, $Profile.height, $Profile.fps
    & $labFfmpeg -hide_banner -loglevel error -nostdin -y -f lavfi -i $filter -t $Seconds `
        -an -c:v hevc_nvenc -preset p1 -b:v 14M -g $Profile.fps -bf 0 $source
    if ($LASTEXITCODE) { throw "Creating source video $($Profile.key) failed." }
    return $source
}

function Invoke-StreamCase([string]$Name, [string]$Source, [hashtable]$Profile, [int]$Seconds, [string[]]$Options) {
    $target = Join-Path $labOutput "$Name.mkv"
    $arguments = @('--live', $Source, $target, $Profile.codec, [string]$Profile.height,
        [string]$Profile.fps, [string]$Seconds, [string]$Profile.kbps, [string]$Profile.fs, 'preview') + $Options
    Write-Host ('Running {0} for {1} s.' -f $Name, $Seconds)
    $exitCode = Invoke-LabApp $arguments $Name ([Math]::Max(45, 2 * $Seconds + 30))
    $metrics = Get-Content -Raw -LiteralPath "$target.json" | ConvertFrom-Json
    $hashOk = $false
    $videoOk = $false
    $mkvPackets = 0
    $isCamera = $Options -contains 'camera'
    $height = $Profile.height
    $width = $Profile.width
    $fps = $Profile.fps
    if ($isCamera) {
        $height = $metrics.requested_height
        $width = [Math]::Floor(($height * 16 + 9) / 18) * 2
        $fps = $metrics.requested_fps
    }
    if ($metrics.written -and (Test-Path -LiteralPath $target -PathType Leaf)) {
        $hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
        $hashOk = $hash -eq $metrics.tx_sha256 -and $hash -eq $metrics.rx_sha256 -and $hash -eq $metrics.sha256
        $probe = & $labFfprobe -v error -select_streams v:0 -count_packets `
            -show_entries stream=codec_name,width,height,r_frame_rate,nb_read_packets -of json $target | ConvertFrom-Json
        $track = $probe.streams | Select-Object -First 1
        $videoOk = $LASTEXITCODE -eq 0 -and $track -and $track.codec_name -eq $Profile.codec `
            -and $track.width -eq $width -and $track.height -eq $height -and $track.r_frame_rate -eq "$fps/1"
        if ($isCamera) {
            $probe | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$target.ffprobe.json" -Encoding utf8
        }
        if ($track.nb_read_packets -match '^\d+$') { $mkvPackets = [int]$track.nb_read_packets }
        $videoOk = $videoOk -and $mkvPackets -eq $metrics.decoded_frames
    }
    $expectedFrames = $fps * $Seconds
    $minimumFrames = if ($isCamera -or $Options -contains 'test-capture') {
        [Math]::Ceiling(0.97 * $expectedFrames)
    } else { $expectedFrames }
    $complete = $metrics.encoded_frames -ge $minimumFrames -and $metrics.encoded_frames -le $expectedFrames
    if ($isCamera -and $Options -contains 'preview-native') {
        $complete = $complete -and $metrics.capture_input_width -gt 0 -and $metrics.capture_input_height -gt 0 `
            -and $metrics.decoded_preview_width -eq $width -and $metrics.decoded_preview_height -eq $height
        if ($Seconds -ge 300) {
            $complete = $complete -and $metrics.wall_ms -ge 300000 -and $mkvPackets -ge 300 * $fps
        }
    }
    $pass = $exitCode -eq 0 -and $hashOk -and $videoOk -and $complete -and $metrics.playback_kept_up `
        -and $metrics.submitted_packet_frames -eq $metrics.packet_frames -and $metrics.packet_errors -eq 0
    # Test both the negotiated pipeline and the original target. A fallback is never a target pass.
    $targetMet = -not $isCamera -or ($width -eq $Profile.width -and $height -eq $Profile.height -and
        $fps -eq $Profile.fps -and $metrics.capture_input_width -eq $Profile.width -and
        $metrics.capture_input_height -eq $Profile.height -and $metrics.capture_input_fps -ge 0.97 * $Profile.fps)
    $verdict = if (-not $pass) { if ($metrics.capture_error) { 'camera-error' } else { 'fail' } }
        elseif ($targetMet) { 'pass' } else { 'fallback' }
    [pscustomobject]@{
        Case = $Name; SourceKind = $metrics.source_kind; Platform = $metrics.qt_platform; Verdict = $verdict; Exit = $exitCode
        TargetProfile = "$($Profile.width)x$($Profile.height)@$($Profile.fps)"
        TargetMet = $pass -and $targetMet; PipelinePassed = $pass; MediaSeconds = if ($fps -gt 0) { $mkvPackets / $fps }
        TargetSeconds = $Seconds; WallSeconds = [Math]::Round($metrics.wall_ms / 1000, 3); ExpectedFrames = $expectedFrames
        Encoded = $metrics.encoded_frames; Decoded = $metrics.decoded_frames; Painted = $metrics.presented_frames
        MkvPackets = $mkvPackets; PaintedFps = $metrics.presentation_fps; Unpainted = $metrics.unpresented_frames
        CaptureFps = $metrics.capture_input_fps; CaptureOverwritten = $metrics.capture_overwritten_frames
        CaptureSize = "$($metrics.capture_input_width)x$($metrics.capture_input_height)"; EncodeProfile = "${width}x${height}@${fps}"
        PreviewSize = "$($metrics.decoded_preview_width)x$($metrics.decoded_preview_height)"
        PacketFrames = $metrics.packet_frames; RejectedPackets = $metrics.packet_errors; WireErrors = $metrics.wire_errors
        AirMbps = $metrics.effective_air_bps / 1e6; WallMbps = $metrics.effective_wall_bps / 1e6
        FirstPaintMs = $metrics.first_presented_ms; PacketP95Ms = $metrics.packet_p95_ms
        PacketPeakMs = $metrics.packet_peak_ms; PaintGapMaxMs = $metrics.presentation_gap_max_ms
        CompressedQueuePeakBytes = $metrics.compressed_queue_peak_bytes
        CompressedQueueLimitBytes = $metrics.compressed_queue_limit_bytes
        HostPeakMiB = $metrics.host_working_set_peak_bytes / 1MB; VramPeakMiB = $metrics.device_vram_peak_bytes / 1MB
        SHA256Verified = $hashOk; OutputVerified = $videoOk; Status = $metrics.status
    }
}

function Measure-Quality([string]$Name, [string]$Source) {
    $recovered = Join-Path $labOutput "$Name.mkv"
    if (-not (Test-Path -LiteralPath $recovered -PathType Leaf)) { return $false }
    $quality = Join-Path $labOutput "$Name.quality.json"
    if ((Invoke-LabApp @('--quality', $Source, $recovered, $quality) "$Name-quality") -ne 0) { return $false }
    $self = Join-Path $labOutput "$Name.self.json"
    if ((Invoke-LabApp @('--quality', $recovered, $recovered, $self) "$Name-self") -ne 0) { return $false }
    $identity = Get-Content -Raw -LiteralPath $self | ConvertFrom-Json
    $expected = (Get-Content -Raw -LiteralPath "$recovered.json" | ConvertFrom-Json).decoded_frames
    $comparison = Get-Content -Raw -LiteralPath $quality | ConvertFrom-Json
    return $identity.psnr_db -eq 'inf' -and $identity.ssim -eq 1 -and $identity.frames -eq $expected -and
        $comparison.frames -eq $expected
}

$videoRows = [Collections.Generic.List[object]]::new()
$qualityPass = $true
$fileRows = @()
function Record-StreamResult($Result) {
    $videoRows.Add($Result)
    $videoRows | Export-Csv -NoTypeInformation -Encoding utf8 -LiteralPath (Join-Path $labOutput 'video-summary.csv')
    Write-Host ('{0}: {1}, frames {2}/{3}/{4}, SHA256 {5}' -f $Result.Case, $Result.Verdict,
        $Result.Encoded, $Result.Decoded, $Result.Painted, $Result.SHA256Verified)
}

if ($Files) {
    $scratch = Join-Path $labOutput ([guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $scratch)
    $receive = Join-Path $scratch 'payload'
    $original = "$receive.json"
    'protected' | Set-Content -LiteralPath $original
    $before = (Get-FileHash -LiteralPath $original).Hash
    $other = Join-Path $scratch 'alternate'
    foreach ($test in @(
        @{ key='report'; args=@('--transfer',$original,$receive,'raw') }
        @{ key='instrument'; args=@('--transfer',$original,$other,'raw','0','0','0',"instrument=$original") }
        @{ key='output'; args=@('--transfer',$original,$other,'raw','0','0','0',"instrument=$other") }
        @{ key='trace'; args=@('--live',$original,"$other.mkv",'hevc','360','30','3','900','4','preview',"display-trace=$original") }
        @{ key='quality'; args=@('--quality',$original,$original,$original) }
    )) {
        if ((Invoke-LabApp $test.args "collision-$($test.key)") -ne 2 -or
            (Get-FileHash -LiteralPath $original).Hash -ne $before -or @(Get-ChildItem -LiteralPath $scratch).Count -ne 1) {
            throw "File collision protection failed for $($test.key)."
        }
    }
    $text = Join-Path $labOutput '发送负载.txt'
    '数字通信实验，BCD 0039。' | Set-Content -LiteralPath $text -Encoding utf8
    $picture = Join-Path $labOutput 'input.png'
    $audio = Join-Path $labOutput 'input.wav'
    & $labFfmpeg -v error -nostdin -y -f lavfi -i 'testsrc2=size=320x180:rate=1' -frames:v 1 -threads 1 $picture
    if ($LASTEXITCODE) { throw 'Creating the PNG failed.' }
    & $labFfmpeg -v error -nostdin -y -f lavfi -i 'sine=frequency=1000:sample_rate=16000' -t 1 -c:a pcm_s16le $audio
    if ($LASTEXITCODE) { throw 'Creating the WAV failed.' }
    $offline = New-VideoSource $labVideoCases[0] 4
    $transfers = @(
        @{ key = 'text'; input = $text; output = '接收负载.txt'; codec = 'raw' }
        @{ key = 'png'; input = $picture; output = 'received.png'; codec = 'raw' }
        @{ key = 'wav'; input = $audio; output = 'received.wav'; codec = 'raw' }
        @{ key = 'video-hevc'; input = $offline; output = 'received-hevc.mp4'; codec = 'hevc' }
        @{ key = 'video-av1'; input = $offline; output = 'received-av1.mp4'; codec = 'av1' }
    )
    $fileRows = foreach ($case in $transfers) {
        $target = Join-Path $labOutput $case.output
        $exitCode = Invoke-LabApp @('--transfer', $case.input, $target, $case.codec, '360', '30', '4') $case.key
        $metrics = Get-Content -Raw -LiteralPath "$target.json" | ConvertFrom-Json
        $hashOk = $false
        if ($metrics.written) {
            $hash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
            $hashOk = $hash -eq $metrics.sha256
            if ($case.codec -eq 'raw') { $hashOk = $hashOk -and $hash -eq (Get-FileHash -LiteralPath $case.input).Hash }
        }
        $pass = $exitCode -eq 0 -and $hashOk -and $metrics.crc_failed_frames -eq 0 -and $metrics.payload_bytes -eq $metrics.recovered_bytes
        if ($case.codec -ne 'raw') { $pass = $pass -and $metrics.nvdec_ok -and $metrics.decoded_frames -eq 120 }
        [pscustomobject]@{ Case = $case.key; Pass = $pass; Bytes = $metrics.recovered_bytes; PacketFrames = $metrics.packet_frames
            RejectedPackets = $metrics.crc_failed_frames; Decoded = $metrics.decoded_frames; SHA256Verified = $hashOk }
    }
    $fileRows | Export-Csv -NoTypeInformation -Encoding utf8 -LiteralPath (Join-Path $labOutput 'file-summary.csv')
    $fileRows | Format-Table -AutoSize | Out-Host
}

if ($Video -or $Sustained) {
    $warmupProfile = $labVideoCases[0]
    $warmupSource = New-VideoSource $warmupProfile 4
    $warmup = Invoke-StreamCase 'warmup' $warmupSource $warmupProfile 2 @('gpu-input', 'fixed')
    if ($warmup.Exit -ne 0 -or -not $warmup.SHA256Verified) { throw 'NVENC/NVDEC warmup failed.' }
}

if ($Video) {
    foreach ($profile in $labVideoCases) {
        $source = New-VideoSource $profile ($profile.seconds + 2)
        $options = @('gpu-input')
        if ($profile.key -eq '2160p120') { $options += 'fixed' }
        Record-StreamResult (Invoke-StreamCase "short-$($profile.key)" $source $profile $profile.seconds $options)
    }
    $comparison = $labVideoCases[0]
    $source = New-VideoSource $comparison 7
    foreach ($mode in 'single', 'fixed', 'adaptive') {
        $name = "comparison-$mode"
        Record-StreamResult (Invoke-StreamCase $name $source $comparison 5 @('gpu-input', 'mild-echo', $mode))
        if (-not (Measure-Quality $name $source)) {
            $qualityPass = $false
            Write-Warning "Quality measurement failed for $name."
        }
    }
    $rejectedName = 'rejected-channel'
    $rejectedTarget = Join-Path $labOutput "$rejectedName.mkv"
    if (Test-Path -LiteralPath $rejectedTarget) { throw 'Choose a fresh OutputDir for the rejected-channel test.' }
    $rejected = Invoke-StreamCase $rejectedName $source $comparison 3 @('gpu-input', 'fixed', 'poor-channel')
    $rejected.Verdict = if ($rejected.Exit -eq 1 -and $rejected.RejectedPackets -gt 0 -and
        -not (Test-Path -LiteralPath $rejectedTarget)) { 'pass' } else { 'fail' }
    Record-StreamResult $rejected
}

if ($Video -or $CaptureFixture) {
    Record-StreamResult (Invoke-StreamCase 'synthetic-capture' 'synthetic' $labVideoCases[0] 12 @('test-capture', 'fixed'))
}

if ($Camera -or $CameraPresets) {
    $inventoryExit = Invoke-LabApp @('--list-cameras', (Join-Path $labOutput 'cameras.json')) 'cameras'
    if ($inventoryExit) { throw 'Qt camera enumeration failed.' }
    if ($CameraPresets) {
        foreach ($profile in $labVideoCases) {
            if ($CameraPreset -and $profile.key -notin $CameraPreset) { continue }
            $cameraProfile = $profile.Clone()
            $cameraProfile.codec = 'hevc'
            $name = "camera-$($profile.key)"
            $captureFile = Join-Path $labOutput "$name.mkv"
            if (Test-Path -LiteralPath $captureFile) { throw 'Use a fresh OutputDir for camera preset verification.' }
            try {
                Record-StreamResult (Invoke-StreamCase $name $CameraName $cameraProfile $CameraSeconds @('camera','fixed','preview-native','psk=4'))
            } finally {
                if (Test-Path -LiteralPath $captureFile) { Remove-Item -LiteralPath $captureFile }
            }
        }
    } else {
        Record-StreamResult (Invoke-StreamCase 'camera' $CameraName $labVideoCases[0] $CameraSeconds @('camera', 'fixed'))
    }
}

if ($Sustained) {
    $routine = $labVideoCases[1]
    $source = New-VideoSource $routine 10
    Record-StreamResult (Invoke-StreamCase 'sustained-720p60' $source $routine $SustainedSeconds @('gpu-input', 'loop', 'fixed'))
    $challenge = $labVideoCases[-1]
    $source = New-VideoSource $challenge 23
    Record-StreamResult (Invoke-StreamCase 'sustained-2160p120-fixed' $source $challenge $SustainedChallengeSeconds @('gpu-input', 'loop', 'fixed'))
}

if (-not $qualityPass -or ($fileRows | Where-Object { -not $_.Pass }) -or ($videoRows | Where-Object Verdict -ne 'pass')) {
    throw "One or more cases missed acceptance. See the CSV and JSON logs in $labOutput."
}
