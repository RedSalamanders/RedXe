#include "Application.h"
#include "AccessibilityHost.h"
#include "Actions/ActionTargets.h"
#include "Common/Resources.h"
#include "HostActionCatalog.h"
#include "HostActions.h"
#include "PointerCancellation.h"
#include <DxUi/Failure.h>
#include <UIAutomation.h>

#include "CrashHandler.h"
#include "DisplayEnumeration.h"
#if defined(ENABLE_TESTS)
#include "FailureReports.h"
#endif
#include "FluentIcons.h"
#include "FrameScheduler.h"
#include "MonitorDiagnostics.h"
#include "NoticeWindow.h"
#include "PageNavigation.h"
#include "PlugInterfaces/Widget.h"
#include "Settings.h"
#include "SettingsShell.h"
#include "TextInputValidation.h"
#include "WidgetRaise.h"
#include "WidgetTextClient.h"
#include "WindowCapture.h"
#include "XeneonIsolation.h"
#include "resource.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <dwmapi.h>
#include <memory>
#include <new>
#include <ole2.h>
#include <shellapi.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <windowsx.h>

#pragma comment(lib, "wtsapi32.lib")

namespace
{
constexpr LONG kXeneonEdgeClientWidth        = 2560;
constexpr LONG kXeneonEdgeClientHeight       = 720;
constexpr UINT kWindowCloakChangedMessage    = WM_APP + 1;
constexpr wchar_t kWindowCloakHookProperty[] = L"RedXe.WindowCloakHook";

bool ReadWindowCloaked(HWND window) noexcept
{
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

void CALLBACK OnWindowCloakEvent(HWINEVENTHOOK hook, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD) noexcept
{
    if (window && object == OBJID_WINDOW && child == CHILDID_SELF && GetPropW(window, kWindowCloakHookProperty) == hook)
    {
        PostMessageW(window, kWindowCloakChangedMessage, 0, 0);
    }
}

PresentationSession ReadPresentationSession() noexcept
{
    LPWSTR buffer = nullptr;
    DWORD bytes   = 0;
    if (! WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx, &buffer, &bytes))
        return {};
    const auto release = wil::scope_exit([buffer]() noexcept { WTSFreeMemory(buffer); });
    const auto* info   = reinterpret_cast<const WTSINFOEXW*>(buffer);
    if (! info || bytes < sizeof(*info) || info->Level != 1)
        return {};
    const auto& session = info->Data.WTSInfoExLevel1;
    return {.connected = session.SessionState != WTSDisconnected, .locked = session.SessionFlags == WTS_SESSIONSTATE_LOCK};
}

[[nodiscard]] SettingsReloadStamp ToSettingsReloadStamp(const SettingsFileStamp& stamp) noexcept
{
    return SettingsReloadStamp{stamp.fileId, stamp.volumeSerialNumber, stamp.lastWriteTime, stamp.fileSize, stamp.hasExtendedIdentity};
}

// Window-kind styles (UI_Windowing.md). No kind has a redirection surface: the main window never paints
// with GDI; its chrome is drawn into the swap chain and native-widget containers are layered children with their own
// surfaces. A live switch between the standard kinds and the dock restyles the same window between these rows.
constexpr DWORD kStandardExtendedStyle = WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP;
constexpr DWORD kTitledWindowStyle     = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
constexpr DWORD kPopupWindowStyle      = WS_POPUP | WS_CLIPCHILDREN;
// Tool window: no taskbar button and no Alt+Tab entry, like the taskbar itself. Topmost so an autohide strip can
// always be reached; ABN_FULLSCREENAPP lowers it beneath a full-screen application.
constexpr DWORD kDockExtendedStyle = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP;

constexpr UINT kEditSettingsMenuCommand = 0x1000;
static_assert(kEditSettingsMenuCommand < 0xF000 && (kEditSettingsMenuCommand & 0x000F) == 0);

void AddSettingsToSystemMenu(HWND window, HINSTANCE instance) noexcept
{
    const HMENU menu = GetSystemMenu(window, FALSE);
    if (! menu || GetMenuState(menu, kEditSettingsMenuCommand, MF_BYCOMMAND) != static_cast<UINT>(-1))
    {
        return;
    }
    const auto text = RedXeResources::LoadEmbeddedStringResourceView(instance, IDS_MENU_EDIT_SETTINGS);
    std::array<wchar_t, 128> label{};
    if (! text.empty() && text.size() < label.size())
    {
        std::copy(text.begin(), text.end(), label.begin());
        (void)InsertMenuW(menu, SC_CLOSE, MF_BYCOMMAND | MF_STRING, kEditSettingsMenuCommand, label.data());
    }
}

// Session end (UI_Windowing.md "Window and rendering lifecycle"): one deadline, taken when WM_ENDSESSION
// arrives, bounds the whole teardown inside Windows' 5 s hung-application timeout. Each blocking stage waits only for
// what is left of it (PluginHost::TeardownStageMilliseconds): the device-lane drain and the launch stop at most their
// own bounds and never into the last kSessionEndLogFlushMilliseconds, which the log flush keeps and then takes with
// whatever else is left.
constexpr uint32_t kSessionEndMaximumMilliseconds  = 4500;
constexpr uint32_t kSessionEndLogFlushMilliseconds = 500;
static_assert(kSessionEndMaximumMilliseconds < 5000 && kSessionEndLogFlushMilliseconds < kSessionEndMaximumMilliseconds);

// The private messages the main window receives are distinct.
static_assert(TrayIcon::kCommandMessage != kWindowCloakChangedMessage && TrayIcon::kCommandMessage != SettingsWatcher::kSettingsChangedMessage &&
              TrayIcon::kCommandMessage != PluginHost::kDataSnapshotInvalidateMessage && TrayIcon::kCommandMessage != Application::kPageEdgeHoverMessage &&
              TrayIcon::kCommandMessage != PluginHost::kHostActionMessage && TrayIcon::kCommandMessage != PluginHost::kServiceLaneMessage &&
              TrayIcon::kCommandMessage != Application::kDockAppBarMessage && TrayIcon::kCommandMessage != Application::kScreenshotCompleteMessage);
static_assert(TrayIcon::kAddResultMessage != TrayIcon::kCommandMessage && TrayIcon::kAddResultMessage != kWindowCloakChangedMessage &&
              TrayIcon::kAddResultMessage != SettingsWatcher::kSettingsChangedMessage &&
              TrayIcon::kAddResultMessage != PluginHost::kDataSnapshotInvalidateMessage && TrayIcon::kAddResultMessage != Application::kPageEdgeHoverMessage &&
              TrayIcon::kAddResultMessage != PluginHost::kHostActionMessage && TrayIcon::kAddResultMessage != PluginHost::kServiceLaneMessage &&
              TrayIcon::kAddResultMessage != Application::kDockAppBarMessage && TrayIcon::kAddResultMessage != Application::kScreenshotCompleteMessage);
static_assert(Application::kDockAppBarMessage != Application::kScreenshotCompleteMessage);

// Every timer armed on the main window uses a distinct ID so WM_TIMER never shadows another handler.
static_assert(Application::kScreenshotTimerId != Application::kDockTimerId && Application::kScreenshotTimerId != HostActions::kHeldInputTimerId &&
              Application::kScreenshotTimerId != HostActions::kSequenceTimerId && Application::kScreenshotTimerId != Application::kDockDashboardResizeTimerId);
static_assert(Application::kDockTimerId != HostActions::kHeldInputTimerId && Application::kDockTimerId != HostActions::kSequenceTimerId &&
              Application::kDockTimerId != Application::kDockDashboardResizeTimerId);
static_assert(HostActions::kHeldInputTimerId != HostActions::kSequenceTimerId && HostActions::kHeldInputTimerId != Application::kDockDashboardResizeTimerId);
static_assert(HostActions::kSequenceTimerId != Application::kDockDashboardResizeTimerId);

// PlanDockAppBar's messages are the shell's ABM_* values; PlaceDockPass sends them as listed.
static_assert(kDockAppBarNew == ABM_NEW && kDockAppBarRemove == ABM_REMOVE && kDockAppBarQueryPos == ABM_QUERYPOS && kDockAppBarSetPos == ABM_SETPOS);

// Places a notice's text control and OK button in its current client area (NoticeWindow.h NoticeControlsForClient).
void LayoutNoticeControls(HWND notice) noexcept
{
    RECT client{};
    if (! GetClientRect(notice, &client))
    {
        return;
    }
    const NoticeControlLayout layout = NoticeControlsForClient(client.right - client.left, client.bottom - client.top);
    if (const HWND text = GetDlgItem(notice, kNoticeTextControlId))
    {
        (void)MoveWindow(text, layout.text.left, layout.text.top, layout.text.right - layout.text.left, layout.text.bottom - layout.text.top, TRUE);
    }
    if (const HWND button = GetDlgItem(notice, IDOK))
    {
        (void)MoveWindow(
            button, layout.button.left, layout.button.top, layout.button.right - layout.button.left, layout.button.bottom - layout.button.top, TRUE);
    }
}

[[nodiscard]] BOOL HostSetPointerCapture(HWND window, UINT32 pointerId) noexcept
{
    using Function = BOOL(WINAPI*)(HWND, UINT32);
    static const Function function =
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
        reinterpret_cast<Function>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetPointerCapture"));
    if (function)
    {
        return function(window, pointerId);
    }
    (void)SetCapture(window);
    return GetCapture() == window;
}

[[nodiscard]] POINT PointerScreenPixels(const POINTER_INFO& information) noexcept
{
    // ptPixelLocation is a predicted point that can miss a 48 DIP control on first contact.
    return information.ptPixelLocationRaw;
}

void HostReleasePointerCapture(HWND window, UINT32 pointerId) noexcept
{
    using Function = BOOL(WINAPI*)(HWND, UINT32);
    static const Function function =
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
        reinterpret_cast<Function>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "ReleasePointerCapture"));
    if (function)
    {
        (void)function(window, pointerId);
        return;
    }
    if (GetCapture() == window)
    {
        ReleaseCapture();
    }
}

struct TouchContact final
{
    UINT32 id = 0;
    POINT client{};
    UINT64 qpc = 0;
};

[[nodiscard]] uint32_t PointerKindFromId(UINT32 pointerId) noexcept
{
    POINTER_INFO information{};
    if (GetPointerInfo(pointerId, &information) && information.pointerType == PT_PEN)
    {
        return RedXePointerKindPen;
    }
    return RedXePointerKindTouch;
}

[[nodiscard]] uint32_t CollectInContactTouches(HWND window, UINT32 pointerId, std::array<TouchContact, 10>& contacts) noexcept
{
    std::array<POINTER_TOUCH_INFO, 10> frame{};
    UINT32 count = static_cast<UINT32>(frame.size());
    BOOL ok      = GetPointerFrameTouchInfo(pointerId, &count, frame.data());
    if (! ok && count > 0 && count <= frame.size())
    {
        ok = GetPointerFrameTouchInfo(pointerId, &count, frame.data());
    }
    if (ok)
    {
        uint32_t written = 0;
        for (UINT32 index = 0; index < count && written < contacts.size(); ++index)
        {
            const POINTER_INFO& information = frame[index].pointerInfo;
            if (information.pointerType != PT_TOUCH || (information.pointerFlags & POINTER_FLAG_INCONTACT) == 0)
            {
                continue;
            }
            POINT position = PointerScreenPixels(information);
            if (! ScreenToClient(window, &position))
            {
                continue;
            }
            contacts[written++] = TouchContact{information.pointerId, position, information.PerformanceCount};
        }
        if (written > 0)
        {
            return written;
        }
    }

    POINTER_INFO information{};
    if (! GetPointerInfo(pointerId, &information) || information.pointerType != PT_TOUCH || (information.pointerFlags & POINTER_FLAG_INCONTACT) == 0)
    {
        return 0;
    }
    POINT position = PointerScreenPixels(information);
    if (! ScreenToClient(window, &position))
    {
        return 0;
    }
    contacts[0] = TouchContact{pointerId, position, information.PerformanceCount};
    return 1;
}

#if defined(ENABLE_TESTS)
[[nodiscard]] HRESULT ValidateExecutableShellIcon() noexcept
{
    std::array<wchar_t, 1024> executablePath{};
    const DWORD length = GetModuleFileNameW(nullptr, executablePath.data(), static_cast<DWORD>(executablePath.size()));
    if (length == 0)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (length >= executablePath.size())
    {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    HICON extractedLarge = nullptr;
    HICON extractedSmall = nullptr;
    const UINT count     = ExtractIconExW(executablePath.data(), 0, &extractedLarge, &extractedSmall, 1);
    wil::unique_hicon largeIcon{extractedLarge};
    wil::unique_hicon smallIcon{extractedSmall};
    return count != 0 && largeIcon && smallIcon ? S_OK : HRESULT_FROM_WIN32(ERROR_RESOURCE_DATA_NOT_FOUND);
}
#endif

SIZE ScaleXeneonClientSize(UINT dpi) noexcept
{
    return SIZE{MulDiv(kXeneonEdgeClientWidth, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
                MulDiv(kXeneonEdgeClientHeight, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
}

[[nodiscard]] LONG DoubleActivateSlopPixels(UINT dpi) noexcept
{
    int systemSlop = 0;
    if (dpi != 0)
    {
        systemSlop = GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi) / 2;
    }
    if (systemSlop <= 0)
    {
        systemSlop = GetSystemMetrics(SM_CXDOUBLECLK) / 2;
    }
    return std::max(static_cast<LONG>(systemSlop), RaisedDipPixels(16, dpi));
}

HRESULT CalculateWindowSizeForDpi(DWORD windowStyle, DWORD extendedStyle, UINT dpi, SIZE& windowSize) noexcept
{
    if (dpi == 0)
    {
        return E_INVALIDARG;
    }

    const SIZE clientSize = ScaleXeneonClientSize(dpi);
    RECT bounds{0, 0, clientSize.cx, clientSize.cy};
    if (! AdjustWindowRectExForDpi(&bounds, windowStyle, FALSE, extendedStyle, dpi))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    windowSize = SIZE{bounds.right - bounds.left, bounds.bottom - bounds.top};
    return S_OK;
}

struct MonitorLookup final
{
    const wchar_t* deviceName = nullptr;
    RECT bounds{};
    bool found = false;
};

bool ContainsOrdinalIgnoreCase(std::wstring_view value, std::wstring_view expected) noexcept
{
    if (expected.empty() || expected.size() > value.size())
    {
        return false;
    }

    for (size_t offset = 0; offset <= value.size() - expected.size(); ++offset)
    {
        if (CompareStringOrdinal(value.data() + offset, static_cast<int>(expected.size()), expected.data(), static_cast<int>(expected.size()), TRUE) ==
            CSTR_EQUAL)
        {
            return true;
        }
    }
    return false;
}

BOOL CALLBACK FindMonitorByDeviceName(HMONITOR monitor, HDC, LPRECT, LPARAM context) noexcept
{
    auto* lookup = reinterpret_cast<MonitorLookup*>(context);
    MONITORINFOEXW information{};
    information.cbSize = sizeof(information);
    if (GetMonitorInfoW(monitor, &information) && CompareStringOrdinal(information.szDevice, -1, lookup->deviceName, -1, TRUE) == CSTR_EQUAL)
    {
        lookup->bounds = information.rcMonitor;
        lookup->found  = true;
        return FALSE;
    }
    return TRUE;
}

HRESULT FindXeneonDisplay(RECT& bounds, bool& found) noexcept
{
    found = false;

    try
    {
        UINT32 pathCount = 0;
        UINT32 modeCount = 0;
        LONG status      = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount);
        if (status != ERROR_SUCCESS)
        {
            return HRESULT_FROM_WIN32(static_cast<DWORD>(status));
        }

        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
        if (status != ERROR_SUCCESS)
        {
            return HRESULT_FROM_WIN32(static_cast<DWORD>(status));
        }

        for (UINT32 index = 0; index < pathCount; ++index)
        {
            const DISPLAYCONFIG_PATH_INFO& path = paths[index];
            DISPLAYCONFIG_TARGET_DEVICE_NAME targetName{};
            targetName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
            targetName.header.size      = sizeof(targetName);
            targetName.header.adapterId = path.targetInfo.adapterId;
            targetName.header.id        = path.targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&targetName.header) != ERROR_SUCCESS)
            {
                continue;
            }

            const std::wstring_view friendlyName{targetName.monitorFriendlyDeviceName};
            if (! ContainsOrdinalIgnoreCase(friendlyName, L"XENEON") && ! ContainsOrdinalIgnoreCase(friendlyName, L"CORSAIR"))
            {
                continue;
            }

            DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
            sourceName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            sourceName.header.size      = sizeof(sourceName);
            sourceName.header.adapterId = path.sourceInfo.adapterId;
            sourceName.header.id        = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS)
            {
                continue;
            }

            MonitorLookup lookup{sourceName.viewGdiDeviceName};
            EnumDisplayMonitors(nullptr, nullptr, FindMonitorByDeviceName, reinterpret_cast<LPARAM>(&lookup));
            if (lookup.found)
            {
                bounds = lookup.bounds;
                found  = true;
                return S_OK;
            }
        }
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        return E_FAIL;
    }

    return S_OK;
}

// Friendly display names for the dock's `name:<substring>` selector: one (GDI source name, target friendly name)
// pair per active display path, bounded like the display walk (kMaximumDisplays) so the lookup allocates nothing on the
// UI thread after the query buffers.
struct DisplayFriendlyName final
{
    std::array<wchar_t, CCHDEVICENAME> device{};
    std::array<wchar_t, 64> friendly{};
};

[[nodiscard]] size_t QueryDisplayFriendlyNames(std::array<DisplayFriendlyName, kMaximumDisplays>& names) noexcept
{
    size_t count = 0;
    try
    {
        UINT32 pathCount = 0;
        UINT32 modeCount = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
        {
            return 0;
        }
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        {
            return 0;
        }
        for (UINT32 index = 0; index < pathCount && count < names.size(); ++index)
        {
            const DISPLAYCONFIG_PATH_INFO& path = paths[index];
            DISPLAYCONFIG_TARGET_DEVICE_NAME targetName{};
            targetName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
            targetName.header.size      = sizeof(targetName);
            targetName.header.adapterId = path.targetInfo.adapterId;
            targetName.header.id        = path.targetInfo.id;
            DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
            sourceName.header.type      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            sourceName.header.size      = sizeof(sourceName);
            sourceName.header.adapterId = path.sourceInfo.adapterId;
            sourceName.header.id        = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&targetName.header) != ERROR_SUCCESS || DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS)
            {
                continue;
            }
            DisplayFriendlyName& entry = names[count++];
            (void)wcsncpy_s(entry.device.data(), entry.device.size(), sourceName.viewGdiDeviceName, _TRUNCATE);
            (void)wcsncpy_s(entry.friendly.data(), entry.friendly.size(), targetName.monitorFriendlyDeviceName, _TRUNCATE);
        }
    }
    catch (...)
    {
        return count;
    }
    return count;
}

// Evidence for the first-run edge (DockFirstRunEdge): a live autohide bar registered on `appBarEdge` of `monitor`,
// which is how an auto-hiding taskbar holds its edge without trimming the work area (DockAutohideBarHoldsEdge). RedXe's
// own dock never shows here: it reserves its strip instead of registering an autohide edge, and this runs before the
// window exists.
[[nodiscard]] bool AutohideBarOnEdge(UINT appBarEdge, const RECT& monitor) noexcept
{
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.uEdge  = appBarEdge;
    data.rc     = monitor;
    return DockAutohideBarHoldsEdge(reinterpret_cast<HWND>(SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &data)));
}

// The displays MakeFirstRunDock decided the bar from, for the dock-first-run record: a bar decided from a passing
// topology stays in the file, so the log says what was seen.
struct FirstRunTopology final
{
    size_t displays = 0;
    RECT monitor{};
    RECT work{};
    UINT dpi = USER_DEFAULT_SCREEN_DPI;
};

// The dock written into a default settings file installed without a XENEON (Core_Settings.md "Cold load and
// recovery"; UI_Windowing.md "First start without a XENEON"): an auto-hiding bar on the second screen
// when there is more than one display (DockFirstRunMonitor), on the best horizontal edge there (DockFirstRunEdge: the
// free bottom first, never an edge another display shares unless both are), as deep as the XENEON's proportions make
// it along that display (DockFirstRunThicknessDips).
[[nodiscard]] bool MakeFirstRunDock(DockSettings& dock, FirstRunTopology& topology) noexcept
{
    dock     = DefaultDockSettings();
    topology = FirstRunTopology{};
    // ResolveDockMonitor resolves the written selector over the same walk at runtime, so the display measured here is
    // the display the bar goes to.
    DisplayEnumeration displays;
    EnumerateDisplays(displays);
    const std::string_view monitorSelector = DockFirstRunMonitor(displays.count);
    RedXeActions::MonitorSelector selector{};
    bool fellBack       = false;
    const size_t chosen = RedXeActions::ParseMonitorSelector(monitorSelector, false, selector)
                              ? SelectDockMonitor(selector, {}, displays.candidates.data(), displays.count, fellBack)
                              : SIZE_MAX;
    if (chosen == SIZE_MAX)
    {
        return false;
    }
    const DockMonitorCandidate& display = displays.candidates[chosen];
    bool sharedTop                      = false;
    bool sharedBottom                   = false;
    for (size_t index = 0; index < displays.count; ++index)
    {
        if (index != chosen)
        {
            sharedTop    = sharedTop || DockDisplayTouchesEdge(display.monitor, displays.candidates[index].monitor, DockEdge::Top);
            sharedBottom = sharedBottom || DockDisplayTouchesEdge(display.monitor, displays.candidates[index].monitor, DockEdge::Bottom);
        }
    }
    dock.edge = DockFirstRunEdge(
        display.monitor, display.work, AutohideBarOnEdge(ABE_TOP, display.monitor), AutohideBarOnEdge(ABE_BOTTOM, display.monitor), sharedTop, sharedBottom);
    dock.mode = DockMode::Autohide;
    // Cleared first: SettingsText compares its whole buffer, and the default's text must leave no byte behind the new
    // one.
    dock.monitor = SettingsText{};
    monitorSelector.copy(dock.monitor.utf8.data(), monitorSelector.size());
    dock.monitor.bytes = static_cast<uint32_t>(monitorSelector.size());
    dock.thicknessDips = DockFirstRunThicknessDips(display.monitor, display.work, dock.edge, display.dpi);
    topology.displays  = displays.count;
    topology.monitor   = display.monitor;
    topology.work      = display.work;
    topology.dpi       = display.dpi;
    return true;
}

#if defined(ENABLE_TESTS)
[[nodiscard]] size_t CountGpuWidgets(const PluginManager& plugins) noexcept
{
    size_t count = 0;
    for (size_t index = 0; index < plugins.WidgetCount(); ++index)
    {
        count += plugins.GpuWidgetAt(index) ? 1U : 0U;
    }
    return count;
}
#endif

// The page a `page.goto` or `redxe.screenshot` target names: a page id, else a 0-based page index. UINT32_MAX when
// it names no page.
[[nodiscard]] uint32_t ResolveDashboardPageIndex(const AppSettings& settings, std::string_view target) noexcept
{
    for (uint32_t index = 0; index < settings.dashboard.pageCount; ++index)
    {
        if (SettingsIdEquals(settings.dashboard.pages[index].id.View(), target))
        {
            return index;
        }
    }
    int32_t parsed = 0;
    if (RedXeActions::ParseInteger(target, 0, 15, parsed) && static_cast<uint32_t>(parsed) < settings.dashboard.pageCount)
    {
        return static_cast<uint32_t>(parsed);
    }
    return UINT32_MAX;
}

#if defined(ENABLE_TESTS)
[[nodiscard]] bool PluginEnabled(const AppSettings& settings, std::string_view pluginId) noexcept
{
    const PluginSettings* plugin = FindPluginSettings(settings, pluginId);
    return plugin && plugin->enabled;
}

// Kept for the ENABLE_TESTS plugin-admission regression.
[[nodiscard]] HRESULT DisablePluginAndRemoveWidgets(AppSettings& settings, std::string_view pluginId) noexcept
{
    PluginSettings* plugin = FindPluginSettings(settings, pluginId);
    if (! plugin)
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    plugin->enabled = false;

    for (auto& page : settings.dashboard.pages)
    {
        std::erase_if(page.widgets, [pluginId](const WidgetInstanceSettings& widget) { return SettingsIdEquals(widget.pluginId.View(), pluginId); });
        page.widgetCount = static_cast<uint32_t>(page.widgets.size());
    }
    return ValidateAppSettings(settings);
}
#endif

// Logged before a failed live window-kind switch is rolled back: the reload is rejected and the previous kind stays.
void LogWindowKindSwitchFailed(HRESULT result) noexcept
{
    (void)RedXeHostLog(PluginHost::Instance().Interface(),
                       RedXeLogLevelWarning,
                       nullptr,
                       nullptr,
                       "window-kind-switch-failed",
                       "A settings reload could not switch the window kind; the previous kind is restored.",
                       result);
}

} // namespace

class ApplicationDropTarget final : public IDropTarget
{
public:
    explicit ApplicationDropTarget(Application* owner) noexcept : _owner(owner)
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID interfaceId, void** result) override
    {
        if (! result)
        {
            return E_POINTER;
        }
        *result = nullptr;
        if (interfaceId != IID_IUnknown && interfaceId != IID_IDropTarget)
        {
            return E_NOINTERFACE;
        }
        *result = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++_references;
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        return --_references;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keyState, POINTL screen, DWORD* effect) override
    {
        (void)data;
        return DragOver(keyState, screen, effect);
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD /*keyState*/, POINTL screen, DWORD* effect) override
    {
        if (! _owner || ! effect)
        {
            return E_POINTER;
        }
        POINT client{screen.x, screen.y};
        if (_owner->_window)
        {
            ScreenToClient(_owner->_window.get(), &client);
        }
        return _owner->HandleOleDragOver(client, effect);
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        if (_owner)
        {
            _owner->HandleOleDragLeave();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD /*keyState*/, POINTL screen, DWORD* effect) override
    {
        if (! _owner || ! data || ! effect)
        {
            return E_POINTER;
        }
        POINT client{screen.x, screen.y};
        if (_owner->_window)
        {
            ScreenToClient(_owner->_window.get(), &client);
        }
        std::array<std::array<wchar_t, 520>, 8> storage{};
        std::array<const wchar_t*, 8> targets{};
        uint32_t count = 0;
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        if (SUCCEEDED(data->GetData(&format, &medium)) && medium.hGlobal)
        {
            const HDROP drop = static_cast<HDROP>(GlobalLock(medium.hGlobal));
            if (drop)
            {
                const UINT files = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                for (UINT index = 0; index < files && count < targets.size(); ++index)
                {
                    const UINT length = DragQueryFileW(drop, index, nullptr, 0);
                    if (length == 0 || length >= storage[count].size())
                    {
                        continue;
                    }
                    if (DragQueryFileW(drop, index, storage[count].data(), static_cast<UINT>(storage[count].size())) != 0)
                    {
                        targets[count] = storage[count].data();
                        ++count;
                    }
                }
                GlobalUnlock(medium.hGlobal);
            }
            ReleaseStgMedium(&medium);
        }
        FORMATETC textFormat{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM textMedium{};
        if (count < targets.size() && SUCCEEDED(data->GetData(&textFormat, &textMedium)) && textMedium.hGlobal)
        {
            const auto* text = static_cast<const wchar_t*>(GlobalLock(textMedium.hGlobal));
            if (text && text[0] != L'\0')
            {
                size_t length = 0;
                while (text[length] != L'\0' && length + 1 < storage[count].size())
                {
                    ++length;
                }
                if (length >= 3)
                {
                    bool url      = (text[0] >= L'A' && text[0] <= L'Z') || (text[0] >= L'a' && text[0] <= L'z');
                    size_t cursor = 1;
                    while (url && cursor < length)
                    {
                        const wchar_t value = text[cursor];
                        if (! ((value >= L'A' && value <= L'Z') || (value >= L'a' && value <= L'z') || (value >= L'0' && value <= L'9') || value == L'+' ||
                               value == L'.' || value == L'-'))
                        {
                            break;
                        }
                        ++cursor;
                    }
                    if (url && cursor >= 2 && cursor < length && text[cursor] == L':')
                    {
                        std::memcpy(storage[count].data(), text, (length + 1) * sizeof(wchar_t));
                        targets[count] = storage[count].data();
                        ++count;
                    }
                }
            }
            if (text)
            {
                GlobalUnlock(textMedium.hGlobal);
            }
            ReleaseStgMedium(&textMedium);
        }
        return _owner->HandleOleDrop(client, targets.data(), count, effect);
    }

private:
    Application* _owner = nullptr;
    ULONG _references   = 1;
};

Application::Application(HINSTANCE instance, bool forceWarp) noexcept : _instance(instance), _forceWarp(forceWarp)
{
    _pluginManager.reset(new (std::nothrow) PluginManager());
    _dashboardHost.reset(new (std::nothrow) DashboardHost());
    LARGE_INTEGER frequency{};
    if (QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0)
    {
        _qpcFrequency = static_cast<UINT64>(frequency.QuadPart);
    }
}

Application::~Application()
{
    if (_screenshotWorker.joinable())
    {
        _screenshotWorker.join();
    }
    _displayPowerNotification.reset();
    CloseSettingsError();
    if (_actionNoticeDialog && IsWindow(_actionNoticeDialog))
    {
        (void)DestroyWindow(_actionNoticeDialog);
        _actionNoticeDialog = nullptr;
    }
    CloseMainWindow();
    _dropTarget.reset();
    if (_oleInitialized)
    {
        OleUninitialize();
        _oleInitialized = false;
    }
    if (_classRegistered)
    {
        UnregisterClassW(kSettingsDialogClassName, _instance);
        UnregisterClassW(kWindowClassName, _instance);
    }
}

int Application::Run(int showCommand, std::wstring_view settingsPath) noexcept
{
    if (! _pluginManager || ! _dashboardHost)
    {
        OutputDebugStringW(L"Dashboard host allocation failed.\n");
        return 1;
    }

    // Discovery runs before the settings load: a default file installed because it was missing, on a machine without
    // a XENEON, carries the first-run dock instead of leading to the missing-display prompt.
    RECT xeneonBounds{};
    const RECT* requestedTargetBounds = nullptr;
    bool requestedFullscreen          = false;
    bool xeneonFound                  = false;
    HRESULT result                    = FindXeneonDisplay(xeneonBounds, xeneonFound);
    if (FAILED(result))
    {
#if defined(_DEBUG)
        OutputDebugStringW(L"XENEON display discovery failed; using default window placement.\n");
#else
        OutputDebugStringW(L"XENEON display discovery failed; offering windowed fallback.\n");
#endif
    }
    _xeneonBounds = xeneonBounds;
    _xeneonFound  = xeneonFound;
    HostActions::SetXeneonDisplay(_xeneonBounds, _xeneonFound);
    // The store makes the first-run dock only when it installs the default file because it is missing, so a start
    // that finds the file walks no display and asks Explorer nothing for it.
    FirstRunTopology firstRunTopology{};
    const FirstRunDockProvider firstRunDock =
        DockFirstRunOffered(SUCCEEDED(result), xeneonFound, ! settingsPath.empty(), GetSystemMetrics(SM_REMOTESESSION) != 0)
            ? FirstRunDockProvider{[](void* topology, DockSettings& dock) noexcept
    { return MakeFirstRunDock(dock, *static_cast<FirstRunTopology*>(topology)); },
                                   &firstRunTopology}
            : FirstRunDockProvider{};

    result = _settingsStore.Initialize(false, settingsPath, _settings, {}, firstRunDock);
    if (FAILED(result) || ! _settings)
    {
        OutputDebugStringW(L"Settings initialization or validation failed.\n");
        return 1;
    }
    if (! _settingsStore.LogsDirectory().empty())
    {
        (void)PluginHost::Instance().SetLogDirectory(_settingsStore.LogsDirectory().c_str());
        (void)PluginHost::Instance().SetLogRetentionDays(_settings->logRetentionDays);
    }
    if (_settingsStore.UsedInitialFallback() && ! _unattended)
    {
        const auto title = RedXeResources::LoadStringResource(_instance, IDS_WINDOW_SETTINGS);
        MessageBoxW(nullptr, _settingsStore.InitialNotice().c_str(), title.c_str(), MB_OK | MB_ICONERROR);
    }
    else if (_settingsStore.UsedInitialFallback())
    {
        // Nobody answers a box in an unattended run: the notice is one Warning record instead.
        std::array<char, 1024> notice{};
        const bool converted =
            WideCharToMultiByte(CP_UTF8, 0, _settingsStore.InitialNotice().c_str(), -1, notice.data(), static_cast<int>(notice.size()), nullptr, nullptr) > 1;
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "settings-fallback-notice",
                           converted ? notice.data() : "The settings file could not be used; a default was loaded.");
    }
    PluginHost::Instance().LogRetiredServiceSettings(*_settings);
    if (_settingsStore.InstalledFirstRunDock())
    {
        // The topology the bar was decided from: the file keeps it after a display that was off or still enumerating
        // comes back.
        const RECT& monitor = firstRunTopology.monitor;
        const RECT& work    = firstRunTopology.work;
        std::array<char, 384> message{};
        (void)std::snprintf(message.data(),
                            message.size(),
                            "No XENEON display was found; the installed settings run RedXe as an auto-hiding bar on "
                            "the %s edge of the %.*s display, decided from %zu active displays: that display is "
                            "%ldx%ld at (%ld,%ld), its work area %ldx%ld at (%ld,%ld), %u DPI.",
                            DockEdgeName(_settings->dock.edge),
                            static_cast<int>(_settings->dock.monitor.bytes),
                            _settings->dock.monitor.utf8.data(),
                            firstRunTopology.displays,
                            monitor.right - monitor.left,
                            monitor.bottom - monitor.top,
                            monitor.left,
                            monitor.top,
                            work.right - work.left,
                            work.bottom - work.top,
                            work.left,
                            work.top,
                            firstRunTopology.dpi);
        (void)RedXeHostLog(PluginHost::Instance().Interface(), RedXeLogLevelInfo, nullptr, nullptr, "dock-first-run", message.data());
    }

    // The dock window kind replaces the titled and fullscreen rows of the mode table for this process, in both
    // configurations and on any monitor; the XENEON is only what the `xeneon` selector resolves to.
    _dock       = EffectiveDockSettings(_settings->dock, _dockOverrides);
    _dockActive = _dock.edge != DockEdge::None;

    if (xeneonFound)
    {
        requestedTargetBounds = &xeneonBounds;
#if ! defined(_DEBUG)
        requestedFullscreen = true;
#endif
    }
#if ! defined(_DEBUG)
    else if (! _dockActive && ! _unattended)
    {
        // Owned by UI_Windowing.md: Release prompts for a windowed fallback, Debug never does, and an
        // unattended run takes the fallback window without asking.
        const int choice = RedXeResources::MessageBoxResource(
            nullptr, _instance, IDS_XENEON_MISSING_PROMPT, IDS_XENEON_MISSING_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND);
        if (choice != IDYES)
        {
            return 0;
        }
    }
#endif

    result = RegisterWindowClass();
    if (FAILED(result))
    {
        OutputDebugStringW(L"RegisterWindowClass failed.\n");
        return 1;
    }

    result = _dockActive ? CreateDockWindow(true) : CreateMainWindow(true, requestedTargetBounds, requestedFullscreen);
    if (FAILED(result))
    {
        OutputDebugStringW(_dockActive ? L"CreateDockWindow failed.\n" : L"CreateMainWindow failed.\n");
        return 2;
    }

    result = OleInitialize(nullptr);
    if (FAILED(result))
    {
        OutputDebugStringW(L"OleInitialize failed.\n");
        return 2;
    }
    _oleInitialized = true;
    _dropTarget.reset(new (std::nothrow) ApplicationDropTarget(this));
    if (! _dropTarget)
    {
        return 2;
    }
    result = RegisterDragDrop(_window.get(), _dropTarget.get());
    if (FAILED(result))
    {
        OutputDebugStringW(L"RegisterDragDrop failed.\n");
        return 2;
    }
    _dropRegistered = true;
    PluginHost::Instance().SetSettingsPersistHandler(&Application::SettingsPersistThunk, this);

    result = _pluginManager->Initialize(*_settings);
    if (FAILED(result))
    {
        OutputDebugStringW(L"Bundled plugin initialization failed.\n");
        return 3;
    }

    result = InitializeDashboardRuntime();
    if (FAILED(result))
    {
        OutputDebugStringW(L"Dashboard or renderer initialization failed.\n");
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelError,
                           nullptr,
                           nullptr,
                           "runtime-init-failed",
                           "Dashboard or renderer initialization failed.",
                           result);
        return 5;
    }
    // Services start after the first page is live: a failed service logs and never blocks startup.
    PluginHost::Instance().SetHostActionHandler(&Application::HostActionThunk, &Application::HostActionCompletedThunk, this);
    (void)PluginHost::Instance().StartServices(*_settings);
    PublishHostState();
    ShowActionNotices();

    // The independently shown crash notice keeps a dock or isolated tool window from taking focus on dismissal.
    _xeneonIsolationAllowed     = ! _unattended;
    const bool isolateLaunch    = XeneonIsolationActive(_settings->isolateXeneonDisplay, _xeneonIsolationAllowed, _dockActive, _xeneonFound, true);
    const bool noticeBeforeShow = _dockActive || isolateLaunch;
    const bool showCrashNotice  = ! _unattended && showCommand != SW_HIDE;
    if (noticeBeforeShow && showCrashNotice)
    {
        CrashHandler::ShowPreviousCrashUiIfPresent(nullptr);
    }
    // A dock (or an isolated XENEON display) is shown without taking the focus: the user's current window keeps focus.
    if (isolateLaunch)
    {
        ApplyXeneonWindowChrome(true);
        _xeneonIsolated = true;
    }
    ShowWindow(_window.get(), XeneonStartupShowCommand(showCommand, noticeBeforeShow));
    UpdateWindow(_window.get());
    _windowVisible = IsWindowVisible(_window.get()) != FALSE;
    if (! noticeBeforeShow && showCrashNotice)
    {
        CrashHandler::ShowPreviousCrashUiIfPresent(_window.get());
    }
    if (! _window)
    {
        return FAILED(_runtimeFailure) ? 5 : 0;
    }
    // The notification-area icon belongs to an interactive run; RunSelfTest never allows it.
    _trayIconAllowed = true;
    ApplyTrayIconSettings();
    ApplyXeneonIsolationSettings();
    if (! _unattended && _windowVisible)
    {
        RedXeSettingsShell::QueueTaskbarSettings(_settingsStore.SettingsPath());
    }

    result = _settingsWatcher.Start(_window.get(), _settingsStore.SettingsDirectory());
    if (FAILED(result))
    {
        OutputDebugStringW(L"Settings watcher initialization failed.\n");
        return 7;
    }

    const auto startTime = std::chrono::steady_clock::now();
    _probe.Start(_probeSeconds, GetTickCount64());
    float previousElapsedSeconds = 0.0f;
    MSG message{};
    while (_window)
    {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                if (FAILED(_runtimeFailure))
                {
                    (void)RedXeHostLog(PluginHost::Instance().Interface(),
                                       RedXeLogLevelError,
                                       nullptr,
                                       nullptr,
                                       "runtime-failed",
                                       "The frame loop stopped on a failure.",
                                       _runtimeFailure);
                }
                return FAILED(_runtimeFailure) ? 5 : static_cast<int>(message.wParam);
            }
            if (_textServices &&
                (message.message == WM_KEYDOWN || message.message == WM_KEYUP || message.message == WM_SYSKEYDOWN || message.message == WM_SYSKEYUP))
            {
                RefreshTextServices();
                bool handled = false;
                (void)_textServices->PreTranslate(message, handled);
                if (handled)
                {
                    RefreshTextServices();
                    continue;
                }
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }

        if (! _window)
        {
            break;
        }

        TickRuntimeProbe();

        if (_pageSwipe.IsSettleTickActive())
        {
            TickPageSettle();
        }
        if (_widgetRaise.IsSettling())
        {
            TickRaiseSettle();
        }
        if (_screenshot.IsActive() && TickScreenshot())
        {
            CloseMainWindow();
            continue;
        }
        // Every hold input (pointer, activation, pan, settle, raise, dialog, capture) changes through a message or
        // a tick above, so one evaluation per loop turn sees each change; an unchanged state costs a few compares.
        EvaluateDockHolds();

        const HostFrameState frameState{
            .windowVisible            = _windowVisible && ! _windowMinimized,
            .displayPoweredOn         = _displayPoweredOn,
            .rendererSuspended        = _renderer.IsSuspended(),
            .windowCloaked            = _windowCloaked,
            .continuousFramesRequired = DashboardRequiresContinuousFrames(),
            .frameInvalidated         = _frameInvalidated,
            .pageNavigationActive     = _pageSwipe.RequiresContinuousFrames(),
            // A dock slide is visible motion like a raise settle: every frame presents until it ends.
            .overlayMotionActive = OverlayMotionInProgress() || _dockSlideActive,
            .dockHidden          = DockHidden(),
            .sessionAvailable    = _presentationSession.Available(),
        };
        if (SelectHostFrameAction(frameState) == HostFrameAction::WaitForMessage)
        {
            _continuousFramePacer.Reset();
            _continuousFrameWait.Cancel();
            if (_dockSlideActive)
            {
                // No frame will show the slide's next step (a hidden window, the display off, a suspended renderer):
                // it ends at once at the size the reveal state asks for.
                SettleDockSlide();
                continue;
            }
            result = UpdateDashboardVisibility();
            if (FAILED(result))
            {
                RecordRuntimeFailure(result, "visibility-failed");
                CloseMainWindow();
                continue;
            }
            (void)WaitUntilMessage();
            continue;
        }

        if (! WaitForFrameLatency() || ! WaitForContinuousFrameDeadline(frameState))
        {
            // Input arrived while a back buffer was still in flight: dispatch it before building the frame.
            continue;
        }
        const uint64_t waitedGeneration = _renderer.FrameLatencyGeneration();
        if (_dockSlideActive)
        {
            // The slide steps here, after the wait and right before the frame that shows the step, so the window size
            // and the top or left translation reach DWM with that frame's Present rather than one composition early.
            TickDockSlide();
        }
        if (_renderer.FrameLatencyGeneration() != waitedGeneration)
        {
            // A sent window message during the slide moved the host to another swap chain.
            _continuousFramePacer.ConsumeFrameLatency();
            continue;
        }

        const std::chrono::duration<float> elapsed = std::chrono::steady_clock::now() - startTime;
        const float elapsedSeconds                 = elapsed.count();
        const float deltaSeconds                   = elapsedSeconds - previousElapsedSeconds;
        previousElapsedSeconds                     = elapsedSeconds;
        bool focusedViewPrepared                   = false;
        uint64_t preparedWidgets                   = 0;
        result = _renderer.PrepareWidgets(_keyboard.index, &focusedViewPrepared, _accessibility ? &preparedWidgets : nullptr);
        if (focusedViewPrepared || result == S_FALSE)
            RefreshTextServices(focusedViewPrepared);
        RefreshAccessibility(preparedWidgets);
        PresentationOutcome outcome = FAILED(result) ? PresentationOutcome::Failed : PresentationOutcome::Skipped;
        bool presentAttempted       = false;
        if (result == S_OK)
        {
            result           = _renderer.Render(elapsedSeconds, deltaSeconds, &outcome);
            presentAttempted = _renderer.LastFramePresentAttempted();
        }
        else if (result == S_FALSE && _renderer.FrameLatencyGeneration() != waitedGeneration)
        {
            outcome = PresentationOutcome::Rebuilt;
        }
        _continuousFramePacer.FinishFrame(_renderer.FrameLatencyGeneration(), presentAttempted);
        if (FAILED(result))
        {
            RecordRuntimeFailure(result, "render-failed");
            OutputDebugStringW(L"Frame rendering failed.\n");
            CloseMainWindow();
            continue;
        }
        const PresentationFollowUp followUp =
            EvaluatePresentationOutcome(outcome, _frameInvalidated, _settings->continuousFrameRate, frameState.continuousFramesRequired);
        _frameInvalidated = followUp.nextFrameInvalidated;
        if (followUp.refreshScheduledDeadline)
        {
            RefreshScheduledFrameDeadline();
        }
        else
        {
            ClearScheduledFrameDeadline();
        }
        if (followUp.advanceContinuousPacer && ! DockHidden())
        {
            _continuousFramePacer.Presented(ContinuousFramePacer::Clock::now());
        }
        else
        {
            _continuousFramePacer.Reset();
            _continuousFrameWait.Cancel();
        }
        FlushPendingTransitionStage();
        result = UpdateDashboardVisibility();
        if (FAILED(result))
        {
            RecordRuntimeFailure(result, "visibility-failed");
            CloseMainWindow();
        }
        else if (followUp.waitForMessageBeforeRetry)
        {
            (void)WaitUntilMessage();
        }
    }

    if (FAILED(_runtimeFailure))
    {
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelError,
                           nullptr,
                           nullptr,
                           "runtime-failed",
                           "The frame loop stopped on a failure.",
                           _runtimeFailure);
    }
    return FAILED(_runtimeFailure) ? 5 : 0;
}

