#pragma once

#include "Common/DxUiRetirement.h"
#include <cstdio>

namespace AVControlTests
{
// UIA can still be releasing a disconnected proxy on the test STA. Keep the image, reporter and COM alive
// through the same bounded retirement as the application, including when a test assertion unwinds.
template <typename Retire> HRESULT RetireDxUi(Retire retire) noexcept
{
    const HRESULT result = RedXe::DrainDxUiRetirement(retire);
    if (FAILED(result))
    {
        std::fprintf(stderr, "AVControl test DxUi retirement failed (0x%08lx).\n", static_cast<unsigned long>(result));
        (void)TerminateProcess(GetCurrentProcess(), 1);
        __fastfail(FAST_FAIL_FATAL_APP_EXIT);
    }
    return result;
}
} // namespace AVControlTests
