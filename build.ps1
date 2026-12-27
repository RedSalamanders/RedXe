<#!
.SYNOPSIS
Builds, cleans, rebuilds, or runs the RedXe solution.

.DESCRIPTION
Locates a Visual Studio MSBuild installation (including prerelease Visual Studio instances), rejects a running RedXe
process whose executable is the exact selected target output, builds the requested configuration and platform,
and writes all outputs beneath .build. Interactive builds preserve native MSBuild color when possible and otherwise
replay colored output while capturing a plain-text log beneath .build/logs.

.PARAMETER Configuration
Build configuration: Debug, Release or ASan Debug.

.PARAMETER Platform
Target platform: x64 or ARM64.

.PARAMETER Clean
Runs the MSBuild Clean target.

.PARAMETER Rebuild
Runs the MSBuild Rebuild target.

.PARAMETER Analyze
Runs MSVC code analysis with an isolated build under .build/analysis.

.PARAMETER Run
Launches the resulting application after a successful build. Valid only for the current host architecture.

.PARAMETER MaxCpuCount
Maximum MSBuild worker count. Zero uses MSBuild's default.

.PARAMETER BuildNumber
Third version component stamped into every version resource (Common/Version.h supplies major.minor). Default 0
means the commit count of HEAD (git rev-list --count), the same number the release workflow uses. Range 0..65535.
.PARAMETER ProductionOnly
Build only shipping Release targets and record production provenance without standalone test modules.
.PARAMETER EnableTests
Enable Release test-only host and plugin entrypoints for a regression build.
.PARAMETER DxUiSdkInputDescriptor
Independent verified pinned Release SDK descriptor under .build. Exact misses use source; Debug/ASan use source.
#>
#Requires -Version 7.0
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'ASan Debug')]
    [string] $Configuration = 'Debug',

    [ValidateSet('x64', 'ARM64')]
    [string] $Platform = 'x64',

    [switch] $Clean,
    [switch] $Rebuild,
    [switch] $Run,
    [switch] $ProductionOnly,
    [switch] $EnableTests,

    [ValidateRange(0, 256)]
    [int] $MaxCpuCount = 0,

    [ValidateRange(0, 65535)]
    [int] $BuildNumber = 0,
    [string] $DxUiSdkInputDescriptor = '',
    [switch] $Analyze
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($env:CI_NATIVE_BUILDS_DISABLED -eq 'true') { throw 'Native builds are forbidden in compiler-free PR checks.' }
if ($ProductionOnly -and $EnableTests) { throw 'Production builds cannot enable test entrypoints.' }
if ($Analyze -and ($Clean -or $ProductionOnly -or $DxUiSdkInputDescriptor)) {
    throw '-Analyze requires an ordinary source build.'
}
if($DxUiSdkInputDescriptor -and ($Configuration -cne 'Release' -or $Clean)){throw 'Pinned SDK inputs require a Release build, not Clean or Debug/ASan.'}
$nativeEntryElapsed = [Diagnostics.Stopwatch]::StartNew()
Import-Module (Join-Path $PSScriptRoot 'Build/BuildConsole.psm1') -ErrorAction Stop

if ($Clean -and $Rebuild) {
    throw 'Choose either -Clean or -Rebuild, not both.'
}
if ($Clean -and $Run) {
    throw '-Run cannot be combined with -Clean.'
}

