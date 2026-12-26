# Logicon service and monitor

Status: current normative product contract
Last reviewed: 2026-10-11
Owner: `Plugins/Logicon`, `Tests/LogiconTests`, the `services` root of `../Core/Core_Settings.md`

The service ABI, device lane, and developer-only widget class are owned by [`Plugins_API.md`](Plugins_API.md); the
binding shape, the action catalog, publication, and the host action ring by
[`Plugins_Actions.md`](Plugins_Actions.md). Resource bounds remain owned by
[`../Core/Core_PerformanceAndResources.md`](../Core/Core_PerformanceAndResources.md); settings storage and merging
by [`../Core/Core_Settings.md`](../Core/Core_Settings.md).

## What Logicon does

`builtin.logicon` is a headless service that drives the Logitech MX Creative Console **keypad** (USB, VID `0x046D`,
PID `0xC354`): it paints the nine LCD key faces, sets panel brightness, reads the nine keys and the two page buttons,
and turns presses into named actions ([`Plugins_Actions.md`](Plugins_Actions.md)). It also drives the MX Creative
**Dialpad** (Bluetooth LE, PID `0xBC00`): its bound buttons through HID++ diversion and its dial and roller through
Raw Input, each turned into one action per detent. The service publishes the `logicon` action namespace (key pages
and brightness) and executes it on its own lane. Release builds run it without any
tile. Debug builds also ship `builtin.logicon-monitor`, the developer tile that shows and drives the same service.

## Settings (service object)

| Member | Default | Contract |
| --- | --- | --- |
| `brightness` | `70` | Integer 1–100 sent through HID++ `0x8040` at connect and whenever it changes. 0 is never sent (it resets the device). |
| `restoreLogoOnExit` | `true` | On stop or removal the service restores the page buttons' original reporting flags; when true it also sends the feature-report reset so the panel shows the Logi splash. |
| `pageButtons` | `keyPages` | `keyPages`: the physical `<`/`>` buttons cycle Logicon key pages. `dashboardPages`: they request `page.previous`/`page.next`. |
| `keys` | `[]` | Flat array of at most 36 bindings. |
| `dialpad` | `{"turns":[],"buttons":[]}` | Closed object. `turns` is an array of at most four closed objects with required `control` (`dial` or `roller`) and `direction` (`cw` / `ccw` for the dial, `up` / `down` for the roller; a mismatch rejects the document) plus the binding core `action`/`target`; two entries for one `(control, direction)` reject the document, and a direction without an entry does nothing. `buttons` is an array of at most four closed objects with a required `button` 0–3 (Back, Forward, Button 6, Button 7) plus `action`/`target` only (no face, label, icon, or color). Two entries for one button reject the document. |

Each binding is a closed object: `page` 0–3 (default 0), required `slot` 0–8 (reading order, top-left first),
`action`, `target` (≤ 512 bytes), `label` (≤ 16 code points, one ellipsized line), `icon` (≤ 260 bytes), `color`
(`#RRGGBB` background), and `face`. Two bindings for the same `(page, slot)` reject the document. The key-page count is
the highest bound `page` plus one; runtime key-page selection is never persisted.

`action` is `none` or any action name (`Plugins_Actions.md`): a default namespace (`page.*`, `widget.*`, `redxe.*`,
`system.*`, `keys.*`, `mouse.*`) or a registered published one (`logicon.*`, `zoom.*`); `target` is that action's
argument (at most 512 bytes). The document parser rejects a name outside the grammar, an unregistered namespace, or an
unknown default verb. The service validates every binding through `IRedXeHost::ValidateAction` at create, `Start`, and
`ApplySettings` and keeps the result, so a target that does not satisfy its action, an unknown published verb, or an
unavailable publisher is accepted, drawn as a red `!` face, and never dispatched. Control dispatch is press-only and
never sends a release, so `keys.down` and `mouse.down` are invalid on every key, dialpad button, and turn: a document
that binds them MUST load (`v1.0.102` accepted them), and the service MUST mark each such binding invalid without
calling `ValidateAction` and MUST NOT dispatch it. Each validation logs one Warning `binding-invalid` per such binding,
naming the control (`keys[] page 0 slot 4`, `dialpad.buttons[] button 1`, `dialpad.turns[] dial cw`) followed by
`Logicon::kHeldInputReason`, which points to `keys.press` or `mouse.click`. Valid bindings are dispatched from
the lane through `IRedXeHost::RequestAction`, except the service's own namespace, which runs on the lane without a
host round trip. The service injects no input itself: `keys.media` and every other injecting action are host-native
and are counted, not performed, while device access is disabled (`--self-test`, host tests).

