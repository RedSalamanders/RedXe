# Zoom (`builtin.zoom`)

The Zoom actions open Zoom web links in your default browser **or** send customizable keyboard shortcuts and focus
requests to an open Zoom meeting window (desktop or web). They do **not** require a Zoom Marketplace application,
store credentials or OAuth tokens, depend on an installed desktop client when none is present, or load any Zoom SDK.
Zoom has no dashboard tile and no settings: bind its actions directly to a Logicon key, dialpad control, or Launcher
shortcut. You do not need a `services` entry.

A settings file from an earlier RedXe still carries a `services` entry for Zoom, such as
`"Zoom": { "plugin": "builtin.zoom" }`, and the one from RedXe 1.0.102 also carries the desktop-client settings
`clientId`, `redirectPort`, and `autoConnect` (and possibly `domain`, `displayName`, `mode`, or `labels`). It keeps
loading: RedXe ignores the whole entry and logs one warning each time it loads the file, so you can delete the entry
when convenient. Legacy SDK-only verbs such as `zoom.signIn`, `zoom.audio`, or `zoom.captions` show a red `!` (or a
Launcher warning tile) and do nothing; for hardware microphone mute/unmute and camera control independent of Zoom, use
[AV Control](av-control.md).

## Browser join actions

| Action | Target | Effect |
| --- | --- | --- |
| `zoom.open` | none (a `target` is ignored) | Open `https://app.zoom.us/wc`, where you can enter a meeting ID. |
| `zoom.join` | A complete HTTPS meeting link such as `https://team.zoom.us/j/1234567890?pwd=...` | Open that link unchanged in the browser. |

`zoom.join` accepts only `zoom.us` and its subdomains, with a 9 to 11 digit meeting ID in an invite link
(`/j/<id>`) or in a browser-join link (`/wc/<id>/join` or `/wc/join/<id>`). A link with a user name, a port, or any
other site is refused, and so is a bare meeting ID. A key whose link does not fit shows a red `!` (a Launcher shortcut
shows a warning tile) and does nothing. Use the full link so its passcode stays intact. For a meeting ID and separate
passcode, use `zoom.open` and enter them in the browser.

Browser joining depends on the meeting host or corporate account enabling Zoom's **Join from your browser** link. An
invite link opens Zoom's launch page first; if it presents an app prompt, dismiss it and choose that browser link. To
skip that step, copy the address the browser link opens (it contains `/wc/` and ends in `/join`, followed by the
passcode) and bind that instead. RedXe cannot override an account policy that requires the desktop client or blocks
guest web access.

## Keystroke & focus meeting actions

When you do have Zoom open (either Zoom Workplace or Zoom in a browser tab/window), these 11 actions let you control a
meeting via standard Windows keystroke injection without any Zoom SDK or Marketplace integration. Leaving `target`
empty uses the built-in Zoom desktop default below; setting `target` on any individual button overrides the chord
sequence, wait delays, or target window selector (`@<window>`, for example `@title:Zoom` for browser Zoom):

| Action | Default behavior (empty `target`) | Custom `target` grammar |
| --- | --- | --- |
| `zoom.focus` | `system.window.focus` (`exe:Zoom.exe`) | `foreground`, `exe:<image.exe>`, `class:<class>`, or `title:<text>` |
| `zoom.mute` | `Alt+A@exe:Zoom.exe` | `[<chord\|wait:ms>[,...]][@<window>]` |
| `zoom.video` | `Alt+V@exe:Zoom.exe` | Same |
| `zoom.share` | `Alt+S@exe:Zoom.exe` | Same |
| `zoom.share.pause` | `Alt+T@exe:Zoom.exe` | Same |
| `zoom.record` | `Alt+R@exe:Zoom.exe` | Same |
| `zoom.raiseHand` | `Alt+Y@exe:Zoom.exe` | Same |
| `zoom.chat` | `Alt+H@exe:Zoom.exe` | Same |
| `zoom.participants` | `Alt+U@exe:Zoom.exe` | Same |
| `zoom.view` | `Alt+F1@exe:Zoom.exe` | Same |
| `zoom.leave` | `Alt+Q@exe:Zoom.exe` | Same |

Keystroke injection is governed by standard Windows UIPI and focus rules: if no window matches `@<window>` (or the
matched window runs elevated while RedXe runs standard-user), the keystroke does not run and is never sprayed into an
unrelated window. See [Actions](../actions.md) for the full key-sequence (`keys.press`) and `@<window>` syntax.

Example Logicon bindings:

```jsonc
"keys": [
  { "slot": 0, "action": "zoom.open", "label": "Zoom web", "icon": "Video" },
  { "slot": 1, "action": "zoom.join", "target": "https://team.zoom.us/j/1234567890?pwd=abc", "label": "Standup", "icon": "Video" },
  { "slot": 2, "action": "zoom.mute", "label": "Mute", "icon": "MicOff" },
  { "slot": 3, "action": "zoom.video", "target": "Alt+V@title:Zoom", "label": "Web Cam", "icon": "Video" },
  { "slot": 4, "action": "zoom.raiseHand", "target": "exe:msedge.exe" /* or override Alt+Y@exe:msedge.exe */, "label": "Hand", "icon": "Contact" }
]
```
