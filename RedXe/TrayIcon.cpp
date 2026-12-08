#include "TrayIcon.h"

#include "Common/Resources.h"
#include "resource.h"

#include <algorithm>
#include <utility>
#include <windowsx.h>

TrayIcon::~TrayIcon()
{
    Hide();
}

HRESULT TrayIcon::Show(HINSTANCE instance, HWND commandTarget) noexcept
{
    _commandTarget = commandTarget;
    // A new request starts the retries again, also after the last series gave up.
    _addRetries = 0;
    if (_window)
    {
        return Added() || AddIconOrRetry() ? S_OK : S_FALSE;
    }
    _instance = instance;
    if (! _classRegistered)
    {
        WNDCLASSEXW windowClass{};
        windowClass.cbSize        = sizeof(windowClass);
        windowClass.lpfnWndProc   = WindowProcedure;
        windowClass.hInstance     = instance;
        windowClass.lpszClassName = kWindowClassName;
        if (! RegisterClassExW(&windowClass))
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        _classRegistered = true;
    }
    // TaskbarCreated is broadcast to top-level windows, so the owner is a hidden popup rather than a message-only
    // window, which would neither hear it nor be able to take the foreground for the menu.
    _taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
    const auto title       = RedXeResources::LoadStringResource(instance, IDS_PRODUCT_TITLE);
    if (! CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClassName, title.c_str(), WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this) || ! _window)
    {
        const DWORD error = GetLastError();
        Hide();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    if (_taskbarCreatedMessage != 0)
    {
        // An elevated RedXe still hears the shell announce a new taskbar.
        (void)ChangeWindowMessageFilterEx(_window.get(), _taskbarCreatedMessage, MSGFLT_ALLOW, nullptr);
    }
    return AddIconOrRetry() ? S_OK : S_FALSE;
}

void TrayIcon::Hide() noexcept
{
    // The owner deletes the icon on WM_DESTROY, and its destruction kills a pending retry.
    _window.reset();
    _registrationState = TrayRegistrationState::Hidden;
    _addRetries        = 0;
    _icon.reset();
    if (_classRegistered)
    {
        (void)UnregisterClassW(kWindowClassName, _instance);
        _classRegistered = false;
    }
    _commandTarget = nullptr;
    _lastEditTick  = 0;
}

bool TrayIcon::AddIcon() noexcept
{
    if (! _window)
    {
        return false;
    }
    if (! _icon)
    {
        _icon = LoadIconForDpi();
        if (! _icon)
        {
            return false;
        }
    }
    NOTIFYICONDATAW data{};
    data.cbSize           = sizeof(data);
    data.hWnd             = _window.get();
    data.uID              = kIconId;
    data.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = kCallbackMessage;
    data.hIcon            = _icon.get();
#if defined(_DEBUG)
    constexpr UINT tooltipId = IDS_TRAY_TOOLTIP_DEBUG;
#else
    constexpr UINT tooltipId = IDS_PRODUCT_TITLE;
#endif
    const auto tooltip = RedXeResources::LoadEmbeddedStringResourceView(_instance, tooltipId);
    if (! tooltip.empty())
        std::copy_n(tooltip.data(), (std::min)(tooltip.size(), static_cast<size_t>(_countof(data.szTip) - 1)), data.szTip);
    // A taskbar that still shows the icon (TaskbarCreated without a new Explorer, or an add that landed after its call
    // timed out) refuses the add; it takes an update. A busy Explorer times the call out (ERROR_TIMEOUT, when the shell
    // passes it on); the update would only block the UI thread for a second timeout, so the retry makes it instead.
    SetLastError(ERROR_SUCCESS);
    bool listed = _shellNotify(NIM_ADD, &data) != FALSE;
    if (! listed && GetLastError() != ERROR_TIMEOUT)
    {
        listed = _shellNotify(NIM_MODIFY, &data) != FALSE;
    }
    // Version 4: WM_CONTEXTMENU for the menu (mouse and keyboard alike) with the anchor point in wParam. It follows the
    // add, and the update too, since the icon an update finds may come from an add whose version was never set (one
    // that landed after its call timed out). The icon counts as added only once it is set: an icon left on version 0
    // would never open its menu, so a retry repairs it.
    data.uVersion      = NOTIFYICON_VERSION_4;
    const bool added   = listed && _shellNotify(NIM_SETVERSION, &data) != FALSE;
    _registrationState = added ? TrayRegistrationState::Added : TrayRegistrationState::WaitingForTaskbar;
    return added;
}