Published namespace `logicon` (`RedXeGetActionContract` for `builtin.logicon`, sibling `IRedXeActionPack` on the
service object, every action `Deferred`): `logicon.keyPage.next` and `logicon.keyPage.previous` (no target),
`logicon.keyPage.goto` (integer 0–3), and `logicon.brightness` (delta 1–100: `n`, `+n`, or `-n`, applied within 1–100
until the next settings apply). `Execute` copies the request into one of four pending slots, wakes the lane, and
returns `S_FALSE`; a full set returns `ERROR_BUSY`.

Faces: `none` draws the `icon` (a Segoe Fluent Icons glyph name such as `ChevronRight`, `Home`, `Play`, `Mute`, or
`png:<absolute path>` decoded through WIC and fitted to 72 px) above the `label`; an unknown glyph name draws the
`Help` glyph. `clock` draws the local `HH:MM` and refreshes on the minute only while a clock face is on the current
key page. `pageIndicator` draws `n/N` for the dashboard page and uses the page name as its label when the binding has
none. `cpu`, `memory`, and `gpu` draw a rounded percentage (`37%`, or `--` while unknown) with `CPU`, `MEM`, or
`GPU` as the label when the binding has none: `cpu.summary/totalPercent`, `memory.summary` used over total physical
bytes, and `gpu.adapter/utilizationPercent` of the first discrete hardware adapter (else any hardware adapter, else
the first row) from `builtin.system-data`. Bindings whose target names the currently raised widget, or `page.goto`
whose target is the current page, draw an accent ring. A blank slot shows the dashboard background. Icons and labels
are near-white on the binding `color` or the dashboard background.

Dialpad: one detent of the dial or the roller (120 raw units; a remainder carries to the next packet) runs the
`turns` binding of that control and direction once per detent, exactly like a key press. A bound button runs its
binding exactly like a key on press; an entry with no
`action` only silences the button. Only bound buttons are diverted; an unbound button keeps its native mouse or
keyboard meaning. The dial and the roller are not diverted: the desktop still receives them as wheels.

## Device protocol (keypad)

Verified against the reference implementations named in the active plan. Byte offsets count the report id.

- Collections: every present HID collection of `046D:C354` on usage page `0xFF43` is opened non-exclusively with
  overlapped I/O. Output reports route by report id to the collection whose descriptor lists that id, else to the
  collection with the widest output report; every write is padded to that collection's `OutputReportByteLength`.
- Requests: output and feature reports of one collection share its single overlapped request slot, with a 1 s
  timeout (or the stop event) followed by `CancelIoEx` and a 100 ms drain. A canceled request the driver has not
  finished by then MUST keep the slot and MUST NOT mark the collection disconnected: later requests return
  `ERROR_BUSY` until it finishes and then reuse the slot. Every open collection holds one of eight I/O blocks per
  process (four collections each for the keypad and the dialpad), reserved before the open and returned only by a
  close that finds the block's read and request finished. Closing a collection whose request or read is still
  unfinished retires its I/O block (handle, events, buffers) until process exit with its reservation, so open and
  retired blocks together never exceed eight. An open that finds all eight held fails with
  `ERROR_TOO_MANY_OPEN_FILES`, logged as `connect-failed` (`dialpad-connect-failed` for the dialpad).
- HID++ 2.0 long report `0x11` (20 bytes): `[11][FF][feature index][function << 4 | 0x0B][params…]`. An error reply
  is `[11][FF][FF][feature][function|swid][code]`. Commands are serialized with a 1 s response timeout; unrelated
  input arriving while a command waits is still dispatched.
- Connect resolves feature indexes through root `getFeature`: `0x19A1` (contextual display, required), `0x1B04`
  (reprogrammable controls, required), `0x8040` (brightness, optional). Observed indexes `0x02`, `0x0B`, `0x0F` are
  test vectors only. Connect reads the page buttons' (`0x01A1`, `0x01A2`) reporting through `0x1B04` function 2,
  stores it, and diverts them with flags `| 0x03` through function 3; stop or disconnect restores the stored flags.
- Input: LCD keys arrive on `0x13` as `[13][FF][display feature][00][?][01][pressed key ids 1–9…][0]`; the mask of
  held keys replaces the previous one. Page buttons arrive on `0x11` as `[11][FF][reprog feature][00][cid][cid]…`
  (u16 big-endian, up to four). A press edge is a bit newly set relative to the previous report, accumulated per
  report so a tap whose press and release are drained together still dispatches once. Acks (software id `0x0B`) are
  never events.
