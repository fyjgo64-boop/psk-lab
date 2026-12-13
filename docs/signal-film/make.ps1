#requires -Version 7.2
[CmdletBinding()]
param(
    [string]$BuildDir='build/m9',
    [string]$Python='python',
    [string]$WorkDir='.local/machine',
    [string]$Output='output/video/PSK_Lab_3199_Machine.mp4',
    [switch]$Preview
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$work = [IO.Path]::GetFullPath($WorkDir, $root)
$movie = [IO.Path]::GetFullPath($Output, $root)
$check = Join-Path ([IO.Path]::GetFullPath($BuildDir, $root)) 'psklab_check.exe'
if ($work -notlike 'D:\*' -or $movie -notlike 'D:\*') { throw 'Use a render directory and output on D:.' }
if (-not (Test-Path -LiteralPath $check -PathType Leaf)) { throw "Build psklab_check first. Missing $check" }
foreach ($tool in @($Python,'node','ffmpeg','ffprobe')) { [void](Get-Command $tool -ErrorAction Stop) }
$env:TEMP=$env:TMP=$work
$env:MPLCONFIGDIR = Join-Path $work 'mpl'
$env:RAYON_NUM_THREADS='2'
$env:OMP_NUM_THREADS='1'
$env:OPENBLAS_NUM_THREADS='1'
$env:CUDA_CACHE_DISABLE='1'
$env:PYTHONUTF8='1'
[void](New-Item -Path $work -ItemType Directory -Force)
& $check --course-waveforms 3199 > (Join-Path $work 'actual.csv')
if ($LASTEXITCODE) { throw 'Cannot export course waveforms.' }
& (Join-Path $PSScriptRoot 'voice.ps1') -WorkDir $work
& $Python -B (Join-Path $PSScriptRoot 'prepare.py') $work
if ($LASTEXITCODE) { throw 'Check the numerical assertions, audio and TeX layers.' }
if ($Preview) {
    & node (Join-Path $PSScriptRoot 'render.cjs') $work preview
    if ($LASTEXITCODE) { throw 'Preview render failed.' }
    return
}
& node (Join-Path $PSScriptRoot 'batch.cjs') $work
if ($LASTEXITCODE) { throw 'Chapter render failed.' }
& (Join-Path $PSScriptRoot 'package.ps1') -WorkDir $work -Output $movie
