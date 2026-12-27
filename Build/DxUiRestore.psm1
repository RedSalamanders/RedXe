Import-Module (Join-Path $PSScriptRoot 'DxUiPaths.psm1') -Scope Local -ErrorAction Stop
Import-Module (Join-Path $PSScriptRoot 'AtomicOutput.psm1') -Scope Local -ErrorAction Stop
# The exact DxUi pin and what restoring it takes: the lock, the pinned source and the output roots under .build, the MSBuild the
# build runs and the Visual Studio installation that vcpkg must build with. build.ps1, restore-dxui.ps1, vcpkg-install.ps1 and the
# update and provenance helpers share it, so each fact lives once.
Set-StrictMode -Version Latest

# The DxUi API revision this product is adapted to. The pinned source names its own revision in capabilities.json and
# Tools/validate_consumer.ps1 rejects a lock that names another, so moving to a new revision is one reviewed change: this number,
# the lock's apiRevision and the adapters it needs.
$script:SupportedApiRevision = 6
$script:CanonicalRepository = 'https://github.com/RedSalamanders/DxUi'

# What a restore leaves out of the working tree: the measurement archives, the published gallery images and the specifications are
# neither built nor consumed. Everything else stays, including all the restore, the build and DxUi's consumer interface use
# (capabilities.json, Tools, Build, src, include, the vcpkg files and the root scripts). Non-cone patterns, so the root stays whole.
$script:SparseCheckoutPatterns = @('/*', '!/Measurements/', '!/docs/gallery/', '!/Specs/')

# How long a folder under .build/dependencies/DxUi stays after its last use before Remove-RedXeDxUiSupersededRestores may remove it:
# far longer than any restore or build, so none still using a folder is ever outside it.
$script:RestoreLeaseWindow = [TimeSpan]::FromDays(7)

# How long Enter-RedXeDxUiLock waits for another process to finish with a folder: far longer than a restore (a clone over a slow
# network) or a removal of superseded restores takes, so only a holder that is stuck reaches it.
$script:LockWaitLimit = [TimeSpan]::FromMinutes(30)

# The most a holder of a folder's mutex records of its own command line, which a process waiting for it shows: enough to
# tell a build from a test run, short enough for one console line.
$script:HolderCommandLineLimit = 200

function Read-RedXeDxUiLock {
    <# The lock at LockFile, once it names the canonical repository, one exact commit, the API revision this product is adapted to
       and the single DxUi target. #>
    [CmdletBinding()]
    param([Parameter(Mandatory)][string] $LockFile)

    $pin = Get-Content -LiteralPath $LockFile -Raw | ConvertFrom-Json
    if ($pin.repository -cne $script:CanonicalRepository -or $pin.commit -cnotmatch '^[0-9a-f]{40}$' -or
        $pin.apiRevision -ne $script:SupportedApiRevision -or @($pin.targets).Count -ne 1 -or $pin.targets[0] -cne 'DxUi') {
        throw "DxUi lock must identify the canonical repository, one exact commit, API revision $($script:SupportedApiRevision) and the single DxUi target: $LockFile"
    }
    return $pin
}

function Get-RedXeDxUiSupportedApiRevision {
    <# The DxUi API revision this product is adapted to, the only one a lock may name. #>
    [CmdletBinding()]
    param()
    return $script:SupportedApiRevision
}

function Get-RedXeDxUiDependencyRoot {
    <# Where every DxUi restore lives: .build/dependencies/DxUi beneath the product root. #>
    [CmdletBinding()]
    param([Parameter(Mandatory)][string] $RepoRoot)
    return Join-Path $RepoRoot '.build/dependencies/DxUi'
}

function Get-RedXeDxUiSourcePath {
    <# Where the pinned commit's source is restored: .build/dependencies/DxUi/source/<commit> beneath the product root. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{40}$')][string] $Commit
    )
    return Get-DxUiSourcePath -DependencyRoot (Get-RedXeDxUiDependencyRoot -RepoRoot $RepoRoot) -Commit $Commit
}

function Get-RedXeDxUiOutputRoot {
    <# Where restore-dxui.ps1 isolates the vcpkg and library outputs of one DxUi build identity, with the trailing separator MSBuild
       expects: .build/dependencies/DxUi/<the first 16 hex digits of its fingerprint>. Under the full 64 digits, vcpkg's deepest tool
       files pass MAX_PATH; the full fingerprint stays in DxUi.identity.<Platform>.json and the product provenance. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{64}$')][string] $Fingerprint
    )
    return (Join-Path (Get-RedXeDxUiDependencyRoot -RepoRoot $RepoRoot) $Fingerprint.Substring(0, 16)) + [IO.Path]::DirectorySeparatorChar
}

function Get-RedXeDxUiCloneSource {
    <# The sibling DxUi checkout beside the product when it holds Commit (a local clone is fast and works offline), else an empty
       string, so the canonical repository is cloned. It only reads the sibling: it is never checked out, reset or edited. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{40}$')][string] $Commit
    )
    $sibling = Join-Path (Split-Path -Parent $RepoRoot) 'DxUi'
    if (Test-Path -LiteralPath (Join-Path $sibling '.git')) {
        & git -C $sibling cat-file -e "$Commit^{commit}" 2>$null
        if ($LASTEXITCODE -eq 0) { return $sibling }
    }
    return ''
}

