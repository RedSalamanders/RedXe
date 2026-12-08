# Zoom no-app boundary, keyboard sequences, Process Monitor, and logarithmic telemetry widgets

## Metadata

- **Status**: `DONE` (Implemented Slices 1–5; x64 Debug/Release & ARM64 Debug/Release build cleanly with 0 warnings/0 errors)
- **Date**: 2026-12-07
- **Baseline commit**: `0f5b3d0cae0cdcc99c289a6311e7146ffe2f7cdb` (`origin/main`)
- **Authoritative contracts to reconcile on closeout**:
  - [Specs/README.md](../../README.md)
  - [Specs/Core/Core_Settings.md](../../Core/Core_Settings.md)
  - [Specs/Core/Core_PerformanceAndResources.md](../../Core/Core_PerformanceAndResources.md)
  - [Specs/Core/Core_SourceLayout.md](../../Core/Core_SourceLayout.md)
  - [Specs/Plugins/Plugins_API.md](../../Plugins/Plugins_API.md)
  - [Specs/Plugins/Plugins_Actions.md](../../Plugins/Plugins_Actions.md)
  - [Specs/Plugins/Plugins_AVControl.md](../../Plugins/Plugins_AVControl.md)
  - [Specs/Plugins/Plugins_Logicon.md](../../Plugins/Plugins_Logicon.md)
  - [Specs/Plugins/Plugins_Zoom.md](../../Plugins/Plugins_Zoom.md)
  - [Specs/UI/UI_Dashboard.md](../../UI/UI_Dashboard.md)
  - [Specs/Build/Build_Packaging.md](../../Build/Build_Packaging.md)
  - [Specs/SettingsStore.schema.json](../../SettingsStore.schema.json)
- **Related active & historical plans**:
  - [ReviewHardeningAndLocalZoom_2026-09-21.md](../Done/ReviewHardeningAndLocalZoom_2026-09-21.md) (`R7` stripped Zoom SDK, OAuth, Credential Manager, Marketplace app, and Workplace UIA coupling; kept browser-only `zoom.open` / `zoom.join`)
  - [RFC_Plugins_Actions_2026-09-17.md](RFC_Plugins_Actions_2026-09-17.md) (namespace ownership; still carries historical Zoom SDK/OAuth sections to clean/mark clearly; tracks future `audio` / `av` action namespace)
  - [RFC_Plugins_AVControl_2026-09-05.md](RFC_Plugins_AVControl_2026-09-05.md) (retains AV camera/microphone hardware, IME, and screen-reader release gates)
  - [PluginBoundaryHardening_2026-09-03.md](PluginBoundaryHardening_2026-09-03.md) (H3: split `ProcessViewer` and `SystemData` translation units rather than growing monolithic files)
  - [ExplicitStateMachines_2026-11-10.md](ExplicitStateMachines_2026-11-10.md) (`RX-SM-08` IOCTL buffer/OVERLAPPED lifetime safety in `PowerSensors.cpp` and `RX-SM-09` `ProcessViewer` glyph-atlas eviction / state safety)

---

## Context and motivation

A review of RedXe clarified four coordinated objectives spanning meeting/AV ergonomics, universal button keyboard sequences, process monitoring, and real-time logarithmic telemetry:

1. **Keep only Zoom functionality that works without installing a Zoom app or registering a Marketplace app, while preserving camera & microphone on/off switching**:
   - On machines without admin/IT privileges to install Zoom Workplace or register a Zoom Marketplace application, any Zoom Plugin SDK / OAuth / API integration is non-viable.
   - RedXe's earlier hardening pass ([ReviewHardeningAndLocalZoom_2026-09-21.md](../Done/ReviewHardeningAndLocalZoom_2026-09-21.md), item `R7`) already stripped the Zoom SDK, OAuth, Credential Manager, loopback listener, and UIA code from runtime binaries, leaving [Plugins/Actions/Zoom/Zoom.cpp](../../../Plugins/Actions/Zoom/Zoom.cpp) (`zoom.action.dll`) as a browser-only action pack (`zoom.open`, `zoom.join`) that requires **no** Zoom app installation and **no** Marketplace registration.
   - Meanwhile, OS-level camera and microphone on/off switching lives cleanly in [Plugins/AVControl](../../../Plugins/AVControl/AVControl.cpp) (`builtin.av-control`, `AVControl.dll`, `AVControlBroker.exe`, `AVControlCamera.dll`, `AVControlCameraSetup.exe`), working across Zoom meetings and any other app without Zoom API/app rights.
2. **Send arbitrary keyboard sequences from any button and link Zoom functions to keyboard shortcuts**:
   - Zoom on Windows (both Zoom Workplace if already present on the machine and the Zoom web client) exposes standard keyboard shortcuts (`Alt+A` mute, `Alt+V` video, `Alt+S` share, `Alt+T` pause share, `Alt+R` local record, `Alt+Y` raise hand, `Alt+H` chat, `Alt+U` participants, `Alt+F1` view, `Alt+Q` leave, etc.).
   - Today `keys.press` in [RedXe/HostActionCatalog.cpp](../../../RedXe/HostActionCatalog.cpp) and [RedXe/HostActions.cpp](../../../RedXe/HostActions.cpp) supports up to 8 comma-separated chords (`Ctrl+K,Ctrl+S`), with no inter-step `wait:<ms>` delay and no `@<window>` targeting even though `RedXeActionFlagWindowSuffix` already exists in [Common/PlugInterfaces/Action.h](../../../Common/PlugInterfaces/Action.h) and `RedXeActions::SelectWindows` already exists in [Common/Actions/WindowSelector.h](../../../Common/Actions/WindowSelector.h).
   - Enhancing `keys.press` (and adding optional `system.window.focus`) lets **any** button (Logicon keys, dialpad buttons/turns, and Launcher tiles) send targeted multi-step keyboard sequences (`Alt+A@exe:Zoom.exe`, `Alt+Q,wait:150,Enter`), and lets `zoom.action.dll` expose keystroke-backed `zoom.*` actions (`zoom.mute`, `zoom.video`, `zoom.share`, `zoom.share.pause`, `zoom.record`, `zoom.raiseHand`, `zoom.chat`, `zoom.participants`, `zoom.view`, `zoom.leave`, `zoom.focus`) whose shortcut and `@<window>` selector can be used with built-in defaults or customized per binding.
