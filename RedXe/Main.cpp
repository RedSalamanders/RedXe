#include "Application.h"
#include "CommandLine.h"
#include "Common/CommandLineOutput.h"
#include "Common/FailureReports.h"
#include "Common/Resources.h"
#include "CrashHandler.h"
#include "DockOptions.h"
#include "MonitorDiagnostics.h"
#include "PluginHost.h"
#include "SettingsShell.h"
#include "resource.h"

#include <DxUi/DxUi.h>
#include <DxUi/Failure.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cwchar>
#include <intrin.h>
#include <memory>
#include <new>
#include <objbase.h>
#include <optional>
#include <shellapi.h>
#include <string>
#include <string_view>
#include <wil/resource.h>
#include <wil/result.h>
#include <windows.h>

#include <UIAutomationCoreApi.h>

namespace
{
// One optional `<switch> <value>` pair; false when the switch repeats or lacks its value.
[[nodiscard]] bool GetValueArgument(wchar_t* const* arguments, int argumentCount, std::wstring_view expected, std::wstring_view& value) noexcept
{
    value = {};
    for (int index = 1; index < argumentCount;)
    {
        const auto* entry = RedXeFindSwitch(arguments[index]);
        if (entry && entry->valueKind == RedXeSwitchValue::Separate && expected == entry->name)
        {
            const int valueIndex = index + 1;
            if (! value.empty() || valueIndex >= argumentCount || arguments[valueIndex][0] == L'\0')
            {
                return false;
            }
            value = arguments[valueIndex];
        }
        index = RedXeNextArgument(index, argumentCount, entry);
    }
    return true;
}

[[nodiscard]] bool ReadCrashTestDirectory(wchar_t* const* arguments, int argumentCount, std::wstring_view& directory) noexcept
{
    for (int index = 1; index < argumentCount;)
    {
        const auto* entry = RedXeFindSwitch(arguments[index]);
        if (entry && entry->id == RedXeSwitch::CrashTestDirectory)
        {
            if (! directory.empty())
                return false;
            directory = arguments[index] + std::wstring_view{entry->name}.size() + 1;
        }
        index = RedXeNextArgument(index, argumentCount, entry);
    }
    return true;
}

// Command-line text (the `--help` catalog or an argument error) goes to the console this process was started from
// (a GUI process has none of its own, so it attaches to the parent's), to a redirected stream as UTF-8, or, without
// either, to a message box unless `quiet` (an unattended run, RedXeIsUnattendedRun) forbids one.
void EmitCommandLineText(const std::wstring& text, bool error, bool quiet)
{
    const DWORD stream = error ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE;
    HANDLE output      = GetStdHandle(stream);
    bool attached      = false;
    if (! output || output == INVALID_HANDLE_VALUE)
    {
        attached = AttachConsole(ATTACH_PARENT_PROCESS) != FALSE;
        output   = GetStdHandle(stream);
    }
    const auto detach = wil::scope_exit([attached]() noexcept
    {
        if (attached)
            (void)FreeConsole();
    });
    if (output && output != INVALID_HANDLE_VALUE)
    {
        DWORD mode = 0;
        if (GetConsoleMode(output, &mode))
        {
            // The parent's prompt is already on screen: start on a fresh line.
            (void)RedXeWriteCommandLineText(output, L"\n");
        }
        if (RedXeWriteCommandLineText(output, text))
            return;
    }
    if (quiet)
    {
        OutputDebugStringW(text.c_str());
        return;
    }
    const auto title = RedXeResources::LoadStringResource(nullptr, IDS_COMMAND_LINE_TITLE);
    MessageBoxW(nullptr, text.c_str(), title.c_str(), static_cast<UINT>(MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION)));
}

// Route a missing or invalid value through the same terminal, redirection and unattended policy as other diagnostics.
void ReportCommandLineError(UINT textId, bool unattended) noexcept
{
    try
    {
        EmitCommandLineText(RedXeResources::LoadStringResource(nullptr, textId) + L"\n", true, unattended);
    }
    catch (...)
    {
        OutputDebugStringW(L"RedXe could not format a command-line diagnostic.\n");
    }
}

HRESULT ReportDxUiFailure(void*, const DxUi::Failure::Record& record) noexcept
{
    // The minidump reader uses Windows' mutable pointer types to read the original exception and context.
    EXCEPTION_POINTERS pointers{const_cast<EXCEPTION_RECORD*>(&record.exception), const_cast<CONTEXT*>(&record.context)};
    return CrashHandler::WriteFailureDump(&pointers);
}

