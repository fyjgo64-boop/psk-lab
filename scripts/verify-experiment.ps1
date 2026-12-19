#requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$App,
    [string]$Source,
    [string]$OutputDir,
    [string]$RecoveredStream
)
$ErrorActionPreference = 'Stop'
$App = (Get-Item -LiteralPath $App).FullName
if (!$OutputDir) { $OutputDir = Join-Path (Split-Path $App -Parent) "temp/m8-$([guid]::NewGuid().ToString('N'))" }
$root = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
if ($root -notlike 'D:\*' -or (Test-Path -LiteralPath $root)) { throw 'Use a new directory on D:.' }
[void](New-Item -ItemType Directory -Path $root)

function Invoke-ExperimentProcess([string]$Dir, [string[]]$Options, [int]$Expected = 0) {
    $info = [Diagnostics.ProcessStartInfo]::new($App)
    $info.UseShellExecute = $false
    $info.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $info.RedirectStandardError = $true
    $info.StandardErrorEncoding = [Text.Encoding]::UTF8
    $info.Environment['PSKLAB_LOG_DIR'] = "$Dir/logs"
    $info.Environment['PSKLAB_EXPERIMENT_DIR'] = $Dir
    $info.Environment['TEMP'] = $info.Environment['TMP'] = $Dir
    $info.Environment['QT_QPA_PLATFORM'] = 'offscreen'
    $info.Environment['QT_QPA_FONTDIR'] = Join-Path $env:WINDIR 'Fonts'
    foreach ($item in $Options) { $info.ArgumentList.Add($item) }
    $p = [Diagnostics.Process]::Start($info)
    try {
        $read = $p.StandardError.ReadToEndAsync()
        if (!$p.WaitForExit(90000)) { $p.Kill($true); throw 'M8 process timeout.' }
        $text = $read.GetAwaiter().GetResult()
        if ($text -match 'M8_PRIVATE_PAYLOAD|"jpeg"') { throw 'Payload was printed.' }
        if ($p.ExitCode -ne $Expected) { throw "$($Options[0]) failed in $Dir with $($p.ExitCode). $($text.Substring(0,[math]::Min(400,$text.Length)))" }
    } finally { $p.Dispose() }
}

function Read-Experiment([string]$Path) {
    $file = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    $counts = @{}
    $tx = [IO.MemoryStream]::new()
    $rx = [IO.MemoryStream]::new()
    try {
        if ([Text.Encoding]::ASCII.GetString($file.ReadBytes(8)) -ne 'PSKEXP01') { throw 'Bad signature' }
        $air = 0
        $backoffNs = 0L
        while ($file.BaseStream.Position -lt $file.BaseStream.Length) {
            $n = $file.ReadUInt32()
            $m = $file.ReadUInt32()
            if ($n -gt 65536 -or $m -gt 40MB) { throw 'Invalid record' }
            $meta = [Text.Encoding]::UTF8.GetString($file.ReadBytes($n)) | ConvertFrom-Json
            $bytes = $file.ReadBytes($m)
            $counts[$meta.k]++
            if ($meta.k -eq 'packet') {
                $isRetry = $null -ne $meta.PSObject.Properties['retry_of']
                $txStart = if ($isRetry) { $tx.Length - $meta.n } else { $tx.Length }
                if ($null -ne $meta.PSObject.Properties['backoff_ns']) {
                    if (!$isRetry -or $meta.backoff_ns -le 0 -or $meta.backoff_ns -gt 250000000) { throw 'Invalid retry backoff' }
                    $backoffNs += $meta.backoff_ns
                }
                if ($meta.link.radio -and ($meta.link.radio.model -ne 'none' -or $meta.link.carrier.drift_hz_s) -and
                    [Math]::Abs($meta.link.radio.start_s - ($air/1e6 + $backoffNs/1e9)) -gt 1e-9) {
                    throw 'Fading clock does not match the sum of airtime and retry backoff'
                }
                if ($meta.id -ne ($counts.packet - 1) -or $meta.tx -ne $txStart -or $meta.rx -ne $rx.Length -or
                    $meta.air0 -ne $air -or $meta.sent_us -gt $meta.us -or $meta.air -le $air) { throw 'Broken packet timeline' }
                if ($isRetry) {
                    $counts.retry++
                    if ($meta.retry_of -ne $lastOriginal -or $meta.n -ne $lastLength -or $txStart -lt 0 -or
                        [Convert]::ToBase64String($bytes,0,$meta.n) -ne [Convert]::ToBase64String($tx.GetBuffer(),$txStart,$meta.n)) {
                        throw 'Retransmission changed the pending payload'
                    }
                } else {
                    $lastOriginal = $meta.id
                    $lastLength = $meta.n
                    $tx.Write($bytes,0,$meta.n)
                }
                $rx.Write($bytes,$meta.n,($m-$meta.n))
                $air = $meta.air
            }
            if ($meta.k -eq 'iq' -and ($meta.counts | Measure-Object -Sum).Sum * 8 -ne $m) { throw 'IQ extent mismatch' }
            if ($meta.k -eq 'end') { $summary = $meta }
        }
        if (!$summary -or $summary.limited -or $summary.lost -or $summary.reference_failed -or $summary.original_failed -or
            $summary.packets -ne $counts.packet -or !$counts.iq -or $summary.tx_bytes -ne $tx.Length -or
            $summary.rx_bytes -ne $rx.Length) { throw "Incomplete experiment $Path" }
        return @{ Count = $counts; Summary = $summary; TX = $tx.ToArray(); RX = $rx.ToArray(); BackoffNs = $backoffNs }
    } finally { $file.Dispose(); $tx.Dispose(); $rx.Dispose() }
}

