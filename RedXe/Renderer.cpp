#include "Renderer.h"
#include "MonitorDiagnostics.h"

#include "DashboardHost.h"
#include "PluginHost.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <span>
#include <utility> // namespace

namespace
{
// Float clear color for a 0xRRGGBB document value.
[[nodiscard]] constexpr std::array<float, 4> RgbToClearColor(uint32_t rgb) noexcept
{
    return {
        static_cast<float>((rgb >> 16U) & 0xFFU) / 255.0f, static_cast<float>((rgb >> 8U) & 0xFFU) / 255.0f, static_cast<float>(rgb & 0xFFU) / 255.0f, 1.0f};
}

constexpr UINT kSwapChainFlags              = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
constexpr size_t kMaximumEnumeratedAdapters = 8;
constexpr size_t kMaximumEnumeratedOutputs  = 32;
} // namespace

Renderer::~Renderer()
{
    Shutdown();
}

HRESULT Renderer::Initialize(HWND window, bool forceWarp, DashboardHost& dashboardHost) noexcept
{
    if (_window || _dashboardHost || ! window || dashboardHost.WidgetCount() > kMaximumWidgetViewports)
    {
        return E_INVALIDARG;
    }

    const UINT dpi = GetDpiForWindow(window);
    if (dpi == 0)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    _window              = window;
    _forceWarp           = forceWarp;
    _dashboardHost       = &dashboardHost;
    _dpi                 = dpi;
    const HRESULT result = CreateDeviceResources();
    if (FAILED(result))
        Shutdown();
    return result;
}

void Renderer::SetDockPresentation(bool enabled, UINT width, UINT height) noexcept
{
    _dockPresentation = enabled;
    _dockWidth        = enabled ? width : 0;
    _dockHeight       = enabled ? height : 0;
}

void Renderer::Shutdown() noexcept
{
    ReleaseDeviceResources();
    _window                    = nullptr;
    _dashboardHost             = nullptr;
    _transitionDashboardHost   = nullptr;
    _forceWarp                 = false;
    _recoveryWarp              = false;
    _recoveryAttempts          = 0;
    _lastPresentResult         = E_UNEXPECTED;
    _lastPresentationOutcome   = PresentationOutcome::Skipped;
    _lastFramePresentAttempted = false;
#if defined(REDXE_HOST_PLUGIN_TESTS)
    _presentResultOverride.reset();
#endif
    _dpi                            = USER_DEFAULT_SCREEN_DPI;
    _lastFrameWidgetCount           = 0;
    _lastFrameSuccessfulWidgetCount = 0;
    _raisedOverlay.reset();
    _lastLoggedRenderFailure = {};
    _failedWidgetMask        = 0;
}

HRESULT Renderer::DropTransitionDashboard() noexcept
{
    DashboardHost* const previous = _transitionDashboardHost;
    if (_pagePreparationProbe)
    {
        _pagePreparationProbe->Retire(previous);
        if (_pagePreparationProbe->Empty())
            _pagePreparationProbe.reset();
    }
    const bool ready              = _transitionWidgetsDeviceReady;
    _transitionDashboardHost      = nullptr;
    _transitionWidgetsDeviceReady = false;
    _transitionTargetSizes        = {};
    _transitionWidgetViewports    = {};
    const HRESULT result          = previous ? previous->SetWidgetsVisible(false) : S_OK;
    if (previous && ready)
    {
        if (_context)
            _context->ClearState();
        for (size_t index = 0; index < previous->WidgetCount(); ++index)
            if (IRedXeGpuWidget* widget = previous->GpuWidgetAt(index))
                widget->OnDeviceLost();
    }
    return result;
}

HRESULT Renderer::SetTransitionDashboard(DashboardHost* dashboardHost, RuntimePageCallbackContext* callbacks, HRESULT* preparationTraceResult) noexcept
{
    if (preparationTraceResult)
        *preparationTraceResult = S_FALSE;
    if (dashboardHost && dashboardHost->WidgetCount() > _transitionWidgetViewports.size())
    {
        return E_INVALIDARG;
    }
    const bool incomingVisible = dashboardHost && dashboardHost->WidgetsVisible();
    if (dashboardHost)
    {
        const HRESULT result = dashboardHost->SetWidgetsVisible(false, callbacks);
        if (FAILED(result))
            return result;
    }
    const HRESULT retired = DropTransitionDashboard();
    if (FAILED(retired))
        return retired;
    _transitionDashboardHost = dashboardHost;
    if (! dashboardHost)
    {
        return S_OK;
    }
    if (! _device || ! _gpuWidgetsDeviceReady)
    {
        return S_OK;
    }
    const RedXeGpuDeviceContext context{sizeof(RedXeGpuDeviceContext), _device.get(), kTargetFormat, _featureLevel};
    for (size_t index = 0; index < dashboardHost->WidgetCount(); ++index)
    {
        if (IRedXeGpuWidget* widget = dashboardHost->GpuWidgetAt(index))
        {
            const HRESULT result = TraceRuntimePageCallback(
                callbacks, static_cast<uint32_t>(index), RuntimePageCallbackKind::DeviceCreated, [&]() noexcept { return widget->OnDeviceCreated(&context); });
            if (FAILED(result))
            {
                (void)RedXeHostLog(PluginHost::Instance().Interface(),
                                   RedXeLogLevelError,
                                   nullptr,
                                   dashboardHost->WidgetInstanceIdAt(index),
                                   "gpu-device-create-failed",
                                   "IRedXeGpuWidget::OnDeviceCreated failed.",
                                   result);
                for (size_t previous = 0; previous < index; ++previous)
                {
                    if (IRedXeGpuWidget* initialized = dashboardHost->GpuWidgetAt(previous))
                        initialized->OnDeviceLost();
                }
                _transitionDashboardHost = nullptr;
                return result;
            }
        }
    }
    _transitionWidgetsDeviceReady = true;
    if (callbacks && callbacks->stageId != 0)
    {
        static_assert(kMaximumWidgetViewports <= 32);
        uint32_t pending = 0;
        for (size_t index = 0; index < dashboardHost->WidgetCount(); ++index)
            if (dashboardHost->PreparedGpuWidgetAt(index))
                pending |= uint32_t{1} << index;
        if (! _pagePreparationProbe)
            _pagePreparationProbe.reset(new (std::nothrow) RuntimePagePreparationProbe());
        const HRESULT traced = _pagePreparationProbe ? _pagePreparationProbe->Arm(dashboardHost, *callbacks, pending) : E_OUTOFMEMORY;
        if (preparationTraceResult)
            *preparationTraceResult = traced;
        if (_pagePreparationProbe && _pagePreparationProbe->Empty())
            _pagePreparationProbe.reset();
    }
    // During device recovery both pages are initialized before the new render target exists. Its creation will
    // calculate viewports and send the initial size notifications for both pages together.
    if (_width == 0 || _height == 0)
    {
        return S_OK;
    }
    HRESULT result = UpdateCachedViewports(callbacks);
    if (SUCCEEDED(result))
        result = dashboardHost->SetWidgetsVisible(incomingVisible, callbacks);
    if (FAILED(result))
        (void)DropTransitionDashboard();
    return result;
}