HRESULT RetireDxUi(DxUi::Failure::ProcessHooks& hooks) noexcept
{
    DxUi::ShutdownNativeTextInputForCurrentThread();
    constexpr HRESULT busy            = HRESULT_FROM_WIN32(ERROR_BUSY);
    constexpr DWORD drainMilliseconds = 5'000;
    const ULONGLONG start             = GetTickCount64();
    std::optional<WPARAM> quit;
    const auto restoreQuit = wil::scope_exit([&]() noexcept
    {
        if (quit)
            PostQuitMessage(static_cast<int>(quit.value()));
    });
    auto& host             = PluginHost::Instance();
    for (;;)
    {
        host.ResumeRetainedShutdown();
        const HRESULT modules = host.RetireDxUiModules();
        const HRESULT retired = modules == S_OK ? hooks.Uninstall() : modules;
        if (retired != busy)
            return retired;
        const auto elapsed = GetTickCount64() - start;
        if (elapsed >= drainMilliseconds)
            return busy;
        RETURN_IF_FAILED(DxUi::Failure::InvokeNative(&UiaDisconnectAllProviders));
        const ULONGLONG afterDisconnect = GetTickCount64() - start;
        if (afterDisconnect >= drainMilliseconds)
            continue; // Check whether the disconnection retired the final provider before returning BUSY.
        const DWORD wait = static_cast<DWORD>(std::min<ULONGLONG>(50, drainMilliseconds - afterDisconnect));
        if (MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
            return HRESULT_FROM_WIN32(GetLastError());
        // The application closed its entry points. Dispatch a bounded batch for COM/UIA release delivery.
        for (unsigned count = 0; count < 64; ++count)
        {
            MSG pending{};
            if (! PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE))
                break;
            if (pending.message == WM_QUIT)
            {
                if (! quit)
                    quit = pending.wParam;
                continue;
            }
            (void)DxUi::Failure::InvokeNative(&DispatchMessageW, &pending);
        }
    }
}