#if defined(ENABLE_TESTS)
namespace
{
// `--self-test`'s exit code for a failed check, as `--help` documents it (CommandLine.h). A failed Debug runtime check
// ends the run with 3 and any other abort() with 4 (Common/FailureReports.h), so the codes never overlap.
constexpr int kSelfTestFailedExitCode = 6;

// A failed self-test check names itself, with its HRESULT when there is one, on the debugger output and on stderr,
// which test.ps1 keeps in RedXe.self-test.log, and ends the self-test.
int FailSelfTest(const wchar_t* check, HRESULT result = S_OK) noexcept
{
    std::array<wchar_t, 512> text{};
    if (FAILED(result))
    {
        static_cast<void>(
            _snwprintf_s(text.data(), text.size(), _TRUNCATE, L"RedXe --self-test: %ls HRESULT 0x%08X.\n", check, static_cast<unsigned int>(result)));
    }
    else
    {
        static_cast<void>(_snwprintf_s(text.data(), text.size(), _TRUNCATE, L"RedXe --self-test: %ls\n", check));
    }
    OutputDebugStringW(text.data());
    RedXeFailureReports::WriteToStandardError(text.data());
    return kSelfTestFailedExitCode;
}
} // namespace

bool Application::SelfTestWindowKindIs(bool dock) const noexcept
{
#if defined(_DEBUG)
    constexpr bool releaseBuild = false;
#else
    constexpr bool releaseBuild = true;
#endif
    const HWND window = _window.get();
    DXGI_SWAP_CHAIN_DESC1 chain{};
    const SIZE canvas = DashboardCanvasSize();
    if (! window || IsWindowVisible(window) || _windowVisible || _dockActive != dock || ! _rendererReady || FAILED(_renderer.GetSwapChainDescription(chain)) ||
        chain.Scaling != (dock ? DXGI_SCALING_NONE : DXGI_SCALING_STRETCH) || static_cast<LONG>(chain.Width) != canvas.cx ||
        static_cast<LONG>(chain.Height) != canvas.cy)
    {
        return false;
    }
    const DWORD style         = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
    const DWORD extendedStyle = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE));
    const bool popup          = (style & WS_POPUP) != 0 && (style & WS_CAPTION) == 0;
    if (dock)
    {
        return popup && (extendedStyle & (WS_EX_APPWINDOW | WS_EX_TOOLWINDOW)) == WS_EX_TOOLWINDOW;
    }
    RECT client{};
    const SIZE exact  = ScaleXeneonClientSize(GetDpiForWindow(window));
    const bool titled = (style & kTitledWindowStyle) == kTitledWindowStyle && (style & WS_POPUP) == 0 && GetClientRect(window, &client) &&
                        client.right - client.left == exact.cx && client.bottom - client.top == exact.cy;
    return ! _dockAppBar.registered && (extendedStyle & (WS_EX_APPWINDOW | WS_EX_TOOLWINDOW | WS_EX_TOPMOST)) == WS_EX_APPWINDOW &&
           (releaseBuild && _xeneonFound ? popup : titled);
}

// Hidden startup validation for `--self-test`. It shares Application's startup steps but never shows a window and
// never enters the frame loop, so the production Run above carries no test branches and no `selfTest` parameter.
// It MUST NOT call SetLogDirectory: diagnostics stay off `%LocalAppData%` and the deployed tree; a failed check goes
// to stderr instead (FailSelfTest), and so do the host's Warning and Error records (PluginHost::SetStandardErrorLog).
//
// UI_Windowing.md owns this mode: skip the startup display discovery and prompts, create the titled
// window hidden, validate its DPI-adjusted client dimensions, render one frame, switch the hidden window's kind live
// and back, and exit.
int Application::RunSelfTest(std::wstring_view settingsPath) noexcept
{
    // The self-test keeps its hidden titled window: pinning the edge to none, as `--dock none` does, keeps a document
    // `dock` from switching the window kind when the smoke test re-applies settings. Only the window-kind check below
    // lifts the pin, for the switches it makes itself.
    _dockOverrides         = DockOverrides{};
    _dockOverrides.hasEdge = true;
    _dockOverrides.edge    = DockEdge::None;
    PluginHost::Instance().SetNetworkAccessEnabled(false);
    PluginHost::Instance().SetControlAccessEnabled(false);
    // Services start in self-test too, but with device access disabled: no HID handle, hotplug registration, or
    // injected input, so the validation stays hardware-independent.
    PluginHost::Instance().SetDeviceAccessEnabled(false);
    // No log is opened, so a failed check's log on stderr also holds the host records that explain it, such as the
    // plugin whose module could not be mapped.
    PluginHost::Instance().SetStandardErrorLog(true);
    if (! _pluginManager || ! _dashboardHost)
    {
        return FailSelfTest(L"Dashboard host allocation failed.", E_OUTOFMEMORY);
    }

    HRESULT result = _settingsStore.Initialize(true, settingsPath, _settings);
    if (FAILED(result) || ! _settings)
    {
        return FailSelfTest(L"Settings initialization or validation failed.", result);
    }
    result = ValidateExecutableShellIcon();
    if (FAILED(result))
    {
        return FailSelfTest(L"The executable does not expose extractable large and small shell icons.", result);
    }

    result = RegisterWindowClass();
    if (FAILED(result))
    {
        return FailSelfTest(L"RegisterWindowClass failed.", result);
    }

    result = CreateMainWindow(false, nullptr, false);
    if (FAILED(result))
    {
        return FailSelfTest(L"CreateMainWindow failed.", result);
    }
    // Check the real system menu and deferred dispatch without showing the menu or launching an editor.
    const HMENU systemMenu = GetSystemMenu(_window.get(), FALSE);
    if (! systemMenu || GetMenuState(systemMenu, kEditSettingsMenuCommand, MF_BYCOMMAND) == static_cast<UINT>(-1) ||
        GetMenuState(systemMenu, SC_CLOSE, MF_BYCOMMAND) == static_cast<UINT>(-1))
    {
        return FailSelfTest(L"The titled window system menu does not offer Edit settings and Close.");
    }
    const int systemMenuCount = GetMenuItemCount(systemMenu);
    (void)SendMessageW(_window.get(), WM_SYSCOMMAND, kEditSettingsMenuCommand | 1U, 0);
    MSG settingsCommand{};
    if (! PeekMessageW(&settingsCommand, _window.get(), TrayIcon::kCommandMessage, TrayIcon::kCommandMessage, PM_REMOVE) ||
        settingsCommand.wParam != static_cast<WPARAM>(TrayCommand::EditSettings))
    {
        return FailSelfTest(L"The system menu did not post the notification icon's Edit settings command.");
    }

    // TaskbarCreated is registered with the class and admitted in WM_CREATE, so a dock hears it from before its first
    // placement (CreateDockWindow), whose refused ABM_NEW it renews.
    if (_taskbarCreatedMessage == 0 || ! _taskbarCreatedAdmitted)
    {
        return FailSelfTest(L"The window was created before it could hear TaskbarCreated.");
    }

#if defined(ENABLE_TESTS)
    {
        // Use the real main-window dispatch. Device access is disabled, so the sequence only updates the counters.
        const HWND fixtureWindow     = _window.get();
        const auto* keyPress         = HostActionCatalog::Find("keys.press");
        const uint32_t initialInputs = HostActions::CopyCounters().injectedInputs;
        HostActions::SetHostWindow(fixtureWindow, nullptr);
        _dockDashboardResizePending = true;
        const auto clear            = wil::scope_exit([&]() noexcept
        {
            (void)KillTimer(fixtureWindow, kDockDashboardResizeTimerId);
            HostActions::SetHostWindow(nullptr, nullptr);
            _dockDashboardResizePending = false;
        });
        if (! keyPress || ! SetTimer(fixtureWindow, kDockDashboardResizeTimerId, 16, nullptr) ||
            HostActions::Execute(*keyPress, "Ctrl+A,wait:35,Ctrl+B", false, nullptr) != S_FALSE ||
            HostActions::CopyCounters().injectedInputs != initialInputs + 4)
            return FailSelfTest(L"The dock resize and key sequence timers could not be armed together.");

        const uint64_t deadline = GetTickCount64() + 1000;
        while (GetTickCount64() < deadline && (_dockDashboardResizePending || HostActions::CopyCounters().injectedInputs != initialInputs + 8))
        {
            (void)MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_TIMER, MWMO_INPUTAVAILABLE);
            MSG timer{};
            if (PeekMessageW(&timer, fixtureWindow, WM_TIMER, WM_TIMER, PM_REMOVE))
                DispatchMessageW(&timer);
        }
        if (_dockDashboardResizePending || HostActions::CopyCounters().injectedInputs != initialInputs + 8)
            return FailSelfTest(L"The main window did not dispatch the dock resize and key sequence timers independently.");
    }
#endif

    RECT clientBounds{};
    const UINT windowDpi            = GetDpiForWindow(_window.get());
    const SIZE expectedClientSize   = ScaleXeneonClientSize(windowDpi);
    const DWORD windowStyle         = static_cast<DWORD>(GetWindowLongPtrW(_window.get(), GWL_STYLE));
    const DWORD windowExtendedStyle = static_cast<DWORD>(GetWindowLongPtrW(_window.get(), GWL_EXSTYLE));
    if (windowDpi == 0 || (windowStyle & WS_CLIPCHILDREN) == 0 || (windowExtendedStyle & WS_EX_NOREDIRECTIONBITMAP) == 0 ||
        ! GetClientRect(_window.get(), &clientBounds) || clientBounds.right - clientBounds.left != expectedClientSize.cx ||
        clientBounds.bottom - clientBounds.top != expectedClientSize.cy)
    {
        return FailSelfTest(L"The default client area does not match the current monitor DPI.");
    }

    {
        const RECT reachable = ReachableClientRect();
        const uint32_t walks = _reachableClientDisplayWalks;
        for (uint32_t index = 0; index < 1000; ++index)
        {
            const RECT cached = ReachableClientRect();
            if (! EqualRect(&reachable, &cached) || _reachableClientDisplayWalks != walks)
            {
                return FailSelfTest(L"Unchanged page-edge geometry repeated a display enumeration.");
            }
        }
        // A notification to this hidden test window exercises production invalidation without changing the desktop.
        (void)SendMessageW(_window.get(), WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
        const RECT refreshed = ReachableClientRect();
        if (! EqualRect(&reachable, &refreshed) || _reachableClientDisplayWalks != walks + 1)
        {
            return FailSelfTest(L"A work-area notification did not refresh page-edge geometry exactly once.");
        }
    }

    {
        // Native-widget containers are layered children. Windows honors WS_EX_LAYERED on a child only for processes
        // whose manifest declares Windows 8 or later, so prove it here rather than at the first native attach.
        const wil::unique_hwnd layeredProbe(CreateWindowExW(WS_EX_NOPARENTNOTIFY | WS_EX_LAYERED,
                                                            L"STATIC",
                                                            L"",
                                                            WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                                            0,
                                                            0,
                                                            1,
                                                            1,
                                                            _window.get(),
                                                            nullptr,
                                                            nullptr,
                                                            nullptr));
        if (! layeredProbe || ! SetLayeredWindowAttributes(layeredProbe.get(), 0, 255, LWA_ALPHA))
        {
            return FailSelfTest(L"Layered child containers are unavailable; the manifest must declare Windows 8 or later.");
        }
    }

    (void)SetEnvironmentVariableW(L"REDXE_AUTOMATED_HOST", L"1");
    result = OleInitialize(nullptr);
    if (FAILED(result))
    {
        return FailSelfTest(L"OleInitialize failed.", result);
    }
    _oleInitialized = true;
    result          = RedXeSettingsShell::ValidateTaskbarSettingsLink();
    if (FAILED(result))
    {
        return FailSelfTest(L"The taskbar settings task did not preserve the editor command and profile path.", result);
    }
    _dropTarget.reset(new (std::nothrow) ApplicationDropTarget(this));
    if (! _dropTarget)
    {
        return FailSelfTest(L"Drop target allocation failed.", E_OUTOFMEMORY);
    }
    result = RegisterDragDrop(_window.get(), _dropTarget.get());
    if (FAILED(result))
    {
        return FailSelfTest(L"RegisterDragDrop failed.", result);
    }
    _dropRegistered = true;
    PluginHost::Instance().SetSettingsPersistHandler(&Application::SettingsPersistThunk, this);

#if defined(ENABLE_TESTS)
    if (PluginEnabled(*_settings, "builtin.matrix-rain"))
    {
        std::unique_ptr<AppSettings> matrixDisabled{new (std::nothrow) AppSettings{*_settings}};
        if (! matrixDisabled)
        {
            return FailSelfTest(L"The conditional-load test could not copy the settings.", E_OUTOFMEMORY);
        }
        result = DisablePluginAndRemoveWidgets(*matrixDisabled, "builtin.matrix-rain");
        PluginManager disabledMatrixManager;
        if (SUCCEEDED(result))
        {
            result = disabledMatrixManager.Initialize(*matrixDisabled);
        }
        if (FAILED(result) || GetModuleHandleW(L"MatrixRain.dll"))
        {
            return FailSelfTest(L"A disabled Matrix Rain plugin was loaded during the conditional-load test.", result);
        }
    }
#endif

    result = _pluginManager->Initialize(*_settings);
    if (FAILED(result))
    {
        return FailSelfTest(L"Bundled plugin initialization failed.", result);
    }
    if (PluginEnabled(*_settings, "builtin.weather") && ! GetModuleHandleW(L"Weather.dll"))
    {
        return FailSelfTest(L"The configured Weather module could not be loaded with its runtime dependencies.", HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND));
    }

    result = InitializeDashboardRuntime();
    if (FAILED(result))
    {
        return FailSelfTest(L"Dashboard or renderer initialization failed.", result);
    }
    if (! _renderer.DeviceInfo().warp)
    {
        return FailSelfTest(L"The hidden startup test did not initialize WARP.");
    }
    PluginHost::Instance().SetHostActionHandler(&Application::HostActionThunk, &Application::HostActionCompletedThunk, this);
    result = PluginHost::Instance().StartServices(*_settings);
    if (FAILED(result))
    {
        return FailSelfTest(L"A configured service failed to start with device access disabled.", result);
    }
    PublishHostState();

#if defined(ENABLE_TESTS)
    {
        // These messages target only the hidden fixture window. They exercise the application's independent
        // lock and connection states without changing the Windows session running the test.
        const auto session = std::exchange(_presentationSession, {});
        const auto restore = wil::scope_exit([&]() noexcept { _presentationSession = session; });
        const auto notify  = [&](WPARAM event) noexcept { (void)SendMessageW(_window.get(), WM_WTSSESSION_CHANGE, event, static_cast<LPARAM>(_sessionId)); };
        _scheduledFrameDeadlineTick = GetTickCount64() + 1000;
        _frameInvalidated           = false;
        notify(WTS_SESSION_LOCK);
        if (_presentationSession.Available() || _scheduledFrameDeadlineTick != 0 || _frameInvalidated)
            return FailSelfTest(L"Session lock did not cancel the current frame deadline.");
        notify(WTS_REMOTE_DISCONNECT);
        notify(WTS_SESSION_UNLOCK);
        if (_presentationSession.Available() || _frameInvalidated)
            return FailSelfTest(L"Unlock resumed the disconnected session.");
        notify(WTS_REMOTE_CONNECT);
        if (! _presentationSession.Available() || ! _frameInvalidated)
            return FailSelfTest(L"Reconnect did not invalidate one current frame.");
    }
#endif

    const size_t expectedGpuWidgetCount = CountGpuWidgets(*_pluginManager);
    result                              = _renderer.PrepareWidgets();
    if (SUCCEEDED(result))
        result = _renderer.Render(0.0f, 0.0f);
    if (FAILED(result) || _renderer.LastFrameWidgetCount() != expectedGpuWidgetCount || _renderer.LastFrameSuccessfulWidgetCount() != expectedGpuWidgetCount ||
        (! PluginEnabled(*_settings, "builtin.rotating-triangle") && GetModuleHandleW(L"RotatingTriangle.dll")) ||
        (! PluginEnabled(*_settings, "builtin.gdi-orbit") && GetModuleHandleW(L"GdiOrbit.dll")) ||
        (! PluginEnabled(*_settings, "builtin.matrix-rain") && GetModuleHandleW(L"MatrixRain.dll")))
    {
        return FailSelfTest(L"The plugin smoke frame did not render every GPU-widget instance.", result);
    }

    // A pacing-only reload preserves the live widgets and swap chain, removes the old deadline, and invalidates once.
    {
        const ContinuousFrameRate original    = _settings->continuousFrameRate;
        const IRedXeWidget* first             = _pluginManager->WidgetAt(0);
        const HANDLE latency                  = _renderer.FrameLatencyWaitableObject();
        const ContinuousFrameRate changedRate = original == ContinuousFrameRate::Display ? ContinuousFrameRate::Thirty : ContinuousFrameRate::Display;
        for (const ContinuousFrameRate rate : {changedRate, original})
        {
            std::unique_ptr<AppSettings> changed{new (std::nothrow) AppSettings{*_settings}};
            if (! changed)
                return FailSelfTest(L"The pacing reload test could not copy settings.", E_OUTOFMEMORY);
            changed->continuousFrameRate = rate;
            _frameInvalidated            = false;
            _continuousFramePacer.Presented(ContinuousFramePacer::Clock::now());
            _continuousFramePacer.AcceptFrameLatency(_renderer.FrameLatencyGeneration());
            bool timerReady = false;
            result          = _continuousFrameWait.Wait(std::chrono::seconds{1}, 0, timerReady);
            if (result != S_OK || timerReady || ! _continuousFrameWait.Handle())
                return FailSelfTest(L"The pacing reload test could not arm its stale timer.", result);
            result = ApplySettings(std::move(changed));
            if (result != S_OK || _settings->continuousFrameRate != rate || ! _frameInvalidated ||
                _continuousFramePacer.Remaining(ContinuousFramePacer::Clock::now()) != std::chrono::nanoseconds::zero() ||
                ! _continuousFramePacer.HasFrameLatency(_renderer.FrameLatencyGeneration()) || _pluginManager->WidgetAt(0) != first ||
                _renderer.FrameLatencyWaitableObject() != latency || (rate == ContinuousFrameRate::Display && _continuousFrameWait.Handle()))
                return FailSelfTest(L"A live pacing-only reload rebuilt widgets or retained its deadline.", result);
        }
        // The self-test seeded a model permit rather than consuming the actual DXGI signal.
        _continuousFramePacer.ConsumeFrameLatency();
    }
    const uint32_t pageCount = _settings->dashboard.pageCount;
    for (uint32_t page = 1; page < pageCount; ++page)
    {
        std::unique_ptr<AppSettings> changed{new (std::nothrow) AppSettings{*_settings}};
        if (! changed)
        {
            return FailSelfTest(L"The page reconfiguration test could not copy the settings.", E_OUTOFMEMORY);
        }
        result = MoveDashboardPage(*changed, 1);
        if (SUCCEEDED(result))
            result = ApplySettings(std::move(changed));
        if (SUCCEEDED(result))
            result = _renderer.PrepareWidgets();
        if (SUCCEEDED(result))
            result = _renderer.Render(0.0f, 0.0f);
        const size_t changedGpuWidgetCount = CountGpuWidgets(*_pluginManager);
        if (FAILED(result) || _renderer.LastFrameWidgetCount() != changedGpuWidgetCount || _renderer.LastFrameSuccessfulWidgetCount() != changedGpuWidgetCount)
        {
            return FailSelfTest(L"The dashboard page/private settings reconfiguration smoke test failed.", result);
        }
        for (size_t widget = 0; widget < _dashboardHost->WidgetCount(); ++widget)
        {
            result = TryRaiseWidgetAt(_window.get(), widget);
            if (result == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED))
                continue;
            if (FAILED(result))
                return FailSelfTest(L"The hidden raised-state probe setup failed.", result);
            const auto dismiss = wil::scope_exit([this]() noexcept { CompleteDismissImmediate(); });
            CompleteRaiseSettle();
            if (! (RuntimeProbeState() & kRuntimeProbeRaisedState))
                return FailSelfTest(L"A settled real widget raise is absent from the runtime probe state.");
            result = _renderer.PrepareWidgets();
            if (SUCCEEDED(result))
                result = _renderer.Render(0.0f, 0.0f);
            if (FAILED(result))
                return FailSelfTest(L"The hidden raised-state probe frame failed.", result);
            DismissWidgetRaise(false);
            if (RuntimeProbeState() & kRuntimeProbeRaisedState)
                return FailSelfTest(L"An immediate widget dismissal retained the runtime probe raised state.");
            break;
        }
    }

    // A source-only reload (a comment saved mid-swipe) keeps a staged swipe and becomes the document; committing the
    // swipe then changes only the active page.
    if (pageCount > 1)
    {
        constexpr uint32_t firstPage = 0;
        std::unique_ptr<AppSettings> annotated{new (std::nothrow) AppSettings{*_settings}};
        std::string expectedSource;
        try
        {
            if (annotated)
            {
                annotated->sourceDocument.append("\n// Saved during a swipe.\n");
                expectedSource = annotated->sourceDocument;
            }
        }
        catch (...)
        {
            annotated.reset();
        }
        result = annotated ? StageTransitionPage(-1, &firstPage) : E_OUTOFMEMORY;
        if (SUCCEEDED(result))
            result = ApplySettings(std::move(annotated));
        if (SUCCEEDED(result))
            result = (result == S_FALSE && _transitionPageIndex) ? PromoteTransitionPage() : E_UNEXPECTED;
        if (FAILED(result) || _transitionPageIndex || _settings->dashboard.activePageIndex != firstPage || _settings->sourceDocument != expectedSource)
        {
            return FailSelfTest(L"A source-only reload during a staged swipe did not survive the page commit.", result);
        }
    }

    std::unique_ptr<AppSettings> rejected{new (std::nothrow) AppSettings{*_settings}};
    if (! rejected || SUCCEEDED(ParseAppSettingsJson("{}", *rejected)) || *rejected != *_settings)
    {
        return FailSelfTest(L"Invalid settings changed the active typed configuration.");
    }

    // Live window-kind switches on this window, which a switch leaves hidden because it was hidden before
    // (UI_Windowing.md "Switching the window kind"): into a bar and back through the dock-only path
    // (ApplyDockSettings), then a reload that also rebuilds the page, whose page cannot be built (a zero-column grid,
    // which the settings store never produces), so the combined path switches the window back. The bar is a fixed
    // overlay on the primary display: it reserves nothing in the work area. Each switch runs XENEON discovery again.
    {
        const DockOverrides pinned = _dockOverrides;
        _dockOverrides             = DockOverrides{};
        std::unique_ptr<AppSettings> toBar{new (std::nothrow) AppSettings{*_settings}};
        if (toBar)
        {
            toBar->dock                 = DefaultDockSettings();
            toBar->dock.edge            = DockEdge::Bottom;
            toBar->dock.reserveWorkArea = false;
        }
        result = toBar ? ApplySettings(std::move(toBar)) : E_OUTOFMEMORY;
        if (FAILED(result) || ! SelfTestWindowKindIs(true))
        {
            return FailSelfTest(L"A live reload did not switch the hidden window into a bar.", result);
        }
#if defined(ENABLE_TESTS)
        (void)SendMessageW(_window.get(), WM_SIZE, SIZE_MINIMIZED, 0);
        if (! _renderer.IsSuspended())
            return FailSelfTest(L"Minimizing the dock did not suspend rendering.");
        (void)SendMessageW(_window.get(), WM_SIZE, SIZE_RESTORED, 0);
        if (_renderer.IsSuspended() || ! _frameInvalidated || ! SelfTestWindowKindIs(true))
            return FailSelfTest(L"Restoring the dock did not restore its full render size.");
#endif
        std::unique_ptr<AppSettings> toStandard{new (std::nothrow) AppSettings{*_settings}};
        if (toStandard)
        {
            toStandard->dock.edge = DockEdge::None;
        }
        result = toStandard ? ApplySettings(std::move(toStandard)) : E_OUTOFMEMORY;
        if (FAILED(result) || ! SelfTestWindowKindIs(false))
        {
            return FailSelfTest(L"A live reload did not switch the hidden bar back to the standard window.", result);
        }
        const HMENU restoredMenu = GetSystemMenu(_window.get(), FALSE);
        if (! restoredMenu || GetMenuItemCount(restoredMenu) != systemMenuCount ||
            GetMenuState(restoredMenu, kEditSettingsMenuCommand, MF_BYCOMMAND) == static_cast<UINT>(-1))
        {
            return FailSelfTest(L"Returning to the titled window lost or duplicated its Edit settings command.");
        }
        const AppSettings* const applied = _settings.get();
        std::unique_ptr<AppSettings> unbuildable{new (std::nothrow) AppSettings{*_settings}};
        if (unbuildable)
        {
            unbuildable->dock.edge             = DockEdge::Bottom;
            unbuildable->dashboard.gridColumns = 0;
        }
        const HRESULT rolledBack = unbuildable ? ApplySettings(std::move(unbuildable)) : E_OUTOFMEMORY;
        result                   = _rendererReady ? _renderer.PrepareWidgets() : E_UNEXPECTED;
        if (SUCCEEDED(result))
            result = _renderer.Render(0.0f, 0.0f);
        const size_t gpuWidgetCount = CountGpuWidgets(*_pluginManager);
        if (rolledBack != E_INVALIDARG || FAILED(result) || _settings.get() != applied || _settings->dock.edge != DockEdge::None ||
            ! SelfTestWindowKindIs(false) || _renderer.LastFrameWidgetCount() != gpuWidgetCount || _renderer.LastFrameSuccessfulWidgetCount() != gpuWidgetCount)
        {
            return FailSelfTest(L"A reload that switched the window kind and failed to build its page was not rolled "
                                L"back to the standard window.",
                                rolledBack != E_INVALIDARG ? rolledBack : result);
        }
        _dockOverrides = pinned;
    }

    // The `redxe.screenshot` action keeps RedXe running: an ordinal past the page's widgets fails it, a second request
    // while one is pending is busy, and the finished capture leaves the window up with nothing pending.
    // SaveWindowScreenshot refuses this hidden window before any file I/O, so the path is never written.
    {
        constexpr std::string_view capturePath = "C:\\RedXe-self-test\\capture.png";
        bool keptRunning = HandleHostAction("redxe.screenshot", "C:\\RedXe-self-test\\capture.png@0/511") == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) &&
                           ! _screenshot.IsActive() && HandleHostAction("redxe.screenshot", capturePath) == S_OK &&
                           HandleHostAction("redxe.screenshot", capturePath) == HRESULT_FROM_WIN32(ERROR_BUSY);
        // The first tick jumps and arms the zero delay; the second starts the capture worker.
        keptRunning = keptRunning && ! TickScreenshot() && ! TickScreenshot() && _screenshotWorker.joinable() &&
                      WaitForSingleObject(_screenshotWorker.native_handle(), 10'000) == WAIT_OBJECT_0;
        MSG completion{};
        keptRunning = keptRunning && PeekMessageW(&completion, _window.get(), kScreenshotCompleteMessage, kScreenshotCompleteMessage, PM_REMOVE);
        if (keptRunning)
        {
            (void)DispatchMessageW(&completion);
        }
        if (! keptRunning || TickScreenshot() || _screenshot.IsActive() || ! _window || SUCCEEDED(_screenshot.result))
        {
            return FailSelfTest(L"The redxe.screenshot action did not keep RedXe running after its capture.");
        }
    }

    // A Launcher tile runs redxe.settings.reload and redxe.quit inside its own OnPointer, so neither may release a
    // widget there: each only posts its message (removed here unprocessed) and returns S_FALSE.
    {
        const size_t widgetCount        = _pluginManager->WidgetCount();
        IRedXeWidget* const firstWidget = widgetCount != 0 ? _pluginManager->WidgetAt(0) : nullptr;
        MSG posted{};
        const bool deferred =
            HandleHostAction("redxe.settings.reload", "") == S_FALSE && HandleHostAction("redxe.quit", "now") == S_FALSE && _window && _rendererReady &&
            _pluginManager->WidgetCount() == widgetCount && (widgetCount == 0 || _pluginManager->WidgetAt(0) == firstWidget) &&
            PeekMessageW(&posted, _window.get(), SettingsWatcher::kSettingsChangedMessage, SettingsWatcher::kSettingsChangedMessage, PM_REMOVE) &&
            PeekMessageW(&posted, _window.get(), WM_CLOSE, WM_CLOSE, PM_REMOVE);
        if (! deferred)
        {
            return FailSelfTest(L"redxe.settings.reload or redxe.quit ran inside the caller instead of being posted.");
        }
    }

    // Session end, last because it closes the window: the query never vetoes, a cancelled end changes nothing, and an
    // ending session runs the close path before WM_ENDSESSION returns, within its one deadline for the whole message
    // (kSessionEndMaximumMilliseconds, measured here around the send): the page collected and released, every service
    // and device lane stopped, no launch worker left, and the window gone.
    {
        const uint32_t startedServices = PluginHost::Instance().StartedServiceCount();
        const bool cancelKeepsRunning  = SendMessageW(_window.get(), WM_QUERYENDSESSION, 0, ENDSESSION_LOGOFF) == TRUE &&
                                         SendMessageW(_window.get(), WM_ENDSESSION, FALSE, ENDSESSION_LOGOFF) == 0 && _window && _rendererReady &&
                                         _dashboardHost->WidgetCount() == _pluginManager->WidgetCount() &&
                                         PluginHost::Instance().StartedServiceCount() == startedServices;
        const auto endStart            = std::chrono::steady_clock::now();
        (void)SendMessageW(_window.get(), WM_ENDSESSION, TRUE, ENDSESSION_LOGOFF);
        const auto endMilliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - endStart).count();
        if (! cancelKeepsRunning || _window || _rendererReady || _dashboardHost->WidgetCount() != 0 || PluginHost::Instance().StartedServiceCount() != 0 ||
            PluginHost::Instance().RunningDeviceWorkerCount() != 0 || PluginHost::Instance().LaunchWorkerRunning() ||
            endMilliseconds > kSessionEndMaximumMilliseconds)
        {
            return FailSelfTest(L"WM_ENDSESSION did not close RedXe within the session-end bound.");
        }
    }
    return 0;
}
#endif