HRESULT Renderer::AdoptPrimaryDashboard(DashboardHost& dashboardHost) noexcept
{
    if (! _window || ! _device || dashboardHost.WidgetCount() > kMaximumWidgetViewports)
    {
        return E_INVALIDARG;
    }
    if (_dashboardHost == &dashboardHost)
    {
        if (_pagePreparationProbe)
        {
            _pagePreparationProbe->Retain(&dashboardHost);
            if (_pagePreparationProbe->Empty())
                _pagePreparationProbe.reset();
        }
        if (_transitionDashboardHost)
        {
            const HRESULT dropped = DropTransitionDashboard();
            if (FAILED(dropped))
                return dropped;
        }
        return UpdateCachedViewports();
    }

    const bool keepDevice      = _transitionDashboardHost == &dashboardHost && _transitionWidgetsDeviceReady;
    const bool incomingVisible = dashboardHost.WidgetsVisible();
    if (! keepDevice)
    {
        const HRESULT hidden = dashboardHost.SetWidgetsVisible(false);
        if (FAILED(hidden))
            return hidden;
    }
    DashboardHost* const previousPrimary    = _dashboardHost;
    DashboardHost* const previousTransition = _transitionDashboardHost;
    const bool previousTransitionReady      = _transitionWidgetsDeviceReady;
    const bool previousGpuReady             = _gpuWidgetsDeviceReady;
    const auto previousTargets              = _widgetTargetSizes;
    const auto incomingTargets              = _transitionTargetSizes;

    _dashboardHost                = &dashboardHost;
    _transitionDashboardHost      = nullptr;
    _transitionWidgetsDeviceReady = false;
    if (keepDevice)
    {
        _gpuWidgetsDeviceReady = true;
        _widgetTargetSizes     = incomingTargets;
    }

    HRESULT result            = S_OK;
    bool primaryDeviceCreated = false;
    if (keepDevice)
    {
        result = UpdateCachedViewports();
    }
    else
    {
        _gpuWidgetsDeviceReady = false;
        result                 = NotifyDeviceCreated();
        if (SUCCEEDED(result))
        {
            primaryDeviceCreated = true;
            result               = UpdateCachedViewports();
        }
        if (SUCCEEDED(result))
        {
            result = dashboardHost.SetWidgetsVisible(incomingVisible);
        }
    }
    if (FAILED(result))
    {
        if (! keepDevice && primaryDeviceCreated)
        {
            for (size_t index = 0; index < dashboardHost.WidgetCount(); ++index)
            {
                if (IRedXeGpuWidget* widget = dashboardHost.GpuWidgetAt(index))
                {
                    widget->OnDeviceLost();
                }
            }
        }
        _dashboardHost                = previousPrimary;
        _transitionDashboardHost      = previousTransition;
        _transitionWidgetsDeviceReady = previousTransitionReady;
        _gpuWidgetsDeviceReady        = previousGpuReady;
        _widgetTargetSizes            = previousTargets;
        _transitionTargetSizes        = incomingTargets;
        return result;
    }

    const bool retirePrimary = previousGpuReady && previousPrimary && previousPrimary != &dashboardHost;
    if (_pagePreparationProbe)
    {
        _pagePreparationProbe->Retain(&dashboardHost);
        if (_pagePreparationProbe->Empty())
            _pagePreparationProbe.reset();
    }
    const bool retireTransition = previousTransitionReady && previousTransition && previousTransition != &dashboardHost;
    if (retirePrimary)
    {
        (void)previousPrimary->SetWidgetsVisible(false);
    }
    if (retireTransition)
    {
        (void)previousTransition->SetWidgetsVisible(false);
    }
    if (retirePrimary || retireTransition)
    {
        // Successful adoption is the commit point. Drop context-held references after both retiring pages quiesce,
        // without flushing, rebuilding the device, or disturbing the incoming page's owned resources.
        _context->ClearState();
    }
    if (retirePrimary)
    {
        for (size_t index = 0; index < previousPrimary->WidgetCount(); ++index)
        {
            if (IRedXeGpuWidget* widget = previousPrimary->GpuWidgetAt(index))
            {
                widget->OnDeviceLost();
            }
        }
    }
    if (retireTransition)
    {
        for (size_t index = 0; index < previousTransition->WidgetCount(); ++index)
        {
            if (IRedXeGpuWidget* widget = previousTransition->GpuWidgetAt(index))
            {
                widget->OnDeviceLost();
            }
        }
    }
    _lastLoggedRenderFailure = {};
    _failedWidgetMask        = 0;
    return S_OK;
}

HRESULT Renderer::SetRaisedOverlay(size_t widgetIndex, const RECT& content, SIZE targetPixels) noexcept
{
    if (! _dashboardHost || widgetIndex >= _dashboardHost->WidgetCount() || content.right <= content.left || content.bottom <= content.top)
    {
        return E_INVALIDARG;
    }
    RaisedOverlayState state{};
    state.index      = widgetIndex;
    state.content    = content;
    state.targetSize = (targetPixels.cx > 0 && targetPixels.cy > 0) ? targetPixels : SIZE{content.right - content.left, content.bottom - content.top};
    _raisedOverlay   = state;
    return (! _suspended && _width != 0 && _height != 0) ? UpdateCachedViewports() : S_OK;
}

void Renderer::ClearRaisedOverlay() noexcept
{
    _raisedOverlay.reset();
    if (! _suspended && _dashboardHost && _width != 0 && _height != 0)
    {
        (void)UpdateCachedViewports();
    }
}

HRESULT Renderer::SetDpi(UINT dpi) noexcept
{
    if (dpi == 0)
    {
        return E_INVALIDARG;
    }
    if (_dpi == dpi)
    {
        return S_OK;
    }
    _dpi = dpi;
    if (_device)
    {
        // Re-rasterizes the three chrome glyphs for the new DPI; never per frame.
        (void)_hostChrome.SetDpi(dpi);
    }
    if (_gpuWidgetsDeviceReady && ! _suspended)
    {
        NotifyTargetSizes();
    }
    return S_OK;
}

bool Renderer::SetHostChrome(const HostChromeState& state) noexcept
{
    if (_hostChromeState == state)
    {
        return false;
    }
    _hostChromeState = state;
    return true;
}

const HostChromeState& Renderer::HostChromeStateView() const noexcept
{
    return _hostChromeState;
}

const HostChromeResources& Renderer::HostChrome() const noexcept
{
    return _hostChrome;
}

size_t Renderer::LastFrameChromeQuadCount() const noexcept
{
    return _lastFrameChromeQuadCount;
}