function Test-RedXeDxUiSourceCheckout {
    <# Whether Path holds a finished restore of Commit: the top of its own Git working tree, at Commit, with nothing changed or
       added. The top level is checked first (--show-cdup prints an empty line only there): a folder whose .git is incomplete is no
       repository, and Git would answer for the product checkout around it. #>
    param(
        [Parameter(Mandatory)][string] $Path,
        [Parameter(Mandatory)][string] $Commit
    )

    if (-not (Test-Path -LiteralPath $Path -PathType Container)) { return $false }
    $location = @(& git -C $Path rev-parse --show-cdup HEAD 2>$null)
    if ($LASTEXITCODE -ne 0 -or $location.Count -ne 2 -or $location[0] -or $location[1] -cne $Commit) { return $false }
    # No optional locks: a concurrent restore or build may be reading the same checkout.
    $changes = @(& git -C $Path --no-optional-locks status --porcelain --untracked-files=normal 2>$null)
    return $LASTEXITCODE -eq 0 -and $changes.Count -eq 0
}

function Format-RedXeDxUiLockHolder {
    <# What a holder of a folder's mutex records about itself: its process, since when, and its command line.
       - The time is written with the invariant culture: ':' in a custom format is the current culture's time
         separator (fi-FI writes 21.18.09).
       - .NET reports a PowerShell host's dll (pwsh.dll) as the first token of the command line, so the executable
         (pwsh.exe) takes its place, followed by the arguments, and the whole is cut to HolderCommandLineLimit
         characters. Without an executable the command line is shown as it is. #>
    param(
        [Parameter(Mandatory)][int] $ProcessId,
        [Parameter(Mandatory)][DateTime] $Since,
        [string] $Executable = '',
        [string] $CommandLine = ''
    )
    $name = [IO.Path]::GetFileName($Executable)
    $text = $CommandLine
    if ($name -and $CommandLine -match '(?s)^\s*(?:"[^"]*"|\S+)\s*(?<arguments>.*)$') {
        $text = "$name $($Matches['arguments'])".TrimEnd()
    }
    if ($text.Length -gt $script:HolderCommandLineLimit) {
        $text = $text.Substring(0, $script:HolderCommandLineLimit - 3) + '...'
    }
    $time = $Since.ToString('yyyy-MM-dd HH:mm:ss', [Globalization.CultureInfo]::InvariantCulture)
    return "process $ProcessId since ${time}: $text"
}

function Read-RedXeDxUiLockHolder {
    <# What the holder of a folder's mutex (Enter-RedXeDxUiLock) recorded about itself at Record, for a process that waits for it. #>
    param([Parameter(Mandatory)][string] $Record)
    try { if ([IO.File]::Exists($Record)) { return [IO.File]::ReadAllText($Record) } }
    catch [IO.IOException] { }
    catch [UnauthorizedAccessException] { }
    return 'a RedXe build, restore or test that recorded nothing about itself'
}

