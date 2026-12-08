#pragma once

#include "Common/Actions/ActionTargets.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <windows.h>

// Screen-edge dock: RedXe as a bar along one edge of one monitor (UI_Windowing.md "Dock window kind").
// Everything here is a pure function of rectangles, integers, and host state so HostPluginTests proves placement, the
// app-bar reservation and its message plan, monitor selection, MINMAXINFO, and the autohide state machine without a
// display topology or a window.

enum class DockEdge : uint8_t
{
    None = 0,
    Top,
    Bottom,
    Left,
    Right,
};

enum class DockMode : uint8_t
{
    Fixed = 0,
    Autohide,
};

// Settings ranges and defaults (Core_Settings.md "dock"). Thickness is DIPs across the edge; peek is physical pixels
// because the strip is a screen-edge target the pointer reaches at any size: its size sets only how visible it is and
// how much of the work area it reserves.
inline constexpr uint32_t kDockMinimumThicknessDips           = 32;
inline constexpr uint32_t kDockMaximumThicknessDips           = 1080;
inline constexpr uint32_t kDockDefaultThicknessDips           = 180;
inline constexpr uint32_t kDockMinimumPeekPixels              = 1;
inline constexpr uint32_t kDockMaximumPeekPixels              = 64;
inline constexpr uint32_t kDockDefaultPeekPixels              = 4;
inline constexpr uint32_t kDockMaximumRevealDelayMilliseconds = 2000;
inline constexpr uint32_t kDockDefaultRevealDelayMilliseconds = 150;
inline constexpr uint32_t kDockMaximumHideDelayMilliseconds   = 10000;
inline constexpr uint32_t kDockDefaultHideDelayMilliseconds   = 800;
inline constexpr uint32_t kDockMaximumAnimationMilliseconds   = 1000;
inline constexpr uint32_t kDockDefaultAnimationMilliseconds   = 200;
inline constexpr std::string_view kDockDefaultMonitor         = "primary";
// The second screen: the first display in enumeration order that is neither the primary nor a XENEON, else the XENEON
// (RedXeActions::SecondaryMonitorRank; settings minor 3).
inline constexpr std::string_view kDockSecondaryMonitor = "secondary";

[[nodiscard]] constexpr bool DockEdgeParse(std::string_view text, DockEdge& edge) noexcept
{
    if (text == "none")
        edge = DockEdge::None;
    else if (text == "top")
        edge = DockEdge::Top;
    else if (text == "bottom")
        edge = DockEdge::Bottom;
    else if (text == "left")
        edge = DockEdge::Left;
    else if (text == "right")
        edge = DockEdge::Right;
    else
        return false;
    return true;
}

[[nodiscard]] constexpr const char* DockEdgeName(DockEdge edge) noexcept
{
    switch (edge)
    {
        case DockEdge::Top: return "top";
        case DockEdge::Bottom: return "bottom";
        case DockEdge::Left: return "left";
        case DockEdge::Right: return "right";
        case ::DockEdge::None:
        default: return "none";
    }
}

[[nodiscard]] constexpr bool DockModeParse(std::string_view text, DockMode& mode) noexcept
{
    if (text == "fixed")
        mode = DockMode::Fixed;
    else if (text == "autohide")
        mode = DockMode::Autohide;
    else
        return false;
    return true;
}

// A top or bottom bar runs along the horizontal edge; its cross axis (thickness) is vertical.
[[nodiscard]] constexpr bool DockEdgeIsHorizontal(DockEdge edge) noexcept
{
    return edge == DockEdge::Top || edge == DockEdge::Bottom;
}

// ABE_* value for SHAppBarMessage.
[[nodiscard]] constexpr UINT DockAppBarEdge(DockEdge edge) noexcept
{
    switch (edge)
    {
        case DockEdge::Top: return 1;    // ABE_TOP
        case DockEdge::Bottom: return 3; // ABE_BOTTOM
        case DockEdge::Left: return 0;   // ABE_LEFT
        case DockEdge::Right: return 2;  // ABE_RIGHT
        case ::DockEdge::None:
        default: return 3;
    }
}

[[nodiscard]] inline LONG DockThicknessPixels(uint32_t thicknessDips, UINT dpi) noexcept
{
    const int scaleDpi = dpi == 0 ? USER_DEFAULT_SCREEN_DPI : static_cast<int>(dpi);
    return std::max(1L, static_cast<LONG>(MulDiv(static_cast<int>(thicknessDips), scaleDpi, USER_DEFAULT_SCREEN_DPI)));
}

// At least half of the monitor's cross dimension stays free. Returns the clamped thickness; `clamped` reports it.
[[nodiscard]] constexpr LONG DockClampThickness(LONG thicknessPx, const RECT& monitor, DockEdge edge, bool& clamped) noexcept
{
    const LONG cross  = DockEdgeIsHorizontal(edge) ? monitor.bottom - monitor.top : monitor.right - monitor.left;
    const LONG limit  = cross > 1 ? cross / 2 : 1;
    clamped           = thicknessPx > limit;
    const LONG result = clamped ? limit : thicknessPx;
    return result < 1 ? 1 : result;
}

