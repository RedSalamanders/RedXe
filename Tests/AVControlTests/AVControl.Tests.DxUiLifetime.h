#pragma once

#include <DxUi/Failure.h>
#include <objbase.h>

#include <UIAutomation.h>
#include <algorithm>
#include <cstdio>
#include <optional>
#include <wil/resource.h>

namespace AVControlTests
{
// UIA can still be releasing a disconnected proxy on the test STA. Keep the image, reporter and COM alive
// through the same bounded retirement as the application, including when a test assertion unwinds.
template <typename Retire> HRESULT RetireDxUi(Retire retire) noexcept
{
    constexpr DWORD budget = 5'000;
    const auto start       = GetTickCount64();
    std::optional<WPARAM> quit;
    const auto restoreQuit = wil::scope_exit([&]() noexcept
    {
        if (quit)
            PostQuitMessage(static_cast<int>(*quit));
    });
    HRESULT result         = retire();
    std::fprintf(stderr, "AV Control retirement: retire returned 0x%08lx.\n", static_cast<unsigned long>(result));
    while (result == HRESULT_FROM_WIN32(ERROR_BUSY) && GetTickCount64() - start < budget)
    {
        std::fprintf(stderr, "AV Control retirement: disconnecting UI Automation providers.\n");
        result = DxUi::Failure::InvokeNative(&UiaDisconnectAllProviders);
        std::fprintf(stderr, "AV Control retirement: disconnect returned 0x%08lx.\n", static_cast<unsigned long>(result));
        if (FAILED(result))
            break;
        const auto elapsed = GetTickCount64() - start;
        if (elapsed < budget)
        {
            const auto wait = static_cast<DWORD>(std::min<ULONGLONG>(50, budget - elapsed));
            if (MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED)
            {
                result = HRESULT_FROM_WIN32(GetLastError());
                break;
            }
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
        result = retire();
        std::fprintf(stderr, "AV Control retirement: retry returned 0x%08lx.\n", static_cast<unsigned long>(result));
    }
    if (FAILED(result))
    {
        std::fprintf(stderr, "AVControl test DxUi retirement failed (0x%08lx).\n", static_cast<unsigned long>(result));
        (void)TerminateProcess(GetCurrentProcess(), 1);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    return result;
}
} // namespace AVControlTests
