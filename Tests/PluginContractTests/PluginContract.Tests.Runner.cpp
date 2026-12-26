#include "Common/FailureReports.h"
#include "PlugInterfaces/Data.h"
#include "PlugInterfaces/Factory.h"
#include "PlugInterfaces/Host.h"
#include "PlugInterfaces/Widget.h"
#include "PluginContract.Tests.AddressSanitizerProbe.h"
#include "PluginContract.Tests.ShadersBackground.h"
#include "Shaders.Tests.Contract.h"
#include "ShadersSettings.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <corecrt_startup.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <psapi.h>
#include <string>
#include <string_view>
#include <strsafe.h>
#include <type_traits>
#include <vector>
#include <windows.h>

#if defined(_DEBUG)
#include <crtdbg.h>
#endif

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

namespace
{
static_assert(std::is_base_of_v<IUnknown, IRedXeHost>);
static_assert(std::is_base_of_v<IUnknown, IRedXeWidget>);
static_assert(std::is_base_of_v<IUnknown, IRedXeWidgetProvider>);
static_assert(std::is_base_of_v<IUnknown, IRedXeGpuWidget>);
static_assert(std::is_base_of_v<IUnknown, IRedXeScheduledWidget>);
static_assert(std::is_base_of_v<IUnknown, IRedXeWindowWidget>);
static_assert(std::is_base_of_v<IUnknown, IRedXeRaisedWidget>);
static_assert(std::is_base_of_v<IUnknown, IRedXeInteractiveWidget>);
static_assert(std::is_base_of_v<IUnknown, IRedXeNetworkWidget>);
static_assert(std::is_base_of_v<IUnknown, IRedXeDataSource>);
static_assert(std::is_base_of_v<IUnknown, IRedXeDataProvider>);
static_assert(std::is_base_of_v<IUnknown, IRedXeDataSink>);
static_assert(std::is_base_of_v<IUnknown, IRedXeDataSubscription>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeGpuWidget>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeScheduledWidget>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeWindowWidget>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeRaisedWidget>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeInteractiveWidget>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeNetworkWidget>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeHost>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeDataSource>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeDataProvider>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeDataSink>);
static_assert(! std::is_base_of_v<IRedXeWidget, IRedXeDataSubscription>);

static_assert(sizeof(RedXeLogRecord) == 48);
static_assert(offsetof(RedXeLogRecord, pluginId) == 8);
static_assert(offsetof(RedXeLogRecord, instanceId) == 16);
static_assert(offsetof(RedXeLogRecord, eventId) == 24);
static_assert(offsetof(RedXeLogRecord, messageUtf8) == 32);
static_assert(offsetof(RedXeLogRecord, code) == 40);

constexpr char kPluginId[]              = "builtin.rotating-triangle";
constexpr char kWidgetTypeId[]          = "rotating-triangle";
constexpr char kGdiPluginId[]           = "builtin.gdi-orbit";
constexpr char kGdiWidgetTypeId[]       = "gdi-orbit";
constexpr char kMatrixPluginId[]        = "builtin.matrix-rain";
constexpr char kMatrixWidgetTypeId[]    = "matrix-rain";
constexpr char kProcessViewerPluginId[] = "builtin.process-viewer";
constexpr std::string_view kDefaultMatrixConfiguration =
    R"json({"seed":1999,"glyphHeightDips":18,"densityPercent":70,"speedPercent":100,"trailLengthGlyphs":18,"mutationPerSecond":8,"headColor":"#F6FFF6","trailColor":"#33FF33","glowPercent":35})json";

#if defined(_DEBUG)
std::atomic<uint64_t> gMatrixRenderAllocationCount{0};
std::atomic<DWORD> gMatrixRenderThreadId{0};

int __cdecl CountMatrixRenderAllocation(int allocationType, void*, size_t, int, long, const unsigned char*, int) noexcept
{
    if (allocationType == _HOOK_ALLOC && gMatrixRenderThreadId.load(std::memory_order_relaxed) == GetCurrentThreadId())
    {
        ++gMatrixRenderAllocationCount;
    }
    return TRUE;
}
#endif

template <typename Function> [[nodiscard]] Function ResolveFunction(HMODULE module, const char* name) noexcept
{
    const FARPROC procedure = GetProcAddress(module, name);
    Function function       = nullptr;
    static_assert(sizeof(function) == sizeof(procedure));
    std::memcpy(&function, &procedure, sizeof(function));
    return function;
}

[[nodiscard]] HRESULT ValidateRaisedWidget(IRedXeWidget& widget, RedXeRaisedExtent expected) noexcept
{
    wil::com_ptr_nothrow<IRedXeRaisedWidget> raised;
    HRESULT result = widget.QueryInterface(__uuidof(IRedXeRaisedWidget), reinterpret_cast<void**>(raised.put()));
    if (FAILED(result) || ! raised)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    if (raised->GetRaisedExtent(nullptr) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    RedXeRaisedExtent extent = static_cast<RedXeRaisedExtent>(0);
    result                   = raised->GetRaisedExtent(&extent);
    if (result != S_OK || extent != expected)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    if (raised->SetRaised(TRUE) != S_OK || raised->SetRaised(FALSE) != S_OK)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    wil::com_ptr_nothrow<IUnknown> widgetIdentity;
    wil::com_ptr_nothrow<IUnknown> raisedIdentity;
    if (FAILED(widget.QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(widgetIdentity.put()))) || FAILED(raised.query_to(raisedIdentity.put())) ||
        widgetIdentity.get() != raisedIdentity.get())
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    return S_OK;
}

[[nodiscard]] HRESULT ValidateNothingToSave(IRedXeWidget& widget) noexcept
{
    uint32_t written = 1;
    if (widget.CollectPersistentSettings(nullptr, 0, nullptr) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    std::array<char, 8> collectBuffer{};
    if (widget.CollectPersistentSettings(collectBuffer.data(), static_cast<uint32_t>(collectBuffer.size()), &written) != S_FALSE || written != 0)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    return S_OK;
}

[[nodiscard]] HRESULT ValidateEmptyNormalizedFactoryConfiguration(RedXeCreateFn create, const char* pluginId) noexcept
{
    if (! create || ! pluginId)
    {
        return E_INVALIDARG;
    }
    constexpr std::string_view normalized = R"json({"plugin":{},"instance":{}})json";
    RedXeFactoryOptions options{};
    options.sizeBytes             = sizeof(options);
    options.configurationJsonUtf8 = normalized.data();
    options.configurationBytes    = static_cast<uint32_t>(normalized.size());
    void* object                  = nullptr;
    HRESULT result                = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, pluginId, &object);
    if (FAILED(result) || ! object)
    {
        return FAILED(result) ? result : E_UNEXPECTED;
    }
    static_cast<IRedXeWidgetProvider*>(object)->Release();

    constexpr std::string_view invalid = R"json({"plugin":{},"instance":{"unexpected":1}})json";
    options.configurationJsonUtf8      = invalid.data();
    options.configurationBytes         = static_cast<uint32_t>(invalid.size());
    object                             = reinterpret_cast<void*>(1);
    result                             = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, pluginId, &object);
    if (result != HRESULT_FROM_WIN32(ERROR_INVALID_DATA) || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    options.configurationJsonUtf8 = nullptr;
    options.configurationBytes    = 1;
    object                        = reinterpret_cast<void*>(1);
    result                        = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, pluginId, &object);
    return result == E_INVALIDARG && ! object ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
}

[[nodiscard]] HRESULT ValidateSettingsContract(HMODULE module, const char* pluginId, bool expectEmpty) noexcept
{
    const RedXeGetPluginSettingsContractFn getContract = ResolveFunction<RedXeGetPluginSettingsContractFn>(module, kRedXeGetPluginSettingsContractExport);
    if (! getContract)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    const RedXePluginSettingsContract* contract = reinterpret_cast<const RedXePluginSettingsContract*>(1);
    if (getContract(pluginId, nullptr) != E_POINTER || getContract("missing.plugin", &contract) != HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || contract)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    HRESULT result = getContract(pluginId, &contract);
    if (FAILED(result) || ! contract || contract->sizeBytes != sizeof(*contract) || ! contract->schemaJsonUtf8 || contract->schemaBytes == 0 ||
        ! contract->defaultsJsonUtf8 || contract->defaultsBytes == 0)
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    const std::string_view schema(contract->schemaJsonUtf8, contract->schemaBytes);
    const std::string_view defaults(contract->defaultsJsonUtf8, contract->defaultsBytes);
    if (! schema.starts_with('{') || ! schema.ends_with('}') || ! defaults.starts_with('{') || ! defaults.ends_with('}') ||
        (expectEmpty ? defaults != "{}" : defaults == "{}"))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    return S_OK;
}