if ($RecoveredStream) {
    $movie = (Get-Item -LiteralPath $RecoveredStream).FullName
    $report = Get-Content -LiteralPath "$movie.json" -Raw | ConvertFrom-Json
    $path = Join-Path (Split-Path -Parent $movie) ([IO.Path]::GetFileName($report.experiment))
    $result = Read-Experiment $path
    $digest = (Get-FileHash -LiteralPath $movie -Algorithm SHA256).Hash
    $repair = $report.carrier_recovery
    if (!$report.recovered -or !$result.Summary.mapping -or !$result.Count.retry -or
        [Math]::Abs($result.BackoffNs/1e6 - $repair.backoff_ms) -gt 1e-6 -or
        $result.Count.retry -ne $repair.retries -or $result.Summary.retries -ne $repair.retries -or
        $result.Summary.repaired_packets -ne $repair.repaired_packets -or
        $result.Summary.rejected -ne $repair.repaired_rejections -or
        $digest -ne $report.tx_sha256 -or $digest -ne $report.rx_sha256 -or
        $digest -ne [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($result.TX)) -or
        $digest -ne [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($result.RX))) {
        throw 'M8 did not preserve the original media and ordered retransmissions.'
    }
    Invoke-ExperimentProcess $root @('--experiment-eye-check',$path)
    [pscustomobject]@{ Packets = $result.Count.packet; Retries = $result.Count.retry
        TX = $result.TX.Length; RX = $result.RX.Length; IQ = $result.Count.iq }
    return
}

if ($Source) {
    $Source = (Get-Item -LiteralPath $Source).FullName
    $cases = @('gpu','economy')
} else {
    $cases = @('file','weak','rician','carrier')
    $inputPath = Join-Path $root 'fixture.bin'
    [IO.File]::WriteAllText($inputPath,'M8_PRIVATE_PAYLOAD' * 260)
    $private = @('--live','synthetic',"$root/blocked.mkv",'hevc','360','30','3','900','4')
    Invoke-ExperimentProcess $root ($private + @('test-capture','metrics-only','experiment')) 2
    Invoke-ExperimentProcess $root ($private + @('live-url','experiment-full')) 2
    Invoke-ExperimentProcess $root ($private + @('live-url','experiment-sync')) 2
    Invoke-ExperimentProcess $root ($private + @('camera','experiment-sync')) 2
    if (Get-ChildItem -LiteralPath $root -Filter '*.pskexp*') { throw 'Recording was not authorized.' }
}
foreach ($case in $cases) {
    $dir = (New-Item -ItemType Directory -Path "$root/$case").FullName
    if ($Source) {
        $mode = if ($case -eq 'gpu') { '1' } else { '2' }
        Invoke-ExperimentProcess $dir @('--experiment-capture-check',$Source,"$dir/rejected.mkv",$mode)
    } else {
        $argsForFile = @('--transfer',$inputPath,"$dir/received.bin",'raw','0','0','0','adaptive','experiment-full')
        if ($case -eq 'rician') { $argsForFile += @('fading=rician','speed-kmh=3','k-db=10') }
        if ($case -eq 'carrier') {
            $argsForFile += @('sync=closed','cfo-hz=2500','phase-deg=35','phase-step=65','pll-ki=0.012')
        }
        if ($case -eq 'weak') { Invoke-ExperimentProcess $dir ($argsForFile+'poor-channel') 1 }
        else { Invoke-ExperimentProcess $dir $argsForFile }
    }
    $items = @(Get-ChildItem -LiteralPath $dir -Filter '*.pskexp')
    if ($items.Count -ne 1) { throw 'Missing or duplicate experiment.' }
    $path = $items[0].FullName
    $result = Read-Experiment $path
    if ($case -eq 'carrier') {
        $report = Get-Content -LiteralPath "$dir/received.bin.json" -Raw | ConvertFrom-Json
        $history = $report.carrier_history
        if ($report.carrier.ki -ne 0.012 -or $history.locked_packets -ne $result.Count.packet -or
            $history.losses -ne $result.Count.packet -or $history.relocks -ne $history.losses) {
            throw 'Missing carrier observations in the recorded file experiment.'
        }
    }
    if ($Source) {
        if ($result.Count.rx -lt 180 -or $result.Count.tx -ne $result.Count.original -or
            $result.Count.tx -ne $result.Count.block -or $result.Summary.rejected -lt 1 -or
            $result.Summary.trigger_us -lt 0 -or (Test-Path "$dir/rejected.mkv")) { throw "Invalid video reference $path" }
    } else {
        $expected = [Convert]::ToBase64String([IO.File]::ReadAllBytes($inputPath))
        if ([Convert]::ToBase64String($result.TX) -ne $expected -or $result.Count.iq -ne $result.Count.packet -or
            ($case -ne 'weak' -and [Convert]::ToBase64String($result.RX) -ne $expected) -or
            ($case -eq 'weak' -and (!$result.Summary.rejected -or (Test-Path "$dir/received.bin")))) { throw 'Payload mismatch' }
    }
    Invoke-ExperimentProcess $dir @('--experiment-ui-check',$path,"$dir/replay.png")
    if ($case -eq 'file') {
        $bad = [IO.File]::ReadAllBytes($path)
        $bad[350] = $bad[350] -bxor 1
        [IO.File]::WriteAllBytes("$dir/damaged.bin",$bad)
        Invoke-ExperimentProcess $dir @('--experiment-ui-check',"$dir/damaged.bin","$dir/invalid.png") 3
        if (Test-Path "$dir/invalid.png") { throw 'Damaged experiment accepted' }
    }
    [pscustomobject]@{ Case = $case; Packets = $result.Count.packet; Rejected = $result.Summary.rejected
        IQ = $result.Count.iq; Original = $result.Count.original; TX = $result.Count.tx; RX = $result.Count.rx; File = $path }
}
