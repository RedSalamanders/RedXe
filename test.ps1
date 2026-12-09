<#!
.SYNOPSIS
Builds RedXe and runs its automated plugin and host tests: the suites your changes affect, or every suite with -Full.

.DESCRIPTION
A plain call (no -Full, no -Suites, and only -Configuration, -Platform and -SkipBuild bound) hands off to
Test-Changes.ps1, which runs only the suites your changes affect, and nothing when no test input changed: it then ends
with NOTHING_SELECTED; repository NOT_EVALUATED. -Full, -Suites, or any other bound parameter (-Rebuild, -SkipTooling,
-BuildNumber) skips the hand-off and runs the suites named here, every suite by default; so does a plain call with no
Git change set to select from. The suites validate settings templates, schema, strict parsing, file stamps, and
event-driven live-reload notification, then validate the factory, generic widget, GPU, and native-window ABI, including
Matrix Rain configuration rejection, deterministic WARP pixel readback, device recreation, and child-HWND teardown. They
finally create a hidden Win32 window and drive the production PluginManager, DashboardHost, and Renderer through Release
and Debug plugin compositions, transactional Matrix reconfiguration, suspend/restore, lifetime teardown, WARP rendering,
and frame scheduling decisions. The final application smoke test also creates a hidden flip-model WARP swap chain and
presents frames without touching the user's settings. A final isolated child-process crash validates the production SEH
boundary, minidump, call-stack report, and marker for both an application exception and a real stack overflow without
touching the user's crash directory. GPU plugins must not load the runtime shader compiler.
.PARAMETER Suites
Selects complete component suites, by default every scope Tests/test-scopes.json names. Unknown names fail; explicit
scopes are partial coverage.
.PARAMETER SkipBuild
Uses existing pinned profile artifacts. Test-Changes.ps1 additionally verifies source/build attestation.
.PARAMETER Full
Runs the complete noninteractive gate; ordinary calls use Test-Changes affected iteration, or the full gate when there is
no Git work tree or comparison base to select from.
.PARAMETER SkipTooling
Leaves profile-independent checks to their tooling and format jobs or the shared runner.
.PARAMETER ParallelSuites
Shared runner option. RedXe runs native suites serially because their tests share profile output.
.PARAMETER LocalSdkBuildReceipt
Original independently hashed local SDK build record. Requires native Release, SkipBuild and explicit HostSmoke only.
The same hidden WARP, CLI and crash checks run against the held output; ordinary qualification is not granted.
.PARAMETER LocalSdkBuildSha256
Independently retained SHA-256 of the original build record.
#>
#Requires -Version 7.0
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'ASan Debug')]
    [string] $Configuration = 'Debug',

    [ValidateSet('x64', 'ARM64')]
    [string] $Platform = 'x64',

    [switch] $Rebuild,

    [switch] $SkipBuild,
    [switch] $Full,
    [switch] $SkipTooling,

    [string[]] $Suites,

    [ValidateRange(1, 8)]
    [int] $ParallelSuites = 1,

    [ValidateRange(0, 65535)]
    [int] $BuildNumber = 0,

    [string] $LocalSdkBuildReceipt = '',
    [string] $LocalSdkBuildSha256 = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSCommandPath
$localSdkMode = [bool]($LocalSdkBuildReceipt -or $LocalSdkBuildSha256)
if ($localSdkMode -and (-not $IsWindows -or $env:GITHUB_ACTIONS -ceq 'true' -or $env:CI_NATIVE_BUILDS_DISABLED -ceq 'true')) {
    throw 'Local SDK runtime requires local Windows native execution.'
}
if ($localSdkMode -and (-not $LocalSdkBuildReceipt -or $LocalSdkBuildSha256 -cnotmatch '^[a-f0-9]{64}$' -or
    $Configuration -cne 'Release' -or -not $SkipBuild -or $Full -or $Rebuild -or
    @($Suites).Count -ne 1 -or $Suites -cnotcontains 'HostSmoke')) {
    throw 'Local SDK runtime requires the original build record/digest, Release, SkipBuild and explicit HostSmoke only.'
}
Import-Module (Join-Path $repoRoot 'Build/ScopedTesting.psm1') -Scope Local -ErrorAction Stop
$manifest = Read-ScopedTestManifest -Root $repoRoot -SkipProjectRules
# Ordinary iteration uses source impact. Explicit suites and Full retain the lower-level runner surface.
if (-not $Full -and -not $PSBoundParameters.ContainsKey('Suites') -and
    @($PSBoundParameters.Keys | Where-Object { $_ -notin @('Platform','Configuration','SkipBuild') }).Count -eq 0) {
    $unselectable = Get-ScopedComparisonProblem -Root $repoRoot -BaseRef ('origin/' + $manifest.defaultBranch)
    if (-not $unselectable) {
        & (Join-Path $PSScriptRoot 'Test-Changes.ps1') -Configuration $Configuration -Platform $Platform -SkipBuild:$SkipBuild
        exit $LASTEXITCODE
    }
    # Without a change set (a source archive, no origin, a shallow clone) nothing can be left out: run the full gate.
    Write-Host "Affected selection is unavailable, so every suite runs as with -Full. $unselectable" -ForegroundColor Yellow
}

# Tests/test-scopes.json names the suites; each runs only through its one block below.
$knownSuites = @($manifest.scopes | ForEach-Object { $_.name })
if (-not $PSBoundParameters.ContainsKey('Suites')) { $Suites = $knownSuites }
$Suites = @($Suites | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() })
foreach ($suite in $Suites) { if ($suite -notin $knownSuites) { throw "Unknown test suite '$suite'." } }

$nativeScopes = @($manifest.scopes | Where-Object native)
if ($SkipTooling) {
    $Suites = @($Suites | Where-Object { $_ -in $nativeScopes.name })
}
foreach ($tooling in @($manifest.scopes | Where-Object { -not $_.native -and $_.name -in $Suites })) {
    foreach ($command in $tooling.commands) {
        $commandArguments = @($command.arguments)
        & (Get-Process -Id $PID).Path -NoProfile -NonInteractive -File (Join-Path $repoRoot $command.path) @commandArguments
        if ($LASTEXITCODE -ne 0) { throw "$($tooling.name) failed with exit code $LASTEXITCODE." }
    }
}
if (-not @($Suites | Where-Object { $_ -in $nativeScopes.name }).Count) {
    Write-Host 'Independent tooling complete. Native coverage remains NOT_EVALUATED.'
    exit 0
}
Assert-ScopedRuntimePlatform -Platform $Platform
if ($ParallelSuites -gt 1) { Write-Verbose 'RedXe executes native suites serially.' }

