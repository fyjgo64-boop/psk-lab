#requires -Version 7.2
param(
    [string]$Python = 'python',
    [string]$XeLaTeX = 'xelatex'
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
if ($root -notlike 'D:\*') { throw 'Build this local course handout on drive D.' }
$work = Join-Path $root '.local/defense-book'
foreach ($sub in 'plots','fonts','config','logs','mpl') {
    New-Item -ItemType Directory -Force -Path (Join-Path $work $sub) | Out-Null
}
$env:TEMP = $env:TMP = $work
$env:MIKTEX_USERDATA = Join-Path $work 'fonts'
$env:MIKTEX_USERCONFIG = Join-Path $work 'config'
$env:MIKTEX_LOG_DIR = Join-Path $work 'logs'
$env:MPLCONFIGDIR = Join-Path $work 'mpl'
$env:PYTHONUTF8 = '1'
$target = Join-Path $root 'output/pdf/PSK_Lab_全工程原理与答辩.pdf'
$plots = Join-Path $work 'plots'
Copy-Item -Path "$PSScriptRoot/*.tex" -Destination $work
Copy-Item -Path "$root/docs/m0-m7-xelatex/figures/*.pdf" -Destination $plots
Copy-Item -LiteralPath "$root/docs/data/carrier-sync/live-pll.png","$root/docs/figures/signal-instrument.png" -Destination $plots
Push-Location -LiteralPath $work
try {
    & $Python -B (Join-Path $PSScriptRoot 'figures.py') $plots *> figures.log
    if ($LASTEXITCODE) { Get-Content figures.log -Tail 20; throw 'Figure checks failed.' }
    foreach ($pass in 1..2) {
        & $XeLaTeX --disable-installer --interaction=nonstopmode --halt-on-error --file-line-error --no-shell-escape main.tex *> "pass-$pass.txt"
        if ($LASTEXITCODE) { Get-Content "pass-$pass.txt" -Tail 20; throw 'XeLaTeX failed.' }
    }
    $issues = Select-String -LiteralPath main.log -Pattern 'Missing character:|Overfull \\[hv]box|undefined references|multiply defined|destinations? with the same identifier|Rerun to get'
    if ($issues) { $issues | Select-Object -First 18; throw 'Check glyphs, layout and references.' }
    & $Python -B (Join-Path $PSScriptRoot 'verify.py') main.pdf
    if ($LASTEXITCODE) { throw 'PDF checks failed.' }
    New-Item -ItemType Directory -Force -Path (Split-Path $target -Parent) | Out-Null
    Copy-Item -LiteralPath main.pdf -Destination $target -Force
    Write-Output $target
    & $Python -B (Join-Path $PSScriptRoot 'bundle.py') $work
    if ($LASTEXITCODE) { throw 'Could not assemble the offline XeLaTeX sources.' }
} finally {
    Pop-Location
}
