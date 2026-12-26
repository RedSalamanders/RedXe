# Weather widget

Status: current normative product contract
Last reviewed: 2026-10-11
Owner: `Plugins/Weather`, `Plugins/WeatherLocation`, and `Tests/WeatherTests`

The native ABI and host services are owned by `Plugins_API.md`. Resource requirements remain owned by
`../Core/Core_PerformanceAndResources.md`; settings storage and merging by `../Core/Core_Settings.md`.

## Location and persistence

- A non-empty `location` is authoritative regardless of the legacy `locationMode`. Parse finite, in-range `lat,lon`
  directly; otherwise search Nominatim once, percent-encoding UTF-8 and requesting address details for city/country.
  A failed configured-city lookup MUST NOT switch to the computer's location.
- Only an empty `location` permits Windows discovery. The network worker launches the sibling `WeatherLocation.exe`
  hidden with an explicit executable path and only its output pipe inherited. This helper alone uses C++/WinRT.
  Try these sources in order, stopping at the first usable result: normal `GetGeopositionAsync` (eight seconds),
  a new Geolocator with Windows coarse fallback enabled (four seconds), the most recent legacy `ILocation` latitude/
  longitude report, then `Geolocator.DefaultGeoposition` (the position manually saved in Windows). Catch errors per
  attempt, including activation failure, access denial, timeout and absent data, so later sources still run. Cancel
  an asynchronous acquisition that exceeds its attempt deadline before trying the next source.
  [Windows coarse fallback](https://learn.microsoft.com/en-us/uwp/api/windows.devices.geolocation.geolocator.allowfallbacktoconsentlesspositions)
  permits approximate location when precise app access is disabled; it still requires the system location switch.
- All discovered coordinates must be finite and in range. Observed fixes require finite, non-negative accuracy no
  worse than 50 km and a timestamp within five minutes in the past or one minute in the future (clock tolerance).
  Reject missing/stale/invalid fixes and try the next source. The manually saved Windows default has no observation
  timestamp or accuracy; validate its coordinates. Never request permission UI, alter Windows settings or enable a
  disabled service. The legacy report API is best-effort and must tolerate unavailability; it respects report access
  denial and registers no subscription. If every source fails, require an explicit city and persist nothing.
- Weather.dll and RedXe.exe MUST NOT link or activate WinRT geolocation or load LocationAPI. The helper exits after
  one result. The parent blocks on completion/cancellation with a 20-second timeout, terminating and joining only its
  owned helper when cancelled/timed out. No location thread, timer, or continuous subscription remains.
- Cache only coordinates/city/country per widget and reuse them on forecast refresh. Transient discovery failures
  such as a timeout or temporary provider unavailability permit at most three helper attempts in the widget lifetime,
  at existing visible network-work opportunities. Exhausted or definitive failures end discovery. Cancellation does
  not use an attempt. Never use a Windows country centroid as a city or infer a city from locale/timezone. Do not call
  an external IP-geolocation service.
- Once Windows returns a usable fix, forecast requests use those coordinates while reverse geocoding is pending.
  Keep the fix in memory and make up to three city lookups on normal forecast refreshes. Cancellation does not use
  an attempt. Persist `location` (city plus country when available, or coordinates after the city lookup budget is
  exhausted) and `locationMode: "manual"` through
  the optional host settings queue. The UI thread commits the copy; `CollectPersistentSettings` retains fallback for
  page teardown/exit. The plugin never writes settings files. Configured locations and units are never overwritten.
  Defaults remain empty/automatic, Celsius and km/h; machine-specific Paris belongs only in the user's settings.

## Providers and transport

- Every adapter is keyless. Forecast comes from MET Norway Locationforecast 2.0 `compact`, sun times from MET Norway
  Sunrise 3.0, and geocoding and reverse geocoding from Nominatim. No adapter that needs an account, token, or API
  key ships (Météo-France Vigilance, WeatherAPI.com, OpenWeather, Met Office DataHub, and the hosted Open-Meteo
  endpoint, whose free tier is non-commercial only, are out), and no IP-geolocation service is called.
- Official early warnings come from exactly one keyless document per refresh, routed by the reverse-geocoded
  ISO 3166-1 alpha-2 country (`WeatherAlertRegionFromCountry`, `WeatherBuildAlertUrl`, `WeatherParseAlerts`):

  | Region (countries) | Body | Document | Severity |
  | --- | --- | --- | --- |
  | Europe (EUMETNET members, including GB/UK, NO, CH, IS, TR, UA) | MeteoAlarm | `feeds.meteoalarm.org/api/v1/warnings/feeds-{cc}` (JSON, CC BY 4.0) | `awareness_level` colour or CAP `severity` |
  | United States, PR, GU, VI | National Weather Service | `api.weather.gov/alerts/active?point=lat,lon` (GeoJSON, User-Agent required) | CAP `severity`: Extreme/Severe red, Moderate orange, else yellow |
  | Canada | Environment and Climate Change Canada | MSC GeoMet WMS 1.3.0 `GetFeatureInfo` on the experimental `Current-Alerts` layer at the centre pixel of a 0.02° box, `INFO_FORMAT=application/json`, `FEATURE_COUNT=6` | `risk_colour_en` when present; else warning orange (tornado red), watch/advisory/statement yellow; `status_en: ended` and `display_status: hidden` skipped; lower-case names gain a capital |
  | Hong Kong | Hong Kong Observatory | Open Data `weather.php?dataType=warnsum&lang=en` (JSON object keyed by statement; `{}` when nothing is in force) | by code: black rain, No. 8–10, tsunami red; red rain, No. 3, landslip, northern NT flooding, red fire orange; else yellow; `actionCode: CANCEL` skipped; titles carry the tier (`Black Rainstorm Warning`, `Tropical Cyclone Signal No. 8`) |

  Every other country shows the forecast without alerts and stays `Ok`. Each parser resets the alert list, records
  the body in `WeatherSnapshot::alertProvider`, keeps at most eight bounded alerts, and maps into the closed
  yellow/orange/red set; an alert without a severity is dropped. FTP-only (Australia's BOM), directory-traversal
  (ECCC Datamart CAP), oversized rolling feeds (SAWS 298 KiB RSS), unstable or base64-laden documents (INMET), and
  sources needing a sub-national code the reverse geocode does not supply (JMA prefectures) are recorded as
  rejected in `Specs/Plans/Done/RFC_Plugins_WeatherProvidersAndRegionalAlerts.md`; a CAP/Atom XML reader ships only
  with a consumer that fits the one-document, 256 KiB model.
- One `RunNetworkWork` cycle on the host network lane (`Plugins_API.md`) performs geocoding if still needed, then
  forecast, then sunrise, then at most one alert document, in that order. The next run waits for the longest
  `Cache-Control: max-age` among those responses, clamped to 5–60 minutes with a 15-minute default. Inactive widgets
  are never queued.
- The plugin owns its HTTP client: `Weather.dll` links libcurl with Schannel and sends the user agent
  `RedXe/0.1.0 (XENEON EDGE dashboard weather; +https://api.met.no/doc/TermsOfService)`. It keeps a bounded cache of
  eight entries that revalidates with `If-None-Match` / `If-Modified-Since` and treats `304` as a cache hit. URLs are
  at most 2048 bytes, response bodies are 256 KiB heap buffers, and requests time out after 10 s (30 s maximum). A
  signaled cancel event returns promptly with `ERROR_CANCELLED`; the call never blocks inside curl after cancel.
- Cache bodies allocate only after a successful response, at exactly the retained payload size plus one terminator
  byte. Equal-sized replacements reuse storage. New entries, growth, shrinkage and eviction allocate before
  publishing body, URL, validators or expiry; allocation failure preserves the prior entry. The existing eight-slot,
  first-unused then slot-zero eviction policy remains. Empty bodies retain one byte, and maximum bodies retain
  256 KiB plus one byte. Cache-Control ages saturate at the existing 60-minute ceiling without integer overflow;
  the five-minute minimum and 15-minute default remain.
- Every Weather widget holds a cache-client lease until its final strong reference is released. Hiding a widget
  retains its lease; releasing one of several widgets preserves shared entries. In-flight network callbacks retain
  their widget through the host's existing cancellation/drain lifetime. The last widget releases every cached body
  and metadata entry without a worker, timer or per-widget lease field. Module shutdown also clears the cache.
- Internal storage is SI (°C, m/s, mm, FILETIME); °F, km/h, and mph exist only in display strings. Strings are
  bounded UTF-16 copies: 24 hourly entries, nine daily entries, eight alerts with title, severity, start, expiry,
  description, instructions, and issuing authority.

## Forecast and composition

- Keep 24 genuine one-hour entries and nine daily entries. A six-hour period MUST NOT masquerade as hourly data.
  Missing precipitation amounts differ from zero. Amounts are mm over the following period, not probabilities or
  exact onset times. [MET ForecastJSON](https://api.met.no/doc/ForecastJSON) defines these period semantics.
- Group days and format clocks using the computer's local civil date/time, including across UTC midnight. Apply
  the time-zone and daylight-saving rules for each forecast timestamp, independently of the current season.
  All twelve months have exact civil-hour/day-label round-trip regression coverage in the active system zone.
  Because that zone may observe no daylight saving (hosted runners use UTC), the same production conversion is
  also checked in two fixed zones with opposite seasons, W. Europe and AUS Eastern, through the test-only
  `RedXeWeatherSetTestTimeZone` export: winter and summer clocks, both minutes of each 2026 transition, and a
  local day that differs from the UTC day. Production always converts with the active zone.
  The first
  day's min/max covers available samples. Show that range once in Today; daily rows start with a future local day.
- The location owns its line. The header shows large light-gray temperature, an outline condition icon centered in
  the remaining space between that temperature and optional sunrise/sunset, and sunrise/sunset only when all fit. The
  current-condition icon is a sharp ~80 px mark from a 96 px atlas cell, not stretched across the leftover band.
  Today and wind follow. Measured columns stay within the tile; long labels end in an ellipsis without cutting glyphs.
  Tiny tiles prioritize temperature/condition.
- Upcoming hours use available width for up to 12 chronological columns of at least 76 px: time/Now, condition,
  temperature, and supplied positive precipitation. Only unexpired intervals starting within 24 hours qualify. Add
  the strip when at least 210 px width and 132 px height remain. Future-day rows then take every complete row that
  fits, up to all eligible days. Hours or days that do not fit are paged, using the fitted column count as the hour
  page size and the fitted row count as the day page size (days page only while the hour strip is on one page).
  The footer carries the shared page control (`Common/PageIndicator.h`, DxUi::PageIndicator metrics) right-aligned
  in the attribution row, one dot per page; a tap on a dot goes to that page, and one-finger swipe or wheel pages
  too. Days that no page reaches (the hour strip is paging, or no day row fits) keep a `+N` count left of the dots,
  and the attribution takes the width that remains. Wheel down pages forward one page per whole detent
  (`RedXeWheelDetent`); with more than one page the widget keeps every vertical wheel sample, including at its
  first and last page, so the dashboard never changes page under it, while a single page and every horizontal
  sample return `S_FALSE` so the host can change dashboard pages. The widget exposes `IRedXeInteractiveWidget` for
  that paging and returns `S_FALSE` on Down so raise still works.
- Height left after the notices, the hour strip and the day rows MUST NOT stay empty above the attribution: notices
  grow to their 64 px maximum first, then the hour body (time, icon, temperature, amount) scales up uniformly to at
  most 1.5x and never beyond its column width divided by 76 px so every temperature stays complete, then the day rows
  scale their height, text and icon the same way to at most 1.5x. Base sizes are the floor; nothing shrinks below
  them. Reserve attribution space and omit unavailable/non-fitting content without shrinking body type below its
  floor. A notice or alert title that does not fit one line wraps once at a word boundary (when two lines of at
  least 18 px fit the banner) before the tail is ellipsized.
- A separate notice selects the earliest unexpired wet hourly interval starting within 12 hours. Preserve snow,
  sleet and thunder names. Use `Rain expected around HH:MM` or `Snow forecast this hour`, never precise nowcasting.
  Explicit zero amount suppresses a wet symbol; missing amounts may use the symbol. Stale snapshots/expired periods
  must not produce upcoming notices. Official authority alerts remain separate from forecast notices. Each notice or
  alert that fits paints a tinted banner with a solid leading edge and a leading colored icon badge (severity mark for
  authority alerts, wet-condition glyph on a yellow warning badge for forecast notices). The banner uses at least 56 px
  and grows up to 64 px when leftover height cannot fit another complete future-day row.
- Retain Weather Icons and light Segoe UI. Fit complete measured glyph ink inside atlas cells with filtering padding,
  including oversized icons and accents; reject clipped glyphs. Measurement includes overhang and rendering uses
  cached cropped rectangles. Clear reused atlas cells. Render creates no fonts, textures, heap allocations or I/O.
  The shared one-MiB CPU atlas is acquired with the first GPU user and freed at the last GPU release, including
  device loss; cold widget construction and failed initial construction retain no CPU atlas allocation. A remaining
  user keeps it. Repeated creation for the same device keeps one lease per widget. A device replacement builds a
  complete GPU set before publishing and preserves the existing atlas, and cannot replace a sibling's device.
- Network delivery updates only the latest bounded CPU snapshot. The optional `IRedXePreparedGpuWidget::Prepare`
  freezes the paint snapshot on the UI thread before tile/raised drawing; a later delivery is used by the next
  preparation. One extra 9,904-byte paint snapshot per widget plus bounded revision/phase bookkeeping is accepted
  for complete forecast/alert data and coherent drawing, without a thread, timer or Render-side copy/lock.
  New label glyphs rasterize and upload only in Prepare, using one temporary font session across its strings.
  All font owners release before drawing, including failure. Changed 48×48 cells upload 2,304 bytes each at their
  stored atlas coordinates; the reserved 96 px icons and hero twins remain unchanged. Dynamic label capacity
  recycles complete 48 px rows above the reserved twins; reaching that boundary MUST NOT stop caching subsequent
  labels or overwrite the 96 px reserve. Successful slot reuse advances the shared eviction epoch. On its next
  Prepare, a sibling with an older epoch checks the glyphs required by its snapshot again. The CPU/GPU atlas remains
  one MiB each. Clean preparation returns `S_FALSE` without allocation, rasterization or upload.
  Failed preparation suppresses drawing and input and MUST
  NOT automatically retry unchanged data/extents; a new snapshot, changed extent or device recreation permits
  recovery. Network cadence, stale attribution and cancellation retain their existing behavior.
- Text rasterizes once into 48 px cells. Condition icons and the header temperature glyphs (digits, sign, degree,
  `C`, `F`) also own a 96 px twin cell in the atlas's reserved bottom rows; drawing switches to the twin above ~1.1x
  the small cell so the hero temperature is as sharp as the icon beside it. A text twin is an exact 2x raster that
  reuses the small cell's normalized advance and ink, so measurement never depends on which cell draws; a twin whose
  ink does not fit that rectangle is skipped rather than clipped. WeatherTests verify every hero glyph links its twin
  and every catalogued Weather Icons code point owns both cells, so no icon (including the alert badge's
  `wi-storm-warning` mark) falls back to text.

## Status and color

- The widget reports `Initializing` until its first usable snapshot, `Ok` after a complete refresh, and `Degraded`
  when a refresh fails after a snapshot was drawn: the last snapshot stays on screen with the attribution
  `MET Norway  |  Cached forecast`, and the next successful run clears it. `Unavailable` is reported only while
  nothing has ever been drawn (no coordinates, failed city lookup, or failed first forecast); it hands the tile to
  the host placeholder per `Plugins_API.md`.
- Type stays light gray: hero temperature, location, ranges, wind, and forecast labels never take condition color.
  Condition color tints only Weather Icons strokes and precipitation cues, by intent: clear `#E8C36A`, partly cloudy
  `#C8C4B8`, cloudy `#A8B0B8`, rain and sleet `#5AA0D4`, snow `#D0E4F0`, thunder `#F0A030`, fog and wind `#8A949C`.
  Alert severity paints the banner, its leading edge, and the warning mark: yellow `#E0C040`, orange `#F07A20`,
  red `#E03838`; a wet-hour notice uses the yellow badge. The footer attribution is drawn at Standard density and
  above and composes `MET Norway`, then `  |  ` plus the alert body while its alerts are on screen (`MeteoAlarm`,
  `NWS`, `Environment Canada`, `Hong Kong Observatory`), then `  |  Cached forecast` when stale; it is ASCII, so the
  static atlas already holds its glyphs. Alert banners carry the alert title, and the issuing authority is retained
  in the snapshot.

## Validation

WeatherTests MUST cover amount/symbol/missing/zero semantics, snow/sleet, expired/stale notices, the 12-hour horizon,
six-hour exclusion, local-day grouping, JSON escaping, coordinate fallback, and bounded serialization. Offline tests
must exercise configured-city precedence, empty-manual discovery, cached refresh, queued UI save/collect fallback,
failed discovery without relaunch, helper cancellation/timeout/isolation, and persisted-city reuse in a new widget.
Cover each fallback source succeeding, short-circuit ordering, access/timeout/API-unavailable errors, partial failed
outputs, absent/default positions, invalid coordinates, negative/missing/excessive accuracy, stale/future timestamps,
and inclusive freshness/accuracy bounds. Use deterministic helper processes for fallback-to-persistence integration.
Every automated run is offline: fixtures answer through the test response hook, never curl, and live MET Norway,
Nominatim, MeteoAlarm, NWS, ECCC GeoMet, or HKO calls are manual-only and MUST NOT be a CI pass condition.
The lower offline transport fixture MUST exercise the production cache lookup/store/revalidation path, without
initializing or performing curl requests. Cover exact/overlong/embedded-NUL URL bounds, record and borrowed-payload
bounds, empty/small/maximum bodies, fresh same-URL reuse, expiry clamps/overflow, validators and 304 restoration,
new/grow/shrink/eviction allocation failure preserving prior state, equal-size allocation reuse, eight-slot capacity,
transport/status/cancellation failures without cache poisoning, legacy-hook bypass and two real widgets' hidden,
surviving and final strong-reference leases. Test transport/clock/fault mutations and direct GET probes require
`REDXE_AUTOMATED_HOST=1`; the read-only 16-byte cache diagnostic reports actual retained body bytes including
terminators. Controls change only with no network callback active; borrowed payloads remain valid until consumed.
WeatherTests MUST cover country routing for every region and an unrouted country, each alert parser with trimmed
live fixtures (severity tiers, skipped cancelled/ended/hidden entries, empty and non-JSON documents, recorded
body), the one-URL-per-region builder (lower-cased MeteoAlarm country, NWS point, GeoMet bounding box and feature
count, HKO constant, `S_FALSE` without a provider, insufficient buffer), and the footer attribution with and
without alerts. WeatherTests MUST fail if
`Weather.dll` loads `Windows.Devices.Geolocation.dll` or `locationapi.dll`, and MUST prove a cancelled
`WeatherHttpGet` on a 192 KiB stack returns `ERROR_CANCELLED`. They MUST prove a failed refresh after a drawn
snapshot reports `Degraded` and keeps the temperature, while a widget that never drew reports `Unavailable`.
HostPluginTests MUST prove the network lane: offline activation never calls `RunNetworkWork` and starts no thread,
deactivation cancels and drains an in-flight call, and disabling access joins the worker.
WARP must render production tiny/compact/narrow/portrait (510x703)/standard/raised layouts, Fahrenheit, long accented
names, and a standard layout with an authority alert banner. The narrow (280x500) layout MUST report more than one
page and a drawn page-control layout through the test diagnostics, and a Down/Up on its second dot MUST page it
forward (`S_FALSE` on Down, `S_OK` on Up) and a tap on the first dot back, each visible in the next render's
diagnostics. Readback must contain lit pixels and submitted quads must
fit the tile. Debug steady renders allocate nothing. Save PNG previews under `.build/` for inspection. Run Debug
and Release x64 `test.ps1 -Full -Rebuild`, an ARM64 build, formatting and skill validation before closeout.
Preparation tests MUST use real worker delivery, prove late tile/raised snapshot stability, count one/two dirty
cells and one font session across changed strings, and prove zero owners after preparation and injected failure.
Cover clean/no-retry suppression, input suppression, extent/new-snapshot recovery, device loss/re-acquisition and
hidden preparation. All eight established layout PNG references MUST remain identical for an internal-only
preparation change; new intended visual behavior requires its own reviewed reference and contract.
After more distinct labels than atlas capacity, a new accent MUST still upload one 48 px cell and draw the same
pixels as a fresh device rebuild. Reserved hero/icon counts and all eight established layout PNGs stay unchanged.
