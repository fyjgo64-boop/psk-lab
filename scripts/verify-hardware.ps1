#requires -Version 7.2
[CmdletBinding()]
param(
    [ValidateSet('Preflight', 'Interactive', 'Retest', 'Resume', 'Physical')]
    [string]$Mode = 'Preflight',
    [ValidateSet('Camera', 'Display')]
    [string[]]$RetestItem = @('Camera', 'Display'),
    [ValidatePattern('^\d{8}T\d{6}Z-[0-9a-f]{12}$')]
    [string]$RunId,
    [string]$AppDir = 'build/av-stability',
    [string]$QtBin = 'D:\Qt\6.12.1\msvc2022_64\bin',
    [string]$Python,
    [string]$ColdAppDir = '.local/m5-m7-acceptance/cold-ready',
    [string]$StartupSource = '.local/m5-m7-acceptance/startup-source.mp4',
    [string]$PhysicalCsv,
    [int]$SampleRateHz,
    [string]$Instrument
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$project = Split-Path -Parent $PSScriptRoot
$version = '1.3.1'
$data = Join-Path $project "docs/data/$version"
$base = Join-Path $project '.local/hardware-acceptance'
$entry = $PSCommandPath
$started = [DateTimeOffset]::UtcNow
$id = $started.ToString('yyyyMMddTHHmmssZ') + '-' + [guid]::NewGuid().ToString('N').Substring(0, 12)
$run = Join-Path $base $id
$null = New-Item -Path $run -ItemType Directory -Force
$checks = [ordered]@{}
$ready = 'PREPARING'
$current = [ordered]@{ schema_version = 1; run_id = $id; parent_run_id = $RunId
    mode = $Mode; software_version = $version; directory = $run; started_at = $started.ToLocalTime().ToString('o') }
$clock = [Diagnostics.Stopwatch]::StartNew()
$caseNames = 'dependencies', 'manual-voice', 'git-release', 'audio-endpoints', 'camera-inventory',
    'udp-live', 'camera-av', 'physical-av', 'physical-end-to-end',
    'display-mode', 'display-timing', 'display-content', 'display-4k120', 'display-physical-pixels',
    'reboot-checkpoint', 'reboot-run', 'word-pdf'
if ($Mode -eq 'Retest') { $caseNames = @() }
if ($Mode -eq 'Preflight') { $caseNames = 'dependencies', 'manual-voice', 'audio-endpoints', 'camera-inventory' }

function Resolve-ProjectPath([string]$Path) {
    [IO.Path]::GetFullPath($Path, $project)
}

function Get-Tool([string]$Name) {
    $tool = (Get-Command -Name $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
    if (-not $tool -and $Name -in 'pdfinfo.exe', 'pdftoppm.exe') {
        $candidate = Join-Path (Split-Path $PSHOME -Parent) "poppler/Library/bin/$Name"
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
    return $tool
}

function Read-Json([string]$Path) {
    if (Test-Path -LiteralPath $Path -PathType Leaf) {
        Get-Content -LiteralPath $Path -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable
    }
}

function Write-Json([string]$Name, $Value) {
    $path = Join-Path $run $Name
    [IO.File]::WriteAllText("$path.tmp", ($Value | ConvertTo-Json -Depth 30))
    [IO.File]::Move("$path.tmp", $path, $true)
}

function Hash-File([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Result([ValidateSet('PASS', 'FAIL', 'BLOCKED')] [string]$Verdict, [string]$Reason, $Evidence = $null) {
    [ordered]@{ verdict = $Verdict; reason = $Reason; evidence = $Evidence }
}

function Update-Run([switch]$Finished) {
    $current.readiness = $ready
    $current.updated_at = [DateTimeOffset]::Now.ToString('o')
    $current.finished_at = if ($Finished) { $current.updated_at }
    $current.results = @(foreach ($name in $checks.Keys) {
        $item = $checks[$name]
        [ordered]@{ item = $name; verdict = $item.verdict; reason = $item.reason; json = "$name.json" }
    })
    Write-Json 'run.json' $current
}

function Save-Result([string]$Name, [System.Collections.IDictionary]$Report, [DateTimeOffset]$Began, [switch]$Quiet) {
    $item = [ordered]@{ schema_version = 1; run_id = $id; item = $Name; mode = $Mode
        started_at = $Began.ToString('o'); finished_at = [DateTimeOffset]::Now.ToString('o')
        verdict = $Report.verdict; reason = $Report.reason; evidence = $Report.evidence }
    Write-Json "$Name.json" $item
    $checks[$Name] = $item
    if (-not $Quiet) {
        Update-Run
        Write-Host "[$($item.verdict)] $Name  $($item.reason)"
    }
}

function Check([string]$Name, [scriptblock]$Action) {
    $began = [DateTimeOffset]::Now
    try {
        $report = & $Action
        if ($report -isnot [System.Collections.IDictionary] -or -not $report.verdict) {
            throw "验收项 $Name 未返回判定"
        }
    } catch {
        $cause = $_.Exception.GetBaseException()
        $access = $cause -is [UnauthorizedAccessException] -or
            ($cause -is [ComponentModel.Win32Exception] -and $cause.NativeErrorCode -in 5, 740, 1260)
        $report = Result $(if ($access) { 'BLOCKED' } else { 'FAIL' }) $cause.Message @{
            exception = $cause.GetType().FullName; hresult = $cause.HResult; location = $_.InvocationInfo.PositionMessage }
    }
    Save-Result $Name $report $began
}

function Run-Tool([string]$Path, [string[]]$Arguments, [string]$Name, [int]$Timeout, [string]$Platform = '',
                  [switch]$Visible, [switch]$SummaryOnly) {
    $info = [Diagnostics.ProcessStartInfo]::new($Path)
    $info.UseShellExecute = $false
    $info.WorkingDirectory = $run
    $info.CreateNoWindow = -not $Visible
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.Environment['TEMP'] = $run
    $info.Environment['TMP'] = $run
    $null = $info.Environment.Remove('FFREPORT')
    if ($Platform) { $info.Environment['QT_QPA_PLATFORM'] = $Platform }
    foreach ($argument in $Arguments) { $info.ArgumentList.Add($argument) }
    $start = [DateTimeOffset]::Now
    $process = [Diagnostics.Process]::Start($info)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $timedOut = -not $process.WaitForExit($Timeout * 1000)
        if ($timedOut) { $process.Kill($true); $process.WaitForExit() }
        $output = $stdout.GetAwaiter().GetResult()
        $errorText = $stderr.GetAwaiter().GetResult()
        if (-not $SummaryOnly) {
            [IO.File]::WriteAllText((Join-Path $run "$Name.stdout.txt"), $output)
            [IO.File]::WriteAllText((Join-Path $run "$Name.stderr.txt"), $errorText)
        }
        return [ordered]@{ exit = $process.ExitCode; timed_out = $timedOut; started_at = $start.ToString('o')
            finished_at = [DateTimeOffset]::Now.ToString('o'); stdout = $output; stderr = $errorText }
    } finally {
        if (-not $process.HasExited) { $process.Kill($true); $process.WaitForExit() }
        $process.Dispose()
    }
}

function Test-PermissionError([string]$Message) {
    $Message -match '0x80070005|0x800704ec|permission denied|access is denied|access denied|拒绝访问|不允许|未允许|无法打开所选麦克风'
}

if ($Mode -eq 'Retest' -and -not $PSBoundParameters.ContainsKey('AppDir')) { $AppDir = 'build/final-acceptance-cuda' }
$appPath = Resolve-ProjectPath $AppDir
$app = Join-Path $appPath 'PSKLab.exe'
$voice = Join-Path $appPath 'psklab_manual_voice.exe'
$probe = Join-Path $appPath 'psklab_display_probe.exe'
$core = Join-Path $appPath 'psklab_check.exe'
$ffmpeg = Get-Tool 'ffmpeg.exe'
$ffprobe = Get-Tool 'ffprobe.exe'
$pdfinfo = Get-Tool 'pdfinfo.exe'
$pdftoppm = Get-Tool 'pdftoppm.exe'
$pwsh = Join-Path $PSHOME 'pwsh.exe'
if (-not $Python) {
    $Python = if (Test-Path -LiteralPath 'D:\Python3.13.2\python.exe') { 'D:\Python3.13.2\python.exe' } else { Get-Tool 'python.exe' }
}

function Get-Word {
    foreach ($hive in 'HKCU:', 'HKLM:') {
        $key = "$hive\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\WINWORD.EXE"
        $wordPath = (Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue).'(default)'
        if ($wordPath -and (Test-Path -LiteralPath $wordPath -PathType Leaf)) { return $wordPath }
    }
    Get-Tool 'winword.exe'
}

function Test-GitRelease {
    if (-not (Get-Tool 'git.exe') -or -not (Test-Path -LiteralPath (Join-Path $project '.git'))) {
        return Result BLOCKED '缺少可读的 Git 工作树'
    }
    $argsForGit = @('--no-optional-locks', '-C', $project)
    $status = @(& git.exe @argsForGit -c core.quotepath=false status --porcelain=v1 --untracked-files=normal)
    if ($LASTEXITCODE -ne 0) { return Result BLOCKED 'Git 无法读取工作树状态' }
    $status | Set-Content -LiteralPath (Join-Path $run 'git-status.txt') -Encoding utf8
    $branch = & git.exe @argsForGit branch --show-current
    $head = & git.exe @argsForGit rev-parse --verify HEAD
    $ref = "refs/remotes/origin/$branch"
    $tracking = & git.exe @argsForGit rev-parse --verify --quiet $ref
    $tag = "v$version"
    $tagCommit = & git.exe @argsForGit rev-parse --verify --quiet "refs/tags/$tag^{commit}"
    $diffCheck = @(& git.exe @argsForGit diff --check 2>&1)
    $diffExit = $LASTEXITCODE
    $record = [ordered]@{ branch = $branch; head = $head; cached_remote_ref = $ref; cached_remote_commit = $tracking
        expected_tag = $tag; local_tag_commit = $tagCommit; changed_status_lines = $status.Count
        status_log = 'git-status.txt'; diff_check_exit = $diffExit; diff_check = @($diffCheck | ForEach-Object { [string]$_ })
        remote_contacted = $false; action = 'read-only' }
    if ($status.Count -or -not $tagCommit -or $tagCommit -ne $head) {
        return Result BLOCKED '待审核并归档 1.3.1 基线及本次改动，版本标签待核对' $record
    }
    Result BLOCKED '本地提交与标签一致，远端引用待获授权后核验' $record
}

function Get-BootEvidence {
    if (-not ('PskHardware.WindowsUptime' -as [type])) {
        Add-Type -Namespace PskHardware -Name WindowsUptime -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern ulong GetTickCount64();
'@
    }
    $uptime = [PskHardware.WindowsUptime]::GetTickCount64()
    $boot = [DateTimeOffset]::UtcNow.AddMilliseconds(-[double]$uptime)
    return @{ boot_utc = $boot.ToString('o'); boot_age_seconds = $uptime / 1000.0; basis = 'GetTickCount64' }
}

function Get-ColdCacheCount([string]$Directory) {
    $cache = Join-Path $Directory 'results/.cuda-codec-cache'
    if (Test-Path -LiteralPath $cache -PathType Container) {
        return @(Get-ChildItem -LiteralPath $cache -File -Recurse -Force).Count
    }
    return 0
}

function New-RebootCheckpoint {
    $cold = Resolve-ProjectPath $ColdAppDir
    $source = Resolve-ProjectPath $StartupSource
    $coldExe = Join-Path $cold 'PSKLab.exe'
    if (-not (Test-Path -LiteralPath $source -PathType Leaf) -or -not (Test-Path -LiteralPath $coldExe -PathType Leaf)) {
        return Result BLOCKED '需要现有 5 秒 HEVC 源片及独立的新安装目录' @{ source = $source; app = $coldExe }
    }
    if ($appPath -eq $cold) { return Result BLOCKED '重启复验需要独立安装目录' }
    $bootInfo = Get-BootEvidence
    $count = Get-ColdCacheCount $cold
    $checkpoint = [ordered]@{ run_id = $id; software_version = $version; created_at = [DateTimeOffset]::UtcNow.ToString('o')
        boot_utc = $bootInfo.boot_utc; boot_age_seconds = $bootInfo.boot_age_seconds; cold_app_dir = $cold
        source = $source; source_sha256 = Hash-File $source; app_sha256 = Hash-File $coldExe; cache_files = $count
        resume_command = "& ""$entry"" -Mode Resume -RunId $id" }
    if ($count) { return Result BLOCKED '重启专用安装目录已有编解码缓存' $checkpoint }
    Write-Json 'checkpoint.json' $checkpoint
    Write-Host $checkpoint.resume_command
    Result PASS '重启检查点已就绪' $checkpoint
}

function Resume-Reboot {
    $checkpoint = Read-Json (Join-Path $base "$RunId/checkpoint.json")
    if (-not $checkpoint -or $checkpoint.run_id -ne $RunId -or $checkpoint.software_version -ne $version) {
        return Result BLOCKED '找不到对应 1.3.1 检查点' @{ parent_run_id = $RunId }
    }
    $bootInfo = Get-BootEvidence
    $record = [ordered]@{ previous_boot_utc = $checkpoint.boot_utc; checkpoint_created_at = $checkpoint.created_at
        current_boot = $bootInfo; checkpoint_run_id = $RunId }
    if ([DateTimeOffset]$bootInfo.boot_utc -le [DateTimeOffset]$checkpoint.boot_utc -or
        [DateTimeOffset]$bootInfo.boot_utc -lt [DateTimeOffset]$checkpoint.created_at) {
        return Result BLOCKED 'Windows 开机时间早于本次检查点，仍待用户主动重启' $record
    }
    if (-not $ffprobe) { return Result BLOCKED 'PATH 中缺少 FFprobe' $record }
    $coldExe = Join-Path $checkpoint.cold_app_dir 'PSKLab.exe'
    if (-not (Test-Path -LiteralPath $coldExe -PathType Leaf) -or
        -not (Test-Path -LiteralPath $checkpoint.source -PathType Leaf)) {
        return Result BLOCKED '检查点中的程序或源片缺失' $record
    }
    if ((Hash-File $coldExe) -ne $checkpoint.app_sha256 -or (Hash-File $checkpoint.source) -ne $checkpoint.source_sha256) {
        return Result BLOCKED '程序或源片与检查点哈希不一致' $record
    }
    $record.cache_files_before = Get-ColdCacheCount $checkpoint.cold_app_dir
    if ($record.cache_files_before) { return Result BLOCKED '重启专用安装目录已有编解码缓存' $record }
    $output = Join-Path $run 'startup'
    $argsForStartup = @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'verify-m7.ps1'), '-Startup',
        '-Source', $checkpoint.source, '-AppDir', $checkpoint.cold_app_dir, '-OutputDir', $output)
    $record.process = Run-Tool $pwsh $argsForStartup 'startup' 130
    $record.measurement = Read-Json (Join-Path $output 'summary.json')
    $trials = $record.measurement.Trials
    if ($record.process.exit -eq 0 -and -not $record.process.timed_out -and $trials.Count -eq 2 -and
        $trials[0].CodecCacheFilesBefore -eq 0 -and @($trials | Where-Object { $_.RealtimePassed }).Count -eq 2) {
        return Result PASS '已核对本次重启、首轮空缓存及两次视频恢复' $record
    }
    Result FAIL '重启后启动复验未达到既定实时性或完整性标准' $record
}

function Test-PhysicalMeasurements {
    $selection = [DateTimeOffset]::Now
    if (-not $PhysicalCsv -or $SampleRateHz -lt 48000 -or -not $Instrument -or
        -not (Test-Path -LiteralPath (Join-Path $base "$RunId/run.json") -PathType Leaf)) {
        $blocked = Result BLOCKED '需要关联运行、共时基事件 CSV、仪器信息及至少 48 kHz 采样率'
        Save-Result 'physical-av' $blocked $selection
        Save-Result 'physical-end-to-end' $blocked $selection
        return
    }
    $path = Resolve-ProjectPath $PhysicalCsv
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        $blocked = Result BLOCKED '共时基事件 CSV 缺失' @{ csv = $path }
        Save-Result 'physical-av' $blocked $selection
        Save-Result 'physical-end-to-end' $blocked $selection
        return
    }
    $rows = @(Import-Csv -LiteralPath $path)
    $sourceColumns = $rows.Count -gt 0 -and $rows[0].PSObject.Properties['source_flash_sample'] -and
        $rows[0].PSObject.Properties['source_sound_sample']
    $video = [Collections.Generic.List[double]]::new()
    $audio = [Collections.Generic.List[double]]::new()
    $av = [Collections.Generic.List[double]]::new()
    $lastScreen = $lastSpeaker = $lastFlash = $lastSound = -1L
    $sourceComplete = $sourceColumns
    foreach ($row in $rows) {
        $screen = $speaker = $flash = $sound = 0L
        if (-not [long]::TryParse($row.screen_sample, [ref]$screen) -or
            -not [long]::TryParse($row.speaker_sample, [ref]$speaker) -or
            $screen -le $lastScreen -or $speaker -le $lastSpeaker) { break }
        $av.Add(1000.0 * [Math]::Abs($screen - $speaker) / $SampleRateHz)
        if ($sourceColumns) {
            if (-not [long]::TryParse($row.source_flash_sample, [ref]$flash) -or
                -not [long]::TryParse($row.source_sound_sample, [ref]$sound) -or
                $flash -le $lastFlash -or $sound -le $lastSound -or $flash -gt $screen -or $sound -gt $speaker) {
                $sourceComplete = $false
            } else {
                $video.Add(1000.0 * ($screen - $flash) / $SampleRateHz)
                $audio.Add(1000.0 * ($speaker - $sound) / $SampleRateHz)
                $lastFlash = $flash
                $lastSound = $sound
            }
        }
        $lastScreen = $screen
        $lastSpeaker = $speaker
    }
    $record = [ordered]@{ instrument_and_sensor_placement = $Instrument; sample_rate_hz = $SampleRateHz
        source_csv = $path; sha256 = Hash-File $path; supplied_pairs = $rows.Count; valid_output_pairs = $av.Count
        mode = 'operator-supplied event indices, simultaneous channels from one external instrument' }
    if ($av.Count -lt 20 -or $av.Count -ne $rows.Count) {
        $invalid = Result BLOCKED '需要至少 20 组严格递增且每行正确配对的外部事件采样点' $record
        Save-Result 'physical-av' $invalid $selection
        Save-Result 'physical-end-to-end' $invalid $selection
        return
    }
    Copy-Item -LiteralPath $path -Destination (Join-Path $run 'physical-events.csv')
    $p95Index = [int][Math]::Ceiling(0.95 * $av.Count) - 1
    $av.Sort()
    $record.av_absolute_p95_ms = $av[$p95Index]
    $record.av_limit_ms = 80
    $avResult = if ($av[$p95Index] -le 80) {
        Result PASS '外部共时基音画偏差达到 80 ms P95 阈值' $record
    } else { Result FAIL '外部共时基音画偏差超过 80 ms P95 阈值' $record }
    Save-Result 'physical-av' $avResult $selection
    if (-not $sourceComplete -or $video.Count -ne $av.Count) {
        Save-Result 'physical-end-to-end' (Result BLOCKED '同一记录器缺少有效的源闪光和源声事件通道' $record) $selection
        return
    }
    $video.Sort()
    $audio.Sort()
    $record.video_end_to_end_p95_ms = $video[$p95Index]
    $record.audio_end_to_end_p95_ms = $audio[$p95Index]
    $record.latency_limit_ms = $null
    Save-Result 'physical-end-to-end' (Result PASS '源端与恢复端时延已实测，项目未指定端到端上限' $record) $selection
}

function Test-NativeWord {
    $docx = Join-Path $project 'docs/PSK_Lab_课程设计报告.docx'
    $word = Get-Word
    if (-not $word -or -not $pdfinfo -or -not $pdftoppm -or -not (Test-Path -LiteralPath $docx -PathType Leaf)) {
        return Result BLOCKED '需要本机 Word、课程设计 DOCX、pdfinfo 和 pdftoppm' @{
            word = $word; source = $docx; pdfinfo = $pdfinfo; pdftoppm = $pdftoppm }
    }
    if ((Read-Host '在 Word 中分页并导出正式 PDF，输入 WORD 开始，回车跳过') -cne 'WORD') {
        return Result BLOCKED '用户跳过 Word 原生分页与导出'
    }
    $working = Join-Path $run 'word-review.docx'
    $pdf = Join-Path $run 'PSK_Lab_课程设计报告.pdf'
    $record = [ordered]@{ source = $docx; source_sha256 = Hash-File $docx; copy = $working; pdf = $pdf }
    Copy-Item -LiteralPath $docx -Destination $working
    Start-Process -FilePath $word -ArgumentList @('/n', ('"{0}"' -f $working))
    Write-Host "在 Word 的打印布局更新整张目录并等待重新分页。用 文件 → 导出 → 创建 PDF/XPS 导出全部页面到此路径"
    Write-Host $pdf
    $wordPages = 0
    $pages = Read-Host '导出完成后输入 Word 状态栏的总页数。无法操作时回车'
    if (-not [int]::TryParse($pages, [ref]$wordPages) -or $wordPages -lt 1 -or -not (Test-Path -LiteralPath $pdf -PathType Leaf)) {
        return Result BLOCKED '未收到 Word 页数或本次正式 PDF' $record
    }
    $record.word_pages = $wordPages
    $record.pdf_sha256 = Hash-File $pdf
    $info = Run-Tool $pdfinfo @('-enc', 'UTF-8', $pdf) 'word-pdfinfo' 15
    $fields = [ordered]@{}
    foreach ($line in ($info.stdout -split '\r?\n')) {
        if ($line -match '^(Creator|Producer|Pages|Page size):\s*(.+)$') { $fields[$Matches[1]] = $Matches[2].Trim() }
    }
    $record.pdf_metadata = $fields
    if ($info.exit -ne 0 -or $info.timed_out -or $fields.Pages -ne "$wordPages" -or
        "$($fields.Creator) $($fields.Producer)" -notmatch 'Microsoft.*Word') {
        return Result FAIL 'PDF 读取、页数或 Word 导出来源核对失败' $record
    }
    $rendered = Join-Path $run 'word-pages'
    $null = New-Item -Path $rendered -ItemType Directory
    $render = Run-Tool $pdftoppm @('-r', '100', '-png', $pdf, (Join-Path $rendered 'page')) 'word-render' 60
    $record.rendered_pages = @(Get-ChildItem -LiteralPath $rendered -Filter 'page-*.png' -File).Count
    if ($render.exit -ne 0 -or $render.timed_out -or $record.rendered_pages -ne $wordPages) {
        return Result FAIL '正式 PDF 未能逐页渲染' $record
    }
    Write-Host "逐页查看 PDF 或 $rendered 中的页面。检查目录页码、章节分页、表图和文字是否截断。"
    $mark = Read-Host '逐页检查通过输入 CHECKED，发现缺陷输入 FAIL，回车留待复查'
    $record.visual_review = $mark
    if ($mark -ceq 'CHECKED') { return Result PASS 'Word 原生导出、页数、全部页面渲染和人工排版检查通过' $record }
    if ($mark -ceq 'FAIL') { return Result FAIL '用户报告原生 PDF 存在排版缺陷' $record }
    Result BLOCKED '正式 PDF 已生成，待逐页排版复查' $record
}

. (Join-Path $PSScriptRoot 'hardware-media.ps1')

function Invoke-TargetedRetest([bool]$InteractiveConsole) {
    $current.retest_items = $RetestItem
    $current.interactive_console = $InteractiveConsole
    $current.app_directory = $appPath
    $current.binaries_sha256 = [ordered]@{}
    foreach ($path in $app, $probe) {
        if (Test-Path -LiteralPath $path -PathType Leaf) {
            $current.binaries_sha256[[IO.Path]::GetFileName($path)] = Hash-File $path
        }
    }
    Update-Run
    Write-Host "RETEST $id  $run"
    $items = @()
    if ('Camera' -in $RetestItem) {
        $items += 'camera-av'
        Check 'camera-av' {
            if (-not $InteractiveConsole) { return Result BLOCKED '实体采集需要用户在可见终端主动启动' }
            if (-not (Test-Path -LiteralPath $app -PathType Leaf) -or -not $ffmpeg) {
                return Result BLOCKED '缺少 PSKLab.exe 或 FFmpeg'
            }
            Invoke-CameraAv
        }
    }
    if ('Display' -in $RetestItem) {
        $items += 'display-content'
        if (-not $InteractiveConsole -or -not (Test-Path -LiteralPath $app -PathType Leaf) -or
            -not (Test-Path -LiteralPath $probe -PathType Leaf)) {
            Check 'display-content' { Result BLOCKED '桌面内容测量需要用户在可见终端启动 PSK Lab 和显示探针' }
        } else {
            Invoke-DisplayChecks -ContentOnly -SummaryOnly
            if (-not $checks.Contains('display-content')) {
                Check 'display-content' { Result BLOCKED $checks['display-mode'].reason @{ measurement_verdict = 'inconclusive' } }
            }
        }
    }
    $verdicts = @($items | ForEach-Object { $checks[$_].verdict })
    if ('FAIL' -in $verdicts) { return 'FAIL' }
    if ('BLOCKED' -in $verdicts) { return 'BLOCKED' }
    return 'PASS'
}
$historyPath = Join-Path $data 'm5-m7-acceptance/access-and-scope.json'
$history = Read-Json $historyPath
$priorItems = @{ 'udp-live' = 'udp_live'; 'camera-av' = 'camera'
    'display-mode' = 'native_preview_and_display'; 'word-pdf' = 'word_native_pagination_and_pdf' }
foreach ($case in $caseNames) {
    $why = switch ($case) {
        'udp-live' { '待在获得本机回环访问权限的普通桌面会话运行' }
        'camera-av' { '待在可见桌面确认 Qt 设备、隐私场景与采集' }
        'physical-av' { '待接共时基的光电和声学传感器' }
        'physical-end-to-end' { '待共时基记录源端和恢复端光声事件' }
        'display-mode' { '待在直接登录的可见桌面读取实际模式和刷新率' }
        'display-physical-pixels' { '待外部光电或高速成像测量物理刷新' }
        'reboot-run' { '待用户主动重启后运行检查点命令' }
        'word-pdf' { '待用户在本机 Word 分页、导出并复查 PDF' }
        default { "本次 $Mode 会话尚未执行此项" }
    }
    $earlier = if ($history -and $priorItems.ContainsKey($case)) {
        @{ previous_evidence = $history[$priorItems[$case]]; previous_evidence_path = $historyPath }
    }
    Save-Result $case (Result BLOCKED $why $earlier) $started.ToLocalTime() -Quiet
}
Update-Run
Write-Host "运行编号 $id"
Write-Host "结果目录 $run"

try {
    if ($Mode -in 'Resume', 'Physical' -and -not $RunId) {
        $ready = 'BLOCKED'
        Write-Host '请提供已有运行的 RunId。'
        exit 2
    }
    if ($Mode -eq 'Resume') {
        Check 'reboot-run' { Resume-Reboot }
        $ready = $checks['reboot-run'].verdict
        exit $(if ($ready -eq 'PASS') { 0 } elseif ($ready -eq 'BLOCKED') { 2 } else { 1 })
    }
    if ($Mode -eq 'Physical') {
        Test-PhysicalMeasurements
        $verdicts = $checks['physical-av'].verdict, $checks['physical-end-to-end'].verdict
        $ready = if ('FAIL' -in $verdicts) { 'FAIL' } elseif ('BLOCKED' -in $verdicts) { 'BLOCKED' } else { 'PASS' }
        exit $(if ($ready -eq 'PASS') { 0 } elseif ($ready -eq 'BLOCKED') { 2 } else { 1 })
    }
    $savedPath = $env:Path
    try {
        if (Test-Path -LiteralPath $QtBin -PathType Container) { $env:Path = "$QtBin;$savedPath" }
        $interactiveConsole = $Host.Name -eq 'ConsoleHost' -and -not [Console]::IsInputRedirected -and
            (Get-Process -Id $PID).SessionId -gt 0
        if ($Mode -eq 'Retest') {
            $ready = Invoke-TargetedRetest $interactiveConsole
            exit $(if ($ready -eq 'PASS') { 0 } elseif ($ready -eq 'BLOCKED') { 2 } else { 1 })
        }
        Check 'dependencies' {
            $files = [ordered]@{ app = $app; audio_inventory_probe = $voice; dsp_check = $core; display_probe = $probe
                ffmpeg = $ffmpeg; ffprobe = $ffprobe; python = $Python; word = Get-Word; pdfinfo = $pdfinfo; pdftoppm = $pdftoppm }
            $missing = @('app','dsp_check','ffmpeg' | Where-Object {
                -not $files[$_] -or -not (Test-Path -LiteralPath $files[$_] -PathType Leaf)
            })
            if ($missing.Count) { return Result BLOCKED "缺少入口依赖 $($missing -join ', ')" $files }
            $files.app_sha256 = Hash-File $app
            Result PASS '基础可执行文件与 FFmpeg 已就绪' $files
        }
        Check 'manual-voice' {
            $voiceEvidence = Read-Json (Join-Path $data 'hardware/manual-voice-confirmed.json')
            if (-not $voiceEvidence -or $voiceEvidence.verdict -ne 'PASS') { return Result BLOCKED '真人确认的归档指标缺失' }
            Result PASS '沿用用户确认的真人语音证据' $voiceEvidence
        }
        if ($Mode -eq 'Interactive') {
            Check 'git-release' { Test-GitRelease }
            Check 'reboot-checkpoint' { New-RebootCheckpoint }
        }
        $platform = if ($Mode -eq 'Interactive') { 'windows' } else { 'offscreen' }
        if ($Mode -eq 'Interactive' -and -not $interactiveConsole) {
            $ready = 'BLOCKED'
            Write-Host '交互模式需要用户在可见 Windows 终端手动运行。'
            exit 2
        }
        Check 'audio-endpoints' { Get-AudioInventory }
        Check 'camera-inventory' { Get-CameraInventory $platform }
        if ($Mode -eq 'Preflight') {
            Check 'dsp-no-device' {
                if (-not (Test-Path -LiteralPath $core -PathType Leaf)) { return Result BLOCKED '缺少 psklab_check.exe' }
                $test = Run-Tool $core @() 'dsp' 30
                if ($test.exit -ne 0 -or $test.timed_out) { return Result FAIL 'DSP / 链路检查失败' $test }
                Result PASS 'DSP / 链路检查通过' $test
            }
            Check 'av-no-device' { Test-AvFixture }
        }
        $ready = if ($checks.dependencies.verdict -eq 'PASS' -and
            ($Mode -eq 'Interactive' -or
                ($checks['dsp-no-device'].verdict -eq 'PASS' -and $checks['av-no-device'].verdict -eq 'PASS'))) { 'READY' } else { 'BLOCKED' }
        Update-Run
        Write-Host "$ready $id"
        if ($ready -ne 'READY') { exit 2 }
        if ($Mode -eq 'Preflight') { exit 0 }

        Check 'udp-live' { Invoke-Udp }
        Check 'camera-av' { Invoke-CameraAv }
        Invoke-DisplayChecks
        Check 'word-pdf' { Test-NativeWord }
    } finally { $env:Path = $savedPath }
} finally {
    $current.wall_seconds = [Math]::Round($clock.Elapsed.TotalSeconds, 3)
    Update-Run -Finished
    Write-Host "验收汇总 $(Join-Path $run 'run.json')"
}
