#pragma once

#include "PlugInterfaces/Widget.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <windows.h>

[[nodiscard]] constexpr bool RedXeRaisedExtentIsValid(RedXeRaisedExtent extent) noexcept
{
    return extent >= RedXeRaisedExtentQuarter && extent <= RedXeRaisedExtentFull;
}

[[nodiscard]] constexpr float RedXeRaisedExtentScale(RedXeRaisedExtent extent) noexcept
{
    switch (extent)
    {
        case RedXeRaisedExtentQuarter: return 0.25f;
        case RedXeRaisedExtentThird: return 1.0f / 3.0f;
        case RedXeRaisedExtentHalf: return 0.5f;
        case RedXeRaisedExtentFull: return 1.0f;
        default: return 0.0f;
    }
}

[[nodiscard]] inline LONG RaisedDipPixels(int dips, UINT dpi) noexcept
{
    const int scaleDpi = dpi == 0 ? USER_DEFAULT_SCREEN_DPI : static_cast<int>(dpi);
    return MulDiv(dips, scaleDpi, USER_DEFAULT_SCREEN_DPI);
}

struct RaisedLayout final
{
    RECT overlay{};
    RECT content{};
    RECT close{};
    RECT shadow{};
};

[[nodiscard]] inline RaisedLayout MakeRaisedLayout(
    UINT clientWidth, UINT clientHeight, RedXeRaisedExtent extent, UINT dpi, const RECT* tileBounds = nullptr) noexcept
{
    RaisedLayout layout{};
    if (clientWidth == 0 || clientHeight == 0 || ! RedXeRaisedExtentIsValid(extent))
    {
        return layout;
    }

    const LONG minWidth = RaisedDipPixels(160, dpi);
    const LONG shadow   = RaisedDipPixels(14, dpi);
    LONG tileWidth      = 0;
    LONG tileLeft       = 0;
    if (tileBounds)
    {
        tileWidth = std::max(0L, tileBounds->right - tileBounds->left);
        tileLeft  = tileBounds->left;
    }

    // Fraction of client *width*, full client height. Other tiles stay in place under a dim.
    LONG overlayWidth = std::max(minWidth, static_cast<LONG>(std::lround(static_cast<float>(clientWidth) * RedXeRaisedExtentScale(extent))));
    if (tileWidth > 0)
    {
        overlayWidth = std::max(overlayWidth, tileWidth);
    }
    overlayWidth             = std::min(overlayWidth, static_cast<LONG>(clientWidth));
    const LONG overlayHeight = static_cast<LONG>(clientHeight);
    LONG left                = 0;
    if (tileWidth > 0)
    {
        left = tileLeft;
        if (left + overlayWidth > static_cast<LONG>(clientWidth))
        {
            left = static_cast<LONG>(clientWidth) - overlayWidth;
        }
        if (left < 0)
        {
            left = 0;
        }
    }
    layout.overlay       = {left, 0, left + overlayWidth, overlayHeight};
    layout.content       = layout.overlay;
    const LONG closeSize = RaisedDipPixels(22, dpi);
    const LONG closePad  = RaisedDipPixels(8, dpi);
    layout.close         = {
        layout.overlay.right - closePad - closeSize, layout.overlay.top + closePad, layout.overlay.right - closePad, layout.overlay.top + closePad + closeSize};
    if (layout.overlay.right < static_cast<LONG>(clientWidth))
    {
        layout.shadow = {layout.overlay.right, 0, std::min(static_cast<LONG>(clientWidth), layout.overlay.right + shadow), overlayHeight};
    }
    else if (layout.overlay.left > 0)
    {
        layout.shadow = {std::max(0L, layout.overlay.left - shadow), 0, layout.overlay.left, overlayHeight};
    }
    return layout;
}

