# RedXe ten-day remediation evidence

The tested native candidate is `182246809af9deb44ace6a553f91ff8564e6ae40`, based on
`644b4cae18b5843792d8c1cf2b2698e40aca37eb`. The subsequent qualification candidate
`23c15ecebb99c50fa6ef478ec5b3b74fa3e7005d` adds the AV provenance ordering and launcher scope-map
fixes. The native source and dependencies are the same in both candidate revisions. The builds used MSVC 14.52.37025,
DxUi `f2e328a0a26a18ca66bf4b2aea77bf010c9515e1` at API 4, and CI engine
`d8ace2938e23e4a325b235bb0e567d34b255af68`. This record accompanies the
[remediation plan](../../Specs/Plans/WIP/TenDayCodeReviewRemediation_2026-12-08.md).

The local validation worktree archive is `.build/remediation-review-2026-12-09/` in the primary RedXe
checkout. For a path below attributed to the validation worktree, use the same path under that archive
in place of its `.build/` prefix. The archive retains the ZIPs, receipts, logs, checksum inventory, and
branch recovery bundle.

## Focused validation

| Profile and scope | Receipt |
| --- | --- |
| x64 Debug LauncherAlias, Zoom, Settings, HostPlugin, and HostSmoke for the renderer repairs | `20261209T162327405Z-35184-335a6f52a9304752bd8da52e7f802ae2` in the primary worktree. |
| x64 Release LauncherAlias, Settings, and HostSmoke for the settings and CLI fixes | `20261209T165421672Z-58376-a4a20cb0de6449c58ed478ea0f78b700` in the validation worktree. |
| x64 Release SystemData and SystemDataPhase0 for the final power and rate-history regressions | `20261209T172133291Z-54100-5f13aac75e164b67bb772b070a02a3f8` in the validation worktree. |
| x64 Debug prepared-frame, atlas, retained graph history, and gesture retirement | `HostPluginTests.exe --viewer-scheduling` passed after the warning-free `redxe-build-20261209_182537_823-pid36604-efa2c87e.log` in the primary worktree. |
| Compiler-free repository validation and pinned formatter | `validate.ps1 -Base origin/main` and `format.ps1 -Check` passed. The pinned formatter checked 281 sources. |

Each native receipt lives in its checkout under `.build/evidence/test-runs`. The focused cases were first
run as their fixes were developed. The native qualification uses the frozen candidate above.

## Paired telemetry workload

An identical x64 Release harness drew onto one 640×360 WARP surface. It used the four graph types,
ProcessMonitor and classic Viewer, a synthetic 2,048-row process sample, 64 tile/raised frames, and 16
hide/reopen cycles. Four runs per build were interleaved in the order baseline, candidate, candidate,
baseline, candidate, baseline, baseline, candidate. Process private bytes are snapshots at phase end.

| Phase | Baseline median wall ms | Candidate median wall ms | Baseline private MiB | Candidate private MiB |
| --- | ---: | ---: | ---: | ---: |
| 32 ingests of 2,048 rows | 109.55 | 68.87 | 20.92 | 18.40 |
| 64 tile/raised frames | 112.59 | 107.95 | 100.07 | 96.43 |
| 16 page switches | 43.90 | 41.71 | 95.51 | 92.16 |
| 32 hidden update rounds | 14.77 | 10.87 | 95.51 | 92.17 |

Classic Viewer pixel output matched in all eight runs. Both revisions recorded zero hidden frame
notifications and fade wakes. Baseline ingest ranged from 73 ms to 1,712 ms and candidate ingest from
53 ms to 7,339 ms. Whole-process CPU samples also overlapped. These timings are directional. Hardware
scanout, latency, and live telemetry-page presentation remain under the remediation qualification gate.

- Baseline `5b19b740836e57947036da7eb962019024da8b8c` DLL SHA-256 `798592288d1daa5c94a2059fce90eed6bb1f1d79bd6390a32c8d4e4cdb8eeecf`.
- Candidate DLL SHA-256 `2df6c3c853f80a9f2f99d8ee08d0448cefc33a70bc5b88610e798b7b2c4a0bc9`.
- Shared harness SHA-256 `a8afb333125d768cfa31c26cf31e0163bd7c82161c5c0a5943c82a5e468ad94a`.
- Pixel output SHA-256 `448d30aceb7cabc6fabae084450e5df46ae5914272552e26735556f5f5eeecf8`.
- Raw receipt `.build/remediation-telemetry/paired-1822468-51ceac5a/measurement.json` in the validation worktree.
  SHA-256 `725101f7b5ffb19cc98267e4f7245544705ecc702f3a531a017feb4989a781df`.
  The baseline ProcessViewer sources differ from the review base only in the Process Monitor descriptor text.

