# Bind ordinary product outputs to the exact restored source/archive and actual linker inputs.
Set-StrictMode -Version Latest

# The lock, the source path and the output root's name are the restore's (DxUiRestore.psm1).
Import-Module (Join-Path $PSScriptRoot 'DxUiRestore.psm1') -Force -ErrorAction Stop
Import-Module (Join-Path $PSScriptRoot 'AtomicOutput.psm1') -Scope Local -ErrorAction Stop

function Get-RedXeDxUiModuleDefinitions {
    param([switch]$ProductionOnly)
    $modules=@(@{name='RedXe';path='RedXe.exe'},@{name='AVControl';path='Plugins/AVControl.dll'})
    if (-not $ProductionOnly) {
        $modules += @{name='AVControlTests';path='AVControlTests.exe'}, @{name='HostPluginTests';path='HostPluginTests.exe'}
    }
    return $modules
}

function Write-RedXeDxUiProvenance {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $RepoRoot,
        [Parameter(Mandatory)][ValidateSet('x64','ARM64')][string] $Platform,
        [Parameter(Mandatory)][ValidateSet('Debug','Release','ASan Debug')][string] $Configuration,
        [switch]$ProductionOnly,
        $SdkInput=$null
    )
    $ErrorActionPreference='Stop'
    if($ProductionOnly -and $Configuration -ne 'Release'){throw 'Production provenance requires Release.'}
    $lockFile=Join-Path $RepoRoot 'Dependencies/DxUi.lock.json'
    $pin=Read-RedXeDxUiLock -LockFile $lockFile
    $recipe=@{recipe='PinnedSource'}
    if($null -ne $SdkInput){
        if($SdkInput.Closed -or $Configuration -cne 'Release'){throw 'SDK provenance requires the active Release reader.'}
        $archive=Join-Path $SdkInput.SdkRoot "lib/$Platform/Release/DxUi.lib"
        $source=$SdkInput.Descriptor.Value.sourceRoot
        $identity=@{Fingerprint=$SdkInput.Evidence.inputKey;Identity=$SdkInput.Evidence.identity}
        $recipe=$SdkInput.Evidence
    }else{
    $dependencyRoot=Get-RedXeDxUiDependencyRoot -RepoRoot $RepoRoot
    $identity=Get-Content -Raw -LiteralPath (Join-Path $dependencyRoot "DxUi.identity.$Platform.json") | ConvertFrom-Json
    if ($identity.Identity.commit -cne $pin.commit -or $identity.Identity.platform -cne $Platform) { throw 'Restored DxUi identity does not match the product pin/profile.' }
    # The archive sits under the output root MSBuild was given. It must be the root the restore named after this identity's
    # fingerprint, the whole normalized path and not only its fingerprint folder name: a stale or altered properties file can
    # name another directory ending in the same 16 digits, and the record would pair this identity with an archive another
    # restore built.
    [xml]$props=Get-Content -Raw -LiteralPath (Join-Path $dependencyRoot "DxUi.resolved.$Platform.props")
    $outputRoot=[string]$props.Project.PropertyGroup.DxUiConsumerOutputRoot
    $identityRoot=Get-RedXeDxUiOutputRoot -RepoRoot $RepoRoot -Fingerprint ([string]$identity.Fingerprint)
    $normalize={ param([string]$Path) [IO.Path]::GetFullPath($PSCmdlet.GetUnresolvedProviderPathFromPSPath($Path)).TrimEnd('\','/') }
    if (-not $outputRoot.Trim() -or -not [string]::Equals((& $normalize $outputRoot),(& $normalize $identityRoot),[StringComparison]::OrdinalIgnoreCase)) {
        throw "Restored DxUi identity does not match the resolved output root: $outputRoot"
    }
    $archive=Join-Path $outputRoot "$Platform/$Configuration/DxUi.lib"
    $source=Get-RedXeDxUiSourcePath -RepoRoot $RepoRoot -Commit $pin.commit
    }
    & (Join-Path $source 'Tools/validate_consumer.ps1') -DxUiRoot $source -LockFile $lockFile
    $output=Join-Path $RepoRoot ".build/$Platform/$Configuration"
    $modules=foreach ($module in @(Get-RedXeDxUiModuleDefinitions -ProductionOnly:$ProductionOnly)) {
        $tlog=Join-Path $RepoRoot ".build/Intermediate/$Platform/$Configuration/$($module.name)/$($module.name).tlog/link.command.1.tlog"
        $linkCommand=[IO.File]::ReadAllText($tlog)
        if ($linkCommand.IndexOf($archive.Replace('/','\'),[StringComparison]::OrdinalIgnoreCase) -lt 0) {
            throw "The $($module.name) linker input does not name the current pinned archive: $archive"
        }
        $path=Join-Path $output $module.path
        [ordered]@{path=$module.path;sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash;linkCommandSha256=(Get-FileHash -LiteralPath $tlog -Algorithm SHA256).Hash}
    }
    $headers=(& git -C $source rev-parse HEAD:include).Trim()
    if ($LASTEXITCODE -ne 0) { throw 'Cannot identify the pinned public headers.' }
    $record=[ordered]@{repository=$pin.repository;commit=$pin.commit;apiRevision=$pin.apiRevision;platform=$Platform;configuration=$Configuration;
        buildRole=$(if($ProductionOnly){'production-only'}else{'test-enabled'});
        dependencyRecipe=$recipe;publicHeadersGitTree=$headers;buildIdentity=$identity;archiveSha256=(Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash;modules=@($modules)}
    if($null -ne $SdkInput){
        $record.sdkInputDescriptor=[ordered]@{path=$SdkInput.Descriptor.Path;sha256=(Get-FileHash -LiteralPath $SdkInput.Descriptor.Path -Algorithm SHA256).Hash.ToLowerInvariant()}
    }
    $path=Join-Path $output 'DxUi.provenance.json'
    $json=$record | ConvertTo-Json -Depth 7
    if (-not [IO.File]::Exists($path) -or [IO.File]::ReadAllText($path) -cne $json) {
        Write-RedXeAtomicText -Path $path -Text $json
    }
    return $path
}

function Assert-RedXeDxUiProvenance {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string] $OutputRoot,
        [Parameter(Mandatory)][string] $LockFile,
        [Parameter(Mandatory)][ValidateSet('x64','ARM64')][string] $Platform,
        [Parameter(Mandatory)][ValidateSet('Debug','Release','ASan Debug')][string] $Configuration,
        [switch]$ProductionOnly
    )
    $pin=Read-RedXeDxUiLock -LockFile $LockFile
    $record=Get-Content -Raw -LiteralPath (Join-Path $OutputRoot 'DxUi.provenance.json') | ConvertFrom-Json
    $role=if($ProductionOnly){'production-only'}else{'test-enabled'}
    if(($ProductionOnly -and $Configuration -ne 'Release') -or -not $record.PSObject.Properties['buildRole'] -or $record.buildRole -cne $role){
        throw 'Missing or mismatched DxUi build role; rebuild the requested test/production profile.'
    }
    if ($record.repository -cne $pin.repository -or $record.commit -cne $pin.commit -or $record.apiRevision -ne $pin.apiRevision -or
        $record.platform -cne $Platform -or $record.configuration -cne $Configuration) { throw 'Stale DxUi product provenance.' }
    $expected=@(Get-RedXeDxUiModuleDefinitions -ProductionOnly:$ProductionOnly | ForEach-Object path)
    if (@($record.modules).Count -ne $expected.Count) { throw 'Incomplete DxUi module provenance.' }
    foreach ($name in $expected) {
        $entry=@($record.modules | Where-Object path -CEQ $name)
        if ($entry.Count -ne 1 -or (Get-FileHash -LiteralPath (Join-Path $OutputRoot $name) -Algorithm SHA256).Hash -cne $entry[0].sha256) {
            throw "Stale or missing DxUi consumer module: $name"
        }
    }
}

function Open-RedXeDxUiMeasurementSdkInput {
    [CmdletBinding()]
    param([Parameter(Mandatory)][string]$RepoRoot,[Parameter(Mandatory)][ValidateSet('x64','ARM64')][string]$Platform,
        [Parameter(Mandatory)][ValidateSet('Debug','Release')][string]$Configuration,[string]$Descriptor='')
    # Measurement reopens recorded test-enabled inputs. Production packaging still
    # requires an explicit caller descriptor and owns its separate notice contract.
    # Historical Source measurements predate provenance; their original path stays
    # with the wrapper and is never manufactured from an SDK record.
    $output=Join-Path $RepoRoot ".build/$Platform/$Configuration"
    $path=Join-Path $output 'DxUi.provenance.json'
    if(-not(Test-Path -LiteralPath $path -PathType Leaf)){return $null}
    $record=Get-Content -LiteralPath $path -Raw|ConvertFrom-Json
    if($record.PSObject.Properties['buildRole']){
        Assert-RedXeDxUiProvenance -OutputRoot $output -LockFile (Join-Path $RepoRoot 'Dependencies/DxUi.lock.json') -Platform $Platform -Configuration $Configuration
    }
    if(-not $record.PSObject.Properties['dependencyRecipe']){return $null}
    $recipe=$record.dependencyRecipe.recipe
    if($recipe -ceq 'PinnedSource'){return $null}
    if($recipe -cnotin @('PinnedReleaseSdkV1','PinnedQualifiedReleaseSdkV2')){throw 'Unsupported measurement dependency recipe.'}
    Assert-RedXeDxUiProvenance -OutputRoot $output -LockFile (Join-Path $RepoRoot 'Dependencies/DxUi.lock.json') -Platform $Platform -Configuration $Configuration
    if(-not $Descriptor -and $record.PSObject.Properties['sdkInputDescriptor']){$Descriptor=[string]$record.sdkInputDescriptor.path}
    if(-not $Descriptor){throw 'SDK measurement requires the original descriptor; rebuild its provenance or pass -DxUiSdkInputDescriptor.'}
    $descriptorHash=(Get-FileHash -LiteralPath $Descriptor -Algorithm SHA256).Hash.ToLowerInvariant()
    if($record.PSObject.Properties['sdkInputDescriptor'] -and $descriptorHash -cne $record.sdkInputDescriptor.sha256){throw 'Measurement SDK descriptor changed after build.'}
    Import-Module (Join-Path $RepoRoot '.ci-engine/Tools/Modules/Ci.SdkConsumer.psm1') -ErrorAction Stop
    $reader=$null
    try{
        $reader=Open-CiApplicationSdkInput -ProjectRoot $RepoRoot -Descriptor $Descriptor -Platform $Platform -Configuration $Configuration -MSBuildPath (Find-RedXeMSBuild)
        if($null -eq $reader -or $reader.Evidence.recipe -cne $recipe -or $reader.Evidence.inputKey -cne $record.dependencyRecipe.inputKey -or
            $reader.Evidence.manifestSha256 -cne $record.dependencyRecipe.manifestSha256){throw 'Measurement SDK does not match the actual test build inputs.'}
        $archive=Join-Path $reader.SdkRoot "lib/$Platform/Release/DxUi.lib"
        if((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ine $record.archiveSha256){throw 'Measurement SDK archive differs from the linked build input.'}
        return $reader
    }catch{
        $failure=$_
        if($null -ne $reader){try{Close-CiPinnedSdkInput $reader}catch{Write-Warning ('SDK measurement close also failed: '+$_.Exception.Message)}}
        throw $failure
    }
}

Export-ModuleMember -Function Write-RedXeDxUiProvenance, Assert-RedXeDxUiProvenance, Open-RedXeDxUiMeasurementSdkInput
