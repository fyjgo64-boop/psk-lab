param(
    [string]$QtRoot,
    [string]$VisualStudioRoot,
    [string]$BuildDir = 'build/release',
    [string]$CudaArchitectures = '86;89;89-virtual',
    [switch]$CpuOnly,
    [switch]$CoreOnly,
    [switch]$Clean,
    [switch]$Deploy,
    [switch]$Package,
    [ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9.-]*$')]
    [string]$PackageLabel,
    [string]$CudaCompiler
)

$ErrorActionPreference = 'Stop'
$labSource = $PSScriptRoot
$labBuild = [IO.Path]::GetFullPath([IO.Path]::Combine($PSScriptRoot, $BuildDir))
if ($labBuild -notlike 'D:\*' -or $PSScriptRoot -notlike 'D:\*') {
    throw 'Keep the PSK Lab source and build paths on D:.'
}
function ConvertTo-ToolchainPath([string]$Location) {
    if ($Location -cmatch '^[\x00-\x7f]+$') { return $Location }
    $labHasher = [Security.Cryptography.SHA256]::Create()
    try { $labHash = ($labHasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($Location)) | ForEach-Object { $_.ToString('X2') }) -join '' }
    finally { $labHasher.Dispose() }
    $labAlias = "D:\.psklab-$($labHash.Substring(0, 10))"
    [void](New-Item -ItemType Directory -Force -Path $Location)
    if (-not (Test-Path -LiteralPath $labAlias)) {
        [void](New-Item -ItemType Junction -Path $labAlias -Target $Location)
    }
    $labLink = Get-Item -LiteralPath $labAlias
    if ($labLink.LinkType -ne 'Junction' -or $labLink.Target -ne $Location) {
        throw "Build path alias points to an unexpected location: $labAlias"
    }
    return $labAlias
}
# The compiler probe and nvcc may pass paths through the Windows ANSI code page.
$labSource = ConvertTo-ToolchainPath $labSource
if ($labBuild.StartsWith($PSScriptRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
    $labBuild = Join-Path $labSource $labBuild.Substring($PSScriptRoot.Length + 1)
} else {
    $labBuild = ConvertTo-ToolchainPath $labBuild
}
$labScratch = Join-Path $labBuild 'temp'
[void](New-Item -ItemType Directory -Force -Path $labScratch)
$env:TEMP = $labScratch
$env:TMP = $labScratch
$env:CUDA_CACHE_DISABLE = '1'
$env:VSCMD_SKIP_SENDTELEMETRY = '1'
$env:VSLANG = '1033'

if (-not $VisualStudioRoot) {
    $labVsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $labVsWhere) {
        $VisualStudioRoot = & $labVsWhere -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if (-not $VisualStudioRoot) {
            $VisualStudioRoot = & $labVsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        }
    }
}
if (-not $VisualStudioRoot) { throw 'Visual Studio C++ was not found. Set -VisualStudioRoot.' }
$labVcVars = Join-Path $VisualStudioRoot 'VC\Auxiliary\Build\vcvars64.bat'
$labVcCommand = 'call "' + $labVcVars + '" >nul && set'
$labVcEnvironment = & $env:ComSpec /d /c $labVcCommand
if ($LASTEXITCODE -ne 0) { throw 'Could not load the x64 MSVC environment.' }
foreach ($labEntry in $labVcEnvironment) {
    if ($labEntry -match '^([^=]+)=(.*)$') { Set-Item -LiteralPath "Env:$($Matches[1])" -Value $Matches[2] }
}