# Resolve the build number once (explicit, else the commit count) so the build and the identity checks agree.
$runtimeInput = $null
$runtimeFailure = $null
$profileLease = $null
try {
if (-not $localSdkMode) {
    $profileLease = Enter-ScopedProfileLease -Root $repoRoot -Platform $Platform -Configuration $Configuration
    $scopedReports = Get-ScopedReportRoot -Root $repoRoot -Platform $Platform -Configuration $Configuration
    Remove-ScopedIteration -Root $repoRoot -Path (Join-Path $scopedReports 'iteration.json')
    foreach ($name in $nativeScopes.name | Where-Object { $_ -in $Suites }) {
        Remove-ScopedIteration -Root $repoRoot -Path (Join-Path $scopedReports ($name + '.json'))
    }
}
if ($localSdkMode) {
    Import-Module (Join-Path $repoRoot 'Build/DxUiRestore.psm1')
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.LocalSdkRuntime.psm1')
    $runtimeInput = Open-CiLocalSdkApplicationRuntimeInput -ProjectRoot $repoRoot -BuildReceipt $LocalSdkBuildReceipt `
        -ExpectedBuildSha256 $LocalSdkBuildSha256 -MSBuildPath (Find-RedXeMSBuild)
    $sdkExecutableVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($runtimeInput.Build.executable)
    if ($runtimeInput.Build.platform -cne $Platform -or ($BuildNumber -and $BuildNumber -ne $sdkExecutableVersion.FileBuildPart)) {
        throw 'Local SDK runtime profile/build number differs from the held native build.'
    }
    $BuildNumber = $sdkExecutableVersion.FileBuildPart
}
Import-Module (Join-Path $repoRoot 'Build/Versioning.psm1') -Force
$BuildNumber = Resolve-RedXeBuildNumber -RepoRoot $repoRoot -Requested $BuildNumber
$buildArguments = @{
    Configuration = $Configuration
    Platform = $Platform
    BuildNumber = $BuildNumber
    EnableTests = $true
}
if ($Rebuild) {
    $buildArguments.Rebuild = $true
}

if (-not $SkipBuild) {
    & (Join-Path $repoRoot 'build.ps1') @buildArguments
    if ($LASTEXITCODE -ne 0) { throw "Build entrypoint failed with exit code $LASTEXITCODE." }
}
Import-Module (Join-Path $repoRoot 'Build/DxUiProvenance.psm1') -Force
Import-Module (Join-Path $repoRoot 'Build/StreamingProcess.psm1') -Force
if ($localSdkMode) {
    $executable = $runtimeInput.Build.executable
} else {
    Assert-RedXeDxUiProvenance -OutputRoot (Join-Path $repoRoot ".build/$Platform/$Configuration") -LockFile (Join-Path $repoRoot 'Dependencies/DxUi.lock.json') -Platform $Platform -Configuration $Configuration
    $executable = Join-Path $repoRoot ".build\$Platform\$Configuration\RedXe.exe"
}
$expectedFileVersion = (Get-RedXeVersion -RepoRoot $repoRoot -BuildNumber $BuildNumber).FileVersion
$executableVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($executable)
if ($executableVersion.FileDescription -ne 'RedXe XENEON dashboard' -or
    $executableVersion.OriginalFilename -ne 'RedXe.exe' -or
    $executableVersion.ProductName -ne 'RedXe' -or
    $executableVersion.FileVersion -ne $expectedFileVersion) {
    throw "RedXe.exe is missing its stable Windows executable version identity (expected $expectedFileVersion, found $($executableVersion.FileVersion)). Rebuild, or pass the -BuildNumber it was built with."
}

# Every standalone test executable gets a wall-clock budget: a hung test then fails in minutes with its log,
# instead of the CI job's timeout cancelling the whole leg without a diagnosis. The longest suite finishes in
# a small fraction of this on the slowest CI runner.
$testTimeoutSeconds = 900
# Every process this script runs through Invoke-RedXeStreamingProcess is RedXe's own, and RedXe writes both redirected
# streams as UTF-8: stderr a test executable's or RedXe.exe --self-test's failure report and a failed self-test check
# (Common/FailureReports.h), stdout RedXe.exe's command-line text (--help, an argument error) and a test executable's
# narrow text, which /utf-8 compiles as UTF-8. Each run names that encoding for both streams; the runner's default,
# the console output code page, would garble non-ASCII text under a legacy one (Build_Process.md).
$utf8 = [Text.UTF8Encoding]::new($false)
Import-Module (Join-Path $repoRoot 'Build/TestRunEvidence.psm1') -Force
$evidence = Start-TestRunEvidence -Repository $repoRoot -LocalSdkCandidate:$localSdkMode -Context @{ project='RedXe'; platform=$Platform; configuration=$Configuration; suites=$Suites; buildNumber=$BuildNumber; localSdkCandidate=$localSdkMode }
$runPassed = $false
try {
$reportSuffix = if (@(Get-ScopedInstrumentation -Manifest $manifest).Count) { '.instrumented' } else { '' }

function Invoke-RedXeNativeSuite {
    param([string] $Name, [scriptblock] $Action)

    if ($Name -notin $Suites) { return }
    $capabilitySkips = [Collections.Generic.List[string]]::new()
    $exitCode = 1
    try {
        & $Action $capabilitySkips
        $exitCode = 0
    } finally {
        if (-not $localSdkMode) {
            $reportName = "$Name-$Platform-$Configuration$reportSuffix.json"
            try {
                Publish-TestRunEvidenceReceipt -Run $evidence -Name $reportName -Receipt ([ordered]@{
                    exitCode = $exitCode
                    skips = $capabilitySkips.ToArray()
                })
            } catch {
                if ($exitCode -eq 0) { throw }
                Write-Warning "Failed to preserve $Name's report. $($_.Exception.Message)"
            }
        }
    }
}

# A run bounded by two minutes and logged like the others, but from a background job whose hidden console is its own,
# under console output code page 437: non-ASCII text that a check then finds intact in the log proves the UTF-8
# decoding whatever code page the caller's console uses. A console another process shares is never changed, and a stop
# (Ctrl+C) ends the job too, and with it the run's containment job and the run.
function Invoke-RedXeLegacyConsoleRun {
    param(
        [Parameter(Mandatory)]
        [string] $FilePath,

        [Parameter(Mandatory)]
        [string[]] $Arguments,

        [Parameter(Mandatory)]
        [string] $LogPath
    )

    $job = Start-Job -ScriptBlock {
        param([string] $ModulePath, [string] $FilePath, [string[]] $Arguments, [string] $WorkingDirectory, [string] $LogPath)
        $ErrorActionPreference = 'Stop'
        Add-Type -Namespace RedXeLegacyConsole -Name Native -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern uint GetConsoleProcessList(uint[] list, uint count);
[DllImport("kernel32.dll")] public static extern bool SetConsoleOutputCP(uint codePage);
'@
        if ([RedXeLegacyConsole.Native]::GetConsoleProcessList([uint32[]]::new(2), 2) -ne 1 -or
            -not [RedXeLegacyConsole.Native]::SetConsoleOutputCP(437)) {
            throw "The run of $FilePath has no console of its own to set to code page 437."
        }
        Import-Module $ModulePath -Force
        $utf8 = [Text.UTF8Encoding]::new($false)
        Invoke-RedXeStreamingProcess -FilePath $FilePath -Arguments $Arguments -WorkingDirectory $WorkingDirectory `
            -TimeoutSeconds 120 -LogPath $LogPath -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 `
            -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    } -ArgumentList (Join-Path $repoRoot 'Build/StreamingProcess.psm1'), $FilePath, $Arguments, $repoRoot, $LogPath
    try { return $job | Receive-Job -Wait }
    finally { $job | Remove-Job -Force }
}

Invoke-RedXeNativeSuite 'LauncherAlias' {
# The winget command alias targets RedXeLauncher.exe: it must carry the same version stamp, need nothing but
# system DLLs, and hand --help through to RedXe.exe with its output and exit code.
$launcher = Join-Path $repoRoot ".build\$Platform\$Configuration\RedXeLauncher.exe"
$launcherVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($launcher)
if ($launcherVersion.OriginalFilename -ne 'RedXeLauncher.exe' -or $launcherVersion.ProductName -ne 'RedXe' -or
    $launcherVersion.FileVersion -ne $expectedFileVersion) {
    throw "RedXeLauncher.exe is missing its stable Windows executable version identity (expected $expectedFileVersion)."
}
Write-Host 'Running command alias launcher check...' -ForegroundColor Cyan
# Bounded and logged like every other test process; the job that bounds the launcher holds the RedXe.exe it starts too.
$launcherHelpLog = Join-Path $evidence.Path "RedXeLauncher.help.log"
$launcherHelpExit = Invoke-RedXeStreamingProcess -FilePath $launcher -Arguments @('--help') -WorkingDirectory $repoRoot `
    -TimeoutSeconds 120 -LogPath $launcherHelpLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($launcherHelpExit -ne 0 -or (Get-Content -LiteralPath $launcherHelpLog -Raw) -notmatch '--self-test') {
    throw "RedXeLauncher.exe --help exited with code $launcherHelpExit or did not relay the RedXe help text: $launcherHelpLog"
}
# An unknown switch alone, with no awaited mode beside it, is awaited too: its error and exit code 2 reach the caller.
$launcherUnknownLog = Join-Path $evidence.Path "RedXeLauncher.unknown.log"
$launcherUnknownExit = Invoke-RedXeStreamingProcess -FilePath $launcher -Arguments @('--no-such-switch') -WorkingDirectory $repoRoot `
    -TimeoutSeconds 120 -LogPath $launcherUnknownLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($launcherUnknownExit -ne 2 -or -not ([IO.File]::ReadAllText($launcherUnknownLog)).Contains('--no-such-switch', [StringComparison]::Ordinal)) {
    throw "RedXeLauncher.exe did not relay the unknown switch and exit code 2 (got $launcherUnknownExit): $launcherUnknownLog"
}
$launcherProbeLog = Join-Path $evidence.Path 'RedXeLauncher.probe-argument.log'
$launcherProbeExit = Invoke-RedXeStreamingProcess -FilePath $launcher -Arguments @('--probe=') -WorkingDirectory $repoRoot `
    -TimeoutSeconds 60 -LogPath $launcherProbeLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($launcherProbeExit -ne 2 -or -not ([IO.File]::ReadAllText($launcherProbeLog)).Contains('--probe', [StringComparison]::Ordinal)) {
    throw "The alias did not return the malformed probe diagnostic and exit code 2: $launcherProbeLog"
}
$missingLauncherDir = Join-Path $evidence.Path 'launcher-missing-target'
$null = New-Item -ItemType Directory -Path $missingLauncherDir
$missingLauncher = Join-Path $missingLauncherDir 'RedXeLauncher.exe'
Copy-Item -LiteralPath $launcher -Destination $missingLauncher
foreach ($runtime in @(Get-ChildItem -LiteralPath (Split-Path -Parent $launcher) -Filter 'clang_rt.asan_dynamic-*.dll' -File)) {
    Copy-Item -LiteralPath $runtime.FullName -Destination $missingLauncherDir
}
$missingLauncherError = [Collections.Generic.List[string]]::new()
$collectLauncherError = {
    param([string] $Line, [bool] $IsError)
    if ($IsError) { $missingLauncherError.Add($Line) }
}.GetNewClosure()
$missingLauncherLog = Join-Path $evidence.Path 'RedXeLauncher.missing-target.log'
$missingLauncherExit = Invoke-RedXeStreamingProcess -FilePath $missingLauncher -Arguments @('--help') -WorkingDirectory $missingLauncherDir `
    -TimeoutSeconds 60 -LogPath $missingLauncherLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback $collectLauncherError
if ($missingLauncherExit -ne 1 -or -not (($missingLauncherError -join "`n").Contains((Join-Path $missingLauncherDir 'RedXe.exe'), [StringComparison]::OrdinalIgnoreCase))) {
    throw "The alias did not report its missing target on stderr: $missingLauncherLog"
}


}