// First start without a XENEON (Core_Settings.md "Cold load and recovery"): the installed bar takes the XENEON EDGE's
// 32:9 proportions along the work area, so the shipped 2560x720 pages keep the shape they were designed for, capped
// at half the monitor like every dock and kept in the settings range. The DIPs round down so the runtime rescale
// (DockThicknessPixels) stays within the pixels measured here and is not clamped. The one exception is a display
// under 64 DIPs across the edge, where even the 32-DIP settings minimum is more than half of it: the runtime clamps
// that bar (one dock-thickness-clamped record) like any other.
inline constexpr LONG kDockDesignLongSideDips  = 2560;
inline constexpr LONG kDockDesignShortSideDips = 720;

[[nodiscard]] inline uint32_t DockFirstRunThicknessDips(const RECT& monitor, const RECT& work, DockEdge edge, UINT dpi) noexcept
{
    const LONG span = DockEdgeIsHorizontal(edge) ? work.right - work.left : work.bottom - work.top;
    bool clamped    = false;
    const LONG pixels =
        DockClampThickness(std::max(1L, static_cast<LONG>(MulDiv(span, kDockDesignShortSideDips, kDockDesignLongSideDips))), monitor, edge, clamped);
    const LONG scaleDpi = dpi == 0 ? USER_DEFAULT_SCREEN_DPI : static_cast<LONG>(dpi);
    const LONG dips     = pixels * USER_DEFAULT_SCREEN_DPI / scaleDpi;
    return static_cast<uint32_t>(std::clamp(dips, static_cast<LONG>(kDockMinimumThicknessDips), static_cast<LONG>(kDockMaximumThicknessDips)));
}

// First start without a XENEON (UI_Windowing.md "First start without a XENEON"): only a default file
// installed because it was missing gets the first-run bar, and only when discovery succeeded without finding a XENEON
// in a session at the machine's own displays. A remote session sees only the remote client's displays, so a bar decided
// there would stay in the file for the XENEON at the desk.
[[nodiscard]] constexpr bool DockFirstRunOffered(bool discoverySucceeded, bool xeneonFound, bool settingsFileGiven, bool remoteSession) noexcept
{
    return discoverySucceeded && ! xeneonFound && ! settingsFileGiven && ! remoteSession;
}

// First start without a XENEON: with more than one display the bar goes to the second screen (`secondary`, which
// keeps following the first display that is neither the primary nor a XENEON), otherwise to the primary.
[[nodiscard]] constexpr std::string_view DockFirstRunMonitor(size_t displayCount) noexcept
{
    return displayCount > 1 ? kDockSecondaryMonitor : kDockDefaultMonitor;
}

// Whether `other` touches the top or bottom `edge` of `monitor`: it sits right above or right below it and overlaps it
// along that edge, so the pointer crosses the edge on its way between the two displays. Displays side by side, or
// meeting only at a corner, share no horizontal edge.
[[nodiscard]] constexpr bool DockDisplayTouchesEdge(const RECT& monitor, const RECT& other, DockEdge edge) noexcept
{
    const bool overlaps = other.left < monitor.right && monitor.left < other.right;
    switch (edge)
    {
        case DockEdge::Top: return overlaps && other.bottom == monitor.top;
        case DockEdge::Bottom: return overlaps && other.top == monitor.bottom;
        case ::DockEdge::Left:
        case ::DockEdge::None:
        case ::DockEdge::Right:
        default: return false;
    }
}

// First start without a XENEON: the bar takes the better-ranked horizontal edge of its monitor, the bottom when both
// rank the same, so the strip stays away from the caption buttons and tabs at the top of maximized windows where it
// can: they stop beside the reserved strip on any edge (DockReservationFor), but a pointer thrown against the top edge
// for them would land on a top strip. From best to worst: a free screen edge; an edge beside a taskbar, where the work
// area is trimmed on that side (a taskbar that stays visible, any reserving app bar) or an autohide bar is registered
// on that edge of that monitor (an auto-hiding taskbar); an edge another display shares (DockDisplayTouchesEdge),
// whatever holds it, because the pointer crosses it between the displays.
[[nodiscard]] constexpr DockEdge DockFirstRunEdge(
    const RECT& monitor, const RECT& work, bool autohideTop, bool autohideBottom, bool sharedTop, bool sharedBottom) noexcept
{
    const auto rank  = [](bool taken, bool shared) noexcept { return shared ? 0 : (taken ? 1 : 2); };
    const int top    = rank(work.top > monitor.top || autohideTop, sharedTop);
    const int bottom = rank(work.bottom < monitor.bottom || autohideBottom, sharedBottom);
    return bottom >= top ? DockEdge::Bottom : DockEdge::Top;
}

// The autohide evidence for DockFirstRunEdge: the bar ABM_GETAUTOHIDEBAREX reports on an edge holds that edge only
// while its window exists. Explorer keeps the registration of a bar whose process crashed or was killed until another
// bar registers on the edge, and a first-run install can run in that gap. RedXe's own bar never registers there: an
// autohide dock reserves its strip instead (DockReservationFor). This is the one window-manager query in this header;
// a window that exists belongs to a live thread.
[[nodiscard]] inline bool DockAutohideBarHoldsEdge(HWND bar) noexcept
{
    return bar != nullptr && IsWindow(bar) != FALSE;
}

// `bounds` with its outer edge (the `edge` side) kept and its inner side `thicknessPx` from it: a larger rectangle is
// trimmed, a smaller one grown. Used for the proposal to the shell (bounds = monitor), for the re-trim after
// ABM_QUERYPOS (bounds = the rectangle the shell returned), and for the full bar grown from a reserved strip.
[[nodiscard]] constexpr RECT DockTrimToThickness(const RECT& bounds, DockEdge edge, LONG thicknessPx) noexcept
{
    RECT rect = bounds;
    switch (edge)
    {
        case DockEdge::Top: rect.bottom = rect.top + thicknessPx; break;
        case DockEdge::Bottom: rect.top = rect.bottom - thicknessPx; break;
        case DockEdge::Left: rect.right = rect.left + thicknessPx; break;
        case DockEdge::Right: rect.left = rect.right - thicknessPx; break;
        case ::DockEdge::None:
        default: break;
    }
    return rect;
}

