[CmdletBinding()]
param(
    [string]$AppDir = 'build/task12-cuda',
    [Parameter(Mandatory)][string]$Source,
    [Parameter(Mandatory)][string]$OutputDir,
    [string]$Python = 'python.exe',
    [ValidateSet('2160p120', '720p60')][string]$Preset = '2160p120',
    [ValidateSet('hevc', 'av1')][string]$Codec = 'hevc',
    [ValidateRange(2, 540)][int]$Seconds = 120,
    [switch]$Instrument,
    [switch]$ReplayFrames,
    [switch]$Economy,
    [switch]$Desktop,
    [switch]$DeviceAudio,
    [string]$PresentMon,
    [switch]$RequirePresentMon,
    [double]$RefreshHz = 180.076,
    [ValidateRange(0, 65534)][int]$Snapshot = 60,
    [ValidateRange(100, 30000)][int]$BitrateKbps = 8000
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$appRoot = [IO.Path]::GetFullPath([IO.Path]::Combine($root, $AppDir))
$app = Join-Path $appRoot 'PSKLab.exe'
$probe = Join-Path $appRoot 'psklab_display_probe.exe'
$sourcePath = (Get-Item -LiteralPath ([IO.Path]::Combine($root, $Source))).FullName
$output = [IO.Path]::GetFullPath([IO.Path]::Combine($root, $OutputDir))
if ($output -notlike 'D:\*') { throw 'Store the verification output on D:.' }
if (Test-Path -LiteralPath $output) { throw 'Choose a fresh OutputDir.' }
if (-not (Test-Path -LiteralPath $app -PathType Leaf)) { throw "Missing $app." }
if ($Desktop -and -not (Test-Path -LiteralPath $probe -PathType Leaf)) { throw "Missing $probe." }
if (($Economy -and $Desktop) -or ($DeviceAudio -and -not $Desktop) -or ($PresentMon -and -not $Desktop)) {
    throw 'Desktop verification uses the native preview. PresentMon and device audio require Desktop.'
}
if ($RequirePresentMon -and -not $PresentMon) { throw 'Specify the PresentMon executable with -PresentMon.' }
if ($PresentMon) { $PresentMon = (Get-Item -LiteralPath $PresentMon).FullName }
if ($Preset -eq '720p60') { $width = 1280; $height = 720; $fps = 60; $rate = 8; $BitrateKbps = 1800 }
else { $width = 3840; $height = 2160; $fps = 120; $rate = 24 }
if ($Snapshot -ge $Seconds * $fps) { throw 'Snapshot must select an available source frame.' }

[void](New-Item -Path $output -ItemType Directory)
$env:TEMP = $output
$env:TMP = $output
$env:QT_QPA_PLATFORM = if ($Desktop) { 'windows' } else { 'offscreen' }
if (-not $env:QT_QPA_FONTDIR) { $env:QT_QPA_FONTDIR = Join-Path $env:WINDIR 'Fonts' }
$target = Join-Path $output 'received.mkv'
$trace = Join-Path $output 'gpu-frames.csv'
$desktopCsv = Join-Path $output 'desktop-markers.csv'
$presentMonCsv = Join-Path $output 'presentmon.csv'
$signal = Join-Path $output 'instrument.json'
$timeout = [Math]::Max(45, $Seconds + 25)
$options = @('--live',$sourcePath,$target,$Codec,"$height","$fps","$Seconds","$BitrateKbps","$rate",'preview',
    'audio','av-timing','gpu-input','fixed',"preview-snapshot=$Snapshot")
if ($Desktop) { $options += 'preview-fullscreen' } else { $options += 'preview-size=2560x1440' }
if (-not $DeviceAudio) { $options += 'headless-audio' }
if ($Economy) { $options += 'preview-economy' }
else { $options += @('preview-native','preview-markers',"native-trace=$trace") }
if ($Instrument) { $options += "instrument=$signal" }
if ($ReplayFrames) { $options += 'replay-frames' }

function Start-EvidenceProcess([string]$Exe, [string[]]$Arguments, [bool]$Visible) {
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    $info.UseShellExecute = $false
    $info.CreateNoWindow = -not $Visible
    if (-not $Visible) { $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden }
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::Start($info)
    return @{ Process = $process; Stdout = $process.StandardOutput.ReadToEndAsync(); Stderr = $process.StandardError.ReadToEndAsync() }
}

function Save-EvidenceProcess($Run, [string]$Name, [int]$WaitSeconds) {
    try {
        $timedOut = -not $Run.Process.WaitForExit($WaitSeconds * 1000)
        if ($timedOut) { $Run.Process.Kill($true); $Run.Process.WaitForExit() }
        return @{ Exit = $Run.Process.ExitCode; TimedOut = $timedOut }
    } finally {
        $Run.Stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $output "$Name.stdout.txt") -Encoding utf8
        $Run.Stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $output "$Name.stderr.txt") -Encoding utf8
        $Run.Process.Dispose()
    }
}