[[nodiscard]] HRESULT BuildPluginPath(const wchar_t* moduleName, std::array<wchar_t, 1024>& path) noexcept
{
    if (! moduleName)
    {
        return E_INVALIDARG;
    }
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (length >= path.size() - 1)
    {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    wchar_t* separator = std::wcsrchr(path.data(), L'\\');
    if (! separator)
    {
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    }
    const size_t prefixLength = static_cast<size_t>(separator - path.data()) + 1;
    HRESULT result            = StringCchCopyW(separator + 1, path.size() - prefixLength, L"Plugins\\");
    if (FAILED(result))
    {
        return result;
    }
    return StringCchCatW(separator + 1, path.size() - prefixLength, moduleName);
}

[[nodiscard]] HRESULT ValidateTriangleSibling(IRedXeWidgetProvider& provider, IRedXeGpuWidget& first) noexcept;

[[nodiscard]] HRESULT RunContractTests() noexcept
{
    std::array<wchar_t, 1024> path{};
    HRESULT result = BuildPluginPath(L"RotatingTriangle.dll", path);
    if (FAILED(result))
    {
        return result;
    }

    wil::unique_hmodule module{LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! module)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (GetModuleHandleW(L"d3dcompiler_47.dll"))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    const RedXeCreateFn create              = ResolveFunction<RedXeCreateFn>(module.get(), kRedXeCreateExport);
    const RedXeEnumeratePluginsFn enumerate = ResolveFunction<RedXeEnumeratePluginsFn>(module.get(), kRedXeEnumeratePluginsExport);
    if (! create || ! enumerate)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    result = ValidateSettingsContract(module.get(), kPluginId, true);
    if (FAILED(result))
    {
        return result;
    }
    result = ValidateEmptyNormalizedFactoryConfiguration(create, kPluginId);
    if (FAILED(result))
    {
        return result;
    }

    RedXeFactoryOptions options{};
    options.sizeBytes = sizeof(options);
    if (create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kPluginId, nullptr) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    void* object = reinterpret_cast<void*>(1);
    result       = create(__uuidof(IRedXeHost), &options, nullptr, kPluginId, &object);
    if (result != E_NOINTERFACE || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    object = reinterpret_cast<void*>(1);
    result = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, "missing.plugin", &object);
    if (result != HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    RedXeFactoryOptions undersized{};
    undersized.sizeBytes = sizeof(undersized.sizeBytes);
    object               = reinterpret_cast<void*>(1);
    result               = create(__uuidof(IRedXeWidgetProvider), &undersized, nullptr, kPluginId, &object);
    if (result != E_INVALIDARG || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    RedXeFactoryOptions oversized{};
    oversized.sizeBytes = sizeof(oversized) + 32;
    object              = reinterpret_cast<void*>(1);
    result              = create(__uuidof(IRedXeWidgetProvider), &oversized, nullptr, kPluginId, &object);
    if (result != E_INVALIDARG || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    object = reinterpret_cast<void*>(1);
    result = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, nullptr, &object);
    if (result != E_INVALIDARG || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    object = nullptr;
    result = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kPluginId, &object);
    if (FAILED(result) || ! object)
    {
        return FAILED(result) ? result : E_UNEXPECTED;
    }
    wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
    provider.attach(static_cast<IRedXeWidgetProvider*>(object));

    const RedXePluginMetadata* metadata = reinterpret_cast<const RedXePluginMetadata*>(1);
    uint32_t metadataCount              = 1;
    result                              = enumerate(nullptr, &metadataCount);
    if (result != E_POINTER || metadataCount != 0)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    result = enumerate(&metadata, nullptr);
    if (result != E_POINTER || metadata)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    result = enumerate(&metadata, &metadataCount);
    if (FAILED(result) || ! metadata || metadataCount != 1 || metadata[0].sizeBytes != sizeof(RedXePluginMetadata) || ! RedXeIsValidMachineId(metadata[0].id))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    const RedXePluginMetadata* secondMetadata = nullptr;
    uint32_t secondMetadataCount              = 0;
    result                                    = enumerate(&secondMetadata, &secondMetadataCount);
    if (FAILED(result) || secondMetadata != metadata || secondMetadataCount != metadataCount)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    const RedXeWidgetTypeDescriptor* widgetTypes = nullptr;
    uint32_t widgetTypeCount                     = 0;
    if (provider->GetWidgetTypes(nullptr, &widgetTypeCount) != E_POINTER || widgetTypeCount != 0)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    widgetTypes = reinterpret_cast<const RedXeWidgetTypeDescriptor*>(1);
    if (provider->GetWidgetTypes(&widgetTypes, nullptr) != E_POINTER || widgetTypes)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    result = provider->GetWidgetTypes(&widgetTypes, &widgetTypeCount);
    if (FAILED(result) || ! widgetTypes || widgetTypeCount != 1 || widgetTypes[0].sizeBytes != sizeof(RedXeWidgetTypeDescriptor) ||
        ! RedXeIsValidMachineId(widgetTypes[0].typeId))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    const RedXeWidgetTypeDescriptor* secondWidgetTypes = nullptr;
    uint32_t secondWidgetTypeCount                     = 0;
    result                                             = provider->GetWidgetTypes(&secondWidgetTypes, &secondWidgetTypeCount);
    if (FAILED(result) || secondWidgetTypes != widgetTypes || secondWidgetTypeCount != widgetTypeCount)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    if (provider->CreateWidget(kWidgetTypeId, "contract.instance", nullptr) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    IRedXeWidget* rejectedWidget = reinterpret_cast<IRedXeWidget*>(1);
    result                       = provider->CreateWidget("missing.type", "contract.instance", &rejectedWidget);
    if (result != HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || rejectedWidget)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    rejectedWidget = reinterpret_cast<IRedXeWidget*>(1);
    result         = provider->CreateWidget(kWidgetTypeId, "", &rejectedWidget);
    if (result != E_INVALIDARG || rejectedWidget)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    wil::com_ptr_nothrow<IRedXeWidget> widget;
    result = provider->CreateWidget(kWidgetTypeId, "contract.instance", widget.put());
    if (FAILED(result) || FAILED(widget->SetVisible(TRUE)) || FAILED(widget->SetVisible(FALSE)))
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    result = ValidateNothingToSave(*widget);
    if (FAILED(result))
    {
        return result;
    }

    wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
    result = widget.query_to(gpuWidget.put());
    if (FAILED(result) || ! gpuWidget)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    void* unsupportedWidget = reinterpret_cast<void*>(1);
    result                  = widget->QueryInterface(__uuidof(IRedXeWindowWidget), &unsupportedWidget);
    if (result != E_NOINTERFACE || unsupportedWidget)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    wil::com_ptr_nothrow<IUnknown> widgetIdentity;
    wil::com_ptr_nothrow<IUnknown> gpuIdentity;
    if (FAILED(widget.query_to(widgetIdentity.put())) || FAILED(gpuWidget.query_to(gpuIdentity.put())) || widgetIdentity.get() != gpuIdentity.get())
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    result = ValidateRaisedWidget(*widget, RedXeRaisedExtentQuarter);
    if (FAILED(result))
    {
        return result;
    }

    if (gpuWidget->OnDeviceCreated(nullptr) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    RedXeGpuDeviceContext invalidDevice{};
    invalidDevice.sizeBytes = sizeof(invalidDevice);
    if (gpuWidget->OnDeviceCreated(&invalidDevice) != E_INVALIDARG || gpuWidget->Render(nullptr) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    RedXeGpuFrameContext invalidFrame{};
    invalidFrame.sizeBytes = sizeof(invalidFrame);
    if (gpuWidget->Render(&invalidFrame) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    gpuWidget->OnDeviceLost();

    return ValidateTriangleSibling(*provider, *gpuWidget);
}

[[nodiscard]] HRESULT RunWindowPluginContractTests() noexcept
{
    std::array<wchar_t, 1024> path{};
    HRESULT result = BuildPluginPath(L"GdiOrbit.dll", path);
    if (FAILED(result))
    {
        return result;
    }

    wil::unique_hmodule module{LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! module)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    const RedXeCreateFn create              = ResolveFunction<RedXeCreateFn>(module.get(), kRedXeCreateExport);
    const RedXeEnumeratePluginsFn enumerate = ResolveFunction<RedXeEnumeratePluginsFn>(module.get(), kRedXeEnumeratePluginsExport);
    if (! create || ! enumerate)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    result = ValidateSettingsContract(module.get(), kGdiPluginId, true);
    if (FAILED(result))
    {
        return result;
    }
    result = ValidateEmptyNormalizedFactoryConfiguration(create, kGdiPluginId);
    if (FAILED(result))
    {
        return result;
    }

    const RedXePluginMetadata* metadata = nullptr;
    uint32_t metadataCount              = 0;
    result                              = enumerate(&metadata, &metadataCount);
    if (FAILED(result) || ! metadata || metadataCount != 1 || ! RedXeAsciiEqualsIgnoreCase(metadata[0].id, kGdiPluginId))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    RedXeFactoryOptions options{};
    options.sizeBytes = sizeof(options);
    wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
    void* providerObject = nullptr;
    result               = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kGdiPluginId, &providerObject);
    if (FAILED(result) || ! providerObject)
    {
        return FAILED(result) ? result : E_UNEXPECTED;
    }
    provider.attach(static_cast<IRedXeWidgetProvider*>(providerObject));

    const RedXeWidgetTypeDescriptor* widgetTypes = nullptr;
    uint32_t widgetTypeCount                     = 0;
    result                                       = provider->GetWidgetTypes(&widgetTypes, &widgetTypeCount);
    if (FAILED(result) || ! widgetTypes || widgetTypeCount != 1 || ! RedXeAsciiEqualsIgnoreCase(widgetTypes[0].typeId, kGdiWidgetTypeId))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    wil::com_ptr_nothrow<IRedXeWidget> widget;
    result = provider->CreateWidget(kGdiWidgetTypeId, "contract.gdi.1", widget.put());
    if (FAILED(result))
    {
        return result;
    }

    wil::com_ptr_nothrow<IRedXeWindowWidget> windowWidget;
    result = widget.query_to(windowWidget.put());
    if (FAILED(result) || ! windowWidget)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    void* unsupportedGpu = reinterpret_cast<void*>(1);
    result               = widget->QueryInterface(__uuidof(IRedXeGpuWidget), &unsupportedGpu);
    if (result != E_NOINTERFACE || unsupportedGpu)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    wil::com_ptr_nothrow<IUnknown> widgetIdentity;
    wil::com_ptr_nothrow<IUnknown> windowIdentity;
    if (FAILED(widget.query_to(widgetIdentity.put())) || FAILED(windowWidget.query_to(windowIdentity.put())) || widgetIdentity.get() != windowIdentity.get())
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    result = ValidateRaisedWidget(*widget, RedXeRaisedExtentQuarter);
    if (FAILED(result))
    {
        return result;
    }

    if (windowWidget->Attach(nullptr) != E_POINTER || windowWidget->Resize(nullptr) != E_POINTER || widget->SetVisible(FALSE) != S_OK ||
        widget->SetVisible(TRUE) != E_UNEXPECTED)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    RedXeWindowWidgetAttachContext invalidAttach{};
    invalidAttach.sizeBytes = sizeof(invalidAttach);
    if (windowWidget->Attach(&invalidAttach) != E_INVALIDARG)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    wil::unique_hwnd parent{CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 640, 360, nullptr, nullptr, nullptr, nullptr)};
    if (! parent)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    wil::unique_hwnd container{CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 640, 360, parent.get(), nullptr, nullptr, nullptr)};
    if (! container)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    const RedXeWindowWidgetAttachContext attach{
        sizeof(RedXeWindowWidgetAttachContext),
        container.get(),
        640,
        360,
        USER_DEFAULT_SCREEN_DPI,
    };
    result = windowWidget->Attach(&attach);
    if (FAILED(result) || ! GetWindow(container.get(), GW_CHILD) || windowWidget->Attach(&attach) != E_UNEXPECTED)
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    RedXeWindowWidgetSizeContext invalidSize{};
    invalidSize.sizeBytes = sizeof(invalidSize);
    if (windowWidget->Resize(&invalidSize) != E_INVALIDARG)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    const RedXeWindowWidgetSizeContext resized{
        sizeof(RedXeWindowWidgetSizeContext),
        480,
        240,
        144,
    };
    result = windowWidget->Resize(&resized);
    if (FAILED(result) || FAILED(widget->SetVisible(TRUE)) || FAILED(widget->SetVisible(FALSE)))
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    result = ValidateNothingToSave(*widget);
    if (FAILED(result))
    {
        return result;
    }

    windowWidget->Detach();
    if (GetWindow(container.get(), GW_CHILD))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    windowWidget->Detach();

    const DWORD gdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    result                = windowWidget->Attach(&attach);
    const HWND child      = GetWindow(container.get(), GW_CHILD);
    if (FAILED(result) || ! child || GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= gdiBefore)
        return FAILED(result) ? result : E_FAIL;
    (void)container.release(); // Windows destroys both descendants with the parent.
    parent.reset();
    if (IsWindow(child) || GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) != gdiBefore || widget->SetVisible(TRUE) != E_UNEXPECTED)
        return E_FAIL;
    windowWidget->Detach();

    // The host keeps modules mapped; preserve that policy for this registered-window-class fixture.
    (void)module.release();
    return S_OK;
}

struct MatrixRenderTarget final
{
    uint32_t width                 = 0;
    uint32_t height                = 0;
    D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;
    wil::com_ptr_nothrow<ID3D11Device> device;
    wil::com_ptr_nothrow<ID3D11DeviceContext> context;
    wil::com_ptr_nothrow<ID3D11Texture2D> texture;
    wil::com_ptr_nothrow<ID3D11RenderTargetView> renderTarget;
    wil::com_ptr_nothrow<ID3D11Texture2D> staging;
    wil::com_ptr_nothrow<ID3D11Query> completionQuery;
};

[[nodiscard]] HRESULT CreateMatrixRenderTarget(uint32_t width,
                                               uint32_t height,
                                               MatrixRenderTarget& target,
                                               D3D_DRIVER_TYPE driverType = D3D_DRIVER_TYPE_WARP) noexcept
{
    if (width == 0 || height == 0)
    {
        return E_INVALIDARG;
    }

    constexpr std::array featureLevels{
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };
    MatrixRenderTarget created{};
    created.width  = width;
    created.height = height;
    HRESULT result = D3D11CreateDevice(nullptr,
                                       driverType,
                                       nullptr,
                                       D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                       featureLevels.data(),
                                       static_cast<UINT>(featureLevels.size()),
                                       D3D11_SDK_VERSION,
                                       created.device.put(),
                                       &created.featureLevel,
                                       created.context.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_TEXTURE2D_DESC textureDescription{};
    textureDescription.Width            = width;
    textureDescription.Height           = height;
    textureDescription.MipLevels        = 1;
    textureDescription.ArraySize        = 1;
    textureDescription.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    textureDescription.SampleDesc.Count = 1;
    textureDescription.Usage            = D3D11_USAGE_DEFAULT;
    textureDescription.BindFlags        = D3D11_BIND_RENDER_TARGET;
    result                              = created.device->CreateTexture2D(&textureDescription, nullptr, created.texture.put());
    if (FAILED(result))
    {
        return result;
    }
    result = created.device->CreateRenderTargetView(created.texture.get(), nullptr, created.renderTarget.put());
    if (FAILED(result))
    {
        return result;
    }

    textureDescription.Usage          = D3D11_USAGE_STAGING;
    textureDescription.BindFlags      = 0;
    textureDescription.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    result                            = created.device->CreateTexture2D(&textureDescription, nullptr, created.staging.put());
    if (FAILED(result))
    {
        return result;
    }

    D3D11_QUERY_DESC queryDescription{};
    queryDescription.Query = D3D11_QUERY_EVENT;
    result                 = created.device->CreateQuery(&queryDescription, created.completionQuery.put());
    if (FAILED(result))
    {
        return result;
    }

    target = std::move(created);
    return S_OK;
}

// backgroundColor is the host-resolved dashboard background (opaque ARGB) the provider paints behind the rain.
[[nodiscard]] HRESULT CreateMatrixProvider(RedXeCreateFn create,
                                           std::string_view configuration,
                                           wil::com_ptr_nothrow<IRedXeWidgetProvider>& provider,
                                           uint32_t backgroundColor = 0xFF010502) noexcept
{
    if (! create || provider)
    {
        return E_INVALIDARG;
    }
    try
    {
        std::string envelope;
        envelope.reserve(configuration.size() + 32);
        envelope.append("{\"plugin\":{},\"instance\":").append(configuration).append("}");
        RedXeFactoryOptions options{};
        options.sizeBytes             = sizeof(options);
        options.configurationJsonUtf8 = envelope.data();
        options.configurationBytes    = static_cast<uint32_t>(envelope.size());
        options.backgroundColor       = backgroundColor;
        void* object                  = nullptr;
        const HRESULT result          = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &object);
        if (FAILED(result))
        {
            return result;
        }
        if (! object)
        {
            return E_UNEXPECTED;
        }
        provider.attach(static_cast<IRedXeWidgetProvider*>(object));
        return S_OK;
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

[[nodiscard]] HRESULT CreateMatrixWidget(IRedXeWidgetProvider& provider,
                                         wil::com_ptr_nothrow<IRedXeWidget>& widget,
                                         wil::com_ptr_nothrow<IRedXeGpuWidget>& gpuWidget) noexcept
{
    HRESULT result = provider.CreateWidget(kMatrixWidgetTypeId, "matrix.contract.1", widget.put());
    if (FAILED(result))
    {
        return result;
    }
    result = widget.query_to(gpuWidget.put());
    return SUCCEEDED(result) && gpuWidget ? S_OK : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
}

[[nodiscard]] HRESULT RenderMatrixFrame(IRedXeGpuWidget& widget, MatrixRenderTarget& target, float elapsedSeconds, std::vector<std::uint8_t>& pixels) noexcept
{
    try
    {
        target.context->ClearState();
        ID3D11RenderTargetView* renderTargets[] = {target.renderTarget.get()};
        target.context->OMSetRenderTargets(1, renderTargets, nullptr);
        const D3D11_VIEWPORT viewport{
            0.0f,
            0.0f,
            static_cast<float>(target.width),
            static_cast<float>(target.height),
            0.0f,
            1.0f,
        };
        target.context->RSSetViewports(1, &viewport);
        const RedXeWidgetFrameContext frame{
            sizeof(RedXeWidgetFrameContext),
            target.width,
            target.height,
            USER_DEFAULT_SCREEN_DPI,
            elapsedSeconds,
            1.0f / 60.0f,
        };
        const RedXeGpuFrameContext gpuFrame{
            sizeof(RedXeGpuFrameContext),
            &frame,
            target.context.get(),
            viewport,
        };
        HRESULT result = widget.Render(&gpuFrame);
        if (FAILED(result))
        {
            return result;
        }

        target.context->CopyResource(target.staging.get(), target.texture.get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        result = target.context->Map(target.staging.get(), 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(result))
        {
            return result;
        }
        const auto unmap      = wil::scope_exit([&]() noexcept { target.context->Unmap(target.staging.get(), 0); });
        const size_t rowBytes = static_cast<size_t>(target.width) * 4U;
        pixels.resize(rowBytes * target.height);
        for (uint32_t row = 0; row < target.height; ++row)
        {
            std::memcpy(pixels.data() + static_cast<size_t>(row) * rowBytes,
                        static_cast<const std::uint8_t*>(mapped.pData) + static_cast<size_t>(row) * mapped.RowPitch,
                        rowBytes);
        }
        return S_OK;
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

[[nodiscard]] HRESULT ValidateTriangleSibling(IRedXeWidgetProvider& provider, IRedXeGpuWidget& first) noexcept
{
    MatrixRenderTarget target;
    HRESULT result = CreateMatrixRenderTarget(160, 160, target);
    if (FAILED(result))
        return result;
    wil::com_ptr_nothrow<IRedXeWidget> widget;
    wil::com_ptr_nothrow<IRedXeGpuWidget> sibling;
    result = provider.CreateWidget(kWidgetTypeId, "contract.triangle.sibling", widget.put());
    if (FAILED(result) || FAILED(widget.query_to(sibling.put())))
        return FAILED(result) ? result : E_NOINTERFACE;
    const RedXeGpuDeviceContext created{sizeof(created), target.device.get(), DXGI_FORMAT_R8G8B8A8_UNORM, target.featureLevel};
    if (FAILED(result = first.OnDeviceCreated(&created)) || FAILED(result = first.OnDeviceCreated(&created)) ||
        FAILED(result = sibling->OnDeviceCreated(&created)))
        return result;
    first.OnDeviceLost();
    first.OnDeviceLost();
    std::vector<uint8_t> pixels;
    result = RenderMatrixFrame(*sibling, target, 1.0f, pixels);
    sibling->OnDeviceLost();
    return result;
}

[[nodiscard]] HRESULT ValidateAllocationFreeMatrixRender(IRedXeGpuWidget& widget, MatrixRenderTarget& target) noexcept
{
#if defined(_DEBUG)
    ID3D11RenderTargetView* renderTargets[] = {target.renderTarget.get()};
    target.context->OMSetRenderTargets(1, renderTargets, nullptr);
    const D3D11_VIEWPORT viewport{
        0.0f,
        0.0f,
        static_cast<float>(target.width),
        static_cast<float>(target.height),
        0.0f,
        1.0f,
    };
    target.context->RSSetViewports(1, &viewport);
    RedXeWidgetFrameContext frame{
        sizeof(RedXeWidgetFrameContext),
        target.width,
        target.height,
        USER_DEFAULT_SCREEN_DPI,
        0.0f,
        1.0f / 60.0f,
    };
    const RedXeGpuFrameContext gpuFrame{
        sizeof(RedXeGpuFrameContext),
        &frame,
        target.context.get(),
        viewport,
    };
    for (uint32_t warmup = 0; warmup < 1024; ++warmup)
    {
        frame.elapsedSeconds = static_cast<float>(warmup) / 60.0f;
        const HRESULT result = widget.Render(&gpuFrame);
        if (FAILED(result))
        {
            return result;
        }
    }
    target.context->Flush();
    Sleep(100);

    gMatrixRenderAllocationCount = 0;
    gMatrixRenderThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
    const _CRT_ALLOC_HOOK previousHook = _CrtSetAllocHook(CountMatrixRenderAllocation);
    HRESULT renderResult               = S_OK;
    for (uint32_t frameIndex = 0; frameIndex < 240; ++frameIndex)
    {
        frame.elapsedSeconds = static_cast<float>(frameIndex) / 60.0f;
        renderResult         = widget.Render(&gpuFrame);
        if (FAILED(renderResult))
        {
            break;
        }
    }
    // The CRT return type erases noexcept; restore the exact previous hook unchanged.
    // Owner: RedXe test maintainers; review: 2027-01-31.
#pragma warning(suppress : 5039)
    (void)_CrtSetAllocHook(previousHook);
    gMatrixRenderThreadId.store(0, std::memory_order_relaxed);
    if (FAILED(renderResult))
    {
        return renderResult;
    }
    if (gMatrixRenderAllocationCount != 0)
    {
        std::wprintf(L"Matrix render CRT allocations: %llu\n", static_cast<unsigned long long>(gMatrixRenderAllocationCount.load()));
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
#else
    (void)widget;
    (void)target;
#endif
    return S_OK;
}

[[nodiscard]] bool ContainsBackgroundAndGlyphPixels(const std::vector<std::uint8_t>& pixels, std::array<std::uint8_t, 4> background) noexcept
{
    bool foundBackground = false;
    bool foundGlyph      = false;
    for (size_t offset = 0; offset + 3 < pixels.size(); offset += 4)
    {
        const bool matches = pixels[offset] == background[0] && pixels[offset + 1] == background[1] && pixels[offset + 2] == background[2] &&
                             pixels[offset + 3] == background[3];
        foundBackground    = foundBackground || matches;
        foundGlyph         = foundGlyph || ! matches;
    }
    return foundBackground && foundGlyph;
}

[[nodiscard]] HRESULT ValidateMatrixConfigurationRejections(RedXeCreateFn create) noexcept
{
    RedXeFactoryOptions options{};
    options.sizeBytes             = sizeof(options);
    char present                  = '{';
    options.configurationJsonUtf8 = &present;
    options.configurationBytes    = 0;
    void* object                  = reinterpret_cast<void*>(1);
    if (create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &object) != E_INVALIDARG || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    options.configurationJsonUtf8 = kDefaultMatrixConfiguration.data();
    options.configurationBytes    = static_cast<uint32_t>(kDefaultMatrixConfiguration.size());
    object                        = reinterpret_cast<void*>(1);
    if (create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &object) != HRESULT_FROM_WIN32(ERROR_INVALID_DATA) || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    options.configurationJsonUtf8 = nullptr;
    options.configurationBytes    = 1;
    object                        = reinterpret_cast<void*>(1);
    if (create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &object) != E_INVALIDARG || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    options.configurationJsonUtf8 = &present;
    options.configurationBytes    = kRedXeMaximumFactoryConfigurationBytes + 1;
    object                        = reinterpret_cast<void*>(1);
    if (create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &object) != E_INVALIDARG || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    struct Mutation final
    {
        std::string_view before;
        std::string_view after;
    };
    constexpr std::array mutations{
        Mutation{"\"seed\":1999", "\"seed\":4294967296"},
        Mutation{"\"glyphHeightDips\":18", "\"glyphHeightDips\":11"},
        Mutation{"\"densityPercent\":70", "\"densityPercent\":101"},
        Mutation{"\"speedPercent\":100", "\"speedPercent\":24"},
        Mutation{"\"trailLengthGlyphs\":18", "\"trailLengthGlyphs\":49"},
        Mutation{"\"mutationPerSecond\":8", "\"mutationPerSecond\":31"},
        Mutation{"\"headColor\":\"#F6FFF6\"", "\"headColor\":\"F6FFF6\""},
        Mutation{"\"trailColor\":\"#33FF33\"", "\"trailColor\":\"#33FF3G\""},
        Mutation{"\"trailColor\":\"#33FF33\"", "\"trailColor\":\"#33FF33\",\"backgroundColor\":\"#010502\""},
        Mutation{"\"glowPercent\":35", "\"glowPercent\":101"},
        Mutation{"\"seed\":1999", "\"seed\":1999,\"seed\":1"},
        Mutation{"\"glowPercent\":35", "\"glowPercent\":35,\"unknown\":1"},
    };
    try
    {
        for (const Mutation& mutation : mutations)
        {
            std::string invalid(kDefaultMatrixConfiguration);
            const size_t offset = invalid.find(mutation.before);
            if (offset == std::string::npos)
            {
                return E_UNEXPECTED;
            }
            invalid.replace(offset, mutation.before.size(), mutation.after);
            std::string envelope;
            envelope.reserve(invalid.size() + 32);
            envelope.append("{\"plugin\":{},\"instance\":").append(invalid).append("}");
            options.configurationJsonUtf8 = envelope.data();
            options.configurationBytes    = static_cast<uint32_t>(envelope.size());
            object                        = reinterpret_cast<void*>(1);
            const HRESULT result          = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &object);
            if (result != HRESULT_FROM_WIN32(ERROR_INVALID_DATA) || object)
            {
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
        }
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        return E_FAIL;
    }

    constexpr std::array<std::string_view, 4> invalidNormalizedConfigurations{
        R"json({"plugin":{"unexpected":1},"instance":{"seed":1999,"glyphHeightDips":18,"densityPercent":70,"speedPercent":100,"trailLengthGlyphs":18,"mutationPerSecond":8,"headColor":"#F6FFF6","trailColor":"#33FF33","glowPercent":35}})json",
        R"json({"plugin":{},"instance":{}})json",
        R"json({"plugin":{},"instance":{"seed":1999,"glyphHeightDips":18,"densityPercent":70,"speedPercent":100,"trailLengthGlyphs":18,"mutationPerSecond":8,"headColor":"#F6FFF6","trailColor":"#33FF33","glowPercent":35},"unknown":1})json",
        R"json({"instance":{"seed":1999,"glyphHeightDips":18,"densityPercent":70,"speedPercent":100,"trailLengthGlyphs":18,"mutationPerSecond":8,"headColor":"#F6FFF6","trailColor":"#33FF33","glowPercent":35}})json",
    };
    for (const std::string_view invalid : invalidNormalizedConfigurations)
    {
        options.configurationJsonUtf8 = invalid.data();
        options.configurationBytes    = static_cast<uint32_t>(invalid.size());
        object                        = reinterpret_cast<void*>(1);
        if (create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &object) != HRESULT_FROM_WIN32(ERROR_INVALID_DATA) || object)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
    }
    return S_OK;
}

[[nodiscard]] HRESULT ValidateMatrixRendering(RedXeCreateFn create) noexcept
{
    wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
    HRESULT result = CreateMatrixProvider(create, kDefaultMatrixConfiguration, provider);
    if (FAILED(result))
    {
        return result;
    }
    wil::com_ptr_nothrow<IRedXeWidget> widget;
    wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
    result = CreateMatrixWidget(*provider, widget, gpuWidget);
    if (FAILED(result))
    {
        return result;
    }

    IRedXeWidget* duplicate = reinterpret_cast<IRedXeWidget*>(1);
    result                  = provider->CreateWidget(kMatrixWidgetTypeId, "matrix.contract.2", &duplicate);
    if (result != HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES) || duplicate)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    void* unsupported = reinterpret_cast<void*>(1);
    result            = widget->QueryInterface(__uuidof(IRedXeWindowWidget), &unsupported);
    if (result != E_NOINTERFACE || unsupported)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    wil::com_ptr_nothrow<IUnknown> widgetIdentity;
    wil::com_ptr_nothrow<IUnknown> gpuIdentity;
    if (FAILED(widget.query_to(widgetIdentity.put())) || FAILED(gpuWidget.query_to(gpuIdentity.put())) || widgetIdentity.get() != gpuIdentity.get())
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    result = ValidateRaisedWidget(*widget, RedXeRaisedExtentFull);
    if (FAILED(result))
    {
        return result;
    }

    if (gpuWidget->OnDeviceCreated(nullptr) != E_POINTER || gpuWidget->Render(nullptr) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    RedXeGpuDeviceContext invalidDevice{};
    invalidDevice.sizeBytes = sizeof(invalidDevice);
    if (gpuWidget->OnDeviceCreated(&invalidDevice) != E_POINTER)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    RedXeGpuFrameContext invalidFrame{};
    invalidFrame.sizeBytes = sizeof(uint32_t);
    if (gpuWidget->Render(&invalidFrame) != E_INVALIDARG)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    MatrixRenderTarget target;
    result = CreateMatrixRenderTarget(320, 180, target);
    if (FAILED(result))
    {
        return result;
    }
    const RedXeGpuDeviceContext deviceContext{
        sizeof(RedXeGpuDeviceContext),
        target.device.get(),
        DXGI_FORMAT_R8G8B8A8_UNORM,
        target.featureLevel,
    };
    result = gpuWidget->OnDeviceCreated(&deviceContext);
    if (FAILED(result))
    {
        return result;
    }
    result = ValidateAllocationFreeMatrixRender(*gpuWidget, target);
    if (FAILED(result))
    {
        return result;
    }

    std::vector<std::uint8_t> first;
    std::vector<std::uint8_t> identical;
    std::vector<std::uint8_t> animated;
    result = RenderMatrixFrame(*gpuWidget, target, 1.25f, first);
    if (SUCCEEDED(result))
    {
        result = RenderMatrixFrame(*gpuWidget, target, 1.25f, identical);
    }
    if (SUCCEEDED(result))
    {
        result = RenderMatrixFrame(*gpuWidget, target, 2.25f, animated);
    }
    if (FAILED(result) || first != identical || first == animated || ! ContainsBackgroundAndGlyphPixels(first, {0x01, 0x05, 0x02, 0xFF}))
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    gpuWidget->OnDeviceLost();
    MatrixRenderTarget recreatedTarget;
    result = CreateMatrixRenderTarget(320, 180, recreatedTarget);
    if (FAILED(result))
    {
        return result;
    }
    const RedXeGpuDeviceContext recreatedDeviceContext{
        sizeof(RedXeGpuDeviceContext),
        recreatedTarget.device.get(),
        DXGI_FORMAT_R8G8B8A8_UNORM,
        recreatedTarget.featureLevel,
    };
    result = gpuWidget->OnDeviceCreated(&recreatedDeviceContext);
    if (SUCCEEDED(result))
    {
        result = RenderMatrixFrame(*gpuWidget, recreatedTarget, 1.25f, identical);
    }
    gpuWidget->OnDeviceLost();
    if (FAILED(result) || first != identical)
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    try
    {
        // The background arrives through the factory options rather than the borrowed JSON; both are copied
        // before RedXeCreate returns, so wiping the JSON afterwards must not disturb the rendered color.
        std::string borrowed(kDefaultMatrixConfiguration);
        wil::com_ptr_nothrow<IRedXeWidgetProvider> borrowedProvider;
        result = CreateMatrixProvider(create, borrowed, borrowedProvider, 0xFF7A1133);
        if (FAILED(result))
        {
            return result;
        }
        std::fill(borrowed.begin(), borrowed.end(), 'X');
        wil::com_ptr_nothrow<IRedXeWidget> borrowedWidget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> borrowedGpuWidget;
        result = CreateMatrixWidget(*borrowedProvider, borrowedWidget, borrowedGpuWidget);
        if (FAILED(result))
        {
            return result;
        }
        result = borrowedGpuWidget->OnDeviceCreated(&recreatedDeviceContext);
        std::vector<std::uint8_t> borrowedPixels;
        if (SUCCEEDED(result))
        {
            result = RenderMatrixFrame(*borrowedGpuWidget, recreatedTarget, 1.25f, borrowedPixels);
        }
        borrowedGpuWidget->OnDeviceLost();
        if (FAILED(result) || ! ContainsBackgroundAndGlyphPixels(borrowedPixels, {0x7A, 0x11, 0x33, 0xFF}))
        {
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        return E_FAIL;
    }

    constexpr std::array<std::string_view, 2> limitConfigurations{
        R"json({"seed":0,"glyphHeightDips":12,"densityPercent":10,"speedPercent":25,"trailLengthGlyphs":6,"mutationPerSecond":0,"headColor":"#000000","trailColor":"#000000","glowPercent":0})json",
        R"json({"seed":4294967295,"glyphHeightDips":48,"densityPercent":100,"speedPercent":300,"trailLengthGlyphs":48,"mutationPerSecond":30,"headColor":"#FFFFFF","trailColor":"#FFFFFF","glowPercent":100})json",
    };
    for (const std::string_view configuration : limitConfigurations)
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> limitProvider;
        result = CreateMatrixProvider(create, configuration, limitProvider);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidget> limitWidget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> limitGpuWidget;
        result = CreateMatrixWidget(*limitProvider, limitWidget, limitGpuWidget);
        if (SUCCEEDED(result))
        {
            result = limitGpuWidget->OnDeviceCreated(&recreatedDeviceContext);
        }
        if (SUCCEEDED(result))
        {
            result = RenderMatrixFrame(*limitGpuWidget, recreatedTarget, 3.0f, identical);
        }
        limitGpuWidget->OnDeviceLost();
        if (FAILED(result))
        {
            return result;
        }
    }

    wil::com_ptr_nothrow<IRedXeWidgetProvider> differentSeedProvider;
    try
    {
        std::string differentSeed(kDefaultMatrixConfiguration);
        const size_t seedOffset = differentSeed.find("\"seed\":1999");
        differentSeed.replace(seedOffset, std::string_view("\"seed\":1999").size(), "\"seed\":2000");
        result = CreateMatrixProvider(create, differentSeed, differentSeedProvider);
    }
    catch (...)
    {
        return E_OUTOFMEMORY;
    }
    if (FAILED(result))
    {
        return result;
    }
    wil::com_ptr_nothrow<IRedXeWidget> differentSeedWidget;
    wil::com_ptr_nothrow<IRedXeGpuWidget> differentSeedGpuWidget;
    result = CreateMatrixWidget(*differentSeedProvider, differentSeedWidget, differentSeedGpuWidget);
    if (SUCCEEDED(result))
    {
        result = differentSeedGpuWidget->OnDeviceCreated(&recreatedDeviceContext);
    }
    std::vector<std::uint8_t> differentSeedPixels;
    if (SUCCEEDED(result))
    {
        result = RenderMatrixFrame(*differentSeedGpuWidget, recreatedTarget, 1.25f, differentSeedPixels);
    }
    differentSeedGpuWidget->OnDeviceLost();
    return FAILED(result) || first == differentSeedPixels ? (FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA)) : S_OK;
}

[[nodiscard]] HRESULT ValidateMatrixBloomRecovery(RedXeCreateFn create) noexcept
{
    MatrixRenderTarget target;
    HRESULT result = CreateMatrixRenderTarget(320, 180, target);
    if (FAILED(result))
        return result;
    wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
    wil::com_ptr_nothrow<IRedXeWidget> widget;
    wil::com_ptr_nothrow<IRedXeGpuWidget> gpu;
    if (FAILED(result = CreateMatrixProvider(create, kDefaultMatrixConfiguration, provider)) || FAILED(result = CreateMatrixWidget(*provider, widget, gpu)))
        return result;
    const RedXeGpuDeviceContext created{sizeof(created), target.device.get(), DXGI_FORMAT_R8G8B8A8_UNORM, target.featureLevel};
    const RedXeGpuTargetSizeContext tooLarge{sizeof(tooLarge), D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION * 4U + 1U, target.height, 96};
    const RedXeGpuTargetSizeContext validSize{sizeof(validSize), target.width, target.height, 96};
    std::vector<uint8_t> before, after;
    const HRESULT staged              = gpu->OnTargetSizeChanged(&tooLarge);
    const HRESULT refused             = gpu->OnDeviceCreated(&created);
    const HRESULT renderWithoutDevice = RenderMatrixFrame(*gpu, target, 1.0f, before);
    if (FAILED(staged) || refused != E_INVALIDARG || renderWithoutDevice != E_UNEXPECTED)
    {
        std::wprintf(L"Matrix Rain bloom rollback: staged=0x%08X created=0x%08X render=0x%08X\n",
                     static_cast<unsigned>(staged),
                     static_cast<unsigned>(refused),
                     static_cast<unsigned>(renderWithoutDevice));
        return E_FAIL;
    }
    if (FAILED(result = gpu->OnTargetSizeChanged(&validSize)) || FAILED(result = gpu->OnDeviceCreated(&created)) ||
        FAILED(result = RenderMatrixFrame(*gpu, target, 1.0f, before)))
        return result;
    gpu->OnDeviceLost();
    if (FAILED(result = gpu->OnDeviceCreated(&created)) || FAILED(result = RenderMatrixFrame(*gpu, target, 1.0f, after)))
        return result;
    gpu->OnDeviceLost();
    if (before != after)
    {
        std::wprintf(L"Matrix Rain lost its accepted bloom extent during device recreation.\n");
        return E_FAIL;
    }
    return S_OK;
}

[[nodiscard]] HRESULT RunMatrixRainContractTests() noexcept
{
    const bool compilerWasLoaded    = GetModuleHandleW(L"d3dcompiler_47.dll") != nullptr;
    const bool directWriteWasLoaded = GetModuleHandleW(L"dwrite.dll") != nullptr;
    const bool wicWasLoaded         = GetModuleHandleW(L"windowscodecs.dll") != nullptr;

    std::array<wchar_t, 1024> path{};
    HRESULT result = BuildPluginPath(L"MatrixRain.dll", path);
    if (FAILED(result))
    {
        return result;
    }
    wil::unique_hmodule module{LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! module)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if ((! compilerWasLoaded && GetModuleHandleW(L"d3dcompiler_47.dll")) || (! directWriteWasLoaded && GetModuleHandleW(L"dwrite.dll")) ||
        (! wicWasLoaded && GetModuleHandleW(L"windowscodecs.dll")))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    const RedXeCreateFn create              = ResolveFunction<RedXeCreateFn>(module.get(), kRedXeCreateExport);
    const RedXeEnumeratePluginsFn enumerate = ResolveFunction<RedXeEnumeratePluginsFn>(module.get(), kRedXeEnumeratePluginsExport);
    if (! create || ! enumerate)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    result = ValidateSettingsContract(module.get(), kMatrixPluginId, false);
    if (FAILED(result))
    {
        return result;
    }

    const RedXePluginMetadata* metadata = nullptr;
    uint32_t metadataCount              = 0;
    result                              = enumerate(&metadata, &metadataCount);
    if (FAILED(result) || ! metadata || metadataCount != 1 || ! RedXeAsciiEqualsIgnoreCase(metadata[0].id, kMatrixPluginId))
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    RedXeFactoryOptions options{};
    options.sizeBytes    = sizeof(options);
    void* providerObject = nullptr;
    result               = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kMatrixPluginId, &providerObject);
    if (FAILED(result) || ! providerObject)
    {
        return FAILED(result) ? result : E_UNEXPECTED;
    }
    wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
    provider.attach(static_cast<IRedXeWidgetProvider*>(providerObject));

    const RedXeWidgetTypeDescriptor* widgetTypes = nullptr;
    uint32_t widgetTypeCount                     = 0;
    result                                       = provider->GetWidgetTypes(&widgetTypes, &widgetTypeCount);
    if (FAILED(result) || ! widgetTypes || widgetTypeCount != 1 || widgetTypes[0].sizeBytes != sizeof(RedXeWidgetTypeDescriptor) ||
        ! RedXeAsciiEqualsIgnoreCase(widgetTypes[0].typeId, kMatrixWidgetTypeId) || (widgetTypes[0].flags & RedXeWidgetFlagContinuousAnimation) == 0)
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    RedXeFactoryOptions oversizedOptions{};
    oversizedOptions.sizeBytes = sizeof(oversizedOptions) + 32;
    void* rejectedObject       = reinterpret_cast<void*>(1);
    result                     = create(__uuidof(IRedXeWidgetProvider), &oversizedOptions, nullptr, kMatrixPluginId, &rejectedObject);
    if (result != E_INVALIDARG || rejectedObject)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    result = ValidateMatrixConfigurationRejections(create);
    if (FAILED(result))
    {
        return result;
    }
    result = ValidateMatrixRendering(create);
    return FAILED(result) ? result : ValidateMatrixBloomRecovery(create);
}

constexpr std::string_view kDefaultShadersConfiguration =
    R"json({"mode":"slideshow","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json";

[[nodiscard]] HRESULT CreateShadersProvider(RedXeCreateFn create, std::string_view configuration, wil::com_ptr_nothrow<IRedXeWidgetProvider>& provider) noexcept
{
    if (! create || provider)
    {
        return E_INVALIDARG;
    }
    try
    {
        std::string envelope;
        envelope.reserve(configuration.size() + 32);
        envelope.append("{\"plugin\":{},\"instance\":").append(configuration).append("}");
        RedXeFactoryOptions options{};
        options.sizeBytes             = sizeof(options);
        options.configurationJsonUtf8 = envelope.data();
        options.configurationBytes    = static_cast<uint32_t>(envelope.size());
        options.backgroundColor       = 0xFF010502;
        void* object                  = nullptr;
        const HRESULT result          = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, Shaders::kPluginId, &object);
        if (FAILED(result))
        {
            return result;
        }
        if (! object)
        {
            return E_UNEXPECTED;
        }
        provider.attach(static_cast<IRedXeWidgetProvider*>(object));
        return S_OK;
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

// A widget of `provider` with device resources on `target`, sized to the target, ready to render.
[[nodiscard]] HRESULT PrepareShadersWidget(IRedXeWidgetProvider& provider,
                                           MatrixRenderTarget& target,
                                           const char* instanceId,
                                           wil::com_ptr_nothrow<IRedXeWidget>& widget,
                                           wil::com_ptr_nothrow<IRedXeGpuWidget>& gpuWidget) noexcept
{
    HRESULT result = provider.CreateWidget(Shaders::kWidgetTypeId, instanceId, widget.put());
    if (FAILED(result))
    {
        return result;
    }
    result = widget.query_to(gpuWidget.put());
    if (FAILED(result) || ! gpuWidget)
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    wil::com_ptr_nothrow<IRedXeRaisedWidget> raised;
    RedXeRaisedExtent extent = RedXeRaisedExtentQuarter;
    if (FAILED(widget.query_to(raised.put())) || ! raised || FAILED(raised->GetRaisedExtent(&extent)) || extent != RedXeRaisedExtentFull)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    const RedXeGpuDeviceContext deviceContext{
        sizeof(RedXeGpuDeviceContext),
        target.device.get(),
        DXGI_FORMAT_R8G8B8A8_UNORM,
        target.featureLevel,
    };
    result = gpuWidget->OnDeviceCreated(&deviceContext);
    if (FAILED(result))
    {
        return result;
    }
    const RedXeGpuTargetSizeContext sizeContext{
        sizeof(RedXeGpuTargetSizeContext),
        target.width,
        target.height,
        USER_DEFAULT_SCREEN_DPI,
    };
    return gpuWidget->OnTargetSizeChanged(&sizeContext);
}

[[nodiscard]] bool HasAtLeastTwoColors(const std::vector<std::uint8_t>& pixels) noexcept
{
    if (pixels.size() < 8)
    {
        return false;
    }
    for (size_t offset = 4; offset + 3 < pixels.size(); offset += 4)
    {
        if (std::memcmp(pixels.data(), pixels.data() + offset, 4) != 0)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] HRESULT ReadShadersDiagnostics(HMODULE module, ShadersTestDiagnostics& diagnostics) noexcept
{
    const auto getDiagnostics = ResolveFunction<ShadersGetTestDiagnosticsFn>(module, kShadersGetTestDiagnosticsExport);
    if (! getDiagnostics)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    diagnostics = ShadersTestDiagnostics{sizeof(ShadersTestDiagnostics), 0, 0, 0, 0, 0, 0};
    return getDiagnostics(&diagnostics);
}

[[nodiscard]] HRESULT ValidateShadersSetupAttribution(HMODULE module) noexcept
{
    const auto measure = ResolveFunction<ShadersMeasureTestSetupFn>(module, kShadersMeasureTestSetupExport);
    const auto copy    = ResolveFunction<ShadersCopyTestBackgroundFn>(module, kShadersCopyTestBackgroundExport);
    if (! measure || ! copy)
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    ShadersSetupTimings timings{};
    timings.sizeBytes = sizeof(timings);
    ShadersSetupTimings shortRecord{};
    shortRecord.sizeBytes = sizeof(uint32_t);
    if (measure(nullptr, nullptr) != E_POINTER || measure(nullptr, &shortRecord) != E_INVALIDARG || measure(nullptr, &timings) != E_POINTER ||
        timings.phaseCount != kShadersSetupPhaseCount ||
        std::any_of(std::begin(timings.phaseCalls), std::end(timings.phaseCalls), [](uint32_t calls) { return calls != 0; }))
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    const uint32_t capacity = kShadersBackgroundTexelCount + 2;
    std::unique_ptr<uint32_t[]> pixels(new (std::nothrow) uint32_t[capacity]);
    if (! pixels)
        return E_OUTOFMEMORY;
    constexpr uint32_t sentinel = 0x13579BDF;
    std::fill_n(pixels.get(), capacity, sentinel);
    if (copy(nullptr, kShadersBackgroundTexelCount) != E_POINTER ||
        copy(pixels.get() + 1, kShadersBackgroundTexelCount - 1) != HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) ||
        ! std::all_of(pixels.get(), pixels.get() + capacity, [](uint32_t value) { return value == sentinel; }))
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    HRESULT result = copy(pixels.get() + 1, kShadersBackgroundTexelCount + 1);
    if (FAILED(result) || pixels[0] != sentinel || pixels[capacity - 1] != sentinel ||
        ! std::all_of(pixels.get() + 1, pixels.get() + capacity - 1, [](uint32_t value) { return (value & 0xFF000000U) == 0xFF000000U; }))
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    result = ValidateShadersBackgroundReference(pixels.get() + 1, kShadersBackgroundTexelCount);
    if (FAILED(result))
        return result;
    MatrixRenderTarget target;
    result = CreateMatrixRenderTarget(160, 90, target);
    if (FAILED(result))
        return result;
    const RedXeGpuDeviceContext context{sizeof(RedXeGpuDeviceContext), target.device.get(), DXGI_FORMAT_R8G8B8A8_UNORM, target.featureLevel};
    ShadersTestDiagnostics before{}, after{};
    result = ReadShadersDiagnostics(module, before);
    if (SUCCEEDED(result))
        result = measure(&context, &timings);
    if (FAILED(result))
        return result;
    if (timings.frequency == 0 || timings.totalTicks == 0)
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    uint64_t total = 0;
    for (uint32_t index = 0; index < kShadersSetupPhaseCount; ++index)
    {
        if (timings.phaseCalls[index] != 1 || timings.phaseResults[index] != S_OK)
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        total += timings.phaseTicks[index];
    }
    target.context->ClearState();
    result = ReadShadersDiagnostics(module, after);
    if (FAILED(result) || total > timings.totalTicks || before.liveProviderCount != after.liveProviderCount ||
        before.liveWidgetCount != after.liveWidgetCount || before.liveSharedResourceSetCount != after.liveSharedResourceSetCount)
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    std::wprintf(L"5H4D3R5 setup attribution: refusal, pixel bounds, six phases and owner retirement pass.\n");
    return S_OK;
}

[[nodiscard]] HRESULT RunShadersSetupAttribution(bool hardware, const wchar_t* pixelsPath) noexcept
{
    std::array<wchar_t, 1024> path{};
    HRESULT result = BuildPluginPath(L"5H4D3R5.dll", path);
    if (FAILED(result))
        return result;
    wil::unique_hmodule module{LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! module)
        return HRESULT_FROM_WIN32(GetLastError());
    const auto measure = ResolveFunction<ShadersMeasureTestSetupFn>(module.get(), kShadersMeasureTestSetupExport);
    const auto copy    = ResolveFunction<ShadersCopyTestBackgroundFn>(module.get(), kShadersCopyTestBackgroundExport);
    if (! measure || ! copy)
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    if (pixelsPath)
    {
        std::unique_ptr<uint32_t[]> pixels(new (std::nothrow) uint32_t[kShadersBackgroundTexelCount]);
        if (! pixels)
            return E_OUTOFMEMORY;
        result = copy(pixels.get(), kShadersBackgroundTexelCount);
        if (FAILED(result))
            return result;
        wil::unique_handle file{CreateFileW(pixelsPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (! file)
            return HRESULT_FROM_WIN32(GetLastError());
        constexpr DWORD bytes = kShadersBackgroundTexelCount * sizeof(uint32_t);
        DWORD written         = 0;
        if (! WriteFile(file.get(), pixels.get(), bytes, &written, nullptr))
            return HRESULT_FROM_WIN32(GetLastError());
        if (written != bytes)
            return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
    }
    MatrixRenderTarget target;
    result = CreateMatrixRenderTarget(160, 90, target, hardware ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP);
    if (FAILED(result))
        return result;
    wil::com_ptr_nothrow<IDXGIDevice> dxgiDevice;
    wil::com_ptr_nothrow<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC adapterDescription{};
    result = target.device.query_to(dxgiDevice.put());
    if (SUCCEEDED(result))
        result = dxgiDevice->GetAdapter(adapter.put());
    if (SUCCEEDED(result))
        result = adapter->GetDesc(&adapterDescription);
    if (FAILED(result))
        return result;
    std::wprintf(L"shader_setup_device backend=%ls vendor=%u luid=%08X:%08X description=%ls\n",
                 hardware ? L"hardware-default" : L"warp",
                 adapterDescription.VendorId,
                 static_cast<unsigned>(adapterDescription.AdapterLuid.HighPart),
                 static_cast<unsigned>(adapterDescription.AdapterLuid.LowPart),
                 adapterDescription.Description);
    const RedXeGpuDeviceContext context{sizeof(RedXeGpuDeviceContext), target.device.get(), DXGI_FORMAT_R8G8B8A8_UNORM, target.featureLevel};
    for (uint32_t sample = 0; sample < 32; ++sample)
    {
        ShadersSetupTimings timings{};
        timings.sizeBytes = sizeof(timings);
        result            = measure(&context, &timings);
        if (FAILED(result) || timings.frequency == 0)
            return FAILED(result) ? result : E_UNEXPECTED;
        std::wprintf(L"shader_setup sample=%u backend=%ls frequency=%llu total_ticks=%llu",
                     sample,
                     hardware ? L"hardware" : L"warp",
                     static_cast<unsigned long long>(timings.frequency),
                     static_cast<unsigned long long>(timings.totalTicks));
        for (uint32_t index = 0; index < kShadersSetupPhaseCount; ++index)
            std::wprintf(L" phase%u_ticks=%llu phase%u_calls=%u phase%u_result=%u",
                         index,
                         static_cast<unsigned long long>(timings.phaseTicks[index]),
                         index,
                         timings.phaseCalls[index],
                         index,
                         static_cast<unsigned>(timings.phaseResults[index]));
        std::wprintf(L"\n");
        target.context->ClearState();
    }
    return S_OK;
}

[[nodiscard]] HRESULT ValidateShadersConfigurationRejections(RedXeCreateFn create) noexcept
{
    constexpr std::array rejected{
        std::string_view{R"json({"mode":"loop","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json"},
        std::string_view{R"json({"mode":"single","shader":"nope","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json"},
        std::string_view{R"json({"mode":"single","shader":"Seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json"},
        std::string_view{R"json({"mode":"single","shader":"seascape","intervalSeconds":9,"shuffle":false,"renderScalePercent":50})json"},
        std::string_view{R"json({"mode":"single","shader":"seascape","intervalSeconds":3601,"shuffle":false,"renderScalePercent":50})json"},
        std::string_view{R"json({"mode":"single","shader":"seascape","intervalSeconds":120,"shuffle":1,"renderScalePercent":50})json"},
        std::string_view{R"json({"mode":"single","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":24})json"},
        std::string_view{R"json({"mode":"single","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":101})json"},
        std::string_view{R"json({"mode":"single","shader":"seascape","intervalSeconds":120,"shuffle":false})json"},
        std::string_view{R"json({"mode":"single","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":50,"extra":1})json"},
        std::string_view{R"json({"mode":"single","mode":"single","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json"},
    };
    for (const std::string_view configuration : rejected)
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        const HRESULT result = CreateShadersProvider(create, configuration, provider);
        if (result != HRESULT_FROM_WIN32(ERROR_INVALID_DATA) || provider)
        {
            std::wprintf(L"5H4D3R5 accepted an invalid configuration: %hs\n", std::string(configuration).c_str());
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
    }
    return S_OK;
}

// Every bundled port renders on WARP through the production entry points: single mode, half then full render
// scale, feedback shaders long enough for their simulation to show, and the picture is never one flat color.
[[nodiscard]] HRESULT ValidateShadersRendering(HMODULE module, RedXeCreateFn create) noexcept
{
    MatrixRenderTarget target;
    HRESULT result = CreateMatrixRenderTarget(320, 180, target);
    if (FAILED(result))
    {
        return result;
    }

    std::vector<std::uint8_t> pixels;
    for (uint32_t index = 0; index < Shaders::kShaderCount; ++index)
    {
        const Shaders::ShaderInfo& info = Shaders::kShaders[index];
        for (const uint32_t renderScale : {50U, 100U})
        {
            std::string configuration = R"json({"mode":"single","shader":")json";
            configuration += info.name;
            configuration += R"json(","intervalSeconds":120,"shuffle":false,"renderScalePercent":)json";
            configuration += std::to_string(renderScale);
            configuration += '}';
            wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
            result = CreateShadersProvider(create, configuration, provider);
            if (FAILED(result))
            {
                return result;
            }
            wil::com_ptr_nothrow<IRedXeWidget> widget;
            wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
            ID3D11RenderTargetView* hostTargets[] = {target.renderTarget.get()};
            target.context->OMSetRenderTargets(1, hostTargets, nullptr);
            const D3D11_VIEWPORT hostViewport{0.0f, 0.0f, static_cast<float>(target.width), static_cast<float>(target.height), 0.0f, 1.0f};
            target.context->RSSetViewports(1, &hostViewport);
            result = PrepareShadersWidget(*provider, target, "shaders.contract.render", widget, gpuWidget);
            if (FAILED(result))
            {
                std::wprintf(L"5H4D3R5 %hs did not prepare: 0x%08X\n", info.name, static_cast<unsigned>(result));
                return result;
            }
            wil::com_ptr_nothrow<ID3D11RenderTargetView> restoredTarget;
            target.context->OMGetRenderTargets(1, restoredTarget.put(), nullptr);
            UINT restoredViewportCount = 1;
            D3D11_VIEWPORT restoredViewport{};
            target.context->RSGetViewports(&restoredViewportCount, &restoredViewport);
            if (restoredTarget.get() != target.renderTarget.get() || restoredViewportCount != 1 || restoredViewport.Width != hostViewport.Width ||
                restoredViewport.Height != hostViewport.Height)
            {
                std::wprintf(L"5H4D3R5 %hs did not restore the host target after size notification.\n", info.name);
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
            // Feedback shaders initialize over their first frames and need a run before ink or heat appears; the
            // others are checked after their own start-up fades (Heartfelt fades in over ten seconds).
            const uint32_t frameCount = info.feedbackBuffer ? 150 : 3;
            const ULONGLONG started   = GetTickCount64();
            for (uint32_t frame = 0; frame < frameCount; ++frame)
            {
                result = RenderMatrixFrame(*gpuWidget, target, 12.0f + static_cast<float>(frame) / 60.0f, pixels);
                if (FAILED(result))
                {
                    std::wprintf(L"5H4D3R5 %hs failed to render: 0x%08X\n", info.name, static_cast<unsigned>(result));
                    return result;
                }
                if (frame == 0)
                {
                    restoredTarget.reset();
                    target.context->OMGetRenderTargets(1, restoredTarget.put(), nullptr);
                    if (restoredTarget.get() != target.renderTarget.get())
                    {
                        std::wprintf(L"5H4D3R5 %hs did not restore the host target after rendering.\n", info.name);
                        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
                    }
                }
            }
            if (! HasAtLeastTwoColors(pixels))
            {
                std::wprintf(L"5H4D3R5 %hs at %u%% rendered one flat color.\n", info.name, renderScale);
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
            std::wprintf(L"5H4D3R5 %hs (%hs) at %u%%: %u WARP frames at 320x180 in %llu ms\n",
                         info.name,
                         info.title,
                         renderScale,
                         frameCount,
                         static_cast<unsigned long long>(GetTickCount64() - started));
            ShadersTestDiagnostics diagnostics{};
            result = ReadShadersDiagnostics(module, diagnostics);
            if (FAILED(result) || diagnostics.lastShaderIndex != index || diagnostics.lastShaderFrame != frameCount)
            {
                std::wprintf(L"5H4D3R5 %hs diagnostics disagree (index %u, frame %u).\n", info.name, diagnostics.lastShaderIndex, diagnostics.lastShaderFrame);
                return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
            gpuWidget->OnDeviceLost();
        }
    }

    // A slideshow advances one catalog entry per interval from the configured shader (seascape is entry 3) and
    // wraps at the catalog size, restarting the frame count; shuffle or random modes always pick a catalog entry.
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(
            create, R"json({"mode":"slideshow","shader":"seascape","intervalSeconds":10,"shuffle":false,"renderScalePercent":25})json", provider);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        result = PrepareShadersWidget(*provider, target, "shaders.contract.slideshow", widget, gpuWidget);
        if (FAILED(result))
        {
            return result;
        }
        constexpr uint32_t seascape = Shaders::kDefaultShaderIndex;
        constexpr uint32_t count    = Shaders::kShaderCount;
        constexpr std::array expected{
            std::pair<float, uint32_t>{1.0f, seascape},
            std::pair<float, uint32_t>{9.9f, seascape},
            std::pair<float, uint32_t>{10.1f, (seascape + 1U) % count},
            std::pair<float, uint32_t>{95.0f, (seascape + 9U) % count},
            std::pair<float, uint32_t>{10.0f * static_cast<float>(count) + 1.0f, seascape},
        };
        for (const auto& [elapsed, shaderIndex] : expected)
        {
            result = RenderMatrixFrame(*gpuWidget, target, elapsed, pixels);
            ShadersTestDiagnostics diagnostics{};
            if (SUCCEEDED(result))
            {
                result = ReadShadersDiagnostics(module, diagnostics);
            }
            if (FAILED(result) || diagnostics.lastShaderIndex != shaderIndex || (elapsed != 9.9f && diagnostics.lastShaderFrame != 1))
            {
                std::wprintf(L"5H4D3R5 slideshow at %.1f s showed index %u frame %u.\n", elapsed, diagnostics.lastShaderIndex, diagnostics.lastShaderFrame);
                return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
            const uint32_t firstPass = diagnostics.lastShaderFrame;
            result                   = RenderMatrixFrame(*gpuWidget, target, elapsed, pixels);
            if (FAILED(result) || FAILED(ReadShadersDiagnostics(module, diagnostics)) || diagnostics.lastShaderFrame != firstPass)
            {
                std::wprintf(L"5H4D3R5 advanced the shader frame twice at %.1f s.\n", elapsed);
                return E_FAIL;
            }
        }
        // At the very start and at each change the picture fades from the dashboard background, so the first
        // frame of a cycle is that background.
        result = RenderMatrixFrame(*gpuWidget, target, 10.0f, pixels);
        if (FAILED(result) || HasAtLeastTwoColors(pixels) || pixels.size() < 4 || pixels[0] != 0x01 || pixels[1] != 0x05 || pixels[2] != 0x02)
        {
            std::wprintf(L"5H4D3R5 did not fade through the dashboard background at a change.\n");
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        gpuWidget->OnDeviceLost();
    }

    // A click or tap on a slideshow skips ahead: the Up is consumed, the current entry fades out and the next one
    // fades in from the background; a drag, and a click in single mode, change nothing and stay with the host.
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(
            create, R"json({"mode":"slideshow","shader":"seascape","intervalSeconds":100,"shuffle":false,"renderScalePercent":25})json", provider);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        result = PrepareShadersWidget(*provider, target, "shaders.contract.tap", widget, gpuWidget);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeInteractiveWidget> interactive;
        if (FAILED(widget.query_to(interactive.put())) || ! interactive)
        {
            std::wprintf(L"5H4D3R5 does not expose IRedXeInteractiveWidget.\n");
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        const auto pointer = [&](uint32_t kind, uint32_t phase, float x, float y) noexcept
        {
            RedXePointerEvent event{sizeof(RedXePointerEvent), 1, kind, phase, x, y};
            event.widthPixels  = target.width;
            event.heightPixels = target.height;
            event.dpi          = USER_DEFAULT_SCREEN_DPI;
            return interactive->OnPointer(&event);
        };
        const auto shownIndex = [&](float elapsed, uint32_t& index, uint32_t& frame) noexcept
        {
            ShadersTestDiagnostics diagnostics{};
            HRESULT frameResult = RenderMatrixFrame(*gpuWidget, target, elapsed, pixels);
            if (SUCCEEDED(frameResult))
            {
                frameResult = ReadShadersDiagnostics(module, diagnostics);
            }
            index = diagnostics.lastShaderIndex;
            frame = diagnostics.lastShaderFrame;
            return frameResult;
        };
        constexpr uint32_t seascape = Shaders::kDefaultShaderIndex;
        constexpr uint32_t count    = Shaders::kShaderCount;
        uint32_t index              = 0;
        uint32_t frame              = 0;
        result                      = shownIndex(5.0f, index, frame);
        if (FAILED(result) || index != seascape)
        {
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        // A drag (Down far from Up) is not a tap.
        if (pointer(RedXePointerKindTouch, RedXePointerPhaseDown, 20.0f, 20.0f) != S_FALSE ||
            pointer(RedXePointerKindTouch, RedXePointerPhaseUp, 200.0f, 20.0f) != S_FALSE || FAILED(shownIndex(5.5f, index, frame)) || index != seascape)
        {
            std::wprintf(L"5H4D3R5 treated a drag as a tap.\n");
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        // A mouse click: at 6 s the entry is still seascape but fading out; at 7 s the next one has begun.
        if (pointer(RedXePointerKindMouse, RedXePointerPhaseDown, 40.0f, 30.0f) != S_FALSE ||
            pointer(RedXePointerKindMouse, RedXePointerPhaseUp, 44.0f, 33.0f) != S_OK || FAILED(shownIndex(6.0f, index, frame)) || index != seascape ||
            HasAtLeastTwoColors(pixels) == false || FAILED(shownIndex(7.0f, index, frame)) || index != (seascape + 1U) % count || frame != 1)
        {
            std::wprintf(L"5H4D3R5 did not advance on a click (index %u, frame %u).\n", index, frame);
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        // Taps wrap around the catalog: count - 1 more of them come back to seascape.
        float elapsed = 7.0f;
        for (uint32_t tap = 1; tap < count; ++tap)
        {
            if (pointer(RedXePointerKindTouch, RedXePointerPhaseDown, 100.0f, 50.0f) != S_FALSE ||
                pointer(RedXePointerKindTouch, RedXePointerPhaseUp, 100.0f, 50.0f) != S_OK)
            {
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
            elapsed += 1.0f;
            if (FAILED(shownIndex(elapsed, index, frame)) || index != (seascape + 1U + tap) % count)
            {
                std::wprintf(L"5H4D3R5 tap %u showed index %u.\n", tap, index);
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
        }
        if (index != seascape)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        gpuWidget->OnDeviceLost();

        // Single mode: the click is not consumed and nothing changes.
        wil::com_ptr_nothrow<IRedXeWidgetProvider> singleProvider;
        result = CreateShadersProvider(
            create, R"json({"mode":"single","shader":"octagrams","intervalSeconds":100,"shuffle":false,"renderScalePercent":25})json", singleProvider);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidget> singleWidget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> singleGpu;
        result = PrepareShadersWidget(*singleProvider, target, "shaders.contract.single", singleWidget, singleGpu);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeInteractiveWidget> singleInteractive;
        if (FAILED(singleWidget.query_to(singleInteractive.put())) || ! singleInteractive)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        interactive        = singleInteractive;
        gpuWidget          = singleGpu;
        uint32_t octagrams = 0;
        if (! Shaders::TryFindShader("octagrams", octagrams) || FAILED(shownIndex(3.0f, index, frame)) || index != octagrams ||
            pointer(RedXePointerKindMouse, RedXePointerPhaseDown, 10.0f, 10.0f) != S_FALSE ||
            pointer(RedXePointerKindMouse, RedXePointerPhaseUp, 10.0f, 10.0f) != S_FALSE || FAILED(shownIndex(4.0f, index, frame)) || index != octagrams ||
            frame != 2)
        {
            std::wprintf(L"5H4D3R5 single mode reacted to a click (index %u, frame %u).\n", index, frame);
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        singleGpu->OnDeviceLost();
    }
    for (const std::string_view configuration :
         {std::string_view{R"json({"mode":"slideshow","shader":"seascape","intervalSeconds":10,"shuffle":true,"renderScalePercent":25})json"},
          std::string_view{R"json({"mode":"random","shader":"seascape","intervalSeconds":10,"shuffle":false,"renderScalePercent":25})json"}})
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(create, configuration, provider);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        result = PrepareShadersWidget(*provider, target, "shaders.contract.pick", widget, gpuWidget);
        if (FAILED(result))
        {
            return result;
        }
        result = RenderMatrixFrame(*gpuWidget, target, 1.0f, pixels);
        ShadersTestDiagnostics diagnostics{};
        if (SUCCEEDED(result))
        {
            result = ReadShadersDiagnostics(module, diagnostics);
        }
        if (FAILED(result) || diagnostics.lastShaderIndex >= Shaders::kShaderCount)
        {
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        gpuWidget->OnDeviceLost();
    }

    // Steady-state Render allocates nothing (Debug CRT hook), device loss and recreation rebuild everything, and two
    // widgets of one provider share its immutable device resources.
    {
        MatrixRenderTarget smallTarget;
        result = CreateMatrixRenderTarget(160, 90, smallTarget);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(
            create, R"json({"mode":"single","shader":"neon-pulse","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json", provider);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        result = PrepareShadersWidget(*provider, smallTarget, "shaders.contract.steady", widget, gpuWidget);
        if (FAILED(result))
        {
            return result;
        }
        wil::com_ptr_nothrow<IRedXeWidget> sibling;
        wil::com_ptr_nothrow<IRedXeGpuWidget> siblingGpu;
        result = PrepareShadersWidget(*provider, smallTarget, "shaders.contract.sibling", sibling, siblingGpu);
        if (FAILED(result))
        {
            return result;
        }
        ShadersTestDiagnostics diagnostics{};
        result = ReadShadersDiagnostics(module, diagnostics);
        if (FAILED(result) || diagnostics.liveSharedResourceSetCount != 1 || diagnostics.liveWidgetCount != 2)
        {
            std::wprintf(L"5H4D3R5 siblings did not share one device-resource set (%u sets, %u widgets).\n",
                         diagnostics.liveSharedResourceSetCount,
                         diagnostics.liveWidgetCount);
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        result = ValidateAllocationFreeMatrixRender(*gpuWidget, smallTarget);
        if (FAILED(result))
        {
            return result;
        }
        gpuWidget->OnDeviceLost();
        gpuWidget->OnDeviceLost();
        result = RenderMatrixFrame(*siblingGpu, smallTarget, 3.0f, pixels);
        if (FAILED(result) || ! HasAtLeastTwoColors(pixels))
            return FAILED(result) ? result : E_FAIL;
        siblingGpu->OnDeviceLost();
        result = ReadShadersDiagnostics(module, diagnostics);
        if (FAILED(result) || diagnostics.liveSharedResourceSetCount != 0)
        {
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        const RedXeGpuDeviceContext deviceContext{
            sizeof(RedXeGpuDeviceContext),
            smallTarget.device.get(),
            DXGI_FORMAT_R8G8B8A8_UNORM,
            smallTarget.featureLevel,
        };
        result = gpuWidget->OnDeviceCreated(&deviceContext);
        if (SUCCEEDED(result))
        {
            result = RenderMatrixFrame(*gpuWidget, smallTarget, 3.0f, pixels);
        }
        if (FAILED(result) || ! HasAtLeastTwoColors(pixels))
        {
            std::wprintf(L"5H4D3R5 did not render after device recreation.\n");
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        gpuWidget->OnDeviceLost();
    }
    return S_OK;
}

// Lookup tables are drawn once per device by OnDeviceCreated, only for a configuration that can show their entry, and
// never by a size notification. A failed first size notification (an offscreen texture in a format that cannot back
// it) therefore cannot leave Sky Atmosphere on a black sky: its next frame matches a widget whose notification
// succeeded.
[[nodiscard]] HRESULT ValidateShadersLookupTables(HMODULE module, RedXeCreateFn create) noexcept
{
    MatrixRenderTarget target;
    HRESULT result = CreateMatrixRenderTarget(160, 90, target);
    if (FAILED(result))
    {
        return result;
    }
    uint32_t sky = 0;
    if (! Shaders::TryFindShader("sky-atmosphere", sky))
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    const RedXeGpuDeviceContext deviceContext{
        sizeof(RedXeGpuDeviceContext),
        target.device.get(),
        DXGI_FORMAT_R8G8B8A8_UNORM,
        target.featureLevel,
    };
    const auto notifySize = [](IRedXeGpuWidget& gpuWidget, uint32_t width, uint32_t height) noexcept
    {
        const RedXeGpuTargetSizeContext size{sizeof(RedXeGpuTargetSizeContext), width, height, USER_DEFAULT_SCREEN_DPI};
        return gpuWidget.OnTargetSizeChanged(&size);
    };
    ShadersTestDiagnostics initial{};
    result                 = ReadShadersDiagnostics(module, initial);
    uint32_t bakes         = initial.lookupTableBakeCount;
    const auto expectBakes = [&](uint32_t added, const wchar_t* step) noexcept
    {
        ShadersTestDiagnostics diagnostics{};
        const HRESULT read = ReadShadersDiagnostics(module, diagnostics);
        if (FAILED(read) || diagnostics.lookupTableBakeCount != bakes + added)
        {
            std::wprintf(L"5H4D3R5 drew lookup tables %u times instead of %u %ls.\n", diagnostics.lookupTableBakeCount - bakes, added, step);
            return FAILED(read) ? read : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        bakes = diagnostics.lookupTableBakeCount;
        return S_OK;
    };
    std::vector<std::uint8_t> pixels;

    // A configuration that can never show Sky Atmosphere draws no table, whatever its size notifications.
    if (SUCCEEDED(result))
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(
            create, R"json({"mode":"single","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json", provider);
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        if (SUCCEEDED(result))
        {
            result = PrepareShadersWidget(*provider, target, "shaders.contract.no-tables", widget, gpuWidget);
        }
        if (SUCCEEDED(result))
        {
            result = notifySize(*gpuWidget, 320, 180);
        }
        if (SUCCEEDED(result))
        {
            result = expectBakes(0, L"for single seascape");
        }
        if (gpuWidget)
        {
            gpuWidget->OnDeviceLost();
        }
    }

    // A slideshow draws them once at device creation; a sibling and later size notifications reuse them, and device
    // recreation draws them again.
    if (SUCCEEDED(result))
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(create, kDefaultShadersConfiguration, provider);
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        wil::com_ptr_nothrow<IRedXeWidget> sibling;
        wil::com_ptr_nothrow<IRedXeGpuWidget> siblingGpu;
        if (SUCCEEDED(result))
        {
            result = PrepareShadersWidget(*provider, target, "shaders.contract.tables", widget, gpuWidget);
        }
        if (SUCCEEDED(result))
        {
            result = expectBakes(1, L"for a slideshow");
        }
        if (SUCCEEDED(result))
        {
            result = PrepareShadersWidget(*provider, target, "shaders.contract.tables-sibling", sibling, siblingGpu);
        }
        if (SUCCEEDED(result))
        {
            result = notifySize(*gpuWidget, 320, 180);
        }
        if (SUCCEEDED(result))
        {
            result = notifySize(*siblingGpu, 640, 360);
        }
        if (SUCCEEDED(result))
        {
            result = expectBakes(0, L"for a sibling and size notifications");
        }
        if (siblingGpu)
        {
            siblingGpu->OnDeviceLost();
        }
        if (gpuWidget)
        {
            gpuWidget->OnDeviceLost();
            if (SUCCEEDED(result))
            {
                result = gpuWidget->OnDeviceCreated(&deviceContext);
            }
            if (SUCCEEDED(result))
            {
                result = expectBakes(1, L"after device recreation");
            }
            gpuWidget->OnDeviceLost();
        }
    }

    // Random draws them only when its pick is Sky Atmosphere.
    if (SUCCEEDED(result))
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(
            create, R"json({"mode":"random","shader":"seascape","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json", provider);
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        if (SUCCEEDED(result))
        {
            result = PrepareShadersWidget(*provider, target, "shaders.contract.random-tables", widget, gpuWidget);
        }
        ShadersTestDiagnostics diagnostics{};
        if (SUCCEEDED(result))
        {
            result = RenderMatrixFrame(*gpuWidget, target, 1.0f, pixels);
        }
        if (SUCCEEDED(result))
        {
            result = ReadShadersDiagnostics(module, diagnostics);
        }
        if (SUCCEEDED(result))
        {
            result = expectBakes(diagnostics.lastShaderIndex == sky ? 1U : 0U, L"for a random pick");
        }
        if (gpuWidget)
        {
            gpuWidget->OnDeviceLost();
        }
    }

    // Sky Atmosphere after a failed first size notification renders exactly what a successfully sized widget does.
    std::vector<std::uint8_t> reference;
    if (SUCCEEDED(result))
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(
            create, R"json({"mode":"single","shader":"sky-atmosphere","intervalSeconds":120,"shuffle":false,"renderScalePercent":100})json", provider);
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        if (SUCCEEDED(result))
        {
            result = PrepareShadersWidget(*provider, target, "shaders.contract.sky-reference", widget, gpuWidget);
        }
        if (SUCCEEDED(result))
        {
            result = RenderMatrixFrame(*gpuWidget, target, 30.0f, reference);
        }
        if (SUCCEEDED(result))
        {
            result = expectBakes(1, L"for single sky-atmosphere");
        }
        if (gpuWidget)
        {
            gpuWidget->OnDeviceLost();
        }
    }
    if (SUCCEEDED(result))
    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(
            create, R"json({"mode":"single","shader":"sky-atmosphere","intervalSeconds":120,"shuffle":false,"renderScalePercent":50})json", provider);
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
        if (SUCCEEDED(result))
        {
            result = provider->CreateWidget(Shaders::kWidgetTypeId, "shaders.contract.sky-failed-size", widget.put());
        }
        if (SUCCEEDED(result))
        {
            result = widget.query_to(gpuWidget.put());
        }
        // A block-compressed host format cannot back the half-scale offscreen texture, so every size notification of
        // this widget fails, the first one included, and it draws straight into the host target like the reference.
        const RedXeGpuDeviceContext compressedContext{
            sizeof(RedXeGpuDeviceContext),
            target.device.get(),
            DXGI_FORMAT_BC1_UNORM,
            target.featureLevel,
        };
        if (SUCCEEDED(result))
        {
            result = gpuWidget->OnDeviceCreated(&compressedContext);
        }
        if (SUCCEEDED(result))
        {
            result = expectBakes(1, L"at sky-atmosphere device creation");
        }
        if (SUCCEEDED(result) && SUCCEEDED(notifySize(*gpuWidget, target.width, target.height)))
        {
            std::wprintf(L"5H4D3R5 built an offscreen texture in a block-compressed format.\n");
            result = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        if (SUCCEEDED(result))
        {
            result = RenderMatrixFrame(*gpuWidget, target, 30.0f, pixels);
        }
        if (SUCCEEDED(result) && pixels != reference)
        {
            std::wprintf(L"5H4D3R5 Sky Atmosphere lost its lookup tables to a failed size notification.\n");
            result = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        if (SUCCEEDED(result))
        {
            result = expectBakes(0, L"for failed sky-atmosphere size notifications");
        }
        if (gpuWidget)
        {
            gpuWidget->OnDeviceLost();
        }
    }
    return result;
}

[[nodiscard]] HRESULT RunShadersContractTests() noexcept
{
    const bool compilerWasLoaded    = GetModuleHandleW(L"d3dcompiler_47.dll") != nullptr;
    const bool directWriteWasLoaded = GetModuleHandleW(L"dwrite.dll") != nullptr;
    const bool wicWasLoaded         = GetModuleHandleW(L"windowscodecs.dll") != nullptr;

    std::array<wchar_t, 1024> path{};
    HRESULT result = BuildPluginPath(L"5H4D3R5.dll", path);
    if (FAILED(result))
    {
        return result;
    }
    wil::unique_hmodule module{LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! module)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if ((! compilerWasLoaded && GetModuleHandleW(L"d3dcompiler_47.dll")) || (! directWriteWasLoaded && GetModuleHandleW(L"dwrite.dll")) ||
        (! wicWasLoaded && GetModuleHandleW(L"windowscodecs.dll")))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    const RedXeCreateFn create              = ResolveFunction<RedXeCreateFn>(module.get(), kRedXeCreateExport);
    const RedXeEnumeratePluginsFn enumerate = ResolveFunction<RedXeEnumeratePluginsFn>(module.get(), kRedXeEnumeratePluginsExport);
    if (! create || ! enumerate)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }
    result = ValidateSettingsContract(module.get(), Shaders::kPluginId, false);
    if (FAILED(result))
    {
        return result;
    }

    const RedXePluginMetadata* metadata = nullptr;
    uint32_t metadataCount              = 0;
    result                              = enumerate(&metadata, &metadataCount);
    if (FAILED(result) || ! metadata || metadataCount != 1 || ! RedXeAsciiEqualsIgnoreCase(metadata[0].id, Shaders::kPluginId))
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    {
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        result = CreateShadersProvider(create, kDefaultShadersConfiguration, provider);
        if (FAILED(result))
        {
            return result;
        }
        const RedXeWidgetTypeDescriptor* widgetTypes = nullptr;
        uint32_t widgetTypeCount                     = 0;
        result                                       = provider->GetWidgetTypes(&widgetTypes, &widgetTypeCount);
        if (FAILED(result) || ! widgetTypes || widgetTypeCount != 1 || widgetTypes[0].sizeBytes != sizeof(RedXeWidgetTypeDescriptor) ||
            ! RedXeAsciiEqualsIgnoreCase(widgetTypes[0].typeId, Shaders::kWidgetTypeId) || (widgetTypes[0].flags & RedXeWidgetFlagContinuousAnimation) == 0)
        {
            return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
    }

    ShadersTestDiagnostics diagnostics{};
    const auto getDiagnostics = ResolveFunction<ShadersGetTestDiagnosticsFn>(module.get(), kShadersGetTestDiagnosticsExport);
    ShadersTestDiagnostics shortRecord{sizeof(uint32_t), 0, 0, 0, 0, 0, 0};
    if (! getDiagnostics || getDiagnostics(nullptr) != E_POINTER || getDiagnostics(&shortRecord) != E_INVALIDARG)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    result = ValidateShadersConfigurationRejections(create);
    if (FAILED(result))
    {
        return result;
    }
    result = ValidateShadersSetupAttribution(module.get());
    if (FAILED(result))
        return result;
    result = ValidateShadersRendering(module.get(), create);
    if (FAILED(result))
    {
        return result;
    }
    result = ValidateShadersLookupTables(module.get(), create);
    if (FAILED(result))
    {
        return result;
    }
    result = ReadShadersDiagnostics(module.get(), diagnostics);
    if (FAILED(result) || diagnostics.liveProviderCount != 0 || diagnostics.liveWidgetCount != 0 || diagnostics.liveSharedResourceSetCount != 0)
    {
        std::wprintf(L"5H4D3R5 leaked objects after the contract tests (%u providers, %u widgets, %u sets).\n",
                     diagnostics.liveProviderCount,
                     diagnostics.liveWidgetCount,
                     diagnostics.liveSharedResourceSetCount);
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    // The host keeps modules mapped for the process lifetime; mirror that here.
    (void)module.release();
    return S_OK;
}

[[nodiscard]] HRESULT SubmitBenchmarkFrame(IRedXeGpuWidget* widget, MatrixRenderTarget& target, float elapsedSeconds) noexcept
{
    ID3D11RenderTargetView* renderTargets[] = {target.renderTarget.get()};
    target.context->OMSetRenderTargets(1, renderTargets, nullptr);
    constexpr std::array clearColor{0.025f, 0.035f, 0.075f, 1.0f};
    target.context->ClearRenderTargetView(target.renderTarget.get(), clearColor.data());
    const D3D11_VIEWPORT viewport{
        0.0f,
        0.0f,
        static_cast<float>(target.width),
        static_cast<float>(target.height),
        0.0f,
        1.0f,
    };
    target.context->RSSetViewports(1, &viewport);
    if (! widget)
    {
        return S_OK;
    }
    const RedXeWidgetFrameContext frame{
        sizeof(RedXeWidgetFrameContext),
        target.width,
        target.height,
        USER_DEFAULT_SCREEN_DPI,
        elapsedSeconds,
        1.0f / 60.0f,
    };
    const RedXeGpuFrameContext gpuFrame{
        sizeof(RedXeGpuFrameContext),
        &frame,
        target.context.get(),
        viewport,
    };
    return widget->Render(&gpuFrame);
}

[[nodiscard]] HRESULT WaitForBenchmarkGpu(MatrixRenderTarget& target) noexcept
{
    if (! target.completionQuery)
    {
        return E_UNEXPECTED;
    }
    target.context->End(target.completionQuery.get());
    target.context->Flush();
    const ULONGLONG deadline = GetTickCount64() + 30'000;
    HRESULT result           = S_FALSE;
    while ((result = target.context->GetData(target.completionQuery.get(), nullptr, 0, 0)) == S_FALSE)
    {
        if (GetTickCount64() >= deadline)
        {
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        SwitchToThread();
    }
    return result;
}

[[nodiscard]] HRESULT MeasureCpuSubmission(IRedXeGpuWidget* widget, MatrixRenderTarget& target, uint32_t frameCount, double& microsecondsPerFrame) noexcept
{
    LARGE_INTEGER frequency{};
    LARGE_INTEGER start{};
    LARGE_INTEGER end{};
    if (! QueryPerformanceFrequency(&frequency) || ! QueryPerformanceCounter(&start))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    for (uint32_t frame = 0; frame < frameCount; ++frame)
    {
        const HRESULT result = SubmitBenchmarkFrame(widget, target, static_cast<float>(frame) / 60.0f);
        if (FAILED(result))
        {
            return result;
        }
    }
    if (! QueryPerformanceCounter(&end))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    microsecondsPerFrame =
        static_cast<double>(end.QuadPart - start.QuadPart) * 1'000'000.0 / static_cast<double>(frequency.QuadPart) / static_cast<double>(frameCount);
    const HRESULT waitResult = WaitForBenchmarkGpu(target);
    if (SUCCEEDED(waitResult))
    {
        Sleep(100);
    }
    return waitResult;
}

[[nodiscard]] HRESULT MeasureGpuTime(IRedXeGpuWidget* widget, MatrixRenderTarget& target, uint32_t frameCount, double& millisecondsPerFrame) noexcept
{
    D3D11_QUERY_DESC description{};
    description.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    wil::com_ptr_nothrow<ID3D11Query> disjoint;
    HRESULT result = target.device->CreateQuery(&description, disjoint.put());
    if (FAILED(result))
    {
        return result;
    }
    description.Query = D3D11_QUERY_TIMESTAMP;
    wil::com_ptr_nothrow<ID3D11Query> start;
    wil::com_ptr_nothrow<ID3D11Query> end;
    result = target.device->CreateQuery(&description, start.put());
    if (SUCCEEDED(result))
    {
        result = target.device->CreateQuery(&description, end.put());
    }
    if (FAILED(result))
    {
        return result;
    }

    target.context->Begin(disjoint.get());
    target.context->End(start.get());
    for (uint32_t frame = 0; frame < frameCount; ++frame)
    {
        result = SubmitBenchmarkFrame(widget, target, static_cast<float>(frame) / 60.0f);
        if (FAILED(result))
        {
            return result;
        }
    }
    target.context->End(end.get());
    target.context->End(disjoint.get());
    target.context->Flush();

    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing{};
    const ULONGLONG deadline = GetTickCount64() + 30'000;
    while ((result = target.context->GetData(disjoint.get(), &timing, sizeof(timing), 0)) == S_FALSE)
    {
        if (GetTickCount64() >= deadline)
        {
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        SwitchToThread();
    }
    if (FAILED(result) || timing.Disjoint || timing.Frequency == 0)
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    uint64_t startTicks = 0;
    uint64_t endTicks   = 0;
    result              = target.context->GetData(start.get(), &startTicks, sizeof(startTicks), 0);
    if (SUCCEEDED(result))
    {
        result = target.context->GetData(end.get(), &endTicks, sizeof(endTicks), 0);
    }
    if (FAILED(result) || endTicks < startTicks)
    {
        return FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    millisecondsPerFrame = static_cast<double>(endTicks - startTicks) * 1'000.0 / static_cast<double>(timing.Frequency) / static_cast<double>(frameCount);
    return S_OK;
}

struct ProcessMemorySnapshot final
{
    uint64_t privateBytes    = 0;
    uint64_t workingSetBytes = 0;
};

[[nodiscard]] HRESULT QueryProcessMemorySnapshot(ProcessMemorySnapshot& snapshot) noexcept
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (! GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    snapshot.privateBytes    = counters.PrivateUsage;
    snapshot.workingSetBytes = counters.WorkingSetSize;
    return S_OK;
}

struct HeapSnapshot final
{
    uint64_t busyBlocks = 0;
    uint64_t busyBytes  = 0;
};

[[nodiscard]] HRESULT QueryHeapSnapshot(HeapSnapshot& snapshot) noexcept
{
    try
    {
        const DWORD heapCount = GetProcessHeaps(0, nullptr);
        if (heapCount == 0)
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        std::vector<HANDLE> heaps(heapCount);
        const DWORD actualCount = GetProcessHeaps(heapCount, heaps.data());
        if (actualCount == 0 || actualCount > heapCount)
        {
            return HRESULT_FROM_WIN32(GetLastError());
        }

        HeapSnapshot measured{};
        for (DWORD heapIndex = 0; heapIndex < actualCount; ++heapIndex)
        {
            if (! HeapLock(heaps[heapIndex]))
            {
                return HRESULT_FROM_WIN32(GetLastError());
            }
            PROCESS_HEAP_ENTRY entry{};
            SetLastError(ERROR_SUCCESS);
            while (HeapWalk(heaps[heapIndex], &entry))
            {
                if ((entry.wFlags & PROCESS_HEAP_ENTRY_BUSY) != 0)
                {
                    ++measured.busyBlocks;
                    measured.busyBytes += entry.cbData;
                }
            }
            const DWORD walkError = GetLastError();
            if (! HeapUnlock(heaps[heapIndex]))
            {
                return HRESULT_FROM_WIN32(GetLastError());
            }
            if (walkError != ERROR_NO_MORE_ITEMS)
            {
                return HRESULT_FROM_WIN32(walkError);
            }
        }
        snapshot = measured;
        return S_OK;
    }
    catch (const std::bad_alloc&)
    {
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

[[nodiscard]] HRESULT RunMatrixRainBenchmark(bool soak, bool disabledSoak) noexcept
{
    constexpr uint32_t width             = 2560;
    constexpr uint32_t height            = 720;
    constexpr uint32_t measurementFrames = 600;
    constexpr uint32_t gpuFrames         = 120;

    MatrixRenderTarget target;
    bool hardware  = true;
    HRESULT result = CreateMatrixRenderTarget(width, height, target, D3D_DRIVER_TYPE_HARDWARE);
    if (FAILED(result))
    {
        hardware = false;
        result   = CreateMatrixRenderTarget(width, height, target, D3D_DRIVER_TYPE_WARP);
    }
    if (FAILED(result))
    {
        return result;
    }

    for (uint32_t frame = 0; frame < measurementFrames; ++frame)
    {
        result = SubmitBenchmarkFrame(nullptr, target, static_cast<float>(frame) / 60.0f);
        if (FAILED(result))
        {
            return result;
        }
    }
    result = WaitForBenchmarkGpu(target);
    if (FAILED(result))
    {
        return result;
    }

    ProcessMemorySnapshot disabledMemory{};
    HeapSnapshot baselineHeapBefore{};
    HeapSnapshot baselineHeapAfter{};
    double baselineCpuMicroseconds = 0.0;
    double baselineGpuMilliseconds = 0.0;
    result                         = QueryProcessMemorySnapshot(disabledMemory);
    if (SUCCEEDED(result))
    {
        result = QueryHeapSnapshot(baselineHeapBefore);
    }
    if (SUCCEEDED(result))
    {
        result = MeasureCpuSubmission(nullptr, target, measurementFrames, baselineCpuMicroseconds);
    }
    if (SUCCEEDED(result))
    {
        result = QueryHeapSnapshot(baselineHeapAfter);
    }
    if (SUCCEEDED(result))
    {
        result = MeasureGpuTime(nullptr, target, gpuFrames, baselineGpuMilliseconds);
    }
    if (FAILED(result))
    {
        return result;
    }

    std::array<wchar_t, 1024> path{};
    result = BuildPluginPath(L"MatrixRain.dll", path);
    if (FAILED(result))
    {
        return result;
    }
    wil::unique_hmodule module{LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! module)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    const RedXeCreateFn create = ResolveFunction<RedXeCreateFn>(module.get(), kRedXeCreateExport);
    wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
    result = CreateMatrixProvider(create, kDefaultMatrixConfiguration, provider);
    if (FAILED(result))
    {
        return result;
    }
    wil::com_ptr_nothrow<IRedXeWidget> widget;
    wil::com_ptr_nothrow<IRedXeGpuWidget> gpuWidget;
    result = CreateMatrixWidget(*provider, widget, gpuWidget);
    if (FAILED(result))
    {
        return result;
    }
    const RedXeGpuDeviceContext deviceContext{
        sizeof(RedXeGpuDeviceContext),
        target.device.get(),
        DXGI_FORMAT_R8G8B8A8_UNORM,
        target.featureLevel,
    };
    result = gpuWidget->OnDeviceCreated(&deviceContext);
    if (FAILED(result))
    {
        return result;
    }

    for (uint32_t frame = 0; frame < measurementFrames; ++frame)
    {
        result = SubmitBenchmarkFrame(gpuWidget.get(), target, static_cast<float>(frame) / 60.0f);
        if (FAILED(result))
        {
            return result;
        }
    }
    result = WaitForBenchmarkGpu(target);
    if (FAILED(result))
    {
        return result;
    }
    Sleep(100);

    ProcessMemorySnapshot enabledMemory{};
    ProcessMemorySnapshot steadyMemory{};
    HeapSnapshot heapBefore{};
    HeapSnapshot heapAfter{};
    double pluginCpuMicroseconds = 0.0;
    double pluginGpuMilliseconds = 0.0;
    result                       = QueryProcessMemorySnapshot(enabledMemory);
    if (SUCCEEDED(result))
    {
        result = MeasureGpuTime(gpuWidget.get(), target, gpuFrames, pluginGpuMilliseconds);
    }
    if (SUCCEEDED(result))
    {
        result = QueryHeapSnapshot(heapBefore);
    }
    if (SUCCEEDED(result))
    {
        result = MeasureCpuSubmission(gpuWidget.get(), target, measurementFrames, pluginCpuMicroseconds);
    }
    if (SUCCEEDED(result))
    {
        result = QueryHeapSnapshot(heapAfter);
    }
    if (SUCCEEDED(result))
    {
        result = QueryProcessMemorySnapshot(steadyMemory);
    }
    if (FAILED(result))
    {
        return result;
    }

    HeapSnapshot soakBefore{};
    HeapSnapshot soakPreFence{};
    HeapSnapshot soakAfter{};
    ProcessMemorySnapshot soakMemoryBefore{};
    ProcessMemorySnapshot soakMemoryPreFence{};
    ProcessMemorySnapshot soakMemoryAfter{};
    uint64_t soakFrames = 0;
    if (soak)
    {
        result = QueryHeapSnapshot(soakBefore);
        if (SUCCEEDED(result))
        {
            result = QueryProcessMemorySnapshot(soakMemoryBefore);
        }
        const ULONGLONG endTime = GetTickCount64() + 300'000;
        while (SUCCEEDED(result) && GetTickCount64() < endTime)
        {
            result = SubmitBenchmarkFrame(disabledSoak ? nullptr : gpuWidget.get(), target, static_cast<float>(soakFrames) / 60.0f);
            ++soakFrames;
            Sleep(16);
        }
        if (SUCCEEDED(result))
        {
            result = QueryHeapSnapshot(soakPreFence);
        }
        if (SUCCEEDED(result))
        {
            result = QueryProcessMemorySnapshot(soakMemoryPreFence);
        }
        if (SUCCEEDED(result))
        {
            result = WaitForBenchmarkGpu(target);
        }
        if (SUCCEEDED(result))
        {
            result = QueryHeapSnapshot(soakAfter);
        }
        if (SUCCEEDED(result))
        {
            result = QueryProcessMemorySnapshot(soakMemoryAfter);
        }
        if (FAILED(result))
        {
            return result;
        }
    }

    gpuWidget->OnDeviceLost();
    std::wprintf(L"MatrixRain benchmark (%ls, 2560x720, Release defaults)\n", hardware ? L"hardware" : L"WARP");
    std::wprintf(L"cpu_us_per_frame baseline=%.3f enabled=%.3f delta=%.3f\n",
                 baselineCpuMicroseconds,
                 pluginCpuMicroseconds,
                 pluginCpuMicroseconds - baselineCpuMicroseconds);
    std::wprintf(L"gpu_ms_per_frame baseline=%.4f enabled=%.4f delta=%.4f\n",
                 baselineGpuMilliseconds,
                 pluginGpuMilliseconds,
                 pluginGpuMilliseconds - baselineGpuMilliseconds);
    std::wprintf(L"memory_bytes disabled_private=%llu enabled_private=%llu steady_private=%llu\n",
                 static_cast<unsigned long long>(disabledMemory.privateBytes),
                 static_cast<unsigned long long>(enabledMemory.privateBytes),
                 static_cast<unsigned long long>(steadyMemory.privateBytes));
    std::wprintf(L"working_set_bytes disabled=%llu enabled=%llu steady=%llu\n",
                 static_cast<unsigned long long>(disabledMemory.workingSetBytes),
                 static_cast<unsigned long long>(enabledMemory.workingSetBytes),
                 static_cast<unsigned long long>(steadyMemory.workingSetBytes));
    std::wprintf(L"baseline_heap busy_blocks_before=%llu after=%llu delta=%lld busy_bytes_before=%llu after=%llu "
                 L"delta=%lld\n",
                 static_cast<unsigned long long>(baselineHeapBefore.busyBlocks),
                 static_cast<unsigned long long>(baselineHeapAfter.busyBlocks),
                 static_cast<long long>(baselineHeapAfter.busyBlocks) - static_cast<long long>(baselineHeapBefore.busyBlocks),
                 static_cast<unsigned long long>(baselineHeapBefore.busyBytes),
                 static_cast<unsigned long long>(baselineHeapAfter.busyBytes),
                 static_cast<long long>(baselineHeapAfter.busyBytes) - static_cast<long long>(baselineHeapBefore.busyBytes));
    std::wprintf(L"steady_heap busy_blocks_before=%llu after=%llu delta=%lld busy_bytes_before=%llu after=%llu "
                 L"delta=%lld\n",
                 static_cast<unsigned long long>(heapBefore.busyBlocks),
                 static_cast<unsigned long long>(heapAfter.busyBlocks),
                 static_cast<long long>(heapAfter.busyBlocks) - static_cast<long long>(heapBefore.busyBlocks),
                 static_cast<unsigned long long>(heapBefore.busyBytes),
                 static_cast<unsigned long long>(heapAfter.busyBytes),
                 static_cast<long long>(heapAfter.busyBytes) - static_cast<long long>(heapBefore.busyBytes));
    if (soak)
    {
        std::wprintf(L"soak_5m mode=%ls frames=%llu heap_blocks_delta=%lld heap_bytes_delta=%lld "
                     L"private_bytes_delta=%lld working_set_delta=%lld\n",
                     disabledSoak ? L"disabled" : L"enabled",
                     static_cast<unsigned long long>(soakFrames),
                     static_cast<long long>(soakAfter.busyBlocks) - static_cast<long long>(soakBefore.busyBlocks),
                     static_cast<long long>(soakAfter.busyBytes) - static_cast<long long>(soakBefore.busyBytes),
                     static_cast<long long>(soakMemoryAfter.privateBytes) - static_cast<long long>(soakMemoryBefore.privateBytes),
                     static_cast<long long>(soakMemoryAfter.workingSetBytes) - static_cast<long long>(soakMemoryBefore.workingSetBytes));
        std::wprintf(L"soak_5m_pre_fence heap_blocks_delta=%lld heap_bytes_delta=%lld private_bytes_delta=%lld "
                     L"working_set_delta=%lld\n",
                     static_cast<long long>(soakPreFence.busyBlocks) - static_cast<long long>(soakBefore.busyBlocks),
                     static_cast<long long>(soakPreFence.busyBytes) - static_cast<long long>(soakBefore.busyBytes),
                     static_cast<long long>(soakMemoryPreFence.privateBytes) - static_cast<long long>(soakMemoryBefore.privateBytes),
                     static_cast<long long>(soakMemoryPreFence.workingSetBytes) - static_cast<long long>(soakMemoryBefore.workingSetBytes));
    }
    return S_OK;
}

[[nodiscard]] HRESULT RunProcessViewerContractTests() noexcept
{
    std::array<wchar_t, 1024> path{};
    HRESULT result = BuildPluginPath(L"ProcessViewer.dll", path);
    if (FAILED(result))
    {
        return result;
    }

    wil::unique_hmodule module{LoadLibraryExW(path.data(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (! module)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (GetModuleHandleW(L"d3dcompiler_47.dll"))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    const RedXeCreateFn create              = ResolveFunction<RedXeCreateFn>(module.get(), kRedXeCreateExport);
    const RedXeEnumeratePluginsFn enumerate = ResolveFunction<RedXeEnumeratePluginsFn>(module.get(), kRedXeEnumeratePluginsExport);
    if (! create || ! enumerate)
    {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    const RedXePluginMetadata* metadata = nullptr;
    uint32_t metadataCount              = 0;
    result                              = enumerate(&metadata, &metadataCount);
    if (FAILED(result) || ! metadata || metadataCount != 15)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    constexpr std::array expectedIds{
        "builtin.process-viewer",
        "builtin.system-pulse",
        "builtin.cpu-meter",
        "builtin.memory-meter",
        "builtin.network-meter",
        "builtin.storage-meter",
        "builtin.gpu-meter",
        "builtin.gpu-processes",
        "builtin.power-meter",
        "builtin.thermal-meter",
        "builtin.process-monitor",
        "builtin.cpu-graph",
        "builtin.memory-graph",
        "builtin.cpu-power-graph",
        "builtin.network-graph",
    };
    for (uint32_t index = 0; index < metadataCount; ++index)
    {
        if (metadata[index].sizeBytes != sizeof(RedXePluginMetadata) || ! metadata[index].id || std::strcmp(metadata[index].id, expectedIds[index]) != 0 ||
            (metadata[index].capabilities & RedXePluginCapabilityWidgetProvider) == 0)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        for (uint32_t previous = 0; previous < index; ++previous)
        {
            if (RedXeAsciiEqualsIgnoreCase(metadata[index].id, metadata[previous].id))
            {
                return HRESULT_FROM_WIN32(ERROR_DUP_NAME);
            }
        }
        const bool expectEmpty =
            std::strcmp(metadata[index].id, "builtin.process-viewer") != 0 && std::strcmp(metadata[index].id, "builtin.network-meter") != 0 &&
            std::strcmp(metadata[index].id, "builtin.gpu-processes") != 0 && std::strcmp(metadata[index].id, "builtin.process-monitor") != 0 &&
            std::strcmp(metadata[index].id, "builtin.cpu-graph") != 0 && std::strcmp(metadata[index].id, "builtin.memory-graph") != 0 &&
            std::strcmp(metadata[index].id, "builtin.cpu-power-graph") != 0 && std::strcmp(metadata[index].id, "builtin.network-graph") != 0;
        result = ValidateSettingsContract(module.get(), metadata[index].id, expectEmpty);
        if (FAILED(result))
        {
            return result;
        }
    }

    RedXeFactoryOptions options{};
    options.sizeBytes = sizeof(options);
    void* object      = reinterpret_cast<void*>(1);
    result            = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, kProcessViewerPluginId, &object);
    if (result != E_POINTER || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    object = reinterpret_cast<void*>(1);
    result = create(__uuidof(IRedXeWidgetProvider), &options, nullptr, "builtin.missing-viewer", &object);
    if (result != HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || object)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    if (GetModuleHandleW(L"d3dcompiler_47.dll") || GetModuleHandleW(L"dwrite.dll"))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    return S_OK;
}

// A failed suite names itself with its HRESULT and fails the run with exit code 1. The HRESULT is no exit code: its
// low byte can be 0, which would pass the run, or 3, which means a failed runtime check (Common/FailureReports.h).
int ReportSuiteFailure(const wchar_t* suite, HRESULT result) noexcept
{
    std::wprintf(L"%ls failed: 0x%08X\n", suite, static_cast<unsigned int>(result));
    return 1;
}
} // namespace

int wmain(int argumentCount, wchar_t** arguments)
{
    RedXeFailureReports::RouteAwayFromDialogs();
    // Use the suite's real Release failure path; Debug CRT assertions are a separate diagnostic.
    if (argumentCount == 2 && std::wstring_view(arguments[1]) == L"--ci-assertion-probe")
    {
        return ReportSuiteFailure(L"CI_ASSERTION_PROBE", E_FAIL);
    }
    // The failure-report self-test, reached only through --failure-report-self-test, which test.ps1 runs: a failed
    // runtime check must end the run with its whole report and exit code 3, never wait on a dialog. The report carries
    // a character above U+00FF, as a source path under such a user or folder name does, and must not stop there.
    if (argumentCount == 2 && std::wstring_view(arguments[1]) == L"--failure-report-self-test")
    {
#if defined(_DEBUG)
        _ASSERT_EXPR(false, L"the failure-report self-test fails this check on purpose (\u0141), and its report goes on");
        std::fputs("The failed check returned instead of ending the run.\n", stderr);
        return 1;
#else
        std::fputs("A Release build has no runtime checks to report.\n", stdout);
        return 0;
#endif
    }
    // Reached only through --abort-self-test, which test.ps1 runs in every configuration: an abort() that no failed
    // check reported says so and ends the run with exit code 4, not 3. Reporting as the GUI-subsystem RedXe.exe does,
    // a Debug assert() must still go to stderr, not to a message box, before it aborts.
    if (argumentCount == 2 && std::wstring_view(arguments[1]) == L"--abort-self-test")
    {
        _set_app_type(_crt_gui_app);
        assert(! "the abort self-test fails this assert() on purpose");
        std::abort();
    }
    // Reached only through --unbuffered-output-self-test, which test.ps1 runs: a line written just before the process
    // is terminated, as a time budget ends a hung run, must already be in the pipe rather than in a CRT buffer.
    if (argumentCount == 2 && std::wstring_view(arguments[1]) == L"--unbuffered-output-self-test")
    {
        std::wprintf(L"Unbuffered output reaches the log before a termination.\n");
        static_cast<void>(TerminateProcess(GetCurrentProcess(), 0));
        return 1;
    }
    if (argumentCount == 2 && std::wstring_view(arguments[1]) == L"--asan-probe")
    {
        return RunAddressSanitizerProbe();
    }
    if (argumentCount >= 2 && std::wstring_view(arguments[1]) == L"--matrix-benchmark")
    {
        const std::wstring_view mode  = argumentCount >= 3 ? std::wstring_view(arguments[2]) : std::wstring_view{};
        const bool disabledSoak       = mode == L"--soak-disabled";
        const bool soak               = mode == L"--soak" || disabledSoak;
        const HRESULT benchmarkResult = RunMatrixRainBenchmark(soak, disabledSoak);
        return FAILED(benchmarkResult) ? ReportSuiteFailure(L"Matrix Rain benchmark", benchmarkResult) : 0;
    }
    if (argumentCount >= 2 && std::wstring_view(arguments[1]) == L"--shader-setup-attribution")
    {
        const bool hardware       = argumentCount >= 3 && std::wstring_view(arguments[2]) == L"--hardware";
        const wchar_t* pixelsPath = argumentCount >= 4 ? arguments[3] : nullptr;
        const HRESULT measured    = RunShadersSetupAttribution(hardware, pixelsPath);
        return FAILED(measured) ? ReportSuiteFailure(L"5H4D3R5 setup attribution", measured) : 0;
    }
    const HRESULT result = RunContractTests();
    if (FAILED(result))
    {
        return ReportSuiteFailure(L"Plugin contract tests", result);
    }
    const HRESULT windowResult = RunWindowPluginContractTests();
    if (FAILED(windowResult))
    {
        return ReportSuiteFailure(L"Window plugin contract tests", windowResult);
    }
    const HRESULT matrixResult = RunMatrixRainContractTests();
    if (FAILED(matrixResult))
    {
        return ReportSuiteFailure(L"Matrix Rain contract tests", matrixResult);
    }
    const HRESULT shadersResult = RunShadersContractTests();
    if (FAILED(shadersResult))
    {
        return ReportSuiteFailure(L"5H4D3R5 contract tests", shadersResult);
    }
    const HRESULT processViewerResult = RunProcessViewerContractTests();
    if (FAILED(processViewerResult))
    {
        return ReportSuiteFailure(L"Process Viewer contract tests", processViewerResult);
    }
    return 0;
}