HRESULT Renderer::CreateDeviceResources() noexcept
{
    const bool primaryVisible    = _dashboardHost && _dashboardHost->WidgetsVisible();
    const bool transitionVisible = _transitionDashboardHost && _transitionDashboardHost->WidgetsVisible();
    ReleaseDeviceResources();
    bool committed              = false;
    const auto cleanupOnFailure = wil::scope_exit([this, &committed]() noexcept
    {
        if (! committed)
        {
            ReleaseDeviceResources();
        }
    });

    const bool software = _forceWarp || _recoveryWarp;
    HRESULT result      = CreateDevice(software);
    if (FAILED(result) && ! software)
    {
        OutputDebugStringW(L"Hardware Direct3D initialization failed; trying WARP.\n");
        result = CreateDevice(true);
    }
    if (FAILED(result))
    {
        return result;
    }

    result = CreateSwapChain();
    if (FAILED(result))
    {
        return result;
    }

    result = NotifyDeviceCreated();
    if (FAILED(result))
    {
        return result;
    }
    // Host chrome shares the device generation with the widgets and is rebuilt with them.
    result = _hostChrome.Initialize(_device.get(), _dpi);
    if (FAILED(result))
    {
        return result;
    }

    RECT client{};
    if (! GetClientRect(_window, &client))
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    UINT width  = static_cast<UINT>(client.right - client.left);
    UINT height = static_cast<UINT>(client.bottom - client.top);
    if (_dockPresentation && _dockWidth != 0 && _dockHeight != 0)
    {
        // The client may be the peek strip at this moment; the back buffer is always the full bar.
        width  = _dockWidth;
        height = _dockHeight;
    }
    if (width == 0 || height == 0)
    {
        _suspended = true;
        committed  = true;
        return S_OK;
    }

    result = CreateRenderTarget(width, height);
    if (SUCCEEDED(result) && _dashboardHost)
    {
        result = _dashboardHost->SetWidgetsVisible(primaryVisible);
    }
    if (SUCCEEDED(result) && _transitionDashboardHost)
    {
        result = _transitionDashboardHost->SetWidgetsVisible(transitionVisible);
    }
    if (SUCCEEDED(result))
    {
        committed = true;
    }
    return result;
}

HRESULT Renderer::FindAdapterForMonitor(HMONITOR monitor, wil::com_ptr_nothrow<IDXGIAdapter1>& adapter, LUID& adapterLuid) noexcept
{
    adapter.reset();
    adapterLuid = {};
    if (! monitor)
    {
        return E_INVALIDARG;
    }
    wil::com_ptr_nothrow<IDXGIFactory1> factory;
    const HRESULT factoryResult = CreateDXGIFactory1(IID_PPV_ARGS(factory.put()));
    if (FAILED(factoryResult))
    {
        return factoryResult;
    }

    // Bounded enumeration; the policy itself is the pure function in AdapterSelection.h, tested without DXGI.
    std::array<wil::com_ptr_nothrow<IDXGIAdapter1>, kMaximumEnumeratedAdapters> adapters;
    std::array<RedXeAdapterOutputRecord, kMaximumEnumeratedOutputs> records{};
    std::array<size_t, kMaximumEnumeratedOutputs> recordAdapters{};
    size_t recordCount = 0;
    for (UINT adapterIndex = 0; adapterIndex < adapters.size(); ++adapterIndex)
    {
        wil::com_ptr_nothrow<IDXGIAdapter1> candidate;
        if (factory->EnumAdapters1(adapterIndex, candidate.put()) != S_OK)
        {
            break;
        }
        DXGI_ADAPTER_DESC1 description{};
        if (FAILED(candidate->GetDesc1(&description)))
        {
            continue;
        }
        const bool software = (description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
        for (UINT outputIndex = 0; recordCount < records.size(); ++outputIndex)
        {
            wil::com_ptr_nothrow<IDXGIOutput> output;
            if (candidate->EnumOutputs(outputIndex, output.put()) != S_OK)
            {
                break;
            }
            DXGI_OUTPUT_DESC outputDescription{};
            if (FAILED(output->GetDesc(&outputDescription)))
            {
                continue;
            }
            records[recordCount]        = RedXeAdapterOutputRecord{description.AdapterLuid, outputDescription.Monitor, software};
            recordAdapters[recordCount] = adapterIndex;
            ++recordCount;
        }
        adapters[adapterIndex] = std::move(candidate);
    }

    const size_t selected = RedXeSelectAdapterRecordForMonitor(std::span<const RedXeAdapterOutputRecord>(records.data(), recordCount), monitor);
    if (selected == SIZE_MAX)
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    adapter     = adapters[recordAdapters[selected]];
    adapterLuid = records[selected].adapterLuid;
    return S_OK;
}

void Renderer::RecordDeviceIdentity(bool warp, bool adapterOwnsWindowMonitor) noexcept
{
    _deviceInfo                          = {};
    _deviceInfo.warp                     = warp;
    _deviceInfo.adapterOwnsWindowMonitor = adapterOwnsWindowMonitor;
    wil::com_ptr_nothrow<IDXGIDevice> dxgiDevice;
    wil::com_ptr_nothrow<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC description{};
    if (_device && SUCCEEDED(_device.query_to(dxgiDevice.put())) && SUCCEEDED(dxgiDevice->GetAdapter(adapter.put())) &&
        SUCCEEDED(adapter->GetDesc(&description)))
    {
        _deviceInfo.adapterLuid = description.AdapterLuid;
        static_assert(sizeof(_deviceInfo.adapterName) == sizeof(description.Description));
        std::memcpy(_deviceInfo.adapterName.data(), description.Description, sizeof(description.Description));
        _deviceInfo.adapterName.back() = L'\0';
    }

    // One record per device creation, never per frame: the receipt Core_PerformanceAndResources.md asks for.
    std::array<char, 128> name{};
    for (size_t index = 0; index + 1 < name.size() && _deviceInfo.adapterName[index] != L'\0'; ++index)
    {
        const wchar_t character = _deviceInfo.adapterName[index];
        name[index]             = character < 0x80 ? static_cast<char>(character) : '?';
    }
    std::array<char, 320> message{};
    (void)std::snprintf(message.data(),
                        message.size(),
                        "Direct3D device created on %s (LUID %08lX-%08lX, %s, adapter owns window monitor: %s).",
                        name.data(),
                        static_cast<unsigned long>(_deviceInfo.adapterLuid.HighPart),
                        static_cast<unsigned long>(_deviceInfo.adapterLuid.LowPart),
                        warp ? "WARP" : "hardware",
                        adapterOwnsWindowMonitor ? "yes" : "no");
    (void)RedXeHostLog(PluginHost::Instance().Interface(), RedXeLogLevelInfo, nullptr, nullptr, "device-created", message.data());
}

HRESULT Renderer::CreateDevice(bool useWarp) noexcept
{
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(_DEBUG)
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    constexpr std::array featureLevels{
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
    };

    // Adapter of output: render on the GPU that scans out the window's monitor so presentation never crosses
    // adapters. A window on no monitor (hidden test host) keeps the default-adapter path.
    _deviceMonitor = nullptr;
    wil::com_ptr_nothrow<IDXGIAdapter1> adapter;
    if (! useWarp)
    {
        const HMONITOR monitor = MonitorFromWindow(_window, MONITOR_DEFAULTTONULL);
        LUID adapterLuid{};
        if (monitor && SUCCEEDED(FindAdapterForMonitor(monitor, adapter, adapterLuid)))
        {
            _deviceMonitor = monitor;
        }
        else
        {
            adapter.reset();
        }
    }
    const D3D_DRIVER_TYPE driverType = useWarp ? D3D_DRIVER_TYPE_WARP : (adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE);

    auto create = [&](UINT requestedFlags) noexcept
    {
        _device.reset();
        _context.reset();
        _context1.reset();
        return D3D11CreateDevice(adapter.get(),
                                 driverType,
                                 nullptr,
                                 requestedFlags,
                                 featureLevels.data(),
                                 static_cast<UINT>(featureLevels.size()),
                                 D3D11_SDK_VERSION,
                                 _device.put(),
                                 &_featureLevel,
                                 _context.put());
    };

    HRESULT result = create(flags);
#if defined(_DEBUG)
    if (result == DXGI_ERROR_SDK_COMPONENT_MISSING)
    {
        OutputDebugStringW(L"Direct3D debug layer is unavailable; continuing without it.\n");
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        result = create(flags);
    }
#endif
    if (FAILED(result))
    {
        return result;
    }
    result = _context.query_to(_context1.put());
    if (FAILED(result))
    {
        _context1.reset();
        _context.reset();
        _device.reset();
        return result;
    }
    RecordDeviceIdentity(useWarp, adapter != nullptr);
    return result;
}

HRESULT Renderer::EnsureDeviceForWindowMonitor() noexcept
{
    if (! _window || ! _device || _forceWarp || _deviceInfo.warp)
    {
        return S_FALSE;
    }
    const HMONITOR monitor = MonitorFromWindow(_window, MONITOR_DEFAULTTONULL);
    if (! monitor || monitor == _deviceMonitor)
    {
        return S_FALSE;
    }
    wil::com_ptr_nothrow<IDXGIAdapter1> adapter;
    LUID adapterLuid{};
    if (FAILED(FindAdapterForMonitor(monitor, adapter, adapterLuid)))
    {
        // DXGI cannot map this monitor to an output (for example a virtual display); keep the current device.
        return S_FALSE;
    }
    if (RedXeSameLuid(adapterLuid, _deviceInfo.adapterLuid))
    {
        _deviceMonitor = monitor;
        return S_FALSE;
    }
    // The window moved to a monitor scanned out by another GPU: rebuild on that adapter through the same path device
    // loss uses, so widgets see OnDeviceLost/OnDeviceCreated exactly once.
    const HRESULT result = CreateDeviceResources();
    return FAILED(result) ? result : S_OK;
}

Renderer::DeviceIdentity Renderer::DeviceInfo() const noexcept
{
    return _deviceInfo;
}

RuntimeProbeGraphics Renderer::QueryProbeGraphics() const noexcept
{
    RuntimeProbeGraphics sample;
    sample.lastPresentResult = _lastPresentResult;
    if (! _swapChain || ! _device)
        return sample;
    sample.generation       = _swapChainGeneration;
    sample.presentResult    = _swapChain->GetLastPresentCount(&sample.presentCount);
    sample.statisticsResult = _swapChain->GetFrameStatistics(&sample.statistics);
    wil::com_ptr_nothrow<IDXGIDevice> device;
    wil::com_ptr_nothrow<IDXGIAdapter> adapter;
    wil::com_ptr_nothrow<IDXGIAdapter3> adapter3;
    HRESULT result = _device.query_to(device.put());
    if (SUCCEEDED(result))
        result = device->GetAdapter(adapter.put());
    if (SUCCEEDED(result))
        result = adapter.query_to(adapter3.put());
    sample.localResult = sample.nonLocalResult = result;
    if (SUCCEEDED(result))
    {
        sample.localResult    = adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &sample.local);
        sample.nonLocalResult = adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &sample.nonLocal);
    }
    return sample;
}

