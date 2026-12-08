# CPU Graph

Plugin id: `builtin.cpu-graph`

## Screenshot

![CPU Graph](../screenshots/cpu-graph.png)

## What it does

Draws a smoothly animated, sub-pixel scrolling time-series trace of **total CPU utilization** (mint, `Total`) and **kernel CPU utilization** (coral, `Kernel`) alongside color-matched header legend labels, logical processor count, current clock speed in GHz, and package thermal reading (`°C` from `thermal.sensor`, when available).

The horizontal axis uses a continuous logarithmic time scale anchored at *now* on the right (`log1p(age / 6s)`), rendered with base-10 logarithmic decade vertical gridlines (`1, 2..9`, `10, 20..90`, `100s...`), a subtle `1m` marker and bottom time labels (`5m`, `1m`, `10s`, `1s`, `now`), matching colored notched dart pointers in the right gutter for **every** plotted line, knot-anchored Fritsch-Carlson monotone cubic splines so historical peaks glide cleanly left without shape distortion or "dancing", and automatic `×` close-button clearance when raised. Up to 1,024 samples are retained in the module's host-scoped shared page-switch cache—fed live by both `CPU Graph` and `System` page meters (`CPU Meter`, `Thermal Meter`, `System Pulse`)—so swiping between `System` and `Telemetry` pages preserves continuous history with zero gap. Double-click or double-tap raises the panel to half window height.

## Parameters

| Parameter | Type | Range / Values | Default | Meaning |
| --- | --- | --- | --- | --- |
| `timeWindowSeconds` | integer | 60–1800 | `300` | Total history span on the logarithmic time axis |
| `yScale` | string | `auto`, `linear`, `log` | `auto` | Vertical scale (`auto` uses linear 0–100%) |

```json
{ "plugin": "builtin.cpu-graph", "timeWindowSeconds": 300, "yScale": "auto" }
```