[[nodiscard]] inline RaisedLayout RaisedLayoutFromTile(const RECT& tile, UINT clientWidth, UINT clientHeight, UINT dpi) noexcept
{
    RaisedLayout layout{};
    if (clientWidth == 0 || clientHeight == 0 || tile.right <= tile.left || tile.bottom <= tile.top)
    {
        return layout;
    }
    RECT overlay = tile;
    if (overlay.left < 0)
    {
        overlay.left = 0;
    }
    if (overlay.top < 0)
    {
        overlay.top = 0;
    }
    if (overlay.right > static_cast<LONG>(clientWidth))
    {
        overlay.right = static_cast<LONG>(clientWidth);
    }
    if (overlay.bottom > static_cast<LONG>(clientHeight))
    {
        overlay.bottom = static_cast<LONG>(clientHeight);
    }
    if (overlay.right <= overlay.left || overlay.bottom <= overlay.top)
    {
        return layout;
    }
    layout.overlay       = overlay;
    layout.content       = overlay;
    const LONG closeSize = RaisedDipPixels(22, dpi);
    const LONG closePad  = RaisedDipPixels(8, dpi);
    layout.close         = {overlay.right - closePad - closeSize, overlay.top + closePad, overlay.right - closePad, overlay.top + closePad + closeSize};
    const LONG shadow    = RaisedDipPixels(14, dpi);
    if (overlay.right < static_cast<LONG>(clientWidth))
    {
        layout.shadow = {overlay.right, overlay.top, std::min(static_cast<LONG>(clientWidth), overlay.right + shadow), overlay.bottom};
    }
    else if (overlay.left > 0)
    {
        layout.shadow = {std::max(0L, overlay.left - shadow), overlay.top, overlay.left, overlay.bottom};
    }
    return layout;
}

[[nodiscard]] inline LONG InterpolateRaisedCoordinate(LONG start, LONG target, float t) noexcept
{
    const float clamped = t <= 0.0f ? 0.0f : (t >= 1.0f ? 1.0f : t);
    const float inv     = 1.0f - clamped;
    const float eased   = 1.0f - inv * inv * inv;
    const float mixed   = static_cast<float>(start) + static_cast<float>(target - start) * eased;
    return mixed >= 0.0f ? static_cast<LONG>(mixed + 0.5f) : static_cast<LONG>(mixed - 0.5f);
}

[[nodiscard]] inline RECT InterpolateRaisedRect(const RECT& start, const RECT& target, float t) noexcept
{
    return RECT{InterpolateRaisedCoordinate(start.left, target.left, t),
                InterpolateRaisedCoordinate(start.top, target.top, t),
                InterpolateRaisedCoordinate(start.right, target.right, t),
                InterpolateRaisedCoordinate(start.bottom, target.bottom, t)};
}

[[nodiscard]] inline RaisedLayout InterpolateRaisedLayout(const RaisedLayout& start, const RaisedLayout& target, float t) noexcept
{
    RaisedLayout layout{};
    layout.overlay = InterpolateRaisedRect(start.overlay, target.overlay, t);
    layout.content = InterpolateRaisedRect(start.content, target.content, t);
    layout.close   = InterpolateRaisedRect(start.close, target.close, t);
    layout.shadow  = InterpolateRaisedRect(start.shadow, target.shadow, t);
    return layout;
}

[[nodiscard]] inline UINT RaiseSettleDurationMilliseconds(const RECT& from, const RECT& to) noexcept
{
    const LONG travelX   = std::abs((to.right - to.left) - (from.right - from.left)) + std::abs(to.left - from.left);
    const LONG travelY   = std::abs((to.bottom - to.top) - (from.bottom - from.top)) + std::abs(to.top - from.top);
    const float distance = static_cast<float>(std::max(travelX, travelY));
    const UINT rounded   = static_cast<UINT>(distance / 2.8f + 0.5f);
    return std::clamp(rounded, 160U, 240U);
}

inline constexpr BYTE kRaiseOverlayDimAlpha = 148;

[[nodiscard]] inline BYTE InterpolateRaisedAlpha(BYTE start, BYTE target, float t) noexcept
{
    return static_cast<BYTE>(InterpolateRaisedCoordinate(static_cast<LONG>(start), static_cast<LONG>(target), t));
}

