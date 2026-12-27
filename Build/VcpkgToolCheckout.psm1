# Prepares the complete checkout for the pinned DxUi vcpkg-install.ps1. This consumer bootstrap is unnecessary once
# the pin provides its own complete-clone installer. ASCII only; parses in Windows PowerShell 5.1.
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'AtomicOutput.psm1') -Scope Local -ErrorAction Stop

function Initialize-VcpkgToolCheckout {
    <#
    .SYNOPSIS
    Makes ToolRoot a complete, clean vcpkg checkout at the commit a vcpkg-tool.json names.
    .DESCRIPTION
    A DxUi installer pinned before 2026-11-19 clones vcpkg with --filter=blob:none unless <OutputRoot>\vcpkg-tool
    already is a clean checkout of the repository and commit its vcpkg-tool.json names, which it then reuses. vcpkg
    extracts each versioned port with git read-tree and checkout-index in an environment that holds only
    GIT_INDEX_FILE. Without SystemRoot that Git resolves no host, so a blob a partial clone left on the server fails
    the restore with "Could not resolve host: github.com". Call this with that installer's <OutputRoot>\vcpkg-tool
    before running it: it clones completely, or completes an earlier partial clone in place, and checks out the
    pinned commit. A fresh clone is published only after checkout. Failure removes only that attempt's staging directory.
    .PARAMETER ToolIdentityPath
    The vcpkg-tool.json that names the vcpkg repository URL and full commit.
    .PARAMETER ToolRoot
    The managed vcpkg checkout directory, for example <OutputRoot>\vcpkg-tool.
    .OUTPUTS
    None. Git progress goes to the host; failures throw.
    #>
    [CmdletBinding()]
    param([Parameter(Mandatory)][string]$ToolIdentityPath, [Parameter(Mandatory)][string]$ToolRoot)
    $identity = Get-Content -Raw -LiteralPath $ToolIdentityPath | ConvertFrom-Json
    $repository = [string]$identity.repository
    $commit = ([string]$identity.commit).ToLowerInvariant()
    if ([string]::IsNullOrWhiteSpace($repository) -or $commit -notmatch '^[0-9a-f]{40}$') {
        throw "$ToolIdentityPath must contain a repository URL and a full 40-character commit hash."
    }
    $ErrorActionPreference = 'Stop'
    $root = Assert-RedXePlainOutputPath $ToolRoot
    $checkout = $root
    $stage = $null
    try {
        $gitDirectory = Assert-RedXePlainOutputPath (Join-Path $root '.git')
        if (-not [IO.Directory]::Exists($gitDirectory)) {
            if (Test-Path -LiteralPath $root) { throw "The managed vcpkg path exists but is not a Git checkout: $root" }
            $parent = Split-Path -Parent $root
            $candidate = Join-Path $parent ('~v' + [guid]::NewGuid().ToString('N').Substring(0, 12))
            $null = New-Item -ItemType Directory -Path $candidate
            $stage = $candidate
            $checkout = $stage
            Write-Host "Cloning the complete vcpkg checkout for $root" -ForegroundColor Cyan
            # Set only this managed checkout: deep output roots may exceed the traditional Win32 path limit.
            & git.exe clone -c core.longpaths=true --no-checkout $repository $checkout
            if ($LASTEXITCODE -ne 0) { throw "git clone failed with exit code $LASTEXITCODE." }
        } else {
            $origin = & git.exe -C $checkout remote get-url origin
            if ($LASTEXITCODE -ne 0 -or ([string]$origin).TrimEnd('/') -ne $repository.TrimEnd('/')) {
                throw "The managed vcpkg checkout does not use the pinned repository: $repository"
            }
            # Clear the filter only once every object is local. An interrupted repair is retried.
            if (& git.exe -C $checkout config --get remote.origin.partialclonefilter) {
                Write-Host "Completing the partial vcpkg clone in $checkout" -ForegroundColor Cyan
                if ((& git.exe -C $checkout rev-parse --is-shallow-repository) -eq 'true') {
                    & git.exe -C $checkout fetch --unshallow origin
                    if ($LASTEXITCODE -ne 0) { throw "Unable to unshallow the managed vcpkg checkout (exit code $LASTEXITCODE)." }
                }
                & git.exe -C $checkout fetch --refetch --no-filter origin
                if ($LASTEXITCODE -ne 0) { throw "Unable to complete the managed vcpkg checkout (exit code $LASTEXITCODE)." }
                & git.exe -C $checkout config --unset-all remote.origin.partialclonefilter
                & git.exe -C $checkout config --unset-all remote.origin.promisor
            }
        }
        # A fresh --no-checkout clone needs the worktree populated even if HEAD already names the pin.
        if ($stage -or (& git.exe -C $checkout rev-parse --verify --quiet HEAD) -ne $commit) {
            if (-not (& git.exe -C $checkout rev-parse --verify --quiet "$commit^{commit}")) {
                & git.exe -C $checkout fetch origin $commit
                if ($LASTEXITCODE -ne 0) { throw "Unable to fetch pinned vcpkg commit $commit." }
            }
            & git.exe -C $checkout checkout --detach --quiet $commit
            if ($LASTEXITCODE -ne 0) { throw "Unable to check out pinned vcpkg commit $commit." }
        }
        if ($stage) {
            [IO.Directory]::Move($stage, $root)
            $stage = $null
        }
    } finally {
        if ($stage) {
            try {
                $owned = Assert-RedXePlainOutputPath $stage
                if ([IO.Path]::GetDirectoryName($owned) -ine [IO.Path]::GetDirectoryName($root)) { throw 'Invalid vcpkg staging directory.' }
                # Git marks pack files read-only. Clear that bit only on files in this attempt's own object store.
                $packRoot = Assert-RedXePlainOutputPath (Join-Path $owned '.git/objects/pack')
                if ([IO.Directory]::Exists($packRoot)) {
                    foreach ($pack in Get-ChildItem -LiteralPath $packRoot -File -Force) {
                        if ($pack.IsReadOnly -and -not ($pack.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                            $pack.IsReadOnly = $false
                        }
                    }
                }
                [IO.Directory]::Delete($owned, $true)
            } catch { Write-Warning "Could not remove the failed vcpkg stage '$stage': $($_.Exception.Message)" }
        }
    }
    $global:LASTEXITCODE = 0
}

Export-ModuleMember -Function Initialize-VcpkgToolCheckout