- Panel: 480×480; key `slot` `s` is the 118×118 rectangle at `(23 + (s % 3)·158, 6 + (s / 3)·158)`; the 434×434
  rectangle at `(23, 6)` covers all nine keys and the gaps.
- Image stream: JPEG (baseline, quality 80, 4:4:4) through `0x14` reports of 4095 bytes. First report:
  `[14][FF][display feature][2B][seq][01 display][defer][01 image][00 JPEG][x u16][y u16][w u16][h u16][len u24]`
  then data from byte 20; continuations repeat bytes 0–3, carry the sequence byte, and continue data at byte 5. The
  sequence byte is `0x20 | (1-based index & 0x0F)` with `0x80` on the first and `0x40` on the last report. Faces are
  cached by a signature over their inputs; a change touching three or more slots (or a reconnect) writes the 434×434
  composite once, otherwise each changed tile is written with `defer` set until the last. After a batch the lane
  pauses 10 ms before the next write, as the references do. Brightness is `0x8040` function 2 with a big-endian u16.
- Splash reset: feature report `0x03` `[03][02][00…]` (32 bytes) on the collection that carries it, sent as an
  overlapped `IOCTL_HID_SET_FEATURE` request (never the unbounded `HidD_SetFeature`).
- Restore (at stop, and before a dialpad re-divert) sends the stored flags, then the splash reset. It MUST stop at
  the first command the device does not answer (timeout, cancel, or device gone; an error reply is an answer) and
  skip the splash reset, so an unresponsive device costs one command timeout and the lane drains inside the host's
  3 s.
- Hotplug: `CM_Register_Notification` on `GUID_DEVINTERFACE_HID` counts the change and signals the lane's wake
  event; the lane re-enumerates whatever is not open only for wakes that carry a change (settings and host-state
  wakes do not enumerate). A device-gone error (`ERROR_DEVICE_NOT_CONNECTED` and friends) on read or write detaches
  and waits for the next arrival. A failed open or connect retries after 1, 2, 4, and 8 s counted from the end of
  the failed attempt, then only on arrival.

## Device protocol (dialpad)

Captured on 2026-09-17 from a dialpad paired over Bluetooth LE (firmware `REV 0016`); a Bolt-receiver pairing (a
receiver child with a HID++ device index other than `0xFF`) is not driven.

- Collections: `046D:BC00` exposes a mouse collection (`Col01`, usage page `0x01` usage `0x02`, one 8-byte input
  report id `0x02`) that Windows opens exclusively, and one vendor collection (`Col02`, page `0xFF43` usage `0x0202`,
  20-byte `0x11` in and out). Only the vendor collection is opened; the same framing, command timeout, and tracing as
  the keypad apply.
- Feature set: 29 features; `0x1B04` at `0x0A` (v6) and `0x4610` at `0x0D` (v1, undocumented; its functions answer
  `02` / `28 00 1F 00` / zeros, and a `setMode`-style write of `0x29` is rejected). The root answers index 0 for
  `0x19A1`, `0x8040`, `0x2121`, `0x2150`, and `0x2110`. Connect resolves `0x1B04` only, and only when a button is
  bound: with no bound button it sends no HID++ command.
- Buttons: the four `0x1B04` controls are `0x0053` (Back), `0x0056` (Forward), `0x0059` ("Button 6"), `0x005A`
  ("Left Scroll As Button 7"), all flags `0x31`, group 1. Connect stores the reporting of every button the settings
  bind and diverts those with `| 0x03`; they then arrive as `[11][FF][0A][00][cid][cid]…` and are folded into a
  four-bit dial-button mask with the same press-edge rule as the page buttons. Stop or disconnect restores the
  stored flags when the device is reachable. Partial diversion rolls back each attempted reporting write, including
  a write whose acknowledgement was lost. A settings apply that binds a different set restores and reconnects at once.