HRESULT Renderer::GetSwapChainDescription(DXGI_SWAP_CHAIN_DESC1& description) const noexcept
{
    description = {};
    return _swapChain ? _swapChain->GetDesc1(&description) : E_UNEXPECTED;
}

HANDLE Renderer::FrameLatencyWaitableObject() const noexcept
{
    return _frameLatencyWaitable.get();
}

HRESULT Renderer::CreateSwapChain() noexcept
{
    wil::com_ptr_nothrow<IDXGIDevice1> dxgiDevice;
    HRESULT result = _device.query_to(dxgiDevice.put());
    if (FAILED(result))
    {
        return result;
    }

    wil::com_ptr_nothrow<IDXGIAdapter> adapter;
    result = dxgiDevice->GetAdapter(adapter.put());
    if (FAILED(result))
    {
        return result;
    }

    wil::com_ptr_nothrow<IDXGIFactory2> factory;
    result = adapter->GetParent(IID_PPV_ARGS(factory.put()));
    if (FAILED(result))
    {
        return result;
    }

    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Format           = kTargetFormat;
    description.SampleDesc.Count = 1;
    description.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount      = 2;
    // The dock keeps a full-size back buffer while its window is the peek strip: no scaling, top-left aligned,
    // clipped by DWM. With equal buffer and client sizes the two modes are indistinguishable. The buffer is sized to
    // the full bar explicitly, because the window may be the strip when the swap chain is (re)created.
    description.Scaling = _dockPresentation ? DXGI_SCALING_NONE : DXGI_SCALING_STRETCH;
    if (_dockPresentation && _dockWidth != 0 && _dockHeight != 0)
    {
        description.Width  = _dockWidth;
        description.Height = _dockHeight;
    }
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    description.AlphaMode  = DXGI_ALPHA_MODE_IGNORE;
    description.Flags      = kSwapChainFlags;

    result = factory->CreateSwapChainForHwnd(_device.get(), _window, &description, nullptr, nullptr, _swapChain.put());
    if (FAILED(result))
    {
        return result;
    }
    ++_swapChainGeneration;

    // Maximum frame latency one, enforced by the swap chain's waitable object rather than a blocking Present: the UI
    // thread waits on this handle before building a frame, so input queued meanwhile is dispatched first.
    wil::com_ptr_nothrow<IDXGISwapChain2> swapChain2;
    result = _swapChain.query_to(swapChain2.put());
    if (FAILED(result))
    {
        return result;
    }
    result = swapChain2->SetMaximumFrameLatency(1);
    if (FAILED(result))
    {
        return result;
    }
    _frameLatencyWaitable.reset(swapChain2->GetFrameLatencyWaitableObject());
    if (! _frameLatencyWaitable)
    {
        return E_UNEXPECTED;
    }
    ++_frameLatencyGeneration;

    result = factory->MakeWindowAssociation(_window, DXGI_MWA_NO_ALT_ENTER);
    if (FAILED(result))
    {
        return result;
    }

    return S_OK;
}

HRESULT Renderer::CreateRenderTarget(UINT width, UINT height) noexcept
{
    wil::com_ptr_nothrow<ID3D11Texture2D> backBuffer;
    HRESULT result = _swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.put()));
    if (FAILED(result))
    {
        return result;
    }

    result = _device->CreateRenderTargetView(backBuffer.get(), nullptr, _renderTarget.put());
    if (FAILED(result))
    {
        return result;
    }

    _width     = width;
    _height    = height;
    _suspended = false;
    result     = UpdateCachedViewports();
    if (FAILED(result))
    {
        _renderTarget.reset();
        _width     = 0;
        _height    = 0;
        _suspended = true;
    }
    return result;
}

#if defined(_DEBUG)
void Renderer::ValidateWidgetPipelineState(size_t index) noexcept
{
    if (! _context)
    {
        return;
    }
    wil::com_ptr_nothrow<ID3D11RasterizerState> rasterizer;
    _context->RSGetState(rasterizer.put());
    if (! rasterizer)
    {
        return;
    }
    D3D11_RASTERIZER_DESC description{};
    rasterizer->GetDesc(&description);
    if (description.ScissorEnable)
    {
        wchar_t message[160]{};
        (void)swprintf_s(message, L"Widget %zu left ScissorEnable set; the next widget may render clipped.\n", index);
        OutputDebugStringW(message);
    }
}
#endif

