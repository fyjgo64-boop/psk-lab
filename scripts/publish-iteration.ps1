[CmdletBinding()]
param(
    [string]$BuildDir = 'build/release',
    [string]$CudaCompiler,
    [ValidatePattern('^v[0-9]+\.[0-9]+\.[0-9]+$')]
    [string]$Tag
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$labRoot = Split-Path -Path $PSScriptRoot -Parent
$labBuild = [IO.Path]::GetFullPath([IO.Path]::Combine($labRoot, $BuildDir))
Push-Location -LiteralPath $labRoot
try {
    $labBranch = git branch --show-current
    if ($LASTEXITCODE -ne 0 -or -not $labBranch) { throw 'Check out the branch to publish.' }
    $labCommit = git rev-parse --verify HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Commit the iteration before publishing.' }
    $labChanges = @(git status --porcelain)
    if ($LASTEXITCODE -ne 0 -or $labChanges.Count -ne 0) {
        throw 'Publish from a clean working tree so the build checks the exact commit.'
    }

    $labRemote = @(git remote get-url --push --all origin)
    if ($LASTEXITCODE -ne 0 -or $labRemote.Count -ne 1 -or
        $labRemote[0] -notmatch '^(?:https://github\.com/|git@github\.com:|ssh://git@github\.com/)[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+/?$') {
        throw 'Configure origin with one GitHub repository as its push target.'
    }

    if ($Tag) {
        $labTagRef = "refs/tags/$Tag"
        $labTagObject = git rev-parse --verify --quiet $labTagRef
        if ($labTagObject -and (git rev-parse --verify "$labTagObject^{commit}") -ne $labCommit) {
            throw "Tag $Tag already points to a different commit."
        }
    }

    & (Join-Path $labRoot 'build.ps1') -BuildDir $labBuild -CudaCompiler $CudaCompiler
    & ctest --test-dir $labBuild --output-on-failure --no-tests=error
    if ($LASTEXITCODE -ne 0) { throw 'Verification failed.' }

    $labChanges = @(git status --porcelain)
    if ($LASTEXITCODE -ne 0 -or $labChanges.Count -ne 0 -or
        (git rev-parse --verify HEAD) -ne $labCommit -or (git branch --show-current) -ne $labBranch) {
        throw 'The checkout changed during verification. Verify the current commit before publishing.'
    }

    $labBranchRef = "refs/heads/$labBranch"
    $labRefs = @($labBranchRef)
    $labRefspecs = @("${labCommit}:$labBranchRef")
    $labExpected = @("$labCommit`t$labBranchRef")
    if ($Tag) {
        if (-not $labTagObject) {
            git tag -a $Tag -m "PSK Lab $Tag" $labCommit
            if ($LASTEXITCODE -ne 0) { throw "Creating tag $Tag failed." }
            $labTagObject = git rev-parse --verify $labTagRef
            if ($LASTEXITCODE -ne 0) { throw "Reading local tag $Tag failed." }
        }
        $labRefs += $labTagRef
        $labRefspecs += "${labTagObject}:$labTagRef"
        $labExpected += "$labTagObject`t$labTagRef"
    }
    git push --atomic --no-follow-tags origin @labRefspecs
    if ($LASTEXITCODE -ne 0) { throw 'The push failed. The validated commit and any tag are available locally.' }

    $labPublished = @(git ls-remote --exit-code --refs $labRemote[0] @labRefs)
    if ($LASTEXITCODE -ne 0 -or (Compare-Object $labExpected $labPublished -CaseSensitive)) {
        throw 'The remote refs did not match the verified iteration.'
    }
    git branch --set-upstream-to "origin/$labBranch" -- $labBranch
    if ($LASTEXITCODE -ne 0) { throw "Published $labBranch, but could not set its upstream." }
    Write-Output "Published $labBranch at $labCommit"
} finally {
    Pop-Location
}
