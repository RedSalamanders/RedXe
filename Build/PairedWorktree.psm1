Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot '../.ci-engine/Tools/Modules/Ci.Policy.psm1') -ErrorAction Stop

function Get-CommonGitDirectory([string] $Tree) {
    $directory = git -C $Tree rev-parse --path-format=absolute --git-common-dir 2>$null
    if ($LASTEXITCODE -ne 0) { throw "Could not identify the Git repository at $Tree." }
    return [IO.Path]::GetFullPath($directory)
}

function Add-RedXePairedWorktree {
    param([string] $Repository, [string] $RunRoot, [ValidateSet('A','B')][string] $Role, [string] $Source,
          [Collections.Generic.List[object]] $Ownership)
    $commit = git -C $Repository rev-parse --verify --end-of-options "$Source^{commit}" 2>$null
    if ($LASTEXITCODE -ne 0) { throw "Could not resolve $Source to a commit in $Repository." }
    $tree = Assert-CiContainedPath -Root $RunRoot -Path (Join-Path $RunRoot $Role)
    if (Test-Path -LiteralPath $tree) { throw "The paired build path already exists: $tree" }
    $registered = @(git -C $Repository worktree list --porcelain)
    if ($LASTEXITCODE -ne 0 -or $registered -contains ('worktree ' + $tree.Replace('\', '/'))) {
        throw "The paired build path could not be reserved: $tree"
    }
    # Record the attempted path before Git creates it. A failure may leave a fully registered checkout behind.
    $Ownership.Add([pscustomobject]@{ path = $tree; source = $commit; commonDirectory = (Get-CommonGitDirectory $Repository) })
    git -C $Repository -c core.longpaths=true worktree add --quiet --detach $tree $commit
    if ($LASTEXITCODE -ne 0) { throw "Could not check out $Role at $commit." }
    return $tree
}

function Remove-RedXePairedWorktree {
    param([string] $Repository, [string] $RunRoot, [pscustomobject] $Record, [switch] $Retain)
    $status = [ordered]@{ path = $Record.path; source = $Record.source; status = 'retained'; reason = '' }
    try {
        $tree = Assert-CiContainedPath -Root $RunRoot -Path $Record.path
        if (!(Test-Path -LiteralPath $tree)) {
            $status.status = 'absent'
            return $status
        }
        if ($Retain) { throw 'Retention requested.' }
        if (!(Test-Path -LiteralPath (Join-Path $tree '.git') -PathType Leaf) -or
            (Get-CommonGitDirectory $tree) -ine $Record.commonDirectory -or
            (Get-CommonGitDirectory $Repository) -ine $Record.commonDirectory) {
            throw 'The path is no longer the paired repository worktree.'
        }
        $head = git -C $tree rev-parse --verify HEAD
        if ($LASTEXITCODE -ne 0 -or $head -cne $Record.source) { throw 'The checkout revision changed.' }
        git -C $tree symbolic-ref -q HEAD | Out-Null
        if ($LASTEXITCODE -ne 1) { throw 'The checkout is no longer detached.' }
        $changes = @(git -C $tree status --porcelain --untracked-files=normal)
        if ($LASTEXITCODE -ne 0 -or $changes.Count) { throw 'The checkout is dirty or could not be inspected.' }
        $engine = Assert-CiContainedPath -Root $tree -Path (Join-Path $tree '.ci-engine')
        $engineGit = Assert-CiContainedPath -Root $tree -Path (Join-Path $engine '.git')
        if (Test-Path -LiteralPath $engineGit) {
            if (!(Test-Path -LiteralPath $engineGit -PathType Container) -or (Get-CommonGitDirectory $engine) -ine $engineGit) {
                throw 'The nested engine checkout refers to an external Git directory.'
            }
            $engineChanges = @(git -C $engine status --porcelain --untracked-files=normal)
            if ($LASTEXITCODE -ne 0 -or $engineChanges.Count) { throw 'The nested engine checkout is dirty or could not be inspected.' }
        }

        # Git rechecks the registration and cleanliness and refuses a worktree someone locked.
        $removal = @(git -C $Repository worktree remove $tree 2>&1)
        if ($LASTEXITCODE -ne 0) { throw ($removal -join ' ') }
        $status.status = 'removed'
    } catch {
        $status.reason = $_.Exception.Message
    }
    return $status
}

Export-ModuleMember -Function Add-RedXePairedWorktree, Remove-RedXePairedWorktree
