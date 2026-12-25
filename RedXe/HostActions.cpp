#include "HostActions.h"

#include "Actions/ActionTargets.h"
#include "Actions/WindowSelector.h"
#include "HostActionCatalog.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <powrprof.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

namespace HostActions
{
namespace
{
using namespace RedXeActions;

enum class HoldPhase : uint8_t
{
    Idle = 0,
    Held,
    RetryingRelease,
    Expired,
};

// One input pressed by keys.down or mouse.down. `due` is its release deadline, or the next retry of a release that
// SendInput refused. `Expired` marks a hold the deadline released, so the matching `up` that follows injects nothing.
struct Hold final
{
    ULONGLONG due           = 0;
    uint32_t failedReleases = 0;
    HoldPhase phase         = HoldPhase::Idle;
    bool deviceAccess       = false;

    [[nodiscard]] constexpr bool IsActive() const noexcept
    {
        return phase == HoldPhase::Held || phase == HoldPhase::RetryingRelease;
    }
};

// UI-thread state: the main window, the log, the discovered XENEON, the counters, and whatever keys.down / mouse.down
// left pressed. The chord and button identify the hold's own `up`, and stay recorded after their release so that of an
// expired hold is still recognized.
HWND g_hostWindow = nullptr;
IRedXeHost* g_log = nullptr;
RECT g_xeneonBounds{};
bool g_xeneonFound = false;
#if defined(ENABLE_TESTS)
Counters g_counters{};
#endif
KeyChord g_heldChord{};
Hold g_chord{};
uint32_t g_heldMouseFlags = 0;
DWORD g_heldMouseData     = 0;
Hold g_mouse{};

enum class PendingSequencePhase : uint8_t
{
    Idle = 0,
    Draining,
    WaitingTimer,
};

struct WindowTarget final
{
    HWND window     = nullptr;
    DWORD threadId  = 0;
    DWORD processId = 0;

