# Weather

Plugin id: `builtin.weather`

## Screenshot

![Weather](../screenshots/weather.png)

## What it does

Current conditions, today, wind, upcoming hours, and the next local days from public forecast sources (MET Norway, with alert feeds where applicable). A notice such as `Rain expected around HH:MM` appears when a wet hour is due within twelve hours. That notice is a yellow warning banner with a colored weather icon; official alerts use the same banner with a severity-colored warning mark.

Official alerts are shown for locations in Europe (MeteoAlarm), the United States (National Weather Service), Canada (Environment and Climate Change Canada) and Hong Kong (Hong Kong Observatory). The footer names the alert source while one of its alerts is on screen. Elsewhere the tile shows the forecast without official alerts. No account or API key is ever needed.

A non-empty `location` always wins. City names are looked up once; `lat,lon` is used directly. If lookup of a configured city fails, Weather does not fall back to the PC location.

An empty `location` lets Weather ask Windows for a location. The helper uses existing permissions and settings. Temporary failures get up to three attempts while the widget is active. If Windows cannot provide a location, enter a city in widget settings.

Weather uses the coordinates for forecasts while it looks up the city. It saves the city for later runs, or saves the coordinates after three unsuccessful city lookups. The tile fills its height: as many upcoming days as fit are listed, and on a larger tile the hourly strip and the day rows grow with the space. Hours or days that still do not fit are paged: a row of page dots sits at the bottom right, next to the source line; tap a dot, swipe, or scroll to see them (one wheel notch is one page, and the wheel stays with the tile while it shows page dots). While the hourly strip is paging, days that do not fit are counted as `+N` beside the dots. Double-click or double-tap raises the widget for a taller daily list.

## Parameters

Omitted keys take these defaults. Unknown keys reject the document. `location` is at most 128 characters.

| Parameter | Type | Values | Default | Meaning |
| --- | --- | --- | --- | --- |
| `locationMode` | string | `automatic`, `manual` | `automatic` | Kept for compatibility. A non-empty `location` is authoritative either way |
| `location` | string | city, or `lat,lon` | `""` | Empty allows Windows discovery; non-empty is the configured place |
| `temperatureUnit` | string | `celsius`, `fahrenheit` | `celsius` | Temperature display |
| `windUnit` | string | `kmh`, `mph` | `kmh` | Wind display |

```json
{
  "plugin": "builtin.weather",
  "locationMode": "manual",
  "location": "Lyon, France",
  "temperatureUnit": "celsius",
  "windUnit": "kmh"
}
```
