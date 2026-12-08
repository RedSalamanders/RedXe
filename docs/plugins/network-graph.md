# Network Graph

Plugin id: `builtin.network-graph`

## Screenshot

![Network Graph](../screenshots/network-graph.png)

## What it does

Draws a smoothly scrolling **logarithmic-scale** throughput trace combining all active physical network interfaces with separate curves for **download throughput (`RX`)** in ice blue and **upload throughput (`TX`)** in warm orange-amber over base-10 logarithmic decade vertical gridlines (`log1p(age / 6s)`), complete with color-matched header legend labels, bottom time labels (`5m`, `1m`, `10s`, `1s`, `now`), matching colored notched dart pointers in the right gutter for both `RX` and `TX` curves, knot-anchored non-dancing spline curves, combined KPI + `RX` / `TX` readout, automatic `×` close-button clearance when raised, and 1,024-sample host-scoped shared page-switch history retention across `Network Meter` and `Network Graph`. Because `yScale: "auto"` uses a **logarithmic vertical axis** (`1 KB/s` floor scaling dynamically across decades), both quiet background traffic (hundreds of Kbps) and multi-gigabit bursts remain clearly legible on the same chart. Double-click or double-tap raises the panel to half window height.

## Parameters

| Parameter | Type | Range / Values | Default | Meaning |
| --- | --- | --- | --- | --- |
| `timeWindowSeconds` | integer | 60–1800 | `300` | Total history span on the logarithmic time axis |
| `yScale` | string | `auto`, `linear`, `log` | `auto` | Vertical scale (`auto` uses logarithmic throughput scaling) |

```json
{ "plugin": "builtin.network-graph", "timeWindowSeconds": 300, "yScale": "auto" }
```
