#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <windows.h>

[[nodiscard]] inline LONG PageSwipeThresholdPixels(UINT dpi) noexcept
{
    const int scaleDpi = dpi == 0 ? USER_DEFAULT_SCREEN_DPI : static_cast<int>(dpi);
    return MulDiv(16, scaleDpi, USER_DEFAULT_SCREEN_DPI);
}

[[nodiscard]] inline LONG PageSwipeFlickSpeedPixelsPerSecond(UINT dpi) noexcept
{
    const int scaleDpi = dpi == 0 ? USER_DEFAULT_SCREEN_DPI : static_cast<int>(dpi);
    return MulDiv(2200, scaleDpi, USER_DEFAULT_SCREEN_DPI);
}

inline constexpr uint32_t kPageSwipeMinFingerCount = 2;
inline constexpr uint32_t kPageSwipeMaxFingerCount = 3;

[[nodiscard]] constexpr bool PageSwipeAcceptsFingerCount(uint32_t fingers) noexcept
{
    return fingers >= kPageSwipeMinFingerCount && fingers <= kPageSwipeMaxFingerCount;
}

// A second or third finger may begin tracking, but it must not cancel a captured widget
// gesture until the pan locks horizontally. Overlapping double-taps are not a page swipe.
[[nodiscard]] constexpr bool PageSwipeStealsWidgetGesture(bool panLocked) noexcept
{
    return panLocked;
}

[[nodiscard]] constexpr bool PageSwipeLocksHorizontal(LONG deltaX, LONG deltaY, LONG threshold) noexcept
{
    const LONG absX = deltaX < 0 ? -deltaX : deltaX;
    const LONG absY = deltaY < 0 ? -deltaY : deltaY;
    return absX >= threshold && absX > absY;
}

[[nodiscard]] constexpr bool PageSwipeRejectsAsVertical(LONG deltaX, LONG deltaY, LONG threshold) noexcept
{
    const LONG absX = deltaX < 0 ? -deltaX : deltaX;
    const LONG absY = deltaY < 0 ? -deltaY : deltaY;
    return absY >= threshold && absY >= absX;
}

[[nodiscard]] constexpr bool PageSwipeBlocksDirection(LONG offset, bool wrapPages, bool atFirst, bool atLast) noexcept
{
    if (wrapPages || offset == 0)
    {
        return false;
    }
    return (offset > 0 && atFirst) || (offset < 0 && atLast);
}

[[nodiscard]] inline LONG ApplyPageEdgeResistance(LONG offset, LONG pageWidth, bool blocked) noexcept
{
    if (pageWidth <= 0)
    {
        return 0;
    }
    const LONG clamped = std::clamp(offset, -pageWidth, pageWidth);
    if (! blocked)
    {
        return clamped;
    }
    const LONG limit = std::max(pageWidth / 8, 1L);
    return std::clamp(clamped / 4, -limit, limit);
}

[[nodiscard]] constexpr int PageSwipeDirection(LONG offset) noexcept
{
    if (offset < 0)
    {
        return 1;
    }
    if (offset > 0)
    {
        return -1;
    }
    return 0;
}

[[nodiscard]] constexpr LONG PageSwipeCommitDistance(LONG pageWidth) noexcept
{
    return pageWidth > 0 ? pageWidth / 4 : 0;
}

[[nodiscard]] inline bool ShouldCommitPageSwipe(
    LONG offset, LONG pageWidth, float velocityPxPerSec, UINT dpi, bool wrapPages, bool atFirst, bool atLast) noexcept
{
    if (pageWidth <= 0 || offset == 0 || PageSwipeBlocksDirection(offset, wrapPages, atFirst, atLast))
    {
        return false;
    }

    const LONG distance = offset < 0 ? -offset : offset;
    if (distance >= PageSwipeCommitDistance(pageWidth))
    {
        return true;
    }

    const float directedVelocity = offset < 0 ? -velocityPxPerSec : velocityPxPerSec;
    return directedVelocity >= static_cast<float>(PageSwipeFlickSpeedPixelsPerSecond(dpi));
}

