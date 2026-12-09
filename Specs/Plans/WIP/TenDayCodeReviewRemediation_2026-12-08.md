# RedXe 10-day code review remediation

Status: ACTIVE
Created: 2026-12-08
Review scope: `682b1e5ba759562c4a4123665a63ce3825dddfe0` (`2026-11-28`) -> `0f5b3d0cae0cdcc99c289a6311e7146ffe2f7cdb` (`2026-12-04`) plus the December 7–8 changes (subsequently merged into `main` as PR #219, `0a8f0c4`).

Execution reviewed on 2026-12-09 at `644b4cae18b5843792d8c1cf2b2698e40aca37eb`. This includes the shared metric
history rings from PR #221, the first state-machine and presentation fixes from PRs #224–225, and the input and
crash-store fixes from PR #226. Before each slice, compare its source paths and tests with current `origin/main`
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

1. Keep the merged input and crash fixes as the baseline. Add the remaining timer-dispatch coverage and map
   affected suites before relying on narrow test selection.
2. Land `RV-01` independently. Group the XENEON transitions (`RV-02`, `RV-04`, `RV-28`). Check the presentation
   changes from PR #225 and record the remaining live qualification under `RV-50`.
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

## Proposals removed during review

| Proposal | Disposition |
| --- | --- |
| Renormalize the 17 files in `RV-25` | `git ls-files --eol` at `644b4ca` reports LF in the index and the checkout endings required by `.gitattributes`. |
| Add a cursor fence or a full-monitor AppBar for XENEON isolation | [Core_Settings.md](../../Core/Core_Settings.md) defines isolation as topmost tool-window chrome with native touch. Remove the obsolete wording and unused fence helpers under `RV-24` and `RV-41`. |
| Force the same Windows floor for ZIP and WinGet delivery | The portable app and the WinGet distribution have separate contracts. [Build_Packaging.md](../../Build/Build_Packaging.md#winget-manifest-winget-manifestps1-buildwingetpsm1) and the manifest fixture deliberately require `10.0.22000.2600` for WinGet. Document both floors where users choose a delivery channel. |
| Read creation time from a ninth `process.activity` field | The published dataset has eight values. Keep those eight fields and use the existing identity inputs. Creation time requires an explicit dataset change. |
| Rewind an aborted PDH query | PDH owns its collection history. Discard the candidate counter and prime two new collections before using the rate again. Disk and EMI baselines can be restored while their device generation still matches. |
| Require every French string to be translated in this slice | The resource contract allows partial translations with an English fallback. The host test verifies compiled French resources and fallback. |
| Treat `--probe=` as an unknown switch | The parser already rejects an empty value and supplies probe-specific usage. The alias now waits for invalid probe invocations and relays their result. |
| Wrap every native test invocation in one process helper | The calls have distinct timeouts, output callbacks, capture behavior, and error contracts. The existing streaming runner provides common transport. |
| Treat the original Zoom and Telemetry implementation record as qualification | The [historical Zoom and Telemetry plan](../Done/ZoomBoundaryProcessMonitorAndLogGraphs_2026-12-07.md) records its original build and capture results. `RV-26` and `RV-50` own the outstanding session and graphics qualification. |

The performance review also narrowed RV-38 to bounded parent lookup. The fade path still handles expiry,
compaction, and row ordering together. A future fade-only implementation needs repeatable prepare-time
evidence at the supported row cap before it changes that behavior.

## Execution evidence

The [December 9 evidence packet](../../../Measurements/RemediationReview_2026-12-09/README.md) records the
candidate source, paired Release workload, window checks, and retained run locations.

| Work | Evidence |
| --- | --- |
| Dock readiness and renderer rollback (`5feee66`, `9e35386`) | x64 Debug `LauncherAlias`, `Zoom`, `Settings`, `HostPlugin`, and `HostSmoke` passed in `20261209T162327405Z-35184-335a6f52a9304752bd8da52e7f802ae2`. This covers grip-frame and waitable decisions, failed `ResizeBuffers`, resource retirement, and retry after partial initialization. |
| SystemData cancellation and power telemetry (`1bd7c00`) | x64 Release `SystemData` and `SystemDataPhase0` passed in `20261209T163254950Z-74764-251b12ec424f4ec5993d11423b5f6ff1`. The fixture covers failed waits, late completion, and source teardown. The EMI tests cover an unaligned second record, truncation, and rejected package subdomains. |
| Settings, launcher aliases, and process-wide error routing (`65a64cb`) | x64 Release `LauncherAlias`, `Settings`, and `HostSmoke` passed in `20261209T165421672Z-58376-a4a20cb0de6449c58ed478ea0f78b700`. This includes the missing-target stderr check, strict decimal input, stray and duplicate overrides, and hidden crash probes. |
| ProcessViewer and timer integration | The focused x64 Debug `--viewer-scheduling` WARP fixture and hidden `--self-test --warp` passed on the local candidate. The WARP fixture checked a dual-series 1,800-second history and graph peak expiry. The actual main window dispatched both the dock resize and input sequence timers with device access disabled. |
| Energy-meter fixtures and batch rollback | x64 Release `SystemData` and `SystemDataPhase0` passed in `20261209T172133291Z-54100-5f13aac75e164b67bb772b070a02a3f8`. The cases cover EMI v1/v2 bounds, selection and cooldown, PDH priming, non-finite readings and oversized arrays, and aborted disk/EMI/PDH baselines. |
| Paired worktree cleanup | `PairedWorktree.Tests.ps1` passed with `HEAD`, branch, dirty nested engine, ownership, retention, and locked-worktree cases. |

The candidate `23c15ec` completed local PrePush with all 15 native suites in each x64 profile and all three
ARM64 cross-builds. The x64 production ZIP passed clean-extraction smoke. The physical XENEON checks covered
hide, minimize, restore, dock transitions, and actual lock/resume. RV-50 retains the open field, hardware
Telemetry, and hosted Release evidence.

---

## Phase 1 — Critical & High-Priority Correctness, Safety & Security Fixes

### Slice 1A Host windowing and crash handling

The candidate implements the launch, restyle, and crash-owner changes for RV-02, RV-04, and RV-28.
The physical XENEON passes covered hide/show, minimize/restore with resumed presentation, live isolation
toggles, dock transitions, and display-message placement correction using an offset owned window. Debug
launched with isolated chrome at the native XENEON size. Keep physical topology changes and crash-notice
ordering in the remaining acceptance.

- [x] **RV-01**: Fix autohide dock hide-slide final-frame `WaitForFrameLatency()` deadlock (`RedXe/Application.cpp:1087-1161`, `RedXe/Renderer.cpp:1142-1143`)
  - `WaitForFrameLatency()` acquires readiness before `TickDockSlide()` settles the hidden state. Preparation
    then skips widget work, but the stale `frameState.dockHidden` also suppresses the grip present. The host
    clears its saved readiness and can stall later frames waiting on the same swap chain.
  - Evaluate dock state after `TickDockSlide()` and allow the grip-only frame when widget preparation is suppressed.
    Keep the acquired permit across a skipped frame while the same waitable object is live. Track a real `Present`
    attempt and a new waitable generation separately from a successful return from `Render()`.
  - In `HostPlugin`, exercise the production frame-decision path with a bounded wait. The last hide step must present
    exactly one grip frame, then enter message-blocked idle. A reveal must present again on the same swap chain.
    Cover both display-rate and 30 fps policy, including a skipped attempt and swap-chain replacement.

- [x] **RV-02**: Fix `ApplyXeneonWindowChrome` re-entrancy on `WM_SIZE(SIZE_MINIMIZED)` and `WM_SHOWWINDOW(FALSE)` (`RedXe/Application.cpp:3162-3219, 6676-6686, 7101-7165`)
  - **Trigger / Impact**: Minimizing an isolated XENEON window calls `ApplyXeneonIsolationSettings()` -> `ApplyXeneonWindowChrome(false)`. Because a minimized window retains `WS_VISIBLE`, `wasVisible` is `true`, so `ApplyXeneonWindowChrome` hides the window, strips `WS_MINIMIZE` via `SetWindowLongPtrW(GWL_STYLE, ...)`, calls `PlaceStandardWindow(...)`, and calls `ShowWindow(SW_SHOWNOACTIVATE)` (`L3204`). That un-minimizes the window and synchronously dispatches a re-entrant `WM_SIZE(SIZE_RESTORED)`; returning to the outer `OnSize(..., minimized = true)` (`L7144-L7150`) resizes `_dashboardHost` and `_renderer` to `0x0`, leaving a visible window with a permanently suspended renderer. External `WM_SHOWWINDOW(FALSE)` hits the same `wasVisible` branch and immediately re-shows the window.
  - Determine the intended chrome from the setting, launch eligibility, dock mode, and XENEON presence. Preserve
    the hidden and minimized state across style changes and let the normal restore/show path resume rendering.
  - In `HostPlugin` or the application self-test, exercise a live settings toggle, minimize/restore, external
    hide/show, and dock ↔ isolated transitions on an owned window. Verify each final window and renderer state
    and verify a valid frame after restore.

- [x] **RV-03** Use `wil::unique_hfile` for the four crash-store `CreateFileW` owners.
  [PR #226](https://github.com/RedSalamanders/RedXe/pull/226) covers orphan retention, an absent marker,
  and preservation of an occupied temporary marker under strict handle checking. The isolated crash-store
  and fatal-process suites passed in all three x64 profiles at `950a3bd`.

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

- [x] **RV-05** Verify the selected window and its owner before targeted input.
  [PR #226](https://github.com/RedSalamanders/RedXe/pull/226) uses a controlled foreground and input sink to cover
  focus refusal, a missing window, a different foreground window in the same process, and focus loss between
  batches. The same guard handles `system.window.focus`.

- [x] **RV-06**: Harden timed `keys.press` sequences (`wait:<ms>`) (`RedXe/HostActions.cpp:320-360, 1193-1211, 1303-1310`)
  - [PR #224](https://github.com/RedSalamanders/RedXe/pull/224) assigned distinct timer IDs with compile-time
    assertions. [PR #226](https://github.com/RedSalamanders/RedXe/pull/226) keeps the target through waits,
    checks the armed window and deadline, handles arming failures and trailing waits, and logs deferred errors.
    Its HostPlugin tests cover ordered delivery, focus loss, bounds on each injection batch, failed arming,
    stale timer delivery, disappearing or recycled targets, and host-window replacement.
  - Verify individual and cumulative wait bounds through action validation. Exercise production dispatch
    for both the dock resize preview and chord timer on the same owned window.

- [x] **RV-07** Keep each chord whole across the 32-event injection limit and release accepted downs on a short send.
  [PR #226](https://github.com/RedSalamanders/RedXe/pull/226) proves the 30-plus-6 split for six modifier chords
  and verifies reverse-order cleanup of the keys the test sink accepted.

- [x] **RV-08** Document nonblocking deferral and initial foreground binding, including Zoom overrides.
  [PR #226](https://github.com/RedSalamanders/RedXe/pull/226) updated the action contract, implemented the
  starting-window policy, and passed default and custom target forwarding for all nine verbs through the fake host.
  [Plugins_Zoom.md](../../Plugins/Plugins_Zoom.md) records the host's later timer and execution result.

- [x] **RV-46** Restore `keys.press` before the unknown-modifier validation.
  [PR #226](https://github.com/RedSalamanders/RedXe/pull/226) validates `Ctrl+Shift+Q` and then refuses
  `Hyper+Q` through the same descriptor.

### Slice 1C SystemData and PowerSensors

- [x] **RV-32** Correct driver I/O ownership and aborted-batch rate history. This slice owns `RX-SM-08` and the
  disk rollback portion of `RX-SM-07` in the [state-machine plan](ExplicitStateMachines_2026-11-10.md#shared-work-ownership).
  - Land driver I/O lifetime first. Cover the two PowerSensors helpers and the NetStorage path. On a
    noncompletion wait result, request cancellation and preserve request-owned `OVERLAPPED`, input/output
    storage, and event until terminal completion. Keep pending/retired storage bounded and keep a timed-out
    request's storage alive through retry, reset, and shutdown. Test a late completion after the cancellation
    deadline, a failed wait, and shutdown with a pending request in `SystemData`.
  - Reconcile `CollectSnapshots` rollback for `cpu.power` EMI/PDH baselines and the disk timestamps and
    counters in `ExternalRateHistory`. In `SystemData`, abort a batch after collection and verify the next
    successful CPU-power and disk samples use coherent baselines.
  - Track the WIL owner for `cpuPowerPdhQuery`, test exports behind
    `REDXE_SYSTEMDATA_TEST_API` in `SystemData.Tests.Contract.h`, and H-27 public-field names in
    `SourceCpuPowerStorage` and the scheduling test `Viewer`. Inventory the test exports, the telemetry test
    entry point, and the shipped ProcessMonitor/LogGraph extents in [Plugins_API.md](../../Plugins/Plugins_API.md).

- [x] **RV-09**: Fix misaligned `cpuPowerPdhBuffer` (`8k + 2`) and unaligned `EMI_CHANNEL_V2` / `emiIoBuffer` / `detailBytes` casts (`Plugins/SystemData/PowerSensors.h:161-170`, `Plugins/SystemData/PowerSensors.cpp:257-291, 402, 483-488, 713-715`)
  - **Trigger / Impact**: Two `bool` fields precede `std::array<std::byte, 8192> cpuPowerPdhBuffer`, placing it at an `8k + 2` offset before casting to `PDH_FMT_COUNTERVALUE_ITEM_W*` (8-byte alignment); `emiIoBuffer` and `detailBytes` also have alignment 1. In EMI v2 parsing (`L273-L288`), `EMI_CHANNEL_V2_LENGTH(ChannelNameSize) = 6 + ChannelNameSize` advances `cursor` by 2-byte increments (or odd if driver-supplied), causing unaligned `MeasurementUnit` reads (ARM64/UBSan UB) and UB pointer arithmetic `cursor + stepSize > end`.
  - Use naturally aligned storage for typed EMI and PDH reads. Copy packed EMI v2 channel fields with
    `std::memcpy` and check the remaining span before advancing to each record.
  - In `SystemData`, parse EMI v2 metadata with a valid channel starting at a misaligned offset and verify the
    decoded name and measurement unit.

- [x] **RV-10**: Stop 1 Hz EMI SetupAPI + `CreateFileW` + 4-IOCTL storm and reject `ChannelCount > 64` or truncated metadata (`Plugins/SystemData/PowerSensors.cpp:258-262, 389-401`)
  - **Trigger / Impact**: `L258` clamps `channels = min(metaV2->ChannelCount, 64)` instead of skipping devices with `ChannelCount > 64` (e.g., 64+ core Threadripper/EPYC/Xeon) or truncated metadata. `SampleCpuPowerEmi` then passes an undersized `needed` buffer, failing `IOCTL_EMI_GET_MEASUREMENT` with `ERROR_INSUFFICIENT_BUFFER`. Any measurement failure calls `ResetEmiDevices(state)` without setting `emiUnavailable` or a cooldown, repeating SetupAPI enumeration + handle open + 4 IOCTLs every second indefinitely.
  - **Repair**: Skip EMI v2 devices when `metaV2->ChannelCount > kRedXeMaximumEmiChannels`, measurement bytes exceed `emiIoBuffer.size()`, or parsed channels `< metaV2->ChannelCount`; add a bounded failure counter/cooldown before retrying EMI.
  - In `SystemData`, cover valid EMI v1/v2 metadata, v2 `ChannelCount > 64`, a truncated record, and a measurement
    failure. Verify refusal or bounded retry as appropriate.

- [x] **RV-11**: Fix `SampleCpuPowerPdh` `NaN` leak, `PDH_MORE_DATA` infinite retry, and cold double `PdhCollectQueryData` (`Plugins/SystemData/PowerSensors.cpp:472-506`)
  - **Trigger / Impact**: `L503` checks `watts < 0.0 || watts > kMaximumPlausibleW` without `!std::isfinite(watts)`, allowing `NaN` to publish with `RedXeDataQualityGood`. `L484` retries forever on `PDH_MORE_DATA` (> ~90 Energy Meter instances). `L472` + `L476` execute two back-to-back `PdhCollectQueryData` calls with 0 ms elapsed on cold init.
  - **Repair**: Check `!std::isfinite(watts) || watts < 0.0 || watts > kMaximumPlausibleW`; prime once on cold init; latch `cpuPowerPdhUnavailable` (or cool down) on `PDH_MORE_DATA` or persistent failure.
  - In `SystemData`, exercise NaN, cold priming, and repeated `PDH_MORE_DATA`. Verify good-quality results are
    finite and failed acquisition retries stay bounded.

- [x] **RV-12**: Fix `EnsureEmiReady` setting `emiPartialCoreSkipped = true` on its own adopted `fallbackDevice` (`Plugins/SystemData/PowerSensors.cpp:328-367, 416`)
  - **Trigger / Impact**: When one EMI device exposes `_Total` + `_CORE` (no `_PKG`), `L343` sets `sawSkippedCoreDevice = true` before `L345-L352` adopt that exact device into `fallbackDevice`. `L367` then sets `emiPartialCoreSkipped = true`, permanently hiding `coreWatts`. Conversely, core-bearing devices skipped past `kRedXeMaximumEmiDevices` (`L328`) are not flagged.
  - **Repair**: Set `sawSkippedCoreDevice` only when a core-bearing device is actually discarded (including overflow beyond `kRedXeMaximumEmiDevices`), never for the adopted `fallbackDevice`.
  - In `SystemData`, cover an adopted `fallbackDevice` with a `_CORE` channel and a separate core-bearing
    device skipped because of the device cap.

- [x] **RV-13**: Fix `RedXeClassifyCpuPowerChannel` double-counting unlisted `RAPL_Package0_<subdomain>` channels (`Plugins/SystemData/PowerSensors.cpp:926-940`)
  - **Trigger / Impact**: `L936` classifies any channel containing `"Package"` and not `"Core"` as `Package` unless it matches the 7-entry blocklist, summing unlisted subdomains (`_PLATFORM`, `_SOC`, `_VDDCR_SOC`, `_L3`, `_IO`) on top of `RAPL_Package0_PKG`.
  - **Repair**: Match package channels explicitly (`_PKG`, `CPU Package`, or ends-with `Package`) rather than catch-all substring inclusion.
  - In `SystemData`, cover `RAPL_Package0_*` subdomains and `RedXeComputeEmiWatts` at `0 W` and above `5000 W`.

### Slice 1D ProcessViewer correctness

- [x] **RV-14**: Make allocations failure-safe in `noexcept` widget construction and initialization
  (`ViewerWidget`, `LogGraphWidget::Initialize`, `LogGraphWidget::LoadCacheLocked`, `ProcessMonitorWidget::Initialize`)
  - **Trigger / Impact**: `std::make_unique<T>()` throws `std::bad_alloc` inside `noexcept` boundaries, calling `std::terminate()` on OOM instead of returning `E_OUTOFMEMORY` (rendering the subsequent `nullptr` checks dead code).
  - Return `E_OUTOFMEMORY` on object-allocation failure at the widget boundary and preserve viable state if
    optional history seeding fails. Cover allocation inside constructors as well as the allocation of the
    object. `RV-36` owns the subsequent scratch-storage optimization.

- [x] **RV-15**: Clear `_animationScheduled = false` on `ProcessMonitorWidget::Prepare` failure (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:847-853, 881-884, 928-948`)
  - **Trigger / Impact**: If `Prepare` fails while `_animationScheduled == true`, `Render` returns `S_FALSE` at `L883` before updating `_animationScheduled`, while `GetNextFrameDelayMilliseconds` keeps returning `33 ms` indefinitely.
  - **Repair**: Clear `_animationScheduled = false;` in the `if (FAILED(result))` branch at `L849`.
  - In `HostPlugin`, fail `Prepare` during an active animation, verify that the scheduled 33 ms wake stops,
    and verify a valid later preparation can schedule again.

- [x] **RV-16** Publish one prepared ProcessMonitor revision for the host frame.
  - `IngestSnapshot`, `Prepare`, and `Render` lock their individual model accesses. The worker can still publish
    a new revision between them, causing glyph preparation and drawing to use different rows. The tile draw can
    also mutate shared paging and expire rows before the raised draw.
  - Stage incoming data until preparation. Use the same prepared revision for tile and raised draws, keep each
    view's paging and hit-test state coherent, cancel incomplete gestures on hide or device loss, and advance
    model animation at most once per host frame.
  - In `HostPlugin`, deliver a snapshot with new Unicode glyphs between prepare and draw and between the two
    draws. Verify both views draw the prepared revision, with different page sizes and consistent animations.
    Verify the next preparation picks up the pending rows.

- [x] **RV-17**: Fix bogus `vals[8]` `createTime100ns` read in `ProcessMonitorWidget::IngestSnapshot` (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:500-503` vs `Plugins/SystemData/SystemData.cpp:165-189`)
  - **Trigger / Impact**: `process.activity` publishes only 8 columns (`0..7`), leaving `createTime100ns == 0` (disabling PID-reuse checks at `ProcessMonitorModel.cpp:679`). If a 9+-column `process.list`-shaped row is ever passed, column `8` is `sessionId` (column `22` is creation time), falsely breaking cross-session parent-child links.
  - Read the eight fields in the [`process.activity` contract](../../Plugins/Plugins_API.md) and remove the
    optional ninth-field read. Any future creation-time field requires an explicit dataset contract decision.
    Test an eight-field activity row and verify an extra field cannot affect identity in the ProcessMonitor fixture.

- [x] **RV-18**: Fix `ProcessMonitorModel::Resort` strict-weak-ordering UB, PID cycles, and `ByName` 2->1 shrink ghost row (`Plugins/ProcessViewer/ProcessMonitorModel.cpp:464-499, 698-718, 772-786, 854-877, 964-984`)
  - **Trigger / Impact**: In `Resort` (`L488-L498`), two distinct groups tying on `(rootCpu, rootMem, rootPid)` break transitivity of equivalence (`std::sort` UB; asserts in MSVC Debug); in Memory mode, `_bucketOrder` (`L967`) omits `pidA < pidB` unlike `exitOrder` and the merge loop (`L1010, L1130`). A recycled-PID 2-cycle (`B <-> C`) assigns `B.rootIndex = C` and `C.rootIndex = B`. In `ByName` mode, when 1 of 2 processes exits, the survivor switches `groupKey` from `nameHash | kByNameKeyFlag` to `identityKey`, causing `L854-L877` to emit a ghost red exiting `name ·2` aggregate row beside the live survivor, and newly spawned non-lead children skip `RecordAppear`.
  - **Repair**: Break cross-group metric ties with `ka.groupKey < kb.groupKey` and unify `pidA < pidB` in Memory mode; break PID cycles deterministically; check live `nameHash` (or keep stable `groupKey`) before adding an exiting aggregate and record `RecordAppear(node.identityKey, nowMs)` for new `ByName` children.
  - In `HostPlugin` telemetry model tests, cover `StrictTree` ordering and PID cycles, equal metrics and Memory
    precedence, and a `ByName` group shrinking from two members to one. Verify that the survivor appears once,
    the old two-member aggregate is absent, and new children get the documented appearance animation.

- [x] **RV-19** Reconcile trace limits and the 1800 s window with PR #221's shared history.
  - At `17b9380` the shared ring still holds 1,024 samples, the spline workspace still evaluates at most 1,024
    points, and `TraceDrawList` still caps at 24,576 vertices. Confirm the worst-case ribbon, grid, and pointer
    vertex count and the interpolation step at the extra edge knot on the current render path.
  - Budget the entire draw, including right-edge segments and pointers. Preserve smooth interpolation at the
    1,024/1,025 boundary and make the retained history span the supported 1,800-second window. Retain up to 1,802
    points per metric within the 288 KiB module-cache cap, including the point before the left boundary.
  - In `HostPlugin`, render a dual series over the full 1,800-second interval on WARP at 1 Hz with synthetic
    timestamps. Verify emitted geometry, right-edge pixels, level pointers, and visible-peak expiry.

- [x] **RV-20**: Eliminate uninitialized struct padding in `_configHash` and enforce `RedXeDataValue::sizeBytes` ABI checks
  (`ProcessViewer.cpp` provider creation, `ProcessMonitorWidget.cpp` options hashing and `IngestSnapshot`,
  `LogGraphWidget.cpp` data ingest)
  - **Trigger / Impact**: Hashing raw structs with 3 trailing/internal padding bytes after `bool hideIdle` causes spurious cache misses; `LogGraphWidget` and `ProcessMonitorWidget` skip `values[i].sizeBytes == sizeof(RedXeDataValue)` required by [Plugins_API.md](../../Plugins/Plugins_API.md).
  - **Repair**: Pack/hash explicit fixed fields with zero padding and reuse `RowValues` validation.
  - Test stable hashing for equal authored options and verify the ProcessMonitor and LogGraph ingest paths reject
    malformed `RedXeDataValue` record sizes without publishing a sample.

### Slice 1E Build CI and documentation

- [x] **RV-21** Check AV measurement and package paths beneath their checkout's `.build` before writing.
  The hosted adapter and packaging fixtures passed ordinary, out-of-root and reparse-path controls. The paired
  runner measures into the measured checkout, then copies the raw receipt into the study's evidence directory.

- [x] **RV-22** Give each hosted AV measurement a unique receipt and emit `evidence_directory` once.
  The adapter fixture passed two same-profile invocations, a different platform and profile, and the ASan
  no-measurement case.

- [x] **RV-23** Match exit code 2 and the literal rejected switch through the application and its command alias.
  `LauncherAlias` and `HostSmoke` passed on the existing x64 Debug build. The assertion accepts the same literal
  from the embedded French resource, which uses translated wording and guillemets.

- [x] **RV-24**: Fix broken `docs/plugins/zoom.md:67-69` example and align `isolateXeneonDisplay` / `columnMode` descriptions
  - **Trigger / Impact**: `docs/plugins/zoom.md:67-69` uses invalid glyph names `"MicOff"` and `"Contact"` (`Common/Actions/FluentGlyphNames.h:20-37`) and bare `"target": "exe:msedge.exe"` on `zoom.raiseHand` (rejected by `ValidateTarget`; requires `"Alt+Y@exe:msedge.exe"`). `Specs/SettingsStore.schema.json:38-41`, `RedXe/Settings.h:22-23, 46, 334`, and `RedXe/XeneonIsolation.h:9-11` claim mouse fencing (`WH_MOUSE_LL`) and AppBar reservation contrary to `Application.cpp`, [Core_Settings.md](../../Core/Core_Settings.md), and [UI_Windowing.md](../../UI/UI_Windowing.md). [Core_Settings.md](../../Core/Core_Settings.md) (`L315`) and `ProcessMonitorWidget.h:12` state `columnMode: "auto"` uses 2 columns at >= 560 DIP rather than dynamic 1–6 columns (`ProcessMonitorWidget.cpp:304-308`), and `Specs/SettingsStore.schema.json:159-163` lacks a `description` for `columnMode`.
  - **Repair**: Update `docs/plugins/zoom.md:67-69`, `Specs/SettingsStore.schema.json`, `RedXe/Settings.h`, `RedXe/XeneonIsolation.h`, [Core_Settings.md](../../Core/Core_Settings.md), and `ProcessMonitorWidget.h`.

- [x] **RV-25** Closed by inspection at `17b9380`. `git ls-files --eol` showed LF in the index for all 17 files
  and checkout endings that match [.gitattributes](../../../.gitattributes). CRLF applies to the five C++ pairs
  (`LogGraphWidget`, `LogTraceGpu`, `ProcessMonitorModel`, `ProcessMonitorWidget`, `ProcessViewerHistoryCache`),
  `TracePixel.hlsl`, `TraceVertex.hlsl`, and `RedXe/XeneonIsolation.h`. LF applies to `docs/actions.md`,
  `docs/plugins/README.md`, `docs/plugins/zoom.md`, and `Specs/Plugins/Plugins_Zoom.md`.

- [x] **RV-47** Map ProcessViewer and shared action inputs to their consumer suites.
  [The scope planner fixture](../../../Tests/BuildProcessTests/ScopedTesting.Tests.ps1) passed 14 cases,
  including native project inputs, the Logicon consumer of shared rendering code, representative shaders,
  the LauncherAlias suite's real host and plugin inputs, and fallback for unmapped executable inputs.

---

## Phase 2 — Medium-Priority Defects, Resilience & Contract Drift

### Host lifecycle follow-up

- [x] **RV-26** Complete presentation-outcome coverage across session transitions.
  - [PR #225](https://github.com/RedSalamanders/RedXe/pull/225) gave completed, skipped, rebuilt, and failed
    presentations explicit outcomes. Tie pacing and recovery bookkeeping to those outcomes when fixing frame
    readiness in `RV-01`.
  - Use the automated lifecycle tests for each outcome and lock/minimize/cloak admission. Retain actual
    `Present` results from the live session checks in `RV-50`. The
    [December 4 pacing receipt](../../../Measurements/EcosystemAuditRemediation_2026-12-01/README.md#live-frame-pacing-on-windows-x64)
    held `DXGI_STATUS_OCCLUDED` as the prior result during lock and recorded `S_OK` under ordinary overlap and
    after unlock. Treat those observations as historical evidence. The December 9 x64 Release console run
    recorded 54 complete zero-present intervals while locked and 30 presents with `S_OK` in the first
    post-unlock sample. The live RDP and compositor checks remain with the delivery plan under RV-50.

- [x] **RV-27** Make renderer teardown, partial creation, and resize failure transactional
  (`Renderer::ReleaseDeviceResources`, `CreateDeviceResources`, `Resize`).
  Release swap-chain references and flush deferred D3D state in safe order. Clean up after partial creation and keep
  the render target, dimensions, and suspension state consistent after resize failure. In `HostPlugin`, exercise
  the partial-init and resize failure paths, then verify WARP recovery and a new successful present.

### Settings actions and ProcessViewer follow-up

- [x] **RV-29**: Reject embedded NUL (`\u0000`) bytes by using `std::string_view(yyjson_get_str(v), yyjson_get_len(v))` (or explicit `find('\0')` checks) instead of `std::strcmp` / truncated NUL buffers in `RedXe/Settings.cpp:277, 416-418, 486-505`, `RedXe/SettingsV4.cpp:415, 951-969`, `RedXe/HostActionCatalog.cpp:226-244`, and `RedXe/PluginManager.cpp:258-266`.
  - In `Settings`, cover embedded NULs in ProcessMonitor, LogGraph, Weather, and object keys. Verify fields follow
    the owning parser's rejection or fallback behavior without accepting a truncated prefix.
- [x] **RV-30**: Fix `noexcept` allocating helpers that defeat callers' `catch (const std::bad_alloc&)` handlers (`Common/Resources.h:48-89`, `RedXe/Main.cpp:97-126`, `RedXe/Settings.cpp:954-977`, `RedXe/SettingsV4.cpp:425-498, 1038-1052, 1308-1433, 1572-1671`).
- [x] **RV-31**: Fix CLI and `RedXeLauncher` edge cases: route `RedXeLauncher/Main.cpp:28-32, 223-226` errors to stderr when attached/redirected or unattended and wrap `Launch()` in `try/catch`; use strict decimal digit parsing for `--after`/`--widget` and reject duplicate/stray `--crash-test-directory=` (`RedXe/Main.cpp:62-85, 265-286`); require non-empty value after `=` for `OptionalJoined` switches like `--probe=` (`RedXe/CommandLine.h:267, 342-353`).
  - Cover argument boundaries in `Settings` and error routing in `LauncherAlias`/`HostSmoke`. Reuse the
    existing `RedXeLauncherWaits` test for switch-like separate operands (`RX-SM-21`).
- [x] **RV-33**: Widen `QueryFullProcessImageNameW` buffer beyond `MAX_PATH` and skip `DWMWA_CLOAKED` windows in `Common/Actions/WindowSelector.cpp:68-90`.
- [x] **RV-34** Fix ProcessViewer GPU ownership, graph presentation, and cache isolation.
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

- [x] **RV-35**: Resolve tooling, packaging, localization, project-filter, and documentation/plan drift:
  - In `Build/PairedWorktree.psm1`, use the pinned engine's `Ci.Policy.psm1`, resolve `$Source` to a commit,
    and validate nested `.ci-engine` containment during cleanup. In `PairedWorktree.Tests.ps1`, exercise
    nested checkout cleanup and non-SHA `HEAD`/branch inputs.
  - `test.ps1:373` & `Tests/BuildProcessTests/Invoke-ToolingTests.ps1:13-14`: add `$LASTEXITCODE` checks after child script calls; add `-StandardOutputEncoding $utf8` at `test.ps1:631, 675`.
  - Keep partial French localization with the tested English fallback and placeholder validation. The localization
    gate checks the translations that ship.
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
the tested slice. The checkboxes record implementation. Matched product measurements are a separate part of
the RV-50 qualification. The opt-in `HostPluginTests.exe --viewer-telemetry-profile` uses one shared WARP
device with all four graph types, ProcessMonitor, and classic Viewer. Swap only the ProcessViewer DLL between
four Release runs per revision to compare the same 2,048-row ingest, tile and raised frames, hide/reopen cycles,
and hidden updates. Record the DLL and harness hashes. The application probe still owns real presentation
statistics and hardware measurements.

- [x] **RV-36** Share bounded `ViewerDrawList` and `TraceDrawList` scratch on their respective GPU resource owners.
  Copy the rows needed for the visible ProcessMonitor pages after `RV-16`. In `HostPlugin`, verify steady `Render`
  allocates zero heap memory with `_CrtSetAllocHook` and compare WARP output across multiple co-visible widgets,
  tile/raised draws, and the baseline. Measure the private-byte change.
- [x] **RV-37** Remove per-sample whole-widget history saves from classic Viewer and ProcessMonitor ingestion
  (`ViewerWidget::SaveCacheLocked` and `ProcessMonitorWidget::IngestSnapshot`). Save at hide, destruction, and
  relevant interactive changes while preserving warm reopen behavior.
  - PR #221 removed the full LogGraph save in its production ingest path. Preserve the O(1) shared metric
    append and its sequence deduplication, and reuse the cross-widget continuity tests.
  - In `HostPlugin`, verify warm history after hide/reopen or widget recreation. Use deterministic WARP pixels
    to verify LogGraph restoration from the shared ring and record the per-sample copy cost for the remaining paths.
- [x] **RV-38** Replace the linear parent search per process with a bounded sorted PID index.
  The ordering, cycle, expansion, and fade checks in Slice 1D still use the same model behavior.
  Retain the fade-only proposal as measurement-driven follow-up and measure prepare/update CPU time at
  the supported maximum row count under the Phase 3 gate.
- [x] **RV-39** Prepare ProcessMonitor glyphs for the visible tile/raised pages and invalidate glyph readiness on
  page changes or shared atlas eviction. Use the prepared revision from `RV-16` and cover the shared part of
  `RX-SM-09` in the same change. In `HostPlugin`, verify Unicode survives page changes and a sibling's atlas
  use. Measure glyph preparation cost and verify off-page churn adds zero fade wakes.
- [x] **RV-40**: Hoist `Utf8ToWide` out of `EnumerateWindows` into `SelectWindows` (`Common/Actions/WindowSelector.cpp:91-95`).

---

## Phase 4 — Simplification & Deduplication

- [x] **RV-41** Remove the unused mouse-fence helpers from `RedXe/XeneonIsolation.h`. Native input keeps the
  chrome-only isolation behavior defined in [UI_Windowing.md](../../UI/UI_Windowing.md#xeneon-display-isolation-isolatexeneondisplay).
- [x] **RV-42** Share Process Monitor and LogGraph closed values, numeric limits, and defaults in `TelemetrySettings.h`.
  The authored settings reader retains its field-specific diagnostics. The normalized widget factories use the same choices.
- [x] **RV-43** Share the compact options reader, panel color, telemetry record checks, adapter filter terms, and easing function.
  Remove unused GPU counters and helpers, unused model state, and glyph checks for characters reserved by the static atlas.
  - Before consolidating parser paths, add negative options cases for ProcessMonitor and LogGraph in `HostPlugin`.
    Use `Settings` to verify the corresponding closed-set validation and defaults.
- [x] **RV-44** Consolidate PowerSensors I/O helpers after `RV-32` passes its lifetime and cancellation tests.
  Deduplicate `ContainsIgnoreCase` and `Utf8ToWide` under `Common/` where their callers have compatible contracts.
- [x] **RV-45** Remove empty harness cleanup blocks, enforce crash-probe containment before creating its fixture,
  use WIL ownership for command arguments, and verify Zoom forwarding indexes against the published names at compile time.

---

## Phase 5 Qualification and closeout

The original test groups now track coverage in their implementing items.

- **RV-48** Windowing integration is in [Slice 1A](#slice-1a-host-windowing-and-crash-handling) under `RV-01`,
  `RV-02`, `RV-04`, and `RV-28`.
- **RV-49** Crash, input, and SystemData regressions are in Slices 1A–1C. ProcessViewer model, graph, and
  scheduling coverage is in Slice 1D and `RV-34`. Allocation, cache, and parser coverage is in `RV-36`,
  `RV-37`, and `RV-43`. Settings and paired-worktree coverage is in `RV-29` and `RV-35`.

- [ ] **RV-50** Complete and record closeout against the tested candidate revision.
  - Local qualification is recorded in the [evidence packet](../../../Measurements/RemediationReview_2026-12-09/README.md).
    PrePush returned `FULL_PASSED` at `23c15ec`, and the x64 production ZIP smoke and console lock/resume passed.
  - The remaining field work covers actual XENEON topology changes, the startup crash-notice owner and show
    order, RDP and compositor transitions, and matched application-level Telemetry measurements.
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
