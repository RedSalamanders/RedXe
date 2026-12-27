Set-StrictMode -Version Latest

function Assert-RedXePlainOutputPath {
    param([Parameter(Mandatory)][string] $Path)
    $Path = [IO.Path]::GetFullPath($Path)
    for ($cursor = $Path; $cursor; $cursor = [IO.Path]::GetDirectoryName($cursor)) {
        try { $attributes = [IO.File]::GetAttributes($cursor) }
        catch [IO.FileNotFoundException] { continue }
        catch [IO.DirectoryNotFoundException] { continue }
        if ($attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Reparse path refused: $cursor" }
    }
    return $Path
}

function Write-RedXeAtomicText {
    param([Parameter(Mandatory)][string] $Path, [Parameter(Mandatory)][AllowEmptyString()][string] $Text,
        [string] $StagingDirectory = (Split-Path -Parent $Path))

    # The caller selects an owned destination. Keep the staging file on the same volume.
    $Path = Assert-RedXePlainOutputPath $Path
    $staged = Join-Path (Assert-RedXePlainOutputPath $StagingDirectory) ([IO.Path]::GetRandomFileName())
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes($Text)
    $stream = [IO.File]::Open($staged, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try {
        try {
            $stream.Write($bytes, 0, $bytes.Length)
            $stream.Flush($true)
        } finally { $stream.Dispose() }
        [IO.File]::Move($staged, $Path, $true)
    } finally { [IO.File]::Delete($staged) }
}

Export-ModuleMember -Function Assert-RedXePlainOutputPath, Write-RedXeAtomicText
