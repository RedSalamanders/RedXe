# Memory Graph

Plugin id: `builtin.memory-graph`

## Screenshot

![Memory Graph](../screenshots/memory-graph.png)

## What it does

Draws a smoothly scrolling logarithmic-time trace of **physical RAM utilization** (violet, `RAM`) paired with **commit charge** (amber hairline, `Commit`) and color-matched header legend labels over base-10 logarithmic decade vertical gridlines (`log1p(age / 6s)`) with bottom time labels (`5m`, `1m`, `10s`, `1s`, `now`), matching colored notched dart pointers in the right gutter for both physical RAM and commit lines, knot-anchored non-dancing spline rendering, and automatic `×` close-button clearance when raised. Live used / total GB, usage percentage, available memory, and cached memory are read from `memory.summary`, and up to 1,024 samples persist in the module's host-scoped shared cache—populated continuously by `Memory Meter` / `System Pulse` on the `System` page as well as `Memory Graph`—across page switches. Double-click or double-tap raises the panel to half window height.

## Parameters

| Parameter | Type | Range / Values | Default | Meaning |
| --- | --- | --- | --- | --- |
| `timeWindowSeconds` | integer | 60–1800 | `300` | Total history span on the logarithmic time axis |
| `yScale` | string | `auto`, `linear`, `log` | `auto` | Vertical scale (`auto` uses linear 0–100%) |

```json
{ "plugin": "builtin.memory-graph", "timeWindowSeconds": 300, "yScale": "auto" }
```
