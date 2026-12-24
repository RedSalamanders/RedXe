#pragma once

#include <cstddef>
#include <windows.h>

namespace CrashHandler
{
inline constexpr int kCrashExitCode              = 127;
inline constexpr size_t kCrashNoticePathCapacity = 1024;

void Install() noexcept;
void EnableReports() noexcept;
void RetainRecentReports(const wchar_t* directory) noexcept;
[[nodiscard]] bool TakePendingNotice(bool interactive, wchar_t (&dumpPath)[kCrashNoticePathCapacity]) noexcept;

// Takes the still-live original context supplied by a process-owned failure reporter.
[[nodiscard]] HRESULT WriteFailureDump(EXCEPTION_POINTERS* exceptionPointers) noexcept;
[[nodiscard]] int WriteDumpForException(EXCEPTION_POINTERS* exceptionPointers) noexcept;

void ShowPreviousCrashUiIfPresent(HWND ownerWindow) noexcept;

#if defined(ENABLE_TESTS)
[[nodiscard]] HRESULT SetCrashDirectoryForTesting(const wchar_t* directory) noexcept;
#if defined(REDXE_HOST_PLUGIN_TESTS)
void WritePendingMarkerForTesting(const wchar_t* dumpPath) noexcept;
#endif

[[noreturn]] void TriggerCrashTest() noexcept;
[[noreturn]] void TriggerStackOverflowCrashTest() noexcept;
[[nodiscard]] HRESULT TriggerWorkerCrashTest() noexcept;
#endif
} // namespace CrashHandler
