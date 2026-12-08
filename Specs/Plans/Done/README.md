# Completed work

Completed plans are history: they record sequencing, rationale, and evidence, never current behavior. A plan is
added here, newest first, in the change that moves it to Done, as a bullet that links its title to its file and
ends with an em dash and its outcome.

- [Ecosystem audit remediation](EcosystemAuditRemediation_2026-12-01.md) — completed 2026-12-04. Merged the settings, frame pacing, device recovery, crash, build and package fixes, qualified native x64 and ARM64, and recorded the remaining Windows field checks in the delivery plan.

- [Skill and guidance remediation](SkillGuidanceRemediation_2026-10-28.md) — category-aware template guidance, current contract routing, bounded package/reference admission and tooling-only scope tests; native/model effectiveness remain separate.

- [DxUi revision 4 adoption](DxUiRevision4Adoption_2026-10-13.md) — completed 2026-10-13: adopted validated DxUi main at API revision 4, updated the consumer lock and revision checks, passed three x64 product profiles and three ARM64 cross-builds, and repaired clean-host link evaluation; AV real-client gates remain on their active plan.
- [Slider and touch branch recovery](SliderTouchRecovery_2026-10-10.md) — completed 2026-10-10: retained RedXe pointer cancellation, independent-endpoint slider drag and minimum AV touch targets ported onto the current DxUi API revision 3 pin; full x64 Debug/Release gates, Release ARM64 cross-build and skills validation passed. The larger upstream appearance proposal and physical acceptance remain on the AV RFC.
- [Slider touch and appearance review](SliderTouchReview_2026-09-09.md) — historical September slider/touch validation;
  RedXe behavior recovered on 2026-10-10, with current-pin validation tracked in the recovery plan.

