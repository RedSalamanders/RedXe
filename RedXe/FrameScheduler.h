#pragma once

#include <chrono>
#include <cstdint>

enum class ContinuousFrameRate : uint32_t
{
    Display,
    Thirty,
};

enum class HostFrameAction
{
    WaitForMessage,
    Render,
};

enum class PresentationOutcome : uint8_t
{
    Completed = 0,
    Skipped,
    Rebuilt,
    Failed,
};

struct PresentationFollowUp final
{
    bool nextFrameInvalidated      = false;
    bool refreshScheduledDeadline  = false;
    bool advanceContinuousPacer    = false;
    bool waitForMessageBeforeRetry = false;
};

[[nodiscard]] constexpr PresentationFollowUp EvaluatePresentationOutcome(PresentationOutcome outcome,
                                                                         bool frameInvalidated,
                                                                         ContinuousFrameRate rate,
                                                                         bool continuousFramesRequired) noexcept
{
    switch (outcome)
    {
        case PresentationOutcome::Completed:
            return {
                .nextFrameInvalidated      = false,
                .refreshScheduledDeadline  = true,
                .advanceContinuousPacer    = (rate == ContinuousFrameRate::Thirty && continuousFramesRequired),
                .waitForMessageBeforeRetry = false,
            };
        case PresentationOutcome::Rebuilt:
            return {
                .nextFrameInvalidated      = true,
                .refreshScheduledDeadline  = false,
                .advanceContinuousPacer    = false,
                .waitForMessageBeforeRetry = false,
            };
        case PresentationOutcome::Skipped:
            return {
                .nextFrameInvalidated      = frameInvalidated,
                .refreshScheduledDeadline  = false,
                .advanceContinuousPacer    = false,
                .waitForMessageBeforeRetry = true,
            };
        case PresentationOutcome::Failed:
        default:
            return {
                .nextFrameInvalidated      = frameInvalidated,
                .refreshScheduledDeadline  = false,
                .advanceContinuousPacer    = false,
                .waitForMessageBeforeRetry = false,
            };
    }
}

struct PresentationSession final
{
    bool connected = true;
    bool locked    = false;

    [[nodiscard]] constexpr bool Available() const noexcept
    {
        return connected && ! locked;
    }
};

struct HostFrameState final
{
    bool windowVisible            = false;
    bool displayPoweredOn         = false;
    bool rendererSuspended        = true;
    bool windowCloaked            = false;
    bool continuousFramesRequired = false;
    bool frameInvalidated         = true;
    // Follow-finger pan, settle, or a staged neighbor. A visible host paces these frames with presentation.
    bool pageNavigationActive = false;
    // Raise or dismiss settle. Same presentation-paced rule as a page swipe; settled overlay chrome does not keep
    // presenting on its own.
    bool overlayMotionActive = false;
    // Autohide dock collapsed to its peek strip: exactly one grip frame after each hide (the invalidation), then the
    // host blocks like a minimized window regardless of continuous widgets or scheduled frames.
    bool dockHidden       = false;
    bool sessionAvailable = true;
};

[[nodiscard]] constexpr HostFrameAction SelectHostFrameAction(const HostFrameState& state) noexcept
{
    if (! state.windowVisible || ! state.displayPoweredOn || state.rendererSuspended || state.windowCloaked || ! state.sessionAvailable)
    {
        return HostFrameAction::WaitForMessage;
    }
    if (state.dockHidden)
    {
        return state.frameInvalidated ? HostFrameAction::Render : HostFrameAction::WaitForMessage;
    }
    if (! state.continuousFramesRequired && ! state.frameInvalidated && ! state.pageNavigationActive && ! state.overlayMotionActive)
    {
        return HostFrameAction::WaitForMessage;
    }
    return HostFrameAction::Render;
}

[[nodiscard]] constexpr bool LimitContinuousFrames(ContinuousFrameRate rate, const HostFrameState& state) noexcept
{
    return rate == ContinuousFrameRate::Thirty && state.continuousFramesRequired && ! state.frameInvalidated && ! state.pageNavigationActive &&
           ! state.overlayMotionActive && ! state.dockHidden && SelectHostFrameAction(state) == HostFrameAction::Render;
}

// A monotonic deadline independent of the panel's refresh rate. Late frames start a fresh interval: no catch-up burst.
class ContinuousFramePacer final
{
public:
    using Clock                  = std::chrono::steady_clock;
    static constexpr auto Period = std::chrono::nanoseconds{1'000'000'000 / 30};

    void Presented(Clock::time_point now) noexcept
    {
        _deadline               = now + std::chrono::duration_cast<Clock::duration>(Period);
        _frameLatencyGeneration = 0;
    }

    void Reset() noexcept
    {
        _deadline = {};
    }

    // Readiness survives a skipped frame, deadline cancellation, visibility, and pacing-mode changes.
    // Resize retains the swap chain's waitable object. Only replacing that object changes this generation.
    void AcceptFrameLatency(uint64_t generation) noexcept
    {
        _frameLatencyGeneration = generation;
    }

    [[nodiscard]] bool HasFrameLatency(uint64_t generation) const noexcept
    {
        return generation != 0 && _frameLatencyGeneration == generation;
    }

    void ConsumeFrameLatency() noexcept
    {
        _frameLatencyGeneration = 0;
    }

    void FinishFrame(uint64_t currentGeneration, bool presentAttempted) noexcept
    {
        if (presentAttempted || _frameLatencyGeneration != currentGeneration)
            ConsumeFrameLatency();
    }

    [[nodiscard]] std::chrono::nanoseconds Remaining(Clock::time_point now) const noexcept
    {
        return now < _deadline ? std::chrono::duration_cast<std::chrono::nanoseconds>(_deadline - now) : std::chrono::nanoseconds::zero();
    }

private:
    Clock::time_point _deadline{};
    uint64_t _frameLatencyGeneration = 0;
};
static_assert(sizeof(ContinuousFramePacer) == 16);
