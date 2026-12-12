#requires -Version 7.2
param([Parameter(Mandatory)][string]$App)

$ErrorActionPreference = 'Stop'
$testRoot = Join-Path (Split-Path $App -Parent) "temp/diagnostics-$([guid]::NewGuid().ToString('N'))"
if ($testRoot -notlike 'D:\*') { throw 'Keep diagnostic tests on D:.' }
[void](New-Item -ItemType Directory -Path $testRoot)

function Invoke-LogCheck([string]$Name, [string[]]$Options, [int]$Expected) {
    $logs = Join-Path $testRoot $Name
    $info = [Diagnostics.ProcessStartInfo]::new($App)
    $info.UseShellExecute = $false
    $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $info.RedirectStandardError = $true
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    $info.Environment['TEMP'] = $info.Environment['TMP'] = $testRoot
    $info.Environment['QT_QPA_PLATFORM'] = 'offscreen'
    $info.Environment['PSKLAB_LOG_DIR'] = $logs
    foreach ($value in $Options) { $info.ArgumentList.Add($value) }
    $process = [Diagnostics.Process]::Start($info)
    try {
        $read = $process.StandardError.ReadToEndAsync()
        if (-not $process.WaitForExit(12000)) { $process.Kill($true); throw "$Name timed out." }
        $text = $read.GetAwaiter().GetResult()
        if ($process.ExitCode -ne $Expected) { throw "$Name failed with exit $($process.ExitCode). $text" }
    } finally {
        $process.Dispose()
    }
    if ($text -match 'PRIVATE_|private-input\.bin|example\.invalid') { throw "$Name printed private information." }
    if ($Name -eq 'blocked') {
        if ($text -notmatch 'Cannot save diagnostic' -or $text -notmatch 'link.replay') { throw 'Silent write failure.' }
        return
    }
    if ($Name -eq 'clean' -and -not (Test-Path -LiteralPath $logs)) { return }
    $files = @(Get-ChildItem -LiteralPath $logs -Filter '*.jsonl')
    if ($files.Count -ne 1) { throw "$Name created $($files.Count) logs." }
    $id = 0
    foreach ($line in Get-Content -LiteralPath $files[0].FullName -Encoding utf8) {
        $entry = $line | ConvertFrom-Json
        if ($entry.event -ne (++$id) -or -not $entry.utc -or -not $text.Contains($line)) {
            throw "$Name did not print and persist the same events in order."
        }
        $entry
    }
}

$inputPath = Join-Path $testRoot 'private-input.bin'
$outputPath = Join-Path $testRoot 'rx.bin'
[IO.File]::WriteAllText($inputPath, ('PRIVATE_PAYLOAD' * 640))
$options = @('--transfer', $inputPath, $outputPath, 'raw', '0', '0', '0', 'adaptive')
$failed = @(Invoke-LogCheck 'weak' ($options + 'poor-channel') 1)
$report = Get-Content -Raw -LiteralPath "$outputPath.json" | ConvertFrom-Json
$rejected = @($failed | Where-Object stage -eq 'link.reject')
$replay = @($failed | Where-Object stage -eq 'link.replay')
$summary = @($failed | Where-Object stage -eq 'transfer')
if ($report.written -or (Test-Path -LiteralPath $outputPath) -or $report.crc_failed_frames -ne 10 -or
    ($rejected.details.rejected -join ',') -ne '1,2,4,8' -or $summary.Count -ne 1 -or $summary[0].details.rejected -ne 10 -or
    $replay.Count -ne 1 -or -not $replay[0].details.matched -or $replay[0].details.replay.accepted -or
    $replay[0].details.observed.bit_errors -le 0 -or $replay[0].details.link.snr_db -ne -8 -or
    $replay[0].details.run_id -ne $report.run_id -or -not $report.run_id) { throw 'Bad packet diagnostics or recovery.' }

$ui = @(Invoke-LogCheck 'ui' @('--runtime-log-ui') 0)
if (-not ($ui | Where-Object { $_.stage -eq 'link.replay' -and $_.details.last -and $_.details.matched })) {
    throw 'GUI replay was not recorded.'
}
if (-not ($ui | Where-Object { $_.stage -eq 'link.replay' -and $_.details.revision -eq 1 -and
    $_.details.observed.reason -eq 'crc32' -and $_.details.matched -and $_.details.link.snr_db -eq 37 -and
    $_.details.initial_link.echo_gain -eq 0 -and $_.details.link.echo_gain -eq 0.6 })) {
    throw 'The rejected packet did not use its original link settings.'
}
$stream = @(Invoke-LogCheck 'bad-url' @('--live', 'invalid://example.invalid/?token=PRIVATE_TOKEN',
    "$testRoot/rx.mkv", 'hevc', '360', '30', '3', '900', '4', 'live-url') 1)
if (-not ($stream | Where-Object { $_.stage -eq 'stream' -and $_.details.source -eq 'live' })) {
    throw 'Live input failure missing.'
}
[IO.File]::WriteAllText("$testRoot/blocked", "preserve")
Invoke-LogCheck 'blocked' ($options + 'poor-channel') 1
if ([IO.File]::ReadAllText("$testRoot/blocked") -ne 'preserve') { throw 'Log path overwritten.' }
$clean = @(Invoke-LogCheck 'clean' $options 0)
if (($clean | Where-Object level -eq 'error') -or
    (Get-FileHash -LiteralPath $inputPath).Hash -ne (Get-FileHash -LiteralPath $outputPath).Hash) {
    throw 'Clean transfer affected by diagnostics.'
}
Write-Output 'Runtime logging, GUI replay, redaction, unwritable directory and clean transfer passed.'
