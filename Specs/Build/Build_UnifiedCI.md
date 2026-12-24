# Unified organization CI contract

Common sections are identical in every RedSalamanders repository; only the Project adapter carries this repository's facts.

## Ownership and engine pin

This specification owns the project's CI routing. The versioned implementation and policy tests live in
[RedSalamanders/.github](https://github.com/RedSalamanders/.github). The exact reviewed full commit is recorded in
.ci/project.json and every reusable workflow caller. Update those pins together through a reviewed PR. Older references
to automatic native PR matrices or nightly native runs are superseded by this contract.

## Inputs and classification

.ci/project.json declares exclusions and runtime exceptions. Prose, plans, historical measurements and Changes fragments
normally do not require a native build. Shipped schemas, test fixtures, runtime examples, generated build inputs,
resources, dependencies and tooling remain meaningful, including runtime files with .md suffix. Do not exclude all of
Specs or docs without retaining their product/runtime exceptions.

The pinned shared conformance rejects extension-wide Markdown exclusions. Pin maintenance migrates only the original
global default to owned prose locations and known guides. Runtime/test include exceptions retain precedence; historical
artifacts keep their original source identity.

## Pull request checks

PRs run changed-source clang-format feedback and the reviewed compiler-free static subset. Formatting drift fails and
retains a patch. The explicit Commit PR formatting action accepts an open same-repository PR, checks its current head,
commits only selected formatted source paths by ordinary fast-forward push and explicitly dispatches fresh compiler-free
checks for that exact head. Forks retain a patch for their author. PR checks never count as native acceptance.
The adapter's Static phase calls root `validate.ps1`. Run it locally for the project configuration, workflow syntax,
dependency pin policy, member naming, changelog, skills, spec links, tray menu, and string resource checks.
On Windows it also runs the shared changed-source formatting check. It uses `.ci-engine` and `origin/main` by default.
Compiler-dependent tooling runs in main qualification.

## Main admission and qualification state

After main has remained unchanged for five continuous minutes, its cheap coordinator submits one native admission.
Cumulative native identity uses the complete committed Git input tree, file modes, dependencies, project adapter and
exact engine/policy pins. It is not a truncated files API response or last-merge-only diff. A code merge followed by
prose still requires qualification. Excluded-only edits retain the previous actual success, failure, cancellation or
pending status. Failed unchanged inputs require an explicit fresh retry. Unknown paths are meaningful; unreadable inputs
fail closed. Renames inspect both paths and deletions count. There is no maximum-deferral override while merges
continue.

## Native qualification

The native workflow has a separate repository-plus-platform concurrency group that never cancels running jobs; it uses
GitHub's bounded `queue: max`, which is not an unlimited queue or a promise that jobs can never be cancelled by the
service. New pushes may cancel only obsolete cheap coordinators. A stale queued automatic candidate exits before
provisioning a compiler. Each admitted pipeline freezes one commit, input digest, engine and version. Both native x64
and native ARM64 execute:

1. Release with test targets/hooks enabled; matching source/dependency/toolchain/build evidence is retained.
2. Actual normal regression execution through the canonical test harness and an always-on Release failure probe.
3. A global AND gate verifies both architectures before either production Release job may begin.
4. Separate production-only Release outputs, clean-extraction native smoke and ZIP artifact retention.

These are separate test and production roles. They intentionally compile production code twice; neither a PR matrix nor
a second push matrix repeats the same role. Test receipts and production artifacts never share mutable cached object
outputs. Exact dependency binary cache keys include the engine, native architecture, manifests, locks, restore/toolchain
scripts, props/targets and adapter closure and remain the preferred lookup; a fallback may supply older package archives
within the same runner OS, host architecture and target platform. Cache reuse cannot waive a test gate.

Receipts bind repository, exact source/input identity, workflow run, architecture, role, count unit, positive
discovery/execution, active failure probe and artifact digests. Canonical per-case evidence remains authoritative where
the harness provides it; suite counts are explicitly suite counts, not invented native case counts.
Missing/zero/filtered execution, an unexpected skip, timeout, disabled failure checks or an identity mismatch cannot
qualify production. A focused pass is not Full repository or release qualification.

## Manual and extended qualification

Debug, ASan, paired benchmarks, repeated stress, and other extended obligations run through explicit manual
qualification. Their canonical warnings, native-host rules, budgets, evidence preservation and desktop leases remain
unchanged. There are no scheduled native builds.

## Dependency inputs

The pinned shared engine restores vcpkg's ABI-indexed package cache for normal and manual native qualification. Exact
engine/input keys are preferred; fallback lookup stays within the same runner OS, host architecture and target platform,
and the pinned vcpkg restore still selects each package by its computed ABI. A miss rebuilds the package. This supplies
dependency inputs only: product objects, SDK outputs and build/test receipts are not restored by this cache. Dependency
pins, native execution, failure detectors and production/publication gates remain required. The owning behavior is the
shared engine's Specs/CI.md.

## Evidence upload

Qualification uploads retain adapter evidence separately from workspace logs. Never mix an external sandbox root with
workspace paths in one artifact input; the Windows drive-root common ancestor can become drive-relative. This preserves
diagnostics after failure without moving test data or bypassing native acceptance.

## Publication

Publication is an explicit trusted-main action, defaulting to prepare-only. Select an original successful qualify.yml
run with complete matching receipts and retained ZIPs for both native architectures. Publication promotes those exact
bytes without building, restamping, signing afterwards or substituting an older green run for a later failure.
Missing/expired artifacts require a fresh explicit qualification. Existing conflicting tags, assets or winget
submissions are retained for review and never overwritten. Product releases publish ZIP assets only. Only the five
application products have hosted publication and winget support; the SDK producer, DxUi, keeps its SDK ZIPs as internal
artifacts and has no publication workflow. winget requires anonymous immutable release URLs, matching ZIP hashes, the
configured nested executable, an explicit product license and a working publication credential. Private visibility or
unavailable credentials are readiness gates, never permission to change visibility, billing, licensing or access.

## Security and dependency monitoring

Scheduled dependency, security and status automation remains enabled; CodeQL uses explicit C/C++ build mode none, which
does not invoke a native compiler. Compiler-free CodeQL does not analyze generated code as completely as a build-based
scan:
[GitHub build-mode contract](https://docs.github.com/en/code-security/how-tos/find-and-fix-code-vulnerabilities/manage-your-configuration/codeql-for-compiled-languages).

The organization's shared engine runs a weekly and explicit manual metadata observer across all six default branches. It
inventories the coordinated engine SHA, vcpkg baseline/tool/floors/overrides and custom dependency locks, and reports
available producer updates as advisories. It never restores or compiles native dependencies, edits pins or treats an
upstream main commit as qualified. Missing/private or undeployed repositories remain explicit incomplete coverage.
Built-in dependency review and security alerts retain their supported scopes; custom lock inventory is not a
native/transitive vulnerability scan. See the common
[dependency status contract](https://github.com/RedSalamanders/.github/blob/main/Specs/CI.md).

## Optional isolated native shadow execution

The generated manual `integration-execution.yml` caller runs one frozen candidate under a unique branch pointing at
trusted current main. Trusted operator admission checks exact candidate/controller/caller identity before requesting
read-only native x64/ARM64 test execution. It retains original attempt-bound inputs, receipts, profile bytes and
diagnostics. Shadow execution supplies no required merge check, local coverage delegation, production/package
authorization or main-result adoption. Those gates remain with the current contracts until their separate implementation
and hosted enforcement are qualified. Use the exact pinned shared engine's `Specs/Integration_Candidates.md` and
`Tools/Start-CandidateShadow.ps1`; no caller may run candidate code in a main cache/writer context or cancel another
execution.

## Emergency PR merge

An organization owner may explicitly bypass PR merge checks during a recorded emergency through the GitHub PR override
or gh pr merge --admin --match-head-commit FULL_SHA. Record the reason, blocked checks, exact reviewed head, rollback
and follow-up in the PR and merge commit. The default-branch ruleset uses OrganizationAdmin with pull_request bypass;
automation receives no bypass permission and direct/force pushes stay protected. Failed checks remain their actual
results, and normal main qualification still runs. Production ZIP/SDK and publication requirements remain unchanged.

Follow the common
[emergency merge runbook](https://github.com/RedSalamanders/.github/blob/main/Specs/EmergencyMerge.md), including the
reason file and exact-head CLI procedure. No emergency merge is an ordinary fallback after a failed merge attempt.

## Local commands

The engine implements some product commands once, and a product runs them from its pinned `.ci-engine` through a shim
that keeps the command's name and parameters, as the engine's
[ProjectCommands.md](https://github.com/RedSalamanders/.github/blob/main/Specs/ProjectCommands.md) specifies. A product
adopts a command by copying the template from its pinned engine, in one pull request that replaces its copy. The five
changelog shims are `Tools/Test-Changelog.ps1`, `Tools/Fold-Changelog.ps1`, `Tools/Submit-ChangelogFold.ps1`,
`Tools/Release-Changelog.ps1` and `Tools/Test-ChangelogWorkflow.ps1`. `Test-Changelog.ps1` is read-only and runs while
editing, with `-Base origin/main` in PrePush, and with `-Base` in the static phase of the compiler-free PR checks; main
pushes run no separate changelog comparison. `Fold-Changelog.ps1` folds fragments on the default branch after merge, and
`Submit-ChangelogFold.ps1` performs that fold in a temporary worktree and opens its pull request; hosted workflows never
fold. `Release-Changelog.ps1` is a separate release-only change after every fragment is folded on the base.
`Test-ChangelogWorkflow.ps1` runs the changelog fixtures in engine CI and in each product's tooling tests through its
shim.

## Hosted acceptance

Implementation closeout does not qualify a product. Actual hosted acceptance remains source-bound and is tracked
separately in the organization hosted-acceptance plan. Source changes, tests written, static checks, and the shared
engine's own behavior tests alone do not establish that all six native product pipelines passed.

## Project adapter

### Manifest and entrypoint

Markdown exclusions name owned prose locations or known guides. A global Markdown-extension exclusion is forbidden: new
implementation/test data and notice files remain native inputs unless explicitly reviewed as prose. Runtime include
exceptions still take precedence.

### Workflows

`benchmark.yml` manually collects native x64 Release paired AV evidence through `performance-paired.ps1`.
The workflow takes exact source commits and retains the study, build provenance, and every observation.
The performance contract owns the protocol and its review. Main qualification owns native regression and production.

### Static phase

None.

### Test build and regression

The adapter retains Full noninteractive regression, plugin/host/WARP/crash scopes, the AV resource fixture and
independent compiler tooling. Counts in normal-suites.json are selected/executed scope counts; individual logs remain
authoritative. The Release probe exercises ReportSuiteFailure directly, independently of the intentionally Debug-only
CRT report self-test.

Native qualification uploads canonical test evidence and workspace diagnostics as separate artifacts whenever their
roots differ. Each upload has one explicit root; an empty adapter output must never expand into the workspace. Preserve
the original sandbox evidence and early-failure workspace logs. A missing or invalid regression receipt still blocks
production and publication.

### Production and packaging

ProductionOnly excludes standalone Tests projects; package.ps1 -SkipBuild retains runtime/import closure, launcher smoke
and the optional symbols ZIP.

### Publication

winget targets RedXeLauncher.exe.

RedXe uses the shared `project-release.yml` caller for versioned releases from main or a protected maintenance line.
The pinned engine reads its release version base from `Common/Version.h`. The [packaging contract](Build_Packaging.md#project-release)
documents the operator choices and RedXe's package and installed-launcher requirements.

The winget adapter declares a bounded installed RedXe alias `--help` check (matching `.ci/project.json`
`winget.smokeTests`; Production Release packages omit `--self-test`). Native registry identity, exact target/version
and actual manifest-based cleanup must pass on both architectures before submission.

Application publication uses the organization WINGET_TOKEN under the owner's current public-repositories-except-DxUi
access policy. RedSalamander and RedXe repository overrides have been removed; all six repositories are public, and
private applications remain excluded until their separate public transition. The explicitly dispatched trusted-main
RedSalamander promote-publication-credential.yml action now verifies effective-token authentication and declared public
repository scope through read-only requests. It retains no secret value and makes no secret, repository or publication
write. Authentication does not establish native installation, exercised publication permission or upstream submission;
missing capability and failed native eligibility remain open acceptance gates.

### Dependencies and SDK role

Admitted matching-native main Release test/production builds ask the pinned shared engine for the exact distributed SDK
at the unchanged application pin. Build and production packaging receive the same independent descriptor;
compiler/profile/dependency/environment misses keep source fallback. Invalid data fails rather than becoming a hit.
Static, local default, manual qualification and Debug/ASan routes do not automatically prepare an SDK. Preparation and
cache hits supply dependency bytes only; both native test and production/package gates remain.

Qualified v2 descriptors retain the producer's original input key/manifest and native receipt. The reader compares
complete actual consumer tool/header/library bytes and the build passes its selected MSBuild and verified v2 contract to
the per-project and per-translation-unit admission guards. Packaging recognizes only the reviewed source, v1 and v2
recipes and reopens the exact SDK before staging notices. Controlled-origin local qualification does not prove live
hosted-origin acceptance; neither SDK recipe supplies a product test verdict.

DxUi provenance binds the selected build role. Test-enabled builds require RedXe.exe, AVControl.dll and
AVControlTests.exe; ProductionOnly requires the two shipping consumers and never demands an unbuilt test target.
Cross-role provenance cannot qualify tests or packaging. package.ps1 builds ProductionOnly by default and -SkipBuild
requires its source/pin/profile/module hashes. Clean-extraction smoke verifies the PE32+ plugin export allowlist,
Production `--help`, exit-`2` test-switch refusals, and a Weather WARP `--capture --probe=1` run.

The deployed engine admits only the three reviewed QualifiedAbiV2 producer attempts with successful x64 and ARM64
qualification. Eligible Release roles authenticate the original run/attempt, caller/controller, archive digest and
independent ABI reference before reuse. An SDK hit supplies dependency inputs; all product regression, detector,
production and extraction gates still run. Record actual recipe selection on each architecture: Source fallback does not
establish live SDK-hit acceptance. Local Debug/ASan remain Source.

### Manual diagnostics

None.

### Dated decisions

None.
