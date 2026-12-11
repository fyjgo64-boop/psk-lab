param([string]$Destination = 'D:\PSKLab\1.3.1')

$ErrorActionPreference = 'Stop'
$targetPath = [IO.Path]::GetFullPath($Destination)
if ([IO.Path]::GetPathRoot($targetPath) -ine 'D:\' -or $targetPath -ieq 'D:\') {
    throw 'Choose a directory on drive D:.'
}
if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'PSKLab.exe') -PathType Leaf)) {
    throw 'Extract the complete PSK Lab package before running this installer.'
}
for ($parent = $targetPath; $parent; $parent = Split-Path -Path $parent -Parent) {
    if ((Test-Path -LiteralPath $parent) -and ((Get-Item -LiteralPath $parent).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Choose a direct path on drive D:. Directory link found at $parent"
    }
}
if ((Test-Path -LiteralPath $targetPath) -and (Get-ChildItem -LiteralPath $targetPath -Force | Select-Object -First 1)) {
    throw 'Choose an empty directory so an existing installation is preserved.'
}
[void](New-Item -ItemType Directory -Force -Path $targetPath)
Get-ChildItem -LiteralPath $PSScriptRoot -Force | Where-Object { $_.Name -notin 'results', 'Install.ps1' } | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination $targetPath -Recurse
}
Join-Path $targetPath 'PSKLab.exe'
