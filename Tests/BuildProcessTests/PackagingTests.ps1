[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'ASan Debug')][string] $Configuration = 'Debug',
    [ValidateSet('x64', 'ARM64')][string] $Platform = 'x64'
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Import-Module (Join-Path $repo 'Build\Versioning.psm1') -Force
Import-Module (Join-Path $repo 'Build\Package.psm1') -Force
Import-Module (Join-Path $repo 'Build\Winget.psm1') -Force
Import-Module (Join-Path $repo 'Build\AtomicOutput.psm1') -Scope Local

$fixtureParent = [IO.Path]::GetFullPath((Join-Path $repo '.build\BuildProcessTests'))
$fixture = Join-Path $fixtureParent ('Packaging-' + [guid]::NewGuid().ToString('N'))
$registryRoot = "HKCU:\Software\RedSalamanders\RedXePackagingTests-$([guid]::NewGuid().ToString('N'))"
[void](New-Item -ItemType Directory -Path $fixture -Force)

function Get-RunValue([string] $Root) {
    $item = Get-ItemProperty -LiteralPath (Join-Path $Root 'Run') -ErrorAction SilentlyContinue
    if ($item -and $item.PSObject.Properties["RedXe"]) { return [string] $item.RedXe }
    return $null
}

# -Naming lists text the failure message must contain (the binary or file a failure has to name).
function Reject([string] $Scenario, [scriptblock] $Action, [string[]] $Naming = @()) {
    $message = $null
    try { & $Action } catch { $message = $_.Exception.Message }
    if ($null -eq $message) { throw "Accepted: $Scenario" }
    foreach ($fragment in $Naming) {
        if (-not $message.Contains($fragment)) { throw "Rejected $Scenario without naming '$fragment': $message" }
    }
    Write-Host "PASS rejects $Scenario"
}