function Enter-RedXeDxUiLock {
    <# Waits for the machine-wide named mutex of Path, which serializes the work on that folder across threads, processes and logon
       sessions, and returns the held lock (the mutex and its holder record) for Exit-RedXeDxUiLock. The mutex's name is a digest of
       the full path, compared without case as Windows compares paths.
       - The wait is sliced, so Ctrl+C stops it, says once what it waits for and which process holds the mutex, and gives up after
         Timeout (LockWaitLimit) with a message that names both.
       - Windows does not report a mutex's owner, so the holder records itself (its process identifier, since when, its
         command line: Format-RedXeDxUiLockHolder) beside the locked path. The record is best effort and never fails the lock.
       - A holder that ended without releasing the mutex hands it over (Windows reports it abandoned); the caller checks the folder
         under the mutex anyway.
       - The mutex belongs to the calling thread: Exit-RedXeDxUiLock releases it on that thread, which may also enter it again (a
         nested restore). #>
    param(
        [Parameter(Mandatory)][string] $Path,
        [Parameter(Mandatory)][string] $Purpose,
        [TimeSpan] $Timeout = $script:LockWaitLimit
    )
    $fullPath = [IO.Path]::GetFullPath($Path).TrimEnd('\', '/')
    $key = $fullPath.ToUpperInvariant()
    $sha256 = [Security.Cryptography.SHA256]::Create()
    try { $digest = [BitConverter]::ToString($sha256.ComputeHash([Text.Encoding]::UTF8.GetBytes($key))).Replace('-', '') }
    finally { $sha256.Dispose() }
    $record = Join-Path ([IO.Path]::GetDirectoryName($fullPath)) ".redxe-$($digest.Substring(0, 16)).holder"
    $mutex = [Threading.Mutex]::new($false, "Global\RedXe.DxUi.$digest")
    try {
        $announced = $false
        $waited = [Diagnostics.Stopwatch]::StartNew()
        while ($true) {
            try { if ($mutex.WaitOne(500)) { break } }
            catch [Threading.AbandonedMutexException] { break }
            if ($waited.Elapsed -ge $Timeout) {
                $seconds = [Math]::Round($Timeout.TotalSeconds)
                $limit = if ($Timeout.TotalSeconds -ge 120) { "$([Math]::Round($Timeout.TotalMinutes)) minutes" }
                         else { "$seconds second$(if ($seconds -ne 1) { 's' })" }
                throw "Gave up after $limit waiting for $Purpose in another process ($(Read-RedXeDxUiLockHolder -Record $record)). Let that process finish, or end it, then run again."
            }
            if (-not $announced) {
                Write-Host "Waiting for $Purpose in another process ($(Read-RedXeDxUiLockHolder -Record $record))..." -ForegroundColor DarkGray
                $announced = $true
            }
        }
        $executable = try { (Get-Process -Id $PID -ErrorAction Stop).Path } catch { '' }
        $holder = Format-RedXeDxUiLockHolder -ProcessId $PID -Since ([DateTime]::Now) -Executable "$executable" `
            -CommandLine ([Environment]::CommandLine)
        try { Write-RedXeAtomicText -Path $record -Text $holder }
        catch { $record = $null }
    }
    catch {
        $mutex.Dispose()
        throw
    }
    return [pscustomobject]@{ Mutex = $mutex; Record = $record }
}

function Exit-RedXeDxUiLock {
    <# Removes the holder record of a lock Enter-RedXeDxUiLock returned, then releases and closes its mutex, on the thread that
       entered it. #>
    param([Parameter(Mandatory)][pscustomobject] $Lock)
    try {
        try { if ($Lock.Record) { [IO.File]::Delete($Lock.Record) } }
        catch [IO.IOException] { }
        catch [UnauthorizedAccessException] { }
        $Lock.Mutex.ReleaseMutex()
    }
    finally { $Lock.Mutex.Dispose() }
}

function Enter-RedXeDxUiPlatformLock {
    param([Parameter(Mandatory)][string] $RepoRoot, [Parameter(Mandatory)][ValidateSet('x64','ARM64')][string] $Platform)

    # All source builds of this platform share its MSBuild properties across configurations.
    $path = Join-Path (Get-RedXeDxUiDependencyRoot -RepoRoot $RepoRoot) "DxUi.resolved.$Platform.props"
    Enter-RedXeDxUiLock -Path $path -Purpose "the DxUi $Platform build or restore in '$RepoRoot'"
}

function Restore-RedXeDxUiSource {
    <# Restores Commit of Repository at Destination and returns whether it did. A Destination that already is the clean checkout of
       Commit is left alone; any other one (a restore that an older build left unfinished, a deletion that did not finish, another
       commit, edited files) is removed and restored again.
       - A restore is published whole or not at all. The clone, the sparse checkout, the detached checkout and origin are made in a
         temporary sibling, which is checked as Destination would be and then renamed into place. A failure or an interruption
         removes the temporary folder (with -Force, for Git's read-only pack files), so no run ever finds half a restore at
         Destination. When a concurrent restore publishes first, its checkout of the same commit is used and this one discarded.
       - Restores of one Destination run one at a time on the machine: a named mutex of its full path (Enter-RedXeDxUiLock) is held
         from a second check through the removal and the publication. Two runs can both find Destination unfinished; the one that
         waited then finds the checkout the other published and leaves it alone, instead of removing it while the other's caller
         imports from it. The first check takes no mutex, so a finished restore costs no wait.
       - The temporary name (~ and up to eight hex digits) is never longer than Destination's leaf, so every path the checkout
         writes there fits wherever it fits at Destination.
       - Git long paths are on for the clone and its checkout. `git clone -c` keeps the setting in the clone's own configuration, so
         the later git calls that read it (status, rev-parse) keep it too; no user or global Git setting is touched. Left off, Git
         cannot create a file whose full path passes 259 characters, and the restore then fails as a dirty checkout. (A destination
         that is itself past 259 characters is beyond what the build's other tools handle; git's -C cannot enter it either.)
       - The working tree is sparse (SparseCheckoutPatterns), set before the checkout so the left-out files are never written.
       - A clone of Repository fetches no file contents up front (--filter=blob:none): the checkout then fetches the kept files'
         only. Every commit and tree is still fetched, so HEAD:include, status and Tools/validate_consumer.ps1 work as on a full
         clone. A clone from a sibling checkout (CloneFrom) is local, where Git ignores filters, and copies its objects.
       - origin is set to Repository either way. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $Repository,
        [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{40}$')][string] $Commit,
        [Parameter(Mandatory)][string] $Destination,
        [string] $CloneFrom = ''
    )

    # A relative path means the caller's PowerShell location, which the .NET rename below does not know.
    $Destination = $PSCmdlet.GetUnresolvedProviderPathFromPSPath($Destination)
    if (Test-RedXeDxUiSourceCheckout -Path $Destination -Commit $Commit) { return $false }
    $parent = Split-Path -Parent $Destination
    [void](New-Item -ItemType Directory -Force -Path $parent -ErrorAction Stop)
    $lock = Enter-RedXeDxUiLock -Path $Destination -Purpose "the restore of the DxUi source at '$Destination'"
    try {
        # Checked again under the mutex: a restore that waited for another finds that one's checkout here.
        if (Test-RedXeDxUiSourceCheckout -Path $Destination -Commit $Commit) {
            Write-Verbose "A concurrent restore published the DxUi source at '$Destination' first; using it."
            return $false
        }
        if (Test-Path -LiteralPath $Destination) {
            # A short locator cannot authorize replacing another complete source identity.
            # Keep legacy repair behavior for unfinished restores and explicitly named full-hash fixtures.
            if ([IO.Path]::GetFileName($Destination.TrimEnd([IO.Path]::DirectorySeparatorChar, [IO.Path]::AltDirectorySeparatorChar)) -cmatch '^[0-9a-f]{16}$') {
                $existing = @(& git -C $Destination rev-parse --show-cdup HEAD 2>$null)
                if ($LASTEXITCODE -eq 0 -and $existing.Count -eq 2 -and -not $existing[0] -and
                    $existing[1] -cmatch '^[0-9a-f]{40}$' -and $existing[1] -cne $Commit) {
                    throw "DxUi shortened source identity conflict at '$Destination': existing $($existing[1]), requested $Commit. Existing contents were preserved."
                }
            }
            Write-Warning "The DxUi source at '$Destination' is not a clean checkout of $Commit; it is removed and restored again."
            try { Remove-Item -LiteralPath $Destination -Recurse -Force -ErrorAction Stop }
            catch {
                # Gone anyway when a concurrent restore removed it first.
                if (Test-Path -LiteralPath $Destination) {
                    throw "The unfinished DxUi source at '$Destination' could not be removed ($($_.Exception.Message)). Close what holds it open, delete the folder and retry."
                }
            }
        }

        $leaf = Split-Path -Leaf $Destination
        $temporary = Join-Path $parent ('~' + [guid]::NewGuid().ToString('N').Substring(0, [Math]::Max(1, [Math]::Min(8, $leaf.Length - 1))))
        $from = if ($CloneFrom) { $CloneFrom } else { "$Repository.git" }
        $filter = @(if (-not $CloneFrom) { '--filter=blob:none' })
        try {
            # The setting comes before each command, so it is in force for the whole command; the clone option is the one the new
            # clone keeps in its own configuration for the git calls of other scripts (status, rev-parse).
            & git -c core.longpaths=true clone -c core.longpaths=true --no-checkout --no-hardlinks @filter $from $temporary
            if ($LASTEXITCODE -ne 0) { throw 'DxUi source restore failed. Check Git/network access to the public repository and retry; no custom access token is required.' }
            $script:SparseCheckoutPatterns | & git -c core.longpaths=true -C $temporary sparse-checkout set --no-cone --stdin
            if ($LASTEXITCODE -ne 0) { throw 'The DxUi checkout could not be limited to the files the product consumes.' }
            & git -c core.longpaths=true -C $temporary checkout --detach $Commit
            if ($LASTEXITCODE -ne 0) { throw 'The exact DxUi source pin could not be checked out.' }
            & git -c core.longpaths=true -C $temporary remote set-url origin "$Repository.git"
            if ($LASTEXITCODE -ne 0) { throw 'Could not record the canonical DxUi origin.' }
            if (-not (Test-RedXeDxUiSourceCheckout -Path $temporary -Commit $Commit)) { throw "The DxUi restore is not a clean checkout of $Commit." }

            # Antivirus or the indexer can hold a file just written for a moment, which fails the rename; a short bounded retry covers it.
            for ($attempt = 1; ; $attempt++) {
                try {
                    [IO.Directory]::Move($temporary, $Destination)
                    return $true
                }
                catch {
                    if (Test-RedXeDxUiSourceCheckout -Path $Destination -Commit $Commit) {
                        Write-Verbose "A concurrent restore published the DxUi source at '$Destination' first; using it."
                        return $false
                    }
                    if ($attempt -ge 10 -or (Test-Path -LiteralPath $Destination)) {
                        throw "The DxUi restore could not be moved into place at '$Destination': $($_.Exception.Message)"
                    }
                    Start-Sleep -Milliseconds 200
                }
            }
        }
        finally {
            # After a successful rename the temporary folder is gone; otherwise this restore is discarded.
            if (Test-Path -LiteralPath $temporary) {
                try { Remove-Item -LiteralPath $temporary -Recurse -Force -ErrorAction Stop }
                catch { Write-Warning "Could not remove the temporary DxUi restore '$temporary' ($($_.Exception.Message)); a later restore removes it." }
            }
        }
    }
    finally { Exit-RedXeDxUiLock -Lock $lock }
}

function Restore-RedXeDxUiPin {
    <# Reads the product's lock and returns the validated pin, the lock's path and the source path, once that source is the clean
       checkout of the pinned commit: an existing restore is verified (Test-RedXeDxUiSourceCheckout), and a missing, unfinished or
       changed one is restored again. Callers therefore import and run only the pinned commit's own files. The API revision of that
       checkout is Tools/validate_consumer.ps1's check, which restore-dxui.ps1 and the provenance writer run on it. The source's
       lease is renewed first (Update-RedXeDxUiLease), so no removal of superseded restores takes it between the check and the
       caller's use. #>
    [CmdletBinding()]
    param([Parameter(Mandatory)][string] $RepoRoot)

    $lockFile = Join-Path $RepoRoot 'Dependencies/DxUi.lock.json'
    $pin = Read-RedXeDxUiLock -LockFile $lockFile
    $source = Get-RedXeDxUiSourcePath -RepoRoot $RepoRoot -Commit $pin.commit
    Update-RedXeDxUiLease -RepoRoot $RepoRoot -Path $source
    if (-not (Test-RedXeDxUiSourceCheckout -Path $source -Commit $pin.commit)) {
        $cloneFrom = Get-RedXeDxUiCloneSource -RepoRoot $RepoRoot -Commit $pin.commit
        [void](Restore-RedXeDxUiSource -Repository $pin.repository -Commit $pin.commit -Destination $source -CloneFrom $cloneFrom)
    }
    return [pscustomobject]@{ Pin = $pin; LockFile = $lockFile; Source = $source }
}

function Get-RedXeDxUiLeasePath {
    <# The lease file of Path, a folder below DependencyRoot: leases/<Path below DependencyRoot, a dot for each separator>, so
       leases/<fingerprint> for an output root and leases/source.<commit> for a source clone. #>
    param(
        [Parameter(Mandatory)][string] $DependencyRoot,
        [Parameter(Mandatory)][string] $Path
    )
    $root = [IO.Path]::GetFullPath($DependencyRoot).TrimEnd('\', '/')
    $relative = [IO.Path]::GetRelativePath($root, [IO.Path]::GetFullPath($Path).TrimEnd('\', '/'))
    if ($relative -eq '.' -or $relative -eq '..' -or $relative.StartsWith('..\') -or $relative.StartsWith('../') -or [IO.Path]::IsPathRooted($relative)) {
        throw "'$Path' is not a folder below '$DependencyRoot'."
    }
    return Join-Path $root ('leases\' + $relative.Replace('\', '.').Replace('/', '.'))
}

function Update-RedXeDxUiLease {
    <# Records that a restore or a build is about to use Path, an output root or a source clone under .build/dependencies/DxUi, by
       rewriting its lease file (Get-RedXeDxUiLeasePath), whose time Remove-RedXeDxUiSupersededRestores reads as the folder's last
       use. The folder need not exist yet, so a caller renews the lease before it checks, creates or uses the folder. The lease is
       written under the dependency root's mutex, which a removal holds from its decisions to its end: a removal already under way
       finishes first (the caller then finds the folder gone and restores it), and none after the lease removes the folder for the
       lease window. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][string] $Path
    )
    $dependencyRoot = $PSCmdlet.GetUnresolvedProviderPathFromPSPath((Get-RedXeDxUiDependencyRoot -RepoRoot $RepoRoot))
    $lease = Get-RedXeDxUiLeasePath -DependencyRoot $dependencyRoot -Path $PSCmdlet.GetUnresolvedProviderPathFromPSPath($Path)
    $lock = Enter-RedXeDxUiLock -Path $dependencyRoot -Purpose "a lease or a removal under '$dependencyRoot'"
    try {
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($lease))
        $now = [DateTime]::UtcNow
        [IO.File]::WriteAllText($lease, $now.ToString('o'))
        [IO.File]::SetLastWriteTimeUtc($lease, $now)
    }
    finally { Exit-RedXeDxUiLock -Lock $lock }
}

function Initialize-RedXeDxUiOutputRoot {
    <# Returns the leased, identity-checked output root. Runs the optional dependency restore and its publication under the same mutex.
       - The lease is renewed first, so no removal of superseded restores takes the root between the check and the use, even an
         older fingerprint's root revisited after its lease expired.
       - The check, the creation and the marker run under the root's own mutex: restores of one new fingerprint that start
         together (parallel builds in one checkout) all get the root instead of failing on the marker the first one writes.
       - A marker that is empty in a root holding nothing else is what a restore killed between creating and writing it leaves,
         and it is written again. Any other refusal names the root, which a person deletes when no build or restore runs. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)] $BuildIdentity,
        [scriptblock] $Restore
    )
    $output = [IO.Path]::GetFullPath((Get-RedXeDxUiOutputRoot -RepoRoot $RepoRoot -Fingerprint $BuildIdentity.Fingerprint))
    Update-RedXeDxUiLease -RepoRoot $RepoRoot -Path $output
    $lock = Enter-RedXeDxUiLock -Path $output -Purpose "the DxUi output root '$output'"
    try {
        $marker = Assert-RedXePlainOutputPath (Join-Path $output 'DxUi.build-identity.json')
        if ([IO.File]::Exists($marker) -and [IO.FileInfo]::new($marker).Length -eq 0 -and
            @([IO.Directory]::EnumerateFileSystemEntries($output)).Count -eq 1) {
            [IO.File]::Delete($marker)
        }
        try { $initialized = Initialize-DxUiOutputRoot -DependencyRoot (Get-RedXeDxUiDependencyRoot -RepoRoot $RepoRoot) -BuildIdentity $BuildIdentity }
        catch { throw "The DxUi output root '$output' cannot be used ($($_.Exception.Message)). If no build or restore is running, delete that folder and run again." }
        if ($initialized -ne $output) { throw "The DxUi output root locators disagree: '$initialized' and '$output'." }
        if ($Restore) { & $Restore $output | Out-Host }
        return $output
    }
    finally { Exit-RedXeDxUiLock -Lock $lock }
}

function Test-RedXeDxUiUsedSince {
    <# Whether Folder was used at Since or later: by its lease when it has one; otherwise (a folder an older restore left, a
       temporary clone) when it or anything in it was written since. An entry that cannot be read counts as a use. #>
    param(
        [Parameter(Mandatory)][IO.DirectoryInfo] $Folder,
        [Parameter(Mandatory)][string] $LeasePath,
        [Parameter(Mandatory)][DateTime] $Since
    )
    if ([IO.File]::Exists($LeasePath)) { return [IO.File]::GetLastWriteTimeUtc($LeasePath) -ge $Since }
    if ($Folder.LastWriteTimeUtc -ge $Since) { return $true }
    # Hidden entries (.git) count; reparse points are neither counted nor followed. The first recent entry ends the walk.
    $options = [IO.EnumerationOptions]::new()
    $options.RecurseSubdirectories = $true
    $options.AttributesToSkip = [IO.FileAttributes]::ReparsePoint
    try {
        foreach ($entry in $Folder.EnumerateFileSystemInfos('*', $options)) {
            if ($entry.LastWriteTimeUtc -ge $Since) { return $true }
        }
    }
    catch { return $true }
    return $false
}

function Remove-RedXeDxUiSupersededRestores {
    <# Removes what earlier restores left under .build/dependencies/DxUi and nothing uses any more: output roots that no resolved
       properties file names (a pin bump, a toolset or SDK update, or an older folder naming leaves the previous root behind),
       source clones of other commits, and temporary restore folders. restore-dxui.ps1 runs it after it writes its platform's
       properties, so the root each platform builds with is kept.
       - Only folders named the way RedXe's restores name them are candidates: 16- or 64-digit fingerprint roots, the older
         <commit>-api<n>-... roots, source/<commit> and source/~<hex>. Anything else in the folder is left alone.
       - A candidate used within UnusedFor (the seven-day lease window) is kept. Every restore-dxui.ps1 run, which starts every
         build.ps1 build, renews the lease of the output root and of the source clone it uses before it uses them
         (Update-RedXeDxUiLease); a Visual Studio IDE build runs no restore and renews none. A folder without a lease counts as used
         when it or anything in it was written within the window. The folder's own time does not count: a build that reuses a
         root reads it without writing its top level. The window is far longer than any build, so a root another session still
         builds with stays when a restore for another fingerprint has since replaced the properties that named it.
       - The decisions and the removals run under the dependency root's mutex, which Update-RedXeDxUiLease takes too, so a lease
         and a removal never interleave.
       - A removed folder's lease goes with it, and a lease whose folder is gone goes once it is older than the window.
       - It is best effort: a folder that cannot be removed now (a file still open) is reported and left to a later restore. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][ValidatePattern('^[0-9a-f]{40}$')][string] $Commit,
        [TimeSpan] $UnusedFor = $script:RestoreLeaseWindow
    )

    $dependencyRoot = $PSCmdlet.GetUnresolvedProviderPathFromPSPath((Get-RedXeDxUiDependencyRoot -RepoRoot $RepoRoot))
    $since = [DateTime]::UtcNow - $UnusedFor
    $lock = Enter-RedXeDxUiLock -Path $dependencyRoot -Purpose "a lease or a removal under '$dependencyRoot'"
    try {
        $named = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($propsFile in @(Get-ChildItem -LiteralPath $dependencyRoot -Filter 'DxUi.resolved*.props' -File -ErrorAction SilentlyContinue)) {
            try { [xml] $props = [IO.File]::ReadAllText($propsFile.FullName) }
            catch {
                Write-Warning "Cannot read '$($propsFile.FullName)' ($($_.Exception.Message)); no superseded DxUi restore is removed."
                return
            }
            foreach ($root in @($props.SelectNodes('/Project/PropertyGroup/DxUiConsumerOutputRoot'))) {
                [void]$named.Add([IO.Path]::GetFileName($root.InnerText.TrimEnd('\', '/')))
            }
        }
        $roots = @(Get-ChildItem -LiteralPath $dependencyRoot -Directory -ErrorAction SilentlyContinue)
        $sources = @(Get-ChildItem -LiteralPath (Join-Path $dependencyRoot 'source') -Directory -ErrorAction SilentlyContinue)
        $candidates = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($folder in $roots) {
            if ($folder.Name -cmatch '^([0-9a-f]{16}|[0-9a-f]{64}|[0-9a-f]{40}-api[0-9]+-.+)$' -and -not $named.Contains($folder.Name)) {
                [void]$candidates.Add($folder.FullName)
            }
        }
        foreach ($folder in $sources) {
            if ($folder.Name -cmatch '^([0-9a-f]{16}|[0-9a-f]{40}|~[0-9a-f]+)$' -and $folder.Name -cne $Commit -and $folder.Name -cne $Commit.Substring(0,16)) { [void]$candidates.Add($folder.FullName) }
        }
        # The leases of the folders that stay; every other lease is an orphan.
        $leases = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($folder in @($roots + $sources)) {
            $lease = Get-RedXeDxUiLeasePath -DependencyRoot $dependencyRoot -Path $folder.FullName
            if (-not $candidates.Contains($folder.FullName) -or (Test-RedXeDxUiUsedSince -Folder $folder -LeasePath $lease -Since $since)) {
                [void]$leases.Add($lease)
                continue
            }
            try {
                Remove-Item -LiteralPath $folder.FullName -Recurse -Force -ErrorAction Stop
                Write-Host "Removed the superseded DxUi restore $($folder.FullName)" -ForegroundColor DarkGray
            }
            catch {
                [void]$leases.Add($lease)
                Write-Warning "Could not remove the superseded DxUi restore '$($folder.FullName)' ($($_.Exception.Message)); a later restore tries again."
            }
        }
        foreach ($lease in @(Get-ChildItem -LiteralPath (Join-Path $dependencyRoot 'leases') -File -ErrorAction SilentlyContinue)) {
            if (-not $leases.Contains($lease.FullName) -and $lease.LastWriteTimeUtc -lt $since) {
                try { $lease.Delete() }
                catch { Write-Warning "Could not remove the DxUi restore lease '$($lease.FullName)' ($($_.Exception.Message)); a later restore tries again." }
            }
        }
    }
    finally { Exit-RedXeDxUiLock -Lock $lock }
}

function Get-RedXeDefaultCompilerHost {
    [CmdletBinding()]
    param([Runtime.InteropServices.Architecture]$OperatingSystemArchitecture = [Runtime.InteropServices.RuntimeInformation]::OSArchitecture)

    # Use the native OS host even when this PowerShell process runs under emulation.
    switch ($OperatingSystemArchitecture) {
        ([Runtime.InteropServices.Architecture]::Arm64) { return 'arm64' }
        ([Runtime.InteropServices.Architecture]::X64) { return 'x64' }
        default { return 'x86' }
    }
}

function Enter-RedXeCompilerHost {
    <# Selects the native OS compiler host for this process unless the caller already chose one, and returns the caller's
       value for Exit-RedXeCompilerHost. build.ps1 and restore-dxui.ps1 bracket all their identity, restore and build work
       with the pair, so dependency identity, restore, compilation and provenance use one host. #>
    [CmdletBinding()]
    param()
    $previous = [Environment]::GetEnvironmentVariable('PreferredToolArchitecture', 'Process')
    # PowerShell's $null reaches .NET as an empty value, which MSBuild reads as unset too.
    if ([string]::IsNullOrWhiteSpace($previous)) {
        [Environment]::SetEnvironmentVariable('PreferredToolArchitecture', (Get-RedXeDefaultCompilerHost), 'Process')
    }
    [pscustomobject]@{ Previous = $previous }
}

function Exit-RedXeCompilerHost {
    <# Restores the caller's selection that Enter-RedXeCompilerHost returned, after success and failure alike. #>
    [CmdletBinding()]
    param([Parameter(Mandatory)] [psobject] $State)
    if ($null -eq $State.Previous) {
        [Environment]::SetEnvironmentVariable('PreferredToolArchitecture', [System.Management.Automation.Language.NullString]::Value, 'Process')
    }
    else {
        [Environment]::SetEnvironmentVariable('PreferredToolArchitecture', $State.Previous, 'Process')
    }
}

function Get-RedXeRequiredMsvcFamily {
    <# The MSVC family (major.minor) that Directory.Build.props requires, as its ValidateMsvcToolsVersion target reads it. #>
    [CmdletBinding()]
    param([Parameter(Mandatory)] [string] $RepoRoot)
    [xml] $policy = Get-Content -Raw -LiteralPath (Join-Path $RepoRoot 'Directory.Build.props')
    $node = $policy.SelectSingleNode('/Project/PropertyGroup/RequiredMsvcToolsVersion')
    $family = if ($node) { [string] $node.InnerText } else { '' }
    if ($family -notmatch '^\d+\.\d+$') {
        throw "Directory.Build.props does not name a required MSVC family (RequiredMsvcToolsVersion '$family')."
    }
    $family
}

function Test-RedXeMsvcFamily {
    <# Whether a full MSVC tools version (14.52.37025) belongs to the required family (14.52); 14.520.x and 14.5.x do not. #>
    [CmdletBinding()]
    param([Parameter(Mandatory)] [string] $Required, [AllowEmptyString()] [AllowNull()] [string] $Version)
    ([string] $Version).StartsWith($Required + '.', [StringComparison]::Ordinal)
}

function Assert-RedXeDxUiNativePolicy {
    <# Refuses a pinned source whose own Build/NativeBuildPolicy.targets is not RedXe's. The build identity hashes RedXe's copy
       (Get-DxUiNativePolicyFields), but a source that has its own imports it from its Directory.Build.targets, which sets
       NativeBuildPolicyImported and so skips the copy RedXe injects through PinnedDxUiPolicy.targets: the hash attests the archive
       only while both copies are the same text. A source without one compiles under RedXe's. Line endings do not count, as in the
       hash. #>
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][string] $DxUiRoot
    )
    $relative = 'Build/NativeBuildPolicy.targets'
    $pinned = Join-Path $DxUiRoot $relative
    if (-not (Test-Path -LiteralPath $pinned -PathType Leaf)) { return }
    $read = { param([string] $Path) [IO.File]::ReadAllText($Path).Replace([string][char]13, '') }
    if ((& $read $pinned) -cne (& $read (Join-Path $RepoRoot $relative))) {
        throw "The pinned DxUi compiles its archive under its own $relative, which is not identical to RedXe's: $pinned. The DxUi build identity hashes RedXe's copy; make the shared policy file identical in both repositories before adopting this pin."
    }
}

function Find-RedXeMSBuild {
    <# The MSBuild the build runs: MSBUILD_EXE_PATH when that file exists, then msbuild.exe on PATH (a Developer PowerShell's), then
       the first x64 MSBuild of an installation vswhere reports, then a scan of the Visual Studio folders. build.ps1 hands its
       choice to vcpkg-install.ps1 and restore-dxui.ps1; run on their own, they find the same one here, so the overlay triplets and
       the DxUi identity files do not change with whichever script ran last. #>
    [CmdletBinding()]
    param()

    if ($env:MSBUILD_EXE_PATH -and (Test-Path -LiteralPath $env:MSBUILD_EXE_PATH -PathType Leaf)) {
        return $env:MSBUILD_EXE_PATH
    }

    $pathCommand = Get-Command 'msbuild.exe' -ErrorAction SilentlyContinue
    if ($pathCommand) {
        return $pathCommand.Source
    }

    $vswhereCandidates = @(
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'),
        (Join-Path $env:ProgramFiles 'Microsoft Visual Studio\Installer\vswhere.exe')
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) }

    foreach ($vswhere in $vswhereCandidates) {
        $found = & $vswhere -all -prerelease -products '*' -requires Microsoft.Component.MSBuild `
            -find 'MSBuild\**\Bin\amd64\MSBuild.exe' 2>$null
        $candidate = $found | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
        if ($candidate) {
            return $candidate
        }
    }

    $roots = @(
        (Join-Path $env:ProgramFiles 'Microsoft Visual Studio'),
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio')
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) }

    foreach ($root in $roots) {
        $candidate = Get-ChildItem -LiteralPath $root -Filter 'MSBuild.exe' -File -Recurse -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match '\\MSBuild\\Current\\Bin\\(amd64\\)?MSBuild\.exe$' } |
            Sort-Object FullName -Descending |
            Select-Object -First 1
        if ($candidate) {
            return $candidate.FullName
        }
    }

    throw 'MSBuild was not found. Install the Visual Studio Desktop development with C++ workload from .vsconfig.'
}