    [[nodiscard]] bool operator==(const WindowTarget&) const noexcept = default;
};

struct PendingSequence final
{
    ChordSequence sequence{};
    WindowTarget target{};
    std::chrono::steady_clock::time_point deadline{};
    uint32_t nextIndex         = 0;
    PendingSequencePhase phase = PendingSequencePhase::Idle;
    bool deviceAccess          = false;
    HWND armedWindow           = nullptr;
};

PendingSequence g_sequence{};

#if defined(ENABLE_TESTS) && defined(REDXE_HOST_PLUGIN_TESTS)
HRESULT g_injectionFailure = S_OK;
InjectionLog g_injectionLog{};
TestSeam g_testSeam{};
bool g_hasTestSeam = false;
#endif

[[nodiscard]] HWND GetCurrentForegroundWindow() noexcept
{
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (g_hasTestSeam && g_testSeam.getForeground)
    {
        return g_testSeam.getForeground();
    }
#endif
    return ::GetForegroundWindow();
}

[[nodiscard]] WindowTarget ReadWindowTarget(HWND window) noexcept
{
    if (! window)
    {
        return {};
    }
    DWORD processId = 0;
    DWORD threadId  = 0;
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (g_hasTestSeam && g_testSeam.windowThreadProcessId)
    {
        threadId = g_testSeam.windowThreadProcessId(window, &processId);
    }
    else
#endif
    {
        threadId = GetWindowThreadProcessId(window, &processId);
    }
    return threadId != 0 && processId != 0 ? WindowTarget{window, threadId, processId} : WindowTarget{};
}

[[nodiscard]] bool IsTargetForeground(const WindowTarget& target) noexcept
{
    return target.window && GetCurrentForegroundWindow() == target.window && ReadWindowTarget(target.window) == target;
}

[[nodiscard]] std::chrono::steady_clock::time_point SequenceNow() noexcept
{
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (g_hasTestSeam && g_testSeam.sequenceNow)
    {
        return g_testSeam.sequenceNow();
    }
#endif
    return std::chrono::steady_clock::now();
}

[[nodiscard]] bool StartSequenceTimer(HWND window, UINT delay) noexcept
{
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (g_hasTestSeam && g_testSeam.setSequenceTimer)
    {
        return g_testSeam.setSequenceTimer(window, delay);
    }
#endif
    return SetTimer(window, kSequenceTimerId, delay, nullptr) != 0;
}

[[nodiscard]] bool RequestForegroundWindow(HWND window) noexcept
{
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (g_hasTestSeam && g_testSeam.setForeground)
    {
        return g_testSeam.setForeground(window);
    }
#endif
    if (IsIconic(window) != FALSE)
    {
        (void)ShowWindow(window, SW_RESTORE);
    }
    return ::SetForegroundWindow(window) != FALSE;
}

[[nodiscard]] bool SelectFirstWindow(const WindowSelector& selector, HWND& outWindow) noexcept
{
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (g_hasTestSeam && g_testSeam.selectWindow)
    {
        return g_testSeam.selectWindow(selector, outWindow) && outWindow != nullptr;
    }
#endif
    SelectedWindows selected{};
    if (! SelectWindows(selector, false, selected) || selected.count == 0)
    {
        outWindow = nullptr;
        return false;
    }
    outWindow = selected.windows[0];
    return outWindow != nullptr;
}

#if defined(ENABLE_TESTS)
void CountExecution(const RedXeActionDescriptor& descriptor) noexcept
{
    ++g_counters.executed;
    strncpy_s(g_counters.lastAction.data(), g_counters.lastAction.size(), descriptor.name, _TRUNCATE);
}
#endif

[[nodiscard]] bool ContainsIgnoreCase(const wchar_t* haystack, const wchar_t* needle) noexcept
{
    const size_t needleLength   = wcslen(needle);
    const size_t haystackLength = wcslen(haystack);
    if (needleLength == 0 || needleLength > haystackLength)
    {
        return false;
    }
    for (size_t offset = 0; offset + needleLength <= haystackLength; ++offset)
    {
        if (CompareStringOrdinal(haystack + offset, static_cast<int>(needleLength), needle, static_cast<int>(needleLength), TRUE) == CSTR_EQUAL)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool Utf8ToWide(std::string_view text, wchar_t* buffer, int capacity) noexcept
{
    if (! buffer || capacity <= 0)
    {
        return false;
    }
    buffer[0] = L'\0';
    if (text.empty())
    {
        return true;
    }
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), buffer, capacity - 1);
    if (written <= 0)
    {
        return false;
    }
    buffer[written] = L'\0';
    return true;
}

[[nodiscard]] UINT DispatchSendInput(uint32_t count, const INPUT* inputs) noexcept
{
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (g_hasTestSeam && g_testSeam.sendInput)
    {
        return g_testSeam.sendInput(count, inputs);
    }
#endif
    return ::SendInput(count, const_cast<INPUT*>(inputs), sizeof(INPUT));
}

void ReleasePartiallySentKeys(const INPUT* sentInputs, uint32_t sentCount) noexcept
{
    std::array<INPUT, kMaximumInputBatch> pressed{};
    uint32_t pressedCount = 0;
    for (uint32_t i = 0; i < sentCount; ++i)
    {
        const INPUT& item = sentInputs[i];
        if (item.type != INPUT_KEYBOARD)
        {
            continue;
        }
        const bool isKeyUp    = (item.ki.dwFlags & KEYEVENTF_KEYUP) != 0;
        const bool isExtended = (item.ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0;
        if (! isKeyUp)
        {
            bool alreadyPressed = false;
            for (uint32_t j = 0; j < pressedCount; ++j)
            {
                const bool pExt = (pressed[j].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0;
                if (pressed[j].ki.wVk == item.ki.wVk && pressed[j].ki.wScan == item.ki.wScan && pExt == isExtended)
                {
                    alreadyPressed = true;
                    break;
                }
            }
            if (! alreadyPressed && pressedCount < pressed.size())
            {
                pressed[pressedCount++] = item;
            }
        }
        else
        {
            for (uint32_t j = pressedCount; j > 0; --j)
            {
                const uint32_t idx = j - 1;
                const bool pExt    = (pressed[idx].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0;
                if (pressed[idx].ki.wVk == item.ki.wVk && pressed[idx].ki.wScan == item.ki.wScan && pExt == isExtended)
                {
                    for (uint32_t k = idx + 1; k < pressedCount; ++k)
                    {
                        pressed[k - 1] = pressed[k];
                    }
                    --pressedCount;
                    break;
                }
            }
        }
    }
    if (pressedCount == 0)
    {
        return;
    }
    std::array<INPUT, kMaximumInputBatch> releases{};
    for (uint32_t i = 0; i < pressedCount; ++i)
    {
        INPUT release = pressed[pressedCount - 1 - i];
        release.ki.dwFlags |= KEYEVENTF_KEYUP;
        releases[i] = release;
    }
#if defined(ENABLE_TESTS)
    g_counters.injectedInputs += pressedCount;
#endif
#if defined(REDXE_HOST_PLUGIN_TESTS)
    for (uint32_t index = 0; index < pressedCount; ++index, ++g_injectionLog.count)
    {
        if (g_injectionLog.count < g_injectionLog.records.size())
        {
            g_injectionLog.records[g_injectionLog.count] = releases[index];
        }
    }
#endif
    (void)DispatchSendInput(pressedCount, releases.data());
}

enum class PartialKeyCleanup : uint8_t
{
    None = 0,
    Release,
};

// Sends at most kMaximumInputBatch records per call and never sleeps between batches.
[[nodiscard]] HRESULT Inject(const INPUT* inputs, uint32_t count, bool deviceAccess, PartialKeyCleanup cleanup = PartialKeyCleanup::None) noexcept
{
#if defined(ENABLE_TESTS)
    g_counters.injectedInputs += count;
#endif
#if defined(REDXE_HOST_PLUGIN_TESTS)
    for (uint32_t index = 0; index < count; ++index, ++g_injectionLog.count)
    {
        if (g_injectionLog.count < g_injectionLog.records.size())
        {
            g_injectionLog.records[g_injectionLog.count] = inputs[index];
        }
    }
    if (FAILED(g_injectionFailure))
    {
        return g_injectionFailure;
    }
#endif
    if (! deviceAccess)
    {
        return S_OK;
    }
    uint32_t offset = 0;
    while (offset < count)
    {
        const uint32_t batch = std::min(kMaximumInputBatch, count - offset);
        SetLastError(ERROR_SUCCESS);
        const UINT sent = DispatchSendInput(batch, inputs + offset);
        if (sent != batch)
        {
            const DWORD error = GetLastError();
            if (cleanup == PartialKeyCleanup::Release && sent > 0 && sent < batch)
            {
                ReleasePartiallySentKeys(inputs + offset, static_cast<uint32_t>(sent));
            }
            return HRESULT_FROM_WIN32(error == 0 ? ERROR_ACCESS_DENIED : error);
        }
        offset += batch;
    }
    return S_OK;
}

[[nodiscard]] HRESULT InjectKeyBatch(const INPUT* inputs, uint32_t count, bool deviceAccess, const WindowTarget& target) noexcept
{
    if (target.window && ! IsTargetForeground(target))
    {
        return E_ACCESSDENIED;
    }
    return Inject(inputs, count, deviceAccess, PartialKeyCleanup::Release);
}

void FillKey(INPUT& input, uint16_t virtualKey, bool extended, bool up) noexcept
{
    input           = INPUT{};
    input.type      = INPUT_KEYBOARD;
    const UINT scan = MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC);
    if (scan != 0)
    {
        input.ki.wScan   = static_cast<WORD>(scan);
        input.ki.dwFlags = KEYEVENTF_SCANCODE;
    }
    else
    {
        input.ki.wVk = virtualKey;
    }
    if (extended)
    {
        input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    if (up)
    {
        input.ki.dwFlags |= KEYEVENTF_KEYUP;
    }
}

// Down or up records for one chord: modifiers then key when pressing, key then modifiers when releasing.
[[nodiscard]] uint32_t FillChord(const KeyChord& chord, bool up, INPUT* inputs) noexcept
{
    struct Modifier final
    {
        uint32_t flag;
        uint16_t virtualKey;
    };
    constexpr std::array<Modifier, 4> kModifiers{{
        {ChordModifierControl, static_cast<uint16_t>(VK_CONTROL)},
        {ChordModifierShift, static_cast<uint16_t>(VK_SHIFT)},
        {ChordModifierAlt, static_cast<uint16_t>(VK_MENU)},
        {ChordModifierWin, static_cast<uint16_t>(VK_LWIN)},
    }};
    uint32_t count = 0;
    if (up)
    {
        FillKey(inputs[count++], chord.virtualKey, chord.extended, true);
    }
    for (const Modifier& modifier : kModifiers)
    {
        if ((chord.modifiers & modifier.flag) != 0)
        {
            FillKey(inputs[count++], modifier.virtualKey, modifier.virtualKey == VK_LWIN, up);
        }
    }
    if (! up)
    {
        FillKey(inputs[count++], chord.virtualKey, chord.extended, false);
    }
    return count;
}

void ArmHeldTimer() noexcept
{
    if (! g_hostWindow)
    {
        return;
    }
    (void)KillTimer(g_hostWindow, kHeldInputTimerId);
    if (! g_chord.IsActive() && ! g_mouse.IsActive())
    {
        return;
    }
    const ULONGLONG chordDue = g_chord.IsActive() ? g_chord.due : ULLONG_MAX;
    const ULONGLONG mouseDue = g_mouse.IsActive() ? g_mouse.due : ULLONG_MAX;
    const ULONGLONG now      = GetTickCount64();
    const ULONGLONG due      = std::min(chordDue, mouseDue);
    const UINT delay         = static_cast<UINT>(std::max<ULONGLONG>(1, due > now ? due - now : 1));
    (void)SetTimer(g_hostWindow, kHeldInputTimerId, delay, nullptr);
}

void BeginHold(Hold& hold, bool deviceAccess) noexcept
{
    hold              = Hold{};
    hold.due          = GetTickCount64() + kHeldReleaseMilliseconds;
    hold.phase        = HoldPhase::Held;
    hold.deviceAccess = deviceAccess;
}

// Settles one release attempt. SendInput refuses input while a UAC prompt or the lock screen owns the input desktop;
// such a hold stays tracked and is retried kHeldReleaseRetryMilliseconds later (never at the timer's minimum
// period), so an injected modifier is not left down for every application. `retry` false (shutdown), or the last
// allowed attempt, stops tracking it instead.
[[nodiscard]] HRESULT SettleRelease(Hold& hold, HRESULT result, bool expired, bool retry) noexcept
{
    if (FAILED(result) && retry && ++hold.failedReleases < kMaximumHeldReleaseAttempts)
    {
        if (hold.failedReleases == 1)
        {
            (void)RedXeHostLog(g_log,
                               RedXeLogLevelWarning,
                               nullptr,
                               nullptr,
                               "held-release-failed",
                               "a held key or button could not be released; RedXe retries the release.",
                               result);
        }
        hold.phase = HoldPhase::RetryingRelease;
        hold.due   = GetTickCount64() + kHeldReleaseRetryMilliseconds;
        return result;
    }
    if (FAILED(result))
    {
        (void)RedXeHostLog(g_log,
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "held-release-abandoned",
                           "a held key or button could not be released and is no longer tracked.",
                           result);
        hold.phase = HoldPhase::Idle;
    }
    else
    {
#if defined(ENABLE_TESTS)
        ++g_counters.heldReleases;
#endif
        hold.phase = expired ? HoldPhase::Expired : HoldPhase::Idle;
    }
    hold.failedReleases = 0;
    return result;
}

// `expired` is true when the deadline (or a retry the timer scheduled) releases the hold rather than an action.
[[nodiscard]] HRESULT ReleaseChord(bool expired, bool retry) noexcept
{
    if (! g_chord.IsActive())
    {
        return S_FALSE;
    }
    std::array<INPUT, 5> inputs{};
    const uint32_t count = FillChord(g_heldChord, true, inputs.data());
    return SettleRelease(g_chord, Inject(inputs.data(), count, g_chord.deviceAccess), expired, retry);
}

[[nodiscard]] HRESULT ReleaseMouse(bool expired, bool retry) noexcept
{
    if (! g_mouse.IsActive())
    {
        return S_FALSE;
    }
    INPUT input{};
    input.type         = INPUT_MOUSE;
    input.mi.dwFlags   = g_heldMouseFlags;
    input.mi.mouseData = g_heldMouseData;
    return SettleRelease(g_mouse, Inject(&input, 1, g_mouse.deviceAccess), expired, retry);
}

void ExpireHeld() noexcept
{
    const ULONGLONG now = GetTickCount64();
    if (g_chord.IsActive() && now >= g_chord.due)
    {
        (void)ReleaseChord(true, true);
    }
    if (g_mouse.IsActive() && now >= g_mouse.due)
    {
        (void)ReleaseMouse(true, true);
    }
    ArmHeldTimer();
}

[[nodiscard]] bool SameChord(const KeyChord& left, const KeyChord& right) noexcept
{
    return left.modifiers == right.modifiers && left.virtualKey == right.virtualKey && left.extended == right.extended;
}

void CancelPendingSequence() noexcept
{
    const HWND armedWindow = g_sequence.armedWindow;
    g_sequence             = PendingSequence{};
    if (armedWindow)
    {
        (void)KillTimer(armedWindow, kSequenceTimerId);
    }
}

[[nodiscard]] bool HasRemainingChords(const ChordSequence& sequence, uint32_t startIndex) noexcept
{
    for (uint32_t i = startIndex; i < sequence.count; ++i)
    {
        if (! sequence.chords[i].isWait)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool HasNonTrailingWait(const ChordSequence& sequence) noexcept
{
    bool sawWait = false;
    for (uint32_t i = 0; i < sequence.count; ++i)
    {
        if (sequence.chords[i].isWait)
        {
            sawWait = true;
        }
        else if (sawWait)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] HRESULT DrainSequenceSegment() noexcept
{
    if (g_sequence.phase != PendingSequencePhase::Draining)
    {
        return S_OK;
    }
    while (g_sequence.nextIndex < g_sequence.sequence.count)
    {
        const KeyChord& current = g_sequence.sequence.chords[g_sequence.nextIndex];
        if (current.isWait)
        {
            const uint32_t delay = current.waitMilliseconds;
            ++g_sequence.nextIndex;
            if (! HasRemainingChords(g_sequence.sequence, g_sequence.nextIndex))
            {
                continue;
            }
            if (! g_hostWindow)
            {
                CancelPendingSequence();
                return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
            }
            const auto deadline = SequenceNow() + std::chrono::milliseconds{delay};
            SetLastError(ERROR_SUCCESS);
            if (! StartSequenceTimer(g_hostWindow, delay))
            {
                const DWORD error = GetLastError();
                CancelPendingSequence();
                return error != 0 ? HRESULT_FROM_WIN32(error) : E_FAIL;
            }
            g_sequence.phase       = PendingSequencePhase::WaitingTimer;
            g_sequence.armedWindow = g_hostWindow;
            g_sequence.deadline    = deadline;
            return S_FALSE;
        }
        std::array<INPUT, kMaximumInputBatch> inputs{};
        uint32_t inputCount = 0;
        while (g_sequence.nextIndex < g_sequence.sequence.count && ! g_sequence.sequence.chords[g_sequence.nextIndex].isWait)
        {
            const KeyChord& chord = g_sequence.sequence.chords[g_sequence.nextIndex];
            std::array<INPUT, 10> chordInputs{};
            uint32_t chordCount = FillChord(chord, false, chordInputs.data());
            chordCount += FillChord(chord, true, chordInputs.data() + chordCount);
            if (inputCount + chordCount > kMaximumInputBatch)
            {
                const HRESULT injected = InjectKeyBatch(inputs.data(), inputCount, g_sequence.deviceAccess, g_sequence.target);
                if (FAILED(injected))
                {
                    CancelPendingSequence();
                    return injected;
                }
                inputCount = 0;
            }
            for (uint32_t i = 0; i < chordCount; ++i)
            {
                inputs[inputCount++] = chordInputs[i];
            }
            ++g_sequence.nextIndex;
        }
        if (inputCount > 0)
        {
            const HRESULT injected = InjectKeyBatch(inputs.data(), inputCount, g_sequence.deviceAccess, g_sequence.target);
            if (FAILED(injected))
            {
                CancelPendingSequence();
                return injected;
            }
        }
    }
    CancelPendingSequence();
    return S_OK;
}

[[nodiscard]] HRESULT FocusWindow(const WindowSelector& selector, bool deviceAccess, WindowTarget* target = nullptr) noexcept
{
    if (! deviceAccess)
    {
        return S_OK;
    }
    HWND window = nullptr;
    if (selector.kind == WindowSelector::Kind::Foreground)
    {
        window = GetCurrentForegroundWindow();
    }
    else if (! SelectFirstWindow(selector, window))
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    const WindowTarget selected = ReadWindowTarget(window);
    if (! selected.window)
    {
        return E_ACCESSDENIED;
    }
    if (selector.kind != WindowSelector::Kind::Foreground && GetCurrentForegroundWindow() != window && ! RequestForegroundWindow(window))
    {
        return E_ACCESSDENIED;
    }
    if (! IsTargetForeground(selected))
    {
        return E_ACCESSDENIED;
    }
    if (target)
    {
        *target = selected;
    }
    return S_OK;
}

[[nodiscard]] HRESULT PressSequence(std::string_view target, bool deviceAccess) noexcept
{
    std::string_view suffix;
    const std::string_view bare = SplitSuffix(target, suffix);
    const bool hasAt            = target.find('@') != std::string_view::npos;
    WindowSelector windowSelector{};
    if (hasAt && ! ParseWindowSelector(suffix, windowSelector))
    {
        return E_INVALIDARG;
    }
    ChordSequence sequence{};
    if (! ParseChords(hasAt ? bare : target, sequence))
    {
        return E_INVALIDARG;
    }
    const bool timed = HasNonTrailingWait(sequence);
    if (timed && ! g_hostWindow)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
    }
    WindowTarget windowTarget{};
    if (hasAt || timed)
    {
        const HRESULT focused = FocusWindow(windowSelector, deviceAccess, &windowTarget);
        if (FAILED(focused))
        {
            return focused;
        }
    }
    CancelPendingSequence();
    g_sequence.sequence     = sequence;
    g_sequence.target       = windowTarget;
    g_sequence.phase        = PendingSequencePhase::Draining;
    g_sequence.deviceAccess = deviceAccess;
    return DrainSequenceSegment();
}

[[nodiscard]] HRESULT TypeText(std::string_view text, bool deviceAccess, const WindowTarget& target = {}) noexcept
{
    std::array<wchar_t, kRedXeMaximumActionTargetBytes + 1> wide{};
    if (! Utf8ToWide(text, wide.data(), static_cast<int>(wide.size())))
    {
        return E_INVALIDARG;
    }
    std::array<INPUT, kMaximumInputBatch> inputs{};
    uint32_t count = 0;
    HRESULT result = S_OK;
    for (const wchar_t* cursor = wide.data(); *cursor != L'\0' && SUCCEEDED(result); ++cursor)
    {
        for (uint32_t phase = 0; phase < 2; ++phase)
        {
            INPUT& input     = inputs[count++];
            input            = INPUT{};
            input.type       = INPUT_KEYBOARD;
            input.ki.wScan   = static_cast<WORD>(*cursor);
            input.ki.dwFlags = KEYEVENTF_UNICODE | (phase == 1 ? KEYEVENTF_KEYUP : 0U);
        }
        if (count == inputs.size())
        {
            result = InjectKeyBatch(inputs.data(), count, deviceAccess, target);
            count  = 0;
        }
    }
    if (SUCCEEDED(result) && count != 0)
    {
        result = InjectKeyBatch(inputs.data(), count, deviceAccess, target);
    }
    return result;
}

[[nodiscard]] HRESULT TypeTextWithWindow(std::string_view target, bool deviceAccess) noexcept
{
    std::string_view suffix;
    const std::string_view bare = SplitSuffix(target, suffix);
    if (target.find('@') != std::string_view::npos)
    {
        WindowSelector windowSelector{};
        if (ParseWindowSelector(suffix, windowSelector))
        {
            if (bare.empty())
            {
                return E_INVALIDARG;
            }
            WindowTarget windowTarget{};
            const HRESULT focused = FocusWindow(windowSelector, deviceAccess, &windowTarget);
            if (FAILED(focused))
            {
                return focused;
            }
            return TypeText(bare, deviceAccess, windowTarget);
        }
    }
    return TypeText(target, deviceAccess);
}

[[nodiscard]] HRESULT TapKey(uint16_t virtualKey, bool extended, bool deviceAccess) noexcept
{
    std::array<INPUT, 2> inputs{};
    FillKey(inputs[0], virtualKey, extended, false);
    FillKey(inputs[1], virtualKey, extended, true);
    return Inject(inputs.data(), 2, deviceAccess);
}

// Hands a validated, counted launch to the launch worker; S_FALSE once it is queued.
[[nodiscard]] HRESULT QueueLaunch(LaunchWorker::Request& request, std::string_view verb, LaunchWorker* launches) noexcept
{
    if (! launches)
    {
        return E_NOT_VALID_STATE;
    }
    (void)_snprintf_s(request.subject.data(), request.subject.size(), _TRUNCATE, "action \"system.%.*s\"", static_cast<int>(verb.size()), verb.data());
    const HRESULT queued = launches->Enqueue(request);
    return SUCCEEDED(queued) ? S_FALSE : queued;
}

[[nodiscard]] HRESULT Launch(std::string_view verb, std::string_view target, bool deviceAccess, LaunchWorker* launches) noexcept
{
    LaunchWorker::Request request{};
    if (! IsPathOrUri(target) || ! Utf8ToWide(target, request.file.data(), static_cast<int>(request.file.size())))
    {
        return E_INVALIDARG;
    }
#if defined(ENABLE_TESTS)
    ++g_counters.launches;
#endif
    if (! deviceAccess)
    {
        return S_FALSE;
    }
    // A file launches with its own directory as working directory, as Launcher always did; the worker probes it.
    request.fileFolder = IsAbsolutePath(target);
    return QueueLaunch(request, verb, launches);
}

[[nodiscard]] HRESULT Run(std::string_view verb, std::string_view target, bool deviceAccess, LaunchWorker* launches) noexcept
{
    CommandLine parsed{};
    if (! ParseCommandLine(target, parsed))
    {
        return E_INVALIDARG;
    }
    LaunchWorker::Request request{};
    request.kind = LaunchWorker::Kind::Process;
    std::array<wchar_t, kRedXeMaximumActionTargetBytes + 1> arguments{};
    if (! Utf8ToWide(parsed.executable, request.file.data(), static_cast<int>(request.file.size())) ||
        ! Utf8ToWide(parsed.arguments, arguments.data(), static_cast<int>(arguments.size())))
    {
        return E_INVALIDARG;
    }
    // CreateProcessW wants the executable quoted in the mutable command line so a path with spaces stays one token.
    swprintf_s(
        request.commandLine.data(), request.commandLine.size(), L"\"%s\"%s%s", request.file.data(), arguments[0] != L'\0' ? L" " : L"", arguments.data());
    request.directory = request.file;
    wchar_t* slash    = wcsrchr(request.directory.data(), L'\\');
    if (slash)
    {
        *slash = L'\0';
    }
    else
    {
        request.directory[0] = L'\0';
    }
#if defined(ENABLE_TESTS)
    ++g_counters.processes;
#endif
    if (! deviceAccess)
    {
        return S_FALSE;
    }
    return QueueLaunch(request, verb, launches);
}

[[nodiscard]] HRESULT EnableShutdownPrivilege() noexcept
{
    wil::unique_handle token;
    if (! OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, token.addressof()))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount           = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (! LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &privileges.Privileges[0].Luid))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (! AdjustTokenPrivileges(token.get(), FALSE, &privileges, 0, nullptr, nullptr))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    return GetLastError() == ERROR_NOT_ALL_ASSIGNED ? E_ACCESSDENIED : S_OK;
}

[[nodiscard]] HRESULT Shutdown(std::string_view target, bool reboot, bool deviceAccess) noexcept
{
    NowOrSeconds delay{};
    if (! ParseNowOrSeconds(target, 0, 3600, delay))
    {
        return E_INVALIDARG;
    }
#if defined(ENABLE_TESTS)
    ++g_counters.powerRequests;
#endif
    if (! deviceAccess)
    {
        return S_OK;
    }
    const HRESULT privilege = EnableShutdownPrivilege();
    if (FAILED(privilege))
    {
        return privilege;
    }
    if (! InitiateSystemShutdownExW(nullptr, nullptr, delay.seconds, TRUE, reboot ? TRUE : FALSE, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    return S_OK;
}

[[nodiscard]] HRESULT CloseProcessWindows(std::string_view target, bool deviceAccess) noexcept
{
    WindowSelector selector{};
    if (! ParseWindowSelector(target, selector))
    {
        return E_INVALIDARG;
    }
    if (! deviceAccess)
    {
        return S_OK;
    }
    SelectedWindows selected{};
    if (! SelectWindows(selector, selector.kind == WindowSelector::Kind::Executable, selected))
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    for (uint32_t index = 0; index < selected.count; ++index)
    {
        (void)PostMessageW(selected.windows[index], WM_CLOSE, 0, 0);
    }
    return S_OK;
}

[[nodiscard]] bool ParsePowerPlan(std::string_view target, GUID& plan) noexcept
{
    if (target == "balanced")
    {
        plan = GUID_TYPICAL_POWER_SAVINGS;
        return true;
    }
    if (target == "highPerformance")
    {
        plan = GUID_MIN_POWER_SAVINGS;
        return true;
    }
    if (target == "powerSaver")
    {
        plan = GUID_MAX_POWER_SAVINGS;
        return true;
    }
    // A scheme GUID with or without braces.
    std::array<wchar_t, 40> wide{};
    std::string_view text = target;
    if (text.size() == 38 && text.front() == '{' && text.back() == '}')
    {
        text = text.substr(1, 36);
    }
    if (text.size() != 36)
    {
        return false;
    }
    wide[0] = L'{';
    for (size_t index = 0; index < 36; ++index)
    {
        wide[index + 1] = static_cast<wchar_t>(text[index]);
    }
    wide[37] = L'}';
    return SUCCEEDED(IIDFromString(wide.data(), &plan));
}

[[nodiscard]] HRESULT SetPowerPlan(std::string_view target, bool deviceAccess) noexcept
{
    GUID plan{};
    if (! ParsePowerPlan(target, plan))
    {
        return E_INVALIDARG;
    }
#if defined(ENABLE_TESTS)
    ++g_counters.powerRequests;
#endif
    if (! deviceAccess)
    {
        return S_OK;
    }
    const DWORD result = PowerSetActiveScheme(nullptr, &plan);
    return result == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(result);
}

[[nodiscard]] HRESULT SetTheme(std::string_view target, bool deviceAccess) noexcept
{
    uint32_t option = 0;
    if (! ParseEnum(target, "light|dark|toggle", option))
    {
        return E_INVALIDARG;
    }
    if (! deviceAccess)
    {
        return S_OK;
    }
    wil::unique_hkey key;
    LSTATUS status = RegOpenKeyExW(
        HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_QUERY_VALUE | KEY_SET_VALUE, key.addressof());
    if (status != ERROR_SUCCESS)
    {
        return HRESULT_FROM_WIN32(static_cast<DWORD>(status));
    }
    DWORD light = 1;
    if (option == 2)
    {
        DWORD size = sizeof(light);
        DWORD type = REG_DWORD;
        if (RegQueryValueExW(key.get(), L"AppsUseLightTheme", nullptr, &type, reinterpret_cast<BYTE*>(&light), &size) != ERROR_SUCCESS)
        {
            light = 1;
        }
        light = light != 0 ? 0 : 1;
    }
    else
    {
        light = option == 0 ? 1 : 0;
    }
    for (const wchar_t* name : {L"AppsUseLightTheme", L"SystemUsesLightTheme"})
    {
        status = RegSetValueExW(key.get(), name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&light), sizeof(light));
        if (status != ERROR_SUCCESS)
        {
            return HRESULT_FROM_WIN32(static_cast<DWORD>(status));
        }
    }
    // SendNotifyMessage returns without waiting for every top-level window to handle the broadcast.
    (void)SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
    return S_OK;
}

[[nodiscard]] HRESULT LaunchTaskManager(std::string_view verb, bool deviceAccess, LaunchWorker* launches) noexcept
{
    LaunchWorker::Request request{};
    const UINT length = GetSystemDirectoryW(request.file.data(), static_cast<UINT>(request.file.size()));
    if (length == 0 || length >= request.file.size())
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (wcscat_s(request.file.data(), request.file.size(), L"\\Taskmgr.exe") != 0)
    {
        return E_FAIL;
    }
#if defined(ENABLE_TESTS)
    ++g_counters.launches;
#endif
    if (! deviceAccess)
    {
        return S_FALSE;
    }
    return QueueLaunch(request, verb, launches);
}

[[nodiscard]] HRESULT SwitchLayout(std::string_view target, bool deviceAccess) noexcept
{
    std::array<wchar_t, 86> wide{};
    if (target.empty() || target.size() > 84 || ! Utf8ToWide(target, wide.data(), static_cast<int>(wide.size())))
    {
        return E_INVALIDARG;
    }
    std::array<wchar_t, KL_NAMELENGTH> klid{};
    bool allHex = target.size() == 8;
    for (const char character : target)
    {
        allHex = allHex && ((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') || (character >= 'A' && character <= 'F'));
    }
    if (allHex)
    {
        wcscpy_s(klid.data(), klid.size(), wide.data());
    }
    else
    {
        const LCID locale = LocaleNameToLCID(wide.data(), 0);
        if (locale == 0)
        {
            return E_INVALIDARG;
        }
        swprintf_s(klid.data(), klid.size(), L"%08X", static_cast<unsigned>(locale));
    }
    if (! deviceAccess)
    {
        return S_OK;
    }
    const HKL layout = LoadKeyboardLayoutW(klid.data(), KLF_ACTIVATE);
    if (! layout)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    const HWND foreground = GetForegroundWindow();
    if (foreground)
    {
        (void)PostMessageW(foreground, WM_INPUTLANGCHANGEREQUEST, 0, reinterpret_cast<LPARAM>(layout));
    }
    return S_OK;
}

// ResolveMonitor's EnumDisplayMonitors context: the search, and the display the main window is on.
struct MonitorWalk final
{
    MonitorSearch search;
    HMONITOR hostMonitor = nullptr;
};

BOOL CALLBACK EnumerateMonitors(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) noexcept
{
    MonitorWalk& walk = *reinterpret_cast<MonitorWalk*>(parameter);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (! GetMonitorInfoW(monitor, &info))
    {
        return VisitMonitor(walk.search, nullptr) ? TRUE : FALSE;
    }
    MonitorCandidate display{};
    display.bounds     = info.rcMonitor;
    display.device     = info.szDevice;
    display.primary    = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    display.hostWindow = monitor == walk.hostMonitor;
    display.xeneon     = g_xeneonFound && EqualRect(&info.rcMonitor, &g_xeneonBounds);
    return VisitMonitor(walk.search, &display) ? TRUE : FALSE;
}

[[nodiscard]] bool ResolveMonitor(const MonitorSelector& selector, RECT& rectangle) noexcept
{
    MonitorWalk walk{};
    walk.search.selector = selector;
    walk.hostMonitor     = g_hostWindow ? MonitorFromWindow(g_hostWindow, MONITOR_DEFAULTTOPRIMARY) : nullptr;
    if (selector.kind == MonitorSelector::Kind::Xeneon && ! walk.hostMonitor)
    {
        return false;
    }
    (void)EnumDisplayMonitors(nullptr, nullptr, EnumerateMonitors, reinterpret_cast<LPARAM>(&walk));
    if (walk.search.found)
    {
        rectangle = walk.search.rectangle;
    }
    return walk.search.found;
}

[[nodiscard]] HRESULT MoveCursor(std::string_view target, bool deviceAccess) noexcept
{
    Point point{};
    if (! ParsePoint(target, point))
    {
        return E_INVALIDARG;
    }
    INPUT input{};
    input.type = INPUT_MOUSE;
    if (point.relative)
    {
        input.mi.dx      = point.x;
        input.mi.dy      = point.y;
        input.mi.dwFlags = MOUSEEVENTF_MOVE;
    }
    else
    {
        RECT area{};
        if (point.hasMonitor || point.center)
        {
            MonitorSelector selector = point.monitor;
            if (! point.hasMonitor)
            {
                selector.kind = MonitorSelector::Kind::Primary;
            }
            if (! deviceAccess)
            {
                area = RECT{0, 0, 1920, 1080};
            }
            else if (! ResolveMonitor(selector, area))
            {
                return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            }
        }
        int32_t x = point.x;
        int32_t y = point.y;
        if (point.center)
        {
            x = area.left + (area.right - area.left) / 2;
            y = area.top + (area.bottom - area.top) / 2;
        }
        else if (point.hasMonitor)
        {
            x += area.left;
            y += area.top;
        }
        const int virtualLeft   = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtualTop    = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtualWidth  = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int virtualHeight = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
        input.mi.dx             = static_cast<LONG>((static_cast<int64_t>(x - virtualLeft) * 65535) / virtualWidth);
        input.mi.dy             = static_cast<LONG>((static_cast<int64_t>(y - virtualTop) * 65535) / virtualHeight);
        input.mi.dwFlags        = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    }
    return Inject(&input, 1, deviceAccess);
}

[[nodiscard]] bool ButtonFlags(std::string_view target, uint32_t& down, uint32_t& up, DWORD& data) noexcept
{
    uint32_t index = 0;
    if (! ParseEnum(target, "left|right|middle|x1|x2", index))
    {
        return false;
    }
    data = 0;
    switch (index)
    {
        case 0:
            down = MOUSEEVENTF_LEFTDOWN;
            up   = MOUSEEVENTF_LEFTUP;
            break;
        case 1:
            down = MOUSEEVENTF_RIGHTDOWN;
            up   = MOUSEEVENTF_RIGHTUP;
            break;
        case 2:
            down = MOUSEEVENTF_MIDDLEDOWN;
            up   = MOUSEEVENTF_MIDDLEUP;
            break;
        default:
            down = MOUSEEVENTF_XDOWN;
            up   = MOUSEEVENTF_XUP;
            data = index == 3 ? XBUTTON1 : XBUTTON2;
            break;
    }
    return true;
}

[[nodiscard]] HRESULT ClickButton(std::string_view target, uint32_t clicks, bool deviceAccess) noexcept
{
    uint32_t down = 0;
    uint32_t up   = 0;
    DWORD data    = 0;
    if (! ButtonFlags(target, down, up, data))
    {
        return E_INVALIDARG;
    }
    std::array<INPUT, 4> inputs{};
    uint32_t count = 0;
    for (uint32_t click = 0; click < clicks; ++click)
    {
        for (const uint32_t flag : {down, up})
        {
            INPUT& input       = inputs[count++];
            input              = INPUT{};
            input.type         = INPUT_MOUSE;
            input.mi.dwFlags   = flag;
            input.mi.mouseData = data;
        }
    }
    return Inject(inputs.data(), count, deviceAccess);
}

[[nodiscard]] HRESULT HoldButton(std::string_view target, bool release, bool deviceAccess) noexcept
{
    uint32_t down = 0;
    uint32_t up   = 0;
    DWORD data    = 0;
    if (! ButtonFlags(target, down, up, data))
    {
        return E_INVALIDARG;
    }
    // Only the up of the recorded button ends its hold; any other button's up is the stand-alone release below.
    const bool heldButton = up == g_heldMouseFlags && data == g_heldMouseData;
    if (release && g_mouse.IsActive() && heldButton)
    {
        const HRESULT released = ReleaseMouse(false, true);
        ArmHeldTimer();
        return released;
    }
    if (release && g_mouse.phase == HoldPhase::Expired && heldButton)
    {
        // The deadline already released this button; a second up would end a press the user makes meanwhile.
        g_mouse.phase = HoldPhase::Idle;
        return S_FALSE;
    }
    if (! release && g_mouse.IsActive())
    {
        // A refused release keeps its hold for the retry; the new button is not pressed over it.
        if (const HRESULT released = ReleaseMouse(false, true); FAILED(released))
        {
            ArmHeldTimer();
            return released;
        }
    }
    INPUT input{};
    input.type           = INPUT_MOUSE;
    input.mi.dwFlags     = release ? up : down;
    input.mi.mouseData   = data;
    const HRESULT result = Inject(&input, 1, deviceAccess);
    if (SUCCEEDED(result) && ! release)
    {
        g_heldMouseFlags = up;
        g_heldMouseData  = data;
        BeginHold(g_mouse, deviceAccess);
    }
    ArmHeldTimer();
    return result;
}

[[nodiscard]] HRESULT Scroll(std::string_view target, bool horizontal, bool deviceAccess) noexcept
{
    Delta delta{};
    if (! ParseDelta(target, -100, 100, delta) || delta.value == 0)
    {
        return E_INVALIDARG;
    }
    INPUT input{};
    input.type         = INPUT_MOUSE;
    input.mi.dwFlags   = horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(delta.value * WHEEL_DELTA);
    return Inject(&input, 1, deviceAccess);
}

[[nodiscard]] HRESULT HoldChord(std::string_view target, bool release, bool deviceAccess) noexcept
{
    ChordSequence sequence{};
    if (! ParseChords(target, sequence) || sequence.count != 1 || sequence.chords[0].isWait)
    {
        return E_INVALIDARG;
    }
    // Only the up of the recorded chord ends its hold; any other chord's up is the stand-alone release below.
    const bool heldChord = SameChord(sequence.chords[0], g_heldChord);
    if (release && g_chord.IsActive() && heldChord)
    {
        const HRESULT released = ReleaseChord(false, true);
        ArmHeldTimer();
        return released;
    }
    if (release && g_chord.phase == HoldPhase::Expired && heldChord)
    {
        // The deadline already released this chord; its key-ups again would also lift a modifier the user is
        // physically holding meanwhile.
        g_chord.phase = HoldPhase::Idle;
        return S_FALSE;
    }
    if (! release && g_chord.IsActive())
    {
        // A refused release keeps its hold for the retry; the new chord is not pressed over it.
        if (const HRESULT released = ReleaseChord(false, true); FAILED(released))
        {
            ArmHeldTimer();
            return released;
        }
    }
    std::array<INPUT, 5> inputs{};
    const uint32_t count = FillChord(sequence.chords[0], release, inputs.data());
    const HRESULT result = Inject(inputs.data(), count, deviceAccess);
    if (SUCCEEDED(result) && ! release)
    {
        g_heldChord = sequence.chords[0];
        BeginHold(g_chord, deviceAccess);
    }
    ArmHeldTimer();
    return result;
}

[[nodiscard]] HRESULT ExecuteSystem(std::string_view verb, std::string_view target, bool deviceAccess, LaunchWorker* launches) noexcept
{
    if (verb == "launch" || verb == "open")
    {
        return Launch(verb, target, deviceAccess, launches);
    }
    if (verb == "run")
    {
        return Run(verb, target, deviceAccess, launches);
    }
    if (verb == "lock")
    {
#if defined(ENABLE_TESTS)
        ++g_counters.powerRequests;
#endif
        return ! deviceAccess || LockWorkStation() ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    if (verb == "sleep" || verb == "hibernate")
    {
#if defined(ENABLE_TESTS)
        ++g_counters.powerRequests;
#endif
        if (! deviceAccess)
        {
            return S_OK;
        }
        return SetSuspendState(verb == "hibernate" ? TRUE : FALSE, FALSE, FALSE) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    if (verb == "logoff")
    {
#if defined(ENABLE_TESTS)
        ++g_counters.powerRequests;
#endif
        return ! deviceAccess || ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    if (verb == "shutdown" || verb == "restart")
    {
        return Shutdown(target, verb == "restart", deviceAccess);
    }
    if (verb == "shutdown.cancel")
    {
#if defined(ENABLE_TESTS)
        ++g_counters.powerRequests;
#endif
        if (! deviceAccess)
        {
            return S_OK;
        }
        const HRESULT privilege = EnableShutdownPrivilege();
        if (FAILED(privilege))
        {
            return privilege;
        }
        return AbortSystemShutdownW(nullptr) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    if (verb == "process.close")
    {
        return CloseProcessWindows(target, deviceAccess);
    }
    if (verb == "window.focus")
    {
        WindowSelector selector{};
        if (! ParseWindowSelector(target, selector))
        {
            return E_INVALIDARG;
        }
        return FocusWindow(selector, deviceAccess);
    }
    if (verb == "power.plan")
    {
        return SetPowerPlan(target, deviceAccess);
    }
    if (verb == "theme")
    {
        return SetTheme(target, deviceAccess);
    }
    if (verb == "taskManager")
    {
        return LaunchTaskManager(verb, deviceAccess, launches);
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

[[nodiscard]] HRESULT ExecuteKeys(std::string_view verb, std::string_view target, bool deviceAccess) noexcept
{
    if (verb == "press")
    {
        return PressSequence(target, deviceAccess);
    }
    if (verb == "down" || verb == "up")
    {
        return HoldChord(target, verb == "up", deviceAccess);
    }
    if (verb == "type")
    {
        return TypeTextWithWindow(target, deviceAccess);
    }
    if (verb == "media")
    {
        constexpr std::array<uint16_t, 7> kMediaKeys{
            VK_MEDIA_PLAY_PAUSE, VK_MEDIA_STOP, VK_MEDIA_NEXT_TRACK, VK_MEDIA_PREV_TRACK, VK_VOLUME_UP, VK_VOLUME_DOWN, VK_VOLUME_MUTE};
        uint32_t index = 0;
        if (! ParseEnum(target, "play-pause|stop|next-track|previous-track|volume-up|volume-down|mute", index))
        {
            return E_INVALIDARG;
        }
        return TapKey(kMediaKeys[index], true, deviceAccess);
    }
    if (verb == "lock")
    {
        constexpr std::array<uint16_t, 3> kLockKeys{VK_CAPITAL, VK_NUMLOCK, VK_SCROLL};
        uint32_t index = 0;
        if (! ParseEnum(target, "caps|num|scroll", index))
        {
            return E_INVALIDARG;
        }
        return TapKey(kLockKeys[index], index == 1, deviceAccess);
    }
    if (verb == "layout")
    {
        return SwitchLayout(target, deviceAccess);
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

[[nodiscard]] HRESULT ExecuteMouse(std::string_view verb, std::string_view target, bool deviceAccess) noexcept
{
    if (verb == "move")
    {
        return MoveCursor(target, deviceAccess);
    }
    if (verb == "click")
    {
        return ClickButton(target, 1, deviceAccess);
    }
    if (verb == "doubleClick")
    {
        return ClickButton(target, 2, deviceAccess);
    }
    if (verb == "down" || verb == "up")
    {
        return HoldButton(target, verb == "up", deviceAccess);
    }
    if (verb == "scroll")
    {
        return Scroll(target, false, deviceAccess);
    }
    if (verb == "scroll.horizontal")
    {
        return Scroll(target, true, deviceAccess);
    }
    if (verb == "speed")
    {
        int32_t speed = 0;
        if (! ParseInteger(target, 1, 20, speed))
        {
            return E_INVALIDARG;
        }
        if (! deviceAccess)
        {
            return S_OK;
        }
        return SystemParametersInfoW(SPI_SETMOUSESPEED, 0, reinterpret_cast<PVOID>(static_cast<intptr_t>(speed)), 0) ? S_OK
                                                                                                                     : HRESULT_FROM_WIN32(GetLastError());
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}
} // namespace

void SetHostWindow(HWND window, IRedXeHost* log) noexcept
{
    if (! window)
    {
        // The main window is closing: no timer releases a hold any more, so this is the last attempt, made while the
        // outgoing log still records a refusal (held-release-abandoned). Runtime shutdown then finds nothing held.
        CancelPendingSequence();
        (void)ReleaseChord(false, false);
        (void)ReleaseMouse(false, false);
    }
    else if (window != g_hostWindow)
    {
        // A non-null host change cannot carry an old window's waiting sequence timer across HWNDs.
        CancelPendingSequence();
    }
    if (g_hostWindow)
    {
        (void)KillTimer(g_hostWindow, kHeldInputTimerId);
    }
    g_hostWindow = window;
    g_log        = log;
    ArmHeldTimer();
}

void SetXeneonDisplay(const RECT& bounds, bool found) noexcept
{
    g_xeneonBounds = found ? bounds : RECT{};
    g_xeneonFound  = found;
}

bool VisitMonitor(MonitorSearch& search, const MonitorCandidate* display) noexcept
{
    using Kind = RedXeActions::MonitorSelector::Kind;
    ++search.visited;
    if (! display)
    {
        return true;
    }
    bool matched = false;
    switch (search.selector.kind)
    {
        case Kind::Primary: matched = display->primary; break;
        case Kind::Secondary:
        {
            // The first display of the highest rank: a XENEON is kept only until another display that is not the
            // primary turns up, which ends the search.
            const uint32_t rank = RedXeActions::SecondaryMonitorRank(display->primary, display->xeneon);
            if (rank <= search.secondaryRank)
            {
                return true;
            }
            search.secondaryRank = rank;
            search.rectangle     = display->bounds;
            search.found         = true;
            return rank < RedXeActions::kSecondaryMonitorTopRank;
        }
        case Kind::Xeneon: matched = display->hostWindow; break;
        case Kind::Index: matched = search.visited == search.selector.index; break;
        case Kind::Name:
        {
            std::array<wchar_t, 129> needle{};
            matched = display->device && Utf8ToWide(search.selector.name, needle.data(), static_cast<int>(needle.size())) &&
                      ContainsIgnoreCase(display->device, needle.data());
            break;
        }
        case ::RedXeActions::MonitorSelector::Kind::All:
        default: break;
    }
    if (! matched)
    {
        return true;
    }
    search.rectangle = display->bounds;
    search.found     = true;
    return false;
}

HRESULT ValidateExtra(const RedXeActionDescriptor& descriptor, std::string_view target) noexcept
{
    const std::string_view name{descriptor.name};
    if (name == "system.power.plan")
    {
        GUID plan{};
        return ParsePowerPlan(target, plan) ? S_OK : E_INVALIDARG;
    }
    if (name == "keys.down" || name == "keys.up")
    {
        ChordSequence sequence{};
        return ParseChords(target, sequence) && sequence.count == 1 && ! sequence.chords[0].isWait ? S_OK : E_INVALIDARG;
    }
    if (name == "mouse.scroll" || name == "mouse.scroll.horizontal")
    {
        Delta delta{};
        return ParseDelta(target, -100, 100, delta) && delta.value != 0 ? S_OK : E_INVALIDARG;
    }
    return S_OK;
}

void ReleaseHeld() noexcept
{
    CancelPendingSequence();
    // The last attempt: nothing is left to retry a refused release after this.
    (void)ReleaseChord(false, false);
    (void)ReleaseMouse(false, false);
    g_chord = Hold{};
    g_mouse = Hold{};
    ArmHeldTimer();
}

void OnHeldTimer() noexcept
{
    ExpireHeld();
}

void OnSequenceTimer(HWND timerWindow) noexcept
{
    // KillTimer leaves queued messages behind, including messages for the same HWND and timer ID.
    if (g_sequence.phase != PendingSequencePhase::WaitingTimer || timerWindow != g_sequence.armedWindow || SequenceNow() < g_sequence.deadline)
    {
        return;
    }
    (void)KillTimer(timerWindow, kSequenceTimerId);
    g_sequence.armedWindow = nullptr;
    g_sequence.phase       = PendingSequencePhase::Draining;
    const HRESULT result   = DrainSequenceSegment();
    if (FAILED(result))
    {
        (void)RedXeHostLog(g_log, RedXeLogLevelDebug, "host", nullptr, "action-failed", "a deferred key sequence failed.", result);
    }
}

bool ReleasesTrackedHold(std::string_view action, std::string_view target) noexcept
{
    if (action == "keys.up")
    {
        ChordSequence sequence{};
        return g_chord.phase != HoldPhase::Idle && ParseChords(target, sequence) && sequence.count == 1 && ! sequence.chords[0].isWait &&
               SameChord(sequence.chords[0], g_heldChord);
    }
    if (action == "mouse.up")
    {
        uint32_t down = 0;
        uint32_t up   = 0;
        DWORD data    = 0;
        return g_mouse.phase != HoldPhase::Idle && ButtonFlags(target, down, up, data) && up == g_heldMouseFlags && data == g_heldMouseData;
    }
    return false;
}

HRESULT Execute(const RedXeActionDescriptor& descriptor, std::string_view target, bool deviceAccess, LaunchWorker* launches) noexcept
{
    if (descriptor.sizeBytes != sizeof(RedXeActionDescriptor) || ! descriptor.name)
    {
        return E_INVALIDARG;
    }
    const std::string_view name{descriptor.name};
    const std::string_view space = HostActionCatalog::NamespaceOf(name);
    const std::string_view verb  = name.substr(space.size() + 1);
    // Whatever an earlier keys.down / mouse.down left pressed past its deadline (or due for a release retry) is
    // released first, as the timer would. When this execution is that hold's own `up`, it then injects nothing.
    ExpireHeld();
#if defined(ENABLE_TESTS)
    CountExecution(descriptor);
#endif
    if (space == "system")
    {
        return ExecuteSystem(verb, target, deviceAccess, launches);
    }
    if (space == "keys")
    {
        return ExecuteKeys(verb, target, deviceAccess);
    }
    if (space == "mouse")
    {
        return ExecuteMouse(verb, target, deviceAccess);
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

#if defined(ENABLE_TESTS)
Counters CopyCounters() noexcept
{
    return g_counters;
}

void ResetCounters() noexcept
{
    g_counters = Counters{};
#if defined(REDXE_HOST_PLUGIN_TESTS)
    g_injectionLog = InjectionLog{};
#endif
}
#endif

#if defined(ENABLE_TESTS) && defined(REDXE_HOST_PLUGIN_TESTS)
void FailInjectionForTesting(HRESULT failure) noexcept
{
    g_injectionFailure = failure;
}

InjectionLog CopyInjectionLogForTesting() noexcept
{
    return g_injectionLog;
}

void SetTestSeamForTesting(const TestSeam* seam) noexcept
{
    if (seam)
    {
        g_testSeam    = *seam;
        g_hasTestSeam = true;
    }
    else
    {
        g_testSeam    = TestSeam{};
        g_hasTestSeam = false;
    }
}
#endif
} // namespace HostActions
