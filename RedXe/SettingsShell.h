#pragma once

#include <string_view>

#include <windows.h>

namespace RedXeSettingsShell
{
// Publishes the task for the process's existing shell identity on a one-shot worker.
void QueueTaskbarSettings(std::wstring_view settingsPath) noexcept;

// Runs in the one-shot taskbar invocation before creating a dashboard.
[[nodiscard]] HRESULT OpenEditor(const wchar_t* settingsPath) noexcept;

#if defined(ENABLE_TESTS)
// Verifies the in-memory link without publishing a Jump List or starting an editor.
[[nodiscard]] HRESULT ValidateTaskbarSettingsLink() noexcept;
#endif
} // namespace RedXeSettingsShell