void Renderer::DrawPlaceholder(const D3D11_VIEWPORT& viewport) noexcept
{
    if (! _context1 || ! _renderTarget || viewport.Width < 1.0f || viewport.Height < 1.0f)
    {
        return;
    }
    constexpr std::array placeholderColor{0.180f, 0.055f, 0.075f, 1.0f};
    const D3D11_RECT rect{static_cast<LONG>(viewport.TopLeftX),
                          static_cast<LONG>(viewport.TopLeftY),
                          static_cast<LONG>(viewport.TopLeftX + viewport.Width),
                          static_cast<LONG>(viewport.TopLeftY + viewport.Height)};
    _context1->ClearView(_renderTarget.get(), placeholderColor.data(), &rect, 1);
}

void Renderer::FillTileBackground(const DashboardHost& dashboard, size_t index, const D3D11_VIEWPORT& viewport) noexcept
{
    const uint32_t rgb = dashboard.WidgetBackgroundRgbAt(index);
    if (rgb == dashboard.BackgroundRgb() || ! _context1 || ! _renderTarget || viewport.Width < 1.0f || viewport.Height < 1.0f)
    {
        return;
    }
    const std::array<float, 4> color = RgbToClearColor(rgb);
    const D3D11_RECT rect{static_cast<LONG>(viewport.TopLeftX),
                          static_cast<LONG>(viewport.TopLeftY),
                          static_cast<LONG>(viewport.TopLeftX + viewport.Width),
                          static_cast<LONG>(viewport.TopLeftY + viewport.Height)};
    _context1->ClearView(_renderTarget.get(), color.data(), &rect, 1);
}

void Renderer::ResetTargetSizes() noexcept
{
    _widgetTargetSizes     = {};
    _transitionTargetSizes = {};
}

void Renderer::NotifyTargetSizes(RuntimePageCallbackContext* callbacks) noexcept
{
    const auto notify = [this, callbacks](DashboardHost* dashboard,
                                          const std::array<D3D11_VIEWPORT, kMaximumWidgetViewports>& viewports,
                                          std::array<ReportedTarget, kMaximumWidgetViewports>& reported,
                                          bool includeRaised) noexcept
    {
        if (! dashboard)
        {
            return;
        }
        const size_t count = std::min(dashboard->WidgetCount(), viewports.size());
        for (size_t index = 0; index < count; ++index)
        {
            const D3D11_VIEWPORT& viewport = viewports[index];
            SIZE size{static_cast<LONG>(viewport.Width + 0.5f), static_cast<LONG>(viewport.Height + 0.5f)};
            // A raised widget is drawn at its tile and again at the overlay slice in the same frame, so report the
            // larger of the two: the smaller draw is a minification the sampler already handles well.
            if (includeRaised && _raisedOverlay && index == _raisedOverlay->index)
            {
                const LONG raisedWidth =
                    _raisedOverlay->targetSize.cx > 0 ? _raisedOverlay->targetSize.cx : static_cast<LONG>(_raisedOverlay->viewport.Width + 0.5f);
                const LONG raisedHeight =
                    _raisedOverlay->targetSize.cy > 0 ? _raisedOverlay->targetSize.cy : static_cast<LONG>(_raisedOverlay->viewport.Height + 0.5f);
                size.cx = std::max(size.cx, raisedWidth);
                size.cy = std::max(size.cy, raisedHeight);
            }
            if (size.cx <= 0 || size.cy <= 0 || (size.cx == reported[index].cx && size.cy == reported[index].cy && _dpi == reported[index].dpi))
            {
                continue;
            }
            IRedXeGpuWidget* widget = dashboard->GpuWidgetAt(index);
            if (! widget)
            {
                reported[index] = {size.cx, size.cy, _dpi};
                continue;
            }
            const RedXeGpuTargetSizeContext context{
                sizeof(RedXeGpuTargetSizeContext),
                static_cast<uint32_t>(size.cx),
                static_cast<uint32_t>(size.cy),
                _dpi,
            };
            // A failed rebuild is isolated: the widget keeps whatever resources it already had and still renders.
            const HRESULT sized = TraceRuntimePageCallback(dashboard == _transitionDashboardHost ? callbacks : nullptr,
                                                           static_cast<uint32_t>(index),
                                                           RuntimePageCallbackKind::TargetSize,
                                                           [&]() noexcept { return widget->OnTargetSizeChanged(&context); });
            if (FAILED(sized))
            {
                OutputDebugStringW(L"A GPU widget failed to resize its resources; keeping the previous ones.\n");
                (void)RedXeHostLog(PluginHost::Instance().Interface(),
                                   RedXeLogLevelWarning,
                                   nullptr,
                                   dashboard->WidgetInstanceIdAt(index),
                                   "gpu-target-size-failed",
                                   "IRedXeGpuWidget::OnTargetSizeChanged failed; the widget keeps its previous resources.",
                                   sized);
            }
            reported[index] = {size.cx, size.cy, _dpi};
        }
    };

    notify(_dashboardHost, _widgetViewports, _widgetTargetSizes, true);
    notify(_transitionDashboardHost, _transitionWidgetViewports, _transitionTargetSizes, false);
}

HRESULT Renderer::UpdateCachedViewports(RuntimePageCallbackContext* callbacks) noexcept
{
    // Render indexes the cached viewport arrays with a widget count bounded by PluginManager, so the two limits must
    // not drift apart. Raising kMaximumWidgetsPerPage alone fails here instead of overrunning a frame.
    static_assert(PluginManager::kMaximumWidgetInstances <= kMaximumWidgetViewports);

    if (! _dashboardHost || _dashboardHost->WidgetCount() > _widgetViewports.size() || _width == 0 || _height == 0)
    {
        return E_UNEXPECTED;
    }

    for (size_t index = 0; index < _dashboardHost->WidgetCount(); ++index)
    {
        const RECT bounds        = _dashboardHost->PixelBoundsAt(index, _width, _height);
        D3D11_VIEWPORT& viewport = _widgetViewports[index];
        if (bounds.right <= bounds.left || bounds.bottom <= bounds.top)
        {
            viewport = {};
            continue;
        }

        viewport.TopLeftX = static_cast<float>(bounds.left);
        viewport.TopLeftY = static_cast<float>(bounds.top);
        viewport.Width    = static_cast<float>(bounds.right - bounds.left);
        viewport.Height   = static_cast<float>(bounds.bottom - bounds.top);
        viewport.MinDepth = 0.0f;
        viewport.MaxDepth = 1.0f;
    }
    if (_raisedOverlay)
    {
        _raisedOverlay->viewport = {};
        if (_raisedOverlay->index < _dashboardHost->WidgetCount() && _raisedOverlay->content.right > _raisedOverlay->content.left &&
            _raisedOverlay->content.bottom > _raisedOverlay->content.top)
        {
            _raisedOverlay->viewport.TopLeftX = static_cast<float>(_raisedOverlay->content.left);
            _raisedOverlay->viewport.TopLeftY = static_cast<float>(_raisedOverlay->content.top);
            _raisedOverlay->viewport.Width    = static_cast<float>(_raisedOverlay->content.right - _raisedOverlay->content.left);
            _raisedOverlay->viewport.Height   = static_cast<float>(_raisedOverlay->content.bottom - _raisedOverlay->content.top);
            _raisedOverlay->viewport.MinDepth = 0.0f;
            _raisedOverlay->viewport.MaxDepth = 1.0f;
        }
    }
    if (_transitionDashboardHost)
    {
        for (size_t index = 0; index < _transitionDashboardHost->WidgetCount(); ++index)
        {
            const RECT bounds        = _transitionDashboardHost->PixelBoundsAt(index, _width, _height);
            D3D11_VIEWPORT& viewport = _transitionWidgetViewports[index];
            if (bounds.right <= bounds.left || bounds.bottom <= bounds.top)
            {
                viewport = {};
                continue;
            }
            viewport.TopLeftX = static_cast<float>(bounds.left);
            viewport.TopLeftY = static_cast<float>(bounds.top);
            viewport.Width    = static_cast<float>(bounds.right - bounds.left);
            viewport.Height   = static_cast<float>(bounds.bottom - bounds.top);
            viewport.MinDepth = 0.0f;
            viewport.MaxDepth = 1.0f;
        }
    }
    NotifyTargetSizes(callbacks);
    return S_OK;
}

