#include "CrashHandler.h"
#include "Common/Resources.h"
#include "resource.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <exception>
#include <iterator>
#include <shellapi.h>
#include <shlobj_core.h>
#include <string_view>
#include <strsafe.h>
#include <utility>

#include <dbghelp.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

namespace CrashHandler
{
namespace
{
constexpr wchar_t kCrashDirectorySuffix[]      = L"RedXe\\Crashes";
constexpr wchar_t kMarkerFileName[]            = L"last_crash.txt";
constexpr std::wstring_view kOwnedReportPrefix = L"RedXe-report-";
#if defined(ENABLE_TESTS)
constexpr DWORD kCrashExceptionCode = 0xE000CAFEU;
#endif
constexpr size_t kPathCapacity                = 1024;
constexpr ULONG kFatalPathStackGuaranteeBytes = 128U * 1024U;

std::atomic<bool> g_installed{false};
std::atomic<bool> g_pathsReady{false};
std::atomic<DWORD> g_dumpOwner{0};
wil::unique_handle g_dumpFinished;
wchar_t g_crashDirectory[kPathCapacity]{};
wchar_t g_markerPath[kPathCapacity]{};
wchar_t g_dumpPath[kPathCapacity]{};
wchar_t g_markerTemporaryPath[kPathCapacity]{};
#if defined(ENABLE_TESTS)
volatile LONG g_stackConsumptionDepth = 0;
#endif

wil::unique_hmodule g_dbgHelp;
decltype(&MiniDumpWriteDump) g_miniDumpWriteDump = nullptr;

void PrepareDumpWriter() noexcept
{
    if (g_dbgHelp)
        return;

    g_dbgHelp.reset(LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (g_dbgHelp)
    {
// Named export is bound to the Windows ABI. GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
        g_miniDumpWriteDump = reinterpret_cast<decltype(g_miniDumpWriteDump)>(GetProcAddress(g_dbgHelp.get(), "MiniDumpWriteDump"));
    }
}

[[nodiscard]] HRESULT SetCrashDirectory(const wchar_t* directory) noexcept
{
    if (! directory || directory[0] == L'\0')
    {
        return E_INVALIDARG;
    }

    g_pathsReady.store(false, std::memory_order_release);

    wchar_t absolutePath[kPathCapacity]{};
    const DWORD length = GetFullPathNameW(directory, static_cast<DWORD>(std::size(absolutePath)), absolutePath, nullptr);
    if (length == 0)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (length >= std::size(absolutePath))
    {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    size_t trimmedLength = length;
    while (trimmedLength > 3 && (absolutePath[trimmedLength - 1] == L'\\' || absolutePath[trimmedLength - 1] == L'/'))
    {
        absolutePath[--trimmedLength] = L'\0';
    }

    HRESULT result = StringCchCopyW(g_crashDirectory, std::size(g_crashDirectory), absolutePath);
    if (SUCCEEDED(result))
    {
        result = StringCchPrintfW(g_markerPath, std::size(g_markerPath), L"%s\\%s", absolutePath, kMarkerFileName);
    }
    if (FAILED(result))
    {
        g_crashDirectory[0] = L'\0';
        g_markerPath[0]     = L'\0';
        return result;
    }

    PrepareDumpWriter();
    g_pathsReady.store(true, std::memory_order_release);
    return S_OK;
}

void ConfigureDefaultCrashDirectory() noexcept
{
    PWSTR localAppDataValue = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &localAppDataValue)))
    {
        return;
    }
    wil::unique_cotaskmem_string localAppData{localAppDataValue};