Invoke-RedXeNativeSuite 'Packaging' {
Write-Host 'Running packaging, versioning, winget manifest, and in-package installer tests...' -ForegroundColor Cyan
& (Join-Path $repoRoot 'Tests\BuildProcessTests\PackagingTests.ps1') -Configuration $Configuration -Platform $Platform
if ($LASTEXITCODE -ne 0) {
    throw "Packaging tests failed with exit code $LASTEXITCODE."
}


}

Invoke-RedXeNativeSuite 'PluginContract' {
$contractTests = Join-Path $repoRoot ".build\$Platform\$Configuration\PluginContractTests.exe"
if ($Configuration -eq 'ASan Debug') {
    $probeLog = Join-Path $evidence.Path "I19-ASan-probe-$Platform-$([guid]::NewGuid().ToString('N')).log"
    $previousOptions=$env:ASAN_OPTIONS
    try {
        $env:ASAN_OPTIONS='halt_on_error=1:abort_on_error=0:detect_leaks=0'
        # Bounded like every other test process; the sanitizer report is captured in the log for the check below.
        $probeExit = Invoke-RedXeStreamingProcess -FilePath $contractTests -Arguments @('--asan-probe') -WorkingDirectory $repoRoot `
            -TimeoutSeconds 120 -LogPath $probeLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    } finally { $env:ASAN_OPTIONS=$previousOptions }
    if ($probeExit -eq 0 -or -not (Select-String -LiteralPath $probeLog -SimpleMatch 'AddressSanitizer: heap-use-after-free')) {
        throw "ASAN failed to diagnose the isolated deliberate defect: $probeLog"
    }
    Write-Host "PASS AddressSanitizer detection probe: $probeLog"
}
# A test process never waits on a dialog: a failed runtime check ends it with its report and exit code 3
# (Common/FailureReports.h). Debug and ASan Debug have such checks; Release has none and exits 0. Bounded like
# every other test process, so a routing that stopped working fails here, in at most two minutes, not in the suites.
# The report carries U+0141, as a source path under such a user name would, which must reach the log intact, and the
# report must go on past it. The run goes through Invoke-RedXeLegacyConsoleRun, under code page 437, which has no such
# character: only the UTF-8 the run names for stderr keeps it there.
Write-Host 'Running test failure-report routing check...' -ForegroundColor Cyan
$failureReportLog = Join-Path $evidence.Path "failure-report-$Platform-$($Configuration -replace ' ', '')-$([guid]::NewGuid().ToString('N')).log"
$failureReportExit = Invoke-RedXeLegacyConsoleRun -FilePath $contractTests -Arguments @('--failure-report-self-test') `
    -LogPath $failureReportLog
$failureReportText = [string] (Get-Content -LiteralPath $failureReportLog -Raw -Encoding UTF8)
if ($Configuration -eq 'Release') {
    if ($failureReportExit -ne 0) {
        throw "The Release failure-report self-test must exit 0, not $failureReportExit`: $failureReportLog"
    }
}
elseif ($failureReportExit -ne 3 -or
    -not $failureReportText.Contains("fails this check on purpose ($([char] 0x141)), and its report goes on") -or
    $failureReportText -match 'returned instead of ending') {
    throw "A failed runtime check must end the run with its whole report, U+0141 included, and exit code 3 (it exited $failureReportExit): $failureReportLog"
}
Write-Host "PASS test failure-report routing (exit $failureReportExit): $failureReportLog"
# An abort() that no failed check reported (an assert(), std::terminate after an unhandled exception) says so and ends
# the run with exit code 4 in every configuration, so exit code 3 keeps meaning a failed check. The fixture reports as
# the GUI-subsystem RedXe.exe does: a Debug assert() must reach the log first, not a message box.
$abortLog = Join-Path $evidence.Path "abort-$Platform-$($Configuration -replace ' ', '')-$([guid]::NewGuid().ToString('N')).log"
$abortExit = Invoke-RedXeStreamingProcess -FilePath $contractTests -Arguments @('--abort-self-test') `
    -WorkingDirectory $repoRoot -TimeoutSeconds 120 -LogPath $abortLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
$abortText = Get-Content -LiteralPath $abortLog -Raw
if ($abortExit -ne 4 -or $abortText -notmatch 'abort\(\) was called' -or
    ($Configuration -ne 'Release' -and $abortText -notmatch 'fails this assert\(\) on purpose')) {
    throw "An abort() must say so and end the run with exit code 4 (it exited $abortExit): $abortLog"
}
Write-Host "PASS test abort routing (exit $abortExit): $abortLog"
# The same header leaves stdout unbuffered: a line written just before the process is terminated, as a budget ends a
# hung run, must be in the log, so the log names the case that hung.
$unbufferedLog = Join-Path $evidence.Path "unbuffered-output-$Platform-$($Configuration -replace ' ', '')-$([guid]::NewGuid().ToString('N')).log"
$unbufferedExit = Invoke-RedXeStreamingProcess -FilePath $contractTests -Arguments @('--unbuffered-output-self-test') `
    -WorkingDirectory $repoRoot -TimeoutSeconds 120 -LogPath $unbufferedLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($unbufferedExit -ne 0 -or (Get-Content -LiteralPath $unbufferedLog -Raw) -notmatch 'Unbuffered output reaches the log') {
    throw "A line written before the process was terminated is missing from its log (exit $unbufferedExit): $unbufferedLog"
}
Write-Host "PASS unbuffered test output: $unbufferedLog"
Write-Host 'Running plugin ABI and rendering-interface contract tests...' -ForegroundColor Cyan
$contractProcess = Invoke-RedXeStreamingProcess -FilePath $contractTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($contractTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($contractProcess -ne 0) {
    throw "Plugin contract tests failed with exit code $($contractProcess)."
}


}

Invoke-RedXeNativeSuite 'AVControl' {
$avControlTests = Join-Path $repoRoot ".build\$Platform\$Configuration\AVControlTests.exe"
Write-Host 'Running AV Control model, input and layout tests...' -ForegroundColor Cyan
$avControlProcess = Invoke-RedXeStreamingProcess -FilePath $avControlTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($avControlTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($avControlProcess -ne 0) {
    throw "AV Control tests failed with exit code $($avControlProcess)."
}
# The suite's own stage watchdog must turn a stage that never returns into exit code 10 that names the stage; 3 and 4
# stay a failed runtime check and an abort (Common/FailureReports.h).
Write-Host 'Running AV Control stage-watchdog check...' -ForegroundColor Cyan
$watchdogLog = Join-Path $evidence.Path "AVControlTests.watchdog.log"
# Bounded itself: if the watchdog ever failed to fire, this check must report that, not hang in its place.
$watchdogExit = Invoke-RedXeStreamingProcess -FilePath $avControlTests -Arguments @('--watchdog-fixture', '500') -WorkingDirectory $repoRoot `
    -TimeoutSeconds 60 -LogPath $watchdogLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
$watchdogText = Get-Content -LiteralPath $watchdogLog -Raw
if ($watchdogExit -ne 10 -or $watchdogText -notmatch "stage 'watchdog fixture' did not finish within") {
    throw "The AV Control stage watchdog did not end a hung stage (exit $watchdogExit): $watchdogText"
}
$global:LASTEXITCODE = 0
& (Join-Path $repoRoot 'Tests/AVControlTests/CameraPackageTests.ps1') -Configuration $Configuration -Platform $Platform
if ($LASTEXITCODE -ne 0) { throw "Camera package tests failed with exit code $LASTEXITCODE." }


}

Invoke-RedXeNativeSuite 'SystemData' {
$systemDataTests = Join-Path $repoRoot ".build\$Platform\$Configuration\SystemDataTests.exe"
Write-Host 'Running local system-data provider contract tests...' -ForegroundColor Cyan
$systemDataProcess = Invoke-RedXeStreamingProcess -FilePath $systemDataTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($systemDataTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($systemDataProcess -ne 0) {
    throw "System-data provider tests failed with exit code $($systemDataProcess)."
}
if ($Configuration -eq 'Release' -and $Platform -eq 'x64') {
    Write-Host 'Running Release system-data row-cap resource measurement...' -ForegroundColor Cyan
    $systemDataBenchmark = Invoke-RedXeStreamingProcess -FilePath $systemDataTests -WorkingDirectory $repoRoot -Arguments @('--benchmark') -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($systemDataTests) + '-benchmark.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
    if ($systemDataBenchmark -ne 0) {
        throw "System-data row-cap measurement failed with exit code $($systemDataBenchmark)."
    }
    Write-Host 'Running Release system-data per-domain measurement...' -ForegroundColor Cyan
    $systemDataDomains = Invoke-RedXeStreamingProcess -FilePath $systemDataTests -WorkingDirectory $repoRoot -Arguments @('--domains') -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($systemDataTests) + '-domains.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
    if ($systemDataDomains -ne 0) {
        throw "System-data per-domain measurement failed with exit code $($systemDataDomains)."
    }
}


}

Invoke-RedXeNativeSuite 'SystemDataPhase0' {
$systemDataPhase0 = Join-Path $repoRoot ".build\$Platform\$Configuration\SystemDataPhase0.exe"
Write-Host 'Running system-data Phase 0 acquisition spikes...' -ForegroundColor Cyan
$systemDataPhase0Process = Invoke-RedXeStreamingProcess -FilePath $systemDataPhase0 -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($systemDataPhase0) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($systemDataPhase0Process -ne 0) {
    throw "System-data Phase 0 spikes failed with exit code $($systemDataPhase0Process)."
}


}

Invoke-RedXeNativeSuite 'StudioClock' {
$studioClockTests = Join-Path $repoRoot ".build\$Platform\$Configuration\StudioClockTests.exe"
Write-Host 'Running Studio Clock contract, scheduling, WARP, and resource tests...' -ForegroundColor Cyan
$studioClockProcess = Invoke-RedXeStreamingProcess -FilePath $studioClockTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($studioClockTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($studioClockProcess -ne 0) {
    throw "Studio Clock tests failed with exit code $($studioClockProcess)."
}


}

Invoke-RedXeNativeSuite 'DeskClock' {
$deskClockTests = Join-Path $repoRoot ".build\$Platform\$Configuration\DeskClockTests.exe"
Write-Host 'Running Desk Clock contract, scheduling, WARP, and resource tests...' -ForegroundColor Cyan
$deskClockProcess = Invoke-RedXeStreamingProcess -FilePath $deskClockTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($deskClockTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($deskClockProcess -ne 0) {
    throw "Desk Clock tests failed with exit code $($deskClockProcess)."
}


}

Invoke-RedXeNativeSuite 'Launcher' {
$launcherTests = Join-Path $repoRoot ".build\$Platform\$Configuration\LauncherTests.exe"
Write-Host 'Running Launcher factory, pin fallback, WARP, launch, and drop tests...' -ForegroundColor Cyan
$launcherProcess = Invoke-RedXeStreamingProcess -FilePath $launcherTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($launcherTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($launcherProcess -ne 0) {
    throw "Launcher tests failed with exit code $($launcherProcess)."
}


}

Invoke-RedXeNativeSuite 'Weather' {
$weatherTests = Join-Path $repoRoot ".build\$Platform\$Configuration\WeatherTests.exe"
Write-Host 'Running Weather HTTP, unit, and label format tests...' -ForegroundColor Cyan
$weatherProcess = Invoke-RedXeStreamingProcess -FilePath $weatherTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($weatherTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($weatherProcess -ne 0) {
    throw "Weather tests failed with exit code $($weatherProcess)."
}


}

Invoke-RedXeNativeSuite 'Logicon' {
$logiconTests = Join-Path $repoRoot ".build\$Platform\$Configuration\LogiconTests.exe"
Write-Host 'Running Logicon protocol, settings, face, device, and module tests...' -ForegroundColor Cyan
$logiconProcess = Invoke-RedXeStreamingProcess -FilePath $logiconTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($logiconTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($logiconProcess -ne 0) {
    throw "Logicon tests failed with exit code $($logiconProcess)."
}


}

Invoke-RedXeNativeSuite 'Zoom' {
$zoomTests = Join-Path $repoRoot ".build\$Platform\$Configuration\ZoomTests.exe"
Write-Host 'Running Zoom browser action, meeting URL, and module tests...' -ForegroundColor Cyan
$zoomProcess = Invoke-RedXeStreamingProcess -FilePath $zoomTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($zoomTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($zoomProcess -ne 0) {
    throw "Zoom tests failed with exit code $($zoomProcess)."
}


}

Invoke-RedXeNativeSuite 'Settings' {
$settingsTests = Join-Path $repoRoot ".build\$Platform\$Configuration\SettingsTests.exe"
Write-Host 'Running settings, schema, stamp, and watcher contract tests...' -ForegroundColor Cyan
$settingsProcess = Invoke-RedXeStreamingProcess -FilePath $settingsTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath (Join-Path $evidence.Path ([IO.Path]::GetFileName($settingsTests) + '.log')) -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
if ($settingsProcess -ne 0) {
    throw "Settings tests failed with exit code $($settingsProcess)."
}


}

Invoke-RedXeNativeSuite 'HostPlugin' {
$hostPluginTests = Join-Path $repoRoot ".build\$Platform\$Configuration\HostPluginTests.exe"
Write-Host 'Running production host and plugin integration tests...' -ForegroundColor Cyan
$hostPluginLog = Join-Path $evidence.Path "HostPluginTests.log"
$hostPluginErrors = Join-Path $evidence.Path "HostPluginTests.stderr.log"
# Both streams are captured (stderr also on its own, for the failure summary) under the same budget as the others.
# Nothing streams to the console, so the tails are shown for a run ended at its budget as well as for a failing one,
# once the stderr writer is closed.
$hostPluginErrorWriter = [IO.StreamWriter]::new($hostPluginErrors, $false, [Text.UTF8Encoding]::new($false))
$hostPluginFailure = $null
try {
    $hostPluginExit = Invoke-RedXeStreamingProcess -FilePath $hostPluginTests -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds `
        -LogPath $hostPluginLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback {
            param([string] $Line, [bool] $IsError)
            if ($IsError) { $hostPluginErrorWriter.WriteLine($Line) }
        }
}
catch { $hostPluginFailure = $_ }
finally { $hostPluginErrorWriter.Dispose() }
if ($hostPluginFailure -or $hostPluginExit -ne 0) {
    Get-Content -LiteralPath $hostPluginLog -Tail 80
    Get-Content -LiteralPath $hostPluginErrors -Tail 40
    if ($hostPluginFailure) { throw $hostPluginFailure }
    throw "Host/plugin integration tests failed with exit code $hostPluginExit."
}
Write-Host "Host integration log: $hostPluginLog" -ForegroundColor DarkGray

foreach ($soak in @('matrix','studio-clock','desk-clock')) {
    $soakLog = Join-Path $evidence.Path "HostPluginTests.$soak-soak.log"
    Write-Host "Running the 60-second $soak production-host resource guard..." -ForegroundColor Cyan
    try {
        $soakExit = Invoke-RedXeStreamingProcess -FilePath $hostPluginTests -Arguments @("--$soak-soak", '--seconds=60') `
            -WorkingDirectory $repoRoot -TimeoutSeconds $testTimeoutSeconds -LogPath $soakLog `
            -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8
    } catch {
        Get-Content -LiteralPath $soakLog -Tail 40
        throw
    }
    if ($soakExit -ne 0) {
        Get-Content -LiteralPath $soakLog -Tail 40
        throw "$soak host soak failed with exit code $soakExit. Log: $soakLog"
    }
    Write-Host "Resource guard log: $soakLog" -ForegroundColor DarkGray
}


}

Invoke-RedXeNativeSuite 'HostSmoke' {
param()
Write-Host 'Running hidden Direct3D 11 WARP smoke test...' -ForegroundColor Cyan
# Bounded and logged like every other test process. A failed self-test check names itself on stderr, so in this log,
# and exits 6. RedXe.exe routes a --self-test run through Common/FailureReports.h, so a failed Debug runtime check ends
# it with its report here and exit code 3, and another abort() with exit code 4, never a dialog.
# The self-test's window stays hidden: its first ShowWindow is SW_HIDE, whatever the start information says.
$smokeLog = Join-Path $evidence.Path "RedXe.self-test.log"
# Nothing streams to the console, so the tail is shown for a run ended at its budget as well as for a failing one.
$smokeFailure = $null
try {
    $smokeExit = Invoke-RedXeStreamingProcess -FilePath $executable -Arguments @('--self-test') -WorkingDirectory $repoRoot `
        -TimeoutSeconds $testTimeoutSeconds -LogPath $smokeLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
}
catch { $smokeFailure = $_ }
if ($smokeFailure -or $smokeExit -ne 0) {
    Get-Content -LiteralPath $smokeLog -Tail 40
    if ($smokeFailure) { throw $smokeFailure }
    throw "Smoke test failed with exit code $smokeExit`: $smokeLog"
}
# Every failing check reports through that one path: each return of Application::RunSelfTest other than its success
# returns FailSelfTest, and none writes only to the debugger output, which an unattended run never sees.
$applicationSource = [IO.File]::ReadAllText((Join-Path $repoRoot 'RedXe\Application.cpp'))
$selfTestStart = $applicationSource.IndexOf('int Application::RunSelfTest(')
$selfTestBody = ''
if ($selfTestStart -ge 0) {
    $depth = 0
    for ($index = $applicationSource.IndexOf('{', $selfTestStart); $index -ge 0 -and $index -lt $applicationSource.Length; $index++) {
        if ($applicationSource[$index] -eq '{') { $depth++ }
        elseif ($applicationSource[$index] -eq '}') {
            $depth--
            if ($depth -eq 0) {
                $selfTestBody = $applicationSource.Substring($selfTestStart, $index - $selfTestStart + 1)
                break
            }
        }
    }
}
$bypassingReturns = @([regex]::Matches($selfTestBody, '\breturn\b\s*([^;]*);') |
    Where-Object { $_.Groups[1].Value -cne '0' -and -not $_.Groups[1].Value.StartsWith('FailSelfTest(') })
if (-not $selfTestBody -or $bypassingReturns.Count -ne 0 -or $selfTestBody.Contains('OutputDebugStringW')) {
    throw "Every failing check of Application::RunSelfTest must report through FailSelfTest: $(($bypassingReturns | ForEach-Object Value) -join ' | ')"
}
# The self-test copies the host's Warning and Error records to stderr. Its window-kind check rolls back one reload
# whose page cannot be built (E_INVALIDARG), which logs exactly one window-kind-switch-failed Warning.
$switchFailures = @(Select-String -LiteralPath $smokeLog -SimpleMatch '"event":"window-kind-switch-failed"')
if ($switchFailures.Count -ne 1 -or $switchFailures[0].Line -notmatch '"level":"warning"' -or
    $switchFailures[0].Line -notmatch '"hr":"0x80070057"') {
    throw "The self-test's rolled-back window-kind switch must leave one window-kind-switch-failed Warning on stderr (found $($switchFailures.Count)): $smokeLog"
}
# The copied ASan executable needs a short DLL load path. Keep fixture bytes under .build and retain their logs as evidence.
Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
$hostFixtureRoot = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $repoRoot '.build/host-smoke-fixtures')
# A copy of RedXe.exe with no Settings folder beside it fails its settings check with exit code 6 and names it in the log.
$selfTestFailureDirectory = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $hostFixtureRoot ([guid]::NewGuid().ToString('N')))
$selfTestFailureLog = Join-Path $evidence.Path "RedXe.self-test-failure.log"
[void](New-Item -ItemType Directory -Path $selfTestFailureDirectory -Force)
$selfTestFailureRun = $null
try {
    Copy-Item -LiteralPath $executable -Destination $selfTestFailureDirectory
    Get-ChildItem -LiteralPath (Split-Path -Parent $executable) -Filter '*.dll' -File |
        Copy-Item -Destination $selfTestFailureDirectory
    # As for the smoke run, the tail is shown for a run ended at its budget as well as for a wrong result.
    try {
        $selfTestFailureExit = Invoke-RedXeStreamingProcess -FilePath (Join-Path $selfTestFailureDirectory 'RedXe.exe') `
            -Arguments @('--self-test', '--warp') -WorkingDirectory $selfTestFailureDirectory -TimeoutSeconds 120 `
            -LogPath $selfTestFailureLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    }
    catch { $selfTestFailureRun = $_ }
}
finally {
    # Keep the isolated fixture and the separate run logs.
}
if ($selfTestFailureRun -or $selfTestFailureExit -ne 6 -or
    (Get-Content -LiteralPath $selfTestFailureLog -Raw) -notmatch 'Settings initialization or validation failed\. HRESULT 0x8') {
    Get-Content -LiteralPath $selfTestFailureLog -Tail 40
    if ($selfTestFailureRun) { throw $selfTestFailureRun }
    throw "A failed self-test check must name itself in the log and exit with code 6 (it exited $selfTestFailureExit): $selfTestFailureLog"
}
# The log of a failed check also holds the host records that explain it, which the self-test copies to stderr since it
# opens no log directory: a copy with its Settings folder but no Plugins folder maps no plugin module, so a check fails
# with ERROR_MOD_NOT_FOUND (today the configured Logicon service's start), and a module-map-failed Error record names
# a plugin that could not be mapped with that HRESULT.
$unmappedDirectory = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $hostFixtureRoot ([guid]::NewGuid().ToString('N')))
$unmappedLog = Join-Path $evidence.Path "RedXe.self-test-unmapped.log"
[void](New-Item -ItemType Directory -Path $unmappedDirectory -Force)
$unmappedRun = $null
try {
    Copy-Item -LiteralPath $executable -Destination $unmappedDirectory
    Get-ChildItem -LiteralPath (Split-Path -Parent $executable) -Filter '*.dll' -File | Copy-Item -Destination $unmappedDirectory
    Copy-Item -LiteralPath (Join-Path (Split-Path -Parent $executable) 'Settings') -Destination $unmappedDirectory -Recurse
    try {
        $unmappedExit = Invoke-RedXeStreamingProcess -FilePath (Join-Path $unmappedDirectory 'RedXe.exe') `
            -Arguments @('--self-test', '--warp') -WorkingDirectory $unmappedDirectory -TimeoutSeconds 120 `
            -LogPath $unmappedLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    }
    catch { $unmappedRun = $_ }
}
finally {
    # Preserve the isolated fixture and its diagnostics.
}
$unmappedText = if (Test-Path -LiteralPath $unmappedLog) { Get-Content -LiteralPath $unmappedLog -Raw } else { '' }
if ($unmappedRun -or $unmappedExit -ne 6 -or $unmappedText -notmatch 'RedXe --self-test: .+ HRESULT 0x8007007E\.' -or
    $unmappedText -notmatch '"level":"error","plugin":"builtin\.[a-z0-9.-]+","event":"module-map-failed","message":"[^"]*","hr":"0x8007007E"') {
    Get-Content -LiteralPath $unmappedLog -Tail 40 -ErrorAction SilentlyContinue
    if ($unmappedRun) { throw $unmappedRun }
    throw "A self-test that cannot map its plugins must name the failed check and the unmapped plugin in its log, and exit with code 6 (it exited $unmappedExit): $unmappedLog"
}

# The --screenshot pipeline end to end, as documentation captures run it: the request from the command line, the delay
# in the frame loop, the capture worker and its completion message, the window's close, and the exit code (0 with the
# PNG written, 8 without one). A portable settings file keeps the user's own settings and log out of it, and the
# window is a thin fixed bar on the primary display that reserves nothing in the work area and is shown without
# taking the focus. The file carries the retired Zoom services entry as v1.0.102 wrote it, so the run also proves
# Application's startup path for it: the file loads as it is and its log reports the entry once.
Write-Host 'Running end-to-end screenshot capture check...' -ForegroundColor Cyan
$captureRoot = Join-Path $evidence.Path "ScreenshotRun\$([guid]::NewGuid().ToString('N'))"
$captureSettingsText = @'
{
  "version": { "major": 5, "minor": 3 },
  "trayIcon": false,
  "services": {
    "Zoom": { "plugin": "builtin.zoom", "clientId": "sHVWQENoR4qrpuBPgsFsPw", "redirectPort": 48123, "autoConnect": false }
  },
  "pages": [ { "id": "capture", "columns": [ { "plugin": "builtin.rotating-triangle" } ] } ]
}
'@
# One bounded capture run in a folder of its own; returns its exit code, PNG path, and JSONL text.
function Invoke-RedXeCaptureRun([string] $Name, [string[]] $Extra, [string] $CaptureSwitch = '--capture') {
    $runRoot = Join-Path $captureRoot $Name
    $settingsPath = Join-Path $runRoot 'Settings\capture.settings.json'
    [void](New-Item -ItemType Directory -Path (Split-Path -Parent $settingsPath) -Force)
    [IO.File]::WriteAllText($settingsPath, $captureSettingsText, [Text.UTF8Encoding]::new($false))
    $png = Join-Path $runRoot 'capture.png'
    $log = Join-Path $evidence.Path "RedXe.screenshot-$Name.log"
    $arguments = @('--warp', '--settings', $settingsPath, '--dock', 'bottom@primary', '--dock-mode', 'fixed',
        '--dock-reserve', 'off', '--dock-thickness', '32', $CaptureSwitch, $png, '--after', '1250', '--probe=1') + $Extra
    $exit = Invoke-RedXeStreamingProcess -FilePath $executable -Arguments $arguments -WorkingDirectory $repoRoot `
        -TimeoutSeconds 120 -LogPath $log -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    $jsonl = (@(Get-ChildItem -LiteralPath $runRoot -Recurse -Filter '*.jsonl' -File) |
        ForEach-Object { [IO.File]::ReadAllText($_.FullName) }) -join ''
    [pscustomobject]@{ Exit = $exit; Png = $png; Log = $log; Jsonl = $jsonl }
}
try {
    $capture = Invoke-RedXeCaptureRun 'whole' @()
    $probes = @($capture.Jsonl -split '\r?\n' | Where-Object { $_.Contains('"event":"probe"') } |
        ForEach-Object { $_ | ConvertFrom-Json })
    if ($probes.Count -lt 1 -or $probes[0].v -ne 1 -or $probes[0].process.Count -ne 11 -or
        $probes[0].present.Count -ne 11 -or $probes[0].process[1] -le 0 -or
        $capture.Jsonl.Contains('"event":"probe-failed"')) {
        throw "The production --probe must write complete numeric JSON through the logger during an ordinary frame loop: $($capture.Jsonl)"
    }
    $retiredReports = @([regex]::Matches($capture.Jsonl,
            '"level":"warning","plugin":"builtin\.zoom","event":"service-retired-settings-ignored"')).Count
    if ($retiredReports -ne 1 -or $capture.Jsonl.Contains('"event":"settings-fallback-notice"')) {
        throw "The capture run's settings file with the retired Zoom entry must load as it is and log one service-retired-settings-ignored Warning (found $retiredReports): $($capture.Jsonl)"
    }
    if ($capture.Exit -eq 0) {
        if (-not (Test-Path -LiteralPath $capture.Png -PathType Leaf) -or (Get-Item -LiteralPath $capture.Png).Length -eq 0) {
            throw "RedXe.exe --screenshot exited 0 without writing its PNG: $($capture.Log)"
        }
        Write-Host "PASS screenshot capture (exit 0, $((Get-Item -LiteralPath $capture.Png).Length) bytes)"
    }
    elseif ($capture.Exit -eq 8 -and
        $capture.Jsonl -match '"event":"screenshot-failed","message":"[^"]*","hr":"0x(80004001|887A0004|80070057)"') {
        # A host without Windows.Graphics.Capture, without a hardware Direct3D device, or whose compositor refuses the
        # capture item (the GPU-less CI images) ends the request without a PNG, as TestWindowCapture also accepts.
        Write-Host "PASS screenshot pipeline (exit 8: this host cannot capture, $($Matches[1]))" -ForegroundColor Yellow
    }
    else {
        throw "RedXe.exe --screenshot exited $($capture.Exit) instead of 0 with its PNG (or 8 where the host cannot capture): $($capture.Log) $($capture.Jsonl)"
    }
    # A widget ordinal the page does not have ends the request before any capture: exit 8, no PNG, and one
    # screenshot-failed Warning with ERROR_NOT_FOUND.
    $missing = Invoke-RedXeCaptureRun 'missing-widget' @('--widget', '511') '--screenshot'
    if ($missing.Exit -ne 8 -or (Test-Path -LiteralPath $missing.Png) -or
        $missing.Jsonl -notmatch '"level":"warning","event":"screenshot-failed","message":"[^"]*","hr":"0x80070490"') {
        throw "RedXe.exe --screenshot --widget 511 must exit 8 without a PNG and log screenshot-failed with ERROR_NOT_FOUND (it exited $($missing.Exit)): $($missing.Log) $($missing.Jsonl)"
    }
    Write-Host 'PASS screenshot of a missing widget (exit 8)'
}
finally {
    # Preserve screenshots, settings and raw JSONL output on success and failure.
}

# `--help` writes the RedXe/CommandLine.h catalog to a redirected stdout as UTF-8 and exits 0; every switch the catalog
# declares must appear, so a switch added without a catalog entry fails here as well as in SettingsTests. Its title
# carries U+2014, which must reach the log intact: the run goes through Invoke-RedXeLegacyConsoleRun, whose code page
# 437 reads that character's three UTF-8 bytes as three other characters, so only the UTF-8 the run names for stdout
# keeps it. Each run of RedXe.exe below is bounded and logged like every other test process.
Write-Host 'Running command-line help check...' -ForegroundColor Cyan
$helpLog = Join-Path $evidence.Path "RedXe.help.log"
$helpExit = Invoke-RedXeLegacyConsoleRun -FilePath $executable -Arguments @('--help') -LogPath $helpLog
if ($helpExit -ne 0) {
    throw "RedXe.exe --help exited with code $helpExit`: $helpLog"
}
$helpText = Get-Content -LiteralPath $helpLog -Raw -Encoding UTF8
# The first line is the catalog's title, whose wording is the catalog's to change; the U+2014 in it is what this checks.
$helpTitle = ($helpText -split '\r?\n', 2)[0]
if (-not $helpTitle.Contains([string] [char] 0x2014)) {
    throw "RedXe.exe --help did not reach its log as the UTF-8 it writes: its title line lost U+2014: $helpLog"
}
foreach ($switch in @('--help', '--redmonitor', '--settings', '--warp', '--dock', '--dock-mode', '--dock-thickness',
        '--dock-reserve', '--dock-peek', '--capture', '--screenshot', '--page', '--widget', '--after', '--probe', '--self-test',
        '--crash-probe', '--crash-test', '--crash-test-stack-overflow', '--crash-test-worker', '--crash-test-directory', '--redmonitor-probe', 'Exit codes:')) {
    if ($helpText -notmatch [regex]::Escape($switch)) {
        throw "RedXe.exe --help does not mention $switch."
    }
}
$unknownLog = Join-Path $evidence.Path "RedXe.unknown-switch.log"
$unknownExit = Invoke-RedXeStreamingProcess -FilePath $executable -Arguments @('--self-test', '--warp', '--no-such-switch') `
    -WorkingDirectory $repoRoot -TimeoutSeconds 120 -LogPath $unknownLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($unknownExit -ne 2 -or -not ([IO.File]::ReadAllText($unknownLog)).Contains('--no-such-switch', [StringComparison]::Ordinal)) {
    throw "An unknown switch exited with code $unknownExit instead of 2, or its log does not name it: $unknownLog"
}
# An unattended run (--self-test, --screenshot) never waits on a message box: a switch with a missing or invalid value
# exits 2 with its usage on the redirected output before any window exists. Bounded, so a box fails here, never hangs.
# The --dock usage names every monitor selector the dock accepts.
Write-Host 'Running unattended command-line error check...' -ForegroundColor Cyan
$unattendedCase = 0
$unattendedPng = Join-Path $evidence.Path "RedXe.unattended-error.png"
foreach ($case in @(
        @{ Arguments = @('--self-test', '--probe='); Usage = 'Use --probe or --probe=<seconds>, once, with 1 through 3600 whole seconds.' },
        @{ Arguments = @('--self-test', '--probe=0'); Usage = 'Use --probe or --probe=<seconds>, once, with 1 through 3600 whole seconds.' },
        @{ Arguments = @('--self-test', '--probe=3601'); Usage = 'Use --probe or --probe=<seconds>, once, with 1 through 3600 whole seconds.' },
        @{ Arguments = @('--self-test', '--probe', '--probe=5'); Usage = 'Use --probe or --probe=<seconds>, once, with 1 through 3600 whole seconds.' },
        @{ Arguments = @('--self-test', '--warp', '--settings'); Usage = 'Use --settings followed by exactly one settings file path.' },
        @{ Arguments = @('--screenshot', $unattendedPng, '--after', '0'); Usage = '--after takes a delay of 1 through 120000 milliseconds.' },
        @{ Arguments = @('--screenshot', $unattendedPng, '--after', '+1'); Usage = '--after' },
        @{ Arguments = @('--screenshot', $unattendedPng, '--widget', ' 0'); Usage = '--widget' },
        @{ Arguments = @('--capture', $unattendedPng, '--screenshot', $unattendedPng); Usage = 'Use --capture <file.png>' },
        @{ Arguments = @('--crash-probe'); Usage = 'Use --crash-probe <directory>' },
        @{ Arguments = @('--crash-probe', $evidence.Path, '--crash-test'); Usage = 'Use --crash-probe <directory>' },
        @{ Arguments = @("--crash-test-directory=$($evidence.Path)"); Usage = '--crash-probe' },
        @{ Arguments = @('--crash-test', "--crash-test-directory=$($evidence.Path)", "--crash-test-directory=$($evidence.Path)"); Usage = '--crash-probe' },
        @{ Arguments = @('--self-test', '--warp', '--dock', 'top@second'); Usage = '--dock takes none, top, bottom, left, or right, optionally followed by @primary, @secondary, @xeneon, @<n>, or @name:<substring>.' })) {
    $unattendedCase++
    $unattendedLog = Join-Path $evidence.Path "RedXe.unattended-error-$unattendedCase.log"
    $unattendedExit = Invoke-RedXeStreamingProcess -FilePath $executable -Arguments $case.Arguments -WorkingDirectory $repoRoot `
        -TimeoutSeconds 60 -LogPath $unattendedLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    if ($unattendedExit -ne 2 -or -not (Select-String -LiteralPath $unattendedLog -SimpleMatch $case.Usage)) {
        throw "RedXe.exe $($case.Arguments -join ' ') exited with code $unattendedExit without its usage on the redirected output: $unattendedLog"
    }
}
# --redmonitor and --redmonitor-probe end the run alone on the line (Core_RedMonitorIntegration.md): beside another
# switch they exit 2 with their usage; without an installed viewer --redmonitor exits 1 naming where it looked; without
# a listener the probe exits 2 after its 2-second wait. A case that would start an installed viewer or feed a running
# one is skipped and says so. Each run is bounded, so a message box fails the step instead of hanging it.
Write-Host 'Running RedMonitor command-line check...' -ForegroundColor Cyan
$installedViewers = @(
    (Join-Path $env:LOCALAPPDATA 'Programs\RedMonitor\RedMonitor.exe'),
    (Join-Path $env:ProgramFiles 'RedMonitor\RedMonitor.exe')) | Where-Object { Test-Path -LiteralPath $_ }