bool TrayIcon::TaskbarExists() noexcept
{
    return FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr;
}

bool TrayIcon::AddIconOrRetry() noexcept
{
    if (_window)
    {
        (void)KillTimer(_window.get(), kAddRetryTimerId);
    }
    if (AddIcon())
    {
        _addRetries = 0;
        return true;
    }
    // Without a taskbar the add waits for TaskbarCreated. A running taskbar that refused it (Explorer busy, typically
    // at sign-in) gets a few more tries, one one-shot timer at a time.
    const UINT delay = TrayIconAddRetryDelayMilliseconds(_addRetries);
    if (_window && delay != 0 && _taskbarExists() && SetTimer(_window.get(), kAddRetryTimerId, delay, nullptr) != 0)
    {
        ++_addRetries;
        _registrationState = TrayRegistrationState::RetryScheduled;
    }
    else
    {
        _registrationState = _window ? TrayRegistrationState::WaitingForTaskbar : TrayRegistrationState::Hidden;
    }
    return false;
}

void TrayIcon::RemoveIcon() noexcept
{
    // Deleted even when the last add looked refused, so no taskbar keeps the icon after RedXe is gone.
    if (_window)
    {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd   = _window.get();
        data.uID    = kIconId;
        (void)_shellNotify(NIM_DELETE, &data);
        _registrationState = TrayRegistrationState::WaitingForTaskbar;
    }
    else
    {
        _registrationState = TrayRegistrationState::Hidden;
    }
}

wil::unique_hicon TrayIcon::LoadIconForDpi() const noexcept
{
    UINT dpi = _window ? GetDpiForWindow(_window.get()) : 0;
    if (dpi == 0)
    {
        dpi = GetDpiForSystem();
    }
    return wil::unique_hicon{static_cast<HICON>(LoadImageW(_instance,
                                                           MAKEINTRESOURCEW(IDI_REDXE),
                                                           IMAGE_ICON,
                                                           GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                                           GetSystemMetricsForDpi(SM_CYSMICON, dpi),
                                                           LR_DEFAULTCOLOR))};
}

void TrayIcon::ShowMenu(POINT anchor) noexcept
{
    if (_menuOpen || ! _window)
    {
        return;
    }
    static_assert(static_cast<UINT>(TrayCommand::EditSettings) == IDM_TRAY_EDIT_SETTINGS);
    static_assert(static_cast<UINT>(TrayCommand::Exit) == IDM_TRAY_EXIT);
    wil::unique_hmenu menu{LoadMenuW(_instance, MAKEINTRESOURCEW(IDR_TRAY_MENU))};
    const HMENU popup = menu ? GetSubMenu(menu.get(), 0) : nullptr;
    if (! popup)
    {
        return;
    }
    // The double-click action, drawn bold.
    (void)SetMenuDefaultItem(popup, IDM_TRAY_EDIT_SETTINGS, FALSE);
    // A notification-area menu must belong to the foreground window, or it stays open when the person clicks
    // elsewhere; the WM_NULL afterwards is the documented companion. The menu runs the system's modal menu loop, so
    // the dashboard presents no frame while it is open.
    (void)SetForegroundWindow(_window.get());
    UINT flags = TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY;
    flags |= GetSystemMetrics(SM_MENUDROPALIGNMENT) != 0 ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    _menuOpen         = true;
    const UINT chosen = static_cast<UINT>(TrackPopupMenuEx(popup, flags, anchor.x, anchor.y, _window.get(), nullptr));
    _menuOpen         = false;
    // A settings reload during the menu may have hidden the icon; the owner is then gone.
    if (! _window)
    {
        return;
    }
    (void)PostMessageW(_window.get(), WM_NULL, 0, 0);
    if (chosen == static_cast<UINT>(TrayCommand::EditSettings))
    {
        _lastEditTick = GetTickCount64();
        PostCommand(TrayCommand::EditSettings);
    }
    else if (chosen == static_cast<UINT>(TrayCommand::Exit))
    {
        PostCommand(TrayCommand::Exit);
    }
    else if (GetForegroundWindow() == _window.get())
    {
        // Cancelled from the keyboard (Esc): the keyboard focus goes back to the notification area rather than staying
        // on this invisible window. A click on another window has already moved the foreground there, and keeps it.
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd   = _window.get();
        data.uID    = kIconId;
        (void)_shellNotify(NIM_SETFOCUS, &data);
    }
}

