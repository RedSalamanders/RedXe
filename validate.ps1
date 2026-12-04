<#
.SYNOPSIS
Runs the compiler-free RedXe validation used by pull requests.
.PARAMETER Base
Git comparison base for the changelog check. Defaults to origin/main.
.PARAMETER EngineRoot
Shared CI engine checkout. Defaults to this repository's pinned .ci-engine.
.PARAMETER Platform
The CI adapter's selected platform for project context.
.PARAMETER DevelopmentEngine
Use a development engine for local compiler-free validation.
#>
[CmdletBinding()]
param(
    [string]$Base = 'origin/main',
    [string]$EngineRoot = (Join-Path $PSScriptRoot '.ci-engine'),
    [ValidateSet('x64','ARM64')][string]$Platform = 'x64',
    [switch]$DevelopmentEngine
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$EngineRoot = [IO.Path]::GetFullPath($EngineRoot)
Import-Module (Join-Path $EngineRoot 'Tools/Modules/Ci.Policy.psm1') -Scope Local -ErrorAction Stop
Import-Module (Join-Path $EngineRoot 'Tools/Modules/Ci.Project.psm1') -Scope Local -ErrorAction Stop
$context = New-CiProjectContext -Root $PSScriptRoot -EngineRoot $EngineRoot -Phase Static -Platform $Platform -DevelopmentEngine:$DevelopmentEngine

function Test-NativeChromeResources {
    $root = Join-Path $PSScriptRoot 'RedXe'
    $encoding = [Text.UTF8Encoding]::new($false, $true)

    $utf8Pragma = [regex]::new('(?m)^#pragma[ \t]+code_page\(65001\)[ \t]*\r?$')
    function Read-StringTable([string]$Path, [switch]$Source, [switch]$Included) {
        $text = [IO.File]::ReadAllText($Path, $encoding)
        if (-not $Included -and -not $utf8Pragma.IsMatch($text)) {
            throw "$Path needs the UTF-8 resource code page."
        }
        $entries = [Collections.Generic.Dictionary[string, string]]::new([StringComparer]::Ordinal)
        $tables = [regex]::Matches($text, '(?ms)^STRINGTABLE[ \t]*\r?\n[ \t]*BEGIN[ \t]*\r?\n(?<body>.*?)^[ \t]*END[ \t]*\r?$')
        foreach ($table in $tables) {
            foreach ($line in ($table.Groups['body'].Value -split '\r?\n')) {
                $entry = $line.Trim()
                if (-not $entry -or $entry.StartsWith('//')) { continue }
                if ($entry -cnotmatch '^(?<id>IDS_[A-Z0-9_]+)\s+"(?<text>(?:[^"]|"")*)"$') {
                    throw "Invalid STRINGTABLE entry in $Path. $entry"
                }
                $id = $Matches.id
                $value = $Matches.text
                if ($value -cmatch '%(?:[-+#0]*(?:\d+|\*)?(?:\.(?:\d+|\*))?(?:hh|h|ll|l|I64|I32|I)?[sSdiuxXfcC])') {
                    throw "$Path has a printf placeholder in $id."
                }
                $tokens = [Collections.Generic.List[string]]::new()
                $indexes = [Collections.Generic.HashSet[int]]::new()
                foreach ($token in [regex]::Matches($value, '\{\{|\}\}|\{(?<index>0|[1-9][0-9]*)(?::[^{}]+)?\}|[{}]')) {
                    if ($token.Value -cin '{{','}}') { continue }
                    if (-not $token.Groups['index'].Success) {
                        throw "$Path has an invalid positional placeholder in $id."
                    }
                    $index = [int]$token.Groups['index'].Value
                    if ($Source -and -not $indexes.Contains($index) -and $index -ne $indexes.Count) {
                        throw "$Path introduces $($token.Value) out of argument order in $id."
                    }
                    [void]$indexes.Add($index)
                    $tokens.Add($token.Value)
                }
                if (-not $entries.TryAdd($id, (($tokens | Sort-Object -CaseSensitive) -join '|'))) {
                    throw "$Path defines $id twice."
                }
            }
        }
        if (-not $entries.Count) { throw "$Path has no STRINGTABLE entries." }
        return ,$entries
    }

    $base = Read-StringTable (Join-Path $root 'ChromeStrings.rc2') -Source -Included
    foreach ($entry in @(
        @{ Path = (Join-Path $root 'RedXe.rc'); Include = '#include "ChromeStrings.rc2"' },
        @{ Path = (Join-Path $PSScriptRoot 'RedXeLauncher/RedXeLauncher.rc'); Include = '#include "../RedXe/ChromeStrings.rc2"' },
        @{ Path = (Join-Path $PSScriptRoot 'Tests/HostPluginTests/HostPluginTests.rc'); Include = '#include "../../RedXe/ChromeStrings.rc2"' }
    )) {
        $parent = [IO.File]::ReadAllText($entry.Path, $encoding)
        $pragma = $utf8Pragma.Match($parent)
        $include = $parent.IndexOf($entry.Include, [StringComparison]::Ordinal)
        if (-not $pragma.Success -or $include -lt ($pragma.Index + $pragma.Length)) {
            throw "$($entry.Path) must include the shared resource strings after its UTF-8 code page pragma."
        }
        if ($parent -notmatch '(?m)^#include "[^\r\n]*Lang/fr-FR/Strings\.rc"\s*$') {
            throw "$($entry.Path) must compile the French resource table."
        }
    }
    $ids = [Collections.Generic.Dictionary[string, int]]::new([StringComparer]::Ordinal)
    $values = [Collections.Generic.HashSet[int]]::new()
    $definitions = [IO.File]::ReadAllText((Join-Path $root 'resource.h'), $encoding)
    foreach ($match in [regex]::Matches($definitions, '(?m)^#define\s+(?<id>IDS_[A-Z0-9_]+)\s+(?<value>[0-9]+)[ \t]*\r?$')) {
        $number = [int]$match.Groups['value'].Value
        if ($number -lt 1 -or $number -gt 65535 -or -not $values.Add($number) -or -not $ids.TryAdd($match.Groups['id'].Value, $number)) {
            throw "Invalid or duplicate resource identifier $($match.Value)."
        }
    }
    foreach ($id in $base.Keys) {
        if (-not $ids.ContainsKey($id)) { throw "$id lacks a resource.h definition." }
    }
    foreach ($id in $ids.Keys) {
        if (-not $base.ContainsKey($id)) { throw "$id lacks a base string." }
    }
    $sources = @($root, (Join-Path $PSScriptRoot 'RedXeLauncher'), (Join-Path $PSScriptRoot 'Common'))
    foreach ($file in Get-ChildItem -LiteralPath $sources -File | Where-Object { $_.Extension -in '.cpp','.h' -and $_.Name -cne 'resource.h' }) {
        $text = [IO.File]::ReadAllText($file.FullName, $encoding)
        foreach ($match in [regex]::Matches($text, '\bIDS_[A-Z0-9_]+\b')) {
            if (-not $base.ContainsKey($match.Value)) { throw "$($file.Name) uses an undefined base string $($match.Value)." }
        }
    }
    $trayResources = [IO.File]::ReadAllText((Join-Path $root 'RedXe.rc'), $encoding)
    $menu = [regex]::Match($trayResources, '(?ms)^IDR_TRAY_MENU[ \t]+MENU\s+BEGIN\s+POPUP\s+"[^"\r\n]+"\s+BEGIN\r?\n(?<body>.*?)^[ \t]+END\s+END\b')
    $items = @($menu.Groups['body'].Value.Trim() -split '\r?\n')
    $commands = @('IDM_TRAY_EDIT_SETTINGS', 'IDM_TRAY_EXIT')
    $mnemonics = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    if (!$menu.Success -or $items.Count -ne 3 -or $items[1].Trim() -cne 'MENUITEM SEPARATOR') {
        throw 'RedXe.rc must define the tray popup with Edit settings and Exit separated by a divider.'
    }
    for ($index = 0; $index -lt $commands.Count; ++$index) {
        if ($items[2 * $index] -cnotmatch '^\s*MENUITEM\s+"(?<label>[^"\r\n]+)"\s*,\s*(?<id>IDM_[A-Z_]+)\s*$' -or $Matches.id -cne $commands[$index]) {
            throw "RedXe.rc is missing the tray command $($commands[$index])."
        }
        $accelerators = [regex]::Matches($Matches.label.Replace('&&', ''), '&(?<key>[\p{L}\p{N}])')
        if ($accelerators.Count -ne 1 -or !$mnemonics.Add($accelerators[0].Groups['key'].Value)) {
            throw "RedXe.rc must have one distinct tray mnemonic for $($commands[$index])."
        }
    }
    $languages = Join-Path $root 'Lang'
    if (Test-Path -LiteralPath $languages -PathType Container) {
        foreach ($file in Get-ChildItem -LiteralPath $languages -Recurse -Filter '*.rc' -File) {
            $translation = Read-StringTable $file.FullName
            foreach ($id in $translation.Keys) {
                if (-not $base.ContainsKey($id) -or $translation[$id] -cne $base[$id]) {
                    throw "$($file.Name) has an unknown string or changed placeholder signature for $id."
                }
            }
        }
    }
    Write-Host "PASS RedXe resource strings ($($base.Count) base entries)."
}

$previous = [Environment]::GetEnvironmentVariable('CI_NATIVE_BUILDS_DISABLED', 'Process')
try {
    $env:CI_NATIVE_BUILDS_DISABLED = 'true'
    Test-CiProjectConfiguration $context
    & (Join-Path $EngineRoot 'Tools/Test-Workflows.ps1') -Root $PSScriptRoot
    $baseCommit = Resolve-CiCommit $PSScriptRoot $Base
    Import-Module (Join-Path $EngineRoot 'Tools/Modules/Ci.Dependencies.psm1') -Scope Local -ErrorAction Stop
    Test-CiVcpkgBaselineMovement -Root $PSScriptRoot -Base $baseCommit
    & (Join-Path $EngineRoot 'Tools/Test-MemberNaming.ps1') -Root $PSScriptRoot
    Invoke-CiProjectScript -Context $context -Script 'Tools/Test-Changelog.ps1' -Arguments @('-Base', $baseCommit)
    Invoke-CiProjectScript -Context $context -Script 'validate-skills.ps1' -Arguments @()
    Invoke-CiProjectScript -Context $context -Script 'validate-specs.ps1' -Arguments @()
    Test-NativeChromeResources
    if ($IsWindows) { & (Join-Path $EngineRoot 'Tools/Invoke-Formatting.ps1') -Root $PSScriptRoot -Base $baseCommit }
}
finally {
    [Environment]::SetEnvironmentVariable('CI_NATIVE_BUILDS_DISABLED', $(if ($null -eq $previous) { [NullString]::Value } else { $previous }), 'Process')
}
