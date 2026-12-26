#pragma once

#include <cstdint>
#include <limits>
#include <windows.h>

enum class WeatherLocationSource
{
    Current,
    Coarse,
    CachedReport,
    WindowsDefault
};

struct WeatherLocationPosition
{
    double latitude       = std::numeric_limits<double>::quiet_NaN();
    double longitude      = std::numeric_limits<double>::quiet_NaN();
    double accuracyMeters = -1.0;
    uint64_t timestamp    = 0; // UTC, in FILETIME's 100 ns units.
};

using WeatherLocationProvider = HRESULT (*)(void* context, WeatherLocationSource source, WeatherLocationPosition& position) noexcept;

// The helper's exit status preserves transient unavailability for the widget's bounded retry.
inline constexpr DWORD kWeatherLocationRetryExitCode = ERROR_RETRY;
[[nodiscard]] constexpr bool WeatherLocationCanRetry(HRESULT result) noexcept
{
    return result == HRESULT_FROM_WIN32(ERROR_TIMEOUT) || result == HRESULT_FROM_WIN32(ERROR_RETRY) || result == HRESULT_FROM_WIN32(ERROR_NOT_READY);
}

// Provider failures and unusable positions advance to the next source before any retry is requested.
HRESULT WeatherResolveLocation(WeatherLocationProvider provider, void* context, uint64_t now, WeatherLocationPosition& position) noexcept;