void TrayIcon::PostCommand(TrayCommand command) noexcept
{
    // Posted, never called: the main window acts outside this window's procedure, which Exit destroys.
    if (_commandTarget)
    {
        (void)PostMessageW(_commandTarget, kCommandMessage, static_cast<WPARAM>(command), 0);
    }
}

void TrayIcon::PostAddResult(bool added) noexcept
{
    // Show returns its outcome; an add the owner makes later reaches the main window this way, so a failure is
    // recorded (tray-icon-failed) whichever path met it.
    if (_commandTarget)
    {
        (void)PostMessageW(_commandTarget, kAddResultMessage, static_cast<WPARAM>(added ? S_OK : S_FALSE), 0);
    }
}

LRESULT CALLBACK TrayIcon::WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
    auto* tray = reinterpret_cast<TrayIcon*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        tray = static_cast<TrayIcon*>(reinterpret_cast<const CREATESTRUCTW*>(lParam)->lpCreateParams);
        tray->_window.reset(window);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(tray));
    }
    return tray ? tray->HandleMessage(window, message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

LRESULT TrayIcon::HandleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
    if (message == kCallbackMessage)
    {
        const ULONGLONG now = GetTickCount64();
        switch (TrayIconActionFor(LOWORD(lParam), now, _lastEditTick, GetDoubleClickTime()))
        {
            case TrayIconAction::EditSettings:
                _lastEditTick = now;
                PostCommand(TrayCommand::EditSettings);
                break;
            case TrayIconAction::ShowMenu: ShowMenu(POINT{GET_X_LPARAM(wParam), GET_Y_LPARAM(wParam)}); break;
            case ::TrayIconAction::None:
            default: break;
        }
        return 0;
    }
    if (_taskbarCreatedMessage != 0 && message == _taskbarCreatedMessage)
    {
        // A new taskbar knows no icon: Explorer restarted, or started after RedXe at sign-in. The icon is loaded again
        // for the display scale the new taskbar has, and the retries start over.
        _registrationState = TrayRegistrationState::WaitingForTaskbar;
        _icon.reset();
        _addRetries = 0;
        PostAddResult(AddIconOrRetry());
        return 0;
    }
    switch (message)
    {
        case WM_TIMER:
            if (wParam == kAddRetryTimerId)
            {
                (void)KillTimer(window, kAddRetryTimerId);
                if (_registrationState == TrayRegistrationState::RetryScheduled)
                {
                    PostAddResult(AddIconOrRetry());
                }
                return 0;
            }
            break;
        case WM_CLOSE:
            // Only Hide ends the owner. A close from outside (Alt+F4 while the owner is the foreground window after its
            // menu was dismissed) is ignored, so the running dashboard keeps its icon and menu.
            return 0;
        case WM_DESTROY:
            // Every way the owner ends deletes the icon while the window still exists, so no icon outlives its owner.
            RemoveIcon();
            return 0;
        case WM_DPICHANGED:
            // The taskbar's display changed scale: the icon follows at the new small-icon size. The window stays hidden
            // and is not moved. The update keeps version 4: the shell reads the version only from NIM_SETVERSION, which
            // every NIM_ADD needs and a NIM_MODIFY does not. An icon not added yet takes the image with its next add.
            if (wil::unique_hicon icon = LoadIconForDpi())
            {
                if (Added())
                {
                    NOTIFYICONDATAW data{};
                    data.cbSize = sizeof(data);
                    data.hWnd   = window;
                    data.uID    = kIconId;
                    data.uFlags = NIF_ICON;
                    data.hIcon  = icon.get();
                    (void)_shellNotify(NIM_MODIFY, &data);
                }
                _icon = std::move(icon);
            }
            return 0;
        case WM_NCDESTROY:
            if (_window.get() == window)
            {
                (void)_window.release();
            }
            _registrationState = TrayRegistrationState::Hidden;
            _addRetries        = 0;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return DefWindowProcW(window, message, wParam, lParam);
        default: break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
