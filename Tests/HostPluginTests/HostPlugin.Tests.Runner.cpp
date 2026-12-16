#include "Common/FailureReports.h"
#include "Common/Resources.h"
#include "DashboardHost.h"
#include "DeskClock.Tests.Contract.h"
#include "DisplayEnumeration.h"
#include "DockPlacement.h"
#include "FrameScheduler.h"
#include "HostActions.h"
#include "HostPlugin.Tests.FramePacing.h"
#include "HostPlugin.Tests.PageStaging.h"
#include "Launcher.Tests.Contract.h"
#include "MatrixRain.Tests.Contract.h"
#include "NoticeWindow.h"
#include "PageEdgeAffordance.h"
#include "PageIndicator.h"
#include "PageNavigation.h"
#include "PlugInterfaces/FactoryImpl.h"
#include "PluginHost.h"
#include "PluginManager.h"
#include "Plugins/Logicon/Logicon.Tests.Contract.h"
#include "Plugins/Weather/Weather.Tests.Contract.h"
#include "PointerCancellation.h"
#include "ProcessViewer.Tests.Contract.h"
#include "RedXe/resource.h"
#include "Renderer.h"
#include "RuntimeProbe.h"
#include "Settings.h"
#include "StudioClock.Tests.Contract.h"
#include "TrayIcon.h"
#include "WheelNavigation.h"
#include "WidgetRaise.h"
#include "WindowCapture.h"
#include "XeneonIsolation.h"
#include <DxUi/DxUi.h>
#include <DxUi/Failure.h>
#include <cstddef>
#include <cstdio>

#include <shellapi.h>
#include <shellscalingapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <yyjson.h>

#include <ole2.h>
#include <psapi.h>
#include <wincodec.h>
#include <windows.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

namespace
{
[[nodiscard]] std::string ReadTodayLog(const std::filesystem::path& root) noexcept;
[[nodiscard]] size_t CountText(std::string_view text, std::string_view needle) noexcept;
} // namespace

void TestRuntimeProbe(bool& success) noexcept;
bool TestCrashReportStore(const wchar_t* directory);
void TestProcessViewerScheduling(bool& success, bool telemetryProfile = false) noexcept;
void TestProcessViewerPixelReference(const wchar_t* path, bool& success) noexcept;
void TestDataSourceLifetime(bool& success) noexcept;
void TestConstructionWork(bool& success) noexcept;
void TestConstructionPages(bool& success) noexcept;
void TestGpuResourceRetirement(bool& success) noexcept;
void TestRendererDeviceRecovery(bool& success) noexcept;
HRESULT RecoverPageProbeTestDevice(Renderer& renderer) noexcept;

struct PluginHostTestAccess final
{
    [[nodiscard]] static size_t RegisteredNetworkWidgets(const PluginHost& host) noexcept
    {
        size_t count = 0;
        for (const auto& slot : host._networkSlots)
            count += slot.widget ? 1U : 0U;
        return count;
    }
    [[nodiscard]] static uint64_t StatusKeyAt(PluginHost& host, size_t index) noexcept
    {
        return (host._widgetStatus[index].statusAndGeneration.load() & 0xFFFFFFFF00000000ULL) | (index + 1);
    }

    [[nodiscard]] static HRESULT ApplyServiceSettingsFailurePreserved() noexcept
    {
        // Existing identity/RAII/reference traits intentionally delete these implicit operations.
        // Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
        class FailingSettingsService final : public RedXeComObject<FailingSettingsService, IRedXeService>
        {
        public:
            HRESULT STDMETHODCALLTYPE Start(const RedXeServiceStartContext*) noexcept override
            {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE ApplySettings(const char*, uint32_t) noexcept override
            {
                return E_FAIL;
            }
            HRESULT STDMETHODCALLTYPE OnHostState(const RedXeHostState*) noexcept override
            {
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE Stop() noexcept override
            {
                return S_OK;
            }
        };
#pragma warning(pop)

        AppSettings settings{};
        const HRESULT parsed = ParseAppSettingsJson(
            R"json({"version":{"major":5},"services":{"Keypad":{"plugin":"builtin.logicon","brightness":35}},"pages":[{}]})json", settings);
        if (FAILED(parsed))
        {
            return parsed;
        }

        PluginHost host;
        host.SetDeviceAccessEnabled(false);
        auto& slot = host._services[0];
        slot.spec  = &kRedXeBundledServices[0];
        slot.service.attach(new (std::nothrow) FailingSettingsService());
        if (! slot.service)
        {
            return E_OUTOFMEMORY;
        }
        slot.state = PluginHost::ServiceSlotState::CreatedStopped;

        const HRESULT applyResult = host.ApplyServiceSettings(settings);
        host.StopServices();
        return applyResult;
    }

    [[nodiscard]] static uint32_t ReadStatusKey(PluginHost& host, uint64_t key) noexcept
    {
        return host.BoundWidgetStatus(key);
    }

    [[nodiscard]] static bool ReadStatusWhileLocked(PluginHost& host, const PluginHost::WidgetStatusBinding& binding) noexcept
    {
        wil::unique_event_nothrow completed;
        if (FAILED(completed.create(wil::EventOptions::ManualReset)))
            return false;
        std::atomic<bool> correct{true};
        AcquireSRWLockExclusive(&host._widgetStatusLock);
        std::jthread reader([&]() noexcept
        {
            for (uint32_t index = 0; index < 10000; ++index)
                if (binding.Status() != RedXeWidgetStatusUnavailable)
                    correct.store(false);
            completed.SetEvent();
        });
        const bool finished = WaitForSingleObject(completed.get(), 2000) == WAIT_OBJECT_0;
        ReleaseSRWLockExclusive(&host._widgetStatusLock);
        reader.join();
        return finished && correct.load();
    }

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
    struct StallProbe final
    {
        wil::unique_event_nothrow entered;
        wil::unique_event_nothrow release;
        std::atomic<uint32_t> stopped{0};
        std::atomic<uint32_t> destroyed{0};
        // A responsive lane: RunDeviceWork also returns when the host signals its stopEvent.
        bool honorStop = false;
    };
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
    class StalledService final : public RedXeComObject<StalledService, IRedXeService, IRedXeDeviceWorker>
    {
    public:
        explicit StalledService(StallProbe& probe) noexcept : _probe(probe)
        {
        }
        ~StalledService()
        {
            ++_probe.destroyed;
        }
        HRESULT STDMETHODCALLTYPE Start(const RedXeServiceStartContext*) noexcept override
        {
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE ApplySettings(const char*, uint32_t) noexcept override
        {
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE OnHostState(const RedXeHostState*) noexcept override
        {
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Stop() noexcept override
        {
            ++_probe.stopped;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE RunDeviceWork(HANDLE stopEvent, HANDLE) noexcept override
        {
            (void)SetEvent(_probe.entered.get());
            if (_probe.honorStop)
            {
                const std::array<HANDLE, 2> events{stopEvent, _probe.release.get()};
                return WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(), FALSE, 10'000) < WAIT_OBJECT_0 + events.size() ? S_OK : E_FAIL;
            }
            return WaitForSingleObject(_probe.release.get(), 10'000) == WAIT_OBJECT_0 ? S_OK : E_FAIL;
        }

    private:
        StallProbe& _probe;
    };
#pragma warning(pop)

    // Gives service slot `index` of `host` (the first by default) a started stalled service whose lane is inside
    // RunDeviceWork.
    [[nodiscard]] static bool StartStalledLane(PluginHost& host, StallProbe& probe, size_t index = 0) noexcept
    {
        probe.entered.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        probe.release.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (! probe.entered || ! probe.release || index >= host._services.size())
        {
            return false;
        }
        auto& slot = host._services[index];
        slot.spec  = &kRedXeBundledServices[index];
        slot.service.attach(new (std::nothrow) StalledService(probe));
        if (! slot.service || FAILED(slot.service.query_to(slot.worker.put())))
        {
            return false;
        }
        slot.state = PluginHost::ServiceSlotState::Started;
        if (FAILED(host.StartDeviceLane(slot)))
        {
            return false;
        }
        if (WaitForSingleObject(probe.entered.get(), 2000) != WAIT_OBJECT_0)
        {
            (void)SetEvent(probe.release.get());
            return false;
        }
        return true;
    }

    // A lane overrun keeps its service and refuses a replacement; a document that configures the service again is
    // deferred (ERROR_BUSY, one service-start-deferred in `logRoot`) until the lane returns and posts
    // kServiceLaneMessage, and the next apply then reaps the slot.
    [[nodiscard]] static bool Run(const std::filesystem::path& logRoot) noexcept
    {
        const wil::unique_hwnd window{CreateWindowExW(0, L"STATIC", L"service lane", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr)};
        const auto configured = std::make_unique<AppSettings>();
        const auto removed    = std::make_unique<AppSettings>();
        if (! window ||
            FAILED(ParseAppSettingsJson(R"json({"version":{"major":5},"services":{"Keypad":{"plugin":"builtin.logicon"}},"pages":[{}]})json", *configured)) ||
            FAILED(ParseAppSettingsJson(R"json({"version":{"major":5},"pages":[{}]})json", *removed)))
        {
            return false;
        }
        StallProbe probe;
        PluginHost host;
        host.SetDeviceAccessEnabled(false);
        host.SetUiInvalidateTarget(window.get());
        if (FAILED(host.SetLogDirectory(logRoot.c_str())) || ! StartStalledLane(host, probe))
        {
            return false;
        }
        auto& slot = host._services[0];
        host.StopService(slot);
        const bool tombstoned = slot.state == PluginHost::ServiceSlotState::DrainingTombstone && slot.lane.joinable() && slot.service && slot.worker &&
                                probe.stopped.load() == 0 && probe.destroyed.load() == 0 && host.RunningDeviceWorkerCount() == 1;
        const bool noRestart =
            host.StartService(slot) == HRESULT_FROM_WIN32(ERROR_BUSY) && host.StartDeviceLane(slot) == S_FALSE && host.RunningDeviceWorkerCount() == 1;
        MSG message{};
        const bool deferred =
            host.ApplyServiceSettings(*configured) == HRESULT_FROM_WIN32(ERROR_BUSY) && host.StartServices(*configured) == HRESULT_FROM_WIN32(ERROR_BUSY) &&
            slot.state == PluginHost::ServiceSlotState::DrainingTombstone && probe.stopped.load() == 0 && host.RunningDeviceWorkerCount() == 1 &&
            ! PeekMessageW(&message, window.get(), PluginHost::kServiceLaneMessage, PluginHost::kServiceLaneMessage, PM_NOREMOVE);
        (void)SetEvent(probe.release.get());
        const bool returned = WaitForSingleObject(slot.lane.native_handle(), 2000) == WAIT_OBJECT_0;
        const bool posted   = PeekMessageW(&message, window.get(), PluginHost::kServiceLaneMessage, PluginHost::kServiceLaneMessage, PM_REMOVE) != FALSE;
        const bool reaped   = host.ApplyServiceSettings(*removed) == S_OK;
        return tombstoned && noRestart && deferred && returned && posted && reaped && slot.state == PluginHost::ServiceSlotState::Empty &&
               ! slot.lane.joinable() && ! slot.service && ! slot.worker && probe.stopped.load() == 1 && probe.destroyed.load() == 1;
    }

    // Shutdown with a lane still stuck keeps the log writer alive for it, yet the queued lines, the drain timeout
    // among them, are in the file when Shutdown returns. The writer is held at its test gate from before that line
    // is queued, and only a FlushLog opens the gate, so a shutdown that did not flush returns with the line unwritten.
    // A second Shutdown, as the process runtime's deleter makes, does not wait for the writer again.
    [[nodiscard]] static bool RunShutdownFlush(const std::filesystem::path& logRoot) noexcept
    {
        StallProbe probe;
        PluginHost host;
        host.SetDeviceAccessEnabled(false);
        host._shutdownLogFlushMilliseconds = 10'000;
        host._logWriterGate.reset(CreateEventW(nullptr, TRUE, TRUE, nullptr));
        if (! host._logWriterGate || FAILED(host.SetLogDirectory(logRoot.c_str())) || ! StartStalledLane(host, probe))
        {
            return false;
        }
        // Both are let go before the host's destructor joins the lane and the writer.
        const auto release = wil::scope_exit([&]() noexcept
        {
            (void)SetEvent(host._logWriterGate.get());
            (void)SetEvent(probe.release.get());
        });
        (void)ResetEvent(host._logWriterGate.get());
        host.Shutdown();
        const std::string bytes = ReadTodayLog(logRoot);
        const bool writerKept   = host._logWorker.joinable() && host.RunningDeviceWorkerCount() == 1;
        (void)ResetEvent(host._logWriterGate.get());
        host.Shutdown();
        const bool flushedOnce = WaitForSingleObject(host._logWriterGate.get(), 0) == WAIT_TIMEOUT;
        return writerKept && flushedOnce && CountText(bytes, "\"event\":\"device-lane-drain-timeout\"") == 1;
    }

    // Ages every queued host action by `milliseconds`, as if the UI thread had stalled that long.
    static void AgeHostActions(PluginHost& host, ULONGLONG milliseconds) noexcept
    {
        const auto guard = wil::AcquireSRWLockExclusive(&host._hostActionLock);
        for (auto& slot : host._hostActions)
        {
            slot.queued -= milliseconds;
        }
    }

    // Replaces the launch worker's shell and process call, so a test never reaches either.
    static void SetLaunchProbe(PluginHost& host, HRESULT (*probe)(LaunchWorker::Request& request) noexcept) noexcept
    {
        host._launches._perform = probe;
    }

    [[nodiscard]] static HANDLE LaunchThread(PluginHost& host) noexcept
    {
        return host._launches._thread.native_handle();
    }

    // Launches queued, running, or finished but not yet drained.
    [[nodiscard]] static size_t LaunchSlotsInUse(PluginHost& host) noexcept
    {
        const auto guard = wil::AcquireSRWLockExclusive(&host._launches._lock);
        return host._launches._count;
    }

    // A stop's wait ran out, so a later stop only checks whether the launch thread has exited (LaunchWorker::Stop).
    [[nodiscard]] static bool LaunchStopWaitedOut(const PluginHost& host) noexcept
    {
        return host._launches._waitedOut;
    }

    // Stops the writer and forgets the directory, so later records are dropped again as before SetLogDirectory. A test
    // that points the process host's log (the one Renderer writes through) at a temporary directory restores it so.
    static void DetachLog(PluginHost& host) noexcept
    {
        host.StopLogService();
        host._logDirectory.clear();
        host._logFilePath.clear();
        host._logWriterGate.reset();
    }

    [[nodiscard]] static bool BlockLogWriter(PluginHost& host) noexcept
    {
        host._logWriterGate.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        return ! ! host._logWriterGate;
    }
    static void UnblockLogWriter(PluginHost& host) noexcept
    {
        if (host._logWriterGate)
            SetEvent(host._logWriterGate.get());
    }

    // No writer is started: date rollover can be tested without changing the machine clock or a live worker.
    [[nodiscard]] static HRESULT EnsureLogDate(PluginHost& host, const std::filesystem::path& root, const SYSTEMTIME& utc) noexcept
    {
        host._logDirectory = root.native();
        return host.EnsureLogFileForDate(utc);
    }

    // Replaces the tray icon's Shell_NotifyIconW and taskbar probe, so a test never reaches the shell.
    static void SetTrayShell(TrayIcon& tray, TrayIcon::ShellNotify notify, TrayIcon::TaskbarProbe taskbar) noexcept
    {
        tray._shellNotify   = notify;
        tray._taskbarExists = taskbar;
    }

    [[nodiscard]] static HWND TrayOwner(const TrayIcon& tray) noexcept
    {
        return tray._window.get();
    }

    [[nodiscard]] static bool TrayIconAdded(const TrayIcon& tray) noexcept
    {
        return tray.Added();
    }

    [[nodiscard]] static uint32_t TrayAddRetries(const TrayIcon& tray) noexcept
    {
        return tray._addRetries;
    }

    static constexpr UINT_PTR kTrayAddRetryTimerId = TrayIcon::kAddRetryTimerId;
    // The shell's callback to the owner window, with the icon ID in the high word of lParam.
    static constexpr UINT kTrayCallbackMessage = TrayIcon::kCallbackMessage;
    static constexpr UINT kTrayIconId          = TrayIcon::kIconId;
};

struct PluginManagerTestAccess final
{
    [[nodiscard]] static HRESULT ConstructTemporaryWidget(PluginManager& plugins, const WidgetInstanceSettings& settings) noexcept
    {
        if (plugins._providerCount != 1)
            return E_UNEXPECTED;
        PluginManager::WidgetSlot temporary;
        return plugins.CreateWidgetInstance(*plugins._providers[0].provider, settings, plugins.BackgroundRgb(), temporary);
    }
    [[nodiscard]] static size_t ProviderKeyBytes() noexcept
    {
        return sizeof(PluginManager::ProviderBuildKey) * PluginManager::kMaximumWidgetInstances;
    }

    [[nodiscard]] static bool CacheComparisonsAreExact(const AppSettings& settings) noexcept
    {
        const auto& page = settings.dashboard.pages[0];
        if (page.widgetCount != 3)
            return false;
        const PluginSettings* plugin = FindPluginSettings(settings, page.widgets[0].pluginId.View());
        if (! plugin)
            return false;
        std::array<char, kFactoryConfigurationCapacity> serialized{};
        uint32_t bytes = 0;
        if (FAILED(SerializeFactoryConfigurationJson(*plugin, page.widgets[1], serialized, bytes)))
            return false;
        constexpr char pluginId[] = "builtin.process-viewer";
        PluginManager::ProviderBuildKey key;
        key.pluginId           = pluginId;
        key.widgetIndex        = 0;
        key.configurationBytes = bytes;
        // Deliberately collide two different instance objects at the filter. Full equality must still reject them.
        key.configurationHash = PluginManager::HashFactoryConfiguration(serialized.data(), bytes);
        if (PluginManager::ProviderConfigurationMatches(key, page, page.widgets[1], pluginId, key.configurationHash, bytes, key.backgroundRgb))
            return false;
        if (FAILED(SerializeFactoryConfigurationJson(*plugin, page.widgets[2], serialized, bytes)))
            return false;
        key.configurationBytes = bytes;
        key.configurationHash  = PluginManager::HashFactoryConfiguration(serialized.data(), bytes);
        if (! PluginManager::ProviderConfigurationMatches(key, page, page.widgets[2], pluginId, key.configurationHash, bytes, key.backgroundRgb) ||
            PluginManager::ProviderConfigurationMatches(key, page, page.widgets[2], pluginId, key.configurationHash, bytes, key.backgroundRgb ^ 1U))
            return false;
        key.widgetIndex = page.widgetCount;
        return ! PluginManager::ProviderConfigurationMatches(key, page, page.widgets[2], pluginId, key.configurationHash, bytes, key.backgroundRgb);
    }

    // Replaces the GPU interface the host calls for one placed widget, for a fault-injecting wrapper around it.
    [[nodiscard]] static bool ReplaceGpuWidget(PluginManager& plugins, size_t index, IRedXeGpuWidget* replacement) noexcept
    {
        if (index >= plugins._widgetCount || ! plugins._widgets[index].gpuWidget || ! replacement)
        {
            return false;
        }
        plugins._widgets[index].gpuWidget = replacement;
        return true;
    }
};

namespace
{
constexpr UINT kHostWidth  = 2560;
constexpr UINT kHostHeight = 720;

// Thread count for this process. The shared plugin runtime owns exactly one acquisition worker no matter how many
// PluginManager instances are live, so staging an adjacent page must not raise this.

// These hidden WARP fixtures grant frames explicitly. Prepare the cached interfaces before drawing.
// Production visibility and scheduling have their own decision tests.
[[nodiscard]] HRESULT RenderPreparedTestFrame(Renderer& renderer, DashboardHost& dashboard, float now, float delta) noexcept
{
    for (size_t index = 0; index < dashboard.WidgetCount(); ++index)
    {
        auto* prepared = dashboard.PreparedGpuWidgetAt(index);
        if (! prepared || dashboard.RequiresPlaceholderAt(index))
            continue;
        const RECT bounds = dashboard.PixelBoundsAt(index, kHostWidth, kHostHeight);
        const RedXeGpuPreparationContext context{
            sizeof(context), 96, static_cast<uint32_t>(bounds.right - bounds.left), static_cast<uint32_t>(bounds.bottom - bounds.top), 0, 0, {}};
        const HRESULT result = prepared->Prepare(&context);
        if (FAILED(result))
            return result;
    }
    return renderer.Render(now, delta);
}

void Check(bool condition, std::wstring_view message, bool& success) noexcept
{
    if (condition)
    {
        std::wcout << L"[       OK ] " << message << L'\n';
        return;
    }
    std::wcerr << L"[  FAILED  ] " << message << L'\n';
    success = false;
}

template <typename Function> [[nodiscard]] Function ResolveFunction(HMODULE module, const char* name) noexcept
{
    const FARPROC procedure = module ? GetProcAddress(module, name) : nullptr;
    Function function       = nullptr;
    static_assert(sizeof(function) == sizeof(procedure));
    std::memcpy(&function, &procedure, sizeof(function));
    return function;
}

class AttachedHostWindow final
{
public:
    AttachedHostWindow()  = default;
    ~AttachedHostWindow() = default;

    AttachedHostWindow(const AttachedHostWindow&)            = delete;
    AttachedHostWindow& operator=(const AttachedHostWindow&) = delete;
    AttachedHostWindow(AttachedHostWindow&&)                 = delete;
    AttachedHostWindow& operator=(AttachedHostWindow&&)      = delete;

    [[nodiscard]] HRESULT Initialize(UINT width, UINT height) noexcept
    {
        if (_window || width == 0 || height == 0)
        {
            return E_INVALIDARG;
        }
        if (EnsureWindowClass() == 0)
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }

        const HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                            kWindowClassName,
                                            L"RedXe host test",
                                            WS_POPUP | WS_CLIPCHILDREN,
                                            -32000,
                                            -32000,
                                            static_cast<int>(width),
                                            static_cast<int>(height),
                                            nullptr,
                                            nullptr,
                                            GetModuleHandleW(nullptr),
                                            nullptr);
        if (! window)
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        _window.reset(window);
        return S_OK;
    }

    [[nodiscard]] HWND Get() const noexcept
    {
        return _window.get();
    }

    [[nodiscard]] UINT Dpi() const noexcept
    {
        return _window ? GetDpiForWindow(_window.get()) : 0;
    }

    void PumpMessages() const noexcept
    {
        MSG message{};
        uint32_t processed = 0;
        while (processed < 4096 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
            ++processed;
        }
    }

private:
    static constexpr wchar_t kWindowClassName[] = L"RedXe.Tests.AttachedHostWindow";

    static ATOM EnsureWindowClass() noexcept
    {
        static const ATOM atom = []() noexcept
        {
            WNDCLASSW windowClass{};
            windowClass.lpfnWndProc   = DefWindowProcW;
            windowClass.hInstance     = GetModuleHandleW(nullptr);
            windowClass.lpszClassName = kWindowClassName;
            return RegisterClassW(&windowClass);
        }();
        return atom;
    }

    wil::unique_hwnd _window;
};

[[nodiscard]] HRESULT LoadDeployedSettings(const wchar_t* fileName, AppSettings& settings) noexcept
{
    try
    {
        std::array<wchar_t, 32768> executable{};
        const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (length == 0 || length >= executable.size() - 1)
        {
            return length == 0 ? HRESULT_FROM_WIN32(GetLastError()) : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        }
        const std::filesystem::path path = std::filesystem::path(executable.data()).parent_path() / L"Settings" / fileName;
        return LoadAppSettingsFile(path.wstring(), settings);
    }
    catch (...)
    {
        return E_FAIL;
    }
}

[[nodiscard]] MatrixRainGetTestDiagnosticsFn GetMatrixDiagnosticsFunction() noexcept
{
    return ResolveFunction<MatrixRainGetTestDiagnosticsFn>(GetModuleHandleW(L"MatrixRain.dll"), kMatrixRainGetTestDiagnosticsExport);
}

[[nodiscard]] HRESULT ReadMatrixDiagnostics(MatrixRainTestDiagnostics& diagnostics) noexcept
{
    const MatrixRainGetTestDiagnosticsFn getDiagnostics = GetMatrixDiagnosticsFunction();
    if (! getDiagnostics)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    diagnostics = MatrixRainTestDiagnostics{sizeof(MatrixRainTestDiagnostics), 0, 0, 0};
    return getDiagnostics(&diagnostics);
}

[[nodiscard]] ProcessViewerGetTestDiagnosticsFn GetProcessViewerDiagnosticsFunction() noexcept
{
    return ResolveFunction<ProcessViewerGetTestDiagnosticsFn>(GetModuleHandleW(L"ProcessViewer.dll"), kProcessViewerGetTestDiagnosticsExport);
}

[[nodiscard]] HRESULT ReadProcessViewerDiagnostics(ProcessViewerTestDiagnostics& diagnostics) noexcept
{
    const ProcessViewerGetTestDiagnosticsFn getDiagnostics = GetProcessViewerDiagnosticsFunction();
    if (! getDiagnostics)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    diagnostics = ProcessViewerTestDiagnostics{sizeof(ProcessViewerTestDiagnostics)};
    return getDiagnostics(&diagnostics);
}

[[nodiscard]] StudioClockGetTestDiagnosticsFn GetStudioClockDiagnosticsFunction() noexcept
{
    return ResolveFunction<StudioClockGetTestDiagnosticsFn>(GetModuleHandleW(L"StudioClock.dll"), kStudioClockGetTestDiagnosticsExport);
}

[[nodiscard]] HRESULT ReadStudioClockDiagnostics(StudioClockTestDiagnostics& diagnostics) noexcept
{
    const StudioClockGetTestDiagnosticsFn getDiagnostics = GetStudioClockDiagnosticsFunction();
    if (! getDiagnostics)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    diagnostics = StudioClockTestDiagnostics{sizeof(StudioClockTestDiagnostics)};
    return getDiagnostics(&diagnostics);
}

[[nodiscard]] DeskClockGetTestDiagnosticsFn GetDeskClockDiagnosticsFunction() noexcept
{
    return ResolveFunction<DeskClockGetTestDiagnosticsFn>(GetModuleHandleW(L"DeskClock.dll"), kDeskClockGetTestDiagnosticsExport);
}

[[nodiscard]] HRESULT ReadDeskClockDiagnostics(DeskClockTestDiagnostics& diagnostics) noexcept
{
    const DeskClockGetTestDiagnosticsFn getDiagnostics = GetDeskClockDiagnosticsFunction();
    if (! getDiagnostics)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    diagnostics = DeskClockTestDiagnostics{sizeof(DeskClockTestDiagnostics)};
    return getDiagnostics(&diagnostics);
}

void TestFrameScheduler(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host frame scheduler decisions\n";
    HostFrameState state{};
    state.windowVisible            = true;
    state.displayPoweredOn         = true;
    state.rendererSuspended        = false;
    state.continuousFramesRequired = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::Render, L"visible continuous host renders", success);

    state.windowVisible = false;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"hidden host waits", success);
    state.windowVisible    = true;
    state.displayPoweredOn = false;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"display-off host waits", success);
    state.displayPoweredOn  = true;
    state.rendererSuspended = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"minimized host waits", success);
    state.rendererSuspended = false;
    state.windowCloaked     = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"a cloaked host waits even with continuous content", success);
    state.windowCloaked = false;
    Check(SelectHostFrameAction(state) == HostFrameAction::Render, L"uncloaking resumes a visible continuous host", success);

    state.continuousFramesRequired = false;
    state.frameInvalidated         = false;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"clean static host waits", success);
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"an unrelated message leaves a static host waiting", success);
    state.frameInvalidated = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::Render, L"invalidated static host renders", success);

    state.frameInvalidated     = false;
    state.pageNavigationActive = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::Render, L"an active page swipe keeps presenting so widget animation continues", success);
    state.windowCloaked = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"a cloaked host waits during page navigation", success);
    state.pageNavigationActive = false;
    state.overlayMotionActive  = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"a cloaked host waits during overlay motion", success);
    state.windowCloaked = false;
    Check(SelectHostFrameAction(state) == HostFrameAction::Render, L"an active raise settle keeps presenting so overlay motion continues", success);
    state.overlayMotionActive = false;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"a settled overlay does not keep a static host presenting", success);

    // A hidden autohide dock: one grip frame per invalidation, then a wait regardless of continuous widgets.
    state.dockHidden               = true;
    state.continuousFramesRequired = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"a hidden dock with a clean frame waits even with continuous widgets", success);
    state.frameInvalidated = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::Render, L"a hidden dock renders its one grip frame", success);
    state.windowCloaked = true;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"a cloaked dock suppresses its grip frame", success);
    state.windowCloaked = false;
    state.windowVisible = false;
    Check(SelectHostFrameAction(state) == HostFrameAction::WaitForMessage, L"a hidden dock on a hidden window waits", success);
}

// DockPlacement.h: placement rectangles for every edge, the shell re-trim, the peek strip, the grip, the clamp,
// MINMAXINFO, and monitor selection with its fallback, all without a display topology.
void TestDockPlacement(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock placement, monitor selection, and MINMAXINFO\n";
    DockEdge edge = DockEdge::None;
    Check(DockEdgeParse("top", edge) && edge == DockEdge::Top && DockEdgeParse("bottom", edge) && edge == DockEdge::Bottom && DockEdgeParse("left", edge) &&
              edge == DockEdge::Left && DockEdgeParse("right", edge) && edge == DockEdge::Right && DockEdgeParse("none", edge) && edge == DockEdge::None &&
              ! DockEdgeParse("middle", edge) && ! DockEdgeParse("Top", edge),
          L"edge names parse exactly and nothing else does",
          success);
    DockMode mode = DockMode::Fixed;
    Check(DockModeParse("autohide", mode) && mode == DockMode::Autohide && DockModeParse("fixed", mode) && mode == DockMode::Fixed &&
              ! DockModeParse("auto", mode),
          L"mode names parse exactly",
          success);
    Check(DockAppBarEdge(DockEdge::Left) == ABE_LEFT && DockAppBarEdge(DockEdge::Top) == ABE_TOP && DockAppBarEdge(DockEdge::Right) == ABE_RIGHT &&
              DockAppBarEdge(DockEdge::Bottom) == ABE_BOTTOM,
          L"edges map to the shell's ABE values",
          success);

    Check(DockThicknessPixels(180, 96) == 180 && DockThicknessPixels(180, 144) == 270 && DockThicknessPixels(180, 192) == 360 &&
              DockThicknessPixels(180, 0) == 180,
          L"thickness scales from DIPs by the monitor DPI",
          success);
    const RECT monitor{0, 0, 2560, 1440};
    const RECT work{0, 0, 2560, 1392}; // 48-pixel taskbar at the bottom
    bool clamped = false;
    Check(DockClampThickness(180, monitor, DockEdge::Bottom, clamped) == 180 && ! clamped, L"a thickness under half the monitor is not clamped", success);
    Check(DockClampThickness(1000, monitor, DockEdge::Bottom, clamped) == 720 && clamped,
          L"a thickness over half the monitor clamps to half the cross dimension",
          success);
    Check(DockClampThickness(1500, monitor, DockEdge::Left, clamped) == 1280 && clamped, L"a side dock clamps against the monitor width", success);

    // Reserving proposal and re-trim: the shell may move the edge side; the result is always `thickness` deep.
    const RECT proposedBottom = DockTrimToThickness(monitor, DockEdge::Bottom, 180);
    Check(proposedBottom.top == 1260 && proposedBottom.bottom == 1440 && proposedBottom.left == 0 && proposedBottom.right == 2560,
          L"a bottom proposal is the monitor trimmed to the thickness",
          success);
    const RECT shellAdjusted{0, 0, 2560, 1392};
    const RECT retrimmed = DockTrimToThickness(shellAdjusted, DockEdge::Bottom, 180);
    Check(retrimmed.top == 1212 && retrimmed.bottom == 1392, L"the re-trim keeps the thickness from the returned edge", success);
    Check(DockTrimToThickness(monitor, DockEdge::Top, 180).bottom == 180 && DockTrimToThickness(monitor, DockEdge::Left, 240).right == 240 &&
              DockTrimToThickness(monitor, DockEdge::Right, 240).left == 2320,
          L"top, left, and right proposals trim their own side",
          success);

    // Overlay and autohide hug the work-area edge, so a bottom bar sits above the taskbar.
    const RECT overlayBottom = DockOverlayRect(work, DockEdge::Bottom, 180);
    Check(
        overlayBottom.bottom == 1392 && overlayBottom.top == 1212 && overlayBottom.right == 2560, L"an overlay bottom bar hugs the work-area bottom", success);
    const RECT leftWork{80, 0, 2560, 1392}; // a 80-pixel bar on the left plus the taskbar
    const RECT overlayLeft = DockOverlayRect(leftWork, DockEdge::Left, 240);
    Check(overlayLeft.left == 80 && overlayLeft.right == 320 && overlayLeft.bottom == 1392,
          L"an overlay side bar spans the work area and clears another bar",
          success);
    const RECT secondary{-1920, -200, 0, 880}; // off-origin secondary display at negative coordinates
    const RECT secondaryTop = DockOverlayRect(secondary, DockEdge::Top, 100);
    Check(secondaryTop.left == -1920 && secondaryTop.top == -200 && secondaryTop.bottom == -100, L"placement works at negative coordinates", success);

    // Hidden strip and grip for every edge.
    const RECT fullBottom{0, 1212, 2560, 1392};
    const RECT hiddenBottom = DockHiddenRect(fullBottom, DockEdge::Bottom, 4);
    Check(hiddenBottom.top == 1388 && hiddenBottom.bottom == 1392 && hiddenBottom.left == 0 && hiddenBottom.right == 2560,
          L"a hidden bottom bar keeps its outer four rows",
          success);
    const RECT fullTop{0, 0, 2560, 180};
    Check(DockHiddenRect(fullTop, DockEdge::Top, 4).bottom == 4, L"a hidden top bar keeps its top rows", success);
    const RECT fullLeft{0, 0, 240, 1392};
    Check(DockHiddenRect(fullLeft, DockEdge::Left, 6).right == 6, L"a hidden left bar keeps its left columns", success);
    const RECT fullRight{2320, 0, 2560, 1392};
    Check(DockHiddenRect(fullRight, DockEdge::Right, 6).left == 2554, L"a hidden right bar keeps its right columns", success);
    const RECT gripBottom = DockGripRect(2560, 180, DockEdge::Bottom, 4);
    const RECT gripLeft   = DockGripRect(240, 1392, DockEdge::Left, 6);
    Check(gripBottom.top == 0 && gripBottom.bottom == 4 && gripBottom.right == 2560 && gripLeft.left == 0 && gripLeft.right == 6 && gripLeft.bottom == 1392,
          L"the grip is the back buffer's first rows or columns for every edge",
          success);
    const RECT emptyGrip = DockGripRect(2560, 180, DockEdge::None, 4);
    Check(emptyGrip.right == emptyGrip.left, L"no edge means no grip", success);
    const RECT accentTop    = DockGripAccentRect(DockGripRect(2560, 180, DockEdge::Top, 4), DockEdge::Top, 1);
    const RECT accentBottom = DockGripAccentRect(gripBottom, DockEdge::Bottom, 1);
    const RECT accentLeft   = DockGripAccentRect(gripLeft, DockEdge::Left, 2);
    const RECT accentRight  = DockGripAccentRect(DockGripRect(240, 1392, DockEdge::Right, 6), DockEdge::Right, 2);
    Check(accentTop.top == 3 && accentTop.bottom == 4 && accentBottom.top == 0 && accentBottom.bottom == 1 && accentLeft.left == 4 && accentLeft.right == 6 &&
              accentRight.left == 0 && accentRight.right == 2,
          L"the accent line sits on the desktop-facing side of the strip",
          success);

    // Drag-to-resize: the grip band hugs the inner edge, and the dragged thickness is the distance from the outer
    // edge in DIPs, clamped to the settings range and to half the monitor.
    const RECT bandBottom = DockResizeBandRect(2560, 180, DockEdge::Bottom, 6);
    const RECT bandTop    = DockResizeBandRect(2560, 180, DockEdge::Top, 6);
    const RECT bandLeft   = DockResizeBandRect(240, 1392, DockEdge::Left, 6);
    const RECT bandRight  = DockResizeBandRect(240, 1392, DockEdge::Right, 6);
    Check(bandBottom.top == 0 && bandBottom.bottom == 6 && bandBottom.right == 2560 && bandTop.top == 174 && bandTop.bottom == 180 && bandLeft.left == 234 &&
              bandLeft.right == 240 && bandRight.left == 0 && bandRight.right == 6 && bandRight.bottom == 1392,
          L"the resize band sits on the desktop-facing edge of every dock",
          success);
    const RECT thinBand = DockResizeBandRect(2560, 8, DockEdge::Bottom, 6);
    const RECT noBand   = DockResizeBandRect(2560, 180, DockEdge::None, 6);
    Check(thinBand.bottom == 4 && noBand.right == noBand.left, L"a thin bar halves the band and no edge means no band", success);
    Check(DockThicknessFromDrag(fullBottom, monitor, DockEdge::Bottom, POINT{100, 1292}, 96) == 100 &&
              DockThicknessFromDrag(fullBottom, monitor, DockEdge::Bottom, POINT{100, 1242}, 144) == 100 &&
              DockThicknessFromDrag(fullTop, monitor, DockEdge::Top, POINT{100, 250}, 96) == 250 &&
              DockThicknessFromDrag(fullLeft, monitor, DockEdge::Left, POINT{300, 10}, 96) == 300 &&
              DockThicknessFromDrag(fullRight, monitor, DockEdge::Right, POINT{2260, 10}, 96) == 300,
          L"a dragged edge measures the thickness from the outer edge at the monitor DPI",
          success);
    Check(DockThicknessFromDrag(fullBottom, monitor, DockEdge::Bottom, POINT{100, 1500}, 96) == kDockMinimumThicknessDips &&
              DockThicknessFromDrag(fullBottom, monitor, DockEdge::Bottom, POINT{100, -500}, 96) == 720 &&
              DockThicknessFromDrag(fullBottom, monitor, DockEdge::Bottom, POINT{100, -500}, 192) == 360,
          L"a drag past the outer edge clamps to the minimum and one into the desktop to half the monitor",
          success);

    // First start without a XENEON: the bar takes the XENEON's 32:9 proportions along the work area, capped at half
    // the monitor, in DIPs rounded down so the runtime rescale never clamps.
    Check(DockFirstRunThicknessDips(RECT{0, 0, 3840, 2160}, RECT{0, 0, 3840, 2088}, DockEdge::Bottom, 144) == 720 &&
              DockFirstRunThicknessDips(RECT{0, 0, 1920, 1080}, RECT{0, 0, 1920, 1032}, DockEdge::Bottom, 96) == 540 &&
              DockFirstRunThicknessDips(RECT{0, 0, 1920, 1080}, RECT{0, 0, 1920, 1030}, DockEdge::Bottom, 120) == 432 &&
              DockFirstRunThicknessDips(RECT{0, 0, 2560, 1440}, RECT{0, 0, 2560, 1392}, DockEdge::Bottom, 144) == 480,
          L"a first-run bar has the XENEON's proportions along a 16:9 display at every scale",
          success);
    Check(DockFirstRunThicknessDips(RECT{0, 0, 3440, 1440}, RECT{0, 0, 3440, 1392}, DockEdge::Bottom, 96) == 720 &&
              DockFirstRunThicknessDips(RECT{0, 0, 1280, 1024}, RECT{0, 0, 1280, 984}, DockEdge::Bottom, 96) == 360 &&
              DockFirstRunThicknessDips(RECT{-2560, -1440, 0, 0}, RECT{-2560, -1440, 0, -48}, DockEdge::Bottom, 96) == 720,
          L"an ultrawide caps at half its height, a 5:4 display keeps 32:9, and negative coordinates work",
          success);
    Check(DockFirstRunThicknessDips(RECT{0, 0, 1080, 1920}, RECT{0, 0, 1080, 1872}, DockEdge::Left, 96) == 527 &&
              DockFirstRunThicknessDips(RECT{0, 0, 100, 60}, RECT{0, 0, 100, 60}, DockEdge::Bottom, 96) == kDockMinimumThicknessDips &&
              DockFirstRunThicknessDips(RECT{0, 0, 1920, 1080}, RECT{0, 0, 1920, 1032}, DockEdge::Bottom, 0) == 540,
          L"a side bar measures along the height, a tiny display keeps the minimum, and DPI 0 counts as 96",
          success);
    const RECT firstRunMonitor{0, 0, 3840, 2160};
    bool firstRunClamped = true;
    Check(DockClampThickness(DockThicknessPixels(DockFirstRunThicknessDips(firstRunMonitor, RECT{0, 0, 3840, 2088}, DockEdge::Bottom, 168), 168),
                             firstRunMonitor,
                             DockEdge::Bottom,
                             firstRunClamped) == 1080 &&
              ! firstRunClamped,
          L"the first-run thickness rescales to the same pixels at 175 % without a clamp",
          success);
    // The documented exception: under 64 DIPs across the edge, the 32-DIP minimum itself is more than half the
    // display, so the runtime clamps the first-run bar like any dock (a 100x60 display at 175 %: 56 px to 30).
    const RECT tinyMonitor{0, 0, 100, 60};
    Check(DockFirstRunThicknessDips(tinyMonitor, tinyMonitor, DockEdge::Bottom, 168) == kDockMinimumThicknessDips &&
              DockClampThickness(DockThicknessPixels(kDockMinimumThicknessDips, 168), tinyMonitor, DockEdge::Bottom, firstRunClamped) == 30 && firstRunClamped,
          L"on a display under 64 DIPs across, the minimum first-run bar is clamped by the runtime",
          success);

    // MINMAXINFO: the strip is the minimum for autohide, the full bar for fixed, the monitor the maximum.
    MINMAXINFO autohideInfo{};
    DockMinMaxInfo(monitor, DockEdge::Bottom, 4, true, fullBottom, autohideInfo);
    Check(autohideInfo.ptMinTrackSize.x == 2560 && autohideInfo.ptMinTrackSize.y == 4 && autohideInfo.ptMaxTrackSize.x == 2560 &&
              autohideInfo.ptMaxTrackSize.y == 1440,
          L"an autohide dock's minimum is its peek strip and its maximum the monitor",
          success);
    MINMAXINFO fixedInfo{};
    DockMinMaxInfo(monitor, DockEdge::Left, 4, false, fullLeft, fixedInfo);
    Check(fixedInfo.ptMinTrackSize.x == 240 && fixedInfo.ptMinTrackSize.y == 1392, L"a fixed dock's minimum is its full rectangle", success);

    // Monitor selection over candidates: primary, xeneon, index, name (friendly or device), and the fallback.
    std::array<DockMonitorCandidate, 3> candidates{};
    candidates[0].monitor      = secondary;
    candidates[0].friendlyName = L"DELL U2723QE";
    candidates[0].deviceName   = L"\\\\.\\DISPLAY2";
    candidates[1].monitor      = monitor;
    candidates[1].primary      = true;
    candidates[1].friendlyName = L"LG ULTRAGEAR";
    candidates[1].deviceName   = L"\\\\.\\DISPLAY1";
    candidates[2].monitor      = RECT{2560, 0, 5120, 720};
    candidates[2].xeneon       = true;
    candidates[2].friendlyName = L"XENEON EDGE";
    candidates[2].deviceName   = L"\\\\.\\DISPLAY3";
    bool fellBack              = true;
    RedXeActions::MonitorSelector selector{};
    Check(RedXeActions::ParseMonitorSelector("primary", false, selector) &&
              SelectDockMonitor(selector, {}, candidates.data(), candidates.size(), fellBack) == 1 && ! fellBack,
          L"primary selects the primary display wherever it enumerates",
          success);
    Check(RedXeActions::ParseMonitorSelector("xeneon", false, selector) &&
              SelectDockMonitor(selector, {}, candidates.data(), candidates.size(), fellBack) == 2 && ! fellBack,
          L"xeneon selects the discovered XENEON",
          success);
    Check(RedXeActions::ParseMonitorSelector("1", false, selector) && SelectDockMonitor(selector, {}, candidates.data(), candidates.size(), fellBack) == 0 &&
              ! fellBack && RedXeActions::ParseMonitorSelector("3", false, selector) &&
              SelectDockMonitor(selector, {}, candidates.data(), candidates.size(), fellBack) == 2,
          L"a number selects by 1-based enumeration order",
          success);
    Check(RedXeActions::ParseMonitorSelector("name:dell", false, selector) &&
              SelectDockMonitor(selector, L"dell", candidates.data(), candidates.size(), fellBack) == 0 && ! fellBack,
          L"name: matches the friendly name without case",
          success);
    Check(RedXeActions::ParseMonitorSelector("name:DISPLAY3", false, selector) &&
              SelectDockMonitor(selector, L"DISPLAY3", candidates.data(), candidates.size(), fellBack) == 2,
          L"name: also matches the GDI device name",
          success);
    Check(RedXeActions::ParseMonitorSelector("4", false, selector) && SelectDockMonitor(selector, {}, candidates.data(), candidates.size(), fellBack) == 1 &&
              fellBack,
          L"an absent display falls back to the primary and reports it",
          success);
    Check(RedXeActions::ParseMonitorSelector("name:ACER", false, selector) &&
              SelectDockMonitor(selector, L"ACER", candidates.data(), candidates.size(), fellBack) == 1 && fellBack,
          L"an unmatched name falls back to the primary",
          success);
    std::array<DockMonitorCandidate, 1> noXeneon{};
    noXeneon[0].monitor = monitor;
    noXeneon[0].primary = true;
    Check(RedXeActions::ParseMonitorSelector("xeneon", false, selector) && SelectDockMonitor(selector, {}, noXeneon.data(), noXeneon.size(), fellBack) == 0 &&
              fellBack,
          L"xeneon without a XENEON falls back to the primary",
          success);
    Check(SelectDockMonitor(selector, {}, nullptr, 0, fellBack) == SIZE_MAX, L"no display means no selection", success);
    Check(! RedXeActions::ParseMonitorSelector("all", false, selector), L"the dock never accepts all", success);

    // `secondary` is the second screen: the first display in enumeration order that is neither the primary nor the
    // XENEON, wherever those enumerate; the XENEON only when no other display is not the primary; a single display
    // falls back to the primary and reports it.
    Check(RedXeActions::SecondaryMonitorRank(true, false) == 0 && RedXeActions::SecondaryMonitorRank(true, true) == 0 &&
              RedXeActions::SecondaryMonitorRank(false, true) == 1 &&
              RedXeActions::SecondaryMonitorRank(false, false) == RedXeActions::kSecondaryMonitorTopRank && RedXeActions::kSecondaryMonitorTopRank > 1,
          L"secondary never ranks the primary and ranks a XENEON below every other display",
          success);
    Check(RedXeActions::ParseMonitorSelector("secondary", false, selector) && selector.kind == RedXeActions::MonitorSelector::Kind::Secondary &&
              SelectDockMonitor(selector, {}, candidates.data(), candidates.size(), fellBack) == 0 && ! fellBack,
          L"secondary selects the first display that is not the primary, even before it",
          success);
    std::array<DockMonitorCandidate, 3> primaryFirst{};
    primaryFirst[0].monitor = monitor;
    primaryFirst[0].primary = true;
    primaryFirst[1].monitor = secondary;
    primaryFirst[2].monitor = RECT{2560, 0, 5120, 1440};
    Check(SelectDockMonitor(selector, {}, primaryFirst.data(), primaryFirst.size(), fellBack) == 1 && ! fellBack,
          L"secondary skips a primary that enumerates first",
          success);
    Check(SelectDockMonitor(selector, {}, noXeneon.data(), noXeneon.size(), fellBack) == 0 && fellBack,
          L"secondary on a single display falls back to the primary",
          success);
    // A XENEON connected after the first-run bar named `secondary`, enumerating before the second screen (an
    // integrated GPU output), never takes the bar from it.
    std::array<DockMonitorCandidate, 3> xeneonFirst{};
    xeneonFirst[0].monitor = RECT{2560, 0, 5120, 720};
    xeneonFirst[0].xeneon  = true;
    xeneonFirst[1].monitor = monitor;
    xeneonFirst[1].primary = true;
    xeneonFirst[2].monitor = secondary;
    Check(SelectDockMonitor(selector, {}, xeneonFirst.data(), xeneonFirst.size(), fellBack) == 2 && ! fellBack,
          L"secondary skips a XENEON that enumerates before the second screen",
          success);
    std::array<DockMonitorCandidate, 2> xeneonOnly{};
    xeneonOnly[0].monitor = monitor;
    xeneonOnly[0].primary = true;
    xeneonOnly[1].monitor = RECT{2560, 0, 5120, 720};
    xeneonOnly[1].xeneon  = true;
    Check(SelectDockMonitor(selector, {}, xeneonOnly.data(), xeneonOnly.size(), fellBack) == 1 && ! fellBack,
          L"secondary is the XENEON when it is the only display that is not the primary",
          success);
    Check(! RedXeActions::ParseMonitorSelector("Secondary", false, selector) && ! RedXeActions::ParseMonitorSelector("second", false, selector),
          L"secondary is matched exactly",
          success);

    // First start without a XENEON: the bar is offered only after a discovery that found none, without `--settings`,
    // outside a remote session, and goes to the second screen when there is one.
    Check(DockFirstRunOffered(true, false, false, false) && ! DockFirstRunOffered(false, false, false, false) &&
              ! DockFirstRunOffered(true, true, false, false) && ! DockFirstRunOffered(true, false, true, false) &&
              ! DockFirstRunOffered(true, false, false, true),
          L"a failed discovery, a XENEON, a --settings file, or a remote session offers no first-run bar",
          success);
    Check(DockFirstRunMonitor(0) == kDockDefaultMonitor && DockFirstRunMonitor(1) == kDockDefaultMonitor && DockFirstRunMonitor(2) == kDockSecondaryMonitor &&
              DockFirstRunMonitor(4) == kDockSecondaryMonitor,
          L"a first-run bar goes to the second screen only when there is more than one display",
          success);

    // A display right above or below shares that edge when the two overlap along it; side by side or at a corner
    // they share none.
    const RECT below{0, 1440, 1920, 2520};
    Check(DockDisplayTouchesEdge(below, monitor, DockEdge::Top) && ! DockDisplayTouchesEdge(below, monitor, DockEdge::Bottom) &&
              DockDisplayTouchesEdge(monitor, below, DockEdge::Bottom) && ! DockDisplayTouchesEdge(monitor, below, DockEdge::Top),
          L"stacked displays share the edge between them",
          success);
    Check(DockDisplayTouchesEdge(monitor, RECT{2000, 1440, 3920, 2520}, DockEdge::Bottom) &&
              DockDisplayTouchesEdge(RECT{-1920, 0, 0, 1080}, RECT{-1920, -1080, 0, 0}, DockEdge::Top),
          L"a partly overlapping display below and one above at negative coordinates share the edge",
          success);
    Check(! DockDisplayTouchesEdge(monitor, RECT{2560, 0, 4480, 1080}, DockEdge::Top) &&
              ! DockDisplayTouchesEdge(monitor, RECT{2560, 0, 4480, 1080}, DockEdge::Bottom) &&
              ! DockDisplayTouchesEdge(monitor, RECT{2560, 1440, 4480, 2520}, DockEdge::Bottom) && ! DockDisplayTouchesEdge(monitor, below, DockEdge::Left),
          L"side-by-side displays, a corner, and a side edge share no horizontal edge",
          success);

    // The edge: a free screen edge, then one beside a taskbar, then one another display shares; the bottom on a tie.
    const RECT fullWork{0, 0, 2560, 1440};
    const RECT topTaskbarWork{0, 48, 2560, 1440};
    const RECT bothBarsWork{0, 48, 2560, 1392};
    const RECT leftTaskbarWork{62, 0, 2560, 1440};
    Check(DockFirstRunEdge(monitor, fullWork, false, false, false, false) == DockEdge::Bottom &&
              DockFirstRunEdge(monitor, leftTaskbarWork, false, false, false, false) == DockEdge::Bottom,
          L"a display without a taskbar on either horizontal edge takes the free bottom",
          success);
    Check(DockFirstRunEdge(monitor, work, false, false, false, false) == DockEdge::Top &&
              DockFirstRunEdge(monitor, topTaskbarWork, false, false, false, false) == DockEdge::Bottom,
          L"a visible taskbar trims the work area and the bar takes the free edge across from it",
          success);
    Check(DockFirstRunEdge(monitor, fullWork, false, true, false, false) == DockEdge::Top &&
              DockFirstRunEdge(monitor, fullWork, true, false, false, false) == DockEdge::Bottom,
          L"an auto-hiding taskbar holds its edge through its autohide registration",
          success);
    Check(DockFirstRunEdge(monitor, bothBarsWork, false, false, false, false) == DockEdge::Bottom &&
              DockFirstRunEdge(monitor, topTaskbarWork, false, true, false, false) == DockEdge::Bottom,
          L"with both edges taken the bar takes the bottom",
          success);
    Check(DockFirstRunEdge(below, below, false, false, true, false) == DockEdge::Bottom &&
              DockFirstRunEdge(below, RECT{0, 1440, 1920, 2472}, false, false, true, false) == DockEdge::Bottom &&
              DockFirstRunEdge(below, below, false, true, true, false) == DockEdge::Bottom,
          L"under another display the bar never takes the shared top, even beside its own taskbar",
          success);
    const RECT above{0, -1080, 1920, 0};
    Check(DockFirstRunEdge(above, above, false, false, false, true) == DockEdge::Top &&
              DockFirstRunEdge(above, RECT{0, -1080, 1920, -48}, false, false, false, true) == DockEdge::Top,
          L"over another display the bar takes the free top rather than the shared bottom",
          success);
    Check(DockFirstRunEdge(below, RECT{0, 1440, 1920, 2472}, false, false, true, true) == DockEdge::Bottom &&
              DockFirstRunEdge(below, RECT{0, 1488, 1920, 2520}, false, false, true, true) == DockEdge::Bottom,
          L"between two displays both edges are shared and the bar takes the bottom",
          success);
    Check(DockFirstRunEdge(secondary, RECT{-1920, -200, 0, 832}, false, false, false, false) == DockEdge::Top &&
              DockFirstRunEdge(secondary, RECT{-1920, -152, 0, 880}, false, false, false, false) == DockEdge::Bottom &&
              DockFirstRunEdge(secondary, secondary, false, false, false, false) == DockEdge::Bottom,
          L"the edge decision works at negative coordinates",
          success);

    // Explorer keeps reporting the autohide bar of a crashed or killed process on its edge; a window that no longer
    // exists holds nothing, so the first-run bar still takes that free bottom.
    wil::unique_hwnd autohideBar{CreateWindowExW(0, L"STATIC", L"autohide bar", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr)};
    const HWND bar             = autohideBar.get();
    const bool liveBarHolds    = DockAutohideBarHoldsEdge(bar);
    const DockEdge liveBarEdge = DockFirstRunEdge(monitor, fullWork, false, liveBarHolds, false, false);
    autohideBar.reset();
    Check(bar && liveBarHolds && liveBarEdge == DockEdge::Top && ! DockAutohideBarHoldsEdge(bar) && ! DockAutohideBarHoldsEdge(nullptr) &&
              DockFirstRunEdge(monitor, fullWork, false, DockAutohideBarHoldsEdge(bar), false, false) == DockEdge::Bottom,
          L"an autohide registration holds its edge only while its window exists",
          success);
}

// DisplayEnumeration.h: the one display walk behind the dock's monitor selection and the first-run bar. On this
// machine's displays it records what an EnumDisplayMonitors walk reports, in that order, so the display a first-run
// `secondary` is measured on is the one the selector resolves to at runtime; it skips a display it cannot read, stops
// at kMaximumDisplays, and counts a DPI it cannot read as 96 (EffectiveMonitorDpi, which the standard window reads
// too).
void TestDisplayEnumeration(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] display walk order, rectangles, and DPI\n";
    struct Walk final
    {
        std::array<HMONITOR, kMaximumDisplays> handles{};
        std::array<MONITORINFOEXW, kMaximumDisplays> info{};
        size_t count = 0;
    } walk;
    const auto collect = [](HMONITOR monitor, HDC, LPRECT, LPARAM data) noexcept -> BOOL
    {
        auto& target = *reinterpret_cast<Walk*>(data);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (target.count < target.info.size() && GetMonitorInfoW(monitor, &info))
        {
            target.handles[target.count] = monitor;
            target.info[target.count]    = info;
            ++target.count;
        }
        return TRUE;
    };
    DisplayEnumeration displays;
    EnumerateDisplays(displays);
    (void)EnumDisplayMonitors(nullptr, nullptr, collect, reinterpret_cast<LPARAM>(&walk));
    bool same = displays.count == walk.count;
    for (size_t index = 0; same && index < displays.count; ++index)
    {
        const DockMonitorCandidate& candidate = displays.candidates[index];
        const MONITORINFOEXW& expected        = walk.info[index];
        UINT dpiX                             = 0;
        UINT dpiY                             = 0;
        const UINT dpi = SUCCEEDED(GetDpiForMonitor(walk.handles[index], MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) && dpiX != 0 ? dpiX : USER_DEFAULT_SCREEN_DPI;
        same           = EqualRect(&candidate.monitor, &expected.rcMonitor) && EqualRect(&candidate.work, &expected.rcWork) &&
                         candidate.primary == ((expected.dwFlags & MONITORINFOF_PRIMARY) != 0) && candidate.dpi == dpi &&
                         EffectiveMonitorDpi(walk.handles[index]) == dpi && candidate.deviceName == expected.szDevice &&
                         candidate.deviceName.data() == displays.info[index].szDevice && ! candidate.xeneon && candidate.friendlyName.empty();
    }
    Check(same, L"the display walk records every display EnumDisplayMonitors reports, in its order", success);
    // The first-run selection over that walk: the primary for one display, a display that is not the primary for more.
    RedXeActions::MonitorSelector selector{};
    bool fellBack       = true;
    const size_t chosen = RedXeActions::ParseMonitorSelector(DockFirstRunMonitor(displays.count), false, selector)
                              ? SelectDockMonitor(selector, {}, displays.candidates.data(), displays.count, fellBack)
                              : SIZE_MAX;
    Check(displays.count == 0 || (chosen < displays.count && ! fellBack && displays.candidates[chosen].primary == (displays.count == 1)),
          L"the first-run monitor resolves over the walk to the primary alone or to the second screen",
          success);

    DisplayEnumeration bounded;
    bool continued = AppendDisplay(bounded, nullptr) && bounded.count == 0;
    for (size_t index = 0; walk.count > 0 && index < kMaximumDisplays; ++index)
    {
        continued = continued && AppendDisplay(bounded, walk.handles[0]);
    }
    Check(continued &&
              (walk.count == 0 || (bounded.count == kMaximumDisplays && ! AppendDisplay(bounded, walk.handles[0]) && bounded.count == kMaximumDisplays)),
          L"the display walk skips a display it cannot read and stops after its last slot",
          success);
    Check(EffectiveMonitorDpi(nullptr) == USER_DEFAULT_SCREEN_DPI, L"a DPI that cannot be read counts as 96", success);
}

// DockPlacement.h placement requests: a request heard while a placement runs (a display, work-area, DPI, or app-bar
// message sent during its shell calls) is recorded rather than dropped, the running placement makes one more pass for
// it with the recorded resize flags, and the extra passes stop at kDockMaximumExtraPlacementPasses.
void TestDockPlacementRequests(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock placement requests during a placement\n";
    DockPlacementRequests requests{};
    bool resize = false;
    Check(BeginDockPlacement(requests, false) && requests.placing, L"a request with no placement running places now", success);
    Check(! NextDockPlacementPass(requests, resize) && ! requests.placing, L"a pass with nothing recorded ends the placement", success);

    Check(BeginDockPlacement(requests, false), L"a second placement starts", success);
    Check(! BeginDockPlacement(requests, true) && ! BeginDockPlacement(requests, false) && requests.again,
          L"requests heard during a pass are recorded instead of run or dropped",
          success);
    resize = false;
    Check(NextDockPlacementPass(requests, resize) && resize && requests.placing && ! requests.again,
          L"the placement makes one more pass, resizing when any recorded request asked",
          success);
    Check(! NextDockPlacementPass(requests, resize) && ! requests.placing, L"an extra pass with nothing recorded ends the placement", success);

    Check(BeginDockPlacement(requests, true) && ! BeginDockPlacement(requests, false), L"a resizing placement records", success);
    resize = true;
    Check(
        NextDockPlacementPass(requests, resize) && ! resize, L"the extra pass resizes only for the recorded requests, not for the first pass's flag", success);
    (void)NextDockPlacementPass(requests, resize);

    // A request that every pass raises again (the pass's own move changing the DPI, say) is bounded.
    Check(BeginDockPlacement(requests, false), L"a looping placement starts", success);
    uint32_t passes = 1;
    for (uint32_t guard = 0; guard < 16; ++guard)
    {
        (void)BeginDockPlacement(requests, false);
        if (! NextDockPlacementPass(requests, resize))
        {
            break;
        }
        ++passes;
    }
    Check(passes == 1 + kDockMaximumExtraPlacementPasses && ! requests.placing && ! requests.again,
          L"a request every pass raises again stops after the extra-pass bound",
          success);
    Check(BeginDockPlacement(requests, false), L"a later request starts a fresh placement", success);
    (void)NextDockPlacementPass(requests, resize);
}

// DockPlacement.h app-bar registration: what each mode reserves (the whole bar, the autohide peek strip, or nothing),
// the strip proposed and re-trimmed for every edge with its clamped peek, the full bar grown from the strip the shell
// committed, and the message sequence PlanDockAppBar hands PlaceDockPass for each registration change. No sequence ever
// holds ABM_SETAUTOHIDEBAREX, and a pass that changes nothing reserved sends nothing.
void TestDockAppBarRegistration(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock app-bar registration and reservation\n";
    Check(kDockAppBarNew == ABM_NEW && kDockAppBarRemove == ABM_REMOVE && kDockAppBarQueryPos == ABM_QUERYPOS && kDockAppBarSetPos == ABM_SETPOS,
          L"the plan's messages are the shell's ABM values",
          success);
    Check(DockReservationFor(DockMode::Fixed, true) == DockReservation::Bar && DockReservationFor(DockMode::Fixed, false) == DockReservation::None &&
              DockReservationFor(DockMode::Autohide, true) == DockReservation::Strip && DockReservationFor(DockMode::Autohide, false) == DockReservation::Strip,
          L"a fixed bar reserves itself or nothing, and an autohide bar its strip whatever reserveWorkArea says",
          success);
    Check(DockReservedPixels(DockReservation::Bar, 270, 4) == 270 && DockReservedPixels(DockReservation::Strip, 270, 4) == 4 &&
              DockReservedPixels(DockReservation::None, 270, 4) == 0,
          L"the bar reserves its thickness, the strip its peek, an overlay nothing",
          success);

    // The strip proposal for every edge, at negative coordinates, and with the peek clamped to a thin bar.
    const RECT monitor{0, 0, 2560, 1440};
    const auto equals = [](const RECT& rect, LONG left, LONG top, LONG right, LONG bottom) noexcept
    { return rect.left == left && rect.top == top && rect.right == right && rect.bottom == bottom; };
    const LONG thicknessPx = DockThicknessPixels(180, 144);
    const LONG peekPx      = DockClampPeek(kDockDefaultPeekPixels, thicknessPx);
    Check(thicknessPx == 270 && peekPx == 4 &&
              equals(DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Top, thicknessPx, peekPx), 0, 0, 2560, 4) &&
              equals(DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Bottom, thicknessPx, peekPx), 0, 1436, 2560, 1440) &&
              equals(DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Left, thicknessPx, peekPx), 0, 0, 4, 1440) &&
              equals(DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Right, thicknessPx, peekPx), 2556, 0, 2560, 1440),
          L"an autohide bar proposes the monitor's outer peek pixels on every edge",
          success);
    Check(equals(DockReservationProposal(DockReservation::Bar, monitor, DockEdge::Bottom, thicknessPx, peekPx), 0, 1170, 2560, 1440) &&
              equals(DockReservationProposal(DockReservation::None, monitor, DockEdge::Bottom, thicknessPx, peekPx), 0, 0, 0, 0),
          L"a fixed reserving bar proposes its thickness and an overlay proposes nothing",
          success);
    const RECT secondary{-1920, -200, 0, 880};
    Check(equals(DockReservationProposal(DockReservation::Strip, secondary, DockEdge::Top, 180, 6), -1920, -200, 0, -194) &&
              equals(DockReservationProposal(DockReservation::Strip, secondary, DockEdge::Left, 180, 6), -1920, -200, -1914, 880),
          L"the strip proposal works at negative coordinates",
          success);
    const LONG thinBar     = DockThicknessPixels(kDockMinimumThicknessDips, 96);
    const LONG clampedPeek = DockClampPeek(kDockMaximumPeekPixels, thinBar);
    Check(clampedPeek == thinBar && DockRectEquals(DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Bottom, thinBar, clampedPeek),
                                                   DockReservationProposal(DockReservation::Bar, monitor, DockEdge::Bottom, thinBar, clampedPeek)),
          L"a peek wider than the bar reserves the clamped strip, never more than the bar",
          success);
    const LONG thickness96 = DockThicknessPixels(180, 96);
    Check(DockRectEquals(
              DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Bottom, thickness96, DockClampPeek(kDockDefaultPeekPixels, thickness96)),
              DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Bottom, thicknessPx, peekPx)),
          L"the strip is physical pixels: a DPI change keeps the same strip while the bar rescales",
          success);

    // The shell's answer: a taskbar on the strip's edge moves the strip beside it, a side taskbar shortens it, and the
    // re-trim keeps the peek depth. The full bar grows inward from the committed strip, so its hidden rectangle is the
    // reservation itself and the revealed bar lies over the work area.
    const RECT bottomQuery{0, 1436, 2560, 1392}; // ABM_QUERYPOS against a 48-pixel bottom taskbar
    const RECT bottomStrip = DockTrimToThickness(bottomQuery, DockEdge::Bottom, peekPx);
    const RECT bottomFull  = DockFullRectFromReserved(bottomStrip, DockEdge::Bottom, thicknessPx);
    Check(equals(bottomStrip, 0, 1388, 2560, 1392) && equals(bottomFull, 0, 1122, 2560, 1392) &&
              DockRectEquals(DockHiddenRect(bottomFull, DockEdge::Bottom, peekPx), bottomStrip),
          L"a bottom strip beside a bottom taskbar keeps its depth and the bar rises from it",
          success);
    const RECT topStrip = DockTrimToThickness(RECT{62, 0, 2560, 4}, DockEdge::Top, peekPx); // a 62-pixel left taskbar
    const RECT topFull  = DockFullRectFromReserved(topStrip, DockEdge::Top, thicknessPx);
    Check(equals(topFull, 62, 0, 2560, 270) && DockRectEquals(DockHiddenRect(topFull, DockEdge::Top, peekPx), topStrip),
          L"a top strip shortened by a side taskbar keeps that span when it reveals",
          success);
    bool everyEdge = true;
    for (const DockEdge edge : {DockEdge::Top, DockEdge::Bottom, DockEdge::Left, DockEdge::Right})
    {
        const RECT edgeStrip = DockReservationProposal(DockReservation::Strip, secondary, edge, thicknessPx, peekPx);
        const RECT edgeFull  = DockFullRectFromReserved(edgeStrip, edge, thicknessPx);
        const RECT edgeBar   = DockReservationProposal(DockReservation::Bar, secondary, edge, thicknessPx, peekPx);
        everyEdge = everyEdge && DockCrossPixels(edgeFull, edge) == thicknessPx && DockRectEquals(DockHiddenRect(edgeFull, edge, peekPx), edgeStrip) &&
                    DockRectEquals(DockFullRectFromReserved(edgeBar, edge, thicknessPx), edgeBar);
    }
    Check(everyEdge, L"on every edge the collapsed bar is the reserved strip and a reserved bar is its own full rectangle", success);

    // The message sequences. A plan never holds ABM_SETAUTOHIDEBAREX.
    const auto sequence = [](const DockAppBarPlan& plan, std::initializer_list<DWORD> expected) noexcept
    {
        if (plan.count != expected.size())
        {
            return false;
        }
        size_t index = 0;
        for (const DWORD message : expected)
        {
            if (plan.messages[index] != message || plan.messages[index] == ABM_SETAUTOHIDEBAREX)
            {
                return false;
            }
            ++index;
        }
        return true;
    };
    // The record PlaceDockPass keeps after it sends a plan whose ABM_NEW the shell accepts.
    const auto send = [](DockAppBarState& state,
                         const DockAppBarPlan& plan,
                         DockReservation reservation,
                         DockEdge edge,
                         const RECT& proposal,
                         UINT dpi,
                         const RECT& committed) noexcept
    {
        for (size_t index = 0; index < plan.count; ++index)
        {
            if (plan.messages[index] == ABM_REMOVE)
            {
                state = DockAppBarState{};
            }
            else if (plan.messages[index] == ABM_NEW)
            {
                state            = DockAppBarState{};
                state.registered = true;
            }
            else if (plan.messages[index] == ABM_SETPOS)
            {
                DockAppBarCommitted(state, reservation, edge, proposal, dpi, committed);
            }
        }
    };
    const RECT strip = DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Bottom, thicknessPx, peekPx);
    DockAppBarState state{};
    DockAppBarPlan plan = PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, strip, 144, false);
    Check(sequence(plan, {ABM_NEW, ABM_QUERYPOS, ABM_SETPOS}),
          L"a first autohide placement registers, queries, and sets its strip, without ABM_SETAUTOHIDEBAREX",
          success);
    send(state, plan, DockReservation::Strip, DockEdge::Bottom, strip, 144, strip);
    Check(
        state.registered && state.reservation == DockReservation::Strip && DockRectEquals(state.reserved, strip), L"the committed strip is recorded", success);
    const RECT draggedStrip = DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Bottom, 360, DockClampPeek(kDockDefaultPeekPixels, 360));
    Check(sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, strip, 144, false), {}) &&
              sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, draggedStrip, 144, false), {}),
          L"a placement that changes nothing reserved (a reload of the delays, a thicker bar) sends nothing",
          success);
    Check(sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, strip, 144, true), {ABM_QUERYPOS, ABM_SETPOS}),
          L"after ABN_POSCHANGED, ABN_STATECHANGE, or a display change the strip is queried and set again",
          success);
    const RECT topProposal = DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Top, thicknessPx, peekPx);
    const RECT movedStrip  = DockReservationProposal(DockReservation::Strip, secondary, DockEdge::Bottom, thicknessPx, peekPx);
    const RECT widerStrip  = DockReservationProposal(DockReservation::Strip, monitor, DockEdge::Bottom, thicknessPx, 8);
    Check(sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Top, topProposal, 144, false), {ABM_QUERYPOS, ABM_SETPOS}) &&
              sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, movedStrip, 144, false), {ABM_QUERYPOS, ABM_SETPOS}) &&
              sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, strip, 96, false), {ABM_QUERYPOS, ABM_SETPOS}) &&
              sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, widerStrip, 144, false), {ABM_QUERYPOS, ABM_SETPOS}),
          L"an edge, monitor, DPI, or peek change moves the reservation without registering again",
          success);

    // autohide <-> fixed: a reserving bar takes over the registration; dropping to an overlay gives the area back.
    const RECT bar = DockReservationProposal(DockReservation::Bar, monitor, DockEdge::Bottom, thicknessPx, peekPx);
    plan           = PlanDockAppBar(state, DockReservation::Bar, DockEdge::Bottom, bar, 144, false);
    Check(sequence(plan, {ABM_QUERYPOS, ABM_SETPOS}), L"autohide to a fixed reserving bar reserves the whole bar", success);
    send(state, plan, DockReservation::Bar, DockEdge::Bottom, bar, 144, bar);
    Check(sequence(PlanDockAppBar(state, DockReservation::Bar, DockEdge::Bottom, bar, 144, false), {}) &&
              sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, strip, 144, false), {ABM_QUERYPOS, ABM_SETPOS}),
          L"a placed reserving bar sends nothing, and back to autohide it reserves the strip only",
          success);
    plan = PlanDockAppBar(state, DockReservation::None, DockEdge::Bottom, RECT{}, 144, false);
    Check(sequence(plan, {ABM_REMOVE, ABM_NEW}), L"a fixed overlay removes the reservation and registers again, reserving nothing", success);
    send(state, plan, DockReservation::None, DockEdge::Bottom, RECT{}, 144, RECT{});
    Check(state.registered && state.reservation == DockReservation::None &&
              sequence(PlanDockAppBar(state, DockReservation::None, DockEdge::Top, RECT{}, 144, true), {}),
          L"a registered overlay sends nothing, even after a shell change",
          success);
    plan = PlanDockAppBar(state, DockReservation::Strip, DockEdge::Bottom, strip, 144, false);
    Check(sequence(plan, {ABM_QUERYPOS, ABM_SETPOS}), L"an overlay switched to autohide reserves its strip", success);
    send(state, plan, DockReservation::Strip, DockEdge::Bottom, strip, 144, strip);
    Check(sequence(PlanDockAppBar(state, DockReservation::None, DockEdge::Bottom, RECT{}, 144, false), {ABM_REMOVE, ABM_NEW}),
          L"autohide to a fixed overlay gives the strip back",
          success);

    // The dock becoming the standard window, a session end, and TaskbarCreated remove the registration
    // (UnregisterDockAppBar resets the record); the next dock placement registers and reserves from scratch.
    state = DockAppBarState{};
    Check(sequence(PlanDockAppBar(state, DockReservation::Strip, DockEdge::Top, topProposal, 144, false), {ABM_NEW, ABM_QUERYPOS, ABM_SETPOS}) &&
              sequence(PlanDockAppBar(state, DockReservation::Bar, DockEdge::Bottom, bar, 144, false), {ABM_NEW, ABM_QUERYPOS, ABM_SETPOS}) &&
              sequence(PlanDockAppBar(state, DockReservation::None, DockEdge::Bottom, RECT{}, 144, false), {ABM_NEW}),
          L"an unregistered bar registers first and then reserves what its row reserves",
          success);
}

// NoticeWindow.h: the settings-error and action-notice windows are centred on the RedXe window (a dock's full bar, not
// its peek strip) and kept inside the work area, so no bar edge puts the caption, the text, or OK off-screen; their
// controls are laid out in the client area that is left.
void TestNoticeWindowPlacement(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] notice window placement\n";
    const auto inside = [](const RECT& rect, const RECT& area) noexcept
    { return rect.left >= area.left && rect.top >= area.top && rect.right <= area.right && rect.bottom <= area.bottom; };
    const auto fullSize = [](const RECT& rect) noexcept
    { return rect.right - rect.left == kNoticeWindowWidth && rect.bottom - rect.top == kNoticeWindowHeight; };

    const RECT wide{0, 0, 3840, 2100};
    const RECT titled = NoticeWindowRect(RECT{100, 100, 2660, 820}, wide, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(titled.left == 1080 && titled.top == 320 && fullSize(titled), L"a window inside its work area keeps the notice centred on it", success);

    const RECT work{0, 0, 1920, 1040}; // 40-pixel taskbar at the bottom
    const RECT topStrip = NoticeWindowRect(RECT{0, 0, 1920, 4}, work, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(topStrip.top == 0 && topStrip.left == 660 && fullSize(topStrip) && inside(topStrip, work),
          L"a collapsed top strip no longer puts the caption above the screen",
          success);
    const RECT topBar = NoticeWindowRect(RECT{0, 0, 1920, 180}, work, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(topBar.top == 0 && inside(topBar, work), L"a thin top bar keeps the caption on the screen", success);
    const RECT bottomStrip = NoticeWindowRect(RECT{0, 1036, 1920, 1040}, work, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(bottomStrip.bottom == 1040 && fullSize(bottomStrip), L"a collapsed bottom strip keeps the OK button above the work-area edge", success);
    const RECT rightBar = NoticeWindowRect(RECT{1740, 0, 1920, 1040}, work, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(rightBar.right == 1920 && rightBar.left == 1320 && inside(rightBar, work), L"a right bar keeps the close box and OK on the screen", success);
    const RECT leftBar = NoticeWindowRect(RECT{0, 0, 180, 1040}, work, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(leftBar.left == 0 && inside(leftBar, work), L"a left bar keeps the start of every line on the screen", success);

    const RECT secondary{-1920, -200, 0, 880}; // off-origin secondary display at negative coordinates
    const RECT secondaryStrip = NoticeWindowRect(RECT{-1920, -200, 0, -196}, secondary, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(secondaryStrip.left == -1260 && secondaryStrip.top == -200 && inside(secondaryStrip, secondary), L"placement works at negative coordinates", success);

    const RECT smallWork{0, 0, 500, 200};
    const RECT cut = NoticeWindowRect(RECT{0, 0, 500, 4}, smallWork, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(EqualRect(&cut, &smallWork) != FALSE, L"a work area smaller than the notice cuts it to the work area", success);
    const RECT unclamped = NoticeWindowRect(RECT{0, 0, 1920, 4}, RECT{}, kNoticeWindowWidth, kNoticeWindowHeight);
    Check(unclamped.top == -138 && fullSize(unclamped), L"an empty work area leaves the centred rectangle", success);

    // The controls follow the client area (NoticeControlsForClient), which the caption and frame shrink and a cut
    // window shrinks further: OK stays whole in the bottom-right corner and the text fills the client above it.
    const auto laidOut = [](LONG clientWidth, LONG clientHeight) noexcept
    {
        const NoticeControlLayout layout = NoticeControlsForClient(clientWidth, clientHeight);
        const RECT& text                 = layout.text;
        const RECT& button               = layout.button;
        const LONG width                 = std::max(clientWidth, kNoticeMinimumClientWidth);
        const LONG height                = std::max(clientHeight, kNoticeMinimumClientHeight);
        return text.left == kNoticeMarginX && text.top == kNoticeMarginTop && text.right == width - kNoticeMarginX &&
               text.bottom - text.top >= kNoticeMinimumTextHeight && text.bottom + kNoticeButtonGap == button.top && button.left >= 0 && button.top >= 0 &&
               button.right - button.left == kNoticeButtonWidth && button.bottom - button.top == kNoticeButtonHeight &&
               button.right == width - kNoticeMarginX && button.bottom == height - kNoticeMarginBottom;
    };
    const NoticeControlLayout full = NoticeControlsForClient(586, 249); // a 600x280 notice with caption and frame
    Check(laidOut(586, 249) && full.text.bottom - full.text.top == 169 && full.button.top == 201 && full.button.right == 562,
          L"a full-size notice keeps the text block and OK where the fixed layout had them",
          success);
    const NoticeControlLayout cutClient = NoticeControlsForClient(486, 169); // a 500x200 notice, cut by its work area
    Check(laidOut(486, 169) && cutClient.button.bottom <= 169 && cutClient.button.right <= 486 && cutClient.text.bottom < cutClient.button.top,
          L"a cut notice keeps OK inside its client and the text above it instead of clipping both",
          success);
    const NoticeControlLayout tiny = NoticeControlsForClient(40, 10);
    Check(laidOut(40, 10) && laidOut(0, 0) && laidOut(-5, -5) && tiny.button.left == kNoticeMarginX &&
              tiny.text.bottom - tiny.text.top == kNoticeMinimumTextHeight,
          L"a client below the minimum is laid out at the minimum, never at a negative coordinate",
          success);
}

// DockPlacement.h autohide slide: the duration share of a partial travel, the eased visible thickness of a reveal and
// a hide, and the dashboard translation that makes top and left bars lead with their inner edge.
void TestDockSlidePolicy(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock autohide slide\n";
    Check(DockCrossPixels(RECT{0, 900, 1920, 1080}, DockEdge::Bottom) == 180 && DockCrossPixels(RECT{-1920, 0, -1680, 1032}, DockEdge::Left) == 240,
          L"the cross size is the height of a top or bottom bar and the width of a side bar",
          success);

    // A whole travel takes the setting, a partial one its share, and 0 or no distance means one step.
    Check(DockSlideDurationMilliseconds(200, 4, 540, 4, 540) == 200 && DockSlideDurationMilliseconds(200, 540, 4, 4, 540) == 200 &&
              DockSlideDurationMilliseconds(200, 272, 540, 4, 540) == 100 && DockSlideDurationMilliseconds(1000, 300, 4, 4, 540) == 552,
          L"a slide takes the share of the setting its distance is of the whole travel",
          success);
    Check(DockSlideDurationMilliseconds(0, 4, 540, 4, 540) == 0 && DockSlideDurationMilliseconds(200, 540, 540, 4, 540) == 0 &&
              DockSlideDurationMilliseconds(200, 4, 4, 4, 4) == 0 && DockSlideDurationMilliseconds(200, 539, 540, 4, 540) == 1 &&
              DockSlideDurationMilliseconds(200, -100, 900, 4, 540) == 200,
          L"no animation, no distance, or no travel is one step; a tiny slide lasts at least 1 ms",
          success);

    // A reveal eases out of the edge and a hide eases in; both start and end exactly and never overshoot.
    Check(DockSlideVisiblePixels(4, 540, 0.0f, true) == 4 && DockSlideVisiblePixels(4, 540, 1.0f, true) == 540 &&
              DockSlideVisiblePixels(540, 4, 0.0f, false) == 540 && DockSlideVisiblePixels(540, 4, 1.0f, false) == 4 &&
              DockSlideVisiblePixels(4, 540, -1.0f, true) == 4 && DockSlideVisiblePixels(4, 540, 2.0f, true) == 540,
          L"a slide starts and ends at its sizes and clamps its progress",
          success);
    Check(DockSlideVisiblePixels(4, 540, 0.5f, true) == 473 && DockSlideVisiblePixels(540, 4, 0.5f, false) == 473,
          L"halfway through, a reveal has covered 7/8 of its travel and a hide 1/8",
          success);
    bool monotonic      = true;
    LONG previousReveal = 0;
    LONG previousHide   = 541;
    for (int step = 0; step <= 20; ++step)
    {
        const float t     = static_cast<float>(step) / 20.0f;
        const LONG reveal = DockSlideVisiblePixels(4, 540, t, true);
        const LONG hide   = DockSlideVisiblePixels(540, 4, t, false);
        monotonic         = monotonic && reveal >= previousReveal && hide <= previousHide && reveal >= 4 && reveal <= 540 && hide >= 4 && hide <= 540;
        previousReveal    = reveal;
        previousHide      = hide;
    }
    Check(monotonic, L"a slide moves one way and stays between the strip and the full bar", success);

    // Top and left bars are translated back by the hidden part; bottom and right bars need no translation because
    // DXGI_SCALING_NONE keeps the buffer's top-left at the window's moving inner edge.
    const POINT top     = DockSlideContentOffset(DockEdge::Top, 540, 140);
    const POINT left    = DockSlideContentOffset(DockEdge::Left, 240, 40);
    const POINT bottom  = DockSlideContentOffset(DockEdge::Bottom, 540, 140);
    const POINT right   = DockSlideContentOffset(DockEdge::Right, 240, 40);
    const POINT settled = DockSlideContentOffset(DockEdge::Top, 540, 540);
    const POINT over    = DockSlideContentOffset(DockEdge::Left, 240, 300);
    Check(top.x == 0 && top.y == -400 && left.x == -200 && left.y == 0 && bottom.x == 0 && bottom.y == 0 && right.x == 0 && right.y == 0 && settled.y == 0 &&
              over.x == 0,
          L"top and left bars are translated by the hidden part, bottom and right bars never",
          success);
}

// DockPlacement.h on a collapsed or sliding autohide bar: one clamped peek strip, the dashboard canvas every host-side
// layout uses, a page or widget change revealing the bar, the settle shift that keeps a press on the tile it was aimed
// at, where a press or a wheel goes, and the full-screen yield that ignores a maximized window's frame overhang.
void TestDockCollapsedBarPolicy(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock collapsed and sliding bar policy\n";
    // One peek strip: the setting, at least 1 pixel and never more than the bar it belongs to.
    Check(DockClampPeek(4, 540) == 4 && DockClampPeek(64, 540) == 64 && DockClampPeek(64, 32) == 32 && DockClampPeek(0, 540) == 1 && DockClampPeek(4, 0) == 1,
          L"the peek strip is the setting clamped to 1 pixel and to the full bar",
          success);
    const RECT monitor{0, 0, 2560, 1440};
    const RECT thinBar{0, 1360, 2560, 1392}; // a 32-pixel bottom bar above a 48-pixel taskbar
    const LONG thinPeek   = DockClampPeek(64, DockCrossPixels(thinBar, DockEdge::Bottom));
    const RECT thinHidden = DockHiddenRect(thinBar, DockEdge::Bottom, thinPeek);
    MINMAXINFO thinInfo{};
    DockMinMaxInfo(monitor, DockEdge::Bottom, thinPeek, true, thinBar, thinInfo);
    Check(EqualRect(&thinHidden, &thinBar) != FALSE && thinInfo.ptMinTrackSize.y == 32,
          L"a 64-pixel peek on a 32-pixel bar hides to the bar itself, for the window and MINMAXINFO alike",
          success);

    // The dashboard canvas: a placed dock is laid out on its full bar whatever part of it the window shows.
    const RECT fullBottom{0, 852, 2560, 1392};
    const SIZE stripCanvas    = DockDashboardCanvas(true, fullBottom, SIZE{2560, 4});
    const SIZE slidingCanvas  = DockDashboardCanvas(true, fullBottom, SIZE{2560, 270});
    const SIZE titledCanvas   = DockDashboardCanvas(false, fullBottom, SIZE{1280, 360});
    const SIZE unplacedCanvas = DockDashboardCanvas(true, RECT{}, SIZE{2560, 4});
    Check(stripCanvas.cx == 2560 && stripCanvas.cy == 540 && slidingCanvas.cx == 2560 && slidingCanvas.cy == 540 && titledCanvas.cx == 1280 &&
              titledCanvas.cy == 360 && unplacedCanvas.cx == 2560 && unplacedCanvas.cy == 4,
          L"a dock's canvas is its full bar, collapsed or sliding; the standard kinds and an unplaced dock keep the "
          L"client",
          success);

    // A page or widget change on the strip reveals at once and pins nothing: its own settle or raise holds the bar.
    using S = DockRevealState;
    using E = DockRevealEvent;
    const DockHolds none{};
    DockHolds settling{};
    settling.captureActive = true;
    DockHolds raised{};
    raised.widgetRaised = true;
    Check(NextDockRevealState(S::Hidden, E::PageOrWidgetChange, none, 150, 800) == S::Revealed &&
              NextDockRevealState(S::RevealPending, E::PageOrWidgetChange, none, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::PageOrWidgetChange, none, 150, 800) == S::Revealed,
          L"a page or widget change on the strip reveals the bar at once, without the dwell",
          success);
    Check(NextDockRevealState(S::Revealed, E::HoldsChanged, settling, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::HoldsChanged, raised, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::HoldsChanged, none, 150, 800) == S::HidePending,
          L"the change's page settle or raise then holds the bar, and the hide delay starts once no hold is left",
          success);

    // The settle shift: a settled client point plus the shift is the dashboard point that was on screen under it.
    const POINT topShift     = DockSettleShift(DockEdge::Top, 540, 314);
    const POINT bottomShift  = DockSettleShift(DockEdge::Bottom, 540, 270);
    const POINT leftShift    = DockSettleShift(DockEdge::Left, 240, 40);
    const POINT rightShift   = DockSettleShift(DockEdge::Right, 240, 40);
    const POINT settledShift = DockSettleShift(DockEdge::Top, 540, 540);
    const POINT noShift      = DockSettleShift(DockEdge::None, 540, 4);
    Check(topShift.x == 0 && topShift.y == 226 && bottomShift.x == 0 && bottomShift.y == -270 && leftShift.x == 200 && leftShift.y == 0 &&
              rightShift.x == -200 && rightShift.y == 0 && settledShift.y == 0 && noShift.x == 0 && noShift.y == 0,
          L"the settle shift undoes a top or left translation and a bottom or right origin move by the hidden part",
          success);
    const POINT topOffset  = DockSlideContentOffset(DockEdge::Top, 540, 314);
    const POINT leftOffset = DockSlideContentOffset(DockEdge::Left, 240, 40);
    Check(topShift.y == -topOffset.y && leftShift.x == -leftOffset.x, L"for a top or left bar the shift is exactly the translation the settle drops", success);

    // Where a press or a wheel goes.
    using R = DockInputRoute;
    Check(DockRouteInput(DockInput::Wheel, true, false) == R::Drop && DockRouteInput(DockInput::Wheel, true, true) == R::Drop,
          L"a wheel on the strip or on a bar sliding out is dropped",
          success);
    Check(DockRouteInput(DockInput::Press, true, false) == R::RevealOnly && DockRouteInput(DockInput::Press, true, true) == R::RevealOnly,
          L"a press on the strip or on a bar sliding out only reveals the bar",
          success);
    Check(DockRouteInput(DockInput::Press, false, true) == R::SettleShifted && DockRouteInput(DockInput::Wheel, false, true) == R::Dashboard,
          L"on a bar sliding in a press settles with the shift and a wheel reaches the tile under it",
          success);
    Check(DockRouteInput(DockInput::Press, false, false) == R::Dashboard && DockRouteInput(DockInput::Wheel, false, false) == R::Dashboard,
          L"a settled bar, a fixed bar, and the standard kinds route input as any window",
          success);

    // Full-screen yield on a taskbar-less display, whose work area is the whole monitor.
    const RECT dockMonitor{2560, 0, 4480, 1080};
    const RECT overhang{2552, -8, 4488, 1088};
    Check(DockForegroundCoversMonitor(dockMonitor, dockMonitor, false), L"a full-screen window covering the bar's monitor puts the bar beneath it", success);
    Check(! DockForegroundCoversMonitor(overhang, dockMonitor, true), L"a maximized captioned window's resize-border overhang is not full screen", success);
    Check(DockForegroundCoversMonitor(overhang, dockMonitor, false), L"a captionless window covering the monitor counts, maximized or not", success);
    Check(! DockForegroundCoversMonitor(RECT{0, 0, 2560, 1440}, dockMonitor, false) &&
              DockForegroundCoversMonitor(RECT{0, 0, 4480, 1440}, dockMonitor, false) &&
              ! DockForegroundCoversMonitor(RECT{2560, 0, 4480, 1040}, dockMonitor, false) && ! DockForegroundCoversMonitor(dockMonitor, RECT{}, false),
          L"another monitor's window or a partial cover does not count, a window spanning both does, no monitor never",
          success);
}

// A press during a reveal slide reaches the tile the user saw (slide-tray#2, #19), and a raise on a collapsed bar is
// laid out on the full bar (dock-switch#21): tiles are hit on the dashboard canvas with the slide's translation, never
// squeezed into the partly open window, and a press that settles the slide keeps DockSettleShift.
void TestDockCanvasHitTesting(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock canvas hit testing during a slide and on a collapsed bar\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"rows":[{"plugin":"builtin.matrix-rain"},{"plugin":"builtin.desk-clock"}]}]})json";
    constexpr UINT barWidth  = 1280;
    constexpr UINT barHeight = 540;
    AttachedHostWindow window;
    HRESULT result = window.Initialize(barWidth, barHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), barWidth, barHeight, window.Dpi(), false);
    }
    Check(SUCCEEDED(result) && dashboard.WidgetCount() == 2, L"a two-row bar page initializes", success);
    if (FAILED(result))
    {
        return;
    }
    const auto hit = [&dashboard](POINT point, UINT width, UINT height) noexcept -> size_t
    {
        const std::array<RECT, 2> bounds{dashboard.PixelBoundsAt(0, width, height), dashboard.PixelBoundsAt(1, width, height)};
        return HitTestTopmostWidget(point, bounds.data(), bounds.size());
    };
    const RECT upper = dashboard.PixelBoundsAt(0, barWidth, barHeight);
    const RECT lower = dashboard.PixelBoundsAt(1, barWidth, barHeight);
    Check(upper.top == 0 && upper.bottom == 270 && lower.top == 270 && lower.bottom == 540, L"the two rows split the 540-pixel bar at 270", success);

    // Bottom bar halfway through a reveal: the window is the outer 270 rows and shows dashboard rows 0..270.
    const POINT seenBottom{640, 269};
    Check(hit(seenBottom, barWidth, barHeight) == 0 && hit(seenBottom, barWidth, 270) == 1,
          L"mid-slide the canvas hits the upper tile on screen, where the client size hit the hidden lower one",
          success);
    // The settle grows the window up by the hidden 270, so the same screen point is client row 539.
    const POINT settledBottom{seenBottom.x, seenBottom.y + 270};
    const POINT bottomShift = DockSettleShift(DockEdge::Bottom, barHeight, 270);
    Check(hit(settledBottom, barWidth, barHeight) == 1 &&
              hit(POINT{settledBottom.x + bottomShift.x, settledBottom.y + bottomShift.y}, barWidth, barHeight) == 0,
          L"after the settle a bottom bar's press keeps the upper tile only with the shift",
          success);

    // Top bar at 314 of 540 rows: the dashboard is translated up by the hidden 226, so client row 250 shows row 476.
    Check(SUCCEEDED(dashboard.SetSlideOffset(DockSlideContentOffset(DockEdge::Top, barHeight, 314))), L"the top bar's slide translates the page", success);
    const POINT seenTop{640, 250};
    Check(hit(seenTop, barWidth, barHeight) == 1, L"mid-slide a top bar's client point hits the translated lower tile", success);
    Check(SUCCEEDED(dashboard.SetSlideOffset(POINT{})), L"the settle drops the translation", success);
    const POINT topShift = DockSettleShift(DockEdge::Top, barHeight, 314);
    Check(hit(seenTop, barWidth, barHeight) == 0 && hit(POINT{seenTop.x + topShift.x, seenTop.y + topShift.y}, barWidth, barHeight) == 1,
          L"after the settle a top bar's press keeps the lower tile only with the shift",
          success);

    // widget.raise on the collapsed bar, whose window is a 4-pixel strip: on the canvas the overlay spans the bar's
    // full height; on the strip the same raise is still allowed but would be 4 pixels tall.
    const SIZE canvas              = DockDashboardCanvas(true, RECT{0, 852, 1280, 1392}, SIZE{1280, 4});
    const UINT canvasWidth         = static_cast<UINT>(canvas.cx);
    const UINT canvasHeight        = static_cast<UINT>(canvas.cy);
    const RECT canvasTile          = dashboard.PixelBoundsAt(0, canvasWidth, canvasHeight);
    const RaisedLayout canvasRaise = MakeRaisedLayout(canvasWidth, canvasHeight, RedXeRaisedExtentHalf, window.Dpi(), &canvasTile);
    const RECT stripTile           = dashboard.PixelBoundsAt(0, barWidth, 4);
    const RaisedLayout stripRaise  = MakeRaisedLayout(barWidth, 4, RedXeRaisedExtentHalf, window.Dpi(), &stripTile);
    Check(CanRaiseWidget(canvasTile, canvasWidth, canvasHeight, RedXeRaisedExtentHalf) && canvasRaise.content.top == 0 &&
              canvasRaise.content.bottom == static_cast<LONG>(barHeight) && CanRaiseWidget(stripTile, barWidth, 4, RedXeRaisedExtentHalf) &&
              stripRaise.content.bottom == 4,
          L"a raise on a collapsed bar is laid out on its full bar, not in the strip that would also accept it",
          success);
    dashboard.Shutdown();
}

// DashboardHost::SetSlideOffset after a native container failed to move (slide-tray#15): the next call moves the
// containers again even with the same offset, so the zero offset that ends a dock slide retries a failed last step.
// The container is destroyed behind the host here, so every move fails and every call reports it.
void TestDashboardSlideOffsetRetry(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock slide offset retries a failed native container move\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"rows":[{"plugin":"builtin.rotating-triangle"},{"plugin":"builtin.gdi-orbit"}]}]})json";
    constexpr UINT barWidth  = 1280;
    constexpr UINT barHeight = 540;
    AttachedHostWindow window;
    HRESULT result = window.Initialize(barWidth, barHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), barWidth, barHeight, window.Dpi(), false);
    }
    const HWND container = SUCCEEDED(result) ? GetWindow(window.Get(), GW_CHILD) : nullptr;
    Check(SUCCEEDED(result) && dashboard.WindowWidgetAt(1) != nullptr && container != nullptr, L"a bar page with a native container initializes", success);
    if (FAILED(result) || ! container)
    {
        dashboard.Shutdown();
        return;
    }
    // The container's rectangle in the host's client coordinates, empty when it cannot be read.
    const auto containerBounds = [&window, container]() noexcept -> RECT
    {
        RECT bounds{};
        if (! GetWindowRect(container, &bounds))
        {
            return RECT{};
        }
        MapWindowPoints(HWND_DESKTOP, window.Get(), reinterpret_cast<POINT*>(&bounds), 2);
        return bounds;
    };
    // `bounds` is `settled` moved by `offset`, at the same size.
    const auto movedBy = [](const RECT& bounds, const RECT& settled, POINT offset) noexcept
    {
        RECT expected = settled;
        OffsetRect(&expected, offset.x, offset.y);
        return ! IsRectEmpty(&settled) && EqualRect(&bounds, &expected) != FALSE;
    };
    const RECT settled = containerBounds();
    Check(settled.top == 270 && settled.bottom == 540, L"the native container settles in the lower row", success);
    // A top bar halfway through its slide translates the page up, a left bar's to the left; the container moves with
    // the GPU tiles by the hidden part and keeps its size.
    const POINT topSlide  = DockSlideContentOffset(DockEdge::Top, static_cast<LONG>(barHeight), 450);
    const POINT leftSlide = DockSlideContentOffset(DockEdge::Left, static_cast<LONG>(barWidth), 1160);
    Check(topSlide.x == 0 && topSlide.y == -90 && SUCCEEDED(dashboard.SetSlideOffset(topSlide)) && movedBy(containerBounds(), settled, topSlide),
          L"a top bar's slide moves the native container up with the page, at its size",
          success);
    Check(leftSlide.x == -120 && leftSlide.y == 0 && SUCCEEDED(dashboard.SetSlideOffset(leftSlide)) && movedBy(containerBounds(), settled, leftSlide),
          L"a left bar's slide moves the native container left with the page, at its size",
          success);
    Check(SUCCEEDED(dashboard.SetSlideOffset(POINT{})) && movedBy(containerBounds(), settled, POINT{}),
          L"the zero offset that ends a slide puts the container back where it settled",
          success);

    Check(DestroyWindow(container) != FALSE, L"the test destroys the container behind the host", success);
    const HRESULT moved      = dashboard.SetSlideOffset(POINT{0, -90});
    const HRESULT retried    = dashboard.SetSlideOffset(POINT{0, -90});
    const HRESULT reset      = dashboard.SetSlideOffset(POINT{});
    const HRESULT resetAgain = dashboard.SetSlideOffset(POINT{});
    Check(FAILED(moved) && FAILED(retried), L"a failed move is retried by a call with the same offset", success);
    Check(FAILED(reset) && FAILED(resetAgain) && dashboard.SlideOffset().x == 0 && dashboard.SlideOffset().y == 0,
          L"the zero offset that ends a slide keeps retrying, and the offset the renderer reads is recorded",
          success);
    dashboard.Shutdown();
}

// TrayIcon.h: the shell's notification-icon callbacks (NOTIFYICON_VERSION_4 events) as a pure table, including the
// guard that keeps one keystroke or a quick second double-click from starting two editors.
void TestTrayIconPolicy(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] notification-area icon callbacks\n";
    using A = TrayIconAction;
    Check(TrayIconActionFor(WM_LBUTTONDBLCLK, 10'000, 0, 500) == A::EditSettings && TrayIconActionFor(NIN_KEYSELECT, 10'000, 0, 500) == A::EditSettings,
          L"a double-click, or Enter or Space on the icon, edits the settings",
          success);
    Check(TrayIconActionFor(WM_CONTEXTMENU, 10'000, 0, 500) == A::ShowMenu && TrayIconActionFor(WM_CONTEXTMENU, 10'100, 10'000, 500) == A::ShowMenu,
          L"the context-menu request opens the menu, also right after an edit",
          success);
    Check(TrayIconActionFor(NIN_SELECT, 10'000, 0, 500) == A::None && TrayIconActionFor(WM_LBUTTONDOWN, 10'000, 0, 500) == A::None &&
              TrayIconActionFor(WM_LBUTTONUP, 10'000, 0, 500) == A::None && TrayIconActionFor(WM_RBUTTONUP, 10'000, 0, 500) == A::None &&
              TrayIconActionFor(WM_MOUSEMOVE, 10'000, 0, 500) == A::None && TrayIconActionFor(NIN_POPUPOPEN, 10'000, 0, 500) == A::None &&
              TrayIconActionFor(NIN_BALLOONUSERCLICK, 10'000, 0, 500) == A::None,
          L"single clicks, hover, and balloon events do nothing",
          success);
    Check(TrayIconActionFor(NIN_KEYSELECT, 10'010, 10'000, 500) == A::None && TrayIconActionFor(WM_LBUTTONDBLCLK, 10'499, 10'000, 500) == A::None &&
              TrayIconActionFor(WM_LBUTTONDBLCLK, 10'500, 10'000, 500) == A::EditSettings &&
              TrayIconActionFor(NIN_KEYSELECT, 20'000, 10'000, 500) == A::EditSettings,
          L"an edit within the double-click time of the previous one is dropped",
          success);
    Check(TrayIconActionFor(WM_LBUTTONDBLCLK, 5'000, 10'000, 500) == A::EditSettings, L"a tick earlier than the previous edit never blocks an edit", success);
    Check(static_cast<UINT>(TrayCommand::EditSettings) != 0 && static_cast<UINT>(TrayCommand::Exit) != 0 && TrayCommand::EditSettings != TrayCommand::Exit,
          L"menu commands are non-zero, so a dismissed menu selects nothing",
          success);
    Check(TrayIconAddRetryDelayMilliseconds(0) == 1000 && TrayIconAddRetryDelayMilliseconds(1) == 2000 && TrayIconAddRetryDelayMilliseconds(2) == 4000 &&
              TrayIconAddRetryDelayMilliseconds(3) == 8000 && TrayIconAddRetryDelayMilliseconds(4) == 0 && TrayIconAddRetryDelayMilliseconds(UINT32_MAX) == 0,
          L"a refused add is retried four times with doubling delays from 1 s, then no more",
          success);
}

void TestXeneonIsolation(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] XENEON isolation activation and startup show policy\n";
    Check(XeneonIsolationActive(true, true, false, true, true), L"isolation activates only when all guards hold", success);
    Check(! XeneonIsolationActive(false, true, false, true, true) && ! XeneonIsolationActive(true, false, false, true, true) &&
              ! XeneonIsolationActive(true, true, true, true, true) && ! XeneonIsolationActive(true, true, false, false, true) &&
              ! XeneonIsolationActive(true, true, false, true, false),
          L"isolation refuses setting off, unattended, dock mode, missing XENEON, or hidden window",
          success);
    Check(XeneonStartupShowCommand(SW_HIDE, true) == SW_HIDE && XeneonStartupShowCommand(SW_SHOWMAXIMIZED, false) == SW_SHOWMAXIMIZED &&
              XeneonStartupShowCommand(SW_MINIMIZE, true) == SW_SHOWMINNOACTIVE && XeneonStartupShowCommand(SW_SHOW, true) == SW_SHOWNOACTIVATE,
          L"hidden and minimized requests are preserved and tool windows show without taking focus",
          success);
    Check(XeneonRectValid(RECT{-2560, 0, 0, 720}) && ! XeneonRectValid(RECT{0, 0, 0, 720}),
          L"isolation accepts a monitor on the left and rejects empty bounds",
          success);
}

// A scripted Shell_NotifyIconW for TrayIcon: it records every call and answers as the test sets, so the owner's
// lifecycle runs without reaching the taskbar.
struct TrayShellScript final
{
    std::array<DWORD, 64> calls{};
    size_t count     = 0;
    bool add         = true;
    bool addTimesOut = false;
    bool modify      = true;
    bool version     = true;
    bool taskbar     = true;
    // The last NIM_DELETE arrived while its owner window still existed.
    bool deleteSawOwner = false;
    // What the last NIM_MODIFY carried.
    UINT modifyFlags = 0;
    HICON modifyIcon = nullptr;
};

TrayShellScript* g_trayShell = nullptr;

BOOL STDAPICALLTYPE ScriptedShellNotify(DWORD message, PNOTIFYICONDATAW data)
{
    TrayShellScript& script = *g_trayShell;
    if (script.count < script.calls.size())
    {
        script.calls[script.count] = message;
    }
    ++script.count;
    switch (message)
    {
        case NIM_ADD:
            if (script.addTimesOut)
            {
                SetLastError(ERROR_TIMEOUT);
                return FALSE;
            }
            return script.add ? TRUE : FALSE;
        case NIM_MODIFY:
            script.modifyFlags = data->uFlags;
            script.modifyIcon  = data->hIcon;
            return script.modify ? TRUE : FALSE;
        case NIM_SETVERSION: return script.version && data->uVersion == NOTIFYICON_VERSION_4 ? TRUE : FALSE;
        case NIM_DELETE: script.deleteSawOwner = IsWindow(data->hWnd) != FALSE; return TRUE;
        default: return TRUE;
    }
}

bool ScriptedTaskbarExists() noexcept
{
    return g_trayShell->taskbar;
}

// The shell calls made since call number `from` are exactly `expected`, in order.
[[nodiscard]] bool TrayCallsSince(size_t from, std::initializer_list<DWORD> expected) noexcept
{
    const TrayShellScript& script = *g_trayShell;
    return script.count <= script.calls.size() && from <= script.count && script.count - from == expected.size() &&
           std::equal(expected.begin(), expected.end(), script.calls.begin() + static_cast<std::ptrdiff_t>(from));
}

[[nodiscard]] size_t CountTrayOwners() noexcept
{
    size_t count = 0;
    (void)EnumThreadWindows(GetCurrentThreadId(),
                            [](HWND window, LPARAM context) noexcept -> BOOL
    {
        std::array<wchar_t, 32> name{};
        if (GetClassNameW(window, name.data(), static_cast<int>(name.size())) > 0 && std::wstring_view{name.data()} == L"RedXe.TrayIcon")
        {
            ++*reinterpret_cast<size_t*>(context);
        }
        return TRUE;
    },
                            reinterpret_cast<LPARAM>(&count));
    return count;
}

// TrayIcon.cpp against a scripted shell: Show and Hide are idempotent and Hide unregisters the class; WM_CLOSE leaves
// the owner, and every destruction deletes the icon first; TaskbarCreated adds again; a refusal retries on the bounded
// schedule only while a taskbar exists, then arms nothing; a timed-out add makes no second blocking call; the icon
// counts as added only once NIM_SETVERSION has followed the add or the update an add falls back to; WM_DPICHANGED
// updates only the image of an added icon, with no NIM_SETVERSION, and makes no call for an icon not added; and an add
// made outside Show posts its outcome to the command target.
void TestTrayIconOwner(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] notification-area icon owner lifecycle\n";
    using Access                  = PluginHostTestAccess;
    constexpr UINT_PTR retryTimer = Access::kTrayAddRetryTimerId;
    TrayShellScript script;
    g_trayShell               = &script;
    const auto clearScript    = wil::scope_exit([]() noexcept { g_trayShell = nullptr; });
    const HINSTANCE instance  = GetModuleHandleW(nullptr);
    const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSEXW info{};
    info.cbSize             = sizeof(info);
    size_t beforeDestructor = 0;
    {
        TrayIcon tray;
        Access::SetTrayShell(tray, &ScriptedShellNotify, &ScriptedTaskbarExists);

        Check(tray.Show(instance, nullptr) == S_OK && TrayCallsSince(0, {NIM_ADD, NIM_SETVERSION}) && Access::TrayIconAdded(tray) && CountTrayOwners() == 1,
              L"Show creates one owner and adds the icon at version 4",
              success);
        Check(tray.Show(instance, nullptr) == S_OK && script.count == 2 && CountTrayOwners() == 1,
              L"Show again keeps the owner and makes no shell call",
              success);
        HWND owner = Access::TrayOwner(tray);
        tray.Hide();
        Check(! tray.Shown() && TrayCallsSince(2, {NIM_DELETE}) && script.deleteSawOwner && ! IsWindow(owner) && CountTrayOwners() == 0 &&
                  GetClassInfoExW(instance, L"RedXe.TrayIcon", &info) == FALSE,
              L"Hide deletes the icon while its owner exists, destroys the owner, and unregisters the class",
              success);
        tray.Hide();
        Check(script.count == 3, L"Hide again makes no shell call", success);

        script.deleteSawOwner = false;
        Check(tray.Show(instance, nullptr) == S_OK && Access::TrayIconAdded(tray), L"Show after Hide registers the class and adds the icon again", success);
        owner       = Access::TrayOwner(tray);
        size_t from = script.count;
        (void)SendMessageW(owner, WM_CLOSE, 0, 0);
        Check(tray.Shown() && IsWindow(owner) && script.count == from && Access::TrayIconAdded(tray),
              L"WM_CLOSE (Alt+F4 on the owner after its menu) leaves the owner and its icon",
              success);
        (void)DestroyWindow(owner);
        Check(! tray.Shown() && TrayCallsSince(from, {NIM_DELETE}) && script.deleteSawOwner,
              L"an owner destroyed from outside deletes its icon while it still exists",
              success);
        Check(tray.Show(instance, nullptr) == S_OK && Access::TrayIconAdded(tray) && CountTrayOwners() == 1,
              L"Show recreates an owner destroyed from outside",
              success);
        owner = Access::TrayOwner(tray);

        // The taskbar's display changed scale. The update keeps version 4: the shell reads the version only from
        // NIM_SETVERSION, which a NIM_MODIFY does not need.
        RECT suggested{};
        script.modifyFlags = 0;
        script.modifyIcon  = nullptr;
        from               = script.count;
        (void)SendMessageW(owner, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&suggested));
        Check(TrayCallsSince(from, {NIM_MODIFY}) && script.modifyFlags == NIF_ICON && script.modifyIcon != nullptr && Access::TrayIconAdded(tray),
              L"WM_DPICHANGED updates an added icon's image alone, with no NIM_SETVERSION",
              success);

        // The owner turns the shell's callbacks into commands posted to the main window. The context menu takes the
        // foreground, so it is a live check; the callbacks below do not.
        const wil::unique_hwnd target{CreateWindowExW(0, L"STATIC", L"tray command target", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr)};
        from = script.count;
        Check(target && tray.Show(instance, target.get()) == S_OK && script.count == from,
              L"Show names the command target of a shown icon without a shell call",
              success);
        const auto callback = [owner](UINT event) noexcept
        { (void)SendMessageW(owner, Access::kTrayCallbackMessage, 0, MAKELPARAM(event, Access::kTrayIconId)); };
        // The commands posted to the target since the last call, and the last one's TrayCommand.
        const auto takeCommands = [&target](WPARAM& last) noexcept
        {
            uint32_t count = 0;
            MSG message{};
            while (PeekMessageW(&message, target.get(), TrayIcon::kCommandMessage, TrayIcon::kCommandMessage, PM_REMOVE))
            {
                last = message.wParam;
                ++count;
            }
            return count;
        };
        WPARAM command = 0;
        callback(NIN_SELECT);
        callback(WM_LBUTTONDOWN);
        callback(WM_LBUTTONUP);
        Check(takeCommands(command) == 0, L"single clicks on the icon post no command", success);
        // The icon compares GetTickCount64 against GetDoubleClickTime between the double-click and a repeat, so a
        // repeat is dropped only while that time has not passed, and a loaded machine can let it pass between these
        // calls. The tick before the double-click and the tick after the repeats bound the interval the icon measured
        // (its own ticks lie between them), so the repeats are asserted only when that bound is inside the time.
        const UINT doubleClickTime        = GetDoubleClickTime();
        const ULONGLONG beforeDoubleClick = GetTickCount64();
        callback(WM_LBUTTONDBLCLK);
        Check(takeCommands(command) == 1 && command == static_cast<WPARAM>(TrayCommand::EditSettings),
              L"a double-click on the icon posts Edit settings to the main window",
              success);
        callback(NIN_KEYSELECT);
        callback(WM_LBUTTONDBLCLK);
        const ULONGLONG elapsedMilliseconds = GetTickCount64() - beforeDoubleClick;
        const uint32_t repeatCommands       = takeCommands(command);
        if (elapsedMilliseconds < doubleClickTime)
        {
            Check(repeatCommands == 0, L"Enter on the icon or another double-click within the double-click time posts nothing", success);
        }
        else
        {
            std::wcout << L"[  SKIPPED ] a repeat within the double-click time: " << elapsedMilliseconds << L" ms passed since the double-click, over the "
                       << doubleClickTime << L" ms double-click time (a loaded host)\n";
        }

        // The taskbar refuses both the add and the update.
        script.add    = false;
        script.modify = false;
        from          = script.count;
        (void)SendMessageW(owner, taskbarCreated, 0, 0);
        Check(TrayCallsSince(from, {NIM_ADD, NIM_MODIFY}) && ! Access::TrayIconAdded(tray) && Access::TrayAddRetries(tray) == 1,
              L"TaskbarCreated adds again, and a refusal by a running taskbar arms the first retry",
              success);
        from = script.count;
        (void)SendMessageW(owner, WM_DPICHANGED, MAKEWPARAM(96, 96), reinterpret_cast<LPARAM>(&suggested));
        Check(script.count == from && ! Access::TrayIconAdded(tray) && Access::TrayAddRetries(tray) == 1,
              L"WM_DPICHANGED makes no shell call for an icon not added",
              success);
        for (uint32_t retry = 1; retry < 4; ++retry)
        {
            (void)SendMessageW(owner, WM_TIMER, retryTimer, 0);
        }
        Check(Access::TrayAddRetries(tray) == 4 && KillTimer(owner, retryTimer) != FALSE,
              L"each refused retry arms the next one-shot timer, up to four",
              success);
        from = script.count;
        (void)SendMessageW(owner, WM_TIMER, retryTimer, 0);
        Check(TrayCallsSince(from, {NIM_ADD, NIM_MODIFY}) && Access::TrayAddRetries(tray) == 4 && KillTimer(owner, retryTimer) == FALSE,
              L"the last retry arms no timer: nothing runs again until a new request",
              success);

        // Explorer is busy: the add times out.
        script.addTimesOut = true;
        from               = script.count;
        Check(tray.Show(instance, nullptr) == S_FALSE && TrayCallsSince(from, {NIM_ADD}) && Access::TrayAddRetries(tray) == 1,
              L"Show starts the retries again, and a timed-out add is not followed by a second blocking call",
              success);
        // The timed-out add landed later: the retry's add is refused and its update succeeds.
        script.addTimesOut = false;
        script.modify      = true;
        from               = script.count;
        (void)SendMessageW(owner, WM_TIMER, retryTimer, 0);
        Check(TrayCallsSince(from, {NIM_ADD, NIM_MODIFY, NIM_SETVERSION}) && Access::TrayIconAdded(tray) && Access::TrayAddRetries(tray) == 0 &&
                  KillTimer(owner, retryTimer) == FALSE,
              L"a late icon takes an update and version 4, and the retries end",
              success);

        // The add succeeds but version 4 is not set.
        script.add     = true;
        script.version = false;
        from           = script.count;
        (void)SendMessageW(owner, taskbarCreated, 0, 0);
        Check(TrayCallsSince(from, {NIM_ADD, NIM_SETVERSION}) && ! Access::TrayIconAdded(tray) && Access::TrayAddRetries(tray) == 1,
              L"an icon left without version 4 does not count as added and is retried",
              success);
        script.add     = false;
        script.version = true;
        from           = script.count;
        (void)SendMessageW(owner, WM_TIMER, retryTimer, 0);
        Check(TrayCallsSince(from, {NIM_ADD, NIM_MODIFY, NIM_SETVERSION}) && Access::TrayIconAdded(tray),
              L"the retry updates that icon and sets version 4",
              success);

        // No taskbar yet, as at sign-in.
        tray.Hide();
        script.modify  = false;
        script.taskbar = false;
        from           = script.count;
        Check(tray.Show(instance, nullptr) == S_FALSE && TrayCallsSince(from, {NIM_ADD, NIM_MODIFY}) && Access::TrayAddRetries(tray) == 0 &&
                  KillTimer(Access::TrayOwner(tray), retryTimer) == FALSE,
              L"without a taskbar a refused add arms no timer",
              success);
        script.add     = true;
        script.taskbar = true;
        from           = script.count;
        (void)SendMessageW(Access::TrayOwner(tray), taskbarCreated, 0, 0);
        Check(TrayCallsSince(from, {NIM_ADD, NIM_SETVERSION}) && Access::TrayIconAdded(tray), L"the new taskbar's announcement adds it", success);
        beforeDestructor = script.count;
    }
    Check(TrayCallsSince(beforeDestructor, {NIM_DELETE}) && CountTrayOwners() == 0 && GetClassInfoExW(instance, L"RedXe.TrayIcon", &info) == FALSE,
          L"the destructor deletes the icon, destroys the owner, and unregisters the class",
          success);

    // An add the owner makes outside Show, after TaskbarCreated or on a retry, posts its outcome to the command target
    // (Application::RecordTrayIconResult logs tray-icon-failed from it): S_FALSE while refused, S_OK once added. Show's
    // own outcome is returned, not posted.
    {
        const wil::unique_hwnd target{CreateWindowExW(0, L"STATIC", L"tray outcome", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr)};
        constexpr WPARAM nothingPosted = ~WPARAM{0};
        const auto takePosted          = [&target]() noexcept
        {
            MSG message{};
            return PeekMessageW(&message, target.get(), TrayIcon::kAddResultMessage, TrayIcon::kAddResultMessage, PM_REMOVE) ? message.wParam : nothingPosted;
        };
        TrayIcon tray;
        Access::SetTrayShell(tray, &ScriptedShellNotify, &ScriptedTaskbarExists);
        script.add         = true;
        script.modify      = true;
        script.version     = true;
        script.taskbar     = true;
        script.addTimesOut = false;
        const bool shown   = target && tray.Show(instance, target.get()) == S_OK && takePosted() == nothingPosted;
        const HWND owner   = Access::TrayOwner(tray);
        script.add         = false;
        script.modify      = false;
        (void)SendMessageW(owner, taskbarCreated, 0, 0);
        const WPARAM refused = takePosted();
        script.add           = true;
        (void)SendMessageW(owner, WM_TIMER, retryTimer, 0);
        const WPARAM added = takePosted();
        Check(shown && refused == static_cast<WPARAM>(S_FALSE) && added == static_cast<WPARAM>(S_OK) && takePosted() == nothingPosted &&
                  Access::TrayIconAdded(tray),
              L"an add outside Show posts its outcome to the command target: refused, then added",
              success);

        // What the main window records on arrival (TrayIconOutcomeOnArrival, then TrayIconFailureIsNew). A refusal
        // posted after the taskbar restarted, overtaken by a settings apply whose Show added the icon before the post
        // arrived, records success; once the icon is hidden, an arriving post records nothing.
        script.add    = false;
        script.modify = false;
        (void)SendMessageW(owner, taskbarCreated, 0, 0);
        script.add           = true;
        const bool overtaken = tray.Show(instance, target.get()) == S_OK && takePosted() == static_cast<WPARAM>(S_FALSE) &&
                               TrayIconOutcomeOnArrival(tray.Shown(), tray.Added()) == S_OK;
        tray.Hide();
        Check(overtaken && ! TrayIconOutcomeOnArrival(tray.Shown(), tray.Added()).has_value(),
              L"a posted add result records the icon's state on arrival: a refusal a Show overtook records success, "
              L"and a hidden icon records nothing",
              success);

        script.add                 = false;
        script.modify              = false;
        script.taskbar             = true;
        const bool retryArmed      = tray.Show(instance, target.get()) == S_FALSE && Access::TrayAddRetries(tray) == 1 && ! tray.Added();
        const HWND retryOwner      = Access::TrayOwner(tray);
        script.taskbar             = false;
        const bool killedOnReentry = retryArmed && retryOwner != nullptr && tray.Show(instance, target.get()) == S_FALSE &&
                                     KillTimer(retryOwner, retryTimer) == FALSE && Access::TrayAddRetries(tray) == 0;
        script.taskbar             = true;
        const bool retryArmedAgain = tray.Show(instance, target.get()) == S_FALSE && Access::TrayAddRetries(tray) == 1 && ! tray.Added();
        if (retryOwner)
        {
            DestroyWindow(retryOwner);
        }
        Check(killedOnReentry && retryArmedAgain && Access::TrayAddRetries(tray) == 0 && ! tray.Added(),
              L"Show cancels any stale retry timer before re-evaluating and WM_NCDESTROY resets retry count",
              success);
    }
    Check(TrayIconFailureIsNew(S_FALSE, S_OK) && ! TrayIconFailureIsNew(S_FALSE, S_FALSE) && TrayIconFailureIsNew(E_FAIL, S_FALSE) &&
              ! TrayIconFailureIsNew(S_OK, S_FALSE) && ! TrayIconFailureIsNew(S_OK, S_OK),
          L"tray-icon-failed is recorded once per change to a failed outcome, and never for a success",
          success);
}

// DockPlacement.h autohide state machine: every transition of the reveal/hide table, zero delays, holds, and the
// action semantics, as a pure function of (state, event, holds).
void TestDockAutohidePolicy(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock autohide state machine\n";
    using S = DockRevealState;
    using E = DockRevealEvent;
    const DockHolds none{};
    DockHolds pointer{};
    pointer.pointerInside = true;
    DockHolds active{};
    active.windowActive = true;
    DockHolds raised{};
    raised.widgetRaised = true;
    DockHolds captured{};
    captured.captureActive = true;
    DockHolds dialog{};
    dialog.dialogShown = true;
    DockHolds pinned{};
    pinned.pinned = true;

    Check(NextDockRevealState(S::Hidden, E::PointerEnteredStrip, pointer, 150, 800) == S::RevealPending,
          L"a mouse move over the strip starts the dwell",
          success);
    Check(NextDockRevealState(S::Hidden, E::PointerEnteredStrip, pointer, 0, 800) == S::Revealed,
          L"a zero reveal delay reveals on the first mouse move",
          success);
    Check(NextDockRevealState(S::RevealPending, E::DwellElapsed, pointer, 150, 800) == S::Revealed, L"the dwell elapsing reveals", success);
    Check(NextDockRevealState(S::RevealPending, E::PointerLeft, none, 150, 800) == S::Hidden, L"leaving during the dwell hides again", success);
    Check(NextDockRevealState(S::Hidden, E::TouchOnStrip, none, 150, 800) == S::Revealed &&
              NextDockRevealState(S::RevealPending, E::TouchOnStrip, none, 150, 800) == S::Revealed,
          L"a touch on the strip reveals at once",
          success);
    Check(NextDockRevealState(S::Hidden, E::ActionShow, none, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Hidden, E::ActionToggle, none, 150, 800) == S::Revealed &&
              NextDockRevealState(S::RevealPending, E::ActionToggle, none, 150, 800) == S::Revealed,
          L"show and toggle reveal a hidden or pending bar",
          success);
    Check(NextDockRevealState(S::Revealed, E::HoldsChanged, none, 150, 800) == S::HidePending, L"the last hold clearing arms the hide delay", success);
    Check(NextDockRevealState(S::Revealed, E::HoldsChanged, none, 150, 0) == S::Hidden, L"a zero hide delay hides at once", success);
    Check(NextDockRevealState(S::Revealed, E::HoldsChanged, pointer, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::HoldsChanged, active, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::HoldsChanged, raised, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::HoldsChanged, captured, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::HoldsChanged, dialog, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::HoldsChanged, pinned, 150, 800) == S::Revealed,
          L"pointer, activation, raise, capture, dialog, and pin each hold the bar",
          success);
    Check(
        NextDockRevealState(S::HidePending, E::HoldsChanged, pointer, 150, 800) == S::Revealed, L"a hold returning during the hide delay cancels it", success);
    Check(NextDockRevealState(S::HidePending, E::HideElapsed, none, 150, 800) == S::Hidden, L"the hide delay elapsing hides", success);
    Check(NextDockRevealState(S::HidePending, E::ActionHide, none, 150, 800) == S::Hidden &&
              NextDockRevealState(S::Revealed, E::ActionHide, pointer, 150, 800) == S::Hidden &&
              NextDockRevealState(S::Revealed, E::ActionToggle, pointer, 150, 800) == S::Hidden,
          L"hide and toggle collapse a revealed bar even with the pointer inside",
          success);
    Check(NextDockRevealState(S::Revealed, E::ActionHide, raised, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::ActionHide, captured, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::ActionHide, dialog, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::ActionHide, pinned, 150, 800) == S::Revealed,
          L"hide is inert while a raise, capture, dialog, or pin holds the bar",
          success);
    Check(NextDockRevealState(S::Hidden, E::Pin, none, 150, 800) == S::Revealed && NextDockRevealState(S::HidePending, E::Pin, none, 150, 800) == S::Revealed,
          L"a pin reveals from any state",
          success);
    Check(NextDockRevealState(S::Hidden, E::DwellElapsed, none, 150, 800) == S::Hidden &&
              NextDockRevealState(S::Revealed, E::HideElapsed, none, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::PointerEnteredStrip, pointer, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Hidden, E::HoldsChanged, active, 150, 800) == S::Hidden,
          L"stale timer and hold events are ignored in the wrong state",
          success);
    DockHolds byAction{};
    byAction.pinnedByAction = true;
    Check(NextDockRevealState(S::Revealed, E::HoldsChanged, byAction, 150, 800) == S::Revealed && byAction.Any() && ! byAction.RefusesHide() &&
              ! byAction.AnyOther(),
          L"an action-revealed bar holds until another hold clears, and still accepts hide",
          success);
    DockHolds sliding{};
    sliding.revealSliding = true;
    Check(NextDockRevealState(S::Revealed, E::HoldsChanged, sliding, 150, 800) == S::Revealed &&
              NextDockRevealState(S::Revealed, E::ActionHide, sliding, 150, 800) == S::Hidden && sliding.Any() && ! sliding.RefusesHide() &&
              ! sliding.AnyOther() && pointer.AnyOther() && pinned.AnyOther(),
          L"a reveal still sliding holds the bar without refusing hide or counting as another hold",
          success);
    Check(DockStateShowsStrip(S::Hidden) && DockStateShowsStrip(S::RevealPending) && ! DockStateShowsStrip(S::Revealed) &&
              ! DockStateShowsStrip(S::HidePending),
          L"the window is the strip exactly in Hidden and RevealPending",
          success);
}

// A dock-kind swap chain (DXGI_SCALING_NONE at the full bar size) presents both a normal frame and the grip frame
// while the window client is smaller than the back buffer, and the grip frame draws no widget.
void TestDockPresentation(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock swap chain and grip frame\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"columns":[{"plugin":"builtin.matrix-rain"},{"plugin":"builtin.desk-clock"}]}]})json";
    constexpr UINT barWidth  = 1280;
    constexpr UINT barHeight = 180;
    AttachedHostWindow window;
    HRESULT result = window.Initialize(barWidth, barHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), barWidth, barHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        renderer.SetDockPresentation(true, barWidth, barHeight);
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result), L"a dock-kind renderer initializes on the hidden WARP host", success);
    if (FAILED(result))
    {
        dashboard.Shutdown();
        return;
    }
    Check(SUCCEEDED(dashboard.SetWidgetsVisible(true)), L"the dock test shows its page", success);
    result = renderer.Render(0.0f, 0.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 2 && renderer.LastFrameChromeQuadCount() == 0,
          L"a revealed dock presents its tiles like any other window",
          success);

    // Collapse the window to a 4-pixel strip without touching the swap chain, then present the grip frame.
    RECT bounds{};
    Check(GetWindowRect(window.Get(), &bounds) &&
              SetWindowPos(window.Get(), nullptr, 0, 0, static_cast<int>(barWidth), 4, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE,
          L"the dock test shrinks the window to its peek strip",
          success);
    RECT client{};
    Check(GetClientRect(window.Get(), &client) && client.bottom - client.top < static_cast<LONG>(barHeight),
          L"the client is now smaller than the back buffer",
          success);
    Check(SUCCEEDED(dashboard.SetWidgetsVisible(false)), L"the hidden dock hides its widgets", success);
    HostChromeState grip{};
    grip.dockHidden     = true;
    grip.dockGrip       = DockGripRect(barWidth, barHeight, DockEdge::Bottom, 4);
    grip.dockGripAccent = DockGripAccentRect(grip.dockGrip, DockEdge::Bottom, 1);
    Check(renderer.SetHostChrome(grip), L"the grip state is one chrome change", success);
    const uint64_t dockGeneration = renderer.FrameLatencyGeneration();
    const HANDLE dockWaitable     = renderer.FrameLatencyWaitableObject();
    const DWORD gripReady         = WaitForSingleObject(dockWaitable, 5'000);
    uint64_t preparedWidgets      = UINT64_MAX;
    result                        = renderer.PrepareWidgets(SIZE_MAX, nullptr, &preparedWidgets);
    Check(gripReady == WAIT_OBJECT_0 && result == S_OK && preparedWidgets == 0, L"the prepared grip needs no widget work", success);
    if (gripReady == WAIT_OBJECT_0 && result == S_OK)
        result = renderer.Render(0.1f, 1.0f / 60.0f);
    Check(gripReady == WAIT_OBJECT_0 && SUCCEEDED(result) && renderer.LastFramePresentAttempted() && renderer.LastFrameWidgetCount() == 0 &&
              renderer.LastFrameChromeQuadCount() == 2 && HostChromeQuadCount(grip, barWidth, barHeight, false) == 2,
          L"the grip frame draws the wash and accent and no widget, at a client smaller than the buffer",
          success);
    Check(SetWindowPos(window.Get(), nullptr, 0, 0, static_cast<int>(barWidth), static_cast<int>(barHeight), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) !=
                  FALSE &&
              SUCCEEDED(dashboard.SetWidgetsVisible(true)) && renderer.SetHostChrome(HostChromeState{}),
          L"the dock test reveals again",
          success);
    const DWORD revealReady = WaitForSingleObject(dockWaitable, 5'000);
    if (revealReady == WAIT_OBJECT_0)
        result = renderer.Render(0.2f, 1.0f / 60.0f);
    Check(revealReady == WAIT_OBJECT_0 && renderer.FrameLatencyGeneration() == dockGeneration && SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 2 &&
              renderer.LastFrameChromeQuadCount() == 0,
          L"a reveal presents the tiles again without ResizeBuffers",
          success);

    // A frame halfway through a top bar's slide: the window is 90 of the 180 rows and the dashboard is translated up by
    // the hidden 90, so the bar's inner edge leads. Tiles keep their size, sit partly above the target, and draw.
    const std::array<RECT, 2> settledTiles{dashboard.PixelBoundsAt(0, barWidth, barHeight), dashboard.PixelBoundsAt(1, barWidth, barHeight)};
    const POINT halfway = DockSlideContentOffset(DockEdge::Top, static_cast<LONG>(barHeight), 90);
    Check(SetWindowPos(window.Get(), nullptr, 0, 0, static_cast<int>(barWidth), 90, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE &&
              SUCCEEDED(dashboard.SetSlideOffset(halfway)) && SUCCEEDED(renderer.RefreshLayout()),
          L"the dock test sizes the window and translates the dashboard for a slide frame",
          success);
    bool everyTileMoved = dashboard.WidgetCount() == settledTiles.size();
    for (size_t index = 0; everyTileMoved && index < settledTiles.size(); ++index)
    {
        RECT expected = settledTiles[index];
        OffsetRect(&expected, 0, -90);
        const RECT slid = dashboard.PixelBoundsAt(index, barWidth, barHeight);
        everyTileMoved  = EqualRect(&slid, &expected) != FALSE;
    }
    Check(everyTileMoved, L"a slide offset moves every tile by the hidden part without resizing it", success);
    result = renderer.Render(0.3f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 2 && renderer.LastFrameSuccessfulWidgetCount() == 2,
          L"a slide frame draws every tile at its translated viewport",
          success);
    Check(SetWindowPos(window.Get(), nullptr, 0, 0, static_cast<int>(barWidth), static_cast<int>(barHeight), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) !=
                  FALSE &&
              SUCCEEDED(dashboard.SetSlideOffset(POINT{})) && SUCCEEDED(renderer.RefreshLayout()),
          L"the dock test ends the slide",
          success);
    const std::array<RECT, 2> restoredTiles{dashboard.PixelBoundsAt(0, barWidth, barHeight), dashboard.PixelBoundsAt(1, barWidth, barHeight)};
    Check(EqualRect(&settledTiles[0], &restoredTiles[0]) != FALSE && EqualRect(&settledTiles[1], &restoredTiles[1]) != FALSE,
          L"the end of the slide leaves the tiles where they were",
          success);
    result = renderer.Render(0.4f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 2, L"the settled bar presents its tiles", success);
    renderer.Shutdown();
    dashboard.Shutdown();
}

// The dock swap chain is the full bar even when it is created while the window is the peek strip (a live reload of a
// collapsed bar), Resize keeps that size for a later rebuild, and a live window-kind switch rebuilds the presentation
// on the same window and dashboard: the standard kind stretches at the client size, the dock clips at the full bar.
void TestDockPresentationRebuild(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dock swap chain rebuilds at the full bar and across window kinds\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"columns":[{"plugin":"builtin.matrix-rain"},{"plugin":"builtin.desk-clock"}]}]})json";
    constexpr UINT barWidth       = 1280;
    constexpr UINT barHeight      = 180;
    constexpr UINT thickerHeight  = 240;
    constexpr UINT stripHeight    = 4;
    constexpr UINT standardHeight = 360;
    AttachedHostWindow window;
    HRESULT result = window.Initialize(barWidth, stripHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), barWidth, barHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        renderer.SetDockPresentation(true, barWidth, barHeight);
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result), L"a dock renderer initializes while the window is its peek strip", success);
    if (FAILED(result))
    {
        dashboard.Shutdown();
        return;
    }
    DXGI_SWAP_CHAIN_DESC1 description{};
    Check(SUCCEEDED(renderer.GetSwapChainDescription(description)) && description.Width == barWidth && description.Height == barHeight &&
              description.Scaling == DXGI_SCALING_NONE,
          L"the swap chain is the full bar, unscaled, not the strip the window is at that moment",
          success);
    Check(SUCCEEDED(dashboard.SetWidgetsVisible(true)) && SUCCEEDED(renderer.Render(0.0f, 0.0f)) && renderer.LastFrameWidgetCount() == 2,
          L"a bar rebuilt while collapsed presents both tiles",
          success);

    // A thickness change resizes the buffer, and a later rebuild recreates it at that size.
    Check(SUCCEEDED(dashboard.Resize(barWidth, thickerHeight, window.Dpi())) && SUCCEEDED(renderer.Resize(barWidth, thickerHeight)),
          L"the bar grows to a new thickness",
          success);
    renderer.Shutdown();
    result = renderer.Initialize(window.Get(), true, dashboard);
    Check(SUCCEEDED(result) && SUCCEEDED(renderer.GetSwapChainDescription(description)) && description.Width == barWidth &&
              description.Height == thickerHeight && description.Scaling == DXGI_SCALING_NONE,
          L"a rebuild after a resize recreates the buffer at the last full bar",
          success);

    // Dock to standard on the same window: stretch scaling at the client size.
    renderer.Shutdown();
    Check(SetWindowPos(window.Get(), nullptr, 0, 0, static_cast<int>(barWidth), static_cast<int>(standardHeight), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) !=
              FALSE,
          L"the switch test gives the window the standard client",
          success);
    result = dashboard.Resize(barWidth, standardHeight, window.Dpi());
    if (SUCCEEDED(result))
    {
        renderer.SetDockPresentation(false);
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result) && SUCCEEDED(renderer.GetSwapChainDescription(description)) && description.Width == barWidth &&
              description.Height == standardHeight && description.Scaling == DXGI_SCALING_STRETCH,
          L"the standard kind rebuilds with stretch scaling at the client size",
          success);
    Check(SUCCEEDED(dashboard.SetWidgetsVisible(true)) && SUCCEEDED(renderer.Render(0.1f, 1.0f / 60.0f)) && renderer.LastFrameWidgetCount() == 2 &&
              renderer.LastFrameChromeQuadCount() == 0,
          L"the standard kind presents the same widget instances",
          success);

    // Standard to dock again, with the window already collapsed to the strip: the full bar and its grip frame.
    renderer.Shutdown();
    Check(SetWindowPos(window.Get(), nullptr, 0, 0, static_cast<int>(barWidth), static_cast<int>(stripHeight), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) !=
              FALSE,
          L"the switch test collapses the window to the strip",
          success);
    result = dashboard.Resize(barWidth, barHeight, window.Dpi());
    if (SUCCEEDED(result))
    {
        renderer.SetDockPresentation(true, barWidth, barHeight);
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result) && SUCCEEDED(renderer.GetSwapChainDescription(description)) && description.Width == barWidth && description.Height == barHeight &&
              description.Scaling == DXGI_SCALING_NONE,
          L"the dock kind rebuilds unscaled at the full bar",
          success);
    HostChromeState grip{};
    grip.dockHidden     = true;
    grip.dockGrip       = DockGripRect(barWidth, barHeight, DockEdge::Bottom, static_cast<LONG>(stripHeight));
    grip.dockGripAccent = DockGripAccentRect(grip.dockGrip, DockEdge::Bottom, 1);
    Check(renderer.SetHostChrome(grip) && SUCCEEDED(renderer.Render(0.2f, 1.0f / 60.0f)) && renderer.LastFrameWidgetCount() == 0 &&
              renderer.LastFrameChromeQuadCount() == 2,
          L"the rebuilt dock presents its grip frame",
          success);
    renderer.Shutdown();
    dashboard.Shutdown();
}

void TestPageSwipePolicy(bool& success) noexcept
{
    const WPARAM contact  = MAKEWPARAM(17, POINTER_MESSAGE_FLAG_INCONTACT);
    const WPARAM canceled = MAKEWPARAM(17, POINTER_MESSAGE_FLAG_CANCELED | POINTER_MESSAGE_FLAG_INCONTACT);
    Check(! PointerMessageCancelsGesture(WM_POINTERDOWN, contact) && ! PointerMessageCancelsGesture(WM_POINTERUPDATE, contact) &&
              ! PointerMessageCancelsGesture(WM_POINTERUP, MAKEWPARAM(17, 0)),
          L"ordinary contact and release retain the slider commit path",
          success);
    Check(PointerMessageCancelsGesture(WM_POINTERCAPTURECHANGED, contact), L"capture loss cancels even when the last sample still says in contact", success);
    Check(PointerMessageCancelsGesture(WM_POINTERUP, canceled) && PointerMessageCancelsGesture(WM_POINTERUPDATE, canceled) &&
              PointerMessageCancelsGesture(WM_POINTERDOWN, canceled),
          L"canceled contacts never become slider preview or release commits",
          success);
    Check(! PointerMessageCancelsGesture(WM_KEYDOWN, canceled), L"pointer flags do not reinterpret unrelated messages", success);
    std::wcout << L"[ RUN      ] page swipe axis lock, rubber-band, commit, and settle\n";
    Check(! PageSwipeAcceptsFingerCount(0), L"no fingers do not navigate dashboard pages", success);
    Check(! PageSwipeAcceptsFingerCount(1), L"one finger does not navigate dashboard pages", success);
    Check(PageSwipeAcceptsFingerCount(2), L"two fingers may navigate dashboard pages", success);
    Check(PageSwipeAcceptsFingerCount(3), L"three fingers may navigate dashboard pages", success);
    Check(! PageSwipeAcceptsFingerCount(4), L"four fingers do not navigate dashboard pages", success);
    Check(! PageSwipeStealsWidgetGesture(false), L"an uncommitted two-finger contact does not cancel a widget gesture", success);
    Check(PageSwipeStealsWidgetGesture(true), L"a locked page pan cancels the widget gesture", success);

    Check(PageSwipeLocksHorizontal(20, 4, 16), L"horizontal delta past the threshold locks page navigation", success);
    Check(! PageSwipeLocksHorizontal(10, 4, 16), L"sub-threshold contact does not lock page navigation", success);
    Check(! PageSwipeLocksHorizontal(20, 24, 16), L"a diagonal with larger Y does not lock page navigation", success);
    Check(PageSwipeRejectsAsVertical(8, 20, 16), L"vertical-dominant movement is rejected for page navigation", success);
    Check(! PageSwipeRejectsAsVertical(20, 8, 16), L"horizontal-dominant movement is not rejected as vertical", success);

    Check(ApplyPageEdgeResistance(-400, 1000, false) == -400, L"unblocked travel follows the pointer 1:1", success);
    Check(ApplyPageEdgeResistance(100, 400, true) == 25, L"blocked ends rubber-band at one quarter travel", success);
    Check(ApplyPageEdgeResistance(400, 400, true) == 50, L"blocked rubber-band is capped at one eighth of the page", success);
    Check(! PageSwipeBlocksDirection(-10, true, true, false), L"wrap allows travel off the first page", success);
    Check(PageSwipeBlocksDirection(10, false, true, false), L"no-wrap blocks travel before the first page", success);

    Check(ShouldCommitPageSwipe(-250, 1000, 0.0f, 96, false, false, false), L"travel of one quarter width commits the page", success);
    Check(! ShouldCommitPageSwipe(-100, 1000, 0.0f, 96, false, false, false), L"a short slow swipe returns to the current page", success);
    Check(ShouldCommitPageSwipe(-80, 1000, -2400.0f, 96, false, false, false), L"a same-direction flick commits below the distance threshold", success);
    Check(! ShouldCommitPageSwipe(80, 1000, 2400.0f, 96, false, true, false), L"a flick at a blocked first page does not commit", success);

    Check(EaseOutCubic(0.0f) == 0.0f && EaseOutCubic(1.0f) == 1.0f, L"ease-out cubic starts at 0 and ends at 1", success);
    Check(InterpolatePageOffset(0, 100, 0.0f) == 0 && InterpolatePageOffset(0, 100, 1.0f) == 100,
          L"settle interpolation preserves start and end offsets",
          success);
    Check(InterpolatePageOffset(0, 100, 0.5f) == 88, L"settle interpolation uses ease-out cubic", success);
    Check(PageSettleDurationMilliseconds(2000, 0.0f) == 280 && PageSettleDurationMilliseconds(10, 20000.0f) == 140,
          L"settle duration stays within the 140-280 ms window",
          success);
}

void TestWidgetRaisePolicy(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] raised overlay geometry, hit-test, and double-activate\n";
    Check(RedXeRaisedExtentIsValid(RedXeRaisedExtentQuarter) && RedXeRaisedExtentIsValid(RedXeRaisedExtentFull) &&
              ! RedXeRaisedExtentIsValid(static_cast<RedXeRaisedExtent>(0)),
          L"raised extent enumerators are the four client fractions",
          success);
    Check(RedXeRaisedExtentScale(RedXeRaisedExtentQuarter) == 0.25f && RedXeRaisedExtentScale(RedXeRaisedExtentThird) > 0.33f &&
              RedXeRaisedExtentScale(RedXeRaisedExtentThird) < 0.34f && RedXeRaisedExtentScale(RedXeRaisedExtentHalf) == 0.5f &&
              RedXeRaisedExtentScale(RedXeRaisedExtentFull) == 1.0f,
          L"raised extents map to 1/4, 1/3, 1/2, and 1/1",
          success);
    Check(RaisedDipPixels(28, 96) == 28 && RaisedDipPixels(28, 192) == 56, L"raised chrome scales with DPI", success);

    const RECT full{0, 0, 2560, 720};
    const RECT tile{100, 40, 700, 400};
    Check(WidgetFillsClient(full, 2560, 720) && ! WidgetFillsClient(tile, 2560, 720), L"a full-client tile cannot raise", success);
    Check(! CanRaiseWidget(full, 2560, 720, RedXeRaisedExtentHalf) && CanRaiseWidget(tile, 2560, 720, RedXeRaisedExtentHalf),
          L"raise requires a valid extent and a tile that is not already full-client",
          success);

    const RaisedLayout half = MakeRaisedLayout(2560, 720, RedXeRaisedExtentHalf, 96);
    const LONG halfWidth    = half.overlay.right - half.overlay.left;
    const LONG halfHeight   = half.overlay.bottom - half.overlay.top;
    Check(half.overlay.left == 0 && half.content.top == half.overlay.top && half.content.bottom == 720 && halfWidth == 1280 && halfHeight == 720 &&
              half.close.right == half.overlay.right - 8 && half.close.top == half.overlay.top + 8 && half.shadow.left == half.overlay.right,
          L"half raise is a full-height half-width slice with a corner close control",
          success);

    const RECT pulseTile{0, 0, 590, 240};
    const RaisedLayout pulse = MakeRaisedLayout(2560, 720, RedXeRaisedExtentQuarter, 96, &pulseTile);
    Check(pulse.overlay.left == 0 && pulse.overlay.right - pulse.overlay.left == 640 && pulse.overlay.bottom - pulse.overlay.top == 720,
          L"quarter raise is a full-height 1/4-width slice covering the original column",
          success);

    const RECT clockTile{900, 0, 1300, 360};
    const RaisedLayout raisedClock = MakeRaisedLayout(2560, 720, RedXeRaisedExtentHalf, 96, &clockTile);
    Check(raisedClock.overlay.left == 900 && raisedClock.content.right - raisedClock.content.left == 1280 &&
              raisedClock.content.bottom - raisedClock.content.top == 720,
          L"raising a stacked clock uses a full-height slice instead of a letterboxed card",
          success);

    Check(PointInRectInclusive(half.close, POINT{half.close.left, half.close.top}) &&
              ! PointInRectInclusive(half.close, POINT{half.close.right, half.close.top}),
          L"close hit-test uses a half-open rectangle",
          success);

    const RaisedLayout fullLayout = MakeRaisedLayout(2560, 720, RedXeRaisedExtentFull, 96);
    Check(fullLayout.overlay.left == 0 && fullLayout.overlay.right == 2560 && fullLayout.content.right - fullLayout.content.left == 2560,
          L"full raise fills the client",
          success);

    // The raise dim is drawn as strips around the content, never over it, so plugin pixels stay undimmed.
    std::array<RECT, 4> strips{};
    Check(HostChromeDimStrips(2560, 720, RECT{0, 0, 1280, 720}, strips.data(), strips.size()) == 1 && strips[0].left == 1280 && strips[0].right == 2560 &&
              strips[0].top == 0 && strips[0].bottom == 720,
          L"a slice at the left edge dims one strip to its right",
          success);
    Check(HostChromeDimStrips(2560, 720, RECT{640, 0, 1920, 720}, strips.data(), strips.size()) == 2 && strips[0].right == 640 && strips[1].left == 1920,
          L"a centred full-height slice dims one strip on each side",
          success);
    Check(HostChromeDimStrips(2560, 720, RECT{0, 0, 2560, 720}, strips.data(), strips.size()) == 0, L"a full-client slice dims nothing", success);
    Check(HostChromeDimStrips(2560, 720, RECT{100, 100, 200, 200}, strips.data(), strips.size()) == 4 && strips[2].left == 100 && strips[2].right == 200 &&
              strips[2].bottom == 100 && strips[3].top == 200,
          L"an inset rectangle dims four strips that never overlap the content",
          success);
    Check(HostChromeDimStrips(2560, 720, half.content, strips.data(), 2) == 0 && HostChromeDimStrips(0, 720, half.content, strips.data(), strips.size()) == 0,
          L"dim strips reject a short output array and an empty client",
          success);
    const size_t halfStrips   = HostChromeDimStrips(2560, 720, half.content, strips.data(), strips.size());
    bool stripsOutsideContent = halfStrips > 0;
    for (size_t index = 0; index < halfStrips; ++index)
    {
        stripsOutsideContent = stripsOutsideContent && (strips[index].right <= half.content.left || strips[index].left >= half.content.right);
    }
    Check(stripsOutsideContent, L"dim strips around the raised half slice stay outside plugin content", success);

    const RECT tiles[] = {{0, 0, 200, 200}, {150, 50, 400, 300}};
    Check(HitTestTopmostWidget(POINT{160, 60}, tiles, 2) == 1 && HitTestTopmostWidget(POINT{10, 10}, tiles, 2) == 0 &&
              HitTestTopmostWidget(POINT{500, 500}, tiles, 2) == SIZE_MAX,
          L"widget hit-test prefers the later overlapping tile",
          success);

    Check(IsDoubleActivate(1000, POINT{10, 10}, 1300, POINT{12, 11}, 500, 16) && ! IsDoubleActivate(1000, POINT{10, 10}, 1600, POINT{12, 11}, 500, 16) &&
              ! IsDoubleActivate(1000, POINT{10, 10}, 1100, POINT{40, 10}, 500, 16) && ! IsDoubleActivate(1000, POINT{10, 10}, 1100, POINT{12, 11}, 0, 16),
          L"double-activate requires the system interval and slop",
          success);

    const RaisedLayout fromTile = RaisedLayoutFromTile(tile, 2560, 720, 96);
    Check(fromTile.content.left == tile.left && fromTile.content.top == tile.top && fromTile.content.right == tile.right &&
              fromTile.content.bottom == tile.bottom,
          L"raise settle starts from the tile rectangle",
          success);
    const RaisedLayout atStart = InterpolateRaisedLayout(fromTile, half, 0.0f);
    const RaisedLayout atEnd   = InterpolateRaisedLayout(fromTile, half, 1.0f);
    Check(atStart.content.left == fromTile.content.left && atStart.content.bottom == fromTile.content.bottom && atEnd.content.left == half.content.left &&
              atEnd.content.right == half.content.right && atEnd.content.bottom == half.content.bottom,
          L"raise interpolation preserves start and end layouts",
          success);
    Check(InterpolateRaisedCoordinate(0, 100, 0.5f) == 88, L"raise interpolation uses ease-out cubic", success);
    Check(
        InterpolateRaisedAlpha(0, 148, 0.0f) == 0 && InterpolateRaisedAlpha(0, 148, 1.0f) == 148, L"dim alpha interpolation preserves start and end", success);
    const UINT shortTravel = RaiseSettleDurationMilliseconds(RECT{0, 0, 10, 10}, RECT{0, 0, 12, 12});
    const UINT longTravel  = RaiseSettleDurationMilliseconds(RECT{0, 0, 100, 100}, RECT{0, 0, 2000, 720});
    Check(shortTravel == 160 && longTravel == 240, L"raise settle duration stays within the 160-240 ms window", success);
}

void TestWidgetRaiseHost(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] raised overlay host composition\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"name":"System","columns":[{"weight":3,"rows":[{"plugin":"builtin.system-pulse"},{"plugin":"builtin.cpu-meter"},{"plugin":"builtin.memory-meter"}]},{"weight":4,"rows":[{"plugin":"builtin.process-viewer"},{"plugin":"builtin.gpu-processes"}]},{"weight":3,"rows":[{"plugin":"builtin.network-meter"},{"plugin":"builtin.storage-meter"}]},{"weight":3,"rows":[{"plugin":"builtin.gpu-meter"},{"plugin":"builtin.thermal-meter"},{"plugin":"builtin.power-meter"}]}]}]})json";

    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 10, L"System page creates ten raised-capable viewers", success);
    if (FAILED(result))
    {
        return;
    }

    constexpr std::array expectedExtents{
        RedXeRaisedExtentQuarter,
        RedXeRaisedExtentThird,
        RedXeRaisedExtentThird,
        RedXeRaisedExtentHalf,
        RedXeRaisedExtentHalf,
        RedXeRaisedExtentHalf,
        RedXeRaisedExtentHalf,
        RedXeRaisedExtentThird,
        RedXeRaisedExtentHalf,
        RedXeRaisedExtentThird,
    };
    bool extentsMatch = true;
    for (size_t index = 0; index < plugins.WidgetCount(); ++index)
    {
        IRedXeRaisedWidget* raised = plugins.RaisedWidgetAt(index);
        RedXeRaisedExtent extent   = static_cast<RedXeRaisedExtent>(0);
        extentsMatch               = extentsMatch && raised && raised->GetRaisedExtent(&extent) == S_OK && extent == expectedExtents[index] &&
                                     raised->GetRaisedExtent(nullptr) == E_POINTER;
    }
    Check(extentsMatch, L"host asks each System viewer for its raised extent", success);

    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result), L"raised-overlay host initializes a hidden WARP swap chain", success);
    if (FAILED(result))
    {
        dashboard.Shutdown();
        return;
    }

    result                 = dashboard.SetWidgetsVisible(true);
    const RECT processTile = dashboard.PixelBoundsAt(3, kHostWidth, kHostHeight);
    Check(SUCCEEDED(result) && ! WidgetFillsClient(processTile, kHostWidth, kHostHeight),
          L"Process Viewer is not already full-client on the System page",
          success);

    IRedXeRaisedWidget* processRaised = dashboard.RaisedWidgetAt(3);
    const RaisedLayout layout         = MakeRaisedLayout(kHostWidth, kHostHeight, RedXeRaisedExtentHalf, window.Dpi(), &processTile);
    Check(processRaised && SUCCEEDED(processRaised->SetRaised(TRUE)) && SUCCEEDED(dashboard.ApplyRaisedNativeLayout(3, layout.content, window.Dpi())) &&
              SUCCEEDED(renderer.SetRaisedOverlay(3, layout.content)),
          L"host raises Process Viewer to the plugin-requested half overlay",
          success);

    result = RenderPreparedTestFrame(renderer, dashboard, 0.5f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.HasRaisedOverlay() && renderer.RaisedOverlayIndex() == 3 && renderer.LastFrameWidgetCount() == 11 &&
              renderer.LastFrameSuccessfulWidgetCount() == 11 && renderer.RaisedContentRect().left == layout.content.left &&
              renderer.RaisedContentRect().top == layout.content.top,
          L"raised Process Viewer keeps every tile drawing and draws itself again at overlay content",
          success);
    Check(! dashboard.RequiresContinuousFrames(), L"raising Process Viewer does not start continuous frames", success);
    uint32_t delay               = 0;
    const HRESULT raisedSchedule = dashboard.GetNextFrameDelayMilliseconds(&delay);
    Check((raisedSchedule == S_FALSE && delay == 0) || (raisedSchedule == S_OK && delay == 33),
          L"raised viewers publish only a visible animation deadline, never an idle dataset poll",
          success);

    Check(SUCCEEDED(processRaised->SetRaised(FALSE)), L"Process Viewer accepts SetRaised(FALSE)", success);
    renderer.ClearRaisedOverlay();
    Check(SUCCEEDED(dashboard.ClearRaisedNativeLayout(window.Dpi())), L"native raise layout restores", success);
    result = RenderPreparedTestFrame(renderer, dashboard, 0.6f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && ! renderer.HasRaisedOverlay() && renderer.LastFrameWidgetCount() == 10 && renderer.LastFrameSuccessfulWidgetCount() == 10,
          L"dismissing the overlay restores every System Data GPU tile",
          success);

    renderer.Shutdown();
    dashboard.Shutdown();
}

// Host chrome is drawn into the swap chain by the renderer: no chrome HWND, no GDI, one coalesced frame per change.
void TestHostChromeComposition(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host chrome composition\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"name":"System","columns":[{"weight":3,"rows":[{"plugin":"builtin.system-pulse"},{"plugin":"builtin.cpu-meter"},{"plugin":"builtin.memory-meter"}]},{"weight":4,"rows":[{"plugin":"builtin.process-viewer"},{"plugin":"builtin.gpu-processes"}]},{"weight":3,"rows":[{"plugin":"builtin.network-meter"},{"plugin":"builtin.storage-meter"}]},{"weight":3,"rows":[{"plugin":"builtin.gpu-meter"},{"plugin":"builtin.thermal-meter"},{"plugin":"builtin.power-meter"}]}]}]})json";
    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result), L"host chrome test initializes the hidden WARP host", success);
    if (FAILED(result))
    {
        dashboard.Shutdown();
        return;
    }
    Check(SUCCEEDED(dashboard.SetWidgetsVisible(true)), L"host chrome test shows the System page", success);
    const HostChromeResources& chrome = renderer.HostChrome();
    Check(chrome.Ready() && chrome.Dpi() == window.Dpi(), L"the renderer owns a host chrome pipeline rasterized for the window DPI", success);
    const bool glyphs = chrome.GlyphsAvailable();
    Check(glyphs || chrome.Font() == FluentIcons::IconFont::TextFallback, L"glyph rasterization succeeds or reports the text fallback", success);

    (void)renderer.PrepareWidgets();

    result = renderer.Render(0.0f, 0.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameChromeQuadCount() == 0, L"a settled page with no raise and no revealed band draws no chrome quad", success);
    Check(! renderer.SetHostChrome(HostChromeState{}), L"pushing an unchanged chrome state reports no change", success);

    const RECT processTile     = dashboard.PixelBoundsAt(3, kHostWidth, kHostHeight);
    const RaisedLayout layout  = MakeRaisedLayout(kHostWidth, kHostHeight, RedXeRaisedExtentHalf, window.Dpi(), &processTile);
    IRedXeRaisedWidget* raised = dashboard.RaisedWidgetAt(3);
    Check(raised && SUCCEEDED(raised->SetRaised(TRUE)) && SUCCEEDED(renderer.SetRaisedOverlay(3, layout.content)),
          L"host chrome test raises Process Viewer to a half slice",
          success);
    HostChromeState raisedState{};
    raisedState.raised       = true;
    raisedState.content      = layout.content;
    raisedState.close        = layout.close;
    raisedState.shadow       = layout.shadow;
    raisedState.dimAlpha     = kRaiseOverlayDimAlpha;
    raisedState.closeHovered = true;
    Check(renderer.SetHostChrome(raisedState), L"a raised chrome state is reported as a change", success);
    (void)renderer.PrepareWidgets();
    result                      = renderer.Render(0.1f, 1.0f / 60.0f);
    const size_t expectedRaised = HostChromeQuadCount(raisedState, kHostWidth, kHostHeight, glyphs);
    Check(SUCCEEDED(result) && renderer.LastFrameChromeQuadCount() == expectedRaised && expectedRaised >= 4,
          L"a raised half slice with close hover draws dim strips, shadow, hover wash, and the close glyph",
          success);
    Check(renderer.LastFrameWidgetCount() == 11 && renderer.LastFrameSuccessfulWidgetCount() == 11,
          L"host chrome never displaces the tile and raised widget draws",
          success);
    raisedState.closeHovered = false;
    Check(renderer.SetHostChrome(raisedState), L"clearing close hover is one chrome change", success);
    (void)renderer.PrepareWidgets();
    result = renderer.Render(0.2f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameChromeQuadCount() + 1 == expectedRaised, L"an idle close control drops exactly the hover wash", success);
    raisedState.dimAlpha = 0;
    (void)renderer.SetHostChrome(raisedState);
    (void)renderer.PrepareWidgets();
    result = renderer.Render(0.3f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameChromeQuadCount() == HostChromeQuadCount(raisedState, kHostWidth, kHostHeight, glyphs),
          L"a raise at zero dim draws only shadow and close",
          success);

    Check(SUCCEEDED(raised->SetRaised(FALSE)), L"host chrome test restores Process Viewer", success);
    renderer.ClearRaisedOverlay();
    HostChromeState bandState{};
    bandState.bands[1].rect      = PageEdgeBandRect(kPageEdgeDirectionNext, kHostWidth, kHostHeight, window.Dpi());
    bandState.bands[1].direction = kPageEdgeDirectionNext;
    bandState.bands[1].revealed  = true;
    Check(renderer.SetHostChrome(bandState), L"revealing an edge band is one chrome change", success);
    (void)renderer.PrepareWidgets();
    result = renderer.Render(0.4f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameChromeQuadCount() == (glyphs ? 2U : 1U) && renderer.LastFrameWidgetCount() == 10,
          L"a revealed edge band draws its wash and chevron over every tile",
          success);
    Check(renderer.SetHostChrome(HostChromeState{}), L"hiding the band is one chrome change", success);
    (void)renderer.PrepareWidgets();
    result = renderer.Render(0.5f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameChromeQuadCount() == 0, L"hidden chrome draws nothing", success);

    Check(renderer.SetDpi(192) == S_OK && renderer.HostChrome().Dpi() == 192 && renderer.HostChrome().GlyphsAvailable() == glyphs,
          L"a DPI change re-rasterizes the chrome glyphs once",
          success);
    Check(renderer.SetDpi(192) == S_OK && renderer.HostChrome().Dpi() == 192, L"an unchanged DPI leaves the chrome atlas alone", success);
    Check(GetWindow(window.Get(), GW_CHILD) == nullptr, L"host chrome creates no child window over the swap chain", success);
    renderer.Shutdown();
    Check(! renderer.HostChrome().Ready(), L"shutdown releases the host chrome pipeline", success);
    dashboard.Shutdown();
}

void TestWidgetRaiseNative(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] raised native-window overlay\n";
    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    Check(SUCCEEDED(result), L"hidden host window initializes for native raise", success);
    if (FAILED(result))
    {
        return;
    }

    // The native-window example is opt-in and absent from the shipped templates, so this test places it itself in the
    // former Debug Development layout: Launcher, then Triangle over GDI Orbit, then a double-width Matrix.
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"columns":[{"plugin":"builtin.launcher","shortcuts":[]},{"rows":[{"plugin":"builtin.rotating-triangle"},{"plugin":"builtin.gdi-orbit"}]},{"weight":2,"widget":{"plugin":"builtin.matrix-rain"}}]}]})json";
    PluginManager plugins;
    AppSettings settings{};
    result = ParseAppSettingsJson(settingsJson, settings);
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result) && dashboard.WindowWidgetAt(2) != nullptr && dashboard.RaisedWidgetAt(2) != nullptr,
          L"GDI Orbit exposes the raised sibling",
          success);
    if (FAILED(result))
    {
        return;
    }

    const RECT tile          = dashboard.PixelBoundsAt(2, kHostWidth, kHostHeight);
    RedXeRaisedExtent extent = static_cast<RedXeRaisedExtent>(0);
    Check(CanRaiseWidget(tile, kHostWidth, kHostHeight, RedXeRaisedExtentQuarter) && dashboard.RaisedWidgetAt(2)->GetRaisedExtent(&extent) == S_OK &&
              extent == RedXeRaisedExtentQuarter,
          L"GDI Orbit requests a quarter overlay",
          success);

    const RaisedLayout layout = MakeRaisedLayout(kHostWidth, kHostHeight, RedXeRaisedExtentQuarter, window.Dpi(), &tile);
    Check(SUCCEEDED(dashboard.RaisedWidgetAt(2)->SetRaised(TRUE)) && SUCCEEDED(dashboard.ApplyRaisedNativeLayout(2, layout.content, window.Dpi())) &&
              SUCCEEDED(renderer.SetRaisedOverlay(2, layout.content)),
          L"host raises the native GDI Orbit container into overlay content",
          success);

    HWND gdiContainer = GetWindow(window.Get(), GW_CHILD);
    RECT gdiBounds{};
    if (gdiContainer && GetWindowRect(gdiContainer, &gdiBounds))
    {
        MapWindowPoints(HWND_DESKTOP, window.Get(), reinterpret_cast<POINT*>(&gdiBounds), 2);
    }
    Check(gdiContainer && gdiBounds.left == layout.content.left && gdiBounds.top == layout.content.top && gdiBounds.right == layout.content.right &&
              gdiBounds.bottom == layout.content.bottom && dashboard.RaisedNativeIndex() == 2,
          L"raised GDI container matches overlay content",
          success);

    result = renderer.Render(0.25f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 3, L"raising a window widget still draws every GPU tile under the dim", success);

    Check(SUCCEEDED(dashboard.RaisedWidgetAt(2)->SetRaised(FALSE)) && SUCCEEDED(dashboard.ClearRaisedNativeLayout(window.Dpi())),
          L"dismissing GDI Orbit restores tile layout",
          success);
    renderer.ClearRaisedOverlay();
    if (gdiContainer && GetWindowRect(gdiContainer, &gdiBounds))
    {
        MapWindowPoints(HWND_DESKTOP, window.Get(), reinterpret_cast<POINT*>(&gdiBounds), 2);
    }
    Check(gdiBounds.left == 640 && gdiBounds.top == 360 && gdiBounds.right == 1280 && gdiBounds.bottom == 720,
          L"native GDI container returns to its adaptive tile",
          success);

    result = renderer.Render(0.5f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 3, L"dismissed Debug page renders every GPU widget again", success);

    renderer.Shutdown();
    dashboard.Shutdown();
}

// Adapter-of-output policy: the device must be created on the GPU whose output scans out the window's monitor. The
// policy is a pure function over flattened DXGI records, so the decision table runs without a display topology.
void TestAdapterSelectionPolicy(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] adapter-of-output selection policy\n";
    const HMONITOR xeneon   = reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(0x1001));
    const HMONITOR primary  = reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(0x1002));
    const HMONITOR unmapped = reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(0x1003));
    const LUID discrete{0x1AE51, 0};
    const LUID integrated{0x1C3CC, 0};
    const LUID software{0x1C38F, 0};
    const std::array<RedXeAdapterOutputRecord, 4> records{{
        {discrete, primary, false},
        {integrated, xeneon, false},
        {software, xeneon, true},
        {software, primary, true},
    }};
    Check(RedXeSelectAdapterRecordForMonitor(records, xeneon) == 1, L"the hardware adapter whose output owns the window's monitor is selected", success);
    Check(RedXeSelectAdapterRecordForMonitor(records, primary) == 0, L"a monitor on the other adapter selects that adapter", success);
    Check(RedXeSelectAdapterRecordForMonitor(records, nullptr) == SIZE_MAX, L"a window on no monitor keeps the default adapter", success);
    Check(RedXeSelectAdapterRecordForMonitor(records, unmapped) == SIZE_MAX, L"a monitor DXGI cannot map keeps the default adapter", success);
    const std::array<RedXeAdapterOutputRecord, 1> softwareOnly{{{software, xeneon, true}}};
    Check(RedXeSelectAdapterRecordForMonitor(softwareOnly, xeneon) == SIZE_MAX, L"a software adapter never owns a monitor", success);
    Check(RedXeSelectAdapterRecordForMonitor({}, xeneon) == SIZE_MAX, L"no outputs selects nothing", success);
    Check(RedXeSameLuid(discrete, discrete) && ! RedXeSameLuid(discrete, integrated) && ! RedXeSameLuid(LUID{1, 2}, LUID{1, 3}),
          L"adapter identity compares both LUID halves",
          success);
}

// Reads one pixel of a PNG through WIC (0xAARRGGBB) so a capture can be checked without a second decoder.
[[nodiscard]] HRESULT ReadPngPixel(const wchar_t* path, UINT x, UINT y, UINT& width, UINT& height, uint32_t& pixel) noexcept
{
    wil::com_ptr_nothrow<IWICImagingFactory> factory;
    HRESULT result = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()));
    wil::com_ptr_nothrow<IWICBitmapDecoder> decoder;
    if (SUCCEEDED(result))
    {
        result = factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.put());
    }
    wil::com_ptr_nothrow<IWICBitmapFrameDecode> frame;
    if (SUCCEEDED(result))
    {
        result = decoder->GetFrame(0, frame.put());
    }
    wil::com_ptr_nothrow<IWICFormatConverter> converter;
    if (SUCCEEDED(result))
    {
        result = factory->CreateFormatConverter(converter.put());
    }
    if (SUCCEEDED(result))
    {
        result = converter->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(result))
    {
        result = converter->GetSize(&width, &height);
    }
    if (SUCCEEDED(result))
    {
        if (x >= width || y >= height)
        {
            return E_INVALIDARG;
        }
        const WICRect rect{static_cast<INT>(x), static_cast<INT>(y), 1, 1};
        result = converter->CopyPixels(&rect, 4, 4, reinterpret_cast<BYTE*>(&pixel));
    }
    return result;
}

// Windows.Graphics.Capture of a window this process owns, the path `--screenshot` and documentation captures use:
// a visible off-screen popup painted one solid color captures at its size with that color, hidden and foreign
// windows are refused, and a client-space crop yields exactly the requested rectangle.
void TestWindowCapture(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] window capture through Windows.Graphics.Capture\n";
    constexpr wchar_t kClassName[] = L"RedXe.CaptureTest";
    constexpr COLORREF kFill       = RGB(0x20, 0x90, 0xE0);
    WNDCLASSEXW windowClass{};
    windowClass.cbSize      = sizeof(windowClass);
    windowClass.lpfnWndProc = [](HWND window, UINT message, WPARAM wParam, LPARAM lParam) noexcept -> LRESULT
    {
        if (message == WM_PAINT)
        {
            PAINTSTRUCT paint{};
            const HDC context  = BeginPaint(window, &paint);
            const HBRUSH brush = CreateSolidBrush(kFill);
            RECT client{};
            GetClientRect(window, &client);
            FillRect(context, &client, brush);
            DeleteObject(brush);
            EndPaint(window, &paint);
            return 0;
        }
        return DefWindowProcW(window, message, wParam, lParam);
    };
    windowClass.hInstance     = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = kClassName;
    (void)RegisterClassExW(&windowClass);
    constexpr int kWidth  = 96;
    constexpr int kHeight = 64;
    // On-screen for the few milliseconds of the capture (DWM composes nothing for an off-screen window), but never
    // activated and never on the taskbar, so no focus or desktop state changes.
    wil::unique_hwnd window{CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                            kClassName,
                                            L"RedXe capture test",
                                            WS_POPUP,
                                            0,
                                            0,
                                            kWidth,
                                            kHeight,
                                            nullptr,
                                            nullptr,
                                            GetModuleHandleW(nullptr),
                                            nullptr)};
    Check(window != nullptr, L"capture test window created", success);
    if (! window)
    {
        return;
    }
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / L"RedXeCaptureTest";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    const std::filesystem::path full    = directory / L"full.png";
    const std::filesystem::path cropped = directory / L"cropped.png";
    Check(RedXe::SaveWindowScreenshot(window.get(), full.c_str()) == E_INVALIDARG, L"a hidden window is refused", success);
    ShowWindow(window.get(), SW_SHOWNOACTIVATE);
    UpdateWindow(window.get());
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
    {
        DispatchMessageW(&message);
    }
    Check(RedXe::SaveWindowScreenshot(GetDesktopWindow(), full.c_str()) == E_INVALIDARG, L"a window of another process is refused", success);
    // A host that cannot capture at all is reported and skipped; the argument checks above and the crop-bounds
    // check below still run, because the product validates them first. Only the results a capture-less host
    // produces count as "unavailable": no Windows.Graphics.Capture (E_NOTIMPL), no hardware Direct3D 11 device
    // (DXGI_ERROR_UNSUPPORTED), a capture item the compositor refuses for the window (E_INVALIDARG: the GPU-less
    // CI images), or a composed surface of no size. Anything else (E_OUTOFMEMORY, E_FAIL, ...) is a failure.
    const auto describeResult = [](std::wostream& stream, HRESULT value) -> std::wostream&
    { return stream << L"0x" << std::hex << std::uppercase << static_cast<unsigned long>(value) << std::dec << std::nouppercase; };
    SIZE surface{};
    const HRESULT support = RedXe::QueryWindowCaptureSupport(window.get(), &surface);
    const bool hostCannotCapture =
        support == E_NOTIMPL || support == DXGI_ERROR_UNSUPPORTED || support == E_INVALIDARG || (SUCCEEDED(support) && (surface.cx <= 0 || surface.cy <= 0));
    if (hostCannotCapture)
    {
        describeResult(std::wcout << L"[  SKIPPED ] window capture is unavailable on this host (support HRESULT ", support)
            << L", surface " << surface.cx << L'x' << surface.cy << L")\n";
    }
    else
    {
        if (FAILED(support))
        {
            describeResult(std::wcerr << L"QueryWindowCaptureSupport failed with HRESULT ", support) << L'\n';
        }
        Check(SUCCEEDED(support), L"the host can capture the test window", success);
        HRESULT result = RedXe::SaveWindowScreenshot(window.get(), full.c_str());
        if (FAILED(result))
        {
            describeResult(std::wcerr << L"SaveWindowScreenshot failed with HRESULT ", result) << L'\n';
        }
        Check(SUCCEEDED(result), L"the visible window captures", success);
        UINT width     = 0;
        UINT height    = 0;
        uint32_t pixel = 0;
        if (SUCCEEDED(result))
        {
            result = ReadPngPixel(full.c_str(), kWidth / 2, kHeight / 2, width, height, pixel);
            Check(SUCCEEDED(result) && width == kWidth && height == kHeight, L"the capture has the window's size", success);
            Check((pixel & 0x00FFFFFFU) == 0x002090E0U, L"the capture holds the painted color", success);
        }
        const RECT crop{8, 4, 40, 20};
        result = RedXe::SaveWindowScreenshot(window.get(), cropped.c_str(), &crop);
        if (FAILED(result))
        {
            describeResult(std::wcerr << L"SaveWindowScreenshot (crop) failed with HRESULT ", result) << L'\n';
        }
        Check(SUCCEEDED(result), L"a client-space crop captures", success);
        if (SUCCEEDED(result))
        {
            result = ReadPngPixel(cropped.c_str(), 0, 0, width, height, pixel);
            Check(SUCCEEDED(result) && width == 32 && height == 16 && (pixel & 0x00FFFFFFU) == 0x002090E0U, L"the crop is 32x16 of the painted color", success);
        }
    }
    const RECT outside{kWidth + 10, kHeight + 10, kWidth + 20, kHeight + 20};
    Check(RedXe::SaveWindowScreenshot(window.get(), cropped.c_str(), &outside) == E_INVALIDARG, L"a crop outside the client area is refused", success);
    window.reset();
    std::filesystem::remove_all(directory, error);
    (void)UnregisterClassW(kClassName, GetModuleHandleW(nullptr));
}

// The production renderer on the hidden WARP host: device identity is reported, the swap chain owns a frame-latency
// waitable object (maximum latency one) that is signaled before the first frame and again after a presented frame,
// and the adapter re-check is a no-op on WARP and on a window that sits on no monitor.
void TestRendererDeviceIdentity(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] renderer device identity and frame-latency waitable object\n";
    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    Check(SUCCEEDED(result), L"hidden host window initializes for the device identity test", success);
    if (FAILED(result))
    {
        return;
    }
    PluginManager plugins;
    AppSettings releaseSettings{};
    result = LoadDeployedSettings(kRedXeReleaseSettingsFileName, releaseSettings);
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(releaseSettings);
    }
    Check(SUCCEEDED(result), L"Release composition initializes for the device identity test", success);
    if (FAILED(result))
    {
        return;
    }
    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    Check(SUCCEEDED(result), L"dashboard initializes for the device identity test", success);
    if (FAILED(result))
    {
        return;
    }
    Renderer renderer;
    Check(renderer.FrameLatencyWaitableObject() == nullptr, L"no waitable object exists before device creation", success);
    result = renderer.Initialize(window.Get(), true, dashboard);
    Check(SUCCEEDED(result), L"renderer initializes on WARP for the device identity test", success);
    if (FAILED(result))
    {
        dashboard.Shutdown();
        return;
    }
    const Renderer::DeviceIdentity identity = renderer.DeviceInfo();
    Check(identity.warp && ! identity.adapterOwnsWindowMonitor, L"forced WARP reports a software device that owns no window monitor", success);
    Check(identity.adapterName[0] != L'\0', L"the device identity carries the adapter name", success);
    const HANDLE waitable             = renderer.FrameLatencyWaitableObject();
    const uint64_t waitableGeneration = renderer.FrameLatencyGeneration();
    Check(waitable != nullptr, L"the swap chain exposes its frame-latency waitable object", success);
    Check(waitable && WaitForSingleObject(waitable, 0) == WAIT_OBJECT_0, L"a free back buffer is signaled before the first frame", success);
    Check(renderer.EnsureDeviceForWindowMonitor() == S_FALSE, L"the adapter re-check keeps a forced WARP device", success);
    result = renderer.Render(0.0f, 0.0f);
    Check(SUCCEEDED(result), L"hidden host presents one frame through the waitable swap chain", success);
    const auto probeBefore = renderer.QueryProbeGraphics();
    const auto probeAfter  = renderer.QueryProbeGraphics();
    Check(probeBefore.generation != 0 && probeBefore.presentResult == S_OK && probeAfter.presentResult == S_OK &&
              probeBefore.presentCount == probeAfter.presentCount,
          L"diagnostic queries preserve the present count on a hidden WARP host",
          success);
    Check(waitable && WaitForSingleObject(waitable, 2000) == WAIT_OBJECT_0, L"the waitable object signals again once the presented frame is consumed", success);
    Check(renderer.FrameLatencyWaitableObject() == waitable, L"the waitable object is stable across frames", success);
    ContinuousFramePacer retainedPermit;
    retainedPermit.AcceptFrameLatency(waitableGeneration);
    retainedPermit.Reset();
    Check(retainedPermit.HasFrameLatency(renderer.FrameLatencyGeneration()) && WaitForSingleObject(waitable, 0) == WAIT_TIMEOUT,
          L"canceling a deadline retains consumed DXGI readiness without reacquiring its signal",
          success);
    result = dashboard.Resize(kHostWidth / 2, kHostHeight, window.Dpi());
    if (SUCCEEDED(result))
    {
        result = renderer.Resize(kHostWidth / 2, kHostHeight);
    }
    if (SUCCEEDED(result))
    {
        Check(renderer.FrameLatencyWaitableObject() == waitable && retainedPermit.HasFrameLatency(renderer.FrameLatencyGeneration()),
              L"resize preserves the waitable permit even when diagnostic buffers change",
              success);
        result = renderer.Render(1.0f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result) && renderer.FrameLatencyWaitableObject() != nullptr, L"resizing keeps the waitable swap chain flag", success);
    Check(renderer.QueryProbeGraphics().generation > probeAfter.generation, L"a real resize invalidates diagnostic presentation deltas", success);
    renderer.Shutdown();
    Check(renderer.FrameLatencyGeneration() == 0 && ! retainedPermit.HasFrameLatency(renderer.FrameLatencyGeneration()),
          L"a retired waitable object cannot reuse the retained permit",
          success);
    Check(renderer.QueryProbeGraphics().generation == 0 && renderer.QueryProbeGraphics().presentResult == E_UNEXPECTED,
          L"a released swap chain reports unavailable diagnostic values",
          success);
    Check(renderer.FrameLatencyWaitableObject() == nullptr && ! renderer.DeviceInfo().warp,
          L"shutdown releases the waitable object and clears the device identity",
          success);
    result = renderer.Initialize(window.Get(), true, dashboard);
    Check(SUCCEEDED(result) && renderer.FrameLatencyGeneration() > waitableGeneration && ! retainedPermit.HasFrameLatency(renderer.FrameLatencyGeneration()),
          L"recreating a waitable object rejects readiness from the previous lifetime",
          success);
    renderer.Shutdown();
    dashboard.Shutdown();
}

void TestReleaseHostIntegration(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] Release Matrix plugin and production host integration\n";
    MatrixRainGetTestDiagnosticsFn getDiagnostics = nullptr;
    {
        AttachedHostWindow window;
        HRESULT result = window.Initialize(kHostWidth, kHostHeight);
        Check(SUCCEEDED(result), L"hidden 2560x720 host window initializes", success);
        if (FAILED(result))
        {
            return;
        }

        PluginManager plugins;
        AppSettings releaseSettings{};
        result = LoadDeployedSettings(kRedXeReleaseSettingsFileName, releaseSettings);
        if (SUCCEEDED(result))
        {
            result = plugins.Initialize(releaseSettings);
        }
        Check(SUCCEEDED(result), L"Release plugin composition initializes", success);
        Check(plugins.ProviderCount() == 1 && plugins.WidgetCount() == 1, L"Release composition contains one active-page provider and widget", success);
        const AdaptiveWidgetPlacement releasePlacement = plugins.AdaptivePlacementAt(0);
        Check(plugins.UsesAdaptivePlacementAt(0) && releasePlacement.depth == 1 && releasePlacement.steps[0] == LayoutSplitStep{LayoutAxis::LongSide, 0, 1, 1},
              L"Release manager stages only the active page and preserves its full-display adaptive instance",
              success);
        Check(
            GetModuleHandleW(L"RotatingTriangle.dll") != nullptr, L"Release static discovery maps the gallery triangle DLL without creating its page", success);
        Check(GetModuleHandleW(L"ProcessViewer.dll") != nullptr, L"Release static discovery maps the process viewer DLL without creating its page", success);
        Check(GetModuleHandleW(L"StudioClock.dll") != nullptr, L"Release static discovery maps the Studio Clock DLL without creating its page", success);
        Check(GetModuleHandleW(L"DeskClock.dll") != nullptr, L"Release static discovery maps the Desk Clock DLL without creating its page", success);
        Check(GetModuleHandleW(L"Launcher.dll") != nullptr, L"Release static discovery maps the gallery launcher DLL without creating its page", success);
        Check(GetModuleHandleW(L"Weather.dll") != nullptr, L"Release static discovery maps the gallery weather DLL without creating its page", success);
        StudioClockTestDiagnostics inactiveClock{};
        Check(SUCCEEDED(ReadStudioClockDiagnostics(inactiveClock)) && inactiveClock.liveProviderCount == 0 && inactiveClock.liveWidgetCount == 0 &&
                  inactiveClock.liveSharedDeviceResourceSetCount == 0,
              L"inactive gallery Studio Clock owns no provider, widget, or device resources",
              success);
        DeskClockTestDiagnostics inactiveDeskClock{};
        Check(SUCCEEDED(ReadDeskClockDiagnostics(inactiveDeskClock)) && inactiveDeskClock.liveProviders == 0 && inactiveDeskClock.liveWidgets == 0 &&
                  inactiveDeskClock.liveDeviceResourceSets == 0,
              L"inactive gallery Desk Clock owns no provider, widget, or device resources",
              success);
        if (FAILED(result))
        {
            return;
        }

        getDiagnostics = GetMatrixDiagnosticsFunction();
        Check(getDiagnostics != nullptr, L"Matrix lifetime diagnostics export resolves", success);
        if (! getDiagnostics)
        {
            return;
        }
        Check(getDiagnostics(nullptr) == E_POINTER, L"Matrix diagnostics rejects a null record", success);
        MatrixRainTestDiagnostics shortDiagnostics{sizeof(uint32_t), 0, 0, 0};
        Check(getDiagnostics(&shortDiagnostics) == E_INVALIDARG, L"Matrix diagnostics rejects a short record", success);

        MatrixRainTestDiagnostics diagnostics{};
        result = ReadMatrixDiagnostics(diagnostics);
        Check(SUCCEEDED(result) && diagnostics.liveProviderCount == 1 && diagnostics.liveWidgetCount == 1 && diagnostics.liveDeviceResourceSetCount == 0,
              L"plugin manager owns one Matrix provider/widget before device initialization",
              success);

        DashboardHost dashboard;
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
        Check(SUCCEEDED(result), L"production dashboard host initializes without showing a window", success);
        const WidgetPlacement placement = dashboard.PlacementAt(0);
        Check(placement.x == 0.0f && placement.y == 0.0f && placement.width == 2560.0f && placement.height == 720.0f,
              L"sole Matrix widget fills the design canvas",
              success);
        Check(dashboard.RequiresContinuousFrames(), L"Matrix descriptor makes the host continuous", success);
        uint32_t scheduledDelay = 123;
        Check(dashboard.GetNextFrameDelayMilliseconds(nullptr) == E_POINTER, L"scheduled-frame aggregation rejects a null output", success);
        Check(dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay) == S_FALSE && scheduledDelay == 0,
              L"a dashboard without scheduled widgets publishes no deadline",
              success);
        if (FAILED(result))
        {
            return;
        }

        Renderer renderer;
        result = renderer.Initialize(window.Get(), true, dashboard);
        Check(SUCCEEDED(result), L"production renderer initializes a hidden WARP swap chain", success);
        if (FAILED(result))
        {
            return;
        }
        result = ReadMatrixDiagnostics(diagnostics);
        Check(SUCCEEDED(result) && diagnostics.liveDeviceResourceSetCount == 1, L"renderer creates exactly one Matrix device-resource set", success);

        (void)renderer.PrepareWidgets();

        result = renderer.Render(0.0f, 0.0f);
        Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 1 && renderer.LastFrameSuccessfulWidgetCount() == 1,
              L"hidden production host renders and presents the Matrix widget",
              success);

        result = dashboard.Resize(0, 0, window.Dpi());
        if (SUCCEEDED(result))
        {
            result = renderer.Resize(0, 0);
        }
        if (SUCCEEDED(result))
        {
            (void)renderer.PrepareWidgets();
            result = renderer.Render(1.0f, 1.0f / 60.0f);
        }
        Check(SUCCEEDED(result) && renderer.IsSuspended() && renderer.LastFrameWidgetCount() == 0,
              L"zero-sized host suspends without invoking a widget",
              success);

        result = dashboard.Resize(kHostWidth, kHostHeight, window.Dpi());
        if (SUCCEEDED(result))
        {
            result = renderer.Resize(kHostWidth, kHostHeight);
        }
        if (SUCCEEDED(result))
        {
            (void)renderer.PrepareWidgets();
            result = renderer.Render(2.0f, 1.0f / 60.0f);
        }
        Check(SUCCEEDED(result) && ! renderer.IsSuspended() && renderer.LastFrameSuccessfulWidgetCount() == 1,
              L"restored host resumes Matrix rendering",
              success);

        renderer.Shutdown();
        dashboard.Shutdown();
        result = ReadMatrixDiagnostics(diagnostics);
        Check(SUCCEEDED(result) && diagnostics.liveProviderCount == 1 && diagnostics.liveWidgetCount == 1 && diagnostics.liveDeviceResourceSetCount == 0,
              L"host shutdown releases Matrix device resources before plugin objects",
              success);

        AppSettings changed = releaseSettings;
        constexpr std::string_view changedMatrix =
            R"json({"seed":2000,"glyphHeightDips":18,"densityPercent":80,"speedPercent":100,"trailLengthGlyphs":18,"mutationPerSecond":8,"headColor":"#F6FFF6","trailColor":"#33FF33","glowPercent":35})json";
        result = SetJsonObjectSettings(changedMatrix, changed.dashboard.pages[0].widgets[0].privateConfiguration);
        if (SUCCEEDED(result))
        {
            result = plugins.Reconfigure(changed);
        }
        Check(SUCCEEDED(result) && plugins.WidgetCount() == 1, L"host transactionally applies changed effective widget settings", success);
        result = ReadMatrixDiagnostics(diagnostics);
        Check(SUCCEEDED(result) && diagnostics.liveProviderCount == 1 && diagnostics.liveWidgetCount == 1 && diagnostics.liveDeviceResourceSetCount == 0,
              L"transactional reconfigure leaves one live provider and widget",
              success);

        AppSettings invalid          = changed;
        PluginSettings* matrixPlugin = FindPluginSettings(invalid, "builtin.matrix-rain");
        if (matrixPlugin)
        {
            matrixPlugin->enabled = false;
        }
        const HRESULT invalidResult = plugins.Reconfigure(invalid);
        Check(FAILED(invalidResult) && plugins.WidgetCount() == 1, L"invalid plugin references preserve the active page transactionally", success);

        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
        if (SUCCEEDED(result))
        {
            result = renderer.Initialize(window.Get(), true, dashboard);
        }
        if (SUCCEEDED(result))
        {
            (void)renderer.PrepareWidgets();
            result = renderer.Render(3.0f, 1.0f / 60.0f);
        }
        Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 1, L"reconfigured Matrix renders through the production host", success);
        renderer.Shutdown();
        dashboard.Shutdown();
    }

    MatrixRainTestDiagnostics finalDiagnostics{sizeof(MatrixRainTestDiagnostics), 0, 0, 0};
    const HRESULT result = getDiagnostics ? getDiagnostics(&finalDiagnostics) : E_UNEXPECTED;
    Check(SUCCEEDED(result) && finalDiagnostics.liveProviderCount == 0 && finalDiagnostics.liveWidgetCount == 0 &&
              finalDiagnostics.liveDeviceResourceSetCount == 0,
          L"Release host teardown leaves no Matrix objects or device-resource sets",
          success);
}

void TestStudioClockScheduling(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] Studio Clock scheduled production host integration\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"name":"Clock","widgets":[{"plugin":"builtin.studio-clock"}]}]})json";
    constexpr std::string_view changedConfiguration =
        R"json({"showSecondProgress":true,"externalDotsAlwaysOn":true,"showSeconds":true,"secondsColor":"#00EE44","showDate":true,"dateFormat":"yyyy-mm-dd","timeColor":"#E0E0FF","glowPercent":35})json";

    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 1 && plugins.WidgetCount() == 1, L"Studio Clock production composition initializes", success);
    if (FAILED(result))
    {
        return;
    }

    const StudioClockSetTestTimeFn setTime = ResolveFunction<StudioClockSetTestTimeFn>(GetModuleHandleW(L"StudioClock.dll"), kStudioClockSetTestTimeExport);
    Check(setTime != nullptr, L"Studio Clock deterministic-time export resolves", success);
    if (! setTime)
    {
        return;
    }
    const StudioClockTestTime initialTime{sizeof(StudioClockTestTime), 2024, 12, 31, 23, 59, 46, 0};
    result = setTime(&initialTime);

    StudioClockTestDiagnostics diagnostics{};
    if (SUCCEEDED(result))
    {
        result = ReadStudioClockDiagnostics(diagnostics);
    }
    Check(SUCCEEDED(result) && diagnostics.liveProviderCount == 1 && diagnostics.liveWidgetCount == 1 && diagnostics.liveSharedDeviceResourceSetCount == 0 &&
              diagnostics.liveConstantBufferCount == 0,
          L"Studio Clock manager owns CPU objects before renderer initialization",
          success);

    AppSettings invalid         = settings;
    result                      = SetJsonObjectSettings(R"json({"showSeconds":true})json", invalid.dashboard.pages[0].widgets[0].privateConfiguration);
    const HRESULT invalidResult = SUCCEEDED(result) ? plugins.Reconfigure(invalid) : result;
    Check(FAILED(invalidResult) && plugins.WidgetCount() == 1, L"invalid Studio Clock live settings preserve the active widget", success);

    AppSettings changed = settings;
    result              = SetJsonObjectSettings(changedConfiguration, changed.dashboard.pages[0].widgets[0].privateConfiguration);
    if (SUCCEEDED(result))
    {
        result = plugins.Reconfigure(changed);
    }
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 1 && plugins.WidgetCount() == 1,
          L"valid Studio Clock live settings replace the widget transactionally",
          success);
    if (FAILED(result))
    {
        return;
    }

    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    Check(SUCCEEDED(result) && ! dashboard.RequiresContinuousFrames(),
          L"Studio Clock remains a scheduled static widget instead of continuous animation",
          success);
    uint32_t scheduledDelay = 0;
    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && scheduledDelay == 1001, L"Studio Clock publishes the guarded next-second boundary through DashboardHost", success);
    if (FAILED(result))
    {
        return;
    }

    Renderer renderer;
    result = renderer.Initialize(window.Get(), true, dashboard);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.0f, 0.0f);
    }
    if (SUCCEEDED(result))
    {
        result = ReadStudioClockDiagnostics(diagnostics);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 1 && diagnostics.lastMapCount == 1 && diagnostics.lastDrawCount == 2 &&
              diagnostics.lastInstanceCount == 804 && diagnostics.liveSharedDeviceResourceSetCount == 1 && diagnostics.liveConstantBufferCount == 1,
          L"Studio Clock renders configured maximum content with glow within its resource budgets",
          success);

    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.1f, 0.1f);
    }
    if (SUCCEEDED(result))
    {
        result = ReadStudioClockDiagnostics(diagnostics);
    }
    Check(SUCCEEDED(result) && diagnostics.lastMapCount == 0, L"an unrelated host frame reuses Studio Clock constants", success);

    const StudioClockTestTime rolledTime{sizeof(StudioClockTestTime), 2024, 12, 31, 23, 59, 47, 0};
    if (SUCCEEDED(result))
    {
        result = setTime(&rolledTime);
    }
    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && scheduledDelay == 1, L"a changed wall-clock bucket requests one immediate corrective frame", success);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(1.0f, 0.9f);
    }
    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && scheduledDelay == 1001, L"the corrective frame establishes a fresh second deadline", success);

    renderer.Shutdown();
    dashboard.Shutdown();
    result = ReadStudioClockDiagnostics(diagnostics);
    Check(SUCCEEDED(result) && diagnostics.liveProviderCount == 1 && diagnostics.liveWidgetCount == 1 && diagnostics.liveSharedDeviceResourceSetCount == 0 &&
              diagnostics.liveConstantBufferCount == 0,
          L"Studio Clock host shutdown releases device resources before plugin CPU objects",
          success);
    (void)setTime(nullptr);
}

void TestDeskClockScheduling(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] Desk Clock scheduled flip production host integration\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"name":"Clock","widgets":[{"plugin":"builtin.desk-clock"}]}]})json";
    constexpr std::string_view changedConfiguration =
        R"json({"flipDurationMilliseconds":300,"cardColor":"#D02030","digitColor":"#F0F0FF","dateColor":"#C0C0D0"})json";

    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 1 && plugins.WidgetCount() == 1, L"Desk Clock production composition initializes", success);
    if (FAILED(result))
    {
        return;
    }

    const HMODULE module                               = GetModuleHandleW(L"DeskClock.dll");
    const DeskClockSetTestTimeFn setTime               = ResolveFunction<DeskClockSetTestTimeFn>(module, kDeskClockSetTestTimeExport);
    const DeskClockGetTestDiagnosticsFn getDiagnostics = ResolveFunction<DeskClockGetTestDiagnosticsFn>(module, kDeskClockGetTestDiagnosticsExport);
    Check(setTime != nullptr && getDiagnostics != nullptr, L"Desk Clock deterministic test exports resolve", success);
    if (! setTime || ! getDiagnostics)
    {
        return;
    }
    Check(getDiagnostics(nullptr) == E_POINTER, L"Desk Clock diagnostics rejects a null record", success);
    DeskClockTestDiagnostics shortDiagnostics{sizeof(uint32_t)};
    Check(getDiagnostics(&shortDiagnostics) == E_INVALIDARG, L"Desk Clock diagnostics rejects a short record", success);

    const DeskClockTestTime initialTime{sizeof(DeskClockTestTime), 2024, 8, 6, 31, 19, 59, 59, 500};
    result = setTime(&initialTime);
    DeskClockTestDiagnostics diagnostics{};
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(diagnostics);
    }
    Check(SUCCEEDED(result) && diagnostics.liveProviders == 1 && diagnostics.liveWidgets == 1 && diagnostics.liveDeviceResourceSets == 0,
          L"Desk Clock manager owns bounded CPU objects before renderer initialization",
          success);

    AppSettings invalid = settings;
    result              = SetJsonObjectSettings(R"json({"flipDurationMilliseconds":100})json", invalid.dashboard.pages[0].widgets[0].privateConfiguration);
    const HRESULT invalidResult = SUCCEEDED(result) ? plugins.Reconfigure(invalid) : result;
    Check(FAILED(invalidResult) && plugins.WidgetCount() == 1, L"invalid Desk Clock live settings preserve the active widget", success);

    AppSettings changed = settings;
    result              = SetJsonObjectSettings(changedConfiguration, changed.dashboard.pages[0].widgets[0].privateConfiguration);
    if (SUCCEEDED(result))
    {
        result = plugins.Reconfigure(changed);
    }
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 1 && plugins.WidgetCount() == 1,
          L"valid Desk Clock live settings replace the widget transactionally",
          success);
    if (FAILED(result))
    {
        (void)setTime(nullptr);
        return;
    }

    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    Check(SUCCEEDED(result) && ! dashboard.RequiresContinuousFrames(), L"Desk Clock is scheduled and remains idle between displayed seconds", success);
    uint32_t scheduledDelay = 0;
    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && scheduledDelay == 1, L"an uninitialized Desk Clock requests one immediate bootstrap frame", success);
    if (FAILED(result))
    {
        (void)setTime(nullptr);
        return;
    }

    Renderer renderer;
    result = renderer.Initialize(window.Get(), true, dashboard);
    DeskClockTestDiagnostics beforeRender{};
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(beforeRender);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.0f, 0.0f);
    }
    DeskClockTestDiagnostics afterStatic{};
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(afterStatic);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 1 && afterStatic.liveDeviceResourceSets == 1 &&
              afterStatic.constantUploads == beforeRender.constantUploads + 1 && afterStatic.drawCalls == beforeRender.drawCalls + 2,
          L"Desk Clock renders one static upload and two batched draws at 2560x720",
          success);

    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && scheduledDelay == 500, L"Desk Clock publishes the exact remaining delay to the next second", success);

    const DeskClockTestTime rolledTime{sizeof(DeskClockTestTime), 2024, 8, 6, 31, 20, 0, 0, 0};
    if (SUCCEEDED(result))
    {
        result = setTime(&rolledTime);
    }
    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && scheduledDelay == 1, L"a changed Desk Clock sample requests one immediate corrective frame", success);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(1.0f, 0.001f);
    }
    DeskClockTestDiagnostics duringFlip{};
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(duringFlip);
    }
    Check(SUCCEEDED(result) && duringFlip.constantUploads == afterStatic.constantUploads + 1 && duringFlip.drawCalls == afterStatic.drawCalls + 2,
          L"an active half-flap uses one upload and two bounded draws",
          success);
    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && scheduledDelay == 1, L"Desk Clock requests smooth frames only while its flap moves", success);

    if (SUCCEEDED(result))
    {
        result = renderer.Render(1.351f, 0.350f);
    }
    DeskClockTestDiagnostics afterFlip{};
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(afterFlip);
    }
    if (SUCCEEDED(result))
    {
        result = dashboard.GetNextFrameDelayMilliseconds(&scheduledDelay);
    }
    Check(SUCCEEDED(result) && afterFlip.drawCalls == duringFlip.drawCalls + 2 && scheduledDelay >= 640 && scheduledDelay <= 650,
          L"Desk Clock returns to two static draws and a blocked deadline after the flip",
          success);

    const uint64_t hiddenSamples = afterFlip.timeSamples;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(afterFlip);
    }
    Check(SUCCEEDED(result) && afterFlip.timeSamples == hiddenSamples, L"an inactive Desk Clock interval performs no plugin-owned clock work", success);

    renderer.Shutdown();
    dashboard.Shutdown();
    result = ReadDeskClockDiagnostics(afterFlip);
    Check(SUCCEEDED(result) && afterFlip.liveDeviceResourceSets == 0, L"Desk Clock host shutdown releases all device resources", success);
    (void)setTime(nullptr);
}

void TestDataProviderLookup(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] Shared host data-provider lookup\n";
    PluginHost host;

    Check(host.GetDataProvider("builtin.system-data", nullptr) == E_POINTER, L"host data-provider lookup rejects a null output", success);

    IRedXeDataProvider* invalid = reinterpret_cast<IRedXeDataProvider*>(1);
    HRESULT result              = host.GetDataProvider("", &invalid);
    Check(result == E_INVALIDARG && ! invalid, L"host data-provider lookup rejects an invalid ID", success);

    IRedXeDataProvider* uncleared = reinterpret_cast<IRedXeDataProvider*>(1);
    result                        = host.GetDataProvider("missing", &uncleared);
    Check(result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) && ! uncleared, L"unknown host data-provider lookup clears its output", success);

    wil::com_ptr_nothrow<IRedXeDataProvider> first;
    wil::com_ptr_nothrow<IRedXeDataProvider> second;
    result = host.GetDataProvider("builtin.system-data", first.put());
    if (SUCCEEDED(result))
    {
        result = host.GetDataProvider("builtin.system-data", second.put());
    }

    wil::com_ptr_nothrow<IUnknown> firstIdentity;
    wil::com_ptr_nothrow<IUnknown> secondIdentity;
    if (SUCCEEDED(result))
    {
        result = first.query_to(firstIdentity.put());
    }
    if (SUCCEEDED(result))
    {
        result = second.query_to(secondIdentity.put());
    }
    Check(SUCCEEDED(result) && firstIdentity.get() == secondIdentity.get(), L"repeated host lookup shares one provider runtime", success);

    const RedXeDataSetDescriptor* descriptors = nullptr;
    uint32_t descriptorCount                  = 0;
    if (SUCCEEDED(result))
    {
        result = first->GetDataSets(&descriptors, &descriptorCount);
    }
    Check(SUCCEEDED(result) && descriptors && descriptorCount == 24, L"host data provider exposes its source datasets", success);

    wil::com_ptr_nothrow<IRedXeDataProvider> unsupported;
    result = host.GetDataProvider("builtin.rotating-triangle", unsupported.put());
    Check(result == E_NOINTERFACE && ! unsupported, L"host data-provider lookup rejects a widget-only plugin", success);
}

void TestProcessViewerSubscription(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] Process Viewer data subscription\n";
    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        constexpr std::string_view processViewerComposition =
            R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.process-viewer"},{"plugin":"builtin.process-viewer"}]}]})json";
        result = ParseAppSettingsJson(processViewerComposition, settings);
    }
    Check(SUCCEEDED(result), L"Process Viewer isolated composition is parsed", success);
    if (FAILED(result))
    {
        return;
    }

    // Diagnostics survive earlier plugin-manager instances in this process.
    // Compare delivery with the pre-creation count, including on the repeated run.
    ProcessViewerTestDiagnostics beforeCreation{};
    if (GetProcessViewerDiagnosticsFunction())
    {
        result = ReadProcessViewerDiagnostics(beforeCreation);
        Check(SUCCEEDED(result), L"Process Viewer pre-creation diagnostics resolve", success);
        if (FAILED(result))
        {
            return;
        }
    }
    ProcessViewerGetTestDiagnosticsFn getDiagnostics = nullptr;
    {
        PluginManager plugins;
        result = plugins.Initialize(settings);
        Check(SUCCEEDED(result) && plugins.ProviderCount() == 1 && plugins.WidgetCount() == 2 && plugins.GpuWidgetAt(0) != nullptr &&
                  plugins.GpuWidgetAt(1) != nullptr && plugins.ScheduledWidgetAt(0) != nullptr && plugins.ScheduledWidgetAt(1) != nullptr &&
                  plugins.InteractiveWidgetAt(0) != nullptr && plugins.InteractiveWidgetAt(1) != nullptr && plugins.WindowWidgetAt(0) == nullptr &&
                  plugins.WindowWidgetAt(1) == nullptr,
              L"two Process Viewers share one widget provider as GPU scheduled interactive widgets",
              success);
        if (FAILED(result))
        {
            return;
        }

        getDiagnostics = GetProcessViewerDiagnosticsFunction();
        Check(getDiagnostics != nullptr, L"Process Viewer diagnostics export resolves", success);
        if (! getDiagnostics)
        {
            return;
        }
        Check(getDiagnostics(nullptr) == E_POINTER, L"Process Viewer diagnostics rejects a null record", success);
        ProcessViewerTestDiagnostics shortDiagnostics{sizeof(uint32_t)};
        Check(getDiagnostics(&shortDiagnostics) == E_INVALIDARG, L"Process Viewer diagnostics rejects a short record", success);

        ProcessViewerTestDiagnostics diagnostics{};
        result = ReadProcessViewerDiagnostics(diagnostics);
        Check(SUCCEEDED(result) && diagnostics.liveProviderCount == 1 && diagnostics.liveWidgetCount == 2 && diagnostics.liveSubscriptionCount == 2 &&
                  diagnostics.configuredTopN == 10 && diagnostics.sampleCount == beforeCreation.sampleCount,
              L"both Process Viewer subscriptions are inactive until shown",
              success);

        DashboardHost dashboard;
        if (SUCCEEDED(result))
        {
            result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
        }
        Check(SUCCEEDED(result) && ! dashboard.RequiresContinuousFrames(), L"hidden Process Viewer attaches without requesting GPU frames", success);
        if (SUCCEEDED(result))
        {
            result = dashboard.SetWidgetsVisible(true);
        }

        const ULONGLONG deadline = GetTickCount64() + 5000;
        while (SUCCEEDED(result) && GetTickCount64() < deadline)
        {
            window.PumpMessages();
            result = ReadProcessViewerDiagnostics(diagnostics);
            if (FAILED(result) || (diagnostics.sampleCount > beforeCreation.sampleCount && diagnostics.lastPublishedRowCount > 0))
            {
                break;
            }
            (void)MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
        Check(SUCCEEDED(result) && diagnostics.sampleCount > beforeCreation.sampleCount && diagnostics.lastPublishedRowCount > 0 &&
                  diagnostics.lastPublishedRowCount <= diagnostics.configuredTopN,
              L"visible Process Viewers receive and bound a shared live process snapshot",
              success);

        if (SUCCEEDED(result))
        {
            result = dashboard.SetWidgetsVisible(false);
        }
        if (SUCCEEDED(result))
        {
            result = ReadProcessViewerDiagnostics(diagnostics);
        }
        const uint32_t quiescedSampleCount = diagnostics.sampleCount;
        std::this_thread::sleep_for(std::chrono::milliseconds(2200));
        if (SUCCEEDED(result))
        {
            result = ReadProcessViewerDiagnostics(diagnostics);
        }
        Check(
            SUCCEEDED(result) && diagnostics.sampleCount == quiescedSampleCount, L"hiding Process Viewers synchronously quiesces both subscriptions", success);
        dashboard.Shutdown();
    }

    ProcessViewerTestDiagnostics finalDiagnostics{};
    const HRESULT finalResult = getDiagnostics ? ReadProcessViewerDiagnostics(finalDiagnostics) : E_UNEXPECTED;
    Check(SUCCEEDED(finalResult) && finalDiagnostics.liveProviderCount == 0 && finalDiagnostics.liveWidgetCount == 0 &&
              finalDiagnostics.liveSubscriptionCount == 0,
          L"Process Viewer teardown releases provider, widget, and subscription objects",
          success);
}

void TestSystemDataViewers(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] System Data GPU viewer family\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"declare":{"Processes":{"plugin":"builtin.process-viewer","topN":32}},"pages":[{"name":"System","columns":[{"weight":3,"rows":[{"plugin":"builtin.system-pulse"},{"plugin":"builtin.cpu-meter"},{"plugin":"builtin.memory-meter"}]},{"weight":4,"rows":["Processes",{"plugin":"builtin.gpu-processes"}]},{"weight":3,"rows":[{"plugin":"builtin.network-meter"},{"plugin":"builtin.storage-meter"}]},{"weight":3,"rows":[{"plugin":"builtin.gpu-meter"},{"plugin":"builtin.thermal-meter"},{"plugin":"builtin.power-meter"}]}]}]})json";

    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    // topN 32 makes Process Viewer overflow its half-height tile, which the page-control checks below rely on.
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 10 && plugins.WidgetCount() == 10, L"System page creates ten GPU viewer providers", success);
    if (FAILED(result))
    {
        return;
    }
    bool allGpu    = true;
    bool anyWindow = false;
    for (size_t index = 0; index < plugins.WidgetCount(); ++index)
    {
        allGpu    = allGpu && plugins.GpuWidgetAt(index) != nullptr && plugins.ScheduledWidgetAt(index) != nullptr;
        anyWindow = anyWindow || plugins.WindowWidgetAt(index) != nullptr;
    }
    Check(allGpu && ! anyWindow, L"every System Data viewer exposes GPU and scheduled interfaces", success);

    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    Check(SUCCEEDED(result) && ! dashboard.RequiresContinuousFrames(), L"System page attaches without continuous animation", success);
    if (FAILED(result))
    {
        return;
    }

    Renderer renderer;
    result = renderer.Initialize(window.Get(), true, dashboard);
    Check(SUCCEEDED(result), L"System page initializes a hidden WARP swap chain", success);
    if (FAILED(result))
    {
        dashboard.Shutdown();
        return;
    }

    result = dashboard.SetWidgetsVisible(true);
    ProcessViewerTestDiagnostics diagnostics{};
    const ULONGLONG deadline = GetTickCount64() + 5000;
    while (SUCCEEDED(result) && GetTickCount64() < deadline)
    {
        window.PumpMessages();
        result = ReadProcessViewerDiagnostics(diagnostics);
        if (FAILED(result) || diagnostics.sampleCount > 0)
        {
            break;
        }
        (void)MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    Check(SUCCEEDED(result) && diagnostics.sampleCount > 0 && diagnostics.liveSubscriptionCount >= 10,
          L"visible System page delivers snapshots on shared ProcessViewer subscriptions",
          success);

    LARGE_INTEGER frequency{};
    LARGE_INTEGER start{};
    LARGE_INTEGER stop{};
    QueryPerformanceFrequency(&frequency);
    for (uint32_t frame = 0; frame < 8; ++frame)
    {
        result = RenderPreparedTestFrame(renderer, dashboard, static_cast<float>(frame) / 60.0f, 1.0f / 60.0f);
        if (FAILED(result))
        {
            break;
        }
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 10, L"WARP renders every System Data GPU widget", success);

    // A horizontal wheel sample is never used by a viewer: every one declines it for host page navigation.
    bool declinedHorizontal = true;
    for (size_t index = 0; index < plugins.WidgetCount(); ++index)
    {
        IRedXeInteractiveWidget* interactive = plugins.InteractiveWidgetAt(index);
        if (! interactive)
        {
            continue;
        }
        RedXePointerEvent wheel{sizeof(RedXePointerEvent), 1, RedXePointerKindMouse, RedXePointerPhaseHorizontalWheel, 8.0f, 8.0f};
        wheel.wheelDelta   = -120.0f;
        declinedHorizontal = declinedHorizontal && interactive->OnPointer(&wheel) == S_FALSE;
    }
    Check(declinedHorizontal, L"System Data viewers decline every horizontal wheel sample", success);

    // Process Viewer (slot 3, topN 32) overflows its half-height tile once its 32-row snapshot has arrived (the
    // sample counter above is process-wide, so wait for this widget's rows), then draws the shared page control;
    // tapping its second dot moves to page two and the next frame draws that page selected.
    const ULONGLONG rowsDeadline = GetTickCount64() + 8000;
    result                       = ReadProcessViewerDiagnostics(diagnostics);
    while (SUCCEEDED(result) && diagnostics.lastPublishedRowCount < 32 && GetTickCount64() < rowsDeadline)
    {
        window.PumpMessages();
        (void)MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        result = ReadProcessViewerDiagnostics(diagnostics);
    }
    for (uint32_t frame = 0; frame < 2 && SUCCEEDED(result); ++frame)
    {
        result = RenderPreparedTestFrame(renderer, dashboard, 0.8f + static_cast<float>(frame) / 60.0f, 1.0f / 60.0f);
    }
    if (SUCCEEDED(result))
    {
        result = ReadProcessViewerDiagnostics(diagnostics);
    }
    std::wcout << L"[       -- ] Process Viewer topN " << diagnostics.configuredTopN << L" rows " << diagnostics.lastPublishedRowCount << L" pages "
               << diagnostics.pageCount << L" dots at (" << diagnostics.pageDotFirstX << L", " << diagnostics.pageDotY << L") gap " << diagnostics.pageDotGap
               << L'\n';
    Check(SUCCEEDED(result) && diagnostics.lastPublishedRowCount == 32 && diagnostics.pageCount > 1 && diagnostics.pageDotGap > 0.0f &&
              diagnostics.pageIndex == 0,
          L"an overflowing Process Viewer draws page-control dots on its first page",
          success);
    if (IRedXeInteractiveWidget* processViewer = plugins.InteractiveWidgetAt(3);
        SUCCEEDED(result) && processViewer && diagnostics.pageCount > 1 && diagnostics.pageDotGap > 0.0f)
    {
        const RECT tile = dashboard.PixelBoundsAt(3, kHostWidth, kHostHeight);
        RedXePointerEvent tap{sizeof(RedXePointerEvent),
                              7,
                              RedXePointerKindTouch,
                              RedXePointerPhaseDown,
                              diagnostics.pageDotFirstX + diagnostics.pageDotGap,
                              diagnostics.pageDotY,
                              0,
                              static_cast<uint32_t>(tile.right - tile.left),
                              static_cast<uint32_t>(tile.bottom - tile.top),
                              window.Dpi()};
        const HRESULT down = processViewer->OnPointer(&tap);
        tap.phase          = RedXePointerPhaseUp;
        const HRESULT up   = processViewer->OnPointer(&tap);
        HRESULT rendered   = S_OK;
        for (uint32_t frame = 0; frame < 2 && SUCCEEDED(rendered); ++frame)
        {
            rendered = RenderPreparedTestFrame(renderer, dashboard, 1.0f + static_cast<float>(frame) / 60.0f, 1.0f / 60.0f);
        }
        result = ReadProcessViewerDiagnostics(diagnostics);
        Check(down == S_FALSE && up == S_OK && SUCCEEDED(rendered) && SUCCEEDED(result) && diagnostics.pageIndex == 1,
              L"a tap on the second page dot pages the Process Viewer forward (Down stays S_FALSE for raise)",
              success);
        tap.phase = RedXePointerPhaseDown;
        tap.x     = diagnostics.pageDotFirstX;
        (void)processViewer->OnPointer(&tap);
        tap.phase          = RedXePointerPhaseUp;
        const HRESULT back = processViewer->OnPointer(&tap);
        rendered           = RenderPreparedTestFrame(renderer, dashboard, 1.1f, 1.0f / 60.0f);
        result             = ReadProcessViewerDiagnostics(diagnostics);
        Check(back == S_OK && SUCCEEDED(rendered) && SUCCEEDED(result) && diagnostics.pageIndex == 0,
              L"a tap on the first page dot returns to page one",
              success);

        // With a page control showing, the wheel stays with the viewer even at its first page: consumed, nothing
        // moves, and the dashboard never changes page under it. Wheel-down then pages it; wheel-up at page one again.
        RedXePointerEvent wheel{sizeof(RedXePointerEvent), 1, RedXePointerKindMouse, RedXePointerPhaseWheel, 8.0f, 8.0f};
        wheel.wheelDelta        = 120.0f;
        const HRESULT upAtFirst = processViewer->OnPointer(&wheel);
        wheel.wheelDelta        = -120.0f;
        const HRESULT wheelDown = processViewer->OnPointer(&wheel);
        rendered                = RenderPreparedTestFrame(renderer, dashboard, 1.2f, 1.0f / 60.0f);
        result                  = ReadProcessViewerDiagnostics(diagnostics);
        Check(upAtFirst == S_OK && wheelDown == S_OK && SUCCEEDED(rendered) && SUCCEEDED(result) && diagnostics.pageIndex == 1,
              L"a paged viewer keeps wheel-up at its first page and pages forward on wheel-down",
              success);
        wheel.wheelDelta = 120.0f;
        (void)processViewer->OnPointer(&wheel);
        rendered = RenderPreparedTestFrame(renderer, dashboard, 1.3f, 1.0f / 60.0f);
        result   = ReadProcessViewerDiagnostics(diagnostics);
        Check(SUCCEEDED(rendered) && SUCCEEDED(result) && diagnostics.pageIndex == 0, L"wheel-up returns the viewer to its first page", success);
    }

    renderer.Shutdown();
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    if (SUCCEEDED(result))
    {
        result = RenderPreparedTestFrame(renderer, dashboard, 0.25f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 10, L"System Data widgets rebuild after device loss", success);

    QueryPerformanceCounter(&start);
    constexpr uint32_t kMeasuredFrames = 32;
    for (uint32_t frame = 0; frame < kMeasuredFrames; ++frame)
    {
        result = RenderPreparedTestFrame(renderer, dashboard, 0.5f + static_cast<float>(frame) / 60.0f, 1.0f / 60.0f);
        if (FAILED(result))
        {
            break;
        }
    }
    QueryPerformanceCounter(&stop);
    const double meanMs =
        (static_cast<double>(stop.QuadPart - start.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart)) / static_cast<double>(kMeasuredFrames);
    Check(SUCCEEDED(result) && meanMs < 50.0, L"System-page WARP CPU submit stays interactive", success);
    std::wcout << L"[       -- ] System page WARP mean frame " << meanMs << L" ms\n";

    uint32_t delay               = 0;
    const HRESULT systemSchedule = dashboard.GetNextFrameDelayMilliseconds(&delay);
    Check((systemSchedule == S_FALSE && delay == 0) || (systemSchedule == S_OK && delay == 33),
          L"System page parks when settled and schedules only bounded visible motion",
          success);

    // Use the actual process runtime's coalesced delivery messages and the dashboard's visual deadline, rather
    // than drawing unconditionally. This is a hidden WARP production-host soak; it never activates the desktop.
    PluginHost& runtime = PluginHost::Instance();
    runtime.SetUiInvalidateTarget(window.Get());
    const auto clearTarget          = wil::scope_exit([&] { runtime.SetUiInvalidateTarget(nullptr); });
    result                          = dashboard.SetWidgetsVisible(true); // The manual renderer shutdown above drained subscriptions.
    const ULONGLONG soakStart       = GetTickCount64();
    const ULONGLONG soakEnd         = soakStart + 10'000;
    ULONGLONG nextFrame             = 0;
    ULONGLONG previousFrame         = soakStart;
    uint32_t soakFrames             = 0;
    uint32_t deliveredInvalidations = 0;
    bool invalidated                = true;
    bool validDeadlines             = true;
    while (SUCCEEDED(result) && GetTickCount64() < soakEnd)
    {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.hwnd == window.Get() && message.message == PluginHost::kDataSnapshotInvalidateMessage)
            {
                runtime.AcknowledgeUiInvalidate();
                invalidated = true;
                ++deliveredInvalidations;
            }
            else
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        const ULONGLONG now = GetTickCount64();
        if (invalidated || (nextFrame != 0 && now >= nextFrame))
        {
            result = RenderPreparedTestFrame(
                renderer, dashboard, 2.0f + static_cast<float>(now - soakStart) / 1000.0f, static_cast<float>(now - previousFrame) / 1000.0f);
            previousFrame = now;
            ++soakFrames;
            invalidated            = false;
            delay                  = 0;
            const HRESULT schedule = dashboard.GetNextFrameDelayMilliseconds(&delay);
            validDeadlines         = validDeadlines && ((schedule == S_FALSE && delay == 0) || (schedule == S_OK && delay == 33));
            nextFrame              = schedule == S_OK ? GetTickCount64() + delay : 0;
        }
        const ULONGLONG afterFrame = GetTickCount64();
        const ULONGLONG wake       = nextFrame == 0 ? soakEnd : (std::min)(nextFrame, soakEnd);
        const DWORD wait           = wake > afterFrame ? static_cast<DWORD>(wake - afterFrame) : 0;
        (void)MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    Check(SUCCEEDED(result) && validDeadlines && deliveredInvalidations > 0 && soakFrames > 0 && soakFrames <= 310 + deliveredInvalidations &&
              ! dashboard.RequiresContinuousFrames(),
          L"scheduled System host soak follows coalesced delivery and parked/33 ms deadlines",
          success);
    std::wcout << L"[       -- ] System scheduled soak: " << soakFrames << L" frames, " << deliveredInvalidations << L" coalesced deliveries in 10 seconds\n";
    runtime.SetUiInvalidateTarget(nullptr);

    if (SUCCEEDED(result))
    {
        result = dashboard.SetWidgetsVisible(false);
    }
    if (SUCCEEDED(result))
    {
        result = ReadProcessViewerDiagnostics(diagnostics);
    }
    const uint32_t quiescedSampleCount = diagnostics.sampleCount;
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    if (SUCCEEDED(result))
    {
        result = ReadProcessViewerDiagnostics(diagnostics);
    }
    Check(SUCCEEDED(result) && diagnostics.sampleCount == quiescedSampleCount, L"hiding the System page drains every data subscription", success);

    renderer.Shutdown();
    dashboard.Shutdown();
}

void TestDebugHostComposition(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] Debug multi-plugin production host integration\n";
    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    Check(SUCCEEDED(result), L"Debug hidden host window initializes", success);
    if (FAILED(result))
    {
        return;
    }

    PluginManager plugins;
    AppSettings settings{};
    result = LoadDeployedSettings(kRedXeDebugSettingsFileName, settings);
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 3 && plugins.WidgetCount() == 3,
          L"Debug composition constructs launcher, triangle, and Matrix on the first page",
          success);
    if (FAILED(result))
    {
        return;
    }

    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    Check(SUCCEEDED(result), L"Debug dashboard attaches the GPU widgets while hidden", success);
    Check(dashboard.GpuWidgetAt(0) != nullptr && dashboard.GpuWidgetAt(1) != nullptr && dashboard.GpuWidgetAt(2) != nullptr &&
              dashboard.InteractiveWidgetAt(0) != nullptr && ! dashboard.HasWindowWidgets(),
          L"Debug dashboard exposes launcher, triangle, and Matrix GPU mechanisms and no native container",
          success);
    Check(dashboard.PlacementAt(0) == WidgetPlacement{0.0f, 0.0f, 640.0f, 720.0f} &&
              dashboard.PlacementAt(1) == WidgetPlacement{640.0f, 0.0f, 640.0f, 720.0f} &&
              dashboard.PlacementAt(2) == WidgetPlacement{1280.0f, 0.0f, 1280.0f, 720.0f},
          L"Debug dashboard compiles the adaptive layout onto the design canvas",
          success);
    // No shipped page places a native-window widget, so nothing sits over the swap chain and every shipped page
    // can present with independent flip.
    Check(GetWindow(window.Get(), GW_CHILD) == nullptr, L"the shipped Debug first page creates no child HWND over the swap chain", success);
    if (FAILED(result))
    {
        return;
    }

    result = dashboard.SetWidgetsVisible(true);
    if (SUCCEEDED(result))
    {
        result = dashboard.SetWidgetsVisible(false);
    }
    Check(SUCCEEDED(result), L"production host propagates widget resume and quiesce transitions", success);

    Renderer renderer;
    result = renderer.Initialize(window.Get(), true, dashboard);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.5f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 3 && renderer.LastFrameSuccessfulWidgetCount() == 3,
          L"Debug WARP frame renders every GPU widget of the first page",
          success);

    renderer.Shutdown();
    dashboard.Shutdown();
    window.PumpMessages();
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class PausedDataSink final : public RedXeComObject<PausedDataSink, IRedXeDataSink>
{
public:
    wil::unique_event_nothrow entered{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    wil::unique_event_nothrow resume{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<uint32_t> callbacks{0};
    std::atomic<bool> timedOut{false};

    HRESULT STDMETHODCALLTYPE OnDataSnapshot(const RedXeDataSnapshot*) noexcept override
    {
        callbacks.fetch_add(1, std::memory_order_relaxed);
        SetEvent(entered.get());
        if (WaitForSingleObject(resume.get(), 5000) != WAIT_OBJECT_0)
            timedOut.store(true, std::memory_order_relaxed);
        return S_OK;
    }
};
#pragma warning(pop)

void TestSubscriptionDrain(bool& success)
{
    std::wcout << L"[ RUN      ] subscription callback drain and slot reuse\n";
    PluginHost host;
    wil::com_ptr_nothrow<IRedXeDataProvider> provider;
    HRESULT result = host.GetDataProvider("builtin.system-data", provider.put());
    Check(SUCCEEDED(result), L"the production data provider is available for drain tests", success);
    if (FAILED(result))
        return;
    for (bool release : {false, true, false, true})
    {
        wil::com_ptr_nothrow<PausedDataSink> sink;
        sink.attach(new PausedDataSink());
        wil::unique_event_nothrow started{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        wil::unique_event_nothrow returned{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        if (! sink->entered || ! sink->resume || ! started || ! returned)
        {
            Check(false, L"callback barriers can be created", success);
            return;
        }
        const auto unblock = wil::scope_exit([&]() noexcept { SetEvent(sink->resume.get()); });
        wil::com_ptr_nothrow<IRedXeDataSubscription> subscription;
        const RedXeDataSubscriptionOptions options{sizeof(options), "cpu.summary", 1000};
        result = provider->Subscribe(&options, sink.get(), subscription.put());
        if (SUCCEEDED(result))
            result = subscription->SetActive(TRUE);
        const bool entered = SUCCEEDED(result) && WaitForSingleObject(sink->entered.get(), 5000) == WAIT_OBJECT_0;
        Check(entered, L"the worker enters a controlled callback", success);
        if (! entered)
            return;
        HRESULT operationResult = S_OK;
        std::jthread operation([&]()
        {
            SetEvent(started.get());
            if (release)
                subscription.reset();
            else
                operationResult = subscription->SetActive(FALSE);
            SetEvent(returned.get());
        });
        Check(WaitForSingleObject(started.get(), 2000) == WAIT_OBJECT_0, L"the drain operation starts on a separate thread", success);
        Check(WaitForSingleObject(returned.get(), 150) == WAIT_TIMEOUT,
              release ? L"Release waits for the in-flight callback" : L"SetActive(FALSE) waits for the in-flight callback",
              success);
        SetEvent(sink->resume.get());
        Check(WaitForSingleObject(returned.get(), 2000) == WAIT_OBJECT_0, L"draining completes promptly after the callback returns", success);
        operation.join();
        Check(SUCCEEDED(operationResult) && ! sink->timedOut.load() && sink->callbacks.load() == 1,
              L"the callback completes normally and the drain succeeds",
              success);
        if (subscription)
        {
            Check(subscription->SetActive(FALSE) == S_OK, L"repeated deactivation is idempotent", success);
            ResetEvent(sink->entered.get());
            Check(subscription->SetActive(TRUE) == S_OK && WaitForSingleObject(sink->entered.get(), 2500) == WAIT_OBJECT_0,
                  L"a drained subscription can resume delivery",
                  success);
            Check(subscription->SetActive(FALSE) == S_OK, L"reactivated delivery drains again", success);
        }
    }
}

void TestReservedSubscriptionDrain(bool& success)
{
    std::wcout << L"[ RUN      ] reserved subscription callback drain\n";
    PluginHost host;
    wil::com_ptr_nothrow<IRedXeDataProvider> provider;
    if (FAILED(host.GetDataProvider("builtin.system-data", provider.put())))
    {
        Check(false, L"the provider initializes for the reservation test", success);
        return;
    }
    std::array<wil::com_ptr_nothrow<PausedDataSink>, 3> sinks;
    for (auto& sink : sinks)
        sink.attach(new PausedDataSink());
    std::array<wil::com_ptr_nothrow<IRedXeDataSubscription>, 3> subscriptions;
    // The first gate holds one worker pass while both test subscriptions become active for the next pass.
    const auto unblock = wil::scope_exit([&]() noexcept
    {
        for (auto& sink : sinks)
            SetEvent(sink->resume.get());
    });
    const RedXeDataSubscriptionOptions options{sizeof(options), "cpu.summary", 1000};
    for (size_t index = 0; index < sinks.size(); ++index)
    {
        if (! sinks[index]->entered || ! sinks[index]->resume || FAILED(provider->Subscribe(&options, sinks[index].get(), subscriptions[index].put())) ||
            FAILED(subscriptions[index]->SetActive(TRUE)))
        {
            Check(false, L"all reservation test subscriptions activate", success);
            return;
        }
        if (index == 0 && WaitForSingleObject(sinks[0]->entered.get(), 2500) != WAIT_OBJECT_0)
        {
            Check(false, L"the initial worker pass enters the setup gate", success);
            return;
        }
    }
    SetEvent(sinks[0]->resume.get());
    (void)subscriptions[0]->SetActive(FALSE);
    if (WaitForSingleObject(sinks[1]->entered.get(), 2500) != WAIT_OBJECT_0)
    {
        Check(false, L"the next worker pass reserves both test callbacks", success);
        return;
    }
    wil::unique_event_nothrow started{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    wil::unique_event_nothrow returned{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (! started || ! returned)
    {
        Check(false, L"the reservation operation barriers initialize", success);
        return;
    }
    HRESULT drainResult = E_PENDING;
    SetEvent(sinks[2]->resume.get());
    std::jthread operation([&]()
    {
        SetEvent(started.get());
        drainResult = subscriptions[2]->SetActive(FALSE);
        SetEvent(returned.get());
    });
    Check(WaitForSingleObject(started.get(), 2000) == WAIT_OBJECT_0 && WaitForSingleObject(returned.get(), 150) == WAIT_TIMEOUT &&
              WaitForSingleObject(sinks[2]->entered.get(), 0) == WAIT_TIMEOUT,
          L"deactivation waits even when the copied callback has not entered yet",
          success);
    SetEvent(sinks[1]->resume.get());
    operation.join();
    (void)subscriptions[1]->SetActive(FALSE);
    Check(drainResult == S_OK && sinks[2]->callbacks.load() == 1 && ! sinks[1]->timedOut.load() && ! sinks[2]->timedOut.load(),
          L"the reserved callback completes before deactivation returns",
          success);
}

void TestGpuTargetSizeNotification(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] GPU widget target-size notification\n";
    // Desk Clock is the widget whose resources depend on how highTier it is drawn: its glyph atlas is rasterized at a
    // resolution tier chosen from the reported target size. That makes it the honest end-to-end probe for the
    // callback -- a no-op implementation would leave the tier stuck at 1.
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"widgets":[)json"
                                              R"json({"plugin":"builtin.desk-clock"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 1, L"a Desk Clock page is composed for the size probe", success);
    if (FAILED(result))
    {
        return;
    }

    const DeskClockGetTestDiagnosticsFn getDiagnostics =
        ResolveFunction<DeskClockGetTestDiagnosticsFn>(GetModuleHandleW(L"DeskClock.dll"), kDeskClockGetTestDiagnosticsExport);
    Check(getDiagnostics != nullptr, L"Desk Clock diagnostics are reachable", success);
    if (! getDiagnostics)
    {
        return;
    }
    const auto read = [&](DeskClockTestDiagnostics& out) noexcept
    {
        out           = DeskClockTestDiagnostics{};
        out.sizeBytes = sizeof(out);
        return SUCCEEDED(getDiagnostics(&out));
    };

    DeskClockTestDiagnostics afterCreate{};
    Check(read(afterCreate) && afterCreate.targetSizeChanges >= 1, L"the host reports a target size once device resources exist", success);

    // A baseTier viewport keeps the atlas on the base tier.
    result = renderer.Resize(720, 300);
    DeskClockTestDiagnostics baseTier{};
    Check(SUCCEEDED(result) && read(baseTier) && baseTier.atlasScale == 1 && baseTier.atlasEdgePixels == 1024,
          L"a viewport below the design size keeps the base atlas tier",
          success);

    // Frames must not re-report: the size did not change.
    const uint64_t beforeFrames = baseTier.targetSizeChanges;
    for (uint32_t frame = 0; frame < 8; ++frame)
    {
        result = renderer.Render(static_cast<float>(frame) / 60.0f, 1.0f / 60.0f);
        if (FAILED(result))
        {
            break;
        }
    }
    DeskClockTestDiagnostics afterFrames{};
    Check(SUCCEEDED(result) && read(afterFrames) && afterFrames.targetSizeChanges == beforeFrames,
          L"rendering frames at an unchanged size reports nothing",
          success);

    const UINT changedDpi = window.Dpi() == 144 ? 192 : 144;
    result                = renderer.SetDpi(changedDpi);
    DeskClockTestDiagnostics afterDpi{};
    Check(SUCCEEDED(result) && read(afterDpi) && afterDpi.targetSizeChanges == beforeFrames + 1,
          L"a DPI-only change reports exactly one target notification",
          success);
    result = renderer.SetDpi(changedDpi);
    DeskClockTestDiagnostics repeatedDpi{};
    Check(SUCCEEDED(result) && read(repeatedDpi) && repeatedDpi.targetSizeChanges == afterDpi.targetSizeChanges,
          L"an unchanged DPI does not repeat the notification",
          success);

    // A viewport well above the design size must move the atlas up a tier, which is the whole point of the callback.
    result = renderer.Resize(3840, 1080);
    DeskClockTestDiagnostics highTier{};
    Check(SUCCEEDED(result) && read(highTier) && highTier.atlasScale == 2 && highTier.atlasEdgePixels == 2048,
          L"a viewport above the design size rasterizes the atlas at a higher tier",
          success);
    Check(highTier.targetSizeChanges > beforeFrames, L"growing the viewport reports a new target size", success);
    Check(highTier.atlasBytes > baseTier.atlasBytes && highTier.atlasBytes < 6U * 1024U * 1024U,
          L"the higher tier costs more coverage memory and stays inside its bound",
          success);

    // Coming back down returns to the base tier rather than holding the larger atlas.
    result = renderer.Resize(720, 300);
    DeskClockTestDiagnostics back{};
    Check(SUCCEEDED(result) && read(back) && back.atlasScale == 1 && back.atlasBytes == baseTier.atlasBytes,
          L"shrinking the viewport releases the higher tier",
          success);

    // The widget still draws correctly at both tiers.
    result = renderer.Resize(3840, 1080);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(1.0f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 1, L"the widget renders after a tier change", success);
}

void TestGpuPageLifetime(bool& success)
{
    std::wcout << L"[ RUN      ] GPU page lifetime and target notification identity\n";
    constexpr std::string_view page = R"({"widgets":[)"
                                      R"({"plugin":"builtin.cpu-meter"},)"
                                      R"({"plugin":"builtin.weather"},)"
                                      R"({"plugin":"builtin.desk-clock"}]})";
    const std::string json = std::string(R"({"version":{"major":5},"pages":[)") + std::string(page) + "," + std::string(page) + "," + std::string(page) + "]}";
    AppSettings settings;
    AttachedHostWindow window;
    HRESULT result = ParseAppSettingsJson(json, settings);
    if (SUCCEEDED(result))
        result = window.Initialize(kHostWidth, kHostHeight);
    std::array<PluginManager, 3> managers;
    std::array<DashboardHost, 3> dashboards;
    for (size_t index = 0; index < dashboards.size() && SUCCEEDED(result); ++index)
    {
        if (index != 0)
            result = MoveDashboardPage(settings, 1);
        if (SUCCEEDED(result))
            result = managers[index].Initialize(settings);
        if (SUCCEEDED(result))
            result = dashboards[index].Initialize(managers[index], window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Check(SUCCEEDED(result), L"three pages with data, network, and sized GPU widgets construct", success);
    if (FAILED(result))
        return;
    const auto viewer  = ResolveFunction<ProcessViewerGetTestDiagnosticsFn>(GetModuleHandleW(L"ProcessViewer.dll"), kProcessViewerGetTestDiagnosticsExport);
    const auto weather = ResolveFunction<WeatherGetTestDiagnosticsFn>(GetModuleHandleW(L"Weather.dll"), kWeatherGetTestDiagnosticsExport);
    const auto clock   = ResolveFunction<DeskClockGetTestDiagnosticsFn>(GetModuleHandleW(L"DeskClock.dll"), kDeskClockGetTestDiagnosticsExport);
    Check(viewer && weather && clock, L"page lifetime diagnostics are available", success);
    if (! viewer || ! weather || ! clock)
        return;
    ProcessViewerTestDiagnostics viewerBefore{sizeof(viewerBefore)};
    WeatherTestDiagnostics weatherBefore{sizeof(weatherBefore)};
    (void)viewer(&viewerBefore);
    (void)weather(&weatherBefore);
    Renderer renderer;
    result = renderer.Initialize(window.Get(), true, dashboards[0]);
    Check(SUCCEEDED(result) && dashboards[0].WidgetsVisible(), L"device setup restores a visible primary page", success);
    if (FAILED(result))
        return;
    result = renderer.SetTransitionDashboard(&dashboards[1]);
    DeskClockTestDiagnostics firstStage{sizeof(firstStage)};
    (void)clock(&firstStage);
    Check(SUCCEEDED(result) && dashboards[1].WidgetsVisible(), L"device setup restores a visible staged page", success);
    result = renderer.SetTransitionDashboard(&dashboards[2]);
    DeskClockTestDiagnostics replacement{sizeof(replacement)};
    (void)clock(&replacement);
    Check(SUCCEEDED(result) && ! dashboards[1].WidgetsVisible() && replacement.targetSizeChanges == firstStage.targetSizeChanges + 1,
          L"replacing a same-sized staged page hides the old page and notifies the new widget",
          success);
    result = renderer.AdoptPrimaryDashboard(dashboards[2]);
    DeskClockTestDiagnostics promoted{sizeof(promoted)};
    (void)clock(&promoted);
    Check(SUCCEEDED(result) && ! dashboards[0].WidgetsVisible() && dashboards[2].WidgetsVisible() &&
              promoted.targetSizeChanges == replacement.targetSizeChanges,
          L"promotion retains the staged widget's size cache and hides the outgoing page",
          success);
    (void)dashboards[1].SetWidgetsVisible(true);
    result = renderer.AdoptPrimaryDashboard(dashboards[1]);
    Check(SUCCEEDED(result) && dashboards[1].WidgetsVisible() && ! dashboards[2].WidgetsVisible(),
          L"adopting an unprepared page quiesces it for device creation and restores visibility",
          success);
    (void)renderer.PrepareWidgets();
    result = renderer.Render(0.0f, 0.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 3, L"the adopted page draws every widget", success);
    renderer.Shutdown();
    Check(! dashboards[1].WidgetsVisible(), L"renderer shutdown quiesces the page before releasing GPU resources", success);
    // Registering the staged page before Initialize exercises the same two-page setup ordering as device recovery:
    // NotifyDeviceCreated must prepare both pages before CreateRenderTarget has assigned physical dimensions.
    result = renderer.SetTransitionDashboard(&dashboards[0]);
    if (SUCCEEDED(result))
        result = renderer.Initialize(window.Get(), true, dashboards[1]);
    if (SUCCEEDED(result))
        result = dashboards[1].SetWidgetsVisible(true);
    if (SUCCEEDED(result))
        result = dashboards[0].SetWidgetsVisible(true);
    if (SUCCEEDED(result))
    {
        (void)renderer.PrepareWidgets();
        result = renderer.Render(0.1f, 0.1f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 6, L"a fresh WARP device rebuilds and draws both surviving pages", success);
    renderer.Shutdown();
    Check(! dashboards[0].WidgetsVisible() && ! dashboards[1].WidgetsVisible(), L"shutdown drains both the primary and staged pages", success);
    ProcessViewerTestDiagnostics viewerAfter{sizeof(viewerAfter)};
    WeatherTestDiagnostics weatherAfter{sizeof(weatherAfter)};
    Check(SUCCEEDED(viewer(&viewerAfter)) && SUCCEEDED(weather(&weatherAfter)) &&
              viewerAfter.deviceCallbacksWhileVisible == viewerBefore.deviceCallbacksWhileVisible &&
              weatherAfter.deviceCallbacksWhileVisible == weatherBefore.deviceCallbacksWhileVisible,
          L"all data and network widget device callbacks run while the widget is quiescent",
          success);
}

void TestPageCallbackProbe(bool& success)
{
    std::wcout << L"[ RUN      ] production page callback probe: promotion, cancellation, device loss and ring loss\n";
    const auto root =
        std::filesystem::temp_directory_path() / (L"RedXe.PageCallback." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::error_code error;
    std::filesystem::create_directories(root, error);
    PluginHost& host   = PluginHost::Instance();
    const auto cleanup = wil::scope_exit([&]() noexcept
    {
        PluginHostTestAccess::UnblockLogWriter(host);
        PluginHostTestAccess::DetachLog(host);
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    });
    if (error || FAILED(host.SetLogDirectory(root.c_str())) || host.FlushLog(10'000) != S_OK || ! PluginHostTestAccess::BlockLogWriter(host))
    {
        Check(false, L"callback probe owns a blocked temporary logger", success);
        return;
    }
    RuntimePageStageProbe overflow(true, 0, 1);
    overflow.Select(1);
    bool resultsPreserved = true;
    for (uint32_t index = 0; index < 384; ++index)
        resultsPreserved = TraceRuntimePageCallback(overflow.Callbacks(), index % 32, RuntimePageCallbackKind::DeviceCreated, []() noexcept {
            return E_ABORT;
        }) == E_ABORT && resultsPreserved;
    FlushRuntimePageCallbacks(*overflow.Callbacks());
    Check(resultsPreserved && overflow.Callbacks()->counts[0] == 384 && overflow.Callbacks()->dropped == 192,
          L"a full 32-slot ring reports refused callbacks and never changes the callback HRESULT",
          success);
    PluginHostTestAccess::UnblockLogWriter(host);
    Check(host.FlushLog(10'000) == S_OK, L"the blocked callback log drains", success);

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(R"json({"version":{"major":5},"pages":[{"id":"primary","columns":[{"plugin":"builtin.rotating-triangle"}]},)json"
                                          R"json({"id":"incoming","columns":[{"plugin":"builtin.launcher"},{"plugin":"builtin.launcher"}]}]})json",
                                          settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
        result = window.Initialize(kHostWidth, kHostHeight);
    auto primaryPlugins = std::make_unique<PluginManager>();
    PluginManager incomingPlugins, canceledPlugins;
    if (SUCCEEDED(result))
        result = primaryPlugins->Initialize(settings);
    if (SUCCEEDED(result))
        result = MoveDashboardPage(settings, 1);
    if (SUCCEEDED(result))
        result = incomingPlugins.Initialize(settings);
    DashboardHost primary, incoming, canceled;
    if (SUCCEEDED(result))
        result = primary.Initialize(*primaryPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    if (SUCCEEDED(result))
        result = incoming.Initialize(incomingPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    Renderer renderer;
    if (SUCCEEDED(result))
        result = renderer.Initialize(window.Get(), true, primary);
    Check(SUCCEEDED(result) && incoming.WidgetCount() == 2 && incoming.PreparedGpuWidgetAt(0) && incoming.PreparedGpuWidgetAt(1),
          L"real WARP primary and two prepared Launcher widgets construct",
          success);
    if (FAILED(result))
        return;

    RuntimePageStageProbe promoted(true, 0, 1);
    promoted.Select(1);
    HRESULT tracing = E_UNEXPECTED;
    result          = renderer.SetTransitionDashboard(&incoming, promoted.Callbacks(), &tracing);
    if (SUCCEEDED(result))
        result = incoming.SetWidgetsVisible(true, promoted.Callbacks());
    Check(SUCCEEDED(result) && tracing == S_OK && promoted.Callbacks()->dropped == 0 && promoted.Callbacks()->counts == std::array<uint32_t, 4>{2, 2, 2, 0},
          L"real staging traces device, size and shown visibility exactly once per widget",
          success);
    if (FAILED(result))
        return;
    result = renderer.AdoptPrimaryDashboard(incoming);
    primary.Shutdown();
    primaryPlugins.reset();
    if (SUCCEEDED(result))
        result = renderer.PrepareWidgets();
    if (SUCCEEDED(result))
        result = renderer.PrepareWidgets();
    if (SUCCEEDED(result))
        result = renderer.Render(0.0f, 0.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 2,
          L"promotion before first preparation preserves incoming identity, then both real widgets draw",
          success);
    if (FAILED(result))
        return;
    Check(host.FlushLog(10'000) == S_OK, L"the promoted trace drains", success);

    result = canceledPlugins.Initialize(settings);
    if (SUCCEEDED(result))
        result = canceled.Initialize(canceledPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    RuntimePageStageProbe aborted(true, 1, -1);
    aborted.Select(1);
    if (SUCCEEDED(result))
        result = renderer.SetTransitionDashboard(&canceled, aborted.Callbacks(), &tracing);
    if (SUCCEEDED(result))
        result = renderer.SetTransitionDashboard(nullptr);
    Check(SUCCEEDED(result) && tracing == S_OK, L"cancel before Prepare retires the incoming page", success);
    Check(host.FlushLog(10'000) == S_OK, L"the cancellation trace drains", success);

    RuntimePageStageProbe lost(true, 1, -1);
    lost.Select(1);
    if (SUCCEEDED(result))
        result = renderer.SetTransitionDashboard(&canceled, lost.Callbacks(), &tracing);
    if (SUCCEEDED(result))
        result = RecoverPageProbeTestDevice(renderer);
    if (SUCCEEDED(result))
        result = renderer.PrepareWidgets();
    Check(SUCCEEDED(result), L"device loss retires pending trace identities before rebuilding the two pages", success);
    Check(host.FlushLog(10'000) == S_OK, L"the device-loss trace drains", success);
    (void)renderer.SetTransitionDashboard(nullptr);
    RuntimePageStageProbe stopped(true, 1, -1);
    stopped.Select(1);
    if (SUCCEEDED(result))
        result = renderer.SetTransitionDashboard(&canceled, stopped.Callbacks(), &tracing);
    renderer.Shutdown();
    Check(SUCCEEDED(result) && host.FlushLog(10'000) == S_OK, L"shutdown emits a terminal record for pending work", success);

    const std::string log = ReadTodayLog(root);
    std::array<uint32_t, 4> firstPreparations{}, terminals{};
    bool complete = true;
    size_t start  = 0;
    while (start < log.size())
    {
        const size_t end    = log.find('\n', start);
        const size_t length = (end == std::string::npos ? log.size() : end) - start;
        using Document      = wil::unique_any<yyjson_doc*, decltype(&yyjson_doc_free), yyjson_doc_free>;
        Document document(yyjson_read(log.data() + start, length, 0));
        if (document)
        {
            auto* record      = yyjson_doc_get_root(document.get());
            const uint64_t id = yyjson_get_uint(yyjson_obj_get(record, "stage_id"));
            const std::array<uint64_t, 4> ids{
                promoted.Callbacks()->stageId, aborted.Callbacks()->stageId, lost.Callbacks()->stageId, stopped.Callbacks()->stageId};
            for (size_t index = 0; index < ids.size(); ++index)
            {
                if (id != ids[index])
                    continue;
                auto* event = yyjson_obj_get(record, "event");
                if (yyjson_equals_str(event, "page-callback"))
                {
                    auto* calls = yyjson_obj_get(record, "calls");
                    for (size_t call = 0; call < yyjson_arr_size(calls); ++call)
                        if (yyjson_get_uint(yyjson_arr_get(yyjson_arr_get(calls, call), 2)) == 3)
                            ++firstPreparations[index];
                }
                if (yyjson_equals_str(event, "page-prepared"))
                {
                    ++terminals[index];
                    complete = complete && yyjson_get_uint(yyjson_obj_get(record, "expected")) == 2 &&
                               yyjson_get_uint(yyjson_obj_get(record, "pending_mask")) == (index == 0 ? 0U : 3U) &&
                               yyjson_get_uint(yyjson_obj_get(record, "hr")) == static_cast<uint32_t>(index == 0 ? S_OK : E_ABORT) &&
                               yyjson_get_uint(yyjson_obj_get(record, "callback_dropped")) == 0 &&
                               yyjson_get_uint(yyjson_arr_get(yyjson_obj_get(record, "callbacks"), 3)) == (index == 0 ? 2U : 0U);
                }
            }
        }
        start = end == std::string::npos ? log.size() : end + 1;
    }
    Check(complete && firstPreparations == std::array<uint32_t, 4>{2, 0, 0, 0} && terminals == std::array<uint32_t, 4>{1, 1, 1, 1},
          L"raw production log has exactly two first attempts after promotion and one accurate terminal per lifecycle",
          success);
}

// Wraps one placed GPU widget so a host test can fail its device or size callback on demand and count what the host
// calls; everything else is forwarded. A failed call never reaches the wrapped widget, which keeps what it had.
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class FaultInjectingGpuWidget final : public RedXeComObject<FaultInjectingGpuWidget, IRedXeGpuWidget>
{
public:
    explicit FaultInjectingGpuWidget(IRedXeGpuWidget* inner) noexcept : _inner(inner)
    {
    }

    HRESULT STDMETHODCALLTYPE OnDeviceCreated(const RedXeGpuDeviceContext* context) noexcept override
    {
        ++deviceCreatedCalls;
        return FAILED(deviceCreatedFailure) ? deviceCreatedFailure : _inner->OnDeviceCreated(context);
    }
    void STDMETHODCALLTYPE OnDeviceLost() noexcept override
    {
        ++deviceLostCalls;
        _inner->OnDeviceLost();
    }
    HRESULT STDMETHODCALLTYPE OnTargetSizeChanged(const RedXeGpuTargetSizeContext* context) noexcept override
    {
        ++targetSizeCalls;
        return FAILED(targetSizeFailure) ? targetSizeFailure : _inner->OnTargetSizeChanged(context);
    }
    HRESULT STDMETHODCALLTYPE Render(const RedXeGpuFrameContext* context) noexcept override
    {
        ++renderCalls;
        return FAILED(renderFailure) && (! tileFailureOnly || context->viewId == 0) ? renderFailure : _inner->Render(context);
    }

    HRESULT deviceCreatedFailure = S_OK;
    HRESULT targetSizeFailure    = S_OK;
    HRESULT renderFailure        = S_OK;
    bool tileFailureOnly         = false;
    uint32_t deviceCreatedCalls  = 0;
    uint32_t deviceLostCalls     = 0;
    uint32_t targetSizeCalls     = 0;
    uint32_t renderCalls         = 0;

private:
    wil::com_ptr_nothrow<IRedXeGpuWidget> _inner;
};
#pragma warning(pop)

using GpuFaults = std::array<wil::com_ptr_nothrow<FaultInjectingGpuWidget>, 3>;

// Wraps the three placed GPU widgets of `plugins`; false when one is missing or cannot be wrapped.
[[nodiscard]] bool WrapGpuWidgets(PluginManager& plugins, GpuFaults& faults) noexcept
{
    for (size_t index = 0; index < faults.size(); ++index)
    {
        IRedXeGpuWidget* const inner = plugins.GpuWidgetAt(index);
        if (! inner)
        {
            return false;
        }
        faults[index].attach(new (std::nothrow) FaultInjectingGpuWidget(inner));
        if (! faults[index] || ! PluginManagerTestAccess::ReplaceGpuWidget(plugins, index, faults[index].get()))
        {
            return false;
        }
    }
    return true;
}

// The JSONL lines in `text` with this level, instance, and event, ending with this HRESULT.
[[nodiscard]] size_t CountInstanceRecords(std::string_view text, std::string_view level, const char* instance, std::string_view event, HRESULT code)
{
    std::array<char, 16> hr{};
    (void)sprintf_s(hr.data(), hr.size(), "0x%08X", static_cast<unsigned int>(code));
    const std::string head =
        "\"level\":\"" + std::string(level) + "\",\"instance\":\"" + std::string(instance ? instance : "") + "\",\"event\":\"" + std::string(event) + "\"";
    const std::string tail = "\"hr\":\"" + std::string(hr.data()) + "\"}";
    size_t count           = 0;
    while (! text.empty())
    {
        const size_t end            = text.find('\n');
        const std::string_view line = text.substr(0, end);
        if (line.find(head) != std::string_view::npos && line.ends_with(tail))
        {
            ++count;
        }
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    }
    return count;
}

// The two GPU callback failures the host logs (Plugins_API.md "GPU widget contract"). A failed OnDeviceCreated fails
// the device setup of its whole page, at startup and when a page is staged for a swipe: the widgets set up before it
// are released, the page stays hidden (a staged page that was visible gets its visibility back only from a staging that
// succeeds), and one Error gpu-device-create-failed names the instance and the HRESULT. A
// failed OnTargetSizeChanged is isolated: the widget keeps its previous resources and still renders beside the others,
// the notification is not retried per frame, and one Warning gpu-target-size-failed names the instance and HRESULT.
void TestGpuWidgetCallbackFailures(bool& success)
{
    std::wcout << L"[ RUN      ] GPU widget device-setup rollback and isolated target-size failure, logged\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"id":"primary","columns":[{"plugin":"builtin.rotating-triangle"},)json"
                                              R"json({"plugin":"builtin.rotating-triangle"},{"plugin":"builtin.rotating-triangle"}]},)json"
                                              R"json({"id":"incoming","columns":[{"plugin":"builtin.rotating-triangle"},)json"
                                              R"json({"plugin":"builtin.rotating-triangle"},{"plugin":"builtin.rotating-triangle"}]}]})json";
    constexpr HRESULT kStartupFailure       = HRESULT_FROM_WIN32(ERROR_GEN_FAILURE);
    constexpr HRESULT kStagingFailure       = HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE);
    constexpr HRESULT kSizeFailure          = HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY);

    // Renderer logs through the process host, so its log points at a temporary directory for this test only.
    std::error_code error;
    const std::filesystem::path root = std::filesystem::temp_directory_path() /
                                       (L"RedXe.GpuFailureTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root, error);
    PluginHost& processHost = PluginHost::Instance();
    const auto cleanup      = wil::scope_exit([&]() noexcept
    {
        PluginHostTestAccess::DetachLog(processHost);
        std::error_code removeError;
        std::filesystem::remove_all(root, removeError);
    });
    if (error || FAILED(processHost.SetLogDirectory(root.c_str())))
    {
        Check(false, L"the process host logs to a temporary directory", success);
        return;
    }

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
        result = window.Initialize(kHostWidth, kHostHeight);
    PluginManager plugins;
    PluginManager stagedPlugins;
    if (SUCCEEDED(result))
        result = plugins.Initialize(settings);
    if (SUCCEEDED(result))
        result = MoveDashboardPage(settings, 1);
    if (SUCCEEDED(result))
        result = stagedPlugins.Initialize(settings);
    GpuFaults faults;
    GpuFaults stagedFaults;
    if (SUCCEEDED(result) && (! WrapGpuWidgets(plugins, faults) || ! WrapGpuWidgets(stagedPlugins, stagedFaults)))
        result = E_FAIL;
    DashboardHost dashboard;
    DashboardHost staged;
    if (SUCCEEDED(result))
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    // The staged page starts visible, as a page handed to the renderer already shown is: the host hides it for its
    // device setup and gives it back its visibility only when the setup succeeds. (Application hands over a hidden page
    // and shows it afterwards, and device recovery hides both pages itself, so only a direct call passes a visible
    // one.)
    if (SUCCEEDED(result))
        result = staged.Initialize(stagedPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    const char* const firstId  = SUCCEEDED(result) ? plugins.WidgetInstanceIdAt(0) : nullptr;
    const char* const secondId = SUCCEEDED(result) ? plugins.WidgetInstanceIdAt(1) : nullptr;
    const char* const thirdId  = SUCCEEDED(result) ? stagedPlugins.WidgetInstanceIdAt(2) : nullptr;
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 3 && stagedPlugins.WidgetCount() == 3 && firstId && secondId && thirdId &&
              std::strcmp(firstId, secondId) != 0 && std::strcmp(secondId, thirdId) != 0 && std::strcmp(firstId, thirdId) != 0,
          L"two pages of three wrapped GPU widgets with distinct instance IDs construct",
          success);
    if (FAILED(result) || ! firstId || ! secondId || ! thirdId)
        return;

    // Startup: the second widget fails, so the first is released, the third is never set up, and nothing draws.
    Renderer renderer;
    faults[1]->deviceCreatedFailure = kStartupFailure;
    result                          = renderer.Initialize(window.Get(), true, dashboard);
    Check(result == kStartupFailure, L"a failed OnDeviceCreated fails the startup device setup with its HRESULT", success);
    Check(faults[0]->deviceCreatedCalls == 1 && faults[0]->deviceLostCalls == 1 && faults[1]->deviceCreatedCalls == 1 && faults[1]->deviceLostCalls == 0 &&
              faults[2]->deviceCreatedCalls == 0 && ! dashboard.WidgetsVisible(),
          L"the startup rollback releases the widget already set up, sets up no later one, and keeps the page hidden",
          success);
    (void)renderer.Render(0.0f, 0.0f);
    const size_t drawnAfterFailure = renderer.LastFrameWidgetCount();
    renderer.Shutdown();
    Check(drawnAfterFailure == 0 && faults[0]->renderCalls == 0 && faults[2]->renderCalls == 0 && faults[0]->deviceLostCalls == 1,
          L"a page whose setup failed draws nothing and is not released twice",
          success);

    faults[1]->deviceCreatedFailure = S_OK;
    result                          = renderer.Initialize(window.Get(), true, dashboard);
    if (SUCCEEDED(result))
        result = dashboard.SetWidgetsVisible(true);
    if (SUCCEEDED(result))
        result = renderer.Render(0.0f, 0.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 3, L"the same page sets up and draws once the widget succeeds", success);
    if (FAILED(result))
        return;

    // Staging for a swipe: the third widget fails; the staged page is dropped and the current page keeps drawing.
    stagedFaults[2]->deviceCreatedFailure = kStagingFailure;
    const bool stagedVisible              = staged.WidgetsVisible();
    RuntimePageStageProbe failedStage(true, 0, 1);
    failedStage.Select(1);
    result = renderer.SetTransitionDashboard(&staged, failedStage.Callbacks());
    Check(failedStage.Callbacks()->counts == std::array<uint32_t, 4>{3, 0, 3, 0},
          L"failed setup traces each attempted callback while preserving rollback",
          success);
    Check(stagedVisible && result == kStagingFailure && stagedFaults[0]->deviceLostCalls == 1 && stagedFaults[1]->deviceLostCalls == 1 &&
              stagedFaults[2]->deviceCreatedCalls == 1 && stagedFaults[2]->deviceLostCalls == 0 && ! staged.WidgetsVisible(),
          L"a failed OnDeviceCreated on a visible staged page releases its widgets already set up, leaves the page "
          L"hidden, and fails the staging",
          success);
    result = renderer.Render(0.1f, 0.1f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 3 && renderer.LastFrameSuccessfulWidgetCount() == 3 && stagedFaults[0]->renderCalls == 0,
          L"the current page keeps drawing and the dropped staged page draws nothing",
          success);
    // Once the widget succeeds, the same visible page stages: its visibility returns after the setup, and dropping it
    // releases its widgets and hides it.
    stagedFaults[2]->deviceCreatedFailure = S_OK;
    result                                = staged.SetWidgetsVisible(true);
    if (SUCCEEDED(result))
        result = renderer.SetTransitionDashboard(&staged);
    Check(SUCCEEDED(result) && staged.WidgetsVisible() && stagedFaults[0]->deviceCreatedCalls == 2 && stagedFaults[2]->deviceCreatedCalls == 2,
          L"a staging that succeeds gives the staged page its visibility back after its device setup",
          success);
    Check(SUCCEEDED(renderer.SetTransitionDashboard(nullptr)) && ! staged.WidgetsVisible() && stagedFaults[0]->deviceLostCalls == 2 &&
              stagedFaults[2]->deviceLostCalls == 1,
          L"dropping the staged page releases its widgets and hides it",
          success);

    // Resize: the first widget's size notification fails; it keeps its resources and draws, and so do the others.
    std::array<uint32_t, 3> sizes{};
    for (size_t index = 0; index < sizes.size(); ++index)
        sizes[index] = faults[index]->targetSizeCalls;
    const uint32_t releases      = faults[0]->deviceLostCalls;
    const uint32_t renders       = faults[0]->renderCalls;
    faults[0]->targetSizeFailure = kSizeFailure;
    result                       = renderer.Resize(kHostWidth / 2, kHostHeight / 2);
    Check(SUCCEEDED(result) && faults[0]->targetSizeCalls == sizes[0] + 1 && faults[1]->targetSizeCalls == sizes[1] + 1 &&
              faults[2]->targetSizeCalls == sizes[2] + 1 && faults[0]->deviceLostCalls == releases,
          L"a resize notifies each widget once, and a failed notification releases nothing",
          success);
    if (SUCCEEDED(result))
        result = renderer.Render(0.2f, 0.1f);
    if (SUCCEEDED(result))
        result = renderer.Render(0.3f, 0.1f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 3 && renderer.LastFrameSuccessfulWidgetCount() == 3 &&
              faults[0]->renderCalls == renders + 2 && faults[0]->targetSizeCalls == sizes[0] + 1,
          L"the widget whose size notification failed keeps drawing with its previous resources beside the others, "
          L"and the notification is not retried per frame",
          success);

    // Each ordinary failure burst emits one diagnostic. Other widgets keep drawing, and recovery permits one
    // new report if the same instance fails again. Both OutputDebugString and JSONL use this one transition guard.
    faults[0]->targetSizeFailure = S_OK;
    bool isolated                = true;
    const auto failureBurst      = [&](HRESULT failure)
    {
        faults[0]->renderFailure = failure;
        for (uint32_t frame = 0; frame < 100; ++frame)
        {
            isolated = SUCCEEDED(renderer.Render(0.4f + static_cast<float>(frame) / 60.0f, 1.0f / 60.0f)) && renderer.LastFrameWidgetCount() == 3 &&
                       renderer.LastFrameSuccessfulWidgetCount() == 2 && isolated;
        }
    };
    failureBurst(E_FAIL);
    faults[0]->renderFailure = S_OK;
    Check(SUCCEEDED(renderer.Render(2.1f, 1.0f / 60.0f)) && renderer.LastFrameSuccessfulWidgetCount() == 3, L"a recovered GPU widget draws again", success);
    failureBurst(E_FAIL);
    failureBurst(E_INVALIDARG);
    Check(isolated, L"300 failing widget draws preserve every sibling and the host frame", success);
    faults[0]->tileFailureOnly = true;
    const RECT raisedContent{0, 0, static_cast<LONG>(kHostWidth / 2), static_cast<LONG>(kHostHeight)};
    Check(renderer.SetRaisedOverlay(0, raisedContent) == S_OK, L"a partly failing widget can have a raised view", success);
    bool partialRecovery = true;
    for (uint32_t frame = 0; frame < 100; ++frame)
        partialRecovery = SUCCEEDED(renderer.Render(4.0f, 1.0f / 60.0f)) && renderer.LastFrameSuccessfulWidgetCount() == 3 && partialRecovery;
    Check(partialRecovery, L"successful raised draws do not restart a tile failure diagnostic", success);
    renderer.ClearRaisedOverlay();
    stagedFaults[0]->renderFailure = E_INVALIDARG;
    const char* const incomingId   = stagedPlugins.WidgetInstanceIdAt(0);
    Check(renderer.AdoptPrimaryDashboard(staged) == S_OK && staged.SetWidgetsVisible(true) == S_OK && SUCCEEDED(renderer.Render(4.1f, 1.0f / 60.0f)),
          L"promotion gives reused viewport slots a fresh diagnostic identity",
          success);
    renderer.Shutdown();

    Check(SUCCEEDED(processHost.FlushLog(10'000)), L"the GPU failure log drains", success);
    const std::string bytes = ReadTodayLog(root);
    Check(CountText(bytes, "\"event\":\"gpu-device-create-failed\"") == 2 &&
              CountInstanceRecords(bytes, "error", secondId, "gpu-device-create-failed", kStartupFailure) == 1 &&
              CountInstanceRecords(bytes, "error", thirdId, "gpu-device-create-failed", kStagingFailure) == 1,
          L"each failed device setup logs one gpu-device-create-failed Error naming the instance and HRESULT",
          success);
    Check(CountText(bytes, "\"event\":\"gpu-target-size-failed\"") == 1 &&
              CountInstanceRecords(bytes, "warning", firstId, "gpu-target-size-failed", kSizeFailure) == 1,
          L"the failed size notification logs one gpu-target-size-failed Warning naming the instance and HRESULT",
          success);
    Check(CountInstanceRecords(bytes, "error", firstId, "gpu-render-failed", E_FAIL) == 2 &&
              CountInstanceRecords(bytes, "error", firstId, "gpu-render-failed", E_INVALIDARG) == 1,
          L"300 failing draws emit three reports: initial failure, recurrence after recovery, and changed HRESULT",
          success);
    Check(CountInstanceRecords(bytes, "error", incomingId, "gpu-render-failed", E_INVALIDARG) == 1,
          L"an incoming instance at the same slot reports its own failure",
          success);
}

void TestSharedPluginRuntime(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] one process plugin runtime across current and staged pages\n";
    // Two pages that both place a System Data viewer. Before the runtime became process scoped, staging the adjacent
    // page built a second PluginHost with its own module map, its own IRedXeDataSource, and its own acquisition
    // thread beside the current one.
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[)json"
                                              R"json({"widgets":[{"plugin":"builtin.cpu-meter"}]},)json"
                                              R"json({"widgets":[{"plugin":"builtin.memory-meter"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    Check(SUCCEEDED(result), L"shared-runtime settings and host window are ready", success);
    if (FAILED(result))
    {
        return;
    }

    const DWORD threadsBefore = CountProcessThreads();

    PluginManager currentPlugins;
    result = currentPlugins.Initialize(settings);
    DashboardHost currentDashboard;
    if (SUCCEEDED(result))
    {
        result = currentDashboard.Initialize(currentPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Check(SUCCEEDED(result) && currentPlugins.WidgetCount() == 1, L"current page creates its System Data viewer", success);
    if (FAILED(result))
    {
        return;
    }

    // The current page's viewer subscribes, so the shared acquisition worker exists from here on.
    const DWORD threadsWithCurrent = CountProcessThreads();

    AppSettings stagedSettings = settings;
    result                     = MoveDashboardPage(stagedSettings, 1);
    PluginManager stagedPlugins;
    if (SUCCEEDED(result))
    {
        result = stagedPlugins.Initialize(stagedSettings);
    }
    DashboardHost stagedDashboard;
    if (SUCCEEDED(result))
    {
        result = stagedDashboard.Initialize(stagedPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Check(SUCCEEDED(result) && stagedPlugins.WidgetCount() == 1, L"staged adjacent page creates its System Data viewer", success);
    if (FAILED(result))
    {
        return;
    }

    const DWORD threadsWithStaged = CountProcessThreads();
    Check(threadsWithStaged <= threadsWithCurrent, L"staging an adjacent page adds no second acquisition thread", success);
    Check(threadsWithCurrent >= threadsBefore, L"the shared acquisition worker starts with the first subscription", success);

    // Both managers resolve the same data provider identity from the one runtime.
    wil::com_ptr_nothrow<IRedXeDataProvider> first;
    wil::com_ptr_nothrow<IRedXeDataProvider> second;
    const HRESULT firstResult  = PluginHost::Instance().Interface()->GetDataProvider("builtin.system-data", first.put());
    const HRESULT secondResult = PluginHost::Instance().Interface()->GetDataProvider("builtin.system-data", second.put());
    wil::com_ptr_nothrow<IUnknown> firstIdentity;
    wil::com_ptr_nothrow<IUnknown> secondIdentity;
    if (SUCCEEDED(firstResult) && SUCCEEDED(secondResult))
    {
        (void)first.query_to(firstIdentity.put());
        (void)second.query_to(secondIdentity.put());
    }
    Check(SUCCEEDED(firstResult) && SUCCEEDED(secondResult) && firstIdentity && firstIdentity == secondIdentity,
          L"repeated provider lookup returns one shared controlling identity",
          success);
}

void TestHostRequestFrameAndWidgetStatus(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host frame request and widget status reporting\n";
    IRedXeHost* host = PluginHost::Instance().Interface();

    // RequestFrame is safe with no UI target: it coalesces and does nothing rather than failing.
    Check(host->RequestFrame() == S_OK && host->RequestFrame() == S_OK, L"RequestFrame succeeds and coalesces without a UI target", success);

    RedXeWidgetStatusReport report{sizeof(RedXeWidgetStatusReport), RedXeWidgetStatusUnavailable, L"sensor unavailable"};
    Check(host->ReportWidgetStatus("status.test.instance", &report) == S_OK, L"a widget can report itself unavailable", success);
    Check(PluginHost::Instance().WidgetStatus("status.test.instance") == RedXeWidgetStatusUnavailable, L"the host records the reported status", success);

    std::array<wchar_t, 64> reason{};
    Check(PluginHost::Instance().WidgetStatusReason("status.test.instance", reason.data(), reason.size()) &&
              std::wcscmp(reason.data(), L"sensor unavailable") == 0,
          L"the host copies the reported reason into bounded storage",
          success);

    // Recovery clears the placeholder condition.
    report.status = RedXeWidgetStatusOk;
    report.reason = nullptr;
    Check(host->ReportWidgetStatus("status.test.instance", &report) == S_OK &&
              PluginHost::Instance().WidgetStatus("status.test.instance") == RedXeWidgetStatusOk,
          L"a recovered widget clears its unavailable status",
          success);

    // An instance that never reported is healthy, and a cleared instance returns to healthy.
    Check(PluginHost::Instance().WidgetStatus("status.test.never-reported") == RedXeWidgetStatusOk, L"an unreported instance reads back as healthy", success);
    PluginHost::Instance().ClearWidgetStatus("status.test.instance");
    Check(PluginHost::Instance().WidgetStatus("status.test.instance") == RedXeWidgetStatusOk, L"clearing an instance status returns it to healthy", success);

    // Malformed reports are rejected rather than recorded.
    RedXeWidgetStatusReport malformed{sizeof(RedXeWidgetStatusReport) + 4, RedXeWidgetStatusOk, nullptr};
    Check(host->ReportWidgetStatus("status.test.instance", &malformed) == E_INVALIDARG, L"a stale-sized status record is rejected", success);
    RedXeWidgetStatusReport outOfRange{sizeof(RedXeWidgetStatusReport), RedXeWidgetStatusUnavailable + 1, nullptr};
    Check(host->ReportWidgetStatus("status.test.instance", &outOfRange) == E_INVALIDARG, L"an unknown status value is rejected", success);
    Check(host->ReportWidgetStatus(nullptr, &report) == E_INVALIDARG && host->ReportWidgetStatus("status.test.instance", nullptr) == E_INVALIDARG,
          L"null status arguments are rejected",
          success);
}

void TestWidgetSettingsPersist(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] widget settings persist and collect\n";
    struct Capture final
    {
        std::array<char, 64> instanceId{};
        std::array<char, 128> json{};
        std::array<char, 128> previousJson{};
        uint32_t bytes = 0;
        uint32_t calls = 0;
        DWORD threadId = 0;
    } capture{};
    const auto handler = [](void* context, const char* instanceId, const char* json, uint32_t bytes) noexcept -> HRESULT
    {
        auto* captured = static_cast<Capture*>(context);
        captured->calls += 1;
        captured->threadId = GetCurrentThreadId();
        captured->bytes    = bytes;
        if (instanceId)
        {
            const size_t length = std::strlen(instanceId);
            size_t copy         = captured->instanceId.size() - 1;
            if (length < copy)
            {
                copy = length;
            }
            std::memcpy(captured->instanceId.data(), instanceId, copy);
            captured->instanceId[copy] = '\0';
        }
        if (json && bytes < captured->json.size())
        {
            captured->previousJson = captured->json;
            std::memcpy(captured->json.data(), json, bytes);
            captured->json[bytes] = '\0';
        }
        return S_OK;
    };

    PluginHost host;
    Check(host.PersistWidgetSettings("widget.1", "{}", 2) == E_UNEXPECTED, L"persist without a host handler is rejected", success);
    host.SetSettingsPersistHandler(handler, &capture);
    Check(host.PersistWidgetSettings(nullptr, "{}", 2) == E_INVALIDARG, L"a null persist instance is rejected", success);
    constexpr char kPartial[] = "{\"location\":\"Paris\"}";
    Check(SUCCEEDED(host.PersistWidgetSettings("widget.1", kPartial, static_cast<uint32_t>(sizeof(kPartial) - 1))) && capture.calls == 1 &&
              std::string_view(capture.json.data()) == kPartial,
          L"persist forwards a partial settings object",
          success);

    wil::com_ptr_nothrow<IRedXeSettingsQueue> queue;
    Check(SUCCEEDED(host.QueryInterface(IID_PPV_ARGS(queue.put()))), L"host exposes the worker settings queue", success);
    if (queue)
    {
        wil::com_ptr_nothrow<IUnknown> identity;
        Check(SUCCEEDED(queue.query_to(identity.put())) && identity.get() == static_cast<IRedXeHost*>(&host),
              L"settings queue shares the host COM identity",
              success);
        HRESULT queued = E_FAIL;
        std::thread worker([&]() noexcept { queued = queue->QueueWidgetSettings("widget.1", kPartial, sizeof(kPartial) - 1); });
        worker.join();
        Check(queued == S_OK && capture.calls == 1, L"worker settings do not persist on the worker", success);
        host.AcknowledgeUiInvalidate();
        Check(capture.calls == 2 && capture.threadId == GetCurrentThreadId() && std::string_view(capture.json.data()) == kPartial,
              L"queued settings commit on the UI thread",
              success);
        Check(queue->QueueWidgetSettings(nullptr, "{}", 2) == E_INVALIDARG && queue->QueueWidgetSettings("widget.1", "{}", 4097) == E_INVALIDARG,
              L"queued settings reject invalid identifiers and oversized JSON",
              success);
        for (uint32_t index = 0; index < 8; ++index)
        {
            char id[32]{};
            sprintf_s(id, "queued.%u", index);
            Check(queue->QueueWidgetSettings(id, "{}", 2) == S_OK, L"bounded queue accepts eight instances", success);
        }
        Check(queue->QueueWidgetSettings("overflow", "{}", 2) == HRESULT_FROM_WIN32(ERROR_BUSY), L"full settings queue rejects another instance", success);
        Check(queue->QueueWidgetSettings("queued.0", kPartial, sizeof(kPartial) - 1) == S_OK, L"a pending instance can be replaced even when full", success);
        host.ClearWidgetStatus("queued.1");
        host.AcknowledgeUiInvalidate();
        Check(capture.calls == 9, L"teardown discards the pending settings for that instance", success);
        host.AcknowledgeUiInvalidate();
        Check(capture.calls == 9, L"empty acknowledgement does not repeat settings writes", success);
        constexpr char newer[] = "{\"shortcuts\":[{\"target\":\"https://example.com/new\"}]}";
        Check(queue->QueueWidgetSettings("widget.1", kPartial, sizeof(kPartial) - 1) == S_OK &&
                  host.PersistWidgetSettings("widget.1", newer, sizeof(newer) - 1) == S_OK && capture.calls == 11 &&
                  std::string_view(capture.previousJson.data()) == kPartial && std::string_view(capture.json.data()) == newer,
              L"an older queued import is applied before a newer interactive save",
              success);
        host.AcknowledgeUiInvalidate();
        Check(capture.calls == 11 && std::string_view(capture.json.data()) == newer, L"a queued import cannot overwrite the newer interactive edit", success);
    }

    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]}]})json";
    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 1, L"a triangle page constructs for collect", success);
    if (FAILED(result))
    {
        return;
    }
    uint32_t written = 1;
    std::array<char, 8> buffer{};
    IRedXeWidget* widget = plugins.WidgetAt(0);
    Check(widget && widget->CollectPersistentSettings(buffer.data(), static_cast<uint32_t>(buffer.size()), &written) == S_FALSE && written == 0,
          L"a widget with nothing to save returns S_FALSE",
          success);
}

void TestHostJsonlLog(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host JSONL plugin log\n";
    PluginHost host;
    IRedXeHost* iface = host.Interface();
    Check(iface->Log(nullptr) == E_POINTER, L"a null log record is rejected", success);

    RedXeLogRecord malformed{sizeof(RedXeLogRecord) + 4, RedXeLogLevelInfo, nullptr, nullptr, "test-event", "message", S_OK};
    Check(iface->Log(&malformed) == E_INVALIDARG, L"a mismatched log sizeBytes is rejected", success);

    RedXeLogRecord missingEvent{sizeof(RedXeLogRecord), RedXeLogLevelInfo, nullptr, nullptr, nullptr, "message", S_OK};
    Check(iface->Log(&missingEvent) == E_INVALIDARG, L"a missing log event id is rejected", success);

    RedXeLogRecord missingMessage{sizeof(RedXeLogRecord), RedXeLogLevelInfo, nullptr, nullptr, "test-event", nullptr, S_OK};
    Check(iface->Log(&missingMessage) == E_INVALIDARG, L"a missing log message is rejected", success);

    RedXeLogRecord unknownLevel{sizeof(RedXeLogRecord), 99, nullptr, nullptr, "test-event", "message", S_OK};
    Check(iface->Log(&unknownLevel) == E_INVALIDARG, L"an unknown log level is rejected", success);

    const RedXeLogRecord dropped{
        sizeof(RedXeLogRecord), RedXeLogLevelInfo, "builtin.weather", "weather.1", "before-dir", "dropped until a log directory is set.", S_OK};
    Check(iface->Log(&dropped) == S_OK, L"log without a directory succeeds and drops the line", success);

    std::error_code error;
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / (L"RedXe.LogTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root, error);
    const auto cleanup = wil::scope_exit([&]() noexcept
    {
        std::error_code removeError;
        std::filesystem::remove_all(root, removeError);
    });
    if (error)
    {
        Check(false, L"a temporary log directory can be created", success);
        return;
    }

    Check(host.SetLogRetentionDays(0) == E_INVALIDARG, L"retention below 1 day is rejected", success);
    Check(host.SetLogRetentionDays(366) == E_INVALIDARG, L"retention above 365 days is rejected", success);
    Check(SUCCEEDED(host.SetLogRetentionDays(15)), L"a 15-day retention is accepted", success);

    const std::filesystem::path stale         = root / L"RedXe-debug-2000-01-01.jsonl";
    const std::filesystem::path staleRelease  = root / L"RedXe-2000-01-01.jsonl";
    const std::filesystem::path legacy        = root / L"RedXe.jsonl";
    const std::filesystem::path legacyRotated = root / L"RedXe-debug.jsonl.1";
    {
        std::ofstream staleStream(stale, std::ios::binary);
        staleStream << "{\"event\":\"stale\"}\n";
        std::ofstream releaseStream(staleRelease, std::ios::binary);
        releaseStream << "{\"event\":\"stale-release\"}\n";
        std::ofstream legacyStream(legacy, std::ios::binary);
        legacyStream << "{\"event\":\"legacy\"}\n";
        std::ofstream rotatedStream(legacyRotated, std::ios::binary);
        rotatedStream << "{\"event\":\"rotated\"}\n";
    }

    Check(SUCCEEDED(host.SetLogDirectory(root.c_str())), L"SetLogDirectory starts the JSONL writer", success);

    const HRESULT notFound = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    const RedXeLogRecord line{
        sizeof(RedXeLogRecord), RedXeLogLevelWarning, "builtin.weather", "weather.1", "forecast-failed", "weather fetch or parse failed.", notFound};
    Check(iface->Log(&line) == S_OK, L"a valid log record is accepted", success);
    const std::array<std::string, 6> longMessages{std::string(384, '\n'),
                                                  std::string(384, '"'),
                                                  std::string(383, 'a') + "\xE2\x82\xAC",
                                                  std::string(382, 'a') + "\xF0\x9F\x8C\xA6",
                                                  std::string(100, '\x01') + std::string(280, '\\'),
                                                  std::string("invalid \xED\xA0\x80 \xFF UTF-8")};
    const std::string longIdentity(128, '\n');
    for (const std::string& message : longMessages)
    {
        const RedXeLogRecord bounded{
            sizeof(bounded), RedXeLogLevelError, longIdentity.c_str(), longIdentity.c_str(), "bounded-message", message.c_str(), E_FAIL};
        Check(iface->Log(&bounded) == S_OK, L"a message requiring escaping or UTF-8 truncation is accepted", success);
    }
    const RedXeLogRecord following{sizeof(following), RedXeLogLevelInfo, nullptr, nullptr, "after-bounded", "the next record remains independent", S_OK};
    Check(iface->Log(&following) == S_OK, L"a following record is accepted", success);
    // The timeout only bounds a hung writer; it is not a latency budget. The first drain creates the dated file,
    // purges the expired ones, and flushes to disk, which once took longer than 2 s on a GitHub-hosted x64 runner.
    // A stale idle signal still fails at once with ERROR_IO_PENDING, whatever the timeout.
    // A writer that did not drain within the timeout may never finish, and returning would leave ~PluginHost joining
    // it without a bound until test.ps1's budget ends the run: the run reports the timeout and ends here instead.
    const auto flushLog = [&host]() noexcept
    {
        const HRESULT result = host.FlushLog(10'000);
        if (FAILED(result))
        {
            std::wcerr << L"[       -- ] FlushLog returned 0x" << std::hex << static_cast<unsigned long>(result) << std::dec << L'\n';
        }
        if (result == HRESULT_FROM_WIN32(ERROR_TIMEOUT))
        {
            std::wcerr << L"[  FAILED  ] the JSONL log writer did not drain within 10 s; ending the run\n";
            std::wcerr.flush();
            std::wcout.flush();
            // The hung writer may hold what an orderly teardown needs: leave immediately, no destructors.
            static_cast<void>(TerminateProcess(GetCurrentProcess(), 1));
        }
        return result;
    };
    const HRESULT drained = flushLog();
    Check(SUCCEEDED(drained), L"FlushLog waits for the writer to drain", success);
    if (FAILED(drained))
    {
        return; // The checks below need a writer that drained.
    }
    constexpr size_t flushBatches    = 64;
    constexpr size_t recordsPerBatch = 4;
    const RedXeLogRecord pulse{sizeof(pulse), RedXeLogLevelInfo, nullptr, nullptr, "flush-pulse", "queued after idle", S_OK};
    bool flushesSucceeded = true;
    // Stop at the first failure so a hung writer costs one timeout, not one per batch.
    for (size_t batch = 0; batch < flushBatches && flushesSucceeded; ++batch)
    {
        for (size_t record = 0; record < recordsPerBatch; ++record)
            flushesSucceeded = (iface->Log(&pulse) == S_OK) && flushesSucceeded;
        flushesSucceeded = (flushLog() == S_OK) && flushesSucceeded;
    }
    Check(flushesSucceeded, L"repeated enqueue/flush boundaries never observe a stale idle signal", success);

    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    wchar_t name[kRedXeLogFileNameCapacity]{};
    Check(RedXeFormatLogFileName(name, kRedXeLogFileNameCapacity, utc), L"today's UTC log file name can be formatted", success);
    const std::filesystem::path file = root / name;
    std::ifstream stream(file, std::ios::binary);
    std::string bytes;
    if (stream)
    {
        bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    }
    Check(! bytes.empty(), L"the dated JSONL file can be read after flush", success);
    size_t offset         = 0;
    size_t boundedCount   = 0;
    size_t followingCount = 0;
    size_t flushedCount   = 0;
    while (offset < bytes.size())
    {
        const size_t newline = bytes.find('\n', offset);
        if (newline == std::string::npos)
        {
            Check(false, L"every JSONL record ends in a newline", success);
            break;
        }
        using unique_json = wil::unique_any<yyjson_doc*, decltype(&yyjson_doc_free), yyjson_doc_free>;
        unique_json document{yyjson_read(bytes.data() + offset, newline - offset, YYJSON_READ_NOFLAG)};
        Check(document && newline - offset < 1024, L"each bounded line is independently valid UTF-8 JSON", success);
        if (document)
        {
            yyjson_val* rootValue = yyjson_doc_get_root(document.get());
            const char* event     = yyjson_get_str(yyjson_obj_get(rootValue, "event"));
            if (event && std::strcmp(event, "bounded-message") == 0)
            {
                ++boundedCount;
                const char* hr = yyjson_get_str(yyjson_obj_get(rootValue, "hr"));
                Check(hr && std::strcmp(hr, "0x80004005") == 0 && yyjson_is_str(yyjson_obj_get(rootValue, "message")),
                      L"truncation preserves the message and complete HRESULT suffix",
                      success);
            }
            if (event && std::strcmp(event, "after-bounded") == 0)
                ++followingCount;
            if (event && std::strcmp(event, "flush-pulse") == 0)
                ++flushedCount;
        }
        offset = newline + 1;
    }
    Check(boundedCount == longMessages.size() && followingCount == 1, L"escaped records and the following record never merge or disappear", success);
    Check(flushedCount == flushBatches * recordsPerBatch, L"every flushed batch is present on disk", success);
    Check(bytes.find("\"event\":\"log-open\"") != std::string::npos, L"opening the log writes a log-open line", success);
    Check(bytes.find("\"event\":\"forecast-failed\"") != std::string::npos && bytes.find("\"plugin\":\"builtin.weather\"") != std::string::npos &&
              bytes.find("\"instance\":\"weather.1\"") != std::string::npos && bytes.find("\"level\":\"warning\"") != std::string::npos &&
              bytes.find("\"hr\":\"0x") != std::string::npos,
          L"a plugin log line stores event, plugin, instance, level, and HRESULT",
          success);
    Check(bytes.find("before-dir") == std::string::npos, L"records logged before SetLogDirectory are not written", success);
    std::error_code existsError;
    Check(! std::filesystem::exists(stale, existsError) && ! std::filesystem::exists(staleRelease, existsError) &&
              ! std::filesystem::exists(legacy, existsError) && ! std::filesystem::exists(legacyRotated, existsError),
          L"dated logs older than retention and legacy undated log files are deleted",
          success);

    {
        std::ofstream reapplied(staleRelease, std::ios::binary);
        reapplied << "policy change without a queued log line\n";
    }
    Check(host.SetLogRetentionDays(30) == S_OK && flushLog() == S_OK && ! std::filesystem::exists(staleRelease, existsError),
          L"changing retention wakes the idle writer and FlushLog waits for cleanup",
          success);
}

void TestLogRetentionTransitions(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] log retention: open, policy change and UTC date rollover\n";
    std::error_code error;
    const auto root =
        std::filesystem::temp_directory_path() / (L"RedXe.RetentionTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root, error);
    const auto cleanup = wil::scope_exit([&]() noexcept { std::filesystem::remove_all(root, error); });
    if (error)
    {
        Check(false, L"a retention fixture directory can be created", success);
        return;
    }
    // Host closes its WIL-owned file before cleanup removes the fixture.
    PluginHost host;
    SYSTEMTIME today{};
    today.wYear       = 2026;
    today.wMonth      = 10;
    today.wDay        = 10;
    const auto put    = [&](const wchar_t* name) { std::ofstream(root / name) << "fixture\n"; };
    const auto exists = [&](const wchar_t* name) { return std::filesystem::exists(root / name, error); };
    put(L"RedXe-2026-09-25.jsonl");       // Exactly 15 days old.
    put(L"RedXe-debug-2026-09-26.jsonl"); // 14 days old.
    put(L"RedXe-2026-10-11.jsonl");       // Future dates are kept.
    put(L"other-2000-01-01.jsonl");
    put(L"RedXe.jsonl");
    std::filesystem::create_directory(root / L"RedXe-2000-01-01.jsonl", error);
    Check(PluginHostTestAccess::EnsureLogDate(host, root, today) == S_OK && ! exists(L"RedXe-2026-09-25.jsonl") && ! exists(L"RedXe.jsonl") &&
              exists(L"RedXe-debug-2026-09-26.jsonl") && exists(L"RedXe-2026-10-11.jsonl") && exists(L"other-2000-01-01.jsonl") &&
              exists(L"RedXe-2000-01-01.jsonl"),
          L"opening purges both builds at the UTC boundary and preserves future, unrelated and directory entries",
          success);

    // An expired file created after the first sweep proves ordinary writes do not enumerate again.
    put(L"RedXe-debug.jsonl.1");
    const auto before = std::chrono::steady_clock::now();
    bool ordinary     = true;
    for (uint32_t index = 0; index < 1000; ++index)
    {
        today.wSecond = static_cast<WORD>(index % 60);
        ordinary      = PluginHostTestAccess::EnsureLogDate(host, root, today) == S_OK && ordinary;
    }
    const auto ordinaryNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - before).count();
    Check(ordinary && exists(L"RedXe-debug.jsonl.1") && host.SetLogRetentionDays(15) == S_OK &&
              PluginHostTestAccess::EnsureLogDate(host, root, today) == S_OK && exists(L"RedXe-debug.jsonl.1"),
          L"1000 same-day writes and an unchanged retention value perform no new sweep",
          success);
    Check(host.SetLogRetentionDays(7) == S_OK && PluginHostTestAccess::EnsureLogDate(host, root, today) == S_OK && ! exists(L"RedXe-debug-2026-09-26.jsonl") &&
              ! exists(L"RedXe-debug.jsonl.1"),
          L"a shorter retention policy sweeps once without reopening today's file",
          success);

    put(L"RedXe-2026-10-04.jsonl"); // Six days old now, seven after rollover.
    put(L"RedXe.jsonl");
    Check(host.SetLogRetentionDays(7) == S_OK && PluginHostTestAccess::EnsureLogDate(host, root, today) == S_OK && exists(L"RedXe.jsonl"),
          L"reapplying an unchanged policy does not enumerate",
          success);
    today.wDay = 11;
    Check(PluginHostTestAccess::EnsureLogDate(host, root, today) == S_OK && ! exists(L"RedXe-2026-10-04.jsonl") && ! exists(L"RedXe.jsonl") &&
              exists(L"RedXe-2026-10-11.jsonl"),
          L"UTC rollover opens the next file and expires the new boundary",
          success);
    today.wDay = 10;
    Check(PluginHostTestAccess::EnsureLogDate(host, root, today) == S_OK, L"a backwards UTC correction reopens the appropriate file", success);
    std::wcout << L"log_retention same_day_calls=1000 sweeps=0 total_ns=" << ordinaryNs << L'\n';
}

// PluginHost::SetStandardErrorLog, which --self-test turns on because it opens no log directory: each Warning and
// Error record is also written to stderr as its JSONL line, Info and Debug records are not, and nothing is written
// while it is off. The test points the process's standard error handle at a pipe for the duration.
void TestStandardErrorLog(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host records on stderr: warnings and errors only, and only when asked\n";
    wil::unique_handle reader;
    wil::unique_handle writer;
    const HANDLE standardError = GetStdHandle(STD_ERROR_HANDLE);
    if (! CreatePipe(reader.addressof(), writer.addressof(), nullptr, 64 * 1024) || ! SetStdHandle(STD_ERROR_HANDLE, writer.get()))
    {
        Check(false, L"stderr can be pointed at a pipe", success);
        return;
    }
    bool restored      = false;
    const auto restore = wil::scope_exit([&]() noexcept
    {
        if (! restored)
        {
            (void)SetStdHandle(STD_ERROR_HANDLE, standardError);
        }
    });
    // No log directory, as in the self-test: the records reach no file.
    PluginHost host;
    const auto log = [&host](RedXeLogLevel level, const char* event) noexcept
    {
        const RedXeLogRecord record{sizeof(RedXeLogRecord),
                                    level,
                                    "builtin.matrix-rain",
                                    nullptr,
                                    event,
                                    "a record for the standard error test.",
                                    level == RedXeLogLevelInfo || level == RedXeLogLevelDebug ? S_OK : E_FAIL};
        return host.Interface()->Log(&record) == S_OK;
    };
    bool logged = log(RedXeLogLevelError, "stderr-before");
    host.SetStandardErrorLog(true);
    logged = log(RedXeLogLevelError, "stderr-error") && log(RedXeLogLevelWarning, "stderr-warning") && log(RedXeLogLevelInfo, "stderr-info") &&
             log(RedXeLogLevelDebug, "stderr-debug") && logged;
    host.SetStandardErrorLog(false);
    logged   = log(RedXeLogLevelWarning, "stderr-after") && logged;
    restored = SetStdHandle(STD_ERROR_HANDLE, standardError) != FALSE;
    writer.reset();
    std::string text;
    std::array<char, 4096> chunk{};
    DWORD read = 0;
    while (ReadFile(reader.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &read, nullptr) && read != 0)
    {
        text.append(chunk.data(), read);
    }
    Check(restored && logged && CountText(text, "\n") == 2 && text.starts_with("{\"ts\":\"") &&
              text.find("\"level\":\"error\",\"plugin\":\"builtin.matrix-rain\",\"event\":\"stderr-error\"") != std::string::npos &&
              text.find("\"level\":\"warning\",\"plugin\":\"builtin.matrix-rain\",\"event\":\"stderr-warning\"") != std::string::npos &&
              CountText(text, "\"hr\":\"0x80004005\"}\n") == 2,
          L"each Warning and Error record reaches stderr as one complete JSONL line with its HRESULT",
          success);
    Check(text.find("stderr-info") == std::string::npos && text.find("stderr-debug") == std::string::npos && text.find("stderr-before") == std::string::npos &&
              text.find("stderr-after") == std::string::npos,
          L"Info and Debug records, and every record while the copy is off, stay off stderr",
          success);
}

void TestHostOwnedPlaceholderTiles(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host-owned placeholder tiles\n";
    // Note on coverage: PluginManager's construction-failure branch is defensive. ValidateAppSettings rejects the
    // documents that would provoke a bundled plugin into refusing an instance, so no valid document can reach it;
    // it exists for runtime failures such as exhausted memory or subscription slots. What is reachable, and what is
    // covered here, is that a valid page produces no placeholders and that a constructed widget which reports itself
    // unavailable hands its tile to the host.
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"widgets":[)json"
                                              R"json({"plugin":"builtin.rotating-triangle"},)json"
                                              R"json({"plugin":"builtin.cpu-meter"},)json"
                                              R"json({"plugin":"builtin.memory-meter"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 3, L"a valid page constructs every authored instance", success);
    if (FAILED(result))
    {
        return;
    }

    bool anyPlaceholder = false;
    bool anyFailure     = false;
    for (size_t index = 0; index < plugins.WidgetCount(); ++index)
    {
        anyPlaceholder = anyPlaceholder || plugins.IsPlaceholderAt(index);
        anyFailure     = anyFailure || FAILED(plugins.PlaceholderFailureAt(index));
    }
    Check(! anyPlaceholder && ! anyFailure, L"a valid page produces no placeholder tiles", success);

    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.0f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 3, L"every constructed widget draws before any status is reported", success);
    if (FAILED(result))
    {
        return;
    }

    // A constructed widget that reports itself unavailable hands its tile to the host.
    const char* unavailableId = plugins.WidgetInstanceIdAt(1);
    RedXeWidgetStatusReport report{sizeof(RedXeWidgetStatusReport), RedXeWidgetStatusUnavailable, L"sensor offline"};
    const HRESULT reported = unavailableId ? PluginHost::Instance().Interface()->ReportWidgetStatus(unavailableId, &report) : E_FAIL;
    Check(SUCCEEDED(reported) && dashboard.RequiresPlaceholderAt(1) && ! dashboard.RequiresPlaceholderAt(0) && ! dashboard.RequiresPlaceholderAt(2),
          L"the host owns exactly the tile whose widget reported unavailable",
          success);

    result = renderer.Render(0.1f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 2,
          L"the frame draws the healthy widgets and the host draws the failed tile",
          success);

    // Degraded and initializing are reported states, not host-owned tiles: the widget keeps drawing.
    report.status = RedXeWidgetStatusDegraded;
    Check(unavailableId && SUCCEEDED(PluginHost::Instance().Interface()->ReportWidgetStatus(unavailableId, &report)) && ! dashboard.RequiresPlaceholderAt(1),
          L"a degraded widget keeps its own tile",
          success);

    report.status = RedXeWidgetStatusOk;
    report.reason = nullptr;
    Check(unavailableId && SUCCEEDED(PluginHost::Instance().Interface()->ReportWidgetStatus(unavailableId, &report)) && ! dashboard.RequiresPlaceholderAt(1),
          L"a recovered widget takes its tile back",
          success);
    result = renderer.Render(0.2f, 1.0f / 60.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 3, L"every widget draws again after recovery", success);
}

void TestWidgetSlotRollback(bool& success) noexcept
{
    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.weather"}]}]})json", settings);
    PluginManager plugins;
    if (SUCCEEDED(result))
        result = plugins.Initialize(settings);
    if (FAILED(result))
    {
        Check(false, L"Weather rollback fixture constructs its provider.", success);
        return;
    }
    auto temporary                = settings.dashboard.pages[0].widgets[0];
    temporary.id                  = SettingsText{};
    constexpr std::string_view id = "status.rollback.weather";
    id.copy(temporary.id.utf8.data(), id.size());
    temporary.id.bytes  = static_cast<uint32_t>(id.size());
    const size_t before = PluginHostTestAccess::RegisteredNetworkWidgets(PluginHost::Instance());
    result              = PluginManagerTestAccess::ConstructTemporaryWidget(plugins, temporary);
    Check(SUCCEEDED(result) && PluginHostTestAccess::RegisteredNetworkWidgets(PluginHost::Instance()) == before &&
              PluginHost::Instance().WidgetStatus(temporary.id.utf8.data()) == RedXeWidgetStatusOk,
          L"A rolled-back temporary widget drains network registration and releases its status pin.",
          success);
}

void TestAtomicWidgetStatusBindings(bool& success) noexcept
{
    PluginHost host;
    PluginHost::WidgetStatusBinding first;
    PluginHost::WidgetStatusBinding replacement;
    Check(host.BindWidgetStatus("status.bound", first) == S_OK && first.Status() == RedXeWidgetStatusOk,
          L"A cold status binding defaults to healthy without a report.",
          success);
    const uint64_t oldKey = PluginHostTestAccess::StatusKeyAt(host, 0);
    RedXeWidgetStatusReport report{sizeof(RedXeWidgetStatusReport), RedXeWidgetStatusUnavailable, L"offline"};
    Check(host.ReportWidgetStatus("STATUS.BOUND", &report) == S_OK && first.Status() == RedXeWidgetStatusUnavailable,
          L"Worker publication reaches the cached binding with case-insensitive instance identity.",
          success);
    Check(PluginHostTestAccess::ReadStatusWhileLocked(host, first), L"Ten thousand status reads finish while the status-table lock is held.", success);
    Check(host.BindWidgetStatus("status.bound", replacement) == S_OK, L"A staged replacement shares the status pin.", success);
    first.Reset();
    host.ClearWidgetStatus("status.bound");
    Check(replacement.Status() == RedXeWidgetStatusUnavailable, L"Retiring an old widget preserves its live same-ID replacement's status.", success);
    PluginHost::WidgetStatusBinding moved{std::move(replacement)};
    Check(replacement.Status() == RedXeWidgetStatusOk && moved.Status() == RedXeWidgetStatusUnavailable,
          L"Moving the binding transfers its pin exactly once.",
          success);
    std::atomic<bool> reportsValid{true};
    std::jthread writer([&]() noexcept
    {
        for (uint32_t index = 0; index < 20000; ++index)
        {
            const RedXeWidgetStatusReport next{sizeof(RedXeWidgetStatusReport), index % 4, nullptr};
            if (host.ReportWidgetStatus("status.bound", &next) != S_OK)
                reportsValid.store(false);
        }
    });
    bool readsValid = true;
    for (uint32_t index = 0; index < 100000; ++index)
        readsValid = readsValid && moved.Status() <= RedXeWidgetStatusUnavailable;
    writer.join();
    Check(reportsValid.load() && readsValid && moved.Status() == RedXeWidgetStatusUnavailable,
          L"Concurrent reports publish complete valid status values to atomic readers.",
          success);
    moved.Reset();
    Check(host.BindWidgetStatus("status.reused", first) == S_OK && first.Status() == RedXeWidgetStatusOk &&
              PluginHostTestAccess::ReadStatusKey(host, oldKey) == RedXeWidgetStatusOk,
          L"Reusing a freed slot does not revive the previous generation's cached status.",
          success);
    host.Shutdown();
    Check(first.Status() == RedXeWidgetStatusOk, L"Host shutdown invalidates outstanding bindings; later release is harmless.", success);

    PluginHost capacityHost;
    std::array<PluginHost::WidgetStatusBinding, 64> bindings;
    bool capacityValid = true;
    for (size_t index = 0; index < bindings.size(); ++index)
    {
        std::array<char, 32> id{};
        (void)sprintf_s(id.data(), id.size(), "status.capacity.%zu", index);
        capacityValid = capacityValid && capacityHost.BindWidgetStatus(id.data(), bindings[index]) == S_OK;
    }
    PluginHost::WidgetStatusBinding overflow;
    Check(capacityValid && capacityHost.BindWidgetStatus("status.overflow", overflow) == HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES),
          L"The current/staged status table remains bounded to 64 slots.",
          success);
    bindings[23].Reset();
    Check(capacityHost.BindWidgetStatus("status.overflow", overflow) == S_OK, L"Releasing a status pin makes its slot reusable without allocation.", success);
    report.status = RedXeWidgetStatusDegraded;
    Check(capacityHost.ReportWidgetStatus("status.capacity.63", &report) == S_OK, L"The last status slot accepts the same report as a cached view.", success);
    constexpr uint32_t iterations = 100000;
    uint64_t cachedSum            = 0;
    uint64_t lookupSum            = 0;
    const auto cachedStart        = std::chrono::steady_clock::now();
    for (uint32_t index = 0; index < iterations; ++index)
        cachedSum += bindings[63].Status();
    const auto lookupStart = std::chrono::steady_clock::now();
    for (uint32_t index = 0; index < iterations; ++index)
        lookupSum += capacityHost.WidgetStatus("status.capacity.63");
    const auto lookupEnd = std::chrono::steady_clock::now();
    Check(cachedSum == lookupSum && cachedSum == uint64_t{iterations} * RedXeWidgetStatusDegraded,
          L"Cached and legacy cold lookups produce identical status values.",
          success);
    std::wcout << L"widget_status_read iterations=" << iterations << L" cached_nanoseconds="
               << std::chrono::duration_cast<std::chrono::nanoseconds>(lookupStart - cachedStart).count() << L" cold_lookup_nanoseconds="
               << std::chrono::duration_cast<std::chrono::nanoseconds>(lookupEnd - lookupStart).count() << L'\n';
}

void TestCompactProviderCache(bool& success) noexcept
{
    std::wcout << L"provider_cache key_array_bytes=" << PluginManagerTestAccess::ProviderKeyBytes() << L'\n';
    Check(PluginManagerTestAccess::ProviderKeyBytes() <= 1024, L"The compact provider key array is bounded to one KiB.", success);
    constexpr std::string_view json = R"json({"version":{"major":5},"pages":[{"widgets":[)json"
                                      R"json({"plugin":"builtin.process-viewer","topN":11},)json"
                                      R"json({"plugin":"builtin.process-viewer","topN":12},)json"
                                      R"json({"plugin":"builtin.process-viewer","topN":11}]}]})json";
    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(json, settings);
    Check(SUCCEEDED(result) && PluginManagerTestAccess::CacheComparisonsAreExact(settings),
          L"Compact provider keys reject forced hash collisions, background changes and invalid source indices.",
          success);
    if (FAILED(result))
        return;
    PluginManager plugins;
    result = plugins.Initialize(settings);
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 2 && plugins.WidgetCount() == 3 && ! plugins.IsPlaceholderAt(0) && ! plugins.IsPlaceholderAt(1) &&
              ! plugins.IsPlaceholderAt(2),
          L"Equal original configuration shares a provider; a different same-length configuration stays isolated.",
          success);
    result = plugins.Reconfigure(settings);
    Check(SUCCEEDED(result) && plugins.ProviderCount() == 2 && plugins.WidgetCount() == 3,
          L"Reconfiguration rebuilds compact provider keys from the new staging pass.",
          success);
}

void TestDashboardBackground(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] dashboard background resolution ";
    // The document color is the canvas clear and the color every provider is built with; a widget object's own
    // backgroundColor overrides it for that instance only, whatever plugin it is and however it paints.
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"backgroundColor":"#102030",)json"
                                              R"json("declare":{"Cpu":{"plugin":"builtin.cpu-meter","backgroundColor":"#405060"}},)json"
                                              R"json("pages":[{"widgets":[)json"
                                              R"json({"plugin":"builtin.rotating-triangle"},)json"
                                              R"json("Cpu",)json"
                                              R"json({"use":"Cpu","backgroundColor":null},)json"
                                              R"json({"plugin":"builtin.memory-meter","backgroundColor":"#708090"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 4, L"a page with background overrides constructs", success);
    if (FAILED(result))
    {
        return;
    }
    Check(plugins.BackgroundRgb() == 0x102030 && plugins.WidgetBackgroundRgbAt(0) == 0x102030 && plugins.WidgetBackgroundRgbAt(1) == 0x405060 &&
              plugins.WidgetBackgroundRgbAt(2) == 0x102030 && plugins.WidgetBackgroundRgbAt(3) == 0x708090 && plugins.WidgetBackgroundRgbAt(4) == 0x102030,
          L"each tile resolves its own override or the document background",
          success);
    // Two cpu-meter instances with identical plugin settings but different backgrounds need different providers.
    Check(plugins.ProviderCount() == 4, L"the provider cache keys on the resolved background", success);

    DashboardHost dashboard;
    result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.0f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 4 && dashboard.BackgroundRgb() == 0x102030 &&
              dashboard.WidgetBackgroundRgbAt(1) == 0x405060 && dashboard.WidgetBackgroundRgbAt(2) == 0x102030,
          L"the renderer clears with the document background and fills overridden tiles",
          success);

    renderer.Shutdown();
    dashboard.Shutdown();
    AppSettings recolored   = settings;
    recolored.backgroundRgb = 0x000000;
    Check(! ActiveDashboardRuntimeEquals(settings, recolored), L"changing the document background rebuilds the page", success);
    result = plugins.Reconfigure(recolored);
    Check(SUCCEEDED(result) && plugins.BackgroundRgb() == 0x000000 && plugins.WidgetBackgroundRgbAt(0) == 0x000000 &&
              plugins.WidgetBackgroundRgbAt(1) == 0x405060,
          L"reconfigure re-resolves every tile against the new document background",
          success);
}

void TestUnmappedCatalogModulePlaceholder(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] unmapped catalogued module placeholder\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"widgets":[)json"
                                              R"json({"plugin":"builtin.rotating-triangle"},)json"
                                              R"json({"plugin":"builtin.launcher","shortcuts":[]}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 2, L"a page initializes when one catalogued module cannot be mapped", success);
    if (FAILED(result))
    {
        return;
    }
    Check(! plugins.IsPlaceholderAt(0), L"the constructable sibling is not a placeholder", success);
    if (GetModuleHandleW(L"Launcher.dll") == nullptr)
    {
        Check(plugins.IsPlaceholderAt(1) && FAILED(plugins.PlaceholderFailureAt(1)), L"an unmapped catalogued plugin becomes a placeholder", success);
    }
    else
    {
        Check(! plugins.IsPlaceholderAt(1), L"Launcher constructs when its DLL is present", success);
    }

    AttachedHostWindow window;
    HRESULT windowResult = window.Initialize(kHostWidth, kHostHeight);
    Check(SUCCEEDED(windowResult), L"hidden host window initializes for an unmapped-module page", success);
    if (FAILED(windowResult))
    {
        return;
    }
    DashboardHost dashboard;
    Check(SUCCEEDED(dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false)),
          L"the dashboard hosts a page that includes a placeholder tile",
          success);
}

// A tile too short for a full row plus the page-control strip still draws the strip (rows shrink to fit above it):
// 144 px tall on a 720 px host leaves Process Viewer 66 px of content, one row less than a row plus the strip.
void TestShortTilePageControl(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] short tile keeps its page control\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"declare":{"Processes":{"plugin":"builtin.process-viewer","topN":32},"Matrix":{"plugin":"builtin.matrix-rain"}},"pages":[{"rows":[{"weight":10,"widget":"Processes"},{"weight":40,"widget":"Matrix"}]}]})json";

    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    AppSettings settings{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, settings);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    if (SUCCEEDED(result))
    {
        result = dashboard.SetWidgetsVisible(true);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 2, L"short Process Viewer tile initializes on WARP", success);
    if (FAILED(result))
    {
        return;
    }
    // The row counter is process-wide (earlier tests already published 32 rows), so wait on this widget's own
    // frames: render until a frame reports its overflow pages.
    ProcessViewerTestDiagnostics diagnostics{};
    const ULONGLONG deadline = GetTickCount64() + 8000;
    uint32_t frame           = 0;
    do
    {
        window.PumpMessages();
        (void)MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        result = RenderPreparedTestFrame(renderer, dashboard, static_cast<float>(frame++) / 60.0f, 1.0f / 60.0f);
        if (SUCCEEDED(result))
        {
            result = ReadProcessViewerDiagnostics(diagnostics);
        }
    } while (SUCCEEDED(result) && diagnostics.pageCount < 2 && GetTickCount64() < deadline);
    const RECT tile = dashboard.PixelBoundsAt(0, kHostWidth, kHostHeight);
    std::wcout << L"[       -- ] short tile " << (tile.right - tile.left) << L"x" << (tile.bottom - tile.top) << L" render 0x" << std::hex
               << static_cast<unsigned long>(result) << std::dec << L" drew " << renderer.LastFrameSuccessfulWidgetCount() << L" rows "
               << diagnostics.lastPublishedRowCount << L" pages " << diagnostics.pageCount << L" dots at (" << diagnostics.pageDotFirstX << L", "
               << diagnostics.pageDotY << L") gap " << diagnostics.pageDotGap << L'\n';
    Check(SUCCEEDED(result) && diagnostics.pageCount > 1 && diagnostics.pageDotGap > 0.0f && diagnostics.pageDotY > 0.0f &&
              diagnostics.pageDotY < static_cast<float>(tile.bottom - tile.top),
          L"a short overflowing tile still draws its page control inside the tile",
          success);
    (void)dashboard.SetWidgetsVisible(false);
    renderer.Shutdown();
    dashboard.Shutdown();
}

void TestWeatherPluginConstructs(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] weather plugin DLL constructs\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"widgets":[)json"
                                              R"json({"plugin":"builtin.weather"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 1 && ! plugins.IsPlaceholderAt(0) && plugins.GpuWidgetAt(0) != nullptr,
          L"Weather.dll maps with curl and zlib beside it and constructs a GPU widget",
          success);
    if (IRedXeInteractiveWidget* interactive = SUCCEEDED(result) ? plugins.InteractiveWidgetAt(0) : nullptr)
    {
        // Without a forecast there is one overflow page, so every wheel sample is handed back to the host.
        RedXePointerEvent wheel{sizeof(RedXePointerEvent), 1, RedXePointerKindMouse, RedXePointerPhaseWheel, 8.0f, 8.0f};
        wheel.wheelDelta   = -120.0f;
        const HRESULT down = interactive->OnPointer(&wheel);
        wheel.wheelDelta   = 120.0f;
        const HRESULT up   = interactive->OnPointer(&wheel);
        wheel.phase        = RedXePointerPhaseHorizontalWheel;
        const HRESULT tilt = interactive->OnPointer(&wheel);
        Check(down == S_FALSE && up == S_FALSE && tilt == S_FALSE,
              L"a single-page Weather tile declines wheel samples so the host can change dashboard pages",
              success);
    }
}

// Stub network widget that stays inside RunNetworkWork until the host signals its cancel event.
// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class BlockingNetworkStub final : public IRedXeNetworkWidget
{
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID interfaceId, void** result) noexcept override
    {
        if (! result)
        {
            return E_POINTER;
        }
        *result = nullptr;
        if (interfaceId == IID_IUnknown || interfaceId == __uuidof(IRedXeNetworkWidget))
        {
            *result = static_cast<IRedXeNetworkWidget*>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override
    {
        return 1;
    }
    ULONG STDMETHODCALLTYPE Release() noexcept override
    {
        return 1;
    }
    HRESULT STDMETHODCALLTYPE RunNetworkWork(HANDLE cancelEvent, uint32_t* nextDelayMilliseconds) noexcept override
    {
        if (! nextDelayMilliseconds)
        {
            return E_POINTER;
        }
        *nextDelayMilliseconds = 0;
        calls.fetch_add(1, std::memory_order_relaxed);
        inside.store(true, std::memory_order_release);
        SetEvent(entered.get());
        cancelled = WaitForSingleObject(cancelEvent, 5'000) == WAIT_OBJECT_0;
        inside.store(false, std::memory_order_release);
        *nextDelayMilliseconds = 1'000;
        return S_OK;
    }

    wil::unique_event_nothrow entered;
    std::atomic<uint32_t> calls{0};
    std::atomic<bool> inside{false};
    bool cancelled = false;
};
#pragma warning(pop)

void TestNetworkLane(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host network lane offline, drain, and join\n";
    PluginHost& host = PluginHost::Instance();
    BlockingNetworkStub stub;
    if (FAILED(stub.entered.create(wil::EventOptions::ManualReset)))
    {
        Check(false, L"network stub event creates", success);
        return;
    }
    const DWORD threadsBefore = CountProcessThreads();
    Check(! host.NetworkAccessEnabled() && ! host.NetworkWorkerRunning(), L"automated host starts with network access disabled and no network worker", success);
    Check(SUCCEEDED(host.RegisterNetworkWidget(&stub)), L"network stub registers", success);

    // Offline: activation is a no-op. No worker thread starts and the plugin is never called.
    host.SetNetworkWidgetActive(&stub, true);
    Sleep(50);
    Check(! host.NetworkWorkerRunning() && stub.calls.load(std::memory_order_relaxed) == 0 && CountProcessThreads() <= threadsBefore,
          L"offline activation never calls RunNetworkWork and starts no thread",
          success);

    // Enabled: the lazy serial worker starts and runs the widget once it is active.
    host.SetNetworkAccessEnabled(true);
    host.SetNetworkWidgetActive(&stub, true);
    const bool entered = WaitForSingleObject(stub.entered.get(), 5'000) == WAIT_OBJECT_0;
    Check(entered && host.NetworkWorkerRunning() && stub.calls.load(std::memory_order_relaxed) == 1,
          L"enabling network access starts one worker that calls RunNetworkWork",
          success);

    // Hide: deactivation cancels and drains before returning, so the call is no longer inside the plugin.
    host.SetNetworkWidgetActive(&stub, false);
    Check(entered && ! stub.inside.load(std::memory_order_acquire) && stub.cancelled,
          L"deactivating a widget cancels and drains its in-flight RunNetworkWork",
          success);
    Sleep(50);
    Check(stub.calls.load(std::memory_order_relaxed) == 1, L"an inactive widget is not run again", success);

    // Final COM Release must happen on the UI thread, never inside the worker loop after draining idle.
    // Existing identity/RAII/reference traits intentionally delete these implicit operations.
    // Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
    class NetworkReleaseProbe final : public RedXeComObject<NetworkReleaseProbe, IRedXeNetworkWidget>
    {
    public:
        NetworkReleaseProbe(std::atomic<DWORD>& destroyedOnThread, HANDLE enteredEvent) noexcept
            : _destroyedOnThread(destroyedOnThread),
              _enteredEvent(enteredEvent)
        {
        }
        ~NetworkReleaseProbe()
        {
            _destroyedOnThread.store(GetCurrentThreadId(), std::memory_order_release);
        }
        HRESULT STDMETHODCALLTYPE RunNetworkWork(HANDLE, uint32_t* nextDelayMilliseconds) noexcept override
        {
            if (nextDelayMilliseconds)
            {
                *nextDelayMilliseconds = 1'000;
            }
            if (_enteredEvent)
            {
                (void)SetEvent(_enteredEvent);
            }
            return S_OK;
        }

    private:
        std::atomic<DWORD>& _destroyedOnThread;
        HANDLE _enteredEvent = nullptr;
    };
#pragma warning(pop)

    const DWORD uiThreadId     = GetCurrentThreadId();
    bool releasedAllOnUiThread = true;
    for (int iteration = 0; iteration < 25; ++iteration)
    {
        wil::unique_event_nothrow probeEntered;
        if (FAILED(probeEntered.create(wil::EventOptions::ManualReset)))
        {
            releasedAllOnUiThread = false;
            break;
        }
        std::atomic<DWORD> destroyedOnThread{0};
        {
            wil::com_ptr_nothrow<NetworkReleaseProbe> probe;
            probe.attach(new (std::nothrow) NetworkReleaseProbe(destroyedOnThread, probeEntered.get()));
            if (! probe || FAILED(host.RegisterNetworkWidget(probe.get())))
            {
                releasedAllOnUiThread = false;
                break;
            }
            host.SetNetworkWidgetActive(probe.get(), true);
            if (WaitForSingleObject(probeEntered.get(), 5'000) != WAIT_OBJECT_0)
            {
                host.UnregisterNetworkWidget(probe.get());
                releasedAllOnUiThread = false;
                break;
            }
            host.SetNetworkWidgetActive(probe.get(), false);
            host.UnregisterNetworkWidget(probe.get());
        }
        if (destroyedOnThread.load(std::memory_order_acquire) != uiThreadId)
        {
            releasedAllOnUiThread = false;
            break;
        }
    }
    Check(releasedAllOnUiThread, L"network widget final COM Release always runs on the UI thread", success);

    // Shutdown path: disabling access cancels queued widgets, waits for idle, and joins the worker.
    host.SetNetworkAccessEnabled(false);
    Check(! host.NetworkWorkerRunning() && ! host.NetworkAccessEnabled(), L"disabling network access joins the worker", success);
    host.UnregisterNetworkWidget(&stub);
}

struct HostActionRecord final
{
    std::vector<std::string> actions;
    std::vector<std::string> targets;
    uint32_t completed = 0;
    HRESULT result     = S_OK;
};

HRESULT RecordHostAction(void* context, const char* actionUtf8, const char* targetUtf8) noexcept
{
    auto* record = static_cast<HostActionRecord*>(context);
    try
    {
        record->actions.emplace_back(actionUtf8 ? actionUtf8 : "");
        record->targets.emplace_back(targetUtf8 ? targetUtf8 : "");
    }
    catch (...)
    {
    }
    return record->result;
}

void RecordHostActionCompleted(void* context) noexcept
{
    ++static_cast<HostActionRecord*>(context)->completed;
}

void TestHostActionQueue(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host action ring: validation, coalescing, bounds, ordered drain\n";
    PluginHost& host = PluginHost::Instance();
    HostActionRecord record;
    host.SetHostActionHandler(&RecordHostAction, &RecordHostActionCompleted, &record);
    host.DrainHostActions();

    RedXeActionRequest request{};
    Check(host.RequestAction(nullptr) == E_POINTER, L"a null request returns E_POINTER", success);
    Check(host.RequestAction(&request) == E_INVALIDARG, L"a zero sizeBytes request is rejected", success);
    request.sizeBytes = sizeof(request);
    Check(host.RequestAction(&request) == E_INVALIDARG, L"a null action name is rejected", success);
    request.actionUtf8 = "none";
    Check(host.RequestAction(&request) == E_INVALIDARG, L"a name outside the grammar is rejected", success);
    request.actionUtf8 = "nowhere.next";
    Check(host.RequestAction(&request) == E_INVALIDARG, L"an unregistered namespace is rejected", success);
    request.actionUtf8 = "logicon.keyPage.next";
    Check(host.RequestAction(&request) == S_OK, L"a registered published namespace queues", success);
    host.DrainHostActions();
    record.actions.clear();
    record.targets.clear();
    std::string overlong(kRedXeMaximumActionTargetBytes + 1, 'x');
    request.actionUtf8 = "system.launch";
    request.targetUtf8 = overlong.c_str();
    Check(host.RequestAction(&request) == E_INVALIDARG, L"a 513-byte target is rejected", success);

    request.actionUtf8 = "page.next";
    request.targetUtf8 = nullptr;
    Check(host.RequestAction(&request) == S_OK && host.PendingHostActionCount() == 1, L"a page action queues", success);
    Check(host.RequestAction(&request) == S_FALSE && host.PendingHostActionCount() == 1, L"an identical pending action coalesces", success);
    request.actionUtf8 = "widget.toggle";
    request.targetUtf8 = "system/2";
    Check(host.RequestAction(&request) == S_OK && host.PendingHostActionCount() == 2, L"a distinct action with a target queues behind it", success);
    request.targetUtf8 = "system/3";
    Check(host.RequestAction(&request) == S_OK && host.PendingHostActionCount() == 3, L"a different target is a distinct action", success);
    std::array<char, 16> targetText{};
    for (int32_t ordinal = 10; host.PendingHostActionCount() < 16; ++ordinal)
    {
        (void)sprintf_s(targetText.data(), targetText.size(), "%d", ordinal);
        request.targetUtf8 = targetText.data();
        if (FAILED(host.RequestAction(&request)))
        {
            break;
        }
    }
    Check(host.PendingHostActionCount() == 16, L"the ring holds sixteen distinct actions", success);
    request.targetUtf8 = "99";
    Check(host.RequestAction(&request) == HRESULT_FROM_WIN32(ERROR_BUSY) && host.PendingHostActionCount() == 16,
          L"a full ring returns ERROR_BUSY without accepting the request",
          success);

    host.DrainHostActions();
    Check(host.PendingHostActionCount() == 0 && record.actions.size() == 16 && record.actions[0] == "page.next" && record.targets[0].empty() &&
              record.actions[1] == "widget.toggle" && record.targets[1] == "system/2" && record.targets[2] == "system/3" && record.targets[15] == "22" &&
              record.completed == 17,
          L"drain delivers every queued action once, in submission order, with its copied target, and completes each",
          success);
    host.DrainHostActions();
    Check(record.actions.size() == 16, L"a second drain delivers nothing", success);

    // ExecuteAction runs now, on this thread, and returns the handler's result.
    record.result      = HRESULT_FROM_WIN32(ERROR_BUSY);
    request.actionUtf8 = "page.first";
    request.targetUtf8 = nullptr;
    Check(host.ExecuteAction(&request) == HRESULT_FROM_WIN32(ERROR_BUSY) && record.actions.size() == 17 && record.actions[16] == "page.first" &&
              host.PendingHostActionCount() == 0,
          L"ExecuteAction is synchronous and returns the application's result",
          success);
    record.result = S_OK;
    host.SetHostActionHandler(nullptr, nullptr, nullptr);
}

// Today's UTC log file in root, or nothing.
[[nodiscard]] std::string ReadTodayLog(const std::filesystem::path& root) noexcept
{
    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    wchar_t name[kRedXeLogFileNameCapacity]{};
    std::string bytes;
    if (RedXeFormatLogFileName(name, kRedXeLogFileNameCapacity, utc))
    {
        std::ifstream stream(root / name, std::ios::binary);
        if (stream)
        {
            bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        }
    }
    return bytes;
}

[[nodiscard]] size_t CountText(std::string_view text, std::string_view needle) noexcept
{
    size_t count = 0;
    for (size_t offset = text.find(needle); offset != std::string_view::npos; offset = text.find(needle, offset + needle.size()))
    {
        ++count;
    }
    return count;
}

void TestQueuedInputAge(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host action ring: input that waited past the age bound is dropped\n";
    std::error_code error;
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / (L"RedXe.InputAgeTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root, error);
    const auto cleanup = wil::scope_exit([&]() noexcept
    {
        std::error_code removeError;
        std::filesystem::remove_all(root, removeError);
    });
    PluginHost host;
    host.SetDeviceAccessEnabled(false);
    if (error || FAILED(host.SetLogDirectory(root.c_str())))
    {
        Check(false, L"a temporary log directory can be created", success);
        return;
    }
    HostActions::ReleaseHeld();
    HostActions::ResetCounters();
    RedXeActionRequest request{};
    request.sizeBytes        = sizeof(request);
    const auto requestAction = [&](const char* action, const char* target) noexcept
    {
        request.actionUtf8 = action;
        request.targetUtf8 = target;
        return host.RequestAction(&request);
    };
    // The down of each pair is dropped for age, so its up would be a stand-alone release into whatever window is
    // foreground now, lifting a key or button the user may be holding there: it is dropped too.
    Check(requestAction("keys.press", "Ctrl+W") == S_OK && requestAction("keys.down", "Ctrl+W") == S_OK && requestAction("keys.up", "Ctrl+W") == S_OK &&
              requestAction("mouse.down", "left") == S_OK && requestAction("mouse.up", "left") == S_OK && requestAction("system.lock", nullptr) == S_OK,
          L"input and other actions queue",
          success);
    PluginHostTestAccess::AgeHostActions(host, 2 * PluginHost::kMaximumQueuedInputAgeMilliseconds);
    Check(requestAction("keys.type", "x") == S_OK, L"a fresh input action queues behind them", success);
    host.DrainHostActions();
    HostActions::Counters counters = HostActions::CopyCounters();
    Check(counters.executed == 2 && counters.injectedInputs == 2 && counters.powerRequests == 1 && counters.heldReleases == 0 &&
              std::strcmp(counters.lastAction.data(), "keys.type") == 0,
          L"a stale press, stale downs, and the ups of holds that never began are dropped; a stale non-input action "
          L"and fresh input still run",
          success);

    // A stale up still ends a hold RedXe tracks, which lifts only what RedXe pressed; a stale up naming another chord
    // or button is dropped like any stale input.
    HostActions::ResetCounters();
    Check(requestAction("keys.down", "Ctrl+A") == S_OK && requestAction("mouse.down", "right") == S_OK, L"a chord and a button hold queue", success);
    host.DrainHostActions();
    Check(requestAction("keys.up", "Ctrl+B") == S_OK && requestAction("keys.up", "Ctrl+A") == S_OK && requestAction("mouse.up", "left") == S_OK &&
              requestAction("mouse.up", "right") == S_OK,
          L"ups of the held and of other chords and buttons queue",
          success);
    PluginHostTestAccess::AgeHostActions(host, 2 * PluginHost::kMaximumQueuedInputAgeMilliseconds);
    host.DrainHostActions();
    counters = HostActions::CopyCounters();
    Check(counters.executed == 4 && counters.heldReleases == 2 && counters.injectedInputs == 6 && std::strcmp(counters.lastAction.data(), "mouse.up") == 0,
          L"stale ups of the tracked chord and button release them; stale ups of another chord or button are dropped",
          success);
    HostActions::ReleaseHeld();

    HostActions::ResetCounters();
    Check(requestAction("keys.press", "Ctrl+W") == S_OK, L"a key press queues", success);
    PluginHostTestAccess::AgeHostActions(host, 2 * PluginHost::kMaximumQueuedInputAgeMilliseconds);
    Check(requestAction("keys.press", "Ctrl+W") == S_FALSE, L"the same press again coalesces into it", success);
    host.DrainHostActions();
    counters = HostActions::CopyCounters();
    Check(counters.executed == 1 && counters.injectedInputs == 4, L"a coalesced press carries the newest request time and runs", success);

    Check(SUCCEEDED(host.FlushLog(10'000)), L"the input-age log drains", success);
    const std::string bytes = ReadTodayLog(root);
    Check(CountText(bytes, "\"event\":\"action-expired\"") == 2 && CountText(bytes, "\"level\":\"warning\"") == 2 &&
              bytes.find("5 queued input action(s)") != std::string::npos && bytes.find("first \\\"keys.press\\\"") != std::string::npos &&
              bytes.find("2 queued input action(s)") != std::string::npos && bytes.find("first \\\"keys.up\\\"") != std::string::npos,
          L"each drain that drops input logs one action-expired Warning with the count and the first dropped action",
          success);
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
struct LaunchProbe final
{
    wil::unique_event_nothrow entered;
    wil::unique_event_nothrow release;
    std::atomic<uint32_t> calls{0};
    std::atomic<DWORD> thread{0};
    std::atomic<int> apartment{-1};
};
#pragma warning(pop)

LaunchProbe* g_launchProbe = nullptr;

// Stands in for ShellExecuteExW: records the calling thread and apartment, then blocks until the test releases it.
HRESULT ProbeLaunch(LaunchWorker::Request& request) noexcept
{
    LaunchProbe& probe = *g_launchProbe;
    probe.thread.store(GetCurrentThreadId());
    APTTYPE type{};
    APTTYPEQUALIFIER qualifier{};
    probe.apartment.store(SUCCEEDED(CoGetApartmentType(&type, &qualifier)) ? static_cast<int>(type) : -1);
    ++probe.calls;
    (void)SetEvent(probe.entered.get());
    (void)WaitForSingleObject(probe.release.get(), 10'000);
    return wcsstr(request.file.data(), L"\\fail") ? HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) : S_OK;
}

// Waits on the test window for the launch worker's posted completions and drains them, until no slot is in use.
[[nodiscard]] bool DrainLaunches(PluginHost& host, HWND window) noexcept
{
    const ULONGLONG deadline = GetTickCount64() + 10'000;
    while (PluginHostTestAccess::LaunchSlotsInUse(host) != 0)
    {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline)
        {
            return false;
        }
        (void)MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 100)), QS_POSTMESSAGE, 0);
        MSG message{};
        while (PeekMessageW(&message, window, PluginHost::kHostActionMessage, PluginHost::kHostActionMessage, PM_REMOVE))
        {
            host.DrainHostActions();
        }
    }
    return true;
}

void TestLaunchWorker(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] launch worker: off the UI thread, bounded, idle-blocked, joined at shutdown\n";
    LaunchProbe probe;
    probe.entered.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    probe.release.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    wil::unique_hwnd window{CreateWindowExW(0, L"STATIC", L"launch worker", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr)};
    std::error_code error;
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / (L"RedXe.LaunchTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root / L"probe", error);
    if (! error)
    {
        std::filesystem::create_directories(root / L"shell", error);
    }
    if (! error)
    {
        std::filesystem::create_directories(root / L"lane", error);
    }
    if (! error)
    {
        std::filesystem::create_directories(root / L"session", error);
    }
    const auto cleanup = wil::scope_exit([&]() noexcept
    {
        std::error_code removeError;
        std::filesystem::remove_all(root, removeError);
    });
    if (! probe.entered || ! probe.release || ! window || error)
    {
        Check(false, L"launch test events, window, and log directories can be created", success);
        return;
    }
    g_launchProbe = &probe;
    HostActions::ResetCounters();
    RedXeActionRequest request{};
    request.sizeBytes  = sizeof(request);
    request.actionUtf8 = "system.launch";
    std::array<std::string, LaunchWorker::kSlots + 1> targets{};
    for (size_t index = 0; index < targets.size(); ++index)
    {
        targets[index] = "C:\\RedXe-launch-test\\" + std::string(index == 1 ? "fail" : "ok") + std::to_string(index);
    }
    {
        PluginHost host;
        Check(SUCCEEDED(host.SetLogDirectory((root / L"probe").c_str())), L"the probe host logs", success);
        host.SetUiInvalidateTarget(window.get());
        PluginHostTestAccess::SetLaunchProbe(host, &ProbeLaunch);
        Check(! host.LaunchWorkerRunning(), L"no launch thread exists before the first launch", success);
        request.targetUtf8  = targets[0].c_str();
        const HRESULT first = host.ExecuteAction(&request);
        const bool entered  = WaitForSingleObject(probe.entered.get(), 5'000) == WAIT_OBJECT_0;
        Check(first == S_FALSE && entered && host.LaunchWorkerRunning() && probe.thread.load() != GetCurrentThreadId() && probe.apartment.load() == APTTYPE_STA,
              L"system.launch returns S_FALSE while the launch runs on the worker's own STA thread",
              success);
        // One running and seven queued launches fill the eight slots; the next one is refused, never waited for.
        bool queued = true;
        for (size_t index = 1; index < LaunchWorker::kSlots; ++index)
        {
            request.targetUtf8 = targets[index].c_str();
            queued             = host.ExecuteAction(&request) == S_FALSE && queued;
        }
        request.targetUtf8 = targets[LaunchWorker::kSlots].c_str();
        Check(queued && host.ExecuteAction(&request) == HRESULT_FROM_WIN32(ERROR_BUSY) && probe.calls.load() == 1,
              L"launches queue behind the one in progress and a full queue answers ERROR_BUSY",
              success);
        (void)SetEvent(probe.release.get());
        Check(DrainLaunches(host, window.get()) && probe.calls.load() == LaunchWorker::kSlots,
              L"every queued launch runs and its posted completion drains on the UI thread",
              success);

        // Idle, the worker blocks in its wait: no CPU time accrues.
        FILETIME creation{};
        FILETIME exit{};
        FILETIME kernel{};
        FILETIME user{};
        const HANDLE thread = PluginHostTestAccess::LaunchThread(host);
        const auto cpu      = [&]() noexcept
        {
            (void)GetThreadTimes(thread, &creation, &exit, &kernel, &user);
            return (static_cast<ULONGLONG>(kernel.dwHighDateTime) << 32U | kernel.dwLowDateTime) +
                   (static_cast<ULONGLONG>(user.dwHighDateTime) << 32U | user.dwLowDateTime);
        };
        const ULONGLONG before = cpu();
        Sleep(250);
        Check(cpu() - before < 500'000, L"an idle launch worker blocks instead of spinning", success);

        Check(SUCCEEDED(host.FlushLog(10'000)), L"the probe host log drains", success);
        const ULONGLONG start = GetTickCount64();
        host.Shutdown();
        Check(! host.LaunchWorkerRunning() && GetTickCount64() - start < LaunchWorker::kStopMilliseconds,
              L"shutdown joins an idle launch worker without waiting out its bound",
              success);
    }
    const std::string probeLog = ReadTodayLog(root / L"probe");
    Check(CountText(probeLog, "\"event\":\"launch-failed\"") == 1 && probeLog.find("\"hr\":\"0x80070002\"") != std::string::npos,
          L"the one failed launch is logged as a launch-failed Warning with its HRESULT",
          success);

    // A launch stuck in the shell gets a bounded wait at shutdown and is joined only when the host goes away.
    (void)ResetEvent(probe.entered.get());
    (void)ResetEvent(probe.release.get());
    {
        PluginHost host;
        host.SetUiInvalidateTarget(window.get());
        PluginHostTestAccess::SetLaunchProbe(host, &ProbeLaunch);
        request.targetUtf8    = targets[0].c_str();
        const bool started    = host.ExecuteAction(&request) == S_FALSE && WaitForSingleObject(probe.entered.get(), 5'000) == WAIT_OBJECT_0;
        const ULONGLONG start = GetTickCount64();
        host.Shutdown();
        const ULONGLONG waited = GetTickCount64() - start;
        Check(started && waited + 100 >= LaunchWorker::kStopMilliseconds && waited < LaunchWorker::kStopMilliseconds + 2'000 && host.LaunchWorkerRunning(),
              L"shutdown waits a bounded time for a launch stuck in the shell and leaves it running",
              success);
        // The process runtime's deleter shuts down a second time; that one only checks the stuck launch.
        const ULONGLONG again = GetTickCount64();
        host.Shutdown();
        Check(GetTickCount64() - again < LaunchWorker::kStopMilliseconds / 2 && host.LaunchWorkerRunning(),
              L"a second shutdown does not wait for the stuck launch again",
              success);
        (void)SetEvent(probe.release.get());
    }
    Check(probe.calls.load() == LaunchWorker::kSlots + 1, L"the stuck launch finished before its host was destroyed", success);

    // A device lane still stuck at shutdown ends it early, after the launch worker has stopped: the queued launch
    // never starts, and the one in the shell gets the bounded wait and its launch-stop-timeout record.
    (void)ResetEvent(probe.entered.get());
    (void)ResetEvent(probe.release.get());
    {
        PluginHostTestAccess::StallProbe stall;
        PluginHost host;
        Check(SUCCEEDED(host.SetLogDirectory((root / L"lane").c_str())), L"the stalled-lane host logs", success);
        host.SetUiInvalidateTarget(window.get());
        PluginHostTestAccess::SetLaunchProbe(host, &ProbeLaunch);
        request.targetUtf8   = targets[0].c_str();
        const bool started   = host.ExecuteAction(&request) == S_FALSE && WaitForSingleObject(probe.entered.get(), 5'000) == WAIT_OBJECT_0;
        request.targetUtf8   = targets[2].c_str();
        const bool queued    = host.ExecuteAction(&request) == S_FALSE;
        const bool stalled   = PluginHostTestAccess::StartStalledLane(host, stall);
        const uint32_t calls = probe.calls.load();
        host.Shutdown();
        const std::string laneLog = ReadTodayLog(root / L"lane");
        (void)SetEvent(probe.release.get());
        const bool exited = WaitForSingleObject(PluginHostTestAccess::LaunchThread(host), 5'000) == WAIT_OBJECT_0;
        Check(started && queued && stalled && host.RunningDeviceWorkerCount() == 1 && exited && probe.calls.load() == calls,
              L"a shutdown that a stuck device lane ends early still stops the launch worker and drops its queue",
              success);
        Check(CountText(laneLog, "\"event\":\"launch-stop-timeout\"") == 1 && CountText(laneLog, "\"event\":\"device-lane-drain-timeout\"") == 1,
              L"that shutdown logs launch-stop-timeout beside device-lane-drain-timeout",
              success);
        (void)SetEvent(stall.release.get());
    }

    // A session end stops the launch worker before its log flush (Application::OnEndSession), since Windows may end
    // the process before Shutdown runs: the queued launch never starts, the stuck one gets the bound once and one
    // launch-stop-timeout, and the shutdown after it neither waits nor logs again.
    (void)ResetEvent(probe.entered.get());
    (void)ResetEvent(probe.release.get());
    {
        // On the heap: this function already holds four hosts on its stack frame.
        const std::unique_ptr<PluginHost> owned{new (std::nothrow) PluginHost};
        if (! owned)
        {
            Check(false, L"the session-end host can be allocated", success);
            g_launchProbe = nullptr;
            return;
        }
        PluginHost& host = *owned;
        Check(SUCCEEDED(host.SetLogDirectory((root / L"session").c_str())), L"the session-end host logs", success);
        host.SetUiInvalidateTarget(window.get());
        PluginHostTestAccess::SetLaunchProbe(host, &ProbeLaunch);
        request.targetUtf8   = targets[0].c_str();
        const bool started   = host.ExecuteAction(&request) == S_FALSE && WaitForSingleObject(probe.entered.get(), 5'000) == WAIT_OBJECT_0;
        request.targetUtf8   = targets[2].c_str();
        const bool queued    = host.ExecuteAction(&request) == S_FALSE;
        const uint32_t calls = probe.calls.load();
        ULONGLONG start      = GetTickCount64();
        host.StopLaunches();
        const ULONGLONG stopWaited   = GetTickCount64() - start;
        const bool flushed           = SUCCEEDED(host.FlushLog(10'000));
        const std::string flushedLog = ReadTodayLog(root / L"session");
        start                        = GetTickCount64();
        host.Shutdown();
        const ULONGLONG shutdownWaited = GetTickCount64() - start;
        const std::string finalLog     = ReadTodayLog(root / L"session");
        (void)SetEvent(probe.release.get());
        const bool exited = WaitForSingleObject(PluginHostTestAccess::LaunchThread(host), 5'000) == WAIT_OBJECT_0;
        Check(started && queued && stopWaited + 100 >= LaunchWorker::kStopMilliseconds && stopWaited < LaunchWorker::kStopMilliseconds + 2'000 &&
                  shutdownWaited < LaunchWorker::kStopMilliseconds / 2 && exited && probe.calls.load() == calls,
              L"a session-end launch stop waits the bound once, drops the queue, and the later shutdown does not wait",
              success);
        Check(flushed && CountText(flushedLog, "\"event\":\"launch-stop-timeout\"") == 1 && CountText(finalLog, "\"event\":\"launch-stop-timeout\"") == 1,
              L"the session-end launch stop logs one launch-stop-timeout before its flush and shutdown adds none",
              success);
    }
    g_launchProbe = nullptr;

    // The real shell call, on a file that does not exist: nothing starts, and the failure reaches the log.
    {
        PluginHost host;
        Check(SUCCEEDED(host.SetLogDirectory((root / L"shell").c_str())), L"the shell host logs", success);
        host.SetUiInvalidateTarget(window.get());
        const std::u8string missing = (root / L"shell" / L"missing.redxe-launch-test").u8string();
        request.targetUtf8          = reinterpret_cast<const char*>(missing.c_str());
        Check(host.ExecuteAction(&request) == S_FALSE && DrainLaunches(host, window.get()) && SUCCEEDED(host.FlushLog(10'000)),
              L"a launch of a missing file returns at once and completes on the worker",
              success);
        const std::string shellLog = ReadTodayLog(root / L"shell");
        Check(CountText(shellLog, "\"event\":\"launch-failed\"") == 1 && shellLog.find("\"hr\":\"0x80070002\"") != std::string::npos,
              L"ShellExecuteExW's file-not-found failure is logged as a launch-failed Warning",
              success);
    }
    HostActions::ResetCounters();
}

// A session end runs every blocking stage against one deadline taken when WM_ENDSESSION arrives
// (Application::OnEndSession): each stage waits the smaller of its own bound and what is left before the reserve the
// stages after it keep, and nothing once that point has passed. A function of its own, because TestLaunchWorker's frame
// already holds four hosts.
void TestSessionEndDeadline(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] session-end deadline: lane drain, launch stop, and log flush share one deadline\n";
    Check(PluginHost::TeardownStageMilliseconds(1'000, 5'500, 500, 3'000) == 3'000 &&
              PluginHost::TeardownStageMilliseconds(3'000, 5'500, 500, 3'000) == 2'000 &&
              PluginHost::TeardownStageMilliseconds(4'999, 5'500, 500, 1'000) == 1 && PluginHost::TeardownStageMilliseconds(5'000, 5'500, 500, 1'000) == 0 &&
              PluginHost::TeardownStageMilliseconds(5'200, 5'500, 0, 4'500) == 300 && PluginHost::TeardownStageMilliseconds(6'000, 5'500, 0, 4'500) == 0 &&
              PluginHost::TeardownStageMilliseconds(0, 400, 500, 1'000) == 0,
          L"a teardown stage gets its own bound, cut to what is left before the later stages' reserve",
          success);

    // The whole sequence against that deadline: what ran before the waits (widget collection, shell calls) shortens
    // them; the device lanes are all signalled first and drain together, so a stuck lane uses the lane budget while a
    // responsive lane stopped after it (when a second service is catalogued) has already returned; a launch stuck in
    // the shell waits only for what is left; and the log flush keeps its reserve. The deadline here is shorter than
    // either stage's own bound (3 s, 1 s), so only the shared deadline can hold it. The checks are on the budget each
    // stage is handed and on the waits timed around its blocking call, with scheduling margins as in TestLaunchWorker
    // (a wait can end a timer tick early, and late on a loaded runner). The flush itself is not timed: FlushLog's
    // timeout bounds a hung writer and is not a latency budget for the disk, so the log is read after a 10 s hang guard
    // instead of the budget the flush gets.
    LaunchProbe probe;
    probe.entered.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    probe.release.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const wil::unique_hwnd window{CreateWindowExW(0, L"STATIC", L"session end", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr)};
    std::error_code error;
    const std::filesystem::path root = std::filesystem::temp_directory_path() /
                                       (L"RedXe.SessionEndTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root / L"deadline", error);
    if (! error)
    {
        std::filesystem::create_directories(root / L"idle", error);
    }
    const auto cleanup = wil::scope_exit([&]() noexcept
    {
        std::error_code removeError;
        std::filesystem::remove_all(root, removeError);
    });
    if (! probe.entered || ! probe.release || ! window || error)
    {
        Check(false, L"session-end test events, window, and log directory can be created", success);
        return;
    }
    g_launchProbe = &probe;
    HostActions::ResetCounters();
    const auto unhook                           = wil::scope_exit([]() noexcept
    {
        g_launchProbe = nullptr;
        HostActions::ResetCounters();
    });
    constexpr uint32_t deadlineMilliseconds     = 2'000;
    constexpr uint32_t flushReserveMilliseconds = 800;
    static_assert(deadlineMilliseconds < kRedXeDeviceWorkerDrainMilliseconds);
    RedXeActionRequest request{};
    request.sizeBytes  = sizeof(request);
    request.actionUtf8 = "system.launch";
    {
        PluginHostTestAccess::StallProbe stuck;
        PluginHostTestAccess::StallProbe responsive;
        responsive.honorStop = true;
        const std::unique_ptr<PluginHost> owned{new (std::nothrow) PluginHost};
        if (! owned)
        {
            Check(false, L"the session-deadline host can be allocated", success);
            return;
        }
        PluginHost& host = *owned;
        // Let go before the host's destructor joins the launch worker and the stuck lane.
        const auto release = wil::scope_exit([&]() noexcept
        {
            (void)SetEvent(probe.release.get());
            (void)SetEvent(stuck.release.get());
            (void)SetEvent(responsive.release.get());
        });
        // Device access stays enabled, as in TestLaunchWorker: without it a launch is only counted, never queued.
        Check(SUCCEEDED(host.SetLogDirectory((root / L"deadline").c_str())), L"the session-deadline host logs", success);
        host.SetUiInvalidateTarget(window.get());
        PluginHostTestAccess::SetLaunchProbe(host, &ProbeLaunch);
        request.targetUtf8 = "C:\\RedXe-launch-test\\ok0";
        const bool started = host.ExecuteAction(&request) == S_FALSE && WaitForSingleObject(probe.entered.get(), 5'000) == WAIT_OBJECT_0;
        // StopServices goes through the slots in reverse, so the stuck lane in the last slot is waited for first. A
        // responsive lane stopped after it needs a second service slot; with one bundled service the stuck lane alone
        // proves the budget.
        constexpr bool twoLanes = kRedXeBundledServices.size() >= 2;
        const bool stalled      = (! twoLanes || PluginHostTestAccess::StartStalledLane(host, responsive, 0)) &&
                                  PluginHostTestAccess::StartStalledLane(host, stuck, kRedXeBundledServices.size() - 1);

        const ULONGLONG start    = GetTickCount64();
        const ULONGLONG deadline = start + deadlineMilliseconds;
        Sleep(200);
        const uint32_t laneBudget = PluginHost::TeardownStageMilliseconds(GetTickCount64(), deadline, flushReserveMilliseconds, deadlineMilliseconds);
        ULONGLONG stage           = GetTickCount64();
        host.StopServices(laneBudget);
        const ULONGLONG laneWaited = GetTickCount64() - stage;
        const uint32_t launchBudget =
            PluginHost::TeardownStageMilliseconds(GetTickCount64(), deadline, flushReserveMilliseconds, LaunchWorker::kStopMilliseconds);
        stage = GetTickCount64();
        host.StopLaunches(launchBudget);
        const ULONGLONG launchWaited = GetTickCount64() - stage;
        // What OnEndSession would hand the flush, and the time spent up to it.
        const ULONGLONG beforeFlush  = GetTickCount64();
        const uint32_t flushBudget   = PluginHost::TeardownStageMilliseconds(beforeFlush, deadline, 0, deadlineMilliseconds);
        const ULONGLONG elapsed      = beforeFlush - start;
        const bool flushed           = SUCCEEDED(host.FlushLog(10'000));
        const std::string log        = ReadTodayLog(root / L"deadline");
        const bool lanes             = host.RunningDeviceWorkerCount() == 1 && stuck.stopped.load() == 0 &&
                                       (! twoLanes || (responsive.stopped.load() == 1 && responsive.destroyed.load() == 1));
        const size_t stoppedServices = twoLanes ? 1U : 0U;
        (void)SetEvent(probe.release.get());
        const bool exited = WaitForSingleObject(PluginHostTestAccess::LaunchThread(host), 5'000) == WAIT_OBJECT_0;

        Check(started && stalled && laneBudget > 0 && laneWaited + 100 >= laneBudget && laneWaited < laneBudget + 2'000,
              L"the device lanes together wait the lane budget, cut to what is left before the flush's reserve",
              success);
        Check(lanes && CountText(log, "\"event\":\"device-lane-drain-timeout\"") == 1 && CountText(log, "\"event\":\"service-stopped\"") == stoppedServices,
              L"only the stuck lane times out within that budget, and a responsive lane stopped after it (with a "
              L"second service) drains",
              success);
        Check(exited && launchBudget < LaunchWorker::kStopMilliseconds / 2 && launchWaited < launchBudget + 500 &&
                  CountText(log, "\"event\":\"launch-stop-timeout\"") == 1,
              L"a launch stuck in the shell is waited for only with what is left before the reserve, and logged",
              success);
        Check(flushed && flushBudget + 400 >= flushReserveMilliseconds && elapsed < deadlineMilliseconds,
              L"the stages before the flush end inside the deadline and leave the flush its reserve",
              success);
    }

    // A spent deadline gives an idle launch worker no time to exit (StopLaunches(0)). That is no launch in progress:
    // nothing is logged, and the zero wait leaves the next stop its wait (LaunchWorker::Stop's exemption), so the
    // shutdown after it, made without waiting for the thread first, waits for the exiting thread and joins it.
    {
        const std::unique_ptr<PluginHost> owned{new (std::nothrow) PluginHost};
        if (! owned)
        {
            Check(false, L"the idle-launch host can be allocated", success);
            return;
        }
        PluginHost& host = *owned;
        Check(SUCCEEDED(host.SetLogDirectory((root / L"idle").c_str())), L"the idle-launch host logs", success);
        host.SetUiInvalidateTarget(window.get());
        PluginHostTestAccess::SetLaunchProbe(host, &ProbeLaunch);
        request.targetUtf8 = "C:\\RedXe-launch-test\\ok1";
        const bool ran     = host.ExecuteAction(&request) == S_FALSE && DrainLaunches(host, window.get()) && host.LaunchWorkerRunning();
        host.StopLaunches(0);
        const bool waitLeft = ! PluginHostTestAccess::LaunchStopWaitedOut(host);
        // Logged after the stop, so a launch-stop-timeout it logged would be in the file before this record.
        const RedXeLogRecord marker{
            sizeof(RedXeLogRecord), RedXeLogLevelInfo, nullptr, nullptr, "idle-stop-checked", "the idle launch worker was stopped without a wait.", S_OK};
        const bool marked     = host.Interface()->Log(&marker) == S_OK && SUCCEEDED(host.FlushLog(10'000));
        const std::string log = ReadTodayLog(root / L"idle");
        host.Shutdown();
        Check(ran && marked && CountText(log, "\"event\":\"idle-stop-checked\"") == 1 && CountText(log, "\"event\":\"launch-stop-timeout\"") == 0,
              L"a zero-wait stop of an idle launch worker logs no launch-stop-timeout",
              success);
        Check(waitLeft && ! host.LaunchWorkerRunning(),
              L"that zero wait leaves the next stop its wait, so the shutdown after it joins the exiting thread",
              success);
    }
}

void TestActionValidation(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] action validation: default catalog, target grammars, registry, publishers\n";
    PluginHost& host                        = PluginHost::Instance();
    const RedXeActionDescriptor* descriptor = nullptr;
    RedXeActionRequest request{};
    request.sizeBytes  = sizeof(request);
    request.actionUtf8 = "page.goto";
    request.targetUtf8 = "system";
    Check(host.ValidateAction(&request, &descriptor) == S_OK && descriptor && descriptor->name && std::strcmp(descriptor->name, "page.goto") == 0 &&
              descriptor->targetKind == RedXeActionTargetPageRef,
          L"a default action validates with its descriptor",
          success);
    request.actionUtf8 = "page.nowhere";
    Check(host.ValidateAction(&request, &descriptor) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) && ! descriptor,
          L"an unknown verb in a default namespace is not found",
          success);
    request.actionUtf8 = "system.launch";
    request.targetUtf8 = "notepad.exe";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"a relative launch target is invalid", success);
    request.targetUtf8 = "C:\\Tools\\Code.exe";
    Check(host.ValidateAction(&request, &descriptor) == S_OK && descriptor && (descriptor->flags & RedXeActionFlagDeferred) != 0,
          L"an absolute launch target is valid and the launch is deferred",
          success);
    request.actionUtf8        = "redxe.settings.reload";
    request.targetUtf8        = nullptr;
    const bool reloadDeferred = host.ValidateAction(&request, &descriptor) == S_OK && descriptor && (descriptor->flags & RedXeActionFlagDeferred) != 0;
    request.actionUtf8        = "redxe.quit";
    request.targetUtf8        = "now";
    Check(reloadDeferred && host.ValidateAction(&request, &descriptor) == S_OK && descriptor && (descriptor->flags & RedXeActionFlagDeferred) != 0,
          L"the reload and quit actions, which release widgets, are deferred",
          success);
    request.actionUtf8 = "system.shutdown";
    request.targetUtf8 = nullptr;
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"a destructive action needs its confirming target", success);
    request.targetUtf8 = "now";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"\"now\" confirms a destructive action", success);
    request.targetUtf8 = "30";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"a delay confirms a shutdown", success);
    request.actionUtf8 = "keys.press";
    request.targetUtf8 = "Ctrl+Shift+Esc,Win+D";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"a chord sequence validates", success);
    request.targetUtf8 = "Alt+A,wait:150,Enter@exe:Zoom.exe";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"a key sequence with wait and window target validates", success);
    request.targetUtf8 = "wait:150";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"a wait-only sequence with no chord is invalid", success);
    request.targetUtf8 = "wait:10,wait:2000,wait:2000,wait:990,Enter";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"the minimum, maximum, and total wait bounds are inclusive", success);
    for (const char* tooLong : {"wait:9,Enter", "wait:2001,Enter", "wait:2000,wait:2000,wait:1001,Enter"})
    {
        request.targetUtf8 = tooLong;
        Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"waits outside an individual or cumulative bound are refused", success);
    }
    request.targetUtf8 = "Alt+A@badselector";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"an invalid window suffix on keys.press is invalid", success);
    request.actionUtf8 = "keys.type";
    request.targetUtf8 = "alice@example.com";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"keys.type preserves literal text containing @", success);
    request.targetUtf8 = "hello@exe:notepad.exe";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"keys.type accepts @<window> targeting", success);
    request.actionUtf8 = "system.window.focus";
    request.targetUtf8 = "exe:Zoom.exe";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"system.window.focus validates a window selector", success);
    request.actionUtf8 = "keys.press";
    request.targetUtf8 = "Ctrl+Shift+Q";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"a valid chord through keys.press validates", success);
    request.targetUtf8 = "Hyper+Q";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"an unknown modifier is invalid", success);
    request.actionUtf8 = "keys.down";
    request.targetUtf8 = "Ctrl+A,Ctrl+B";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"keys.down takes exactly one chord", success);
    request.actionUtf8 = "mouse.move";
    request.targetUtf8 = "center@xeneon";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"a monitor-relative point validates", success);
    request.targetUtf8 = "center@secondary";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"a point on the second screen validates", success);
    request.targetUtf8 = "center@all";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"a point's own @<monitor> never takes all", success);
    request.targetUtf8 = "+10,20";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"a half-relative point is invalid", success);
    request.actionUtf8 = "system.power.plan";
    request.targetUtf8 = "highPerformance";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"a named power plan validates", success);
    request.targetUtf8 = "turbo";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"an unknown power plan is invalid", success);
    request.actionUtf8 = "nowhere.next";
    request.targetUtf8 = nullptr;
    Check(host.ValidateAction(&request, nullptr) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND), L"an unregistered namespace is not found", success);
    // The monitor grammar Action.h gives publishers (no shipped action uses it yet): a Monitor target takes every
    // selector but `all`, which only the trailing @<monitor> of an action flagged MonitorSuffix accepts.
    RedXeActionDescriptor monitorTarget{};
    monitorTarget.sizeBytes             = sizeof(monitorTarget);
    monitorTarget.targetKind            = RedXeActionTargetMonitor;
    RedXeActionDescriptor monitorSuffix = monitorTarget;
    monitorSuffix.flags                 = RedXeActionFlagMonitorSuffix;
    monitorSuffix.targetKind            = RedXeActionTargetInteger;
    monitorSuffix.targetMinimum         = 1;
    monitorSuffix.targetMaximum         = 9;
    Check(RedXeActions::ValidateTarget(monitorTarget, "secondary") == S_OK && RedXeActions::ValidateTarget(monitorTarget, "all") == E_INVALIDARG &&
              RedXeActions::ValidateTarget(monitorSuffix, "3@secondary") == S_OK && RedXeActions::ValidateTarget(monitorSuffix, "3@all") == S_OK,
          L"a Monitor target takes secondary but not all; a monitor suffix takes both",
          success);

    // Registered publishers: mapping Logicon.dll reads its contract; the zoom contract comes from zoom.action.dll.
    request.actionUtf8 = "logicon.keyPage.goto";
    request.targetUtf8 = "2";
    Check(host.ValidateAction(&request, &descriptor) == S_OK && descriptor && host.ActionPublisherStateOf("logicon") == PluginHost::ActionPublisherState::Ready,
          L"a published Logicon action validates after its module maps",
          success);
    request.targetUtf8 = "7";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"a published target outside its bounds is invalid", success);
    request.actionUtf8 = "logicon.nowhere";
    Check(host.ValidateAction(&request, nullptr) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND), L"an unknown published verb is not found", success);
    request.actionUtf8 = "zoom.open";
    request.targetUtf8 = nullptr;
    Check(host.ValidateAction(&request, &descriptor) == S_OK && descriptor && (descriptor->flags & RedXeActionFlagDeferred) != 0 &&
              host.ActionPublisherStateOf("zoom") == PluginHost::ActionPublisherState::Ready,
          L"the Zoom contract registers from zoom.action.dll",
          success);
    request.actionUtf8 = "zoom.signIn";
    request.targetUtf8 = nullptr;
    Check(host.ValidateAction(&request, nullptr) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND), L"SDK/OAuth Zoom controls stay absent from zoom.action.dll", success);
    request.actionUtf8 = "zoom.mute";
    request.targetUtf8 = nullptr;
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"keystroke-linked zoom.mute validates with default target", success);
    request.targetUtf8 = "Ctrl+Shift+A@title:Zoom";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"keystroke-linked zoom.mute validates custom chord and window override", success);
    request.targetUtf8 = "Hyper+Q";
    Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"invalid keystroke override on zoom.mute is refused", success);
    request.actionUtf8 = "zoom.open";
    request.targetUtf8 = "https://zoom.us/j/1234567890";
    Check(host.ValidateAction(&request, nullptr) == S_OK, L"zoom.open ignores an authored target", success);
    // zoom.join validates with the shared meeting grammar, so a link the pack would refuse is an invalid binding.
    request.actionUtf8 = "zoom.join";
    for (const char* meeting : {"https://zoom.us/j/1234567890?pwd=abc",
                                "https://team.zoom.us/j/987654321",
                                "https://app.zoom.us/wc/12345678901/join?fromPWA=1&pwd=abc",
                                "https://zoom.us/wc/join/1234567890"})
    {
        request.targetUtf8 = meeting;
        Check(host.ValidateAction(&request, nullptr) == S_OK, L"a Zoom meeting or browser-join link validates", success);
    }
    for (const char* invalid : {"12",
                                "1234567890:passcode",
                                "http://zoom.us/j/1234567890",
                                "https://zoom.us/j/12345",
                                "https://zoom.us/my/alice",
                                "https://evil.example/j/1234567890",
                                "https://evil.example?.zoom.us/j/1234567890",
                                "https://evil.example#.zoom.us/j/1234567890",
                                "https://evil.example\\.zoom.us/j/1234567890",
                                "https://user@team.zoom.us/j/1234567890",
                                "https://zoom.us:443/j/1234567890",
                                "https://a..zoom.us/j/1234567890",
                                "https://team.zoom.us./j/1234567890",
                                "https://zoom.us/j/1234567890 "})
    {
        request.targetUtf8 = invalid;
        Check(host.ValidateAction(&request, nullptr) == E_INVALIDARG, L"a malformed or spoofed meeting link is invalid", success);
    }
    std::array<wchar_t, 2048> notices{};
    Check(host.CopyActionNotices(notices.data(), notices.size()) == 0, L"the bundled publishers register without a collision notice", success);
    Check(RedXeResources::FormatStringResource(nullptr, IDS_ACTION_INVALID_CONTRACT, L"demo", L"DemoPlugin") ==
              L"Actions \"demo.*\" are unavailable: DemoPlugin published an invalid contract.",
          L"the compiled action notice formats its namespace and publisher",
          success);
    constexpr LANGID french = MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH);
    Check(RedXeResources::LoadStringResourceForLanguage(nullptr, IDS_ACCESSIBILITY_DASHBOARD, french) == L"Tableau de bord RedXe" &&
              RedXeResources::LoadStringResourceForLanguage(nullptr, IDS_COMMAND_UNKNOWN_ARGUMENT, french).starts_with(L"Argument inconnu") &&
              RedXeResources::LoadStringResourceForLanguage(nullptr, IDS_COMMAND_USE_ALONE, french).empty() &&
              RedXeResources::FormatStringResource(nullptr, IDS_COMMAND_USE_ALONE, L"--redmonitor") == L"Use --redmonitor by itself." &&
              RedXeResources::FormatStringResource(nullptr, IDS_COMMAND_USE_ALONE) == L"Use {0} by itself.",
          L"French UIA and CLI resources compile, missing translations fall back, and malformed formatting returns its resource text",
          success);

    // Default namespaces execute inside the host; with device access disabled they count and act on nothing.
    host.SetDeviceAccessEnabled(false);
    HostActions::ResetCounters();
    request.actionUtf8 = "keys.media";
    request.targetUtf8 = "volume-up";
    Check(host.ExecuteAction(&request) == S_OK, L"a keys action executes", success);
    request.actionUtf8 = "system.launch";
    request.targetUtf8 = "https://example.org";
    Check(host.ExecuteAction(&request) == S_FALSE, L"a launch is counted and reports itself deferred", success);
    request.actionUtf8 = "mouse.scroll";
    request.targetUtf8 = "+3";
    Check(host.ExecuteAction(&request) == S_OK, L"a mouse action executes", success);
    request.actionUtf8 = "system.shutdown";
    request.targetUtf8 = "now";
    Check(host.ExecuteAction(&request) == S_OK, L"a confirmed shutdown counts without acting", success);
    request.targetUtf8 = nullptr;
    Check(host.ExecuteAction(&request) == E_INVALIDARG, L"an unconfirmed shutdown is refused before execution", success);
    const HostActions::Counters counters = HostActions::CopyCounters();
    Check(counters.executed == 4 && counters.injectedInputs == 3 && counters.launches == 1 && counters.powerRequests == 1 &&
              std::strcmp(counters.lastAction.data(), "system.shutdown") == 0,
          L"automated hosts count injected inputs, launches, and power requests without performing them",
          success);

    // zoom.action.dll is a dedicated action DLL: no service is configured here, yet zoom.* executes through the
    // executor the host creates on first use, and each action defers its launch to the host action ring.
    Check(! host.ServiceFor("builtin.zoom"), L"no Zoom service exists", success);
    HostActions::ResetCounters();
    request.actionUtf8 = "zoom.open";
    request.targetUtf8 = "ignored";
    Check(host.ExecuteAction(&request) == S_FALSE && host.PendingHostActionCount() == 1,
          L"zoom.open runs without a services entry and queues its launch",
          success);
    request.actionUtf8 = "zoom.join";
    request.targetUtf8 = "https://zoom.us/j/1234567890?pwd=abc";
    Check(host.ExecuteAction(&request) == S_FALSE && host.PendingHostActionCount() == 2, L"zoom.join queues the invite", success);
    request.targetUtf8 = "https://evil.example#.zoom.us/j/1234567890";
    Check(host.ExecuteAction(&request) == E_INVALIDARG && host.PendingHostActionCount() == 2, L"a spoofed invite is refused before the pack", success);
    request.actionUtf8 = "zoom.mute";
    request.targetUtf8 = nullptr;
    Check(host.ExecuteAction(&request) == S_FALSE && host.PendingHostActionCount() == 3, L"zoom.mute queues its default keys.press request", success);
    host.DrainHostActions();
    const HostActions::Counters zoomCounters = HostActions::CopyCounters();
    Check(host.PendingHostActionCount() == 0 && zoomCounters.launches == 2 && zoomCounters.executed == 3 && zoomCounters.injectedInputs == 4,
          L"the queued Zoom launches and shortcut keystrokes drain without acting on automated hosts",
          success);
    host.SetDeviceAccessEnabled(true);
}

// mouse.move's monitor search (Plugins_Actions.md, the Monitor target kind): HostActions::VisitMonitor, the step the
// EnumDisplayMonitors callback takes for each display, over scripted displays in enumeration order; then the whole
// search on this machine's displays through mouse.move with device access, whose injection the test seam fails, so
// SendInput never runs and the record shows where the cursor would have gone.
void TestActionMonitorSelection(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] action monitor selection: primary, secondary, xeneon, index, and name\n";
    using HostActions::MonitorCandidate;
    MonitorCandidate primary{};
    primary.bounds  = RECT{0, 0, 2560, 1440};
    primary.device  = L"\\\\.\\DISPLAY1";
    primary.primary = true;
    MonitorCandidate left{};
    left.bounds = RECT{-1920, 0, 0, 1080};
    left.device = L"\\\\.\\DISPLAY2";
    MonitorCandidate right{};
    right.bounds = RECT{2560, 0, 5120, 1440};
    right.device = L"\\\\.\\DISPLAY12";
    MonitorCandidate xeneon{};
    xeneon.bounds                = RECT{0, 1440, 2560, 2160};
    xeneon.device                = L"\\\\.\\DISPLAY3";
    xeneon.xeneon                = true;
    MonitorCandidate underWindow = right;
    underWindow.hostWindow       = true;
    // The search over `displays`, as the callback runs it: display by display until it has its answer. A null entry
    // is a display whose information could not be read.
    const auto resolves = [](std::string_view selector, std::initializer_list<const MonitorCandidate*> displays, const MonitorCandidate* expected) noexcept
    {
        HostActions::MonitorSearch search{};
        if (! RedXeActions::ParseMonitorSelector(selector, false, search.selector))
        {
            return false;
        }
        for (const MonitorCandidate* display : displays)
        {
            if (! HostActions::VisitMonitor(search, display))
            {
                break;
            }
        }
        return expected ? search.found && EqualRect(&search.rectangle, &expected->bounds) != FALSE : ! search.found;
    };
    Check(resolves("primary", {&left, &primary, &right}, &primary), L"primary is the primary display wherever it is", success);
    Check(resolves("secondary", {&primary, &left, &right}, &left) && resolves("secondary", {&left, &primary}, &left),
          L"secondary is the first display that is not the primary, before or after it",
          success);
    Check(resolves("secondary", {&xeneon, &primary, &right}, &right) && resolves("secondary", {&primary, &xeneon}, &xeneon),
          L"secondary skips a XENEON for another display, and is the XENEON only when no other display is left",
          success);
    Check(resolves("secondary", {&primary}, nullptr) && resolves("4", {&left, &primary, &right}, nullptr),
          L"a single display has no secondary and an absent number names none: an action never falls back to the "
          L"primary",
          success);
    Check(resolves("xeneon", {&primary, &xeneon, &underWindow}, &underWindow), L"xeneon is the display the main window is on", success);
    Check(resolves("2", {&left, &primary, &right}, &primary) && resolves("2", {nullptr, &left, &primary}, &left),
          L"a number counts displays in enumeration order, one that could not be read included",
          success);
    Check(resolves("name:display2", {&primary, &left, &right}, &left) && resolves("name:display1", {&right, &primary}, &right) &&
              resolves("name:DELL", {&primary, &left}, nullptr),
          L"name: is the first GDI device name containing the text without case, and no friendly name",
          success);

    // This machine's displays, through mouse.move with device access.
    RedXeActionRequest request{};
    request.sizeBytes                 = sizeof(request);
    request.actionUtf8                = "mouse.move";
    request.targetUtf8                = "center@primary";
    const RedXeActionDescriptor* move = nullptr;
    if (PluginHost::Instance().ValidateAction(&request, &move) != S_OK || ! move)
    {
        Check(false, L"the mouse.move descriptor is available", success);
        return;
    }
    HostActions::ResetCounters();
    HostActions::FailInjectionForTesting(E_ABORT);
    const auto restore = wil::scope_exit([]() noexcept
    {
        HostActions::FailInjectionForTesting(S_OK);
        HostActions::ResetCounters();
    });
    // The screen point the one absolute virtual-desktop move record targets, within the record's rounding.
    const auto movedTo = [](POINT& point) noexcept
    {
        const HostActions::InjectionLog log = HostActions::CopyInjectionLogForTesting();
        const INPUT& input                  = log.records[0];
        if (log.count != 1 || input.type != INPUT_MOUSE || input.mi.dwFlags != (MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK))
        {
            return false;
        }
        const int64_t width  = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int64_t height = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
        point.x              = GetSystemMetrics(SM_XVIRTUALSCREEN) + static_cast<LONG>(input.mi.dx * width / 65535);
        point.y              = GetSystemMetrics(SM_YVIRTUALSCREEN) + static_cast<LONG>(input.mi.dy * height / 65535);
        return true;
    };
    const HMONITOR primaryMonitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO primaryInfo{};
    primaryInfo.cbSize = sizeof(primaryInfo);
    POINT point{};
    const bool primaryMoved =
        HostActions::Execute(*move, "center@primary", true, nullptr) == E_ABORT && GetMonitorInfoW(primaryMonitor, &primaryInfo) && movedTo(point);
    const LONG centerX = primaryInfo.rcMonitor.left + (primaryInfo.rcMonitor.right - primaryInfo.rcMonitor.left) / 2;
    const LONG centerY = primaryInfo.rcMonitor.top + (primaryInfo.rcMonitor.bottom - primaryInfo.rcMonitor.top) / 2;
    Check(primaryMoved && std::abs(point.x - centerX) <= 1 && std::abs(point.y - centerY) <= 1 &&
              MonitorFromPoint(point, MONITOR_DEFAULTTONULL) == primaryMonitor,
          L"center@primary resolves this machine's primary display and targets its center",
          success);
    HostActions::ResetCounters();
    const HRESULT secondaryMove     = HostActions::Execute(*move, "center@secondary", true, nullptr);
    const HMONITOR secondaryMonitor = secondaryMove == E_ABORT && movedTo(point) ? MonitorFromPoint(point, MONITOR_DEFAULTTONULL) : nullptr;
    Check(GetSystemMetrics(SM_CMONITORS) > 1 ? secondaryMonitor && secondaryMonitor != primaryMonitor
                                             : secondaryMove == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) && HostActions::CopyInjectionLogForTesting().count == 0,
          L"center@secondary targets a display other than the primary, or is not found on a single display",
          success);
}

// One record HostActions injects: a key going down or up (HostActions builds it from the layout's scan code when there
// is one), or a mouse button flag.
struct ExpectedInput final
{
    bool key         = false;
    UINT virtualKey  = 0;
    bool up          = false;
    DWORD mouseFlags = 0;
};

[[nodiscard]] constexpr ExpectedInput KeyInput(UINT virtualKey, bool up) noexcept
{
    return ExpectedInput{true, virtualKey, up, 0};
}

[[nodiscard]] constexpr ExpectedInput ButtonInput(DWORD mouseFlags) noexcept
{
    return ExpectedInput{false, 0, false, mouseFlags};
}

[[nodiscard]] bool InputMatches(const INPUT& input, const ExpectedInput& expected) noexcept
{
    if (! expected.key)
    {
        return input.type == INPUT_MOUSE && input.mi.dwFlags == expected.mouseFlags;
    }
    if (input.type != INPUT_KEYBOARD || ((input.ki.dwFlags & KEYEVENTF_KEYUP) != 0) != expected.up)
    {
        return false;
    }
    const UINT scan = MapVirtualKeyW(expected.virtualKey, MAPVK_VK_TO_VSC);
    return scan != 0 ? (input.ki.dwFlags & KEYEVENTF_SCANCODE) != 0 && input.ki.wScan == scan : input.ki.wVk == expected.virtualKey;
}

// The records injected since the last HostActions::ResetCounters, from record `from` on, are exactly `expected`.
[[nodiscard]] bool InjectedSince(uint32_t from, std::initializer_list<ExpectedInput> expected) noexcept
{
    const HostActions::InjectionLog log = HostActions::CopyInjectionLogForTesting();
    if (log.count > log.records.size() || from > log.count || log.count - from != expected.size())
    {
        return false;
    }
    return std::equal(expected.begin(),
                      expected.end(),
                      log.records.begin() + static_cast<std::ptrdiff_t>(from),
                      [](const ExpectedInput& wanted, const INPUT& input) noexcept { return InputMatches(input, wanted); });
}

void TestHeldInputTimer(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] held input: replacement, release without a later action, and refused releases\n";
    wil::unique_hwnd window{CreateWindowExW(0, L"STATIC", L"held input timer", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr)};
    if (! window)
    {
        Check(false, L"message-only timer window was created", success);
        return;
    }
    // HostActions logs a refused release through the host SetHostWindow names; a private one keeps the records.
    std::error_code error;
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / (L"RedXe.HeldInputTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root, error);
    const auto cleanup = wil::scope_exit([&]() noexcept
    {
        std::error_code removeError;
        std::filesystem::remove_all(root, removeError);
    });
    PluginHost logHost;
    logHost.SetDeviceAccessEnabled(false);
    if (error || FAILED(logHost.SetLogDirectory(root.c_str())))
    {
        Check(false, L"a temporary log directory can be created", success);
        return;
    }
    PluginHost& host          = PluginHost::Instance();
    const auto findDescriptor = [&host](const char* action, const char* target) noexcept
    {
        RedXeActionRequest request{};
        request.sizeBytes                       = sizeof(request);
        request.actionUtf8                      = action;
        request.targetUtf8                      = target;
        const RedXeActionDescriptor* descriptor = nullptr;
        return host.ValidateAction(&request, &descriptor) == S_OK ? descriptor : nullptr;
    };
    const RedXeActionDescriptor* keyDown   = findDescriptor("keys.down", "Ctrl+A");
    const RedXeActionDescriptor* keyUp     = findDescriptor("keys.up", "Ctrl+A");
    const RedXeActionDescriptor* mouseDown = findDescriptor("mouse.down", "left");
    const RedXeActionDescriptor* mouseUp   = findDescriptor("mouse.up", "left");
    Check(keyDown && keyUp && mouseDown && mouseUp, L"held key and mouse action descriptors are available", success);
    if (! keyDown || ! keyUp || ! mouseDown || ! mouseUp)
    {
        return;
    }
    // Delivers the held-input timer until `done` or `milliseconds` pass, as the main window's WM_TIMER would, and
    // counts the deliveries.
    uint32_t timerDeliveries = 0;
    const auto pumpHeldTimer = [&window, &timerDeliveries](ULONGLONG milliseconds, auto done) noexcept
    {
        const ULONGLONG deadline = GetTickCount64() + milliseconds;
        while (GetTickCount64() < deadline && ! done())
        {
            (void)MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_TIMER, MWMO_INPUTAVAILABLE);
            MSG message{};
            while (PeekMessageW(&message, window.get(), WM_TIMER, WM_TIMER, PM_REMOVE))
            {
                if (message.wParam == HostActions::kHeldInputTimerId)
                {
                    ++timerDeliveries;
                    HostActions::OnHeldTimer();
                }
            }
        }
    };
    const auto never = []() noexcept { return false; };
    HostActions::SetHostWindow(window.get(), logHost.Interface());
    HostActions::ResetCounters();
    // The records show which input each step lifts: a replacement releases the held chord, key first, before it
    // presses the new one, and never releases the new chord in its place.
    Check(HostActions::Execute(*keyDown, "Ctrl+A", false, nullptr) == S_OK && HostActions::Execute(*keyDown, "Ctrl+B", false, nullptr) == S_OK &&
              HostActions::CopyCounters().heldReleases == 1 &&
              InjectedSince(0,
                            {KeyInput(VK_CONTROL, false),
                             KeyInput('A', false),
                             KeyInput('A', true),
                             KeyInput(VK_CONTROL, true),
                             KeyInput(VK_CONTROL, false),
                             KeyInput('B', false)}),
          L"replacing a chord releases the original chord before it presses the new one",
          success);
    Check(HostActions::Execute(*mouseDown, "left", false, nullptr) == S_OK && HostActions::Execute(*mouseDown, "right", false, nullptr) == S_OK &&
              HostActions::CopyCounters().heldReleases == 2 &&
              InjectedSince(6, {ButtonInput(MOUSEEVENTF_LEFTDOWN), ButtonInput(MOUSEEVENTF_LEFTUP), ButtonInput(MOUSEEVENTF_RIGHTDOWN)}),
          L"replacing a button releases the original button before it presses the new one",
          success);
    // An up naming another chord or button is a stand-alone release: it injects its own records (the G and Ctrl
    // key-ups of Ctrl+G, the left button-up), not the held ones.
    Check(HostActions::Execute(*keyUp, "Ctrl+G", false, nullptr) == S_OK && HostActions::Execute(*mouseUp, "left", false, nullptr) == S_OK &&
              HostActions::CopyCounters().heldReleases == 2 &&
              InjectedSince(9, {KeyInput('G', true), KeyInput(VK_CONTROL, true), ButtonInput(MOUSEEVENTF_LEFTUP)}),
          L"an up naming another chord or button injects its own release and leaves the held chord and button tracked",
          success);
    Check(HostActions::Execute(*keyUp, "Ctrl+B", false, nullptr) == S_OK && HostActions::Execute(*mouseUp, "right", false, nullptr) == S_OK &&
              HostActions::CopyCounters().heldReleases == 4 &&
              InjectedSince(12, {KeyInput('B', true), KeyInput(VK_CONTROL, true), ButtonInput(MOUSEEVENTF_RIGHTUP)}),
          L"the held chord and button are released by their own up",
          success);
    HostActions::ReleaseHeld();
    HostActions::ResetCounters();
    const ULONGLONG heldAt = GetTickCount64();
    Check(HostActions::Execute(*keyDown, "Ctrl+C", false, nullptr) == S_OK && HostActions::Execute(*mouseDown, "left", false, nullptr) == S_OK &&
              HostActions::CopyCounters().injectedInputs == 3,
          L"a held chord and a held button arm the host timer",
          success);
    timerDeliveries = 0;
    pumpHeldTimer(10'000, []() noexcept { return HostActions::CopyCounters().heldReleases == 2; });
    const ULONGLONG releasedAfter = GetTickCount64() - heldAt;
    Check(HostActions::CopyCounters().heldReleases == 2 && InjectedSince(3, {KeyInput('C', true), KeyInput(VK_CONTROL, true), ButtonInput(MOUSEEVENTF_LEFTUP)}),
          L"a held chord and button release after two seconds without another action",
          success);
    // The deadline is two seconds after the press, and the one-shot timer is armed for it: a few deliveries, where a
    // timer at its minimum period would deliver more than a hundred.
    Check(releasedAfter >= 2000 && timerDeliveries >= 1 && timerDeliveries <= 4,
          L"the timer releases the hold no earlier than two seconds after the press, without waking at its minimum "
          L"period",
          success);
    Check(HostActions::Execute(*keyUp, "Ctrl+C", false, nullptr) == S_FALSE && HostActions::Execute(*mouseUp, "left", false, nullptr) == S_FALSE &&
              HostActions::CopyCounters().injectedInputs == 6,
          L"the up of a hold the deadline released injects nothing a second time",
          success);
    Check(HostActions::Execute(*keyUp, "Ctrl+D", false, nullptr) == S_OK && HostActions::Execute(*keyUp, "Ctrl+C", false, nullptr) == S_OK &&
              HostActions::CopyCounters().injectedInputs == 10,
          L"any other stand-alone up still injects its release",
          success);
    HostActions::ReleaseHeld();

    // A refused release (the secure desktop) keeps its hold and retries at the retry interval, never faster.
    HostActions::ResetCounters();
    Check(HostActions::Execute(*keyDown, "Ctrl+F", false, nullptr) == S_OK, L"a chord is held before the refusal", success);
    HostActions::FailInjectionForTesting(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    Check(HostActions::Execute(*keyUp, "Ctrl+F", false, nullptr) == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED) &&
              HostActions::Execute(*keyDown, "Ctrl+G", false, nullptr) == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED) &&
              HostActions::CopyCounters().heldReleases == 0 && HostActions::CopyCounters().injectedInputs == 6,
          L"a refused release reports its failure and a new chord is not pressed over the stuck one",
          success);
    // Each attempt injects the chord's two key-ups. After the first retry, a measured interval holds at most one
    // retry per retry period, plus one, where a timer at its minimum period would retry dozens of times.
    pumpHeldTimer(5000, []() noexcept { return HostActions::CopyCounters().injectedInputs > 6; });
    const uint32_t firstRetry     = HostActions::CopyCounters().injectedInputs;
    const ULONGLONG measuredSince = GetTickCount64();
    pumpHeldTimer(1000, never);
    const ULONGLONG measured = GetTickCount64() - measuredSince;
    const uint32_t retried   = (HostActions::CopyCounters().injectedInputs - firstRetry) / 2;
    Check(firstRetry > 6 && HostActions::CopyCounters().heldReleases == 0 && retried <= measured / HostActions::kHeldReleaseRetryMilliseconds + 1,
          L"the refused release is retried at the retry interval while it stays tracked",
          success);
    HostActions::FailInjectionForTesting(S_OK);
    pumpHeldTimer(5000, []() noexcept { return HostActions::CopyCounters().heldReleases == 1; });
    const uint32_t injected = HostActions::CopyCounters().injectedInputs;
    Check(HostActions::CopyCounters().heldReleases == 1 && HostActions::Execute(*keyUp, "Ctrl+F", false, nullptr) == S_FALSE &&
              HostActions::CopyCounters().injectedInputs == injected,
          L"the retry releases the held chord once the desktop accepts input again",
          success);
    HostActions::ReleaseHeld();
    Check(HostActions::CopyCounters().heldReleases == 1, L"nothing else was left held", success);

    // Shutdown makes the last attempt: a release refused then stops being tracked, so nothing retries it later.
    Check(HostActions::Execute(*keyDown, "Ctrl+H", false, nullptr) == S_OK, L"a chord is held before shutdown", success);
    HostActions::FailInjectionForTesting(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    HostActions::ReleaseHeld();
    HostActions::FailInjectionForTesting(S_OK);
    const uint32_t abandoned = HostActions::CopyCounters().injectedInputs;
    HostActions::ReleaseHeld();
    Check(HostActions::CopyCounters().heldReleases == 1 && HostActions::CopyCounters().injectedInputs == abandoned,
          L"a release refused at shutdown is abandoned",
          success);

    // Closing the main window detaches the timer and the log. The button still held gets its last attempt first, so
    // the refusal is recorded instead of reaching no log when runtime shutdown releases it later.
    Check(HostActions::Execute(*mouseDown, "left", false, nullptr) == S_OK, L"a button is held when the window closes", success);
    HostActions::FailInjectionForTesting(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    HostActions::SetHostWindow(nullptr, nullptr);
    HostActions::FailInjectionForTesting(S_OK);
    const uint32_t detached = HostActions::CopyCounters().injectedInputs;
    HostActions::ReleaseHeld();
    Check(HostActions::CopyCounters().heldReleases == 1 && HostActions::CopyCounters().injectedInputs == detached,
          L"the window's close makes the last release attempt, so shutdown finds nothing left to release",
          success);

    // Timed key sequences: keys.press with wait:<ms> injects the first segment immediately, returns S_FALSE, and
    // delivers the remaining segment asynchronously when kSequenceTimerId fires without blocking the UI thread.
    const RedXeActionDescriptor* keyPress = findDescriptor("keys.press", "Ctrl+A,wait:25,Ctrl+B");
    Check(keyPress != nullptr, L"keys.press sequence descriptor is available", success);
    if (keyPress)
    {
        HostActions::SetHostWindow(window.get(), logHost.Interface());
        HostActions::ResetCounters();
        const HRESULT seqResult = HostActions::Execute(*keyPress, "Ctrl+A,wait:25,Ctrl+B", false, nullptr);
        Check(seqResult == S_FALSE && InjectedSince(0, {KeyInput(VK_CONTROL, false), KeyInput('A', false), KeyInput('A', true), KeyInput(VK_CONTROL, true)}),
              L"timed sequence injects first segment immediately and defers post-wait chords",
              success);
        HostActions::SetHostWindow(window.get(), logHost.Interface());
        bool seqTimerDelivered      = false;
        const ULONGLONG seqDeadline = GetTickCount64() + 1000;
        while (GetTickCount64() < seqDeadline && ! seqTimerDelivered)
        {
            (void)MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_TIMER, MWMO_INPUTAVAILABLE);
            MSG message{};
            while (PeekMessageW(&message, window.get(), WM_TIMER, WM_TIMER, PM_REMOVE))
            {
                if (message.wParam == HostActions::kSequenceTimerId)
                {
                    HostActions::OnSequenceTimer(message.hwnd);
                    seqTimerDelivered = HostActions::CopyCounters().injectedInputs == 8;
                }
            }
        }
        Check(seqTimerDelivered && InjectedSince(4, {KeyInput(VK_CONTROL, false), KeyInput('B', false), KeyInput('B', true), KeyInput(VK_CONTROL, true)}),
              L"sequence timer delivers remaining chords after wait:<ms>",
              success);
        HostActions::ResetCounters();
        const bool startedPending = HostActions::Execute(*keyPress, "Ctrl+A,wait:250,Ctrl+B", false, nullptr) == S_FALSE;
        const wil::unique_hwnd secondWindow{CreateWindowExW(0, L"STATIC", L"RedXeHeldSecondWindow", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr)};
        const uint32_t injectedBeforeSwitch = HostActions::CopyCounters().injectedInputs;
        HostActions::SetHostWindow(secondWindow.get(), nullptr);
        const bool timerClearedOnSwitch = KillTimer(window.get(), HostActions::kSequenceTimerId) == FALSE;
        HostActions::OnSequenceTimer(window.get());
        const bool noStaleInjectionAfterSwitch = HostActions::CopyCounters().injectedInputs == injectedBeforeSwitch;
        Check(startedPending && secondWindow && timerClearedOnSwitch && noStaleInjectionAfterSwitch,
              L"SetHostWindow cancels an active waiting sequence timer when switching host windows",
              success);
        HostActions::SetHostWindow(nullptr, nullptr);
    }
    // RV-05, RV-06, RV-07: controllable foreground/input sink for focus refusal, focus loss, batch boundaries, short SendInput, and sequence timer hardening.
    if (keyPress)
    {
        const RedXeActionDescriptor* keyType     = findDescriptor("keys.type", "hello");
        const RedXeActionDescriptor* windowFocus = findDescriptor("system.window.focus", "exe:Target.exe");
        Check(keyType != nullptr && windowFocus != nullptr, L"keys.type and system.window.focus descriptors are available", success);
        if (keyType && windowFocus)
        {
            struct SinkState final
            {
                HWND targetWindow     = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x1111));
                HWND otherWindow      = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x2222));
                HWND foregroundWindow = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x2222));
                bool targetFound      = true;
                bool allowFocus       = true;
                bool applyFocus       = true;
                bool allowTimer       = true;
                bool flipFgAfterBatch = false;
                DWORD targetProcessId = 37;
                std::chrono::steady_clock::time_point now{};
                uint32_t shortLimit = UINT32_MAX;
                uint32_t sendCalls  = 0;
                std::array<uint32_t, 16> batchSizes{};
                std::array<INPUT, 64> sentInputs{};
                uint32_t sentTotal = 0;
            };
            static SinkState s_sink{};
            s_sink = SinkState{};
            HostActions::TestSeam seam{};
            seam.getForeground = []() noexcept -> HWND { return s_sink.foregroundWindow; };
            seam.setForeground = [](HWND target) noexcept -> bool
            {
                if (! s_sink.allowFocus)
                {
                    return false;
                }
                if (s_sink.applyFocus)
                {
                    s_sink.foregroundWindow = target;
                }
                return true;
            };
            seam.windowThreadProcessId = [](HWND window, DWORD* processId) noexcept -> DWORD
            {
                if (window == s_sink.targetWindow)
                {
                    *processId = s_sink.targetProcessId;
                    return 11;
                }
                if (window == s_sink.otherWindow)
                {
                    *processId = 37;
                    return 11;
                }
                return 0;
            };
            seam.selectWindow = [](const RedXeActions::WindowSelector&, HWND& out) noexcept -> bool
            {
                if (! s_sink.targetFound)
                {
                    out = nullptr;
                    return false;
                }
                out = s_sink.targetWindow;
                return true;
            };
            seam.sendInput = [](UINT count, const INPUT* inputs) noexcept -> UINT
            {
                if (s_sink.sendCalls < s_sink.batchSizes.size())
                {
                    s_sink.batchSizes[s_sink.sendCalls] = count;
                }
                ++s_sink.sendCalls;
                const UINT sent = count > s_sink.shortLimit ? s_sink.shortLimit : count;
                for (UINT i = 0; i < sent && s_sink.sentTotal < s_sink.sentInputs.size(); ++i)
                {
                    s_sink.sentInputs[s_sink.sentTotal++] = inputs[i];
                }
                if (s_sink.flipFgAfterBatch)
                {
                    s_sink.foregroundWindow = s_sink.otherWindow;
                }
                if (sent < count)
                {
                    SetLastError(ERROR_ACCESS_DENIED);
                }
                return sent;
            };
            seam.sequenceNow      = []() noexcept { return s_sink.now; };
            seam.setSequenceTimer = [](HWND, UINT) noexcept
            {
                if (! s_sink.allowTimer)
                {
                    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                    return false;
                }
                return true;
            };
            HostActions::SetTestSeamForTesting(&seam);
            const auto clearSeam = wil::scope_exit([]() noexcept { HostActions::SetTestSeamForTesting(nullptr); });

            // 1. Focus refusal -> E_ACCESSDENIED and zero input, including system.window.focus.
            s_sink.allowFocus       = false;
            s_sink.foregroundWindow = s_sink.otherWindow;
            Check(HostActions::Execute(*windowFocus, "exe:Target.exe", true, nullptr) == E_ACCESSDENIED &&
                      HostActions::Execute(*keyPress, "Ctrl+A@exe:Target.exe", true, nullptr) == E_ACCESSDENIED &&
                      HostActions::Execute(*keyType, "hi@exe:Target.exe", true, nullptr) == E_ACCESSDENIED && s_sink.sendCalls == 0,
                  L"RV-05: refused SetForegroundWindow fails with E_ACCESSDENIED and injects zero input",
                  success);

            s_sink.allowFocus = true;
            s_sink.applyFocus = false;
            Check(HostActions::Execute(*keyPress, "Ctrl+A@exe:Target.exe", true, nullptr) == E_ACCESSDENIED && s_sink.sendCalls == 0,
                  L"RV-05: a reported activation cannot substitute a different foreground window from the same process",
                  success);

            // 2. Missing target -> ERROR_NOT_FOUND and zero input.
            s_sink.applyFocus  = true;
            s_sink.targetFound = false;
            Check(HostActions::Execute(*keyPress, "Ctrl+A@exe:Missing.exe", true, nullptr) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) && s_sink.sendCalls == 0,
                  L"RV-05: missing target window fails with ERROR_NOT_FOUND and zero input",
                  success);

            // 3. Focus loss between keys.type batches (20 chars = 40 INPUTs -> batch 1 of 32, batch 2 blocked).
            s_sink.targetFound      = true;
            s_sink.foregroundWindow = s_sink.targetWindow;
            s_sink.flipFgAfterBatch = true;
            Check(HostActions::Execute(*keyType, "12345678901234567890@exe:Target.exe", true, nullptr) == E_ACCESSDENIED && s_sink.sendCalls == 1 &&
                      s_sink.batchSizes[0] == 32,
                  L"RV-05: keys.type aborts second batch with E_ACCESSDENIED when foreground ownership is lost",
                  success);

            // 4. RV-07: Six Ctrl+Shift+<key> chords (6 * 6 = 36 INPUTs) must flush at 30 + 6 without splitting a chord.
            s_sink                  = SinkState{};
            s_sink.foregroundWindow = s_sink.targetWindow;
            Check(HostActions::Execute(
                      *keyPress, "Ctrl+Shift+A,Ctrl+Shift+B,Ctrl+Shift+C,Ctrl+Shift+D,Ctrl+Shift+E,Ctrl+Shift+F@exe:Target.exe", true, nullptr) == S_OK &&
                      s_sink.sendCalls == 2 && s_sink.batchSizes[0] == 30 && s_sink.batchSizes[1] == 6,
                  L"RV-07: six Ctrl+Shift+<key> chords flush at 30+6 so no chord splits across the 32-INPUT batch boundary",
                  success);

            // 5. RV-07: Short SendInput (2 of 4 in Ctrl+A) fails and releases pressed Ctrl and A in reverse order.
            s_sink                  = SinkState{};
            s_sink.foregroundWindow = s_sink.targetWindow;
            s_sink.shortLimit       = 2;
            const HRESULT shortRes  = HostActions::Execute(*keyPress, "Ctrl+A@exe:Target.exe", true, nullptr);
            Check(shortRes == E_ACCESSDENIED && s_sink.sendCalls == 2 && s_sink.sentTotal == 4 && (s_sink.sentInputs[2].ki.dwFlags & KEYEVENTF_KEYUP) != 0 &&
                      (s_sink.sentInputs[3].ki.dwFlags & KEYEVENTF_KEYUP) != 0 && s_sink.sentInputs[2].ki.wScan == s_sink.sentInputs[1].ki.wScan &&
                      s_sink.sentInputs[3].ki.wScan == s_sink.sentInputs[0].ki.wScan,
                  L"RV-07: short SendInput releases only the accepted keys in reverse order",
                  success);

            // 6. RV-06: Arm failure without host window fails non-trailing wait, while trailing wait is omitted.
            s_sink                  = SinkState{};
            s_sink.foregroundWindow = s_sink.targetWindow;
            HostActions::SetHostWindow(nullptr, nullptr);
            Check(HostActions::Execute(*keyPress, "Ctrl+A,wait:25,Ctrl+B@exe:Target.exe", true, nullptr) == HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE) &&
                      s_sink.sendCalls == 0,
                  L"RV-06: missing host window refuses a timed sequence before dispatch",
                  success);
            Check(HostActions::Execute(*keyPress, "Ctrl+A,wait:25@exe:Target.exe", true, nullptr) == S_OK && s_sink.sendCalls == 1,
                  L"RV-06: a trailing wait needs no timer",
                  success);

            HostActions::SetHostWindow(window.get(), logHost.Interface());
            s_sink                  = SinkState{};
            s_sink.foregroundWindow = nullptr;
            Check(HostActions::Execute(*keyPress, "wait:25,Ctrl+B", true, nullptr) == E_ACCESSDENIED && s_sink.sendCalls == 0,
                  L"RV-06: a bare timed sequence requires a starting foreground window",
                  success);

            s_sink.foregroundWindow = s_sink.targetWindow;
            s_sink.allowTimer       = false;
            const HRESULT armError  = HostActions::Execute(*keyPress, "Ctrl+A,wait:25,Ctrl+B", true, nullptr);
            Check(armError == HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_MEMORY) && s_sink.sendCalls == 1,
                  L"RV-06: timer creation failure stops the sequence after its already sent segment",
                  success);
            s_sink.now += std::chrono::milliseconds{25};
            HostActions::OnSequenceTimer(window.get());
            Check(s_sink.sendCalls == 1, L"RV-06: a failed timer arm leaves nothing to resume", success);

            s_sink                  = SinkState{};
            s_sink.foregroundWindow = s_sink.targetWindow;
            Check(HostActions::Execute(*keyPress, "Ctrl+A,wait:25,Ctrl+B@foreground", true, nullptr) == S_FALSE && s_sink.sendCalls == 1,
                  L"RV-06: @foreground timed sequence arms timer after first segment",
                  success);
            s_sink.foregroundWindow = s_sink.otherWindow;
            s_sink.now += std::chrono::milliseconds{25};
            HostActions::OnSequenceTimer(s_sink.otherWindow);
            Check(s_sink.sendCalls == 1, L"RV-06: stale OnSequenceTimer for wrong HWND is ignored", success);
            HostActions::OnSequenceTimer(window.get());
            Check(s_sink.sendCalls == 1, L"RV-06: post-wait focus loss cancels remaining segment", success);

            s_sink                  = SinkState{};
            s_sink.foregroundWindow = s_sink.targetWindow;
            Check(HostActions::Execute(*keyPress, "wait:25,Ctrl+A", true, nullptr) == S_FALSE,
                  L"RV-06: a bare timed sequence binds the initial foreground identity",
                  success);
            ++s_sink.targetProcessId;
            s_sink.now += std::chrono::milliseconds{25};
            HostActions::OnSequenceTimer(window.get());
            Check(s_sink.sendCalls == 0, L"RV-06: a reused foreground handle with a different owner receives zero input", success);

            s_sink                  = SinkState{};
            s_sink.foregroundWindow = s_sink.targetWindow;
            Check(HostActions::Execute(*keyPress, "wait:25,Ctrl+A", true, nullptr) == S_FALSE, L"RV-06: initial sequence waits before dispatch", success);
            s_sink.now += std::chrono::milliseconds{10};
            Check(
                HostActions::Execute(*keyPress, "wait:100,Ctrl+B", true, nullptr) == S_FALSE, L"RV-06: a replacement sequence arms its own deadline", success);
            s_sink.now += std::chrono::milliseconds{15};
            HostActions::OnSequenceTimer(window.get());
            Check(s_sink.sendCalls == 0, L"RV-06: a stale timer on the same host respects the replacement deadline", success);
            HostActions::SetHostWindow(window.get(), logHost.Interface());
            s_sink.now += std::chrono::milliseconds{85};
            HostActions::OnSequenceTimer(window.get());
            Check(s_sink.sendCalls == 1 && s_sink.sentTotal == 4,
                  L"RV-06: the replacement sends its chord at its deadline after the host log is refreshed",
                  success);
            HostActions::SetHostWindow(nullptr, nullptr);
        }
    }
    Check(SUCCEEDED(logHost.FlushLog(10'000)), L"the held-input log drains", success);
    const std::string bytes = ReadTodayLog(root);
    Check(CountText(bytes, "\"event\":\"held-release-failed\"") == 1 && CountText(bytes, "\"event\":\"held-release-abandoned\"") == 2 &&
              CountText(bytes, "\"level\":\"warning\"") == 3,
          L"a refused hold logs held-release-failed once across its retries, and a release refused at shutdown or at "
          L"the window's close logs held-release-abandoned once each",
          success);
}

void TestServiceLifetime(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] device lane overrun retains its service and prevents replacement\n";
    {
        std::error_code error;
        const std::filesystem::path root = std::filesystem::temp_directory_path() /
                                           (L"RedXe.LaneOverrunTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
        const std::filesystem::path deferredRoot = root / L"deferred";
        const std::filesystem::path shutdownRoot = root / L"shutdown";
        std::filesystem::create_directories(deferredRoot, error);
        std::filesystem::create_directories(shutdownRoot, error);
        const auto cleanup = wil::scope_exit([&]() noexcept
        {
            std::error_code removeError;
            std::filesystem::remove_all(root, removeError);
        });
        Check(! error && PluginHostTestAccess::Run(deferredRoot),
              L"a timed-out lane owns its service until return, defers a re-added service with ERROR_BUSY, and posts "
              L"its return so the next apply reaps it",
              success);
        const std::string deferredLog = ReadTodayLog(deferredRoot);
        Check(CountText(deferredLog, "\"event\":\"device-lane-drain-timeout\"") == 1 && CountText(deferredLog, "\"event\":\"service-start-deferred\"") == 1,
              L"the overrun and the deferred start of the re-added service are each logged once",
              success);
        Check(! error && PluginHostTestAccess::RunShutdownFlush(shutdownRoot),
              L"shutdown with a stuck lane writes the queued log lines out before it returns",
              success);
    }
    std::wcout << L"[ RUN      ] service lifetime: start, device lane, host state, settings apply, stop\n";
    PluginHost& host = PluginHost::Instance();
    host.SetDeviceAccessEnabled(false);
    Check(! host.DeviceAccessEnabled() && host.StartedServiceCount() == 0 && host.RunningDeviceWorkerCount() == 0,
          L"the automated host starts with device access disabled and no service",
          success);

    constexpr std::string_view withService = R"json({"version":{"major":5,"minor":1},
      "services":{"Keypad":{"plugin":"builtin.logicon","brightness":35,"keys":[{"slot":0,"action":"page.next"}]}},
      "pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]}]})json";
    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(withService, settings);
    Check(SUCCEEDED(result) && settings.serviceCount == 1, L"a document with the Logicon service parses", success);
    if (FAILED(result))
    {
        return;
    }
    const DWORD threadsBefore = CountProcessThreads();
    result                    = host.StartServices(settings);
    Check(SUCCEEDED(result) && host.StartedServiceCount() == 1 && host.ServiceFor("builtin.logicon") != nullptr &&
              host.ServiceFor("builtin.launcher") == nullptr,
          L"StartServices creates and starts the configured service",
          success);
    Check(host.RunningDeviceWorkerCount() == 1 && CountProcessThreads() >= threadsBefore + 1,
          L"a started service with a device worker owns exactly one lane thread",
          success);
    Check(SUCCEEDED(host.StartServices(settings)) && host.StartedServiceCount() == 1 && host.RunningDeviceWorkerCount() == 1,
          L"StartServices is idempotent",
          success);

    const HMODULE module   = GetModuleHandleW(L"Logicon.dll");
    const auto diagnostics = module ? ResolveFunction<RedXeLogiconGetTestDiagnosticsFn>(module, kRedXeLogiconGetTestDiagnosticsExport) : nullptr;
    RedXeLogiconTestDiagnostics report{};
    report.sizeBytes = sizeof(report);
    bool laneRunning = false;
    for (int attempt = 0; attempt < 100 && diagnostics; ++attempt)
    {
        if (SUCCEEDED(diagnostics(&report)) && report.laneRunning == 1)
        {
            laneRunning = true;
            break;
        }
        Sleep(20);
    }
    Check(diagnostics != nullptr && laneRunning && report.deviceAccess == 0 && report.connected == 0 && report.brightness == 35,
          L"the lane runs without device access, opens nothing, and carries the configured settings",
          success);

    RedXeHostState state{};
    state.sizeBytes = sizeof(state);
    state.pageIndex = 2;
    state.pageCount = 5;
    state.pageId    = "system";
    state.pageName  = L"System";
    state.flags     = RedXeHostStateVisible;
    host.PublishHostState(state);
    bool statePublished = false;
    for (int attempt = 0; attempt < 100 && diagnostics; ++attempt)
    {
        if (SUCCEEDED(diagnostics(&report)) && report.hostPageIndex == 2 && report.hostPageCount == 5)
        {
            statePublished = true;
            break;
        }
        Sleep(20);
    }
    Check(statePublished, L"PublishHostState reaches the started service", success);

    // A reload with the same effective object re-applies nothing; a changed object re-applies.
    Check(SUCCEEDED(host.ApplyServiceSettings(settings)) && host.StartedServiceCount() == 1,
          L"ApplyServiceSettings with an unchanged object keeps the service running",
          success);
    constexpr std::string_view changed = R"json({"version":{"major":5,"minor":1},
      "services":{"Keypad":{"plugin":"builtin.logicon","brightness":80}},
      "pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]}]})json";
    AppSettings changedSettings{};
    result = ParseAppSettingsJson(changed, changedSettings);
    Check(SUCCEEDED(result) && SUCCEEDED(host.ApplyServiceSettings(changedSettings)), L"ApplyServiceSettings with a changed object succeeds", success);
    bool reapplied = false;
    for (int attempt = 0; attempt < 100 && diagnostics; ++attempt)
    {
        if (SUCCEEDED(diagnostics(&report)) && report.brightness == 80)
        {
            reapplied = true;
            break;
        }
        Sleep(20);
    }
    Check(reapplied, L"the changed settings object reached the lane", success);

    // Removing the service from the document stops and releases it; the lane drains inside its budget.
    constexpr std::string_view without = R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]}]})json";
    AppSettings withoutSettings{};
    result                      = ParseAppSettingsJson(without, withoutSettings);
    const ULONGLONG stopStarted = GetTickCount64();
    Check(SUCCEEDED(result) && SUCCEEDED(host.ApplyServiceSettings(withoutSettings)) && host.StartedServiceCount() == 0 &&
              host.RunningDeviceWorkerCount() == 0 && host.ServiceFor("builtin.logicon") == nullptr && GetTickCount64() - stopStarted < 2'000,
          L"a reload without the service stops it and joins its lane within budget",
          success);
    Check(diagnostics && diagnostics(&report) == HRESULT_FROM_WIN32(ERROR_NOT_READY), L"the stopped service object is released", success);

    // Start again and stop through StopServices, the shutdown path.
    Check(SUCCEEDED(host.StartServices(settings)) && host.StartedServiceCount() == 1, L"the service restarts", success);
    host.StopServices();
    Check(host.StartedServiceCount() == 0 && host.RunningDeviceWorkerCount() == 0, L"StopServices stops every service and joins every lane", success);
    host.StopServices();
    Check(host.StartedServiceCount() == 0, L"StopServices is idempotent", success);
}

// A retired services entry (the Zoom one, empty as earlier templates wrote it, with its v1.0.102 members, or with a
// retired member set to null) is recorded by the settings store at the startup load and at a live load, and an
// unchanged notification loads nothing. Its one Warning per load (Core_Settings.md "Services") comes from the report
// both of Application's load paths make, PluginHost::LogRetiredServiceSettings: one service-retired-settings-ignored
// from builtin.zoom, without an HRESULT, per entry of the document it is given, and none for a document without one.
// Starting the services and applying them again, as Application does with every load and on a returning device lane,
// never logs it. Application's own startup order (the load, the log, the report) runs for real in test.ps1's
// --screenshot step, whose file carries such an entry.
void TestRetiredServiceWarnings(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] retired services entry: recorded per load, one warning per report\n";
    constexpr std::string_view emptyEntry = R"json({"version":{"major":5,"minor":2},"services":{"Meet":{"plugin":"builtin.zoom"}},"pages":[{}]})json";
    constexpr std::string_view retiredMembers =
        R"json({"version":{"major":5,"minor":2},"services":{"Zoom":{"plugin":"builtin.zoom","clientId":"sHVWQENoR4qrpuBPgsFsPw","redirectPort":48123,"autoConnect":false}},"pages":[{}]})json";
    constexpr std::string_view retiredNull =
        R"json({"version":{"major":5,"minor":2},"services":{"Zoom":{"plugin":"builtin.zoom","clientId":null}},"pages":[{}]})json";
    constexpr std::string_view noEntry = R"json({"version":{"major":5,"minor":2},"pages":[{}]})json";
    constexpr std::string_view event   = "\"event\":\"service-retired-settings-ignored\"";
    constexpr std::string_view record  = "\"level\":\"warning\",\"plugin\":\"builtin.zoom\",\"event\":\"service-retired-settings-ignored\"";

    std::error_code error;
    const std::filesystem::path root = std::filesystem::temp_directory_path() /
                                       (L"RedXe.RetiredServiceTests." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()));
    const std::filesystem::path settingsPath = root / L"Settings" / L"retired.settings.json";
    const std::filesystem::path logRoot      = root / L"Logs";
    std::filesystem::create_directories(settingsPath.parent_path(), error);
    const auto cleanup = wil::scope_exit([&]() noexcept
    {
        std::error_code removeError;
        std::filesystem::remove_all(root, removeError);
    });
    PluginHost host;
    host.SetDeviceAccessEnabled(false);
    if (error || FAILED(host.SetLogDirectory(logRoot.c_str())))
    {
        Check(false, L"a temporary settings and log directory can be created", success);
        return;
    }
    const auto write = [&](std::string_view text) noexcept
    {
        std::ofstream stream(settingsPath, std::ios::binary | std::ios::trunc);
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        return static_cast<bool>(stream);
    };
    // Every warning so far, after checking that each one is a Warning from builtin.zoom with no HRESULT.
    const auto warnings = [&]() noexcept -> size_t
    {
        if (FAILED(host.FlushLog(10'000)))
            return SIZE_MAX;
        const std::string bytes = ReadTodayLog(logRoot);
        const std::string_view text{bytes};
        const size_t count = CountText(text, event);
        size_t exact       = 0;
        for (size_t offset = text.find(record); offset != std::string_view::npos; offset = text.find(record, offset + record.size()))
        {
            const size_t end = text.find('\n', offset);
            if (end != std::string_view::npos && text.substr(offset, end - offset).find("\"hr\"") == std::string_view::npos)
                ++exact;
        }
        return exact == count ? count : SIZE_MAX;
    };
    // A live load of `text`: the store's candidate, applied (marked) so the next change loads again.
    const auto liveLoad = [&](SettingsStore& store, std::string_view text) noexcept
    {
        std::unique_ptr<AppSettings> candidate;
        SettingsFileStamp stamp{};
        SettingsReloadStatus status = SettingsReloadStatus::Unchanged;
        if (! write(text) || FAILED(store.TryLoadChanged(candidate, stamp, status)) || status != SettingsReloadStatus::Loaded)
        {
            candidate.reset();
        }
        if (candidate)
        {
            store.MarkApplied(stamp);
        }
        return candidate;
    };

    // Each shape is the startup document once and the next shape's live apply once.
    const std::string_view shapes[] = {emptyEntry, retiredMembers, retiredNull};
    const wchar_t* const names[]    = {L"an empty Zoom entry", L"a Zoom entry with retired members", L"a Zoom entry whose only retired member is null"};
    static_assert(std::size(shapes) == std::size(names));
    size_t expected = 0;
    for (size_t first = 0; first < std::size(shapes); ++first)
    {
        const size_t second = (first + 1) % std::size(shapes);
        SettingsStore store;
        std::unique_ptr<AppSettings> current;
        HRESULT result = write(shapes[first]) ? store.Initialize(false, settingsPath.wstring(), current) : E_FAIL;
        Check(SUCCEEDED(result) && current && ! store.UsedInitialFallback() && current->retiredServices.size() == 1 && current->serviceCount == 0,
              std::wstring(L"the startup load records ") + names[first] + L" as retired",
              success);
        if (FAILED(result) || ! current)
            return;
        Check(SUCCEEDED(host.StartServices(*current)) && SUCCEEDED(host.ApplyServiceSettings(*current)) && host.StartedServiceCount() == 0 &&
                  warnings() == expected,
              L"starting the services and applying them again start nothing for the entry and log nothing",
              success);
        host.LogRetiredServiceSettings(*current);
        expected += 1;
        Check(warnings() == expected, std::wstring(L"the report on the load of ") + names[first] + L" logs one warning", success);

        std::unique_ptr<AppSettings> unchanged;
        SettingsFileStamp stamp{};
        SettingsReloadStatus status = SettingsReloadStatus::Loaded;
        result                      = store.TryLoadChanged(unchanged, stamp, status);
        Check(SUCCEEDED(result) && status == SettingsReloadStatus::Unchanged && ! unchanged && warnings() == expected,
              L"an unchanged notification loads nothing to report",
              success);

        std::unique_ptr<AppSettings> loaded = liveLoad(store, shapes[second]);
        Check(loaded && loaded->retiredServices.size() == 1 && loaded->serviceCount == 0 && SUCCEEDED(host.ApplyServiceSettings(*loaded)) &&
                  warnings() == expected,
              std::wstring(L"a live load records ") + names[second] + L" as retired, and its service apply logs nothing",
              success);
        host.LogRetiredServiceSettings(*loaded);
        expected += 1;
        Check(warnings() == expected, std::wstring(L"the report on the live load of ") + names[second] + L" logs one warning", success);
        loaded = liveLoad(store, noEntry);
        if (loaded)
        {
            host.LogRetiredServiceSettings(*loaded);
        }
        Check(loaded && loaded->retiredServices.empty() && warnings() == expected,
              L"a document without the entry records none and its report logs nothing",
              success);
    }
}

void TestLauncherPluginConstructs(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] launcher plugin DLL constructs\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"widgets":[)json"
                                              R"json({"plugin":"builtin.launcher","shortcuts":[]}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 1 && ! plugins.IsPlaceholderAt(0) && plugins.GpuWidgetAt(0) != nullptr &&
              plugins.InteractiveWidgetAt(0) != nullptr,
          L"Launcher.dll maps and constructs a GPU interactive widget",
          success);
    if (FAILED(result) || plugins.WidgetCount() == 0)
    {
        return;
    }
    uint32_t written = 1;
    std::array<char, 8> buffer{};
    IRedXeWidget* widget = plugins.WidgetAt(0);
    Check(widget && widget->CollectPersistentSettings(buffer.data(), static_cast<uint32_t>(buffer.size()), &written) == S_FALSE && written == 0,
          L"an empty launcher has nothing to save",
          success);
    const HMODULE module                              = GetModuleHandleW(L"Launcher.dll");
    const LauncherGetTestDiagnosticsFn getDiagnostics = ResolveFunction<LauncherGetTestDiagnosticsFn>(module, kLauncherGetTestDiagnosticsExport);
    Check(getDiagnostics != nullptr, L"launcher diagnostics export resolves", success);
    if (widget && getDiagnostics)
    {
        Check(SUCCEEDED(widget->SetVisible(TRUE)), L"empty launcher SetVisible succeeds", success);
        LauncherTestDiagnostics diagnostics{sizeof(LauncherTestDiagnostics)};
        Check(SUCCEEDED(getDiagnostics(&diagnostics)) && diagnostics.usingTaskbarPins == 0 && diagnostics.authoredCount == 0,
              L"automated empty launcher does not read the live taskbar",
              success);
    }
}

void TestPublishedArraySchema(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] plugin published array schema subset\n";
    constexpr std::string_view launcherSchema =
        R"json({"type":"object","additionalProperties":false,"properties":{"shortcuts":{"type":"array","minItems":0,"maxItems":32,"items":{"type":"object","additionalProperties":false,"properties":{"target":{"type":"string"}},"required":["target"]}}}})json";
    constexpr std::string_view launcherDefaults = R"json({"shortcuts":[]})json";
    constexpr std::string_view objectSchema     = R"json({"type":"object","additionalProperties":false,"properties":{}})json";
    constexpr std::string_view objectDefaults   = R"json({})json";
    constexpr std::string_view nestedSchema =
        R"json({"type":"object","additionalProperties":false,"properties":{"rows":{"type":"array","minItems":0,"maxItems":1,"items":{"type":"array","minItems":0,"maxItems":1,"items":{"type":"string"}}}}})json";
    Check(SUCCEEDED(PluginManager::ValidatePluginPublishedSchema(launcherSchema, launcherDefaults)), L"a bounded array of closed objects is accepted", success);
    Check(SUCCEEDED(PluginManager::ValidatePluginPublishedSchema(objectSchema, objectDefaults)), L"a Matrix-style closed object schema remains valid", success);
    Check(FAILED(PluginManager::ValidatePluginPublishedSchema(nestedSchema, R"json({"rows":[]})json")), L"nested arrays are rejected", success);
    constexpr std::string_view boundedText = R"({"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":2}}})";
    Check(SUCCEEDED(PluginManager::ValidatePluginPublishedSchema(boundedText, R"({"name":"\u00e9\ud83d\ude00"})")),
          L"published text bounds count Unicode scalars rather than UTF-8 bytes or UTF-16 units",
          success);
    Check(FAILED(PluginManager::ValidatePluginPublishedSchema(boundedText, R"({"name":"abc"})")) &&
              FAILED(PluginManager::ValidatePluginPublishedSchema(boundedText, R"({"name":""})")),
          L"both published string length bounds are enforced",
          success);
    constexpr std::string_view machineId = R"({"type":"object","properties":{"id":{"type":"string","pattern":"^[A-Za-z0-9_-]+$"}}})";
    Check(SUCCEEDED(PluginManager::ValidatePluginPublishedSchema(machineId, R"({"id":"office_2-main"})")) &&
              FAILED(PluginManager::ValidatePluginPublishedSchema(machineId, R"({"id":"office.2"})")),
          L"published machine identifiers use the fixed ASCII pattern",
          success);
    constexpr std::string_view unsupportedEmpty =
        R"({"type":"object","properties":{"rows":{"type":"array","items":{"type":"object","properties":{"id":{"type":"string","pattern":".*"}}}}}})";
    Check(FAILED(PluginManager::ValidatePluginPublishedSchema(unsupportedEmpty, R"({"rows":[]})")),
          L"unsupported string constraints are rejected even when a defaults array is empty",
          success);
}

// A widget that authors no settings gets exactly the defaults its DLL publishes. The host merges its own copy
// (RedXe/SettingsV4.cpp, or a shared plugin settings header such as StudioClockSettings.h), so a default changed on one
// side only fails here. Runs last: it maps every catalogued widget DLL into the process.
void TestHostDefaultsMatchPublishedDefaults(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] host-merged widget defaults match each DLL's published defaults\n";
    using unique_doc = wil::unique_any<yyjson_doc*, decltype(&yyjson_doc_free), yyjson_doc_free>;
    for (const RedXeBundledWidgetSpec& widget : kRedXeBundledWidgets)
    {
        std::array<char, 160> json{};
        const int written = sprintf_s(json.data(), json.size(), R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"%s"}]}]})json", widget.pluginId);
        AppSettings settings{};
        HRESULT result = written > 0 ? ParseAppSettingsJson(std::string_view(json.data(), static_cast<size_t>(written)), settings) : E_FAIL;
        PluginHost::ModuleView module{};
        if (SUCCEEDED(result))
        {
            result = PluginHost::Instance().GetPluginModule(widget.pluginId, RedXePluginCapabilityWidgetProvider, &module);
        }
        const RedXePluginSettingsContract* contract = nullptr;
        if (SUCCEEDED(result))
        {
            result = module.getSettingsContract ? module.getSettingsContract(widget.pluginId, &contract) : E_POINTER;
        }
        bool matches = false;
        if (SUCCEEDED(result) && contract)
        {
            const JsonObjectSettings& merged = settings.dashboard.pages[0].widgets[0].privateConfiguration;
            unique_doc host{yyjson_read(merged.Data(), merged.Bytes(), YYJSON_READ_NOFLAG)};
            unique_doc published{yyjson_read(contract->defaultsJsonUtf8, contract->defaultsBytes, YYJSON_READ_NOFLAG)};
            matches = host && published && yyjson_equals(yyjson_doc_get_root(host.get()), yyjson_doc_get_root(published.get()));
        }
        std::array<wchar_t, 160> message{};
        (void)swprintf_s(message.data(), message.size(), L"%hs: the host merges the defaults the DLL publishes", widget.pluginId);
        Check(matches, message.data(), success);
    }
}

void TestPageEdgeAffordancePolicy(bool& success) noexcept
{
    constexpr std::array geometryMessages{
        WM_NCCREATE, WM_CREATE, WM_NCDESTROY, WM_MOVE, WM_SIZE, WM_WINDOWPOSCHANGED, WM_DPICHANGED, WM_DISPLAYCHANGE, WM_SETTINGCHANGE, WM_STYLECHANGED};
    for (const auto rawMessage : geometryMessages)
    {
        const UINT message = static_cast<UINT>(rawMessage);
        Check(PageEdgeGeometryMayChange(message), L"Window/display geometry notifications invalidate edge cache.", success);
    }
    constexpr std::array stableMessages{WM_PAINT, WM_TIMER, WM_MOUSEMOVE, WM_KEYDOWN, WM_LBUTTONUP, WM_GETOBJECT};
    for (const auto rawMessage : stableMessages)
    {
        const UINT message = static_cast<UINT>(rawMessage);
        Check(! PageEdgeGeometryMayChange(message), L"Ordinary frame/input messages preserve the edge cache.", success);
    }
    // A live multi-page dashboard in the middle of the document offers both directions.
    PageEdgeState middle{};
    middle.rendererReady     = true;
    middle.windowVisible     = true;
    middle.displayPoweredOn  = true;
    middle.rendererSuspended = false;
    middle.rendererOccluded  = false;
    middle.wrapPages         = false;
    middle.pageCount         = 3;
    middle.atFirstPage       = false;
    middle.atLastPage        = false;
    Check(ShouldShowEdgeAffordance(middle, kPageEdgeDirectionPrevious) && ShouldShowEdgeAffordance(middle, kPageEdgeDirectionNext),
          L"A middle page offers both edge affordances.",
          success);

    // Non-wrapping ends drop the band for the blocked direction only.
    PageEdgeState first = middle;
    first.atFirstPage   = true;
    Check(! ShouldShowEdgeAffordance(first, kPageEdgeDirectionPrevious) && ShouldShowEdgeAffordance(first, kPageEdgeDirectionNext),
          L"The first page drops only the previous-page band.",
          success);

    PageEdgeState last = middle;
    last.atLastPage    = true;
    Check(ShouldShowEdgeAffordance(last, kPageEdgeDirectionPrevious) && ! ShouldShowEdgeAffordance(last, kPageEdgeDirectionNext),
          L"The last page drops only the next-page band.",
          success);

    // Wrapping keeps both ends navigable.
    PageEdgeState wrapped = middle;
    wrapped.wrapPages     = true;
    wrapped.atFirstPage   = true;
    wrapped.atLastPage    = false;
    Check(ShouldShowEdgeAffordance(wrapped, kPageEdgeDirectionPrevious) && ShouldShowEdgeAffordance(wrapped, kPageEdgeDirectionNext),
          L"Wrapping keeps both edge affordances at a document end.",
          success);

    // A single-page document has nothing to navigate to.
    PageEdgeState single = middle;
    single.pageCount     = 1;
    single.atFirstPage   = true;
    single.atLastPage    = true;
    Check(! ShouldShowEdgeAffordance(single, kPageEdgeDirectionPrevious) && ! ShouldShowEdgeAffordance(single, kPageEdgeDirectionNext),
          L"A single-page document offers no edge affordance.",
          success);

    // Every suppressed host state removes both bands.
    const auto suppressed = [&](PageEdgeState state, const wchar_t* label) noexcept
    { Check(! ShouldShowEdgeAffordance(state, kPageEdgeDirectionPrevious) && ! ShouldShowEdgeAffordance(state, kPageEdgeDirectionNext), label, success); };
    PageEdgeState blocked = middle;
    blocked.rendererReady = false;
    suppressed(blocked, L"A dashboard without a renderer offers no edge affordance.");
    blocked               = middle;
    blocked.windowVisible = false;
    suppressed(blocked, L"A hidden window offers no edge affordance.");
    blocked                  = middle;
    blocked.displayPoweredOn = false;
    suppressed(blocked, L"A powered-off display offers no edge affordance.");
    blocked                   = middle;
    blocked.rendererSuspended = true;
    suppressed(blocked, L"A suspended renderer offers no edge affordance.");
    blocked                  = middle;
    blocked.rendererOccluded = true;
    suppressed(blocked, L"An occluded renderer offers no edge affordance.");
    blocked              = middle;
    blocked.widgetRaised = true;
    suppressed(blocked, L"A raised widget offers no edge affordance.");
    blocked                         = middle;
    blocked.pointerNavigationActive = true;
    suppressed(blocked, L"An active pointer pan offers no edge affordance.");
    blocked              = middle;
    blocked.settleActive = true;
    suppressed(blocked, L"An active settle offers no edge affordance.");
    blocked                  = middle;
    blocked.transitionStaged = true;
    suppressed(blocked, L"A staged neighbor offers no edge affordance.");

    Check(! ShouldShowEdgeAffordance(middle, 0) && ! ShouldShowEdgeAffordance(middle, 2),
          L"Only the two page-navigation directions select an edge affordance.",
          success);
}

void TestPageEdgeAffordanceGeometry(bool& success) noexcept
{
    constexpr UINT clientWidth  = 2560;
    constexpr UINT clientHeight = 720;

    const RECT left  = PageEdgeBandRect(kPageEdgeDirectionPrevious, clientWidth, clientHeight, 96);
    const RECT right = PageEdgeBandRect(kPageEdgeDirectionNext, clientWidth, clientHeight, 96);
    Check(left.left == 0 && left.top == 0 && left.right == kPageEdgeBandWidthDips && left.bottom == 720,
          L"The previous-page band hugs the left edge at full client height.",
          success);
    Check(right.right == static_cast<LONG>(clientWidth) && right.top == 0 && right.bottom == 720 &&
              right.left == static_cast<LONG>(clientWidth) - kPageEdgeBandWidthDips,
          L"The next-page band hugs the right edge at full client height.",
          success);
    Check(left.right < right.left, L"The two bands never meet on a wide client.", success);

    // The band scales with DPI.
    const RECT scaled = PageEdgeBandRect(kPageEdgeDirectionPrevious, clientWidth, clientHeight, 192);
    Check(scaled.right == kPageEdgeBandWidthDips * 2, L"Band width scales with the destination-monitor DPI.", success);

    // A narrow client keeps a usable centre instead of letting the bands meet.
    const RECT narrowLeft  = PageEdgeBandRect(kPageEdgeDirectionPrevious, 90, 200, 96);
    const RECT narrowRight = PageEdgeBandRect(kPageEdgeDirectionNext, 90, 200, 96);
    Check(narrowLeft.right == 30 && narrowRight.left == 60 && narrowLeft.right < narrowRight.left,
          L"A narrow client clamps each band to a third of the client width.",
          success);

    // Degenerate inputs produce an empty band rather than a bad rectangle.
    const RECT empty = PageEdgeBandRect(kPageEdgeDirectionNext, 0, 0, 96);
    Check(empty.right == empty.left && empty.bottom == empty.top, L"A zero client produces no band.", success);
    const RECT invalid = PageEdgeBandRect(0, clientWidth, clientHeight, 96);
    Check(invalid.right == invalid.left, L"An invalid direction produces no band.", success);

    // Hit testing is inclusive at the near edge and exclusive at the far edge.
    Check(PageEdgeBandContains(left, POINT{0, 0}) && PageEdgeBandContains(left, POINT{left.right - 1, 719}) &&
              ! PageEdgeBandContains(left, POINT{left.right, 10}) && ! PageEdgeBandContains(left, POINT{5, 720}),
          L"Band hit testing is inclusive at the near edge and exclusive at the far edge.",
          success);

    PageEdgeState live{};
    live.rendererReady     = true;
    live.windowVisible     = true;
    live.displayPoweredOn  = true;
    live.rendererSuspended = false;
    live.pageCount         = 3;
    live.atFirstPage       = false;
    live.atLastPage        = false;
    Check(PageEdgeClickNavigates(live, kPageEdgeDirectionPrevious, left, POINT{0, 10}) &&
              ! PageEdgeClickNavigates(live, kPageEdgeDirectionPrevious, left, POINT{left.right, 10}),
          L"A parent edge click navigates only when the zone is live and the point is inside the band.",
          success);
    live.widgetRaised = true;
    Check(! PageEdgeClickNavigates(live, kPageEdgeDirectionPrevious, left, POINT{0, 10}),
          L"A parent edge click does not navigate while a widget is raised.",
          success);

    // The chevron is a Segoe Fluent Icons glyph, with a Unicode stand-in when no icon font is installed.
    Check(PageEdgeChevronGlyph(kPageEdgeDirectionPrevious, FluentIcons::IconFont::Fluent) == FluentIcons::kChevronLeft &&
              PageEdgeChevronGlyph(kPageEdgeDirectionNext, FluentIcons::IconFont::Fluent) == FluentIcons::kChevronRight,
          L"The chevron uses the Fluent chevron glyph for each travel direction.",
          success);
    Check(PageEdgeChevronGlyph(kPageEdgeDirectionPrevious, FluentIcons::IconFont::Legacy) == FluentIcons::kChevronLeft &&
              PageEdgeChevronGlyph(kPageEdgeDirectionNext, FluentIcons::IconFont::Legacy) == FluentIcons::kChevronRight,
          L"Segoe MDL2 Assets shares the Fluent chevron code points.",
          success);
    Check(PageEdgeChevronGlyph(kPageEdgeDirectionPrevious, FluentIcons::IconFont::TextFallback) == FluentIcons::kFallbackChevronLeft &&
              PageEdgeChevronGlyph(kPageEdgeDirectionNext, FluentIcons::IconFont::TextFallback) == FluentIcons::kFallbackChevronRight,
          L"Without an icon font the chevron falls back to a standard Unicode glyph.",
          success);
    Check(PageEdgeChevronGlyph(0, FluentIcons::IconFont::Fluent) == L'\0', L"An invalid direction produces no chevron glyph.", success);

    // The glyph cell is centred in its band and never escapes it.
    const RECT cell = PageEdgeChevronCell(right, 96);
    Check(cell.left >= right.left && cell.right <= right.right && cell.top >= right.top && cell.bottom <= right.bottom,
          L"The chevron cell stays inside its band.",
          success);
    Check((cell.left + cell.right) / 2 == (right.left + right.right) / 2 && (cell.top + cell.bottom) / 2 == (right.top + right.bottom) / 2,
          L"The chevron cell is centred in its band.",
          success);
    Check(PageEdgeChevronPixelHeight(192) == PageEdgeChevronPixelHeight(96) * 2, L"The chevron scales with the destination-monitor DPI.", success);
    const RECT degenerateCell = PageEdgeChevronCell(RECT{}, 96);
    Check(degenerateCell.right == degenerateCell.left, L"An empty band produces no chevron cell.", success);

    // Multi-display reach. One work area covering the whole client leaves it unchanged.
    const RECT wholeClientRect{0, 0, static_cast<LONG>(clientWidth), static_cast<LONG>(clientHeight)};
    const std::array oneBigDisplay{RECT{-100, -100, 4000, 2000}};
    const RECT unclipped = PageEdgeReachableClient(wholeClientRect, oneBigDisplay.data(), oneBigDisplay.size());
    Check(EqualRect(&unclipped, &wholeClientRect), L"A client inside one work area is entirely reachable.", success);

    // A single display narrower than the client clips it, which is the case that hid the band off-screen.
    const std::array oneSmallDisplay{RECT{0, 0, 1280, 1000}};
    const RECT clippedReach = PageEdgeReachableClient(wholeClientRect, oneSmallDisplay.data(), oneSmallDisplay.size());
    Check(clippedReach.right == 1280 && clippedReach.left == 0, L"A client wider than its single display is reachable only to the display edge.", success);

    // Two side-by-side displays: a window straddling them is reachable across both, not clamped to one.
    const std::array twoDisplays{RECT{-1280, 0, 0, 1000}, RECT{0, 0, 1280, 1000}};
    const RECT straddling{-600, 0, 1000, static_cast<LONG>(clientHeight)};
    const RECT straddleReach = PageEdgeReachableClient(straddling, twoDisplays.data(), twoDisplays.size());
    Check(straddleReach.left == -600 && straddleReach.right == 1000, L"A window straddling two displays stays reachable across both.", success);
    const RECT straddleLeft  = PageEdgeBandRectIn(straddleReach, kPageEdgeDirectionPrevious, 96);
    const RECT straddleRight = PageEdgeBandRectIn(straddleReach, kPageEdgeDirectionNext, 96);
    Check(straddleLeft.left == -600 && straddleRight.right == 1000, L"Straddling bands sit at the outer edges, not at the monitor seam.", success);

    // Degenerate inputs fall back to the client rather than removing every band.
    const RECT noAreas = PageEdgeReachableClient(wholeClientRect, nullptr, 0);
    Check(EqualRect(&noAreas, &wholeClientRect), L"Absent display information leaves the whole client reachable.", success);
    const std::array offscreenDisplay{RECT{10000, 10000, 12000, 12000}};
    const RECT disjoint = PageEdgeReachableClient(wholeClientRect, offscreenDisplay.data(), offscreenDisplay.size());
    Check(EqualRect(&disjoint, &wholeClientRect), L"A client disjoint from every work area keeps its bands rather than losing them.", success);

    // A work area inset by a taskbar still yields a full-client-height band. Horizontal clipping stays so a window
    // wider than its monitor keeps a reachable edge.
    const std::array taskbarInset{RECT{0, 40, 1280, 680}};
    const RECT tallReach = PageEdgeReachableClient(wholeClientRect, taskbarInset.data(), taskbarInset.size());
    Check(tallReach.top == 0 && tallReach.bottom == static_cast<LONG>(clientHeight) && tallReach.right == 1280,
          L"A work-area taskbar does not shorten the band; width still clips to the display.",
          success);
    const RECT tallRight = PageEdgeBandRectIn(tallReach, kPageEdgeDirectionNext, 96);
    Check(tallRight.top == 0 && tallRight.bottom == static_cast<LONG>(clientHeight),
          L"The next-page band runs from the top of the client to the bottom.",
          success);

    // Bands follow the reachable client area, so a window larger than its monitor still offers a band the pointer
    // can hit. A client that fits entirely on screen is unchanged.
    const RECT wholeClient{0, 0, static_cast<LONG>(clientWidth), static_cast<LONG>(clientHeight)};
    const RECT wholeLeft  = PageEdgeBandRectIn(wholeClient, kPageEdgeDirectionPrevious, 96);
    const RECT wholeRight = PageEdgeBandRectIn(wholeClient, kPageEdgeDirectionNext, 96);
    Check(EqualRect(&left, &wholeLeft) && EqualRect(&right, &wholeRight), L"A fully reachable client places bands exactly at the client edges.", success);

    // Half the client hangs off the right of the display.
    const RECT clipped{0, 0, 1280, static_cast<LONG>(clientHeight)};
    const RECT clippedRight = PageEdgeBandRectIn(clipped, kPageEdgeDirectionNext, 96);
    const RECT clippedLeft  = PageEdgeBandRectIn(clipped, kPageEdgeDirectionPrevious, 96);
    Check(clippedRight.right == 1280 && clippedRight.left == 1280 - kPageEdgeBandWidthDips && clippedRight.top == 0 &&
              clippedRight.bottom == static_cast<LONG>(clientHeight),
          L"An off-screen client edge moves the next-page band to the reachable edge.",
          success);
    Check(clippedLeft.left == 0 && clippedLeft.right == kPageEdgeBandWidthDips, L"Clipping one side leaves the opposite band where it was.", success);

    // A reachable area offset from the client origin, as when the window hangs off the left of the display.
    const RECT offset{600, 40, 1880, 700};
    const RECT offsetLeft  = PageEdgeBandRectIn(offset, kPageEdgeDirectionPrevious, 96);
    const RECT offsetRight = PageEdgeBandRectIn(offset, kPageEdgeDirectionNext, 96);
    Check(offsetLeft.left == 600 && offsetLeft.right == 600 + kPageEdgeBandWidthDips && offsetLeft.top == 40 && offsetLeft.bottom == 700,
          L"A reachable area offset from the client origin places the previous-page band at its left edge.",
          success);
    Check(offsetRight.right == 1880 && offsetRight.left == 1880 - kPageEdgeBandWidthDips,
          L"A reachable area offset from the client origin places the next-page band at its right edge.",
          success);
    const RECT emptyReachable = PageEdgeBandRectIn(RECT{}, kPageEdgeDirectionNext, 96);
    Check(emptyReachable.right == emptyReachable.left, L"An empty reachable area produces no band.", success);

    // A click settles to the same offset a committed swipe in that direction reaches.
    Check(PageEdgeSettleTarget(kPageEdgeDirectionNext, 2560) == -2560 && PageEdgeSettleTarget(kPageEdgeDirectionPrevious, 2560) == 2560,
          L"An edge click settles to the committed-swipe offset for its direction.",
          success);
    Check(PageSwipeDirection(PageEdgeSettleTarget(kPageEdgeDirectionNext, 2560)) == kPageEdgeDirectionNext &&
              PageSwipeDirection(PageEdgeSettleTarget(kPageEdgeDirectionPrevious, 2560)) == kPageEdgeDirectionPrevious,
          L"Edge settle targets agree with the swipe direction convention.",
          success);
    Check(PageEdgeSettleTarget(kPageEdgeDirectionNext, 0) == 0 && PageEdgeSettleTarget(0, 2560) == 0, L"A degenerate edge settle target is zero.", success);

    // A click starts from rest, so the settle uses the clamped upper bound of the shared duration policy.
    Check(PageSettleDurationMilliseconds(PageEdgeSettleTarget(kPageEdgeDirectionNext, 2560), 0.0f) == 280,
          L"An edge click settles with the shared ease-out at its clamped upper bound.",
          success);
}

void TestWheelNavigationPolicy(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] mouse wheel sequence policy\n";

    // Detents: fractions sum to whole notches per axis, a reversal drops the remainder, junk completes nothing.
    RedXeWheelDetent detent{};
    Check(detent.Accumulate(120.0f) == 1 && detent.remainder == 0.0f, L"one classic notch is one detent", success);
    Check(detent.Accumulate(-300.0f) == -2 && detent.remainder == -60.0f, L"a fast spin reports every whole detent and keeps the fraction", success);
    Check(detent.Accumulate(40.0f) == 0 && detent.remainder == 40.0f, L"a direction reversal discards the opposite remainder", success);
    Check(detent.Accumulate(40.0f) == 0 && detent.Accumulate(40.0f) == 1 && detent.remainder == 0.0f,
          L"precision-wheel fractions step once per whole detent",
          success);
    Check(detent.Accumulate(0.0f) == 0 && detent.Accumulate(std::numeric_limits<float>::quiet_NaN()) == 0 && detent.remainder == 0.0f,
          L"zero and non-finite samples complete nothing",
          success);

    // Direction mapping: wheel down and tilt right both advance, like swipe-left.
    Check(WheelNavigationUnits(WheelAxis::Vertical, -120.0f) > 0.0f && WheelNavigationUnits(WheelAxis::Vertical, 120.0f) < 0.0f &&
              WheelNavigationUnits(WheelAxis::Horizontal, 120.0f) > 0.0f && WheelNavigationUnits(WheelAxis::Horizontal, -120.0f) < 0.0f,
          L"wheel down and tilt right travel toward the next page",
          success);

    // A sequence whose first sample the widget consumed stays with that widget until the user pauses, even when the
    // widget later declines (a paged widget at its bound).
    WheelNavigator wheel{};
    Check(wheel.Begin(1000) == WheelOwner::None, L"the first sample of a sequence has no owner", success);
    wheel.Latch(3, true);
    Check(wheel.owner == WheelOwner::Widget && wheel.widgetIndex == 3, L"a consumed first sample latches the widget", success);
    Check(wheel.Begin(1200) == WheelOwner::Widget, L"a sample inside the gap stays with the latched widget", success);
    wheel.Latch(5, false);
    Check(wheel.owner == WheelOwner::Widget && wheel.widgetIndex == 3, L"a later declined sample does not hand a widget-owned sequence to the host", success);
    Check(wheel.Begin(1200 + kWheelSequenceGapMilliseconds) == WheelOwner::None, L"a pause of the gap length ends the sequence", success);

    // A declined first sample gives the sequence to the host; later samples are not offered to widgets.
    wheel.Latch(SIZE_MAX, false);
    Check(wheel.owner == WheelOwner::Host && wheel.widgetIndex == SIZE_MAX, L"a declined first sample latches the host", success);
    wheel.Latch(2, true);
    Check(wheel.owner == WheelOwner::Host, L"a host-owned sequence is not taken over by a widget", success);
    Check(wheel.Accumulate(WheelAxis::Vertical, -40.0f) == 0 && wheel.Accumulate(WheelAxis::Vertical, -40.0f) == 0,
          L"fractions below a detent navigate nowhere",
          success);
    Check(wheel.Accumulate(WheelAxis::Vertical, -40.0f) == kPageEdgeDirectionNext, L"a whole detent of wheel-down advances one page", success);
    Check(wheel.Accumulate(WheelAxis::Vertical, -240.0f) == kPageEdgeDirectionNext && wheel.detents[0].remainder == 0.0f && wheel.detents[1].remainder == 0.0f,
          L"a fast spin navigates once per sample and banks no surplus",
          success);
    Check(wheel.Accumulate(WheelAxis::Vertical, 120.0f) == kPageEdgeDirectionPrevious, L"wheel-up returns one page", success);
    Check(wheel.Accumulate(WheelAxis::Horizontal, 120.0f) == kPageEdgeDirectionNext &&
              wheel.Accumulate(WheelAxis::Horizontal, -120.0f) == kPageEdgeDirectionPrevious,
          L"tilt right advances and tilt left returns",
          success);
    Check(wheel.Accumulate(WheelAxis::Horizontal, 60.0f) == 0 && wheel.Accumulate(WheelAxis::Vertical, -60.0f) == 0, L"axes accumulate independently", success);
    wheel.ClearAccumulation();
    Check(wheel.Accumulate(WheelAxis::Horizontal, 60.0f) == 0 && wheel.Accumulate(WheelAxis::Vertical, -60.0f) == 0,
          L"a refusal drops partial travel on both axes",
          success);
    Check(wheel.Begin(1700 + kWheelSequenceGapMilliseconds - 1) == WheelOwner::Host, L"samples inside the gap keep the host owner", success);

    // Page promote releases only a widget latch; a host-owned spin keeps flipping pages.
    wheel.ReleaseWidget();
    Check(wheel.owner == WheelOwner::Host && wheel.inSequence, L"a promote keeps a host-owned sequence", success);
    wheel.Reset();
    wheel.Latch(1, true);
    Check(wheel.owner == WheelOwner::Widget, L"reset then latch starts a widget sequence", success);
    wheel.ReleaseWidget();
    Check(wheel.owner == WheelOwner::None && ! wheel.inSequence && wheel.widgetIndex == SIZE_MAX, L"a promote ends a widget-owned sequence", success);
}

void TestPageIndicatorGeometry(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] shared page control geometry\n";

    // Nominal metrics at 96 DPI, centred in a 400 px strip: five dots, 14 px apart, 3 / 4 px radii.
    const RedXePageIndicatorLayout centred = RedXePageIndicatorInStrip(0.0f, 100.0f, 400.0f, 20.0f, 96, 5, 2, RedXePageIndicatorAlign::Center);
    Check(centred.pageCount == 5 && centred.selected == 2 && centred.gap == 14.0f && centred.radius == 3.0f && centred.selectedRadius == 4.0f &&
              centred.centerY == 110.0f && centred.Width() == 64.0f && std::fabs(centred.firstCenterX - (200.0f - 32.0f + 4.0f)) < 0.01f &&
              std::fabs(centred.CenterX(4) - (200.0f + 32.0f - 4.0f)) < 0.01f,
          L"five dots centre in the strip with DxUi::PageIndicator metrics",
          success);

    // DPI scales every metric; right alignment ends the block at the strip's right edge.
    const RedXePageIndicatorLayout right = RedXePageIndicatorInStrip(10.0f, 0.0f, 300.0f, 18.0f, 192, 3, 7, RedXePageIndicatorAlign::Right);
    Check(right.gap == 28.0f && right.radius == 6.0f && right.selectedRadius == 8.0f && right.selected == 2 &&
              std::fabs(right.CenterX(2) + right.selectedRadius - 310.0f) < 0.01f && std::fabs(right.Left() - (310.0f - right.Width())) < 0.01f,
          L"metrics scale with DPI, a past-the-end selection clamps, and right alignment hugs the edge",
          success);

    // A strip too narrow for the nominal gap shrinks it so every dot stays inside, never below two selected radii.
    const RedXePageIndicatorLayout squeezed = RedXePageIndicatorInStrip(0.0f, 0.0f, 100.0f, 20.0f, 96, 12, 0, RedXePageIndicatorAlign::Center);
    Check(squeezed.pageCount == 12 && squeezed.gap < 14.0f && squeezed.gap >= 8.0f && squeezed.Left() >= -0.01f &&
              squeezed.CenterX(11) + squeezed.selectedRadius <= 100.01f,
          L"a narrow strip closes the gap so the block fits",
          success);
    const RedXePageIndicatorLayout crowded = RedXePageIndicatorInStrip(0.0f, 0.0f, 40.0f, 20.0f, 96, 32, 0, RedXePageIndicatorAlign::Center);
    Check(crowded.pageCount == 32 && crowded.gap == 8.0f, L"the gap never drops below two selected radii", success);

    // Nothing to draw: one page, too many pages, an empty strip.
    Check(RedXePageIndicatorInStrip(0.0f, 0.0f, 400.0f, 20.0f, 96, 1, 0, RedXePageIndicatorAlign::Center).pageCount == 0 &&
              RedXePageIndicatorInStrip(0.0f, 0.0f, 400.0f, 20.0f, 96, 33, 0, RedXePageIndicatorAlign::Center).pageCount == 0 &&
              RedXePageIndicatorInStrip(0.0f, 0.0f, 0.0f, 20.0f, 96, 3, 0, RedXePageIndicatorAlign::Center).pageCount == 0 &&
              RedXePageIndicatorWidthPixels(1, 96) == 0.0f && RedXePageIndicatorWidthPixels(5, 96) == 64.0f,
          L"a single page, more than 32 pages, or no strip draws no control",
          success);

    // Hit testing: the whole strip height is a target, the nearest dot within half a gap wins, outside misses.
    Check(RedXePageIndicatorHit(centred, centred.CenterX(3), 101.0f) == 3 && RedXePageIndicatorHit(centred, centred.CenterX(3) + 6.0f, 119.0f) == 3 &&
              RedXePageIndicatorHit(centred, centred.CenterX(3) + 8.0f, 110.0f) == 4 &&
              RedXePageIndicatorHit(centred, centred.CenterX(0) - 7.0f, 110.0f) == 0 &&
              RedXePageIndicatorHit(centred, centred.CenterX(0) - 9.0f, 110.0f) == UINT32_MAX &&
              RedXePageIndicatorHit(centred, centred.CenterX(2), 99.0f) == UINT32_MAX &&
              RedXePageIndicatorHit(centred, centred.CenterX(2), 121.0f) == UINT32_MAX &&
              RedXePageIndicatorHit(RedXePageIndicatorLayout{}, 0.0f, 0.0f) == UINT32_MAX,
          L"taps anywhere in the strip land on the nearest dot within half a gap",
          success);
}

void TestNonDivisibleGridEdges(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] non-divisible dashboard grid edges\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"columns":[{"weight":2,"widget":{"plugin":"builtin.rotating-triangle"}},{"widget":{"plugin":"builtin.rotating-triangle"}}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(1001, 333);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), 1001, 333, window.Dpi(), false);
    }
    Check(SUCCEEDED(result), L"adaptive uneven-ratio dashboard initializes", success);
    if (FAILED(result))
    {
        return;
    }

    const RECT left  = dashboard.PixelBoundsAt(0, 1001, 333);
    const RECT right = dashboard.PixelBoundsAt(1, 1001, 333);
    Check(left.left == 0 && left.right == right.left && right.right == 1001 && left.top == 0 && right.top == 0 && left.bottom == 333 && right.bottom == 333,
          L"landscape long-side regions share one exact physical edge without gaps or overlap",
          success);

    const RECT portraitFirst  = dashboard.PixelBoundsAt(0, 333, 1001);
    const RECT portraitSecond = dashboard.PixelBoundsAt(1, 333, 1001);
    Check(portraitFirst.left == 0 && portraitFirst.right == 333 && portraitSecond.left == 0 && portraitSecond.right == 333 && portraitFirst.top == 0 &&
              portraitFirst.bottom == portraitSecond.top && portraitSecond.bottom == 1001,
          L"portrait reflows the same long-side split vertically without reparsing",
          success);

    Renderer renderer;
    result = renderer.Initialize(window.Get(), true, dashboard);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.0f, 0.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 2 && renderer.LastFrameSuccessfulWidgetCount() == 2,
          L"D3D viewports use the same adaptive physical edges",
          success);
    PluginManager adjacentPlugins;
    DashboardHost adjacentDashboard;
    if (SUCCEEDED(result))
        result = adjacentPlugins.Initialize(settings);
    if (SUCCEEDED(result))
        result = adjacentDashboard.Initialize(adjacentPlugins, window.Get(), 1001, 333, window.Dpi(), false);
    if (SUCCEEDED(result))
        result = adjacentDashboard.SetHorizontalOffset(1001 - 137);
    if (SUCCEEDED(result))
        result = renderer.SetTransitionDashboard(&adjacentDashboard);
    if (SUCCEEDED(result))
        result = dashboard.SetHorizontalOffset(-137);
    if (SUCCEEDED(result))
        result = renderer.RefreshLayout();
    if (SUCCEEDED(result))
        result = renderer.Render(0.1f, 0.0f);
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 4 && dashboard.HorizontalOffset() == -137,
          L"direct manipulation renders only the current and staged adjacent pages",
          success);
    (void)renderer.SetTransitionDashboard(nullptr);
    adjacentDashboard.Shutdown();
    (void)dashboard.SetHorizontalOffset(0);
    (void)renderer.RefreshLayout();
    renderer.Shutdown();
    dashboard.Shutdown();
}

void TestPromoteStagedDashboard(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] in-place swipe commit keeps the Direct3D device\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]},{"widgets":[{"plugin":"builtin.rotating-triangle"},{"plugin":"builtin.rotating-triangle"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager currentPlugins;
    if (SUCCEEDED(result))
    {
        result = currentPlugins.Initialize(settings);
    }
    DashboardHost currentDashboard;
    if (SUCCEEDED(result))
    {
        result = currentDashboard.Initialize(currentPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, currentDashboard);
    }
    Check(SUCCEEDED(result) && currentPlugins.WidgetCount() == 1, L"first-page swipe host initializes one GPU widget", success);
    if (FAILED(result))
    {
        return;
    }

    AppSettings nextSettings = settings;
    PluginManager nextPlugins;
    DashboardHost nextDashboard;
    result = MoveDashboardPage(nextSettings, 1);
    if (SUCCEEDED(result))
    {
        result = nextPlugins.Initialize(nextSettings);
    }
    if (SUCCEEDED(result))
    {
        result = nextDashboard.Initialize(nextPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    if (SUCCEEDED(result))
    {
        result = nextDashboard.SetHorizontalOffset(static_cast<LONG>(kHostWidth));
    }
    if (SUCCEEDED(result))
    {
        result = renderer.SetTransitionDashboard(&nextDashboard);
    }
    if (SUCCEEDED(result))
    {
        result = currentDashboard.SetHorizontalOffset(-static_cast<LONG>(kHostWidth) / 4);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.RefreshLayout();
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.2f, 0.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 3, L"direct manipulation renders the current page and staged neighbor", success);

    result = renderer.AdoptPrimaryDashboard(nextDashboard);
    currentDashboard.Shutdown();
    if (SUCCEEDED(result))
    {
        result = nextDashboard.SetHorizontalOffset(0);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.RefreshLayout();
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.3f, 0.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 2 && renderer.LastFrameSuccessfulWidgetCount() == 2,
          L"commit promotes the staged neighbor without recreating the device",
          success);

    renderer.Shutdown();
    nextDashboard.Shutdown();
}

void TestSwipeRendersPartiallyOffscreenGpuWidgets(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] swipe keeps drawing partially visible GPU widgets\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.matrix-rain"}]},{"widgets":[{"plugin":"builtin.studio-clock"},{"plugin":"builtin.desk-clock"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }

    AppSettings clockSettings = settings;
    if (SUCCEEDED(result))
    {
        result = MoveDashboardPage(clockSettings, 1);
    }
    PluginManager clockPlugins;
    DashboardHost clockDashboard;
    if (SUCCEEDED(result))
    {
        result = clockPlugins.Initialize(clockSettings);
    }
    if (SUCCEEDED(result))
    {
        result = clockDashboard.Initialize(clockPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, clockDashboard);
    }

    PluginManager matrixPlugins;
    DashboardHost matrixDashboard;
    if (SUCCEEDED(result))
    {
        result = matrixPlugins.Initialize(settings);
    }
    if (SUCCEEDED(result))
    {
        result = matrixDashboard.Initialize(matrixPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }

    const LONG swipeRight = static_cast<LONG>(kHostWidth) / 4;
    if (SUCCEEDED(result))
    {
        result = clockDashboard.SetHorizontalOffset(swipeRight);
    }
    if (SUCCEEDED(result))
    {
        result = matrixDashboard.SetHorizontalOffset(swipeRight - static_cast<LONG>(kHostWidth));
    }
    if (SUCCEEDED(result))
    {
        result = renderer.SetTransitionDashboard(&matrixDashboard);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.RefreshLayout();
    }
    if (FAILED(result))
    {
        Check(false, L"partial-visibility swipe host failed to initialize", success);
        renderer.Shutdown();
        matrixDashboard.Shutdown();
        clockDashboard.Shutdown();
        return;
    }

    const RECT incomingMatrix = matrixDashboard.PixelBoundsAt(0, kHostWidth, kHostHeight);
    const RECT leftClock      = clockDashboard.PixelBoundsAt(0, kHostWidth, kHostHeight);
    const RECT rightClock     = clockDashboard.PixelBoundsAt(1, kHostWidth, kHostHeight);
    Check(incomingMatrix.left < 0 && incomingMatrix.right > 0 && incomingMatrix.right < static_cast<LONG>(kHostWidth),
          L"a right-swipe places the previous Matrix page partly on-screen from the left",
          success);
    Check(leftClock.left > 0 && rightClock.right > static_cast<LONG>(kHostWidth),
          L"the current clocks keep their full width and slide partly past the right edge",
          success);

    result = renderer.Render(0.4f, 0.016f);
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 3 && renderer.LastFrameSuccessfulWidgetCount() == 3,
          L"Matrix Rain and both clocks still draw when they are not completely on-screen",
          success);

    (void)renderer.SetTransitionDashboard(nullptr);
    matrixDashboard.Shutdown();
    if (SUCCEEDED(result))
    {
        result = clockDashboard.SetHorizontalOffset(-swipeRight);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.RefreshLayout();
    }
    const RECT slidingClock = clockDashboard.PixelBoundsAt(0, kHostWidth, kHostHeight);
    Check(slidingClock.left < 0 && slidingClock.right > 0, L"a left-swipe leaves the left clock only partly visible", success);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.5f, 0.016f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameWidgetCount() == 2 && renderer.LastFrameSuccessfulWidgetCount() == 2,
          L"Studio Clock and Desk Clock still draw when their tiles are not completely on-screen",
          success);

    (void)clockDashboard.SetHorizontalOffset(0);
    (void)renderer.RefreshLayout();
    renderer.Shutdown();
    clockDashboard.Shutdown();
}

void TestSettingsReloadKeepsCurrentPage(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] live settings reload keeps the current page\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]},{"widgets":[{"plugin":"builtin.gdi-orbit"}]}]})json";

    AppSettings current{};
    HRESULT result = ParseAppSettingsJson(settingsJson, current);
    Check(SUCCEEDED(result) && current.dashboard.activePageIndex == 0, L"a freshly parsed document starts on the first page", success);
    if (SUCCEEDED(result))
    {
        result = MoveDashboardPage(current, 1);
    }
    Check(SUCCEEDED(result) && current.dashboard.activePageIndex == 1, L"the runtime can leave the first page", success);

    AppSettings reloaded{};
    if (SUCCEEDED(result))
    {
        result = ParseAppSettingsJson(settingsJson, reloaded);
    }
    Check(SUCCEEDED(result) && reloaded.dashboard.activePageIndex == 0, L"a live parse still defaults to the first page", success);
    if (SUCCEEDED(result))
    {
        result = PreserveActiveDashboardPage(current, reloaded);
    }
    Check(SUCCEEDED(result) && reloaded.dashboard.activePageIndex == 1, L"reload keeps the second page when it still exists", success);

    PluginManager plugins;
    DashboardHost dashboard;
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(reloaded);
    }
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Check(SUCCEEDED(result) && plugins.WidgetCount() == 1 && plugins.WindowWidgetAt(0) != nullptr && plugins.GpuWidgetAt(0) == nullptr,
          L"a reload that keeps page two stages the native-window neighbour, not the first-page GPU widget",
          success);

    dashboard.Shutdown();
}

void TestAdoptPrimaryDashboardIsTransactional(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] failed adopt restores the previous dashboard\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]},{"widgets":[{"plugin":"builtin.rotating-triangle"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager currentPlugins;
    DashboardHost currentDashboard;
    if (SUCCEEDED(result))
    {
        result = currentPlugins.Initialize(settings);
    }
    if (SUCCEEDED(result))
    {
        result = currentDashboard.Initialize(currentPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, currentDashboard);
    }
    AppSettings nextSettings = settings;
    PluginManager nextPlugins;
    DashboardHost nextDashboard;
    if (SUCCEEDED(result))
    {
        result = MoveDashboardPage(nextSettings, 1);
    }
    if (SUCCEEDED(result))
    {
        result = nextPlugins.Initialize(nextSettings);
    }
    if (SUCCEEDED(result))
    {
        result = nextDashboard.Initialize(nextPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.SetTransitionDashboard(&nextDashboard);
    }
    Check(SUCCEEDED(result), L"transactional-adopt host stages a neighbor", success);
    if (FAILED(result))
    {
        return;
    }

    result = renderer.Resize(0, 0);
    Check(SUCCEEDED(result) && renderer.IsSuspended(), L"zero-sized resize suspends the renderer", success);
    result = renderer.AdoptPrimaryDashboard(nextDashboard);
    Check(FAILED(result), L"adopt fails while the swap chain is zero-sized", success);
    (void)renderer.SetTransitionDashboard(nullptr);
    nextDashboard.Shutdown();
    result = renderer.Resize(kHostWidth, kHostHeight);
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.4f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result) && renderer.LastFrameSuccessfulWidgetCount() == 1,
          L"a failed adopt still draws the original page after the incoming host is destroyed",
          success);

    renderer.Shutdown();
    currentDashboard.Shutdown();
}

void TestNativeWindowNeighborSwipe(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] native-window neighbor swipe layout and occlusion\n";
    constexpr std::string_view settingsJson =
        R"json({"version":{"major":5},"pages":[{"widgets":[{"plugin":"builtin.rotating-triangle"}]},{"widgets":[{"plugin":"builtin.gdi-orbit"}]}]})json";

    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    AttachedHostWindow window;
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager currentPlugins;
    DashboardHost currentDashboard;
    if (SUCCEEDED(result))
    {
        result = currentPlugins.Initialize(settings);
    }
    if (SUCCEEDED(result))
    {
        result = currentDashboard.Initialize(currentPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, currentDashboard);
    }
    AppSettings nextSettings = settings;
    PluginManager nextPlugins;
    DashboardHost nextDashboard;
    if (SUCCEEDED(result))
    {
        result = MoveDashboardPage(nextSettings, 1);
    }
    if (SUCCEEDED(result))
    {
        result = nextPlugins.Initialize(nextSettings);
    }
    if (SUCCEEDED(result))
    {
        result = nextDashboard.Initialize(nextPlugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), true);
    }
    Check(SUCCEEDED(result) && nextDashboard.HasWindowWidgets() && nextDashboard.WindowWidgetAt(0) != nullptr,
          L"the neighbor page hosts a native-window widget",
          success);
    if (FAILED(result))
    {
        return;
    }

    result = nextDashboard.SetHorizontalOffset(static_cast<LONG>(kHostWidth));
    if (SUCCEEDED(result))
    {
        result = renderer.SetTransitionDashboard(&nextDashboard);
    }
    const LONG offsets[] = {-static_cast<LONG>(kHostWidth) / 4, -static_cast<LONG>(kHostWidth) / 2, -static_cast<LONG>(kHostWidth)};
    for (LONG offset : offsets)
    {
        if (FAILED(result))
        {
            break;
        }
        result = currentDashboard.SetHorizontalOffset(offset);
        if (SUCCEEDED(result))
        {
            result = nextDashboard.SetHorizontalOffset(offset + static_cast<LONG>(kHostWidth));
        }
        if (SUCCEEDED(result))
        {
            result = renderer.RefreshLayout();
        }
        if (SUCCEEDED(result))
        {
            result = renderer.Render(0.2f, 1.0f / 60.0f);
        }
    }
    Check(SUCCEEDED(result), L"RefreshLayout succeeds at every settle offset through a native neighbor", success);

    result = renderer.AdoptPrimaryDashboard(nextDashboard);
    if (SUCCEEDED(result))
    {
        currentDashboard.Shutdown();
        result = nextDashboard.SetHorizontalOffset(0);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.RefreshLayout();
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.3f, 1.0f / 60.0f);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Render(0.4f, 1.0f / 60.0f);
    }
    Check(SUCCEEDED(result), L"consecutive frames complete with a full-page native widget", success);

    renderer.Shutdown();
    nextDashboard.Shutdown();
    currentDashboard.Shutdown();
}

constexpr uint64_t kSoakPrivateGrowthBudget                     = 4ULL * 1024 * 1024;
[[maybe_unused]] constexpr uint64_t kSoakWorkingSetGrowthBudget = 8ULL * 1024 * 1024;
constexpr auto kClockSoakWarmup                                 = std::chrono::seconds(20);

[[nodiscard]] constexpr bool SoakGrowthWithinBudget(uint64_t before, uint64_t peak, uint64_t budget) noexcept
{
    return peak <= before || peak - before <= budget;
}

struct SoakMemoryWindow final
{
    ProcessMemorySnapshot peak{};
    std::chrono::steady_clock::time_point nextSample{};

    void Begin(const ProcessMemorySnapshot& before) noexcept
    {
        peak       = before;
        nextSample = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }

    void Observe(const ProcessMemorySnapshot& sample) noexcept
    {
        peak.privateBytes    = (std::max)(peak.privateBytes, sample.privateBytes);
        peak.workingSetBytes = (std::max)(peak.workingSetBytes, sample.workingSetBytes);
    }

    [[nodiscard]] HRESULT Sample(std::chrono::steady_clock::time_point now) noexcept
    {
        if (now < nextSample)
            return S_OK;
        ProcessMemorySnapshot sample{};
        const HRESULT result = QueryProcessMemorySnapshot(sample);
        if (SUCCEEDED(result))
            Observe(sample);
        nextSample = now + std::chrono::seconds(5);
        return result;
    }

    void CheckGrowth(const ProcessMemorySnapshot& before, const ProcessMemorySnapshot& after, bool& success) noexcept
    {
        Observe(after);
#if ! defined(__SANITIZE_ADDRESS__)
        Check(SoakGrowthWithinBudget(before.privateBytes, peak.privateBytes, kSoakPrivateGrowthBudget),
              L"Warmed soak peak private growth stays within four MiB.",
              success);
        Check(SoakGrowthWithinBudget(before.workingSetBytes, peak.workingSetBytes, kSoakWorkingSetGrowthBudget),
              L"Warmed soak peak working-set growth stays within eight MiB.",
              success);
#else
        // ASan quarantine/shadow retain freed allocations. Keep the normal sanitizer settings and the functional
        // resource/lifetime assertions, but do not compare instrumented process bytes with the ordinary WARP bar.
        (void)success;
        std::wcout << L"soak_memory_guard=diagnostic-only-sanitized\n";
#endif
        std::wcout << L"soak_memory_peak private_bytes_delta=" << (peak.privateBytes - before.privateBytes) << L" working_set_delta="
                   << (peak.workingSetBytes - before.workingSetBytes) << L'\n';
    }
};

struct ClockSoakTimeline final
{
    std::chrono::steady_clock::time_point started  = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point previous = started;
};

// Match Application's in-flight bound before building clock frames. Sleeping until the widget deadline alone
// can build another WARP draw before DXGI permits it, exercising a different driver allocation workload.
template <typename RenderFrame> [[nodiscard]] HRESULT WithClockFramePermit(HANDLE waitable, DWORD timeoutMilliseconds, RenderFrame&& renderFrame) noexcept
{
    if (! waitable)
        return E_UNEXPECTED;
    const DWORD waited = WaitForSingleObject(waitable, timeoutMilliseconds);
    if (waited == WAIT_OBJECT_0)
        return renderFrame();
    return HRESULT_FROM_WIN32(waited == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT);
}

void TestClockFramePermits(bool& success) noexcept
{
    wil::unique_event_nothrow permit;
    const HRESULT created = permit.create(wil::EventOptions::None);
    Check(SUCCEEDED(created), L"Clock pacing fixture creates an auto-reset frame permit", success);
    if (FAILED(created))
        return;
    uint32_t draws  = 0;
    const auto draw = [&]() noexcept -> HRESULT
    {
        ++draws;
        return S_OK;
    };
    Check(WithClockFramePermit(nullptr, 0, draw) == E_UNEXPECTED && draws == 0, L"A missing clock permit refuses before drawing", success);
    Check(WithClockFramePermit(permit.get(), 0, draw) == HRESULT_FROM_WIN32(ERROR_TIMEOUT) && draws == 0,
          L"An unavailable clock permit refuses before drawing",
          success);
    permit.SetEvent();
    Check(WithClockFramePermit(permit.get(), 0, draw) == S_OK && draws == 1 &&
              WithClockFramePermit(permit.get(), 0, draw) == HRESULT_FROM_WIN32(ERROR_TIMEOUT) && draws == 1,
          L"A clock frame consumes one permit and cannot reuse it",
          success);
    permit.SetEvent();
    Check(WithClockFramePermit(permit.get(), 0, []() noexcept { return E_ABORT; }) == E_ABORT,
          L"A clock draw failure propagates after acquiring its permit",
          success);
}

[[nodiscard]] HRESULT WarmScheduledClockHost(DashboardHost& dashboard, Renderer& renderer, ClockSoakTimeline& timeline) noexcept
{
    const auto deadline = timeline.started + kClockSoakWarmup;
    while (std::chrono::steady_clock::now() < deadline)
    {
        uint32_t delay          = 0;
        const HRESULT scheduled = dashboard.GetNextFrameDelayMilliseconds(&delay);
        if (scheduled != S_OK || delay == 0 || delay > 1001)
            return FAILED(scheduled) ? scheduled : E_UNEXPECTED;
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        const HRESULT result = WithClockFramePermit(renderer.FrameLatencyWaitableObject(),
                                                    2000,
                                                    [&]() noexcept
        {
            const auto now      = std::chrono::steady_clock::now();
            const float elapsed = std::chrono::duration<float>(now - timeline.started).count();
            const float delta   = std::chrono::duration<float>(now - timeline.previous).count();
            timeline.previous   = now;
            return renderer.Render(elapsed, delta);
        });
        if (FAILED(result))
            return result;
    }
    return S_OK;
}

void TestSoakGrowthBudgets(bool& success) noexcept
{
    TestClockFramePermits(success);
    Check(SoakGrowthWithinBudget(100, 100 + kSoakPrivateGrowthBudget, kSoakPrivateGrowthBudget) &&
              ! SoakGrowthWithinBudget(100, 101 + kSoakPrivateGrowthBudget, kSoakPrivateGrowthBudget) &&
              SoakGrowthWithinBudget(100, 0, kSoakPrivateGrowthBudget) && ! SoakGrowthWithinBudget(0, UINT64_MAX, kSoakPrivateGrowthBudget),
          L"Soak guards accept the exact cap and reductions, reject excess growth, and avoid unsigned wraparound.",
          success);
}

[[nodiscard]] bool RunStudioClockHostSoak(std::chrono::seconds duration) noexcept
{
    bool success = true;
    std::wcout << L"[ RUN      ] scheduled production-host Studio Clock soak\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"name":"Clock","widgets":[{"plugin":"builtin.studio-clock"}]}]})json";
    AttachedHostWindow window;
    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result) && ! dashboard.RequiresContinuousFrames(), L"Studio Clock soak host initializes", success);
    if (FAILED(result))
    {
        return false;
    }

    const StudioClockSetTestTimeFn setTime = ResolveFunction<StudioClockSetTestTimeFn>(GetModuleHandleW(L"StudioClock.dll"), kStudioClockSetTestTimeExport);
    if (! setTime || FAILED(setTime(nullptr)))
    {
        return false;
    }
    result = WithClockFramePermit(renderer.FrameLatencyWaitableObject(), 2000, [&]() noexcept { return renderer.Render(0.0f, 0.0f); });
    StudioClockTestDiagnostics diagnosticsBefore{};
    StudioClockTestDiagnostics diagnosticsAfter{};
    ProcessMemorySnapshot memoryBefore{};
    ProcessMemorySnapshot memoryAfter{};
    ClockSoakTimeline timeline;
    if (SUCCEEDED(result))
        result = WarmScheduledClockHost(dashboard, renderer, timeline);
    if (SUCCEEDED(result))
    {
        result = ReadStudioClockDiagnostics(diagnosticsBefore);
    }
    if (SUCCEEDED(result))
    {
        result = QueryProcessMemorySnapshot(memoryBefore);
    }

    SoakMemoryWindow memoryWindow;
    memoryWindow.Begin(memoryBefore);

    uint64_t frames           = 1;
    uint64_t correctiveFrames = 0;
    const auto started        = std::chrono::steady_clock::now();
    const auto deadline       = started + duration;
    auto previous             = timeline.previous;
    while (SUCCEEDED(result) && std::chrono::steady_clock::now() < deadline)
    {
        uint32_t delay = 0;
        result         = dashboard.GetNextFrameDelayMilliseconds(&delay);
        if (FAILED(result) || delay == 0 || delay > 1001)
        {
            std::wcout << L"studio_clock_host_soak unexpected_delay=" << delay << L" hresult=0x" << std::hex << static_cast<uint32_t>(result) << std::dec
                       << L'\n';
            break;
        }
        if (delay == 1)
        {
            ++correctiveFrames;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        auto now   = std::chrono::steady_clock::now();
        bool drawn = false;
        result     = WithClockFramePermit(renderer.FrameLatencyWaitableObject(),
                                          2000,
                                          [&]() noexcept -> HRESULT
        {
            now = std::chrono::steady_clock::now();
            if (now >= deadline)
                return S_FALSE;
            const float elapsed = std::chrono::duration<float>(now - timeline.started).count();
            const float delta   = std::chrono::duration<float>(now - previous).count();
            previous            = now;
            drawn               = true;
            return renderer.Render(elapsed, delta);
        });
        if (! drawn)
            break;
        ++frames;
        if (SUCCEEDED(result))
            result = memoryWindow.Sample(now);
    }
    if (SUCCEEDED(result))
    {
        result = ReadStudioClockDiagnostics(diagnosticsAfter);
    }
    if (SUCCEEDED(result))
    {
        result = QueryProcessMemorySnapshot(memoryAfter);
    }
    Check(SUCCEEDED(result), L"Studio Clock scheduled soak frames render without failure", success);
    memoryWindow.CheckGrowth(memoryBefore, memoryAfter, success);
    const uint64_t expectedSeconds = static_cast<uint64_t>(duration.count());
    Check(correctiveFrames <= 1 && frames >= expectedSeconds && frames <= expectedSeconds + 1 + correctiveFrames,
          L"Studio Clock soak renders no more than one scheduled frame per displayed second plus one correction",
          success);
    Check(diagnosticsAfter.liveProviderCount == diagnosticsBefore.liveProviderCount && diagnosticsAfter.liveWidgetCount == diagnosticsBefore.liveWidgetCount &&
              diagnosticsAfter.liveSharedDeviceResourceSetCount == diagnosticsBefore.liveSharedDeviceResourceSetCount &&
              diagnosticsAfter.liveConstantBufferCount == diagnosticsBefore.liveConstantBufferCount,
          L"Studio Clock soak retains stable object and resource counts",
          success);

    const uint64_t hiddenSampleCount = diagnosticsAfter.timeSampleCount;
    std::this_thread::sleep_for(std::chrono::seconds(2));
    result = ReadStudioClockDiagnostics(diagnosticsAfter);
    Check(SUCCEEDED(result) && diagnosticsAfter.timeSampleCount == hiddenSampleCount,
          L"a hidden Studio Clock interval performs no plugin-owned clock work",
          success);
    std::wcout << L"studio_clock_host_soak warmup_seconds=" << kClockSoakWarmup.count() << L" seconds=" << duration.count() << L" frames=" << frames
               << L" corrective_frames=" << correctiveFrames << L" private_bytes_delta="
               << (static_cast<std::int64_t>(memoryAfter.privateBytes) - static_cast<std::int64_t>(memoryBefore.privateBytes)) << L" working_set_delta="
               << (static_cast<std::int64_t>(memoryAfter.workingSetBytes) - static_cast<std::int64_t>(memoryBefore.workingSetBytes)) << L" providers="
               << diagnosticsAfter.liveProviderCount << L" widgets=" << diagnosticsAfter.liveWidgetCount << L" device_resource_sets="
               << diagnosticsAfter.liveSharedDeviceResourceSetCount << L" constant_buffers=" << diagnosticsAfter.liveConstantBufferCount << L'\n';

    renderer.Shutdown();
    dashboard.Shutdown();
    result = ReadStudioClockDiagnostics(diagnosticsAfter);
    Check(SUCCEEDED(result) && diagnosticsAfter.liveSharedDeviceResourceSetCount == 0 && diagnosticsAfter.liveConstantBufferCount == 0,
          L"Studio Clock soak shutdown releases all device resources",
          success);
    return success;
}

[[nodiscard]] bool RunDeskClockHostSoak(std::chrono::seconds duration) noexcept
{
    bool success = true;
    std::wcout << L"[ RUN      ] scheduled production-host Desk Clock flip soak\n";
    constexpr std::string_view settingsJson = R"json({"version":{"major":5},"pages":[{"name":"Clock","widgets":[{"plugin":"builtin.desk-clock"}]}]})json";
    AttachedHostWindow window;
    AppSettings settings{};
    HRESULT result = ParseAppSettingsJson(settingsJson, settings);
    if (SUCCEEDED(result))
    {
        result = window.Initialize(kHostWidth, kHostHeight);
    }
    PluginManager plugins;
    if (SUCCEEDED(result))
    {
        result = plugins.Initialize(settings);
    }
    DashboardHost dashboard;
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result) && ! dashboard.RequiresContinuousFrames(), L"Desk Clock soak host initializes", success);
    if (FAILED(result))
    {
        return false;
    }

    const DeskClockSetTestTimeFn setTime = ResolveFunction<DeskClockSetTestTimeFn>(GetModuleHandleW(L"DeskClock.dll"), kDeskClockSetTestTimeExport);
    if (! setTime || FAILED(setTime(nullptr)))
    {
        return false;
    }
    result = WithClockFramePermit(renderer.FrameLatencyWaitableObject(), 2000, [&]() noexcept { return renderer.Render(0.0f, 0.0f); });
    DeskClockTestDiagnostics diagnosticsBefore{};
    DeskClockTestDiagnostics diagnosticsAfter{};
    ProcessMemorySnapshot memoryBefore{};
    ProcessMemorySnapshot memoryAfter{};
    ClockSoakTimeline timeline;
    if (SUCCEEDED(result))
        result = WarmScheduledClockHost(dashboard, renderer, timeline);
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(diagnosticsBefore);
    }
    if (SUCCEEDED(result))
    {
        result = QueryProcessMemorySnapshot(memoryBefore);
    }

    SoakMemoryWindow memoryWindow;
    memoryWindow.Begin(memoryBefore);

    uint64_t frames           = 0;
    uint64_t activeDelayCount = 0;
    uint64_t idleDelayCount   = 0;
    const auto started        = std::chrono::steady_clock::now();
    const auto deadline       = started + duration;
    auto previous             = timeline.previous;
    while (SUCCEEDED(result) && std::chrono::steady_clock::now() < deadline)
    {
        uint32_t delay = 0;
        result         = dashboard.GetNextFrameDelayMilliseconds(&delay);
        if (FAILED(result) || delay == 0 || delay > 1000)
        {
            std::wcout << L"desk_clock_host_soak unexpected_delay=" << delay << L" hresult=0x" << std::hex << static_cast<uint32_t>(result) << std::dec
                       << L'\n';
            break;
        }
        if (delay == 1)
        {
            ++activeDelayCount;
        }
        else
        {
            ++idleDelayCount;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        auto now   = std::chrono::steady_clock::now();
        bool drawn = false;
        result     = WithClockFramePermit(renderer.FrameLatencyWaitableObject(),
                                          2000,
                                          [&]() noexcept -> HRESULT
        {
            now = std::chrono::steady_clock::now();
            if (now >= deadline)
                return S_FALSE;
            const float elapsed = std::chrono::duration<float>(now - timeline.started).count();
            const float delta   = std::chrono::duration<float>(now - previous).count();
            previous            = now;
            drawn               = true;
            return renderer.Render(elapsed, delta);
        });
        if (! drawn)
            break;
        ++frames;
        if (SUCCEEDED(result))
            result = memoryWindow.Sample(now);
    }
    if (SUCCEEDED(result))
    {
        result = ReadDeskClockDiagnostics(diagnosticsAfter);
    }
    if (SUCCEEDED(result))
    {
        result = QueryProcessMemorySnapshot(memoryAfter);
    }
    Check(SUCCEEDED(result), L"Desk Clock scheduled soak frames render without failure", success);
    memoryWindow.CheckGrowth(memoryBefore, memoryAfter, success);
    const uint64_t expectedSeconds = static_cast<uint64_t>(duration.count());
    Check(frames >= expectedSeconds && frames <= expectedSeconds * 1002 + 1, L"Desk Clock soak stays bounded to its second boundary and flip bursts", success);
    Check(activeDelayCount != 0 && idleDelayCount != 0, L"Desk Clock soak observes both active-flip and blocked-idle scheduling", success);
    Check(diagnosticsAfter.liveProviders == diagnosticsBefore.liveProviders && diagnosticsAfter.liveWidgets == diagnosticsBefore.liveWidgets &&
              diagnosticsAfter.liveDeviceResourceSets == diagnosticsBefore.liveDeviceResourceSets,
          L"Desk Clock soak retains stable object and resource counts",
          success);
    const uint64_t soakDraws = diagnosticsAfter.drawCalls - diagnosticsBefore.drawCalls;
    Check(soakDraws == frames * 2, L"Desk Clock soak uses two draws per static or animated frame", success);

    const uint64_t hiddenSampleCount = diagnosticsAfter.timeSamples;
    std::this_thread::sleep_for(std::chrono::seconds(2));
    result = ReadDeskClockDiagnostics(diagnosticsAfter);
    Check(SUCCEEDED(result) && diagnosticsAfter.timeSamples == hiddenSampleCount, L"a hidden Desk Clock interval performs no plugin-owned clock work", success);
    std::wcout << L"desk_clock_host_soak warmup_seconds=" << kClockSoakWarmup.count() << L" seconds=" << duration.count() << L" frames=" << frames
               << L" active_delays=" << activeDelayCount << L" idle_delays=" << idleDelayCount << L" private_bytes_delta="
               << (static_cast<std::int64_t>(memoryAfter.privateBytes) - static_cast<std::int64_t>(memoryBefore.privateBytes)) << L" working_set_delta="
               << (static_cast<std::int64_t>(memoryAfter.workingSetBytes) - static_cast<std::int64_t>(memoryBefore.workingSetBytes)) << L" providers="
               << diagnosticsAfter.liveProviders << L" widgets=" << diagnosticsAfter.liveWidgets << L" device_resource_sets="
               << diagnosticsAfter.liveDeviceResourceSets << L" draws=" << soakDraws << L'\n';

    renderer.Shutdown();
    dashboard.Shutdown();
    result = ReadDeskClockDiagnostics(diagnosticsAfter);
    Check(SUCCEEDED(result) && diagnosticsAfter.liveDeviceResourceSets == 0, L"Desk Clock soak shutdown releases all device resources", success);
    return success;
}

[[nodiscard]] bool RunMatrixHostSoak(std::chrono::seconds duration) noexcept
{
    bool success = true;
    std::wcout << L"[ RUN      ] hidden production-host Matrix soak\n";
    AttachedHostWindow window;
    HRESULT result = window.Initialize(kHostWidth, kHostHeight);
    PluginManager plugins;
    DashboardHost dashboard;
    Renderer renderer;
    if (SUCCEEDED(result))
    {
        AppSettings settings{};
        result = LoadDeployedSettings(kRedXeReleaseSettingsFileName, settings);
        if (SUCCEEDED(result))
        {
            result = plugins.Initialize(settings);
        }
    }
    if (SUCCEEDED(result))
    {
        result = dashboard.Initialize(plugins, window.Get(), kHostWidth, kHostHeight, window.Dpi(), false);
    }
    if (SUCCEEDED(result))
    {
        result = renderer.Initialize(window.Get(), true, dashboard);
    }
    Check(SUCCEEDED(result), L"soak host initializes", success);
    if (FAILED(result))
    {
        return false;
    }

    // Match the measured cadence during warm-up and bound in-flight work like Application's production loop.
    // An unpaced warm-up followed by delayed draws measured a different driver/allocator workload.
    const auto animationStarted = std::chrono::steady_clock::now();
    auto previous               = animationStarted;
    const auto waitForBuffer    = [&renderer]() noexcept -> HRESULT
    {
        const HANDLE waitable = renderer.FrameLatencyWaitableObject();
        if (! waitable)
            return E_UNEXPECTED;
        const DWORD waited = WaitForSingleObject(waitable, 2000);
        if (waited == WAIT_OBJECT_0)
            return S_OK;
        return HRESULT_FROM_WIN32(waited == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT);
    };
    for (uint32_t frame = 0; frame < 1024; ++frame)
    {
        result         = waitForBuffer();
        const auto now = std::chrono::steady_clock::now();
        if (SUCCEEDED(result))
            result = renderer.Render(std::chrono::duration<float>(now - animationStarted).count(), std::chrono::duration<float>(now - previous).count());
        previous = now;
        if (FAILED(result))
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    MatrixRainTestDiagnostics diagnosticsBefore{};
    MatrixRainTestDiagnostics diagnosticsAfter{};
    ProcessMemorySnapshot memoryBefore{};
    ProcessMemorySnapshot memoryAfter{};
    result = ReadMatrixDiagnostics(diagnosticsBefore);
    if (SUCCEEDED(result))
    {
        result = QueryProcessMemorySnapshot(memoryBefore);
    }

    SoakMemoryWindow memoryWindow;
    memoryWindow.Begin(memoryBefore);

    uint64_t frames     = 0;
    const auto started  = std::chrono::steady_clock::now();
    const auto deadline = started + duration;
    while (SUCCEEDED(result) && std::chrono::steady_clock::now() < deadline)
    {
        result = waitForBuffer();
        if (FAILED(result))
            break;
        const auto now      = std::chrono::steady_clock::now();
        const float elapsed = std::chrono::duration<float>(now - animationStarted).count();
        const float delta   = std::chrono::duration<float>(now - previous).count();
        previous            = now;
        result              = renderer.Render(elapsed, delta);
        ++frames;
        if (SUCCEEDED(result))
            result = memoryWindow.Sample(now);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    if (SUCCEEDED(result))
    {
        result = ReadMatrixDiagnostics(diagnosticsAfter);
    }
    if (SUCCEEDED(result))
    {
        result = QueryProcessMemorySnapshot(memoryAfter);
    }

    Check(SUCCEEDED(result), L"soak frames render without failure", success);
    memoryWindow.CheckGrowth(memoryBefore, memoryAfter, success);
    Check(diagnosticsAfter.liveProviderCount == diagnosticsBefore.liveProviderCount && diagnosticsAfter.liveWidgetCount == diagnosticsBefore.liveWidgetCount &&
              diagnosticsAfter.liveDeviceResourceSetCount == diagnosticsBefore.liveDeviceResourceSetCount,
          L"soak retains a constant Matrix object and device-resource count",
          success);
    std::wcout << L"host_soak seconds=" << duration.count() << L" frames=" << frames << L" private_bytes_delta="
               << (static_cast<std::int64_t>(memoryAfter.privateBytes) - static_cast<std::int64_t>(memoryBefore.privateBytes)) << L" working_set_delta="
               << (static_cast<std::int64_t>(memoryAfter.workingSetBytes) - static_cast<std::int64_t>(memoryBefore.workingSetBytes)) << L" providers="
               << diagnosticsAfter.liveProviderCount << L" widgets=" << diagnosticsAfter.liveWidgetCount << L" device_resource_sets="
               << diagnosticsAfter.liveDeviceResourceSetCount << L'\n';

    renderer.Shutdown();
    dashboard.Shutdown();
    MatrixRainTestDiagnostics shutdownDiagnostics{};
    result = ReadMatrixDiagnostics(shutdownDiagnostics);
    Check(SUCCEEDED(result) && shutdownDiagnostics.liveDeviceResourceSetCount == 0, L"soak shutdown releases Matrix device resources", success);
    return success;
}

[[nodiscard]] bool TryParseDuration(int argumentCount, wchar_t** arguments, std::chrono::seconds& duration) noexcept
{
    duration = std::chrono::seconds(300);
    for (int index = 2; index < argumentCount; ++index)
    {
        const std::wstring_view argument   = arguments[index] ? std::wstring_view(arguments[index]) : std::wstring_view{};
        constexpr std::wstring_view prefix = L"--seconds=";
        if (! argument.starts_with(prefix))
        {
            return false;
        }
        const std::wstring_view value = argument.substr(prefix.size());
        if (value.empty())
        {
            return false;
        }
        uint64_t parsed = 0;
        for (const wchar_t character : value)
        {
            if (character < L'0' || character > L'9')
            {
                return false;
            }
            parsed = parsed * 10 + static_cast<uint64_t>(character - L'0');
            if (parsed > 3600)
            {
                return false;
            }
        }
        if (parsed == 0)
        {
            return false;
        }
        duration = std::chrono::seconds(parsed);
    }
    return true;
}
} // namespace

void TestSlice1StateMachines(bool& success) noexcept
{
    std::wcout << L"[ RUN      ] Slice 1 explicit state machines (page swipe, widget raise, dock autohide, service settings)\n";

    // PageSwipeController phases, frame-1 settle grab at offset 0, and RejectVertical preserve semantics.
    PageSwipeController swipe;
    const UINT32 touchIds[1] = {1};
    const POINT downPos[1]   = {{100, 100}};
    const POINT panPos[1]    = {{160, 100}};
    Check(
        swipe.IsIdle() && ! swipe.IsInProgress() && ! swipe.RequiresContinuousFrames() && ! swipe.BlocksActions(), L"PageSwipeController starts idle", success);
    swipe.BeginOrUpdatePointerGesture(touchIds, downPos, 1, 100);
    Check(swipe.Phase() == PageSwipePhase::Tracking && swipe.IsPointerActive() && swipe.IsInProgress() && swipe.BlocksActions(),
          L"PageSwipeController enters Tracking on initial pointer down",
          success);
    swipe.LockPan(true);
    swipe.BeginOrUpdatePointerGesture(touchIds, panPos, 1, 110);
    Check(swipe.Phase() == PageSwipePhase::Panning && swipe.RequiresContinuousFrames(), L"PageSwipeController enters Panning on LockPan", success);
    swipe.SetTransitionDirection(-1);
    swipe.BeginSettle(400, true, true, 500, 120, 1000);
    Check(swipe.Phase() == PageSwipePhase::WaitingForConstruction && swipe.IsInProgress() && ! swipe.RequiresContinuousFrames() && swipe.BlocksActions(),
          L"PageSwipeController tracks WaitingForConstruction without continuous frames",
          success);
    swipe.PromoteConstructionReady(130);
    Check(swipe.Phase() == PageSwipePhase::Settling && swipe.IsSettleTickActive() && swipe.SettleCommit() && swipe.TransitionDirection() == -1 &&
              swipe.RequiresContinuousFrames(),
          L"PageSwipeController enters Settling on PromoteConstructionReady",
          success);
    // Grabbing frame 1 at offset 0 during active settle transitions cleanly to Tracking.
    swipe.BeginOrUpdatePointerGesture(touchIds, downPos, 1, 140);
    Check(swipe.Phase() == PageSwipePhase::Tracking && ! swipe.IsSettleTickActive() && swipe.SettleCommit(),
          L"grabbing an active settle at offset 0 transitions cleanly to Tracking",
          success);
    // RejectVertical preserves commit and direction when transition direction/offset remains active.
    swipe.RejectVertical();
    Check(swipe.Phase() == PageSwipePhase::Idle && swipe.SettleCommit() && swipe.TransitionDirection() == -1 && swipe.IsInProgress(),
          L"RejectVertical preserves settle commit and direction while transition metadata remains",
          success);
    swipe.BeginSettle(0, true, false, 0, 200, 1000);
    swipe.CompleteSettle();
    Check(swipe.Phase() == PageSwipePhase::Idle && ! swipe.IsSettleTickActive() && ! swipe.SettleCommit(),
          L"CompleteSettle returns to Idle and clears settle commit",
          success);
    swipe.Reset();
    Check(swipe.IsIdle() && ! swipe.IsInProgress(), L"PageSwipeController Reset returns to Idle", success);

    // WidgetRaiseSession phases, dismiss during Raising, and Dismissing host-state exclusion.
    WidgetRaiseSession raise;
    const RECT tile{0, 0, 200, 200};
    const RaisedLayout initialLayout = MakeRaisedLayout(1280, 720, RedXeRaisedExtentHalf, 96, &tile);
    Check(
        raise.Phase() == WidgetRaisePhase::Idle && ! raise.IsOverlayActive() && ! raise.IsRaisedForInputAndState(), L"WidgetRaiseSession starts idle", success);
    raise.BeginRaise(2, tile, SIZE{400, 400}, initialLayout);
    Check(raise.Phase() == WidgetRaisePhase::Raising && raise.IsOverlayActive() && raise.IsRaisedForInputAndState() && raise.CanDismiss(true),
          L"WidgetRaiseSession allows dismiss and reports raised state during Raising",
          success);
    raise.BeginSettle(initialLayout, initialLayout, kRaiseOverlayDimAlpha, 0, true, 100, 1000);
    Check(raise.Phase() == WidgetRaisePhase::Dismissing && raise.IsOverlayActive() && ! raise.IsRaisedForInputAndState() && ! raise.CanDismiss(true) &&
              raise.CanDismiss(false),
          L"WidgetRaiseSession excludes Dismissing from RedXeHostStateRaised and new animated dismiss",
          success);
    raise.Reset();
    Check(raise.Phase() == WidgetRaisePhase::Idle && ! raise.IsOverlayActive(), L"WidgetRaiseSession Reset returns to Idle", success);

    // DockAutohidePhase mapping and collapsed-strip predicate.
    Check(ResolveDockAutohidePhase(DockRevealState::Revealed, false, true) == DockAutohidePhase::DraggingThickness &&
              ResolveDockAutohidePhase(DockRevealState::Hidden, true, false) == DockAutohidePhase::SlidingToStrip &&
              ResolveDockAutohidePhase(DockRevealState::Revealed, true, false) == DockAutohidePhase::SlidingToFull &&
              ResolveDockAutohidePhase(DockRevealState::Hidden, false, false) == DockAutohidePhase::SettledStrip &&
              ResolveDockAutohidePhase(DockRevealState::RevealPending, false, false) == DockAutohidePhase::RevealDwellArmed &&
              DockAutohidePhaseIsCollapsedStrip(DockAutohidePhase::SettledStrip) && DockAutohidePhaseIsCollapsedStrip(DockAutohidePhase::RevealDwellArmed) &&
              ! DockAutohidePhaseIsCollapsedStrip(DockAutohidePhase::SlidingToStrip) && ! DockAutohidePhaseIsCollapsedStrip(DockAutohidePhase::SettledFull),
          L"DockAutohidePhase maps reveal, slide, and resize states consistently",
          success);

    // Service ApplySettings failure is preserved even when StartService succeeds on CreatedStopped slots.
    Check(PluginHostTestAccess::ApplyServiceSettingsFailurePreserved() == E_FAIL,
          L"ApplyServiceSettings preserves ApplySettings failure when StartService returns S_OK",
          success);
}

int wmain(int argumentCount, wchar_t** arguments)
{
    RedXeFailureReports::RouteAwayFromDialogs();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    (void)SetEnvironmentVariableW(L"REDXE_AUTOMATED_HOST", L"1");
    if (argumentCount == 3 && arguments[1] && std::wstring_view(arguments[1]) == L"--crash-report-store")
    {
        return TestCrashReportStore(arguments[2]) ? 0 : 1;
    }
    if (argumentCount == 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--construction-work")
    {
        bool success = true;
        TestConstructionWork(success);
        TestConstructionPages(success);
        return success ? 0 : 1;
    }
    if (argumentCount == 3 && arguments[1] && std::wstring_view(arguments[1]) == L"--viewer-pixels")
    {
        bool success = true;
        TestProcessViewerPixelReference(arguments[2], success);
        return success ? 0 : 1;
    }
    if (argumentCount == 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--viewer-scheduling")
    {
        bool success = true;
        TestProcessViewerScheduling(success);
        return success ? 0 : 1;
    }
    if (argumentCount == 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--viewer-telemetry-profile")
    {
        bool success = true;
        TestProcessViewerScheduling(success, true);
        return success ? 0 : 1;
    }
    if (argumentCount == 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--gpu-resource-retirement")
    {
        bool success = true;
        TestGpuResourceRetirement(success);
        TestRendererDeviceRecovery(success);
        return success ? 0 : 1;
    }
    if (argumentCount == 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--data-source-lifetime")
    {
        bool success = true;
        TestDataSourceLifetime(success);
        return success ? 0 : 1;
    }
    if (argumentCount >= 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--matrix-soak")
    {
        std::chrono::seconds duration{};
        if (! TryParseDuration(argumentCount, arguments, duration))
        {
            std::wcerr << L"Usage: HostPluginTests.exe --matrix-soak [--seconds=1..3600]\n";
            return 2;
        }
        return RunMatrixHostSoak(duration) ? 0 : 1;
    }
    if (argumentCount >= 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--studio-clock-soak")
    {
        std::chrono::seconds duration{};
        if (! TryParseDuration(argumentCount, arguments, duration))
        {
            std::wcerr << L"Usage: HostPluginTests.exe --studio-clock-soak [--seconds=1..3600]\n";
            return 2;
        }
        return RunStudioClockHostSoak(duration) ? 0 : 1;
    }
    if (argumentCount >= 2 && arguments[1] && std::wstring_view(arguments[1]) == L"--desk-clock-soak")
    {
        std::chrono::seconds duration{};
        if (! TryParseDuration(argumentCount, arguments, duration))
        {
            std::wcerr << L"Usage: HostPluginTests.exe --desk-clock-soak [--seconds=1..3600]\n";
            return 2;
        }
        return RunDeskClockHostSoak(duration) ? 0 : 1;
    }
    if (argumentCount != 1)
    {
        std::wcerr << L"Unknown HostPluginTests argument.\n";
        return 2;
    }

    bool success      = true;
    const HRESULT ole = OleInitialize(nullptr);
    if (FAILED(ole))
    {
        std::wcerr << L"OleInitialize failed.\n";
        return 1;
    }
    const auto uninitialize = wil::scope_exit([]() noexcept { OleUninitialize(); });
    auto& host              = PluginHost::Instance();
    host.SetNetworkAccessEnabled(false);
    host.SetControlAccessEnabled(false);

    PluginHost::ModuleView unregistered{};
    const HRESULT refusal                  = host.GetPluginModule("builtin.av-control", RedXePluginCapabilityWidgetProvider, &unregistered);
    constexpr HRESULT registrationRequired = HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
    if (refusal != registrationRequired)
        std::fprintf(stderr, "AVControl's unregistered module returned 0x%08lx.\n", static_cast<unsigned long>(refusal));
    Check(refusal == registrationRequired && ! unregistered.create, L"AV Control requires DxUi host services before exposing its factory", success);

    DxUi::Failure::ProcessHooks dxUi;
    const HRESULT installed = dxUi.Install([](void*, const DxUi::Failure::Record& record) noexcept
    {
        std::fprintf(
            stderr, "FAIL DxUi: HRESULT 0x%08lx at %s:%u (%s)\n", static_cast<unsigned long>(record.result), record.file, record.line, record.function);
        return S_FALSE;
    });
    if (FAILED(installed))
    {
        std::fprintf(stderr, "Could not install the host test's DxUi reporter (0x%08lx).\n", static_cast<unsigned long>(installed));
        return 1;
    }
    static_assert(DxUi::Failure::ProtocolVersion == 2);
    host.SetDxUiHostServices({sizeof(RedXeDxUiHostServices), DxUi::Failure::ProtocolVersion, dxUi.Services()});
    TestFrameScheduler(success);
    TestContinuousFramePacing(success);
    TestSoakGrowthBudgets(success);
    TestRuntimeProbe(success);
    TestCheckedPageStaging(success);
    TestAdapterSelectionPolicy(success);
    TestRendererDeviceIdentity(success);
    TestWindowCapture(success);
    TestPageSwipePolicy(success);
    TestWidgetRaisePolicy(success);
    TestWidgetRaiseHost(success);
    TestHostChromeComposition(success);
    TestDockPlacement(success);
    TestDisplayEnumeration(success);
    TestDockPlacementRequests(success);
    TestDockAppBarRegistration(success);
    TestNoticeWindowPlacement(success);
    TestDockAutohidePolicy(success);
    TestDockSlidePolicy(success);
    TestDockCollapsedBarPolicy(success);
    TestDockCanvasHitTesting(success);
    TestDashboardSlideOffsetRetry(success);
    TestTrayIconPolicy(success);
    TestXeneonIsolation(success);
    TestTrayIconOwner(success);
    TestDockPresentation(success);
    TestDockPresentationRebuild(success);
    TestWidgetRaiseNative(success);
    TestReleaseHostIntegration(success);
    TestStudioClockScheduling(success);
    TestDeskClockScheduling(success);
    TestDebugHostComposition(success);
    TestDataProviderLookup(success);
    TestDataSourceLifetime(success);
    TestProcessViewerSubscription(success);
    TestProcessViewerSubscription(success); // Repeat with nonzero process-lifetime diagnostics.
    TestSystemDataViewers(success);
    TestProcessViewerScheduling(success);
    TestSubscriptionDrain(success);
    TestReservedSubscriptionDrain(success);
    TestGpuTargetSizeNotification(success);
    TestGpuPageLifetime(success);
    TestGpuResourceRetirement(success);
    TestRendererDeviceRecovery(success);
    TestGpuWidgetCallbackFailures(success);
    TestPageCallbackProbe(success);
    TestSharedPluginRuntime(success);
    TestHostRequestFrameAndWidgetStatus(success);
    TestWidgetSettingsPersist(success);
    TestHostJsonlLog(success);
    TestLogRetentionTransitions(success);
    TestStandardErrorLog(success);
    TestHostOwnedPlaceholderTiles(success);
    TestWidgetSlotRollback(success);
    TestAtomicWidgetStatusBindings(success);
    TestCompactProviderCache(success);
    TestDashboardBackground(success);
    TestUnmappedCatalogModulePlaceholder(success);
    TestShortTilePageControl(success);
    TestWeatherPluginConstructs(success);
    TestNetworkLane(success);
    TestHostActionQueue(success);
    TestQueuedInputAge(success);
    TestLaunchWorker(success);
    TestConstructionWork(success);
    TestConstructionPages(success);
    TestSessionEndDeadline(success);
    TestActionValidation(success);
    TestActionMonitorSelection(success);
    TestHeldInputTimer(success);
    TestServiceLifetime(success);
    TestRetiredServiceWarnings(success);
    TestLauncherPluginConstructs(success);
    TestPublishedArraySchema(success);
    TestPageEdgeAffordancePolicy(success);
    TestPageEdgeAffordanceGeometry(success);
    TestWheelNavigationPolicy(success);
    TestPageIndicatorGeometry(success);
    TestNonDivisibleGridEdges(success);
    TestPromoteStagedDashboard(success);
    TestSwipeRendersPartiallyOffscreenGpuWidgets(success);
    TestSettingsReloadKeepsCurrentPage(success);
    TestAdoptPrimaryDashboardIsTransactional(success);
    TestNativeWindowNeighborSwipe(success);
    TestHostDefaultsMatchPublishedDefaults(success);
    TestSlice1StateMachines(success);

    PluginHost::ShutdownProcessRuntime();
    DxUi::ShutdownNativeTextInputForCurrentThread();
    const HRESULT retired     = host.RetireDxUiModules();
    const HRESULT uninstalled = SUCCEEDED(retired) ? dxUi.Uninstall() : retired;
    if (FAILED(uninstalled))
    {
        // Preserve the STA, reporter and module image through termination if a fixture retains a provider.
        std::fprintf(stderr, "Host test DxUi teardown failed (0x%08lx).\n", static_cast<unsigned long>(uninstalled));
        (void)TerminateProcess(GetCurrentProcess(), 1);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    host.SetDxUiHostServices({});
    std::wcout << (success ? L"HostPluginTests passed.\n" : L"HostPluginTests failed.\n");
    return success ? 0 : 1;
}