$run = $null
$pm = $null
$pmResult = $null
$pmStartError = $null
$runResult = $null
try {
    if ($PresentMon) {
        $pmSession = "PSKLab-$([Guid]::NewGuid().ToString('N').Substring(0, 12))"
        try {
            $pm = Start-EvidenceProcess $PresentMon @('--process_name','PSKLab.exe','--session_name',$pmSession,
                '--output_file',$presentMonCsv,'--qpc_time','--v1_metrics','--no_console_stats','--no_track_input',
                '--timed',"$($timeout + 3)",'--terminate_after_timed','--terminate_on_proc_exit') $false
            [void]$pm.Process.WaitForExit(800)
        } catch {
            $pmStartError = $_.Exception.Message
        }
    }
    if ($Desktop) {
        $run = Start-EvidenceProcess $probe (@('desktop',$desktopCsv,"$timeout",$app) + $options) $true
    } else { $run = Start-EvidenceProcess $app $options $false }
    $active = $run
    $run = $null
    $runResult = Save-EvidenceProcess $active 'preview' ($timeout + 5)
} finally {
    if ($run) { $null = Save-EvidenceProcess $run 'preview' 1 }
    if ($pm) { $pmResult = Save-EvidenceProcess $pm 'presentmon' ([Math]::Max(3, $timeout - $Seconds + 4)) }
}

$pmHasTrace = $PresentMon -and (Test-Path -LiteralPath $presentMonCsv -PathType Leaf) -and
    (Get-Item -LiteralPath $presentMonCsv).Length -gt 0
$pmComplete = $pmHasTrace -and $pmResult.Exit -eq 0 -and -not $pmResult.TimedOut
if ($PresentMon -and -not $pmComplete) {
    $pmDetail = if ($pmStartError) { $pmStartError } else { "exit=$($pmResult.Exit), timed out=$($pmResult.TimedOut)" }
    if ($pmHasTrace) { Write-Warning "PresentMon exited before completing ($pmDetail). The existing CSV will be checked." }
    else { Write-Warning "PresentMon did not produce a CSV ($pmDetail). Desktop evidence will be used." }
}
$summary = [ordered]@{
    app_sha256 = (Get-FileHash -LiteralPath $app -Algorithm SHA256).Hash.ToLowerInvariant()
    app_path = $app; command_arguments = $options; process = $runResult
    desktop_enabled = $Desktop.IsPresent; presentmon = $pmResult; instrument_enabled = $Instrument.IsPresent
    presentmon_csv_available = $pmHasTrace; presentmon_required = $RequirePresentMon.IsPresent; presentmon_start_error = $pmStartError
    dual_track_passed = $null; instrument_passed = $null; preview_evidence_passed = $null
}
$metricsPath = "$target.json"
if (-not (Test-Path -LiteralPath $metricsPath)) {
    $summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $output 'run.json') -Encoding utf8
    throw "No preview report. See $output."
}
$metrics = Get-Content -Raw -LiteralPath $metricsPath | ConvertFrom-Json
$summary.qt_platform = $metrics.qt_platform
$pass = -not $runResult.TimedOut -and $metrics.written
if ($pass) {
    & $Python (Join-Path $PSScriptRoot 'verify-av.py') $target $Seconds $width $height $fps $Codec 'file'
    $summary.dual_track_passed = $LASTEXITCODE -eq 0
    $pass = $pass -and $summary.dual_track_passed
    if ($Instrument) {
        & $Python (Join-Path $PSScriptRoot 'verify-signal.py') snapshot $signal 'continuous-av' 'fixed-ofdm' ($rate * 1e6) $metrics.packet_frames
        $signalReport = Get-Content -Raw -LiteralPath $signal | ConvertFrom-Json
        $summary.instrument_passed = $LASTEXITCODE -eq 0 -and $signalReport.includes_audio_track -and $signalReport.rendered_snapshots -gt 0
        $pass = $pass -and $summary.instrument_passed
    }
    if (-not $Economy) {
        $evidencePath = Join-Path $output 'evidence.json'
        $evidence = @('evidence',$sourcePath,$target,$trace,$evidencePath,'--seconds',"$Seconds",'--fps',"$fps")
        if ($Desktop) { $evidence += @('--desktop-csv',$desktopCsv,'--refresh',"$RefreshHz") }
        if ($pmHasTrace) { $evidence += @('--presentmon-csv',$presentMonCsv) }
        & $Python (Join-Path $PSScriptRoot 'verify-preview.py') @evidence
        $summary.preview_evidence_passed = $LASTEXITCODE -eq 0
        $pass = $pass -and $summary.preview_evidence_passed
    }
}
$summary.passed = $pass -and $runResult.Exit -eq 0 -and (-not $RequirePresentMon -or $pmComplete)
if (-not $summary.passed) {
    $summary.failed_checks = @(
        if ($runResult.Exit -ne 0 -or $runResult.TimedOut -or -not $metrics.written) { 'preview process' }
        if ($summary.dual_track_passed -eq $false) { 'dual-track recovery' }
        if ($summary.instrument_passed -eq $false) { 'signal snapshot' }
        if ($summary.preview_evidence_passed -eq $false) {
            if (Test-Path -LiteralPath $evidencePath -PathType Leaf) {
                $checks = (Get-Content -Raw -LiteralPath $evidencePath | ConvertFrom-Json).checks
                $checks.PSObject.Properties | Where-Object { $_.Value -eq $false } | ForEach-Object Name
            } else { 'preview evidence' }
        }
        if ($RequirePresentMon -and -not $pmComplete) { 'PresentMon CSV' }
    )
}
$summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $output 'run.json') -Encoding utf8
if (-not $summary.passed) { throw "Preview acceptance did not pass ($($summary.failed_checks -join ', ')). See $output." }
Write-Host "Preview accepted. See $output."
