# RedXe ecosystem audit remediation

**ACTIVE · planned 1 December 2026 at `f0da3ec4`**

The x64 and native ARM64 Release regression and production pass covers pre-fold source `26a129b`. Compare current main and the exact SDK pin before implementation. Start with **RX-01** and the graphics characterization needed for **RX-02/03**. The delivery red-team record owns release scope, and the settings and graphics changes below must preserve its independent AV, Desk Clock and physical acceptance. [Delivery gates](DeliveryRedTeam_2026-10-31.md) · [State machines](ExplicitStateMachines_2026-11-10.md) · [Release run](https://github.com/RedSalamanders/RedXe/actions/runs/46263513887)

## 1. Settings and graphics

### RX-01 Preserve the accepted settings identity across classic replacement

- [ ] Classify unsupported POSIX rename, a held target, changed revision, read-only replacement and true access denial separately. Retain the expected version across both paths. A repeatable permission error needs a diagnostic instead of another indefinite deferral.
- [ ] Bind the post-replacement stamp to the actual published file, using a reliable file ID on supported filesystems. When classic replacement needs close to finalize the write time, prove the path still names that published object before accepting its timestamp. Otherwise refresh or explicitly report uncertainty. Use content verification where identity or time precision leaves ambiguity.
- [ ] Align read and guarded cold-backup reparse rules. Verify NTFS and supported alternate filesystem identity and timestamp cases, a read-only/ACL refusal, a racing writer at classic guard release and after publish, reparse recovery, and a successful unchanged-settings save. [Guarded write](../../../RedXe/Settings.cpp#L1346) · [Settings contract](../../Core/Core_Settings.md)

### RX-02 Test locked and occluded frame scheduling on each wait path

- [ ] Record present results, visibility and monitor/session transitions, waitable chain wakeups, steady-state frames and CPU. Cover locked session, disconnected supported remote session, and occlusion with both display-rate and capped animation. The current pacing waits must be included in the causal analysis.
- [ ] If the host can render while effectively hidden, integrate the owning visibility or session event so it blocks and restores one current frame without polling. Audit WinEvent scope against all clients using its notifications. Handle minimized dock state through the existing renderer policy and clamp scheduled timeouts below the `INFINITE` sentinel.
- Verify no extra idle wakes, bounded animation pacing while visible, dock minimize/restore, and a valid next frame after the session is visible. [Host frame selection](../../../RedXe/FrameScheduler.h#L36) · [Wait paths](../../../RedXe/Application.cpp#L6037) · [Windowing](../../UI/UI_Windowing.md)

### RX-03 Bound repeated device recreation

- [ ] Count rapid consecutive device-loss recovery across prepare and render and preserve the budget through successive rebuilds. Define the healthy reset boundary and follow the existing software-renderer or terminal-failure policy when exhausted.
- Inject repeated recoverable device losses, one successful recovery, and a persistent failure. Verify bounded retries, no idle spin, current plugin resources after success, and truthful diagnostics after exhaustion. [Renderer](../../../RedXe/Renderer.cpp#L1407) · [Resource contract](../../Core/Core_PerformanceAndResources.md)

## 2. Diagnostics, build, and boundaries

### RX-04 Reduce fault-time loader and symbol work

- [ ] Initialize required DbgHelp functions and bounded scratch on a healthy path or use the established isolated reporter pattern. Keep symbol lookup on the supported owner with a raw-address fallback for an unsafe fault-time operation. Reconcile report-pair share modes with retention and viewer access.
- [ ] Separate unattended probe policy from ordinary hidden startup policy. Use owned paths for harness failure evidence and keep ordinary diagnostics truthful. Verify main and worker crash probes, retained unreadable reports, and a fault path with resource pressure. [Crash handler](../../../RedXe/CrashHandler.cpp#L392) · [Crash startup](../../../RedXe/Main.cpp#L382) · [Crash contract](../../Core/Core_CrashHandling.md)

### RX-05 Retire only attributable paired-benchmark worktrees

- [ ] Bind each newly created A/B worktree to its exact benchmark run and expected repository. On completion or partial setup failure, remove only owned clean detached worktrees after preserving their receipts and logs. Support a documented retention choice for inspection. Report retained dirty or busy worktrees with their paths and reasons.
- Verify normal pair, run failure, partial creation, explicit retention and a pre-existing worktree that survives untouched. Keep the existing paired evidence path and native locks. [Paired runner](../../../performance-paired.ps1#L134)

### RX-06 Separate test-only plugin exports from Release

- [ ] Identify the seven AVControl and 5H4D3R5 test exports and the callers that require them. Gate them and any truly test-only app helper with the repository's existing test-profile control. Keep shipped plugin ABI and normal widget disable paths intact. Reconcile duplicated macro spelling with the actual test build matrix.
- Inspect ordinary Release and explicit test-enabled export tables, then run the test consumer and production plugin discovery. [AVControl exports](../../../Plugins/AVControl/AVControl.cpp#L712) · [Shader exports](../../../Plugins/5H4D3R5/Shaders.cpp#L1893)

### RX-07 Enforce settings and launch value contracts at admission

- [ ] Reject forbidden non-finite fields with a field-specific diagnostic and prevent writer paths from emitting them. Preserve intentionally opaque values and comments where the owning settings contract requires it. Bind the schema version upper bound to the C++ field range.
- [ ] Validate dynamic format calls against their fallback policy and reject embedded NUL when length-bearing launcher values cross into C-string calls. Test JSON5 read/save including invalid numeric values and an unrelated-widget edit, version boundary, localized-format failure, and launch arguments containing NUL. [Flattened settings](../../../RedXe/SettingsV4.cpp#L1128) · [Serialization](../../../RedXe/Settings.cpp#L2134) · [Launcher bindings](../../../Plugins/Launcher/LauncherBindings.h#L108) · [Schema](../../SettingsStore.schema.json)

### RX-08 Validate the package dependency closure and shared argument grammar

- [ ] `z.dll` and its selected equivalent are staged with Weather's runtime DLLs and copied recursively into the package. Update the required-entry or import-closure validation to catch missing staged dependencies. Verify Weather loads from a clean ZIP on each supported architecture and that an omitted required DLL fails before publication.
- [ ] Make launcher waiting and app help scanning consume the same declared separate-value operands as the parser. Test an operand that resembles a switch, a missing operand, the actual help switch, and normal child wait/exit handling. Reconcile launcher CRT comments with evaluated project policy.
- [ ] Under **CI-03**, bind the executed clean-extraction result to the archive and architecture, and remove the unreachable Qualification branch when changing the adapter. Exercise skip, mismatch, and failure. [Runtime staging](../../../Directory.Build.targets#L75) · [Package assembly](../../../Build/Package.psm1#L283) · [Launcher parser](../../../RedXeLauncher/Main.cpp#L149) · [Packaging contract](../../Build/Build_Packaging.md)

## 3. Presentation contracts and maintenance

### RX-09 Localize UIA and CLI output

- [ ] Move the dashboard's accessible name and eligible command diagnostics through the existing resource path. Verify a non-default resource set and required fallback without changing command exit codes. Add missing tray-menu validation if the supported scan excludes the actual resource. Align the public compiler-free entrypoint with CI scope.
- Verify UIA name, launcher and app diagnostics, resource placeholder identities, and affected static checks. [Accessibility name](../../../RedXe/AccessibilityHost.cpp#L178) · [App CLI](../../../RedXe/Main.cpp#L240) · [Unified CI](../../Build/Build_UnifiedCI.md)

### RX-10 Reconcile visibility guidance and keep maintenance scoped

- [ ] Update the performance contract using RX-02's measured occlusion states. Keep the existing Desk Clock five-minute growth question, physical tests and exact release obligations in their own plans. Route duplicate or superseded WIP records without removing unique evidence.
- [ ] Split a large host or settings source file only along a tested ownership boundary with concrete readability or compile benefits. Preserve the static CRT choices required by the launcher and AV camera helpers, with evaluated build evidence before any change. [Performance contract](../../Core/Core_PerformanceAndResources.md) · [Desk Clock](ClockPrivateMemoryPeakInvestigation_2026-10-13.md)

## Delivery and closeout

- [ ] Qualify the exact settings, rendering, plugin and package changes with the affected native profiles and required field tests. Keep future API 6 receiving scope with the convergence owner and adopt CI-01/02 only through its reviewed pin. Route CI-04 to the supported lint scope while keeping PR checks compiler-free.
- [ ] Record the source, dependencies, case receipt and deferred owner for each remaining gate. Update normative specs and user-facing behavior where needed, then archive this WIP record. [Convergence](CodeConventionsConvergence_2026-11-19.md) · [Run evidence](../../Testing/Testing_RunEvidence.md)
