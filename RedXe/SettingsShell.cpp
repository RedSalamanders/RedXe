#include "SettingsShell.h"

#include "CommandLine.h"
#include "Common/Resources.h"
#include "resource.h"

#include <objbase.h>

#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <array>
#include <memory>
#include <new>
#include <string>
#include <wil/com.h>
#include <wil/resource.h>

namespace
{
[[nodiscard]] HRESULT CreateSettingsTask(std::wstring_view settingsPath, wil::com_ptr_nothrow<IShellLinkW>& link)
{
    std::array<wchar_t, 32768> executable{};
    const auto capacity = static_cast<DWORD>(executable.size());
    const DWORD length  = GetModuleFileNameW(nullptr, executable.data(), capacity);
    if (length == 0)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (length == capacity)
    {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    std::wstring arguments(RedXeSwitchName(RedXeSwitch::EditSettings));
    arguments += L' ';
    arguments += RedXeQuoteArgument(settingsPath);
    const auto title = RedXeResources::LoadStringResource(nullptr, IDS_MENU_EDIT_SETTINGS);
    if (title.empty())
    {
        return HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND);
    }

    RETURN_IF_FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.put())));
    RETURN_IF_FAILED(link->SetPath(executable.data()));
    RETURN_IF_FAILED(link->SetArguments(arguments.c_str()));
    RETURN_IF_FAILED(link->SetIconLocation(executable.data(), 0));

    wil::com_ptr_nothrow<IPropertyStore> properties;
    RETURN_IF_FAILED(link.query_to(properties.put()));
    wil::unique_prop_variant value;
    RETURN_IF_FAILED(InitPropVariantFromString(title.c_str(), &value));
    RETURN_IF_FAILED(properties->SetValue(PKEY_Title, value));
    return properties->Commit();
}

[[nodiscard]] HRESULT PublishSettingsTask(std::wstring_view settingsPath)
{
    wil::com_ptr_nothrow<IShellLinkW> link;
    RETURN_IF_FAILED(CreateSettingsTask(settingsPath, link));
    wil::com_ptr_nothrow<IObjectCollection> tasks;
    RETURN_IF_FAILED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(tasks.put())));
    RETURN_IF_FAILED(tasks->AddObject(link.get()));

    // The existing application identity is shared with the taskbar button and the installed shortcut.
    wil::com_ptr_nothrow<ICustomDestinationList> list;
    RETURN_IF_FAILED(CoCreateInstance(CLSID_DestinationList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(list.put())));
    UINT availableSlots = 0;
    wil::com_ptr_nothrow<IObjectArray> removed;
    RETURN_IF_FAILED(list->BeginList(&availableSlots, IID_PPV_ARGS(removed.put())));
    auto abort = wil::scope_exit([&]() noexcept { (void)list->AbortList(); });
    RETURN_IF_FAILED(list->AddUserTasks(tasks.get()));
    RETURN_IF_FAILED(list->CommitList());
    abort.release();
    return S_OK;
}
void CALLBACK PublishSettingsTaskCallback(PTP_CALLBACK_INSTANCE, void* context) noexcept
try
{
    const std::unique_ptr<std::wstring> path(static_cast<std::wstring*>(context));
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(apartment))
    {
        const auto uninitialize = wil::scope_exit([]() noexcept { CoUninitialize(); });
        if (SUCCEEDED(PublishSettingsTask(*path)))
        {
            return;
        }
    }
    OutputDebugStringW(L"RedXe could not publish its taskbar settings task.\n");
}
catch (const std::bad_alloc&)
{
    OutputDebugStringW(L"RedXe could not allocate its taskbar settings task.\n");
}
} // namespace

namespace RedXeSettingsShell
{
void QueueTaskbarSettings(std::wstring_view settingsPath) noexcept
try
{
    if (settingsPath.empty())
    {
        return;
    }
    // The worker owns its copy and never calls back into Application, even during shutdown.
    auto request  = std::make_unique<std::wstring>(settingsPath);
    auto* context = request.release();
    if (! TrySubmitThreadpoolCallback(&PublishSettingsTaskCallback, context, nullptr))
    {
        request.reset(context);
    }
}
catch (const std::bad_alloc&)
{
    OutputDebugStringW(L"RedXe could not queue its taskbar settings task.\n");
}

HRESULT OpenEditor(const wchar_t* settingsPath) noexcept
{
    RETURN_IF_FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    const auto uninitialize = wil::scope_exit([]() noexcept { CoUninitialize(); });

    SHELLEXECUTEINFOW open{};
    open.cbSize = sizeof(open);
    open.fMask  = SEE_MASK_NOASYNC;
    open.lpFile = settingsPath;
    open.nShow  = SW_SHOWNORMAL;
    if (ShellExecuteExW(&open))
    {
        return S_OK;
    }
    const DWORD error = GetLastError();
    return error == ERROR_SUCCESS ? E_FAIL : HRESULT_FROM_WIN32(error);
}

#if defined(ENABLE_TESTS)
HRESULT ValidateTaskbarSettingsLink() noexcept
try
{
    constexpr wchar_t settings[] = L"C:\\Custom Profiles\\RedXe équipe.settings.json";
    wil::com_ptr_nothrow<IShellLinkW> link;
    RETURN_IF_FAILED(CreateSettingsTask(settings, link));
    std::array<wchar_t, 512> arguments{};
    RETURN_IF_FAILED(link->GetArguments(arguments.data(), static_cast<int>(arguments.size())));

    const std::wstring commandLine = std::wstring(L"RedXe.exe ") + arguments.data();
    int count                      = 0;
    const wil::unique_hlocal_ptr<wchar_t*> decoded(CommandLineToArgvW(commandLine.c_str(), &count));
    if (! decoded || count != 3 || std::wstring_view(decoded.get()[1]) != L"--edit-settings" || std::wstring_view(decoded.get()[2]) != settings)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    wil::com_ptr_nothrow<IPropertyStore> properties;
    RETURN_IF_FAILED(link.query_to(properties.put()));
    wil::unique_prop_variant title;
    RETURN_IF_FAILED(properties->GetValue(PKEY_Title, &title));
    if (title.vt != VT_LPWSTR || ! title.pwszVal ||
        std::wstring_view(title.pwszVal) != RedXeResources::LoadEmbeddedStringResourceView(nullptr, IDS_MENU_EDIT_SETTINGS))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    return S_OK;
}
catch (const std::bad_alloc&)
{
    return E_OUTOFMEMORY;
}
#endif
} // namespace RedXeSettingsShell
