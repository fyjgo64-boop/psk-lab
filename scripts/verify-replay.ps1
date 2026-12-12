#requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$AppDir,
    [Parameter(Mandatory)][string]$Source,
    [Parameter(Mandatory)][string]$OutputDir
)

$ErrorActionPreference = 'Stop'
$app = (Get-Item -LiteralPath (Join-Path $AppDir 'PSKLab.exe')).FullName
$video = (Get-Item -LiteralPath $Source).FullName
$root = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
if ($root -notlike 'D:\*' -or (Test-Path -LiteralPath $root)) { throw 'Use a fresh output directory on D:.' }
[void](New-Item -ItemType Directory -Path $root)

function Invoke-ReplayCheck([string]$Folder, [string[]]$Options) {
    [void](New-Item -ItemType Directory -Path $Folder)
    $info = [Diagnostics.ProcessStartInfo]::new($app)
    $info.UseShellExecute = $false
    $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $info.RedirectStandardError = $true
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    $info.Environment['TEMP'] = $info.Environment['TMP'] = $Folder
    $info.Environment['QT_QPA_PLATFORM'] = 'offscreen'
    $info.Environment['QT_QPA_FONTDIR'] = Join-Path $env:WINDIR 'Fonts'
    $info.Environment['PSKLAB_LOG_DIR'] = Join-Path $Folder 'logs'
    foreach ($value in $Options) { $info.ArgumentList.Add($value) }
    $process = [Diagnostics.Process]::Start($info)
    try {
        $reader = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(80000)) { $process.Kill($true); throw "$Folder timed out." }
        $text = $reader.GetAwaiter().GetResult()
        if ($text -match 'receiver_frames|"jpeg"') { throw 'Images appeared in console output.' }
        [IO.File]::WriteAllText("$Folder/stderr.txt", $text)
        if ($process.ExitCode -ne 0) { throw "$Folder failed with code $($process.ExitCode)." }
    } finally { $process.Dispose() }
}

# A real, moving local recording must initially play at least 180 frames at 720p60.
foreach ($mode in 1, 2) {
    $name = if ($mode -eq 1) { 'gpu' } else { 'economy' }
    $dir = Join-Path $root $name
    Invoke-ReplayCheck "$dir/writer" @('--replay-capture-check', $video, "$dir/rejected.mkv", "$mode")
    $logs = @(Get-ChildItem -Path "$dir/writer/logs" -Filter '*.jsonl')
    if ($logs.Count -ne 1) { throw "Unexpected log count $($logs.Count)." }
    $path = Join-Path $dir 'standalone.jsonl'
    Copy-Item -LiteralPath $logs[0].FullName -Destination $path
    $events = @(Get-Content -LiteralPath $path | ForEach-Object { $_ | ConvertFrom-Json })
    $reject = $events | Where-Object stage -eq 'link.reject' | Select-Object -First 1
    $replay = $events | Where-Object stage -eq 'link.replay' | Select-Object -First 1
    $end = $events | Where-Object stage -eq 'stream' | Select-Object -Last 1
    $d = $reject.details
    $shots = $reject.receiver_frames
    if (-not $d.run_id -or $d.run_id -ne $end.details.run_id -or $d.run_id -ne $replay.details.run_id -or
        $d.link.snr_db -ne -8 -or $d.initial_link.snr_db -ne 37 -or $d.link.link -ne 2 -or $d.revision -lt 1 -or
        $d.native_preview -ne ($mode -eq 1) -or -not $replay.details.matched -or $replay.details.sequence -ne $d.sequence -or
        $shots.Count -lt 3 -or $shots.Count -gt 12 -or $end.receiver_frames.Count -lt 3 -or
        ($events | Where-Object { $_.receiver_frames -and $_.event -notin $reject.event, $end.event })) {
        throw "Incorrect event or frame association in $path."
    }
    $previous = -1
    foreach ($sample in $shots) {
        if ($sample.elapsed_ms -le $previous -or $sample.elapsed_ms -gt $d.elapsed_ms -or
            $sample.video_index -gt $d.last_submission.video_index -or $sample.jpeg -notlike '/9j/*' -or
            $sample.counters.elapsed_ms -gt $sample.elapsed_ms) { throw "Invalid sample in $path." }
        $previous = $sample.elapsed_ms
    }
    Invoke-ReplayCheck "$dir/reader" @('--replay-ui-check', $path, "$dir/replay.png")
    [pscustomobject]@{ Mode = $name; Packet = $d.sequence; Samples = $shots.Count
        FirstMs = $shots[0].pts_ms; LastMs = $shots[-1].pts_ms; Frame = $shots[-1].video_index
        BeforeErrorMs = $d.elapsed_ms - $previous; File = $path }
}