// Overlay placement (a fixed bar without reserveWorkArea, or a bar the shell refused to register): hug the edge of the
// work area, spanning the work area along the edge, so the bar never covers the taskbar or another app bar.
[[nodiscard]] constexpr RECT DockOverlayRect(const RECT& workArea, DockEdge edge, LONG thicknessPx) noexcept
{
    return DockTrimToThickness(workArea, edge, thicknessPx);
}

// The peek strip of an autohide bar in pixels. `peek` (1–64 physical pixels) and the thickness (32 DIPs and up) are
// validated apart, so the strip is clamped to the bar it belongs to: at least 1 pixel, at most the full bar. The
// reserved strip, every hidden window size, the slide, the grip, and MINMAXINFO use this one value.
[[nodiscard]] constexpr LONG DockClampPeek(uint32_t peekPixels, LONG fullPx) noexcept
{
    return std::clamp(static_cast<LONG>(peekPixels), 1L, std::max(1L, fullPx));
}

// Autohide hidden rectangle: the outer `peekPx` of the full rectangle, same along-edge extent.
[[nodiscard]] constexpr RECT DockHiddenRect(const RECT& full, DockEdge edge, LONG peekPx) noexcept
{
    RECT rect = full;
    switch (edge)
    {
        case DockEdge::Top: rect.bottom = rect.top + peekPx; break;
        case DockEdge::Bottom: rect.top = rect.bottom - peekPx; break;
        case DockEdge::Left: rect.right = rect.left + peekPx; break;
        case DockEdge::Right: rect.left = rect.right - peekPx; break;
        case ::DockEdge::None:
        default: break;
    }
    return rect;
}

// App-bar registration (UI_Windowing.md "Monitor and placement"). Every placed dock is an ordinary app
// bar (ABM_NEW), so the shell reports position changes and full-screen applications to it; what it reserves in the
// monitor's work area follows the mode. No dock registers ABM_SETAUTOHIDEBAREX: an autohide bar reserves its peek strip
// as a fixed bar reserves its thickness, so maximized windows stop just inside the strip on every edge, and its
// revealed bar is a topmost window over the work area beyond the strip, never a larger reservation.
enum class DockReservation : uint8_t
{
    // Registered for the shell's notifications only: a fixed bar without reserveWorkArea overlays the work area.
    None = 0,
    // The whole bar: a fixed bar with reserveWorkArea.
    Bar,
    // The peek strip: an autohide bar, whatever reserveWorkArea says.
    Strip,
};

[[nodiscard]] constexpr DockReservation DockReservationFor(DockMode mode, bool reserveWorkArea) noexcept
{
    if (mode == DockMode::Autohide)
    {
        return DockReservation::Strip;
    }
    return reserveWorkArea ? DockReservation::Bar : DockReservation::None;
}

// The pixels a reservation holds across the edge: the clamped thickness for the bar, the clamped peek strip
// (DockClampPeek of that thickness) for an autohide bar, nothing for an overlay.
[[nodiscard]] constexpr LONG DockReservedPixels(DockReservation reservation, LONG thicknessPx, LONG peekPx) noexcept
{
    switch (reservation)
    {
        case DockReservation::Bar: return thicknessPx;
        case DockReservation::Strip: return peekPx;
        case ::DockReservation::None:
        default: return 0;
    }
}

// The rectangle proposed to the shell with ABM_QUERYPOS: the monitor trimmed to the reserved pixels on the edge side.
// An empty rectangle for an overlay, which reserves nothing.
[[nodiscard]] constexpr RECT DockReservationProposal(DockReservation reservation, const RECT& monitor, DockEdge edge, LONG thicknessPx, LONG peekPx) noexcept
{
    const LONG reservedPx = DockReservedPixels(reservation, thicknessPx, peekPx);
    return reservedPx > 0 ? DockTrimToThickness(monitor, edge, reservedPx) : RECT{};
}

// The full bar of a reserving dock from the rectangle ABM_SETPOS committed (`reserved`): the shell decides its outer
// edge (beside a taskbar on the same edge) and its span along the edge, and the bar runs `thicknessPx` inward from that
// outer edge. A reserved bar is the rectangle itself; a reserved strip grows over the work area beyond it, so the strip
// is the bar's DockHiddenRect and the collapsed window is exactly the reservation.
[[nodiscard]] constexpr RECT DockFullRectFromReserved(const RECT& reserved, DockEdge edge, LONG thicknessPx) noexcept
{
    return DockTrimToThickness(reserved, edge, thicknessPx);
}