HRESULT Renderer::NotifyDeviceCreated() noexcept
{
    if (! _dashboardHost || ! _device || _gpuWidgetsDeviceReady)
    {
        return E_UNEXPECTED;
    }

    const RedXeGpuDeviceContext context{
        sizeof(RedXeGpuDeviceContext),
        _device.get(),
        kTargetFormat,
        _featureLevel,
    };

    size_t initializedCount = 0;
    for (size_t index = 0; index < _dashboardHost->WidgetCount(); ++index)
    {
        IRedXeGpuWidget* widget = _dashboardHost->GpuWidgetAt(index);
        if (! widget)
        {
            continue;
        }
        const HRESULT result = widget->OnDeviceCreated(&context);
        if (FAILED(result))
        {
            (void)RedXeHostLog(PluginHost::Instance().Interface(),
                               RedXeLogLevelError,
                               nullptr,
                               _dashboardHost->WidgetInstanceIdAt(index),
                               "gpu-device-create-failed",
                               "IRedXeGpuWidget::OnDeviceCreated failed.",
                               result);
            for (size_t previous = 0; previous < initializedCount; ++previous)
            {
                IRedXeGpuWidget* initializedWidget = _dashboardHost->GpuWidgetAt(previous);
                if (initializedWidget)
                {
                    initializedWidget->OnDeviceLost();
                }
            }
            return result;
        }
        initializedCount = index + 1;
    }

    _gpuWidgetsDeviceReady = true;
    ResetTargetSizes();
    if (_transitionDashboardHost)
    {
        _transitionWidgetsDeviceReady  = false;
        const HRESULT transitionResult = SetTransitionDashboard(_transitionDashboardHost);
        if (FAILED(transitionResult))
        {
            NotifyDeviceLost();
            return transitionResult;
        }
    }
    return S_OK;
}

void Renderer::NotifyDeviceLost() noexcept
{
    if (_pagePreparationProbe)
    {
        _pagePreparationProbe->Retain(nullptr);
        _pagePreparationProbe.reset();
    }
    if (! _gpuWidgetsDeviceReady || ! _dashboardHost)
    {
        return;
    }

    for (size_t index = 0; index < _dashboardHost->WidgetCount(); ++index)
    {
        IRedXeGpuWidget* widget = _dashboardHost->GpuWidgetAt(index);
        if (widget)
        {
            widget->OnDeviceLost();
        }
    }
    if (_transitionWidgetsDeviceReady && _transitionDashboardHost)
    {
        for (size_t index = 0; index < _transitionDashboardHost->WidgetCount(); ++index)
        {
            if (IRedXeGpuWidget* widget = _transitionDashboardHost->GpuWidgetAt(index))
                widget->OnDeviceLost();
        }
        _transitionWidgetsDeviceReady = false;
    }
    _gpuWidgetsDeviceReady = false;
    ResetTargetSizes();
}

HRESULT Renderer::Resize(UINT width, UINT height) noexcept
{
    if (! _swapChain)
    {
        return E_UNEXPECTED;
    }

    if (width == 0 || height == 0)
    {
        _width     = 0;
        _height    = 0;
        _suspended = true;
        return S_OK;
    }

    if (width == _width && height == _height && _renderTarget)
    {
        _suspended = false;
        return S_OK;
    }

    const UINT previousWidth  = _width;
    const UINT previousHeight = _height;
    _context->OMSetRenderTargets(0, nullptr, nullptr);
    _renderTarget.reset();
    _width               = 0;
    _height              = 0;
    _suspended           = true;
    const HRESULT result = _swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, kSwapChainFlags);
    if (FAILED(result) && ! IsDeviceLost(result))
    {
        // The failed resize left the original buffers in place. Restore their target when one was active.
        if (previousWidth != 0 && previousHeight != 0)
            (void)CreateRenderTarget(previousWidth, previousHeight);
        return result;
    }

    if (_dockPresentation)
    {
        // The dock resizes to its full bar. A device rebuild uses that size even while the client is the strip.
        _dockWidth  = width;
        _dockHeight = height;
    }
    if (IsDeviceLost(result))
        return RecoverDevice(result);
    ++_swapChainGeneration;

    const HRESULT targetResult = CreateRenderTarget(width, height);
    return IsDeviceLost(targetResult) ? RecoverDevice(targetResult) : targetResult;
}

HRESULT Renderer::RefreshLayout() noexcept
{
    return ! _suspended && _renderTarget ? UpdateCachedViewports() : S_OK;
}

HRESULT Renderer::PrepareWidgets(size_t observedWidget, bool* observedChanged, uint64_t* changedWidgets) noexcept
{
    if (observedChanged)
        *observedChanged = false;
    if (changedWidgets)
        *changedWidgets = 0;
    if (_suspended)
        return S_FALSE;
    // The hidden dock has a grip frame ready to draw without preparing its widgets.
    if (_hostChromeState.dockHidden)
        return S_OK;
    if (! _context || ! _dashboardHost || ! _gpuWidgetsDeviceReady)
        return E_UNEXPECTED;
    bool unbound       = false;
    const auto prepare = [&](DashboardHost* dashboard, const auto& viewports, bool includeRaised) noexcept -> HRESULT
    {
        if (! dashboard)
            return S_OK;
        for (size_t index = 0; index < dashboard->WidgetCount(); ++index)
        {
            IRedXePreparedGpuWidget* widget = dashboard->PreparedGpuWidgetAt(index);
            if (! widget || dashboard->RequiresPlaceholderAt(index))
                continue;
            bool constructionPending = false;
            if (auto* construction = dashboard->ConstructionStateWidgetAt(index))
            {
                RedXeConstructionState state = RedXeConstructionStatePending;
                if (FAILED(construction->GetConstructionState(&state)))
                    continue;
                constructionPending = state == RedXeConstructionStatePending;
            }
            if (! unbound)
            {
                _context->OMSetRenderTargets(0, nullptr, nullptr);
                unbound = true;
            }
            const bool raised          = includeRaised && _raisedOverlay && index == _raisedOverlay->index;
            const D3D11_VIEWPORT& tile = viewports[index];
            const RedXeGpuPreparationContext context{
                sizeof(RedXeGpuPreparationContext),
                _dpi,
                static_cast<uint32_t>(std::max(0.0f, tile.Width) + 0.5f),
                static_cast<uint32_t>(std::max(0.0f, tile.Height) + 0.5f),
                raised ? static_cast<uint32_t>(_raisedOverlay->targetSize.cx > 0 ? _raisedOverlay->targetSize.cx : _raisedOverlay->viewport.Width + 0.5f) : 0U,
                raised ? static_cast<uint32_t>(_raisedOverlay->targetSize.cy > 0 ? _raisedOverlay->targetSize.cy : _raisedOverlay->viewport.Height + 0.5f) : 0U,
                _appearance};
            RuntimePageCallbackContext* const probeContext =
                _pagePreparationProbe && ! constructionPending ? _pagePreparationProbe->Take(dashboard, static_cast<uint32_t>(index)) : nullptr;
            auto* host                            = constructionPending ? &PluginHost::Instance() : nullptr;
            const bool previousConstructionAccess = host && host->ConstructionAccessEnabled();
            if (host)
                host->SetConstructionAccessEnabled(dashboard == _transitionDashboardHost &&
                                                   (tile.TopLeftX >= static_cast<float>(_width) || tile.TopLeftX + tile.Width <= 0));
            const auto restoreConstructionAccess = wil::scope_exit([&]() noexcept
            {
                if (host)
                    host->SetConstructionAccessEnabled(previousConstructionAccess);
            });
            const HRESULT result                 = TraceRuntimePageCallback(
                probeContext, static_cast<uint32_t>(index), RuntimePageCallbackKind::FirstPreparation, [&]() noexcept { return widget->Prepare(&context); });
            if (observedChanged && dashboard == _dashboardHost && index == observedWidget && result == S_OK)
                *observedChanged = true;
            if (changedWidgets && dashboard == _dashboardHost && index < 64 && result == S_OK)
                *changedWidgets |= uint64_t{1} << index;
            if (IsDeviceLost(result))
                return result;
            // Other failures are local to the prepared widget, which suppresses stale input/composition.
        }
        if (_pagePreparationProbe)
        {
            _pagePreparationProbe->Finish(dashboard);
            if (_pagePreparationProbe->Empty())
                _pagePreparationProbe.reset();
        }
        return S_OK;
    };
    HRESULT result = prepare(_dashboardHost, _widgetViewports, true);
    if (SUCCEEDED(result) && ! _raisedOverlay && _transitionWidgetsDeviceReady)
        result = prepare(_transitionDashboardHost, _transitionWidgetViewports, false);
    if (IsDeviceLost(result))
    {
        return RecoverFrame(result);
    }
    return result;
}

