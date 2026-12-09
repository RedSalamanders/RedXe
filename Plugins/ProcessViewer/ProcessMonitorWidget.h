#pragma once

#include "PlugInterfaces/Factory.h"
#include "PlugInterfaces/Host.h"
#include "PlugInterfaces/Widget.h"
#include "ProcessMonitorModel.h"

#include <d3d11.h>

inline constexpr char kProcessMonitorPluginId[]      = "builtin.process-monitor";
inline constexpr wchar_t kProcessMonitorPluginName[] = L"Process Monitor";
inline constexpr wchar_t kProcessMonitorPluginDesc[] = L"Grouped process monitor with adaptive columns, parent-child rollup, and appear/exit fades.";
inline constexpr char kProcessMonitorTypeId[]        = "process-monitor";
inline constexpr wchar_t kProcessMonitorTypeName[]   = L"Process Monitor";
inline constexpr wchar_t kProcessMonitorTypeDesc[]   = L"Grouped live process monitor with green appear, red disappear, and child-count trend animations.";
inline constexpr char kProcessMonitorSchema[] =
    R"json({"type":"object","additionalProperties":false,"properties":{"groupingMode":{"type":"string","enum":["appTree","strictTree","flat","byName"]},"hideIdle":{"type":"boolean"},"highlightDurationMs":{"type":"integer","minimum":300,"maximum":5000},"sortBy":{"type":"string","enum":["cpu","memory"]},"columnMode":{"type":"string","enum":["auto","1","2"]}}})json";
inline constexpr char kProcessMonitorDefaults[] =
    R"json({"groupingMode":"appTree","hideIdle":true,"highlightDurationMs":1400,"sortBy":"cpu","columnMode":"auto"})json";
inline constexpr RedXePluginSettingsContract kProcessMonitorSettingsContract{
    sizeof(RedXePluginSettingsContract),
    kProcessMonitorSchema,
    sizeof(kProcessMonitorSchema) - 1,
    kProcessMonitorDefaults,
    sizeof(kProcessMonitorDefaults) - 1,
};

[[nodiscard]] HRESULT ParseProcessMonitorOptions(const RedXeFactoryOptions* options, ProcessMonitorOptions& parsed) noexcept;
[[nodiscard]] HRESULT CreateProcessMonitorProvider(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, void** result) noexcept;