[[nodiscard]] inline bool WidgetFillsClient(const RECT& bounds, UINT clientWidth, UINT clientHeight) noexcept
{
    return bounds.left <= 0 && bounds.top <= 0 && bounds.right >= static_cast<LONG>(clientWidth) && bounds.bottom >= static_cast<LONG>(clientHeight);
}

[[nodiscard]] constexpr bool PointInRectInclusive(const RECT& bounds, POINT point) noexcept
{
    return point.x >= bounds.left && point.x < bounds.right && point.y >= bounds.top && point.y < bounds.bottom;
}

[[nodiscard]] inline size_t HitTestTopmostWidget(POINT point, const RECT* bounds, size_t count) noexcept
{
    if (! bounds || count == 0)
    {
        return SIZE_MAX;
    }
    for (size_t index = count; index > 0; --index)
    {
        if (PointInRectInclusive(bounds[index - 1], point))
        {
            return index - 1;
        }
    }
    return SIZE_MAX;
}

[[nodiscard]] constexpr bool IsDoubleActivate(
    ULONGLONG firstTick, POINT first, ULONGLONG secondTick, POINT second, UINT intervalMilliseconds, LONG slopPixels) noexcept
{
    if (secondTick < firstTick || intervalMilliseconds == 0)
    {
        return false;
    }
    if ((secondTick - firstTick) > intervalMilliseconds)
    {
        return false;
    }
    const LONG deltaX = second.x - first.x;
    const LONG deltaY = second.y - first.y;
    const LONG slop   = std::max(slopPixels, 1L);
    return deltaX * deltaX + deltaY * deltaY <= slop * slop;
}

[[nodiscard]] inline bool CanRaiseWidget(const RECT& tileBounds, UINT clientWidth, UINT clientHeight, RedXeRaisedExtent extent) noexcept
{
    return RedXeRaisedExtentIsValid(extent) && clientWidth != 0 && clientHeight != 0 && ! WidgetFillsClient(tileBounds, clientWidth, clientHeight);
}

enum class WidgetRaisePhase : uint8_t
{
    Idle = 0,
    Raising,
    Raised,
    Dismissing,
};

struct WidgetRaiseTickResult final
{
    RaisedLayout layout{};
    BYTE dimAlpha  = 0;
    float progress = 1.0f;
    bool finished  = false;
};

class WidgetRaiseSession final
{
public:
    [[nodiscard]] constexpr WidgetRaisePhase Phase() const noexcept
    {
        return _phase;
    }

    [[nodiscard]] constexpr bool IsOverlayActive() const noexcept
    {
        return _phase != WidgetRaisePhase::Idle;
    }

    [[nodiscard]] constexpr bool IsRaisedForInputAndState() const noexcept
    {
        return _phase == WidgetRaisePhase::Raising || _phase == WidgetRaisePhase::Raised;
    }

    [[nodiscard]] constexpr bool IsSettling() const noexcept
    {
        return _phase == WidgetRaisePhase::Raising || _phase == WidgetRaisePhase::Dismissing;
    }

    [[nodiscard]] constexpr bool IsRaising() const noexcept
    {
        return _phase == WidgetRaisePhase::Raising;
    }

    [[nodiscard]] constexpr bool IsDismissing() const noexcept
    {
        return _phase == WidgetRaisePhase::Dismissing;
    }

    [[nodiscard]] constexpr bool CanDismiss(bool animate) const noexcept
    {
        return animate ? IsRaisedForInputAndState() : IsOverlayActive();
    }

    [[nodiscard]] constexpr size_t WidgetIndex() const noexcept
    {
        return _widgetIndex;
    }

    [[nodiscard]] constexpr const RaisedLayout& Layout() const noexcept
    {
        return _layout;
    }

    [[nodiscard]] constexpr const RECT& Tile() const noexcept
    {
        return _tile;
    }

    [[nodiscard]] constexpr SIZE TargetPixels() const noexcept
    {
        return _targetPixels;
    }

    [[nodiscard]] constexpr BYTE DimAlpha() const noexcept
    {
        return _dimAlpha;
    }

