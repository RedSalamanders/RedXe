#pragma once

#include <windows.h>

[[nodiscard]] constexpr bool XeneonRectValid(const RECT& rect) noexcept
{
    return rect.right > rect.left && rect.bottom > rect.top;
}

[[nodiscard]] constexpr bool XeneonIsolationActive(bool settingEnabled, bool interactiveAllowed, bool dockActive, bool xeneonFound, bool windowVisible) noexcept
{
    return settingEnabled && interactiveAllowed && ! dockActive && xeneonFound && windowVisible;
}

[[nodiscard]] constexpr int XeneonStartupShowCommand(int requested, bool requiresNonActivatingShow) noexcept
{
    if (! requiresNonActivatingShow || requested == SW_HIDE)
        return requested;
    if (requested == SW_SHOWMINIMIZED || requested == SW_MINIMIZE || requested == SW_SHOWMINNOACTIVE)
        return SW_SHOWMINNOACTIVE;
    return SW_SHOWNOACTIVATE;
}