$labQtBin = $null
if (-not $CoreOnly) {
    if (-not $QtRoot) {
        $QtRoot = Get-ChildItem -Path 'D:\Qt\6.12*\msvc2022_64' -Directory -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1 -ExpandProperty FullName
    }
    if (-not $QtRoot) { throw 'Qt 6.12 MSVC x64 was not found. Set -QtRoot.' }
    $labQtBin = Join-Path $QtRoot 'bin'
    $env:Path = "$labQtBin;$env:Path"
}
if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) {
    foreach ($labNinja in @('D:\Qt\Tools\Ninja', (Join-Path $VisualStudioRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'))) {
        if (Test-Path -LiteralPath (Join-Path $labNinja 'ninja.exe')) {
            $env:Path = "$labNinja;$env:Path"
            break
        }
    }
}

$labOptions = @('-S', $labSource, '-B', $labBuild, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
    '-DCMAKE_TRY_COMPILE_CONFIGURATION=Release')
if ($CoreOnly) { $labOptions += '-DPSKLAB_GUI=OFF' }
else { $labOptions += @('-DPSKLAB_GUI=ON', "-DCMAKE_PREFIX_PATH=$QtRoot") }
if ($CpuOnly) { $labOptions += '-DPSKLAB_CUDA=OFF' }
else {
    $labOptions += @('-DPSKLAB_CUDA=ON', "-DCMAKE_CUDA_ARCHITECTURES=$CudaArchitectures", '-DCMAKE_CUDA_FLAGS=--use-local-env')
    if ($CudaCompiler) { $labOptions += "-DCMAKE_CUDA_COMPILER=$((Resolve-Path -LiteralPath $CudaCompiler).Path)" }
}

& cmake @labOptions
if ($LASTEXITCODE -ne 0) { throw 'CMake configuration failed.' }
$labBuildOptions = @('--build', $labBuild, '--parallel', '8')
if ($Clean) { $labBuildOptions += '--clean-first' }
& cmake @labBuildOptions
if ($LASTEXITCODE -ne 0) { throw 'Compilation failed.' }
& ctest --test-dir $labBuild --output-on-failure
if ($LASTEXITCODE -ne 0) { throw 'Core checks failed.' }

if (($Deploy -or $Package) -and -not $CoreOnly) {
    $labDeployArgs = @('--release', '--no-translations', '--no-compiler-runtime', '--skip-plugin-types', 'qmltooling,platforminputcontexts')
    $labOffscreen = Join-Path $QtRoot 'plugins\platforms\qoffscreen.dll'
    if (Test-Path -LiteralPath (Join-Path $QtRoot 'qml\QtGraphs\qmldir')) {
        # Q3DSurfaceWidgetItem loads its QML imports from the Qt resources at runtime.
        $labQmlScan = Join-Path $labScratch 'qml-deploy'
        [void](New-Item -ItemType Directory -Force -Path $labQmlScan)
        @('import QtQuick', 'import QtQuick3D', 'import QtGraphs', 'Item {}') |
            Set-Content -Encoding utf8 -LiteralPath (Join-Path $labQmlScan 'SurfaceImports.qml')
        $labDeployArgs += @('--qmldir', $labQmlScan)
    }
    if ($Deploy) {
        & (Join-Path $labQtBin 'windeployqt.exe') @labDeployArgs (Join-Path $labBuild 'PSKLab.exe')
        if ($LASTEXITCODE -ne 0) { throw 'Qt deployment failed.' }
        if (Test-Path -LiteralPath $labOffscreen) {
            Copy-Item -LiteralPath $labOffscreen -Destination (Join-Path $labBuild 'platforms') -Force
        }
    }
    if ($Package) {
        $labVersion = [regex]::Match((Get-Content -Raw -LiteralPath (Join-Path $labSource 'CMakeLists.txt')),
            'project\(PSKLab VERSION ([0-9.]+)').Groups[1].Value
        if (-not $labVersion) { throw 'Could not read the PSK Lab version from CMakeLists.txt.' }
        $labRelease = if ($PackageLabel) { "$labVersion-$PackageLabel" } else { $labVersion }
        $labPortable = Join-Path $labBuild "portable\$labRelease\PSKLab"
        & cmake --install $labBuild --prefix $labPortable
        if ($LASTEXITCODE -ne 0) { throw 'Staging the portable application failed.' }
        & (Join-Path $labQtBin 'windeployqt.exe') @labDeployArgs (Join-Path $labPortable 'PSKLab.exe')
        if ($LASTEXITCODE -ne 0) { throw 'Portable Qt deployment failed.' }
        if (Test-Path -LiteralPath $labOffscreen) {
            Copy-Item -LiteralPath $labOffscreen -Destination (Join-Path $labPortable 'platforms') -Force
        }
        Copy-Item -LiteralPath (Join-Path $labSource 'README.md') -Destination $labPortable -Force
        Copy-Item -LiteralPath (Join-Path $labSource 'docs') -Destination $labPortable -Recurse -Force
        Copy-Item -LiteralPath (Join-Path $labSource 'scripts\install.ps1') -Destination (Join-Path $labPortable 'Install.ps1') -Force
        # Mark UTF-8 entry names so the Chinese reports extract on any Windows code page.
        & tar.exe -a --options zip:hdrcharset=UTF-8 -cf (Join-Path $labBuild "PSKLab-$labRelease-Windows-x64.zip") -C (Split-Path $labPortable) PSKLab
        if ($LASTEXITCODE -ne 0) { throw 'Creating the portable ZIP failed.' }
    }
}