HRESULT Application::RegisterWindowClass() noexcept
{
    const auto largeIcon = static_cast<HICON>(
        LoadImageW(_instance, MAKEINTRESOURCEW(IDI_REDXE), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR | LR_SHARED));
    if (! largeIcon)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    const auto smallIcon = static_cast<HICON>(LoadImageW(
        _instance, MAKEINTRESOURCEW(IDI_REDXE), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED));
    if (! smallIcon)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    WNDCLASSEXW windowClass{};
    windowClass.cbSize        = sizeof(windowClass);
    windowClass.style         = 0;
    windowClass.lpfnWndProc   = WindowProcedure;
    windowClass.hInstance     = _instance;
    windowClass.hIcon         = largeIcon;
    windowClass.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = kWindowClassName;
    windowClass.hIconSm       = smallIcon;

    if (! RegisterClassExW(&windowClass))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    WNDCLASSEXW dialogClass{};
    dialogClass.cbSize        = sizeof(dialogClass);
    dialogClass.lpfnWndProc   = SettingsDialogProcedure;
    dialogClass.hInstance     = _instance;
    dialogClass.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    dialogClass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    dialogClass.lpszClassName = kSettingsDialogClassName;
    if (! RegisterClassExW(&dialogClass))
    {
        UnregisterClassW(kWindowClassName, _instance);
        return HRESULT_FROM_WIN32(GetLastError());
    }
    _classRegistered = true;
    // A restarted Explorer announces its new taskbar to top-level windows, whatever `trayIcon` says. Every window kind
    // listens, since a reload can make it a dock, and from its WM_CREATE on (which admits the broadcast through the
    // message filter for an elevated RedXe): a dock's first placement already attempts ABM_NEW, so a taskbar created
    // during it must be heard for a refused registration to be renewed.
    _taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
    return S_OK;
}

HRESULT Application::CreateMainWindow(bool visible, const RECT* targetBounds, bool fullscreen) noexcept
{
    constexpr DWORD extendedStyle = kStandardExtendedStyle;
    const DWORD windowStyle       = fullscreen ? kPopupWindowStyle : kTitledWindowStyle;

    if ((fullscreen && ! targetBounds) || (targetBounds && (targetBounds->right <= targetBounds->left || targetBounds->bottom <= targetBounds->top)))
    {
        return E_INVALIDARG;
    }

    int x      = CW_USEDEFAULT;
    int y      = CW_USEDEFAULT;
    int width  = 0;
    int height = 0;
    if (fullscreen)
    {
        x      = targetBounds->left;
        y      = targetBounds->top;
        width  = targetBounds->right - targetBounds->left;
        height = targetBounds->bottom - targetBounds->top;
    }
    else
    {
        if (targetBounds)
        {
            x = targetBounds->left;
            y = targetBounds->top;
        }

        const UINT dpi = GetDpiForSystem();
        SIZE windowSize{};
        const HRESULT result = CalculateWindowSizeForDpi(windowStyle, extendedStyle, dpi, windowSize);
        if (FAILED(result))
        {
            return result;
        }
        width  = windowSize.cx;
        height = windowSize.cy;
    }

    const auto title  = RedXeResources::LoadStringResource(_instance, IDS_WINDOW_TITLE);
    const HWND window = CreateWindowExW(extendedStyle, kWindowClassName, title.c_str(), windowStyle, x, y, width, height, nullptr, nullptr, _instance, this);
    if (! window)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    if (! fullscreen)
    {
        const UINT windowDpi = GetDpiForWindow(window);
        SIZE windowSize{};
        const HRESULT result = CalculateWindowSizeForDpi(windowStyle, extendedStyle, windowDpi, windowSize);
        if (FAILED(result))
        {
            return result;
        }

        const bool placeOnTarget = targetBounds != nullptr;
        const UINT flags         = SWP_NOACTIVATE | SWP_NOZORDER | (placeOnTarget ? 0U : SWP_NOMOVE);
        const int targetX        = placeOnTarget ? targetBounds->left : 0;
        const int targetY        = placeOnTarget ? targetBounds->top : 0;
        if (! SetWindowPos(window, nullptr, targetX, targetY, windowSize.cx, windowSize.cy, flags))
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        AddSettingsToSystemMenu(window, _instance);
    }

    const HRESULT visibilityResult = RegisterWindowVisibilityNotifications(window);
    if (FAILED(visibilityResult))
    {
        return visibilityResult;
    }

    if (! visible)
    {
        ShowWindow(window, SW_HIDE);
    }
    return S_OK;
}

void Application::RecordRuntimeFailure(HRESULT result, const char* eventId) noexcept
{
    _runtimeFailure = result;
    (void)RedXeHostLog(
        PluginHost::Instance().Interface(), RedXeLogLevelError, nullptr, nullptr, eventId, "A runtime step failed; the frame loop stops.", result);
}

HRESULT Application::RegisterWindowVisibilityNotifications(HWND window) noexcept
{
    _displayPowerNotification.reset(RegisterPowerSettingNotification(window, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE));
    if (! _displayPowerNotification)
    {
        const DWORD error = GetLastError();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    SetLastError(ERROR_SUCCESS);
    _windowCloakNotification.reset(
        SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, OnWindowCloakEvent, GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT));
    if (! _windowCloakNotification || ! SetPropW(window, kWindowCloakHookProperty, _windowCloakNotification.get()))
    {
        const DWORD error = GetLastError();
        _windowCloakNotification.reset();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    _windowCloaked       = ReadWindowCloaked(window);
    _windowMinimized     = IsIconic(window) != FALSE;
    _presentationSession = {};
    (void)ProcessIdToSessionId(GetCurrentProcessId(), &_sessionId);
    if (WTSRegisterSessionNotification(window, NOTIFY_FOR_THIS_SESSION))
    {
        _sessionNotification.reset(window);
        _presentationSession = ReadPresentationSession();
    }
    else
        MonitorDiagnostics::Write(RedXeLogLevelWarning, L"Windows session visibility notifications could not be registered.");
    return S_OK;
}

// Dock window kind. The window is created on the selected monitor at a provisional overlay rectangle and PlaceDock
// then applies the exact placement (the app-bar reservation of a reserving bar or an autohide strip, monitor DPI).
HRESULT Application::CreateDockWindow(bool visible) noexcept
{
    if (! _dockActive || _window)
    {
        return E_UNEXPECTED;
    }
    DockMonitorPlacement placement{};
    if (! ResolveDockMonitor(placement))
    {
        OutputDebugStringW(L"No display is available for the dock.\n");
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    bool clamped           = false;
    const LONG thicknessPx = DockClampThickness(DockThicknessPixels(_dock.thicknessDips, placement.dpi), placement.monitor, _dock.edge, clamped);
    const RECT initial     = DockOverlayRect(placement.work, _dock.edge, thicknessPx);

    constexpr DWORD extendedStyle = kDockExtendedStyle;
    constexpr DWORD windowStyle   = kPopupWindowStyle;
    const auto title              = RedXeResources::LoadStringResource(_instance, IDS_WINDOW_TITLE);
    const HWND window             = CreateWindowExW(extendedStyle,
                                                    kWindowClassName,
                                                    title.c_str(),
                                                    windowStyle,
                                                    initial.left,
                                                    initial.top,
                                                    initial.right - initial.left,
                                                    initial.bottom - initial.top,
                                                    nullptr,
                                                    nullptr,
                                                    _instance,
                                                    this);
    if (! window)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    const HRESULT visibilityResult = RegisterWindowVisibilityNotifications(window);
    if (FAILED(visibilityResult))
    {
        return visibilityResult;
    }
    const HRESULT placeResult = PlaceDock(false);
    if (FAILED(placeResult))
    {
        return placeResult;
    }
    if (! visible)
    {
        ShowWindow(window, SW_HIDE);
    }
    return S_OK;
}

bool Application::ResolveDockMonitor(DockMonitorPlacement& placement) noexcept
{
    placement = DockMonitorPlacement{};
    DisplayEnumeration displays;
    EnumerateDisplays(displays);
    if (displays.count == 0)
    {
        return false;
    }

    // The walk gives each display its rectangles, primary flag, DPI, and GDI name; the dock adds the XENEON and the
    // friendly name the `xeneon` and `name:` selectors match.
    std::array<DisplayFriendlyName, kMaximumDisplays> names{};
    const size_t nameCount = QueryDisplayFriendlyNames(names);
    for (size_t index = 0; index < displays.count; ++index)
    {
        const MONITORINFOEXW& info      = displays.info[index];
        DockMonitorCandidate& candidate = displays.candidates[index];
        candidate.xeneon                = _xeneonFound && EqualRect(&info.rcMonitor, &_xeneonBounds);
        for (size_t nameIndex = 0; nameIndex < nameCount; ++nameIndex)
        {
            if (CompareStringOrdinal(names[nameIndex].device.data(), -1, info.szDevice, -1, TRUE) == CSTR_EQUAL)
            {
                candidate.friendlyName = std::wstring_view{names[nameIndex].friendly.data()};
                break;
            }
        }
    }

    RedXeActions::MonitorSelector selector{};
    if (! RedXeActions::ParseMonitorSelector(_dock.monitor.View(), false, selector))
    {
        selector = RedXeActions::MonitorSelector{};
    }
    std::array<wchar_t, 129> needle{};
    if (selector.kind == RedXeActions::MonitorSelector::Kind::Name)
    {
        const int length = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, selector.name.data(), static_cast<int>(selector.name.size()), needle.data(), static_cast<int>(needle.size() - 1));
        if (length <= 0)
        {
            needle[0] = L'\0';
        }
    }
    bool fellBack       = false;
    const size_t chosen = SelectDockMonitor(selector, std::wstring_view{needle.data()}, displays.candidates.data(), displays.count, fellBack);
    if (chosen == SIZE_MAX)
    {
        return false;
    }
    placement.monitor  = displays.candidates[chosen].monitor;
    placement.work     = displays.candidates[chosen].work;
    placement.dpi      = displays.candidates[chosen].dpi;
    placement.fellBack = fellBack;
    return true;
}

void Application::RegisterDockAppBar() noexcept
{
    if (_dockAppBar.registered || ! _window)
    {
        return;
    }
    APPBARDATA data{};
    data.cbSize            = sizeof(data);
    data.hWnd              = _window.get();
    data.uCallbackMessage  = kDockAppBarMessage;
    _dockAppBar            = DockAppBarState{};
    _dockAppBar.registered = SHAppBarMessage(ABM_NEW, &data) != 0;
    if (! _dockAppBar.registered)
    {
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "dock-appbar-refused",
                           "The shell refused the app-bar registration; the dock overlays.");
    }
}

void Application::UnregisterDockAppBar() noexcept
{
    if (_dockAppBar.registered && _window)
    {
        APPBARDATA data{};
        data.cbSize = sizeof(data);
        data.hWnd   = _window.get();
        (void)SHAppBarMessage(ABM_REMOVE, &data);
    }
    // A registration made after this one starts with no reservation, so its first placement reserves again.
    _dockAppBar      = DockAppBarState{};
    _dockAppBarStale = false;
}

void Application::OnTaskbarCreated() noexcept
{
    if (! _dockActive || ! _window)
    {
        return;
    }
    if (_dockPlacement.placing)
    {
        // Heard inside a placement's shell call: handled once that placement has finished.
        (void)PostMessageW(_window.get(), _taskbarCreatedMessage, 0, 0);
        return;
    }
    // A restarted Explorer has none of the bar's shell state: the registration, the reserved bar or strip, and the
    // full-screen report all start over. The registration is removed first because a running Explorer can send the
    // broadcast too while it still holds the bar, and it refuses a second ABM_NEW; a new Explorer ignores the removal
    // of a bar it does not know. The placement then registers the bar and reserves what its mode reserves.
    UnregisterDockAppBar();
    _dockFullscreenAppActive = false;
    (void)RedXeHostLog(PluginHost::Instance().Interface(),
                       RedXeLogLevelInfo,
                       nullptr,
                       nullptr,
                       "dock-appbar-renewed",
                       "The taskbar was created; the dock registers its app bar again.");
    (void)PlaceDock(true);
    ApplyDockZOrder();
}

