# Desk Clock

Plugin id: `builtin.desk-clock`

## Screenshot

![Desk Clock](../screenshots/desk-clock.png)

## What it does

Local 24-hour `HH:MM:SS` on six flip cards, plus a compact English date (`Mon 6 Sep`). Changed digits flip; a jump of more than two seconds snaps to now. Double-click or double-tap raises it to half the window.

Large tiles use higher-resolution digits and date text from the first frame.

## Parameters

Omitted keys take these defaults. Colors are `#RRGGBB`. Unknown keys reject the document. The tile background is the dashboard `backgroundColor`; to change it for this widget only, put `backgroundColor` on the widget object (see [usage](../usage.md#background-color)).

| Parameter | Type | Range | Default | Meaning |
| --- | --- | --- | --- | --- |
| `flipDurationMilliseconds` | integer | 250–800 | `420` | How long a digit flip lasts |
| `cardColor` | string | `#RRGGBB` | `#FF3B43` | Card faces |
| `digitColor` | string | `#RRGGBB` | `#FFFFFF` | Time digits |
| `dateColor` | string | `#RRGGBB` | `#D8D8D8` | Date line |

```json
{
  "plugin": "builtin.desk-clock",
  "flipDurationMilliseconds": 500,
  "cardColor": "#FF3B43"
}
```
