#requires -Version 7.2
[CmdletBinding()]
param([string]$Python='D:\python3.11.9\python.exe',
      [string]$Check='build/studio/psklab_check.exe')
$ErrorActionPreference='Stop'
$root=(Resolve-Path "$PSScriptRoot\..\..").Path
if ([IO.Path]::GetPathRoot($root) -ne 'D:\') {throw 'Use a D: checkout.'}
$work=Join-Path $root '.local\b5reports'
$source=Join-Path $work 'sources'
Push-Location $root
try {
    $env:TEMP=$env:TMP=$env:MPLCONFIGDIR=$env:XDG_CACHE_HOME=$work
    $env:MIKTEX_USERDATA="$work\miktex-data"
    $env:MIKTEX_USERCONFIG="$work\miktex-config"
    $env:MIKTEX_LOG_DIR="$work\miktex-log"
    $env:PYTHONUTF8='1'
    foreach($p in @($source,$env:MIKTEX_USERDATA,$env:MIKTEX_USERCONFIG,$env:MIKTEX_LOG_DIR)){
        [void][IO.Directory]::CreateDirectory($p)
    }
    & $Python -B "$PSScriptRoot\build.py" $Check
    if($LASTEXITCODE){throw 'Waveform or typesetting check failed.'}
    Set-Location $source
    foreach($letter in 'A','B','C','D'){
        foreach($type in 'model','write','cut','a4'){
            $f="$letter-$type"
            & xelatex.exe --disable-installer -interaction=nonstopmode -halt-on-error "$f.tex" *> "$work\$f.out"
            if($LASTEXITCODE -or (Select-String -Path "$f.log" -Pattern 'Missing character|Overfull')){
                Get-Content "$work\$f.out" -Tail 15
                throw "Check XeLaTeX output for $f"
            }
            Write-Host "Checked $f"
        }
    }
    & $Python -B "$PSScriptRoot\package.py"
    if($LASTEXITCODE){throw 'Print geometry or packaging failed.'}
} finally { Pop-Location }