void Application::ApplyDockZOrder() noexcept
{
    if (! _window || ! _dockActive)
    {
        return;
    }
    (void)SetWindowPos(_window.get(), DockYieldsToFullscreen() ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

bool Application::DockYieldsToFullscreen() const noexcept
{
    // ABN_FULLSCREENAPP names no monitor, and the shell also reports a full-screen window on another display (a
    // XENEON dashboard, a video on a second screen). The bar steps down only for the foreground window covering its
    // own monitor, and a maximized window with a caption never counts, whatever its resize borders overhang.
    const HWND foreground = GetForegroundWindow();
    RECT bounds{};
    if (! _dockFullscreenAppActive || ! foreground || foreground == _window.get() || ! GetWindowRect(foreground, &bounds))
    {
        return false;
    }
    const bool maximizedWithCaption = IsZoomed(foreground) && (GetWindowLongPtrW(foreground, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
    return DockForegroundCoversMonitor(bounds, _dockMonitorRect, maximizedWithCaption);
}

HRESULT Application::PlaceDock(bool resizeDashboard) noexcept
{
    if (! _dockActive || ! _window)
    {
        return S_OK;
    }
    if (! BeginDockPlacement(_dockPlacement, resizeDashboard))
    {
        // Heard inside the running placement's shell or window calls: it places once more when its pass ends.
        return S_OK;
    }
    HRESULT result   = PlaceDockPass(resizeDashboard);
    bool resizeAgain = false;
    while (NextDockPlacementPass(_dockPlacement, resizeAgain))
    {
        result = _dockActive && _window ? PlaceDockPass(resizeAgain) : S_OK;
    }
    return result;
}

HRESULT Application::PlaceDockPass(bool resizeDashboard) noexcept
{
    // A placement starts from the size the reveal state asks for, not from a frame of a slide.
    SettleDockSlide();
    DockMonitorPlacement placement{};
    if (! ResolveDockMonitor(placement))
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    if (placement.fellBack != _dockMonitorFellBack)
    {
        _dockMonitorFellBack = placement.fellBack;
        if (placement.fellBack)
        {
            (void)RedXeHostLog(PluginHost::Instance().Interface(),
                               RedXeLogLevelWarning,
                               nullptr,
                               nullptr,
                               "dock-monitor-fallback",
                               "The dock monitor was not found; the bar is on the primary display.");
        }
    }
    bool clamped           = false;
    const LONG thicknessPx = DockClampThickness(DockThicknessPixels(_dock.thicknessDips, placement.dpi), placement.monitor, _dock.edge, clamped);
    if (clamped != _dockThicknessClamped)
    {
        _dockThicknessClamped = clamped;
        if (clamped)
        {
            (void)RedXeHostLog(PluginHost::Instance().Interface(),
                               RedXeLogLevelWarning,
                               nullptr,
                               nullptr,
                               "dock-thickness-clamped",
                               "The dock thickness was clamped to half of the monitor.");
        }
    }

    // The registration row reserves the whole bar (fixed with reserveWorkArea), the autohide peek strip, or nothing
    // (DockReservationFor). The pass registers and reserves with exactly the messages PlanDockAppBar lists: a
    // reservation the shell already holds is kept as it is, so the work area changes only when the reserved rectangle
    // does or the shell may have moved it.
    const DockReservation reservation = DockReservationFor(_dock.mode, _dock.reserveWorkArea);
    const LONG peekPx                 = DockClampPeek(_dock.peekPixels, thicknessPx);
    const RECT proposal               = DockReservationProposal(reservation, placement.monitor, _dock.edge, thicknessPx, peekPx);
    const DockAppBarPlan plan         = PlanDockAppBar(_dockAppBar, reservation, _dock.edge, proposal, placement.dpi, std::exchange(_dockAppBarStale, false));
    APPBARDATA reserve{};
    reserve.cbSize          = sizeof(reserve);
    reserve.hWnd            = _window.get();
    reserve.uEdge           = DockAppBarEdge(_dock.edge);
    bool reservationDropped = false;
    for (size_t index = 0; index < plan.count; ++index)
    {
        switch (plan.messages[index])
        {
            case ABM_REMOVE:
                UnregisterDockAppBar();
                reservationDropped = true;
                break;
            case ABM_NEW: RegisterDockAppBar(); break;
            case ABM_QUERYPOS:
                // A refused ABM_NEW leaves nothing to reserve: the bar overlays the work area below.
                if (_dockAppBar.registered)
                {
                    reserve.rc = proposal;
                    (void)SHAppBarMessage(ABM_QUERYPOS, &reserve);
                }
                break;
            case ABM_SETPOS:
                if (_dockAppBar.registered)
                {
                    // The shell may move the edge side (beside a taskbar on that edge); the reservation keeps its depth.
                    reserve.rc = DockTrimToThickness(reserve.rc, _dock.edge, DockReservedPixels(reservation, thicknessPx, peekPx));
                    (void)SHAppBarMessage(ABM_SETPOS, &reserve);
                    DockAppBarCommitted(_dockAppBar, reservation, _dock.edge, proposal, placement.dpi, reserve.rc);
                }
                break;
            default: break;
        }
    }

    // The work area read above still excluded the reservation this pass just returned with ABM_REMOVE; an overlay is
    // placed against the work area without it.
    if (reservationDropped && ! DockReservesWorkArea())
    {
        DockMonitorPlacement refreshed{};
        if (ResolveDockMonitor(refreshed))
        {
            placement.work = refreshed.work;
        }
    }
    // A reserved strip is the outer `peek` of the full bar, which lies over the work area when it reveals.
    const RECT full = DockReservesWorkArea() ? DockFullRectFromReserved(_dockAppBar.reserved, _dock.edge, thicknessPx)
                                             : DockOverlayRect(placement.work, _dock.edge, thicknessPx);
    if (full.right <= full.left || full.bottom <= full.top)
    {
        return E_UNEXPECTED;
    }

    const bool fullChanged = ! EqualRect(&full, &_dockFullRect) || placement.dpi != _dockDpi;
    _dockFullRect          = full;
    _dockMonitorRect       = placement.monitor;
    _dockDpi               = placement.dpi;
    // The strip is clamped to the bar just placed (_dockFullRect), as every reveal and hide clamps it.
    const RECT target = DockHidden() ? DockHiddenRect(full, _dock.edge, DockPeekPixels()) : full;
    BOOL moved        = FALSE;
    {
        ++_dockResizingDepth;
        const auto endDockResizeScope = wil::scope_exit([this]() noexcept { --_dockResizingDepth; });
        moved                         = SetWindowPos(_window.get(),
                                                     DockYieldsToFullscreen() ? HWND_BOTTOM : HWND_TOPMOST,
                                                     target.left,
                                                     target.top,
                                                     target.right - target.left,
                                                     target.bottom - target.top,
                                                     SWP_NOACTIVATE);
    }
    if (! moved)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (_dockAppBar.registered)
    {
        APPBARDATA data{};
        data.cbSize = sizeof(data);
        data.hWnd   = _window.get();
        (void)SHAppBarMessage(ABM_WINDOWPOSCHANGED, &data);
    }
    if (resizeDashboard && fullChanged)
    {
        const HRESULT resized = ResizeDockDashboard();
        if (FAILED(resized))
        {
            return resized;
        }
    }
    CheckDeviceAdapter();
    RefreshPageEdgeAffordances();
    PushHostChrome();
    return S_OK;
}

// The dashboard and swap chain always follow the full bar rectangle; the peek strip is a window-size change only.
HRESULT Application::ResizeDockDashboard() noexcept
{
    if (! _rendererReady || ! _dashboardHost)
    {
        return S_OK;
    }
    const UINT width  = static_cast<UINT>(_dockFullRect.right - _dockFullRect.left);
    const UINT height = static_cast<UINT>(_dockFullRect.bottom - _dockFullRect.top);
    ClearKeyboardFocus();
    CancelInteractivePointer();
    DismissWidgetRaise(false);
    CancelPageNavigation();
    ClearScheduledFrameDeadline();
    HRESULT result = _dashboardHost->Resize(width, height, _dockDpi);
    if (SUCCEEDED(result))
    {
        result = _renderer.Resize(width, height);
    }
    if (SUCCEEDED(result))
    {
        result = UpdateDashboardVisibility();
    }
    if (SUCCEEDED(result))
    {
        _frameInvalidated = true;
    }
    return result;
}

HRESULT Application::ApplyDockSettings(const DockSettings& documentDock, bool isolateXeneon) noexcept
{
    const DockSettings next = EffectiveDockSettings(documentDock, _dockOverrides);
    if (next == _dock)
    {
        return S_OK;
    }
    if ((next.edge != DockEdge::None) != _dockActive)
    {
        // `none` <-> an edge changes the window kind; the window follows the file at once. A failed step switches
        // back to the kind the window had, like a failed combined reload, and the caller rejects the reload.
        const DockSettings previous = _dock;
        StandardPlacement placement{};
        const HRESULT result = SwitchWindowKind(next, isolateXeneon, false, placement);
        if (SUCCEEDED(result))
        {
            return S_OK;
        }
        LogWindowKindSwitchFailed(result);
        const HRESULT restored = SwitchWindowKind(previous, _settings->isolateXeneonDisplay, true, placement);
        return FAILED(restored) ? restored : result;
    }
    const DockMode previousMode = _dock.mode;
    _dock                       = next;
    if (! _dockActive)
    {
        return S_OK;
    }
    if (previousMode != _dock.mode && _dock.mode == DockMode::Fixed)
    {
        KillDockTimer();
        _dockReveal         = DockRevealState::Revealed;
        _dockPinnedByAction = false;
    }
    (void)PlaceDock(true);
    if (_dock.mode == DockMode::Autohide)
    {
        EvaluateDockHolds();
    }
    return S_OK;
}

void Application::StopDockInteraction() noexcept
{
    if (_dockResizeDrag)
    {
        // Cleared before the capture goes so WM_CAPTURECHANGED does not commit and persist the partial drag.
        _dockResizeDrag = false;
        if (_window && GetCapture() == _window.get())
        {
            (void)ReleaseCapture();
        }
    }
    if (_dockDashboardResizePending && _window)
    {
        (void)KillTimer(_window.get(), kDockDashboardResizeTimerId);
    }
    _dockDashboardResizePending = false;
    KillDockTimer();
    // A slide stops where it is; whoever places the window next sizes it, and the dashboard loses the translation.
    _dockSlideActive = false;
    ApplyDockSlideOffset(POINT{});
    // A press record belongs to the bar it pressed.
    _dockMousePress   = DockPress{};
    _dockPointerPress = DockPress{};
}

void Application::ResetDockPlacementState() noexcept
{
    _dockReveal              = DockRevealState::Revealed;
    _dockSlideActive         = false;
    _dockVisiblePx           = 0;
    _dockFullRect            = RECT{};
    _dockMonitorRect         = RECT{};
    _dockDpi                 = USER_DEFAULT_SCREEN_DPI;
    _dockMonitorFellBack     = false;
    _dockThicknessClamped    = false;
    _dockFullscreenAppActive = false;
    _dockPointerInside       = false;
    _dockPinnedByAction      = false;
}

HRESULT Application::SwitchWindowKind(const DockSettings& next, bool isolateXeneon, bool rollback, StandardPlacement& placement) noexcept
{
    HRESULT result = RestyleWindowKind(next, isolateXeneon, rollback, placement);
    if (SUCCEEDED(result))
    {
        result = RebuildPresentation();
    }
    if (SUCCEEDED(result))
    {
        result = FinishWindowKindSwitch(rollback, placement);
    }
    return result;
}

HRESULT Application::RestyleWindowKind(const DockSettings& next, bool isolateXeneon, bool rollback, StandardPlacement& placement) noexcept
{
    if (! _window || ! _dashboardHost)
    {
        return E_UNEXPECTED;
    }
    const HWND window       = _window.get();
    _xeneonChromeTransition = true;
    const auto finishChrome = wil::scope_exit([this]() noexcept { _xeneonChromeTransition = false; });
    const bool toDock       = next.edge != DockEdge::None;
    // Without a XENEON the standard window lands on the monitor the dock was on, where the person is looking. A
    // rollback keeps the monitor the forward switch recorded: the window has been moved to the other kind's place, and
    // the forward switch has hidden it.
    if (! rollback)
    {
        placement.fallbackMonitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
        placement.visible         = IsWindowVisible(window) != FALSE;
    }

    // Every interaction bound to the old geometry ends, then the presentation goes: its swap-chain scaling belongs
    // to the old kind. Shell notifications that arrive while the dock unregisters find no dock.
    StopDockInteraction();
    DismissWidgetRaise(false);
    CancelPageNavigation();
    _wheel.Reset();
    ClearKeyboardFocus();
    CancelInteractivePointer();
    ClearDoubleActivateCandidate();
    ClearPageEdgeHover();
    ClearScheduledFrameDeadline();
    // The hide below may end TME_LEAVE tracking without a WM_MOUSELEAVE; the next mouse move re-arms it, so a pointer
    // hold on an autohide bar can always clear.
    _pageEdgeMouseTracking = false;
    _renderer.Shutdown();
    _rendererReady     = false;
    const bool wasDock = _dockActive;
    _dockActive        = false;
    if (wasDock)
    {
        // ABM_REMOVE: the shell gives a reserved work area back before the standard window is placed.
        UnregisterDockAppBar();
    }
    (void)FindXeneonDisplay(_xeneonBounds, _xeneonFound);
    HostActions::SetXeneonDisplay(_xeneonBounds, _xeneonFound);
    _dock = next;
    ResetDockPlacementState();
#if defined(_DEBUG)
    constexpr bool releaseBuild = false;
#else
    constexpr bool releaseBuild = true;
#endif
    const bool isolated   = XeneonIsolationActive(isolateXeneon, _xeneonIsolationAllowed, toDock, _xeneonFound, true);
    const bool topmost    = toDock || isolated;
    const bool fullscreen = isolated || (! toDock && releaseBuild && _xeneonFound);
    placement.fullscreen  = fullscreen;

    // The taskbar adds or drops the button (WS_EX_APPWINDOW, WS_EX_TOOLWINDOW) only for a window shown after the
    // change, so the window leaves minimized or maximized, hides, takes the other kind's styles, and shows again at
    // the end. WS_EX_TOPMOST belongs to SetWindowPos, and a settings dialog's WS_DISABLED is kept.
    if (IsIconic(window) || IsZoomed(window))
    {
        (void)ShowWindow(window, SW_SHOWNOACTIVATE);
    }
    (void)ShowWindow(window, SW_HIDE);
    const LONG_PTR keptStyle         = GetWindowLongPtrW(window, GWL_STYLE) & WS_DISABLED;
    const LONG_PTR keptExtendedStyle = GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST;
    (void)SetWindowLongPtrW(window, GWL_STYLE, keptStyle | static_cast<LONG_PTR>(toDock || fullscreen ? kPopupWindowStyle : kTitledWindowStyle));
    (void)SetWindowLongPtrW(
        window, GWL_EXSTYLE, keptExtendedStyle | static_cast<LONG_PTR>((topmost ? kDockExtendedStyle : kStandardExtendedStyle) & ~DWORD{WS_EX_TOPMOST}));
    if (! SetWindowPos(window, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    if (! toDock && ! fullscreen)
    {
        AddSettingsToSystemMenu(window, _instance);
    }
    _dockActive     = toDock;
    _xeneonIsolated = isolated;
    return toDock ? PlaceDock(false) : PlaceStandardWindow(fullscreen, placement.fallbackMonitor);
}

HRESULT Application::FinishWindowKindSwitch(bool rollback, const StandardPlacement& placement) noexcept
{
    if (! _window || ! _rendererReady)
    {
        return E_UNEXPECTED;
    }
    const HWND window       = _window.get();
    _xeneonChromeTransition = true;
    const auto finishChrome = wil::scope_exit([this]() noexcept { _xeneonChromeTransition = false; });
    // Shown again only when it was visible before the switch: the self-test's hidden window stays hidden.
    if (placement.visible)
    {
        (void)ShowWindow(window, SW_SHOWNOACTIVATE);
    }
    _windowVisible = IsWindowVisible(window) != FALSE;
    if (! _dockActive)
    {
        // A DPI change that arrives with the show answers at the suggested position; the standard kind keeps its
        // exact origin and canvas. The dock re-places itself from WM_DPICHANGED.
        const HRESULT result = PlaceStandardWindow(placement.fullscreen, placement.fallbackMonitor);
        if (FAILED(result))
        {
            return result;
        }
    }
    EvaluateDockHolds();
    PushHostChrome();
    PublishHostState();
    _frameInvalidated = true;
    if (! rollback)
    {
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelInfo,
                           nullptr,
                           nullptr,
                           "window-kind-changed",
                           _dockActive ? "A settings reload turned the window into the dock." : "A settings reload turned the dock into the standard window.");
    }
    return S_OK;
}

HRESULT Application::PlaceStandardWindow(bool fullscreen, HMONITOR fallbackMonitor) noexcept
{
    const HWND window = _window.get();
    if (! window)
    {
        return E_UNEXPECTED;
    }
    RECT target    = _xeneonBounds;
    UINT targetDpi = USER_DEFAULT_SCREEN_DPI;
    if (! fullscreen)
    {
        HMONITOR monitor = _xeneonFound ? MonitorFromRect(&_xeneonBounds, MONITOR_DEFAULTTONEAREST) : fallbackMonitor;
        MONITORINFO information{};
        information.cbSize = sizeof(information);
        if (! monitor || ! GetMonitorInfoW(monitor, &information))
        {
            monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
            if (! GetMonitorInfoW(monitor, &information))
            {
                return HRESULT_FROM_WIN32(GetLastError());
            }
        }
        targetDpi = EffectiveMonitorDpi(monitor);
        SIZE size{};
        const HRESULT sized = CalculateWindowSizeForDpi(kTitledWindowStyle, kStandardExtendedStyle, targetDpi, size);
        if (FAILED(sized))
        {
            return sized;
        }
        const POINT origin = _xeneonFound ? POINT{_xeneonBounds.left, _xeneonBounds.top} : POINT{information.rcWork.left, information.rcWork.top};
        target             = RECT{origin.x, origin.y, origin.x + size.cx, origin.y + size.cy};
    }
    if (target.right <= target.left || target.bottom <= target.top)
    {
        return E_UNEXPECTED;
    }
    if (! SetWindowPos(window, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top, SWP_NOACTIVATE | SWP_NOZORDER))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    // The move may have changed the window's DPI, and WM_DPICHANGED answers at the suggested rectangle. The titled
    // window settles on the exact canvas for the DPI it now has; both kinds keep the intended origin.
    const UINT windowDpi = GetDpiForWindow(window);
    if (! fullscreen && windowDpi != 0 && windowDpi != targetDpi)
    {
        SIZE size{};
        const HRESULT sized = CalculateWindowSizeForDpi(kTitledWindowStyle, kStandardExtendedStyle, windowDpi, size);
        if (FAILED(sized))
        {
            return sized;
        }
        target.right  = target.left + size.cx;
        target.bottom = target.top + size.cy;
    }
    RECT bounds{};
    if (GetWindowRect(window, &bounds) && EqualRect(&bounds, &target))
    {
        return S_OK;
    }
    return SetWindowPos(window, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top, SWP_NOACTIVATE | SWP_NOZORDER)
               ? S_OK
               : HRESULT_FROM_WIN32(GetLastError());
}

HRESULT Application::PresentationCanvas(UINT& width, UINT& height, UINT& dpi) const noexcept
{
    width  = 0;
    height = 0;
    RECT client{};
    dpi = _window ? GetDpiForWindow(_window.get()) : 0;
    if (dpi == 0 || ! GetClientRect(_window.get(), &client))
    {
        const DWORD error = GetLastError();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_UNEXPECTED;
    }
    // An autohide dock may be its strip, or part of the bar, now; the dashboard and the swap chain are always the full
    // bar, at the bar's monitor DPI.
    const SIZE canvas = DockDashboardCanvas(_dockActive, _dockFullRect, SIZE{client.right - client.left, client.bottom - client.top});
    width             = static_cast<UINT>(std::max(0L, canvas.cx));
    height            = static_cast<UINT>(std::max(0L, canvas.cy));
    if (_dockActive && ! IsRectEmpty(&_dockFullRect))
    {
        dpi = _dockDpi;
    }
    return width != 0 && height != 0 ? S_OK : E_UNEXPECTED;
}

SIZE Application::DashboardCanvasSize() const noexcept
{
    UINT width  = 0;
    UINT height = 0;
    UINT dpi    = 0;
    return SUCCEEDED(PresentationCanvas(width, height, dpi)) ? SIZE{static_cast<LONG>(width), static_cast<LONG>(height)} : SIZE{};
}

HRESULT Application::RebuildPresentation() noexcept
{
    if (! _window || ! _dashboardHost || _rendererReady)
    {
        return E_UNEXPECTED;
    }
    UINT width     = 0;
    UINT height    = 0;
    UINT dpi       = 0;
    HRESULT result = PresentationCanvas(width, height, dpi);
    if (SUCCEEDED(result))
    {
        result = _dashboardHost->Resize(width, height, dpi);
    }
    return SUCCEEDED(result) ? StartPresentation(width, height) : result;
}

HRESULT Application::StartPresentation(UINT width, UINT height) noexcept
{
    // The dock window shrinks to its peek strip without resizing the swap chain: DXGI_SCALING_NONE clips the
    // full-size back buffer to the smaller client instead of stretching it, so the buffer is the full bar even when
    // a live reload rebuilds it while the window is the strip.
    _renderer.SetDockPresentation(_dockActive, width, height);
    HRESULT result = _renderer.Initialize(_window.get(), _forceWarp, *_dashboardHost);
    if (FAILED(result))
    {
        _renderer.Shutdown();
        return result;
    }
    _rendererReady = true;
    RefreshAppearance();
    // UpdateDashboardVisibility builds the page-edge bands for the new canvas first.
    result = UpdateDashboardVisibility();
    if (SUCCEEDED(result))
    {
        _frameInvalidated = true;
    }
    return result;
}

void Application::ArmDockTimer(uint32_t delayMilliseconds) noexcept
{
    if (! _window)
    {
        return;
    }
    (void)SetTimer(_window.get(), kDockTimerId, std::max<UINT>(delayMilliseconds, 1U), nullptr);
    _dockTimerArmed = true;
}

void Application::KillDockTimer() noexcept
{
    if (_dockTimerArmed && _window)
    {
        (void)KillTimer(_window.get(), kDockTimerId);
    }
    _dockTimerArmed = false;
}

RECT Application::DockResizeBand() const noexcept
{
    if (! _dockActive || DockHidden() || _dockFullRect.right <= _dockFullRect.left)
    {
        return RECT{};
    }
    return DockResizeBandRect(
        _dockFullRect.right - _dockFullRect.left, _dockFullRect.bottom - _dockFullRect.top, _dock.edge, PageEdgeDipPixels(kDockResizeBandDips, _dockDpi));
}

bool Application::PointInDockResizeBand(POINT client) const noexcept
{
    const RECT band = DockResizeBand();
    return band.right > band.left && band.bottom > band.top && PtInRect(&band, client);
}

void Application::BeginDockResize(HWND window) noexcept
{
    if (_dockResizeDrag || ! _dockActive)
    {
        return;
    }
    SettleDockSlide();
    CancelInteractivePointer();
    ClearPageEdgeHover();
    _dockResizeDrag   = true;
    _dockResizeGrabPx = 0;
    POINT cursor{};
    if (GetCursorPos(&cursor))
    {
        switch (_dock.edge)
        {
            case DockEdge::Top: _dockResizeGrabPx = _dockFullRect.bottom - cursor.y; break;
            case DockEdge::Bottom: _dockResizeGrabPx = cursor.y - _dockFullRect.top; break;
            case DockEdge::Left: _dockResizeGrabPx = _dockFullRect.right - cursor.x; break;
            case DockEdge::Right: _dockResizeGrabPx = cursor.x - _dockFullRect.left; break;
            case ::DockEdge::None:
            default: break;
        }
    }
    (void)SetCapture(window);
    EvaluateDockHolds();
}

void Application::UpdateDockResize() noexcept
{
    POINT cursor{};
    if (! _dockResizeDrag || ! _window || ! GetCursorPos(&cursor))
    {
        return;
    }
    // The inner edge stays where it was under the pointer at the press.
    switch (_dock.edge)
    {
        case DockEdge::Top: cursor.y += _dockResizeGrabPx; break;
        case DockEdge::Bottom: cursor.y -= _dockResizeGrabPx; break;
        case DockEdge::Left: cursor.x += _dockResizeGrabPx; break;
        case DockEdge::Right: cursor.x -= _dockResizeGrabPx; break;
        case ::DockEdge::None:
        default: break;
    }
    const uint32_t thickness = DockThicknessFromDrag(_dockFullRect, _dockMonitorRect, _dock.edge, cursor, _dockDpi);
    if (thickness == _dock.thicknessDips)
    {
        return;
    }
    // Live preview: the window and dashboard follow the pointer with the outer edge fixed. The shell reservation
    // waits for the release so the desktop is not re-laid out on every mouse move.
    _dock.thicknessDips    = thickness;
    bool clamped           = false;
    const LONG thicknessPx = DockClampThickness(DockThicknessPixels(thickness, _dockDpi), _dockMonitorRect, _dock.edge, clamped);
    _dockFullRect          = DockTrimToThickness(_dockFullRect, _dock.edge, thicknessPx);
    {
        ++_dockResizingDepth;
        const auto endDockResizeScope = wil::scope_exit([this]() noexcept { --_dockResizingDepth; });
        (void)SetWindowPos(_window.get(),
                           nullptr,
                           _dockFullRect.left,
                           _dockFullRect.top,
                           _dockFullRect.right - _dockFullRect.left,
                           _dockFullRect.bottom - _dockFullRect.top,
                           SWP_NOACTIVATE | SWP_NOZORDER);
    }
    if (! _dockDashboardResizePending)
    {
        _dockDashboardResizePending = true;
        if (! SetTimer(_window.get(), kDockDashboardResizeTimerId, 16, nullptr))
        {
            FlushDockDashboardResize();
        }
    }
}

void Application::FlushDockDashboardResize() noexcept
{
    if (! _dockDashboardResizePending || ! _window)
    {
        return;
    }
    _dockDashboardResizePending = false;
    if (const HRESULT result = ResizeDockDashboard(); FAILED(result))
    {
        RecordRuntimeFailure(result, "resize-failed");
        (void)PostMessageW(_window.get(), WM_CLOSE, 0, 0);
        return;
    }
    RefreshPageEdgeAffordances();
    PushHostChrome();
}

void Application::EndDockResize() noexcept
{
    if (! _dockResizeDrag)
    {
        return;
    }
    _dockResizeDrag = false;
    if (_dockDashboardResizePending)
    {
        (void)KillTimer(_window.get(), kDockDashboardResizeTimerId);
    }
    FlushDockDashboardResize();
    if (GetCapture() == _window.get())
    {
        (void)ReleaseCapture();
    }
    // The dragged size replaces a --dock-thickness pin for the rest of the run, is committed to the shell, and is
    // written to the settings file so it survives the next launch (a size the document already has writes nothing).
    _dockOverrides.hasThickness = false;
    (void)PlaceDock(true);
    if (_settings)
    {
        const HRESULT persisted = _settingsStore.PersistDockThickness(*_settings, _dock.thicknessDips);
        if (FAILED(persisted))
        {
            (void)RedXeHostLog(PluginHost::Instance().Interface(),
                               RedXeLogLevelWarning,
                               nullptr,
                               nullptr,
                               "dock-thickness-persist-failed",
                               "The dragged dock thickness could not be written to the settings file.",
                               persisted);
        }
        LogDeferredSettingsPersist();
    }
    EvaluateDockHolds();
}

DockHolds Application::CurrentDockHolds() const noexcept
{
    DockHolds holds{};
    holds.pointerInside  = _dockPointerInside;
    holds.windowActive   = _windowActive;
    holds.captureActive  = _pageSwipe.IsInProgress() || _interactivePointer.IsCaptured() || _widgetRaise.IsSettling() || _dockResizeDrag;
    holds.widgetRaised   = _widgetRaise.IsRaisedForInputAndState();
    holds.dialogShown    = _settingsErrorDialog != nullptr;
    holds.pinned         = _screenshot.IsActive();
    holds.pinnedByAction = _dockPinnedByAction;
    holds.revealSliding  = _dockSlideActive && ! DockHiddenOrHiding();
    return holds;
}

void Application::OnDockEvent(DockRevealEvent event) noexcept
{
    if (! _dockActive || _dock.mode != DockMode::Autohide)
    {
        return;
    }
    if (event == DockRevealEvent::ActionShow || (event == DockRevealEvent::ActionToggle && DockStateShowsStrip(_dockReveal)))
    {
        // An action-revealed bar stays until another hold appears and clears; the flag drops as soon as one does.
        _dockPinnedByAction = ! CurrentDockHolds().AnyOther();
    }
    else if (event == DockRevealEvent::ActionHide || event == DockRevealEvent::ActionToggle)
    {
        _dockPinnedByAction = false;
    }
    const DockRevealState next = NextDockRevealState(_dockReveal, event, CurrentDockHolds(), _dock.revealDelayMilliseconds, _dock.hideDelayMilliseconds);
    ApplyDockRevealState(next);
}

void Application::EvaluateDockHolds() noexcept
{
    if (! _dockActive || _dock.mode != DockMode::Autohide)
    {
        return;
    }
    DockHolds holds = CurrentDockHolds();
    if (_dockPinnedByAction && holds.AnyOther())
    {
        // Another hold appeared: the action's pin gives way to it (the reveal's own slide does not count).
        _dockPinnedByAction  = false;
        holds.pinnedByAction = false;
    }
    const DockRevealState next =
        NextDockRevealState(_dockReveal, DockRevealEvent::HoldsChanged, holds, _dock.revealDelayMilliseconds, _dock.hideDelayMilliseconds);
    ApplyDockRevealState(next);
}

void Application::ApplyDockRevealState(DockRevealState state) noexcept
{
    if (state == _dockReveal)
    {
        return;
    }
    const bool wasStrip = DockStateShowsStrip(_dockReveal);
    KillDockTimer();
    _dockReveal = state;
    if (state == DockRevealState::RevealPending)
    {
        ArmDockTimer(_dock.revealDelayMilliseconds);
    }
    else if (state == DockRevealState::HidePending)
    {
        ArmDockTimer(_dock.hideDelayMilliseconds);
    }
    const bool toStrip = DockStateShowsStrip(state);
    if (toStrip == wasStrip)
    {
        return;
    }
    // Reveal or hide: the window moves between the full rectangle and the peek strip. The dashboard and swap chain
    // keep the full size (DXGI_SCALING_NONE clips the back buffer to the window), so no ResizeBuffers, no layout
    // recompute, and no OnTargetSizeChanged happen here. With dock.animationMilliseconds the move is a slide over the
    // presented frames that follow (TickDockSlide), starting where a running slide left the bar; otherwise it is one
    // SetWindowPos and one frame.
    const LONG fullPx                   = DockFullPixels();
    const LONG peekPx                   = DockPeekPixels();
    const LONG targetPx                 = toStrip ? peekPx : fullPx;
    const LONG fromPx                   = _dockSlideActive ? _dockVisiblePx : (wasStrip ? peekPx : fullPx);
    const uint32_t durationMilliseconds = DockSlideDurationMilliseconds(_dock.animationMilliseconds, fromPx, targetPx, peekPx, fullPx);
    LARGE_INTEGER now{};
    if (durationMilliseconds == 0 || _qpcFrequency == 0 || ! _rendererReady || ! QueryPerformanceCounter(&now))
    {
        _dockSlideActive = false;
        SetDockVisiblePixels(targetPx);
        FinishDockRevealChange();
        return;
    }
    _dockSlideActive      = true;
    _dockSlideFromPx      = fromPx;
    _dockSlideStartQpc    = static_cast<UINT64>(now.QuadPart);
    _dockSlideDurationQpc = std::max<UINT64>(1, _qpcFrequency * durationMilliseconds / 1000);
    // The first frame already shows the bar at its starting size: a reveal makes the dashboard visible now, a hide
    // keeps it visible until the strip is reached.
    SetDockVisiblePixels(fromPx);
    FinishDockRevealChange();
}

LONG Application::DockFullPixels() const noexcept
{
    return _dockFullRect.right > _dockFullRect.left && _dockFullRect.bottom > _dockFullRect.top ? DockCrossPixels(_dockFullRect, _dock.edge) : 0;
}

LONG Application::DockPeekPixels() const noexcept
{
    return DockClampPeek(_dock.peekPixels, DockFullPixels());
}

void Application::SetDockVisiblePixels(LONG visiblePx) noexcept
{
    const LONG fullPx = DockFullPixels();
    if (! _window || fullPx <= 0)
    {
        return;
    }
    visiblePx = std::clamp(visiblePx, 1L, fullPx);
    // A slide repeats sizes near its ends; the one-step change and the end of a slide always place the window.
    if (! _dockSlideActive || visiblePx != _dockVisiblePx)
    {
        const RECT target = DockHiddenRect(_dockFullRect, _dock.edge, visiblePx);
        ++_dockResizingDepth;
        const auto endDockResizeScope = wil::scope_exit([this]() noexcept { --_dockResizingDepth; });
        (void)SetWindowPos(
            _window.get(), nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top, SWP_NOACTIVATE | SWP_NOZORDER);
    }
    _dockVisiblePx = visiblePx;
    ApplyDockSlideOffset(_dockSlideActive ? DockSlideContentOffset(_dock.edge, fullPx, visiblePx) : POINT{});
}

void Application::ApplyDockSlideOffset(POINT offset) noexcept
{
    bool changed = false;
    for (DashboardHost* host : {_dashboardHost.get(), _transitionDashboardHost.get()})
    {
        if (! host)
        {
            continue;
        }
        const POINT current = host->SlideOffset();
        changed             = changed || current.x != offset.x || current.y != offset.y;
        // A native container that cannot move keeps its place; the host moves it again on its next call, even one with
        // the same offset, such as the zero offset that ends the slide (DashboardHost::SetSlideOffset).
        (void)host->SetSlideOffset(offset);
    }
    if (changed)
    {
        if (_rendererReady)
        {
            (void)_renderer.RefreshLayout();
        }
        _frameInvalidated = true;
    }
}

void Application::TickDockSlide() noexcept
{
    if (! _dockSlideActive)
    {
        return;
    }
    float t = 1.0f;
    LARGE_INTEGER now{};
    if (QueryPerformanceCounter(&now))
    {
        const UINT64 elapsed = static_cast<UINT64>(now.QuadPart) - _dockSlideStartQpc;
        t                    = elapsed >= _dockSlideDurationQpc ? 1.0f : static_cast<float>(elapsed) / static_cast<float>(_dockSlideDurationQpc);
    }
    if (t < 1.0f)
    {
        // The reveal state gives the direction and the end size, as for SettleDockSlide; a flip of it restarted the
        // slide from where the bar was (ApplyDockRevealState).
        const bool revealing = ! DockHiddenOrHiding();
        SetDockVisiblePixels(DockSlideVisiblePixels(_dockSlideFromPx, revealing ? DockFullPixels() : DockPeekPixels(), t, revealing));
        _frameInvalidated = true;
        return;
    }
    // The last step ends the slide before the frame that shows it: a finished hide renders the grip frame at the strip
    // size, and the next turn's holds and frame scheduler see the settled state.
    SettleDockSlide();
}

void Application::SettleDockSlide() noexcept
{
    if (! _dockSlideActive)
    {
        return;
    }
    _dockSlideActive = false;
    SetDockVisiblePixels(DockHiddenOrHiding() ? DockPeekPixels() : DockFullPixels());
    FinishDockRevealChange();
}

void Application::RevealDockForChange() noexcept
{
    if (DockHiddenOrHiding())
    {
        OnDockEvent(DockRevealEvent::PageOrWidgetChange);
    }
    SettleDockSlide();
}

void Application::BeginDockPress(DockPress& press, UINT32 pointerId, DockInputRoute route) noexcept
{
    if (route == DockInputRoute::RevealOnly)
    {
        press = DockPress{DockPressPhase::RevealOnly, pointerId, POINT{}};
        return;
    }
    if (route == DockInputRoute::SettleShifted)
    {
        // The shift is taken at the size the user saw, before the settle changes it.
        press = DockPress{DockPressPhase::SettleShifted, pointerId, DockSettleShift(_dock.edge, DockFullPixels(), _dockVisiblePx)};
        SettleDockSlide();
        return;
    }
    if (press.pointerId == pointerId)
    {
        press = DockPress{};
    }
}

void Application::FinishDockRevealChange() noexcept
{
    if (DockHidden())
    {
        ClearKeyboardFocus();
        CancelInteractivePointer();
        ClearPageEdgeHover();
        // A pointer that entered a bar sliding out has already started the reveal dwell and is still inside.
        if (_dockReveal != DockRevealState::RevealPending)
        {
            _dockPointerInside = false;
        }
    }
    ClearScheduledFrameDeadline();
    _frameInvalidated = true;
    if (const HRESULT result = UpdateDashboardVisibility(); FAILED(result))
    {
        RecordRuntimeFailure(result, "visibility-failed");
        if (_window)
        {
            PostMessageW(_window.get(), WM_CLOSE, 0, 0);
        }
    }
    PushHostChrome();
}

HRESULT Application::InitializeDashboardRuntime() noexcept
{
    if (! _window || _rendererReady || ! _pluginManager || ! _dashboardHost)
    {
        return E_UNEXPECTED;
    }

    UINT width     = 0;
    UINT height    = 0;
    UINT dpi       = 0;
    HRESULT result = PresentationCanvas(width, height, dpi);
    if (FAILED(result))
    {
        return result;
    }

    result = _dashboardHost->Initialize(*_pluginManager, _window.get(), width, height, dpi, false);
    if (FAILED(result))
    {
        return result;
    }

    result = StartPresentation(width, height);
    if (! _rendererReady)
    {
        _dashboardHost->Shutdown();
        return result;
    }
    // Once the window has a renderer, the plugin runtime's wake-ups and the held-input timer target it. A page reload
    // names the same window again; a kind switch (RebuildPresentation) keeps it.
    PluginHost::Instance().SetUiInvalidateTarget(_window.get());
    HostActions::SetHostWindow(_window.get(), PluginHost::Instance().Interface());
    return result;
}

HRESULT Application::ApplySettings(std::unique_ptr<AppSettings> settings) noexcept
{
    if (! settings || ! _settings || ! _pluginManager || ! _dashboardHost)
    {
        return E_POINTER;
    }
    // Source-only edits (comments and spacing) still become the persisted document without interrupting a swipe,
    // raise, or wheel sequence. Compare the typed runtime state before tearing down any interaction.
    if (RuntimeSettingsEqual(*settings, *_settings))
    {
        _settings = std::move(settings);
        return S_FALSE;
    }
    // A repaired deployment gets one retry of every publisher that could not be loaded.
    PluginHost::Instance().ResetActionPublishers();
    SettleDockSlide();
    DismissWidgetRaise(false);
    CancelPageNavigation();
    _wheel.Reset();
    if (ActiveDashboardRuntimeEquals(*settings, *_settings))
    {
        // The dock goes first: a window-kind switch that fails is rolled back before anything is committed, so the
        // rejected reload leaves the previous document, services, and log retention active.
        if (const HRESULT result = ApplyDockSettings(settings->dock, settings->isolateXeneonDisplay); FAILED(result))
        {
            return result;
        }
        const ContinuousFrameRate previousRate = _settings->continuousFrameRate;
        _settings                              = std::move(settings);
        ApplyContinuousFrameRate(previousRate);
        (void)PluginHost::Instance().SetLogRetentionDays(_settings->logRetentionDays);
        (void)PluginHost::Instance().ApplyServiceSettings(*_settings);
        ApplyTrayIconSettings();
        ApplyXeneonIsolationSettings();
        PublishHostState();
        ShowActionNotices();
        return S_OK;
    }

    _renderer.Shutdown();
    _rendererReady = false;
    _dashboardHost->Shutdown(false);

    // A reload that also switches the window kind restyles the hidden window first, so the runtime below creates its
    // renderer once, for the new kind; a rollback restyles it back the same way.
    const DockSettings previousDock = _dock;
    const DockSettings nextDock     = EffectiveDockSettings(settings->dock, _dockOverrides);
    const bool switchKind           = (nextDock.edge != DockEdge::None) != _dockActive;
    StandardPlacement placement{};
    HRESULT applyResult = switchKind ? RestyleWindowKind(nextDock, settings->isolateXeneonDisplay, false, placement) : S_OK;
    if (SUCCEEDED(applyResult))
    {
        applyResult = _pluginManager->Reconfigure(*settings);
    }
    if (SUCCEEDED(applyResult))
    {
        applyResult = InitializeDashboardRuntime();
    }
    if (SUCCEEDED(applyResult) && switchKind)
    {
        applyResult = FinishWindowKindSwitch(false, placement);
    }
    if (SUCCEEDED(applyResult))
    {
        const ContinuousFrameRate previousRate = _settings->continuousFrameRate;
        _settings                              = std::move(settings);
        ApplyContinuousFrameRate(previousRate);
        (void)PluginHost::Instance().SetLogRetentionDays(_settings->logRetentionDays);
        (void)PluginHost::Instance().ApplyServiceSettings(*_settings);
        // The window already has the candidate's kind, so only same-kind dock members remain, and they never fail.
        (void)ApplyDockSettings(_settings->dock, _settings->isolateXeneonDisplay);
        ApplyTrayIconSettings();
        ApplyXeneonIsolationSettings();
        PublishHostState();
        ShowActionNotices();
        return S_OK;
    }

    _renderer.Shutdown();
    _rendererReady = false;
    _dashboardHost->Shutdown(false);
    if (switchKind)
    {
        LogWindowKindSwitchFailed(applyResult);
    }
    HRESULT rollbackResult = switchKind ? RestyleWindowKind(previousDock, _settings->isolateXeneonDisplay, true, placement) : S_OK;
    if (SUCCEEDED(rollbackResult))
    {
        rollbackResult = _pluginManager->Reconfigure(*_settings);
    }
    if (SUCCEEDED(rollbackResult))
    {
        rollbackResult = InitializeDashboardRuntime();
    }
    if (SUCCEEDED(rollbackResult) && switchKind)
    {
        rollbackResult = FinishWindowKindSwitch(true, placement);
    }
    if (FAILED(rollbackResult))
    {
        return rollbackResult;
    }
    return applyResult;
}

void Application::ApplyTrayIconSettings() noexcept
{
    if (! _trayIconAllowed || ! _settings || ! _settings->trayIcon || ! _window)
    {
        _trayIcon.Hide();
        _trayIconResult = S_OK;
        return;
    }
    // Show is idempotent and makes no shell call for an icon already added, so every apply also retries an icon the
    // shell refused. S_FALSE: the shell refused it (no taskbar yet, or a busy Explorer at sign-in); the owner tries
    // again while a taskbar exists and adds it when a taskbar announces itself.
    RecordTrayIconResult(_trayIcon.Show(_instance, _window.get()));
}

void Application::ApplyXeneonWindowChrome(bool isolated) noexcept
{
    if (! _window || _dockActive)
    {
        return;
    }
    const HWND window          = _window.get();
    const bool wasVisible      = IsWindowVisible(window) != FALSE;
    _xeneonChromeTransition    = true;
    const auto clearTransition = wil::scope_exit([this]() noexcept { _xeneonChromeTransition = false; });
#if defined(_DEBUG)
    constexpr bool releaseBuild = false;
#else
    constexpr bool releaseBuild = true;
#endif
    const bool fullscreen     = isolated || (releaseBuild && _xeneonFound);
    const DWORD style         = fullscreen ? kPopupWindowStyle : kTitledWindowStyle;
    const DWORD extendedStyle = isolated ? kDockExtendedStyle : kStandardExtendedStyle;
    if (wasVisible)
    {
        (void)ShowWindow(window, SW_HIDE);
    }
    const LONG_PTR keptStyle = GetWindowLongPtrW(window, GWL_STYLE) & WS_DISABLED;
    (void)SetWindowLongPtrW(window, GWL_STYLE, keptStyle | static_cast<LONG_PTR>(style));
    (void)SetWindowLongPtrW(window, GWL_EXSTYLE, static_cast<LONG_PTR>(extendedStyle & ~DWORD{WS_EX_TOPMOST}));
    if (isolated && XeneonRectValid(_xeneonBounds))
    {
        (void)SetWindowPos(window,
                           HWND_TOPMOST,
                           _xeneonBounds.left,
                           _xeneonBounds.top,
                           _xeneonBounds.right - _xeneonBounds.left,
                           _xeneonBounds.bottom - _xeneonBounds.top,
                           SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    else
    {
        (void)SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        (void)PlaceStandardWindow(releaseBuild && _xeneonFound, nullptr);
    }
    if (wasVisible)
    {
        (void)ShowWindow(window, SW_SHOWNOACTIVATE);
    }
    _windowVisible = IsWindowVisible(window) != FALSE;
}

void Application::ApplyXeneonIsolationSettings() noexcept
{
    // Retain the current chrome until the window is shown and restored. Restyling during a hide or minimize
    // can synchronously show it again and let an older WM_SIZE suspend the renderer after that show.
    if (! _window || ! _settings || ! _windowVisible || _windowMinimized || _xeneonChromeTransition || IsIconic(_window.get()))
        return;
    const bool wantIsolated = XeneonIsolationActive(_settings->isolateXeneonDisplay, _xeneonIsolationAllowed, _dockActive, _xeneonFound, true);
    if (wantIsolated != _xeneonIsolated)
    {
        _xeneonIsolated = wantIsolated;
        ApplyXeneonWindowChrome(wantIsolated);
    }
    else if (wantIsolated)
    {
        RECT current{};
        if (GetWindowRect(_window.get(), &current) && XeneonRectValid(_xeneonBounds) && ! EqualRect(&current, &_xeneonBounds))
            (void)PlaceStandardWindow(true, nullptr);
    }
}

void Application::RecordTrayIconResult(HRESULT result) noexcept
{
    // One record per change of outcome, whether Show met it or a later add by the owner did (kAddResultMessage), so
    // an apply or a retry that meets the same failure again logs nothing.
    if (TrayIconFailureIsNew(result, _trayIconResult))
    {
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "tray-icon-failed",
                           FAILED(result) ? "The notification-area icon could not be created."
                                          : "The notification-area icon was not added yet; it is tried again for about "
                                            "15 seconds while the taskbar runs, and when the taskbar is next created.",
                           result);
    }
    _trayIconResult = result;
}

void Application::OnTrayCommand(TrayCommand command) noexcept
{
    switch (command)
    {
        case TrayCommand::EditSettings: EditSettingsFile(); break;
        case TrayCommand::Exit: CloseMainWindow(); break;
        default: break;
    }
}

// The settings file this process watches (the default file or `--settings`), opened by its default app: the editor
// the person associated with .json files. Unlike `redxe.settings.edit`, the shell's own UI stays on, so a file type
// without an association offers the Open With picker and a missing file is reported instead of failing silently. The
// host's launch worker runs it, so the picker, an error box, or a file on an unreachable share never stops the
// dashboard; a failure the worker sees is logged under the same event. It works while the settings-error dialog is up,
// which is when the file most needs editing.
void Application::EditSettingsFile() noexcept
{
    const std::wstring& path      = _settingsStore.SettingsPath();
    const std::wstring& directory = _settingsStore.SettingsDirectory();
    if (path.empty())
    {
        return;
    }
    LaunchWorker::Request request{};
    request.shellMask    = 0;
    request.failureEvent = "tray-edit-settings-failed";
    (void)strcpy_s(request.subject.data(), request.subject.size(), "tray Edit settings");
    // A path longer than a slot (512 characters, well past MAX_PATH) is reported, never truncated.
    HRESULT result = HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    if (path.size() < request.file.size() && directory.size() < request.directory.size())
    {
        (void)wmemcpy(request.file.data(), path.c_str(), path.size());
        (void)wmemcpy(request.directory.data(), directory.c_str(), directory.size());
        // An editor that is already running takes the file over and must be able to come to the front.
        (void)AllowSetForegroundWindow(ASFW_ANY);
        result = PluginHost::Instance().QueueLaunch(request);
    }
    if (FAILED(result))
    {
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "tray-edit-settings-failed",
                           "The settings file could not be opened in its editor.",
                           result);
    }
}

HRESULT Application::StageTransitionPage(int direction, const uint32_t* targetPageIndex, bool allowConstruction) noexcept
{
    if (! _settings || ! _rendererReady || ! _window || (direction != -1 && direction != 1))
    {
        return E_INVALIDARG;
    }
    if (_settings->dashboard.pages.size() != _settings->dashboard.pageCount ||
        (targetPageIndex && (*targetPageIndex >= _settings->dashboard.pageCount || *targetPageIndex == _settings->dashboard.activePageIndex)))
    {
        return E_INVALIDARG;
    }
    if (_pageSwipe.TransitionDirection() == direction && _transitionDashboardHost && _transitionPageIndex &&
        (! targetPageIndex || *_transitionPageIndex == *targetPageIndex))
    {
        return S_OK;
    }
    RuntimePageStageProbe stageProbe(_probe.Enabled(), _settings->dashboard.activePageIndex, direction);
    HRESULT stageResult = S_OK;
    const auto stage    = [&]() -> HRESULT
    {
        ClearTransitionPage();
        stageProbe.Mark(RuntimePageStagePhase::Retirement);
        uint32_t selected = targetPageIndex ? *targetPageIndex : 0;
        HRESULT result    = targetPageIndex ? S_OK : ResolveAdjacentDashboardPage(*_settings, direction, selected);
        if (FAILED(result))
            return result;
        stageProbe.Select(selected);
        stageProbe.Mark(RuntimePageStagePhase::SettingsCopy);
        auto plugins = std::unique_ptr<PluginManager>(new (std::nothrow) PluginManager());
        if (! plugins)
        {
            return E_OUTOFMEMORY;
        }
        result = plugins->InitializePage(*_settings, selected, _pluginManager.get());
        if (FAILED(result))
        {
            return result;
        }
        stageProbe.Mark(RuntimePageStagePhase::Providers);
        // The neighbour is laid out on the same canvas as the page it replaces: a dock's full bar, never its strip.
        UINT width  = 0;
        UINT height = 0;
        UINT dpi    = 0;
        result      = PresentationCanvas(width, height, dpi);
        if (FAILED(result))
        {
            return result;
        }
        auto dashboard = std::unique_ptr<DashboardHost>(new (std::nothrow) DashboardHost());
        if (! dashboard)
        {
            return E_OUTOFMEMORY;
        }
        const auto rollback = wil::scope_exit([&]() noexcept
        {
            if (dashboard)
            {
                (void)_renderer.SetTransitionDashboard(nullptr);
                dashboard->Shutdown();
            }
        });
        const bool visible =
            _windowVisible && ! _windowMinimized && _displayPoweredOn && _presentationSession.Available() && ! _renderer.IsSuspended() && ! _windowCloaked;
        result = dashboard->Initialize(*plugins, _window.get(), width, height, dpi, false);
        if (SUCCEEDED(result))
            result = dashboard->SetHorizontalOffset(_pageSwipe.CurrentOffset() + direction * static_cast<LONG>(width));
        // Both pages share a dock slide's translation (zero once settled, as it is when navigation starts).
        if (SUCCEEDED(result) && _dashboardHost)
            result = dashboard->SetSlideOffset(_dashboardHost->SlideOffset());
        if (SUCCEEDED(result))
            stageProbe.Mark(RuntimePageStagePhase::Layout);
        if (SUCCEEDED(result))
        {
            HRESULT preparationTrace = S_FALSE;
            result                   = _renderer.SetTransitionDashboard(dashboard.get(), stageProbe.Callbacks(), &preparationTrace);
            stageProbe.PreparationTraceResult(preparationTrace);
        }
        if (SUCCEEDED(result))
            stageProbe.Mark(RuntimePageStagePhase::GpuSetup);
        if (SUCCEEDED(result))
        {
            auto& host          = PluginHost::Instance();
            const bool previous = host.ConstructionAccessEnabled();
            // A touch pan has already exposed its neighbour. Only a discrete navigation at rest may keep it
            // offscreen while CPU icons are constructed. Hidden/self-test activation retains synchronous setup.
            host.SetConstructionAccessEnabled(allowConstruction && visible && ! _pageSwipe.IsPointerActive() && _pageSwipe.CurrentOffset() == 0);
            const auto restore = wil::scope_exit([&]() noexcept { host.SetConstructionAccessEnabled(previous); });
            result             = dashboard->SetWidgetsVisible(visible, stageProbe.Callbacks());
        }
        if (SUCCEEDED(result))
            stageProbe.Mark(RuntimePageStagePhase::Visibility);
        if (FAILED(result))
        {
            return result;
        }
        _transitionPageIndex     = selected;
        _transitionPluginManager = std::move(plugins);
        _transitionDashboardHost = std::move(dashboard);
        _pageSwipe.SetTransitionDirection(direction);
        return S_OK;
    };
    try
    {
        stageResult = stage();
    }
    catch (const std::bad_alloc&)
    {
        stageResult = E_OUTOFMEMORY;
    }
    catch (...)
    {
        stageResult = E_FAIL;
    }
    if (stageProbe.Enabled())
        (void)PluginHost::Instance().LogRuntimePageStage(stageProbe.Complete(stageResult));
    return stageResult;
}

void Application::ClearTransitionPage() noexcept
{
    (void)_renderer.SetTransitionDashboard(nullptr);
    if (_transitionDashboardHost)
    {
        _transitionDashboardHost->Shutdown();
    }
    _transitionDashboardHost.reset();
    _transitionPluginManager.reset();
    _transitionPageIndex.reset();
    _pageSwipe.ClearTransitionState();
}

void Application::ApplyPageOffset(LONG offset, LONG clientWidth) noexcept
{
    if (! _dashboardHost)
    {
        return;
    }
    _pageSwipe.SetCurrentOffset(offset);
    HRESULT layoutResult = _dashboardHost->SetHorizontalOffset(offset);
    if (SUCCEEDED(layoutResult) && _transitionDashboardHost && _pageSwipe.TransitionDirection() != 0)
    {
        layoutResult = _transitionDashboardHost->SetHorizontalOffset(offset + _pageSwipe.TransitionDirection() * clientWidth);
    }
    if (SUCCEEDED(layoutResult))
    {
        (void)_renderer.RefreshLayout();
    }
    _frameInvalidated = true;
}

void Application::FlushPendingTransitionStage() noexcept
{
    const int direction = _pageSwipe.StagePendingDirection();
    if (direction == 0)
    {
        return;
    }
    _pageSwipe.SetStagePendingDirection(0);
    if (FAILED(StageTransitionPage(direction)))
    {
        return;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx > 0)
    {
        ApplyPageOffset(_pageSwipe.CurrentOffset(), canvas.cx);
    }
}

HRESULT Application::PromoteTransitionPage() noexcept
{
    if (! _transitionDashboardHost || ! _transitionPluginManager || ! _transitionPageIndex || ! _settings || ! _pluginManager || ! _dashboardHost)
    {
        return E_UNEXPECTED;
    }

    DashboardHost& incoming = *_transitionDashboardHost;
    HRESULT result          = _renderer.AdoptPrimaryDashboard(incoming);
    if (FAILED(result))
    {
        return result;
    }

    std::unique_ptr<DashboardHost> retiringDashboard = std::move(_dashboardHost);
    std::unique_ptr<PluginManager> retiringPlugins   = std::move(_pluginManager);
    _dashboardHost                                   = std::move(_transitionDashboardHost);
    _pluginManager                                   = std::move(_transitionPluginManager);
    // Staging borrows this document with a narrow selector, and every change to
    // the page list cancels navigation first. Take only the page, so a source-only reload, a dock drag, or a widget
    // persist made during the swipe stays in the document.
    _settings->dashboard.activePageIndex = *_transitionPageIndex;
    _settings->dashboard.activePageId    = _settings->dashboard.pages[*_transitionPageIndex].id;
    _transitionPageIndex.reset();
    _pageSwipe.CompletePromotion();
    // Widget slots now belong to the new page; a wheel sequence latched to a slot on the old page must not reach it.
    _wheel.ReleaseWidget();
    if (_dashboardHost)
    {
        (void)_dashboardHost->SetHorizontalOffset(0);
    }
    result = _renderer.RefreshLayout();
    RefreshPageEdgeAffordances();
    if (retiringDashboard)
    {
        retiringDashboard->Shutdown();
    }
    retiringPlugins.reset();
    retiringDashboard.reset();
    if (SUCCEEDED(result))
    {
        result = UpdateDashboardVisibility();
    }
    _frameInvalidated = true;
    PublishHostState();
    return result;
}

void Application::BeginPageSettle(LONG targetOffset, bool commit) noexcept
{
    const SIZE canvas = DashboardCanvasSize();
    if (! _window || canvas.cx <= 0)
    {
        CancelPageNavigation();
        return;
    }
    if (commit && ! _transitionDashboardHost)
    {
        commit       = false;
        targetOffset = 0;
    }

    if (_accessibility)
        _accessibility->ClearViews();
    const LONG currentOffset    = _pageSwipe.CurrentOffset();
    const bool waiting          = commit && currentOffset == 0 && _transitionDashboardHost && ! _transitionDashboardHost->ConstructionReady();
    const uint64_t deadlineTick = waiting ? GetTickCount64() + ConstructionWorkQueue::WorkMilliseconds : 0;
    LARGE_INTEGER now{};
    if (! QueryPerformanceCounter(&now) || _qpcFrequency == 0)
    {
        if (waiting)
        {
            CancelPageNavigation();
            return;
        }
        ApplyPageOffset(targetOffset, canvas.cx);
        _pageSwipe.CompleteSettle();
        if (commit)
        {
            if (FAILED(PromoteTransitionPage()))
            {
                ApplyPageOffset(0, canvas.cx);
                ClearTransitionPage();
            }
        }
        else
        {
            ClearTransitionPage();
            ApplyPageOffset(0, canvas.cx);
        }
        return;
    }
    _pageSwipe.BeginSettle(targetOffset, commit, waiting, deadlineTick, static_cast<UINT64>(now.QuadPart), _qpcFrequency);
    _frameInvalidated = true;
}

HRESULT Application::RequestScreenshot(
    std::wstring_view pngPath, std::wstring_view pageId, uint32_t delayMilliseconds, uint32_t widgetOrdinal, bool closeWhenDone) noexcept
{
    if (_screenshot.IsActive())
    {
        // A capture worker may still own the previous request and its HWND. Keep it alive until completion.
        return HRESULT_FROM_WIN32(ERROR_BUSY);
    }
    _screenshot               = ScreenshotRequest{};
    _screenshot.closeWhenDone = closeWhenDone;
    _screenshot.widgetOrdinal = widgetOrdinal;
    _screenshot.path.assign(pngPath);
    if (! pageId.empty())
    {
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, pageId.data(), static_cast<int>(pageId.size()), nullptr, 0, nullptr, nullptr);
        if (bytes > 0)
        {
            _screenshot.pageIdUtf8.resize(static_cast<size_t>(bytes));
            (void)WideCharToMultiByte(CP_UTF8, 0, pageId.data(), static_cast<int>(pageId.size()), _screenshot.pageIdUtf8.data(), bytes, nullptr, nullptr);
        }
    }
    _screenshot.delayMilliseconds = delayMilliseconds;
    _screenshot.phase             = ScreenshotPhase::PendingNavigation;
    // An autohide dock is held revealed for the capture (the pending request is a hold) so the PNG shows the bar.
    OnDockEvent(DockRevealEvent::Pin);
    return S_OK;
}

bool Application::EndScreenshot(HRESULT result) noexcept
{
    _screenshot.result = result;
    _screenshot.phase  = ScreenshotPhase::Idle;
    if (FAILED(result))
    {
        OutputDebugStringW(L"Screenshot capture failed.\n");
        (void)RedXeHostLog(
            PluginHost::Instance().Interface(), RedXeLogLevelWarning, nullptr, nullptr, "screenshot-failed", "The screenshot was not written.", result);
    }
    // Clearing active phase drops the capture's dock hold at the loop's next EvaluateDockHolds.
    return _screenshot.closeWhenDone;
}

HRESULT Application::FinishScreenshot() noexcept
{
    if (_screenshotWorker.joinable())
    {
        // The window closed while the worker captured, so its completion message found no window: its result decides.
        _screenshotWorker.join();
        _screenshot.result = _screenshotWorkerResult;
    }
    if (_screenshot.IsActive())
    {
        (void)EndScreenshot(_screenshot.result);
    }
    return _screenshot.result;
}

bool Application::TickScreenshot() noexcept
{
    if (! _screenshot.IsActive() || ! _window)
    {
        return false;
    }
    if (_screenshot.phase == ScreenshotPhase::Completed)
    {
        return EndScreenshot(_screenshot.result);
    }
    if (_screenshot.phase == ScreenshotPhase::Capturing || _screenshotWorker.joinable())
    {
        return false;
    }
    const ULONGLONG now = GetTickCount64();
    if (_screenshot.phase == ScreenshotPhase::PendingNavigation)
    {
        // Jump only once the first page is live and no swipe or raise is settling; the wait starts after the jump
        // so the target page (and the services reacting to it) has the whole delay to settle.
        if (! _rendererReady || _pageSwipe.IsSettleTickActive() || _widgetRaise.IsSettling() || _dockSlideActive)
        {
            return false;
        }
        if (! _screenshot.pageIdUtf8.empty())
        {
            (void)HandleHostAction("page.goto", _screenshot.pageIdUtf8);
        }
        _screenshot.phase   = ScreenshotPhase::WaitingDelay;
        _screenshot.dueTick = now + _screenshot.delayMilliseconds;
        // A timer wakes the idle frame loop when the delay elapses; its message needs no handler.
        (void)SetTimer(_window.get(), kScreenshotTimerId, std::max<UINT>(_screenshot.delayMilliseconds, 1U), nullptr);
        return false;
    }
    if (_screenshot.phase != ScreenshotPhase::WaitingDelay || now < _screenshot.dueTick || _pageSwipe.IsSettleTickActive() || _widgetRaise.IsSettling() ||
        _dockSlideActive)
    {
        return false;
    }
    (void)KillTimer(_window.get(), kScreenshotTimerId);
    // A widget ordinal crops to that tile's pixel bounds on the page now shown, the way the docs show one tile.
    RECT crop{};
    const RECT* cropPointer = nullptr;
    const SIZE canvas       = DashboardCanvasSize();
    if (_screenshot.widgetOrdinal != UINT32_MAX && _dashboardHost && canvas.cx > 0 && canvas.cy > 0)
    {
        if (_screenshot.widgetOrdinal >= _dashboardHost->WidgetCount())
        {
            OutputDebugStringW(L"Screenshot widget ordinal is out of range for the captured page.\n");
            return EndScreenshot(HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
        }
        crop        = _dashboardHost->PixelBoundsAt(_screenshot.widgetOrdinal, static_cast<UINT>(canvas.cx), static_cast<UINT>(canvas.cy));
        cropPointer = &crop;
    }
    try
    {
        const HWND window       = _window.get();
        const std::wstring path = _screenshot.path;
        const bool cropping     = cropPointer != nullptr;
        _screenshot.phase       = ScreenshotPhase::Capturing;
        _screenshotWorker       = std::jthread([this, window, path, crop, cropping]() noexcept
        {
            const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const HRESULT result      = FAILED(initialized) ? initialized : RedXe::SaveWindowScreenshot(window, path.c_str(), cropping ? &crop : nullptr);
            if (SUCCEEDED(initialized))
            {
                CoUninitialize();
            }
            _screenshotWorkerResult = result;
            (void)PostMessageW(window, kScreenshotCompleteMessage, 0, 0);
        });
    }
    catch (...)
    {
        // No worker will post a completion, and the idle loop may already block: end the request on this turn.
        return EndScreenshot(E_OUTOFMEMORY);
    }
    return false;
}

void Application::TickPageSettle() noexcept
{
    if (! _pageSwipe.IsSettleTickActive() || ! _window)
    {
        return;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0)
    {
        CancelPageNavigation();
        return;
    }

    if (_pageSwipe.IsWaitingForConstruction())
    {
        if (GetTickCount64() >= _pageSwipe.ConstructionDeadlineTick())
        {
            (void)RedXeHostLog(PluginHost::Instance().Interface(),
                               RedXeLogLevelWarning,
                               nullptr,
                               nullptr,
                               "page-construction-timeout",
                               "The incoming page was not ready; navigation was canceled.",
                               HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            CancelPageNavigation();
            return;
        }
        if (! _transitionDashboardHost || ! _transitionDashboardHost->ConstructionReady())
            return;
        LARGE_INTEGER start{};
        const UINT64 startQpc = QueryPerformanceCounter(&start) ? static_cast<UINT64>(start.QuadPart) : _pageSwipe.SettleStartQpc();
        _pageSwipe.PromoteConstructionReady(startQpc);
        _frameInvalidated = true;
    }

    float t = 1.0f;
    LARGE_INTEGER now{};
    const LONG offset = QueryPerformanceCounter(&now) ? _pageSwipe.InterpolateSettleOffset(static_cast<UINT64>(now.QuadPart), t) : _pageSwipe.SettleTarget();
    ApplyPageOffset(offset, canvas.cx);
    if (t < 1.0f)
    {
        return;
    }

    const bool commit = _pageSwipe.SettleCommit();
    _pageSwipe.CompleteSettle();
    if (commit)
    {
        if (FAILED(PromoteTransitionPage()))
        {
            ApplyPageOffset(0, canvas.cx);
            ClearTransitionPage();
        }
        return;
    }
    ClearTransitionPage();
    ApplyPageOffset(0, canvas.cx);
}

PageEdgeState Application::CurrentPageEdgeState() const noexcept
{
    PageEdgeState state{};
    if (! _settings)
    {
        return state;
    }
    state.rendererReady           = _rendererReady;
    state.windowVisible           = _windowVisible && ! _windowMinimized && _presentationSession.Available() && ! DockHidden();
    state.displayPoweredOn        = _displayPoweredOn;
    state.rendererSuspended       = _renderer.IsSuspended();
    state.rendererOccluded        = _windowCloaked;
    state.widgetRaised            = _widgetRaise.IsOverlayActive();
    state.pointerNavigationActive = _pageSwipe.IsPointerActive();
    state.settleActive            = _pageSwipe.IsSettleTickActive();
    state.transitionStaged        = _pageSwipe.HasStagedTransition();
    state.wrapPages               = _settings->dashboard.wrapPages;
    state.pageCount               = _settings->dashboard.pageCount;
    state.atFirstPage             = _settings->dashboard.activePageIndex == 0;
    state.atLastPage              = state.pageCount == 0 || _settings->dashboard.activePageIndex + 1 >= state.pageCount;
    return state;
}

void Application::DestroyPageEdgeAffordances() noexcept
{
    for (size_t index = 0; index < _pageEdgeBands.size(); ++index)
    {
        _pageEdgeRevealed[index] = false;
        _pageEdgeBands[index]    = RECT{};
    }
    _pageEdgeApplyValid = false;
    PushHostChrome();
}

void Application::PushHostChrome() noexcept
{
    HostChromeState state{};
    state.raised = _widgetRaise.IsOverlayActive();
    if (_widgetRaise.IsOverlayActive())
    {
        state.content      = _widgetRaise.Layout().content;
        state.close        = _widgetRaise.Layout().close;
        state.shadow       = _widgetRaise.Layout().shadow;
        state.dimAlpha     = _widgetRaise.DimAlpha();
        state.closeHovered = _widgetRaise.CloseHovered();
    }
    for (size_t index = 0; index < _pageEdgeBands.size(); ++index)
    {
        HostChromeEdgeBand& band = state.bands[index];
        band.rect                = _pageEdgeBands[index];
        band.direction           = index == 0 ? kPageEdgeDirectionPrevious : kPageEdgeDirectionNext;
        band.revealed            = _pageEdgeRevealed[index] && band.rect.right > band.rect.left;
    }
    if (DockHidden())
    {
        state.dockHidden     = true;
        state.dockGrip       = DockGripRect(_dockFullRect.right - _dockFullRect.left, _dockFullRect.bottom - _dockFullRect.top, _dock.edge, DockPeekPixels());
        state.dockGripAccent = DockGripAccentRect(state.dockGrip, _dock.edge, PageEdgeDipPixels(1, _dockDpi));
    }
    if (_renderer.SetHostChrome(state))
    {
        _frameInvalidated = true;
    }
}

void Application::RefreshPageEdgeAffordances() noexcept
{
    if (! _window)
    {
        DestroyPageEdgeAffordances();
        return;
    }
    RECT client{};
    if (! GetClientRect(_window.get(), &client) || client.right <= 0 || client.bottom <= 0)
    {
        DestroyPageEdgeAffordances();
        return;
    }

    const PageEdgeState state = CurrentPageEdgeState();
    const UINT dpi            = GetDpiForWindow(_window.get());
    const SIZE clientSize{client.right, client.bottom};
    const RECT reachable = ReachableClientRect();
    if (_pageEdgeApplyValid && _pageEdgeApplied == state && _pageEdgeAppliedDpi == dpi && _pageEdgeAppliedClient.cx == clientSize.cx &&
        _pageEdgeAppliedClient.cy == clientSize.cy && EqualRect(&_pageEdgeAppliedReachable, &reachable))
    {
        return;
    }
    _pageEdgeApplied          = state;
    _pageEdgeAppliedDpi       = dpi;
    _pageEdgeAppliedClient    = clientSize;
    _pageEdgeAppliedReachable = reachable;
    _pageEdgeApplyValid       = true;

    for (size_t index = 0; index < _pageEdgeBands.size(); ++index)
    {
        const int direction   = index == 0 ? kPageEdgeDirectionPrevious : kPageEdgeDirectionNext;
        const RECT band       = PageEdgeBandRectIn(reachable, direction, dpi);
        const bool allowed    = ShouldShowEdgeAffordance(state, direction) && band.right > band.left;
        _pageEdgeBands[index] = allowed ? band : RECT{};
        if (! allowed)
        {
            _pageEdgeRevealed[index] = false;
        }
        else if (_pageEdgeRevealed[index])
        {
            // The band is host chrome in the swap chain, revealed for exactly one coalesced frame per change. The
            // top-level window already owns the pointer here, so the hand cursor applies at once.
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
        }
    }
    PushHostChrome();
}

RECT Application::ReachableClientRect() const noexcept
{
    if (_window && ! _dockActive && _reachableClientCacheValid)
    {
        return _reachableClientCache;
    }
    RECT client{};
    if (! _window || ! GetClientRect(_window.get(), &client))
    {
        return RECT{};
    }
    if (_dockActive)
    {
        // A dock fits its monitor by construction, and a reserving side dock is excluded from the work area, which
        // would otherwise leave nothing reachable; the bands hug the true client edges.
        return client;
    }
    RECT windowBounds{};
    if (! GetWindowRect(_window.get(), &windowBounds))
    {
        _reachableClientCache      = client;
        _reachableClientCacheValid = true;
        return client;
    }

    // Collect the work area of every display the window touches, converted to client coordinates. The union and
    // intersection rule itself lives in PageEdgeAffordance.h so it can be tested without a display configuration.
    struct WorkAreaCollector final
    {
        HWND window = nullptr;
        std::array<RECT, kPageEdgeMaximumWorkAreas> areas{};
        size_t count = 0;
    } collector;
    collector.window = _window.get();

    const auto collect = [](HMONITOR monitor, HDC, LPRECT, LPARAM data) noexcept -> BOOL
    {
        auto* target = reinterpret_cast<WorkAreaCollector*>(data);
        if (target->count >= target->areas.size())
        {
            return FALSE;
        }
        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        if (! GetMonitorInfoW(monitor, &monitorInfo))
        {
            return TRUE;
        }
        POINT topLeft{monitorInfo.rcWork.left, monitorInfo.rcWork.top};
        POINT bottomRight{monitorInfo.rcWork.right, monitorInfo.rcWork.bottom};
        if (! ScreenToClient(target->window, &topLeft) || ! ScreenToClient(target->window, &bottomRight))
        {
            return TRUE;
        }
        target->areas[target->count] = RECT{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
        ++target->count;
        return TRUE;
    };
#if defined(ENABLE_TESTS)
    ++_reachableClientDisplayWalks;
#endif
    (void)EnumDisplayMonitors(nullptr, &windowBounds, collect, reinterpret_cast<LPARAM>(&collector));
    _reachableClientCache      = PageEdgeReachableClient(client, collector.areas.data(), collector.count);
    _reachableClientCacheValid = true;
    return _reachableClientCache;
}

void Application::UpdatePageEdgeHover() noexcept
{
    if (! _window)
    {
        return;
    }
    POINT cursor{};
    if (! GetCursorPos(&cursor) || ! ScreenToClient(_window.get(), &cursor))
    {
        ClearPageEdgeHover();
        return;
    }

    const PageEdgeState state = CurrentPageEdgeState();
    const RECT reachable      = ReachableClientRect();
    if (reachable.right <= reachable.left || reachable.bottom <= reachable.top)
    {
        ClearPageEdgeHover();
        return;
    }
    const UINT dpi = GetDpiForWindow(_window.get());

    bool changed = false;
    for (size_t index = 0; index < _pageEdgeBands.size(); ++index)
    {
        const int direction = index == 0 ? kPageEdgeDirectionPrevious : kPageEdgeDirectionNext;
        const RECT band     = PageEdgeBandRectIn(reachable, direction, dpi);
        const bool reveal   = ShouldShowEdgeAffordance(state, direction) && PageEdgeBandContains(band, cursor);
        if (_pageEdgeRevealed[index] != reveal)
        {
            _pageEdgeRevealed[index] = reveal;
            changed                  = true;
        }
    }
    if (changed)
    {
        // Reveal state is not part of the cached apply key, so force the next refresh to act on it.
        _pageEdgeApplyValid = false;
        RefreshPageEdgeAffordances();
    }
}

void Application::ClearPageEdgeHover() noexcept
{
    bool changed = false;
    for (bool& revealed : _pageEdgeRevealed)
    {
        changed  = changed || revealed;
        revealed = false;
    }
    if (changed)
    {
        _pageEdgeApplyValid = false;
        RefreshPageEdgeAffordances();
    }
}

HRESULT Application::NavigateToAdjacentPage(int direction) noexcept
{
    // A page change on a collapsed or sliding dock (a page.* action, a wheel detent) is seen on the full, settled bar.
    RevealDockForChange();
    if (! _window || ! _rendererReady || _widgetRaise.IsOverlayActive() || _pageSwipe.IsInProgress())
    {
        return E_UNEXPECTED;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0)
    {
        return E_UNEXPECTED;
    }
    if (! ShouldShowEdgeAffordance(CurrentPageEdgeState(), direction))
    {
        return S_FALSE;
    }

    const HRESULT staged = StageTransitionPage(direction, nullptr, true);
    if (FAILED(staged))
    {
        return staged;
    }
    ApplyPageOffset(0, canvas.cx);
    // A click has no follow-finger phase, so the settle runs from rest. Zero velocity puts
    // PageSettleDurationMilliseconds at its clamped upper bound, giving one ease-out slide.
    _pageSwipe.SetVelocityPxPerSec(0.0f);
    // A navigation click must never count as half of a double-activate raise gesture.
    _activateTick        = 0;
    _activateWidgetIndex = SIZE_MAX;
    BeginPageSettle(PageEdgeSettleTarget(direction, canvas.cx), true);
    RefreshPageEdgeAffordances();
    return S_OK;
}

HRESULT Application::NavigateToPage(uint32_t pageIndex) noexcept
{
    RevealDockForChange();
    if (! _window || ! _rendererReady || ! _settings || _widgetRaise.IsOverlayActive() || _pageSwipe.IsInProgress())
    {
        return E_UNEXPECTED;
    }
    if (pageIndex >= _settings->dashboard.pageCount)
    {
        return E_INVALIDARG;
    }
    if (pageIndex == _settings->dashboard.activePageIndex)
    {
        return S_FALSE;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0)
    {
        return E_UNEXPECTED;
    }
    const int direction  = pageIndex > _settings->dashboard.activePageIndex ? kPageEdgeDirectionNext : kPageEdgeDirectionPrevious;
    const HRESULT staged = StageTransitionPage(direction, &pageIndex, true);
    if (FAILED(staged))
    {
        return staged;
    }
    ApplyPageOffset(0, canvas.cx);
    _pageSwipe.SetVelocityPxPerSec(0.0f);
    _activateTick        = 0;
    _activateWidgetIndex = SIZE_MAX;
    BeginPageSettle(PageEdgeSettleTarget(direction, canvas.cx), true);
    RefreshPageEdgeAffordances();
    return S_OK;
}

HRESULT Application::HostActionThunk(void* context, const char* actionUtf8, const char* targetUtf8) noexcept
{
    if (! context || ! actionUtf8)
    {
        return E_POINTER;
    }
    return static_cast<Application*>(context)->HandleHostAction(std::string_view{actionUtf8}, std::string_view{targetUtf8 ? targetUtf8 : ""});
}

void Application::HostActionCompletedThunk(void* context) noexcept
{
    if (context)
    {
        Application* application = static_cast<Application*>(context);
        application->PublishHostState();
        application->ShowActionNotices();
    }
}

void Application::ShowActionNotices() noexcept
{
    PluginHost& host          = PluginHost::Instance();
    const uint32_t generation = host.ActionNoticeGeneration();
    if (generation == _shownActionNoticeGeneration || ! host.DeviceAccessEnabled() || ! _window)
    {
        return;
    }
    _shownActionNoticeGeneration = generation;
    std::array<wchar_t, PluginHost::kMaximumActionNotices * PluginHost::kActionNoticeCharacters + 64> text{};
    if (host.CopyActionNotices(text.data(), text.size()) == 0)
    {
        // A changed settings apply cleared every notice (ResetActionPublishers): an open window now shows stale ones.
        if (_actionNoticeDialog && IsWindow(_actionNoticeDialog))
        {
            const HWND dialog   = _actionNoticeDialog;
            _actionNoticeDialog = nullptr;
            (void)DestroyWindow(dialog);
        }
        return;
    }
    if (_actionNoticeDialog && IsWindow(_actionNoticeDialog))
    {
        (void)SetWindowTextW(GetDlgItem(_actionNoticeDialog, kNoticeTextControlId), text.data());
        return;
    }
    const auto title    = RedXeResources::LoadStringResource(_instance, IDS_WINDOW_ACTION_NOTICE);
    _actionNoticeDialog = CreateNoticeWindow(WS_EX_TOOLWINDOW, title.c_str(), text.data());
}

HRESULT Application::HandleHostAction(std::string_view action, std::string_view target) noexcept
{
    if (! _window || ! _rendererReady || ! _settings || _settingsErrorDialog)
    {
        return E_NOT_VALID_STATE;
    }
    const bool busy              = _pageSwipe.BlocksActions() || OverlayMotionInProgress();
    const std::string_view space = HostActionCatalog::NamespaceOf(action);
    const std::string_view verb  = space.empty() ? action : action.substr(space.size() + 1);
    if (space == "page")
    {
        if (busy || _widgetRaise.IsOverlayActive())
        {
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        }
        if (verb == "next" || verb == "previous")
        {
            return NavigateToAdjacentPage(verb == "next" ? kPageEdgeDirectionNext : kPageEdgeDirectionPrevious);
        }
        if (verb == "first")
        {
            return NavigateToPage(0);
        }
        if (verb == "last")
        {
            return NavigateToPage(_settings->dashboard.pageCount == 0 ? 0 : _settings->dashboard.pageCount - 1);
        }
        if (verb == "goto")
        {
            const uint32_t pageIndex = ResolveDashboardPageIndex(*_settings, target);
            if (pageIndex == UINT32_MAX)
            {
                return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            }
            return NavigateToPage(pageIndex);
        }
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    if (space == "widget")
    {
        if (verb == "dismiss")
        {
            if (_widgetRaise.CanDismiss(true) && ! _pageSwipe.IsInProgress())
            {
                DismissWidgetRaise(true);
            }
            return S_OK;
        }
        if (busy || ! _dashboardHost)
        {
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        }
        const size_t widgetCount = _dashboardHost->WidgetCount();
        if (widgetCount == 0)
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        if (verb == "next" || verb == "previous")
        {
            size_t ordinal = verb == "next" ? 0 : widgetCount - 1;
            if (_widgetRaise.IsOverlayActive() && _widgetRaise.WidgetIndex() != SIZE_MAX)
            {
                ordinal = verb == "next" ? (_widgetRaise.WidgetIndex() + 1) % widgetCount : (_widgetRaise.WidgetIndex() + widgetCount - 1) % widgetCount;
                // A cut, not a cross-fade: the raised widget is dismissed at once so the next one can rise.
                DismissWidgetRaise(false);
            }
            return TryRaiseWidgetAt(_window.get(), ordinal);
        }
        if (verb != "raise" && verb != "toggle")
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        std::string_view pageId;
        uint32_t ordinal = 0;
        if (! RedXeActions::ParseWidgetRef(target, pageId, ordinal))
        {
            return E_INVALIDARG;
        }
        if (! pageId.empty())
        {
            const DashboardPageSettings* page = FindActiveDashboardPage(*_settings);
            if (! page || ! SettingsIdEquals(page->id.View(), pageId))
            {
                return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            }
        }
        if (ordinal >= widgetCount)
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        if (_widgetRaise.IsOverlayActive())
        {
            if (verb == "toggle" && _widgetRaise.WidgetIndex() == ordinal)
            {
                DismissWidgetRaise(true);
                return S_OK;
            }
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        }
        return TryRaiseWidgetAt(_window.get(), ordinal);
    }
    if (space == "redxe")
    {
        // A widget's input callback reaches this through ExecuteAction, and a reload can release that very widget, so
        // the reload is posted and runs from the message loop once the callback has returned.
        if (verb == "settings.reload")
        {
            _settingsStore.ForgetStamps();
            return PostMessageW(_window.get(), SettingsWatcher::kSettingsChangedMessage, 0, 0) ? S_FALSE : HRESULT_FROM_WIN32(GetLastError());
        }
        if (verb == "settings.edit" || verb == "logs.open")
        {
            const std::wstring& path = verb == "settings.edit" ? _settingsStore.SettingsPath() : _settingsStore.LogsDirectory();
            std::array<char, kRedXeMaximumActionTargetBytes + 1> utf8{};
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
            if (bytes <= 0)
            {
                return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
            }
            RedXeActionRequest launch{};
            launch.sizeBytes  = sizeof(launch);
            launch.actionUtf8 = "system.launch";
            launch.targetUtf8 = utf8.data();
            return PluginHost::Instance().ExecuteAction(&launch);
        }
        if (verb == "screenshot")
        {
            std::string_view pageAndWidget;
            const std::string_view pngPath = RedXeActions::SplitSuffix(target, pageAndWidget);
            if (! RedXeActions::IsAbsolutePath(pngPath))
            {
                return E_INVALIDARG;
            }
            std::string_view pageId = pageAndWidget;
            uint32_t widgetOrdinal  = UINT32_MAX;
            const size_t slash      = pageAndWidget.rfind('/');
            if (slash != std::string_view::npos)
            {
                int32_t parsed = 0;
                if (! RedXeActions::ParseInteger(pageAndWidget.substr(slash + 1), 0, 511, parsed))
                {
                    return E_INVALIDARG;
                }
                widgetOrdinal = static_cast<uint32_t>(parsed);
                pageId        = pageAndWidget.substr(0, slash);
            }
            // A page that does not exist, or an ordinal past its widgets, fails the action before anything is captured.
            const uint32_t pageIndex = pageId.empty() ? _settings->dashboard.activePageIndex : ResolveDashboardPageIndex(*_settings, pageId);
            if (pageIndex >= _settings->dashboard.pageCount ||
                (widgetOrdinal != UINT32_MAX && widgetOrdinal >= _settings->dashboard.pages[pageIndex].widgetCount))
            {
                return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            }
            std::array<wchar_t, kRedXeMaximumActionTargetBytes + 1> widePath{};
            std::array<wchar_t, 129> widePage{};
            const int pathLength = MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS, pngPath.data(), static_cast<int>(pngPath.size()), widePath.data(), static_cast<int>(widePath.size() - 1));
            const int pageLength = pageId.empty() ? 0
                                                  : MultiByteToWideChar(CP_UTF8,
                                                                        MB_ERR_INVALID_CHARS,
                                                                        pageId.data(),
                                                                        static_cast<int>(pageId.size()),
                                                                        widePage.data(),
                                                                        static_cast<int>(widePage.size() - 1));
            if (pathLength <= 0 || pageLength < 0)
            {
                return E_INVALIDARG;
            }
            // RedXe keeps running after an action's capture; a press while a capture is pending is ERROR_BUSY.
            return RequestScreenshot(std::wstring_view{widePath.data(), static_cast<size_t>(pathLength)},
                                     std::wstring_view{widePage.data(), static_cast<size_t>(pageLength)},
                                     0,
                                     widgetOrdinal,
                                     false);
        }
        if (verb == "quit")
        {
            if (target != "now")
            {
                return E_INVALIDARG;
            }
            // Posted like the reload: closing releases every widget, the calling one included.
            return PostMessageW(_window.get(), WM_CLOSE, 0, 0) ? S_FALSE : HRESULT_FROM_WIN32(GetLastError());
        }
        if (verb == "dock.show" || verb == "dock.hide" || verb == "dock.toggle")
        {
            // Counted and inert without an autohide dock; an automated host never has one.
            if (! _dockActive || _dock.mode != DockMode::Autohide)
            {
                return S_FALSE;
            }
            OnDockEvent(verb == "dock.show" ? DockRevealEvent::ActionShow : verb == "dock.hide" ? DockRevealEvent::ActionHide : DockRevealEvent::ActionToggle);
            return S_OK;
        }
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

void Application::PublishHostState() noexcept
{
    if (! _settings || PluginHost::Instance().StartedServiceCount() == 0)
    {
        return;
    }
    const DashboardPageSettings* page = FindActiveDashboardPage(*_settings);
    RedXeHostState state{};
    state.sizeBytes = sizeof(state);
    state.pageIndex = _settings->dashboard.activePageIndex;
    state.pageCount = _settings->dashboard.pageCount;
    state.pageId    = page ? page->id.utf8.data() : "";
    std::array<wchar_t, kMaximumSettingsTextBytes + 1> pageName{};
    if (page)
    {
        (void)MultiByteToWideChar(
            CP_UTF8, 0, page->name.utf8.data(), static_cast<int>(page->name.bytes), pageName.data(), static_cast<int>(pageName.size() - 1));
    }
    state.pageName    = pageName.data();
    state.widgetCount = _dashboardHost ? static_cast<uint32_t>(_dashboardHost->WidgetCount()) : 0;
    state.flags       = RedXeHostStateNone;
    if (_widgetRaise.IsRaisedForInputAndState())
    {
        state.flags |= RedXeHostStateRaised;
        state.raisedWidgetOrdinal = static_cast<uint32_t>(_widgetRaise.WidgetIndex());
    }
    if (_windowVisible && _displayPoweredOn)
    {
        state.flags |= RedXeHostStateVisible;
    }
    if (_pageSwipe.BlocksActions() || OverlayMotionInProgress())
    {
        state.flags |= RedXeHostStateBusy;
    }
    PluginHost::Instance().PublishHostState(state);
}

void Application::CancelPageNavigation() noexcept
{
    ClearKeyboardFocus();
    if (_window)
    {
        ReleasePagePointerCaptures(_window.get());
    }
    _pageSwipe.Reset();
    ClearTransitionPage();
    if (_dashboardHost)
    {
        (void)_dashboardHost->SetHorizontalOffset(0);
    }
    if (_rendererReady)
    {
        (void)_renderer.RefreshLayout();
    }
    _frameInvalidated = true;
    RefreshPageEdgeAffordances();
}

void Application::ReleasePagePointerCaptures(HWND window) noexcept
{
    if (! window)
    {
        return;
    }
    auto& touches = _pageSwipe.Touches();
    for (uint32_t index = 0; index < _pageSwipe.TouchCount(); ++index)
    {
        if (touches[index].captured && touches[index].id != 0)
        {
            HostReleasePointerCapture(window, touches[index].id);
            touches[index].captured = false;
        }
    }
}

bool Application::TryPointerClientPosition(HWND window, UINT32 pointerId, POINT& position, UINT64& qpc, LPARAM lParam) const noexcept
{
    // A contact that pressed a bar sliding in keeps the shift of that settle (DockPressPoint), so its moves and its
    // release stay on the tile its press reached.
    POINTER_INFO information{};
    if (GetPointerInfo(pointerId, &information))
    {
        if ((information.pointerType != PT_TOUCH && information.pointerType != PT_PEN) || (information.pointerFlags & POINTER_FLAG_CANCELED) != 0)
            return false;
        position = PointerScreenPixels(information);
        if (ScreenToClient(window, &position))
        {
            position = DockPressPoint(_dockPointerPress, pointerId, position);
            qpc      = information.PerformanceCount;
            return true;
        }
        return false;
    }

    // WM_POINTER* lParam is physical screen coordinates of the contact.
    position = POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    qpc      = 0;
    if (! ScreenToClient(window, &position))
    {
        return false;
    }
    position = DockPressPoint(_dockPointerPress, pointerId, position);
    return true;
}

void Application::OnPointerDown(HWND window, WPARAM wParam, LPARAM lParam) noexcept
{
    const UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
    POINT position{};
    UINT64 qpc = 0;
    if (! TryPointerClientPosition(window, pointerId, position, qpc, lParam))
    {
        return;
    }

    POINTER_INFO information{};
    const bool isTouch = GetPointerInfo(pointerId, &information) && information.pointerType == PT_TOUCH;
    std::array<TouchContact, 10> contacts{};
    const uint32_t touchCount = isTouch ? CollectInContactTouches(window, pointerId, contacts) : 0;

    if (! _widgetRaise.IsOverlayActive() && PageSwipeAcceptsFingerCount(touchCount))
    {
        std::array<UINT32, PageSwipeController::kMaximumTouches> ids{};
        std::array<POINT, PageSwipeController::kMaximumTouches> points{};
        const uint32_t use = std::min(touchCount, PageSwipeController::kMaximumTouches);
        for (uint32_t index = 0; index < use; ++index)
        {
            ids[index]    = contacts[index].id;
            points[index] = contacts[index].client;
        }
        // A full-quality discrete neighbour has not been exposed while waiting. Retire it before a live touch
        // gesture instead of allowing an unprepared tile to enter the follow-finger canvas.
        if (_pageSwipe.IsWaitingForConstruction())
            CancelPageNavigation();
        _pageSwipe.BeginOrUpdatePointerGesture(ids.data(), points.data(), use, contacts[0].qpc);
        _frameInvalidated = true;
        return;
    }
    if (_pageSwipe.IsPointerActive())
    {
        return;
    }
    if (_interactivePointer.IsCaptured())
    {
        return;
    }

    const uint32_t kind = (! isTouch && information.pointerType == PT_PEN) ? RedXePointerKindPen : RedXePointerKindTouch;
    bool consumed       = false;
    (void)ForwardInteractivePointer(position, pointerId, kind, RedXePointerPhaseDown, &consumed);
    (void)consumed;
}

void Application::OnPointerUpdate(HWND window, WPARAM wParam, LPARAM lParam) noexcept
{
    const UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
    if (_pageSwipe.IsPointerActive())
    {
        if (! _pageSwipe.ContainsTouch(pointerId))
        {
            if (_interactivePointer.IsCaptured() && ! _pageSwipe.IsPanning() && pointerId == _interactivePointer.pointerId)
            {
                POINT position{};
                UINT64 qpc = 0;
                if (! TryPointerClientPosition(window, pointerId, position, qpc, lParam))
                    CancelInteractivePointer();
                else
                    (void)ForwardInteractivePointer(position, pointerId, _interactivePointer.kind, RedXePointerPhaseMove, nullptr);
            }
            return;
        }
        std::array<TouchContact, 10> contacts{};
        const uint32_t touchCount = CollectInContactTouches(window, pointerId, contacts);
        for (uint32_t contact = 0; contact < touchCount; ++contact)
        {
            _pageSwipe.UpdateTouchPosition(contacts[contact].id, contacts[contact].client);
        }
        POINT position{};
        UINT64 qpc = 0;
        if (! TryPointerClientPosition(window, pointerId, position, qpc, lParam))
        {
            CancelInteractivePointer();
            CancelPageNavigation();
            return;
        }
        const SIZE canvas = DashboardCanvasSize();
        if (canvas.cx <= 0)
        {
            return;
        }

        const LONG deltaX    = _pageSwipe.TouchDeltaX();
        const LONG deltaY    = _pageSwipe.TouchDeltaY();
        const UINT dpi       = GetDpiForWindow(window);
        const LONG threshold = PageSwipeThresholdPixels(dpi);
        if (! _pageSwipe.IsPanning())
        {
            if (PageSwipeRejectsAsVertical(deltaX, deltaY, threshold))
            {
                ReleasePagePointerCaptures(window);
                _pageSwipe.RejectVertical();
                ResumePageSettleIfNeeded();
                if (_interactivePointer.HasWidget() && pointerId == _interactivePointer.pointerId)
                {
                    (void)ForwardInteractivePointer(position, pointerId, _interactivePointer.kind, RedXePointerPhaseMove, nullptr);
                }
                return;
            }
            if (! PageSwipeLocksHorizontal(deltaX, deltaY, threshold))
            {
                if (_interactivePointer.HasWidget() && pointerId == _interactivePointer.pointerId)
                {
                    (void)ForwardInteractivePointer(position, pointerId, _interactivePointer.kind, RedXePointerPhaseMove, nullptr);
                }
                return;
            }
            CancelInteractivePointer();
            if (_accessibility)
                _accessibility->ClearViews();
            bool capturedAny = false;
            auto& touches    = _pageSwipe.Touches();
            for (uint32_t index = 0; index < _pageSwipe.TouchCount(); ++index)
            {
                if (HostSetPointerCapture(window, touches[index].id))
                {
                    touches[index].captured = true;
                    capturedAny             = true;
                }
                POINTER_INFO target{};
                if (GetPointerInfo(touches[index].id, &target) && target.hwndTarget && target.hwndTarget != window)
                {
                    SendMessageW(target.hwndTarget, WM_CANCELMODE, 0, 0);
                }
            }
            _pageSwipe.LockPan(capturedAny);
        }

        _pageSwipe.UpdateVelocityFromCentroid(qpc, _qpcFrequency);

        const bool atFirst   = _settings && _settings->dashboard.activePageIndex == 0;
        const bool atLast    = _settings && _settings->dashboard.activePageIndex + 1U >= _settings->dashboard.pageCount;
        const bool wrapPages = _settings && _settings->dashboard.wrapPages;
        const bool blocked   = PageSwipeBlocksDirection(deltaX, wrapPages, atFirst, atLast);
        const LONG offset    = ApplyPageEdgeResistance(deltaX, canvas.cx, blocked);
        const int direction  = blocked ? 0 : PageSwipeDirection(offset);
        if (direction != 0 && direction != _pageSwipe.TransitionDirection() && direction != _pageSwipe.StagePendingDirection())
        {
            if (_pageSwipe.TransitionDirection() != 0)
            {
                ClearTransitionPage();
            }
            _pageSwipe.SetStagePendingDirection(direction);
        }
        ApplyPageOffset(offset, canvas.cx);
        return;
    }
    if (_interactivePointer.IsCaptured())
    {
        if (pointerId != _interactivePointer.pointerId)
            return;
        POINT position{};
        UINT64 qpc = 0;
        if (! TryPointerClientPosition(window, pointerId, position, qpc, lParam))
            CancelInteractivePointer();
        else
            (void)ForwardInteractivePointer(position, pointerId, _interactivePointer.kind, RedXePointerPhaseMove, nullptr);
        return;
    }
    if (_widgetRaise.IsRaisedForInputAndState())
    {
        POINT position{};
        UINT64 qpc = 0;
        if (TryPointerClientPosition(window, pointerId, position, qpc, lParam))
        {
            (void)ForwardInteractivePointer(position, pointerId, PointerKindFromId(pointerId), RedXePointerPhaseMove, nullptr);
        }
        return;
    }

    POINT position{};
    UINT64 qpc = 0;
    if (TryPointerClientPosition(window, pointerId, position, qpc, lParam))
    {
        const uint32_t kind = _interactivePointer.HasWidget() ? _interactivePointer.kind : PointerKindFromId(pointerId);
        (void)ForwardInteractivePointer(position, pointerId, kind, RedXePointerPhaseMove, nullptr);
    }
}

void Application::OnPointerUp(HWND window, WPARAM wParam, LPARAM lParam) noexcept
{
    POINT position{};
    UINT64 qpc                    = 0;
    const UINT32 pointerId        = GET_POINTERID_WPARAM(wParam);
    const bool havePosition       = TryPointerClientPosition(window, pointerId, position, qpc, lParam);
    const bool liftingInteractive = _interactivePointer.HasWidget() && pointerId == _interactivePointer.pointerId;
    if (_pageSwipe.IsPointerActive() && _pageSwipe.ContainsTouch(pointerId))
    {
        std::array<TouchContact, 10> contacts{};
        uint32_t remaining = CollectInContactTouches(window, pointerId, contacts);
        if (! PageSwipeAcceptsFingerCount(remaining))
        {
            remaining           = 0;
            const auto& touches = _pageSwipe.Touches();
            for (uint32_t index = 0; index < _pageSwipe.TouchCount() && remaining < contacts.size(); ++index)
            {
                if (touches[index].id == pointerId)
                {
                    continue;
                }
                POINTER_INFO information{};
                if (! GetPointerInfo(touches[index].id, &information) || information.pointerType != PT_TOUCH ||
                    (information.pointerFlags & POINTER_FLAG_INCONTACT) == 0)
                {
                    continue;
                }
                POINT tracked = PointerScreenPixels(information);
                if (! ScreenToClient(window, &tracked))
                {
                    continue;
                }
                contacts[remaining++] = TouchContact{touches[index].id, tracked, information.PerformanceCount};
            }
        }
        if (PageSwipeAcceptsFingerCount(remaining))
        {
            std::array<UINT32, PageSwipeController::kMaximumTouches> ids{};
            std::array<POINT, PageSwipeController::kMaximumTouches> points{};
            const uint32_t use = std::min(remaining, PageSwipeController::kMaximumTouches);
            for (uint32_t index = 0; index < use; ++index)
            {
                ids[index]    = contacts[index].id;
                points[index] = contacts[index].client;
            }
            _pageSwipe.UpdateRemainingTouches(ids.data(), points.data(), use);
            if (liftingInteractive && ! _pageSwipe.IsPanning())
            {
                CompleteInteractivePointerUp(window, position, havePosition);
            }
            return;
        }
        ReleasePagePointerCaptures(window);
        const bool panStarted = _pageSwipe.ReleasePointerOnUp();
        if (! panStarted)
        {
            if (_pageSwipe.CurrentOffset() != 0 || _pageSwipe.TransitionDirection() != 0)
            {
                ResumePageSettleIfNeeded();
            }
            if (liftingInteractive)
            {
                CompleteInteractivePointerUp(window, position, havePosition);
            }
            return;
        }

        CancelInteractivePointer();
        FlushPendingTransitionStage();
        const SIZE canvas = DashboardCanvasSize();
        if (! _settings || canvas.cx <= 0)
        {
            CancelPageNavigation();
            return;
        }
        const bool atFirst = _settings->dashboard.activePageIndex == 0;
        const bool atLast  = _settings->dashboard.activePageIndex + 1U >= _settings->dashboard.pageCount;
        const UINT dpi     = GetDpiForWindow(window);
        const bool commit =
            ShouldCommitPageSwipe(_pageSwipe.CurrentOffset(), canvas.cx, _pageSwipe.VelocityPxPerSec(), dpi, _settings->dashboard.wrapPages, atFirst, atLast) &&
            _transitionDashboardHost;
        const LONG target = commit ? -_pageSwipe.TransitionDirection() * canvas.cx : 0;
        BeginPageSettle(target, commit);
        return;
    }
    if (_interactivePointer.IsCaptured())
    {
        if (pointerId != _interactivePointer.pointerId)
            return;
        CompleteInteractivePointerUp(window, position, havePosition);
        return;
    }
    if (_widgetRaise.IsRaisedForInputAndState())
    {
        if (havePosition && PointInRectInclusive(_widgetRaise.Layout().close, position))
        {
            // Touch or pen tap on the host-drawn close control.
            DismissWidgetRaise(true);
            return;
        }
        bool consumed = false;
        if (havePosition)
        {
            (void)ForwardInteractivePointer(position, pointerId, PointerKindFromId(pointerId), RedXePointerPhaseUp, &consumed);
        }
        if (consumed)
        {
            ClearDoubleActivateCandidate();
            return;
        }
        if (havePosition)
        {
            OnRaisedContentActivateAttempt(window, position, GetTickCount64());
        }
        return;
    }
    bool consumed = false;
    if (havePosition)
    {
        const uint32_t kind = _interactivePointer.HasWidget() ? _interactivePointer.kind : PointerKindFromId(pointerId);
        (void)ForwardInteractivePointer(position, pointerId, kind, RedXePointerPhaseUp, &consumed);
    }
    if (consumed)
    {
        ClearDoubleActivateCandidate();
        return;
    }
    if (havePosition)
    {
        OnClientActivateAttempt(window, position, GetTickCount64());
    }
}

void Application::OnMouseButtonDown(HWND window, POINT position) noexcept
{
    if (_pageSwipe.IsInProgress() || IsPointerSynthesizedMouseMessage())
    {
        return;
    }
    if (PointInPageEdgeBand(window, position))
    {
        return;
    }
    bool consumed = false;
    (void)ForwardInteractivePointer(position, 1, RedXePointerKindMouse, RedXePointerPhaseDown, &consumed);
}

void Application::OnMouseButtonUp(HWND window, POINT position) noexcept
{
    if (_pageSwipe.IsInProgress() || IsPointerSynthesizedMouseMessage())
    {
        return;
    }
    if (_widgetRaise.IsRaisedForInputAndState() && ! _interactivePointer.IsCaptured() && PointInRectInclusive(_widgetRaise.Layout().close, position))
    {
        // The close control is host chrome in the swap chain; the top-level window owns its click.
        DismissWidgetRaise(true);
        return;
    }
    if (! _interactivePointer.IsCaptured() && TryNavigateFromPageEdge(window, position))
    {
        CancelInteractivePointer();
        return;
    }
    bool consumed = false;
    (void)ForwardInteractivePointer(position, 1, RedXePointerKindMouse, RedXePointerPhaseUp, &consumed);
    if (consumed)
    {
        ClearDoubleActivateCandidate();
        return;
    }
    if (_widgetRaise.IsRaisedForInputAndState())
    {
        OnRaisedContentActivateAttempt(window, position, GetTickCount64());
        return;
    }
    OnClientActivateAttempt(window, position, GetTickCount64());
}

bool Application::PointInPageEdgeBand(HWND window, POINT position) const noexcept
{
    if (! _window || window != _window.get() || _widgetRaise.IsOverlayActive())
    {
        return false;
    }
    const RECT reachable = ReachableClientRect();
    const UINT dpi       = GetDpiForWindow(window);
    for (size_t index = 0; index < _pageEdgeBands.size(); ++index)
    {
        const int direction = index == 0 ? kPageEdgeDirectionPrevious : kPageEdgeDirectionNext;
        const RECT band     = PageEdgeBandRectIn(reachable, direction, dpi);
        if (PageEdgeBandContains(band, position))
        {
            return true;
        }
    }
    return false;
}

HRESULT Application::ForwardInteractivePointer(
    POINT client, uint32_t pointerId, uint32_t kind, uint32_t phase, bool* consumed, uint32_t modifiers, float wheelDelta, size_t targetWidget) noexcept
{
    const auto refreshText = wil::scope_exit([this, phase]() noexcept
    {
        if (_textClient || phase == RedXePointerPhaseDown || phase == RedXePointerPhaseUp)
            RefreshTextServices();
    });
    if (consumed)
    {
        *consumed = false;
    }
    if (! _dashboardHost)
    {
        return S_FALSE;
    }

    if (phase == RedXePointerPhaseCancel && _interactivePointer.HasWidget())
    {
        pointerId = _interactivePointer.pointerId;
        kind      = _interactivePointer.kind;
    }

    const auto send = [&](size_t index, float localX, float localY) noexcept -> HRESULT
    {
        IRedXeInteractiveWidget* widget = _dashboardHost->InteractiveWidgetAt(index);
        if (! widget)
        {
            return S_FALSE;
        }
        RECT bounds{};
        const bool raised = _widgetRaise.IsOverlayActive() && index == _widgetRaise.WidgetIndex();
        if (raised)
            bounds = _widgetRaise.Layout().content;
        else if (_window)
        {
            const SIZE canvas = DashboardCanvasSize();
            bounds            = _dashboardHost->PixelBoundsAt(index, static_cast<UINT>(std::max(0L, canvas.cx)), static_cast<UINT>(std::max(0L, canvas.cy)));
        }
        const RedXePointerEvent event{sizeof(RedXePointerEvent),
                                      pointerId,
                                      kind,
                                      phase,
                                      localX,
                                      localY,
                                      raised ? 1U : 0U,
                                      static_cast<uint32_t>(std::max(0L, bounds.right - bounds.left)),
                                      static_cast<uint32_t>(std::max(0L, bounds.bottom - bounds.top)),
                                      _window ? GetDpiForWindow(_window.get()) : 96U,
                                      modifiers,
                                      wheelDelta};
        return widget->OnPointer(&event);
    };

    const auto releaseCapture = [&]() noexcept
    {
        if (! _interactivePointer.IsCaptured())
            return;
        const uint32_t captureKind = _interactivePointer.kind;
        const uint32_t captureId   = _interactivePointer.pointerId;
        _interactivePointer.ClearCapture();
        if (captureKind == RedXePointerKindMouse)
        {
            if (_window && GetCapture() == _window.get())
                (void)ReleaseCapture();
        }
        else if (_window)
            HostReleasePointerCapture(_window.get(), captureId);
    };

    if (phase == RedXePointerPhaseCancel)
    {
        const size_t index     = _interactivePointer.widgetIndex;
        const bool wasConsumed = _interactivePointer.consumed;
        releaseCapture();
        _interactivePointer.Reset();
        if (index == SIZE_MAX)
        {
            return S_FALSE;
        }
        const HRESULT result = send(index, 0.0f, 0.0f);
        if (consumed)
        {
            *consumed = wasConsumed;
        }
        return result;
    }

    size_t index = SIZE_MAX;
    if ((phase == RedXePointerPhaseMove || phase == RedXePointerPhaseUp) && _interactivePointer.HasWidget() && pointerId != _interactivePointer.pointerId)
        return S_FALSE;
    float localX   = 0.0f;
    float localY   = 0.0f;
    bool haveLocal = false;
    if ((phase == RedXePointerPhaseMove || phase == RedXePointerPhaseUp) && _interactivePointer.HasWidget())
    {
        index = _interactivePointer.widgetIndex;
        WidgetLocalPoint(index, client, localX, localY);
        haveLocal = true;
    }
    else if (targetWidget != SIZE_MAX && (phase == RedXePointerPhaseWheel || phase == RedXePointerPhaseHorizontalWheel))
    {
        // A latched wheel sequence stays with its widget even when the pointer has drifted off the tile.
        index     = targetWidget;
        haveLocal = index < _dashboardHost->WidgetCount();
        if (haveLocal)
        {
            WidgetLocalPoint(index, client, localX, localY);
        }
    }
    else
    {
        haveLocal = HitInteractiveLocal(client, index, localX, localY);
    }
    if (! haveLocal)
    {
        if (phase == RedXePointerPhaseDown)
            ClearKeyboardFocus();
        return S_FALSE;
    }

    const HRESULT result = send(index, localX, localY);
    if (phase == RedXePointerPhaseDown)
    {
        _interactivePointer.BeginPressed(index, pointerId, kind, result == S_OK || result == RedXePointerCapture);
        if (_interactivePointer.consumed)
        {
            (void)FocusKeyboardWidget(index);
        }
        if (result == RedXePointerCapture && _window)
        {
            if (kind == RedXePointerKindMouse)
            {
                (void)SetCapture(_window.get());
                if (GetCapture() == _window.get())
                {
                    _interactivePointer.PromoteCaptured();
                }
            }
            else
            {
                // WM_POINTERDOWN already implicitly captures this contact. Explicit capture is
                // best-effort so Move continues outside the HWND; failing it must not Cancel the
                // widget Down (that made the first tap focus-only and dropped slider drags).
                (void)HostSetPointerCapture(_window.get(), pointerId);
                _interactivePointer.PromoteCaptured();
            }
        }
        if (consumed)
        {
            *consumed = _interactivePointer.consumed;
        }
        return result;
    }
    if (phase == RedXePointerPhaseUp)
    {
        const bool gestureConsumed =
            _interactivePointer.consumed || result == S_OK || result == RedXePointerCapture || result == RedXePointerRaise || result == RedXePointerDismiss;
        releaseCapture();
        _interactivePointer.Reset();
        if (result == RedXePointerRaise && ! _widgetRaise.IsOverlayActive() && _window)
            (void)TryRaiseWidgetAt(_window.get(), index);
        else if (result == RedXePointerDismiss && _widgetRaise.CanDismiss(true) && index == _widgetRaise.WidgetIndex())
            DismissWidgetRaise(true);
        if (consumed)
        {
            *consumed = gestureConsumed;
        }
        return result;
    }
    if (consumed)
    {
        *consumed = result == S_OK || result == RedXePointerCapture;
    }
    return result;
}

void Application::WidgetLocalPoint(size_t widgetIndex, POINT client, float& localX, float& localY) const noexcept
{
    RECT bounds{};
    if (_widgetRaise.IsOverlayActive() && widgetIndex == _widgetRaise.WidgetIndex())
    {
        bounds = _widgetRaise.Layout().content;
    }
    else if (_window && _dashboardHost)
    {
        const SIZE canvas = DashboardCanvasSize();
        if (canvas.cx > 0 && canvas.cy > 0)
        {
            bounds = _dashboardHost->PixelBoundsAt(widgetIndex, static_cast<UINT>(canvas.cx), static_cast<UINT>(canvas.cy));
        }
    }
    localX = static_cast<float>(client.x - bounds.left);
    localY = static_cast<float>(client.y - bounds.top);
}

void Application::OnMouseWheel(HWND window, WPARAM wParam, LPARAM lParam, WheelAxis axis) noexcept
{
    if (! _windowVisible || ! _displayPoweredOn || _interactivePointer.IsCaptured() || _pageSwipe.IsPanning())
    {
        _wheel.ClearAccumulation();
        return;
    }
    // Wheel messages carry screen coordinates, whichever window had focus when they were generated.
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    if (! ScreenToClient(window, &point))
    {
        return;
    }
    const float delta        = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam));
    const uint32_t modifiers = GET_KEYSTATE_WPARAM(wParam);
    const uint32_t phase     = axis == WheelAxis::Vertical ? RedXePointerPhaseWheel : RedXePointerPhaseHorizontalWheel;

    const WheelOwner owner = _wheel.Begin(GetTickCount64());
    if (owner == WheelOwner::Widget)
    {
        (void)ForwardInteractivePointer(point, 1, RedXePointerKindMouse, phase, nullptr, modifiers, delta, _wheel.widgetIndex);
        return;
    }
    if (owner == WheelOwner::None)
    {
        // First sample of a sequence: the topmost interactive widget under the pointer decides who owns the rest.
        size_t index  = SIZE_MAX;
        float localX  = 0.0f;
        float localY  = 0.0f;
        bool consumed = false;
        if (HitInteractiveLocal(point, index, localX, localY))
        {
            (void)ForwardInteractivePointer(point, 1, RedXePointerKindMouse, phase, &consumed, modifiers, delta, index);
        }
        _wheel.Latch(index, consumed);
        if (consumed)
        {
            // Delivered once; the widget owns the rest of the sequence.
            return;
        }
    }

    // Host-owned sequence: one page per whole detent through the same staging, settle, and suppression table as an
    // edge-band click. Nothing accumulates while navigation is impossible, so a spin during a settle or a raise
    // cannot bank pages that play back later.
    if (PageNavigationInProgress() || _widgetRaise.IsOverlayActive())
    {
        _wheel.ClearAccumulation();
        return;
    }
    const int direction = _wheel.Accumulate(axis, delta);
    if (direction != 0)
    {
        (void)NavigateToAdjacentPage(direction);
    }
}

bool Application::HitInteractiveLocal(POINT client, size_t& widgetIndex, float& localX, float& localY) const noexcept
{
    widgetIndex = SIZE_MAX;
    localX      = 0.0f;
    localY      = 0.0f;
    // A collapsed autohide bar shows no tile under its strip (an OLE drop there goes nowhere).
    if (! _dashboardHost || ! _window || DockHidden())
    {
        return false;
    }

    const auto accept = [&](size_t index, const RECT& bounds) noexcept -> bool
    {
        if (! _dashboardHost->GpuWidgetAt(index) || ! _dashboardHost->InteractiveWidgetAt(index) || _dashboardHost->WindowWidgetAt(index) ||
            _dashboardHost->RequiresPlaceholderAt(index))
        {
            return false;
        }
        if (! PointInRectInclusive(bounds, client))
        {
            return false;
        }
        widgetIndex = index;
        localX      = static_cast<float>(client.x - bounds.left);
        localY      = static_cast<float>(client.y - bounds.top);
        return true;
    };

    if (_widgetRaise.IsRaisedForInputAndState())
    {
        return accept(_widgetRaise.WidgetIndex(), _widgetRaise.Layout().content);
    }

    // Tiles are where the renderer draws them: on the dashboard canvas, which a sliding bar shows only part of (its
    // slide offset is already in PixelBoundsAt).
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0 || canvas.cy <= 0)
    {
        return false;
    }
    std::array<RECT, PluginManager::kMaximumWidgetInstances> bounds{};
    const size_t count = _dashboardHost->WidgetCount();
    for (size_t index = 0; index < count; ++index)
    {
        bounds[index] = _dashboardHost->PixelBoundsAt(index, static_cast<UINT>(canvas.cx), static_cast<UINT>(canvas.cy));
    }
    const size_t hit = HitTestTopmostWidget(client, bounds.data(), count);
    return hit != SIZE_MAX && accept(hit, bounds[hit]);
}

void Application::CancelInteractivePointer() noexcept
{
    // Every reason to cancel a contact (hide, resize, DPI, capture or focus loss, cancel mode) also ends a wheel
    // sequence: the next sample is offered to the widget under the pointer afresh.
    _wheel.Reset();
    if (_interactivePointer.HasWidget())
    {
        bool consumed = false;
        (void)ForwardInteractivePointer({}, 0, RedXePointerKindMouse, RedXePointerPhaseCancel, &consumed);
        (void)consumed;
        return;
    }
    _interactivePointer.Reset();
}

void Application::ClearDoubleActivateCandidate() noexcept
{
    _activateTick        = 0;
    _activateWidgetIndex = SIZE_MAX;
}

void Application::CompleteInteractivePointerUp(HWND window, POINT position, bool havePosition) noexcept
{
    if (! _interactivePointer.HasWidget())
    {
        return;
    }
    bool consumed = false;
    if (havePosition)
    {
        (void)ForwardInteractivePointer(position, _interactivePointer.pointerId, _interactivePointer.kind, RedXePointerPhaseUp, &consumed);
    }
    else
    {
        CancelInteractivePointer();
    }
    if (consumed)
    {
        ClearDoubleActivateCandidate();
        return;
    }
    if (! havePosition)
    {
        return;
    }
    if (_widgetRaise.IsRaisedForInputAndState())
    {
        OnRaisedContentActivateAttempt(window, position, GetTickCount64());
        return;
    }
    OnClientActivateAttempt(window, position, GetTickCount64());
}

void Application::RefreshAppearance() noexcept
{
    RedXeAppearance appearance;
    DWORD light = 0, bytes = sizeof(light);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme",
                     RRF_RT_REG_DWORD,
                     nullptr,
                     &light,
                     &bytes) == ERROR_SUCCESS &&
        light)
        appearance.flags &= ~RedXeAppearanceDark;
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON))
        appearance.flags |= RedXeAppearanceHighContrast;
    const auto color = [](int index) noexcept -> uint32_t
    {
        const COLORREF value = GetSysColor(index);
        return 0xff000000U | uint32_t(GetRValue(value)) << 16 | uint32_t(GetGValue(value)) << 8 | uint32_t(GetBValue(value));
    };
    appearance.window        = color(COLOR_WINDOW);
    appearance.windowText    = color(COLOR_WINDOWTEXT);
    appearance.highlight     = color(COLOR_HIGHLIGHT);
    appearance.highlightText = color(COLOR_HIGHLIGHTTEXT);
    appearance.button        = color(COLOR_BTNFACE);
    appearance.buttonText    = color(COLOR_BTNTEXT);
    appearance.disabledText  = color(COLOR_GRAYTEXT);
    _renderer.SetAppearance(appearance);
    _frameInvalidated = true;
}
void Application::ClearTextServices() noexcept
{
    if (_textServices)
        _textServices->ClearClient();
    if (_textClient)
        _textClient->Disconnect();
    _textClient.reset();
}
void Application::RefreshAccessibility(uint64_t preparedWidgets) noexcept
{
    if (! _accessibility)
        return;
    // A collapsed autohide bar shows no widget, and a sliding one moves them on every frame, like a page settle.
    if (! _dashboardHost || ! _window || ! _windowVisible || _windowMinimized || ! _presentationSession.Available() || ! _displayPoweredOn ||
        _renderer.IsSuspended() || _windowCloaked || PageNavigationInProgress() || OverlayMotionInProgress() || _settingsErrorDialog || DockHidden() ||
        _dockSlideActive)
    {
        _accessibility->ClearViews();
        return;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0 || canvas.cy <= 0)
    {
        _accessibility->ClearViews();
        return;
    }
    std::array<AccessibleWidgetView, PluginManager::kMaximumWidgetInstances> views{};
    size_t count = 0;
    for (size_t index = 0; index < _dashboardHost->WidgetCount() && count < views.size(); ++index)
    {
        if (_widgetRaise.IsOverlayActive() && index != _widgetRaise.WidgetIndex())
            continue;
        auto* widget = _dashboardHost->AccessibilityWidgetAt(index);
        if (! widget || _dashboardHost->RequiresPlaceholderAt(index))
            continue;
        const RECT bounds = _widgetRaise.IsOverlayActive() ? _widgetRaise.Layout().content
                                                           : _dashboardHost->PixelBoundsAt(index, static_cast<UINT>(canvas.cx), static_cast<UINT>(canvas.cy));
        POINT top{bounds.left, bounds.top}, bottom{bounds.right, bounds.bottom};
        if (! ClientToScreen(_window.get(), &top) || ! ClientToScreen(_window.get(), &bottom))
            continue;
        views[count++] = {index,
                          widget,
                          _widgetRaise.IsOverlayActive() ? 1U : 0U,
                          {top.x, top.y, bottom.x, bottom.y},
                          _keyboard.index == index && GetFocus() == _window.get(),
                          (preparedWidgets & (uint64_t{1} << index)) != 0};
    }
    (void)_accessibility->Update(std::span<const AccessibleWidgetView>(views.data(), count));
}
void Application::HandleAccessibilityRequests() noexcept
{
    if (! _accessibility)
        return;
    RefreshAccessibility();
    AccessibilityRequest request;
    while (_accessibility->TakeRequest(request))
    {
        if (! _dashboardHost || (_widgetRaise.IsOverlayActive() && request.index != _widgetRaise.WidgetIndex()) ||
            request.viewId != (_widgetRaise.IsOverlayActive() ? 1U : 0U))
            continue;
        if (request.focus)
        {
            ::SetFocus(_window.get());
            (void)FocusKeyboardWidget(request.index);
        }
        if (request.action == RedXePointerRaise)
            (void)TryRaiseWidgetAt(_window.get(), request.index);
        else if (request.action == RedXePointerDismiss && _widgetRaise.CanDismiss(true))
            DismissWidgetRaise();
        _frameInvalidated = true;
    }
    RefreshTextServices();
    RefreshAccessibility();
}
void Application::RefreshTextServices(bool layoutPrepared) noexcept
{
    if (! _keyboard.HasFocus() || ! _dashboardHost || ! _window || GetFocus() != _window.get() || ! _windowVisible || _windowMinimized ||
        ! _presentationSession.Available() || ! _displayPoweredOn || _renderer.IsSuspended() || _windowCloaked || PageNavigationInProgress() ||
        OverlayMotionInProgress() || (_widgetRaise.IsOverlayActive() && _keyboard.index != _widgetRaise.WidgetIndex()))
    {
        ClearTextServices();
        return;
    }
    auto* widget = _dashboardHost->TextInputWidgetAt(_keyboard.index);
    RedXeTextState state;
    if (! widget || widget->ReadTextState(_keyboard.view, &state) != S_OK || ! IsValidRedXeTextState(state))
    {
        ClearTextServices();
        return;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0 || canvas.cy <= 0)
    {
        ClearTextServices();
        return;
    }
    const RECT bounds = _keyboard.view ? _widgetRaise.Layout().content
                                       : _dashboardHost->PixelBoundsAt(_keyboard.index, static_cast<UINT>(canvas.cx), static_cast<UINT>(canvas.cy));
    POINT origin{bounds.left, bounds.top};
    if (! ClientToScreen(_window.get(), &origin))
    {
        ClearTextServices();
        return;
    }
    try
    {
        if (! _textServices)
        {
            const DxUi::Failure::Scope constructTextServices;
            auto service = std::make_unique<DxUi::TextInputServices>();
            if (FAILED(service->Attach(_window.get())))
                return;
            _textServices = std::move(service);
        }
        if (! _textClient || ! _textClient->Matches(widget, _keyboard.view, state.focusId))
        {
            ClearTextServices();
            _textClient = std::make_shared<WidgetTextClient>(widget, _keyboard.view, state.focusId, origin);
        }
        _textClient->SetScreenOrigin(origin);
        if (! _textServices->HasClient() && _textServices->SetClient(_textClient) != S_OK)
        {
            ClearTextServices();
            return;
        }
        _textServices->NotifyChanged();
        if (layoutPrepared)
            _textServices->NotifyLayoutChanged();
    }
    catch (const std::bad_alloc&)
    {
        ClearTextServices();
    }
}
void Application::ClearKeyboardFocus() noexcept
{
    ClearTextServices();
    auto previous       = std::move(_keyboard.widget);
    const uint32_t view = _keyboard.view;
    _keyboard.index     = SIZE_MAX;
    _keyboard.view      = 0;
    if (previous)
        (void)previous->SetKeyboardFocus(FALSE, view);
}
bool Application::FocusKeyboardWidget(size_t index) noexcept
{
    auto* target        = _dashboardHost ? _dashboardHost->KeyboardWidgetAt(index) : nullptr;
    const uint32_t view = _widgetRaise.IsOverlayActive() && index == _widgetRaise.WidgetIndex() ? 1U : 0U;
    if (_keyboard.widget.get() == target && _keyboard.index == index && _keyboard.view == view)
        return target != nullptr;
    ClearKeyboardFocus();
    if (! target || _dashboardHost->RequiresPlaceholderAt(index))
        return false;
    _keyboard.widget = target;
    _keyboard.index  = index;
    _keyboard.view   = view;
    if (FAILED(target->SetKeyboardFocus(TRUE, view)))
    {
        ClearKeyboardFocus();
        return false;
    }
    return true;
}
bool Application::AdvanceKeyboardWidget(bool reverse) noexcept
{
    const auto refreshText = wil::scope_exit([this]() noexcept { RefreshTextServices(); });
    if (! _dashboardHost || ! _dashboardHost->WidgetCount())
        return false;
    const size_t count    = _dashboardHost->WidgetCount();
    const size_t previous = _keyboard.index;
    ClearKeyboardFocus();
    for (size_t offset = 1; offset <= count; ++offset)
    {
        const size_t candidate = previous >= count ? (reverse ? count - offset : offset - 1)
                                 : reverse         ? (previous + count - offset) % count
                                                   : (previous + offset) % count;
        if (_widgetRaise.IsOverlayActive() && candidate != _widgetRaise.WidgetIndex())
            continue;
        if (! FocusKeyboardWidget(candidate))
            continue;
        const RedXeKeyEvent event{sizeof(RedXeKeyEvent), VK_TAB, reverse ? MK_SHIFT : 0U, _keyboard.view, TRUE};
        (void)_keyboard.widget->OnKey(&event);
        return true;
    }
    return false;
}
bool Application::HandleKeyboardResult(HRESULT result) noexcept
{
    if (result == RedXePointerRaise)
    {
        const size_t index = _keyboard.index;
        if (! _widgetRaise.IsOverlayActive() && _window)
            (void)TryRaiseWidgetAt(_window.get(), index);
        return true;
    }
    if (result == RedXePointerDismiss)
    {
        if (_widgetRaise.CanDismiss(true))
            DismissWidgetRaise(true);
        return true;
    }
    return result == S_OK;
}
bool Application::ForwardWidgetKey(uint32_t key, bool down) noexcept
{
    const auto refreshText = wil::scope_exit([this]() noexcept { RefreshTextServices(); });
    if (! _windowVisible || ! _displayPoweredOn || ! _dashboardHost)
        return false;
    const uint32_t modifiers = ((GetKeyState(VK_SHIFT) & 0x8000) ? MK_SHIFT : 0U) | ((GetKeyState(VK_CONTROL) & 0x8000) ? MK_CONTROL : 0U) |
                               ((GetKeyState(VK_MENU) & 0x8000) ? 0x20U : 0U);
    if (_keyboard.widget && _dashboardHost->KeyboardWidgetAt(_keyboard.index) != _keyboard.widget.get())
        ClearKeyboardFocus();
    if (! _keyboard.HasFocus())
        return down && key == VK_TAB && AdvanceKeyboardWidget((modifiers & MK_SHIFT) != 0);
    const RedXeKeyEvent event{sizeof(RedXeKeyEvent), key, modifiers, _keyboard.view, down ? TRUE : FALSE};
    const HRESULT result = _keyboard.widget->OnKey(&event);
    if (result == RedXeKeyboardBoundary && down && key == VK_TAB)
        return AdvanceKeyboardWidget((modifiers & MK_SHIFT) != 0);
    return HandleKeyboardResult(result);
}
bool Application::ForwardWidgetCharacter(uint32_t character) noexcept
{
    const auto refreshText = wil::scope_exit([this]() noexcept { RefreshTextServices(); });
    if (! _windowVisible || ! _displayPoweredOn || ! _dashboardHost || ! _keyboard.HasFocus())
        return false;
    if (_dashboardHost->KeyboardWidgetAt(_keyboard.index) != _keyboard.widget.get())
    {
        ClearKeyboardFocus();
        return false;
    }
    const uint32_t modifiers = ((GetKeyState(VK_SHIFT) & 0x8000) ? MK_SHIFT : 0U) | ((GetKeyState(VK_CONTROL) & 0x8000) ? MK_CONTROL : 0U);
    return HandleKeyboardResult(_keyboard.widget->OnCharacter(character, modifiers, _keyboard.view));
}

bool Application::TryNavigateFromPageEdge(HWND window, POINT position) noexcept
{
    if (_widgetRaise.IsOverlayActive() || OverlayMotionInProgress() || ! _window || window != _window.get())
    {
        return false;
    }
    const PageEdgeState state = CurrentPageEdgeState();
    const RECT reachable      = ReachableClientRect();
    const UINT dpi            = GetDpiForWindow(window);
    for (size_t index = 0; index < _pageEdgeBands.size(); ++index)
    {
        const int direction = index == 0 ? kPageEdgeDirectionPrevious : kPageEdgeDirectionNext;
        const RECT band     = PageEdgeBandRectIn(reachable, direction, dpi);
        if (PageEdgeClickNavigates(state, direction, band, position))
        {
            return SUCCEEDED(NavigateToAdjacentPage(direction));
        }
    }
    return false;
}

void Application::OnRaisedContentActivateAttempt(HWND window, POINT position, ULONGLONG tick) noexcept
{
    if (! _widgetRaise.IsRaisedForInputAndState())
    {
        return;
    }
    if (PointInRectInclusive(_widgetRaise.Layout().close, position))
    {
        return;
    }
    if (! PointInRectInclusive(_widgetRaise.Layout().content, position))
    {
        return;
    }
    const UINT dpi      = GetDpiForWindow(window);
    const UINT interval = GetDoubleClickTime();
    if (_activateWidgetIndex == _widgetRaise.WidgetIndex() &&
        IsDoubleActivate(_activateTick, _activatePoint, tick, position, interval, DoubleActivateSlopPixels(dpi)))
    {
        _activateWidgetIndex = SIZE_MAX;
        DismissWidgetRaise(true);
        return;
    }
    _activateTick        = tick;
    _activatePoint       = position;
    _activateWidgetIndex = _widgetRaise.WidgetIndex();
}

void Application::OnClientActivateAttempt(HWND window, POINT position, ULONGLONG tick) noexcept
{
    if (_widgetRaise.IsRaisedForInputAndState() || ! _dashboardHost || ! _rendererReady)
    {
        return;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0 || canvas.cy <= 0)
    {
        return;
    }

    std::array<RECT, PluginManager::kMaximumWidgetInstances> bounds{};
    const size_t widgetCount = _dashboardHost->WidgetCount();
    for (size_t index = 0; index < widgetCount; ++index)
    {
        bounds[index] = _dashboardHost->PixelBoundsAt(index, static_cast<UINT>(canvas.cx), static_cast<UINT>(canvas.cy));
    }
    const size_t hit = HitTestTopmostWidget(position, bounds.data(), widgetCount);
    if (hit == SIZE_MAX)
    {
        _activateWidgetIndex = SIZE_MAX;
        return;
    }

    const UINT dpi      = GetDpiForWindow(window);
    const UINT interval = GetDoubleClickTime();
    if (_activateWidgetIndex == hit && IsDoubleActivate(_activateTick, _activatePoint, tick, position, interval, DoubleActivateSlopPixels(dpi)))
    {
        _activateWidgetIndex = SIZE_MAX;
        (void)TryRaiseWidgetAt(window, hit);
        return;
    }
    _activateTick        = tick;
    _activatePoint       = position;
    _activateWidgetIndex = hit;
}

HRESULT Application::TryRaiseWidgetAt(HWND window, size_t widgetIndex) noexcept
{
    // A raise on a collapsed or sliding dock (a widget.* action, an accessibility request) lays out on the full,
    // settled bar, where the overlay is seen.
    RevealDockForChange();
    if (_widgetRaise.IsOverlayActive() || ! _dashboardHost || ! _rendererReady || widgetIndex >= _dashboardHost->WidgetCount())
    {
        return E_UNEXPECTED;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0 || canvas.cy <= 0)
    {
        return E_UNEXPECTED;
    }
    const UINT clientWidth           = static_cast<UINT>(canvas.cx);
    const UINT clientHeight          = static_cast<UINT>(canvas.cy);
    const RECT tile                  = _dashboardHost->PixelBoundsAt(widgetIndex, clientWidth, clientHeight);
    IRedXeRaisedWidget* raisedWidget = _dashboardHost->RaisedWidgetAt(widgetIndex);
    if (! raisedWidget)
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }
    RedXeRaisedExtent extent{};
    const HRESULT extentResult = raisedWidget->GetRaisedExtent(&extent);
    if (FAILED(extentResult) || ! CanRaiseWidget(tile, clientWidth, clientHeight, extent))
    {
        return FAILED(extentResult) ? extentResult : HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }

    const UINT dpi            = GetDpiForWindow(window);
    const RaisedLayout target = MakeRaisedLayout(clientWidth, clientHeight, extent, dpi, &tile);
    const RaisedLayout start  = RaisedLayoutFromTile(tile, clientWidth, clientHeight, dpi);
    if (target.content.right <= target.content.left || target.content.bottom <= target.content.top || start.content.right <= start.content.left ||
        start.content.bottom <= start.content.top)
    {
        return E_UNEXPECTED;
    }

    CancelPageNavigation();
    HRESULT result = raisedWidget->SetRaised(TRUE);
    if (FAILED(result))
    {
        return result;
    }

    const SIZE targetPixels{target.content.right - target.content.left, target.content.bottom - target.content.top};
    _widgetRaise.BeginRaise(widgetIndex, tile, targetPixels, target);
    if (_accessibility)
        _accessibility->ClearViews();
    _activateTick        = 0;
    _activateWidgetIndex = SIZE_MAX;
    _wheel.Reset();

    result = ApplyRaiseVisual(start, 0);
    if (FAILED(result))
    {
        CompleteDismissImmediate();
        RefreshPageEdgeAffordances();
        return result;
    }
    BeginRaiseSettle(start, target, 0, kRaiseOverlayDimAlpha, false);
    (void)FocusKeyboardWidget(widgetIndex);
    RefreshPageEdgeAffordances();
    PublishHostState();
    return S_OK;
}

void Application::DismissWidgetRaise(bool animate) noexcept
{
    const auto refreshEdges = wil::scope_exit([this]() noexcept { RefreshPageEdgeAffordances(); });
    if (! _widgetRaise.CanDismiss(animate))
    {
        return;
    }
    _wheel.Reset();
    if (! animate || ! _window || ! _qpcFrequency)
    {
        CompleteDismissImmediate();
        return;
    }

    const SIZE canvas = DashboardCanvasSize();
    if (canvas.cx <= 0 || canvas.cy <= 0)
    {
        CompleteDismissImmediate();
        return;
    }
    const UINT dpi                = GetDpiForWindow(_window.get());
    const RaisedLayout tileLayout = RaisedLayoutFromTile(_widgetRaise.Tile(), static_cast<UINT>(canvas.cx), static_cast<UINT>(canvas.cy), dpi);
    if (tileLayout.content.right <= tileLayout.content.left)
    {
        CompleteDismissImmediate();
        return;
    }
    BeginRaiseSettle(_widgetRaise.Layout(), tileLayout, _widgetRaise.DimAlpha(), 0, true);
}

HRESULT Application::ApplyRaiseVisual(const RaisedLayout& layout, BYTE dimAlpha) noexcept
{
    _widgetRaise.SetVisualState(layout, dimAlpha);
    const size_t raisedIndex = _widgetRaise.WidgetIndex();
    if (! _window || ! _dashboardHost || raisedIndex == SIZE_MAX)
    {
        return E_UNEXPECTED;
    }
    HRESULT result = _renderer.SetRaisedOverlay(raisedIndex, layout.content, _widgetRaise.TargetPixels());
    if (FAILED(result))
    {
        return result;
    }
    const UINT dpi = GetDpiForWindow(_window.get());
    if (dpi != 0)
    {
        result = _dashboardHost->ApplyRaisedNativeLayout(raisedIndex, layout.content, dpi);
        if (FAILED(result))
        {
            return result;
        }
    }
    // Native containers dim with the same alpha as the Direct3D chrome; the raised container stays at full alpha.
    result = _dashboardHost->SetNativeDimAlpha(dimAlpha, raisedIndex);
    if (FAILED(result))
    {
        return result;
    }
    PushHostChrome();
    _frameInvalidated = true;
    return S_OK;
}

void Application::BeginRaiseSettle(const RaisedLayout& from, const RaisedLayout& to, BYTE dimFrom, BYTE dimTo, bool dismissing) noexcept
{
    if (_accessibility)
        _accessibility->ClearViews();
    LARGE_INTEGER now{};
    const bool haveClock = _qpcFrequency != 0 && QueryPerformanceCounter(&now);
    _widgetRaise.BeginSettle(from, to, dimFrom, dimTo, dismissing, haveClock ? static_cast<UINT64>(now.QuadPart) : 0, _qpcFrequency);
    if (! haveClock)
    {
        (void)ApplyRaiseVisual(to, dimTo);
        CompleteRaiseSettle();
        return;
    }
    _frameInvalidated = true;
}

void Application::TickRaiseSettle() noexcept
{
    if (! _widgetRaise.IsSettling() || ! _window)
    {
        return;
    }

    LARGE_INTEGER now{};
    const bool haveNow               = QueryPerformanceCounter(&now);
    const WidgetRaiseTickResult tick = _widgetRaise.EvaluateTick(haveNow, haveNow ? static_cast<UINT64>(now.QuadPart) : 0);
    if (FAILED(ApplyRaiseVisual(tick.layout, tick.dimAlpha)) || tick.finished)
    {
        CompleteRaiseSettle();
    }
}

void Application::CompleteRaiseSettle() noexcept
{
    if (_widgetRaise.IsDismissing())
    {
        CompleteDismissImmediate();
        RefreshPageEdgeAffordances();
        return;
    }
    _widgetRaise.FinishRaising();
    (void)ApplyRaiseVisual(_widgetRaise.SettleTo(), _widgetRaise.DimTo());
}

void Application::CompleteDismissImmediate() noexcept
{
    if (_accessibility)
        _accessibility->ClearViews();
    const size_t previousKeyboardWidget = _keyboard.index;
    ClearKeyboardFocus();
    const size_t raisedIndex         = _widgetRaise.WidgetIndex();
    IRedXeRaisedWidget* raisedWidget = _dashboardHost && raisedIndex != SIZE_MAX ? _dashboardHost->RaisedWidgetAt(raisedIndex) : nullptr;
    if (raisedWidget)
    {
        (void)raisedWidget->SetRaised(FALSE);
    }
    _renderer.ClearRaisedOverlay();
    if (_dashboardHost && _window)
    {
        const UINT dpi = GetDpiForWindow(_window.get());
        if (dpi != 0)
        {
            (void)_dashboardHost->ClearRaisedNativeLayout(dpi);
        }
    }
    _widgetRaise.Reset();
    _frameInvalidated = true;
    PushHostChrome();
    if (_window && GetFocus() == _window.get() && previousKeyboardWidget != SIZE_MAX)
        (void)FocusKeyboardWidget(previousKeyboardWidget);
    PublishHostState();
}

void Application::SetRaiseCloseHovered(bool hovered) noexcept
{
    if (! _widgetRaise.SetCloseHovered(hovered))
    {
        return;
    }
    // The close control is host chrome in the swap chain: one coalesced frame redraws its hover wash and glyph.
    PushHostChrome();
}

void Application::OnSettingsChanged() noexcept
{
    if (_inSizeMove)
    {
        // The system move/size loop applies its own rectangle when it ends, which would undo a kind switch or a dock
        // placement made now. The notification stays unacknowledged, so the watcher keeps coalescing, and
        // WM_EXITSIZEMOVE replays it once.
        _settingsReload.DeferInSizeMove();
        return;
    }
    _settingsWatcher.AcknowledgeNotification();

    const bool minimizedStandard = ! _dockActive && _window && IsIconic(_window.get());
    if (minimizedStandard && _settingsReload.Phase() == SettingsReloadPhase::DeferredMinimized)
    {
        SettingsFileStamp probeStamp{};
        if (QuerySettingsFileStamp(_settingsStore.SettingsPath(), probeStamp) == S_OK &&
            _settingsReload.MatchesDeferredMinimized(ToSettingsReloadStamp(probeStamp)))
        {
            return;
        }
    }

    std::unique_ptr<AppSettings> candidate;
    SettingsFileStamp stamp{};
    SettingsReloadStatus status = SettingsReloadStatus::Unchanged;
    const HRESULT loadResult    = _settingsStore.TryLoadChanged(candidate, stamp, status);
    if (FAILED(loadResult))
    {
        if (minimizedStandard)
        {
            _settingsReload.DeferMinimized(ToSettingsReloadStamp(stamp));
            return;
        }
        _settingsReload.Clear();
        ShowSettingsError(RedXeResources::LoadEmbeddedStringResourceView(_instance, IDS_SETTINGS_READ_FAILED));
        return;
    }

    switch (status)
    {
        case SettingsReloadStatus::Unchanged: _settingsReload.Clear(); return;
        case SettingsReloadStatus::Missing:
            if (minimizedStandard)
            {
                _settingsReload.DeferMinimized(ToSettingsReloadStamp(stamp));
                return;
            }
            _settingsReload.Clear();
            ShowSettingsError(RedXeResources::LoadEmbeddedStringResourceView(_instance, IDS_SETTINGS_MISSING));
            return;
        case SettingsReloadStatus::Invalid:
        {
            if (minimizedStandard)
            {
                _settingsReload.DeferMinimized(ToSettingsReloadStamp(stamp));
                return;
            }
            _settingsReload.Clear();
            const std::wstring_view detail = _settingsStore.LastDiagnosticText();
            ShowSettingsError(detail.empty() ? RedXeResources::LoadEmbeddedStringResourceView(_instance, IDS_SETTINGS_INVALID) : detail);
            return;
        }
        case SettingsReloadStatus::Loaded: break;
    }

    if (! candidate || ! _settings)
    {
        _settingsReload.Clear();
        OutputDebugStringW(L"Settings reload returned no candidate; the current settings remain active.\n");
        return;
    }

    if (FAILED(PreserveActiveDashboardPage(*_settings, *candidate)))
    {
        if (minimizedStandard)
        {
            _settingsReload.DeferMinimized(ToSettingsReloadStamp(stamp));
            return;
        }
        _settingsReload.Clear();
        ShowSettingsError(RedXeResources::LoadEmbeddedStringResourceView(_instance, IDS_SETTINGS_APPLY_FAILED));
        return;
    }

    // A minimized standard window has a 0x0 client, which cannot size a rebuilt page. A candidate that rebuilds it
    // without switching the window kind (a switch restores the window first) is neither applied nor rejected; the
    // restore reads the file again, deduplicating identical file stamps while minimized.
    if (minimizedStandard && ! ActiveDashboardRuntimeEquals(*candidate, *_settings) &&
        EffectiveDockSettings(candidate->dock, _dockOverrides).edge == DockEdge::None)
    {
        _settingsReload.DeferMinimized(ToSettingsReloadStamp(stamp));
        return;
    }

    _settingsReload.Clear();
    _settingsStore.SuppressDocumentWrites(true);
    const auto resumeWrites   = wil::scope_exit([&]() noexcept { _settingsStore.SuppressDocumentWrites(false); });
    const HRESULT applyResult = ApplySettings(std::move(candidate));
    if (SUCCEEDED(applyResult))
    {
        _settingsStore.MarkApplied(stamp);
        PluginHost::Instance().LogRetiredServiceSettings(*_settings);
        CloseSettingsError();
        OutputDebugStringW(L"RedXe settings were reloaded live.\n");
        return;
    }

    _settingsStore.MarkRejected(stamp);
    ShowSettingsError(RedXeResources::LoadEmbeddedStringResourceView(_instance, IDS_SETTINGS_APPLY_FAILED));
    if (! _rendererReady)
    {
        RecordRuntimeFailure(applyResult, "settings-apply-failed");
        CloseMainWindow();
    }
}

void Application::ReplayDeferredSettingsReload() noexcept
{
    if (! _settingsReload.IsDeferred() || _inSizeMove || ! _window || IsIconic(_window.get()))
    {
        return;
    }
    // Posted, not called: WM_SIZE and WM_EXITSIZEMOVE stay short, and the reload runs from the message loop. A failed
    // post keeps the deferral for the next size or loop end.
    if (PostMessageW(_window.get(), SettingsWatcher::kSettingsChangedMessage, 0, 0))
    {
        _settingsReload.Clear();
    }
}

HWND Application::CreateNoticeWindow(DWORD extendedStyle, const wchar_t* title, const wchar_t* text) noexcept
{
    // A collapsed autohide bar is its peek strip at the screen edge, and every bar is thinner than the notice: a dock
    // anchors on its full bar, which the dialog hold reveals. A minimized window has no rectangle on its monitor.
    RECT anchor{};
    HMONITOR monitor = nullptr;
    if (_dockActive && ! IsRectEmpty(&_dockFullRect))
    {
        anchor  = _dockFullRect;
        monitor = MonitorFromRect(&_dockFullRect, MONITOR_DEFAULTTONEAREST);
    }
    else
    {
        (void)GetWindowRect(_window.get(), &anchor);
        monitor = MonitorFromWindow(_window.get(), MONITOR_DEFAULTTONEAREST);
    }
    MONITORINFO information{};
    information.cbSize = sizeof(information);
    if (! monitor || ! GetMonitorInfoW(monitor, &information))
    {
        (void)SystemParametersInfoW(SPI_GETWORKAREA, 0, &information.rcWork, 0);
    }
    if (IsIconic(_window.get()))
    {
        anchor = information.rcWork;
    }
    const RECT bounds = NoticeWindowRect(anchor, information.rcWork, kNoticeWindowWidth, kNoticeWindowHeight);
    const int width   = bounds.right - bounds.left;
    const int height  = bounds.bottom - bounds.top;
    const HWND notice = CreateWindowExW(extendedStyle,
                                        kSettingsDialogClassName,
                                        title,
                                        WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                                        bounds.left,
                                        bounds.top,
                                        width,
                                        height,
                                        _window.get(),
                                        nullptr,
                                        _instance,
                                        this);
    if (! notice)
    {
        return nullptr;
    }
    // The controls follow the client area, which the caption, the frame, and a work area that cut the window shrink.
    const HWND label           = CreateWindowExW(0,
                                                 L"STATIC",
                                                 text,
                                                 WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_EDITCONTROL,
                                                 0,
                                                 0,
                                                 0,
                                                 0,
                                                 notice,
                                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(kNoticeTextControlId)),
                                                 _instance,
                                                 nullptr);
    const auto acknowledgement = RedXeResources::LoadStringResource(_instance, IDS_BUTTON_OK);
    const HWND button          = CreateWindowExW(
        0, L"BUTTON", acknowledgement.c_str(), WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 0, 0, 0, notice, reinterpret_cast<HMENU>(IDOK), _instance, nullptr);
    LayoutNoticeControls(notice);
    const HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    if (label)
    {
        (void)SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    if (button)
    {
        (void)SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    return notice;
}

void Application::ShowSettingsError(std::wstring_view message) noexcept
{
    try
    {
        if (_settingsErrorDialog && IsWindow(_settingsErrorDialog))
        {
            const HWND text = GetDlgItem(_settingsErrorDialog, kNoticeTextControlId);
            if (text)
                SetWindowTextW(text, std::wstring(message).c_str());
            return;
        }
        const auto title     = RedXeResources::LoadStringResource(_instance, IDS_WINDOW_SETTINGS_ERROR);
        _settingsErrorDialog = CreateNoticeWindow(WS_EX_DLGMODALFRAME, title.c_str(), std::wstring(message).c_str());
        if (! _settingsErrorDialog)
        {
            return;
        }
        EnableWindow(_window.get(), FALSE);
        if (_accessibility)
            _accessibility->ClearViews();
        if (const HWND button = GetDlgItem(_settingsErrorDialog, IDOK))
            SetFocus(button);
    }
    catch (...)
    {
        OutputDebugStringW(L"The settings error dialog could not be created.\n");
    }
}

void Application::CloseSettingsError() noexcept
{
    const HWND dialog    = _settingsErrorDialog;
    _settingsErrorDialog = nullptr;
    if (dialog && IsWindow(dialog))
    {
        DestroyWindow(dialog);
    }
    if (_window && IsWindow(_window.get()))
    {
        EnableWindow(_window.get(), TRUE);
    }
}

bool Application::WaitUntilMessage() noexcept
{
    if (! _windowVisible || _windowMinimized || ! _presentationSession.Available() || ! _displayPoweredOn || ! _rendererReady || _renderer.IsSuspended() ||
        _windowCloaked || DashboardRequiresContinuousFrames() || DockHidden())
    {
        ClearScheduledFrameDeadline();
    }

    const ULONGLONG now = GetTickCount64();
    if (_scheduledFrameDeadlineTick != 0)
    {
        if (now >= _scheduledFrameDeadlineTick)
        {
            _scheduledFrameDeadlineTick = 0;
            _frameInvalidated           = true;
            return true;
        }
    }

    const DWORD timeoutMilliseconds = RuntimeProbeWaitTimeout(now, _scheduledFrameDeadlineTick, _probe.Enabled() ? _probe.Deadline() : 0);
    const DWORD waitResult          = MsgWaitForMultipleObjectsEx(0, nullptr, timeoutMilliseconds, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (waitResult == WAIT_OBJECT_0)
    {
        return true;
    }
    if (waitResult == WAIT_TIMEOUT)
    {
        // A diagnostic wake never requests a frame, including while hidden/minimized/display-off/occluded.
        if (_scheduledFrameDeadlineTick != 0 && GetTickCount64() >= _scheduledFrameDeadlineTick)
        {
            _scheduledFrameDeadlineTick = 0;
            _frameInvalidated           = true;
        }
        return true;
    }

    const DWORD error = waitResult == WAIT_FAILED ? GetLastError() : ERROR_INVALID_DATA;
    _runtimeFailure   = error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    CloseMainWindow();
    return false;
}

bool Application::WaitForFrameLatency() noexcept
{
    const HANDLE waitable = _renderer.FrameLatencyWaitableObject();
    if (! waitable)
    {
        return true;
    }
    const uint64_t generation = _renderer.FrameLatencyGeneration();
    if (_continuousFramePacer.HasFrameLatency(generation))
        return true;
    // Handles are checked before the message queue, so a free buffer always wins over pending input; pending input
    // only defers the frame while the previous one is still being consumed.
    const DWORD timeout    = _probe.Enabled() ? RuntimeProbeWaitTimeout(GetTickCount64(), 0, _probe.Deadline()) : INFINITE;
    const DWORD waitResult = MsgWaitForMultipleObjectsEx(1, &waitable, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (waitResult == WAIT_OBJECT_0)
    {
        _continuousFramePacer.AcceptFrameLatency(generation);
        if (_probe.Enabled())
            ++_bufferReadyWakes;
        return true;
    }
    if (waitResult == WAIT_OBJECT_0 + 1 || waitResult == WAIT_TIMEOUT)
    {
        return false;
    }
    const DWORD error = waitResult == WAIT_FAILED ? GetLastError() : ERROR_INVALID_DATA;
    _runtimeFailure   = error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    CloseMainWindow();
    return false;
}

bool Application::WaitForContinuousFrameDeadline(const HostFrameState& state) noexcept
{
    if (! LimitContinuousFrames(_settings->continuousFrameRate, state))
        return true;
    const auto delay     = _continuousFramePacer.Remaining(ContinuousFramePacer::Clock::now());
    const DWORD timeout  = _probe.Enabled() ? RuntimeProbeWaitTimeout(GetTickCount64(), 0, _probe.Deadline()) : INFINITE;
    bool ready           = false;
    const HRESULT result = _continuousFrameWait.Wait(delay, timeout, ready);
    if (FAILED(result))
    {
        _runtimeFailure = result;
        CloseMainWindow();
        return false;
    }
    if (ready && delay.count() > 0 && _probe.Enabled())
        ++_capDeadlineWakes;
    return ready;
}

void Application::ApplyContinuousFrameRate(ContinuousFrameRate previous) noexcept
{
    if (_settings->continuousFrameRate == previous)
        return;
    ClearScheduledFrameDeadline();
    if (_settings->continuousFrameRate == ContinuousFrameRate::Display)
        _continuousFrameWait.Reset();
    _frameInvalidated = true;
}

uint32_t Application::RuntimeProbeState() const noexcept
{
    return (DashboardRequiresContinuousFrames() ? 1u : 0u) | (_windowVisible ? 2u : 0u) | (_displayPoweredOn ? 4u : 0u) | (_renderer.IsSuspended() ? 8u : 0u) |
           (_windowCloaked ? 16u : 0u) | (DockHidden() ? 32u : 0u) | (PageNavigationInProgress() ? 64u : 0u) |
           (OverlayMotionInProgress() || _dockSlideActive ? 128u : 0u) | (_widgetRaise.IsOverlayActive() ? kRuntimeProbeRaisedState : 0u) |
           (_presentationSession.locked ? kRuntimeProbeLockedState : 0u) | (! _presentationSession.connected ? kRuntimeProbeDisconnectedState : 0u) |
           (_windowMinimized ? kRuntimeProbeMinimizedState : 0u);
}

void Application::TickRuntimeProbe() noexcept
{
    if (! _probe.Enabled() || ! _probe.Due(GetTickCount64()))
        return;
    const auto started = std::chrono::steady_clock::now();
    RuntimeProbeSample sample;
    sample.page              = _settings->dashboard.activePageIndex;
    sample.state             = RuntimeProbeState();
    sample.scheduledDeadline = _scheduledFrameDeadlineTick;
    sample.bufferReadyWakes  = _bufferReadyWakes;
    sample.capDeadlineWakes  = _capDeadlineWakes;
    sample.process           = QueryProcessResources();
    sample.graphics          = _renderer.QueryProbeGraphics();
    auto& host               = PluginHost::Instance();
    sample.avResult          = host.QueryAvProbeStatistics(sample.av);
    _probe.Complete(sample, GetTickCount64());
    sample.sampleMicroseconds =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
    const HRESULT result = host.LogRuntimeProbe(sample);
    if (FAILED(result))
        (void)RedXeHostLog(host.Interface(), RedXeLogLevelWarning, nullptr, nullptr, "probe-failed", "The diagnostic record could not be queued.", result);
}

void Application::CheckDeviceAdapter() noexcept
{
    if (! _rendererReady || ! _window)
    {
        return;
    }
    const HRESULT result = _renderer.EnsureDeviceForWindowMonitor();
    if (result == S_OK)
    {
        ClearScheduledFrameDeadline();
        _frameInvalidated = true;
        return;
    }
    if (FAILED(result))
    {
        RecordRuntimeFailure(result, "adapter-follow-failed");
        OutputDebugStringW(L"Direct3D device could not follow the window to its new adapter.\n");
        PostMessageW(_window.get(), WM_CLOSE, 0, 0);
    }
}

bool Application::DashboardRequiresContinuousFrames() const noexcept
{
    return (_dashboardHost && _dashboardHost->RequiresContinuousFrames()) ||
           (! _pageSwipe.IsWaitingForConstruction() && _transitionDashboardHost && _transitionDashboardHost->RequiresContinuousFrames());
}

bool Application::PageNavigationInProgress() const noexcept
{
    return _pageSwipe.IsInProgress();
}

bool Application::OverlayMotionInProgress() const noexcept
{
    return _widgetRaise.IsSettling();
}

void Application::ResumePageSettleIfNeeded() noexcept
{
    if (_pageSwipe.IsSettleTickActive() || _pageSwipe.IsPointerActive())
    {
        return;
    }
    if (_pageSwipe.CurrentOffset() == 0 && _pageSwipe.TransitionDirection() == 0)
    {
        return;
    }
    const SIZE canvas = DashboardCanvasSize();
    if (! _window || canvas.cx <= 0)
    {
        CancelPageNavigation();
        return;
    }
    const bool commit = _pageSwipe.SettleCommit() && _transitionDashboardHost;
    const LONG target = commit ? -_pageSwipe.TransitionDirection() * canvas.cx : 0;
    BeginPageSettle(target, commit);
}

void Application::RefreshScheduledFrameDeadline() noexcept
{
    // The current frame consumed its continuous deadline; avoid canceling an already-completed one-shot every frame.
    _scheduledFrameDeadlineTick = 0;
    if (! _windowVisible || _windowMinimized || ! _presentationSession.Available() || ! _displayPoweredOn || ! _rendererReady || _renderer.IsSuspended() ||
        _windowCloaked || DashboardRequiresContinuousFrames() || _pageSwipe.RequiresContinuousFrames() || OverlayMotionInProgress() || _dockSlideActive ||
        DockHidden())
    {
        return;
    }

    uint32_t earliest  = 0;
    uint32_t candidate = 0;
    if (_dashboardHost && _dashboardHost->GetNextFrameDelayMilliseconds(&candidate) == S_OK)
    {
        earliest = candidate;
    }
    if (! _pageSwipe.IsWaitingForConstruction() && _transitionDashboardHost && _transitionDashboardHost->GetNextFrameDelayMilliseconds(&candidate) == S_OK &&
        (earliest == 0 || candidate < earliest))
    {
        earliest = candidate;
    }
    if (earliest != 0)
    {
        _scheduledFrameDeadlineTick = GetTickCount64() + earliest;
    }
    if (_pageSwipe.IsWaitingForConstruction() && (_scheduledFrameDeadlineTick == 0 || _pageSwipe.ConstructionDeadlineTick() < _scheduledFrameDeadlineTick))
    {
        _scheduledFrameDeadlineTick = _pageSwipe.ConstructionDeadlineTick();
    }
}

void Application::ClearScheduledFrameDeadline() noexcept
{
    _scheduledFrameDeadlineTick = 0;
    _continuousFramePacer.Reset();
    _continuousFrameWait.Cancel();
}

HRESULT Application::UpdateDashboardVisibility() noexcept
{
    RefreshPageEdgeAffordances();
    // Before the dashboard runtime exists there is nothing to show or hide. A dock reaches here early: the app-bar
    // registration blocks in a cross-thread SendMessage, during which the display-power notification is delivered.
    if (! _dashboardHost || ! _rendererReady)
    {
        return S_OK;
    }

    const bool visible = _windowVisible && ! _windowMinimized && _presentationSession.Available() && _displayPoweredOn && ! _renderer.IsSuspended() &&
                         ! _windowCloaked && ! DockHidden();
    if (! visible && _accessibility)
        _accessibility->ClearViews();
    if (! visible)
        ClearKeyboardFocus();
    if (! visible)
        CancelInteractivePointer();
    HRESULT result = _dashboardHost->SetWidgetsVisible(visible);
    if (SUCCEEDED(result) && _transitionDashboardHost)
    {
        result = _transitionDashboardHost->SetWidgetsVisible(visible);
    }
    PublishHostState();
    return result;
}

void Application::CloseMainWindow(ULONGLONG deadlineTick) noexcept
{
    // The icon goes with the window it commands; a crash skips this and the shell drops the icon on the next hover.
    _trayIconAllowed = false;
    _trayIcon.Hide();
    _xeneonIsolationAllowed = false;
    _xeneonIsolated         = false;
    if (_accessibility)
        _accessibility->Disconnect();
    _accessibility.reset();
    ClearKeyboardFocus();
    _textServices.reset();
    PluginHost::Instance().SetUiInvalidateTarget(nullptr);
    HostActions::SetHostWindow(nullptr, nullptr);
    if (_dropRegistered && _window)
    {
        (void)RevokeDragDrop(_window.get());
        _dropRegistered = false;
    }
    _pageEdgeMouseTracking = false;
    DestroyPageEdgeAffordances();
    StopDockInteraction();
    // No longer a dock before the bar unregisters, as in a kind switch: the work-area broadcast its ABM_REMOVE causes,
    // dispatched by a later teardown step, must not place and register the closing bar again.
    _dockActive = false;
    UnregisterDockAppBar();
    _settingsWatcher.Stop();
    DismissWidgetRaise(false);
    CancelPageNavigation();
    _renderer.Shutdown();
    _rendererReady = false;
    if (_transitionDashboardHost)
    {
        _transitionDashboardHost->Shutdown();
    }
    if (_dashboardHost)
    {
        _dashboardHost->Shutdown();
    }
    // Widgets are gone; services stop now so their device lanes drain before the process runtime tears down. A session
    // end's lanes share what is left of its deadline, less the log flush's reserve.
    PluginHost::Instance().StopServices(
        deadlineTick == 0
            ? INFINITE
            : PluginHost::TeardownStageMilliseconds(GetTickCount64(), deadlineTick, kSessionEndLogFlushMilliseconds, kSessionEndMaximumMilliseconds));
    PluginHost::Instance().SetHostActionHandler(nullptr, nullptr, nullptr);
    PluginHost::Instance().SetSettingsPersistHandler(nullptr, nullptr);
    _window.reset();
}

// Sign-out, restart, shutdown, or a Restart Manager close: Windows may end the process as soon as WM_ENDSESSION
// returns, without WM_CLOSE and without wWinMain returning, so the close path runs here. It collects widget settings,
// makes the last release of held input while the log still records a refusal, stops the services (Logicon's lane
// restores its devices before it returns), and removes the tray icon and app bar, which still matters to an Explorer
// that keeps running. Queued launches are then dropped as runtime shutdown drops them, so none starts while the session
// ends, and the lines logged until then (launch-stop-timeout and held-release-abandoned included) are written out.
// One deadline taken on arrival bounds all of it: every blocking stage waits only for what is left of it, so slow
// widget collection or shell calls shorten the waits after them instead of pushing the return past the bound.
void Application::OnEndSession(LPARAM reason) noexcept
{
    const ULONGLONG deadline = GetTickCount64() + kSessionEndMaximumMilliseconds;
    const char* message      = (reason & ENDSESSION_CLOSEAPP) != 0 ? "Windows asked RedXe to close; RedXe closes now."
                               : (reason & ENDSESSION_LOGOFF) != 0 ? "The user is signing out; RedXe closes now."
                                                                   : "Windows is shutting down or restarting; RedXe closes now.";
    (void)RedXeHostLog(PluginHost::Instance().Interface(), RedXeLogLevelInfo, nullptr, nullptr, "session-ending", message);
    CloseMainWindow(deadline);
    PluginHost::Instance().StopLaunches(
        PluginHost::TeardownStageMilliseconds(GetTickCount64(), deadline, kSessionEndLogFlushMilliseconds, LaunchWorker::kStopMilliseconds));
    PluginHost::Instance().StopConstruction(
        PluginHost::TeardownStageMilliseconds(GetTickCount64(), deadline, kSessionEndLogFlushMilliseconds, ConstructionWorkQueue::StopMilliseconds));
    if (FAILED(PluginHost::Instance().FlushLog(PluginHost::TeardownStageMilliseconds(GetTickCount64(), deadline, 0, kSessionEndMaximumMilliseconds))))
    {
        OutputDebugStringW(L"RedXe: the log writer did not drain at session end; its last lines may be lost.\n");
    }
}

LRESULT CALLBACK Application::WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
    Application* application = reinterpret_cast<Application*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        application        = static_cast<Application*>(create->lpCreateParams);
        application->_window.reset(window);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(application));
    }

    if (application)
    {
        return application->HandleMessage(window, message, wParam, lParam);
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK Application::SettingsDialogProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
    Application* application = reinterpret_cast<Application*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        application        = static_cast<Application*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(application));
    }
    if (application && (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDOK)))
    {
        if (window == application->_actionNoticeDialog)
        {
            application->_actionNoticeDialog = nullptr;
            (void)DestroyWindow(window);
        }
        else
        {
            application->CloseSettingsError();
        }
        return 0;
    }
    if (application && message == WM_NCDESTROY && window == application->_actionNoticeDialog)
    {
        application->_actionNoticeDialog = nullptr;
    }
    if (message == WM_SIZE || message == WM_DPICHANGED)
    {
        // A monitor of another DPI rescales the caption and frame, and with them the client the controls fill.
        const LRESULT result = DefWindowProcW(window, message, wParam, lParam);
        LayoutNoticeControls(window);
        return result;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT Application::HandleMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept
{
    if (PageEdgeGeometryMayChange(message))
    {
        _reachableClientCacheValid = false;
    }
    if (PointerMessageCancelsGesture(message, wParam))
    {
        const UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
        if (_interactivePointer.HasWidget() && pointerId == _interactivePointer.pointerId)
            CancelInteractivePointer();
        if (_pageSwipe.ContainsTouch(pointerId))
            CancelPageNavigation();
        if (_dockPointerPress.phase != DockPressPhase::Idle && _dockPointerPress.pointerId == pointerId)
            _dockPointerPress = DockPress{};
        return 0;
    }
    const auto refreshAccessibility = wil::scope_exit([&]() noexcept
    {
        if (message == WM_SIZE || message == WM_DPICHANGED || message == WM_SHOWWINDOW || message == WM_POWERBROADCAST || message == WM_MOVE ||
            message == WM_SETFOCUS || message == WM_KILLFOCUS)
            RefreshAccessibility();
    });
    if (_accessibility && _accessibility->IsMessage(message, wParam))
    {
        HandleAccessibilityRequests();
        return 0;
    }
    if (_textServices)
    {
        bool handled = false;
        (void)_textServices->HandleMessage(message, wParam, lParam, handled);
        if (handled)
        {
            RefreshTextServices();
            return 0;
        }
    }
    if (_taskbarCreatedMessage != 0 && message == _taskbarCreatedMessage)
    {
        OnTaskbarCreated();
        return 0;
    }
    switch (message)
    {
        case WM_GETOBJECT:
            if (static_cast<LONG>(lParam) == UiaRootObjectId)
            {
                if (! _accessibility && FAILED(AccessibilityHost::Create(window, _accessibility)))
                    break;
                RefreshAccessibility();
                return UiaReturnRawElementProvider(window, wParam, lParam, _accessibility->Provider());
            }
            break;
        case WM_SIZE:
        {
            const LRESULT sizeResult = OnSize(window, LOWORD(lParam), HIWORD(lParam), wParam == SIZE_MINIMIZED);
            if (wParam != SIZE_MINIMIZED)
            {
                ReplayDeferredSettingsReload();
            }
            return sizeResult;
        }
        case WM_DPICHANGED:
        {
            const LRESULT dpiResult = OnDpiChanged(window, LOWORD(wParam), reinterpret_cast<const RECT*>(lParam));
            CheckDeviceAdapter();
            return dpiResult;
        }
        case WM_ENTERSIZEMOVE: _inSizeMove = true; break;
        case WM_EXITSIZEMOVE:
            _inSizeMove = false;
            CheckDeviceAdapter();
            ReplayDeferredSettingsReload();
            break;
        case WM_DISPLAYCHANGE:
            // Topology change: a XENEON may have come or gone, which the `secondary` selector of the dock and of the
            // actions skips, and a dock's selected monitor may have too; re-resolve the selector and re-place.
            (void)FindXeneonDisplay(_xeneonBounds, _xeneonFound);
            HostActions::SetXeneonDisplay(_xeneonBounds, _xeneonFound);
            ApplyXeneonIsolationSettings();
            if (_dockActive)
            {
                // A topology change can move what the shell reserved for the bar: reserve again even where nothing on
                // RedXe's side moved.
                _dockAppBarStale = true;
                (void)PlaceDock(true);
            }
            CheckDeviceAdapter();
            break;
        case WM_SETTINGCHANGE:
            if (_pluginManager)
                _pluginManager->RefreshUserSettings();
            if (_transitionPluginManager)
                _transitionPluginManager->RefreshUserSettings();
            if (_dockActive && wParam == SPI_SETWORKAREA && ! DockReservesWorkArea())
            {
                // Another bar or the taskbar changed the work area an overlay dock hugs. A reserving bar or autohide strip
                // hears about it through ABN_POSCHANGED instead; its own reservation changes the work area too.
                (void)PlaceDock(true);
            }
            break;
        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0U) == kEditSettingsMenuCommand && (GetWindowLongPtrW(window, GWL_STYLE) & WS_SYSMENU) != 0)
            {
                (void)PostMessageW(window, TrayIcon::kCommandMessage, static_cast<WPARAM>(TrayCommand::EditSettings), 0);
                return 0;
            }
            break;
        case TrayIcon::kCommandMessage: OnTrayCommand(static_cast<TrayCommand>(wParam)); return 0;
        case TrayIcon::kAddResultMessage:
            // Posted by the owner when an add outside Show ended. The icon's state now counts, not the posted outcome: a
            // settings apply that ran in between may have added the icon, and an icon hidden since then (trayIcon turned
            // off, or the window closing) has nothing left to record.
            if (const std::optional<HRESULT> outcome = TrayIconOutcomeOnArrival(_trayIcon.Shown(), _trayIcon.Added()))
            {
                RecordTrayIconResult(*outcome);
            }
            return 0;
        case kDockAppBarMessage:
            if (_dockActive)
            {
                if (wParam == ABN_POSCHANGED || wParam == ABN_STATECHANGE)
                {
                    // Another bar or the taskbar moved: query and set the reservation again, as the shell asks.
                    _dockAppBarStale = true;
                    (void)PlaceDock(true);
                }
                else if (wParam == ABN_FULLSCREENAPP)
                {
                    _dockFullscreenAppActive = lParam != 0;
                    ApplyDockZOrder();
                }
            }
            return 0;
        case WM_ACTIVATE:
            _windowActive = LOWORD(wParam) != WA_INACTIVE;
            if (_dockAppBar.registered)
            {
                APPBARDATA data{};
                data.cbSize = sizeof(data);
                data.hWnd   = window;
                (void)SHAppBarMessage(ABM_ACTIVATE, &data);
            }
            EvaluateDockHolds();
            break;
        case WM_WINDOWPOSCHANGED:
            // A placement, a reveal, a hide, a slide step, and a drag preview move the window under
            // _dockResizingDepth: the placement reports its move itself, and the others send nothing to the shell.
            if (_dockAppBar.registered && _dockResizingDepth == 0)
            {
                APPBARDATA data{};
                data.cbSize = sizeof(data);
                data.hWnd   = window;
                (void)SHAppBarMessage(ABM_WINDOWPOSCHANGED, &data);
            }
            break;
        case WM_TIMER:
            if (wParam == HostActions::kHeldInputTimerId)
            {
                HostActions::OnHeldTimer();
                return 0;
            }
            if (wParam == HostActions::kSequenceTimerId)
            {
                HostActions::OnSequenceTimer(window);
                return 0;
            }
            if (wParam == kDockDashboardResizeTimerId)
            {
                (void)KillTimer(window, kDockDashboardResizeTimerId);
                FlushDockDashboardResize();
                return 0;
            }
            if (wParam == kDockTimerId)
            {
                KillDockTimer();
                OnDockEvent(_dockReveal == DockRevealState::RevealPending ? DockRevealEvent::DwellElapsed : DockRevealEvent::HideElapsed);
                return 0;
            }
            break;
        case WM_SHOWWINDOW:
            _windowVisible = wParam != FALSE;
            ClearScheduledFrameDeadline();
            if (_windowVisible)
            {
                _frameInvalidated = true;
            }
            if (_windowVisible && ! _xeneonChromeTransition)
            {
                ApplyXeneonIsolationSettings();
                // WM_SHOWWINDOW can arrive before Windows commits WS_VISIBLE.
                _windowVisible = true;
            }
            if (const HRESULT result = UpdateDashboardVisibility(); FAILED(result))
            {
                RecordRuntimeFailure(result, "visibility-failed");
                PostMessageW(window, WM_CLOSE, 0, 0);
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wParam == PBT_POWERSETTINGCHANGE && lParam != 0)
            {
                const auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lParam);
                if (IsEqualGUID(setting->PowerSetting, GUID_SESSION_DISPLAY_STATUS) && setting->DataLength >= sizeof(DWORD))
                {
                    const bool wasDisplayPoweredOn = _displayPoweredOn;
                    DWORD displayState             = PowerMonitorOn;
                    std::memcpy(&displayState, setting->Data, sizeof(displayState));
                    _displayPoweredOn = displayState != PowerMonitorOff;
                    ClearScheduledFrameDeadline();
                    if (! wasDisplayPoweredOn && _displayPoweredOn)
                    {
                        _frameInvalidated = true;
                    }
                    if (const HRESULT result = UpdateDashboardVisibility(); FAILED(result))
                    {
                        RecordRuntimeFailure(result, "visibility-failed");
                        PostMessageW(window, WM_CLOSE, 0, 0);
                    }
                }
            }
            return TRUE;
        case WM_TIMECHANGE:
            if (_pluginManager)
                _pluginManager->RefreshUserSettings();
            if (_transitionPluginManager)
                _transitionPluginManager->RefreshUserSettings();
            ClearScheduledFrameDeadline();
            _frameInvalidated = true;
            return 0;
        case WM_WTSSESSION_CHANGE:
        {
            if (static_cast<DWORD>(lParam) != _sessionId)
                return 0;
            const bool available = _presentationSession.Available();
            switch (wParam)
            {
                case WTS_CONSOLE_CONNECT:
                case WTS_REMOTE_CONNECT: _presentationSession.connected = true; break;
                case WTS_CONSOLE_DISCONNECT:
                case WTS_REMOTE_DISCONNECT: _presentationSession.connected = false; break;
                case WTS_SESSION_LOCK: _presentationSession.locked = true; break;
                case WTS_SESSION_UNLOCK: _presentationSession.locked = false; break;
                default: return 0;
            }
            if (available != _presentationSession.Available())
            {
                ClearScheduledFrameDeadline();
                if (! available)
                    _frameInvalidated = true;
                if (const HRESULT result = UpdateDashboardVisibility(); FAILED(result))
                {
                    RecordRuntimeFailure(result, "session-visibility-failed");
                    PostMessageW(window, WM_CLOSE, 0, 0);
                }
            }
            return 0;
        }
        case kWindowCloakChangedMessage:
        {
            const bool cloaked = ReadWindowCloaked(window);
            if (_windowCloaked != cloaked)
            {
                _windowCloaked = cloaked;
                ClearScheduledFrameDeadline();
                if (! cloaked)
                {
                    _frameInvalidated = true;
                }
                if (const HRESULT result = UpdateDashboardVisibility(); FAILED(result))
                {
                    RecordRuntimeFailure(result, "visibility-failed");
                    PostMessageW(window, WM_CLOSE, 0, 0);
                }
            }
            return 0;
        }
        case kScreenshotCompleteMessage:
            if (_screenshotWorker.joinable())
            {
                _screenshotWorker.join();
                _screenshot.result = _screenshotWorkerResult;
                if (_screenshot.IsActive())
                {
                    _screenshot.phase = ScreenshotPhase::Completed;
                }
            }
            return 0;
        case PluginHost::kDataSnapshotInvalidateMessage:
            PluginHost::Instance().AcknowledgeUiInvalidate();
            _frameInvalidated = true;
            return 0;
        case PluginHost::kHostActionMessage: PluginHost::Instance().DrainHostActions(); return 0;
        case PluginHost::kServiceLaneMessage:
            // A device lane that overran its stop has returned: the apply reaps its slot and starts the service again
            // when the document still configures it.
            if (_settings)
            {
                (void)PluginHost::Instance().ApplyServiceSettings(*_settings);
                PublishHostState();
            }
            return 0;
        case SettingsWatcher::kSettingsChangedMessage: OnSettingsChanged(); return 0;
        case WM_MOUSEACTIVATE: return MA_ACTIVATE;
        case WM_POINTERACTIVATE: return MA_ACTIVATE;
        case WM_POINTERDOWN:
        {
            const UINT32 pointerId     = GET_POINTERID_WPARAM(wParam);
            const DockInputRoute route = DockRouteInput(DockInput::Press, DockHiddenOrHiding(), _dockSlideActive);
            // A contact on a bar still sliding in completes the slide first, so the tiles are where they will stay, and
            // keeps the settle's shift so it reaches the tile that was under it on screen (TryPointerClientPosition).
            BeginDockPress(_dockPointerPress, pointerId, route);
            if (route == DockInputRoute::RevealOnly)
            {
                // A touch or pen contact on the peek strip, or on a bar sliding out, reveals at once; the contact itself,
                // up to its release, goes nowhere because no tile was on screen under it.
                OnDockEvent(DockRevealEvent::TouchOnStrip);
                return 0;
            }
            OnPointerDown(window, wParam, lParam);
            return 0;
        }
        case WM_POINTERUPDATE:
            if (_dockPointerPress.phase == DockPressPhase::RevealOnly && _dockPointerPress.pointerId == GET_POINTERID_WPARAM(wParam))
            {
                return 0;
            }
            OnPointerUpdate(window, wParam, lParam);
            return _pageSwipe.IsPanning() ? 1 : 0;
        case WM_POINTERUP:
        {
            const UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
            const bool recorded    = _dockPointerPress.phase != DockPressPhase::Idle && _dockPointerPress.pointerId == pointerId;
            if (! recorded || _dockPointerPress.phase != DockPressPhase::RevealOnly)
            {
                OnPointerUp(window, wParam, lParam);
            }
            if (recorded)
            {
                _dockPointerPress = DockPress{};
            }
            return 0;
        }
        case WM_LBUTTONDOWN:
        {
            const DockInputRoute route = DockRouteInput(DockInput::Press, DockHiddenOrHiding(), _dockSlideActive);
            POINT position{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            // A click on a bar still sliding in completes the slide first and is routed with the settle's shift to what
            // was under it on screen. lParam is client space before the settle, which moves a bottom or right bar's
            // client origin, so the point crosses the settle in screen space.
            const bool throughScreen = route == DockInputRoute::SettleShifted && ClientToScreen(window, &position) != FALSE;
            BeginDockPress(_dockMousePress, 0, route);
            if (route == DockInputRoute::RevealOnly)
            {
                // A click on the strip, or on a bar sliding out, is as deliberate as a touch: reveal without waiting for
                // the dwell. The click itself, up to its release, goes nowhere.
                OnDockEvent(DockRevealEvent::TouchOnStrip);
                return 0;
            }
            if (throughScreen)
            {
                (void)ScreenToClient(window, &position);
            }
            position = DockPressPoint(_dockMousePress, 0, position);
            if (! IsPointerSynthesizedMouseMessage() && PointInDockResizeBand(position))
            {
                BeginDockResize(window);
                return 0;
            }
            OnMouseButtonDown(window, position);
            return 0;
        }
        case WM_LBUTTONUP:
        {
            const DockPress press = std::exchange(_dockMousePress, DockPress{});
            if (_dockResizeDrag)
            {
                UpdateDockResize();
                EndDockResize();
                return 0;
            }
            if (DockHiddenOrHiding() || press.phase == DockPressPhase::RevealOnly)
            {
                return 0;
            }
            OnMouseButtonUp(window, DockPressPoint(press, 0, POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}));
            return 0;
        }
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
            if (DockRouteInput(DockInput::Wheel, DockHiddenOrHiding(), _dockSlideActive) == DockInputRoute::Drop)
            {
                // The strip and a bar sliding out show no dashboard: a wheel there neither snaps the bar shut nor scrolls
                // or pages a widget nobody can see, and no partial detent or widget latch survives it.
                _wheel.Reset();
                return 0;
            }
            // On a bar sliding in the wheel reaches the tile under it as this frame shows it, without settling; a page
            // detent settles the slide itself (NavigateToAdjacentPage).
            OnMouseWheel(window, wParam, lParam, message == WM_MOUSEWHEEL ? WheelAxis::Vertical : WheelAxis::Horizontal);
            return 0;
        case WM_MOUSEMOVE:
            // The top-level window owns edge-band hover: a band is created only while the pointer is inside its zone.
            if (! IsPointerSynthesizedMouseMessage())
            {
                if ((wParam & MK_LBUTTON) == 0)
                {
                    // The button is up, so a recorded press has ended even when its release went to another window.
                    _dockMousePress = DockPress{};
                }
                if (_dockResizeDrag)
                {
                    UpdateDockResize();
                    return 0;
                }
                if (! _pageEdgeMouseTracking)
                {
                    TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window, 0};
                    _pageEdgeMouseTracking = TrackMouseEvent(&track) != FALSE;
                }
                if (! _dockPointerInside)
                {
                    _dockPointerInside = true;
                    if (DockHiddenOrHiding())
                    {
                        // The strip is the window itself, and so is a bar sliding out: a real mouse move over it starts
                        // the reveal dwell.
                        OnDockEvent(DockRevealEvent::PointerEnteredStrip);
                        return 0;
                    }
                    EvaluateDockHolds();
                }
                if (DockHiddenOrHiding())
                    return 0;
                (void)ForwardInteractivePointer(DockPressPoint(_dockMousePress, 0, POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}),
                                                1,
                                                RedXePointerKindMouse,
                                                RedXePointerPhaseMove,
                                                nullptr);
                if (_interactivePointer.IsCaptured())
                    return 0;
                UpdatePageEdgeHover();
                SetRaiseCloseHovered(_widgetRaise.IsRaisedForInputAndState() &&
                                     PointInRectInclusive(_widgetRaise.Layout().close, POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}));
            }
            return 0;
        case kPageEdgeHoverMessage: UpdatePageEdgeHover(); return 0;
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT)
            {
                POINT cursor{};
                if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor))
                {
                    if (_dockResizeDrag || PointInDockResizeBand(cursor))
                    {
                        SetCursor(LoadCursorW(nullptr, DockEdgeIsHorizontal(_dock.edge) ? IDC_SIZENS : IDC_SIZEWE));
                        return TRUE;
                    }
                    if (_widgetRaise.IsRaisedForInputAndState() && PointInRectInclusive(_widgetRaise.Layout().close, cursor))
                    {
                        SetCursor(LoadCursorW(nullptr, IDC_HAND));
                        return TRUE;
                    }
                    const PageEdgeState state = CurrentPageEdgeState();
                    const RECT reachable      = ReachableClientRect();
                    const UINT dpi            = GetDpiForWindow(window);
                    for (size_t index = 0; index < _pageEdgeBands.size(); ++index)
                    {
                        const int direction = index == 0 ? kPageEdgeDirectionPrevious : kPageEdgeDirectionNext;
                        const RECT band     = PageEdgeBandRectIn(reachable, direction, dpi);
                        if (PageEdgeClickNavigates(state, direction, band, cursor))
                        {
                            SetCursor(LoadCursorW(nullptr, IDC_HAND));
                            return TRUE;
                        }
                    }
                }
            }
            break;
        case WM_MOUSELEAVE:
            _pageEdgeMouseTracking = false;
            // Entering a native container is also a leave for the parent, so re-test the cursor instead of hiding
            // unconditionally.
            UpdatePageEdgeHover();
            SetRaiseCloseHovered(false);
            if (_dockActive)
            {
                POINT cursor{};
                RECT bounds{};
                const bool stillInside = GetCursorPos(&cursor) && GetWindowRect(window, &bounds) && PtInRect(&bounds, cursor) &&
                                         WindowFromPoint(cursor) != nullptr && (WindowFromPoint(cursor) == window || IsChild(window, WindowFromPoint(cursor)));
                if (! stillInside && _dockPointerInside)
                {
                    _dockPointerInside = false;
                    if (_dockReveal == DockRevealState::RevealPending)
                        OnDockEvent(DockRevealEvent::PointerLeft);
                    else
                        EvaluateDockHolds();
                }
            }
            else
            {
                _dockPointerInside = false;
            }
            return 0;
        case WM_CANCELMODE: CancelPageNavigation(); [[fallthrough]];
        case WM_KILLFOCUS:
            CancelInteractivePointer();
            ClearKeyboardFocus();
            break;
        case WM_CAPTURECHANGED:
            if (_dockResizeDrag && reinterpret_cast<HWND>(lParam) != window)
            {
                // Capture taken away mid-drag (Alt+Tab, a modal): keep the size reached so far and commit it.
                EndDockResize();
            }
            if (_interactivePointer.IsCaptured() && _interactivePointer.kind == RedXePointerKindMouse && reinterpret_cast<HWND>(lParam) != window)
                CancelInteractivePointer();
            break;
        case WM_GETMINMAXINFO:
        {
            auto* minimums = reinterpret_cast<MINMAXINFO*>(lParam);
            if (_dockActive)
            {
                if (_dockFullRect.right > _dockFullRect.left && _dockMonitorRect.right > _dockMonitorRect.left)
                {
                    DockMinMaxInfo(_dockMonitorRect, _dock.edge, DockPeekPixels(), _dock.mode == DockMode::Autohide, _dockFullRect, *minimums);
                }
                else
                {
                    // Before the first placement: no minimum, so the creation and placement rectangles are honoured.
                    minimums->ptMinTrackSize = POINT{1, 1};
                }
                return 0;
            }
            minimums->ptMinTrackSize = POINT{480, 320};
            const UINT dpi           = GetDpiForWindow(window);
            SIZE defaultWindowSize{};
            const DWORD windowStyle   = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
            const DWORD extendedStyle = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE));
            if (SUCCEEDED(CalculateWindowSizeForDpi(windowStyle, extendedStyle, dpi, defaultWindowSize)))
            {
                minimums->ptMaxTrackSize.x = std::max(minimums->ptMaxTrackSize.x, defaultWindowSize.cx);
                minimums->ptMaxTrackSize.y = std::max(minimums->ptMaxTrackSize.y, defaultWindowSize.cy);
            }
            return 0;
        }
        case WM_MOVE:
            if (_textClient)
                RefreshTextServices(true);
            CheckDeviceAdapter();
            break;
        case WM_KEYDOWN:
            if (ForwardWidgetKey(static_cast<uint32_t>(wParam), true))
                return 0;
            if (wParam == VK_ESCAPE)
            {
                if (_widgetRaise.CanDismiss(true))
                {
                    DismissWidgetRaise(true);
                    return 0;
                }
                CloseMainWindow();
                return 0;
            }
            break;
        case WM_KEYUP:
            if (ForwardWidgetKey(static_cast<uint32_t>(wParam), false))
                return 0;
            break;
        case WM_CHAR:
            if (ForwardWidgetCharacter(static_cast<uint32_t>(wParam)))
                return 0;
            break;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
            _frameInvalidated = true;
            ValidateRect(window, nullptr);
            return 0;
        case WM_CREATE:
            // Before CreateDockWindow's first placement and its ABM_NEW (RegisterWindowClass registered the message).
            _taskbarCreatedAdmitted =
                _taskbarCreatedMessage != 0 && ChangeWindowMessageFilterEx(window, _taskbarCreatedMessage, MSGFLT_ALLOW, nullptr) != FALSE;
            break;
        case WM_CLOSE: CloseMainWindow(); return 0;
        case WM_QUERYENDSESSION:
            // RedXe never vetoes sign-out, restart, or shutdown; it closes on WM_ENDSESSION.
            return TRUE;
        case WM_ENDSESSION:
            if (wParam != FALSE)
            {
                OnEndSession(lParam);
            }
            return 0;
        case WM_DESTROY:
            RemovePropW(window, kWindowCloakHookProperty);
            _windowCloakNotification.reset();
            _displayPowerNotification.reset();
            _sessionNotification.reset();
            PostQuitMessage(0);
            return 0;
        case WM_NCDESTROY:
        {
            if (_window.get() == window)
            {
                (void)_window.release();
            }
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return DefWindowProcW(window, message, wParam, lParam);
        }
        default: break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT Application::OnSize(HWND window, UINT width, UINT height, bool minimized) noexcept
{
    _reachableClientCacheValid = false;
    const bool wasMinimized    = std::exchange(_windowMinimized, minimized);
    if (! _xeneonChromeTransition && wasMinimized && ! minimized)
    {
        ApplyXeneonIsolationSettings();
        RECT client{};
        if (GetClientRect(window, &client))
        {
            width  = static_cast<UINT>(client.right - client.left);
            height = static_cast<UINT>(client.bottom - client.top);
        }
    }
    if (_dockActive)
    {
        // PlaceDock owns the dock's dashboard size: a reveal or hide changes only the window, and every other
        // size change (DPI, monitor, thickness, edge) is applied through ResizeDockDashboard with the full bar.
        if (_rendererReady && wasMinimized != minimized)
        {
            ClearScheduledFrameDeadline();
            HRESULT result = minimized ? _renderer.Resize(0, 0) : ResizeDockDashboard();
            if (minimized && SUCCEEDED(result))
                result = UpdateDashboardVisibility();
            if (FAILED(result))
            {
                RecordRuntimeFailure(result, "dock-resize-failed");
                PostMessageW(window, WM_CLOSE, 0, 0);
            }
        }
        else
            RefreshPageEdgeAffordances();
        return 0;
    }
    ClearKeyboardFocus();
    CancelInteractivePointer();
    const auto refreshEdges = wil::scope_exit([this]() noexcept { RefreshPageEdgeAffordances(); });
    if (! _rendererReady)
    {
        return 0;
    }
    DismissWidgetRaise(false);
    if (_pageSwipe.IsInProgress())
    {
        CancelPageNavigation();
    }

    ClearScheduledFrameDeadline();

    if (minimized)
        width = height = 0;
    const UINT dpi = GetDpiForWindow(window);
    HRESULT result = dpi != 0 && _dashboardHost ? _dashboardHost->Resize(width, height, dpi) : HRESULT_FROM_WIN32(GetLastError());
    if (SUCCEEDED(result))
    {
        result = _renderer.Resize(width, height);
    }
    if (SUCCEEDED(result))
    {
        result = UpdateDashboardVisibility();
    }
    if (SUCCEEDED(result) && width != 0 && height != 0)
    {
        _frameInvalidated = true;
    }
    if (FAILED(result))
    {
        RecordRuntimeFailure(result, "resize-failed");
        PostMessageW(window, WM_CLOSE, 0, 0);
    }
    return 0;
}