try {
    $receiptRoot = Join-Path $fixture 'publication'
    [void][IO.Directory]::CreateDirectory($receiptRoot)
    $receipt = Join-Path $receiptRoot 'test.sha256'
    Write-RedXeAtomicText $receipt 'previous'
    $reader = [IO.File]::Open($receipt, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    try {
        $wait = [Diagnostics.Stopwatch]::StartNew()
        Reject 'an output held past the sharing retry limit' { Write-RedXeAtomicText $receipt 'next' }
        if ($wait.ElapsedMilliseconds -lt 800 -or [IO.File]::ReadAllText($receipt) -cne 'previous' -or
            @(Get-ChildItem -LiteralPath $receiptRoot -Force).Count -ne 1) {
            throw 'Publication did not honor the retry budget, existing bytes, or stage ownership.'
        }
    } finally { $reader.Dispose() }
    Write-RedXeAtomicText $receipt 'next'
    if ([IO.File]::ReadAllText($receipt) -cne 'next') { throw 'Releasing the output did not allow publication.' }
    Write-Host 'PASS bounded publication retry preserves the prior output on failure and succeeds after release'

    # Versioning: the header is the single source of major.minor; callers supply the build number.
    $version = Get-RedXeVersion -RepoRoot $repo -BuildNumber 183
    if ($version.Version -ne "$($version.Major).$($version.Minor).183" -or $version.FileVersion -ne "$($version.Version).0") { throw 'Get-RedXeVersion shape' }
    if ((Get-RedXeVersion -RepoRoot $repo).Build -ne 0) { throw 'Get-RedXeVersion without a build number must report 0.' }
    # The default build number is the commit count of HEAD (0 when this checkout itself is shallow); an explicit
    # number always wins.
    $commitCount = if ((git -C $repo rev-parse --is-shallow-repository) -eq 'true') { 0 } else { [int] (git -C $repo rev-list --count HEAD) }
    if ((Get-RedXeDefaultBuildNumber -RepoRoot $repo -WarningAction SilentlyContinue) -ne $commitCount) { throw 'Default build number is not the commit count.' }
    if ((Resolve-RedXeBuildNumber -RepoRoot $repo -WarningAction SilentlyContinue) -ne $commitCount -or (Resolve-RedXeBuildNumber -RepoRoot $repo -Requested 7) -ne 7) { throw 'Resolve-RedXeBuildNumber' }
    # A source archive extracted inside another checkout (this fixture sits inside the repository's .build) must not
    # borrow the enclosing repository's count.
    $nested = Join-Path $fixture 'extracted-archive'
    [void](New-Item -ItemType Directory -Path $nested)
    $nestedWarnings = @()
    if ((Get-RedXeDefaultBuildNumber -RepoRoot $nested -WarningVariable nestedWarnings -WarningAction SilentlyContinue) -ne 0 -or $nestedWarnings.Count -ne 1) {
        throw 'A directory that is not the root of a checkout must yield 0 with a warning.'
    }
    # A shallow clone would count 1: it must also yield 0 rather than a truncated version.
    $shallow = Join-Path $fixture 'shallow-clone'
    git clone --quiet --depth 1 ("file:///" + $repo.Replace('\', '/')) $shallow 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0 -or (git -C $shallow rev-parse --is-shallow-repository) -ne 'true') { throw 'Could not create the shallow-clone fixture.' }
    $shallowWarnings = @()
    if ((Get-RedXeDefaultBuildNumber -RepoRoot $shallow -WarningVariable shallowWarnings -WarningAction SilentlyContinue) -ne 0 -or $shallowWarnings.Count -ne 1 -or $shallowWarnings[0] -notmatch 'Shallow') {
        throw 'A shallow clone must yield 0 with a shallow-clone warning.'
    }
    $parsed = ConvertTo-RedXePackageVersion -Version ' 1.0.42 '
    if ($parsed.Version -ne '1.0.42' -or $parsed.Build -ne 42) { throw 'ConvertTo-RedXePackageVersion' }
    Reject 'a four-part version' { ConvertTo-RedXePackageVersion -Version '1.0.42.0' }
    Reject 'a v-prefixed version' { ConvertTo-RedXePackageVersion -Version 'v1.0.42' }
    Write-Host 'PASS versioning'

    # Package layout: every catalogued plugin ships; build artifacts, tests, and the Zoom SDK never do.
    $modules = Get-RedXeBundledPluginModules -RepoRoot $repo
    if ($modules -notcontains 'MatrixRain.dll' -or $modules -notcontains 'zoom.action.dll') { throw 'Bundled plugin catalog was not read.' }
    $required = Get-RedXePackageRequiredEntries -RepoRoot $repo
    foreach ($license in 'libfyaml-LICENSE.txt', 'libfyaml-xxHash-LICENSE.txt', 'Unicode-LICENSE.txt', 'WHATWG-LICENSE.txt') {
        if ("DxUi-licenses/$license" -cnotin $required) { throw "DxUi notice missing from required entries: $license" }
    }
    $noticeDirectory = Join-Path $fixture 'dxui-notices'
    [void][IO.Directory]::CreateDirectory($noticeDirectory)
    $licenseName = 'libfyaml-xxHash-LICENSE.txt'
    $licensePath = Join-Path $noticeDirectory $licenseName
    $noticePath = Join-Path $noticeDirectory 'THIRD-PARTY-NOTICES.md'
    [IO.File]::WriteAllText($licensePath, 'xxHash test license bytes')
    [IO.File]::WriteAllText($noticePath, "[xxHash license]($licenseName)")
    $expectedNoticeHashes = @{ $licenseName = (Get-FileHash -LiteralPath $licensePath).Hash }
    $packageModule = Get-Module Package
    & $packageModule { Assert-RedXeDxUiNotices $args[0] $args[1] } $noticeDirectory $expectedNoticeHashes
    [IO.File]::WriteAllText($noticePath, '[xxHash license](ThirdParty/libfyaml/0.9.4/LICENSE-xxHash.txt)')
    Reject 'a broken relative DxUi license link' {
        & $packageModule { Assert-RedXeDxUiNotices $args[0] $args[1] } $noticeDirectory $expectedNoticeHashes
    } -Naming @('unresolved license link', 'LICENSE-xxHash.txt')
    [IO.File]::WriteAllText($noticePath, "[xxHash license]($licenseName)")
    Add-Content -LiteralPath $licensePath 'changed'
    Reject 'changed DxUi license bytes' {
        & $packageModule { Assert-RedXeDxUiNotices $args[0] $args[1] } $noticeDirectory $expectedNoticeHashes
    } -Naming @('notice bytes differ', $licenseName)
    foreach ($entry in @('RedXe.exe', 'RedXeLauncher.exe', 'Install-RedXe.ps1', 'Settings/RedXe.settings.json', 'Settings/SettingsStore.schema.json', 'Plugins/MatrixRain.dll', 'msvcp140.dll', 'Plugins/vcruntime140.dll')) {
        if ($required -cnotcontains $entry) { throw "Required entry list lacks $entry" }
    }
    if ($required | Where-Object { $_.Contains('\') }) { throw 'Required entries must use forward slashes.' }
    Assert-RedXePackageEntries -RepoRoot $repo -Entries $required
    Reject 'a package missing a plugin' { Assert-RedXePackageEntries -RepoRoot $repo -Entries ($required | Where-Object { $_ -ne 'Plugins/MatrixRain.dll' }) }
    Reject 'a package missing the pinned libcurl zlib dependency' { Assert-RedXePackageEntries -RepoRoot $repo -Entries ($required | Where-Object { $_ -cne 'Plugins/z.dll' }) } -Naming @('Plugins/z.dll')
    Reject 'a package with a legacy settings schema' { Assert-RedXePackageEntries -RepoRoot $repo -Entries ($required + 'Settings/RedXe.settings.schema.json') }
    Reject 'a package with a PDB' { Assert-RedXePackageEntries -RepoRoot $repo -Entries ($required + 'RedXe.pdb') }
    Reject 'a package with the Zoom SDK' { Assert-RedXePackageEntries -RepoRoot $repo -Entries ($required + 'Plugins/ZoomSdk/tp.dll') }
    Reject 'a package with LogiconProbe.exe' { Assert-RedXePackageEntries -RepoRoot $repo -Entries ($required + 'Plugins/LogiconProbe.exe') }
    Reject 'a package with a test executable' { Assert-RedXePackageEntries -RepoRoot $repo -Entries ($required + 'SettingsTests.exe') }
    Write-Host 'PASS package entry policy'

    # CRT discovery picks the newest redistributable for the architecture and requires the complete DLL set.
    $redist = Join-Path $fixture 'VS'
    foreach ($spec in @(@{ v = '14.40.1'; a = 'x64' }, @{ v = '14.51.2'; a = 'x64' }, @{ v = '14.51.2'; a = 'arm64' })) {
        $dir = Join-Path $redist "VC\Redist\MSVC\$($spec.v)\$($spec.a)\Microsoft.VC145.CRT"
        [void](New-Item -ItemType Directory -Path $dir -Force)
        foreach ($name in @('msvcp140.dll', 'msvcp140_atomic_wait.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) { Set-Content -LiteralPath (Join-Path $dir $name) -Value $spec.a }
    }
    if ((Get-RedXeVcRuntimeDirectory -Platform x64 -SearchRoots @($redist)) -notmatch '\\14\.51\.2\\x64\\') { throw 'Newest x64 CRT not selected.' }
    if ((Get-RedXeVcRuntimeDirectory -Platform ARM64 -SearchRoots @($redist)) -notmatch '\\14\.51\.2\\arm64\\') { throw 'ARM64 CRT not selected.' }
    # A CRT older than the compiler family is never shipped beside the binaries it compiled.
    Reject 'a CRT older than the required MSVC family' { Get-RedXeVcRuntimeDirectory -Platform x64 -SearchRoots @($redist) -MinimumVersion '14.52' } -Naming @('14.51.2', '14.52')
    $matching = Join-Path $redist 'VC\Redist\MSVC\14.52.1\x64\Microsoft.VC145.CRT'
    [void](New-Item -ItemType Directory -Path $matching -Force)
    foreach ($name in @('msvcp140.dll', 'msvcp140_atomic_wait.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) { Set-Content -LiteralPath (Join-Path $matching $name) -Value 'x64' }
    if ((Get-RedXeVcRuntimeDirectory -Platform x64 -SearchRoots @($redist) -MinimumVersion '14.52') -notmatch '\\14\.52\.1\\x64\\') { throw 'The CRT of the required family was not selected.' }
    Remove-Item -LiteralPath (Join-Path $redist 'VC\Redist\MSVC\14.51.2\arm64\Microsoft.VC145.CRT\vcruntime140_1.dll')
    Reject 'an incomplete CRT directory' { Get-RedXeVcRuntimeDirectory -Platform ARM64 -SearchRoots @($redist) }
    Reject 'a host without the redistributable' { Get-RedXeVcRuntimeDirectory -Platform x64 -SearchRoots @((Join-Path $fixture 'nothing')) }
    # By default only the installation of the MSBuild the build runs is searched. Hosted CI installs the required toolset
    # outside Program Files next to an older stock Visual Studio, whose CRT must not ship with the newer binaries; on this
    # host Program Files may hold a newer CRT than the fixture, which the default must ignore as well.
    $installation = Join-Path $fixture 'VS-Msvc'
    $fixtureMSBuild = Join-Path $installation 'MSBuild\Current\Bin\amd64\MSBuild.exe'
    [void](New-Item -ItemType Directory -Path (Split-Path -Parent $fixtureMSBuild) -Force)
    [void](New-Item -ItemType Directory -Path (Join-Path $installation 'VC\Auxiliary\Build') -Force)
    Set-Content -LiteralPath $fixtureMSBuild -Value 'fixture'
    $installedCrt = Join-Path $installation 'VC\Redist\MSVC\14.52.3\x64\Microsoft.VC145.CRT'
    [void](New-Item -ItemType Directory -Path $installedCrt -Force)
    foreach ($name in @('msvcp140.dll', 'msvcp140_atomic_wait.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')) { Set-Content -LiteralPath (Join-Path $installedCrt $name) -Value 'x64' }
    $savedMSBuild = $env:MSBUILD_EXE_PATH
    try {
        $env:MSBUILD_EXE_PATH = $fixtureMSBuild
        $selected = Get-RedXeVcRuntimeDirectory -Platform x64 -MinimumVersion '14.52'
        if ($selected -ne $installedCrt) { throw "The default CRT search left the installation of the MSBuild the build runs: $selected" }
    }
    finally { $env:MSBUILD_EXE_PATH = $savedMSBuild }
    Write-Host 'PASS CRT discovery'

    # RedMonitor notice: the vendored licence is the whole RedSalamander licence file, hash-pinned (read here, never
    # written). The package carries only its MIT section, found exactly once.
    $redMonitorLicense = Join-Path $repo 'ThirdParty\RedMonitor\LICENSE.txt'
    $redMonitorText = [IO.File]::ReadAllText($redMonitorLicense).Replace("`r`n", "`n")
    $notice = Get-RedXeRedMonitorLicenseNotice -LicensePath $redMonitorLicense
    if (-not $notice.StartsWith("MIT License`n`nCopyright (c) ") -or -not $notice.EndsWith("SOFTWARE.`n") -or $notice.Contains("`r")) { throw 'The RedMonitor notice has the wrong shape.' }
    foreach ($needle in @('Permission is hereby granted, free of charge', 'The above copyright notice and this permission notice shall be included', 'THE SOFTWARE IS PROVIDED "AS IS"')) {
        if (-not $notice.Contains($needle)) { throw "The RedMonitor notice lacks '$needle'." }
    }
    if ([regex]::Matches($notice, '(?m)^Copyright \(c\) ').Count -ne 1) { throw 'The RedMonitor notice must hold exactly one copyright line.' }
    foreach ($foreign in @('Third-Party', '7-Zip', 'unRAR', 'LibRaw', 'FTXUI', 'pe-parse', 'OpenSSL', 'Dracula')) {
        if ($notice.Contains($foreign)) { throw "The RedMonitor notice carries the notice of a component RedXe does not ship: $foreign" }
    }
    if (-not $redMonitorText.Contains($notice)) { throw 'The RedMonitor notice is not a verbatim section of the vendored licence.' }
    $noticeFixtures = Join-Path $fixture 'redmonitor-license'
    [void](New-Item -ItemType Directory -Path $noticeFixtures)
    $crlfLicense = Join-Path $noticeFixtures 'crlf-with-bom.txt'
    [IO.File]::WriteAllText($crlfLicense, $redMonitorText.Replace("`n", "`r`n"), [Text.UTF8Encoding]::new($true))
    if ((Get-RedXeRedMonitorLicenseNotice -LicensePath $crlfLicense) -cne $notice) { throw 'The RedMonitor notice depends on the line endings or a byte order mark.' }
    $lackingLicense = Join-Path $noticeFixtures 'lacking.txt'
    [IO.File]::WriteAllText($lackingLicense, "### curl`n`nPermission to use, copy, modify, and distribute this software for any purpose`nwith or without fee is hereby granted.`n")
    Reject 'a vendored licence without the MIT section' { Get-RedXeRedMonitorLicenseNotice -LicensePath $lackingLicense } -Naming @('exactly once', 'occurs 0 times', $lackingLicense)
    $truncatedLicense = Join-Path $noticeFixtures 'truncated.txt'
    [IO.File]::WriteAllText($truncatedLicense, $notice.Substring(0, $notice.IndexOf('THE SOFTWARE IS PROVIDED')) + "`n## Third-Party Licenses`n")
    Reject 'a vendored licence whose MIT section lost its warranty paragraph' { Get-RedXeRedMonitorLicenseNotice -LicensePath $truncatedLicense } -Naming @('exactly once', 'occurs 0 times')
    $twiceLicense = Join-Path $noticeFixtures 'twice.txt'
    [IO.File]::WriteAllText($twiceLicense, $notice + "`n" + $redMonitorText)
    Reject 'a vendored licence with two MIT sections' { Get-RedXeRedMonitorLicenseNotice -LicensePath $twiceLicense } -Naming @('exactly once', 'occurs 2 times')
    Reject 'a missing vendored licence' { Get-RedXeRedMonitorLicenseNotice -LicensePath (Join-Path $noticeFixtures 'absent.txt') } -Naming @('missing', 'absent.txt')
    # The smoke check of a built package: the shipped file is the MIT section and nothing else.
    $packagedNotice = Join-Path $noticeFixtures 'RedMonitor-LICENSE.txt'
    [IO.File]::WriteAllText($packagedNotice, $notice, [Text.UTF8Encoding]::new($false))
    Assert-RedXeRedMonitorLicenseNotice -Path $packagedNotice
    Reject 'the whole vendored licence as the packaged RedMonitor notice' { Assert-RedXeRedMonitorLicenseNotice -Path $redMonitorLicense } -Naming @('only the MIT licence section')
    Write-Host 'PASS RedMonitor notice extraction'

    # Symbols ZIP: a fake Release output (tiny stand-in .exe/.dll/.pdb files), a fake package listing, and a fake
    # bundled-plugin catalog. No real build, PDB, or package is involved.
    $symbolRepo = Join-Path $fixture 'symbol-repo'
    [void](New-Item -ItemType Directory -Path (Join-Path $symbolRepo 'RedXe') -Force)
    Set-Content -LiteralPath (Join-Path $symbolRepo 'RedXe\BundledPlugins.h') -Value @(
        'RedXeBundledPluginSpec{"builtin.alpha", L"Alpha.dll"},',
        'RedXeBundledPluginSpec{"builtin.beta", L"Beta.dll"},')
    $linked = [datetime]::new(2026, 10, 29, 12, 0, 0, [DateTimeKind]::Utc)
    $runtimeDlls = @('msvcp140.dll', 'msvcp140_atomic_wait.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')
    # First-party: the executables, the catalogued plugins, the helpers, and one extra shipped tool (OptionalTool.exe).
    $firstPartyBinaries = @('RedXe.exe', 'RedXeLauncher.exe', 'Plugins/Alpha.dll', 'Plugins/Beta.dll', 'Plugins/AVControlBroker.exe', 'Plugins/AVControlCamera.dll',
        'Plugins/AVControlCameraSetup.exe', 'Plugins/WeatherLocation.exe', 'Plugins/OptionalTool.exe')
    # Built elsewhere: vcpkg DLLs copied into the output (DLLs only), shipped with no PDB.
    $thirdPartyBinaries = @('yyjson.dll', 'Plugins/yyjson.dll', 'Plugins/libcurl.dll', 'Plugins/z.dll')
    $expectedPdbs = @('Plugins/AVControlBroker.pdb', 'Plugins/AVControlCamera.pdb', 'Plugins/AVControlCameraSetup.pdb', 'Plugins/Alpha.pdb', 'Plugins/Beta.pdb',
        'Plugins/OptionalTool.pdb', 'Plugins/WeatherLocation.pdb', 'RedXe.pdb', 'RedXeLauncher.pdb')
    $symbolListing = $firstPartyBinaries + $thirdPartyBinaries + $runtimeDlls + @($runtimeDlls | ForEach-Object { "Plugins/$_" }) +
        @('LICENSE.txt', 'README.txt', 'Settings/RedXe.settings.json', 'Plugins/weathericons-regular-webfont.ttf', 'Plugins/OFL.txt')
    function New-FakeFile([string] $Path, [string] $Content, [datetime] $WhenUtc) {
        [void](New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force)
        [IO.File]::WriteAllText($Path, $Content)
        [IO.File]::SetLastWriteTimeUtc($Path, $WhenUtc)
    }
    # The PDB lands a few milliseconds after its image, as the linker's do. The Visual C++ runtime is not in the
    # build output at all; it is copied into the package from the redistributable.
    function New-SymbolOutput([string] $Name) {
        $output = Join-Path $fixture $Name
        foreach ($entry in $firstPartyBinaries) {
            $path = Join-Path $output $entry.Replace('/', '\')
            New-FakeFile $path "binary $entry" $linked
            New-FakeFile ([IO.Path]::ChangeExtension($path, '.pdb')) "pdb $entry" $linked.AddMilliseconds(4)
        }
        foreach ($entry in $thirdPartyBinaries) { New-FakeFile (Join-Path $output $entry.Replace('/', '\')) "third-party $entry" $linked.AddDays(-30) }
        # Build products no package ships: a test executable with its PDB, and a PDB whose binary is not shipped.
        New-FakeFile (Join-Path $output 'SettingsTests.exe') 'test binary' $linked
        New-FakeFile (Join-Path $output 'SettingsTests.pdb') 'test pdb' $linked
        New-FakeFile (Join-Path $output 'Plugins\Unshipped.pdb') 'unshipped pdb' $linked
        return $output
    }
    $symbolOutput = New-SymbolOutput 'symbol-output'
    $symbolPackages = Join-Path $symbolRepo '.build/packages'
    $symbols = New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $symbolOutput
    if ((Get-RedXeSymbolArchiveName -Version '1.0.42' -Platform ARM64) -cne 'RedXe-1.0.42-ARM64-Symbols.zip') { throw 'Symbols ZIP name (ARM64).' }
    if ($symbols.ZipPath -cne (Join-Path $symbolPackages 'RedXe-1.0.42-x64-Symbols.zip') -or -not (Test-Path -LiteralPath $symbols.ZipPath -PathType Leaf)) { throw "Symbols ZIP name or location: $($symbols.ZipPath)" }
    $outside = Join-Path $symbolRepo 'must-not-be-created'
    Reject 'a portable ZIP output outside its build directory' {
        New-RedXePortablePackage -RepoRoot $symbolRepo -Platform x64 -OutputDirectory $outside
    } -Naming 'contained repository/sandbox child'
    Reject 'a symbols ZIP output outside its build directory' {
        New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $symbolOutput -OutputDirectory $outside
    } -Naming 'contained repository/sandbox child'
    if (Test-Path -LiteralPath $outside) { throw 'Refusing package output created a directory.' }

    $linkedOutput = Join-Path $symbolRepo '.build/linked-output'
    $linkedZip = Join-Path $symbolOutput 'RedXe-1.0.42-x64-Symbols.zip'
    [IO.File]::WriteAllText($linkedZip, 'preserve this file')
    [void](New-Item -ItemType Junction -Path $linkedOutput -Target $symbolOutput)
    try {
        Reject 'a reparse ancestor of a package child' {
            New-RedXePortablePackage -RepoRoot $symbolRepo -Platform x64 -OutputDirectory (Join-Path $linkedOutput 'must-not-be-created')
        } -Naming 'Reparse path refused'
        Reject 'a reparse symbols output before deleting an earlier package' {
            New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $symbolOutput -OutputDirectory $linkedOutput
        } -Naming 'Reparse path refused'
        if ([IO.File]::ReadAllText($linkedZip) -cne 'preserve this file' -or
            [IO.Directory]::Exists((Join-Path $symbolOutput 'must-not-be-created'))) {
            throw 'A path refusal modified its junction target.'
        }
    } finally { [IO.Directory]::Delete($linkedOutput) }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $symbolZip = [IO.Compression.ZipFile]::OpenRead($symbols.ZipPath)
    try {
        $zipNames = @($symbolZip.Entries | ForEach-Object { $_.FullName })
        if ((@($zipNames | Sort-Object) -join '|') -cne (@($expectedPdbs | Sort-Object) -join '|')) { throw "The symbols ZIP must hold exactly the shipped first-party PDBs, but holds: $($zipNames -join ', ')" }
        if ((@($symbols.Entries | Sort-Object) -join '|') -cne (@($expectedPdbs | Sort-Object) -join '|')) { throw "The symbols result lists the wrong entries: $($symbols.Entries -join ', ')" }
        foreach ($zipEntry in $symbolZip.Entries) {
            $reader = [IO.StreamReader]::new($zipEntry.Open())
            try { $pdbContent = $reader.ReadToEnd() } finally { $reader.Dispose() }
            $owner = @($firstPartyBinaries | Where-Object { ($_ -replace '\.(exe|dll)$', '.pdb') -ceq $zipEntry.FullName })
            if ($owner.Count -ne 1 -or $pdbContent -cne "pdb $($owner[0])") { throw "Symbols ZIP entry $($zipEntry.FullName) is not the PDB of its binary." }
        }
    } finally { $symbolZip.Dispose() }
    Write-Host 'PASS symbols ZIP holds exactly the first-party PDBs at the package paths'
    # The Visual C++ runtime and the vcpkg DLLs ship without a PDB: they are left out, not an error.
    $expectedExcluded = $thirdPartyBinaries + $runtimeDlls + @($runtimeDlls | ForEach-Object { "Plugins/$_" })
    if ((@($symbols.Excluded | Sort-Object) -join '|') -cne (@($expectedExcluded | Sort-Object) -join '|')) { throw "Unexpected binaries without a PDB: $($symbols.Excluded -join ', ')" }
    Write-Host 'PASS runtime and third-party DLLs are excluded'

    # The sidecar is the portable ZIP's, byte for byte in form: "<lowercase sha256> *<name>", LF, no byte order mark.
    $portableStandIn = Join-Path $symbolPackages (Get-RedXePackageName -Version '1.0.42' -Platform x64)
    [IO.File]::WriteAllText($portableStandIn, 'stand-in for the portable ZIP')
    $portableChecksum = Write-RedXePackageChecksum -Path $portableStandIn
    foreach ($sidecar in @(@{ Zip = $portableStandIn; Sidecar = $portableChecksum.Sha256Path }, @{ Zip = $symbols.ZipPath; Sidecar = $symbols.Sha256Path })) {
        $zipLeaf = Split-Path -Leaf $sidecar.Zip
        $sidecarHash = (Get-FileHash -LiteralPath $sidecar.Zip -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($sidecar.Sidecar -cne "$($sidecar.Zip).sha256") { throw "Sidecar path for ${zipLeaf}: $($sidecar.Sidecar)" }
        $sidecarText = [Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($sidecar.Sidecar))
        if ($sidecarText -cne "$sidecarHash *$zipLeaf`n" -or $sidecarText -cnotmatch '^[0-9a-f]{64} \*RedXe-1\.0\.42-x64-(Portable|Symbols)\.zip\n$') { throw "Sidecar form for ${zipLeaf}: '$sidecarText'" }
        # The check release.yml applies to every released ZIP.
        if ((Get-Content -LiteralPath $sidecar.Sidecar -Raw).Trim() -ne "$sidecarHash *$zipLeaf") { throw "release.yml would reject the sidecar of $zipLeaf." }
    }
    if ($symbols.Sha256 -cne (Get-FileHash -LiteralPath $symbols.ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()) { throw 'The symbols result carries the wrong hash.' }
    Write-Host 'PASS symbols sidecar has the portable sidecar form'

    # A first-party binary without its PDB fails, naming the binary, and leaves no ZIP or sidecar behind, not even the
    # leftovers of an earlier run (they would pair PDBs of one build with the binaries of another).
    foreach ($victim in @('Plugins/Beta.dll', 'RedXe.exe')) {
        $tag = $victim -replace '[^A-Za-z]', ''
        $brokenOutput = New-SymbolOutput "symbol-output-missing-$tag"
        Remove-Item -LiteralPath ([IO.Path]::ChangeExtension((Join-Path $brokenOutput $victim.Replace('/', '\')), '.pdb'))
        $failedPackages = Join-Path $symbolPackages "missing-$tag"
        [void](New-Item -ItemType Directory -Path $failedPackages)
        $earlierZip = Join-Path $failedPackages 'RedXe-1.0.42-x64-Symbols.zip'
        [IO.File]::WriteAllText($earlierZip, 'left by an earlier run')
        [IO.File]::WriteAllText("$earlierZip.sha256", 'left by an earlier run')
        Reject "a missing PDB for $victim" {
            New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $brokenOutput -OutputDirectory $failedPackages
        } -Naming @("'$victim'", 'No PDB for the first-party binary')
        if (@(Get-ChildItem -LiteralPath $failedPackages -Force).Count -ne 0) { throw "A failed symbols run left files behind: $((Get-ChildItem -LiteralPath $failedPackages -Force).Name -join ', ')" }
    }
    # A shipped tool that neither the plugin catalog nor the helper list requires (OptionalTool.exe) is archived when it
    # has a PDB and, like any other binary without one, left out when it has none.
    $probeOutput = New-SymbolOutput 'symbol-output-probe'
    Remove-Item -LiteralPath (Join-Path $probeOutput 'Plugins\OptionalTool.pdb')
    $withoutProbe = New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $probeOutput -OutputDirectory (Join-Path $symbolPackages 'probe')
    if ($withoutProbe.Entries -ccontains 'Plugins/OptionalTool.pdb' -or $withoutProbe.Excluded -cnotcontains 'Plugins/OptionalTool.exe' -or $withoutProbe.Entries.Count -ne $expectedPdbs.Count - 1) { throw 'An unrequired binary without a PDB must be left out.' }
    $noBinary = New-SymbolOutput 'symbol-output-binary-missing'
    Remove-Item -LiteralPath (Join-Path $noBinary 'Plugins\Alpha.dll')
    Reject 'a PDB whose shipped binary is not in the output' {
        New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $noBinary -OutputDirectory (Join-Path $symbolPackages 'binary-missing')
    } -Naming @('Plugins/Alpha.dll', 'cannot be matched')
    Reject 'a package that lists no binary with a PDB' {
        New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries @('LICENSE.txt', 'msvcp140.dll') -BuildOutput $symbolOutput -OutputDirectory (Join-Path $symbolPackages 'empty')
    } -Naming @('nothing to archive')

    # A PDB older than its binary is not the PDB of that link; one within the linker's own skew is.
    $staleOutput = New-SymbolOutput 'symbol-output-stale'
    $stalePdb = Join-Path $staleOutput 'Plugins\Alpha.pdb'
    [IO.File]::SetLastWriteTimeUtc($stalePdb, $linked.AddMinutes(-10))
    Reject 'a PDB older than its binary' {
        New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $staleOutput -OutputDirectory (Join-Path $symbolPackages 'stale')
    } -Naming @("'Plugins/Alpha.dll'", 'older than the binary')
    [IO.File]::SetLastWriteTimeUtc($stalePdb, $linked.AddSeconds(-1))
    $skewed = New-RedXeSymbolArchive -RepoRoot $symbolRepo -Version '1.0.42' -Platform x64 -PackageEntries $symbolListing -BuildOutput $staleOutput -OutputDirectory (Join-Path $symbolPackages 'skew')
    if ($skewed.Entries -cnotcontains 'Plugins/Alpha.pdb') { throw 'A PDB within the linker skew of its binary must be accepted.' }
    Write-Host 'PASS missing and stale PDBs fail naming the binary'

    # The real catalog and required-entry rules: a package listing of every required entry, with a PDB for each
    # first-party binary (and none for the CRT and vcpkg DLLs), archives exactly those PDBs.
    $realRequired = Get-RedXePackageRequiredEntries -RepoRoot $repo
    $realOutput = Join-Path $fixture 'symbol-output-real'
    $notBuiltHere = $runtimeDlls + @('libcurl.dll', 'z.dll', 'yyjson.dll')
    $realExpected = [Collections.Generic.List[string]]::new()
    foreach ($entry in @($realRequired | Where-Object { $_ -match '\.(exe|dll)$' })) {
        $leaf = Split-Path -Leaf $entry
        if ($runtimeDlls -notcontains $leaf) { New-FakeFile (Join-Path $realOutput $entry.Replace('/', '\')) "binary $entry" $linked }
        if ($notBuiltHere -notcontains $leaf) {
            $pdbEntry = $entry -replace '\.(exe|dll)$', '.pdb'
            New-FakeFile (Join-Path $realOutput $pdbEntry.Replace('/', '\')) "pdb $entry" $linked
            $realExpected.Add($pdbEntry)
        }
    }
    $realSymbols = New-RedXeSymbolArchive -RepoRoot $repo -Version '1.0.42' -Platform x64 -PackageEntries $realRequired -BuildOutput $realOutput -OutputDirectory (Join-Path $fixture 'symbol-packages-real')
    if ((@($realSymbols.Entries | Sort-Object) -join '|') -cne (@($realExpected | Sort-Object) -join '|')) { throw "The real required set archived: $($realSymbols.Entries -join ', ')" }
    foreach ($pdb in @('RedXe.pdb', 'RedXeLauncher.pdb', 'Plugins/MatrixRain.pdb', 'Plugins/zoom.action.pdb', 'Plugins/AVControlCamera.pdb', 'Plugins/WeatherLocation.pdb')) {
        if ($realSymbols.Entries -cnotcontains $pdb) { throw "The real required set lacks $pdb." }
    }
    Write-Host 'PASS symbols ZIP covers the real required first-party set'

    # PE export allowlist check: synthetic PE32+ DLL fixtures (one clean, one exporting a forbidden test symbol).
    function New-SyntheticPe32PlusWithExports([string] $Path, [string[]] $ExportNames) {
        $buf = New-Object byte[] 0x600
        $buf[0] = 0x4D; $buf[1] = 0x5A # MZ
        [BitConverter]::GetBytes([int32]0x80).CopyTo($buf, 0x3C)
        $pe = 0x80
        $buf[$pe] = 0x50; $buf[$pe + 1] = 0x45 # PE\0\0
        [BitConverter]::GetBytes([uint16]0x8664).CopyTo($buf, $pe + 4) # AMD64
        [BitConverter]::GetBytes([uint16]1).CopyTo($buf, $pe + 6) # NumberOfSections
        [BitConverter]::GetBytes([uint16]0xF0).CopyTo($buf, $pe + 20) # SizeOfOptionalHeader
        $opt = $pe + 24
        [BitConverter]::GetBytes([uint16]0x20B).CopyTo($buf, $opt) # PE32+
        [BitConverter]::GetBytes([uint32]16).CopyTo($buf, $opt + 108) # NumberOfRvaAndSizes
        [BitConverter]::GetBytes([uint32]0x1000).CopyTo($buf, $opt + 112) # Export RVA
        [BitConverter]::GetBytes([uint32]0x200).CopyTo($buf, $opt + 116) # Export Size
        $sec = $opt + 0xF0
        [BitConverter]::GetBytes([uint32]0x400).CopyTo($buf, $sec + 8) # VirtualSize
        [BitConverter]::GetBytes([uint32]0x1000).CopyTo($buf, $sec + 12) # VirtualAddress
        [BitConverter]::GetBytes([uint32]0x400).CopyTo($buf, $sec + 16) # SizeOfRawData
        [BitConverter]::GetBytes([uint32]0x200).CopyTo($buf, $sec + 20) # PointerToRawData
        $exp = 0x200
        [BitConverter]::GetBytes([uint32]$ExportNames.Count).CopyTo($buf, $exp + 24) # NumberOfNames
        [BitConverter]::GetBytes([uint32]0x1040).CopyTo($buf, $exp + 32) # AddressOfNames RVA
        $namesTable = 0x240
        $strRva = 0x1100
        $strOffset = 0x300
        for ($i = 0; $i -lt $ExportNames.Count; ++$i) {
            [BitConverter]::GetBytes([uint32]$strRva).CopyTo($buf, $namesTable + ($i * 4))
            $ascii = [Text.Encoding]::ASCII.GetBytes($ExportNames[$i])
            $ascii.CopyTo($buf, $strOffset)
            $strOffset += $ascii.Length + 1
            $strRva += $ascii.Length + 1
        }
        [void](New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force)
        [IO.File]::WriteAllBytes($Path, $buf)
    }
    $exportRepo = Join-Path $fixture 'export-repo'
    [void](New-Item -ItemType Directory -Path (Join-Path $exportRepo 'RedXe') -Force)
    Set-Content -LiteralPath (Join-Path $exportRepo 'RedXe\BundledPlugins.h') -Value 'RedXeBundledPluginSpec{"builtin.sample", L"Sample.dll"},'
    $exportPlugins = Join-Path $exportRepo 'Plugins'
    New-SyntheticPe32PlusWithExports (Join-Path $exportPlugins 'Sample.dll') @('RedXeCreate', 'RedXeEnumeratePlugins', 'RedXePluginShutdown')
    $foundExports = @(Get-RedXePeExports -Path (Join-Path $exportPlugins 'Sample.dll'))
    if (($foundExports -join ',') -cne 'RedXeCreate,RedXeEnumeratePlugins,RedXePluginShutdown') { throw "Unexpected PE exports parsed: $($foundExports -join ',')" }
    Assert-RedXeProductionPluginExports -RepoRoot $exportRepo -PluginDirectory $exportPlugins
    New-SyntheticPe32PlusWithExports (Join-Path $exportPlugins 'Sample.dll') @('RedXeCreate', 'RedXeSampleGetTestDiagnostics')
    Reject 'a production plugin DLL exporting a test symbol' {
        Assert-RedXeProductionPluginExports -RepoRoot $exportRepo -PluginDirectory $exportPlugins
    } -Naming @('Sample.dll', 'RedXeSampleGetTestDiagnostics')
    Write-Host 'PASS PE32+ production plugin export allowlist'

    # What a built package cannot show here, because no real build exists in this suite: package.ps1 writes the ZIP,
    # both ZIPs write their sidecar through one writer, the package carries and re-checks the RedMonitor notice, and its
    # CRT is held to the required MSVC family.
    $wiring = @(
        @{ Function = 'New-RedXePortablePackage'; Calls = 'Write-RedXePackageChecksum' },
        @{ Function = 'New-RedXeSymbolArchive'; Calls = 'Write-RedXePackageChecksum' },
        @{ Function = 'New-RedXePortablePackage'; Calls = 'Get-RedXeRedMonitorLicenseNotice' },
        @{ Function = 'New-RedXePortablePackage'; Calls = 'Get-RedXeRequiredMsvcFamily' },
        @{ Function = 'Test-RedXePortablePackage'; Calls = 'Assert-RedXeRedMonitorLicenseNotice' })
    foreach ($check in $wiring) {
        $calls = @((Get-Command $check.Function).ScriptBlock.Ast.FindAll({ param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq $check.Calls }, $true))
        if ($calls.Count -ne 1) { throw "$($check.Function) must call $($check.Calls) exactly once (found $($calls.Count))." }
    }
    $parseTokens = $null
    $parseErrors = $null
    $packageScript = [Management.Automation.Language.Parser]::ParseFile((Join-Path $repo 'package.ps1'), [ref] $parseTokens, [ref] $parseErrors)
    $publishCalls = @($packageScript.FindAll({ param($node) $node -is [Management.Automation.Language.CommandAst] -and $node.GetCommandName() -eq 'New-RedXePackageSet' }, $true))
    if ($parseErrors.Count -ne 0 -or $publishCalls.Count -ne 1) { throw 'package.ps1 must publish a complete package set.' }
    Write-Host 'PASS package.ps1 and the package smoke are wired to the symbols ZIP and the RedMonitor notice'

    $transactionRepo = Join-Path $fixture 'package-set'
    $null = New-Item -ItemType Directory -Force -Path (Join-Path $transactionRepo 'Build'), (Join-Path $transactionRepo 'Common')
    Copy-Item -LiteralPath (Join-Path $repo 'Build/Versioning.psm1') -Destination (Join-Path $transactionRepo 'Build')
    Copy-Item -LiteralPath (Join-Path $repo 'Common/Version.h') -Destination (Join-Path $transactionRepo 'Common')
    & (Get-Module Package) {
        param($product)
        Import-Module (Join-Path $product 'Build/Versioning.psm1') -Scope Local
        $version = (Get-RedXeVersion -RepoRoot $product -BuildNumber 42).Version
        function New-RedXePortablePackage {
            param($RepoRoot, $Platform, $BuildNumber, $OutputDirectory, [switch]$SkipExecution, $DxUiSdkInput)
            $zip = Join-Path $OutputDirectory (Get-RedXePackageName $version $Platform)
            [IO.File]::WriteAllText($zip, 'fixture portable payload')
            $null = Write-RedXePackageChecksum $zip
            [pscustomobject]@{ ZipPath = $zip; Entries = @('RedXe.exe') }
        }
        function New-RedXeSymbolArchive {
            param($RepoRoot, $Version, $Platform, $PackageEntries, $OutputDirectory)
            $zip = Join-Path $OutputDirectory (Get-RedXeSymbolArchiveName $Version $Platform)
            [IO.File]::WriteAllText($zip, 'fixture symbols payload')
            if ($failSymbols) { throw 'simulated symbols failure' }
            $null = Write-RedXePackageChecksum $zip
            [pscustomobject]@{ ZipPath = $zip }
        }
        $failSymbols = $false
        $first = New-RedXePackageSet -RepoRoot $product -Platform x64 -BuildNumber 42
        $failSymbols = $true
        try {
            $null = New-RedXePackageSet -RepoRoot $product -Platform x64 -BuildNumber 42
            throw 'The symbols failure was ignored.'
        } catch { if ($_.Exception.Message -cne 'simulated symbols failure') { throw } }
        $current = Get-RedXePublishedPortablePackage -RepoRoot $product -Version $version -Platform x64
        if ($current -cne $first.Portable.ZipPath -or @(Get-ChildItem (Join-Path $product '.build/packages') -Directory -Filter 'set-*').Count -ne 1) {
            throw 'A failed replacement changed the active set or left an incomplete generation.'
        }
        $failSymbols = $false
        $second = New-RedXePackageSet -RepoRoot $product -Platform x64 -BuildNumber 42
        if ($second.Portable.ZipPath -ceq $current -or $second.Portable.ZipPath -cne (Get-RedXePublishedPortablePackage $product $version x64) -or
            -not [IO.File]::Exists("$($first.Symbols.ZipPath).sha256")) { throw 'Successful publication did not preserve the previous complete generation.' }
    } $transactionRepo
    Write-Host 'PASS failed symbol production preserves the active pair and a retry publishes a complete new set'

    # Winget manifest: exact asset names, both architectures, deterministic ReleaseDate, no placeholder left.
    $packages = Join-Path $fixture 'packages'
    [void](New-Item -ItemType Directory -Path $packages)
    $x64Zip = Join-Path $packages (Get-RedXePackageName -Version '1.0.42' -Platform x64)
    $arm64Zip = Join-Path $packages (Get-RedXePackageName -Version '1.0.42' -Platform ARM64)
    foreach ($zipPath in $x64Zip, $arm64Zip) {
        $zip = [IO.Compression.ZipFile]::Open($zipPath, [IO.Compression.ZipArchiveMode]::Create)
        try {
            $entry = $zip.CreateEntry('RedXeLauncher.exe')
            $writer = [IO.StreamWriter]::new($entry.Open())
            try { $writer.Write([IO.Path]::GetFileName($zipPath)) }
            finally { $writer.Dispose() }
        }
        finally { $zip.Dispose() }
    }
    $manifest = New-RedXeWingetManifest -RepoRoot $repo -Version '1.0.42' -X64ZipPath $x64Zip -Arm64ZipPath $arm64Zip -OutputDirectory (Join-Path $fixture 'manifest') -ReleaseDate '2026-09-19'
    if ($manifest.Files.Count -ne 3) { throw 'Three manifest files expected.' }
    $installer = Get-Content -LiteralPath (Join-Path $manifest.OutputDirectory 'RedSalamanders.RedXe.installer.yaml') -Raw
    $metadata=(Get-Content -LiteralPath (Join-Path $repo '.ci/project.json') -Raw | ConvertFrom-Json).winget
    if($metadata.minimumOSVersion -cne '10.0.22000.2600' -or $installer -notmatch '(?m)^MinimumOSVersion: 10[.]0[.]22000[.]2600\r?$'){
        throw 'The engine manifest and the generated installer must declare the reviewed Windows 11 minimum.'
    }
    foreach ($needle in @('PackageVersion: 1.0.42', 'ReleaseDate: 2026-09-19', "InstallerSha256: $((Get-FileHash $x64Zip).Hash)", "InstallerSha256: $((Get-FileHash $arm64Zip).Hash)",
            'releases/download/v1.0.42/RedXe-1.0.42-x64-Portable.zip', 'releases/download/v1.0.42/RedXe-1.0.42-ARM64-Portable.zip', "PortableCommandAlias: '$($metadata.alias)'", "RelativeFilePath: '$($metadata.executable)'")) {
        if (-not $installer.Contains($needle)) { throw "Installer manifest lacks '$needle'." }
    }
    $locale = Get-Content -LiteralPath (Join-Path $manifest.OutputDirectory 'RedSalamanders.RedXe.locale.en-US.yaml') -Raw
    $description = ConvertTo-Json -InputObject $metadata.localeMetadata.ShortDescription -Compress
    if (-not $locale.Contains("ShortDescription: $description") -or
        -not $locale.Contains('ReleaseNotesUrl: https://github.com/RedSalamanders/RedXe/releases/tag/v1.0.42')) {
        throw 'The generated manifest lost the product description or release link.'
    }
    foreach ($file in $manifest.Files) {
        $text = Get-Content -LiteralPath $file -Raw
        if ($text -match '\{[A-Z0-9_]+\}') { throw "Unresolved placeholder in $file" }
        if ($text.Contains("`r")) { throw "Manifest must use LF line endings: $file" }
    }
    Reject 'a zero build number' { New-RedXeWingetManifest -RepoRoot $repo -Version '1.0.0' -X64ZipPath $x64Zip -Arm64ZipPath $arm64Zip -OutputDirectory (Join-Path $fixture 'manifest0') }
    Reject 'a mismatched package name' { New-RedXeWingetManifest -RepoRoot $repo -Version '1.0.43' -X64ZipPath $x64Zip -Arm64ZipPath $arm64Zip -OutputDirectory (Join-Path $fixture 'manifest1') }
    Reject 'a malformed release date' { New-RedXeWingetManifest -RepoRoot $repo -Version '1.0.42' -X64ZipPath $x64Zip -Arm64ZipPath $arm64Zip -OutputDirectory (Join-Path $fixture 'manifest2') -ReleaseDate '19/09/2026' }
    Write-Host 'PASS winget manifest generation'

    # In-package installer: a synthetic package built from this profile's binaries, installed and removed in
    # isolation (scratch destination, Start Menu folder, and registry root) with the stock Windows PowerShell
    # that install.cmd uses. Nothing touches the user's real Start Menu or registry.
    $output = Join-Path $repo ".build\$Platform\$Configuration"
    $package = Join-Path $fixture 'package'
    [void](New-Item -ItemType Directory -Path (Join-Path $package 'Plugins') -Force)
    [void](New-Item -ItemType Directory -Path (Join-Path $package 'Settings') -Force)
    foreach ($name in @('RedXe.exe', 'RedXeLauncher.exe')) { Copy-Item -LiteralPath (Join-Path $output $name) -Destination (Join-Path $package $name) }
    Copy-Item -LiteralPath (Join-Path $output 'Settings\RedXe.settings.json') -Destination (Join-Path $package 'Settings\RedXe.settings.json')
    Set-Content -LiteralPath (Join-Path $package 'Plugins\Fixture.dll') -Value 'fixture'
    foreach ($name in @('Install-RedXe.ps1', 'install.cmd', 'uninstall.cmd')) { Copy-Item -LiteralPath (Join-Path $repo "Installer\$name") -Destination (Join-Path $package $name) }
    $script = Join-Path $package 'Install-RedXe.ps1'
    $destination = Join-Path $fixture 'installed'
    $startMenu = Join-Path $fixture 'start-menu'
    $hosts = @(@{ Name = 'pwsh'; Path = (Get-Process -Id $PID).Path })
    $windowsPowerShell = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    if (Test-Path -LiteralPath $windowsPowerShell) { $hosts += @{ Name = 'Windows PowerShell'; Path = $windowsPowerShell } }
    foreach ($shell in $hosts) {
        $common = @('-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', $script, '-StartMenuDirectory', $startMenu, '-RegistryRoot', $registryRoot)
        $whatIf = & $shell.Path @common -Destination $destination -WhatIf 2>&1 | ForEach-Object { $_.ToString() }
        if ($LASTEXITCODE -ne 0 -or (Test-Path -LiteralPath $destination) -or ($whatIf -match 'Set Alias')) { throw "$($shell.Name): -WhatIf changed state or printed module noise: $($whatIf -join ' | ')" }
        & $shell.Path @common -Destination $destination -StartAtSignIn *> $null
        if ($LASTEXITCODE -ne 0) { throw "$($shell.Name): install failed." }
        $expectedExecutable = Join-Path $destination 'RedXe.exe'
        if (-not (Test-Path -LiteralPath $expectedExecutable) -or -not (Test-Path -LiteralPath (Join-Path $destination 'Plugins\Fixture.dll'))) { throw "$($shell.Name): files were not copied." }
        $shortcut = Join-Path $startMenu 'RedXe.lnk'
        if (-not (Test-Path -LiteralPath $shortcut)) { throw "$($shell.Name): shortcut missing." }
        $shellObject = New-Object -ComObject WScript.Shell
        try { if ($shellObject.CreateShortcut($shortcut).TargetPath -ne $expectedExecutable) { throw "$($shell.Name): shortcut target." } }
        finally { [void][Runtime.InteropServices.Marshal]::ReleaseComObject($shellObject) }
        if ((Get-RunValue $registryRoot) -ne ('"{0}"' -f $expectedExecutable)) { throw "$($shell.Name): Run entry." }
        $apps = Get-ItemProperty -LiteralPath "$registryRoot\Uninstall\RedXe"
        if ($apps.DisplayName -ne 'RedXe' -or $apps.Publisher -ne 'RedSalamanders' -or $apps.InstallLocation -ne $destination -or $apps.UninstallString -notmatch 'Install-RedXe\.ps1" -Action Remove$') { throw "$($shell.Name): Apps entry." }
        $manifestPath = Join-Path $destination 'redxe-install.json'
        $installManifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
        if (@($installManifest.files).Count -ne @(Get-ChildItem -LiteralPath $package -File -Recurse).Count) { throw "$($shell.Name): manifest file list." }
        # A stale file from an earlier version disappears on reinstall; a foreign file is never deleted.
        Set-Content -LiteralPath (Join-Path $destination 'Plugins\Stale.dll') -Value 'stale'
        $installManifest.files += 'Plugins\Stale.dll'
        $installManifest | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $manifestPath
        & $shell.Path @common -Destination $destination *> $null
        if ($LASTEXITCODE -ne 0 -or (Test-Path -LiteralPath (Join-Path $destination 'Plugins\Stale.dll'))) { throw "$($shell.Name): reinstall did not replace the previous copy." }
        if (-not (Get-RunValue $registryRoot)) { throw "$($shell.Name): reinstall dropped the sign-in entry." }
        # Remove through the exact command Settings > Apps would run.
        $uninstall = [regex]::Match($apps.UninstallString, '^powershell\.exe (.+)$').Groups[1].Value
        $removal = Start-Process -FilePath $shell.Path -ArgumentList $uninstall -Wait -PassThru -WindowStyle Hidden
        if ($removal.ExitCode -ne 0) { throw "$($shell.Name): removal exit $($removal.ExitCode)." }
        if ((Test-Path -LiteralPath $destination) -or (Test-Path -LiteralPath $shortcut) -or (Test-Path -LiteralPath "$registryRoot\Uninstall\RedXe") -or
            (Get-RunValue $registryRoot)) { throw "$($shell.Name): removal left state behind." }
        Write-Host "PASS installer round-trip ($($shell.Name))"
    }
    $foreign = Join-Path $fixture 'foreign'
    [void](New-Item -ItemType Directory -Path $foreign)
    Set-Content -LiteralPath (Join-Path $foreign 'keep.txt') -Value 'keep'
    & $hosts[0].Path -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $script -Destination $foreign -StartMenuDirectory $startMenu -RegistryRoot $registryRoot *> $null
    if ($LASTEXITCODE -eq 0 -or -not (Test-Path -LiteralPath (Join-Path $foreign 'keep.txt')) -or (Test-Path -LiteralPath (Join-Path $foreign 'RedXe.exe'))) { throw 'A non-empty foreign destination was not refused.' }
    Write-Host 'PASS installer refuses a foreign destination'
    Write-Host 'Packaging tests passed.' -ForegroundColor Green
}
finally {
    $path = [IO.Path]::GetFullPath($fixture)
    if (-not $path.StartsWith($fixtureParent.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Unsafe fixture cleanup path.' }
    Remove-Item -LiteralPath $path -Recurse -Force -ErrorAction SilentlyContinue
    if ($registryRoot -like 'HKCU:\Software\RedSalamanders\RedXePackagingTests-*') { Remove-Item -LiteralPath $registryRoot -Recurse -Force -ErrorAction SilentlyContinue }
}

# The last native command above is the expected refusal (exit 1); report the script result explicitly.
exit 0
