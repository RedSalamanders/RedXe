# Process Monitor

Plugin id: `builtin.process-monitor`

## Screenshot

![Process Monitor](../screenshots/process-monitor.png)

## What it does

Displays all running processes in a legible multi-column list using **dynamic width-adaptive columns** (`1..6` columns in `auto` mode, e.g. 3 columns on the `Telemetry` right pane and up to 6 when raised full-screen) and overflow pagination across remaining processes via bottom page dots, mouse wheel, or horizontal swipe.

- **Interactive `[CPU]` / `[MEM]` sort toggle**: compact header pills positioned immediately after the `"Process Monitor"` title switch active sort order immediately between CPU utilization and working set memory without editing settings, preserving the selected sort across page switches while keeping the right-aligned summary clear of the raised overlay `×` button.
- **Parent-child grouping (`groupingMode`)**:
  - `appTree` *(default)*: groups processes with their descendants, stopping at Windows OS/shell host barriers (`System`, `smss.exe`, `csrss.exe`, `wininit.exe`, `services.exe`, `svchost.exe`, `winlogon.exe`, `explorer.exe`, `sihost.exe`) so apps such as `Code.exe` or `MSBuild.exe` aggregate cleanly with their child processes.
  - `strictTree`: follows full `parentProcessId` ancestry without barrier stops.
  - `flat`: lists every process individually without grouping.
  - `byName`: combines all instances sharing the same executable name into one expandable group.
- **Aggregated indicators**: each collapsed group shows the summed CPU % and total working set memory of the parent plus all descendants.
- **Click-to-expand**: clicking or tapping an expandable group row (`▸`) expands its children (`▾`) indented beneath it.
- **Viewport-scoped appear & exit highlights**: newly launched processes flash green and exited processes fade red in their sorted rank **only when inside the active visible viewport**, keeping off-screen churn quiet with zero wasted fade frames.
- **Subtle child counter & trend**: grouped processes show `·<count>` alongside the name with a subtle mint `▲` or coral `▼` indicator that fades back to neutral as children spawn or exit.
- **Page-switch display restoration**: caches up to 128 display rows, 1,024 live baseline keys, expanded groups, active sort, and page index within the module's capped telemetry cache so returning to a page restores the list immediately. You can collapse and re-expand saved children before the next process update.

Single-click/tap on a group toggles expansion; double-click/double-tap on non-row chrome raises Process Monitor to full window width/height.

## Parameters

| Parameter | Type | Range / Values | Default | Meaning |
| --- | --- | --- | --- | --- |
| `groupingMode` | string | `appTree`, `strictTree`, `flat`, `byName` | `appTree` | How processes group with children or siblings |
| `hideIdle` | boolean | | `true` | Exclude PID 0 (`System Idle Process`) |
| `highlightDurationMs` | integer | 300–5000 | `1400` | Blend duration for green/red lifecycle fades and `▲`/`▼` indicators |
| `sortBy` | string | `cpu`, `memory` | `cpu` | Initial sort order (switchable live via header `CPU` / `MEM` buttons) |
| `columnMode` | string | `auto`, `1`, `2` | `auto` | Dynamically fit `1..6` columns from available width (`auto`), or force `1` or `2` |

```json
{ "plugin": "builtin.process-monitor", "groupingMode": "appTree", "sortBy": "cpu", "columnMode": "auto" }
```
