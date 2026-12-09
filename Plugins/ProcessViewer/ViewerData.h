#pragma once

#include "PlugInterfaces/Data.h"

#include <algorithm>
#include <cmath>

namespace ProcessViewerData
{
[[nodiscard]] inline float SmootherStep(float t) noexcept
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

template <typename Contains> [[nodiscard]] bool IsFilterAdapterName(const wchar_t* text, uint32_t characters, Contains contains) noexcept
{
    return contains(text, characters, L"WFP") || contains(text, characters, L"QoS Packet") || contains(text, characters, L"Native MAC") ||
           contains(text, characters, L"Lightweight Filter") || contains(text, characters, L"Kernel Debug");
}
[[nodiscard]] inline const RedXeDataValue* RowValues(const RedXeDataRow& row, uint32_t minimum) noexcept
{
    if (row.sizeBytes != sizeof(RedXeDataRow) || ! row.values || row.valueCount < minimum)
        return nullptr;
    for (uint32_t index = 0; index < minimum; ++index)
    {
        if (row.values[index].sizeBytes != sizeof(RedXeDataValue))
            return nullptr;
    }
    return row.values;
}

[[nodiscard]] inline bool TakeU64(const RedXeDataValue& value, uint64_t& out) noexcept
{
    if (value.valueType != RedXeDataValueTypeUInt64 || value.quality != RedXeDataQualityGood)
        return false;
    out = value.uint64Value;
    return true;
}

[[nodiscard]] inline bool TakeF64(const RedXeDataValue& value, double& out) noexcept
{
    if (value.valueType != RedXeDataValueTypeFloat64 || value.quality != RedXeDataQualityGood || ! std::isfinite(value.float64Value))
        return false;
    out = value.float64Value;
    return true;
}
} // namespace ProcessViewerData
