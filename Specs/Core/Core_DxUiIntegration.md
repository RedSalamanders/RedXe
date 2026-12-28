# DxUi integration

Status: current normative consumer contract
Last reviewed: 2026-12-15

This contract owns how RedXe consumes the standalone DxUi library: the exact source pin, restore/build isolation,
which process modules link `DxUi.lib`, and the COM/POD boundary that keeps DxUi C++ objects inside those modules.
Library behavior remains in DxUi's own contracts. AV audio/camera backends, real IME/touch/screen-reader acceptance,
and matched text/UIA performance remain in [`Plugins_AVControl.md`](../Plugins/Plugins_AVControl.md) and the active
[AV plan](../Plans/WIP/RFC_Plugins_AVControl_2026-09-05.md). RedSalamander owns its I19 migration and release decision.

## Pin and restore

`Dependencies/DxUi.lock.json` identifies `https://github.com/RedSalamanders/DxUi`, one 40-character commit, API
revision 6, and lock target `["DxUi"]`. The API revision is DxUi's compatibility number. The pinned source names its own
in `capabilities.json`, `Tools/validate_consumer.ps1` rejects a lock that names another, and `Build/DxUiRestore.psm1`
accepts only the revision this product is adapted to. Moving to a new revision is therefore one reviewed change: the
lock, that number and the adapters the revision needs. `Update-DxUi.ps1` changes only the commit unless asked to start
that change (see [Manual update loop](#manual-update-loop)). Build the complete module closure from this pin after
changing revision or public object layout. The selected API 6 commit passed DxUi's native Release qualification on
x64 and ARM64. RedXe's build, runtime, device and performance qualification remain product-owned. CI runs the
library's PowerShell `validate-build-matrix.ps1`.

`build.ps1` runs `vcpkg-install.ps1` and then `restore-dxui.ps1` for the selected platform, and both restore the pin
through `Build/DxUiRestore.psm1`. Restore clones that exact commit under `.build/dependencies/DxUi/source/<first-16-commit-hex>`, from
a sibling `DxUi` checkout that holds it and otherwise from the canonical repository, and checks it out detached.
- An existing source folder counts as restored only when it is the clean checkout of the pinned commit: the top of its
  own Git working tree, at that commit, with nothing changed or added. A folder whose `.git` is incomplete is no
  repository, and Git would answer for the product checkout around it, so the top level is checked first. Any other
  incomplete folder or edited checkout of the same commit is removed, Git's read-only pack files included, and restored
  again. A 16-character source locator that already holds its own Git checkout at another complete commit MUST fail
  without deleting or resetting it, including local evidence. The conflict check runs while holding the destination's
  restore mutex and before replacement work. Legacy explicitly named full-commit destinations retain their repair
  behavior. Callers receive the source only
  after that check, so `vcpkg-install.ps1` never imports DxUi's helpers from an unverified folder.
- A restore MUST be published whole or not at all. The clone, the sparse checkout, the detached checkout and origin are
  made in a temporary sibling, checked as above and then renamed into place. Its name, `~` and up to eight hex digits,
  is never longer than the commit, so every path fits wherever it fits at the destination. A failure or an interruption
  removes the temporary folder. When a concurrent restore publishes first, its checkout is used and the other
  discarded.
- Restores of one destination MUST run one at a time on the machine. A machine-wide named mutex derived from the
  destination's normalized full path (compared without case) is held from a second check of the destination through
  its removal and the publication, whatever process or logon session runs the restore. Two runs can both find the
  destination unfinished; the one that waited then finds the checkout the other published and keeps it, instead of
  removing it while the other's caller imports from it. The first check takes no mutex, so a finished restore costs no
  wait, and a holder that ended without releasing the mutex hands it over.
- A wait for this mutex, or for the dependency root's (below), MUST give up after 30 minutes, far longer than a restore
  or a removal takes, so a stuck holder cannot hold a build indefinitely. The wait says once what it waits for and who
  holds it, Ctrl+C ends it, and at the limit it fails naming both. Windows does not report a mutex's owner, so each
  holder records its process identifier, the time it took the mutex (in the invariant culture) and its command line,
  which names the executable (`pwsh.exe`, not the `pwsh.dll` that .NET reports) and is cut to 200 characters, in the
  temporary folder of its account, and removes the record before it releases the mutex; a holder under another account
  is reported unknown. The record is best effort and never fails the lock.
- The clone and its checkout use Git long paths. `git clone -c core.longpaths=true` keeps the setting in that clone's own
  configuration; no user or global Git setting changes.
- The working tree is sparse. `Measurements/`, `docs/gallery/` and `Specs/` are left out, because the product neither
  builds nor reads them. Everything the restore, the build and DxUi's consumer interface use stays: `capabilities.json`,
  `Tools/`, `Build/`, `src/`, `include/`, the vcpkg files and the root scripts. A sparse checkout reads as clean to
  `git status`, which `Tools/validate_consumer.ps1` requires.
- A clone of the canonical repository MUST NOT download file contents the checkout leaves out: it uses
  `--filter=blob:none`, so the checkout fetches the kept files' contents only. Every commit and tree is still fetched,
  so `HEAD:include`, `git status` and `Tools/validate_consumer.ps1` behave as on a full clone. At the previous API
  revision 3 pin, the restore's `.git` held 2.7 MB instead of 47.8 MB (2026-10-07). A clone from a sibling checkout is
  local, where Git ignores filters, and copies its objects.
- DxUi keeps every tracked path within 150 characters, so a product root of up to 35 characters restores even without
  long paths. The setting covers deeper roots, such as a CI runner's, where a longer path made the restore fail as a
  dirty checkout.

`Tests/BuildProcessTests/DxUiRestoreTests.ps1` restores a fixture from a root deep enough to pass 259 characters and
requires an exact, clean, sparse checkout with the long file written. It also requires that a clone interrupted before
its checkout, the read-only pack files of an unfinished deletion, a checkout of another commit and an edited checkout are
each replaced by the clean checkout, and a pin restore that lost a file is restored again before it is returned; that a
failed restore leaves neither the destination nor a temporary folder; that a restore whose rename loses to a concurrent
one (staged deterministically) reports no restore and uses the winner; that of two concurrent repairs of one unfinished
destination, run on two threads with the second held right after its first check until the first has published, the
second reports no restore and leaves the first's checkout in place; that a wait for a folder another thread holds gives
up at its limit, neither before it nor long after, naming the holder's process, executable and command line (the record
writes its time in the invariant culture, names the executable instead of the host dll, and cuts the command line to 200
characters), and that once released the folder is entered at once and each holder's record goes with its release; and
that a `file://` clone of a bare copy, Git's network path, fetches no content of a left-out file.

Restore isolates vcpkg/library outputs under a
fingerprint that includes commit, API revision, target architecture, evaluated compiler host, compiler/linker/MSBuild
hashes, SDK version/header/import-library hashes, CRT family and sanitizer annotation policy. The output folder is
`.build/dependencies/DxUi/<first 16 fingerprint hex digits>` so vcpkg's deepest tool paths stay under `MAX_PATH`; the
full fingerprint stays in the identity file and the product provenance. Restore never checks out, resets, or edits a
sibling `DxUi` working tree. A mismatched or dirty pin fails the consumer restore.
`Initialize-RedXeDxUiOutputRoot` (`Build/DxUiRestore.psm1`) is the one way to that folder: it renews the folder's lease,
then checks or atomically creates its ownership marker under the folder's restore mutex. The same lock covers vcpkg
checkout, dependency installation and resolution publication. A fresh vcpkg checkout is staged beside its destination,
checked out at the exact pin, and renamed into place. A failed checkout discards its owned stage. Existing partial
clones can be completed in place. A legacy empty marker in an otherwise empty folder is recreated. An identity
collision, unreadable marker or content without a marker fails with the output path and recovery guidance.

Each restore clears `DxUi.dependencies-ready` before installation and recreates it after success. An interrupted install
keeps its ownership marker so a retry can reuse the root. The consumer requires readiness before a source build.
RedXe atomically replaces the platform identity JSON and then the resolved MSBuild properties, with a bounded
retry for Windows sharing violations. `build.ps1` and
`restore-dxui.ps1` share a platform mutex so command-line builds keep the same resolution across compilation and
provenance capture. Build provenance is also published by atomic replacement.

Compiler-host defaults follow the native Windows OS: x64 on x64 Windows and arm64 on ARM64 Windows,
including emulated PowerShell. Build and standalone restore use one environment scope for identity,
restore and compilation, preserve explicit PreferredToolArchitecture overrides, and restore the caller
environment on success or failure. Direct MSBuild checks the native WOW64 architecture before the
process architecture and applies the same defaults. Native/emulated host and override combinations
are checked through actual MSBuild property evaluation.

Every pin bump, toolset or SDK update leaves the previous output root behind (from about 70 MB to about 700 MB once
`DxUi.lib` is built), and a pin bump its source clone. After it writes its platform's resolved properties,
`restore-dxui.ps1` MUST remove what earlier restores left and nothing uses: output roots that no
`DxUi.resolved*.props` names, source clones of other commits, and temporary restore folders.
- Only folders named the way RedXe's restores name them are candidates: 16- or 64-digit fingerprint roots, the older
  `<commit>-api<n>-...` roots, `source/<commit>` (40 digits, or the first 16 since the short folder names) and
  `source/~<hex>`. Nothing else under the folder is touched. This is the separate cleanup policy that
  `Build_ConsoleAndPaths.md` refers to: the move to 16-digit names deleted nothing itself, and a full-length folder it
  left behind is removed like any other superseded restore, only after the lease window below.
- A candidate used within the last seven days (the lease window) MUST be kept. Its last use is its lease,
  `.build/dependencies/DxUi/leases/<fingerprint>` for an output root and `leases/source.<commit>` for a source clone,
  which every `restore-dxui.ps1` run, and so the start of every `build.ps1` build, rewrites before it uses that folder:
  the pin restore renews the source's lease before it checks the source, and `Initialize-RedXeDxUiOutputRoot` renews the
  output root's before it checks or creates that root, so an old fingerprint's root revisited after its lease expired is
  never removed between the check and DxUi's `vcpkg-install.ps1`. A folder without a lease (one an older restore left, a temporary clone)
  counts as used when it or anything in it was written within the window. The folder's own time never counts: a build
  that reuses a root reads it without writing its top level. The window is far longer than any build, so a root that
  another session still builds with stays after a restore for another fingerprint has replaced the properties that
  named it, and a restore that another session is still running (a root before its properties exist, a temporary
  clone) is never removed under it.
- A Visual Studio IDE build runs no restore, so it renews no lease: it builds with the output root and the source that
  the platform's `DxUi.resolved.<Platform>.props` names, as the last `restore-dxui.ps1` run wrote it. While those
  properties name that root and the lock pins that source, neither is a candidate, so IDE-only work keeps them however
  long it lasts. Once a command-line restore for another fingerprint or pin has replaced the properties, the previous
  root and source are candidates whose last use is the last command-line build that used them: the lease window keeps
  them for seven days after it, and an IDE build that still uses them later, without the new properties, can find them
  removed. A `build.ps1` run restores what the current lock and toolset need.
- Leases and removals are serialized by a named mutex of the dependency root: a removal holds it from its first decision
  to its last deletion, and a lease is written under it, so a removal already under way finishes before the lease (the
  restore then finds the folder gone and restores it), and none after the lease removes the folder within the window.
- A removed folder's lease goes with it; a lease whose folder is gone goes once it is older than the window.
- The removal is best effort: a folder still in use is reported and left to a later restore. A branch with another pin
  therefore restores and rebuilds that pin's outputs when it is built again.

`DxUiRestoreTests.ps1` requires that superseded roots of each naming, another commit's clone, a stale temporary folder
and a root whose lease is older than the window although its folder was just written are removed, read-only files
included, while both platforms' roots, the pin's clone, a root and another pin's clone whose leases are recent although
nothing in them changed for a month, a root without a lease whose content is recent, a temporary folder being written
and a folder of another name stay. It also requires that a lease can be renewed before its folder exists and names
only folders below the dependency root, that the leases of removed and long-gone folders go while those in use stay,
that the pin restore renews its source's lease, and that `restore-dxui.ps1` gets the output root from
`Initialize-RedXeDxUiOutputRoot` before DxUi's dependencies build into it. That function is checked directly: parallel
first initializations of several new fingerprints all succeed, the lease is renewed even when the folder is refused, a
lone empty marker is rewritten, and an empty marker beside other content is refused naming the folder. The pinned commit's
16-digit source folder stays while another commit's 16-digit folder is removed.

`vcpkg-install.ps1` builds the manifest packages with the Visual Studio installation and the default MSVC toolset that
MSBuild compiles with, not the newest toolset vcpkg would find. The two differ when a newer toolset is installed beside
the default and lacks a compiler for a target: a VS 18 Insiders' 14.52 has no x64-hosted ARM64 compiler beside the
default 14.51, and every fresh ARM64 restore failed.
- The installation is the one that holds the MSBuild the build runs. `build.ps1` passes its own as `-MSBuildPath`, and
  `vcpkg-install.ps1` or `restore-dxui.ps1` run on its own MUST select the same MSBuild as `build.ps1`
  (`Find-RedXeMSBuild`, see [`Build_Process.md`](../Build/Build_Process.md#msbuild-selection)), so the overlay triplets
  and the DxUi identity files do not change with whichever script ran last. The toolset is that installation's
  `VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt`. Neither is hard-coded, and a missing or malformed version
  file fails before vcpkg is cloned.
- For each triplet it installs, the script writes the overlay `.build/vcpkg-triplets/<platform>/<triplet>.cmake`, which is
  the pinned vcpkg checkout's triplet plus `VCPKG_VISUAL_STUDIO_PATH` and `VCPKG_PLATFORM_TOOLSET_VERSION`, rewritten only
  when its bytes change, and passes `--overlay-triplets`. A changed triplet changes vcpkg's package ABI hash, so the first
  install after a change rebuilds the packages.
- The toolset reader and the overlay writer are DxUi's (`Tools/VisualStudio.psm1` and `Tools/VcpkgTriplet.psm1`, part of
  its consumer interface), imported from the pinned source once it passed the restore check above; `vcpkg-install.ps1`
  restores it first when it is missing or broken. That keeps `build.ps1`'s order: the dependencies, then the DxUi
  restore.
- DxUi's own `vcpkg-install.ps1`, which `restore-dxui.ps1` runs for DxUi's dependencies, takes no MSBuild or
  installation at the pin. It pins them to the newest Visual Studio installation with MSBuild and that installation's
  default toolset, and `MSBUILD_EXE_PATH` does not change its choice. When that installation is not the build's, DxUi's
  dependencies build with another toolset (harmless while its only dependency is the header-only WIL), and a newest
  installation without the C++ workload fails the DxUi restore although the build's installation has it. At the
  current pin it also refuses, before vcpkg runs, a newest installation whose default MSVC family is not the
  `RequiredMsvcToolsVersion` of DxUi's own `Directory.Build.props` (14.52, the family RedXe requires), so such an
  installation fails the DxUi restore too. The remedy is
  upstream: DxUi's `vcpkg-install.ps1` taking `-MSBuildPath` and resolving its installation as
  `Get-RedXeVisualStudioInstallation` does (or `Get-DxUiVisualStudioInstallation` honoring `MSBUILD_EXE_PATH`), which
  `restore-dxui.ps1` then passes, adopted with a pin update.
- Restore uses a complete vcpkg checkout. `Initialize-VcpkgToolCheckout` prepares the pin from `vcpkg-tool.json`
  and completes an older partial clone before the producer's installer runs. The API 6 installer also uses a
  complete checkout and serializes each platform install inside its output root.

The pinned library releases the cached surface
of a hidden or zero-extent `EmbeddedHost`, marks a view dirty only through control invalidation, and bounds its
solid-brush and configured-text-format caches (256 and 96 entries, reported through `EmbeddedStatistics`).
Its `Slider` uses a 6 DIP capsule track, a fixed 20 DIP gray chrome disc, and an accent inner thumb (6 DIP rest, 16 hover,
12 pressed). An unpainted 48 DIP pointer band stays centered on the track so a finger can grab the thumb without seeking.
Painted chrome and hit testing are independent. Pointer hit-testing stays valid while the cached surface is paint-dirty. Consumers
rely on `SetVisible(false)` alone to drop a hidden tile's or an unraised overlay's surface; the next sized `Prepare`
reallocates exactly one surface. The resource consequences for RedXe are owned by
[`Core_PerformanceAndResources.md`](Core_PerformanceAndResources.md).

`RedXe`, `AVControl`, `AVControlTests`, and `HostPluginTests` import `Build/RedXe.DxUi.props` / `.targets`, which reference
`src/DxUi.vcxproj` once. Project references keep Configuration/Platform; they do not enumerate library `.cpp` files.
Debug and ASan Debug use `/MDd`, Release `/MD`, matching DxUi. ASan Debug requires actual instrumentation and
the architecture-matching sanitizer runtime. RedXe retains the default STL annotations. There is no `DxUi.dll` to stage.

The archive compiles under the shared native build policy, `Build/NativeBuildPolicy.targets`
([`Build_ConsoleAndPaths.md`](../Build/Build_ConsoleAndPaths.md)). `Build/RedXe.DxUi.targets` injects RedXe's copy into the
DxUi project through `Build/PinnedDxUiPolicy.targets` (`ForceImportAfterCppTargets`), and the build identity's
`nativeBuildPolicySha256` hashes those two RedXe files. A pinned source that has its own `Build/NativeBuildPolicy.targets`,
as DxUi main has since 28 October 2026, imports that copy from its `Directory.Build.targets`; the copy sets
`NativeBuildPolicyImported`, so the injected import is skipped and the archive compiles under DxUi's copy. The hash then
attests the archive only while both copies are the same text. `restore-dxui.ps1` MUST therefore refuse, before it computes
the identity, a pinned source whose copy differs from RedXe's in anything but line endings, and name that file
(`Assert-RedXeDxUiNativePolicy` in `Build/DxUiRestore.psm1`). A source without its own copy compiles under the injected
one. `DxUiRestoreTests.ps1` covers a source without a copy, a copy that differs only in line endings, a differing copy,
the restored pin itself, and the check's place before the hash.

Restore writes separate resolved properties and evaluated identity files for each platform. The canonical imports
preserve the chosen configuration and platform, and fail before compilation if the consumer's actual toolchain
differs from the restored identity. Builds produce `DxUi.provenance.json` beside the application: exact source/API,
public-header tree, archive hash, build identity and linked-module hashes for RedXe and AVControl. Test-enabled builds
also attest AVControlTests and HostPluginTests.
The producer locates the archive through the resolved output root and verifies each actual linker command names
it. It MUST refuse an output root other than the one the restored identity's fingerprint names, because the record would
otherwise pair that identity with an archive another restore built. The comparison is of the complete paths, both
normalized to full paths without a trailing separator and compared without case, never of the fingerprint folder name
alone: a stale or altered properties file can name another directory whose name is the same 16 digits. Properties that
name no root are refused too. `DxUiProvenanceTests.ps1` requires the refusal of another identity's root, of another
directory ending in the identity's fingerprint and of an empty root, and the acceptance of the identity's own root
however it is spelled (case, separators, a redundant segment, a trailing separator).
test.ps1 rejects wrong pins, profiles, missing/duplicate modules and replaced binaries before product regressions.
The ordinary sidecar is product evidence, not a separate release or qualification system.

## Manual update loop

The root build requests one bounded advisory about newer main with successful DxUi CI. A newer main commit without a
successful completed validation is red; a validated available update is yellow and prints both the normal
`Update-DxUi.ps1` and the external-validation `Update-DxUi.ps1 -UpdateOnly` commands on separate yellow lines. The color presents the pinned helper's read-only decision and never
edits the lock; an unavailable network/read credential cannot fail a valid pinned build. A maintainer changes the
exact lock on a product branch, builds and runs the product suite, then submits its ordinary PR. A shared-control
regression is fixed and tested in DxUi before updating the consumer pin and repeating product tests. Consumer CI runs the six native
configurations using public HTTPS dependency access. No PAT or organization secret is required. The automatic job
token supplies advisory GitHub API rate allowance. Library success alone does not qualify this product.
`Update-DxUi.ps1` selects only a current `main` commit with successful completed DxUi CI, atomically changes the
lock, and runs `test.ps1 -Full`; `Update-DxUi.ps1 -UpdateOnly` skips that local product suite only when equivalent product
validation was completed elsewhere. Neither mode auto-commits, and a local validation failure leaves the changed lock
on the branch for diagnosis.
Before it changes the lock, `Update-DxUi.ps1` reads the candidate's `capabilities.json`. In either mode a candidate at
another API revision than the one this product is adapted to MUST be refused with the lock unchanged and a message
naming both revisions and the adoption steps. `Update-DxUi.ps1 -AllowApiRevisionChange` starts that adoption instead:
the lock records the commit and its revision, the build refuses that lock until the supported revision in
`Build/DxUiRestore.psm1` and the adapters change in the same reviewed change, and no product validation runs.
`DxUiUpdateTests.ps1` covers the refusal in both modes and the asked-for change.
Pull requests run one x64 Release leg for each update; feature-branch pushes do not start a duplicate matrix.
Pushes to main and explicit workflow dispatch retain the full six-configuration validation entrypoints.
After the product tests, every leg runs the pinned library's `validate-build-matrix.ps1 -Root <checkout>`, which fails
when a native project or the solution does not map all six configurations.
CI validates repository skill metadata with the repository-owned PowerShell validator before
building. Clean runners require no developer-specific Codex installation or home-directory scripts.

Rollback reverts the complete product adoption change, including adapter/build changes, and rebuilds/tests that
previous source revision. Retain the previously qualified product package; a pin-only edit cannot restore an older
library that predates required integration helpers. Earlier adoption and rollback evidence is in the completed
[2026-09-09](../Plans/Done/DxUiAdoption_2026-09-09.md) and
[2026-10-01](../Plans/Done/DxUiFollowUps_2026-10-01.md) records. The API 4 lock immediately preceding this migration was
`f2e328a0a26a18ca66bf4b2aea77bf010c9515e1`.
The user deferred further ARM64 and ASan qualification on 2026-09-13; the cross-product
follow-up is `Specs/Plans/WIP/DxUi_DeferredPlatformQualification_2026-09-13.md` in
RedSalamander. That deferral is not a runtime pass or a change to the supported matrix.

## Module ownership

`AVControl.dll` owns retained control trees and the shared supplied-device `GraphicsDevice` pool for its instances.
The RedXe host links the same archive for application-side `TextInputServices`. The EXE installs DxUi protocol 2
`ProcessHooks` on its COM STA before creating the application. Its reporter requests a crash dump using the captured
exception and thread context. Construct controls and text services within a registered module's failure scope.

The host passes the borrowed immutable service table through the versioned POD `RedXeDxUiHostServices` record. AV
registers its own linked DxUi module through `RedXeAttachDxUi`, outside `DllMain` and before any factory can create
a provider. Control trees, DxUi ownership and exceptions stay within their respective modules. Plugins that do not
link DxUi require no registration. HostPluginTests installs its own protocol 2 reporter on the test STA and passes the
same service table before loading AVControl. The fixture verifies that AVControl refuses to expose its factory without
that table and retires the module and reporter before leaving the STA. AVControlTests keeps a single STA alive
across its accessibility, native view and DLL fixtures. A disconnected provider may still have property deliveries
registered on that apartment. The test EXE drains module detach and hook removal before balancing COM, including
on assertion failure. The later camera fixtures enter their own MTA after this drain.

Destroy application windows, text services, widget and provider owners, and stop host-owned work before module
retirement. `RedXePluginShutdown` runs once before the checked `RedXeDetachDxUi`. A retained UI Automation peer
keeps registration and the DLL image alive until release. On a busy result, the EXE requests one process-wide UIA
disconnect per drain. It pumps pending release messages and retries detach and uninstall within the same five-second
budget while COM and the reporter are live.
During a busy retry it polls retained construction and service workers with zero wait. When the last worker has
returned, the host joins it and finishes ordinary shutdown before retrying detach. A drain failure keeps COM,
the reporter, and any retained module alive through process termination.

## Host bridges

The host owns the HWND, swap chain, presentation, OS focus, TSF/IME association, clipboard owner window, and screen
origin. `WidgetTextClient` adapts `IRedXeTextInputWidget` to `DxUi::TextInputClient`. `AccessibilityHost` owns
`WM_GETOBJECT`, generation-bound sites, and prepared publication. AV adapts `IRedXeAccessibilitySite` to
`DxUi::EmbeddedAccessibilitySite` inside the plugin module.

An embedded view's `requestPreparation` callback runs synchronously inside DxUi's input and text entry points. The pinned
library permits that callback to retire or replace retained controls, but its `TextField` still writes its own members
after the callback returns (PRIOR-03 in DxUi's 2 November 2026 production review), so a RedXe callback MUST NOT change
the retained tree. AV Control's callback only coalesces a frame request through `IRedXeHost::RequestFrame`, which never
prepares or renders synchronously. Each embedded view receives the same `GetTickCount64`-based clock used to advance
its requested work during preparation. The optional scheduled-widget interface reports the earliest visible tile or
raised-view deadline, including text caret events. The application uses its existing one-shot frame wait. The
optional user-settings interface routes each main-window `WM_SETTINGCHANGE` to both embedded views in each live or
staged widget. Device recreation reads current settings when attaching replacements.

RedXe preserves a selected touch or pen contact's kind and ID through release or cancellation. AV normalizes mouse
identity to zero and forwards the actual device kind. The qualified API 6 pin supports kind only. API 6 builds whose
headers expose `DXUI_HAS_POINTER_DETAILS` also receive the native contact ID. Dashboard swipe capture and horizontal
wheel fallback stay in the application.

`EmbeddedHost::Prepare` may change the borrowed immediate context's pixel-shader resource slot 0 and output-merger
targets. It returns `S_FALSE` while cooperative content preparation is still pending, and `E_ABORT` when a callback
superseded the frame, after the view has requested another preparation. RedXe keeps no adapter state for this:
`Renderer::PrepareWidgets` unbinds the output-merger targets before the first widget preparation, every frame binds the
host render target before drawing, host chrome binds its own atlas view for each draw, and each widget binds the rest of
the state it uses ([`Plugins_API.md`](../Plugins/Plugins_API.md)). AV Control treats a failed preparation, `E_ABORT`
included, as a view that is not ready: `Render` draws nothing for it instead of the retired frame, and the view prepares
again on the next frame the host renders. Nothing retries in a loop.

DxUi registers each private window message by name (`RedSalamanders.DxUi.<Component>.<Purpose>.v1`), so its values lie in
0xC000-0xFFFF and no `WM_APP` value belongs to DxUi. A window that attaches a DxUi component passes every message to that
component's `HandleMessage`, registered ones included.
- The product attaches one: `DxUi::TextInputServices` on the main window, which posts its deferred TSF lock there.
  `Application::HandleMessage` passes every message to `TextInputServices::HandleMessage` before its own dispatch, with no
  range or message filter, so the registered message reaches it. A filter placed in front of that call would stop text
  input from being granted its lock.
- The product attaches no `DxUi::ControlHost` to a window: its views are `EmbeddedHost`s, which own no window. So no
  other DxUi message reaches a product window. A window that attached a `ControlHost` would forward every message to its
  `HandleMessage` too, and would post a menu-bar hover with `ContextMenu::PostMenuBarHover`, never a message of its own.
- `AccessibilityHost::IsMessage` runs first and claims only the product's own registered `RedXe.Accessibility.Pending.v1`
  with its cookie. The product's `WM_APP + n` messages cannot meet DxUi's, which are registered.

Text and accessibility ABI records stay in `Widget.h`: a 9,312-byte text snapshot and a 56-byte physical placement
record. `Common/DxUiTextTransport.h` converts between those records and DxUi snapshots inside each module.

## Supported versus remaining

Synthetic host/plugin tests, WARP composition, and the relocated DxUi consumer check establish the pin and adapters.
They do not establish a real IME session, a screen-reader pass, physical touch, displayed-frame resource acceptance,
or AV hardware backends. Those remain AV release gates. The user accepted the bounded I19
offscreen adoption costs under the resource contract; original investigation-band failures
remain evidence. That decision does not qualify the AV plan's broader real-client text/UIA,
hardware or presented-frame resource gates.

Native test executables run through the existing streaming-process runner, which captures standard output and
standard error in per-executable logs alongside the build output. CI retains these logs on failure; a child test
failure must expose its own assertion message in addition to its exit code. Hidden execution preserves desktop focus.
A failed runtime check in a Debug-family test ends the process with its report and exit code 3, never a dialog, and
an `abort()` that no such check reported ends it with a line saying so and exit code 4
([`Build_Process.md`](../Build/Build_Process.md)).

Per-module provenance records an explicit test-enabled or production-only build role. Test validation retains the complete host/plugin/test consumer closure. Production Release validates only the shipping host and AV Control consumers; a test-role record cannot authorize packaging, and a production record cannot satisfy a test request. Each selected module still names and hashes its actual pinned DxUi archive/link command and output bytes.

## Explicit pinned Release SDK input

`build.ps1 -DxUiSdkInputDescriptor <independent .build JSON>` opens the shared
`Open-CiApplicationSdkInput` reader only for Release. The pinned clean engine
checks the actual source/API/target lock, canonical producer tooling, full input
identity and every SDK byte. An exact miss retains the governed source restore;
invalid provenance or corruption fails. Debug/ASan and ordinary local builds
continue through the source recipe. This is a pinned input seam, not a local
unpinned candidate or a test-result cache.

After a hosted SDK hit, build-matrix validation uses the exact source already
verified by that independent descriptor. It must work on a cold checkout without
requiring the ordinary source restore that the SDK recipe deliberately skipped.

Only actual SDK-linking projects import the SDK and canonical shared MSBuild
guard. Source project references are disabled for that recipe. The guard proves
the live owner and imported root and checks effective per-file ABI metadata;
compiler/architecture checks in SDK imports remain required. The reader spans
compilation and exact linker/archive/output provenance, then verifies inputs on
close. A failed close cannot publish accepted SDK provenance. Native runtime and
production/package obligations remain separate.

SDK provenance records the original input key/manifest and the exact archive
named by each consumer's link command. Runtime tests retain their module/pin/role
checks. Packaging reopens the same input and refuses a different key/manifest,
retaining its complete notices in `DxUi-licenses` through a verified reader.

Offscreen AV measurement uses the test-enabled build's selected dependency
recipe. SDK provenance retains the original descriptor path and SHA256 beside
the existing input key/manifest and archive hash. `measure-av-views.ps1` reopens
that descriptor (or an explicitly supplied equivalent original descriptor) through
the canonical SDK reader, checks its key, manifest and archive against the
verified module provenance, and holds the reader through all measurement rounds.
It uses the reader's source/archive paths without requiring Source restore files.
Missing descriptors, unknown recipes, changed modules or changed SDK inputs fail;
none may select Source as a fallback. The reader closes on success and failure,
and a close failure cannot accept the measurement. Historical Source measurements
retain their existing restore path. Packaging still requires its explicit original
descriptor and production role; measurement metadata does not authorize packaging.

Measurement freezes the actual wrapper, build entrypoint and local provenance,
restore and dependency-path helpers before importing or executing them. The final
publication check rehashes that tooling closure, the binary/archive, fixture and
production inputs and original dependency descriptors after SDK close and compiler
state restoration. Any changed or missing input leaves only the native raw result,
without accepted wrapper provenance. Metadata records the captured tooling hashes;
hashing only the wrapper's final bytes cannot attest the code that started the run.
Cold measurement imports provenance before exporting its already loaded restore
module, preserving both Source and SDK helper visibility without forced reloads.