HRESULT Renderer::Render(float elapsedSeconds, float deltaSeconds, PresentationOutcome* outcome) noexcept
{
    _lastFramePresentAttempted      = false;
    const auto publishOutcome       = wil::scope_exit([this, outcome]() noexcept
    {
        if (outcome)
        {
            *outcome = _lastPresentationOutcome;
        }
    });
    _lastFrameWidgetCount           = 0;
    _lastFrameSuccessfulWidgetCount = 0;
    _lastFrameChromeQuadCount       = 0;
    if (_suspended)
    {
        _lastPresentationOutcome = PresentationOutcome::Skipped;
        return S_OK;
    }
    if (! _context || ! _swapChain || ! _renderTarget || ! _dashboardHost || ! _gpuWidgetsDeviceReady || ! std::isfinite(elapsedSeconds) ||
        ! std::isfinite(deltaSeconds) || elapsedSeconds < 0.0f || deltaSeconds < 0.0f)
    {
        _lastPresentationOutcome = PresentationOutcome::Failed;
        return E_UNEXPECTED;
    }

    const std::array<float, 4> clearColor   = RgbToClearColor(_dashboardHost->BackgroundRgb());
    ID3D11RenderTargetView* renderTargets[] = {_renderTarget.get()};
    _context->OMSetRenderTargets(1, renderTargets, nullptr);
    _context->ClearRenderTargetView(_renderTarget.get(), clearColor.data());

    if (_hostChromeState.dockHidden)
    {
        // The grip frame of a hidden autohide dock: background plus the host grip strip, no widget draws. The
        // dashboard widgets are not visible and the host blocks after this single frame.
        const HRESULT gripResult =
            _hostChrome.Draw(_context.get(), _renderTarget.get(), _width, _height, _hostChromeState, HostChromePhase::AboveRaised, _lastFrameChromeQuadCount);
        if (IsDeviceLost(gripResult))
        {
            return RecoverFrame(gripResult);
        }
        return PresentFrame();
    }

    const size_t widgetCount = _dashboardHost->WidgetCount();
    uint32_t failedWidgets   = 0;
    const auto drawWidget    = [&](size_t index, const D3D11_VIEWPORT& viewport, uint32_t viewId) noexcept -> HRESULT
    {
        if (viewport.Width < 1.0f || viewport.Height < 1.0f)
        {
            return S_FALSE;
        }
        if (_dashboardHost->RequiresPlaceholderAt(index))
        {
            DrawPlaceholder(viewport);
            return S_FALSE;
        }
        IRedXeGpuWidget* widget = _dashboardHost->GpuWidgetAt(index);
        if (! widget)
        {
            return S_FALSE;
        }

        const RedXeWidgetFrameContext widgetFrame{
            sizeof(RedXeWidgetFrameContext),
            static_cast<UINT>(viewport.Width + 0.5f),
            static_cast<UINT>(viewport.Height + 0.5f),
            _dpi,
            elapsedSeconds,
            deltaSeconds,
        };
        const RedXeGpuFrameContext gpuFrame{
            sizeof(RedXeGpuFrameContext),
            &widgetFrame,
            _context.get(),
            viewport,
            viewId,
        };

        ++_lastFrameWidgetCount;
        FillTileBackground(*_dashboardHost, index, viewport);
        _context->OMSetRenderTargets(1, renderTargets, nullptr);
        _context->RSSetViewports(1, &viewport);
        const HRESULT widgetResult = widget->Render(&gpuFrame);
        if (IsDeviceLost(widgetResult))
        {
            return widgetResult;
        }
        if (FAILED(widgetResult))
        {
            failedWidgets |= uint32_t{1} << index;
            if (index < _lastLoggedRenderFailure.size() && _lastLoggedRenderFailure[index] != widgetResult)
            {
                _lastLoggedRenderFailure[index] = widgetResult;
                OutputDebugStringW(L"A GPU widget failed to render; continuing with remaining widgets.\n");
                (void)RedXeHostLog(PluginHost::Instance().Interface(),
                                   RedXeLogLevelError,
                                   nullptr,
                                   _dashboardHost->WidgetInstanceIdAt(index),
                                   "gpu-render-failed",
                                   "IRedXeGpuWidget::Render failed.",
                                   widgetResult);
            }
            return S_FALSE;
        }
        ++_lastFrameSuccessfulWidgetCount;
#if defined(_DEBUG)
        ValidateWidgetPipelineState(index);
#endif
        return S_OK;
    };

    for (size_t index = 0; index < widgetCount; ++index)
    {
        const HRESULT widgetResult = drawWidget(index, _widgetViewports[index], 0);
        if (IsDeviceLost(widgetResult))
        {
            return RecoverFrame(widgetResult);
        }
    }
    // Raise dim and shadow go under the raised draw so plugin pixels stay undimmed; close control and edge bands go
    // over it. Both phases are host quads in the swap chain, so no child HWND ever sits over the presentation.
    HRESULT chromeResult =
        _hostChrome.Draw(_context.get(), _renderTarget.get(), _width, _height, _hostChromeState, HostChromePhase::BelowRaised, _lastFrameChromeQuadCount);
    if (IsDeviceLost(chromeResult))
    {
        return RecoverFrame(chromeResult);
    }
    if (_raisedOverlay && _raisedOverlay->index < widgetCount && _raisedOverlay->viewport.Width >= 1.0f && _raisedOverlay->viewport.Height >= 1.0f)
    {
        const HRESULT raisedResult = drawWidget(_raisedOverlay->index, _raisedOverlay->viewport, 1);
        if (IsDeviceLost(raisedResult))
        {
            return RecoverFrame(raisedResult);
        }
    }
    chromeResult =
        _hostChrome.Draw(_context.get(), _renderTarget.get(), _width, _height, _hostChromeState, HostChromePhase::AboveRaised, _lastFrameChromeQuadCount);
    if (IsDeviceLost(chromeResult))
    {
        return RecoverFrame(chromeResult);
    }

    // A successful raised draw does not recover a still-failing tile (or vice versa). Clear only instances whose
    // entire drawn frame recovered. The ordinary path has no recovered bits and scans no widget slots.
    uint32_t recovered = _failedWidgetMask & ~failedWidgets;
    while (recovered != 0)
    {
        _lastLoggedRenderFailure[static_cast<size_t>(std::countr_zero(recovered))] = S_OK;
        recovered &= recovered - 1;
    }
    _failedWidgetMask = failedWidgets;

    if (! _raisedOverlay && _transitionDashboardHost && _transitionWidgetsDeviceReady)
    {
        for (size_t index = 0; index < _transitionDashboardHost->WidgetCount(); ++index)
        {
            const D3D11_VIEWPORT& viewport = _transitionWidgetViewports[index];
            if (viewport.Width < 1.0f || viewport.Height < 1.0f)
                continue;
            if (_transitionDashboardHost->RequiresPlaceholderAt(index))
            {
                DrawPlaceholder(viewport);
                continue;
            }
            IRedXeGpuWidget* widget = _transitionDashboardHost->GpuWidgetAt(index);
            if (! widget)
                continue;
            const RedXeWidgetFrameContext widgetFrame{sizeof(RedXeWidgetFrameContext),
                                                      static_cast<UINT>(viewport.Width + 0.5f),
                                                      static_cast<UINT>(viewport.Height + 0.5f),
                                                      _dpi,
                                                      elapsedSeconds,
                                                      deltaSeconds};
            const RedXeGpuFrameContext gpuFrame{sizeof(RedXeGpuFrameContext), &widgetFrame, _context.get(), viewport};
            ++_lastFrameWidgetCount;
            FillTileBackground(*_transitionDashboardHost, index, viewport);
            _context->OMSetRenderTargets(1, renderTargets, nullptr);
            _context->RSSetViewports(1, &viewport);
            const HRESULT widgetResult = widget->Render(&gpuFrame);
            if (IsDeviceLost(widgetResult))
            {
                return RecoverFrame(widgetResult);
            }
            if (SUCCEEDED(widgetResult))
                ++_lastFrameSuccessfulWidgetCount;
            else
                DrawPlaceholder(viewport);
        }
    }

    return PresentFrame();
}

