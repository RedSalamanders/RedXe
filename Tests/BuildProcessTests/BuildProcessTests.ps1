[CmdletBinding()]
param()

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$modulePath = Join-Path $repoRoot 'Build\BuildOutputProcess.psm1'
$presentationModulePath = Join-Path $repoRoot 'Build\BuildPresentation.psm1'
$streamingModulePath = Join-Path $repoRoot 'Build\StreamingProcess.psm1'
Import-Module $modulePath -Force -ErrorAction Stop
Import-Module $presentationModulePath -Force -ErrorAction Stop
# The zero-warning gate's grammar, which the presentation summary must match.
Import-Module (Join-Path $repoRoot 'Build\BuildConsole.psm1') -ErrorAction Stop
$streamingModule = Import-Module $streamingModulePath -Force -ErrorAction Stop -PassThru

$buildRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot '.build'))
$testParent = [IO.Path]::GetFullPath((Join-Path $buildRoot 'BuildProcessTests'))
$testRoot = [IO.Path]::GetFullPath((Join-Path $testParent ([guid]::NewGuid().ToString('N'))))
$expectedPrefix = $testParent.TrimEnd(
    [IO.Path]::DirectorySeparatorChar,
    [IO.Path]::AltDirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
if (-not $testRoot.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to create a build-process test directory outside '$testParent': $testRoot"
}

$targetProcess = $null
$foreignProcess = $null
try {
    $targetDirectory = Join-Path $testRoot 'Target'
    $foreignDirectory = Join-Path $testRoot 'Foreign'
    [void](New-Item -ItemType Directory -Path $targetDirectory -Force)
    [void](New-Item -ItemType Directory -Path $foreignDirectory -Force)

    $targetExecutable = Join-Path $targetDirectory 'RedXe.exe'
    $foreignExecutable = Join-Path $foreignDirectory 'RedXe.exe'
    Copy-Item -LiteralPath $env:ComSpec -Destination $targetExecutable
    Copy-Item -LiteralPath $env:ComSpec -Destination $foreignExecutable

    $arguments = @('/d', '/c', 'ping.exe -n 30 127.0.0.1 > nul')
    $targetProcess = Start-Process -FilePath $targetExecutable -ArgumentList $arguments -WindowStyle Hidden -PassThru
    $foreignProcess = Start-Process -FilePath $foreignExecutable -ArgumentList $arguments -WindowStyle Hidden -PassThru

    $deadline = [DateTime]::UtcNow.AddSeconds(5)
    do {
        $visible = @(Get-CimInstance Win32_Process -Filter "Name='RedXe.exe'" -ErrorAction Stop)
        $visibleIds = @($visible | ForEach-Object { [uint32] $_.ProcessId })
        if ($visibleIds -contains [uint32] $targetProcess.Id -and
            $visibleIds -contains [uint32] $foreignProcess.Id) {
            break
        }
        Start-Sleep -Milliseconds 50
    } while ([DateTime]::UtcNow -lt $deadline)

    if ($visibleIds -notcontains [uint32] $targetProcess.Id -or
        $visibleIds -notcontains [uint32] $foreignProcess.Id) {
        throw 'The build-process fixture executables did not become observable through Win32_Process.'
    }

    $errorMessage = $null
    try {
        Assert-BuildOutputProcessNotRunning `
            -ProcessName 'RedXe.exe' `
            -ExpectedExecutablePath $targetExecutable
    }
    catch {
        $errorMessage = $_.Exception.Message
    }
    if (-not $errorMessage) {
        throw 'The exact target-output fixture process did not block the build preflight.'
    }
    if ($errorMessage -notmatch [regex]::Escape("PID=$($targetProcess.Id)")) {
        throw "The build preflight diagnostic omitted the exact target PID: $errorMessage"
    }
    if ($errorMessage -notmatch [regex]::Escape([IO.Path]::GetFullPath($targetExecutable))) {
        throw "The build preflight diagnostic omitted the exact target path: $errorMessage"
    }
    if ($errorMessage -match [regex]::Escape("PID=$($foreignProcess.Id)")) {
        throw "The build preflight diagnostic incorrectly included the foreign PID: $errorMessage"
    }
    if ($errorMessage -notmatch "CommandLine='" -or
        $errorMessage -notmatch 'was not terminated because it is not proven to belong') {
        throw "The build preflight diagnostic did not explain the preserved process: $errorMessage"
    }
    if (-not (Get-Process -Id $targetProcess.Id -ErrorAction SilentlyContinue)) {
        throw 'The exact target-output fixture process was incorrectly stopped.'
    }
    if (-not (Get-Process -Id $foreignProcess.Id -ErrorAction SilentlyContinue)) {
        throw 'The foreign same-name fixture process was incorrectly stopped.'
    }
}
finally {
    foreach ($ownedProcess in @($targetProcess, $foreignProcess)) {
        if ($ownedProcess -and (Get-Process -Id $ownedProcess.Id -ErrorAction SilentlyContinue)) {
            Stop-Process -Id $ownedProcess.Id -Force -ErrorAction SilentlyContinue
            Wait-Process -Id $ownedProcess.Id -Timeout 5 -ErrorAction SilentlyContinue
        }
    }

    $resolvedCleanupTarget = [IO.Path]::GetFullPath($testRoot)
    if (-not $resolvedCleanupTarget.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to remove a build-process test directory outside '$testParent': $resolvedCleanupTarget"
    }
    for ($attempt = 0; $attempt -lt 20 -and (Test-Path -LiteralPath $resolvedCleanupTarget); ++$attempt) {
        try {
            Remove-Item -LiteralPath $resolvedCleanupTarget -Recurse -Force -ErrorAction Stop
        }
        catch {
            if ($attempt -eq 19) {
                throw
            }
            Start-Sleep -Milliseconds 100
        }
    }
}

Write-Host 'Build-output process preflight tests passed.' -ForegroundColor Green

$presentationTestRoot = [IO.Path]::GetFullPath((Join-Path $testParent ([guid]::NewGuid().ToString('N'))))
if (-not $presentationTestRoot.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to create a build-presentation test directory outside '$testParent': $presentationTestRoot"
}

# The processes of a fixture run: a cmd.exe whose command line carries one of the markers, and every descendant of one
# (ping.exe carries none). With -WaitSeconds the scan is repeated until they are gone, for a termination nothing waited on.
function Get-FixtureSurvivors {
    param(
        [Parameter(Mandatory)]
        [string[]] $Markers,

        [int] $WaitSeconds = 0
    )

    $scanClock = [Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        $candidates = @(Get-CimInstance Win32_Process -Filter "Name='cmd.exe' OR Name='ping.exe'" -ErrorAction Stop)
        $runProcessIds = [Collections.Generic.HashSet[uint32]]::new()
        foreach ($candidate in $candidates) {
            foreach ($marker in $Markers) {
                if ($candidate.CommandLine -and $candidate.CommandLine.Contains($marker)) {
                    [void] $runProcessIds.Add($candidate.ProcessId)
                }
            }
        }
        do {
            $foundDescendant = $false
            foreach ($candidate in $candidates) {
                if ($runProcessIds.Contains($candidate.ParentProcessId) -and $runProcessIds.Add($candidate.ProcessId)) {
                    $foundDescendant = $true
                }
            }
        } while ($foundDescendant)
        $survivors = @($candidates | Where-Object { $runProcessIds.Contains($_.ProcessId) })
        if ($survivors.Count -eq 0 -or $scanClock.Elapsed.TotalSeconds -ge $WaitSeconds) {
            return $survivors
        }
        Start-Sleep -Milliseconds 200
    }
}

try {
    [void](New-Item -ItemType Directory -Path $presentationTestRoot -Force)

    $bannerText = @(& { Write-RedXeBuildBanner -UseColor $false } 6>&1 | ForEach-Object { $_.ToString() }) -join "`n"
    $fullBlock = [char]0x2588
    $boxTopLeft = [char]0x2554
    $blockCount = @($bannerText.ToCharArray() | Where-Object { $_ -eq $fullBlock }).Count
    if ($blockCount -lt 50 -or
        $bannerText.IndexOf($boxTopLeft) -lt 0 -or
        $bannerText -notmatch 'XENEON EDGE // BUILD SIGNAL LOCKED') {
        throw "The RedXe banner lost its framed product mark or build-signal signature: $bannerText"
    }

    $redirectedInteractive = Test-RedXeInteractiveTerminal `
        -IsOutputRedirected $true `
        -IsErrorRedirected $true `
        -HasRawUi $true `
        -CanReadWindowTitle $true `
        -Environment @{ CI = 'true' }
    if ($redirectedInteractive) {
        throw 'A CI-style redirected host was incorrectly treated as an interactive terminal.'
    }

    $planLogPath = Join-Path $presentationTestRoot 'direct-msbuild.log'
    $codexPlan = Get-RedXeBuildInvocationPlan `
        -UseInteractiveTerminal $true `
        -LogPath $planLogPath `
        -Environment @{ CODEX_SHELL = '1' }
    if ($codexPlan.UseDirectConsole -or @($codexPlan.AdditionalArguments).Count -ne 0) {
        throw 'Codex must use replay streaming without adding the MSBuild file logger.'
    }

    $windowsTerminalPlan = Get-RedXeBuildInvocationPlan `
        -UseInteractiveTerminal $true `
        -LogPath $planLogPath `
        -Environment @{ WT_SESSION = '1' }
    if ($windowsTerminalPlan.UseDirectConsole) {
        throw 'Windows Terminal must use replay streaming so captured progress remains visible.'
    }

    $plainConsolePlan = Get-RedXeBuildInvocationPlan `
        -UseInteractiveTerminal $true `
        -LogPath $planLogPath `
        -Environment @{ PLAIN_CONSOLE = '1' }
    $expectedLoggerArgument = "/flp:Verbosity=minimal;LogFile=$([IO.Path]::GetFullPath($planLogPath));Encoding=UTF-8;Summary"
    if (-not $plainConsolePlan.UseDirectConsole -or
        @($plainConsolePlan.AdditionalArguments).Count -ne 2 -or
        $plainConsolePlan.AdditionalArguments[0] -ne '/fl' -or
        $plainConsolePlan.AdditionalArguments[1] -ne $expectedLoggerArgument) {
        throw 'A plain interactive console must retain direct MSBuild output plus the UTF-8 file logger.'
    }

    $colorCases = @(
        @{ Line = 'MSBUILD : error MSB1009: Project file does not exist.'; IsError = $false; Expected = 'Red' },
        @{ Line = 'file.cpp(10,5): warning C4100: unreferenced parameter'; IsError = $false; Expected = 'Yellow' },
        @{ Line = 'tool wrote to stderr'; IsError = $true; Expected = 'Red' },
        @{ Line = '  RedXe.vcxproj -> Z:\src\RedXe\.build\x64\Debug\RedXe.exe'; IsError = $false; Expected = 'Green' },
        @{ Line = 'Build succeeded.'; IsError = $false; Expected = 'Green' },
        @{ Line = '  Renderer.cpp'; IsError = $false; Expected = $null }
    )
    foreach ($case in $colorCases) {
        $actual = Get-RedXeBuildLineForegroundColor -Line $case.Line -IsError $case.IsError
        if ($actual -ne $case.Expected) {
            throw "Unexpected color '$actual' for '$($case.Line)'; expected '$($case.Expected)'."
        }
    }

    $dxUiAdvisoryColorCases = @(
        @{ Notice = 'DxUi main b129956d01b7 has no successful completed validation; keep pinned 13788e95f1c9.'; Expected = 'Red' },
        @{ Notice = 'DxUi update available: pinned 13788e95f1c9, available b129956d01b7.'; Expected = 'Yellow' },
        @{ Notice = 'DxUi update check unavailable: GitHub API rate limit exceeded.'; Expected = 'DarkYellow' },
        @{ Notice = ''; Expected = $null }
    )
    foreach ($case in $dxUiAdvisoryColorCases) {
        $actual = Get-RedXeDxUiUpdateNoticeForegroundColor -Notice $case.Notice
        if ($actual -ne $case.Expected) {
            throw "Unexpected DxUi advisory color '$actual' for '$($case.Notice)'; expected '$($case.Expected)'."
        }
    }

    $formattedDxUiAdvisory = Format-RedXeDxUiUpdateNotice -Notice (
        'DxUi update available: pinned 13788e95f1c9, available b129956d01b7. ' +
        'https://github.com/RedSalamanders/DxUi/compare/test . Update Z:\fixture\Dependencies\DxUi.lock.json ' +
        'on a branch and run the product regressions.')
    if ($formattedDxUiAdvisory -notmatch [regex]::Escape("`nTo upgrade and run local validation: .\Update-DxUi.ps1") -or
        $formattedDxUiAdvisory -notmatch [regex]::Escape('To upgrade only after equivalent product validation passed elsewhere: .\Update-DxUi.ps1 -UpdateOnly')) {
        throw "DxUi update advisory omitted a RedXe upgrade instruction: $formattedDxUiAdvisory"
    }

    $diagnosticLogPath = Join-Path $presentationTestRoot 'diagnostics.log'
    @'
Z:\src\RedXe\Renderer.cpp(10,5): warning C4100: unreferenced parameter [Z:\src\RedXe\RedXe\RedXe.vcxproj]
MSBUILD : error MSB1009: Project file does not exist.
link : fatal error LNK1120: 1 unresolved externals
  0 Warning(s)
  0 Error(s)
'@ | Set-Content -LiteralPath $diagnosticLogPath -Encoding UTF8
    $diagnosticSummary = Get-RedXeBuildDiagnosticSummary -LogPath $diagnosticLogPath
    if ($diagnosticSummary.WarningCount -ne 1 -or $diagnosticSummary.ErrorCount -ne 2) {
        throw ("Diagnostic summary mismatch: expected 1 warning and 2 errors; got {0} and {1}." -f `
            $diagnosticSummary.WarningCount, $diagnosticSummary.ErrorCount)
    }

    # The summary counts what the zero-warning gate counts, a warning without a code included, so it never prints a green
    # "0 warning(s)" for a log the gate then refuses.
    $codelessLogPath = Join-Path $presentationTestRoot 'codeless.log'
    @'
Z:\src\RedXe\Directory.Build.targets(12,5): warning : a target warning without a code [Z:\src\RedXe\Plugins\Weather\Weather.vcxproj]
Z:\src\RedXe\Plugins\Launcher\Launcher.cpp(10,5): warning C4100: unreferenced parameter [Z:\src\RedXe\Plugins\Launcher\Launcher.vcxproj]
  RedXe.vcxproj -> Z:\src\RedXe\.build\x64\Debug\RedXe.exe
'@ | Set-Content -LiteralPath $codelessLogPath -Encoding UTF8
    $codelessSummary = Get-RedXeBuildDiagnosticSummary -LogPath $codelessLogPath
    $gateCounts = Get-NativeBuildDiagnostics -LogPath $codelessLogPath
    if ($codelessSummary.WarningCount -ne 2 -or $gateCounts.WarningCount -ne 2 -or $codelessSummary.ErrorCount -ne 0) {
        throw "The summary and the gate must both count the codeless warning: summary $($codelessSummary.WarningCount), gate $($gateCounts.WarningCount)."
    }
    # A refused build forgets the incremental state of exactly the projects its diagnostics name, so the next build compiles
    # them again and warns again instead of skipping the files that warned.
    $intermediate = Join-Path $presentationTestRoot 'Intermediate'
    foreach ($project in @('Weather', 'Launcher', 'RedXe')) {
        $tracking = Join-Path $intermediate "$project\$project.tlog"
        [void](New-Item -ItemType Directory -Path $tracking -Force)
        Set-Content -LiteralPath (Join-Path $tracking 'CL.read.1.tlog') -Value 'tracked'
        Set-Content -LiteralPath (Join-Path $tracking 'link.write.1.tlog') -Value 'tracked'
    }
    $resetProjects = @(Reset-RedXeWarnedProjectTracking -LogPath $codelessLogPath -IntermediateRoot $intermediate)
    if (($resetProjects -join ',') -cne 'Launcher,Weather' -or
        @(Get-ChildItem -LiteralPath (Join-Path $intermediate 'Weather'), (Join-Path $intermediate 'Launcher') -Recurse -Filter '*.tlog' -File).Count -ne 0 -or
        @(Get-ChildItem -LiteralPath (Join-Path $intermediate 'RedXe') -Recurse -Filter '*.tlog' -File).Count -ne 2) {
        throw "A refused build must reset the tracking logs of Launcher and Weather only; reset: $($resetProjects -join ', ')."
    }
    # Build results and isolated analyzer cleanup each have a diagnostic gate. A refused build also resets
    # the affected incremental state before rethrowing, and the result writer checks the build log again.
    $buildTokens = $null
    $buildParseErrors = $null
    $buildAst = [Management.Automation.Language.Parser]::ParseFile((Join-Path $repoRoot 'build.ps1'), [ref] $buildTokens, [ref] $buildParseErrors)
    $isCommand = { param([Management.Automation.Language.Ast] $Node, [string] $Name) $Node -is [Management.Automation.Language.CommandAst] -and $Node.GetCommandName() -eq $Name }
    $assertions = @($buildAst.FindAll({ param($node) & $isCommand $node 'Assert-NativeBuildDiagnostics' }, $true))
    $usesLog = {
        param([Management.Automation.Language.CommandAst] $Command, [string] $Variable)
        $elements = $Command.CommandElements
        $elements.Count -eq 3 -and $elements[1] -is [Management.Automation.Language.CommandParameterAst] -and
            $elements[1].ParameterName -eq 'LogPath' -and $elements[2] -is [Management.Automation.Language.VariableExpressionAst] -and
            $elements[2].VariablePath.UserPath -eq $Variable
    }
    $buildAssertions = @($assertions | Where-Object { & $usesLog $_ 'logPath' })
    $analysisCleanAssertions = @($assertions | Where-Object { & $usesLog $_ 'analysisCleanLog' })
    $gate = if ($buildAssertions.Count -eq 1) { $buildAssertions[0].Parent } else { $null }
    while($gate -and $gate -isnot [Management.Automation.Language.TryStatementAst]){$gate=$gate.Parent}
    # Inspect the assertion's immediate error boundary, not every enclosing SDK/host
    # boundary which also contains that assertion recursively.
    $gateCatch = if ($gate -and $gate.CatchClauses.Count -eq 1) { $gate.CatchClauses[0].Body } else { $null }
    if ($buildParseErrors.Count -ne 0 -or $null -eq $gateCatch -or
        @($gateCatch.FindAll({ param($inner) & $isCommand $inner 'Reset-RedXeWarnedProjectTracking' }, $true)).Count -ne 1 -or
        @($gateCatch.FindAll({ param($inner) $inner -is [Management.Automation.Language.ThrowStatementAst] }, $true)).Count -ne 1 -or
        @($buildAst.FindAll({ param($node) & $isCommand $node 'Write-NativeBuildResult' }, $true)).Count -ne 1) {
        throw 'build.ps1 must gate on Assert-NativeBuildDiagnostics, reset the warned projects and rethrow, and print its result through Write-NativeBuildResult.'
    }
    $cleanGate = if ($analysisCleanAssertions.Count -eq 1) { $analysisCleanAssertions[0].Parent } else { $null }
    while ($cleanGate -and $cleanGate -isnot [Management.Automation.Language.IfStatementAst]) { $cleanGate = $cleanGate.Parent }
    if ($null -eq $cleanGate -or $cleanGate.Clauses[0].Item1.Extent.Text -cne '$Analyze') {
        throw 'build.ps1 must check the isolated cleanup log in the Analyze branch.'
    }

    # The emitter reports the arguments after its own path as the C runtime parsed the command line, which is how a
    # native test executable receives them; PowerShell's binding of -File arguments reads a leading dash or a colon its
    # own way. Each goes back as Base64 of its UTF-16 text, which no code page can change.
    $emitterPath = Join-Path $presentationTestRoot 'Emit Build Output.ps1'
    @'
$commandLine = [Environment]::GetCommandLineArgs()
$received = @($commandLine | Select-Object -Skip ([Array]::IndexOf($commandLine, '-File') + 2))
Write-Output "stdout:$($received[0])"
Write-Output ('stdout:caf' + [char] 0xE9)
[Console]::Error.WriteLine("stderr:$($received[0])")
foreach ($argument in $received) {
    Write-Output ('argv:' + [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($argument)))
}
Write-Output "pid:$PID"
exit 17
'@ | Set-Content -LiteralPath $emitterPath -Encoding UTF8
    $powershellPath = (Get-Process -Id $PID -ErrorAction Stop).Path
    # Every run of test.ps1 and of the package smoke, and build.ps1's replayed MSBuild run, starts through one of the
    # two paths, and both build the command line with one quoter. The child must receive each argument unchanged: every
    # shape those runs pass (switches, a switch and its value, a path with spaces, a name=path pair, an MSBuild property
    # with a space) and every shape a quoting mistake breaks (an empty argument, a tab, quotes, backslashes before a
    # quote and at the end of a quoted argument, text beyond ASCII).
    $quotingCases = @(
        'argument with spaces', '--self-test', '--warp', '--watchdog-fixture', '500',
        '--screenshot', (Join-Path $presentationTestRoot 'unattended error.png'), '--after', '0',
        "--crash-test-directory=$(Join-Path $presentationTestRoot 'Crash Tests')", '/p:Configuration=ASan Debug',
        '', 'quote"inside', 'trailing\', 'x\\"y', 'both "a b"', "tab`tx", 'C:\folder with spaces\', "path-$([char] 0x141)")
    # A run without arguments, as every suite run of a test executable is, gives the child none, not one empty argument.
    foreach ($noArguments in @(@{}, @{ Arguments = @() }, @{ Arguments = $null })) {
        $commandLineTail = & $streamingModule { param([hashtable] $Splat) ConvertTo-RedXeProcessCommandLine @Splat } $noArguments
        if ($commandLineTail -cne '') {
            throw "A run without arguments would pass the command-line tail '$commandLineTail'."
        }
    }
    # An unbounded run uses Process.Start and a bounded one the job's own start, so both must hand the child its
    # arguments unchanged, keep stream identity, propagate the exit code, report the child's process identifier, and
    # decode the same bytes into the same text.
    $decodedOutput = @{}
    foreach ($streamBudget in @(0, 120)) {
        $streamLogPath = Join-Path $presentationTestRoot "streamed-$streamBudget.log"
        $receivedLines = [Collections.Generic.List[psobject]]::new()
        $streamProcessId = 0
        $streamExitCode = Invoke-RedXeStreamingProcess `
            -FilePath $powershellPath `
            -Arguments (@('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $emitterPath) + $quotingCases) `
            -WorkingDirectory $presentationTestRoot `
            -LogPath $streamLogPath `
            -TimeoutSeconds $streamBudget `
            -ProcessId ([ref] $streamProcessId) `
            -OutputLineCallback {
            param([string] $Line, [bool] $IsError)
            [void] $receivedLines.Add([pscustomobject]@{ Line = $Line; IsError = $IsError })
        }

        if ($streamExitCode -ne 17 -or $LASTEXITCODE -ne 17) {
            throw "Streaming with a $streamBudget s budget did not propagate the child exit code; expected 17, got $streamExitCode."
        }
        if ($streamProcessId -le 0 -or -not ($receivedLines | Where-Object { $_.Line -eq "pid:$streamProcessId" })) {
            throw "Streaming with a $streamBudget s budget did not report the child's process identifier (got $streamProcessId): $($receivedLines | Out-String)"
        }
        $receivedArguments = @($receivedLines | Where-Object { $_.Line.StartsWith('argv:') -and -not $_.IsError } |
            ForEach-Object { [Text.Encoding]::Unicode.GetString([Convert]::FromBase64String($_.Line.Substring(5))) })
        $argumentsDiffer = $receivedArguments.Count -ne $quotingCases.Count
        for ($index = 0; -not $argumentsDiffer -and $index -lt $quotingCases.Count; ++$index) {
            $argumentsDiffer = $receivedArguments[$index] -cne $quotingCases[$index]
        }
        if ($argumentsDiffer) {
            throw "Streaming with a $streamBudget s budget did not hand the child its arguments unchanged: [$($receivedArguments -join '] [')] instead of [$($quotingCases -join '] [')]."
        }
        $stdoutRecord = $receivedLines | Where-Object { $_.Line -eq 'stdout:argument with spaces' -and -not $_.IsError }
        $stderrRecord = $receivedLines | Where-Object { $_.Line -eq 'stderr:argument with spaces' -and $_.IsError }
        if (-not $stdoutRecord -or -not $stderrRecord) {
            throw "Streaming with a $streamBudget s budget did not preserve stream identity: $($receivedLines | Out-String)"
        }
        $streamLogText = Get-Content -LiteralPath $streamLogPath -Raw
        if ($streamLogText -notmatch 'stdout:argument with spaces' -or
            $streamLogText -notmatch 'stderr:argument with spaces' -or
            $streamLogText.Contains([char] 0x1b)) {
            throw "The captured streaming log with a $streamBudget s budget omitted output or contained terminal control sequences."
        }
        # Each run has its own process identifier, so that line is left out of the comparison.
        $decodedOutput[$streamBudget] = @($receivedLines | Where-Object { -not $_.Line.StartsWith('pid:') } |
            ForEach-Object { '{0}|{1}' -f [int] $_.IsError, $_.Line } | Sort-Object) -join "`n"
    }
    if ($decodedOutput[0] -cne $decodedOutput[120]) {
        throw "A bounded run decoded the child's output differently from Process.Start: '$($decodedOutput[120])' instead of '$($decodedOutput[0])'."
    }

    # Transport the shared compiler namespace without changing the caller or introducing a wrapper PID.
    Import-Module (Join-Path $repoRoot '.ci-engine/Tools/Modules/Ci.Policy.psm1')
    $environmentEmitter = Join-Path $presentationTestRoot 'Emit Child Environment.ps1'
    @'
$descendantEndpoint = & (Join-Path $PSHOME 'pwsh.exe') -NoProfile -Command '$env:_MSPDBSRV_ENDPOINT_'
Write-Output (ConvertTo-Json -Compress @{pid=$PID;endpoint=$env:_MSPDBSRV_ENDPOINT_;descendantEndpoint=$descendantEndpoint;literalBase64=[Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($env:REDXE_CHILD_LITERAL));removed=$env:REDXE_CHILD_REMOVED;inherited=$env:SystemRoot})
'@ | Set-Content -LiteralPath $environmentEmitter -Encoding utf8
    $savedEndpoint = $env:_MSPDBSRV_ENDPOINT_
    $savedRemoved = $env:REDXE_CHILD_REMOVED
    $savedLiteral = $env:REDXE_CHILD_LITERAL
    $endpoints = [Collections.Generic.List[string]]::new()
    try {
        $env:_MSPDBSRV_ENDPOINT_ = 'parent-must-remain'
        $env:REDXE_CHILD_REMOVED = 'parent-remains'
        $env:REDXE_CHILD_LITERAL = 'parent-literal'
        foreach ($budget in @(0, 120)) {
            $nativeStart = [Diagnostics.ProcessStartInfo]::new()
            $nativeStart.FileName = $powershellPath
            $nativeStart.UseShellExecute = $false
            $endpoint = Set-CiNativeProcessEnvironment -ProcessStartInfo $nativeStart
            $endpoints.Add($endpoint)
            $literal = "Unicode-$([char] 0x141);equals=a=b;quote=`";line`nend"
            $environmentLog = Join-Path $presentationTestRoot "environment-$budget.log"
            $childId = 0
            $exit = Invoke-RedXeStreamingProcess -FilePath $powershellPath -Arguments @('-NoProfile','-File',$environmentEmitter) `
                -WorkingDirectory $presentationTestRoot -LogPath $environmentLog -TimeoutSeconds $budget -ProcessId ([ref] $childId) `
                -StandardOutputEncoding ([Text.UTF8Encoding]::new($false)) -EnvironmentOverrides @{
                    _MSPDBSRV_ENDPOINT_=$endpoint;REDXE_CHILD_LITERAL=$literal;REDXE_CHILD_REMOVED=$null
                }
            $observed = Get-Content -LiteralPath $environmentLog -Raw | ConvertFrom-Json
            if ($exit -ne 0 -or $observed.pid -ne $childId -or $observed.endpoint -cne $endpoint -or
                $observed.descendantEndpoint -cne $endpoint -or
                $observed.literalBase64 -cne [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($literal)) -or
                $observed.removed -or $observed.inherited -cne $env:SystemRoot -or
                $env:_MSPDBSRV_ENDPOINT_ -cne 'parent-must-remain' -or $env:REDXE_CHILD_REMOVED -cne 'parent-remains' -or
                $env:REDXE_CHILD_LITERAL -cne 'parent-literal') {
                throw "Child environment transport changed identity, values or caller state for budget $budget."
            }
        }
        if ($endpoints[0] -ceq $endpoints[1]) { throw 'Separate native launches reused a compiler metadata namespace.' }
        foreach ($invalid in @(@{ 'bad=name'='value' }, @{ safe=("bad"+[char]0+"value") })) {
            $refused = $false
            try {
                $null = Invoke-RedXeStreamingProcess -FilePath $powershellPath -Arguments @('-NoProfile','-File',$environmentEmitter) `
                    -LogPath (Join-Path $presentationTestRoot 'invalid-environment.log') -TimeoutSeconds 120 -EnvironmentOverrides $invalid
            } catch [System.Management.Automation.RuntimeException] {
                if ($_.Exception.Message -notmatch 'Child environment overrides require') { throw }
                $refused = $true
            }
            if (-not $refused) { throw 'Invalid environment override reached process creation.' }
        }
    } finally {
        $env:_MSPDBSRV_ENDPOINT_ = $savedEndpoint
        $env:REDXE_CHILD_REMOVED = $savedRemoved
        $env:REDXE_CHILD_LITERAL = $savedLiteral
    }

    # -StandardOutputEncoding and -StandardErrorEncoding each decode their own stream alone with the encoding a caller
    # names, on both paths: RedXe's processes write both as UTF-8 (Common/FailureReports.h on stderr, RedXe.exe's
    # command-line text on stdout). A stream without one keeps the console output code page. The runs take place in a
    # background job, whose hidden console is its own, under code page 437, which has no U+0141 and reads its UTF-8
    # bytes (C5 81) as U+253C U+00FC. A console another process shares is never changed.
    [IO.File]::WriteAllBytes((Join-Path $presentationTestRoot 'report.txt'),
        [Text.Encoding]::UTF8.GetBytes("report:$([char] 0x141)`r`n"))
    @'
@echo off
type "%~dp0report.txt"
type "%~dp0report.txt" 1>&2
'@ | Set-Content -LiteralPath (Join-Path $presentationTestRoot 'report.cmd') -Encoding ASCII
    $legacyJob = Start-Job -ScriptBlock {
        param([string] $ModulePath, [string] $Root)
        $ErrorActionPreference = 'Stop'
        Add-Type -Namespace RedXeEncodingCheck -Name LegacyConsole -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern uint GetConsoleProcessList(uint[] list, uint count);
[DllImport("kernel32.dll")] public static extern bool SetConsoleOutputCP(uint codePage);
'@
        if ([RedXeEncodingCheck.LegacyConsole]::GetConsoleProcessList([uint32[]]::new(2), 2) -ne 1 -or
            -not [RedXeEncodingCheck.LegacyConsole]::SetConsoleOutputCP(437)) {
            throw 'The stream encoding check has no console of its own to set to code page 437.'
        }
        Import-Module $ModulePath -Force
        foreach ($budget in @(0, 120)) {
            foreach ($named in @('None', 'StandardOutputEncoding', 'StandardErrorEncoding')) {
                $lines = [Collections.Generic.List[string]]::new()
                $encoding = if ($named -ne 'None') { @{ $named = [Text.UTF8Encoding]::new($false) } } else { @{} }
                [void](Invoke-RedXeStreamingProcess -FilePath $env:ComSpec -Arguments @('/d', '/c', (Join-Path $Root 'report.cmd')) `
                    -WorkingDirectory $Root -LogPath (Join-Path $Root "report-$budget-$named.log") -TimeoutSeconds $budget `
                    @encoding -OutputLineCallback {
                    param([string] $Line, [bool] $IsError)
                    [void] $lines.Add(('{0}|{1}' -f [int] $IsError, $Line))
                })
                # Escaped, so the result does not depend on how the job's own output is encoded.
                $escaped = @($lines | Sort-Object | ForEach-Object {
                    -join ($_.ToCharArray() | ForEach-Object { if ([int] $_ -lt 128) { [string] $_ } else { '<U+{0:X4}>' -f [int] $_ } })
                })
                "$budget|$named|$($escaped -join ' ; ')"
            }
        }
    } -ArgumentList $streamingModulePath, $presentationTestRoot
    try { $legacyRuns = @($legacyJob | Receive-Job -Wait) }
    finally { $legacyJob | Remove-Job -Force }
    $legacy = 'report:<U+253C><U+00FC>'
    $intact = 'report:<U+0141>'
    $expectedLegacyRuns = @(foreach ($budget in @(0, 120)) {
        "$budget|None|0|$legacy ; 1|$legacy"
        "$budget|StandardOutputEncoding|0|$intact ; 1|$legacy"
        "$budget|StandardErrorEncoding|0|$legacy ; 1|$intact"
    })
    if (($legacyRuns -join "`n") -cne ($expectedLegacyRuns -join "`n")) {
        throw "Under console code page 437, a stream was not decoded with the encoding named for it alone, or the default changed: '$($legacyRuns -join ' | ')' instead of '$($expectedLegacyRuns -join ' | ')'."
    }

    # A bounded child's job ends a process on an unhandled exception instead of leaving it in a Windows Error Reporting
    # dialog until the budget: the child reads the limit flags of its own job (JOBOBJECT_BASIC_LIMIT_INFORMATION's
    # LimitFlags sits at byte 16 on 64-bit Windows) and must find JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION.
    $jobProbePath = Join-Path $presentationTestRoot 'job-probe.ps1'
    @'
Add-Type -Namespace RedXeJobProbe -Name Native -MemberDefinition '[DllImport("kernel32.dll")] public static extern bool QueryInformationJobObject(IntPtr job, int infoClass, byte[] info, int size, IntPtr returnLength);'
$limits = [byte[]]::new(64)
$queried = [RedXeJobProbe.Native]::QueryInformationJobObject([IntPtr]::Zero, 2, $limits, $limits.Length, [IntPtr]::Zero)
'job:{0}:{1}' -f $queried, [BitConverter]::ToUInt32($limits, 16)
'@ | Set-Content -LiteralPath $jobProbePath -Encoding UTF8
    $jobProbeLines = [Collections.Generic.List[string]]::new()
    [void](Invoke-RedXeStreamingProcess -FilePath $powershellPath `
        -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $jobProbePath) `
        -WorkingDirectory $presentationTestRoot -LogPath (Join-Path $presentationTestRoot 'job-probe.log') -TimeoutSeconds 120 `
        -OutputLineCallback { param([string] $Line, [bool] $IsError) [void] $jobProbeLines.Add($Line) })
    $jobProbeRecord = @($jobProbeLines | Where-Object { $_ -match '^job:True:(\d+)$' })
    if ($jobProbeRecord.Count -ne 1 -or -not ([uint32] ($jobProbeRecord[0] -replace '^job:True:', '') -band 0x400)) {
        throw "A bounded child's job does not end a process on an unhandled exception: $($jobProbeLines -join ' | ')"
    }

    # A session cannot unload a compiled type, so the launcher's type follows its source: an edited copy of the module,
    # imported after the bounded run above compiled the original, runs its own code. A runspace of its own keeps the
    # edited functions out of this one; compiled types are shared by the whole process.
    $editedModulePath = Join-Path $presentationTestRoot 'StreamingProcess.psm1'
    $streamingSource = Get-Content -LiteralPath $streamingModulePath -Raw
    $editedSource = $streamingSource.Replace('"Unable to start ''" + fileName', '"Edited launcher could not start ''" + fileName')
    if ($editedSource -ceq $streamingSource) {
        throw 'The launcher type check found no start failure message to edit.'
    }
    Set-Content -LiteralPath $editedModulePath -Value $editedSource -Encoding UTF8 -NoNewline
    $editedShell = [powershell]::Create()
    try {
        [void] $editedShell.AddScript({
            param([string] $ModulePath, [string] $MissingPath, [string] $LogPath)
            Import-Module $ModulePath -Force
            try {
                [void](Invoke-RedXeStreamingProcess -FilePath $MissingPath -LogPath $LogPath -TimeoutSeconds 30)
                'The missing executable started.'
            }
            catch {
                $_.Exception.Message
            }
        }.ToString()).AddArgument($editedModulePath).AddArgument((Join-Path $presentationTestRoot 'missing.exe')).AddArgument(
            (Join-Path $presentationTestRoot 'edited.log'))
        $editedMessage = -join @($editedShell.Invoke())
    }
    finally {
        $editedShell.Dispose()
    }
    if ($editedMessage -notmatch 'Edited launcher could not start') {
        throw "A session that had compiled the launcher ran its earlier type for an edited definition: $editedMessage"
    }

    # The budget counts every moment the child can run, so a caller whose thread runs again only after the child has
    # outrun its budget ends the child at its first check instead of granting it the budget again. An edited copy of the
    # module holds Start() right after the resume, as a caller descheduled there would be, until the child has run for
    # longer than its 4 s budget and marked that it has (held.ready). The child then finishes on its own two seconds
    # later, well within a budget counted from Start()'s return, which would let it exit normally with code 0.
    $heldPath = Join-Path $presentationTestRoot 'held.cmd'
    $heldReadyPath = Join-Path $presentationTestRoot 'held.ready'
    @'
@echo off
echo held:started
ping.exe -n 6 127.0.0.1 > nul
type nul > "%~dp0held.ready"
ping.exe -n 3 127.0.0.1 > nul
echo held:finished
exit /b 0
'@ | Set-Content -LiteralPath $heldPath -Encoding ASCII
    $resumeStatement = 'if (ResumeThread(info.hThread) == uint.MaxValue) throw new Win32Exception();'
    $heldSource = $streamingSource.Replace($resumeStatement, $resumeStatement +
        ' for (var held = Stopwatch.StartNew(); !File.Exists(@"' + $heldReadyPath +
        '") && held.ElapsedMilliseconds < 60000;) Thread.Sleep(10);')
    if ($heldSource -ceq $streamingSource) {
        throw 'The held caller check found no resume of the child to hold.'
    }
    $heldModulePath = Join-Path $presentationTestRoot 'HeldStreamingProcess.psm1'
    Set-Content -LiteralPath $heldModulePath -Value $heldSource -Encoding UTF8 -NoNewline
    $heldLogPath = Join-Path $presentationTestRoot 'held.log'
    $heldShell = [powershell]::Create()
    try {
        [void] $heldShell.AddScript({
            param([string] $ModulePath, [string] $HeldPath, [string] $WorkingDirectory, [string] $LogPath)
            Import-Module $ModulePath -Force
            try {
                $exitCode = Invoke-RedXeStreamingProcess -FilePath $env:ComSpec -Arguments @('/d', '/c', $HeldPath) `
                    -WorkingDirectory $WorkingDirectory -LogPath $LogPath -TimeoutSeconds 4 `
                    -OutputLineCallback { param([string] $Line, [bool] $IsError) }
                "exited with code $exitCode"
            }
            catch {
                $_.Exception.Message
            }
        }.ToString()).AddArgument($heldModulePath).AddArgument($heldPath).AddArgument($presentationTestRoot).AddArgument(
            $heldLogPath)
        $heldMessage = -join @($heldShell.Invoke())
    }
    finally {
        $heldShell.Dispose()
    }
    $survivors = @(Get-FixtureSurvivors -Markers @($heldPath))
    if ($survivors.Count -ne 0) {
        foreach ($survivor in $survivors) { Stop-Process -Id $survivor.ProcessId -Force -ErrorAction SilentlyContinue }
        throw "A process of the held run survived its termination: $(($survivors | ForEach-Object { "$($_.Name) $($_.ProcessId)" }) -join ', ')"
    }
    if (-not (Test-Path -LiteralPath $heldReadyPath)) {
        throw "The held fixture did not run past its budget: $heldMessage"
    }
    $heldLogText = if (Test-Path -LiteralPath $heldLogPath) { Get-Content -LiteralPath $heldLogPath -Raw } else { '' }
    if ($heldMessage -notmatch 'did not finish within 4 s and was terminated' -or
        $heldMessage -notmatch [regex]::Escape($heldLogPath) -or
        $heldLogText -notmatch 'held:started' -or $heldLogText -match 'held:finished' -or $heldLogText -notmatch 'TIMEOUT:') {
        throw "A child that had outrun its budget before the caller's thread ran again was granted the budget anew: '$heldMessage' (log: $heldLogText)"
    }

    # A bounded child that never stops writing is still ended at its budget: the deadline is checked on every line,
    # so reads that always have a line ready cannot keep the run going. The child keeps the pipe full of short lines;
    # a wait that ended only when no line was ready would let it write for minutes.
    $spewerPath = Join-Path $presentationTestRoot 'spewer.cmd'
    Set-Content -LiteralPath (Join-Path $presentationTestRoot 'spewer.txt') -Value (@('x') * 10000) -Encoding ASCII
    @'
@echo off
for /l %%i in (1,1,120) do type "%~dp0spewer.txt"
'@ | Set-Content -LiteralPath $spewerPath -Encoding ASCII
    $spewLogPath = Join-Path $presentationTestRoot 'spewed.log'
    $spewBudget = 3
    $spewMessage = $null
    $spewStopwatch = [Diagnostics.Stopwatch]::StartNew()
    try {
        [void](Invoke-RedXeStreamingProcess `
            -FilePath $env:ComSpec `
            -Arguments @('/d', '/c', $spewerPath) `
            -WorkingDirectory $presentationTestRoot `
            -LogPath $spewLogPath `
            -TimeoutSeconds $spewBudget `
            -OutputLineCallback { param([string] $Line, [bool] $IsError) })
    }
    catch {
        $spewMessage = $_.Exception.Message
    }
    $spewStopwatch.Stop()
    if (-not $spewMessage -or $spewMessage -notmatch "did not finish within $spewBudget s and was terminated" -or
        $spewMessage -notmatch [regex]::Escape($spewLogPath)) {
        throw "A bounded child that kept writing was not terminated at its budget: '$spewMessage' after $($spewStopwatch.Elapsed.TotalSeconds) s."
    }
    if ($spewStopwatch.Elapsed.TotalSeconds -gt $spewBudget + 7) {
        throw "Terminating a bounded child that kept writing took $($spewStopwatch.Elapsed.TotalSeconds) s."
    }
    $spewLogText = Get-Content -LiteralPath $spewLogPath -Raw
    if (-not $spewLogText.StartsWith("x`r`nx`r`n") -or $spewLogText -notmatch 'TIMEOUT:') {
        throw 'The log of a bounded child that kept writing lacks its output or the timeout record.'
    }

    # Ctrl+C stops a run within a wait slice while the child is silent, bounded or not, and the stop ends the child's
    # whole tree: an unbounded child (build.ps1's MSBuild) as well as a contained one. PowerShell.Stop() requests the
    # same pipeline stop as Ctrl+C. Nothing waits on these terminations, so the survivor check gives them a moment.
    $holderPath = Join-Path $presentationTestRoot 'holder.cmd'
    $holderReadyPath = Join-Path $presentationTestRoot 'holder.ready'
    @'
@echo off
echo holder:started
type nul > "%~dp0holder.ready"
ping.exe -n 120 127.0.0.1 > nul
'@ | Set-Content -LiteralPath $holderPath -Encoding ASCII
    foreach ($holderBudget in @(0, 120)) {
        Remove-Item -LiteralPath $holderReadyPath -Force -ErrorAction SilentlyContinue
        $holderShell = [powershell]::Create()
        try {
            [void] $holderShell.AddScript({
                param([string] $ModulePath, [string] $HolderPath, [string] $LogPath, [int] $TimeoutSeconds)
                Import-Module $ModulePath -Force
                Invoke-RedXeStreamingProcess -FilePath $env:ComSpec -Arguments @('/d', '/c', $HolderPath) `
                    -LogPath $LogPath -TimeoutSeconds $TimeoutSeconds -OutputLineCallback { param([string] $Line, [bool] $IsError) }
            }.ToString()).AddArgument($streamingModulePath).AddArgument($holderPath).AddArgument(
                (Join-Path $presentationTestRoot "holder-$holderBudget.log")).AddArgument($holderBudget)
            $holderRun = $holderShell.BeginInvoke()
            $readyClock = [Diagnostics.Stopwatch]::StartNew()
            while (-not (Test-Path -LiteralPath $holderReadyPath) -and -not $holderRun.IsCompleted -and
                $readyClock.Elapsed.TotalSeconds -lt 30) {
                Start-Sleep -Milliseconds 50
            }
            if (-not (Test-Path -LiteralPath $holderReadyPath)) {
                throw "The stop fixture's child did not start within 30 s (budget $holderBudget s): $($holderShell.Streams.Error)"
            }
            $stopping = $holderShell.BeginStop($null, $null)
            if (-not $stopping.AsyncWaitHandle.WaitOne(15000)) {
                throw "Stopping a run whose child was silent (budget $holderBudget s) took longer than 15 s."
            }
            $holderShell.EndStop($stopping)
            $survivors = @(Get-FixtureSurvivors -Markers @($holderPath) -WaitSeconds 5)
            if ($survivors.Count -ne 0) {
                throw "A process of a stopped run (budget $holderBudget s) survived the stop: $(($survivors | ForEach-Object { "$($_.Name) $($_.ProcessId)" }) -join ', ')"
            }
        }
        finally {
            # Should the stop have failed, ending the tree ends the run too, so the shell can be disposed.
            foreach ($survivor in @(Get-FixtureSurvivors -Markers @($holderPath))) {
                Stop-Process -Id $survivor.ProcessId -Force -ErrorAction SilentlyContinue
            }
            $holderShell.Dispose()
        }
    }

    # A bounded child that exits while a process it started still holds its output open is ended after a short grace,
    # not at its budget, and the call reports that the child exited and something it started held the output. The
    # hardest shape is exercised: the grandchild inherits the redirected pipe (`start /b` keeps the standard handles)
    # and outlives its parent, so the pipe never reaches end of file and only job containment can reach it. It is
    # recognized by a marker in its command line, and the call returns only once it is gone. The child's last output
    # is a line without a newline, which reaches the log when the pipes are drained after the termination.
    #
    # The budget leaves the child ample time to get that far even on a loaded machine, where starting cmd.exe alone has
    # taken over a second; the child writes staller.ready once it has, so a missing line is output the helper lost.
    $stallMarker = 'RedXeStallFixture-' + [guid]::NewGuid().ToString('N')
    $stallerPath = Join-Path $presentationTestRoot 'staller.cmd'
    $stallReadyPath = Join-Path $presentationTestRoot 'staller.ready'
    @"
@echo off
echo staller:started
start /b "" cmd.exe /d /c "ping.exe -n 120 127.0.0.1 > nul & rem $stallMarker"
echo staller:grandchild
<nul set /p "=staller:partial"
type nul > "%~dp0staller.ready"
exit /b 0
"@ | Set-Content -LiteralPath $stallerPath -Encoding ASCII
    $stallLogPath = Join-Path $presentationTestRoot 'stalled.log'
    $stallBudget = 60
    $timeoutStopwatch = [Diagnostics.Stopwatch]::StartNew()
    $timeoutMessage = $null
    try {
        [void](Invoke-RedXeStreamingProcess `
            -FilePath $env:ComSpec `
            -Arguments @('/d', '/c', $stallerPath) `
            -WorkingDirectory $presentationTestRoot `
            -LogPath $stallLogPath `
            -TimeoutSeconds $stallBudget `
            -OutputLineCallback { param([string] $Line, [bool] $IsError) })
    }
    catch {
        $timeoutMessage = $_.Exception.Message
    }
    $timeoutStopwatch.Stop()
    $stallLogText = if (Test-Path -LiteralPath $stallLogPath) { Get-Content -LiteralPath $stallLogPath -Raw } else { '' }
    # The child's command line names this run's staller and the grandchild's carries the marker.
    $survivors = @(Get-FixtureSurvivors -Markers @($stallMarker, $stallerPath))
    if ($survivors.Count -ne 0) {
        foreach ($survivor in $survivors) { Stop-Process -Id $survivor.ProcessId -Force -ErrorAction SilentlyContinue }
        throw "A process of the stalled run survived its termination: $(($survivors | ForEach-Object { "$($_.Name) $($_.ProcessId)" }) -join ', ')"
    }
    if (-not (Test-Path -LiteralPath $stallReadyPath)) {
        throw "The stall fixture did not reach its grandchild within its $stallBudget s budget: $stallLogText"
    }
    if (-not $timeoutMessage -or
        $timeoutMessage -notmatch 'exited with code 0, but a process it started kept its output open and was terminated' -or
        $timeoutMessage -notmatch [regex]::Escape($stallLogPath)) {
        throw "A child whose output a process it started held open was not reported as such: '$timeoutMessage' (log: $stallLogText)"
    }
    # The grandchild pings for two minutes, so returning this soon means the grace, not the budget, ended the run.
    if ($timeoutStopwatch.Elapsed.TotalSeconds -ge $stallBudget - 10) {
        throw "Ending the run whose child had exited took $($timeoutStopwatch.Elapsed.TotalSeconds) s, nearly its whole budget."
    }
    if ($stallLogText -notmatch 'TIMEOUT:') {
        throw "The stalled run log lacks the timeout record: $stallLogText"
    }
    if ($stallLogText -notmatch 'staller:started' -or $stallLogText -notmatch 'staller:grandchild' -or
        $stallLogText -notmatch 'staller:partial') {
        throw "The stalled run log lacks output the child wrote before it was terminated: $stallLogText"
    }

    # An open pipe after the child's exit is no descendant by itself. This child starts nothing: it writes a backlog of
    # lines into the pipe and exits at once, and the callback takes 30 ms a line to present them, so the backlog
    # outlasts the ten-second exit grace. No process of the job is left, so the call keeps draining, presents every line
    # and returns the child's exit code instead of reporting and terminating a process that does not exist.
    $backlogPath = Join-Path $presentationTestRoot 'backlog.cmd'
    @'
@echo off
for /l %%i in (1,1,400) do echo b:%%i
exit /b 5
'@ | Set-Content -LiteralPath $backlogPath -Encoding ASCII
    $backlogLogPath = Join-Path $presentationTestRoot 'backlog.log'
    $backlogLines = [Collections.Generic.List[string]]::new()
    $backlogClock = [Diagnostics.Stopwatch]::StartNew()
    $backlogMessage = $null
    $backlogExitCode = $null
    try {
        $backlogExitCode = Invoke-RedXeStreamingProcess `
            -FilePath $env:ComSpec `
            -Arguments @('/d', '/c', $backlogPath) `
            -WorkingDirectory $presentationTestRoot `
            -LogPath $backlogLogPath `
            -TimeoutSeconds 120 `
            -OutputLineCallback {
            param([string] $Line, [bool] $IsError)
            [void] $backlogLines.Add($Line)
            [Threading.Thread]::Sleep(30)
        }
    }
    catch {
        $backlogMessage = $_.Exception.Message
    }
    $backlogClock.Stop()
    if ($backlogMessage -or $backlogExitCode -ne 5) {
        throw "A child that exited normally while its backlog was still being presented was reported as a hang (exit code '$backlogExitCode'): '$backlogMessage'"
    }
    if ($backlogLines.Count -ne 400 -or $backlogLines[0] -cne 'b:1' -or $backlogLines[399] -cne 'b:400') {
        throw "The backlog of a child that exited normally was not presented whole: $($backlogLines.Count) lines, last '$($backlogLines | Select-Object -Last 1)'."
    }
    # 400 lines at 30 ms or more each: the drain outlasted the grace, so the case exercised it.
    if ($backlogClock.Elapsed.TotalSeconds -lt 11) {
        throw "The backlog took only $($backlogClock.Elapsed.TotalSeconds) s to present, within the exit grace."
    }
    if ((Get-Content -LiteralPath $backlogLogPath -Raw) -match 'TIMEOUT:') {
        throw 'The log of a child that exited normally carries a timeout record.'
    }

    $formattedDuration = Format-RedXeBuildDuration -Duration ([TimeSpan]::FromMilliseconds(3723004))
    if ($formattedDuration -ne '01:02:03.004') {
        throw "Unexpected elapsed-time format: $formattedDuration"
    }
}
finally {
    $resolvedPresentationCleanupTarget = [IO.Path]::GetFullPath($presentationTestRoot)
    if (-not $resolvedPresentationCleanupTarget.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Refusing to remove a build-presentation test directory outside '$testParent': $resolvedPresentationCleanupTarget"
    }
    for ($attempt = 0; $attempt -lt 20 -and (Test-Path -LiteralPath $resolvedPresentationCleanupTarget); ++$attempt) {
        try {
            Remove-Item -LiteralPath $resolvedPresentationCleanupTarget -Recurse -Force -ErrorAction Stop
        }
        catch {
            if ($attempt -eq 19) {
                throw
            }
            Start-Sleep -Milliseconds 100
        }
    }
}

Write-Host 'Build presentation and streaming tests passed.' -ForegroundColor Green

# Test-process failure routing (Build_Process.md: a test process never waits on a dialog): the wmain of every test
# executable starts with RedXeFailureReports::RouteAwayFromDialogs(), and RedXe.exe routes an unattended run
# (self-test, capture and the isolated crash probe) before its first argument check and before its Application exists, so a failed check in
# any of them ends with its report rather than a dialog. The rule is proven on a sample that breaks it before the
# sources are read.
function Test-RoutedEntryPoint([string] $Text) {
    $Text -match '\bint\s+wmain\s*\([^)]*\)\s*(?:noexcept\s*)?\{(?:\s*//[^\r\n]*)*\s*RedXeFailureReports::RouteAwayFromDialogs\(\);'
}
if (-not (Test-RoutedEntryPoint "int wmain() noexcept`r`n{`r`n    // A comment.`r`n    RedXeFailureReports::RouteAwayFromDialogs();") -or
    (Test-RoutedEntryPoint "int wmain()`r`n{`r`n    SetErrorMode(0);`r`n    RedXeFailureReports::RouteAwayFromDialogs();")) {
    throw 'The test-process routing rule misjudges its samples.'
}
$entryPoints = @(Get-ChildItem -LiteralPath (Join-Path $repoRoot 'Tests') -Recurse -Filter '*.cpp' -File |
    Where-Object { [IO.File]::ReadAllText($_.FullName) -match '\bint\s+wmain\s*\(' })
if ($entryPoints.Count -eq 0) {
    throw 'No test executable entry point (wmain) was found under Tests.'
}
foreach ($entryPoint in $entryPoints) {
    if (-not (Test-RoutedEntryPoint ([IO.File]::ReadAllText($entryPoint.FullName)))) {
        throw "The wmain of $($entryPoint.FullName) must call RedXeFailureReports::RouteAwayFromDialogs() first."
    }
}
$mainSource = [IO.File]::ReadAllText((Join-Path $repoRoot 'RedXe\Main.cpp'))
$routedRun = [regex]::Match($mainSource,
    'const bool unattended\s*=\s*RedXeIsUnattendedRun\(selfTest, screenshotSwitch\)\s*\|\|\s*crashModes\s*!=\s*0\s*\|\|\s*!\s*crashTestDirectory\.empty\(\);\s*#else\s*const bool unattended\s*=\s*RedXeIsUnattendedRun\(selfTest, screenshotSwitch\);\s*#endif\s*if \(unattended\)\s*\{\s*RedXeFailureReports::RouteAwayFromDialogs\(\);\s*\}')
$firstArgumentCheck = $mainSource.IndexOf('if (RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::Help))')
$applicationCreated = $mainSource.IndexOf('Application(instance, forceWarp)')
if (-not $routedRun.Success -or $firstArgumentCheck -lt $routedRun.Index -or $applicationCreated -lt $routedRun.Index) {
    throw 'RedXe/Main.cpp must route an unattended run through RedXeFailureReports::RouteAwayFromDialogs() before its first argument check and before the Application exists.'
}
Write-Host "Test-process failure routing: $($entryPoints.Count) test entry points and RedXe.exe route first." -ForegroundColor Green

# The last native command above is a fixture that exits nonzero by design; report the script result explicitly.
exit 0
