<#!
.SYNOPSIS
Builds the portable ZIP package for one platform and validates it from a clean extraction.

.DESCRIPTION
Runs build.ps1 for the Release profile (unless -SkipBuild), stages the shipping files described in
Specs/Build/Build_Packaging.md, bundles the Visual C++ runtime, adds the in-package installer, writes
.build/packages with a .sha256 sidecar, and accepts the archive only after
expanding it into a fresh directory and running the packaged RedXe.exe --self-test --warp and RedXeLauncher.exe
--help from there (execution is skipped when this host cannot run the platform).

Then writes .build/packages/RedXe-<version>-<Platform>-Symbols.zip, with the same kind of sidecar: the exact PDB of
every first-party executable and DLL the portable ZIP ships, taken from the same Release output, for symbolizing the
minidumps of that release. Packaging fails, naming the binary, when such a PDB is missing or older than its binary.

.PARAMETER Platform
x64 or ARM64.

.PARAMETER BuildNumber
Third version component (Common/Version.h supplies major.minor). Default 0 means the commit count of HEAD, which is
also what the release workflow stamps.

.PARAMETER SkipBuild
Package existing production-only Release output, with matching role provenance and -BuildNumber.

.PARAMETER SkipExecution
Validate the archive's contents only; do not start the packaged executables.
.PARAMETER DxUiSdkInputDescriptor
Reopens the exact build SDK for notice staging. Required when production provenance names an SDK recipe.
.PARAMETER CiSmokeResultPath
Unique hosted result path beneath .build/logs/package-smoke. Records runnable ZIP smoke and the symbols companion.
.PARAMETER CiEngineRoot
Exact engine checkout for the hosted result writer. Defaults to .ci-engine.

