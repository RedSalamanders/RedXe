# CPU Power Graph

Plugin id: `builtin.cpu-power-graph`

## Screenshot

![CPU Power Graph](../screenshots/cpu-power-graph.png)

## What it does

Draws a smoothly scrolling logarithmic-time trace of **CPU package power in Watts** (amber gold, `Package` legend) from `SystemData`'s `cpu.power` dataset (using Windows Energy Meter Interface `EMI` with PDH `\Energy Meter(*)\Power` fallback), complete with base-10 logarithmic vertical gridlines (`log1p(age / 6s)`) and bottom time labels, a matching right-gutter notched dart pointer at the instantaneous level, knot-anchored stable spline rendering, automatic `×` close-button clearance when raised, and 1,024-sample page-switch history retention. When CPU energy counters are unavailable on a machine (for example in a VM without RAPL/EMI), it displays a muted `--` status without fabricating numbers. Double-click or double-tap raises the panel to half window height.

## Parameters

| Parameter | Type | Range / Values | Default | Meaning |
| --- | --- | --- | --- | --- |
| `timeWindowSeconds` | integer | 60–1800 | `300` | Total history span on the logarithmic time axis |
| `yScale` | string | `auto`, `linear`, `log` | `auto` | Vertical scale (`auto` uses linear auto-ranging Watts; `log` switches to logarithmic vertical scaling) |

```json
{ "plugin": "builtin.cpu-power-graph", "timeWindowSeconds": 300, "yScale": "auto" }
```
