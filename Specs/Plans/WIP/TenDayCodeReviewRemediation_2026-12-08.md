# RedXe 10-day code review remediation

Status: ACTIVE
Created: 2026-12-08
Review scope: `682b1e5ba759562c4a4123665a63ce3825dddfe0` (`2026-11-28`) -> `0f5b3d0cae0cdcc99c289a6311e7146ffe2f7cdb` (`2026-12-04`) plus the December 7–8 changes (subsequently merged into `main` as PR #219, `0a8f0c4`).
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

This active plan persists every verified correctness, safety, security, performance, simplification, documentation, and test-coverage finding from the 10-day RedXe code review (`RV-01`..`RV-50`).

---

## Phase 1 — Critical & High-Priority Correctness, Safety & Security Fixes

### Slice 1A — Host Core, Windowing & Crash Handling

- [ ] **RV-01**: Fix autohide dock hide-slide final-frame `WaitForFrameLatency()` deadlock (`RedXe/Application.cpp:1087-1161`, `RedXe/Renderer.cpp:1142-1143`)
  - **Trigger / Impact**: On the final frame of an autohide hide animation (`75388f1` regression), `frameState.dockHidden` is captured as `false` (`L1087`). `WaitForFrameLatency()` (`L1112`) consumes the DXGI waitable semaphore (`1 -> 0`), then `TickDockSlide()` (`L1121`) settles `_hostChromeState.dockHidden = true`. `_renderer.PrepareWidgets()` returns `S_FALSE` (`Renderer.cpp:1142`), and `L1134` checks the stale `frameState.dockHidden` (`false`), skipping `_renderer.Render()` and `Present()`. `L1136` still calls `_continuousFramePacer.ConsumeFrameLatency()` and `L1159` sets `_frameInvalidated = true`, causing the next loop to block forever in `WaitForFrameLatency()` until resize or device loss.
  - **Repair**: Check live `DockHidden()` (or refresh `frameState.dockHidden = DockHidden()` after `TickDockSlide()`) at `L1134`, and gate `_continuousFramePacer.ConsumeFrameLatency()` on `Render()` actually running or `_renderer.FrameLatencyGeneration()` changing.
  - **Verification**: Covered by `RV-48` autohide dock hide-slide final-frame test.

- [ ] **RV-02**: Fix `ApplyXeneonWindowChrome` re-entrancy on `WM_SIZE(SIZE_MINIMIZED)` and `WM_SHOWWINDOW(FALSE)` (`RedXe/Application.cpp:3162-3219, 6676-6686, 7101-7165`)
  - **Trigger / Impact**: Minimizing an isolated XENEON window calls `ApplyXeneonIsolationSettings()` -> `ApplyXeneonWindowChrome(false)`. Because a minimized window retains `WS_VISIBLE`, `wasVisible` is `true`, so `ApplyXeneonWindowChrome` hides the window, strips `WS_MINIMIZE` via `SetWindowLongPtrW(GWL_STYLE, ...)`, calls `PlaceStandardWindow(...)`, and calls `ShowWindow(SW_SHOWNOACTIVATE)` (`L3204`). That un-minimizes the window and synchronously dispatches a re-entrant `WM_SIZE(SIZE_RESTORED)`; returning to the outer `OnSize(..., minimized = true)` (`L7144-L7150`) resizes `_dashboardHost` and `_renderer` to `0x0`, leaving a visible window with a permanently suspended renderer. External `WM_SHOWWINDOW(FALSE)` hits the same `wasVisible` branch and immediately re-shows the window.
  - **Repair**: Tie `isolateXeneonDisplay` chrome to `settingEnabled && _xeneonIsolationAllowed && !_dockActive && _xeneonFound` (independent of transient minimize/hide), and never strip `WS_MINIMIZE` or call `PlaceStandardWindow`/`ShowWindow(SW_SHOWNOACTIVATE)` inside `OnSize` or `WM_SHOWWINDOW(FALSE)`.
  - **Verification**: Covered by `RV-48` minimize/restore and hide integration tests.

- [ ] **RV-03**: Replace 4 `wil::unique_handle` wrappers on `CreateFileW` with `wil::unique_hfile` (`RedXe/CrashHandler.cpp:274, 444, 449, 540`)
  - **Trigger / Impact**: `CreateFileW` returns `INVALID_HANDLE_VALUE` (`-1`), which `wil::unique_handle` treats as truthy (`operator bool() == true`). In `TakePendingNotice` (`L540`), every normal startup without `last_crash.txt` passes `INVALID_HANDLE_VALUE` to `MarkOwnedFileForRemoval` and calls `CloseHandle(INVALID_HANDLE_VALUE)` (faulting under strict handle checks / AppVerifier). In `RemoveReportPair` (`L444, L449`), a `.dmp` without a `.txt` sidecar fails `MarkOwnedFileForRemoval(INVALID_HANDLE_VALUE)` and rolls back `dump`'s `FileDispositionInfo`, preventing orphan `.dmp` retention pruning. In `WriteMarkerFile` (`L274`, fault path), a failed `CREATE_NEW` writes to and closes `INVALID_HANDLE_VALUE` and deletes `g_markerTemporaryPath`.
  - **Repair**: Change all four handles to `wil::unique_hfile` (matching `L228` and `L316`).
  - **Verification**: Covered by `RV-49` unpaired `.dmp` retention and missing-marker `TakePendingNotice` strict-handle tests.

- [ ] **RV-04**: Reposition already-isolated XENEON window when `_xeneonBounds` changes on `WM_DISPLAYCHANGE` (`RedXe/Application.cpp:3209-3219, 6581-6586`)
  - **Trigger / Impact**: When the XENEON display changes resolution, orientation, or virtual-desktop coordinates while `_xeneonIsolated == true`, `wantIsolated == _xeneonIsolated`, so `ApplyXeneonWindowChrome` is skipped and the borderless topmost window stays stranded at its stale rectangle. `ApplyXeneonWindowChrome` also omits `CheckDeviceAdapter()`.
  - **Repair**: Track `_xeneonAppliedBounds` (or compare `GetWindowRect` against `_xeneonBounds`), reposition via `SetWindowPos`, and call `CheckDeviceAdapter()` when bounds change.
  - **Verification**: Covered by `RV-48` `WM_DISPLAYCHANGE` test.

### Slice 1B — Actions, Zoom & Input Injection Safety

- [ ] **RV-05**: Fix `FocusWindow` ignoring `SetForegroundWindow` failure (`RedXe/HostActions.cpp:362-404, 459-464`)
  - **Trigger / Impact**: `L378` executes `(void)SetForegroundWindow(targetWindow); return S_OK;`. Because RedXe runs as a non-activating dock or isolated XENEON display, foreground-lock rules or UIPI (elevated target) can cause `SetForegroundWindow` to return `FALSE`; `PressSequence` and `TypeTextWithWindow` then still call `SendInput`, injecting `Alt+Q` (`zoom.leave`), `Alt+A`, or typed text into an unrelated foreground window — violating `docs/plugins/zoom.md:58`.
  - **Repair**: Require `SetForegroundWindow(targetWindow) != FALSE` and verify foreground ownership (`GetForegroundWindow()` matches `targetWindow` or same root/PID); fail closed with `E_ACCESSDENIED` without injecting when focus is not acquired.
  - **Verification**: Covered by `RV-49` `HostActions` focus-refusal test.

- [ ] **RV-06**: Harden timed `keys.press` sequences (`wait:<ms>`) (`RedXe/HostActions.cpp:320-360, 1193-1211, 1303-1310`)
  - **Trigger / Impact**: `PendingSequence` does not save the target `HWND`/selector, so chords after `wait:<ms>` inject into whatever window is foreground up to 2 s later. If `g_hostWindow == nullptr` or `SetTimer` fails (`L333-L340`), waits are silently skipped and chords fire immediately. `SetHostWindow(newWindow, log)` (`L1203-L1210`) kills `kSequenceTimerId` on the old window without cancelling or re-arming `g_sequence`, stranding `g_sequence.active == true`. Trailing `wait:<ms>` still arms the timer and returns `S_FALSE` with no chords remaining, and `OnSequenceTimer()` (`L1309`) discards `DrainSequenceSegment()` errors without logging `action-failed`.
  - **Repair**: Store target `HWND` + selector flag in `PendingSequence` and verify `IsWindow` + foreground before each post-wait segment; fail instead of skipping waits when `g_hostWindow == nullptr` or `SetTimer` fails; skip trailing waits; cancel or re-arm `g_sequence` in `SetHostWindow`; log deferred failures in `OnSequenceTimer`.
  - **Verification**: Covered by `RV-49` timed-sequence boundary, post-wait focus loss, and `SetHostWindow` tests.

- [ ] **RV-07**: Prevent `DrainSequenceSegment` from splitting a chord across the 32-`INPUT` `SendInput` batch boundary (`RedXe/HostActions.cpp:128-139, 342-356`)
  - **Trigger / Impact**: `DrainSequenceSegment` fills up to `16 * 10 = 160` `INPUT`s into one buffer and `Inject` chunks strictly at `kMaximumInputBatch` (32). Six `Ctrl+Shift+<key>` chords split `Ctrl DOWN, Shift DOWN` (batch 1) from `UP`s (batch 2); if batch 2 fails (UIPI/UAC), modifiers remain stuck down OS-wide with no hold timer tracking them.
  - **Repair**: Flush `inputs` before appending the next chord whenever `inputCount + 10 > kMaximumInputBatch` so each chord's down+up sequence executes in one `SendInput` call.
  - **Verification**: Covered by `RV-49` >= 6-chord batch-boundary test.

- [ ] **RV-08**: Reconcile `Specs/Plugins/Plugins_Actions.md:164` with non-blocking `keys.press` timer deferral (`RedXe/HostActions.cpp:335-338`)
  - **Trigger / Impact**: [Plugins_Actions.md](../../Plugins/Plugins_Actions.md) specifies `Sleep` for `wait:<ms>` (violating the 20 ms UI-thread budget), whereas the implementation uses `kSequenceTimerId` deferral returning `S_FALSE` and cancelling any prior pending sequence.
  - **Repair**: Update [Plugins_Actions.md](../../Plugins/Plugins_Actions.md) (and `HostActionCatalog.cpp` notes if needed) to specify timer deferral, `S_FALSE`, target re-verification, and overlap cancellation.

### Slice 1C — SystemData & PowerSensors

- [ ] **RV-09**: Fix misaligned `cpuPowerPdhBuffer` (`8k + 2`) and unaligned `EMI_CHANNEL_V2` / `emiIoBuffer` / `detailBytes` casts (`Plugins/SystemData/PowerSensors.h:161-170`, `Plugins/SystemData/PowerSensors.cpp:257-291, 402, 483-488, 713-715`)
  - **Trigger / Impact**: Two `bool` fields precede `std::array<std::byte, 8192> cpuPowerPdhBuffer`, placing it at an `8k + 2` offset before casting to `PDH_FMT_COUNTERVALUE_ITEM_W*` (8-byte alignment); `emiIoBuffer` and `detailBytes` also have alignment 1. In EMI v2 parsing (`L273-L288`), `EMI_CHANNEL_V2_LENGTH(ChannelNameSize) = 6 + ChannelNameSize` advances `cursor` by 2-byte increments (or odd if driver-supplied), causing unaligned `MeasurementUnit` reads (ARM64/UBSan UB) and UB pointer arithmetic `cursor + stepSize > end`.
  - **Repair**: Add `alignas(std::max_align_t)` to `emiIoBuffer`, `cpuPowerPdhBuffer`, and `detailBytes`; copy `EMI_CHANNEL_V2` fields via `std::memcpy`; check bounds via subtraction (`static_cast<size_t>(end - cursor) < stepSize`).
  - **Verification**: Covered by `RV-49` misaligned EMI v2 parsing test.

- [ ] **RV-10**: Stop 1 Hz EMI SetupAPI + `CreateFileW` + 4-IOCTL storm and reject `ChannelCount > 64` or truncated metadata (`Plugins/SystemData/PowerSensors.cpp:258-262, 389-401`)
  - **Trigger / Impact**: `L258` clamps `channels = min(metaV2->ChannelCount, 64)` instead of skipping devices with `ChannelCount > 64` (e.g., 64+ core Threadripper/EPYC/Xeon) or truncated metadata. `SampleCpuPowerEmi` then passes an undersized `needed` buffer, failing `IOCTL_EMI_GET_MEASUREMENT` with `ERROR_INSUFFICIENT_BUFFER`. Any measurement failure calls `ResetEmiDevices(state)` without setting `emiUnavailable` or a cooldown, repeating SetupAPI enumeration + handle open + 4 IOCTLs every second indefinitely.
  - **Repair**: Skip EMI v2 devices when `metaV2->ChannelCount > kRedXeMaximumEmiChannels`, measurement bytes exceed `emiIoBuffer.size()`, or parsed channels `< metaV2->ChannelCount`; add a bounded failure counter/cooldown before retrying EMI.
  - **Verification**: Covered by `RV-49` EMI `ChannelCount > 64` and truncated metadata tests.

- [ ] **RV-11**: Fix `SampleCpuPowerPdh` `NaN` leak, `PDH_MORE_DATA` infinite retry, and cold double `PdhCollectQueryData` (`Plugins/SystemData/PowerSensors.cpp:472-506`)
  - **Trigger / Impact**: `L503` checks `watts < 0.0 || watts > kMaximumPlausibleW` without `!std::isfinite(watts)`, allowing `NaN` to publish with `RedXeDataQualityGood`. `L484` retries forever on `PDH_MORE_DATA` (> ~90 Energy Meter instances). `L472` + `L476` execute two back-to-back `PdhCollectQueryData` calls with 0 ms elapsed on cold init.
  - **Repair**: Check `!std::isfinite(watts) || watts < 0.0 || watts > kMaximumPlausibleW`; prime once on cold init; latch `cpuPowerPdhUnavailable` (or cool down) on `PDH_MORE_DATA` or persistent failure.

- [ ] **RV-12**: Fix `EnsureEmiReady` setting `emiPartialCoreSkipped = true` on its own adopted `fallbackDevice` (`Plugins/SystemData/PowerSensors.cpp:328-367, 416`)
  - **Trigger / Impact**: When one EMI device exposes `_Total` + `_CORE` (no `_PKG`), `L343` sets `sawSkippedCoreDevice = true` before `L345-L352` adopt that exact device into `fallbackDevice`. `L367` then sets `emiPartialCoreSkipped = true`, permanently hiding `coreWatts`. Conversely, core-bearing devices skipped past `kRedXeMaximumEmiDevices` (`L328`) are not flagged.
  - **Repair**: Set `sawSkippedCoreDevice` only when a core-bearing device is actually discarded (including overflow beyond `kRedXeMaximumEmiDevices`), never for the adopted `fallbackDevice`.
  - **Verification**: Covered by `RV-49` EMI `fallbackDevice` with `_CORE` test.

- [ ] **RV-13**: Fix `RedXeClassifyCpuPowerChannel` double-counting unlisted `RAPL_Package0_<subdomain>` channels (`Plugins/SystemData/PowerSensors.cpp:926-940`)
  - **Trigger / Impact**: `L936` classifies any channel containing `"Package"` and not `"Core"` as `Package` unless it matches the 7-entry blocklist, summing unlisted subdomains (`_PLATFORM`, `_SOC`, `_VDDCR_SOC`, `_L3`, `_IO`) on top of `RAPL_Package0_PKG`.
  - **Repair**: Match package channels explicitly (`_PKG`, `CPU Package`, or ends-with `Package`) rather than catch-all substring inclusion.
  - **Verification**: Covered by `RV-49` `RAPL_Package0_*` subdomain classification tests.

### Slice 1D — ProcessViewer (`ProcessMonitor`, `LogGraph`, `LogTraceGpu`, `HistoryCache`)

- [ ] **RV-14**: Replace throwing `std::make_unique` in `noexcept` ABI/constructors with `new (std::nothrow)` (`Plugins/ProcessViewer/ProcessViewer.cpp:1319, 4633, 4822, 4836, 4894, 4905`, `LogGraphWidget.cpp:315-323`, `ProcessMonitorWidget.cpp:415-424`)
  - **Trigger / Impact**: `std::make_unique<T>()` throws `std::bad_alloc` inside `noexcept` boundaries, calling `std::terminate()` on OOM instead of returning `E_OUTOFMEMORY` (rendering the subsequent `nullptr` checks dead code).
  - **Repair**: Use `std::unique_ptr<T>(new (std::nothrow) T())` where per-widget state remains, and move temporary scratch draw lists into shared GPU resources (`RV-36`).

- [ ] **RV-15**: Clear `_animationScheduled = false` on `ProcessMonitorWidget::Prepare` failure (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:847-853, 881-884, 928-948`)
  - **Trigger / Impact**: If `Prepare` fails while `_animationScheduled == true`, `Render` returns `S_FALSE` at `L883` before updating `_animationScheduled`, while `GetNextFrameDelayMilliseconds` keeps returning `33 ms` indefinitely.
  - **Repair**: Clear `_animationScheduled = false;` in the `if (FAILED(result))` branch at `L849`.
  - **Verification**: Covered by `RV-49` failed-`Prepare` schedule quiescence test.

- [ ] **RV-16**: Fix `ProcessMonitorWidget` worker-vs-render race and tile-vs-raised animation/page corruption (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:507-512, 824-928`)
  - **Trigger / Impact**: `IngestSnapshot` mutates `_model` directly on the worker thread while `Render` reads live `_model->Rows()`, allowing snapshots between `Prepare` and `Render` (or between `viewId=0` and `viewId=1`) to introduce unprepared Unicode glyphs and tile/raised frame drift. Furthermore, when raised, `viewId=0` (`Render`) sets `_model->SetViewportWindow(startIdx, tilePerPage)` and runs `Tick(nowMs)`, expiring animations/exiting rows for indices `>= tilePerPage` before `viewId=1` renders, and `L922` overwrites shared `_overflowPage`.
  - **Repair**: Stage incoming snapshots in a pending buffer until `Prepare` freezes them (matching `ViewerWidget`), use the largest visible extent across views without wiping raised rows, and advance `Tick` at most once per host frame timestamp.

- [ ] **RV-17**: Fix bogus `vals[8]` `createTime100ns` read in `ProcessMonitorWidget::IngestSnapshot` (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:500-503` vs `Plugins/SystemData/SystemData.cpp:165-189`)
  - **Trigger / Impact**: `process.activity` publishes only 8 columns (`0..7`), leaving `createTime100ns == 0` (disabling PID-reuse checks at `ProcessMonitorModel.cpp:679`). If a 9+-column `process.list`-shaped row is ever passed, column `8` is `sessionId` (column `22` is creation time), falsely breaking cross-session parent-child links.
  - **Repair**: Remove the `vals[8]` read (or explicitly support column `22` when `valueCount >= 23` / extend `process.activity` via contract if desired).

- [ ] **RV-18**: Fix `ProcessMonitorModel::Resort` strict-weak-ordering UB, PID cycles, and `ByName` 2->1 shrink ghost row (`Plugins/ProcessViewer/ProcessMonitorModel.cpp:464-499, 698-718, 772-786, 854-877, 964-984`)
  - **Trigger / Impact**: In `Resort` (`L488-L498`), two distinct groups tying on `(rootCpu, rootMem, rootPid)` break transitivity of equivalence (`std::sort` UB; asserts in MSVC Debug); in Memory mode, `_bucketOrder` (`L967`) omits `pidA < pidB` unlike `exitOrder` and the merge loop (`L1010, L1130`). A recycled-PID 2-cycle (`B <-> C`) assigns `B.rootIndex = C` and `C.rootIndex = B`. In `ByName` mode, when 1 of 2 processes exits, the survivor switches `groupKey` from `nameHash | kByNameKeyFlag` to `identityKey`, causing `L854-L877` to emit a ghost red exiting `name ·2` aggregate row beside the live survivor, and newly spawned non-lead children skip `RecordAppear`.
  - **Repair**: Break cross-group metric ties with `ka.groupKey < kb.groupKey` and unify `pidA < pidB` in Memory mode; break PID cycles deterministically; check live `nameHash` (or keep stable `groupKey`) before adding an exiting aggregate and record `RecordAppear(node.identityKey, nowMs)` for new `ByName` children.
  - **Verification**: Covered by `RV-49` `ProcessMonitorModel` edge-case tests.

- [ ] **RV-19**: Fix `TraceDrawList` 24,576-vertex overflow and `rawCount == 1025` cliff; align 1024-sample ring vs 1800 s max window (`Plugins/ProcessViewer/LogTraceGpu.h:7`, `LogTraceGpu.cpp:506-520`, `LogGraphWidget.h:43`, `LogGraphWidget.cpp:1136-1151, 1478-1495`, `ProcessViewerHistoryCache.h:13`)
  - **Trigger / Impact**: Two 1024-point traces + gridlines + level pointers require up to `24,786 > 24,576` vertices, silently truncating rightmost primary segments and level-pointer darts. When `st.count == 1024` and `timeWindowSeconds > 1024` (up to `1800` in schema), appending the right edge yields `rawCount == 1025 >= maxEvalPoints (1024)`, stepping by 2 — disabling cubic Hermite interpolation and dropping 50% of knots including `rawCount - 2`. At 1 Hz, 1024 samples cannot fill an 1800 s window.
  - **Repair**: Size `kTraceMaxVertices` (or cap `maxEvalPoints`) so `2 * (maxEvalPoints - 1) * 12 + grid + pointers <= kTraceMaxVertices`; eliminate the 50% decimation cliff at `rawCount == 1025`; align ring capacity and max `timeWindowSeconds`.
  - **Verification**: Covered by `RV-49` dual 1024-sample render at `timeWindowSeconds = 1800` test.

- [ ] **RV-20**: Eliminate uninitialized struct padding in `_configHash` and enforce `RedXeDataValue::sizeBytes` ABI checks (`Plugins/ProcessViewer/ProcessViewer.cpp:4366-4372`, `ProcessMonitorWidget.cpp:469, 1627-1639`, `LogGraphWidget.cpp:752-878`)
  - **Trigger / Impact**: Hashing raw structs with 3 trailing/internal padding bytes after `bool hideIdle` causes spurious cache misses; `LogGraphWidget` and `ProcessMonitorWidget` skip `values[i].sizeBytes == sizeof(RedXeDataValue)` required by [Plugins_API.md](../../Plugins/Plugins_API.md).
  - **Repair**: Pack/hash explicit fixed fields with zero padding and reuse `RowValues` validation.

### Slice 1E — Build, CI, Localization, Schema, Docs & Line Endings

- [ ] **RV-21**: Enforce Allowed Write Locations (Fail Closed) in `measure-av-views.ps1:33-34, 117` and `Build/Package.psm1:272-273, 557-558`
  - **Trigger / Impact**: Arbitrary `-OutputPath` / `-OutputDirectory` inputs create directories and write artifacts without `Assert-CiContainedPath` containment or reparse-point checks.
  - **Repair**: Validate via `Assert-CiContainedPath` against `.build` (or an explicit authorized parent root) before creating directories or writing files.

- [ ] **RV-22**: Give `measure-av-views.ps1` a unique per-run output path in `Tools/Invoke-ProjectCi.ps1:85` and remove duplicate `GITHUB_OUTPUT` append at `L96`
  - **Trigger / Impact**: `L85` passes static `.build/reports/av-native-views.json`, causing `measure-av-views.ps1:34` to throw on reruns or multi-configuration qualification in one workspace; `L54` and `L96` append `evidence_directory=` twice.
  - **Repair**: Use a per-run filename (`av-native-views-<platform>-<config>-<guid>.json`) and remove the duplicate `L96` write.

- [ ] **RV-23**: Make `test.ps1:270, 749` locale-safe on `fr-FR` Windows hosts
  - **Trigger / Impact**: Embedded `RedXe/Lang/fr-FR/Strings.rc:10` localizes `IDS_COMMAND_UNKNOWN_ARGUMENT` via `LoadStringW`, causing `test.ps1`'s hardcoded English `-notmatch 'Unknown argument "--no-such-switch"'` to fail `LauncherAlias` and `HostSmoke` on French Windows.
  - **Repair**: Assert exit code `2` + presence of `--no-such-switch` (or locale-aware matching), or force neutral/English UI language in those test invocations.

- [ ] **RV-24**: Fix broken `docs/plugins/zoom.md:67-69` example and align `isolateXeneonDisplay` / `columnMode` descriptions
  - **Trigger / Impact**: `docs/plugins/zoom.md:67-69` uses invalid glyph names `"MicOff"` and `"Contact"` (`Common/Actions/FluentGlyphNames.h:20-37`) and bare `"target": "exe:msedge.exe"` on `zoom.raiseHand` (rejected by `ValidateTarget`; requires `"Alt+Y@exe:msedge.exe"`). `Specs/SettingsStore.schema.json:38-41`, `RedXe/Settings.h:22-23, 46, 334`, and `RedXe/XeneonIsolation.h:9-11` claim mouse fencing (`WH_MOUSE_LL`) and AppBar reservation contrary to `Application.cpp`, [Core_Settings.md](../../Core/Core_Settings.md), and [UI_Windowing.md](../../UI/UI_Windowing.md). [Core_Settings.md](../../Core/Core_Settings.md) (`L315`) and `ProcessMonitorWidget.h:12` state `columnMode: "auto"` uses 2 columns at >= 560 DIP rather than dynamic 1–6 columns (`ProcessMonitorWidget.cpp:304-308`), and `Specs/SettingsStore.schema.json:159-163` lacks a `description` for `columnMode`.
  - **Repair**: Update `docs/plugins/zoom.md:67-69`, `Specs/SettingsStore.schema.json`, `RedXe/Settings.h`, `RedXe/XeneonIsolation.h`, [Core_Settings.md](../../Core/Core_Settings.md), and `ProcessMonitorWidget.h`.

- [ ] **RV-25**: Normalize `.gitattributes` line endings across 17 modified/added files
  - **Trigger / Impact**: 13 new C++/HLSL files use LF instead of CRLF (`Plugins/ProcessViewer/LogGraphWidget.{cpp,h}`, `LogTraceGpu.{cpp,h}`, `ProcessMonitorModel.{cpp,h}`, `ProcessMonitorWidget.{cpp,h}`, `ProcessViewerHistoryCache.{cpp,h}`, `TracePixel.hlsl`, `TraceVertex.hlsl`, `RedXe/XeneonIsolation.h`), and 4 Markdown files use CRLF instead of LF (`docs/actions.md`, `docs/plugins/README.md`, `docs/plugins/zoom.md`, `Specs/Plugins/Plugins_Zoom.md`).
  - **Repair**: Convert the 13 native source/shader files to CRLF and the 4 Markdown files to LF.

---

## Phase 2 — Medium-Priority Defects, Resilience & Contract Drift

- [ ] **RV-26**: Handle `DXGI_STATUS_OCCLUDED` as a completed present in `RedXe/Application.cpp:1144-1161` and `RedXe/Renderer.cpp:1434-1437` (`SUCCEEDED(result) && result != S_FALSE`) so `_frameInvalidated` does not spin and `ContinuousFramePacer::Presented()` / `_recoveryAttempts = 0` still run.
- [ ] **RV-27**: Move `_context->ClearState(); _context->Flush();` after `_swapChain.reset()` in `Renderer::ReleaseDeviceResources()` (`RedXe/Renderer.cpp:1494-1512`), call `ReleaseDeviceResources()` if `CreateDeviceResources()` fails partway (`L421-L468`), and set `_suspended = true; _width = 0; _height = 0;` after `_renderTarget.reset()` in `Renderer::Resize()` (`L1112-L1126`).
- [ ] **RV-28**: Polish `isolateXeneonDisplay` launch/restyle (`RedXe/Application.cpp:978-998, 2426-2442, 3186`): include `isolateLaunch` in `noticeBeforeShow`, respect `showCommand == SW_HIDE`, preserve `WS_EX_TOPMOST` in `SetWindowLongPtrW(GWL_EXSTYLE, ...)`, and avoid showing standard chrome before hiding/re-styling/resizing on Debug launch or window-kind switch.
- [ ] **RV-29**: Reject embedded NUL (`\u0000`) bytes by using `std::string_view(yyjson_get_str(v), yyjson_get_len(v))` (or explicit `find('\0')` checks) instead of `std::strcmp` / truncated NUL buffers in `RedXe/Settings.cpp:277, 416-418, 486-505`, `RedXe/SettingsV4.cpp:415, 951-969`, `RedXe/HostActionCatalog.cpp:226-244`, and `RedXe/PluginManager.cpp:258-266`.
- [ ] **RV-30**: Fix `noexcept` allocating helpers that defeat callers' `catch (const std::bad_alloc&)` handlers (`Common/Resources.h:48-89`, `RedXe/Main.cpp:97-126`, `RedXe/Settings.cpp:954-977`, `RedXe/SettingsV4.cpp:425-498, 1038-1052, 1308-1433, 1572-1671`).
- [ ] **RV-31**: Fix CLI and `RedXeLauncher` edge cases: route `RedXeLauncher/Main.cpp:28-32, 223-226` errors to stderr when attached/redirected or unattended and wrap `Launch()` in `try/catch`; use strict decimal digit parsing for `--after`/`--widget` and reject duplicate/stray `--crash-test-directory=` (`RedXe/Main.cpp:62-85, 265-286`); require non-empty value after `=` for `OptionalJoined` switches like `--probe=` (`RedXe/CommandLine.h:267, 342-353`).
- [ ] **RV-32**: Harden `PowerSensors`, `SystemData`, and ABI/H-27 hygiene:
  - Cancel IOCTL on any `wait != WAIT_OBJECT_0` and abort/latch unavailable if cancel drain times out (`Plugins/SystemData/PowerSensors.cpp:92-102`); wrap `cpuPowerPdhQuery` in `wil::unique_any` (`PowerSensors.h:166-167`).
  - Include `cpu.power` EMI state in `CollectSnapshots` aborted-batch rollback (`Plugins/SystemData/SystemData.cpp:1948-2011`).
  - Declare `SystemData` test exports behind `REDXE_SYSTEMDATA_TEST_API` in `Plugins/SystemData/SystemData.Tests.Contract.h` (instead of raw `__declspec(dllexport)` in `SystemData.cpp:4416-4427`) and list them plus `RedXeProcessViewerRunTelemetryUnitTests` and shipped `ProcessMonitor`/`LogGraph` extents in [Plugins_API.md](../../Plugins/Plugins_API.md).
  - Remove leading `_` from public struct fields (`SourceCpuPowerStorage` in `Plugins/SystemData/SystemData.cpp:1236-1240`, `Viewer::_type` in `Tests/HostPluginTests/HostPlugin.Tests.ProcessViewerScheduling.cpp:334`).
- [ ] **RV-33**: Widen `QueryFullProcessImageNameW` buffer beyond `MAX_PATH` and skip `DWMWA_CLOAKED` windows in `Common/Actions/WindowSelector.cpp:68-90`.
- [ ] **RV-34**: Fix `ProcessViewer` GPU, subtitle, peak, and cache issues:
  - Guard `OnDeviceCreated` with `if (_gpuHeld.load(std::memory_order_acquire)) OnDeviceLost();` before acquiring; avoid wiping CPU atlas in `ViewerGpu.cpp:281-290` before replacement D3D11 resources succeed.
  - Fix hardcoded `· Log Y` subtitle in `LogGraphWidget.cpp:1308` when `yScale == "linear"` and make `observedPeak` window-scoped instead of growing monotonically forever.
  - Replace `g_cacheStore = TelemetryHistoryCacheStore{};` (~280 KiB stack frame) in `ProcessViewerHistoryCache.cpp:94` with `std::memset`; include `configHash` in `LogGraphWidget` cache keys and prevent multi-instance cache slot clobbering / test stack-address ABA.
- [ ] **RV-35**: Resolve tooling, packaging, localization, project-filter, and documentation/plan drift:
  - `Build/PairedWorktree.psm1:13-55`: explicitly import `Ci.Policy.psm1`, normalize `$Source` via `git rev-parse --verify "$Source^{commit}"`, and validate nested `.ci-engine` through `Assert-CiContainedPath`.
  - `test.ps1:373` & `Tests/BuildProcessTests/Invoke-ToolingTests.ps1:13-14`: add `$LASTEXITCODE` checks after child script calls; add `-StandardOutputEncoding $utf8` at `test.ps1:631, 675`.
  - Decide and reconcile `RedXe/Lang/fr-FR/Strings.rc` coverage (3/66 `IDS_*` entries) and `validate.ps1:130-140` completeness checking.
  - Reconcile Windows 10 2004 (`Build/Package.psm1:231`, `docs/usage.md:7`) vs Windows 11 `10.0.22000.2600` (`.ci/project.json:82`, `Tests/BuildProcessTests/PackagingTests.ps1:342`).
  - Reconcile `Specs/Plans/Done/ZoomBoundaryProcessMonitorAndLogGraphs_2026-12-07.md` (fix 7 broken `../WIP/` links, update `Specs/Plans/Done/README.md:73` newest-first ordering + `— <outcome>` summary, and close or move open qualification gates `L313-317`); add executed-validation and remaining-gate notes to the 3 Dec 7–8 `Changes/` fragments (`Core_Changes.md:16`).
  - Update [Core_SourceLayout.md](../../Core/Core_SourceLayout.md) (`ProcessViewerHistoryCache.*`, `Trace*.hlsl`, `PairedWorktree.psm1`, `PairedWorktree.Tests.ps1`, `Invoke-ProjectCi.ps1`) and refresh stale `Last reviewed` dates; add 12 missing files to `Plugins/ProcessViewer/ProcessViewer.vcxproj.filters:8-26`; add `Telemetry` page to `docs/usage.md:50-53` and `hideIdle` to `docs/plugins/README.md:14`.

---

## Phase 3 — Performance & Resource Optimizations

- [ ] **RV-36**: Share one `ViewerDrawList` in `ViewerGpuResources` and one `TraceDrawList` in `LogTraceGpuResources` instead of owning ~6+ MiB of per-widget scratch buffers; copy only the visible page slice (`<= 256` rows) in `ProcessMonitorWidget` (`Plugins/ProcessViewer/ProcessViewer.cpp:1319`, `LogGraphWidget.cpp:315-319`, `ProcessMonitorWidget.cpp:415-420`).
- [ ] **RV-37**: Remove per-tick `SaveCacheLocked()` from steady-state 1–2 Hz `Ingest`/`Publish`/`IngestSnapshot` paths (`LogGraphWidget.cpp:400`, `ProcessMonitorWidget.cpp:514`, `ProcessViewer.cpp:1425`); save on `SetVisible(FALSE)`, destruction, and interactive changes.
- [ ] **RV-38**: Add an in-place fade-only fast path in `ProcessMonitorModel::Tick(nowMs)` (rebuilding only on compaction) and replace $O(N^2)$ ingest lookups with fixed zero-allocation open-addressed hash tables (`Plugins/ProcessViewer/ProcessMonitorModel.cpp:647-877, 922-1207`).
- [ ] **RV-39**: Prepare glyphs only for visible-page rows (plus re-prepare on page change) in `ProcessMonitorWidget::Prepare` (`Plugins/ProcessViewer/ProcessMonitorWidget.cpp:839-846`) to avoid thrashing the 340-slot dynamic atlas.
- [ ] **RV-40**: Hoist `Utf8ToWide` out of `EnumerateWindows` into `SelectWindows` (`Common/Actions/WindowSelector.cpp:91-95`).

---

## Phase 4 — Simplification & Deduplication

- [ ] **RV-41**: Remove ~70 lines of dead mouse-fence helpers in `RedXe/XeneonIsolation.h:13-105` (or isolate/document clearly as optional and fix `int64_t` `dx * dx + dy * dy` overflow at `L91`).
- [ ] **RV-42**: Extract shared `ProcessMonitorSettings.h` and `LogGraphSettings.h` headers (mirroring `StudioClockSettings.h`) and consolidate ~300 lines of duplicated closed-set validators across `RedXe/Settings.cpp:345-599` and `RedXe/SettingsV4.cpp:704-1026`.
- [ ] **RV-43**: Deduplicate `ProcessViewer` JSON options parsers (~150 LOC across `ProcessViewer.cpp`, `LogGraphWidget.cpp`, `ProcessMonitorWidget.cpp`), `PanelColorFromOptions`, `RowValues`/`TakeU64`/`TakeF64`, `IsFilterAdapterName` (remove duplicate `L"LightWeight Filter"`), and `SmootherStep`; remove dead code (`ViewerGpuLock`/`Unlock`, write-only `g_mapCount`/`g_drawCount`/`g_typographyCount`, `TraceDrawList::AddTriangle`, `GroupBucket::isNewGroup`, `kTextR/G/B`, tautology `nowMs == startMs ? 1.0f : 1.0f`, and redundant static-atlas glyph lists).
- [ ] **RV-44**: Merge `DeviceIoctlStateBuffer` and `DeviceIoctl` in `Plugins/SystemData/PowerSensors.cpp:57-113, 606-662` and deduplicate `ContainsIgnoreCase`/`Utf8ToWide` under `Common/`.
- [ ] **RV-45**: Wrap ~25 repeated `Invoke-RedXeStreamingProcess` calls into an `Invoke-RedXeTestProcess` helper and remove dead `finally`/guard blocks in `test.ps1:607-609, 635-637, 908-916`; replace `LocalFreeDeleter` with `wil::unique_hlocal_ptr<wchar_t*>` in `RedXe/Main.cpp:23-32`; add `consteval` index verification and update stale `"Zoom web"` metadata in `Plugins/Actions/Zoom/Zoom.cpp:25-26, 149-161`.

---

## Phase 5 — Test Coverage, Scoped Testing & Qualification Gates

- [ ] **RV-46**: Fix broken `"Hyper+Q"` test in `Tests/HostPluginTests/HostPlugin.Tests.Runner.cpp:6770-6774` (restore `request.actionUtf8 = "keys.press"`).
- [ ] **RV-47**: Add scoped mapping rules for `Plugins/ProcessViewer/**` and `Common/Actions/**` in `Tests/test-scopes.json` so `Test-Changes.ps1` avoids conservative 17-scope full fallbacks.
- [ ] **RV-48**: Add host windowing/isolation integration tests:
  - `isolateXeneonDisplay` live toggle, minimize/restore, `WM_DISPLAYCHANGE`, dock <-> isolated switch, and `SW_HIDE` / crash-notice ownership.
  - Autohide dock hide-slide final-frame `PrepareWidgets` -> `Render` -> `WaitForFrameLatency` non-deadlock test.
- [ ] **RV-49**: Add targeted regression tests across subsystems:
  - `CrashHandler`: unpaired `.dmp` retention + missing-marker `TakePendingNotice` under strict handle checks (`HostPlugin.Tests.CrashReports.cpp`).
  - `HostActions` / `ZoomTests`: `@<window>` focus refusal, `wait:<ms>` bounds & post-wait focus loss, overlap cancellation, `SetHostWindow` change mid-sequence, >= 6-chord batch boundary, and all 9 uncovered Zoom verbs.
  - `ProcessViewer`: zero-alloc steady `Render` (`_CrtSetAllocHook`), failed-`Prepare` schedule quiescence, `OnDeviceLost`/`OnDeviceCreated` recovery, options-parser negative cases (`ProcessMonitorWidget`, `LogGraphWidget`), `LogGraph` pixel-verified cache restore, dual 1024-sample `LogGraph` at `timeWindowSeconds = 1800`, `NetworkGraph` linear scale, and `ProcessMonitorModel` `StrictTree` / PID cycles / `ByName` 2->1 shrink / equal-metric `Resort`.
  - `SystemData`: EMI v1/v2 metadata (`ChannelCount > 64`, misaligned v2, `fallbackDevice` with `_CORE`), `RedXeComputeEmiWatts` `0 W` & `> 5000 W`, `RAPL_Package0_*` subdomains, and `cpu.power` aborted-batch rollback.
  - `SettingsTests`: embedded NULs in `ProcessMonitor`, `LogGraph`, `Weather`, and object keys.
  - `PairedWorktree.Tests.ps1`: nested `.ci-engine` repo cleanup and non-SHA `$Source` (`HEAD`/branch).
- [ ] **RV-50**: Run full closeout qualification (`./validate-specs.ps1`, `./validate-skills.ps1`, `./Tools/Test-Changelog.ps1`, `./format.ps1 -Check`, `./Test-Changes.ps1 -Mode PrePush` across all 6 profiles, `./test.ps1 -Full`, `./package.ps1 -Platform x64`), merge any durable discoveries into domain specs, update `docs/` where user-visible behavior changed, move this plan to `Specs/Plans/Done/`, and record the closing `Changes/` fragment.
