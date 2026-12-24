#pragma once

#include <windows.h>

#include <objbase.h>

#include <DxUi/Failure.h>
#include <UIAutomation.h>
#include <algorithm>
#include <optional>
#include <wil/resource.h>

namespace RedXe
{
// Run on the host STA after closing new UIA entry points, while COM and the DxUi reporter are still live.
template <typename Retire> [[nodiscard]] HRESULT DrainDxUiRetirement(Retire retire) noexcept
{
    constexpr HRESULT busy     = HRESULT_FROM_WIN32(ERROR_BUSY);
    constexpr ULONGLONG budget = 5'000;
    const auto started         = GetTickCount64();
    std::optional<WPARAM> quit;
    const auto restoreQuit = wil::scope_exit([&]() noexcept
    {
        if (quit)
            PostQuitMessage(static_cast<int>(quit.value()));
    });

    const HRESULT first = retire();
    if (first != busy || GetTickCount64() - started >= budget)
        return first;

    // UI Automation can still be releasing providers after the disconnect returns.
    const HRESULT disconnected = DxUi::Failure::InvokeNative(&UiaDisconnectAllProviders);
    if (FAILED(disconnected))
        return disconnected;

    for (;;)
    {
        const HRESULT result = retire();
        if (result != busy)
            return result;

        const auto elapsed = GetTickCount64() - started;
        if (elapsed >= budget)
            return busy;
        const auto wait = static_cast<DWORD>(std::min<ULONGLONG>(50, budget - elapsed));
        if (MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
            return HRESULT_FROM_WIN32(GetLastError());

        MSG pending{};
        for (unsigned count = 0; count < 64 && PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE); ++count)
        {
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
} // namespace RedXe
