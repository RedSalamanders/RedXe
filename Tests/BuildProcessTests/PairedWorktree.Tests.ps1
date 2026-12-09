[CmdletBinding()]param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$project = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Import-Module (Join-Path $project '.ci-engine/Tools/Modules/Ci.Policy.psm1') -ErrorAction Stop
Import-Module (Join-Path $project 'Build/PairedWorktree.psm1') -ErrorAction Stop
$fixture = Assert-CiContainedPath (Join-Path $project '.build') (Join-Path $project ".build/paired-worktree-tests/$([guid]::NewGuid().ToString('N'))")
$repo = Join-Path $fixture 'repo'
$run = Join-Path $fixture 'run'
$foreign = Join-Path $fixture 'foreign'
[void][IO.Directory]::CreateDirectory($repo)
[void][IO.Directory]::CreateDirectory($run)
try {
    git -C $repo init --quiet
    'fixture' | Set-Content -LiteralPath (Join-Path $repo 'readme.txt')
    @('ignored/', '.ci-engine/') | Set-Content -LiteralPath (Join-Path $repo '.gitignore')
    git -C $repo add --all
    git -C $repo -c user.name='RedXe fixture' -c user.email='fixture@example.invalid' -c commit.gpgsign=false commit --quiet -m initial
    if ($LASTEXITCODE -ne 0) { throw 'Could not commit the paired-worktree fixture.' }
    $source = git -C $repo rev-parse HEAD
    git -C $repo branch fixture-source $source
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the paired fixture branch.' }
    git -C $repo worktree add --quiet --detach $foreign $source
    if ($LASTEXITCODE -ne 0) { throw 'Could not prepare an unrelated worktree.' }

    $owned = [Collections.Generic.List[object]]::new()
    $a = Add-RedXePairedWorktree $repo $run A HEAD $owned
    $b = Add-RedXePairedWorktree $repo $run B fixture-source $owned
    if ($owned[0].source -cne $source -or $owned[1].source -cne $source) { throw 'The paired ownership record did not capture the resolved commits.' }
    [void][IO.Directory]::CreateDirectory((Join-Path $a 'ignored'))
    'ignored build output' | Set-Content -LiteralPath (Join-Path $a 'ignored/log.txt')
    $log = Join-Path $run 'case.log'
    'retained evidence' | Set-Content -LiteralPath $log
    $engine = Join-Path $a '.ci-engine'
    git init --quiet $engine
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the nested engine fixture.' }
    'fixture engine' | Set-Content -LiteralPath (Join-Path $engine 'engine.txt')
    if ((Remove-RedXePairedWorktree $repo $run $owned[0]).status -ne 'retained') { throw 'A dirty nested engine was removed.' }
    git -C $engine add -- engine.txt
    git -C $engine -c user.name='RedXe fixture' -c user.email='fixture@example.invalid' -c commit.gpgsign=false commit --quiet -m engine
    if ($LASTEXITCODE -ne 0) { throw 'Could not commit the nested engine fixture.' }
    foreach ($record in $owned) {
        if ((Remove-RedXePairedWorktree $repo $run $record).status -ne 'removed') { throw "Could not remove the clean owned worktree $($record.path)." }
    }
    if ((Test-Path -LiteralPath $a) -or (Test-Path -LiteralPath $b) -or !(Test-Path -LiteralPath $log)) { throw 'Normal cleanup lost the wrong files.' }

    $owned.Clear()
    $a = Add-RedXePairedWorktree $repo $run A $source $owned
    'pre-existing B' | Set-Content -LiteralPath $b
    $failed = $false
    try { $null = Add-RedXePairedWorktree $repo $run B $source $owned } catch { $failed = $true }
    if (!$failed -or $owned.Count -ne 1 -or (Remove-RedXePairedWorktree $repo $run $owned[0]).status -ne 'removed' -or
        (Get-Content -LiteralPath $b -Raw).Trim() -ne 'pre-existing B') { throw 'Partial creation touched an unrelated path.' }

    $owned.Clear()
    $a = Add-RedXePairedWorktree $repo $run A $source $owned
    if ((Remove-RedXePairedWorktree $repo $run $owned[0] -Retain).reason -ne 'Retention requested.') { throw 'Explicit retention was ignored.' }
    'dirty' | Set-Content -LiteralPath (Join-Path $a 'untracked.txt')
    if ((Remove-RedXePairedWorktree $repo $run $owned[0]).status -ne 'retained') { throw 'A dirty tree was removed.' }
    Remove-Item -LiteralPath (Join-Path $a 'untracked.txt')
    git -C $repo worktree lock $a
    if ($LASTEXITCODE -ne 0 -or (Remove-RedXePairedWorktree $repo $run $owned[0]).status -ne 'retained') { throw 'A locked tree was removed.' }
    git -C $repo worktree unlock $a
    try { throw 'simulated benchmark failure' } catch {
        if ((Remove-RedXePairedWorktree $repo $run $owned[0]).status -ne 'removed') { throw 'Failure cleanup did not retire the clean tree.' }
    }
    if (!(Test-Path -LiteralPath (Join-Path $foreign 'readme.txt')) -or !(Test-Path -LiteralPath $log)) { throw 'Cleanup touched foreign work or evidence.' }
    Write-Host 'PASS paired worktree commit resolution, nested cleanup, failure, retention, and ownership.'
} finally {
    $verified = Assert-CiContainedPath (Join-Path $project '.build') $fixture
    Remove-Item -LiteralPath $verified -Recurse -Force
}