- Dial and roller: no HID++ event arrives for either while turning them (75 s capture with every control diverted),
  so they are read as the mouse collection's wheels through Raw Input. While the dialpad is present (the last
  discovery enumerated its vendor collection) and at least one `turns` binding has a valid action, the lane creates
  one hidden top-level window (class `RedXe.Logicon.RawInput`) on the lane thread and registers
  `usage page 1 / usage 2` with `RIDEV_INPUTSINK` if no process user already owns that registration. The sink MUST
  NOT depend on the HID++ session: a failed or retried button connect, or a re-divert after a settings apply, leaves
  it running. The lane waits with `MsgWaitForMultipleObjectsEx`, message-aware only while the sink is registered;
  it dispatches at most 256 messages per drain and returns to the wait, without a lane turn, when the drained
  packets came only from other mice. It folds every `RIM_TYPEMOUSE` packet whose device name carries
  `VID&02046d_PID&bc00` (Bluetooth) or `VID_046D&PID_BC00` (USB) — matched case-insensitively and cached per
  `hDevice`, forgotten on every hotplug change. `RI_MOUSE_HWHEEL` is taken as the dial and `RI_MOUSE_WHEEL` as the
  roller, each summed in raw HID units (120 per detent on a classic wheel) with an event count; the monitor prints
  the raw source next to each so a wrong assignment is visible. Raw mouse buttons and X/Y motion are counted for
  diagnostics only. Physical disconnect clears presence immediately. When discovery no longer finds the dialpad,
  no valid turn is bound any more, or the lane stops,
  the sink is unregistered, the lane thread's queue is drained while the window still exists (until it is empty, at
  most 16,384 messages, so every queued `WM_INPUT` reaches the window procedure and `DefWindowProc`), the window is
  then destroyed, and the wheel state cleared; a later process owner is never unregistered. `WM_NCDESTROY` detaches
  the listener and removes its registration. Cross-thread shutdown detaches dispatch before asking the window thread
  to destroy the HWND. Raw Input does not
  divert: the desktop still receives the wheel (`0x4610`, the only candidate for diverting it, stays undecoded by
  decision).
- The dialpad never blocks the keypad: discovery, backoff, and disconnects are tracked per device, and either may be
  present alone.
- Logi Options+ coexistence: the lane never terminates another process or claims exclusive access. When
  `logioptionsplus_agent.exe`, `logioptionsplus.exe`, or `logipluginservice.exe` is running at connect, the service
  logs `service-degraded` once and the monitor shows the warning; the documented remedy is to quit Options+ or remove
  the keypad from its profile.

## Host integration

- The lane leaves the devices as found when it returns: the page buttons' and bound dialpad buttons' reporting flags,
  and with `restoreLogoOnExit` the splash reset. Every RedXe exit stops the service, a session end included: Windows
  ends the process once `WM_ENDSESSION` returns, so the host stops its services inside that message
  (`../UI/UI_Windowing.md` "Window and rendering lifecycle") and a sign-out, restart, or shutdown restores
  the devices within the lane's drain budget (`kRedXeDeviceWorkerDrainMilliseconds`), cut to what is left of the
  session-end deadline when the steps before it took longer. A crash or a forced kill does not: the buttons stay
  diverted until the device is reconnected or RedXe runs and exits again.
- The lane requests faces only while a keypad is connected or a monitor tile is attached; without either it keeps no
  surfaces. Host state (`IRedXeService::OnHostState`) drives the `pageIndicator` and accent faces and arrives on
  every page, raise, visibility, or settings change.
- System faces: while the settings bind at least one `cpu`, `memory`, or `gpu` face the service holds one
  `IRedXeDataProvider` for `builtin.system-data` with three subscriptions (`cpu.summary`, `memory.summary`,
  `gpu.adapter`, 1000 ms) created and activated on the UI thread in `Start` or `ApplySettings`; a document without
  such faces pauses them (values kept), `Stop` releases them (draining callbacks) before the service can be
  released. The sink runs on the acquisition worker, reduces the snapshot to three rounded integers under its own
  lock, and wakes the lane only when one changed; the lane recomposes only the faces whose value changed. A missing
  provider or data set logs `system-data-unavailable` once and the faces show `--`.
- Key presses, button presses, and detents call `IRedXeHost::RequestAction` from the lane; the host executes on the
  UI thread. A `page.*` or `widget.*` request during a swipe or raise settle is refused by the host, not queued;
  `logicon.*` requests are executed on the lane itself.
- Diagnostics (`IRedXeHost::Log`, never per report): `lane-started`, `lane-stopped`, `device-connected` (feature
  indexes and collection count), `device-disconnected`, `connect-failed` (once per distinct failure until success),
  `dialpad-connected` (its `0x1B04` index, collection count, whether the wheels are read), `dialpad-disconnected`,
  `dialpad-connect-failed` (same once rule), `rawinput-unavailable`, `system-data-unavailable`, `faces-unavailable`, `hotplug-unavailable`,
  `face-write-failed`, `input-read-failed`, `settings-rejected`, `binding-invalid`, `service-degraded`.

