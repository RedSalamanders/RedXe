#pragma once

#include "PlugInterfaces/Data.h"

#include <algorithm>
#include <cmath>
#include <span>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#pragma warning(pop)

namespace ProcessViewerData
{
// Activation stops at the first refusal. The caller rolls back outside the widget lock so draining
// callbacks cannot wait for the UI thread to release that lock.
[[nodiscard]] inline HRESULT SetSubscriptionsActive(std::span<const wil::com_ptr_nothrow<IRedXeDataSubscription>> subscriptions, BOOL active) noexcept
{
    HRESULT firstFailure = S_OK;
    for (const auto& subscription : subscriptions)
    {
        if (! subscription)
            continue;
        const HRESULT result = subscription->SetActive(active);
        if (FAILED(result))
        {
            if (active)
                return result;
            if (SUCCEEDED(firstFailure))
                firstFailure = result;
        }
    }
    return firstFailure;
}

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