    [[nodiscard]] constexpr bool CloseHovered() const noexcept
    {
        return _closeHovered;
    }

    [[nodiscard]] constexpr const RaisedLayout& SettleTo() const noexcept
    {
        return _settleTo;
    }

    [[nodiscard]] constexpr BYTE DimTo() const noexcept
    {
        return _dimTo;
    }

    constexpr void BeginRaise(size_t widgetIndex, const RECT& tile, SIZE targetPixels, const RaisedLayout& initialLayout) noexcept
    {
        _phase             = WidgetRaisePhase::Raising;
        _widgetIndex       = widgetIndex;
        _tile              = tile;
        _targetPixels      = targetPixels;
        _layout            = initialLayout;
        _dimAlpha          = 0;
        _closeHovered      = false;
        _settleFrom        = {};
        _settleTo          = {};
        _dimFrom           = 0;
        _dimTo             = 0;
        _settleStartQpc    = 0;
        _settleDurationQpc = 0;
    }

    constexpr void SetVisualState(const RaisedLayout& layout, BYTE dimAlpha) noexcept
    {
        _layout   = layout;
        _dimAlpha = dimAlpha;
    }

    constexpr bool SetCloseHovered(bool hovered) noexcept
    {
        if (_closeHovered == hovered)
        {
            return false;
        }
        _closeHovered = hovered;
        return true;
    }

    void BeginSettle(const RaisedLayout& from, const RaisedLayout& to, BYTE dimFrom, BYTE dimTo, bool dismissing, UINT64 nowQpc, UINT64 qpcFrequency) noexcept
    {
        _phase             = dismissing ? WidgetRaisePhase::Dismissing : WidgetRaisePhase::Raising;
        _settleFrom        = from;
        _settleTo          = to;
        _dimFrom           = dimFrom;
        _dimTo             = dimTo;
        _settleStartQpc    = nowQpc;
        _settleDurationQpc = 0;
        if (qpcFrequency != 0)
        {
            const UINT durationMs = RaiseSettleDurationMilliseconds(from.content, to.content);
            _settleDurationQpc    = static_cast<UINT64>(durationMs) * qpcFrequency / 1000ULL;
            if (_settleDurationQpc == 0)
            {
                _settleDurationQpc = qpcFrequency / 10ULL;
            }
        }
    }

    [[nodiscard]] WidgetRaiseTickResult EvaluateTick(bool haveNowQpc, UINT64 nowQpc) const noexcept
    {
        WidgetRaiseTickResult tick{};
        if (haveNowQpc && _settleDurationQpc != 0)
        {
            const UINT64 elapsed = nowQpc - _settleStartQpc;
            tick.progress        = elapsed >= _settleDurationQpc ? 1.0f : static_cast<float>(elapsed) / static_cast<float>(_settleDurationQpc);
        }
        tick.layout   = InterpolateRaisedLayout(_settleFrom, _settleTo, tick.progress);
        tick.dimAlpha = InterpolateRaisedAlpha(_dimFrom, _dimTo, tick.progress);
        tick.finished = tick.progress >= 1.0f;
        return tick;
    }

    constexpr void FinishRaising() noexcept
    {
        if (_phase == WidgetRaisePhase::Raising)
        {
            _phase = WidgetRaisePhase::Raised;
        }
    }

    constexpr void Reset() noexcept
    {
        *this = WidgetRaiseSession{};
    }

private:
    WidgetRaisePhase _phase = WidgetRaisePhase::Idle;
    size_t _widgetIndex     = SIZE_MAX;
    RaisedLayout _layout{};
    RECT _tile{};
    SIZE _targetPixels{};
    BYTE _dimAlpha = 0;
    RaisedLayout _settleFrom{};
    RaisedLayout _settleTo{};
    BYTE _dimFrom             = 0;
    BYTE _dimTo               = 0;
    UINT64 _settleStartQpc    = 0;
    UINT64 _settleDurationQpc = 0;
    bool _closeHovered        = false;
};