bool Renderer::IsSuspended() const noexcept
{
    return _suspended;
}

size_t Renderer::LastFrameWidgetCount() const noexcept
{
    return _lastFrameWidgetCount;
}

size_t Renderer::LastFrameSuccessfulWidgetCount() const noexcept
{
    return _lastFrameSuccessfulWidgetCount;
}

bool Renderer::HasRaisedOverlay() const noexcept
{
    return _raisedOverlay.has_value();
}

size_t Renderer::RaisedOverlayIndex() const noexcept
{
    return _raisedOverlay ? _raisedOverlay->index : SIZE_MAX;
}

RECT Renderer::RaisedContentRect() const noexcept
{
    return _raisedOverlay ? _raisedOverlay->content : RECT{};
}

HRESULT Renderer::PresentFrame() noexcept
{
    _lastFramePresentAttempted = true;
#if defined(REDXE_HOST_PLUGIN_TESTS)
    _lastPresentResult = _presentResultOverride ? *_presentResultOverride : _swapChain->Present(1, 0);
#else
    _lastPresentResult = _swapChain->Present(1, 0);
#endif
    if (IsDeviceLost(_lastPresentResult))
    {
        return RecoverFrame(_lastPresentResult);
    }
    _lastPresentationOutcome = ClassifyPresentResult(_lastPresentResult);
    if (_lastPresentationOutcome == PresentationOutcome::Completed)
    {
        _recoveryAttempts = 0;
    }
    return _lastPresentResult;
}

HRESULT Renderer::RecoverFrame(HRESULT cause) noexcept
{
    const HRESULT recovery   = RecoverDevice(cause);
    _lastPresentationOutcome = SUCCEEDED(recovery) ? PresentationOutcome::Rebuilt : PresentationOutcome::Failed;
    return SUCCEEDED(recovery) ? S_FALSE : recovery;
}

HRESULT Renderer::RecoverDevice(HRESULT cause) noexcept
{
    constexpr uint32_t maximumAttempts = 3;
    const bool primaryVisible          = _dashboardHost && _dashboardHost->WidgetsVisible();
    const bool transitionVisible       = _transitionDashboardHost && _transitionDashboardHost->WidgetsVisible();
    while (_recoveryAttempts < maximumAttempts)
    {
        ++_recoveryAttempts;
        // A device can be recreated successfully and immediately fail again. Only a successful Present renews the budget.
        if (_recoveryAttempts == maximumAttempts && ! _forceWarp && ! _recoveryWarp)
        {
            _recoveryWarp = true;
            MonitorDiagnostics::Write(RedXeLogLevelWarning, L"Repeated Direct3D device loss; making the final recovery attempt with WARP.");
        }
        else
        {
            MonitorDiagnostics::Write(RedXeLogLevelWarning, L"Direct3D device lost; rebuilding graphics resources.");
        }
        HRESULT result = CreateDeviceResources();
        if (SUCCEEDED(result) && ! _suspended && _dashboardHost)
            result = _dashboardHost->SetWidgetsVisible(primaryVisible);
        if (SUCCEEDED(result) && ! _suspended && _transitionDashboardHost)
            result = _transitionDashboardHost->SetWidgetsVisible(transitionVisible);
        if (! IsDeviceLost(result))
            return result;
        cause = result;
    }
    (void)RedXeHostLog(PluginHost::Instance().Interface(),
                       RedXeLogLevelError,
                       nullptr,
                       nullptr,
                       "device-recovery-exhausted",
                       "Direct3D device loss continued through the recovery budget.",
                       cause);
    return cause;
}

void Renderer::ReleaseDeviceResources() noexcept
{
    // Visibility deactivation drains data and network callbacks before any plugin device state is released.
    if (_dashboardHost)
    {
        (void)_dashboardHost->SetWidgetsVisible(false);
    }
    if (_transitionDashboardHost)
    {
        (void)_transitionDashboardHost->SetWidgetsVisible(false);
    }
    if (_context)
    {
        _context->ClearState();
    }
    NotifyDeviceLost();

    _hostChrome.Release();
    _renderTarget.reset();
    _frameLatencyWaitable.reset();
    _swapChain.reset();
    if (_context)
    {
        // Release the back buffer and swap chain before flushing their deferred destruction.
        _context->Flush();
    }
    _context1.reset();
    _context.reset();
    _device.reset();
    _deviceInfo    = {};
    _deviceMonitor = nullptr;
    _width         = 0;
    _height        = 0;
    _suspended     = true;
}

bool Renderer::IsDeviceLost(HRESULT result) noexcept
{
    return result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET || result == DXGI_ERROR_DEVICE_HUNG ||
           result == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}
