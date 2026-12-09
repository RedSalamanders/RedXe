#pragma once

#include <limits>
#include <string>
#include <string_view>
#include <windows.h>

[[nodiscard]] inline bool RedXeWriteCommandLineText(HANDLE stream, std::wstring_view text)
{
    if (! stream || stream == INVALID_HANDLE_VALUE || text.empty() || text.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
        return false;
    DWORD mode    = 0;
    DWORD written = 0;
    if (GetConsoleMode(stream, &mode))
        return WriteConsoleW(stream, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != FALSE;
    const int count = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), count, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return false;
    std::string utf8(static_cast<size_t>(bytes), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text.data(), count, utf8.data(), bytes, nullptr, nullptr) != bytes)
        return false;
    return WriteFile(stream, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) != FALSE;
}