$runningViewer = $null
$viewerRunning = [Threading.Mutex]::TryOpenExisting('Local\RedSalamanderMonitor_Instance', [ref] $runningViewer)
if ($runningViewer) { $runningViewer.Dispose() }
$monitorCases = @(
    @{ Arguments = @('--redmonitor', '--warp'); Exit = 2; Text = 'Use --redmonitor by itself.' },
    @{ Arguments = @('--redmonitor-probe', '--warp'); Exit = 2; Text = 'Use --redmonitor-probe by itself.' })
if ($installedViewers) {
    $capabilitySkips.Add('--redmonitor without a viewer (RedMonitor installed)')
    Write-Host "SKIP --redmonitor without a viewer: $($installedViewers -join ', ') exists" -ForegroundColor Yellow
}
else {
    $monitorCases += @{ Arguments = @('--redmonitor'); Exit = 1; Text = 'RedMonitor is not installed: no Release RedMonitor.exe in %LocalAppData%\Programs\RedMonitor or %ProgramFiles%\RedMonitor.' }
}
if ($viewerRunning) {
    $capabilitySkips.Add('--redmonitor-probe without a listener (RedMonitor running)')
    Write-Host 'SKIP --redmonitor-probe without a listener: a RedMonitor instance is running' -ForegroundColor Yellow
}
else {
    $monitorCases += @{ Arguments = @('--redmonitor-probe'); Exit = 2; Text = 'RedMonitor probe: no RedMonitor listener within 2 seconds' }
}
$monitorCase = 0
foreach ($case in $monitorCases) {
    $monitorCase++
    $monitorLog = Join-Path $evidence.Path "RedXe.redmonitor-$monitorCase.log"
    $monitorExit = Invoke-RedXeStreamingProcess -FilePath $executable -Arguments $case.Arguments -WorkingDirectory $repoRoot `
        -TimeoutSeconds 60 -LogPath $monitorLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    if ($monitorExit -ne $case.Exit -or ($case.Text -and -not (Select-String -LiteralPath $monitorLog -SimpleMatch $case.Text))) {
        throw "RedXe.exe $($case.Arguments -join ' ') exited with code $monitorExit instead of $($case.Exit), or without its text on the redirected output: $monitorLog"
    }
}

function Invoke-RedXeCrashTest {
    param(
        [Parameter(Mandatory)]
        [string] $CrashArgument,

        [Parameter(Mandatory)]
        [uint32] $ExpectedExceptionCode,

        [Parameter(Mandatory)]
        [string] $Label
    )

    $buildRoot = Assert-CiContainedPath -Root $repoRoot -Path (Join-Path $repoRoot '.build/crash-probe-artifacts')
    $crashTestDirectory = [IO.Path]::GetFullPath(
        (Join-Path $buildRoot (Join-Path 'CrashTests' ([guid]::NewGuid().ToString('N')))))
    $expectedPrefix = $buildRoot.TrimEnd(
        [IO.Path]::DirectorySeparatorChar,
        [IO.Path]::AltDirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    if (-not $crashTestDirectory.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to use a crash-test directory outside the build root: $crashTestDirectory"
    }

    Write-Host "Running isolated $Label crash diagnostics test..." -ForegroundColor Cyan
    [void](New-Item -ItemType Directory -Path $crashTestDirectory -Force)
    try {
        # Bounded and logged like every other test process. The bounding job also keeps Windows Error Reporting's
        # dialog away, so a crash path that stopped handling its exception ends the run instead of holding it.
        $crashLog = Join-Path $evidence.Path "RedXe.crash-test-$Label.log"
        $crashProcessId = 0
        $crashArguments = if ($CrashArgument -eq '--crash-probe') { @($CrashArgument, $crashTestDirectory) }
            else { @($CrashArgument, "--crash-test-directory=$crashTestDirectory") }
        $crashExit = Invoke-RedXeStreamingProcess -FilePath $executable `
            -Arguments $crashArguments -WorkingDirectory $repoRoot `
            -TimeoutSeconds $testTimeoutSeconds -LogPath $crashLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -ProcessId ([ref] $crashProcessId) `
            -OutputLineCallback { param([string] $Line, [bool] $IsError) }
    $expectedExit = if ($CrashArgument -eq '--crash-test-worker') { [BitConverter]::ToInt32([BitConverter]::GetBytes($ExpectedExceptionCode), 0) } else { 127 }
    if ($crashExit -ne $expectedExit) {
        throw "Crash harness returned exit code $crashExit, expected $expectedExit. $crashLog"
    }

    $dumps = @(Get-ChildItem -LiteralPath $crashTestDirectory -Filter '*.dmp' -File)
    if ($dumps.Count -ne 1) {
        throw "Crash harness created $($dumps.Count) minidumps; expected exactly one."
    }

    $dumpBytes = [IO.File]::ReadAllBytes($dumps[0].FullName)
    if ($dumpBytes.Length -lt 4 -or $dumpBytes[0] -ne 0x4D -or $dumpBytes[1] -ne 0x44 -or
        $dumpBytes[2] -ne 0x4D -or $dumpBytes[3] -ne 0x50) {
        throw 'Crash harness output does not have the MDMP minidump signature.'
    }
    if ($dumpBytes.Length -lt 32) {
        throw 'Crash harness output is shorter than a minidump header.'
    }
    $streamCount = [BitConverter]::ToUInt32($dumpBytes, 8)
    $streamDirectoryRva = [BitConverter]::ToUInt32($dumpBytes, 12)
    $streamDirectoryEnd = [uint64]$streamDirectoryRva + ([uint64]$streamCount * 12)
    if ($streamCount -eq 0 -or $streamDirectoryRva -lt 32 -or $streamDirectoryEnd -gt $dumpBytes.LongLength) {
        throw 'Crash harness output has an invalid or empty minidump stream directory.'
    }

    $reports = @(Get-ChildItem -LiteralPath $crashTestDirectory -Filter 'RedXe-*.txt' -File)
    if ($reports.Count -ne 1) {
        throw "Crash harness created $($reports.Count) call-stack reports; expected exactly one."
    }
    $expectedReportPath = [IO.Path]::ChangeExtension($dumps[0].FullName, '.txt')
    if (-not [string]::Equals($reports[0].FullName, $expectedReportPath, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Call-stack report is not beside the minidump with the same basename: $($reports[0].FullName)"
    }
    $reportBytes = [IO.File]::ReadAllBytes($reports[0].FullName)
    if ($reportBytes.Length -lt 2 -or $reportBytes[0] -ne 0xFF -or $reportBytes[1] -ne 0xFE) {
        throw 'Call-stack report is not UTF-16 with a byte-order mark.'
    }
    $reportText = [IO.File]::ReadAllText($reports[0].FullName)
    $exceptionPattern = '(?m)^ExceptionCode=0x{0:X8}\r?$' -f $ExpectedExceptionCode
    if ($reportText -notmatch $exceptionPattern -or
        $reportText -notmatch "(?m)^ProcessId=$crashProcessId\r?$" -or
        $reportText -notmatch '(?m)^ThreadId=[1-9][0-9]*\r?$' -or
        $reportText -notmatch '(?m)^Callstack:\r?$' -or
        $reportText -notmatch '(?m)^00 0x[0-9A-F]{16} ' -or
        $reportText -notmatch '(?m)^FrameCount=([1-9]|[1-5][0-9]|6[0-4])\r?$') {
        throw 'Call-stack report is missing required crash metadata or bounded address frames.'
    }

    $markerPath = Join-Path $crashTestDirectory 'last_crash.txt'
    if (-not (Test-Path -LiteralPath $markerPath -PathType Leaf)) {
        throw 'Crash harness did not create last_crash.txt.'
    }
    $markedDumpPath = [IO.File]::ReadAllText($markerPath).Trim()
    if (-not [string]::Equals([IO.Path]::GetFullPath($markedDumpPath), $dumps[0].FullName, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Crash marker does not identify the generated minidump: $markedDumpPath"
    }
    }
    finally {
        $resolvedCleanupTarget = [IO.Path]::GetFullPath($crashTestDirectory)
        if (-not $resolvedCleanupTarget.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove a crash-test directory outside the build root: $resolvedCleanupTarget"
        }
        if (Test-Path -LiteralPath $resolvedCleanupTarget) {
            # Keep the validated dump, report and marker locally outside runner artifact uploads.
        }
    }
}

$invalidOverrideLog = Join-Path $evidence.Path "RedXe.crash-test-invalid-directory.log"
$invalidOverrideExit = Invoke-RedXeStreamingProcess -FilePath $executable `
    -Arguments @('--crash-test', '--crash-test-directory=relative-path-is-invalid') -WorkingDirectory $repoRoot `
    -TimeoutSeconds 120 -LogPath $invalidOverrideLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($invalidOverrideExit -ne 2) {
    throw "Invalid crash-directory override returned exit code $invalidOverrideExit; expected 2: $invalidOverrideLog"
}

$missingOverrideLog = Join-Path $evidence.Path 'RedXe.crash-test-missing-directory.log'
$missingOverrideExit = Invoke-RedXeStreamingProcess -FilePath $executable -Arguments @('--crash-test') -WorkingDirectory $repoRoot -TimeoutSeconds 120 `
    -LogPath $missingOverrideLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($missingOverrideExit -ne 2) {
    throw "Crash probe without an isolated directory returned $missingOverrideExit."
}

Invoke-RedXeCrashTest -CrashArgument '--crash-test' -ExpectedExceptionCode 0xE000CAFEl `
    -Label 'legacy-fatal-process'
Invoke-RedXeCrashTest -CrashArgument '--crash-probe' -ExpectedExceptionCode 0xE000CAFEl `
    -Label 'fatal-process'
Invoke-RedXeCrashTest -CrashArgument '--crash-test-stack-overflow' -ExpectedExceptionCode 0xC00000FDl `
    -Label 'stack-overflow'
Invoke-RedXeCrashTest -CrashArgument '--crash-test-worker' -ExpectedExceptionCode 0xE000CAFEl `
    -Label 'worker-fatal-process'

$storeDirectory = Join-Path $evidence.Path ('crash-store-'+[guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($storeDirectory)
$storeLog = Join-Path $evidence.Path 'RedXe.crash-report-store.log'
$storeTest = Join-Path (Split-Path -Parent $executable) 'HostPluginTests.exe'
$storeExit = Invoke-RedXeStreamingProcess -FilePath $storeTest -Arguments @('--crash-report-store',$storeDirectory) -WorkingDirectory $repoRoot `
    -TimeoutSeconds 120 -LogPath $storeLog -StandardOutputEncoding $utf8 -StandardErrorEncoding $utf8 -OutputLineCallback { param([string] $Line, [bool] $IsError) }
if ($storeExit -ne 0) {
    throw "Crash report retention and restart checks failed: $storeLog"
}
Write-Host 'Owned crash report retention and single restart notice passed.'

}
$resultReceipt = [ordered]@{
    schemaVersion=1; platform=$Platform; configuration=$Configuration; passed=$true
    countUnit='suite'; discovered=@($Suites); executed=@($Suites); filtered=$false
}
$receiptName = 'normal-suites.json'
if ($localSdkMode) {
    Close-CiLocalSdkApplicationRuntimeInput $runtimeInput
    $receiptName = 'local-sdk-runtime.json'
    $resultReceipt.role = 'LocalUnpinnedApplicationRuntimeResult'
    $resultReceipt.recipe = 'LocalUnpinnedReleaseSdk'
    $resultReceipt.buildReceipt = $LocalSdkBuildReceipt
    $resultReceipt.buildReceiptSha256 = $LocalSdkBuildSha256
    $resultReceipt.sourceBytes = $runtimeInput.Build.sourceBytes
    $resultReceipt.engineInputs = $runtimeInput.Build.engineInputs
    $resultReceipt.dependency = $runtimeInput.Build.dependency
    $resultReceipt.runtimeBytesDigest = $runtimeInput.Build.runtimeBytes.digest
    $resultReceipt.testsExecuted = $true
    $resultReceipt.repositoryQualified = $false
    $resultReceipt.productionQualified = $false
}
Publish-TestRunEvidenceReceipt -Run $evidence -Name $receiptName -Receipt $resultReceipt
$runPassed = $true
} finally {
    # The record is completed before any verdict is printed. After a failed run a record that cannot be completed is only
    # warned about: an exception thrown from a finally block would replace the failure in flight, which must stay the
    # error the run ends with. After a passed run the completion error fails the run.
    try { Complete-TestRunEvidence -Run $evidence -Passed $runPassed }
    catch {
        if ($runPassed) { throw }
        Write-Warning "Run evidence at $($evidence.Directory) was not completed: $($_.Exception.Message)"
    }
}
Write-Host "All $($Suites.Count) requested scopes passed." -ForegroundColor Green
if ($localSdkMode) { Write-Host 'LOCAL_UNPINNED_RUNTIME: ordinary local/main, repository and production gates remain NOT_EVALUATED.' }
exit 0
} catch {
    $runtimeFailure = $_
    throw
} finally {
    try {
        if ($null -ne $runtimeInput -and -not $runtimeInput.Closed) {
            try { Close-CiLocalSdkApplicationRuntimeInput $runtimeInput }
            catch {
                if ($null -eq $runtimeFailure) { throw }
                Write-Warning ('Local SDK runtime close also failed: ' + $_.Exception.Message)
            }
        }
    } finally {
        Exit-ScopedProfileLease $profileLease
    }
}
