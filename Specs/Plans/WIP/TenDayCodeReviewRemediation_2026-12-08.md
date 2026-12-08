# RedXe 10-day code review remediation

Status: ACTIVE
Created: 2026-12-08
Review scope: `682b1e5ba759562c4a4123665a63ce3825dddfe0` (`2026-11-28`) -> `0f5b3d0cae0cdcc99c289a6311e7146ffe2f7cdb` (`2026-12-04`) plus the December 7–8 changes (subsequently merged into `main` as PR #219, `0a8f0c4`).

Execution baseline reviewed on 2026-12-08 at `17b9380eaceb339330e3b18409fc2243e03e863f`, including the shared
metric history rings from PR #221. Before each slice, compare its source paths and tests with current `origin/main`
and inspect staged, unstaged, and untracked work on those paths.

Expected domain specs to update:

- [UI_Windowing.md](../../UI/UI_Windowing.md)
- [Core_Settings.md](../../Core/Core_Settings.md)
- [Core_CrashHandling.md](../../Core/Core_CrashHandling.md)
- [Core_PerformanceAndResources.md](../../Core/Core_PerformanceAndResources.md)
- [Core_SourceLayout.md](../../Core/Core_SourceLayout.md)
- [Plugins_API.md](../../Plugins/Plugins_API.md)
- [Plugins_Actions.md](../../Plugins/Plugins_Actions.md)
- [Plugins_Zoom.md](../../Plugins/Plugins_Zoom.md)
- [Build_Packaging.md](../../Build/Build_Packaging.md)
- [Build_Process.md](../../Build/Build_Process.md)
- [UI_Dashboard.md](../../UI/UI_Dashboard.md) for affected dock, tile, and raised presentation behavior
- [Build_UnifiedCI.md](../../Build/Build_UnifiedCI.md) if qualification routing or receipt handling changes

The original `RV-01` through `RV-50` IDs record the review findings and their current disposition.

## Execution order and ownership

1. Start with [input actions](#slice-1b-input-actions-and-zoom). Land `RV-05` through `RV-08` with `RV-46` and the
   input tests in that slice.
2. Land `RV-01` and `RV-03` as independent fixes. Group the XENEON transitions (`RV-02`, `RV-04`, `RV-28`).
   Review `RV-26` against the lock/resume evidence and pair its regression coverage with any change to presentation outcomes.
3. Treat the `RV-32` driver I/O lifetime fix as Phase 1 work. Land it before adding EMI retry or backoff behavior and
   before consolidating the I/O helpers in `RV-44`.
4. Land the remaining correctness and tooling fixes with their regressions. Use the current shared-ring design for the
   ProcessViewer work. Start the performance slices after the corresponding correctness tests pass and retain the paired
   evidence specified in Phase 3. Schedule mechanical cleanup after the fixes it touches.

Each fix lands with its regression coverage, applicable contract updates, and user-guide updates for behavior users
see or configure. Use `.\Test-Changes.ps1 -Explain` to confirm selection and `.\test.ps1` for affected validation.
The slice lists the expected scenarios and suites. Record the source, platform, configuration, selected tests,
outcome, and receipt location under the [run-evidence contract](../../Testing/Testing_RunEvidence.md).

The [shared work ownership table](ExplicitStateMachines_2026-11-10.md#shared-work-ownership) assigns the fixes,
tests, and receipts for both plans. This plan owns the shared defect fixes. State-machine slices use those fixes
and their evidence as inputs to the broader controller changes. Update both plan records from the same receipt
when a shared acceptance case passes.

---

## Phase 1 — Critical & High-Priority Correctness, Safety & Security Fixes

### Slice 1A Host windowing and crash handling

- [ ] **RV-01**: Fix autohide dock hide-slide final-frame `WaitForFrameLatency()` deadlock (`RedXe/Application.cpp:1087-1161`, `RedXe/Renderer.cpp:1142-1143`)
  - `WaitForFrameLatency()` acquires readiness before `TickDockSlide()` settles the hidden state. Preparation
    then skips widget work, but the stale `frameState.dockHidden` also suppresses the grip present. The host
    clears its saved readiness and can stall later frames waiting on the same swap chain.
  - Evaluate dock state after `TickDockSlide()` and allow the grip-only frame when widget preparation is suppressed.
    Keep the acquired permit across a skipped frame while the same waitable object is live. Track a real `Present`
    attempt and a new waitable generation separately from a successful return from `Render()`.
  - In `HostPlugin`, exercise the production frame-decision path with a bounded wait. The last hide step must present
    exactly one grip frame, then enter message-blocked idle. A reveal must present again on the same swap chain.
    Cover both display-rate and 30 fps policy, including a skipped attempt and swap-chain replacement.

- [ ] **RV-02**: Fix `ApplyXeneonWindowChrome` re-entrancy on `WM_SIZE(SIZE_MINIMIZED)` and `WM_SHOWWINDOW(FALSE)` (`RedXe/Application.cpp:3162-3219, 6676-6686, 7101-7165`)
  - **Trigger / Impact**: Minimizing an isolated XENEON window calls `ApplyXeneonIsolationSettings()` -> `ApplyXeneonWindowChrome(false)`. Because a minimized window retains `WS_VISIBLE`, `wasVisible` is `true`, so `ApplyXeneonWindowChrome` hides the window, strips `WS_MINIMIZE` via `SetWindowLongPtrW(GWL_STYLE, ...)`, calls `PlaceStandardWindow(...)`, and calls `ShowWindow(SW_SHOWNOACTIVATE)` (`L3204`). That un-minimizes the window and synchronously dispatches a re-entrant `WM_SIZE(SIZE_RESTORED)`; returning to the outer `OnSize(..., minimized = true)` (`L7144-L7150`) resizes `_dashboardHost` and `_renderer` to `0x0`, leaving a visible window with a permanently suspended renderer. External `WM_SHOWWINDOW(FALSE)` hits the same `wasVisible` branch and immediately re-shows the window.
  - Determine the intended chrome from the setting, launch eligibility, dock mode, and XENEON presence. Preserve
    the hidden and minimized state across style changes and let the normal restore/show path resume rendering.
  - In `HostPlugin` or the application self-test, exercise a live settings toggle, minimize/restore, external
    hide/show, and dock ↔ isolated transitions on an owned window. Verify each final window and renderer state
    and verify a valid frame after restore.

- [ ] **RV-03**: Replace 4 `wil::unique_handle` wrappers on `CreateFileW` with `wil::unique_hfile` (`RedXe/CrashHandler.cpp:274, 444, 449, 540`)
  - **Trigger / Impact**: `CreateFileW` returns `INVALID_HANDLE_VALUE` (`-1`), which `wil::unique_handle` treats as truthy (`operator bool() == true`). In `TakePendingNotice` (`L540`), every normal startup without `last_crash.txt` passes `INVALID_HANDLE_VALUE` to `MarkOwnedFileForRemoval` and calls `CloseHandle(INVALID_HANDLE_VALUE)` (faulting under strict handle checks / AppVerifier). In `RemoveReportPair` (`L444, L449`), a `.dmp` without a `.txt` sidecar fails `MarkOwnedFileForRemoval(INVALID_HANDLE_VALUE)` and rolls back `dump`'s `FileDispositionInfo`, preventing orphan `.dmp` retention pruning. In `WriteMarkerFile` (`L274`, fault path), a failed `CREATE_NEW` writes to and closes `INVALID_HANDLE_VALUE` and deletes `g_markerTemporaryPath`.
  - **Repair**: Change all four handles to `wil::unique_hfile` (matching `L228` and `L316`).
  - In [HostPlugin crash tests](../../../Tests/HostPluginTests/HostPlugin.Tests.CrashReports.cpp), verify unpaired
    `.dmp` retention pruning and normal startup with a missing marker. Use the isolated crash harness for the
    strict-handle check and verify a failed marker creation leaves an existing temporary marker intact.

- [ ] **RV-04**: Reposition already-isolated XENEON window when `_xeneonBounds` changes on `WM_DISPLAYCHANGE` (`RedXe/Application.cpp:3209-3219, 6581-6586`)
  - If the bounds change while isolation stays enabled, `ApplyXeneonIsolationSettings` skips placement. The
    `WM_DISPLAYCHANGE` path already rechecks the adapter, so apply the new bounds before that check.
  - Exercise changed and unchanged monitor bounds through the display-change path. Verify the isolated window
    follows the new rectangle and the renderer checks the adapter after placement. Include the hidden/minimized
    state preservation from `RV-02`.

- [ ] **RV-28** Preserve the requested launch and restyle behavior for `isolateXeneonDisplay`
  (`Application.cpp` startup, window-kind switch, and `ApplyXeneonWindowChrome`).
  - Include `isolateLaunch` in `noticeBeforeShow`, respect `SW_HIDE`, and apply the intended z-order and chrome
    before the first show in Debug launch and dock/standard/isolated switches.
  - In the owned application fixture from `RV-02`, verify the window stays hidden with `SW_HIDE`, the crash notice
    has the intended owner and show order, and a visible isolated launch arrives with its final chrome.

### Slice 1B Input actions and Zoom

- [ ] **RV-05**: Fix `FocusWindow` ignoring `SetForegroundWindow` failure (`RedXe/HostActions.cpp:362-404, 459-464`)
  - `FocusWindow` returns `S_OK` after a refused `SetForegroundWindow`. Targeted actions can then send input
    to the window that still owns the foreground.
  - Require the selected top-level window to be foreground before each targeted `keys.press` or `keys.type`
    injection batch. When a focus request is necessary, check its result and verify foreground identity before
    sending. Return `E_ACCESSDENIED` if the request is refused or foreground ownership has changed.
  - In `HostPlugin`, use a controllable foreground and input sink. Verify zero input for focus refusal, a missing
    target, and a different foreground window owned by the same process. Exercise focus loss between text batches.
    Verify `system.window.focus` reports refusal through the same path.

- [ ] **RV-06**: Harden timed `keys.press` sequences (`wait:<ms>`) (`RedXe/HostActions.cpp:320-360, 1193-1211, 1303-1310`)
  - Pending sequences lose target identity across waits. The resume path can skip a wait when no host window
    exists or timer creation fails, strand a sequence on host replacement, and discard deferred errors. The
    sequence and dock-resize preview also both use timer ID `0x5C8` on the same HWND, and the sequence wins
    dispatch ([Application.cpp](../../../RedXe/Application.cpp#L6658),
    [Application.h](../../../RedXe/Application.h#L504), [HostActions.h](../../../RedXe/HostActions.h#L93)).
  - Keep the selected window identity through each wait, including explicit `@foreground`, and cancel if it is
    gone or has lost foreground ownership. Resolve the foreground contract for unsuffixed timed sequences in
    `RV-08`. Fail if a required timer cannot be armed, omit trailing waits, cancel or safely re-arm on host
    replacement, and log deferred failures as `action-failed`. Give the two timers distinct IDs and guard the
    armed sequence so a stale `WM_TIMER` cannot advance or cancel its replacement.
  - In `HostPlugin`, cover per-wait and total wait bounds, ordered delivery, post-wait focus loss, arm failure,
    trailing waits, overlap cancellation, stale timer delivery, and host-window replacement. Exercise the
    actual dispatch for both timers and verify dock resize and chord delivery proceed independently.

- [ ] **RV-07**: Prevent `DrainSequenceSegment` from splitting a chord across the 32-`INPUT` `SendInput` batch boundary (`RedXe/HostActions.cpp:128-139, 342-356`)
  - **Trigger / Impact**: `DrainSequenceSegment` fills up to `16 * 10 = 160` `INPUT`s into one buffer and `Inject` chunks strictly at `kMaximumInputBatch` (32). Six `Ctrl+Shift+<key>` chords split `Ctrl DOWN, Shift DOWN` (batch 1) from `UP`s (batch 2); if batch 2 fails (UIPI/UAC), modifiers remain stuck down OS-wide with no hold timer tracking them.
  - Flush the current batch before adding a chord that exceeds the remaining capacity. Handle a short
    `SendInput` count as a failure and account for any down events already sent.
  - In `HostPlugin`, record individual injection calls using a test sink. Verify at least six modifier chords
    cross the batch limit with each chord intact. Simulate a short send and verify sequence cancellation and
    bounded cleanup of input the action actually pressed.

- [ ] **RV-08**: Reconcile `Specs/Plugins/Plugins_Actions.md:164` with non-blocking `keys.press` timer deferral (`RedXe/HostActions.cpp:335-338`)
  - **Trigger / Impact**: [Plugins_Actions.md](../../Plugins/Plugins_Actions.md) specifies `Sleep` for `wait:<ms>` (violating the 20 ms UI-thread budget), whereas the implementation uses `kSequenceTimerId` deferral returning `S_FALSE` and cancelling any prior pending sequence.
  - Update [Plugins_Actions.md](../../Plugins/Plugins_Actions.md), [Plugins_Zoom.md](../../Plugins/Plugins_Zoom.md),
    and the affected user examples to describe timer deferral, `S_FALSE`, foreground checks, and overlap and
    failure handling. Record the intended bare timed-sequence behavior. The proposed default is to bind the
    foreground present at the start of the sequence and cancel on a focus change.
  - Extend `Zoom` with default and custom target forwarding for the nine uncovered verbs using the fake host.

- [ ] **RV-46** Restore `request.actionUtf8 = "keys.press"` before the invalid `"Hyper+Q"` validation in
  [HostPlugin.Tests.Runner.cpp](../../../Tests/HostPluginTests/HostPlugin.Tests.Runner.cpp#L6773). Include a
  valid chord through the same action to show the negative case reaches the chord parser.

### Slice 1C SystemData and PowerSensors

- [ ] **RV-32** Correct driver I/O ownership and aborted-batch rate history. This slice owns `RX-SM-08` and the
  disk rollback portion of `RX-SM-07` in the [state-machine plan](ExplicitStateMachines_2026-11-10.md#shared-work-ownership).
  - Land driver I/O lifetime first. Cover the two PowerSensors helpers and the NetStorage path. On a
    noncompletion wait result, request cancellation and preserve request-owned `OVERLAPPED`, input/output
    storage, and event until terminal completion. Keep pending/retired storage bounded and keep a timed-out
    request's storage alive through retry, reset, and shutdown. Test a late completion after the cancellation
    deadline, a failed wait, and shutdown with a pending request in `SystemData`.
  - Reconcile `CollectSnapshots` rollback for `cpu.power` EMI/PDH baselines and the disk timestamps and
    counters in `ExternalRateHistory`. In `SystemData`, abort a batch after collection and verify the next
    successful CPU-power and disk samples use coherent baselines.
  - Follow up independently with a WIL owner for `cpuPowerPdhQuery`, test exports behind
    `REDXE_SYSTEMDATA_TEST_API` in `SystemData.Tests.Contract.h`, and H-27 public-field names in
    `SourceCpuPowerStorage` and the scheduling test `Viewer`. Inventory the test exports, the telemetry test
    entry point, and the shipped ProcessMonitor/LogGraph extents in [Plugins_API.md](../../Plugins/Plugins_API.md).

- [ ] **RV-09**: Fix misaligned `cpuPowerPdhBuffer` (`8k + 2`) and unaligned `EMI_CHANNEL_V2` / `emiIoBuffer` / `detailBytes` casts (`Plugins/SystemData/PowerSensors.h:161-170`, `Plugins/SystemData/PowerSensors.cpp:257-291, 402, 483-488, 713-715`)
  - **Trigger / Impact**: Two `bool` fields precede `std::array<std::byte, 8192> cpuPowerPdhBuffer`, placing it at an `8k + 2` offset before casting to `PDH_FMT_COUNTERVALUE_ITEM_W*` (8-byte alignment); `emiIoBuffer` and `detailBytes` also have alignment 1. In EMI v2 parsing (`L273-L288`), `EMI_CHANNEL_V2_LENGTH(ChannelNameSize) = 6 + ChannelNameSize` advances `cursor` by 2-byte increments (or odd if driver-supplied), causing unaligned `MeasurementUnit` reads (ARM64/UBSan UB) and UB pointer arithmetic `cursor + stepSize > end`.
  - **Repair**: Add `alignas(std::max_align_t)` to `emiIoBuffer`, `cpuPowerPdhBuffer`, and `detailBytes`; copy `EMI_CHANNEL_V2` fields via `std::memcpy`; check bounds via subtraction (`static_cast<size_t>(end - cursor) < stepSize`).
  - In `SystemData`, parse EMI v2 metadata with a valid channel starting at a misaligned offset and verify the
    decoded name and measurement unit.

- [ ] **RV-10**: Stop 1 Hz EMI SetupAPI + `CreateFileW` + 4-IOCTL storm and reject `ChannelCount > 64` or truncated metadata (`Plugins/SystemData/PowerSensors.cpp:258-262, 389-401`)
  - **Trigger / Impact**: `L258` clamps `channels = min(metaV2->ChannelCount, 64)` instead of skipping devices with `ChannelCount > 64` (e.g., 64+ core Threadripper/EPYC/Xeon) or truncated metadata. `SampleCpuPowerEmi` then passes an undersized `needed` buffer, failing `IOCTL_EMI_GET_MEASUREMENT` with `ERROR_INSUFFICIENT_BUFFER`. Any measurement failure calls `ResetEmiDevices(state)` without setting `emiUnavailable` or a cooldown, repeating SetupAPI enumeration + handle open + 4 IOCTLs every second indefinitely.
  - **Repair**: Skip EMI v2 devices when `metaV2->ChannelCount > kRedXeMaximumEmiChannels`, measurement bytes exceed `emiIoBuffer.size()`, or parsed channels `< metaV2->ChannelCount`; add a bounded failure counter/cooldown before retrying EMI.
  - In `SystemData`, cover valid EMI v1/v2 metadata, v2 `ChannelCount > 64`, a truncated record, and a measurement
    failure. Verify refusal or bounded retry as appropriate.

- [ ] **RV-11**: Fix `SampleCpuPowerPdh` `NaN` leak, `PDH_MORE_DATA` infinite retry, and cold double `PdhCollectQueryData` (`Plugins/SystemData/PowerSensors.cpp:472-506`)
  - **Trigger / Impact**: `L503` checks `watts < 0.0 || watts > kMaximumPlausibleW` without `!std::isfinite(watts)`, allowing `NaN` to publish with `RedXeDataQualityGood`. `L484` retries forever on `PDH_MORE_DATA` (> ~90 Energy Meter instances). `L472` + `L476` execute two back-to-back `PdhCollectQueryData` calls with 0 ms elapsed on cold init.
  - **Repair**: Check `!std::isfinite(watts) || watts < 0.0 || watts > kMaximumPlausibleW`; prime once on cold init; latch `cpuPowerPdhUnavailable` (or cool down) on `PDH_MORE_DATA` or persistent failure.
  - In `SystemData`, exercise NaN, cold priming, and repeated `PDH_MORE_DATA`. Verify good-quality results are
    finite and failed acquisition retries stay bounded.

- [ ] **RV-12**: Fix `EnsureEmiReady` setting `emiPartialCoreSkipped = true` on its own adopted `fallbackDevice` (`Plugins/SystemData/PowerSensors.cpp:328-367, 416`)
  - **Trigger / Impact**: When one EMI device exposes `_Total` + `_CORE` (no `_PKG`), `L343` sets `sawSkippedCoreDevice = true` before `L345-L352` adopt that exact device into `fallbackDevice`. `L367` then sets `emiPartialCoreSkipped = true`, permanently hiding `coreWatts`. Conversely, core-bearing devices skipped past `kRedXeMaximumEmiDevices` (`L328`) are not flagged.
  - **Repair**: Set `sawSkippedCoreDevice` only when a core-bearing device is actually discarded (including overflow beyond `kRedXeMaximumEmiDevices`), never for the adopted `fallbackDevice`.
  - In `SystemData`, cover an adopted `fallbackDevice` with a `_CORE` channel and a separate core-bearing
    device skipped because of the device cap.

- [ ] **RV-13**: Fix `RedXeClassifyCpuPowerChannel` double-counting unlisted `RAPL_Package0_<subdomain>` channels (`Plugins/SystemData/PowerSensors.cpp:926-940`)
  - **Trigger / Impact**: `L936` classifies any channel containing `"Package"` and not `"Core"` as `Package` unless it matches the 7-entry blocklist, summing unlisted subdomains (`_PLATFORM`, `_SOC`, `_VDDCR_SOC`, `_L3`, `_IO`) on top of `RAPL_Package0_PKG`.
  - **Repair**: Match package channels explicitly (`_PKG`, `CPU Package`, or ends-with `Package`) rather than catch-all substring inclusion.
  - In `SystemData`, cover `RAPL_Package0_*` subdomains and `RedXeComputeEmiWatts` at `0 W` and above `5000 W`.

### Slice 1D ProcessViewer correctness

- [ ] **RV-14**: Make allocations failure-safe in `noexcept` widget construction and initialization
  (`ViewerWidget`, `LogGraphWidget::Initialize`, `LogGraphWidget::LoadCacheLocked`, `ProcessMonitorWidget::Initialize`)
  - **Trigger / Impact**: `std::make_unique<T>()` throws `std::bad_alloc` inside `noexcept` boundaries, calling `std::terminate()` on OOM instead of returning `E_OUTOFMEMORY` (rendering the subsequent `nullptr` checks dead code).
  - Return `E_OUTOFMEMORY` on object-allocation failure at the widget boundary and preserve viable state if
    optional history seeding fails. Cover allocation inside constructors as well as the allocation of the
    object. `RV-36` owns the subsequent scratch-storage optimization.

- [ ] **RV-15**: Clear `_animationScheduled = false` on `ProcessMonitorWidget::Prepare` failure (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:847-853, 881-884, 928-948`)
  - **Trigger / Impact**: If `Prepare` fails while `_animationScheduled == true`, `Render` returns `S_FALSE` at `L883` before updating `_animationScheduled`, while `GetNextFrameDelayMilliseconds` keeps returning `33 ms` indefinitely.
  - **Repair**: Clear `_animationScheduled = false;` in the `if (FAILED(result))` branch at `L849`.
  - In `HostPlugin`, fail `Prepare` during an active animation, verify that the scheduled 33 ms wake stops,
    and verify a valid later preparation can schedule again.

- [ ] **RV-16** Publish one prepared ProcessMonitor revision for the host frame.
  - `IngestSnapshot`, `Prepare`, and `Render` lock their individual model accesses. The worker can still publish
    a new revision between them, causing glyph preparation and drawing to use different rows. The tile draw can
    also mutate shared paging and expire rows before the raised draw.
  - Stage incoming data until preparation. Use the same prepared revision for tile and raised draws, keep each
    view's paging and hit-test state coherent, and advance model animation at most once per host frame.
  - In `HostPlugin`, deliver a snapshot with new Unicode glyphs between prepare and draw and between the two
    draws. Verify both views draw the prepared revision, with different page sizes and consistent animations.
    Verify the next preparation picks up the pending rows.

- [ ] **RV-17**: Fix bogus `vals[8]` `createTime100ns` read in `ProcessMonitorWidget::IngestSnapshot` (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:500-503` vs `Plugins/SystemData/SystemData.cpp:165-189`)
  - **Trigger / Impact**: `process.activity` publishes only 8 columns (`0..7`), leaving `createTime100ns == 0` (disabling PID-reuse checks at `ProcessMonitorModel.cpp:679`). If a 9+-column `process.list`-shaped row is ever passed, column `8` is `sessionId` (column `22` is creation time), falsely breaking cross-session parent-child links.
  - Read the eight fields in the [`process.activity` contract](../../Plugins/Plugins_API.md) and remove the
    optional ninth-field read. Any future creation-time field requires an explicit dataset contract decision.
    Test an eight-field activity row and verify an extra field cannot affect identity in the ProcessMonitor fixture.

- [ ] **RV-18**: Fix `ProcessMonitorModel::Resort` strict-weak-ordering UB, PID cycles, and `ByName` 2->1 shrink ghost row (`Plugins/ProcessViewer/ProcessMonitorModel.cpp:464-499, 698-718, 772-786, 854-877, 964-984`)
  - **Trigger / Impact**: In `Resort` (`L488-L498`), two distinct groups tying on `(rootCpu, rootMem, rootPid)` break transitivity of equivalence (`std::sort` UB; asserts in MSVC Debug); in Memory mode, `_bucketOrder` (`L967`) omits `pidA < pidB` unlike `exitOrder` and the merge loop (`L1010, L1130`). A recycled-PID 2-cycle (`B <-> C`) assigns `B.rootIndex = C` and `C.rootIndex = B`. In `ByName` mode, when 1 of 2 processes exits, the survivor switches `groupKey` from `nameHash | kByNameKeyFlag` to `identityKey`, causing `L854-L877` to emit a ghost red exiting `name ·2` aggregate row beside the live survivor, and newly spawned non-lead children skip `RecordAppear`.
  - **Repair**: Break cross-group metric ties with `ka.groupKey < kb.groupKey` and unify `pidA < pidB` in Memory mode; break PID cycles deterministically; check live `nameHash` (or keep stable `groupKey`) before adding an exiting aggregate and record `RecordAppear(node.identityKey, nowMs)` for new `ByName` children.
  - In `HostPlugin` telemetry model tests, cover `StrictTree` ordering and PID cycles, equal metrics and Memory
    precedence, and a `ByName` group shrinking from two members to one. Verify that the survivor appears once,
    the old two-member aggregate is absent, and new children get the documented appearance animation.

- [ ] **RV-19** Reconcile trace limits and the 1800 s window with PR #221's shared history.
  - At `17b9380` the shared ring still holds 1,024 samples, the spline workspace still evaluates at most 1,024
    points, and `TraceDrawList` still caps at 24,576 vertices. Confirm the worst-case ribbon, grid, and pointer
    vertex count and the interpolation step at the extra edge knot on the current render path.
  - Budget the entire draw, including right-edge segments and pointers. Preserve smooth interpolation at the
    1,024/1,025 boundary and make the retained history span the supported 1800 s window. Review any storage
    proposal against the 288 KiB module-cache cap and update the performance contract with the accepted bounds.
  - In `HostPlugin`, run a dual-series WARP render with a full 1,024-sample history, edge interpolation, and
    `timeWindowSeconds = 1800`. Assert complete geometry, right-edge pixels and level pointers. Use synthetic
    timestamps to exercise the maximum window at the supported sample cadence.

- [ ] **RV-20**: Eliminate uninitialized struct padding in `_configHash` and enforce `RedXeDataValue::sizeBytes` ABI checks
  (`ProcessViewer.cpp` provider creation, `ProcessMonitorWidget.cpp` options hashing and `IngestSnapshot`,
  `LogGraphWidget.cpp` data ingest)
  - **Trigger / Impact**: Hashing raw structs with 3 trailing/internal padding bytes after `bool hideIdle` causes spurious cache misses; `LogGraphWidget` and `ProcessMonitorWidget` skip `values[i].sizeBytes == sizeof(RedXeDataValue)` required by [Plugins_API.md](../../Plugins/Plugins_API.md).
  - **Repair**: Pack/hash explicit fixed fields with zero padding and reuse `RowValues` validation.
  - Test stable hashing for equal authored options and verify the ProcessMonitor and LogGraph ingest paths reject
    malformed `RedXeDataValue` record sizes without publishing a sample.

### Slice 1E Build CI and documentation

- [ ] **RV-21**: Enforce Allowed Write Locations (Fail Closed) in `measure-av-views.ps1:33-34, 117` and `Build/Package.psm1:272-273, 557-558`
  - **Trigger / Impact**: Arbitrary `-OutputPath` / `-OutputDirectory` inputs create directories and write artifacts without `Assert-CiContainedPath` containment or reparse-point checks.
  - **Repair**: Validate via `Assert-CiContainedPath` against `.build` (or an explicit authorized parent root) before creating directories or writing files.
  - In `BuildProcess`, verify the default and an approved contained destination. Exercise refusal of an
    out-of-root destination and a reparse ancestor before directory creation or artifact removal.

- [ ] **RV-22**: Give `measure-av-views.ps1` a unique per-run output path in `Tools/Invoke-ProjectCi.ps1:85` and remove duplicate `GITHUB_OUTPUT` append at `L96`
  - **Trigger / Impact**: `L85` passes static `.build/reports/av-native-views.json`, causing `measure-av-views.ps1:34` to throw on reruns or multi-configuration qualification in one workspace; `L54` and `L96` append `evidence_directory=` twice.
  - **Repair**: Use a per-run filename (`av-native-views-<platform>-<config>-<guid>.json`) and remove the duplicate `L96` write.
  - Verify two consecutive runs for one profile keep distinct receipts and write the `evidence_directory` output once each.

- [ ] **RV-23**: Make `test.ps1:270, 749` locale-safe on `fr-FR` Windows hosts
  - **Trigger / Impact**: Embedded `RedXe/Lang/fr-FR/Strings.rc:10` localizes `IDS_COMMAND_UNKNOWN_ARGUMENT` via `LoadStringW`, causing `test.ps1`'s hardcoded English `-notmatch 'Unknown argument "--no-such-switch"'` to fail `LauncherAlias` and `HostSmoke` on French Windows.
  - **Repair**: Assert exit code `2` + presence of `--no-such-switch` (or locale-aware matching), or force neutral/English UI language in those test invocations.

- [ ] **RV-24**: Fix broken `docs/plugins/zoom.md:67-69` example and align `isolateXeneonDisplay` / `columnMode` descriptions
  - **Trigger / Impact**: `docs/plugins/zoom.md:67-69` uses invalid glyph names `"MicOff"` and `"Contact"` (`Common/Actions/FluentGlyphNames.h:20-37`) and bare `"target": "exe:msedge.exe"` on `zoom.raiseHand` (rejected by `ValidateTarget`; requires `"Alt+Y@exe:msedge.exe"`). `Specs/SettingsStore.schema.json:38-41`, `RedXe/Settings.h:22-23, 46, 334`, and `RedXe/XeneonIsolation.h:9-11` claim mouse fencing (`WH_MOUSE_LL`) and AppBar reservation contrary to `Application.cpp`, [Core_Settings.md](../../Core/Core_Settings.md), and [UI_Windowing.md](../../UI/UI_Windowing.md). [Core_Settings.md](../../Core/Core_Settings.md) (`L315`) and `ProcessMonitorWidget.h:12` state `columnMode: "auto"` uses 2 columns at >= 560 DIP rather than dynamic 1–6 columns (`ProcessMonitorWidget.cpp:304-308`), and `Specs/SettingsStore.schema.json:159-163` lacks a `description` for `columnMode`.
  - **Repair**: Update `docs/plugins/zoom.md:67-69`, `Specs/SettingsStore.schema.json`, `RedXe/Settings.h`, `RedXe/XeneonIsolation.h`, [Core_Settings.md](../../Core/Core_Settings.md), and `ProcessMonitorWidget.h`.

- [x] **RV-25** Closed by inspection at `17b9380`. `git ls-files --eol` showed LF in the index for all 17 files
  and checkout endings that match [.gitattributes](../../../.gitattributes). CRLF applies to the five C++ pairs
  (`LogGraphWidget`, `LogTraceGpu`, `ProcessMonitorModel`, `ProcessMonitorWidget`, `ProcessViewerHistoryCache`),
  `TracePixel.hlsl`, `TraceVertex.hlsl`, and `RedXe/XeneonIsolation.h`. LF applies to `docs/actions.md`,
  `docs/plugins/README.md`, `docs/plugins/zoom.md`, and `Specs/Plugins/Plugins_Zoom.md`.

- [ ] **RV-47** Map `Plugins/ProcessViewer/**` and `Common/Actions/**` in
  [Tests/test-scopes.json](../../../Tests/test-scopes.json) before relying on affected coverage for those paths.
  In `BuildProcess` or a scoped planner fixture, show that representative C++, header, and shader inputs select
  their consumer suites and that an unknown input retains the conservative fallback.

---

## Phase 2 — Medium-Priority Defects, Resilience & Contract Drift

### Host lifecycle follow-up

- [ ] **RV-26** Confirm and handle presentation outcomes across session transitions.
  - The [December 4 pacing receipt](../../../Measurements/EcosystemAuditRemediation_2026-12-01/README.md#live-frame-pacing-on-windows-x64)
    held `DXGI_STATUS_OCCLUDED` as the prior result during lock and recorded `S_OK` under ordinary window overlap
    and after unlock. Confirm the result and scheduler behavior on the current swap chain, including the reported
    locked-session renderer test failure.
  - Give completed presentation, skipped presentation, and rebuilt resources explicit outcomes. Preserve
    inactive message waits and allow a fresh frame on resume. Advance pacing and clear recovery bookkeeping
    only on a completed presentation. Use the same readiness handling as `RV-01`.
  - In `HostPlugin`, exercise each applicable outcome and show lock/minimize/cloak admission blocks waits,
    a rebuild schedules a fresh frame, and the next eligible frame presents once. Retain the actual `Present`
    results from the applicable live session checks in `RV-50`.

- [ ] **RV-27** Make renderer teardown, partial creation, and resize failure transactional
  (`Renderer::ReleaseDeviceResources`, `CreateDeviceResources`, `Resize`).
  Release swap-chain references and flush deferred D3D state in safe order. Clean up after partial creation and keep
  the render target, dimensions, and suspension state consistent after resize failure. In `HostPlugin`, exercise
  the partial-init and resize failure paths, then verify WARP recovery and a new successful present.

### Settings actions and ProcessViewer follow-up

- [ ] **RV-29**: Reject embedded NUL (`\u0000`) bytes by using `std::string_view(yyjson_get_str(v), yyjson_get_len(v))` (or explicit `find('\0')` checks) instead of `std::strcmp` / truncated NUL buffers in `RedXe/Settings.cpp:277, 416-418, 486-505`, `RedXe/SettingsV4.cpp:415, 951-969`, `RedXe/HostActionCatalog.cpp:226-244`, and `RedXe/PluginManager.cpp:258-266`.
  - In `Settings`, cover embedded NULs in ProcessMonitor, LogGraph, Weather, and object keys. Verify fields follow
    the owning parser's rejection or fallback behavior without accepting a truncated prefix.
- [ ] **RV-30**: Fix `noexcept` allocating helpers that defeat callers' `catch (const std::bad_alloc&)` handlers (`Common/Resources.h:48-89`, `RedXe/Main.cpp:97-126`, `RedXe/Settings.cpp:954-977`, `RedXe/SettingsV4.cpp:425-498, 1038-1052, 1308-1433, 1572-1671`).
- [ ] **RV-31**: Fix CLI and `RedXeLauncher` edge cases: route `RedXeLauncher/Main.cpp:28-32, 223-226` errors to stderr when attached/redirected or unattended and wrap `Launch()` in `try/catch`; use strict decimal digit parsing for `--after`/`--widget` and reject duplicate/stray `--crash-test-directory=` (`RedXe/Main.cpp:62-85, 265-286`); require non-empty value after `=` for `OptionalJoined` switches like `--probe=` (`RedXe/CommandLine.h:267, 342-353`).
  - Cover argument boundaries in `Settings` and error routing in `LauncherAlias`/`HostSmoke`. Reuse the
    existing `RedXeLauncherWaits` test for switch-like separate operands (`RX-SM-21`).
- [ ] **RV-33**: Widen `QueryFullProcessImageNameW` buffer beyond `MAX_PATH` and skip `DWMWA_CLOAKED` windows in `Common/Actions/WindowSelector.cpp:68-90`.
- [ ] **RV-34** Fix ProcessViewer GPU ownership, graph presentation, and cache isolation.
  - Balance repeated `OnDeviceCreated`/`OnDeviceLost` calls for ProcessMonitor, LogGraph, and classic viewers,
    including partial creation failure. Preserve CPU atlas data until the replacement D3D11 resources succeed.
    In `HostPlugin`, verify WARP recovery with a surviving sibling widget and a rebuilt device.
  - Use the correct scale in the NetworkGraph subtitle and scope `observedPeak` to the visible window. Verify
    linear-scale presentation and a peak aging out while lower samples remain.
  - Recheck reset stack use and ownership in `ProcessViewerHistoryCache`. Clear bounded records under the
    existing lock. Keep #221's raw history scoped to host and metric. Where state depends on view settings,
    keep it local to the widget or key it by instance and configuration. Verify co-visible graphs with different
    settings share samples and retain independent view state, and verify isolation across host lifetimes.

### Tooling and documentation follow-up

- [ ] **RV-35**: Resolve tooling, packaging, localization, project-filter, and documentation/plan drift:
  - In `Build/PairedWorktree.psm1`, use the pinned engine's `Ci.Policy.psm1`, resolve `$Source` to a commit,
    and validate nested `.ci-engine` containment during cleanup. In `PairedWorktree.Tests.ps1`, exercise
    nested checkout cleanup and non-SHA `HEAD`/branch inputs.
  - `test.ps1:373` & `Tests/BuildProcessTests/Invoke-ToolingTests.ps1:13-14`: add `$LASTEXITCODE` checks after child script calls; add `-StandardOutputEncoding $utf8` at `test.ps1:631, 675`.
  - Decide and reconcile `RedXe/Lang/fr-FR/Strings.rc` coverage (3/66 `IDS_*` entries) and `validate.ps1:130-140` completeness checking.
  - Reconcile Windows 10 2004 (`Build/Package.psm1:231`, `docs/usage.md:7`) vs Windows 11 `10.0.22000.2600` (`.ci/project.json:82`, `Tests/BuildProcessTests/PackagingTests.ps1:342`).
  - Reconcile link and index metadata for `ZoomBoundaryProcessMonitorAndLogGraphs_2026-12-07.md` and
    route its open qualification to the corresponding active gates. Preserve the recorded results and document
    executed validation and open obligations in the relevant [Changes workflow](../../Core/Core_Changes.md) records.
  - Update [Core_SourceLayout.md](../../Core/Core_SourceLayout.md) (`ProcessViewerHistoryCache.*`, `Trace*.hlsl`, `PairedWorktree.psm1`, `PairedWorktree.Tests.ps1`, `Invoke-ProjectCi.ps1`) and refresh stale `Last reviewed` dates; add 12 missing files to `Plugins/ProcessViewer/ProcessViewer.vcxproj.filters:8-26`; add `Telemetry` page to `docs/usage.md:50-53` and `hideIdle` to `docs/plugins/README.md:14`.

---

## Phase 3 — Performance & Resource Optimizations

For `RV-36` through `RV-39`, compare exact baseline and candidate Release builds on the same host, with the same
pins, rendering mode, settings, and telemetry fixture. Measure visible tile/raised rendering, a page switch, and
steady hidden/off-page behavior. Retain private bytes, steady allocations, CPU/frame or preparation time, and
wake/present counts as applicable to each change. Use deterministic WARP output for visual comparisons and the
[runtime probe](../../Core/Core_PerformanceAndResources.md#production-resource-probe) for application observations.
Keep the receipts with the [run-evidence contract](../../Testing/Testing_RunEvidence.md) and attribute the result to
the tested slice.

- [ ] **RV-36** Share bounded `ViewerDrawList` and `TraceDrawList` scratch on their respective GPU resource owners.
  Copy the rows needed for the visible ProcessMonitor pages after `RV-16`. In `HostPlugin`, verify steady `Render`
  allocates zero heap memory with `_CrtSetAllocHook` and compare WARP output across multiple co-visible widgets,
  tile/raised draws, and the baseline. Measure the private-byte change.
- [ ] **RV-37** Remove per-sample whole-widget history saves from classic Viewer and ProcessMonitor ingestion
  (`ViewerWidget::SaveCacheLocked` and `ProcessMonitorWidget::IngestSnapshot`). Save at hide, destruction, and
  relevant interactive changes while preserving warm reopen behavior.
  - PR #221 removed the full LogGraph save in its production ingest path. Preserve the O(1) shared metric
    append and its sequence deduplication, and reuse the cross-widget continuity tests.
  - In `HostPlugin`, verify warm history after hide/reopen or widget recreation. Use deterministic WARP pixels
    to verify LogGraph restoration from the shared ring and record the per-sample copy cost for the remaining paths.
- [ ] **RV-38** Add an in-place fade-only path in `ProcessMonitorModel::Tick` and use bounded lookup storage
  for quadratic ingest work where the matched fixture shows a gain. Verify equivalent row ordering, compaction,
  and fade results, and measure prepare/update CPU time at the supported maximum row count.
- [ ] **RV-39** Prepare ProcessMonitor glyphs for the visible tile/raised pages and invalidate glyph readiness on
  page changes or shared atlas eviction. Use the prepared revision from `RV-16` and cover the shared part of
  `RX-SM-09` in the same change. In `HostPlugin`, verify Unicode survives page changes and a sibling's atlas
  use. Measure glyph preparation cost and verify off-page churn adds zero fade wakes.
- [ ] **RV-40**: Hoist `Utf8ToWide` out of `EnumerateWindows` into `SelectWindows` (`Common/Actions/WindowSelector.cpp:91-95`).

---

## Phase 4 — Simplification & Deduplication

- [ ] **RV-41**: Remove ~70 lines of dead mouse-fence helpers in `RedXe/XeneonIsolation.h:13-105` (or isolate/document clearly as optional and fix `int64_t` `dx * dx + dy * dy` overflow at `L91`).
- [ ] **RV-42**: Extract shared `ProcessMonitorSettings.h` and `LogGraphSettings.h` headers (mirroring `StudioClockSettings.h`) and consolidate ~300 lines of duplicated closed-set validators across `RedXe/Settings.cpp:345-599` and `RedXe/SettingsV4.cpp:704-1026`.
- [ ] **RV-43**: Deduplicate `ProcessViewer` JSON options parsers (~150 LOC across `ProcessViewer.cpp`, `LogGraphWidget.cpp`, `ProcessMonitorWidget.cpp`), `PanelColorFromOptions`, `RowValues`/`TakeU64`/`TakeF64`, `IsFilterAdapterName` (remove duplicate `L"LightWeight Filter"`), and `SmootherStep`; remove dead code (`ViewerGpuLock`/`Unlock`, write-only `g_mapCount`/`g_drawCount`/`g_typographyCount`, `TraceDrawList::AddTriangle`, `GroupBucket::isNewGroup`, `kTextR/G/B`, tautology `nowMs == startMs ? 1.0f : 1.0f`, and redundant static-atlas glyph lists).
  - Before consolidating parser paths, add negative options cases for ProcessMonitor and LogGraph in `HostPlugin`.
    Use `Settings` to verify the corresponding closed-set validation and defaults.
- [ ] **RV-44** Consolidate PowerSensors I/O helpers after `RV-32` passes its lifetime and cancellation tests.
  Deduplicate `ContainsIgnoreCase` and `Utf8ToWide` under `Common/` where their callers have compatible contracts.
- [ ] **RV-45**: Wrap ~25 repeated `Invoke-RedXeStreamingProcess` calls into an `Invoke-RedXeTestProcess` helper and remove dead `finally`/guard blocks in `test.ps1:607-609, 635-637, 908-916`; replace `LocalFreeDeleter` with `wil::unique_hlocal_ptr<wchar_t*>` in `RedXe/Main.cpp:23-32`; add `consteval` index verification and update stale `"Zoom web"` metadata in `Plugins/Actions/Zoom/Zoom.cpp:25-26, 149-161`.

---

## Phase 5 Qualification and closeout

The original test groups now track coverage in their implementing items.

- **RV-48** Windowing integration is in [Slice 1A](#slice-1a-host-windowing-and-crash-handling) under `RV-01`,
  `RV-02`, `RV-04`, and `RV-28`.
- **RV-49** Crash, input, and SystemData regressions are in Slices 1A–1C. ProcessViewer model, graph, and
  scheduling coverage is in Slice 1D and `RV-34`. Allocation, cache, and parser coverage is in `RV-36`,
  `RV-37`, and `RV-43`. Settings and paired-worktree coverage is in `RV-29` and `RV-35`.

- [ ] **RV-50** Complete and record closeout against the tested candidate revision.
  - Run `.\validate-specs.ps1`, `.\validate-skills.ps1`, `.\Tools\Test-Changelog.ps1 -Base origin/main`,
    `.\format.ps1 -Check`, and `.\Test-Changes.ps1 -Mode PrePush`. Under
    [Build_Process.md](../../Build/Build_Process.md#scoped-iteration-and-qualification), PrePush runs x64 Debug,
    Release, and ASan Debug tests and builds the three ARM64 profiles. For outstanding full-suite obligations,
    specify the platform and configuration on `.\test.ps1 -Full` and reuse exact successful evidence where eligible.
  - Record the local `.\package.ps1 -Platform x64` clean-extraction smoke. For native Release qualification,
    link both x64 and ARM64 native regression/probe and production ZIP smoke receipts for the same source
    revision through [Unified CI](../../Build/Build_UnifiedCI.md).
  - Capture the matched Telemetry evidence for Phase 3. Record applicable real windowing checks from
    [UI_Windowing.md](../../UI/UI_Windowing.md), including actual lock/resume when presentation policy changes.
    Use [the delivery plan](DeliveryRedTeam_2026-10-31.md#p3-standing-limits) for the open live RDP and compositor
    checks. Run any focus-taking acceptance under the repository's interactive desktop rules.
  - Close the plan after its in-scope regressions and gates have source-bound receipts. Land durable contract
    updates and affected user docs, update inbound plan links and both plan indexes when moving this plan to
    `Specs/Plans/Done/`, and add the closing `Changes/` fragment.
