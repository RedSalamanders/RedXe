#pragma once

#include <cstdint>
#include <optional>
#include <windows.h>

// After windows.h, which it needs; a block of its own so include sorting keeps that order.
#include <shellapi.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

// Notification-area icon (UI_Windowing.md "Notification-area icon"). A hidden top-level owner window holds
// one Shell_NotifyIcon entry, adds it again whenever the taskbar is created (Explorer restarted, or started after
// RedXe at sign-in), and turns the shell's callbacks into commands posted to the main window. The owner exists because
// a notification-area menu must belong to the foreground window: foregrounding the dashboard instead would reveal an
// autohide dock and take the focus to a fullscreen XENEON window. Everything runs on the UI thread; there is no thread
// or hook, and the only timer is the bounded one-shot retry of an add a running taskbar refused.

// What the main window is asked to do (TrayIcon::kCommandMessage, in wParam); the values are also the menu item IDs.
enum class TrayCommand : uint32_t
{
    EditSettings = 1,
    Exit         = 2,
};

enum class TrayIconAction : uint8_t
{
    None = 0,
    EditSettings,
    ShowMenu,
};

// One NOTIFYICON_VERSION_4 callback (`event` is LOWORD(lParam)) mapped to what the icon does: a double-click, or Enter
// or Space on the keyboard-focused icon (NIN_KEYSELECT), edits the settings file; the context-menu request
// (right-click, Shift+F10, the menu key) opens the menu; single clicks, hover, and balloon events do nothing. An edit
// within `repeatMilliseconds` of the previous one (`lastEditTick`, 0 for none) is dropped: Enter reports NIN_KEYSELECT
// twice, and a quick second double-click would start a second editor.
[[nodiscard]] constexpr TrayIconAction TrayIconActionFor(UINT event, ULONGLONG nowTick, ULONGLONG lastEditTick, UINT repeatMilliseconds) noexcept
{
    if (event == WM_CONTEXTMENU)
    {
        return TrayIconAction::ShowMenu;
    }
    if (event != WM_LBUTTONDBLCLK && event != NIN_KEYSELECT)
    {
        return TrayIconAction::None;
    }
    const bool repeat = lastEditTick != 0 && nowTick >= lastEditTick && nowTick - lastEditTick < repeatMilliseconds;
    return repeat ? TrayIconAction::None : TrayIconAction::EditSettings;
}

// Delay before retry `retry` (0-based) of an add that a running taskbar refused or timed out on: four retries with
// doubling delays from 1 s, then 0 (no further retry until the taskbar is created again or Show is called).
[[nodiscard]] constexpr UINT TrayIconAddRetryDelayMilliseconds(uint32_t retry) noexcept
{
    constexpr uint32_t kRetries = 4;
    return retry < kRetries ? 1000u << retry : 0u;
}

// Whether an add outcome is a failure the log has not recorded yet (tray-icon-failed): one record per change of
// outcome, so the same failure met again by a settings apply or a retry logs nothing, and a success never logs.
[[nodiscard]] constexpr bool TrayIconFailureIsNew(HRESULT result, HRESULT recorded) noexcept
{
    return result != S_OK && result != recorded;
}

// The outcome the main window records when the owner's add result (TrayIcon::kAddResultMessage) arrives: nothing for
// an icon hidden since the post, otherwise the icon's state at arrival, whatever was posted, since a Show in between
// may have added it.
[[nodiscard]] constexpr std::optional<HRESULT> TrayIconOutcomeOnArrival(bool shown, bool added) noexcept
{
    if (! shown)
    {
        return std::nullopt;
    }
    return added ? S_OK : S_FALSE;
}

class TrayIcon final
{
public:
    // Posted to the command target with a TrayCommand in wParam.
    static constexpr UINT kCommandMessage = WM_APP + 8;
    // Posted to the command target when an add made outside Show (the re-add after the taskbar is created, or a retry)
    // ends: S_OK in wParam once the icon is added, S_FALSE while the shell refuses it. A Show or Hide made after the
    // post can change that, so the receiver reads Added() when the message arrives.
    static constexpr UINT kAddResultMessage = WM_APP + 10;

    TrayIcon() noexcept = default;
    ~TrayIcon();

    TrayIcon(const TrayIcon&)            = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;
    TrayIcon(TrayIcon&&)                 = delete;
    TrayIcon& operator=(TrayIcon&&)      = delete;

    // Creates the owner window and adds the icon, whose commands go to `commandTarget`; idempotent, and an icon already
    // added costs no shell call. S_FALSE: the owner exists but the shell refused the icon; it is tried again on the
    // TrayIconAddRetryDelayMilliseconds schedule while a taskbar exists, and added when a taskbar announces itself.
    [[nodiscard]] HRESULT Show(HINSTANCE instance, HWND commandTarget) noexcept;
    // Destroys the owner window, which removes the icon, and unregisters its class; idempotent.
    void Hide() noexcept;
    [[nodiscard]] bool Shown() const noexcept
    {
        return static_cast<bool>(_window);
    }
    // The icon is in the notification area at version 4.
    [[nodiscard]] bool Added() const noexcept
    {
        return _registrationState == TrayRegistrationState::Added;
    }

private:
    enum class TrayRegistrationState : uint8_t
    {
        Hidden = 0,
        WaitingForTaskbar,
        RetryScheduled,
        Added,
    };

#if defined(REDXE_HOST_PLUGIN_TESTS)
    friend struct PluginHostTestAccess;
#endif
    static constexpr wchar_t kWindowClassName[] = L"RedXe.TrayIcon";
    // The shell's callback to the owner window; private to that window.
    static constexpr UINT kCallbackMessage     = WM_APP + 1;
    static constexpr UINT kIconId              = 1;
    static constexpr UINT_PTR kAddRetryTimerId = 1;
    using ShellNotify                          = BOOL(STDAPICALLTYPE*)(DWORD message, PNOTIFYICONDATAW data);
    using TaskbarProbe                         = bool (*)() noexcept;

    static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    LRESULT HandleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept;
    [[nodiscard]] static bool TaskbarExists() noexcept;
    [[nodiscard]] bool AddIcon() noexcept;
    // AddIcon; a refusal while a taskbar exists arms the next one-shot retry, and a success ends the retries.
    [[nodiscard]] bool AddIconOrRetry() noexcept;
    void RemoveIcon() noexcept;
    // The product icon at the small-icon size for the owner window's DPI (the taskbar's display).
    [[nodiscard]] wil::unique_hicon LoadIconForDpi() const noexcept;
    void ShowMenu(POINT anchor) noexcept;
    void PostCommand(TrayCommand command) noexcept;
    void PostAddResult(bool added) noexcept;

    HINSTANCE _instance = nullptr;
    HWND _commandTarget = nullptr;
    wil::unique_hwnd _window;
    wil::unique_hicon _icon;
    UINT _taskbarCreatedMessage = 0;
    ULONGLONG _lastEditTick     = 0;
    // Retries armed since the last Show, TaskbarCreated, or success.
    uint32_t _addRetries                     = 0;
    bool _classRegistered                    = false;
    TrayRegistrationState _registrationState = TrayRegistrationState::Hidden;
    bool _menuOpen                           = false;
    // Every Shell_NotifyIconW call and the taskbar probe; tests substitute fakes that never reach the shell.
    ShellNotify _shellNotify    = &Shell_NotifyIconW;
    TaskbarProbe _taskbarExists = &TrayIcon::TaskbarExists;
};