.EXAMPLE
.\package.ps1 -Platform x64 -BuildNumber 42
#>
#Requires -Version 7.0
[CmdletBinding()]
param(
    [ValidateSet('x64', 'ARM64')]
    [string] $Platform = 'x64',

    [ValidateRange(0, 65535)]
    [int] $BuildNumber = 0,

    [switch] $SkipBuild,
    [switch] $SkipExecution,
    [string] $DxUiSdkInputDescriptor = '',
    [string] $CiSmokeResultPath = '',
    [string] $CiEngineRoot = (Join-Path $PSScriptRoot '.ci-engine')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSCommandPath
Import-Module (Join-Path $repoRoot 'Build/ScopedTesting.psm1') -Scope Local
$exitPackageLease = Get-Command Exit-ScopedProfileLease
$profileLease = Enter-ScopedProfileLease -Root $repoRoot -Platform $Platform -Configuration Release
try {
Import-Module (Join-Path $repoRoot 'Build/DxUiRestore.psm1') -Force
$compilerHost=Enter-RedXeCompilerHost
$exitCompilerHost=Get-Command Exit-RedXeCompilerHost
$findPackageMSBuild=Get-Command Find-RedXeMSBuild
try{
Import-Module (Join-Path $repoRoot 'Build\Versioning.psm1') -Force
$BuildNumber = Resolve-RedXeBuildNumber -RepoRoot $repoRoot -Requested $BuildNumber
if (-not $SkipBuild) {
    & (Join-Path $repoRoot 'build.ps1') -Configuration Release -Platform $Platform -BuildNumber $BuildNumber -ProductionOnly -DxUiSdkInputDescriptor $DxUiSdkInputDescriptor
    if ($LASTEXITCODE -ne 0) { throw "Build entrypoint failed with exit code $LASTEXITCODE." }
}
Import-Module (Join-Path $repoRoot 'Build/DxUiProvenance.psm1')
Assert-RedXeDxUiProvenance -OutputRoot (Join-Path $repoRoot ".build/$Platform/Release") -LockFile (Join-Path $repoRoot 'Dependencies/DxUi.lock.json') -Platform $Platform -Configuration Release -ProductionOnly
$record=Get-Content (Join-Path $repoRoot ".build/$Platform/Release/DxUi.provenance.json") -Raw|ConvertFrom-Json
$sdk=$null;$packageFailure=$null
try{
$knownSdkRecipes=@('PinnedReleaseSdkV1','PinnedQualifiedReleaseSdkV2')
if($record.PSObject.Properties['dependencyRecipe'] -and $record.dependencyRecipe.recipe -cnotin (@('PinnedSource')+$knownSdkRecipes)){throw 'Unsupported build dependency recipe; rebuild through a reviewed reader.'}
if($record.PSObject.Properties['dependencyRecipe'] -and $record.dependencyRecipe.recipe -cin $knownSdkRecipes){
    if(-not $DxUiSdkInputDescriptor){throw 'Reopen the original production SDK using -DxUiSdkInputDescriptor before packaging its notices.'}
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.SdkConsumer.psm1')
    $sdk=Open-CiApplicationSdkInput -ProjectRoot $repoRoot -Descriptor $DxUiSdkInputDescriptor -Platform $Platform -Configuration Release -MSBuildPath (& $findPackageMSBuild)
    if($null -eq $sdk -or $sdk.Evidence.inputKey -cne $record.dependencyRecipe.inputKey -or
        $sdk.Evidence.manifestSha256 -cne $record.dependencyRecipe.manifestSha256){throw 'Package SDK does not match the actual production build inputs.'}
}

Import-Module (Join-Path $repoRoot 'Build\Package.psm1') -Force
if ($CiSmokeResultPath) { Import-Module (Join-Path $CiEngineRoot 'Tools/Modules/Ci.PackageSmoke.psm1') }
$smokeStatus = 'failed'
$package = $null
$symbols = $null
try {
    Write-Host "Packaging Release | $Platform ..." -ForegroundColor Cyan
    $set = New-RedXePackageSet -RepoRoot $repoRoot -Platform $Platform -BuildNumber $BuildNumber -SkipExecution:$SkipExecution -DxUiSdkInput $sdk
    $package = $set.Portable
    $symbols = $set.Symbols
    $smokeStatus = if ($package.ExecutionSkipped) { 'skipped' } else { 'passed' }
} finally {
    if ($CiSmokeResultPath) {
        $smokeArguments = @{ Root=$repoRoot; Path=$CiSmokeResultPath; Platform=$Platform; Status=$smokeStatus }
        if ($null -ne $package) {
            $smokeArguments.RunnableArchive = $package.ZipPath
            $smokeArguments.RunnableSha256 = $package.Sha256
        }
        if ($null -ne $symbols) {
            $smokeArguments.SymbolsArchive = $symbols.ZipPath
            $smokeArguments.SymbolsSha256 = $symbols.Sha256
        }
        Write-CiPackageSmokeResult @smokeArguments
    }
}
Write-Host "Package: $($package.ZipPath)" -ForegroundColor Green
Write-Host "SHA256:  $($package.Sha256)" -ForegroundColor DarkGray
Write-Host ("Size:    {0:N2} MB, {1} files" -f ((Get-Item -LiteralPath $package.ZipPath).Length / 1MB), $package.Entries.Count) -ForegroundColor DarkGray
Write-Host "Symbols: $($symbols.ZipPath)" -ForegroundColor Green
Write-Host "SHA256:  $($symbols.Sha256)" -ForegroundColor DarkGray
Write-Host ("Size:    {0:N2} MB, {1} PDBs" -f ((Get-Item -LiteralPath $symbols.ZipPath).Length / 1MB), $symbols.Entries.Count) -ForegroundColor DarkGray
if ($symbols.Excluded.Count) {
    Write-Host ("No PDB (third-party): {0}" -f ((@($symbols.Excluded | Split-Path -Leaf) | Sort-Object -Unique) -join ', ')) -ForegroundColor DarkGray
}
}catch{$packageFailure=$_;throw}
finally{if($null -ne $sdk){try{Close-CiPinnedSdkInput $sdk}catch{if($null -eq $packageFailure){throw}else{Write-Warning ('SDK package close also failed: '+$_.Exception.Message)}}}}
}finally{& $exitCompilerHost -State $compilerHost}
} finally { & $exitPackageLease $profileLease }
exit 0