LRESULT Application::OnDpiChanged(HWND window, UINT dpi, const RECT* suggestedBounds) noexcept
{
    _reachableClientCacheValid = false;
    ClearKeyboardFocus();
    CancelInteractivePointer();
    const auto refreshEdges = wil::scope_exit([this]() noexcept { RefreshPageEdgeAffordances(); });
    if (! suggestedBounds)
    {
        return 0;
    }

    DismissWidgetRaise(false);
    if (_rendererReady)
    {
        const HRESULT result = _renderer.SetDpi(dpi);
        if (FAILED(result))
        {
            RecordRuntimeFailure(result, "dpi-change-failed");
            PostMessageW(window, WM_CLOSE, 0, 0);
            return 0;
        }
        _frameInvalidated = true;
    }
    if (_dockActive)
    {
        // The suggested rectangle is the scaled window; the dock re-places itself from the monitor DPI instead.
        (void)PlaceDock(true);
        return 0;
    }

    int width               = suggestedBounds->right - suggestedBounds->left;
    int height              = suggestedBounds->bottom - suggestedBounds->top;
    const DWORD windowStyle = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
    if ((windowStyle & WS_CAPTION) != 0)
    {
        const DWORD extendedStyle = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE));
        SIZE windowSize{};
        if (SUCCEEDED(CalculateWindowSizeForDpi(windowStyle, extendedStyle, dpi, windowSize)))
        {
            width  = windowSize.cx;
            height = windowSize.cy;
        }
    }

    SetWindowPos(window, nullptr, suggestedBounds->left, suggestedBounds->top, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
    return 0;
}

