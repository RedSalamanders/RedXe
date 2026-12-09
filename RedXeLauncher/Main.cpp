// RedXeLauncher: the executable behind the winget command alias.
//
// winget installs the portable package under its own packages root and exposes the `RedXe` command as a symbolic
// link in its Links directory. A process started through that link resolves app-local DLLs, `Plugins\`, and
// `Settings\` against the link's directory, not the package, so RedXe.exe itself cannot be the alias target.
// This dependency-free shim resolves its own final path through the link, then starts the package-root RedXe.exe
// by absolute path with the package as working directory and every argument passed through unchanged.
//
// A normal dashboard launch returns to the console at once. Modes that finish on their own (--help, --self-test,
// --screenshot, the crash harness, an unknown argument) are awaited so the caller sees their output and exit code.
#include <windows.h>

#include "Common/CommandLineOutput.h"
#include "Common/Resources.h"
#include "RedXe/CommandLine.h"
#include "RedXe/resource.h"

#include <shellapi.h>

#include <string>
#include <string_view>
#include <vector>

#include <wil/resource.h>

namespace
{
constexpr wchar_t kTargetExecutable[] = L"RedXe.exe";
template <class... Args> int ReportError(bool unattended, UINT id, Args&&... args)
{
    auto text = RedXeResources::FormatStringResource(nullptr, id, std::forward<Args>(args)...);
    if (! RedXeWriteCommandLineText(GetStdHandle(STD_ERROR_HANDLE), text + L"\n") && ! unattended)
    {
        const auto title = RedXeResources::LoadStringResource(nullptr, IDS_PRODUCT_TITLE);
        (void)MessageBoxW(nullptr, text.c_str(), title.c_str(), MB_OK | MB_ICONERROR);
    }
    return 1;
}

[[nodiscard]] std::wstring StripLongPathPrefix(std::wstring path)
{
    constexpr std::wstring_view kUncPrefix = LR"(\\?\UNC\)";
    constexpr std::wstring_view kDosPrefix = LR"(\\?\)";
    if (path.starts_with(kUncPrefix))
    {
        return LR"(\\)" + path.substr(kUncPrefix.size());
    }
    if (path.starts_with(kDosPrefix))
    {
        return path.substr(kDosPrefix.size());
    }
    return path;
}

// The path this process was started through, which is the winget link when launched by alias.
[[nodiscard]] std::wstring GetLaunchedModulePath()
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD written = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (written == 0)
        {
            return {};
        }
        if (written < path.size())
        {
            path.resize(written);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

// The file the launched path finally denotes, with every symbolic link and junction resolved.
[[nodiscard]] std::wstring ResolveFinalPath(const std::wstring& path)
{
    const wil::unique_hfile file(CreateFileW(
        path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (! file)
    {
        return {};
    }

    std::wstring resolved(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD written =
            GetFinalPathNameByHandleW(file.get(), resolved.data(), static_cast<DWORD>(resolved.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (written == 0)
        {
            return {};
        }
        if (written < resolved.size())
        {
            resolved.resize(written);
            return StripLongPathPrefix(std::move(resolved));
        }
        resolved.resize(static_cast<size_t>(written) + 1);
    }
}

[[nodiscard]] std::wstring GetParentDirectory(std::wstring_view path)
{
    const size_t separator = path.find_last_of(L"\\/");
    return separator == std::wstring_view::npos ? std::wstring{} : std::wstring(path.substr(0, separator));
}

// CommandLineToArgvW-compatible quoting so RedXe.exe parses exactly the arguments this process received.
[[nodiscard]] std::wstring QuoteArgument(std::wstring_view argument)
{
    if (argument.empty())
    {
        return L"\"\"";
    }
    if (argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos)
    {
        return std::wstring(argument);
    }

    std::wstring quoted(1, L'"');
    size_t backslashes = 0;
    for (const wchar_t character : argument)
    {
        if (character == L'\\')
        {
            ++backslashes;
            continue;
        }
        if (character == L'"')
        {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(character);
            backslashes = 0;
            continue;
        }
        quoted.append(backslashes, L'\\');
        backslashes = 0;
        quoted.push_back(character);
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

[[nodiscard]] HANDLE StandardHandle(DWORD standardHandle) noexcept
{
    const HANDLE handle = GetStdHandle(standardHandle);
    return handle == INVALID_HANDLE_VALUE ? nullptr : handle;
}

int Launch()
{
    // The shipping shim uses a static CRT. The instrumented ASan profile uses the shared debug CRT.
    (void)SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);

    int argumentCount = 0;
    const wil::unique_hlocal_ptr<wchar_t*> arguments(CommandLineToArgvW(GetCommandLineW(), &argumentCount));
    if (! arguments)
        return ReportError(true, IDS_LAUNCHER_ARGUMENTS_FAILED, GetLastError());
    const bool wait = RedXeLauncherWaits(arguments.get(), argumentCount);

    const std::wstring launchedPath = GetLaunchedModulePath();
    if (launchedPath.empty())
    {
        return ReportError(wait, IDS_LAUNCHER_MODULE_PATH_FAILED, GetLastError());
    }
    const std::wstring finalPath = ResolveFinalPath(launchedPath);
    if (finalPath.empty())
    {
        return ReportError(wait, IDS_LAUNCHER_RESOLVE_FAILED, launchedPath, GetLastError());
    }
    const std::wstring packageDirectory = GetParentDirectory(finalPath);
    if (packageDirectory.empty())
    {
        return ReportError(wait, IDS_LAUNCHER_PACKAGE_DIRECTORY_FAILED, finalPath);
    }
    const std::wstring targetPath = packageDirectory + L"\\" + kTargetExecutable;
    if (GetFileAttributesW(targetPath.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        return ReportError(wait, IDS_LAUNCHER_TARGET_MISSING, targetPath);
    }

    std::wstring commandLine = QuoteArgument(targetPath);
    for (int index = 1; index < argumentCount; ++index)
    {
        commandLine.push_back(L' ');
        commandLine.append(QuoteArgument(arguments.get()[index] ? std::wstring_view(arguments.get()[index]) : std::wstring_view{}));
    }
    std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
    mutableCommandLine.push_back(L'\0');

    // Hand the console (or a redirection) to RedXe.exe so `RedXe --help > file` and terminal output work
    // even though RedXe.exe is a GUI-subsystem image.
    STARTUPINFOW startup{};
    startup.cb         = sizeof(startup);
    startup.dwFlags    = STARTF_USESTDHANDLES;
    startup.hStdInput  = StandardHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = StandardHandle(STD_OUTPUT_HANDLE);
    startup.hStdError  = StandardHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION process{};
    if (! CreateProcessW(targetPath.c_str(), mutableCommandLine.data(), nullptr, nullptr, TRUE, 0, nullptr, packageDirectory.c_str(), &startup, &process))
    {
        return ReportError(wait, IDS_LAUNCHER_START_FAILED, targetPath, GetLastError());
    }
    const wil::unique_handle processHandle(process.hProcess);
    const wil::unique_handle threadHandle(process.hThread);

    if (! wait)
    {
        return 0;
    }
    if (WaitForSingleObject(processHandle.get(), INFINITE) != WAIT_OBJECT_0)
    {
        return ReportError(wait, IDS_LAUNCHER_WAIT_FAILED, targetPath, GetLastError());
    }
    DWORD exitCode = 1;
    if (! GetExitCodeProcess(processHandle.get(), &exitCode))
    {
        return ReportError(wait, IDS_LAUNCHER_EXIT_FAILED, targetPath, GetLastError());
    }
    // The CRT hands wmain's int to ExitProcess unchanged, so an NTSTATUS crash code reaches the caller bit for bit.
    return static_cast<int>(exitCode);
}
} // namespace

int wmain()
try
{
    return Launch();
}
catch (...)
{
    constexpr char message[] = "RedXe Launcher could not complete the request.\n";
    DWORD written            = 0;
    const HANDLE error       = StandardHandle(STD_ERROR_HANDLE);
    if (! error || ! WriteFile(error, message, sizeof(message) - 1U, &written, nullptr))
        OutputDebugStringA(message);
    return 1;
}
