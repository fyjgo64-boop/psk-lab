#requires -Version 7.2
[CmdletBinding()]
param([string]$Compiler='g++', [string]$WorkDir='.local/delivery-audit')
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$true
$repo=(Resolve-Path -LiteralPath "$PSScriptRoot/../../..").Path
$work=[IO.Path]::GetFullPath($WorkDir,$repo)
if ($repo -notlike 'D:\*' -or -not $work.StartsWith((Join-Path $repo '.local\'),[StringComparison]::OrdinalIgnoreCase)) {
    throw 'Use a D: checkout and a new scratch directory inside .local.'
}
if (Test-Path -LiteralPath $work) { throw 'Select an unused -WorkDir to preserve earlier measurements.' }
[void](New-Item -ItemType Directory -Path $work)
$env:TEMP=$env:TMP=$work
$env:PATH="$(Split-Path (Get-Command $Compiler).Source -Parent);$env:PATH"
Push-Location -LiteralPath $repo
try {
    $relative=[IO.Path]::GetRelativePath($repo,$work)
    $source=[IO.File]::ReadAllText((Join-Path $repo 'src/link.cpp'))
    $expected='constexpr int prefix = 16;'
    if (($source.Split($expected,[StringSplitOptions]::None)).Length -ne 2) {
        throw 'Check the current OFDM prefix before regenerating the control.'
    }
    # Keep the shipping source untouched. The control changes just the CP length.
    [IO.File]::WriteAllText((Join-Path $work 'control.cpp'),
        $source.Replace($expected,'constexpr int prefix = 32;'),[Text.UTF8Encoding]::new($false))
    $common=@('-O2','-std=c++17','-Iinclude','docs/data/delivery-audit/review.cpp',
        'src/simulation.cpp','src/dsp.cpp','src/observation.cpp','src/radio.cpp')
    & $Compiler @common "$relative/control.cpp" -o "$relative/control.exe"
    Push-Location -LiteralPath $work
    try { & ./control.exe --prefix-control } finally { Pop-Location }
    & $Compiler @common src/link.cpp -o "$relative/review.exe"
    Push-Location -LiteralPath $work
    try { & ./review.exe } finally { Pop-Location }
    foreach ($name in 'basic.csv','sync.csv','delay.csv','snr.csv','prefix-control.csv') {
        $actual=Get-Content -Raw -LiteralPath (Join-Path $work $name)
        $expectedCsv=Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot $name)
        if ($actual.Replace([string][char]13,"") -cne $expectedCsv.Replace([string][char]13,"")) {
            throw "Comparison failed for $name. Review the new result in $work."
        }
        Write-Output "Matched $name"
    }
} finally { Pop-Location }
