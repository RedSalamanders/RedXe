#pragma once

#include "PlugInterfaces/Factory.h"
#include "PlugInterfaces/Host.h"
#include "PlugInterfaces/Widget.h"

#include <cstdint>

enum class LogGraphKind : uint32_t
{
    CpuGraph = 0,
    MemoryGraph,
    CpuPowerGraph,
    NetworkGraph,
    Count,
};

enum class LogGraphYScale : uint32_t
{
    Auto = 0,
    Linear,
    Log,
};

struct LogGraphOptions final
{
    uint32_t timeWindowSeconds = 300;
    LogGraphYScale yScale      = LogGraphYScale::Auto;
};

struct LogGraphCatalogEntry final
{
    LogGraphKind kind;
    const char* pluginId;
    const wchar_t* pluginName;
    const wchar_t* pluginDescription;
    const char* typeId;
    const wchar_t* typeName;
    const wchar_t* typeDescription;
};

inline constexpr char kLogGraphSchema[] =
    R"json({"type":"object","additionalProperties":false,"properties":{"timeWindowSeconds":{"type":"integer","minimum":60,"maximum":1800},"yScale":{"type":"string","enum":["auto","linear","log"]}}})json";
inline constexpr char kLogGraphDefaults[] = R"json({"timeWindowSeconds":300,"yScale":"auto"})json";
inline constexpr RedXePluginSettingsContract kLogGraphSettingsContract{
    sizeof(RedXePluginSettingsContract),
    kLogGraphSchema,
    sizeof(kLogGraphSchema) - 1,
    kLogGraphDefaults,
    sizeof(kLogGraphDefaults) - 1,
};

inline constexpr LogGraphCatalogEntry kLogGraphCatalog[static_cast<size_t>(LogGraphKind::Count)]{
    {
        LogGraphKind::CpuGraph,
        "builtin.cpu-graph",
        L"CPU Graph",
        L"Logarithmic-time CPU utilization, kernel, thermal, and clock trace.",
        "cpu-graph",
        L"CPU",
        L"Smooth logarithmic-time CPU utilization and kernel trace with optional thermal overlay.",
    },
    {
        LogGraphKind::MemoryGraph,
        "builtin.memory-graph",
        L"Memory Graph",
        L"Logarithmic-time physical RAM and commit utilization trace.",
        "memory-graph",
        L"Memory",
        L"Smooth logarithmic-time physical memory and commit charge trace.",
    },
    {
        LogGraphKind::CpuPowerGraph,
        "builtin.cpu-power-graph",
        L"CPU Power Graph",
        L"Logarithmic-time CPU package and core wattage trace.",
        "cpu-power-graph",
        L"CPU Power",
        L"Smooth logarithmic-time CPU package power trace in Watts via EMI or PDH Energy Meter.",
    },
    {
        LogGraphKind::NetworkGraph,
        "builtin.network-graph",
        L"Network Graph",
        L"Logarithmic-scale network RX/TX throughput trace.",
        "network-graph",
        L"Network",
        L"Smooth logarithmic-time and log-scale network throughput trace across active interfaces.",
    },
};

[[nodiscard]] HRESULT ParseLogGraphOptions(const RedXeFactoryOptions* options, LogGraphOptions& parsed) noexcept;
[[nodiscard]] HRESULT CreateLogGraphProviderFor(
    LogGraphKind kind, REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, void** result) noexcept;

template <LogGraphKind Kind> HRESULT CreateLogGraphProvider(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, void** result) noexcept
{
    return CreateLogGraphProviderFor(Kind, interfaceId, options, host, result);
}
