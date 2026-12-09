#pragma once

#include "PlugInterfaces/FactoryImpl.h"
#include "TelemetrySettings.h"

#include <charconv>

namespace ViewerOptions
{
inline constexpr HRESULT kInvalid = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);

struct PanelColor final
{
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

[[nodiscard]] inline PanelColor PanelColorFromOptions(const RedXeFactoryOptions* options) noexcept
{
    const uint32_t rgb = RedXeBackgroundRgb(options);
    return {static_cast<float>((rgb >> 16U) & 0xFFU) / 255.0f, static_cast<float>((rgb >> 8U) & 0xFFU) / 255.0f, static_cast<float>(rgb & 0xFFU) / 255.0f};
}

[[nodiscard]] inline HRESULT ReadInstance(const RedXeFactoryOptions* options, std::string_view& members) noexcept
{
    members = {};
    if (! options)
        return S_OK;
    if (options->sizeBytes != sizeof(RedXeFactoryOptions))
        return E_INVALIDARG;
    if (! options->configurationJsonUtf8 && options->configurationBytes == 0)
        return S_OK;
    if (! options->configurationJsonUtf8 || options->configurationBytes == 0 || options->configurationBytes > kRedXeMaximumFactoryConfigurationBytes)
        return E_INVALIDARG;

    constexpr std::string_view prefix = R"json({"plugin":{},"instance":{)json";
    constexpr std::string_view suffix = "}}";
    const std::string_view json{options->configurationJsonUtf8, options->configurationBytes};
    if (json.size() < prefix.size() + suffix.size() || ! json.starts_with(prefix) || ! json.ends_with(suffix))
        return kInvalid;
    members = json.substr(prefix.size(), json.size() - prefix.size() - suffix.size());
    return S_OK;
}

// Every accepted member is a compact scalar. Callers enforce the closed key set and reject repeated members.
[[nodiscard]] inline bool TakeMember(std::string_view& members, std::string_view& key, std::string_view& value) noexcept
{
    const size_t comma = members.find(',');
    const auto member  = members.substr(0, comma);
    if (comma != std::string_view::npos && comma + 1U == members.size())
        return false;
    members            = comma == std::string_view::npos ? std::string_view{} : members.substr(comma + 1U);
    const size_t colon = member.find(':');
    if (colon == std::string_view::npos || colon < 2 || member.front() != '"' || member[colon - 1U] != '"')
        return false;
    key   = member.substr(1, colon - 2U);
    value = member.substr(colon + 1U);
    return ! value.empty();
}

[[nodiscard]] inline bool TakeUnsigned(std::string_view value, uint32_t minimum, uint32_t maximum, uint32_t& result) noexcept
{
    if (value.empty())
        return false;
    uint32_t parsed   = 0;
    const auto number = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (number.ec != std::errc{} || number.ptr != value.data() + value.size() || parsed < minimum || parsed > maximum)
        return false;
    result = parsed;
    return true;
}

[[nodiscard]] inline bool TakeBool(std::string_view value, bool& result) noexcept
{
    if (value != "true" && value != "false")
        return false;
    result = value == "true";
    return true;
}

template <typename Enum, size_t Count>
[[nodiscard]] bool TakeChoice(std::string_view value, const std::array<const char*, Count>& choices, Enum& result) noexcept
{
    if (value.size() < 2 || value.front() != '"' || value.back() != '"')
        return false;
    const size_t index = TelemetrySettings::FindChoice(value.substr(1, value.size() - 2U), choices);
    if (index == Count)
        return false;
    result = static_cast<Enum>(index);
    return true;
}
} // namespace ViewerOptions