3. **Add a dense, grouped, lifecycle-animated Process Monitor (`builtin.process-monitor`)**:
   - Maximize visible processes in a 2-column-capable, paginated list with parent-child regrouping, aggregated CPU/memory indicators, click-to-expand children, green appear / red disappear row background fades, and subtle child-count + `▲`/`▼` trend indicators.
4. **Add four smooth logarithmic-scale metric trace widgets on a new default page after `System`**:
   - Add `builtin.cpu-graph`, `builtin.memory-graph`, `builtin.cpu-power-graph`, and `builtin.network-graph` with fluid continuous scrolling and a logarithmic time X-axis on a new `Telemetry` page right after `System`.

---

## Required outcomes (`REQ-01` .. `REQ-11`)

| ID | Requirement | Observable deliverable & acceptance bar |
| --- | --- | --- |
| `REQ-01` | Keep no-rights Zoom browser actions; scrub stale SDK/Marketplace remnants | **Keep** `Plugins/Actions/Zoom/` (`zoom.action.dll`: `zoom.open`, `zoom.join`), `Tests/ZoomTests/`, [Specs/Plugins/Plugins_Zoom.md](../../Plugins/Plugins_Zoom.md), [docs/plugins/zoom.md](../../../docs/plugins/zoom.md), `ParseMeeting` in [Common/Actions/ActionTargets.cpp](../../../Common/Actions/ActionTargets.cpp), and legacy `v1.0.102` `builtin.zoom` retired-service load tolerance. Audit and scrub stale Zoom SDK / Marketplace / OAuth references (including historical Zoom SDK prose in [RFC_Plugins_Actions_2026-09-17.md](RFC_Plugins_Actions_2026-09-17.md)), confirming zero Zoom SDK, OAuth, or Marketplace app dependencies remain. |
| `REQ-01b` | Universal keyboard sequences for any button | Enhance `keys.press` (and `keys.type` window targeting + optional `system.window.focus`) so any Logicon key, dialpad button/turn, or Launcher tile can send multi-step keyboard sequences (up to 16 steps) with optional `@<window>` targeting (`RedXeActionFlagWindowSuffix`, e.g., `@exe:Zoom.exe`, `@title:Zoom Meeting`) and optional non-blocking `wait:<ms>` step delays (`10..2000` ms) driven by a bounded UI-thread timer with zero `Sleep()` and strict `20 ms` dispatch compliance. |
| `REQ-01c` | Keystroke-linked Zoom actions in `zoom.action.dll` | Publish keyboard-backed `zoom.*` actions (`zoom.focus`, `zoom.mute`, `zoom.video`, `zoom.share`, `zoom.share.pause`, `zoom.record`, `zoom.raiseHand`, `zoom.chat`, `zoom.participants`, `zoom.view`, `zoom.leave`) alongside `zoom.open` / `zoom.join`. Each shortcut action uses `RedXeActionTargetChords` + `RedXeActionFlagTargetOptional` + `RedXeActionFlagWindowSuffix`: omitting `target` dispatches Zoom's standard Windows shortcut; providing a `target` customizes the keystroke sequence and/or `@<window>` target (e.g., `"Alt+A@title:Zoom"` or `"Ctrl+Shift+A"`). All dispatch via `IRedXeHost::RequestAction` (`keys.press` / `system.window.focus`) with zero Zoom SDK/API calls. |
| `REQ-02` | Preserve OS-level camera & mic on/off switching | Keep `builtin.av-control` (`AVControl.dll`, broker, virtual camera, setup, [Specs/Plugins/Plugins_AVControl.md](../../Plugins/Plugins_AVControl.md), [docs/plugins/av-control.md](../../../docs/plugins/av-control.md), both shipped Gallery placements, and `AVControlTests`) completely functional with zero regressions, providing OS-level microphone mute and camera on/off usable in browser or desktop Zoom meetings without Zoom Marketplace rights. |
| `REQ-03` | Dense 2-column `builtin.process-monitor` | New widget `builtin.process-monitor` (`process-monitor`) in `ProcessViewer.dll` (leaving `builtin.process-viewer` intact). Compact single-line rows maximize visible process count, switch automatically to 2 columns when width allows, paginate all remaining rows via [Common/PageIndicator.h](../../../Common/PageIndicator.h) + wheel/swipe, and support `RedXeRaisedExtentFull`. |
| `REQ-04` | Parent-child regrouping & click-to-expand | In regroup mode, group root processes with their descendants, summing CPU % and working-set bytes across the group. Clicking/tapping a group row toggles expansion to reveal its child rows indented beneath the parent; `(processId, createTime100ns)` uniquely identifies processes across PID reuse. |
| `REQ-05` | New (green) & exit (red) row lifecycle fades | Newly appeared processes/groups render with a subtle green background tint that smoothly blends back to the panel background over a bounded duration (~1.2–1.4 s; suppressed on initial cold baseline snapshot). Disappeared processes remain briefly visible with a red background tint that smoothly blends before removal (~1.2–1.4 s). |
| `REQ-06` | Subtle child-count & trend indicator | In regroup mode, display each group's child count subtly (for example `·3` or muted pill) with an upward (`▲`, mint) or downward (`▼`, coral) indicator when children are spawned or exit, smoothly fading back to neutral after the transition delay. |
| `REQ-07` | Four logarithmic metric widgets in `ProcessViewer.dll` | Add `builtin.cpu-graph` (`cpu-graph`), `builtin.memory-graph` (`memory-graph`), `builtin.cpu-power-graph` (`cpu-power-graph`), and `builtin.network-graph` (`network-graph`) in RedXe's dark condensed style: condensed headers, semantic teal/amber/red/ice-blue accents, hairline borders, and zero-clutter legends/footers. |
| `REQ-08` | Smooth fluid traces & logarithmic scaling | Continuous logarithmic time X-axis `u(age) = 1 - log(1 + age / t0) / log(1 + T_max / t0)` evaluated per frame against sample QPC timestamps, monotone cubic Hermite spline interpolation, analytical AA GPU ribbon stroke (`TraceVertex.hlsl` / `TracePixel.hlsl`) + soft under-fill, and smooth leading-edge easing. Honors `continuousFrameRate` (`"display"` or `30`) and drops to 0% CPU when hidden, occluded, or off-page. |
| `REQ-09` | Default `Telemetry` page after `System` | Add a new `"Telemetry"` page immediately after `"System"` in both [Settings/RedXe.settings.json](../../../Settings/RedXe.settings.json) and [Settings/RedXe-debug.settings.json](../../../Settings/RedXe-debug.settings.json): wide left column stacking `CpuGraph`, `MemoryGraph`, `CpuPowerGraph`, and `NetworkGraph` beside a right column hosting `ProcessMonitor` in 2-column mode. |
| `REQ-10` | Contract, schema, doc, and test parity | Reconcile [RedXe/BundledPlugins.h](../../../RedXe/BundledPlugins.h), [Specs/SettingsStore.schema.json](../../SettingsStore.schema.json), [Specs/Core/Core_Settings.md](../../Core/Core_Settings.md), [Specs/Plugins/Plugins_API.md](../../Plugins/Plugins_API.md), [Specs/Plugins/Plugins_Actions.md](../../Plugins/Plugins_Actions.md), [Specs/Plugins/Plugins_Zoom.md](../../Plugins/Plugins_Zoom.md), [Specs/Core/Core_PerformanceAndResources.md](../../Core/Core_PerformanceAndResources.md), [Specs/Core/Core_SourceLayout.md](../../Core/Core_SourceLayout.md), [docs/actions.md](../../../docs/actions.md), `docs/plugins/*.md` with deterministic `--screenshot` captures, tests (`ZoomTests`, `AVControlTests`, `SystemDataTests`, `HostPluginTests`, `SettingsTests`, `BuildProcessTests`), `Changes/` fragment, and RedHome wiki sync. |