## Monitor tile (Debug builds)

`builtin.logicon-monitor` (`Plugins/Logicon/LogiconMonitor.cpp`) is a Direct3D, prepared, interactive tile with a
closed empty settings object. It shows the nine key faces exactly as composed for the keypad (the 434×434 surface as
one texture), a highlight around every held key, red and blue outlines for invalid and overridden slots, the slot
number and action name of every key, both page buttons with their held state, the connection (`usb`, `synthetic`,
`disconnected`), device access, feature indexes, port count, key page, brightness, faces written, in/out report
counts, image count, HID++ errors, the last host state, the last action, the Options+ warning or last failure, a
dialpad section (connection and `0x1B04` index or the last failure, the dial and the roller as detents with their
raw sum, event count, and raw-input source while the wheels are read, otherwise one line: an amber
`wheels: raw input unavailable` only while they should be read and the sink could not be registered, else a neutral
`wheels: idle (no dialpad or no turn bound)`, and the four buttons as chips lit while held), and the newest HID++
frames of both devices merged by tick (`k`/`d` prefixes) as many as fit, at most eight. Text and chips size from the
tile: 18 px text on a 22 px line and 30 px chips at the descriptor's 420 px, scaled up to 1.6× for taller tiles and
down to 0.9× when the status column is narrower than 400 px; key labels sit on a dark pill so faces never hide
them. It redraws only when the service publishes a changed snapshot (`RequestFrame`); the raw-input packet counters
(matched reports, motion, other mice) are not part of that comparison, so packets from other mice never request a
frame. It uploads the face texture in `Prepare` when the face generation changed and prepares the copied dashboard
name's Unicode glyphs and its middle-dot separator there. Changed 48×48 glyph cells upload before drawing.
Render allocates no fonts and uploads neither atlas nor face texture; late service state waits for the next
preparation. Device recreation MUST preserve the prepared pixels.

The visible publication stamp includes the displayed host name/index/count/raised state, so changing only a
dashboard name requests a monitor frame. Stamp and snapshot publication/copy share the service lock; frame requests
occur after unlocking. With no monitor attached, publication copies service diagnostics without hashing monitor
fields or requesting a frame. Other-mouse/motion packet counters still cannot wake the monitor.
One temporary font session serves the preparation's strings and releases every owner before drawing, including
failure. An unchanged failed preparation returns `S_FALSE` before font/raster/upload work; a changed visible
publication, DPI/tile/raised extent, visibility transition or device recreation permits recovery. Its bounded key
is 32 bytes plus a failure flag, with no extra snapshot, worker, timer or allocation. Hidden or unprepared paint
MUST NOT draw or accept new control taps. Up, Cancel, hide and destruction release an already held virtual control,
including when the service's press queue is full. Reshow and
device creation invalidate paint/input until preparation succeeds. Linear glyph sampling clamps to that cell's
half-texel bounds to prevent a cached neighboring accent from changing unrelated text pixels.

The monitor's CPU face-copy storage is one lazy 434×434 BGRA virtual-memory owner (753,424 payload bytes plus
page rounding). The first visible preparation allocates it and clean preparations reuse it. Hide, device loss,
device creation and final destruction MUST release it; repeated lifecycle calls are idempotent. Reshow/recreation
copies the latest service grid and preserves its pixels. If no composed grid exists, the newly initialized opaque
black copy is still uploaded before drawing, so an uninitialized texture is never sampled. An allocation failure
invalidates paint/input and latches the existing publication/extent key before font work; unchanged retry does no
allocation/font/upload work and changed extent/data/lifecycle permits recovery. The service's own composed grid and
the monitor's GPU texture retain their separate ownership rules.

Taps: a key cell in `Press` mode injects a press on pointer down and the release on pointer up, running that key's
binding exactly as the hardware would; `Color` mode pushes the next palette color to the key; `Picture` mode pushes a
generated gradient test picture; `Clear` mode restores the configured face; page-button and dialpad-button cells
inject their control; `Synthetic` toggles the in-memory keypad so the whole pipeline runs without hardware; `Bright
-`/`Bright +` change brightness by ten until the next settings apply. Overrides and the brightness override are
cleared by a new settings object. Release builds keep the tile catalogued but refuse the instance (host placeholder).

## Required validation