## XENEON EDGE and console session

The x64 Release candidate ran on the attached XENEON EDGE at 2,560×720 and 96 DPI, with outer bounds
`(704,2160)–(3264,2880)`. The x64 Debug candidate also launched there at those bounds with isolated chrome
and presented frames. The owned window
stayed hidden on `SW_HIDE` startup, showed as an isolated topmost tool window, stayed iconic on
minimize, resumed after minimize and external hide/show, applied live isolation changes, switched
between dock and isolated window kinds, and corrected the offset rectangle on a display-change message.
The host reported the AMD adapter as the owner of the XENEON output.

The first session-lock run retained `DXGI_STATUS_OCCLUDED` as its last `Present` result and recorded
zero new presents across complete locked samples. The unlock observation timed out while all probe
samples still reported the session locked. The retry observed 62 locked samples, including 61 complete
zero-present intervals, over about a minute. It also ended before an unlock notification appeared in the
probe. The independent Winlogon log recorded unlock at 18:32:20 and 18:35:07 local time, after the last
RedXe samples at 18:32:15 and 18:34:41. The two runs establish lock admission and zero complete-interval
presents. The manual follow-up waited for Windows unlock. Winlogon recorded lock at 18:42:08 and
unlock at 18:43:04. RedXe recorded 54 complete zero-present intervals while locked, with
`DXGI_STATUS_OCCLUDED` as the last HRESULT. Its first post-unlock sample recorded 30 presents with
`S_OK`. Live RDP, compositor cloaking, physical topology changes, and crash-notice ownership remain open.

- Windowing and first lock raw receipt `.build/remediation-live-Release-d68e00cc256345af929e63eb80b3d6b5` in the validation worktree.
- Lock retry raw receipt `.build/remediation-live-Release-e7e0c4f5fcf540009f632aaec21706e9` in the validation worktree.
- Debug physical launch raw receipt `.build/remediation-live-Debug-cb9b261a04f447bba0fff5d2f97e7a1b` in the validation worktree.
- Manual lock and resume raw receipt `.build/remediation-live-Release-901be870154a42bfbed08b28d8d82909` in the validation worktree.
  Receipt SHA-256 `fba90c5e83aaaee3b7729d7f2a81f8870e80c4b8aa73c36d1fe4acfaea2c0076`.

## Local production ZIP smoke

Candidate `23c15ecebb99c50fa6ef478ec5b3b74fa3e7005d` built x64 Release production output with
zero warnings and errors. `package.ps1 -Platform x64 -SkipBuild` validated a fresh extraction of
that output with the packaged application self-test on WARP and the launcher help path. Both archives
and their SHA-256 sidecars are in
`.build/packages/` in the validation worktree.

| Archive | SHA-256 |
| --- | --- |
| `RedXe-1.0.768-x64-Portable.zip` | `524b274b8d8ce97c75270913b8dbd14ff62df3eb54edb304ec15662e2bcbbdd4` |
| `RedXe-1.0.768-x64-Symbols.zip` | `ef97aebbfe27f6daa23c6e76a8e958c9c47b57a4b3e5b526735d70f33940a9fe` |

## Full local qualification

`Test-Changes.ps1 -Mode PrePush -BaseRef origin/main -ParallelSuites 4` returned
`FULL_PASSED; repository NOT_EVALUATED` at `23c15ecebb99c50fa6ef478ec5b3b74fa3e7005d`.
It used the exact successful Debug and Release suite results and ran all ASan Debug suites.
The deliberate AddressSanitizer use-after-free control produced the expected diagnostic.

| Profile | Result | Run ID or scope record |
| --- | --- | --- |
| x64 Debug | All 15 native suites passed | `20261209T175009247Z-55416-eea947dbfb8a47b190f7aa58fa82d0ba` |
| x64 Release | All 15 native suites passed | `20261209T175810989Z-74324-d7a52e70b64a458a9133d250b4c6b454` |
| x64 ASan Debug | All 15 native suites passed | `20261209T180653587Z-75908-c4053683b65340019c6da0f8b720261a` |
| ARM64 Debug | Cross-build passed, zero warnings | `.build/reports/scoped-tests/ARM64-Debug/build.json` |
| ARM64 Release | Cross-build passed, zero warnings | `.build/reports/scoped-tests/ARM64-Release/build.json` |
| ARM64 ASan Debug | Cross-build passed, zero warnings | `.build/reports/scoped-tests/ARM64-ASanDebug/build.json` |

The validation worktree retains the `.build/logs/remediation-prepush-23c15ec-resume.txt` transcript and the
per-suite records under `.build/reports/scoped-tests`. The hosted Release runtime and production ZIP
gates remain open. This documentation records the results at the tested revision.
