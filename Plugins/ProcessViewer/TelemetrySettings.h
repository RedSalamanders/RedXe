#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace TelemetrySettings
{
inline constexpr uint32_t kMinimumHighlightMs    = 300;
inline constexpr uint32_t kMaximumHighlightMs    = 5000;
inline constexpr uint32_t kMinimumHistorySeconds = 60;
inline constexpr uint32_t kMaximumHistorySeconds = 1800;

inline constexpr char kProcessMonitorDefaults[] =
    R"json({"groupingMode":"appTree","hideIdle":true,"highlightDurationMs":1400,"sortBy":"cpu","columnMode":"auto"})json";
inline constexpr char kLogGraphDefaults[] = R"json({"timeWindowSeconds":300,"yScale":"auto"})json";

inline constexpr std::array kProcessMonitorKeys{"groupingMode", "hideIdle", "highlightDurationMs", "sortBy", "columnMode"};
inline constexpr std::array kLogGraphKeys{"timeWindowSeconds", "yScale"};

inline constexpr std::array kGroupingModes{"appTree", "strictTree", "flat", "byName"};
inline constexpr std::array kSortModes{"cpu", "memory"};
inline constexpr std::array kColumnModes{"auto", "1", "2"};
inline constexpr std::array kYScales{"auto", "linear", "log"};

template <size_t Count> [[nodiscard]] constexpr size_t FindChoice(std::string_view text, const std::array<const char*, Count>& choices) noexcept
{
    for (size_t index = 0; index < Count; ++index)
        if (text == choices[index])
            return index;
    return Count;
}
} // namespace TelemetrySettings
