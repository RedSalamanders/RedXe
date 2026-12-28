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

function Publish-RedXeStagedFile {
    param([Parameter(Mandatory)][string] $StagedPath, [Parameter(Mandatory)][string] $Path)

    $StagedPath = Assert-RedXePlainOutputPath $StagedPath
    $Path = Assert-RedXePlainOutputPath $Path
    if ([IO.Path]::GetPathRoot($StagedPath) -ine [IO.Path]::GetPathRoot($Path)) {
        throw 'Atomic publication requires staging on the destination volume.'
    }
    for ($attempt = 1; ; $attempt++) {
        try {
            if ([IO.File]::Exists($Path)) { [IO.File]::Replace($StagedPath, $Path, [NullString]::Value) }
            else { [IO.File]::Move($StagedPath, $Path) }
            return
        }
        catch [IO.IOException] {
            if ($attempt -ge 10 -or ($_.Exception.GetBaseException().HResult -band 0xffff) -notin @(2, 32, 33, 80, 183)) { throw }
            Start-Sleep -Milliseconds 100
        }
    }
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
        Publish-RedXeStagedFile -StagedPath $staged -Path $Path
    } finally { [IO.File]::Delete($staged) }
}

Export-ModuleMember -Function Assert-RedXePlainOutputPath, Publish-RedXeStagedFile, Write-RedXeAtomicText
