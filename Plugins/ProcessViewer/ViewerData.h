#pragma once

#include "PlugInterfaces/Data.h"

#include <cmath>

namespace ProcessViewerData
{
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
