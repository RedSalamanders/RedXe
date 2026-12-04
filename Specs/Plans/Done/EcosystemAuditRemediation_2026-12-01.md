# RedXe ecosystem audit remediation

**DONE · remediation qualified 4 December 2026**

This plan started on 1 December 2026 at `f0da3ec4`. Its implementation merged as `5c968f268f1123a2a0b7d213208fa51e85afea86`. The measurement record identifies the source, dependencies, case evidence and native receipts. [Remediation PR](https://github.com/RedSalamanders/RedXe/pull/216) · [Measurement record](../../../Measurements/EcosystemAuditRemediation_2026-12-01/README.md) · [Original WIP](https://github.com/RedSalamanders/RedXe/blob/5c968f268f1123a2a0b7d213208fa51e85afea86/Specs/Plans/WIP/EcosystemAuditRemediation_2026-12-01.md)

## 1. Settings and graphics

### RX-01 Preserve the accepted settings identity across classic replacement

- [x] A capability refusal selects classic rename. Contention and competing revisions defer the write. Read-only and permission refusals report a write failure and roll back the edit.
- [x] The classic path verifies the committed object with its volume and full file ID and verifies its bytes after close. The watcher refreshes when the published identity cannot be proved. The guarded write, reader, watcher and cold-backup paths refuse reparse leaves.
- [x] NTFS and ReFS SettingsTests exercised unchanged saves, competing saves before and after the classic rename, same-object edits, existing handles, read-only replacement and the reparse rule. [Settings contract](../../Core/Core_Settings.md)

### RX-02 Test locked and occluded frame scheduling on each wait path

- [x] The frame scheduler gates both the swap-chain and capped waits on visibility, display power, the current Windows session, minimization and DWM cloak state. WinEvent delivery is limited to RedXe's process and registered window. A dock minimize suspends the renderer, and restore schedules a current frame. The scheduled timeout stays below the infinite sentinel.
- [x] Live x64 runs at display rate and 30 fps captured `Present` results, frame-wait signals, CPU, ordinary overlap, dock minimize/restore and Windows lock/unlock. A hidden test passed the disconnect/reconnect message sequence through the application window procedure, and scheduler tests covered the cloak decision at both rates. [Windowing](../../UI/UI_Windowing.md)
- Actual RDP disconnect/reconnect and compositor cloak/uncloak remain open in the delivery plan. [Delivery red-team](../WIP/DeliveryRedTeam_2026-10-31.md#p3-standing-limits)

### RX-03 Bound repeated device recreation

- [x] Preparation, rendering and rebuild share a three-attempt recovery budget. The last attempt uses WARP. A successful present renews the budget and exhaustion reports the current failure.
- [x] Hidden WARP regression exercised loss in preparation, a failed rebuild, successful recovery with a current plugin draw, and the terminal result after repeated losses. [Resource contract](../../Core/Core_PerformanceAndResources.md)

## 2. Diagnostics, build, and boundaries

### RX-04 Reduce fault-time loader and symbol work

- [x] Healthy setup prepares the selected report directory, System32 dump writer and bounded scratch. The fault path records a raw instruction address. Symbolization belongs to a healthy debugger with the matching minidump and symbols. Retention keeps the pair together during publication and when an existing sidecar is held or unreadable.
- [x] Main-thread, legacy, worker and depleted-stack probes passed in owned directories. Ordinary hidden runs prepare capture and leave the previous-crash notice pending. The isolated probes use test-owned paths. [Crash contract](../../Core/Core_CrashHandling.md)

### RX-05 Retire only attributable paired-benchmark worktrees

- [x] Each detached checkout is tied to its exact run directory, Git repository and source commit. The runner preserves logs and provenance before cleanup, retains dirty or locked trees with a reason, and supports explicit retention.
- [x] Real Git fixtures covered a clean pair, cleanup after failure and partial setup, explicit retention, locked and dirty trees, and preservation of an unrelated worktree. [Paired measurement contract](../../Core/Core_PerformanceAndResources.md)

### RX-06 Separate test-only plugin exports from Release

- [x] Native export tables distinguish the six AVControl and shader test exports from the production AV telemetry query. Ordinary and production Release retain telemetry and omit the six test exports. The test-enabled profile exposes them to the regression consumers.
- [x] The native test consumers and the production plugin discovery path passed. [Build process](../../Build/Build_Process.md)

### RX-07 Enforce settings and launch value contracts at admission

- [x] Known numeric fields reject non-finite values with a field diagnostic. The writer refuses them through the same admission path. Compatible opaque values survive unrelated edits, and the schema matches the unsigned 32-bit minor version limit.
- [x] Launcher bindings reject embedded NUL at admission. Native tests covered JSON5 reads and saves, preservation of unknown values, schema boundaries, format fallback and NUL in actions, targets and icons. [Settings contract](../../Core/Core_Settings.md)

### RX-08 Validate the package dependency closure and shared argument grammar

- [x] The required package entries include the pinned libcurl import `z.dll`. The package fixture refuses its omission, and native extraction draws Weather using the shipped dependencies.
- [x] App parsing and launcher waiting use the same separate-value operand rules. Native extraction covered help, a switch-shaped operand, a missing operand and child exit forwarding. The evaluated Release launcher and AV camera imports retain their static CRT policy.
- [x] The shared CI-03 version 1 contract binds executed smoke to each archive, source, architecture and run attempt. The pinned engine's fixtures cover skip, failure and mismatch. The current adapter has a single reachable manual Qualification path. [Packaging contract](../../Build/Build_Packaging.md)

## 3. Presentation contracts and maintenance

### RX-09 Localize UIA and CLI output

- [x] The dashboard's accessible name and eligible app and launcher diagnostics use native string resources. Native tests exercised French strings and fallback. Compiler-free validation checks resource placeholders, the actual tray menu and the shared Windows formatting scope. Exit codes remain covered by the launcher and application tests. [Windowing](../../UI/UI_Windowing.md) · [Unified CI](../../Build/Build_UnifiedCI.md)

### RX-10 Reconcile visibility guidance and keep maintenance scoped

- [x] The performance and windowing contracts describe the measured visibility states, both frame waits and the recovery boundary. The changes use the existing application, renderer and settings ownership boundaries. Release CRT imports were checked.
- [x] The delivery plan owns the open field checks. AV acceptance, Desk Clock and API 6 convergence retain their own gates. [Delivery red-team](../WIP/DeliveryRedTeam_2026-10-31.md#p3-standing-limits) · [Desk Clock](../WIP/ClockPrivateMemoryPeakInvestigation_2026-10-13.md) · [API 6 convergence](../WIP/CodeConventionsConvergence_2026-11-19.md)

## Delivery and closeout

- [x] Both native Release architectures completed regression, the active assertion probe and production ZIP validation at the exact merge commit. The pinned CI engine verifies the executed smoke and retained ZIP identities.
- [x] The measurement record gives the local evidence, exact native receipts and the owner for the open field checks. Owning specifications and user documentation were updated with the remediation. [Measurement record](../../../Measurements/EcosystemAuditRemediation_2026-12-01/README.md)