HRESULT Application::HandleOleDragOver(POINT client, DWORD* effect) noexcept
{
    if (! effect)
    {
        return E_POINTER;
    }
    *effect      = DROPEFFECT_NONE;
    size_t index = SIZE_MAX;
    float localX = 0.0f;
    float localY = 0.0f;
    if (! HitInteractiveLocal(client, index, localX, localY))
    {
        HandleOleDragLeave();
        return S_OK;
    }
    IRedXeInteractiveWidget* widget = _dashboardHost->InteractiveWidgetAt(index);
    if (! widget)
    {
        HandleOleDragLeave();
        return S_OK;
    }
    if (_dragWidgetIndex != SIZE_MAX && _dragWidgetIndex != index)
    {
        IRedXeInteractiveWidget* previous = _dashboardHost->InteractiveWidgetAt(_dragWidgetIndex);
        if (previous)
        {
            (void)previous->OnDragLeave();
        }
    }
    _dragWidgetIndex = index;
    if (widget->OnDragOver(localX, localY) == S_OK)
    {
        *effect = DROPEFFECT_COPY;
    }
    return S_OK;
}

void Application::HandleOleDragLeave() noexcept
{
    if (_dragWidgetIndex == SIZE_MAX || ! _dashboardHost)
    {
        _dragWidgetIndex = SIZE_MAX;
        return;
    }
    IRedXeInteractiveWidget* widget = _dashboardHost->InteractiveWidgetAt(_dragWidgetIndex);
    _dragWidgetIndex                = SIZE_MAX;
    if (widget)
    {
        (void)widget->OnDragLeave();
    }
}

