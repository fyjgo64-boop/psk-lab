#requires -Version 7.2
[CmdletBinding()]
param([Parameter(Mandatory)][ValidateSet('receiver','packets','media','services')][string]$Part,
      [string]$Python='python', [string]$WorkDir='.local/course-series',
      [ValidateSet('prepare','preview','render','package','all')][string]$Stage='all')
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$true
$base=[IO.Path]::GetFullPath($WorkDir,$PWD.Path)
$root=Split-Path $PSScriptRoot -Parent
$run=Join-Path $base $Part
if($base -notlike 'D:\*' -or $PWD.Path -notlike 'D:\*') {throw 'Work on D:'}
[void](New-Item -Path $run -ItemType Directory -Force)
$env:TEMP=$env:TMP=$run
$env:MPLCONFIGDIR=Join-Path $run 'mpl'
$env:PYTHONUTF8='1'
$env:PYTHONDONTWRITEBYTECODE='1'
$env:OPENBLAS_NUM_THREADS='1'
$env:RAYON_NUM_THREADS='2'
$env:OMP_NUM_THREADS='1'
$names=@{receiver='02_Receiver';packets='03_Packets';media='04_Media';services='05_Services'}
if($Stage -in 'prepare','all'){
    & $Python -B "$PSScriptRoot/plan.py" $base $Part
    & "$root/voice.ps1" -WorkDir $run -LessonPath "$run/lesson.json"
    & $Python -B "$root/prepare.py" $run --business
}
if($Stage -in 'preview','all'){ & node "$root/render.cjs" $run preview }
if($Stage -in 'render','all'){ & node "$root/batch.cjs" $run }
if($Stage -in 'package','all'){
    $movie="output/video/PSK_Lab_$($names[$Part]).mp4"
    & "$root/package.ps1" -WorkDir $run -Output $movie
    & $Python -B "$PSScriptRoot/verify.py" $run $movie
}