[[nodiscard]] constexpr bool DockRectEquals(const RECT& a, const RECT& b) noexcept
{
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// What the shell holds for the dock window, kept by Application: the registration, and for a reserving bar the
// reservation it was asked for and the rectangle it committed. Removing the registration resets it.
struct DockAppBarState final
{
    bool registered             = false;
    DockReservation reservation = DockReservation::None;
    DockEdge edge               = DockEdge::None;
    UINT dpi                    = 0;
    // The rectangle proposed with the last ABM_QUERYPOS, and the one ABM_SETPOS committed (DockFullRectFromReserved).
    RECT proposal{};
    RECT reserved{};
};

// The shell messages of one placement pass, as SHAppBarMessage values (shellapi.h), in the order Application sends
// them. ABM_SETAUTOHIDEBAREX is never one of them.
inline constexpr DWORD kDockAppBarNew      = 0x0; // ABM_NEW
inline constexpr DWORD kDockAppBarRemove   = 0x1; // ABM_REMOVE
inline constexpr DWORD kDockAppBarQueryPos = 0x2; // ABM_QUERYPOS
inline constexpr DWORD kDockAppBarSetPos   = 0x3; // ABM_SETPOS

struct DockAppBarPlan final
{
    std::array<DWORD, 4> messages{};
    size_t count = 0;
};

// The registration one placement pass makes for `reservation` on `edge`, proposing `proposal`
// (DockReservationProposal) at the monitor's `dpi`. `stale` is set when the shell may have moved the reservation since
// it was committed (ABN_POSCHANGED, ABN_STATECHANGE, WM_DISPLAYCHANGE). The shell keeps the last ABM_SETPOS rectangle
// until ABM_REMOVE, so dropping a reservation removes the bar and registers it again; a new or changed reservation is
// one ABM_QUERYPOS and ABM_SETPOS; and a pass that changes nothing reserved and follows no shell change sends nothing,
// so the release of an autohide bar's thickness drag and a reload that leaves the reservation alone never reset the
// work area. A reveal, a hide, and a slide step make no placement pass at all.
[[nodiscard]] constexpr DockAppBarPlan PlanDockAppBar(
    const DockAppBarState& current, DockReservation reservation, DockEdge edge, const RECT& proposal, UINT dpi, bool stale) noexcept
{
    DockAppBarPlan plan{};
    bool registered      = current.registered;
    DockReservation held = registered ? current.reservation : DockReservation::None;
    if (held != DockReservation::None && reservation == DockReservation::None)
    {
        plan.messages[plan.count++] = kDockAppBarRemove;
        registered                  = false;
        held                        = DockReservation::None;
    }
    if (! registered)
    {
        plan.messages[plan.count++] = kDockAppBarNew;
    }
    const bool changed = held != reservation || current.edge != edge || current.dpi != dpi || ! DockRectEquals(current.proposal, proposal);
    if (reservation != DockReservation::None && (! registered || stale || changed))
    {
        plan.messages[plan.count++] = kDockAppBarQueryPos;
        plan.messages[plan.count++] = kDockAppBarSetPos;
    }
    return plan;
}

// The record after ABM_SETPOS committed `reserved` for the reservation a plan was made for.
constexpr void DockAppBarCommitted(
    DockAppBarState& state, DockReservation reservation, DockEdge edge, const RECT& proposal, UINT dpi, const RECT& reserved) noexcept
{
    state.reservation = reservation;
    state.edge        = edge;
    state.dpi         = dpi;
    state.proposal    = proposal;
    state.reserved    = reserved;
}

// Cross-axis size of a bar rectangle: its height for a top or bottom dock, its width for a side dock.
[[nodiscard]] constexpr LONG DockCrossPixels(const RECT& rect, DockEdge edge) noexcept
{
    return DockEdgeIsHorizontal(edge) ? rect.bottom - rect.top : rect.right - rect.left;
}

// The size the dashboard is laid out at, and so every host-side geometry built on it: tile bounds, hit tests, raises,
// page offsets, and accessibility and text-input rectangles. For a placed dock it is the full bar, whatever part of it
// the window shows (the peek strip while collapsed, a partly open bar while sliding), as for the swap chain; for the
// titled and fullscreen kinds, and a dock before its first placement, it is the client.
[[nodiscard]] constexpr SIZE DockDashboardCanvas(bool dockActive, const RECT& full, SIZE client) noexcept
{
    if (dockActive && full.right > full.left && full.bottom > full.top)
    {
        return SIZE{full.right - full.left, full.bottom - full.top};
    }
    return client;
}

// Autohide slide (UI_Windowing.md "Autohide"): over `animationMilliseconds` the window's visible
// thickness travels between the peek strip and the full bar, one SetWindowPos per presented frame (the window is
// DockHiddenRect of the full bar at the visible thickness). A slide covering part of the travel, such as one that
// reverses halfway, takes that share of the time; 0 is no animation (one step, as without a slide).
[[nodiscard]] constexpr uint32_t DockSlideDurationMilliseconds(uint32_t animationMilliseconds, LONG fromPx, LONG toPx, LONG peekPx, LONG fullPx) noexcept
{
    const LONG travel   = fullPx - peekPx;
    const LONG distance = std::min(fromPx > toPx ? fromPx - toPx : toPx - fromPx, travel);
    if (animationMilliseconds == 0 || travel <= 0 || distance <= 0)
    {
        return 0;
    }
    const uint64_t share =
        (static_cast<uint64_t>(animationMilliseconds) * static_cast<uint64_t>(distance) + static_cast<uint64_t>(travel) / 2) / static_cast<uint64_t>(travel);
    return static_cast<uint32_t>(std::max<uint64_t>(share, 1));
}

// The visible thickness at progress `t` (0..1) of a slide: a reveal eases out of the edge (fast, then settling at the
// full bar), a hide eases in (slow, then quickly into the edge).
[[nodiscard]] constexpr LONG DockSlideVisiblePixels(LONG fromPx, LONG toPx, float t, bool revealing) noexcept
{
    const float progress  = t <= 0.0f ? 0.0f : (t >= 1.0f ? 1.0f : t);
    const float remaining = 1.0f - progress;
    const float eased     = revealing ? 1.0f - remaining * remaining * remaining : progress * progress * progress;
    const float mixed     = static_cast<float>(fromPx) + static_cast<float>(toPx - fromPx) * eased;
    return static_cast<LONG>(mixed >= 0.0f ? mixed + 0.5f : mixed - 0.5f);
}

// The dashboard translation for a visible thickness during a slide. DXGI_SCALING_NONE shows the back buffer's top-left,
// which already makes a bottom or right bar slide: its content follows the window's moving inner edge. A top or left
// bar is translated back by the part still hidden, so its inner edge leads out of the screen edge the same way.
[[nodiscard]] constexpr POINT DockSlideContentOffset(DockEdge edge, LONG fullPx, LONG visiblePx) noexcept
{
    const LONG hidden = fullPx > visiblePx ? fullPx - visiblePx : 0;
    switch (edge)
    {
        case DockEdge::Top: return POINT{0, -hidden};
        case DockEdge::Left: return POINT{-hidden, 0};
        case ::DockEdge::Bottom:
        case ::DockEdge::None:
        case ::DockEdge::Right:
        default: return POINT{0, 0};
    }
}

// A press on a bar sliding in settles the slide first, and the settle moves the dashboard under a pointer that stays
// put: a top or left bar drops its translation, a bottom or right bar moves its window's (and so its client's) origin
// back by the part still hidden. Adding this shift to a client point taken after the settle gives the dashboard point
// that was on screen under it at `visiblePx`, so the press and the rest of its contact reach what the user aimed at.
[[nodiscard]] constexpr POINT DockSettleShift(DockEdge edge, LONG fullPx, LONG visiblePx) noexcept
{
    const LONG hidden = fullPx > visiblePx ? fullPx - visiblePx : 0;
    switch (edge)
    {
        case DockEdge::Top: return POINT{0, hidden};
        case DockEdge::Bottom: return POINT{0, -hidden};
        case DockEdge::Left: return POINT{hidden, 0};
        case DockEdge::Right: return POINT{-hidden, 0};
        case ::DockEdge::None:
        default: return POINT{0, 0};
    }
}

// Where a press or a wheel on the dock goes (UI_Windowing.md "Autohide"). The strip and a bar sliding out
// show no dashboard to aim at: a press there only reveals the bar (the rest of its contact goes nowhere) and a wheel is
// dropped, so neither snaps a hiding bar shut nor scrolls or pages a widget nobody can see. A press on a bar sliding in
// settles the slide and keeps DockSettleShift for its contact; a wheel there reaches the tile under it as the frame
// shows it, without settling. Everything else is routed as on any window.
enum class DockInput : uint8_t
{
    Press = 0,
    Wheel,
};

enum class DockInputRoute : uint8_t
{
    Dashboard = 0,
    RevealOnly,
    Drop,
    SettleShifted,
};

// `showsStrip` is DockStateShowsStrip of an active autohide bar (false for a fixed bar and for the standard kinds).
[[nodiscard]] constexpr DockInputRoute DockRouteInput(DockInput input, bool showsStrip, bool slideActive) noexcept
{
    if (showsStrip)
    {
        return input == DockInput::Press ? DockInputRoute::RevealOnly : DockInputRoute::Drop;
    }
    return input == DockInput::Press && slideActive ? DockInputRoute::SettleShifted : DockInputRoute::Dashboard;
}

// The part of the full-size back buffer that the hidden window shows. The dock swap chain uses DXGI_SCALING_NONE,
// which aligns the back buffer's top-left with the client's, so the visible strip is always rows 0..peek (top and
// bottom docks) or columns 0..peek (left and right docks) regardless of the edge.
[[nodiscard]] constexpr RECT DockGripRect(LONG fullWidth, LONG fullHeight, DockEdge edge, LONG peekPx) noexcept
{
    if (fullWidth <= 0 || fullHeight <= 0 || peekPx <= 0 || edge == DockEdge::None)
    {
        return RECT{};
    }
    if (DockEdgeIsHorizontal(edge))
    {
        return RECT{0, 0, fullWidth, std::min(peekPx, fullHeight)};
    }
    return RECT{0, 0, std::min(peekPx, fullWidth), fullHeight};
}

// The one-DIP accent line of the grip goes on the side of the strip that faces the desktop, so the user sees a line
// where the bar begins. With DXGI_SCALING_NONE the strip always shows the bar's first rows or columns, which sit at
// the screen edge for a top or left dock and against the desktop for a bottom or right dock; either way the
// desktop-facing side is the strip's inner side.
[[nodiscard]] constexpr RECT DockGripAccentRect(const RECT& grip, DockEdge edge, LONG accentPx) noexcept
{
    if (grip.right <= grip.left || grip.bottom <= grip.top || accentPx <= 0)
    {
        return RECT{};
    }
    RECT rect         = grip;
    const LONG height = grip.bottom - grip.top;
    const LONG width  = grip.right - grip.left;
    switch (edge)
    {
        case DockEdge::Top: rect.top = grip.bottom - std::min(accentPx, height); break;
        case DockEdge::Bottom: rect.bottom = grip.top + std::min(accentPx, height); break;
        case DockEdge::Left: rect.left = grip.right - std::min(accentPx, width); break;
        case DockEdge::Right: rect.right = grip.left + std::min(accentPx, width); break;
        case ::DockEdge::None:
        default: return RECT{};
    }
    return rect;
}

// Drag-to-resize: the inner edge of the bar (the side facing the desktop) is a grip band; dragging it changes the
// thickness and the result is persisted as `dock.thickness`. The band is host-owned like the page edge bands, so a
// widget under it cannot be clicked there.
inline constexpr int kDockResizeBandDips = 6;

// The band in client coordinates of the full bar, or an empty rectangle when the client is too thin to hold it.
[[nodiscard]] constexpr RECT DockResizeBandRect(LONG clientWidth, LONG clientHeight, DockEdge edge, LONG bandPx) noexcept
{
    if (clientWidth <= 0 || clientHeight <= 0 || bandPx <= 0 || edge == DockEdge::None)
    {
        return RECT{};
    }
    const LONG band = std::min(bandPx, DockEdgeIsHorizontal(edge) ? clientHeight / 2 : clientWidth / 2);
    switch (edge)
    {
        case DockEdge::Top: return RECT{0, clientHeight - band, clientWidth, clientHeight};
        case DockEdge::Bottom: return RECT{0, 0, clientWidth, band};
        case DockEdge::Left: return RECT{clientWidth - band, 0, clientWidth, clientHeight};
        case DockEdge::Right: return RECT{0, 0, band, clientHeight};
        case ::DockEdge::None:
        default: return RECT{};
    }
}

// Thickness in DIPs for a cursor at `screenPoint` while dragging the inner edge of `full` (screen coordinates), the
// outer edge staying put: the distance from the outer edge, converted from pixels at `dpi`, clamped to the settings
// range and to half of the monitor's cross dimension.
[[nodiscard]] inline uint32_t DockThicknessFromDrag(const RECT& full, const RECT& monitor, DockEdge edge, POINT screenPoint, UINT dpi) noexcept
{
    LONG pixels = 0;
    switch (edge)
    {
        case DockEdge::Top: pixels = screenPoint.y - full.top; break;
        case DockEdge::Bottom: pixels = full.bottom - screenPoint.y; break;
        case DockEdge::Left: pixels = screenPoint.x - full.left; break;
        case DockEdge::Right: pixels = full.right - screenPoint.x; break;
        case ::DockEdge::None:
        default: return kDockDefaultThicknessDips;
    }
    bool clamped       = false;
    pixels             = DockClampThickness(std::max(1L, pixels), monitor, edge, clamped);
    const int scaleDpi = dpi == 0 ? USER_DEFAULT_SCREEN_DPI : static_cast<int>(dpi);
    const LONG dips    = MulDiv(pixels, USER_DEFAULT_SCREEN_DPI, scaleDpi);
    return static_cast<uint32_t>(std::clamp(dips, static_cast<LONG>(kDockMinimumThicknessDips), static_cast<LONG>(kDockMaximumThicknessDips)));
}

// MINMAXINFO for the dock window. Windows applies ptMinTrackSize to SetWindowPos as well as to user tracking, so the
// titled window's 480×320 minimum would refuse the peek strip; the dock answers with the strip as its minimum and
// the monitor as its maximum.
constexpr void DockMinMaxInfo(const RECT& monitor, DockEdge edge, LONG peekPx, bool autohide, const RECT& full, MINMAXINFO& info) noexcept
{
    const RECT smallest = autohide ? DockHiddenRect(full, edge, peekPx) : full;
    info.ptMinTrackSize = POINT{std::max(1L, smallest.right - smallest.left), std::max(1L, smallest.bottom - smallest.top)};
    info.ptMaxTrackSize = POINT{std::max(1L, monitor.right - monitor.left), std::max(1L, monitor.bottom - monitor.top)};
    info.ptMaxSize      = info.ptMaxTrackSize;
}

// Full-screen yield (UI_Windowing.md "Window"): ABN_FULLSCREENAPP names no monitor, so the bar steps
// beneath only a foreground window that covers the bar's own monitor. `windowBounds` is GetWindowRect, which includes
// the invisible resize borders: a maximized window with a caption overhangs a monitor whose work area is the whole
// monitor (no taskbar there, or an auto-hiding one) by about 8 px on every side, yet it is an ordinary maximized
// window, never a full-screen one. A captionless window that covers the monitor (a game, a video, a browser in full
// screen) counts, maximized or not, and so does one spanning several monitors.
[[nodiscard]] constexpr bool DockForegroundCoversMonitor(const RECT& windowBounds, const RECT& monitor, bool maximizedWithCaption) noexcept
{
    return ! maximizedWithCaption && monitor.right > monitor.left && monitor.bottom > monitor.top && windowBounds.left <= monitor.left &&
           windowBounds.top <= monitor.top && windowBounds.right >= monitor.right && windowBounds.bottom >= monitor.bottom;
}

// Placement requests (UI_Windowing.md "Monitor and placement"). A placement makes cross-process shell
// calls and moves the window, and the UI thread dispatches sent messages while it waits on them, so a display,
// work-area, DPI, or app-bar change can ask for a placement while one runs. That request is recorded, never dropped:
// the running placement makes one more pass from the topology as it is then, so the last change wins without recursion.
// The passes are bounded so that a request each pass raises again cannot keep the UI thread placing.
inline constexpr uint32_t kDockMaximumExtraPlacementPasses = 2;

struct DockPlacementRequests final
{
    bool placing = false;
    // A request arrived during the running pass; `againResizes` when any of them asked the dashboard to follow.
    bool again           = false;
    bool againResizes    = false;
    uint32_t extraPasses = 0;
};

// A placement request. True when the caller runs the first pass now; false when a placement is running and the
// request was recorded for it.
[[nodiscard]] constexpr bool BeginDockPlacement(DockPlacementRequests& requests, bool resizeDashboard) noexcept
{
    if (requests.placing)
    {
        requests.again        = true;
        requests.againResizes = requests.againResizes || resizeDashboard;
        return false;
    }
    requests         = DockPlacementRequests{};
    requests.placing = true;
    return true;
}

// After a pass. True when a recorded request asks for one more pass, with `resizeDashboard` from those requests;
// false ends the placement, dropping a request recorded after the last allowed pass.
[[nodiscard]] constexpr bool NextDockPlacementPass(DockPlacementRequests& requests, bool& resizeDashboard) noexcept
{
    if (! requests.placing || ! requests.again || requests.extraPasses >= kDockMaximumExtraPlacementPasses)
    {
        requests = DockPlacementRequests{};
        return false;
    }
    resizeDashboard       = requests.againResizes;
    requests.again        = false;
    requests.againResizes = false;
    ++requests.extraPasses;
    return true;
}

// One candidate display for selection. `friendlyName` is the QueryDisplayConfig target name (what the user sees in
// Settings > Display), `deviceName` the GDI name (\\.\DISPLAYn); `name:<substring>` matches either.
struct DockMonitorCandidate final
{
    RECT monitor{};
    RECT work{};
    UINT dpi     = USER_DEFAULT_SCREEN_DPI;
    bool primary = false;
    bool xeneon  = false;
    std::wstring_view friendlyName;
    std::wstring_view deviceName;
};

[[nodiscard]] inline bool DockNameContains(std::wstring_view haystack, std::wstring_view needle) noexcept
{
    if (needle.empty() || haystack.size() < needle.size())
    {
        return false;
    }
    for (size_t offset = 0; offset + needle.size() <= haystack.size(); ++offset)
    {
        if (CompareStringOrdinal(haystack.data() + offset, static_cast<int>(needle.size()), needle.data(), static_cast<int>(needle.size()), TRUE) == CSTR_EQUAL)
        {
            return true;
        }
    }
    return false;
}

// Index of the candidate the selector names, else the primary (`fellBack` = true), else the first candidate.
// SIZE_MAX only when there is no candidate at all. `index` selectors are 1-based in enumeration order; `secondary`
// is the first candidate in enumeration order that is neither the primary nor the XENEON, else the XENEON when it is
// the only candidate that is not the primary (RedXeActions::SecondaryMonitorRank).
[[nodiscard]] inline size_t SelectDockMonitor(
    const RedXeActions::MonitorSelector& selector, std::wstring_view nameNeedle, const DockMonitorCandidate* candidates, size_t count, bool& fellBack) noexcept
{
    fellBack = false;
    if (! candidates || count == 0)
    {
        return SIZE_MAX;
    }
    size_t primary = 0;
    for (size_t index = 0; index < count; ++index)
    {
        if (candidates[index].primary)
        {
            primary = index;
            break;
        }
    }
    using Kind = RedXeActions::MonitorSelector::Kind;
    switch (selector.kind)
    {
        case Kind::Primary: return primary;
        case Kind::Secondary:
        {
            size_t best       = SIZE_MAX;
            uint32_t bestRank = 0;
            for (size_t index = 0; index < count && bestRank < RedXeActions::kSecondaryMonitorTopRank; ++index)
            {
                const uint32_t rank = RedXeActions::SecondaryMonitorRank(candidates[index].primary, candidates[index].xeneon);
                if (rank > bestRank)
                {
                    best     = index;
                    bestRank = rank;
                }
            }
            if (best != SIZE_MAX)
            {
                return best;
            }
            break;
        }
        case Kind::Xeneon:
            for (size_t index = 0; index < count; ++index)
            {
                if (candidates[index].xeneon)
                {
                    return index;
                }
            }
            break;
        case Kind::Index:
            if (selector.index >= 1 && selector.index <= count)
            {
                return selector.index - 1;
            }
            break;
        case Kind::Name:
            for (size_t index = 0; index < count; ++index)
            {
                if (DockNameContains(candidates[index].friendlyName, nameNeedle) || DockNameContains(candidates[index].deviceName, nameNeedle))
                {
                    return index;
                }
            }
            break;
        case ::RedXeActions::MonitorSelector::Kind::All:
        default: break;
    }
    fellBack = true;
    return primary;
}

// Autohide state machine (UI_Windowing.md "Autohide"). Once any slide has ended, the window is the peek
// strip in Hidden and RevealPending and the full rectangle otherwise, and the dashboard is visible only in Revealed and
// HidePending. A slide (DockSlide* above) sizes the window in between and keeps the dashboard visible from the first
// frame of a reveal to the last frame of a hide (Application::DockHidden).
enum class DockRevealState : uint8_t
{
    Revealed = 0,
    HidePending,
    Hidden,
    RevealPending,
};

enum class DockAutohidePhase : uint8_t
{
    SettledFull = 0,
    HideDelayArmed,
    SlidingToStrip,
    SettledStrip,
    RevealDwellArmed,
    SlidingToFull,
    DraggingThickness,
};

enum class DockRevealEvent : uint8_t
{
    // A real mouse move inside the strip while hidden (touch-synthesized mouse messages are not this event).
    PointerEnteredStrip = 0,
    // WM_MOUSELEAVE while the dwell runs.
    PointerLeft,
    DwellElapsed,
    HideElapsed,
    // A touch or pen contact on the strip, redxe.dock.show, or redxe.dock.toggle while hidden: reveal at once.
    TouchOnStrip,
    ActionShow,
    ActionHide,
    ActionToggle,
    // A page or widget change (a page.* or widget.* host action, an accessibility raise) while the strip shows: reveal
    // at once so the change is seen and laid out on the full bar. Unlike ActionShow it pins nothing: the change's own
    // hold (a page settle, a raise) keeps the bar, and the hide delay starts once no hold is left.
    PageOrWidgetChange,
    // Any hold input changed; the decision re-reads `holds`.
    HoldsChanged,
    // A --screenshot run, or a live reload to `fixed`: revealed and kept there.
    Pin,
};

struct DockHolds final
{
    bool pointerInside = false;
    bool windowActive  = false;
    // Pointer pan, settle, staged neighbour, interactive capture, or raise settle.
    bool captureActive = false;
    bool widgetRaised  = false;
    bool dialogShown   = false;
    // Screenshot pending or a fixed-mode / capture pin.
    bool pinned = false;
    // redxe.dock.show revealed the bar with nothing holding it: it stays until some other hold appears and clears.
    bool pinnedByAction = false;
    // A reveal still sliding out of the edge: the hide delay starts once the bar is all the way out.
    bool revealSliding = false;

    [[nodiscard]] constexpr bool Any() const noexcept
    {
        return AnyOther() || pinnedByAction || revealSliding;
    }
    // Holds other than the reveal's own slide and an action's pin: an action-revealed bar keeps its pin until one of
    // these appears.
    [[nodiscard]] constexpr bool AnyOther() const noexcept
    {
        return pointerInside || windowActive || captureActive || widgetRaised || dialogShown || pinned;
    }
    // Holds that also refuse redxe.dock.hide (the pointer merely being inside does not).
    [[nodiscard]] constexpr bool RefusesHide() const noexcept
    {
        return captureActive || widgetRaised || dialogShown || pinned;
    }
};

[[nodiscard]] constexpr bool DockStateShowsStrip(DockRevealState state) noexcept
{
    return state == DockRevealState::Hidden || state == DockRevealState::RevealPending;
}

[[nodiscard]] constexpr DockAutohidePhase ResolveDockAutohidePhase(DockRevealState reveal, bool slideActive, bool resizeDragging) noexcept
{
    if (resizeDragging)
    {
        return DockAutohidePhase::DraggingThickness;
    }
    if (slideActive)
    {
        return DockStateShowsStrip(reveal) ? DockAutohidePhase::SlidingToStrip : DockAutohidePhase::SlidingToFull;
    }
    switch (reveal)
    {
        case DockRevealState::Revealed: return DockAutohidePhase::SettledFull;
        case DockRevealState::HidePending: return DockAutohidePhase::HideDelayArmed;
        case DockRevealState::Hidden: return DockAutohidePhase::SettledStrip;
        case DockRevealState::RevealPending: return DockAutohidePhase::RevealDwellArmed;
        default: return DockAutohidePhase::SettledFull;
    }
}

[[nodiscard]] constexpr bool DockAutohidePhaseIsCollapsedStrip(DockAutohidePhase phase) noexcept
{
    return phase == DockAutohidePhase::SettledStrip || phase == DockAutohidePhase::RevealDwellArmed;
}

[[nodiscard]] constexpr DockRevealState NextDockRevealState(
    DockRevealState current, DockRevealEvent event, const DockHolds& holds, uint32_t revealDelayMilliseconds, uint32_t hideDelayMilliseconds) noexcept
{
    const DockRevealState hideTarget   = hideDelayMilliseconds == 0 ? DockRevealState::Hidden : DockRevealState::HidePending;
    const DockRevealState revealTarget = revealDelayMilliseconds == 0 ? DockRevealState::Revealed : DockRevealState::RevealPending;
    switch (event)
    {
        case DockRevealEvent::Pin: return DockRevealState::Revealed;
        case DockRevealEvent::PointerEnteredStrip: return current == DockRevealState::Hidden ? revealTarget : current;
        case DockRevealEvent::DwellElapsed: return current == DockRevealState::RevealPending ? DockRevealState::Revealed : current;
        case DockRevealEvent::PointerLeft: return current == DockRevealState::RevealPending ? DockRevealState::Hidden : current;
        case DockRevealEvent::TouchOnStrip:
        case DockRevealEvent::ActionShow:
        case DockRevealEvent::PageOrWidgetChange: return DockRevealState::Revealed;
        case DockRevealEvent::ActionHide:
            if (DockStateShowsStrip(current))
                return DockRevealState::Hidden;
            return holds.RefusesHide() ? current : DockRevealState::Hidden;
        case DockRevealEvent::ActionToggle:
            if (DockStateShowsStrip(current))
                return DockRevealState::Revealed;
            return holds.RefusesHide() ? current : DockRevealState::Hidden;
        case DockRevealEvent::HideElapsed: return current == DockRevealState::HidePending ? DockRevealState::Hidden : current;
        case DockRevealEvent::HoldsChanged:
            if (current == DockRevealState::Revealed)
                return holds.Any() ? current : hideTarget;
            if (current == DockRevealState::HidePending)
                return holds.Any() ? DockRevealState::Revealed : current;
            return current;
        default: return current;
    }
}