Import-Module (Join-Path $PSScriptRoot 'Build/ScopedTesting.psm1') -Scope Local -ErrorAction Stop
$profileLease = Enter-ScopedProfileLease -Root $PSScriptRoot -Platform $Platform -Configuration $Configuration
try {
if (-not $Analyze) {
    $scopedReports = Get-ScopedReportRoot -Root $PSScriptRoot -Platform $Platform -Configuration $Configuration
    Remove-ScopedIteration -Root $PSScriptRoot -Path (Join-Path $scopedReports 'iteration.json')
    Remove-ScopedIteration -Root $PSScriptRoot -Path (Join-Path $scopedReports 'build.json')
}

# Use one compiler host for dependency identity, restore, compilation and provenance.
Import-Module (Join-Path $PSScriptRoot 'Build/DxUiRestore.psm1') -Force -ErrorAction Stop
$compilerHost = Enter-RedXeCompilerHost
# Captured now: a module that re-imports DxUiRestore with -Force (DxUiProvenance does) removes this script's copy.
$exitCompilerHost = Get-Command Exit-RedXeCompilerHost
$exitRestoreLock = Get-Command Exit-RedXeDxUiLock
$dxuiPlatformLock = $null
$sdkInput=$null;$sdkFailure=$null;$sdkProvenanceWritten=$false
try {
$repoRoot = Split-Path -Parent $PSCommandPath
$dxuiPlatformLock = Enter-RedXeDxUiPlatformLock -RepoRoot $repoRoot -Platform $Platform
$solutionPath = Join-Path $repoRoot 'RedXe.sln'
$outputRoot = Join-Path $repoRoot '.build'
if ($Analyze) {
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
    $outputRoot = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $outputRoot 'analysis')
}
$executable = Join-Path $outputRoot "$Platform\$Configuration\RedXe.exe"
$buildOutputProcessModule = Join-Path $repoRoot 'Build\BuildOutputProcess.psm1'
$buildPresentationModule = Join-Path $repoRoot 'Build\BuildPresentation.psm1'
$streamingProcessModule = Join-Path $repoRoot 'Build\StreamingProcess.psm1'
Import-Module $buildOutputProcessModule -Force -ErrorAction Stop
Import-Module $buildPresentationModule -Force -ErrorAction Stop
Import-Module $streamingProcessModule -Force -ErrorAction Stop

$useInteractiveTerminal = Test-RedXeInteractiveTerminal
Write-RedXeBuildBanner -UseColor $useInteractiveTerminal
Write-Host ("Target: {0} | {1}" -f $Platform, $Configuration) -ForegroundColor Magenta
Import-Module (Join-Path $repoRoot 'Build\Versioning.psm1') -Force -ErrorAction Stop
$BuildNumber = Resolve-RedXeBuildNumber -RepoRoot $repoRoot -Requested $BuildNumber
Write-Host ("Version: {0}" -f (Get-RedXeVersion -RepoRoot $repoRoot -BuildNumber $BuildNumber).Version) -ForegroundColor Magenta
Write-Host ''

Assert-BuildOutputProcessNotRunning -ProcessName 'RedXe.exe' -ExpectedExecutablePath $executable

# vcpkg-install.ps1 and restore-dxui.ps1 resolve the same MSBuild when they run on their own.
$msbuild = Find-RedXeMSBuild
$target = if ($Clean) { 'Clean' } elseif ($Rebuild -and -not $Analyze) { 'Rebuild' } else { 'Build' }
if ($ProductionOnly) {
    if ($Configuration -ne 'Release' -or $Clean) { throw 'ProductionOnly requires Release and cannot clean unrelated targets.' }
    $productionTargets = @([regex]::Matches([IO.File]::ReadAllText($solutionPath),
        'Project\("\{[^}]+\}"\)\s*=\s*"(?<name>[^"]+)",\s*"(?<path>[^"]+\.vcxproj)"') |
        Where-Object {
            $_.Groups['path'].Value -notmatch '^Tests[\\/]' -and
            $_.Groups['path'].Value -notmatch '^Plugins[\\/]Logicon[\\/]Probe[\\/]'
        } |
        ForEach-Object { $_.Groups['name'].Value })
    if (-not $productionTargets.Count) { throw 'No production solution targets were selected.' }
    $productionTargetArgument = (@($productionTargets | ForEach-Object { if ($Rebuild) { $_ + ':Rebuild' } else { $_ } }) -join ';')
}
$dependencyInstaller = Join-Path $repoRoot 'vcpkg-install.ps1'
$operationStopwatch = [Diagnostics.Stopwatch]::StartNew()
$sdkProperties=@()
if (-not $Clean) {
    Write-Host '[1/2] Dependencies' -ForegroundColor Cyan
    # vcpkg builds with the Visual Studio installation that holds the MSBuild below, as MSBuild does.
    & $dependencyInstaller -Platform $Platform -MSBuildPath $msbuild -Asan:($Configuration -eq 'ASan Debug')
    if($DxUiSdkInputDescriptor){
        $engine=Join-Path $repoRoot '.ci-engine'
        Import-Module (Join-Path $engine 'Tools/Modules/Ci.SdkConsumer.psm1')
        $sdkInput=Open-CiApplicationSdkInput -ProjectRoot $repoRoot -Descriptor $DxUiSdkInputDescriptor -Platform $Platform -Configuration $Configuration -MSBuildPath $msbuild
        if($null -ne $sdkInput){
            foreach($path in @($repoRoot,$sdkInput.SdkRoot,$sdkInput.LeasePath,$engine)){if($path -match '[%;"\r\n]'){throw 'SDK paths contain unsupported MSBuild delimiters.'}}
            $sdkProperties=@("/p:RedXeDxUiSdkRoot=$($sdkInput.SdkRoot)","/p:CiSdkRoot=$($sdkInput.SdkRoot)","/p:CiSdkProjectRoot=$repoRoot","/p:CiSdkLeasePath=$($sdkInput.LeasePath)","/p:RedXeCiEngineRoot=$engine")
            if($sdkInput.Evidence.recipe -ceq 'PinnedQualifiedReleaseSdkV2'){$sdkProperties+=@('/p:CiSdkContract=QualifiedAbiV2')}
            Write-Host "Using byte-verified pinned DxUi SDK input $($sdkInput.Evidence.inputKey)."
        }else{Write-Host 'Exact SDK input unavailable; retaining the pinned source recipe.'}
    }
    if($null -eq $sdkInput){& (Join-Path $repoRoot 'restore-dxui.ps1') -Platform $Platform -MSBuildPath $msbuild -CheckUpdates}
    Write-Host ''
}

$workerArgument = if ($MaxCpuCount -gt 0) { "/m:$MaxCpuCount" } else { '/m' }
$arguments = @(
    $solutionPath,
    $(if ($ProductionOnly) { "/t:$productionTargetArgument" } else { "/t:$target" }),
    "/p:Configuration=$Configuration",
    "/p:Platform=$Platform",
    "/p:RedXeBuildNumber=$BuildNumber",
    "/p:RedXeEnableTests=$($EnableTests.IsPresent.ToString().ToLowerInvariant())",
    $workerArgument,
    '/nologo',
    '/verbosity:minimal'
) + $sdkProperties
if ($Analyze) {
    $arguments += @('/p:RedXeAnalyze=true',"/p:RedXeOutputRoot=$outputRoot\")
    Write-Host 'MSVC code analysis' -ForegroundColor Cyan
}

$logTarget = if ($Analyze) { 'Analyze' } else { $target }
$logPath = New-RedXeBuildLogPath -RepoRoot $repoRoot -Target $logTarget
$invocationPlan = Get-RedXeBuildInvocationPlan `
    -UseInteractiveTerminal $useInteractiveTerminal `
    -LogPath $logPath

$stageLabel = if ($Clean) { '[1/1]' } else { '[2/2]' }
Write-Host "$stageLabel $target" -ForegroundColor Cyan
Write-Host "MSBuild: $msbuild" -ForegroundColor DarkGray

Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
if ($Analyze) {
    # The solution owns all first-party targets. Clean those outputs without cleaning the pinned DxUi archive.
    $analysisCleanLog = [IO.Path]::ChangeExtension($logPath, '.clean.log')
    $cleanArguments = $arguments.Clone()
    $cleanArguments[1] = '/t:Clean'
    $cleanArguments += @('/p:BuildProjectReferences=false', "/flp:LogFile=$analysisCleanLog;Verbosity=normal")
    Invoke-CiNativeCommand -FilePath $msbuild -Arguments $cleanArguments -WorkingDirectory $repoRoot
    if ($LASTEXITCODE -ne 0) {
        throw "Analysis output cleanup failed. See '$analysisCleanLog'."
    }
    Assert-NativeBuildDiagnostics -LogPath $analysisCleanLog
}
if ($invocationPlan.UseDirectConsole) {
    $directArguments = @($arguments + @($invocationPlan.AdditionalArguments))
    Invoke-CiNativeCommand -FilePath $msbuild -Arguments $directArguments -WorkingDirectory $repoRoot
    $exitCode = $LASTEXITCODE
}
else {
    $nativeStart = [Diagnostics.ProcessStartInfo]::new()
    $nativeStart.FileName = $msbuild
    $nativeStart.UseShellExecute = $false
    $null = Set-CiNativeProcessEnvironment -ProcessStartInfo $nativeStart
    $exitCode = Invoke-RedXeStreamingProcess `
        -FilePath $msbuild `
        -Arguments $arguments `
        -WorkingDirectory $repoRoot `
        -EnvironmentOverrides @{ _MSPDBSRV_ENDPOINT_ = $nativeStart.Environment['_MSPDBSRV_ENDPOINT_'] } `
        -LogPath $logPath `
        -OutputLineCallback {
        param(
            [string] $Line,
            [bool] $IsError
        )

        Write-RedXeBuildStreamingLine -Line $Line -IsError $IsError
    }
}

$operationStopwatch.Stop()
Write-Host ''
Write-Host "Captured log: $logPath" -ForegroundColor DarkGray
Write-RedXeBuildDiagnosticSummary -LogPath $logPath
$duration = Format-RedXeBuildDuration -Duration $operationStopwatch.Elapsed
if ($exitCode -ne 0) {
    Write-Host "BUILD SIGNAL LOST after $duration" -ForegroundColor Red
    throw "MSBuild failed with exit code $exitCode."
}

# The zero-warning gate. /WX stays off, so a warning still writes its object file and tracking logs: every project a diagnostic
# names forgets its incremental state, or an unchanged rerun would skip the file that warned and pass.
try { Assert-NativeBuildDiagnostics -LogPath $logPath }
catch {
    $reset = @(Reset-RedXeWarnedProjectTracking -LogPath $logPath -IntermediateRoot (Join-Path $outputRoot "Intermediate\$Platform\$Configuration"))
    if ($reset.Count) { Write-Host "Compiled again by the next build until they build clean: $($reset -join ', ')" -ForegroundColor DarkYellow }
    throw
}
if (-not $Clean) {
    if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
        throw "Build succeeded but the expected executable was not found: $executable"
    }
    if (-not $Analyze) {
        Import-Module (Join-Path $repoRoot 'Build/DxUiProvenance.psm1') -Force
        $provenance=Write-RedXeDxUiProvenance -RepoRoot $repoRoot -Platform $Platform -Configuration $Configuration -ProductionOnly:$ProductionOnly -SdkInput $sdkInput
        $sdkProvenanceWritten=$null -ne $sdkInput
        if($null -ne $sdkInput){Close-CiPinnedSdkInput $sdkInput}
        Write-Host "DxUi module provenance: $provenance" -ForegroundColor DarkGray
    }
    Write-NativeBuildResult -Project RedXe -Platform $Platform -Configuration $Configuration -LogPath $logPath -Artifacts @($executable) -Executable $executable -Duration $nativeEntryElapsed.Elapsed
    if ($Run) {
        # The OS, not this PowerShell process, decides: x64 PowerShell on ARM64 Windows runs the ARM64 build too.
        if ($Platform -eq 'ARM64' -and [Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne [Runtime.InteropServices.Architecture]::Arm64) {
            throw 'This host cannot directly run the ARM64 build. Build it without -Run or run it on ARM64 Windows.'
        }
        Start-Process -FilePath $executable
    }
}
else {
    Write-Host "CLEAN SIGNAL LOCKED in $duration" -ForegroundColor Green
}

} catch {
    $sdkFailure=$_
    if (-not $Clean) {
        Write-Host "If dependencies need to be restored, run this command from the repository root."
        Write-Host "  ./restore.ps1 -Platform $Platform -Configuration '$Configuration'"
    }
    if($sdkProvenanceWritten){
        try{Remove-Item -LiteralPath (Join-Path $repoRoot ".build/$Platform/$Configuration/DxUi.provenance.json") -ErrorAction Stop}
        catch{Write-Warning ('Failed SDK provenance cleanup also failed: '+$_.Exception.Message)}
    }
    throw $sdkFailure
} finally {
    try{if($null -ne $sdkInput -and -not $sdkInput.Closed){Close-CiPinnedSdkInput $sdkInput}}
    catch{if($null -eq $sdkFailure){throw}else{Write-Warning ('SDK close also failed: '+$_.Exception.Message)}}
    finally {
        try { if ($dxuiPlatformLock) { & $exitRestoreLock -Lock $dxuiPlatformLock } }
        finally { & $exitCompilerHost -State $compilerHost }
    }
}
} finally {
    Exit-ScopedProfileLease $profileLease
}
