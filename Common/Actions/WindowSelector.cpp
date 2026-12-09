#include "WindowSelector.h"

#include <array>
#include <cstring>
#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

namespace RedXeActions
{
namespace
{
struct EnumerationState final
{
    const WindowSelector* selector = nullptr;
    SelectedWindows* selected      = nullptr;
    std::array<wchar_t, 261> needle{};
    bool all = false;
};

[[nodiscard]] bool Utf8ToWide(std::string_view text, wchar_t* buffer, int capacity) noexcept
{
    if (text.empty() || text.contains('\0') || ! buffer || capacity <= 0)
    {
        return false;
    }
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), buffer, capacity - 1);
    if (written <= 0)
    {
        return false;
    }
    buffer[written] = L'\0';
    return true;
}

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

[[nodiscard]] bool ImageNameMatches(HWND window, const wchar_t* imageName) noexcept
{
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == 0)
    {
        return false;
    }
    const wil::unique_handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId)};
    if (! process)
    {
        return false;
    }
    std::array<wchar_t, 32'768> path;
    DWORD length = static_cast<DWORD>(path.size());
    if (! QueryFullProcessImageNameW(process.get(), 0, path.data(), &length) || length == 0 || length >= path.size())
    {
        return false;
    }
    const std::wstring_view image{path.data(), length};
    const size_t separator = image.find_last_of(L'\\');
    const auto file        = separator == std::wstring_view::npos ? image : image.substr(separator + 1U);
    return CompareStringOrdinal(file.data(), static_cast<int>(file.size()), imageName, -1, TRUE) == CSTR_EQUAL;
}

BOOL CALLBACK EnumerateWindows(HWND window, LPARAM parameter) noexcept
{
    EnumerationState& state = *reinterpret_cast<EnumerationState*>(parameter);
    if (! IsWindowVisible(window) || GetWindow(window, GW_OWNER) != nullptr)
    {
        return TRUE;
    }
    const LONG_PTR exStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((exStyle & WS_EX_TOOLWINDOW) != 0)
    {
        return TRUE;
    }
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0)
    {
        return TRUE;
    }
    bool matched = false;
    switch (state.selector->kind)
    {
        case WindowSelector::Kind::Executable: matched = ImageNameMatches(window, state.needle.data()); break;
        case WindowSelector::Kind::Class:
        {
            std::array<wchar_t, 257> className{};
            const int length = GetClassNameW(window, className.data(), static_cast<int>(className.size()));
            matched          = length > 0 && wcscmp(className.data(), state.needle.data()) == 0;
            break;
        }
        case WindowSelector::Kind::Title:
        {
            std::array<wchar_t, 513> title{};
            const int length = GetWindowTextW(window, title.data(), static_cast<int>(title.size()));
            matched          = length > 0 && ContainsIgnoreCase(title.data(), state.needle.data());
            break;
        }
        case ::RedXeActions::WindowSelector::Kind::Foreground:
        default: break;
    }
    if (! matched)
    {
        return TRUE;
    }
    state.selected->windows[state.selected->count] = window;
    ++state.selected->count;
    return state.all && state.selected->count < kMaximumSelectedWindows ? TRUE : FALSE;
}
} // namespace

bool SelectWindows(const WindowSelector& selector, bool all, SelectedWindows& selected) noexcept
{
    selected = SelectedWindows{};
    if (selector.kind == WindowSelector::Kind::Foreground)
    {
        const HWND foreground = GetForegroundWindow();
        if (! foreground)
        {
            return false;
        }
        selected.windows[0] = foreground;
        selected.count      = 1;
        return true;
    }
    EnumerationState state{};
    if (! Utf8ToWide(selector.value, state.needle.data(), static_cast<int>(state.needle.size())))
        return false;
    state.selector = &selector;
    state.selected = &selected;
    state.all      = all;
    (void)EnumWindows(EnumerateWindows, reinterpret_cast<LPARAM>(&state));
    return selected.count != 0;
}
} // namespace RedXeActions