    wchar_t directory[kPathCapacity]{};
    if (SUCCEEDED(StringCchPrintfW(directory, std::size(directory), L"%s\\%s", localAppData.get(), kCrashDirectorySuffix)))
    {
        const int error = SHCreateDirectoryExW(nullptr, directory, nullptr);
        if (error == ERROR_SUCCESS || error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)
            static_cast<void>(SetCrashDirectory(directory));
    }
}

bool IsOrdinaryLocalDirectory(const wchar_t* directory) noexcept
{
    wchar_t path[kPathCapacity]{};
    if (! directory || FAILED(StringCchCopyW(path, std::size(path), directory)) || wcslen(path) < 3 || path[1] != L':' || path[2] != L'\\')
    {
        return false;
    }
    const wchar_t volume[]{path[0], L':', L'\\', L'\0'};
    if (GetDriveTypeW(volume) != DRIVE_FIXED)
    {
        return false;
    }
    for (wchar_t* end = path + 3;; ++end)
    {
        if (*end != L'\\' && *end != L'\0')
        {
            continue;
        }
        const wchar_t separator = std::exchange(*end, L'\0');
        const DWORD attrs       = GetFileAttributesW(path);
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        {
            return false;
        }
        if (! separator)
        {
            return true;
        }
        *end = separator;
    }
}

[[nodiscard]] bool BuildDumpPath(wchar_t (&dumpPath)[kPathCapacity]) noexcept
{
    SYSTEMTIME time{};
    GetLocalTime(&time);

    return SUCCEEDED(StringCchPrintfW(dumpPath,
                                      std::size(dumpPath),
                                      L"%s\\%s%04u%02u%02u-%02u%02u%02u-p%lu-t%lu.dmp",
                                      g_crashDirectory,
                                      kOwnedReportPrefix.data(),
                                      static_cast<unsigned>(time.wYear),
                                      static_cast<unsigned>(time.wMonth),
                                      static_cast<unsigned>(time.wDay),
                                      static_cast<unsigned>(time.wHour),
                                      static_cast<unsigned>(time.wMinute),
                                      static_cast<unsigned>(time.wSecond),
                                      static_cast<unsigned long>(GetCurrentProcessId()),
                                      static_cast<unsigned long>(GetCurrentThreadId())));
}

[[nodiscard]] bool ReplacePathExtension(wchar_t (&path)[kPathCapacity], const wchar_t* extensionValue) noexcept
{
    wchar_t* extension = wcsrchr(path, L'.');
    if (! extension)
    {
        return false;
    }
    const size_t remaining = std::size(path) - static_cast<size_t>(extension - path);
    return SUCCEEDED(StringCchCopyW(extension, remaining, extensionValue));
}

[[nodiscard]] bool WriteMiniDumpFile(HANDLE file, EXCEPTION_POINTERS* exceptionPointers) noexcept
{
    MINIDUMP_EXCEPTION_INFORMATION exceptionInformation{GetCurrentThreadId(), exceptionPointers, FALSE};
    constexpr auto type = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
    return g_miniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type, exceptionPointers ? &exceptionInformation : nullptr, nullptr, nullptr) &&
           FlushFileBuffers(file);
}

[[nodiscard]] bool WriteAll(HANDLE file, const void* data, DWORD byteCount) noexcept
{
    const auto* next = static_cast<const std::byte*>(data);
    DWORD remaining  = byteCount;
    while (remaining > 0)
    {
        DWORD written = 0;
        if (! WriteFile(file, next, remaining, &written, nullptr) || written == 0)
        {
            return false;
        }
        next += written;
        remaining -= written;
    }
    return true;
}

[[nodiscard]] bool WriteWideText(HANDLE file, const wchar_t* text) noexcept
{
    const size_t byteCount = wcslen(text) * sizeof(wchar_t);
    return byteCount <= MAXDWORD && WriteAll(file, text, static_cast<DWORD>(byteCount));
}

// Owned by the first-writer gate. The faulting thread needs neither symbol context nor a stack-sized formatting buffer.
CONTEXT g_reportContext{};
wchar_t g_reportText[512]{};