HRESULT Application::HandleOleDrop(POINT client, const wchar_t* const* targets, uint32_t count, DWORD* effect) noexcept
{
    if (! effect)
    {
        return E_POINTER;
    }
    *effect                         = DROPEFFECT_NONE;
    size_t index                    = SIZE_MAX;
    float localX                    = 0.0f;
    float localY                    = 0.0f;
    IRedXeInteractiveWidget* widget = nullptr;
    if (HitInteractiveLocal(client, index, localX, localY) && _dashboardHost)
    {
        widget = _dashboardHost->InteractiveWidgetAt(index);
    }
    HandleOleDragLeave();
    if (! widget || ! targets || count == 0)
    {
        return S_OK;
    }
    const uint32_t itemCount = (std::min)(count, kRedXeMaximumDropItems);
    std::array<RedXeDropItem, kRedXeMaximumDropItems> items{};
    for (uint32_t itemIndex = 0; itemIndex < itemCount; ++itemIndex)
    {
        items[itemIndex].sizeBytes = sizeof(RedXeDropItem);
        items[itemIndex].target    = targets[itemIndex];
    }
    const RedXeDropEvent event{sizeof(RedXeDropEvent), localX, localY, itemCount, items.data()};
    if (widget->OnDrop(&event) == S_OK)
    {
        *effect = DROPEFFECT_COPY;
    }
    return S_OK;
}

