#requires -Version 7.2
[CmdletBinding()]
param([string]$WorkDir='.local/course-series',[string]$BuildDir='build/m9',[string]$Compiler='g++')
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$true
$repo=(Resolve-Path "$PSScriptRoot/../../..").Path
$base=[IO.Path]::GetFullPath($WorkDir,$repo)
$tester=[IO.Path]::GetFullPath("$BuildDir/psklab_check.exe",$repo)
if ($repo -notlike 'D:\*' -or $base -notlike 'D:\*') { throw 'Run the measurements on D:.' }
[void](New-Item -Path $base -ItemType Directory -Force)
$env:TEMP=$env:TMP=$base
$env:CUDA_CACHE_DISABLE='1'
$env:QML_DISABLE_DISK_CACHE='1'
Push-Location $repo
try {
    # MinGW's linker needs an ASCII relative path when the project name contains Chinese characters.
    $binary = [IO.Path]::GetRelativePath($repo, "$base/probe.exe")
    & $Compiler -O2 -std=c++17 -Iinclude docs/signal-film/business/probe.cpp src/simulation.cpp src/dsp.cpp src/link.cpp src/radio.cpp src/observation.cpp -o $binary
    & "$base/probe.exe" > "$base/probe.csv"
    & $tester --sync > "$base/sync.csv"
    & $tester --sweep > "$base/sweep.csv"
    & $tester > "$base/core.log"
    Get-Content "$base/core.log" -Tail 4
} finally {
    Pop-Location
}