[[nodiscard]] constexpr float EaseOutCubic(float t) noexcept
{
    if (t <= 0.0f)
    {
        return 0.0f;
    }
    if (t >= 1.0f)
    {
        return 1.0f;
    }
    const float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

[[nodiscard]] inline LONG InterpolatePageOffset(LONG start, LONG target, float t) noexcept
{
    const float eased = EaseOutCubic(t);
    const float mixed = static_cast<float>(start) + static_cast<float>(target - start) * eased;
    return mixed >= 0.0f ? static_cast<LONG>(mixed + 0.5f) : static_cast<LONG>(mixed - 0.5f);
}

[[nodiscard]] inline UINT PageSettleDurationMilliseconds(LONG remaining, float velocityPxPerSec) noexcept
{
    const float distance     = std::fabs(static_cast<float>(remaining));
    const float speed        = std::max(std::fabs(velocityPxPerSec), 1400.0f);
    const float milliseconds = distance / speed * 1000.0f;
    const UINT rounded       = static_cast<UINT>(milliseconds + 0.5f);
    return std::clamp(rounded, 140U, 280U);
}

enum class PageSwipePhase : uint8_t
{
    Idle = 0,
    Tracking,
    Panning,
    WaitingForConstruction,
    Settling,
};

struct PageSwipeTouch final
{
    UINT32 id     = 0;
    LONG startX   = 0;
    LONG startY   = 0;
    LONG x        = 0;
    LONG y        = 0;
    bool captured = false;
};

class PageSwipeController final
{
public:
    static constexpr uint32_t kMaximumTouches = 3;

    [[nodiscard]] constexpr PageSwipePhase Phase() const noexcept
    {
        return _phase;
    }

    [[nodiscard]] constexpr bool IsIdle() const noexcept
    {
        return _phase == PageSwipePhase::Idle;
    }

    [[nodiscard]] constexpr bool IsTracking() const noexcept
    {
        return _phase == PageSwipePhase::Tracking;
    }

    [[nodiscard]] constexpr bool IsPanning() const noexcept
    {
        return _phase == PageSwipePhase::Panning;
    }

    [[nodiscard]] constexpr bool IsWaitingForConstruction() const noexcept
    {
        return _phase == PageSwipePhase::WaitingForConstruction;
    }

    [[nodiscard]] constexpr bool IsSettling() const noexcept
    {
        return _phase == PageSwipePhase::Settling;
    }

    [[nodiscard]] constexpr bool IsSettleTickActive() const noexcept
    {
        return _phase == PageSwipePhase::WaitingForConstruction || _phase == PageSwipePhase::Settling;
    }

    [[nodiscard]] constexpr bool IsPointerActive() const noexcept
    {
        return _phase == PageSwipePhase::Tracking || _phase == PageSwipePhase::Panning;
    }

    [[nodiscard]] constexpr bool PointerCaptured() const noexcept
    {
        return _pointerCaptured;
    }

    [[nodiscard]] constexpr bool HasStagedTransition() const noexcept
    {
        return _transitionDirection != 0 || _stagePendingDirection != 0;
    }

    [[nodiscard]] constexpr bool IsInProgress() const noexcept
    {
        return _phase != PageSwipePhase::Idle || HasStagedTransition() || _currentOffset != 0;
    }

    [[nodiscard]] constexpr bool RequiresContinuousFrames() const noexcept
    {
        return IsInProgress() && _phase != PageSwipePhase::WaitingForConstruction;
    }

    [[nodiscard]] constexpr bool BlocksActions() const noexcept
    {
        return IsInProgress();
    }

    [[nodiscard]] constexpr uint32_t TouchCount() const noexcept
    {
        return _touchCount;
    }

    [[nodiscard]] constexpr const std::array<PageSwipeTouch, kMaximumTouches>& Touches() const noexcept
    {
        return _touches;
    }

    [[nodiscard]] constexpr std::array<PageSwipeTouch, kMaximumTouches>& Touches() noexcept
    {
        return _touches;
    }

    [[nodiscard]] constexpr LONG CurrentOffset() const noexcept
    {
        return _currentOffset;
    }

    constexpr void SetCurrentOffset(LONG offset) noexcept
    {
        _currentOffset = offset;
    }

    [[nodiscard]] constexpr float VelocityPxPerSec() const noexcept
    {
        return _velocityPxPerSec;
    }

    constexpr void SetVelocityPxPerSec(float velocityPxPerSec) noexcept
    {
        _velocityPxPerSec = velocityPxPerSec;
    }

    [[nodiscard]] constexpr int TransitionDirection() const noexcept
    {
        return _transitionDirection;
    }

    constexpr void SetTransitionDirection(int direction) noexcept
    {
        _transitionDirection = direction;
    }

    [[nodiscard]] constexpr int StagePendingDirection() const noexcept
    {
        return _stagePendingDirection;
    }

    constexpr void SetStagePendingDirection(int direction) noexcept
    {
        _stagePendingDirection = direction;
    }

    [[nodiscard]] constexpr uint64_t ConstructionDeadlineTick() const noexcept
    {
        return _constructionDeadlineTick;
    }

    [[nodiscard]] constexpr bool SettleCommit() const noexcept
    {
        return _settleCommit;
    }

    [[nodiscard]] constexpr LONG SettleStart() const noexcept
    {
        return _settleStart;
    }

    [[nodiscard]] constexpr LONG SettleTarget() const noexcept
    {
        return _settleTarget;
    }

    [[nodiscard]] constexpr UINT64 SettleStartQpc() const noexcept
    {
        return _settleStartQpc;
    }

    [[nodiscard]] constexpr UINT64 SettleDurationQpc() const noexcept
    {
        return _settleDurationQpc;
    }

    [[nodiscard]] bool ContainsTouch(UINT32 pointerId) const noexcept
    {
        for (uint32_t index = 0; index < _touchCount; ++index)
        {
            if (_touches[index].id == pointerId)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] LONG TouchDeltaX() const noexcept
    {
        if (_touchCount == 0)
        {
            return 0;
        }
        LONG total = 0;
        for (uint32_t index = 0; index < _touchCount; ++index)
        {
            total += _touches[index].x - _touches[index].startX;
        }
        return total / static_cast<LONG>(_touchCount);
    }

    [[nodiscard]] LONG TouchDeltaY() const noexcept
    {
        if (_touchCount == 0)
        {
            return 0;
        }
        LONG total = 0;
        for (uint32_t index = 0; index < _touchCount; ++index)
        {
            total += _touches[index].y - _touches[index].startY;
        }
        return total / static_cast<LONG>(_touchCount);
    }

    void UpdateTouchPosition(UINT32 pointerId, POINT client) noexcept
    {
        for (uint32_t index = 0; index < _touchCount; ++index)
        {
            if (_touches[index].id == pointerId)
            {
                _touches[index].x = client.x;
                _touches[index].y = client.y;
                break;
            }
        }
    }

    void UpdateVelocityFromCentroid(UINT64 qpc, UINT64 qpcFrequency) noexcept
    {
        if (_touchCount == 0)
        {
            return;
        }
        LONG centroidX = 0;
        for (uint32_t index = 0; index < _touchCount; ++index)
        {
            centroidX += _touches[index].x;
        }
        centroidX /= static_cast<LONG>(_touchCount);
        if (_pointerQpc != 0 && qpc > _pointerQpc && qpcFrequency != 0)
        {
            const double dt = static_cast<double>(qpc - _pointerQpc) / static_cast<double>(qpcFrequency);
            if (dt > 0.0005 && dt < 0.08)
            {
                const float instant = static_cast<float>(static_cast<double>(centroidX - _centroidX) / dt);
                _velocityPxPerSec   = _velocityPxPerSec * 0.55f + instant * 0.45f;
            }
        }
        _centroidX  = centroidX;
        _pointerQpc = qpc;
    }

    void Reset() noexcept
    {
        *this = PageSwipeController{};
    }

    void ClearTransitionState() noexcept
    {
        _constructionDeadlineTick = 0;
        _transitionDirection      = 0;
        _stagePendingDirection    = 0;
        if (_phase == PageSwipePhase::WaitingForConstruction)
        {
            _phase        = PageSwipePhase::Idle;
            _settleCommit = false;
        }
    }

    void CompletePromotion() noexcept
    {
        _transitionDirection   = 0;
        _stagePendingDirection = 0;
        _currentOffset         = 0;
        _settleCommit          = false;
    }

    void BeginOrUpdatePointerGesture(const UINT32* ids, const POINT* positions, uint32_t count, UINT64 pointerQpc) noexcept
    {
        const bool grabbingSettle = (_phase == PageSwipePhase::Settling) || _currentOffset != 0;
        if (! IsPointerActive())
        {
            if (_phase == PageSwipePhase::Settling)
            {
                _phase = _currentOffset != 0 ? PageSwipePhase::Panning : PageSwipePhase::Tracking;
            }
            else
            {
                _phase = PageSwipePhase::Tracking;
                if (! grabbingSettle)
                {
                    _currentOffset = 0;
                    _settleCommit  = false;
                }
            }
        }
        AdoptTouches(ids, positions, count, grabbingSettle);
        _pointerQpc       = pointerQpc;
        _velocityPxPerSec = 0.0f;
        _pointerCaptured  = false;
    }

    void UpdateRemainingTouches(const UINT32* ids, const POINT* positions, uint32_t count) noexcept
    {
        AdoptTouches(ids, positions, count, false);
    }

    void LockPan(bool capturedAny) noexcept
    {
        _phase           = PageSwipePhase::Panning;
        _pointerCaptured = capturedAny;
    }

    void RejectVertical() noexcept
    {
        _touches         = {};
        _touchCount      = 0;
        _pointerCaptured = false;
        _phase           = PageSwipePhase::Idle;
        // Preserve _settleCommit when _currentOffset != 0 || _transitionDirection != 0 so ResumePageSettleIfNeeded
        // finishes an interrupted settle; clear any stray commit when already at rest.
        if (_currentOffset == 0 && _transitionDirection == 0)
        {
            _settleCommit = false;
        }
    }

    [[nodiscard]] bool ReleasePointerOnUp() noexcept
    {
        const bool wasPanning = _phase == PageSwipePhase::Panning;
        _touches              = {};
        _touchCount           = 0;
        _pointerCaptured      = false;
        _phase                = PageSwipePhase::Idle;
        if (! wasPanning && _currentOffset == 0 && _transitionDirection == 0)
        {
            _settleCommit = false;
        }
        return wasPanning;
    }

    void BeginSettle(
        LONG targetOffset, bool commit, bool waitingForConstruction, uint64_t constructionDeadlineTick, UINT64 nowQpc, UINT64 qpcFrequency) noexcept
    {
        _settleCommit             = commit;
        _settleStart              = _currentOffset;
        _settleTarget             = targetOffset;
        _constructionDeadlineTick = waitingForConstruction ? constructionDeadlineTick : 0;
        _phase                    = waitingForConstruction ? PageSwipePhase::WaitingForConstruction : PageSwipePhase::Settling;
        _settleStartQpc           = nowQpc;
        const UINT durationMs     = PageSettleDurationMilliseconds(targetOffset - _currentOffset, _velocityPxPerSec);
        _settleDurationQpc        = static_cast<UINT64>(durationMs) * qpcFrequency / 1000ULL;
        if (_settleDurationQpc == 0)
        {
            _settleDurationQpc = qpcFrequency / 10ULL;
        }
    }

    void PromoteConstructionReady(UINT64 nowQpc) noexcept
    {
        _phase                    = PageSwipePhase::Settling;
        _constructionDeadlineTick = 0;
        _settleStartQpc           = nowQpc;
    }

    [[nodiscard]] LONG InterpolateSettleOffset(UINT64 nowQpc, float& progressOut) const noexcept
    {
        progressOut = 1.0f;
        if (_settleDurationQpc != 0)
        {
            const UINT64 elapsed = nowQpc - _settleStartQpc;
            progressOut          = elapsed >= _settleDurationQpc ? 1.0f : static_cast<float>(elapsed) / static_cast<float>(_settleDurationQpc);
        }
        return InterpolatePageOffset(_settleStart, _settleTarget, progressOut);
    }

    void CompleteSettle() noexcept
    {
        _phase                    = PageSwipePhase::Idle;
        _settleCommit             = false;
        _constructionDeadlineTick = 0;
    }

private:
    void AdoptTouches(const UINT32* ids, const POINT* positions, uint32_t count, bool grabbingSettle) noexcept
    {
        count = std::min(count, kMaximumTouches);
        std::array<PageSwipeTouch, kMaximumTouches> next{};
        for (uint32_t index = 0; index < count; ++index)
        {
            next[index].id = ids[index];
            next[index].x  = positions[index].x;
            next[index].y  = positions[index].y;
            bool found     = false;
            for (uint32_t existing = 0; existing < _touchCount; ++existing)
            {
                if (_touches[existing].id == ids[index])
                {
                    next[index].startX   = _touches[existing].startX;
                    next[index].startY   = _touches[existing].startY;
                    next[index].captured = _touches[existing].captured;
                    found                = true;
                    break;
                }
            }
            if (! found)
            {
                next[index].startX = grabbingSettle ? positions[index].x - _currentOffset : positions[index].x;
                next[index].startY = positions[index].y;
            }
        }
        _touches    = next;
        _touchCount = count;
        if (count > 0)
        {
            LONG x = 0;
            for (uint32_t index = 0; index < count; ++index)
            {
                x += positions[index].x;
            }
            _centroidX = x / static_cast<LONG>(count);
        }
        else
        {
            _centroidX = 0;
        }
    }

    PageSwipePhase _phase   = PageSwipePhase::Idle;
    UINT64 _pointerQpc      = 0;
    float _velocityPxPerSec = 0.0f;
    std::array<PageSwipeTouch, kMaximumTouches> _touches{};
    uint32_t _touchCount               = 0;
    LONG _centroidX                    = 0;
    LONG _currentOffset                = 0;
    bool _pointerCaptured              = false;
    uint64_t _constructionDeadlineTick = 0;
    bool _settleCommit                 = false;
    LONG _settleStart                  = 0;
    LONG _settleTarget                 = 0;
    UINT64 _settleStartQpc             = 0;
    UINT64 _settleDurationQpc          = 0;
    int _stagePendingDirection         = 0;
    int _transitionDirection           = 0;
};