int RunApplication(HINSTANCE instance, int showCommand) noexcept
try
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argumentCount = 0;
    const wil::unique_hlocal_ptr<wchar_t*> arguments{CommandLineToArgvW(GetCommandLineW(), &argumentCount)};
    if (! arguments)
    {
        return 1;
    }

    // Help wins over everything else on the line, and every other token must be a catalogued switch or its value
    // so a typo never runs the dashboard with a silently ignored option.
    const bool selfTest = RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::SelfTest);
    // test.ps1 runs the self-test and agents run captures unattended: such a run never waits on a modal box. Its caller
    // reads the exit code, the console or redirected output, and (for a capture) the JSONL log, and a failed Debug
    // check ends it with its report instead of a dialog.
    std::wstring_view screenshotPath;
    std::wstring_view crashProbeDirectory;
    std::wstring_view crashTestDirectory;
    const bool validCapture           = GetValueArgument(arguments.get(), argumentCount, RedXeSwitchName(RedXeSwitch::Screenshot), screenshotPath);
    const bool validCrashProbe        = GetValueArgument(arguments.get(), argumentCount, RedXeSwitchName(RedXeSwitch::CrashProbe), crashProbeDirectory);
    const bool validCrashDirectory    = ReadCrashTestDirectory(arguments.get(), argumentCount, crashTestDirectory);
    const bool screenshotSwitch       = ! validCapture || ! screenshotPath.empty();
    const bool crashProbe             = ! validCrashProbe || ! crashProbeDirectory.empty();
    const bool crashTest              = RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::CrashTest);
    const bool stackOverflowCrashTest = RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::CrashTestStackOverflow);
    const bool workerCrashTest        = RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::CrashTestWorker);
    const int crashModes              = static_cast<int>(crashProbe) + crashTest + stackOverflowCrashTest + workerCrashTest;
    const bool unattended             = RedXeIsUnattendedRun(selfTest, screenshotSwitch) || crashModes != 0 || ! crashTestDirectory.empty();
    if (unattended)
    {
        RedXeFailureReports::RouteAwayFromDialogs();
    }
    try
    {
        if (RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::Help))
        {
            EmitCommandLineText(RedXeFormatCommandLineHelp(), false, unattended);
            return 0;
        }
        if (const wchar_t* unknown = RedXeFindUnknownArgument(arguments.get(), argumentCount))
        {
            EmitCommandLineText(
                RedXeResources::FormatStringResource(nullptr, IDS_COMMAND_UNKNOWN_ARGUMENT, std::wstring_view(unknown)) + L"\n", true, unattended);
            return 2;
        }
        if (RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::EditSettings))
        {
            std::wstring_view path;
            if (argumentCount != 3 || ! GetValueArgument(arguments.get(), argumentCount, RedXeSwitchName(RedXeSwitch::EditSettings), path) || path.empty())
            {
                ReportCommandLineError(IDS_USAGE_EDIT_SETTINGS, unattended);
                return 2;
            }
            return SUCCEEDED(RedXeSettingsShell::OpenEditor(path.data())) ? 0 : 1;
        }
        // --redmonitor and --redmonitor-probe end the run alone on the line, before settings, plugins or windows exist
        // (Core_RedMonitorIntegration.md). The probe is RedMonitor's unattended cross-application test: never a box.
        for (const RedXeSwitch monitorSwitch : {RedXeSwitch::RedMonitor, RedXeSwitch::RedMonitorProbe})
        {
            const wchar_t* const name = RedXeSwitchName(monitorSwitch);
            if (! RedXeHasSwitch(arguments.get(), argumentCount, monitorSwitch))
            {
                continue;
            }
            const bool probe = monitorSwitch == RedXeSwitch::RedMonitorProbe;
            if (argumentCount != 2)
            {
                EmitCommandLineText(
                    RedXeResources::FormatStringResource(nullptr, IDS_COMMAND_USE_ALONE, std::wstring_view(name)) + L"\n", true, unattended || probe);
                return 2;
            }
            if (probe)
            {
                const int probeExit = MonitorDiagnostics::RunProbe();
                EmitCommandLineText(MonitorDiagnostics::DescribeProbeResult(probeExit), probeExit != 0, true);
                return probeExit;
            }
            const unsigned long launch = MonitorDiagnostics::LaunchViewer();
            if (launch != ERROR_SUCCESS)
            {
                EmitCommandLineText(MonitorDiagnostics::DescribeLaunchFailure(launch), true, unattended);
                return 1;
            }
            return 0;
        }
    }
    catch (...)
    {
        return 2;
    }

    const bool forceWarp  = selfTest || RedXeHasSwitch(arguments.get(), argumentCount, RedXeSwitch::Warp);
    uint32_t probeSeconds = 0;
    if (! RedXeParseProbeArguments(arguments.get(), argumentCount, probeSeconds))
    {
        ReportCommandLineError(IDS_USAGE_PROBE, unattended);
        return 2;
    }
    std::wstring_view settingsPath;
    if (! GetValueArgument(arguments.get(), argumentCount, RedXeSwitchName(RedXeSwitch::Settings), settingsPath))
    {
        ReportCommandLineError(IDS_USAGE_SETTINGS, unattended);
        return 2;
    }
    // Documentation capture: --screenshot <png> [--page <id>] [--widget <ordinal>] [--after <milliseconds>] runs
    // the dashboard, jumps to the page, waits, captures its own window (or one tile), and exits (0 with the PNG
    // written, 8 without it).
    std::wstring_view screenshotPage;
    std::wstring_view screenshotWidget;
    std::wstring_view screenshotDelay;
    if (! validCapture || ! GetValueArgument(arguments.get(), argumentCount, RedXeSwitchName(RedXeSwitch::Page), screenshotPage) ||
        ! GetValueArgument(arguments.get(), argumentCount, RedXeSwitchName(RedXeSwitch::Widget), screenshotWidget) ||
        ! GetValueArgument(arguments.get(), argumentCount, RedXeSwitchName(RedXeSwitch::After), screenshotDelay))
    {
        ReportCommandLineError(IDS_USAGE_CAPTURE, unattended);
        return 2;
    }
    uint32_t screenshotDelayMilliseconds = 3000;
    uint32_t screenshotWidgetOrdinal     = UINT32_MAX;
    if (! screenshotDelay.empty())
    {
        if (! RedXeParseDecimal(screenshotDelay, 1, 120'000, screenshotDelayMilliseconds))
        {
            ReportCommandLineError(IDS_USAGE_CAPTURE_DELAY, unattended);
            return 2;
        }
    }
    if (! screenshotWidget.empty())
    {
        if (! RedXeParseDecimal(screenshotWidget, 0, 1023, screenshotWidgetOrdinal))
        {
            ReportCommandLineError(IDS_USAGE_CAPTURE_WIDGET, unattended);
            return 2;
        }
    }
    // A capture run (the self-test ignores --screenshot): unattended, and exit 8 whenever it wrote no PNG.
    const bool screenshotRun = ! screenshotPath.empty() && ! selfTest;
    // Screen-edge dock for this run: --dock <edge>[@<monitor>] [--dock-mode fixed|autohide]
    // [--dock-thickness <dips>] [--dock-reserve on|off] [--dock-peek <pixels>]. Each switch overrides the same
    // member of the settings document's `dock` object for the process lifetime (UI_Windowing.md).
    DockOverrides dockOverrides{};
    {
        struct DockSwitch final
        {
            const wchar_t* name;
            bool (*parse)(std::wstring_view, DockOverrides&) noexcept;
            UINT usageId;
        };
        constexpr DockSwitch dockSwitches[]{
            {RedXeSwitchName(RedXeSwitch::Dock), ParseDockEdgeArgument, IDS_USAGE_DOCK},
            {RedXeSwitchName(RedXeSwitch::DockMode), ParseDockModeArgument, IDS_USAGE_DOCK_MODE},
            {RedXeSwitchName(RedXeSwitch::DockThickness), ParseDockThicknessArgument, IDS_USAGE_DOCK_THICKNESS},
            {RedXeSwitchName(RedXeSwitch::DockReserve), ParseDockReserveArgument, IDS_USAGE_DOCK_RESERVE},
            {RedXeSwitchName(RedXeSwitch::DockPeek), ParseDockPeekArgument, IDS_USAGE_DOCK_PEEK},
        };
        for (const DockSwitch& dockSwitch : dockSwitches)
        {
            std::wstring_view value;
            if (! GetValueArgument(arguments.get(), argumentCount, dockSwitch.name, value) || (! value.empty() && ! dockSwitch.parse(value, dockOverrides)))
            {
                ReportCommandLineError(dockSwitch.usageId, unattended);
                return 2;
            }
        }
    }
    if (! validCrashProbe || ! validCrashDirectory || crashModes > 1 || (! crashTestDirectory.empty() && (crashModes == 0 || crashProbe)))
    {
        ReportCommandLineError(IDS_USAGE_CRASH_PROBE, unattended);
        return 2;
    }
    if (crashModes == 1)
    {
        const auto directory = crashProbe ? crashProbeDirectory : crashTestDirectory;
        if (directory.empty() || FAILED(CrashHandler::SetCrashDirectoryForTesting(directory.data())))
        {
            ReportCommandLineError(IDS_USAGE_CRASH_PROBE, true);
            return 2;
        }
        if (stackOverflowCrashTest)
        {
            CrashHandler::TriggerStackOverflowCrashTest();
        }
        if (workerCrashTest)
        {
            const HRESULT result = CrashHandler::TriggerWorkerCrashTest();
            EmitCommandLineText(
                RedXeResources::FormatStringResource(nullptr, IDS_COMMAND_WORKER_CRASH_FAILED, static_cast<unsigned>(result)) + L"\n", true, true);
            return 2;
        }
        CrashHandler::TriggerCrashTest();
    }

    if (! unattended && probeSeconds == 0)
    {
        CrashHandler::EnableReports();
    }

    if (argumentCount == 1)
    {
        // Only a bare start may open the optional Debug viewer; help, tests, probes and every switch never do.
        MonitorDiagnostics::QueueOptionalDebugViewerLaunch();
    }

    // Retire text services, plugin modules and UIA callbacks before balancing the process STA.
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(apartment))
    {
        // An existing MTA cannot run RedXe's OLE and text services. Balance only a successful STA initialization.
        OutputDebugStringW(L"RedXe: the UI thread could not enter its COM STA.\n");
        return 1;
    }
    const auto uninitialize = wil::scope_exit([]() noexcept { CoUninitialize(); });
    DxUi::Failure::ProcessHooks failureHooks;
    if (FAILED(failureHooks.Install(&ReportDxUiFailure)))
        return 1;
    static_assert(DxUi::Failure::ProtocolVersion == 2);
    PluginHost::Instance().SetDxUiHostServices({sizeof(RedXeDxUiHostServices), DxUi::Failure::ProtocolVersion, failureHooks.Services()});
    auto retire = wil::scope_exit([&]() noexcept
    {
        PluginHost::ShutdownProcessRuntime();
        const HRESULT result = RetireDxUi(failureHooks);
        if (FAILED(result))
        {
            // Returning through CRT DLL teardown can destroy a busy module's registration before its providers
            // release. Keep the STA, reporter and mapped image valid up to process termination on this path.
            OutputDebugStringW(L"RedXe: DxUi providers or workers did not retire before process exit.\n");
            (void)TerminateProcess(GetCurrentProcess(), 1);
            __fastfail(FAST_FAIL_FATAL_APP_EXIT);
        }
        PluginHost::Instance().SetDxUiHostServices({});
    });

    int exitCode = 1;
    {
        const std::unique_ptr<Application> application{new (std::nothrow) Application(instance, forceWarp)};
        if (! application)
        {
            // Nothing ran, so a --screenshot run wrote no PNG.
            exitCode = screenshotRun ? RedXeScreenshotExitCode(1, false) : 1;
        }
        else
        {
            if (selfTest)
            {
                PluginHost::Instance().SetNetworkAccessEnabled(false);
            }
            if (dockOverrides.Any() && ! selfTest)
            {
                application->SetDockOverrides(dockOverrides);
            }
            if (unattended)
            {
                application->SetUnattended();
            }
            if (! selfTest)
                application->SetProbeInterval(probeSeconds);
            if (screenshotRun)
            {
                // The first request of the process, so never busy; the window closes once the capture has run.
                (void)application->RequestScreenshot(screenshotPath, screenshotPage, screenshotDelayMilliseconds, screenshotWidgetOrdinal, true);
            }
            exitCode = selfTest ? application->RunSelfTest(settingsPath) : application->Run(showCommand, settingsPath);
            // Exit 8 unless the PNG was written, including a run that ended before its capture finished and one that
            // a startup, graphics, or rendering failure closed first.
            if (screenshotRun)
            {
                exitCode = RedXeScreenshotExitCode(exitCode, SUCCEEDED(application->FinishScreenshot()));
            }
        }
    }

    if (screenshotRun && exitCode != 0)
    {
        // A capture run's failure is its exit code, this record (once the settings load has opened the log), and the
        // debugger output, never a message box (RedXeShowsExitCodeBox below).
        std::array<char, 96> message{};
        (void)std::snprintf(message.data(), message.size(), "RedXe exited with code %d (%s).", exitCode, RedXeExitCodeName(exitCode));
        (void)RedXeHostLog(PluginHost::Instance().Interface(), RedXeLogLevelError, nullptr, nullptr, "failure-exit", message.data());
        OutputDebugStringW(exitCode == kRedXeScreenshotFailedExitCode ? L"RedXe could not capture the screenshot.\n"
                                                                      : L"RedXe failed after it wrote the screenshot. See the debugger output.\n");
    }

    // Every widget, provider, and subscription is released with the Application above. Release the process plugin
    // runtime here so its acquisition worker is joined and optional RedXePluginShutdown runs exactly once per module.
    retire.reset();

    if (RedXeShowsExitCodeBox(exitCode, selfTest, screenshotSwitch))
    {
        UINT message = IDS_EXIT_STARTUP_FAILED;
        switch (exitCode)
        {
            case 1: message = IDS_EXIT_SETTINGS_FAILED; break;
            case 2: message = IDS_EXIT_WINDOW_FAILED; break;
            case 3: message = IDS_EXIT_PLUGINS_FAILED; break;
            case 5: message = IDS_EXIT_RENDERER_FAILED; break;
            case 7: message = IDS_EXIT_WATCHER_FAILED; break;
            default: break;
        }
        // Destroying the main window posted a WM_QUIT that no loop retrieved on these paths, and a modal loop that
        // finds one ends at once. Discard it so the box waits for the user; wWinMain returns the exit code directly.
        MSG quit{};
        (void)PeekMessageW(&quit, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE);
        RedXeResources::MessageBoxResource(nullptr, nullptr, message, IDS_PRODUCT_TITLE, MB_OK | MB_ICONERROR);
    }
    return exitCode;
}
catch (...)
{
    OutputDebugStringW(L"RedXe could not complete its startup or command-line operation.\n");
    return 1;
}

int RunWithCrashBoundary(HINSTANCE instance, int showCommand) noexcept
{
    __try
    {
        return RunApplication(instance, showCommand);
    }
    __except (CrashHandler::WriteDumpForException(GetExceptionInformation()))
    {
        OutputDebugStringW(L"RedXe terminated after an unhandled exception; a diagnostic dump was requested.\n");
        // Ended here like every other fatal path: returning from wWinMain would let CRT exit shut the process plugin
        // runtime down (service drains, worker joins, RedXePluginShutdown) inside the crashed process.
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(CrashHandler::kCrashExitCode));
        __assume(false);
    }
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand)
{
    MonitorDiagnostics::Initialize();
    CrashHandler::Install();
    return RunWithCrashBoundary(instance, showCommand);
}