function Get-RedXeVisualStudioInstallation {
    <# The Visual Studio installation that holds the MSBuild the build runs: the nearest directory above MSBuildPath with
       VC\Auxiliary\Build, as MSBuild compiles with that installation's default MSVC toolset. #>
    [CmdletBinding()]
    param([Parameter(Mandatory)][string] $MSBuildPath)

    # A relative path means the caller's PowerShell location, which .NET file calls do not know.
    $path = $PSCmdlet.GetUnresolvedProviderPathFromPSPath($MSBuildPath)
    $directory = [IO.Path]::GetDirectoryName($path)
    while ($directory) {
        if ([IO.Directory]::Exists([IO.Path]::Combine($directory, 'VC', 'Auxiliary', 'Build'))) { return $directory }
        $directory = [IO.Path]::GetDirectoryName($directory)
    }
    throw "The MSBuild at '$path' is not inside a Visual Studio installation with the MSVC build tools (there is no VC\Auxiliary\Build above it). Install the Desktop development with C++ workload, or put a Visual Studio MSBuild on the build's path."
}

Export-ModuleMember -Function Read-RedXeDxUiLock, Get-RedXeDxUiSupportedApiRevision, Get-RedXeDxUiDependencyRoot, Get-RedXeDxUiSourcePath,
    Get-RedXeDxUiOutputRoot, Get-RedXeDxUiCloneSource, Restore-RedXeDxUiSource, Restore-RedXeDxUiPin, Update-RedXeDxUiLease,
    Initialize-RedXeDxUiOutputRoot, Enter-RedXeDxUiPlatformLock, Enter-RedXeDxUiLock, Exit-RedXeDxUiLock,
    Remove-RedXeDxUiSupersededRestores, Get-RedXeDefaultCompilerHost, Enter-RedXeCompilerHost, Exit-RedXeCompilerHost,
    Get-RedXeRequiredMsvcFamily, Test-RedXeMsvcFamily, Assert-RedXeDxUiNativePolicy, Find-RedXeMSBuild, Get-RedXeVisualStudioInstallation