HRESULT Application::ApplyWidgetSettingsPersist(const char* instanceId, const char* settingsJsonUtf8, uint32_t settingsBytes) noexcept
{
    if (! _settings || ! instanceId || ! settingsJsonUtf8 || settingsBytes == 0)
    {
        return E_INVALIDARG;
    }
    // The self-test store keeps the merge in memory and writes nothing.
    const HRESULT result = _settingsStore.PersistWidgetSettings(*_settings, instanceId, std::string_view(settingsJsonUtf8, settingsBytes));
    LogDeferredSettingsPersist();
    return result;
}

void Application::LogDeferredSettingsPersist() noexcept
{
    if (_settingsStore.TakeDeferredPersistNotice())
    {
        (void)RedXeHostLog(PluginHost::Instance().Interface(),
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "settings-persist-deferred",
                           "A settings change was kept in memory and not written, because another program holds the "
                           "settings file open or the file on disk is not the document RedXe last loaded; a later "
                           "change writes it once the file is free and unchanged, and the next successful load of the "
                           "file replaces it.",
                           S_FALSE);
    }
}

HRESULT Application::SettingsPersistThunk(void* context, const char* instanceId, const char* settingsJsonUtf8, uint32_t settingsBytes) noexcept
{
    auto* application = static_cast<Application*>(context);
    return application ? application->ApplyWidgetSettingsPersist(instanceId, settingsJsonUtf8, settingsBytes) : E_POINTER;
}