- [Scoped testing and validation cost](ScopedTesting_2026-10-05.md) — completed 2026-10-07, its qualification gates closed (affected-scope test iteration with explanations and conservative fallbacks; `Scope.Tests.Something` naming and an inventory of the active native test files, which one fixture header, `Common/AddressSanitizerProbe.h`, escaped; exact local receipts bound to source, binaries and environment; `-Mode PrePush` accounting for pending PR coverage; one profile-independent tooling job; merged as #31 and #32 on 2026-10-06 and hardened by the tooling batch of the review fixes, #37; the contract is `Build_Process.md`). Review defects in its tooling and in the `Build_Process.md` section it wrote were still open at closure; the Closeout names them as follow-ups owned by `MergedReviewFixes_2026-10-06` (P6 and P7).
- [DxUi follow-ups: registered host messages, vcpkg toolset and pin restore](DxUiFollowUps_2026-10-01.md) — completed 2026-10-01 (the DxUi pin moves from `40c6c215` to `271bd54` at API revision 3: the pin restored from a shared module as a sparse checkout with Git long paths, checked from a deep root; vcpkg built with the Visual Studio installation and default MSVC toolset of the build's MSBuild, through an overlay triplet per platform; the host's forwarding of registered DxUi messages confirmed and recorded; test processes routed away from dialogs; `40c6c215` kept as the rollback pin).
- [Review hardening and local Zoom](ReviewHardeningAndLocalZoom_2026-09-21.md) — completed 2026-09-21 (device-lane lifetime, Logicon input and hold releases, sky LUT state, asynchronous screenshots, dock and settings hardening, command-line catalog, and browser-only Zoom actions).
- [5H4D3R5 shader and demo plugin (2026-09-19)](5H4D3R5Plugin_2026-09-19.md) — completed 2026-09-19 (the 5H4D3R5 shader and demo widget: twelve Shadertoy shaders ported to build-time HLSL with their authors' headers and CC BY-NC-SA notices, single/random/slideshow modes with a fade through the dashboard background, render scale with an offscreen upscale, ping-pong feedback buffers for the two multi-pass sources, a procedural stand-in for Heartfelt's stock photograph, the shared settings header, and the `Shaders` page on both templates).
- [RFC: Screen-edge dock — a fixed or auto-hiding RedXe bar on any monitor](RFC_UI_ScreenEdgeDock_2026-09-19.md) — completed 2026-09-19 (the dock window kind: RedXe as a fixed or auto-hiding bar on one edge of any monitor; the `dock` settings object at minor 2 and the `--dock*` switches; shell app-bar reservation on or off; the peek strip that is the window itself, revealed by dwell, touch, click, or `redxe.dock.*` with no hook or polling; `DXGI_SCALING_NONE` so reveal and hide never resize the swap chain; the phase 3 slide left unbuilt).
- [Mouse wheel: widget first, then dashboard page navigation](MouseWheelNavigation_2026-09-18.md) — completed 2026-09-18 (mouse wheel routing: the widget under the pointer owns a wheel sequence when it consumes its first sample, otherwise the host turns each whole detent into one dashboard page change; `RedXePointerPhaseHorizontalWheel`; `WheelDetent.h` shared by Launcher, System Data, and Weather paging; Launcher dot-tap slide direction fix).
- [Done: Logicon, the Logitech MX Creative Console service plugin](LogiconPlugin_2026-09-16.md) — completed 2026-09-17 (service plugins without a tile, host-owned device lane, `IRedXeHost::RequestHostAction`, the `services` settings root, the Logicon MX Creative Console keypad and dialpad driver with System Data faces, and the Debug-only monitor tile; `0x4610` dial diversion, a Bolt pairing, and the timing receipt closed by decision).
- [RFC: other forecast providers and regional early-warning providers for the Weather widget](RFC_Plugins_WeatherProvidersAndRegionalAlerts.md) — completed 2026-09-16 (keyless early-warning routing by country: Canada via ECCC GeoMet `Current-Alerts`, Hong Kong via HKO `warnsum`, `WeatherAlertProvider` footer attribution; CAP reader, JMA, INMET, SAWS, BOM, WMO hub and a second forecast source recorded as deferred with evidence).
- [Done: one dashboard background, host-owned color, per-widget override](DashboardBackground_2026-09-16.md) — completed 2026-09-16 (one document `backgroundColor` for the host canvas and every widget; host-reserved per-widget override; `RedXeFactoryOptions::backgroundColor`).
- [Done: Weather plugin and host-owned network lane](WeatherPlugin_2026-09-04.md) — completed 2026-09-16 (host-owned serial network lane, `IRedXeNetworkWidget`, keyless MET Norway/MeteoAlarm/NWS weather widget with plugin-owned curl, disposable location helper, 48/96 px glyph atlas, cached-forecast status).
- [RFC: Major 5 human-authored settings (one-way reset)](RFC_Core_SettingsHumanAuthoring_2026-09-07.md) — completed 2026-09-07 (settings major 5 human authoring; v4 is an incompatible reset).
- [DxUi: independent shared control library](RFC_Core_DxUiSharedProject.md) — completed 2026-09-06 (library extraction and synthetic RedXe pin/adapters; remaining AV gates stay on the HOLD AV RFC).

Completed plans are moved here after their durable requirements have been merged into authoritative domain specs.
They record sequencing and rationale only; they do not define current RedXe behavior.

Do not edit completed plans to change current requirements. Update the owning domain spec or create a new indexed WIP
plan instead.

- [Test-run evidence retention](TestRunEvidence_2026-10-21.md) — completed workflow implementation; product qualification boundaries remain explicit.

- [MSVC 14.52 and Release optimization](Msvc1452ReleaseOptimization_2026-10-23.md) - local six-profile builds, three Full x64 profiles and reviewed original size/performance evidence; native ARM64 and hosted provisioning remain separate.

- [Hosted MSVC setup followup](MsvcHostedSetup_2026-10-27.md) - explicit GUI completion, exact tool checks, diagnostic retention and passing local tooling; hosted delivery limits remain explicit.

- [Verified hosted MSBuild selection](MsvcHostedSelection_2026-10-27.md) - tested setup-to-build handoff, older ambient counterfactual and strict missing-tool/read-only controls.

## Earlier archived records

- [Application and plugin review fixes](ApplicationPluginReviewFixes_2026-09-05.md)
- [Done: Crash handling implementation](CrashHandling_2026-08-31.md)
- [Done: Normalize plugin, page, and grid dashboard settings](DashboardSettingsNormalization_2026-08-31.md)
- [Done: Desk Clock Direct3D split-flap plugin](DeskClock_Direct3DPlugin_2026-08-31.md)
- [Desk Clock DirectWrite typography refinement](DeskClock_DirectWriteTypography_2026-09-01.md)
- [DxUi adoption and build matrix (I19 consumer slice)](DxUiAdoption_2026-09-09.md)
- [Launcher import and settings formatting](LauncherImportAndSettingsFormatting_2026-09-05.md)
- [Done: Launcher plugin](LauncherPlugin_2026-09-04.md)
- [Done: Matrix Rain Direct3D plugin](MatrixRain_Direct3DPlugin_2026-08-31.md)
- [Mouse edge page navigation](MouseEdgePageNavigation_2026-09-03.md)
- [Native plugin interface consolidation](PluginInterfaceConsolidation_2026-09-01.md)
- [PowerShell tooling migration](PowerShellTooling_2026-10-28.md)
- [RFC: Human-first RedXe settings schema version 4](RFC_Core_SettingsSchema.md)
- [RFC: Remaining plugin-dashboard architecture decisions](RFC_Plugins_XeneonDashboardArchitecture.md)
- [Done: Runtime efficiency and Windows shell identity](RuntimeEfficiencyAndShellIdentity_2026-08-31.md)
- [Done: Studio Clock Direct3D plugin](StudioClock_Direct3DPlugin_2026-08-31.md)
- [Done: Studio Clock external dots and date spacing](StudioClock_ExternalDotsAndDateSpacing_2026-09-01.md)
- [Done: Studio Clock overlay alignment](StudioClock_OverlayAlignment_2026-09-01.md)
- [Done: Studio Clock reference fidelity](StudioClock_ReferenceFidelity_2026-09-01.md)
- [System data metrics expansion](SystemDataMetricsExpansion_2026-09-01.md)
- [System data expansion — native information-class matrix](SystemDataMetricsExpansion_NativeClassMatrix.md)
- [System data expansion — Phase 0 evidence](SystemDataMetricsExpansion_Phase0Evidence.md)
- [System data native layouts and modern accelerators](SystemDataNativeLayoutsAndAccelerators_2026-09-03.md)
- [System data source, host provider, and process viewer](SystemDataPlugin_2026-08-31.md)
- [Done: System Data viewers in Process Viewer](SystemDataViewers_2026-09-02.md)
- [Weather layout and location corrections](WeatherLayoutAndLocation_2026-09-05.md)
- [Weather location fallbacks](WeatherLocationFallbacks_2026-09-05.md)
- [Done: raised widget overlay](WidgetRaiseOverlay_2026-09-02.md)
- [Zoom no-app boundary, keyboard sequences, Process Monitor, and logarithmic telemetry widgets](ZoomBoundaryProcessMonitorAndLogGraphs_2026-12-07.md)
