# RedXe ecosystem audit evidence

## Source and dependencies

- Remediation [PR #216](https://github.com/RedSalamanders/RedXe/pull/216) merged as `5c968f268f1123a2a0b7d213208fa51e85afea86`.
- DxUi `f2e328a0a26a18ca66bf4b2aea77bf010c9515e1` at API 4 and shared CI engine `d8ace2938e23e4a325b235bb0e567d34b255af68`.
- Local Release builds used MSVC 14.52.37025. The published PR head was `6f04b07a0ab4f6e9881d52e88cb80e08a191d9a9`.

## Native Release qualification

The [main Release run](https://github.com/RedSalamanders/RedXe/actions/runs/47373261815) admitted version `1.0.732` at the merge SHA above. Its native input digest is `8d5a021589d8ec26492b74aee3a7d6bc9cac08365a955c77790e16fd6833ecdf`. The pinned engine's `Test-Qualification.ps1 -Phase Regression` passed on the downloaded source-bound receipts.

| Native regression | Executed / registered | Assertion probe | Receipt artifact |
| --- | ---: | --- | --- |
| x64 | 15 / 15 | Passed | `15861168760` |
| ARM64 | 15 / 15 | Passed | `15861438348` |

Both native production jobs passed clean-extraction smoke in attempt 1, including the deployed template, Weather-only WARP draw and launcher argument cases. The final qualification job passed. The pinned engine's `Test-Qualification.ps1 -Phase Complete -RunAttempt 1` accepted both downloaded regression and production receipts and verified the retained ZIP file sizes and SHA-256 hashes.

| Native production | ZIP | SHA-256 | Artifact |
| --- | --- | --- | --- |
| x64 | `RedXe-1.0.732-x64-Portable.zip` | `a9678b9974ba50526ca411babe8f295f24c02d30855b6b9f5864002ebb120f10` | [15865147452](https://github.com/RedSalamanders/RedXe/actions/runs/47373261815/artifacts/15865147452) |
| x64 | `RedXe-1.0.732-x64-Symbols.zip` | `d0471d25b66c29d0827a461cc15ee661a31b07894be904030368dca1e8b30558` | [15865147452](https://github.com/RedSalamanders/RedXe/actions/runs/47373261815/artifacts/15865147452) |
| ARM64 | `RedXe-1.0.732-ARM64-Portable.zip` | `8abd30e98ac86062c24bd782fdc20f535dd947677c804996591fd5890e5721a0` | [15863889286](https://github.com/RedSalamanders/RedXe/actions/runs/47373261815/artifacts/15863889286) |
| ARM64 | `RedXe-1.0.732-ARM64-Symbols.zip` | `645acdf0611e1f00044e2c801ba9585cf46a39809385c2c10002c6e7baed5011` | [15863889286](https://github.com/RedSalamanders/RedXe/actions/runs/47373261815/artifacts/15863889286) |

## Live frame pacing on Windows x64

On 2026-12-04 the audit used two owned non-activating docks, Matrix Rain at one-second probe intervals, and compared the unmodified local baseline `9f2bded6898e45b50e8ace4fb5b0691e2f824ca1` with `83dc681c85d1b2a0dfb9dfb013c167453803ad05`. The PR head after that capture changed only the PowerShell source-inspection fixture. The analysis used steady intervals after each transition. CPU is kernel plus user time normalised to one logical core. Diagnostic sampling continued once a second in blocked states.

| State and frame rate | Baseline presents/s | Candidate presents/s | Candidate buffer and cap wakes | Candidate CPU |
| --- | ---: | ---: | --- | ---: |
| Visible, display rate | 119.89 | 120.00 | 1080 and 0 in 9.00 s | 0.35% |
| Covered by an ordinary window, display rate | 119.89 | 119.89 | 1079 and 0 in 9.00 s | 0.52% |
| Minimized, display rate | 119.89 | 0 | 0 and 0 in 9.06 s | 0.00% |
| Visible, 30 fps cap | 29.84 | 29.68 | 270 and 267 in 9.06 s | 2.07% |
| Covered by an ordinary window, 30 fps cap | 29.84 | 29.79 | 269 and 269 in 9.03 s | 1.21% |
| Minimized, 30 fps cap | 29.85 | 0 | 0 and 0 in 9.09 s | 0.00% |
| Actual Windows lock, display rate | — | 0 | 0 and 0 in 35.30 s | 0.22% |
| Actual Windows lock, 30 fps cap | — | 0 | 0 and 0 in 35.28 s | 0.22% |

The minimized candidate docks restored to 120.00 and 29.89 presents/s. Both lock runs recorded 38 samples with the locked bit set. The previous `Present` result held during lock was `DXGI_STATUS_OCCLUDED` (`0x087A0001`). The first post-unlock samples recorded 28 and 11 presents respectively and `S_OK`. Present calls during ordinary overlap returned `S_OK` at both rates. The host gates presentation on session and compositor signals. [DXGI status codes](https://learn.microsoft.com/windows/win32/direct3ddxgi/dxgi-status) · [Windows session notifications](https://learn.microsoft.com/windows/win32/termserv/wm-wtssession-change)

The external cloak request was unavailable on this host. The console session also had no RDP client for a live disconnect/reconnect. Their field checks remain with the [delivery plan](../../Specs/Plans/WIP/DeliveryRedTeam_2026-10-31.md#p3-standing-limits). The hidden application tests exercised lock, disconnect, unlock and reconnect handling through the owned window's message procedure. Frame-pacing fixtures exercise cloak admission in both modes. Physical AV, accessibility, Desk Clock and release gates are defined by their owning plans.

| Local run | Timeline SHA-256 | Summary SHA-256 |
| --- | --- | --- |
| `live-1657` | `dfc102163b785fbf4b41f5d9bf5bd5f9b364a2b9cd8950fc3d0fa26d52d234bb` | `1279999394d7379b2af93266224d7aa55f287b30d5bb7e95d2367b758b4843f9` |
| `live-lock-1703` | `1ba314db201d72913f9a08889a731e6b5804cb16502c30d4db3b717cb5eac3b7` | `9d27436d79b998d373ba8a9877ef5bdaf39e453292f05474a777d55f5a60e038` |

## Other local results

`Test-Changes.ps1 -Mode PrePush` returned `FULL_PASSED` for the PR head. The full x64 Debug, Release and ASan Debug suites ran locally. ARM64 Debug, Release and ASan Debug all cross-compiled. The hosted runs supplied native ARM64 execution.

| Scope | Evidence |
| --- | --- |
| Settings | x64 Release `SettingsTests` passed with temporary files on NTFS and ReFS. Both exercised reparse refusal, held and read-only files, injected access denial, classic rename identity and byte races, newer-minor values, version limits and launcher NUL rejection. |
| Device recovery | Hidden WARP fixture exercised loss during preparation, failed rebuild, successful recovery with a current plugin draw, and the shared three-attempt budget across repeated preparation and render losses. |
| Crash handling | x64 Release HostSmoke passed isolated legacy and main crash probes, true stack exhaustion, the worker unhandled-exception filter, and retained report pairs while the sidecar was held or read-only. Raw dumps stay with local test evidence. |
| Benchmark cleanup | Real Git fixtures covered a clean pair, partial setup, failure, explicit retention, an unrelated worktree, and keeping dirty or locked worktrees. This exercised lifecycle behavior. |
| Test and production exports | Native x64 export inspection found three AVControl test exports and three shader test exports in the enabled build. Ordinary Release and the production build excluded all six and retained `RedXeAVControlQueryProbeStatistics`. Launcher and AV camera helper imports confirmed the Release static CRT. |
| Production ZIP | The x64 candidate ZIP ran the deployed-template WARP test, the Weather-only WARP test, actual launcher help, and both operand-error exits from a fresh extraction. `libcurl.dll` imported the required `z.dll`. The portable SHA-256 was `6fbb859fdf749f1141c3a648cef5db851f4ad13fa3c0374307730eaa6c142bfb`. |
| CI and resources | The pinned engine's behavioral suite passed executed smoke identity, skip, failure and mismatch admissions. The compiler-free checks passed, including C++ formatting, member naming, compiled resource identities and tray-menu validation. Native resource coverage exercised the French UIA/CLI strings and fallback. |