[[nodiscard]] bool WriteCrashReportFile(const wchar_t* reportPath, EXCEPTION_POINTERS* exceptionPointers) noexcept
{
    wil::unique_hfile report{CreateFileW(reportPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (! report)
        return false;

    const auto* record  = exceptionPointers ? exceptionPointers->ExceptionRecord : nullptr;
    const auto* context = exceptionPointers ? exceptionPointers->ContextRecord : nullptr;
    if (! context)
    {
        RtlCaptureContext(&g_reportContext);
        context = &g_reportContext;
    }
#if defined(_M_X64)
    constexpr wchar_t architecture[] = L"x64";
    const auto pc                    = context->Rip;
#elif defined(_M_ARM64)
    constexpr wchar_t architecture[] = L"ARM64";
    const auto pc                    = context->Pc;
#endif
    const auto address = record ? reinterpret_cast<UINT_PTR>(record->ExceptionAddress) : pc;
    const HRESULT formatted =
        StringCchPrintfW(g_reportText,
                         std::size(g_reportText),
                         L"ExceptionCode=0x%08lX\r\nExceptionAddress=0x%016llX\r\nProcessId=%lu\r\nThreadId=%lu\r\nArchitecture=%s\r\n\r\n"
                         L"Callstack:\r\n00 0x%016llX (unknown)!(unknown)+0x0\r\nFrameCount=1\r\n",
                         record ? record->ExceptionCode : 0UL,
                         static_cast<unsigned long long>(address),
                         GetCurrentProcessId(),
                         GetCurrentThreadId(),
                         architecture,
                         static_cast<unsigned long long>(pc != 0 ? pc : address));
    constexpr wchar_t bom = 0xFEFF;
    if (FAILED(formatted) || ! WriteAll(report.get(), &bom, sizeof(bom)) || ! WriteWideText(report.get(), g_reportText) || ! FlushFileBuffers(report.get()))
    {
        report.reset();
        (void)DeleteFileW(reportPath);
        return false;
    }
    return true;
}

void WriteMarkerFile(const wchar_t* dumpPath) noexcept
{
    if (FAILED(StringCchPrintfW(g_markerTemporaryPath, std::size(g_markerTemporaryPath), L"%s.pending", dumpPath)))
    {
        return;
    }
    wil::unique_hfile marker(CreateFileW(g_markerTemporaryPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (! marker)
    {
        return;
    }

    constexpr wchar_t bom = 0xFEFF;
    const bool complete   = WriteAll(marker.get(), &bom, sizeof(bom)) && WriteWideText(marker.get(), dumpPath) && FlushFileBuffers(marker.get());
    marker.reset();
    if (! complete || ! MoveFileExW(g_markerTemporaryPath, g_markerPath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        static_cast<void>(DeleteFileW(g_markerTemporaryPath));
    }
}

HRESULT WriteDumpAndMarker(EXCEPTION_POINTERS* exceptionPointers) noexcept
{
    if (! g_pathsReady.load(std::memory_order_acquire))
    {
        return E_FAIL;
    }
    const DWORD thread = GetCurrentThreadId();
    DWORD owner{};
    if (! g_dumpOwner.compare_exchange_strong(owner, thread, std::memory_order_acq_rel))
    {
        if (owner != thread && g_dumpFinished)
        {
            static_cast<void>(WaitForSingleObject(g_dumpFinished.get(), 10000));
        }
        return E_FAIL;
    }
    const auto completed = wil::scope_exit([]() noexcept
    {
        if (g_dumpFinished)
            static_cast<void>(SetEvent(g_dumpFinished.get()));
    });
    if (! g_miniDumpWriteDump || ! BuildDumpPath(g_dumpPath))
    {
        return E_FAIL;
    }

    // Keep an exclusive writer open until the report and marker are finished, so retention cannot split the pair.
    wil::unique_hfile dump{CreateFileW(g_dumpPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (! dump)
        return E_FAIL;
    if (! WriteMiniDumpFile(dump.get(), exceptionPointers))
    {
        dump.reset();
        (void)DeleteFileW(g_dumpPath);
        return E_FAIL;
    }
    if (ReplacePathExtension(g_dumpPath, L".txt"))
    {
        static_cast<void>(WriteCrashReportFile(g_dumpPath, exceptionPointers));
        if (! ReplacePathExtension(g_dumpPath, L".dmp"))
        {
            return E_FAIL;
        }
    }
    WriteMarkerFile(g_dumpPath);
    return S_OK;
}

#if defined(ENABLE_TESTS)
// The recursion is deliberate: this exists only behind --crash-test-stack-overflow.
// Its volatile stack touches intentionally use the selected ARM64 volatile model.
// Owner: RedXe crash-test maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4717)
#if defined(_M_ARM64)
#pragma warning(disable : 4746)
#endif
__declspec(noinline) ULONG_PTR ConsumeStackUntilOverflow() noexcept
{
    volatile unsigned char stackBlock[4096]{};
    const LONG depth      = InterlockedIncrement(&g_stackConsumptionDepth);
    const size_t index    = static_cast<size_t>(depth) % std::size(stackBlock);
    stackBlock[index]     = static_cast<unsigned char>(depth);
    const ULONG_PTR child = ConsumeStackUntilOverflow();
    return child + stackBlock[index];
}
#pragma warning(pop)
#endif

LONG WINAPI UnhandledExceptionFilterThunk(EXCEPTION_POINTERS* exceptionPointers) noexcept
{
    (void)WriteDumpAndMarker(exceptionPointers);
    return EXCEPTION_EXECUTE_HANDLER;
}

[[noreturn]] void TerminateProcessAfterDump() noexcept
{
    (void)WriteDumpAndMarker(nullptr);
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(kCrashExitCode));
    __assume(false);
}

void TerminateHandler() noexcept
{
    TerminateProcessAfterDump();
}

void __cdecl PureCallHandler() noexcept
{
    TerminateProcessAfterDump();
}

void __cdecl InvalidParameterHandler(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) noexcept
{
    TerminateProcessAfterDump();
}

void __cdecl AbortHandler(int) noexcept
{
    TerminateProcessAfterDump();
}

[[nodiscard]] bool ReadMarkerDumpPath(HANDLE marker, wchar_t (&dumpPath)[kCrashNoticePathCapacity]) noexcept
{
    LARGE_INTEGER size{};
    if (! GetFileSizeEx(marker, &size) || size.QuadPart <= 0 || size.QuadPart > static_cast<LONGLONG>(sizeof(dumpPath) - sizeof(wchar_t)) ||
        (size.QuadPart % sizeof(wchar_t)) != 0)
    {
        return false;
    }

    DWORD bytesRead = 0;
    if (! ReadFile(marker, dumpPath, static_cast<DWORD>(size.QuadPart), &bytesRead, nullptr) || bytesRead != static_cast<DWORD>(size.QuadPart))
    {
        dumpPath[0] = L'\0';
        return false;
    }

    size_t characterCount    = bytesRead / sizeof(wchar_t);
    dumpPath[characterCount] = L'\0';
    size_t start             = dumpPath[0] == 0xFEFF ? 1U : 0U;
    while (characterCount > start)
    {
        const wchar_t character = dumpPath[characterCount - 1];
        if (character != L'\0' && character != L'\r' && character != L'\n' && character != L' ' && character != L'\t')
        {
            break;
        }
        dumpPath[--characterCount] = L'\0';
    }
    if (start != 0)
    {
        MoveMemory(dumpPath, dumpPath + start, (characterCount - start + 1) * sizeof(wchar_t));
    }
    return dumpPath[0] != L'\0';
}

constexpr DWORD kExcludedReportAttributes = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE;

bool MarkOwnedFileForRemoval(HANDLE file, const FILETIME* expectedWriteTime = nullptr) noexcept
{
    BY_HANDLE_FILE_INFORMATION info{};
    if (! GetFileInformationByHandle(file, &info) || (info.dwFileAttributes & kExcludedReportAttributes) != 0 ||
        (expectedWriteTime && CompareFileTime(expectedWriteTime, &info.ftLastWriteTime) != 0))
    {
        return false;
    }
    FILE_DISPOSITION_INFO remove{TRUE};
    return SetFileInformationByHandle(file, FileDispositionInfo, &remove, sizeof(remove)) != FALSE;
}

void RemoveReportPair(const wchar_t* directory, const WIN32_FIND_DATAW& report) noexcept
{
    wchar_t path[kPathCapacity]{};
    if (FAILED(StringCchPrintfW(path, std::size(path), L"%s\\%s", directory, report.cFileName)))
    {
        return;
    }
    wil::unique_hfile dump(CreateFileW(path, DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (! dump || ! ReplacePathExtension(path, L".txt"))
    {
        return;
    }
    wil::unique_hfile sidecar(CreateFileW(path, DELETE | FILE_READ_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (! sidecar && GetLastError() != ERROR_FILE_NOT_FOUND)
        return;
    if (! MarkOwnedFileForRemoval(dump.get(), &report.ftLastWriteTime))
        return;
    if (sidecar && ! MarkOwnedFileForRemoval(sidecar.get()))
    {
        FILE_DISPOSITION_INFO keep{FALSE};
        (void)SetFileInformationByHandle(dump.get(), FileDispositionInfo, &keep, sizeof(keep));
    }
}
} // namespace

void RetainRecentReports(const wchar_t* directory) noexcept
{
    if (! IsOrdinaryLocalDirectory(directory))
    {
        return;
    }
    wchar_t pattern[kPathCapacity]{};
    if (FAILED(StringCchPrintfW(pattern, std::size(pattern), L"%s\\%s*.dmp", directory, kOwnedReportPrefix.data())))
    {
        return;
    }
    WIN32_FIND_DATAW found{};
    wil::unique_hfind cursor(FindFirstFileW(pattern, &found));
    if (! cursor)
    {
        return;
    }
    const auto older = [](const WIN32_FIND_DATAW& left, const WIN32_FIND_DATAW& right) noexcept
    {
        const LONG order = CompareFileTime(&left.ftLastWriteTime, &right.ftLastWriteTime);
        return order < 0 || (order == 0 && std::wstring_view(left.cFileName) < std::wstring_view(right.cFileName));
    };
    std::array<WIN32_FIND_DATAW, 10> retained{};
    size_t count{};
    do
    {
        const std::wstring_view leaf(found.cFileName);
        if ((found.dwFileAttributes & kExcludedReportAttributes) != 0 || ! leaf.starts_with(kOwnedReportPrefix) || ! leaf.ends_with(L".dmp"))
        {
            continue;
        }
        if (count < retained.size())
        {
            retained[count++] = found;
            continue;
        }
        const auto oldest = std::ranges::min_element(retained, older);
        if (older(found, *oldest))
        {
            RemoveReportPair(directory, found);
        }
        else
        {
            RemoveReportPair(directory, *oldest);
            *oldest = found;
        }
    } while (FindNextFileW(cursor.get(), &found));
}

void Install() noexcept
{
    if (g_installed.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }

    ULONG stackGuarantee = kFatalPathStackGuaranteeBytes;
    static_cast<void>(SetThreadStackGuarantee(&stackGuarantee));
    g_dumpFinished.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    SetUnhandledExceptionFilter(&UnhandledExceptionFilterThunk);
    std::set_terminate(&TerminateHandler);
    _set_purecall_handler(&PureCallHandler);
    _set_invalid_parameter_handler(&InvalidParameterHandler);
    static_cast<void>(std::signal(SIGABRT, &AbortHandler));
}

void EnableReports() noexcept
{
    ConfigureDefaultCrashDirectory();
}

#if defined(ENABLE_TESTS) && defined(REDXE_HOST_PLUGIN_TESTS)
void WritePendingMarkerForTesting(const wchar_t* dumpPath) noexcept
{
    WriteMarkerFile(dumpPath);
}
#endif

bool TakePendingNotice(bool interactive, wchar_t (&dumpPath)[kCrashNoticePathCapacity]) noexcept
{
    dumpPath[0] = L'\0';
    if (! interactive || ! g_pathsReady.load(std::memory_order_acquire) || ! IsOrdinaryLocalDirectory(g_crashDirectory))
    {
        return false;
    }
    wil::unique_hfile marker(CreateFileW(g_markerPath, GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (! marker || ! MarkOwnedFileForRemoval(marker.get()))
    {
        return false;
    }
    static_cast<void>(ReadMarkerDumpPath(marker.get(), dumpPath));
    return true;
}

HRESULT WriteFailureDump(EXCEPTION_POINTERS* exceptionPointers) noexcept
{
    return WriteDumpAndMarker(exceptionPointers);
}

int WriteDumpForException(EXCEPTION_POINTERS* exceptionPointers) noexcept
{
    (void)WriteDumpAndMarker(exceptionPointers);
    return EXCEPTION_EXECUTE_HANDLER;
}

void ShowPreviousCrashUiIfPresent(HWND ownerWindow) noexcept
{
    if (! g_pathsReady.load(std::memory_order_acquire))
    {
        return;
    }

    const auto retain = wil::scope_exit([]() noexcept { RetainRecentReports(g_crashDirectory); });
    wchar_t dumpPath[kCrashNoticePathCapacity]{};
    if (! TakePendingNotice(true, dumpPath))
    {
        return;
    }

    constexpr UINT flags = MB_YESNO | MB_ICONERROR | MB_DEFBUTTON2 | MB_SETFOREGROUND;
    const int choice     = dumpPath[0] == L'\0'
                               ? RedXeResources::MessageBoxResource(ownerWindow, nullptr, IDS_PREVIOUS_CRASH_PROMPT, IDS_PREVIOUS_CRASH_TITLE, flags)
                               : RedXeResources::MessageBoxResource(
                                     ownerWindow, nullptr, IDS_PREVIOUS_CRASH_WITH_PATH, IDS_PREVIOUS_CRASH_TITLE, flags, std::wstring_view(dumpPath));
    if (choice == IDYES)
    {
        static_cast<void>(ShellExecuteW(ownerWindow, L"open", g_crashDirectory, nullptr, nullptr, SW_SHOWNORMAL));
    }
}

#if defined(ENABLE_TESTS)
HRESULT SetCrashDirectoryForTesting(const wchar_t* directory) noexcept
{
    g_pathsReady.store(false, std::memory_order_release);
    if (! directory || directory[0] == L'\0')
    {
        return E_INVALIDARG;
    }

    if (wcsnlen_s(directory, 3) < 3 || directory[1] != L':' || (directory[2] != L'\\' && directory[2] != L'/'))
    {
        return E_INVALIDARG;
    }
    wchar_t selected[kPathCapacity]{};
    const DWORD selectedLength = GetFullPathNameW(directory, static_cast<DWORD>(std::size(selected)), selected, nullptr);
    wchar_t executable[kPathCapacity]{};
    const DWORD executableLength = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
    if (! selectedLength || selectedLength >= std::size(selected) || ! executableLength || executableLength >= std::size(executable))
    {
        return E_INVALIDARG;
    }
    constexpr std::wstring_view buildSegment = L"\\.build\\";
    const auto build                         = std::wstring_view(executable, executableLength).rfind(buildSegment);
    if (build == std::wstring_view::npos)
    {
        return E_ACCESSDENIED;
    }
    const auto prefixLength = build + buildSegment.size();
    if (selectedLength <= prefixLength ||
        CompareStringOrdinal(selected, static_cast<int>(prefixLength), executable, static_cast<int>(prefixLength), TRUE) != CSTR_EQUAL ||
        ! IsOrdinaryLocalDirectory(selected))
    {
        return E_ACCESSDENIED;
    }
    return SetCrashDirectory(selected);
}

[[noreturn]] void TriggerCrashTest() noexcept
{
    RaiseException(kCrashExceptionCode, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(kCrashExitCode));
    __assume(false);
}

[[noreturn]] void TriggerStackOverflowCrashTest() noexcept
{
    static_cast<void>(ConsumeStackUntilOverflow());
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(kCrashExitCode));
    __assume(false);
}

HRESULT TriggerWorkerCrashTest() noexcept
{
    wil::unique_handle worker{CreateThread(nullptr,
                                           0,
                                           [](void*) noexcept -> DWORD
    {
        ULONG stackGuarantee = kFatalPathStackGuaranteeBytes;
        (void)SetThreadStackGuarantee(&stackGuarantee);
        TriggerCrashTest();
    },
                                           nullptr,
                                           0,
                                           nullptr)};
    if (! worker)
        return HRESULT_FROM_WIN32(GetLastError());
    return WaitForSingleObject(worker.get(), 30000) == WAIT_OBJECT_0 ? E_UNEXPECTED : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}
#endif
} // namespace CrashHandler