- `LogiconTests` (no hardware): byte-exact `0x11` framing for `getFeature(0x19A1)`, `setCidReporting(0x01A1, 0x03)`,
  and `setBrightness(70)` against the reference writes; error, ack, key, and page-button parsing; key geometry;
  `VlpPacketCount` for 0, 1, 4075, 4076, and 20000 bytes; the first-packet header and every continuation of a
  20000-byte stream; defer and out-of-panel rejection; the settings model's defaults, authored values, key pages,
  action names (`none` clearing, grammar, `keys.down` / `mouse.down` accepted and reported by
  `KeyBinding::HoldsInput`), `dialpad.turns` (control/direction pairing, duplicates), and rejections
  including 37 keys and the former `launch`/`keys`/`dial`/`roller` names; the face renderer's compose, ellipsis, accent ring, invalid
  face, JPEG markers, WIC round trips at 118×118 and 434×434, and strided sub-rectangle encoding; the device session
  over the synthetic keypad (feature resolution, diversion, brightness, image reassembly, press edges across one
  drain, restore, splash reset, and a restore that stops at the first unanswered command and skips the splash
  reset); `WindowsHidPort` over a named pipe without buffer quota (an unread write times out, is canceled and
  drained, and leaves the port open; the next write completes zero padded; a feature report is an overlapped request
  refused at once; the stop event cancels a held write; the open port holds one I/O block place and a drained close
  returns it); the I/O block budget over pipe collections (with three places kept by retired blocks only one of four
  collections opens, a clean close lets the next open take its place, a refused open holds none, and the process's
  eight places refuse a ninth open port until one closes); the dialpad (the captured button event and its mask,
  raw-input name matching in both spellings, wheel and button folding, listener start/stop, the lane wait: an
  unrelated queued message is drained inside it and never ends it, stop drains the thread's queue, and with 600
  messages queued, half for its window, stop delivers each of the window's to its procedure before destroying it and
  leaves nothing queued, and without the sink it blocks on its handles alone and leaves the queue untouched; and the
  session over the synthetic dialpad:
  `0x1B04` at `0x0A`, four diversions, button edges apart from page buttons, restore, no command without a bound
  button); the raw-input registration ownership (while another window of the process owns mouse raw input the
  listener's start fails with `ERROR_ALREADY_EXISTS`, creates no window, and leaves that registration; a stop leaves
  a later owner's registration in place and removes only the listener's own); and the shipped DLL's
  metadata, contract, monitor provider (constructs in Debug, refuses in Release), Debug WARP preparation/drawing
  with Unicode host names, name-only frame publication, late-state stability and identical pixels after device
  recreation (including a history of different cached accents), real font acquisition followed by injected failure,
  100 unchanged failed preparations with zero added font/upload work, extent/new-data/visibility/device recovery,
  hidden/unprepared input/draw suppression and held virtual-control Up/Cancel release, cold opaque-black faces,
  lazy/reused face-copy allocation, hide/device-loss/final ownership release and actual page-rounded private-commit
  return, idempotent lifecycle calls, allocation-failure suppression and extent recovery with identical pixels,
  service creation and rejection,
  identity, lane start and drain, host state, synthetic connect, faces, actions from injected and raw presses reaching the fake host's `RequestAction`,
  bindings validated through the fake host's `ValidateAction`, `keys.down` / `mouse.down` bindings on a key, a
  dialpad button, and a turn that apply, log `binding-invalid` naming their control, skip `ValidateAction`, and request
  nothing when pressed, key pages and brightness through the published
  `logicon.*` actions executed locally, a dialpad button binding and dial/roller `turns` bindings, the wheels of a
  synthetic dialpad (`RedXeLogiconUseSyntheticDialpad`: read while its HID++ connect fails and is retried and once
  it connects, stopped without the dialpad and without a bound turn), System Data faces through a fake provider
  (lookup only once a face is bound,
  three one-second subscriptions, a pushed value reaching the face, pause without faces, release on stop),
  overrides, brightness, settings apply, and release.
- `HostPluginTests`: the action ring, the `logicon` contract, and the service lifetime (`Plugins_API.md` items 20
  and 21). `SettingsTests`: the
  `services` grammar, both templates, and a document with `keys.down` / `mouse.down` bindings that loads.
  `--self-test` starts the service with device access disabled and renders the
  Debug `logicon` page under WARP.
- Hardware validation (a receipt under `.build/receipts/`, never `docs/`): plug and unplug while running, sleep and
  resume, Options+ running then quit, every action, key pages, brightness, `restoreLogoOnExit`, and the measured
  per-report write time that decides whether the composite path stays the default.
