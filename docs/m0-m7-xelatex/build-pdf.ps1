param(
    [string]$Python = 'python',
    [string]$XeLaTeX = 'xelatex',
    [string]$OutputFile,
    [switch]$DesignOnly
)

$ErrorActionPreference = 'Stop'
$labRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (-not $OutputFile) {
    $OutputFile = if ($DesignOnly) { 'docs/PSK_Lab_M0-M7_程序设计与通信原理.pdf' }
        else { 'docs/PSK_Lab_M0-M7_带注释源码与通信原理.pdf' }
}
$labOutput = [IO.Path]::GetFullPath([IO.Path]::Combine($labRoot, $OutputFile))
if ($labRoot -notlike 'D:\*' -or $labOutput -notlike 'D:\*') {
    throw 'Keep the XeLaTeX inputs and build output on D:.'
}

$labWork = Join-Path $labRoot $(if ($DesignOnly) { '.local/m0-m7-xelatex/design' }
    else { '.local/m0-m7-xelatex/build' })
New-Item -ItemType Directory -Path $labWork -Force | Out-Null
$env:TEMP = $labWork
$env:TMP = $labWork
$env:MIKTEX_USERDATA = (New-Item -ItemType Directory -Path (Join-Path $labWork 'miktex-data') -Force).FullName
$env:MIKTEX_USERCONFIG = (New-Item -ItemType Directory -Path (Join-Path $labWork 'miktex-config') -Force).FullName
$env:MIKTEX_LOG_DIR = (New-Item -ItemType Directory -Path (Join-Path $labWork 'miktex-log') -Force).FullName
$env:PYTHONUTF8 = '1'

if (-not $DesignOnly) {
    & $Python -B (Join-Path $PSScriptRoot 'generate_listings.py') (Join-Path $labWork 'source-listings.tex')
    if ($LASTEXITCODE -ne 0) { throw 'The annotated source index could not be rendered.' }
}
$edition = if ($DesignOnly) { '\designonlytrue' } else { '\designonlyfalse' }
Set-Content -LiteralPath (Join-Path $labWork 'edition.tex') -Value $edition -Encoding utf8

Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'main.tex'), (Join-Path $PSScriptRoot 'theory.tex') -Destination $labWork
$labSource = (New-Item -ItemType Directory -Path (Join-Path $labWork 'source/src') -Force).FullName
foreach ($name in 'audio_capture.cpp', 'cuda_backend.cu', 'diagnostics.cpp', 'dsp.cpp', 'experiment.cpp', 'link.cpp', 'native_preview.cpp',
                  'observation.cpp', 'signal_panel.cpp', 'simulation.cpp') {
    Copy-Item -LiteralPath (Join-Path $labRoot "src/$name") -Destination $labSource
}
$labFigures = (New-Item -ItemType Directory -Path (Join-Path $labWork 'figures') -Force).FullName
Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'figures') -File -Filter '*.pdf' |
    Copy-Item -Destination $labFigures
foreach ($screen in 'fir-ui.png', 'signal-instrument.png', 'live-receiver.png') {
    Copy-Item -LiteralPath (Join-Path $labRoot "docs/figures/$screen") -Destination $labFigures
}
Push-Location -LiteralPath $labWork
try {
    for ($pass = 1; $pass -le 2; $pass++) {
        # MiKTeX uses the installed packages with the installer explicitly disabled.
        & $XeLaTeX --disable-installer --interaction=nonstopmode --halt-on-error --file-line-error --no-shell-escape main.tex |
            Set-Content -LiteralPath "xelatex-$pass.stdout.txt" -Encoding utf8
        if ($LASTEXITCODE -ne 0) {
            Get-Content -LiteralPath "xelatex-$pass.stdout.txt" -Tail 35
            throw "XeLaTeX failed in pass $pass. See $labWork."
        }
    }
    $labMissing = Select-String -LiteralPath 'main.log' -SimpleMatch 'Missing character:'
    if ($labMissing) {
        $labMissing | Select-Object -First 12
        throw 'XeLaTeX reported a missing glyph.'
    }
    $labPageLine = Select-String -LiteralPath 'main.log' -Pattern 'Output written on main\.pdf'
    Copy-Item -LiteralPath 'main.pdf' -Destination $labOutput -Force
    Write-Output "$labPageLine"
    Write-Output $labOutput
} finally {
    Pop-Location
}
