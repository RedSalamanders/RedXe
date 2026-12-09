#include "HostPlugin.Tests.FramePacing.h"
#include "RedXe/FramePacing.h"
#include "RedXe/FrameScheduler.h"

#include <array>
#include <chrono>
#include <iostream>

namespace
{
void Check(bool passed, const wchar_t* name, bool& success) noexcept
{
    std::wcout << (passed ? L"[       OK ] " : L"[  FAILED  ] ") << name << L'\n';
    success = success && passed;
}
} // namespace

void TestContinuousFramePacing(bool& success) noexcept
{
    using namespace std::chrono_literals;
    using Clock = ContinuousFramePacer::Clock;
    HostFrameState settled{true, true, false, false, true, false, false, false, false};
    Check(LimitContinuousFrames(ContinuousFrameRate::Thirty, settled) && ! LimitContinuousFrames(ContinuousFrameRate::Display, settled),
          L"the cap is optional and only limits settled continuous content",
          success);
    const std::array bypass{
        HostFrameState{false, true, false, false, true, false, false, false, false},
        HostFrameState{true, false, false, false, true, false, false, false, false},
        HostFrameState{true, true, true, false, true, false, false, false, false},
        HostFrameState{true, true, false, true, true, false, false, false, false},
        HostFrameState{true, true, false, false, false, false, false, false, false},
        HostFrameState{true, true, false, false, true, true, false, false, false},
        HostFrameState{true, true, false, false, true, false, true, false, false},
        HostFrameState{true, true, false, false, true, false, false, true, false},
        HostFrameState{true, true, false, false, true, false, false, false, true},
    };
    for (const auto& state : bypass)
        Check(
            ! LimitContinuousFrames(ContinuousFrameRate::Thirty, state), L"inactive, static, invalidated, page/overlay/dock motion bypasses the cap", success);
    for (const auto rate : {ContinuousFrameRate::Display, ContinuousFrameRate::Thirty})
    {
        HostFrameState frame = settled;
        PresentationSession session;
        session.locked         = true;
        frame.sessionAvailable = session.Available();
        Check(SelectHostFrameAction(frame) == HostFrameAction::WaitForMessage && ! LimitContinuousFrames(rate, frame),
              L"a lock bypasses both frame waits",
              success);
        session.connected      = false;
        session.locked         = false;
        frame.sessionAvailable = session.Available();
        Check(SelectHostFrameAction(frame) == HostFrameAction::WaitForMessage && ! LimitContinuousFrames(rate, frame),
              L"unlocking during a disconnect leaves both wait paths blocked",
              success);
        session.connected      = true;
        frame.sessionAvailable = session.Available();
        frame.frameInvalidated = true;
        Check(SelectHostFrameAction(frame) == HostFrameAction::Render && ! LimitContinuousFrames(rate, frame),
              L"a current frame is eligible immediately after reconnect",
              success);
        frame.windowCloaked = true;
        Check(SelectHostFrameAction(frame) == HostFrameAction::WaitForMessage, L"a compositor cloak blocks even a dirty frame", success);
        frame.windowCloaked    = false;
        frame.dockHidden       = true;
        frame.frameInvalidated = true;
        Check(SelectHostFrameAction(frame) == HostFrameAction::Render && ! LimitContinuousFrames(rate, frame),
              L"the final hide frame presents its grip without a pacing delay",
              success);
        frame.frameInvalidated = false;
        Check(SelectHostFrameAction(frame) == HostFrameAction::WaitForMessage, L"the hidden grip blocks even with continuous widgets", success);
        frame.dockHidden       = false;
        frame.frameInvalidated = true;
        Check(SelectHostFrameAction(frame) == HostFrameAction::Render && ! LimitContinuousFrames(rate, frame),
              L"a reveal presents immediately after the hidden grip",
              success);
    }
    for (const int hz : {60, 120})
    {
        ContinuousFramePacer pacer;
        int frames = 0;
        for (int tick = 0; tick < hz * 2; ++tick)
        {
            const auto now =
                Clock::time_point{std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds{static_cast<int64_t>(tick) * 1'000'000'000 / hz})};
            if (pacer.Remaining(now) == 0ns)
            {
                ++frames;
                pacer.Presented(now);
            }
        }
        Check(frames == 60, hz == 60 ? L"30 fps uses two display intervals at 60 Hz" : L"30 fps uses four display intervals at 120 Hz", success);
    }
    ContinuousFramePacer pacer;
    const auto zero = Clock::time_point{};
    Check(pacer.Remaining(zero) == 0ns, L"the first continuous frame is immediate", success);
    pacer.Presented(zero);
    pacer.AcceptFrameLatency(7);
    Check(pacer.HasFrameLatency(7) && ! pacer.HasFrameLatency(8) && ! pacer.HasFrameLatency(0),
          L"buffer readiness belongs to one live swap-chain generation",
          success);
    Check(pacer.Remaining(zero + 10ms) > 20ms, L"an unrelated wake retains the monotonic deadline", success);
    Check(pacer.HasFrameLatency(7), L"an unrelated wake retains already-acquired buffer readiness", success);
    Check(pacer.Remaining(zero + 1s) == 0ns, L"a late frame has no queued catch-up work", success);
    pacer.Presented(zero + 1s);
    Check(! pacer.HasFrameLatency(7), L"a present consumes its buffer readiness", success);
    Check(pacer.Remaining(zero + 1s) > 30ms, L"a late present starts one fresh interval", success);
    pacer.AcceptFrameLatency(8);
    pacer.FinishFrame(8, false);
    Check(pacer.HasFrameLatency(8), L"a frame skipped before Present retains its acquired readiness", success);
    pacer.FinishFrame(8, true);
    Check(! pacer.HasFrameLatency(8), L"an actual Present attempt consumes readiness even without a successful present", success);
    pacer.AcceptFrameLatency(8);
    pacer.Reset();
    Check(
        pacer.HasFrameLatency(8) && ! pacer.HasFrameLatency(9), L"hide, resize and pacing changes retain a permit only for the same waitable object", success);
    Check(pacer.Remaining(zero + 1s) == 0ns, L"inactive/recovery reset removes the deadline", success);
    pacer.FinishFrame(9, false);
    Check(! pacer.HasFrameLatency(8) && ! pacer.HasFrameLatency(9), L"a rebuilt swap chain invalidates the old permit", success);

    // Exercise the production timer/message wait without showing or activating any window.
    MSG message{};
    (void)PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    ContinuousFrameWait waiter;
    bool ready = false;
    Check(waiter.Wait(0ns, INFINITE, ready) == S_OK && ready && ! waiter.Handle(), L"immediate work allocates no timer", success);
    constexpr UINT testMessage = WM_APP + 0x703;
    Check(PostThreadMessageW(GetCurrentThreadId(), testMessage, 0, 0) != FALSE, L"the timer test queues its own thread message", success);
    Check(waiter.Wait(1s, INFINITE, ready) == S_OK && ! ready, L"pending input interrupts the continuous wait before expiry", success);
    Check(PeekMessageW(&message, nullptr, testMessage, testMessage, PM_REMOVE) != FALSE, L"the interrupted wait preserves the message for dispatch", success);
    waiter.Cancel();
    const HANDLE reused = waiter.Handle();
    Check(waiter.Wait(1s, 0, ready) == S_OK && ! ready && waiter.Handle() == reused, L"a diagnostic timeout requests no frame and reuses the timer", success);
    waiter.Cancel();
    const auto started = Clock::now();
    Check(waiter.Wait(ContinuousFramePacer::Period, INFINITE, ready) == S_OK && ready && Clock::now() - started >= 30ms && waiter.Handle() == reused,
          L"the production wait blocks until its one-shot deadline without DXGI polling",
          success);
    Check(WaitForSingleObject(waiter.Handle(), 0) == WAIT_TIMEOUT, L"the completed timer is auto-reset and has no periodic signal", success);
    waiter.Reset();
    Check(! waiter.Handle(), L"disabling the cap releases its timer", success);

    // Explicit presentation outcomes separate completed, skipped (e.g. DXGI_STATUS_OCCLUDED), rebuilt, and failed frames.
    const PresentationFollowUp completedThirty = EvaluatePresentationOutcome(PresentationOutcome::Completed, true, ContinuousFrameRate::Thirty, true);
    const PresentationFollowUp completedStatic = EvaluatePresentationOutcome(PresentationOutcome::Completed, true, ContinuousFrameRate::Thirty, false);
    const PresentationFollowUp rebuiltThirty   = EvaluatePresentationOutcome(PresentationOutcome::Rebuilt, false, ContinuousFrameRate::Thirty, true);
    const PresentationFollowUp skippedDirty    = EvaluatePresentationOutcome(PresentationOutcome::Skipped, true, ContinuousFrameRate::Thirty, true);
    const PresentationFollowUp skippedClean    = EvaluatePresentationOutcome(PresentationOutcome::Skipped, false, ContinuousFrameRate::Display, false);
    const PresentationFollowUp failedFrame     = EvaluatePresentationOutcome(PresentationOutcome::Failed, true, ContinuousFrameRate::Thirty, true);
    Check(! completedThirty.nextFrameInvalidated && completedThirty.refreshScheduledDeadline && completedThirty.advanceContinuousPacer &&
              ! completedThirty.waitForMessageBeforeRetry && ! completedStatic.advanceContinuousPacer && rebuiltThirty.nextFrameInvalidated &&
              ! rebuiltThirty.refreshScheduledDeadline && ! rebuiltThirty.advanceContinuousPacer && ! rebuiltThirty.waitForMessageBeforeRetry &&
              skippedDirty.nextFrameInvalidated && ! skippedDirty.refreshScheduledDeadline && ! skippedDirty.advanceContinuousPacer &&
              skippedDirty.waitForMessageBeforeRetry && ! skippedClean.nextFrameInvalidated && skippedClean.waitForMessageBeforeRetry &&
              failedFrame.nextFrameInvalidated && ! failedFrame.refreshScheduledDeadline && ! failedFrame.advanceContinuousPacer &&
              ! failedFrame.waitForMessageBeforeRetry,
          L"presentation outcomes map completed, rebuilt, skipped, and failed follow-up actions explicitly",
          success);

    // Admission gating and skipped->resume->completed transitions preserve pending invalidation and never advance pacing prematurely.
    ContinuousFramePacer sessionPacer;
    const auto t0 = Clock::time_point{100ms};
    HostFrameState sessionFrame{true, true, false, false, true, true, false, false, false, true};
    Check(SelectHostFrameAction(HostFrameState{false, true, false, false, true, true, false, false, false, true}) == HostFrameAction::WaitForMessage &&
              SelectHostFrameAction(HostFrameState{true, true, true, false, true, true, false, false, false, true}) == HostFrameAction::WaitForMessage &&
              SelectHostFrameAction(HostFrameState{true, true, false, true, true, true, false, false, false, true}) == HostFrameAction::WaitForMessage &&
              SelectHostFrameAction(HostFrameState{true, true, false, false, true, true, false, false, false, false}) == HostFrameAction::WaitForMessage,
          L"hidden, suspended, cloaked, and unavailable session states block frame admission",
          success);
    const PresentationFollowUp occludedFollowUp = EvaluatePresentationOutcome(
        PresentationOutcome::Skipped, sessionFrame.frameInvalidated, ContinuousFrameRate::Thirty, sessionFrame.continuousFramesRequired);
    sessionFrame.frameInvalidated = occludedFollowUp.nextFrameInvalidated;
    if (! occludedFollowUp.advanceContinuousPacer)
    {
        sessionPacer.Reset();
    }
    const bool afterSkipStillInvalidated = sessionFrame.frameInvalidated && sessionPacer.Remaining(t0) == 0ns && occludedFollowUp.waitForMessageBeforeRetry &&
                                           SelectHostFrameAction(sessionFrame) == HostFrameAction::Render;
    const PresentationFollowUp resumedFollowUp = EvaluatePresentationOutcome(
        PresentationOutcome::Completed, sessionFrame.frameInvalidated, ContinuousFrameRate::Thirty, sessionFrame.continuousFramesRequired);
    sessionFrame.frameInvalidated = resumedFollowUp.nextFrameInvalidated;
    if (resumedFollowUp.advanceContinuousPacer)
    {
        sessionPacer.Presented(t0);
    }
    Check(afterSkipStillInvalidated && ! sessionFrame.frameInvalidated && resumedFollowUp.refreshScheduledDeadline && sessionPacer.Remaining(t0 + 10ms) > 0ns,
          L"skipped presentation preserves pending invalidation without advancing pacing until a completed presentation",
          success);
}
