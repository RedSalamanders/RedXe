#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <windows.h>

// Pure policy and monitor-geometry helpers for `isolateXeneonDisplay` (Core_Settings.md, UI_Windowing.md):
// keeps the physical mouse cursor on non-XENEON displays via WH_MOUSE_LL while allowing touch/pen input
// (MI_WP_SIGNATURE) through untouched, and supplies the non-allocating activation state predicate.

inline constexpr ULONG_PTR kXeneonTouchExtraInfoMask      = static_cast<ULONG_PTR>(0xFFFFFF00ULL);
inline constexpr ULONG_PTR kXeneonTouchExtraInfoSignature = static_cast<ULONG_PTR>(0xFF515700ULL);

[[nodiscard]] constexpr bool XeneonIsTouchOrPenExtraInfo(ULONG_PTR extraInfo) noexcept
{
    return (extraInfo & kXeneonTouchExtraInfoMask) == kXeneonTouchExtraInfoSignature;
}

[[nodiscard]] constexpr bool XeneonRectValid(const RECT& rect) noexcept
{
    return rect.right > rect.left && rect.bottom > rect.top;
}

[[nodiscard]] constexpr bool XeneonRectsEqual(const RECT& a, const RECT& b) noexcept
{
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

[[nodiscard]] constexpr bool XeneonPointInRect(POINT pt, const RECT& rect) noexcept
{
    return pt.x >= rect.left && pt.x < rect.right && pt.y >= rect.top && pt.y < rect.bottom;
}

[[nodiscard]] constexpr bool XeneonIsolationActive(bool settingEnabled, bool interactiveAllowed, bool dockActive, bool xeneonFound, bool windowVisible) noexcept
{
    return settingEnabled && interactiveAllowed && ! dockActive && xeneonFound && windowVisible;
}

// Guarantees the mouse cursor is never trapped when the XENEON is the sole active display.
[[nodiscard]] constexpr bool XeneonMouseFenceActive(bool isolationActive, size_t allowedMonitorCount) noexcept
{
    return isolationActive && allowedMonitorCount > 0;
}

[[nodiscard]] constexpr size_t XeneonCollectAllowedMonitorRects(
    const RECT* allMonitorRects, size_t allCount, const RECT& xeneonRect, RECT* outAllowed, size_t outCapacity) noexcept
{
    if (! allMonitorRects || ! outAllowed || outCapacity == 0)
    {
        return 0;
    }
    size_t count = 0;
    for (size_t i = 0; i < allCount && count < outCapacity; ++i)
    {
        const RECT& candidate = allMonitorRects[i];
        if (! XeneonRectValid(candidate) || XeneonRectsEqual(candidate, xeneonRect))
        {
            continue;
        }
        outAllowed[count++] = candidate;
    }
    return count;
}

// Clamps a physical mouse point that entered `xeneonRect` onto the nearest pixel of the closest non-XENEON
// display rectangle. Returns false (no-op) when `pt` is already outside `xeneonRect` or no allowed monitor exists.
[[nodiscard]] inline bool XeneonFencePoint(POINT pt, const RECT& xeneonRect, const RECT* allowedRects, size_t allowedCount, POINT& clampedOut) noexcept
{
    if (! allowedRects || allowedCount == 0 || ! XeneonRectValid(xeneonRect) || ! XeneonPointInRect(pt, xeneonRect))
    {
        return false;
    }

    bool found      = false;
    uint64_t bestSq = (std::numeric_limits<uint64_t>::max)();
    POINT best{};
    for (size_t i = 0; i < allowedCount; ++i)
    {
        const RECT& r = allowedRects[i];
        if (! XeneonRectValid(r))
        {
            continue;
        }
        const POINT candidate{std::clamp(pt.x, r.left, r.right - 1), std::clamp(pt.y, r.top, r.bottom - 1)};
        const int64_t dx      = static_cast<int64_t>(candidate.x) - static_cast<int64_t>(pt.x);
        const int64_t dy      = static_cast<int64_t>(candidate.y) - static_cast<int64_t>(pt.y);
        const uint64_t distSq = static_cast<uint64_t>(dx * dx + dy * dy);
        if (! found || distSq < bestSq)
        {
            found  = true;
            bestSq = distSq;
            best   = candidate;
        }
    }
    if (! found)
    {
        return false;
    }
    clampedOut = best;
    return true;
}