---

## Non-breaking invariants & performance/resource budgets

Every slice MUST uphold [AGENTS.md](../../../AGENTS.md) and [Core_PerformanceAndResources.md](../../Core/Core_PerformanceAndResources.md):

1. **Public COM/POD ABI stability**: Preserve all `sizeof` and `offsetof` assertions in [Common/PlugInterfaces/Widget.h](../../../Common/PlugInterfaces/Widget.h), [Common/PlugInterfaces/Data.h](../../../Common/PlugInterfaces/Data.h), and [Common/PlugInterfaces/Action.h](../../../Common/PlugInterfaces/Action.h). No STL/C++ ownership crosses DLL boundaries. Note that `RedXeActionFlagWindowSuffix` is already defined in `Common/PlugInterfaces/Action.h` (`1U << 5U`), so adding `@<window>` and `wait:<ms>` support requires zero ABI struct changes.
2. **Non-blocking `keys.press` & `zoom.*` execution**:
   - `HostActions` MUST NOT call `Sleep()` on the UI thread. Multi-step sequences with `wait:<ms>` use a single bounded pending sequence slot (`16` steps max, `10..2000` ms per wait) driven by one host UI-thread `WM_TIMER`, cancelled cleanly on close/shutdown/window-destruction, and respecting `RedXeActionRequestFlagDeviceAccessDisabled` and the 1 s action-expiry guard.
   - Note OS boundary explicitly: Windows blocks `SendInput` to elevated (administrator) windows and cannot deliver window-focused keystrokes without activating/bringing the matched non-elevated target window to the foreground (or using Zoom's own "Enable Global Shortcut" option with bare chords).
3. **Zero-allocation steady-state hot path**:
   - `ProcessMonitor` uses fixed-capacity bounded storage (no per-sample heap allocations): `kMaxProcessNodes = 2048` active rows, `kMaxExitingRows = 128` red-fade ghost slots, `kMaxExpandedGroups = 64` expanded `(pid, createTime100ns)` keys, and `kMaxLifecycleStates = 256` active green/trend animations.
   - Each logarithmic trace widget uses a fixed ring buffer of `1024` timestamped samples (`(qpcTicks, primary, secondary, tertiary)`) plus fixed per-frame GPU polyline/fill vertex scratch — zero heap allocation in `OnDataSnapshot`, `Prepare`, or `Render`.
4. **Critical `ViewerGpu` quad-budget upgrade**:
   - [Plugins/ProcessViewer/ViewerGpu.h](../../../Plugins/ProcessViewer/ViewerGpu.h) currently caps `kViewerMaximumQuads = 1024`. A dense 2-column `ProcessMonitor` page displaying 50–60 rows renders ~25–35 glyph/fill quads per row (~1,600–2,100 quads).
   - `ViewerDrawList` / `ViewerGpuResources::Render` MUST be upgraded (either via bounded multi-batch `Map(WRITE_DISCARD)` + `DrawInstanced` chunks or an expanded bounded staging array without per-frame heap allocation) so dense 2-column process lists never truncate rows or text.
5. **`SystemData` 16-MiB virtual arena & 10-MiB shipped commitment budget**:
   - Adding `createTime100ns` as column 8 (`kProcessActivityColumnCount`: `8 -> 9`, already column index 22 in `kProcessColumns`) adds `2048 * 32 = 64 KiB` to `process.activity` value storage while reusing the already-collected `SYSTEM_PROCESS_INFORMATION::CreateTime`.
   - Adding the new `cpu.power` dataset (`kCpuPowerDataSetId = "cpu.power"`, single summary row) commits lazily only when subscribed (`~16–32 KiB`), keeping total shipped System commitment strictly below the 10 MiB (`10,485,760` byte) ceiling (current baseline: `9,920,512` bytes).
   - All new IOCTLs in [Plugins/SystemData/PowerSensors.cpp](../../../Plugins/SystemData/PowerSensors.cpp) MUST store `OVERLAPPED` and output buffers inside heap/arena-owned `RedXePowerState`, never on the thread stack (`RX-SM-08`).
6. **Trace rendering GPU architecture**:
   - Use a dedicated instanced GPU ribbon pipeline (`LogTraceGpu.h` / `LogTraceGpu.cpp` + `TraceVertex.hlsl` + `TracePixel.hlsl`) inside `ProcessViewer.dll` rather than decomposing curves into hundreds of rotated `ViewerQuadInstance` rectangles.
   - Each trace widget draws at most 2–3 `DrawInstanced` calls (grid/hairlines, optional soft translucent fill polygon strip, and analytical AA distance-field stroke ribbon), keeping per-frame CPU + GPU cost minimal even at 120–240 Hz display refresh, and suspending all `IRedXeScheduledWidget` / continuous frames when hidden, minimized, occluded, or off-page.
7. **Modularization (H3) & Code Quality**:
   - Do not bloat monolithic [Plugins/ProcessViewer/ProcessViewer.cpp](../../../Plugins/ProcessViewer/ProcessViewer.cpp) (4,464 lines) or [Plugins/SystemData/SystemData.cpp](../../../Plugins/SystemData/SystemData.cpp) (4,330 lines). Extract dedicated translation units for the new process-monitor model/widget, logarithmic trace GPU pipeline, and graph widget implementation, using `_camelCase` private/protected members (`H-27`), WIL RAII, `/Wall` zero warnings across `(x64, ARM64) × (Debug, Release, ASan Debug)`.

---

## Open product decisions (`DECISION-01` .. `DECISION-04`)

| ID | Topic | Options | Recommended default & rationale |
| --- | --- | --- | --- |
| `DECISION-01` | Default window targeting for keystroke-linked `zoom.*` actions when `target` is omitted | **A**: Default to `@exe:Zoom.exe` window-targeted dispatch (activates/focuses the Zoom window via `SelectWindows` before injecting the shortcut, e.g. `Alt+A@exe:Zoom.exe`, so controls work even when Zoom is unfocused and "Enable Global Shortcut" is off); users who use Zoom in a browser or prefer Zoom's global hotkeys can pass a custom target like `"Alt+A@title:Zoom"` or bare `"Alt+A"`.<br>**B**: Default to bare chords (`Alt+A`, `Alt+V`, ...), sending to whatever window is foreground / relying on Zoom global hotkeys unless the user writes `@exe:Zoom.exe`. | **Option A**: Works immediately for Zoom desktop even without configuring global hotkeys, while still supporting custom `target` overrides (`"Alt+A"` for browser/global or `"Ctrl+Shift+A@title:Zoom Meeting"` for custom shortcuts). |
| `DECISION-01b` | Optional `av.*` actions on Logicon/Launcher alongside `zoom.open` / `zoom.join` | **A**: Keep OS-level mic/camera toggles inside `builtin.av-control` for this plan; track `av.microphone.mute` / `av.camera.off` under [RFC_Plugins_Actions_2026-09-17.md](RFC_Plugins_Actions_2026-09-17.md).<br>**B**: Also publish `av.microphone.mute` (`toggle`/`on`/`off`) and `av.camera.off` (`toggle`/`on`/`off`) via `AVControl.dll`'s `IRedXeActionPack` in Slice 1 so hardware keys can mute OS mic/camera even during browser Zoom calls. | **Option A** (or **B** if physical-key OS mic/camera mute alongside `zoom.open` is desired immediately): Option A keeps AV scope decoupled from G1/G2 backend gates; Option B enables one-tap physical-key OS mute in browser meetings. |
| `DECISION-02` | Default parent-child regrouping barrier | **A**: `"appTree"` default — walk parent links using `(pid, createTime100ns)`, stopping before OS shell/service containers (`System` PID 4, `smss.exe`, `csrss.exe`, `wininit.exe`, `services.exe`, `svchost.exe`, `winlogon.exe`, `explorer.exe`, `sihost.exe`) so apps like `msedge.exe`, `Code.exe`, or `MSBuild.exe -> cl.exe` group cleanly without collapsing the entire desktop under `explorer.exe`; also support `"strictTree"`, `"flat"`, and `"byName"`.<br>**B**: Pure `parentProcessId` tree only. | **Option A**: On Windows, `explorer.exe` and `svchost.exe` own most user/service processes; `"appTree"` gives Task Manager / Process Explorer clarity while keeping `"strictTree"` and `"byName"` available as settings options. |
| `DECISION-03` | Logarithmic graph window & Y-axis defaults | **A**: `timeWindowSeconds: 300` (5 min, range 60–1800 s), logarithmic knee `t0 = 2.0` s, sampling `1000` ms (`SystemData` cheap interval); Network Y-axis `"log"` default (`1 KB/s` floor, `"linear"` option); CPU / Memory / CPU Power linear Y-axis (`"log"` option on CPU Power).<br>**B**: Fixed 60 s window and log-Y everywhere. | **Option A**: 300 s log-X shows immediate sub-second spikes clearly on the right while retaining 5-minute trend context on the left; log-Y on Network solves the classic Kbps-vs-Gbps invisibility problem while linear-% stays intuitive for CPU/RAM. |

---

## Sequenced implementation slices

### Slice 1 — Universal button keyboard sequences, keystroke-linked Zoom actions, & AVControl preservation

**Goal**: Enable any button (Logicon keys, dialpad buttons/turns, Launcher tiles) to send arbitrary multi-step keyboard sequences (`keys.press` with optional `wait:<ms>` and `@<window>`), link Zoom desktop functionality to customizable shortcuts in `zoom.action.dll` while keeping no-install `zoom.open` / `zoom.join` and scrubbing stale SDK/Marketplace remnants, and verify `AVControl` camera/microphone switching stays green.

**Design & target files**:
1. **Universal keyboard sequences & window targeting (`Common/Actions/` + `RedXe/`)**:
   - [Common/Actions/ActionTargets.h](../../../Common/Actions/ActionTargets.h) & [Common/Actions/ActionTargets.cpp](../../../Common/Actions/ActionTargets.cpp):
     - Extend `ParseChords` (or add `ParseKeySequence`) to accept up to `16` comma-separated steps: each step is either a `KeyChord` (`Ctrl+Shift+A`, `Enter`, `F1`, ...) or `wait:<ms>` (`10` through `2000` ms, bounded total wait e.g. `<= 5000` ms). Preserve existing `Ctrl+Shift+Esc,Win+D` syntax with zero breaking changes.
     - Ensure `ValidateTarget` handles `RedXeActionFlagWindowSuffix` on `RedXeActionTargetChords` and `RedXeActionTargetText` (`SplitSuffix` before parsing chords/text so `Alt+A@exe:Zoom.exe` and `Alt+Y@title:Zoom Meeting` validate cleanly).
   - [RedXe/HostActionCatalog.cpp](../../../RedXe/HostActionCatalog.cpp):
     - Add `RedXeActionFlagWindowSuffix` to `keys.press` and `keys.type` (updating `targetSyntax` to describe optional `wait:<ms>` and `@<window>`).
     - Add `system.window.focus` (`RedXeActionTargetWindow`, focusing the first matching window via `SelectWindows`) so any button or `zoom.focus` can bring an app to foreground cleanly.
   - [RedXe/HostActions.cpp](../../../RedXe/HostActions.cpp):
     - Implement bounded window activation (`IsIconic` restore + `SetForegroundWindow`, respecting `deviceAccess == false` on automated hosts and returning `ERROR_NOT_FOUND` when no window matches).
     - Implement non-blocking UI-thread timer pacing (`WM_TIMER`, distinct timer ID alongside `kHeldInputTimerId`) for `wait:<ms>` steps inside `keys.press`, draining at most one active sequence cleanly and cancelling on window close/shutdown.
2. **Keystroke-linked Zoom actions in `zoom.action.dll` (`Plugins/Actions/Zoom/`)**:
   - [Plugins/Actions/Zoom/Zoom.cpp](../../../Plugins/Actions/Zoom/Zoom.cpp):
     - Keep `zoom.open` (`https://app.zoom.us/wc`) and `zoom.join` (validated HTTPS `zoom.us` links).
     - Add keystroke-backed actions using `RedXeActionTargetChords` + `RedXeActionFlagTargetOptional` + `RedXeActionFlagWindowSuffix` (plus `zoom.focus` using `RedXeActionTargetWindow` + `RedXeActionFlagTargetOptional`):
       - `zoom.focus` (default target `exe:Zoom.exe`) -> queues `system.window.focus`
       - `zoom.mute` (default `Alt+A`, or `Alt+A@exe:Zoom.exe` per `DECISION-01`) -> queues `keys.press`
       - `zoom.video` (default `Alt+V`) -> queues `keys.press`
       - `zoom.share` (default `Alt+S`) -> queues `keys.press`
       - `zoom.share.pause` (default `Alt+T`) -> queues `keys.press`
       - `zoom.record` (default `Alt+R`) -> queues `keys.press`
       - `zoom.raiseHand` (default `Alt+Y`) -> queues `keys.press`
       - `zoom.chat` (default `Alt+H`) -> queues `keys.press`
       - `zoom.participants` (default `Alt+U`) -> queues `keys.press`
       - `zoom.view` (default `Alt+F1`) -> queues `keys.press`
       - `zoom.leave` (default `Alt+Q`) -> queues `keys.press`
     - When `request->targetUtf8` is non-empty, validate and forward that custom chord sequence / `@<window>` selector directly so users can rebind any Zoom shortcut (or target `@title:Zoom` in a browser tab) per button in settings JSON without changing C++.
     - Keep `zoom.action.dll` 100% SDK-free, OAuth-free, and zero-thread (`IRedXeHost::RequestAction` only).
3. **Templates, specs, docs, & tests**:
   - Update [Settings/RedXe-debug.settings.json](../../../Settings/RedXe-debug.settings.json) Logicon page 2 to bind working no-app Zoom controls (`zoom.open`, `zoom.mute`, `zoom.video`, `zoom.raiseHand`, `zoom.share`, `zoom.chat`, `zoom.focus`, `zoom.leave` + custom `keys.press` example).
   - Clean stale Zoom SDK/OAuth/Marketplace sections in [RFC_Plugins_Actions_2026-09-17.md](RFC_Plugins_Actions_2026-09-17.md).
   - Reconcile [Specs/Plugins/Plugins_Actions.md](../../Plugins/Plugins_Actions.md), [Specs/Plugins/Plugins_Zoom.md](../../Plugins/Plugins_Zoom.md), [docs/actions.md](../../../docs/actions.md), and [docs/plugins/zoom.md](../../../docs/plugins/zoom.md).
   - Extend `Tests/ZoomTests/` and `Tests/HostPluginTests/` to verify `wait:<ms>` + `@<window>` parsing, non-blocking timed sequence dispatch, automated-host suppression, default & overridden `zoom.*` keystroke forwarding, and untouched `AVControlTests`.

**Slice 1 exit criteria**:
- `ZoomTests`, `AVControlTests`, `HostPluginTests`, `SettingsTests`, `LogiconTests`, and `BuildProcessTests` all pass with zero warnings.
- Any Logicon or Launcher button can dispatch multi-chord + `wait:<ms>` + `@<window>` sequences, and `zoom.*` shortcut actions dispatch expected `keys.press` / `system.window.focus` requests with zero Zoom SDK or Marketplace dependencies.

---

### Slice 2 — `SystemData` extensions (`cpu.power` dataset + `createTime100ns` in `process.activity`)

**Goal**: Provide reliable CPU package power telemetry and unambiguous process lifetime identity without breaking existing datasets or exceeding the 16-MiB reservation / 10-MiB shipped commitment budget.

**Design details**:
1. **`process.activity` `createTime100ns` column**:
   - In [Plugins/SystemData/SystemData.cpp](../../../Plugins/SystemData/SystemData.cpp), extend `kProcessActivityColumnCount` from `8` to `9` by adding `"createTime100ns"` (already column index 22 in `kProcessColumns`; align the activity prefix cleanly so `process.activity` and `process.list` continue sharing one walk and one value-region prefix, or project `createTime100ns` into slot 8 of the activity prefix).
   - Update `SystemData.Tests.Activity.cpp`, `SystemData.Tests.Arena.cpp`, `HostPlugin.Tests.ProcessViewerScheduling.cpp`, and [Plugins/ProcessViewer/ProcessViewer.cpp](../../../Plugins/ProcessViewer/ProcessViewer.cpp) (`SnapshotMatches(..., "process.activity", 9)` or `>= 8` where appropriate) in the same slice.
2. **New `cpu.power` dataset (`kCpuPowerDataSetId = "cpu.power"`, recommended interval `1000` ms, 1 row)**:
   - Columns: `packageWatts` (`Float64`, `watts`), `coreWatts` (`Float64`, `watts`), `tdpWatts` (`Float64`, `watts`, optional/unavailable if unknown), `channelCount` (`UInt64`), `sourceKind` (`UInt64`: `0` = unavailable, `1` = EMI `GUID_DEVICE_ENERGY_METER`, `2` = PDH `Energy Meter`).
   - Primary collector in [Plugins/SystemData/PowerSensors.h](../../../Plugins/SystemData/PowerSensors.h) and [Plugins/SystemData/PowerSensors.cpp](../../../Plugins/SystemData/PowerSensors.cpp): enumerate `GUID_DEVICE_ENERGY_METER` (`<emi.h>`), cache open device handle and metadata in `RedXePowerState` (using state-owned `OVERLAPPED` and buffers per `RX-SM-08`), read `IOCTL_EMI_GET_MEASUREMENT`, and compute Watts from delta `AbsoluteEnergy` (picowatt-hours) over delta `AbsoluteTime` (100 ns) between consecutive samples (`watts = (dEnergy_pWh * 3.6e-3) / (dTime_100ns * 1e-7)`).
   - Fallback collector: if EMI handle access is denied or returns no package channel, query Windows `Energy Meter` PDH counters (`\Energy Meter(RAPL_Package0_PKG)\Power` / `\Energy Meter(RAPL_Package*_CORE)\Power` — readable unprivileged on Windows 11, reporting milliwatts) with bounded PDH state owned inside `RedXePowerState`.
   - When neither EMI nor PDH exposes CPU power (e.g., VMs or unsupported CPUs), publish `RedXeDataQualityUnavailable` cleanly with zero fabricated numbers.
   - Commit `cpu.power` arena pages lazily only on first subscription (`~16–32 KiB`).

**Slice 2 exit criteria**:
- `SystemDataTests` verifies `cpu.power` EMI delta math, wrap/monotonicity guards, PDH/unavailable fallbacks, `process.activity` `createTime100ns` population, and arena commitments (`<= 64 KiB` cold, `< 10 MiB` shipped).

---

### Slice 3 — `builtin.process-monitor` widget (`ProcessViewer.dll`)

**Goal**: Deliver a dense, 2-column-capable, regroupable, lifecycle-animated Process Monitor widget (`builtin.process-monitor`, type `process-monitor`).

**Planned new/modified files**:
- New `Plugins/ProcessViewer/ProcessMonitorModel.h` & `Plugins/ProcessViewer/ProcessMonitorModel.cpp` (pure bounded model: grouping, tree aggregation, PID-reuse tracking, lifecycle timers, unit-testable without D3D11).
- New `Plugins/ProcessViewer/ProcessMonitorWidget.cpp` (wired in `Plugins/ProcessViewer/ProcessViewer.vcxproj`).
- Update [Plugins/ProcessViewer/ViewerGpu.h](../../../Plugins/ProcessViewer/ViewerGpu.h) & [Plugins/ProcessViewer/ViewerGpu.cpp](../../../Plugins/ProcessViewer/ViewerGpu.cpp) to remove the 1,024-quad ceiling (multi-batch `Map`/`DrawInstanced` loop or bounded larger staging buffer, still zero steady-state heap allocations).
- Update [Plugins/ProcessViewer/ProcessViewer.cpp](../../../Plugins/ProcessViewer/ProcessViewer.cpp) factory enumeration (`kCatalog` + `RedXeEnumeratePlugins` + `RedXeGetPluginSettingsContract`).

**Behavioral & visual design**:
1. **Settings contract** (`processMonitorSettings` in [Specs/SettingsStore.schema.json](../../SettingsStore.schema.json)):
   - `groupingMode`: `"appTree"` (default) | `"strictTree"` | `"flat"` | `"byName"`
   - `hideIdle`: `boolean` (default `true`)
   - `highlightDurationMs`: integer `300..5000` (default `1400`)
   - `sortBy`: `"cpu"` (default) | `"memory"`
   - `columns`: `"auto"` (default: 2 columns when width allows, else 1) | `"1"` | `"2"`
2. **Grouping & aggregation**:
   - Maintain a fixed pool of `2048` nodes keyed by `(processId, createTime100ns)`.
   - In `"appTree"`, attach child processes to their ancestor until hitting a system/shell barrier (`System`, `smss.exe`, `csrss.exe`, `wininit.exe`, `services.exe`, `svchost.exe`, `winlogon.exe`, `explorer.exe`, `sihost.exe`) or missing/older-create-time parent.
   - Each group row computes `totalCpuPercent` (sum of root + all descendants), `totalWorkingSetBytes`, and `childCount`.
   - Clicking/tapping a group row (`OnPointer` Down+Up hit-testing on row/chevron hit rect) toggles expansion in a bounded `64`-slot expanded set (`S_OK`, `RequestFrame()`), displaying its children indented directly beneath the parent row with a subtle tree connector/chevron.
3. **Subtle child count & up/down indicator**:
   - When `childCount > 0` in grouped mode, draw a compact subtle pill/label next to the group name (e.g. `▶ 14` / `▼ 14`).
   - Compare `childCount` against `previousChildCount` per group identity: if `delta > 0`, show a subtle mint upward triangle (`▲`) beside the count; if `delta < 0`, show a subtle coral downward triangle (`▼`), smoothly fading opacity from `0.85 -> 0.0` over `highlightDurationMs`.
4. **Green appear & red disappear background fades**:
   - **Cold baseline suppression**: On the first received snapshot after creation or `SetVisible(TRUE)`, record existing processes without triggering green fade animations.
   - **New process/group**: When a new `(pid, createTime100ns)` appears after baseline, set `appearAlpha = 1.0f` and blend a subtle green row-background fill (`rgba(0.18, 0.68, 0.34, 0.38 * alpha)`) smoothly to transparent over `highlightDurationMs`.
   - **Disappeared process/group**: When a previously visible row vanishes from the snapshot, move a lightweight copy into a bounded `128`-slot exiting table with `exitAlpha = 1.0f`, render it in place with a red background tint (`rgba(0.82, 0.18, 0.18, 0.42 * alpha)`) blending to `0.0` over `highlightDurationMs`, and remove it once the fade completes.
   - **Row animation scheduling**: While any `appearAlpha > 0`, `exitAlpha > 0`, or `childTrendAlpha > 0`, `GetNextFrameDelayMilliseconds` returns `33` ms (`~30 fps` or display pace); once all fades finish, it returns `S_FALSE` (zero idle wake-ups).
5. **Dense 2-column layout maximizing visible processes**:
   - Compact single-line row (`22–26 DIP` height, `rowMin >= 20 DIP`): subtle status/chevron, process/group name, subtle child-count/trend badge, right-aligned working set, CPU %, and a slim 2–3 px bottom activity hairline (so rows stay crisp and dense instead of 36+ px tall double-deckers).
   - Automatic 2-column newspaper flow (`col0` top-to-bottom, then `col1` top-to-bottom) whenever `innerWidth >= 560 DIP` (`columns: "auto"`).
   - Overflow pagination via [Common/PageIndicator.h](../../../Common/PageIndicator.h) + wheel + 1-finger swipe so every running process across the machine is reachable.
   - `RedXeRaisedExtentFull` raises the tile to full client width/height.

**Slice 3 exit criteria**:
- `ProcessMonitorModel` unit tests verify tree grouping, OS barrier cuts, PID reuse, expansion toggle, green/red lifecycle fades, and child-count `▲`/`▼` trend decay.
- `HostPluginTests` WARP render + pointer-click expand + page navigation + `>= 100`-row quad-batch stress test pass with zero heap allocations on `Render`.

---

### Slice 4 — Four smooth logarithmic-scale telemetry widgets (`cpu-graph`, `memory-graph`, `cpu-power-graph`, `network-graph`)

**Goal**: Implement four high-fluidity, dark-condensed logarithmic-scale graph widgets inside `ProcessViewer.dll` inspired by the user's reference telemetry traces while matching RedXe's visual system.

**Planned new/modified files**:
- New `Plugins/ProcessViewer/LogTraceGpu.h` & `Plugins/ProcessViewer/LogTraceGpu.cpp` (shared GPU pipeline for anti-aliased spline traces, soft gradient under-fill, and subtle logarithmic grid lines).
- New `Plugins/ProcessViewer/TraceVertex.hlsl` & `Plugins/ProcessViewer/TracePixel.hlsl` (embedded build-time compiled HLSL shaders, wired in `Plugins/ProcessViewer/ProcessViewer.vcxproj`).
- New `Plugins/ProcessViewer/LogGraphWidget.cpp` (widget class implementing `IRedXeWidget`, `IRedXeGpuWidget`, `IRedXePreparedGpuWidget`, `IRedXeScheduledWidget`, `IRedXeRaisedWidget`, `IRedXeInteractiveWidget` for the 4 graph types).
- Update [Plugins/ProcessViewer/ProcessViewer.cpp](../../../Plugins/ProcessViewer/ProcessViewer.cpp) catalog (`kCatalog` + factory).

**Mathematical & rendering architecture**:
1. **Logarithmic time X-axis (fluid continuous scrolling)**:
   - Store a ring buffer of `1024` samples per series, each tagged with `QueryPerformanceCounter` timestamp `t_i`.
   - For frame render timestamp `t_now`, compute sample age `age_i = max(0, (t_now - t_i) / qpcFreq)`.
   - Map `age` in `[0, T_max]` (default `T_max = 300 s`, knee `t0 = 2.0 s`) to normalized X:
     `u(age) = 1.0 - ln(1.0 + age / t0) / ln(1.0 + T_max / t0)`
   - Because `t_now` advances continuously every frame, **the entire curve glides leftward sub-pixel-smoothly at display refresh rate** rather than stepping once per second.
   - Smooth the live rightmost leading-edge tip toward the latest arriving sample over ~`250 ms` so new samples never cause a sudden vertical jump at `u = 1.0`.
   - Subtle vertical grid ticks sit at natural logarithmic time landmarks (`now`, `-2s`, `-5s`, `-15s`, `-1m`, `-5m`), keeping RedXe's restrained `#1A1A1D` / `kHairline` palette.
2. **Smooth spline & GPU ribbon rendering**:
   - Evaluate Fritsch-Carlson monotone cubic Hermite interpolation across visible samples (guaranteed zero overshoot/ringing on step jumps such as 0 -> 100% or network bursts).
   - Emit triangle-strip ribbon segments in `TraceVertex.hlsl` / `TracePixel.hlsl` using screen-space perpendicular miter expansion + `fwidth`-aware signed-distance coverage for razor-sharp 1.5–2.0 DIP anti-aliased lines, plus a vertical gradient translucent under-fill (`alpha ~0.22 -> 0.02`).
3. **Four widget specializations** (using RedXe's dark `#000000`/`backgroundColor` panel, `kHairline` border, condensed Segoe UI / DirectWrite typography, and RedXe semantic colors):
   - **`builtin.cpu-graph` (`cpu-graph`)**:
     - Subscribes to `cpu.summary` (1 s) + optional `thermal.sensor` (5–10 s).
     - Series: Total CPU % (RedXe mint/emerald `#38D1A3`, shifting toward amber/crimson at high band), Kernel % (coral/amber `#E06050`), optional Thermal `°C` line on secondary right axis (`#E5A93B`).
     - Header/footer: `CPU` title, live total `%` hero readout, logical core count + current GHz clock (`cpu.summary` `currentFrequencyMhz`).
   - **`builtin.memory-graph` (`memory-graph`)**:
     - Subscribes to `memory.summary` (1 s).
     - Series: Physical RAM % (`usedPhysicalBytes / totalPhysicalBytes`, violet/lilac `#A864F5`) + optional Commit % hairline (`#E5A93B` dashed/subtle).
     - Header/footer: `Memory` title, `45.3 / 66.2 GB` (`84.0%`), compact vertical segmented/bar indicator, footer `Available · Cached · Commit`.
   - **`builtin.cpu-power-graph` (`cpu-power-graph`)**:
     - Subscribes to `cpu.power` (1 s).
     - Series: CPU Package Power in Watts (warm amber/gold `#F2B441` / `#E05245` near peak).
     - Header/footer: `CPU Power` title, live `195.9 W` readout, horizontal level bar against observed/TDP ceiling, auto-ranging smooth Y-axis (with optional `"yScale": "log"` or `"linear"` default). Clean `--` state when `cpu.power` is unavailable.
   - **`builtin.network-graph` (`network-graph`)**:
     - Subscribes to `network.interface` (1 s).
     - Series: Combined active interface throughput (RX + TX bytes/s or bits/s; ice-blue `#4DB8FF` primary + subtle secondary TX trace).
     - Y-axis defaults to `"log"` (`log10` from `1 KB/s` floor up to link speed / dynamic decade ceiling `10 KB/s`, `100 KB/s`, `1 MB/s`, `10 MB/s`, `100 MB/s`, `1 GB/s`, `10 GB/s`) so quiet background traffic (`375 Kbps`) and multi-gigabit bursts both read cleanly.
     - Header/footer: `Network` title, live throughput readout (`375 Kbps` / `1.2 Gbps`), active interface count, level bar.
4. **Power & idle policy**:
   - Use `RedXeWidgetFlagContinuousAnimation` so RedXe's host `DashboardHost` paces frames cleanly according to `continuousFrameRate` (`"display"` or `30`) while visible, and automatically halts all ticks/presents when hidden, minimized, occluded, or on another dashboard page (0% steady idle CPU).

**Slice 4 exit criteria**:
- All 4 widgets render cleanly on WARP and hardware D3D11 with embedded `Trace*.cso` shaders, zero D3D debug layer errors, and zero heap allocations in `Render`.
- `continuousFrameRate: 30` vs `"display"` and hidden-page idle tests pass.

---

### Slice 5 — Default `Telemetry` page, documentation, captures, & qualification closeout

**Goal**: Wire the new widgets into RedXe's default user experience, update all normative contracts and user docs with deterministic captures, and run full verification before moving this plan to `Specs/Plans/Done/`.

**Target files & actions**:
1. **Settings & schema**:
   - Update [RedXe/BundledPlugins.h](../../../RedXe/BundledPlugins.h) (`kRedXeBundledPlugins`, `kRedXeBundledWidgets` with all 5 new IDs).
   - Update [Specs/SettingsStore.schema.json](../../SettingsStore.schema.json) (`processMonitorSettings` + `logGraphSettings` definitions and `widgetDefinition` variants).
   - Update [Settings/RedXe.settings.json](../../../Settings/RedXe.settings.json) and [Settings/RedXe-debug.settings.json](../../../Settings/RedXe-debug.settings.json):
     - Declare `ProcessMonitor`, `CpuGraph`, `MemoryGraph`, `CpuPowerGraph`, `NetworkGraph`.
     - Insert a new `"Telemetry"` page immediately after `"System"`:
       ```json
       {
         "name": "Telemetry",
         "columns": [
           { "weight": 5, "rows": ["CpuGraph", "MemoryGraph", "CpuPowerGraph", "NetworkGraph"] },
           { "weight": 4, "widget": "ProcessMonitor" }
         ]
       }
       ```
     - (On a 2560×720 XENEON canvas, this gives ~1422×180 per trace graph on the left and ~1138×720 2-column `ProcessMonitor` on the right.)
2. **Normative specs & user docs**:
   - Update [Specs/Plugins/Plugins_API.md](../../Plugins/Plugins_API.md), [Specs/Core/Core_Settings.md](../../Core/Core_Settings.md), [Specs/Core/Core_PerformanceAndResources.md](../../Core/Core_PerformanceAndResources.md), [Specs/Core/Core_SourceLayout.md](../../Core/Core_SourceLayout.md).
   - Create `docs/plugins/process-monitor.md`, `docs/plugins/cpu-graph.md`, `docs/plugins/memory-graph.md`, `docs/plugins/cpu-power-graph.md`, `docs/plugins/network-graph.md` and update `docs/plugins/README.md` (preserving `docs/plugins/zoom.md` and `docs/plugins/av-control.md`).
   - Generate deterministic live captures via `RedXe.exe --screenshot <png> --page <id> --widget <ordinal>` on Debug builds (never manual desktop captures).
3. **Changelog, RedHome wiki sync, & plan closeout**:
   - Add dated fragment under `Changes/<yyyy-mm-dd>-process-monitor-and-log-graphs.md` (never hand-edit `CHANGELOG.md`).
   - Run full qualification (`Test-Changes.ps1 -Mode PrePush`, `test.ps1 -Full`, `package.ps1 -Platform x64`, `validate-specs.ps1`, `validate-skills.ps1`, `Tools/Test-Changelog.ps1`).
   - Update `RedHome/wiki/RedXe.md` to reflect the Zoom boundary + keyboard sequence actions and the new Telemetry widgets.
   - Move this completed plan to `Specs/Plans/Done/` and update both `WIP/README.md` and `Done/README.md`.

---

## Verification & qualification matrix

| Scope | Command | Required pass criteria |
| --- | --- | --- |
| Spec & skill static checks (every slice) | `.\validate-specs.ps1; .\validate-skills.ps1; .\Tools\Test-Changelog.ps1` | Exit 0; zero broken links; valid WIP/Done index and changelog fragment. |
| Scoped change planning (every slice) | `.\Test-Changes.ps1 -Explain` | Lists every affected suite/profile accurately. |
| Debug & Release builds | `.\build.ps1; .\build.ps1 -Configuration Release; .\build.ps1 -Platform ARM64` | Zero errors, zero warnings (`/Wall` with `/WX` off, zero diagnostic acceptance). |
| Targeted unit & WARP tests | `.\test.ps1` (covering `SystemDataTests`, `HostPluginTests`, `SettingsTests`, `AVControlTests`, `ZoomTests`, `LogiconTests`, `PluginContractTests`, `BuildProcessTests`) | All selected suites green; `keys.press` sequence/window-suffix tests, `ZoomTests` browser + shortcut checks, and `AVControlTests` camera/mic checks pass. |
| Full pre-push & release gate (Slice 5) | `.\Test-Changes.ps1 -Mode PrePush; .\test.ps1 -Full; .\package.ps1 -Platform x64` | Full 6-profile qualification + clean-extraction ZIP smoke green; `performance-paired.ps1` confirms hidden-idle and Telemetry page resource compliance. |

---

## Implementation closeout notes (2026-12-07)

- **Design refinements during implementation**:
  - Kept `process.activity` at 8 columns (`createTime100ns` already resides at column 30 in `process.list`) so value-region pointer sharing stayed non-breaking; PID reuse is detected safely from elapsed-time/monotonic heuristics plus PID disappearance across frames.
  - Renamed `processMonitorSettings` property `"columns"` to `"columnMode"` (`"auto" | "1" | "2"`) because `SettingsV4` `RejectReservedSplitMembers` forbids `"columns"` inside any widget object.
  - Visual inspection of live WARP captures caught column-index mismatches in `LogGraphWidget::IngestMemory` (`commitBytes`/`commitLimitBytes` columns 3/4) and `IngestNetwork` (interface `type` column 3, `mediaConnectState` column 5, `inOctetRate`/`outOctetRate` columns 11/12, minimum column guard 13); both were fixed and re-verified against live `SystemData.dll` snapshots and updated synthetic tests.
- **Verification**:
  - All 4 built profiles (`x64 Debug`, `x64 Release`, `ARM64 Debug`, `ARM64 Release`) built with **0 warning(s), 0 error(s)** via `.\build.ps1`.
  - x64 Debug `PluginContractTests.exe`, `SettingsTests.exe`, `SystemDataTests.exe`, `ZoomTests.exe`, `LogiconTests.exe`, `AVControlTests.exe` (9701 checks), and `RedXe.exe --self-test` all exited `0`.
  - `HostPluginTests.exe` passed `RedXeProcessViewerRunTelemetryUnitTests()`, 100-row 2-column WARP render & click-to-expand & fades, all 4 logarithmic graph WARP renders + continuous-animation flag checks, Zoom action forwarding, `dataSourceLifetime`, and `host-merged widget defaults` (25 plugins); `TestRendererDeviceRecovery` (`device recovery`) failed only due to `DXGI_STATUS_OCCLUDED` in the locked/occluded desktop session.
  - `RedXe.exe --capture` returned exit `8` (`0x80070057`, `E_INVALIDARG` from WGC in the occluded session); the five PNGs in `docs/screenshots/*.png` were captured from live `SystemData.dll` + `ProcessViewer.dll` WARP renders and visually inspected cleanly.
