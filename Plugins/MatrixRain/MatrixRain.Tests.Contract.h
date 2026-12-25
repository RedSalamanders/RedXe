#pragma once

#include <cstdint>
#include <windows.h>

struct MatrixRainTestDiagnostics final
{
    uint32_t sizeBytes;
    uint32_t liveProviderCount;
    uint32_t liveWidgetCount;
    uint32_t liveDeviceResourceSetCount;
};

#if defined(REDXE_PLUGIN_EXPORTS) && defined(ENABLE_TESTS)
#define REDXE_MATRIX_TEST_API __declspec(dllexport)
#else
#define REDXE_MATRIX_TEST_API
#endif

extern "C" REDXE_MATRIX_TEST_API HRESULT __stdcall RedXeMatrixRainGetTestDiagnostics(MatrixRainTestDiagnostics* diagnostics) noexcept;

using MatrixRainGetTestDiagnosticsFn = decltype(&RedXeMatrixRainGetTestDiagnostics);

inline constexpr char kMatrixRainGetTestDiagnosticsExport[] = "RedXeMatrixRainGetTestDiagnostics";

#undef REDXE_MATRIX_TEST_API
