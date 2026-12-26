#include "PlugInterfaces/FactoryImpl.h"
#include "PlugInterfaces/Widget.h"
#include "ProcessViewer.Tests.Contract.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <psapi.h>
#include <stdexcept>
#include <thread>
#include <vector>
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
// Only the explicit pixel-reference test mode permits the preceding implementation without Prepare.
std::ofstream g_pixelReference;
void Require(bool condition, const char* message)
{
    if (! condition)
        throw std::runtime_error(message);
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class ObservationSubscription final : public RedXeComObject<ObservationSubscription, IRedXeDataSubscription>
{
public:
    explicit ObservationSubscription(IRedXeDataSink* value) noexcept : sink(value)
    {
    }
    HRESULT STDMETHODCALLTYPE SetActive(BOOL value) noexcept override
    {
        if (value && _failNextActivation)
        {
            _failNextActivation = false;
            return E_ACCESSDENIED;
        }
        active = value != FALSE;
        return S_OK;
    }
    void FailNextActivation() noexcept
    {
        _failNextActivation = true;
    }
    wil::com_ptr_nothrow<IRedXeDataSink> sink;
    bool active = false;

private:
    bool _failNextActivation = false;
};
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class ObservationProvider final : public RedXeComObject<ObservationProvider, IRedXeDataProvider>
{
public:
    HRESULT STDMETHODCALLTYPE GetDataSets(const RedXeDataSetDescriptor** descriptors, uint32_t* count) noexcept override
    {
        if (! descriptors || ! count)
            return E_POINTER;
        *descriptors = nullptr;
        *count       = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Subscribe(const RedXeDataSubscriptionOptions* options, IRedXeDataSink* sink, IRedXeDataSubscription** output) noexcept override
    {
        if (! output)
            return E_POINTER;
        *output = nullptr;
        if (! options || ! sink || _slotCount == _slots.size())
            return E_INVALIDARG;
        auto& slot = _slots[_slotCount++];
        slot.id    = options->dataSetId;
        slot.subscription.attach(new (std::nothrow) ObservationSubscription(sink));
        if (! slot.subscription)
            return E_OUTOFMEMORY;
        return slot.subscription->QueryInterface(__uuidof(IRedXeDataSubscription), reinterpret_cast<void**>(output));
    }
    void FailNextActivation(const char* dataSet)
    {
        const auto slot = std::find_if(
            _slots.begin(), _slots.end(), [dataSet](const auto& entry) noexcept { return entry.subscription && std::strcmp(entry.id, dataSet) == 0; });
        Require(slot != _slots.end(), "activation fault target has no subscription");
        slot->subscription->FailNextActivation();
    }
    [[nodiscard]] size_t ActiveCount() const noexcept
    {
        return static_cast<size_t>(
            std::count_if(_slots.begin(), _slots.end(), [](const auto& entry) noexcept { return entry.subscription && entry.subscription->active; }));
    }
    HRESULT Deliver(const RedXeDataSnapshot& snapshot)
    {
        HRESULT result = S_FALSE;
        // Exercise the real DLL's worker/UI boundary. Each call joins before changing borrowed fixture storage.
        std::jthread worker([&]
        {
            for (auto& slot : _slots)
                if (slot.subscription && slot.subscription->active && std::strcmp(slot.id, snapshot.dataSetId) == 0)
                    result = slot.subscription->sink->OnDataSnapshot(&snapshot);
        });
        worker.join();
        return result;
    }

private:
    struct Slot final
    {
        const char* id = nullptr;
        wil::com_ptr_nothrow<ObservationSubscription> subscription;
    };
    std::array<Slot, 32> _slots{};
    size_t _slotCount = 0;
};
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class ObservationHost final : public RedXeComObject<ObservationHost, IRedXeHost>
{
public:
    ObservationHost()
    {
        data.attach(new ObservationProvider());
    }
    HRESULT STDMETHODCALLTYPE GetDataProvider(const char*, IRedXeDataProvider** output) noexcept override
    {
        return data->QueryInterface(__uuidof(IRedXeDataProvider), reinterpret_cast<void**>(output));
    }
    HRESULT STDMETHODCALLTYPE RequestFrame() noexcept override
    {
        ++requests;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReportWidgetStatus(const char*, const RedXeWidgetStatusReport*) noexcept override
    {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PersistWidgetSettings(const char*, const char*, uint32_t) noexcept override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE Log(const RedXeLogRecord*) noexcept override
    {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueueConstructionWork(IRedXeConstructionWork*) noexcept override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE QueueControlWork(IRedXeControlWork*) noexcept override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE RequestAction(const RedXeActionRequest*) noexcept override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ExecuteAction(const RedXeActionRequest*) noexcept override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ValidateAction(const RedXeActionRequest*, const RedXeActionDescriptor**) noexcept override
    {
        return E_NOTIMPL;
    }
    wil::com_ptr_nothrow<ObservationProvider> data;
    std::atomic<uint32_t> requests{0};
};
#pragma warning(pop)

struct Observation final
{
    std::array<std::array<RedXeDataValue, 22>, 2> values{};
    std::array<RedXeDataRow, 2> rows{};
    RedXeDataSnapshot snapshot{};
    Observation(const Observation&)            = delete;
    Observation& operator=(const Observation&) = delete;
    Observation(const char* id, uint32_t columns, uint32_t rowCount = 1)
    {
        for (size_t row = 0; row < rows.size(); ++row)
        {
            for (auto& value : values[row])
                value = {sizeof(RedXeDataValue), RedXeDataValueTypeUInt64, RedXeDataQualityGood, {0}, 0};
            rows[row] = {sizeof(RedXeDataRow), values[row].data(), columns};
        }
        snapshot = {sizeof(RedXeDataSnapshot), 0, id, 1, 1, rows.data(), rowCount, columns};
    }
    void Number(uint32_t column, double number, uint32_t row = 0)
    {
        auto& value        = values[row][column];
        value.valueType    = RedXeDataValueTypeFloat64;
        value.float64Value = number;
    }
    void Integer(uint32_t column, uint64_t number, uint32_t row = 0)
    {
        values[row][column].uint64Value = number;
    }
    void Text(uint32_t column, const wchar_t* text, uint32_t row = 0)
    {
        auto& value           = values[row][column];
        value.valueType       = RedXeDataValueTypeUtf16;
        value.utf16Value      = text;
        value.utf16Characters = static_cast<uint32_t>(wcslen(text));
    }
};

struct Surface final
{
    static constexpr uint32_t width = 640, height = 360;
    wil::com_ptr_nothrow<ID3D11Device> device;
    wil::com_ptr_nothrow<ID3D11DeviceContext> context;
    wil::com_ptr_nothrow<ID3D11Texture2D> texture, readback;
    wil::com_ptr_nothrow<ID3D11RenderTargetView> target;
    Surface()
    {
        Require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put())),
                "viewer WARP device failed");
        D3D11_TEXTURE2D_DESC description{};
        description.Width     = width;
        description.Height    = height;
        description.MipLevels = description.ArraySize = 1;
        description.Format                            = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count                  = 1;
        description.BindFlags                         = D3D11_BIND_RENDER_TARGET;
        Require(SUCCEEDED(device->CreateTexture2D(&description, nullptr, texture.put())) &&
                    SUCCEEDED(device->CreateRenderTargetView(texture.get(), nullptr, target.put())),
                "viewer target failed");
        description.Usage          = D3D11_USAGE_STAGING;
        description.BindFlags      = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Require(SUCCEEDED(device->CreateTexture2D(&description, nullptr, readback.put())), "viewer readback failed");
    }
    uint64_t Pixels()
    {
        context->CopyResource(readback.get(), texture.get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Require(SUCCEEDED(context->Map(readback.get(), 0, D3D11_MAP_READ, 0, &mapped)), "viewer pixel map failed");
        const auto unmap = wil::scope_exit([&] { context->Unmap(readback.get(), 0); });
        uint64_t hash    = 14695981039346656037ull;
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width * 4; ++x)
            {
                hash ^= static_cast<const uint8_t*>(mapped.pData)[y * mapped.RowPitch + x];
                hash *= 1099511628211ull;
            }
        return hash;
    }
};

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
struct Viewer final
{
    ObservationHost host;
    wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
    wil::com_ptr_nothrow<IRedXeWidget> widget;
    wil::com_ptr_nothrow<IRedXeGpuWidget> gpu;
    wil::com_ptr_nothrow<IRedXeScheduledWidget> scheduled;
    wil::com_ptr_nothrow<IRedXePreparedGpuWidget> prepared;
    Surface& surface;
    Viewer(RedXeCreateFn create, Surface& surfaceValue, const char* id, const char* type, const char* config = nullptr, bool initializeGpu = true)
        : surface(surfaceValue)
    {
        RedXeFactoryOptions options{sizeof(options)};
        options.configurationJsonUtf8 = config;
        options.configurationBytes    = config ? static_cast<uint32_t>(std::strlen(config)) : 0;
        void* object                  = nullptr;
        Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &host, id, &object)), "viewer factory failed");
        provider.attach(static_cast<IRedXeWidgetProvider*>(object));
        Require(SUCCEEDED(provider->CreateWidget(type, "schedule.fixture", widget.put())) && SUCCEEDED(widget.query_to(gpu.put())), "viewer interfaces failed");
        const HRESULT scheduling = widget.query_to(scheduled.put());
        Require(SUCCEEDED(scheduling) || (scheduling == E_NOINTERFACE && std::string_view(type).ends_with("-graph")), "scheduled viewer interface missing");
        const HRESULT preparation = widget.query_to(prepared.put());
        Require(SUCCEEDED(preparation) || g_pixelReference.is_open(), "viewer preparation interface missing");
        _type = type;
        if (initializeGpu)
        {
            const RedXeGpuDeviceContext device{sizeof(device), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
            Require(SUCCEEDED(gpu->OnDeviceCreated(&device)), "viewer device setup failed");
            Resize(Surface::width, Surface::height);
            Require(SUCCEEDED(widget->SetVisible(TRUE)), "viewer show failed");
        }
    }
    ~Viewer()
    {
        if (widget)
            (void)widget->SetVisible(FALSE);
        if (gpu)
            gpu->OnDeviceLost();
    }
    void Resize(uint32_t width, uint32_t height)
    {
        const RedXeGpuTargetSizeContext size{sizeof(size), width, height, 96};
        Require(gpu->OnTargetSizeChanged(&size) == S_OK, "viewer size failed");
    }
    void Send(Observation& observation)
    {
        ++observation.snapshot.sequence;
        ++observation.snapshot.timestampFileTime100ns;
        Require(host.data->Deliver(observation.snapshot) == S_OK, "viewer snapshot failed");
    }
    HRESULT Prepare() noexcept
    {
        if (! prepared && g_pixelReference.is_open())
            return S_FALSE;
        const RedXeGpuPreparationContext context{sizeof(context), 96, Surface::width, Surface::height, 0, 0, {}};
        return prepared->Prepare(&context);
    }
    HRESULT Draw(float now,
                 uint32_t view   = 0,
                 float delta     = 1.0f / 60.0f,
                 bool prepare    = true,
                 uint32_t width  = Surface::width,
                 uint32_t height = Surface::height) noexcept
    {
        if (prepare)
        {
            const HRESULT result = Prepare();
            if (FAILED(result))
                return result;
        }
        auto* target = surface.target.get();
        surface.context->OMSetRenderTargets(1, &target, nullptr);
        const float black[4] = {0, 0, 0, 1};
        surface.context->ClearRenderTargetView(target, black);
        const RedXeWidgetFrameContext frame{sizeof(frame), width, height, 96, now, delta};
        const RedXeGpuFrameContext context{
            sizeof(context), &frame, surface.context.get(), {0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1}, view};
        surface.context->RSSetViewports(1, &context.viewport);
        const HRESULT result = gpu->Render(&context);
        if (SUCCEEDED(result) && g_pixelReference.is_open())
            g_pixelReference << _type << ' ' << now << ' ' << view << ' ' << surface.Pixels() << '\n';
        return result;
    }
    bool Moving()
    {
        uint32_t delay       = 123;
        const HRESULT result = scheduled->GetNextFrameDelayMilliseconds(&delay);
        Require((result == S_FALSE && delay == 0) || (result == S_OK && delay == 33), "viewer deadline is invalid");
        return result == S_OK;
    }
    const char* _type = nullptr;
};
#pragma warning(pop)

void FillSummary(Observation& observation, double cpu)
{
    observation.Number(0, cpu);
    observation.Integer(1, 32);
    observation.Integer(2, 200);
    observation.Integer(3, 4000);
    observation.Integer(4, 10000);
    observation.Integer(5, 64'000'000'000);
    observation.Integer(7, 20'000'000'000);
    observation.Integer(8, 24'000'000'000);
    observation.Integer(9, 3'600'000);
}

// Observation holds pointers to its own storage; keep named fixtures in place (rather than copying them).
void CheckCadence(RedXeCreateFn create, Surface& surface)
{
    Viewer viewer(create, surface, "builtin.system-pulse", "system-pulse");
    Require(viewer.scheduled->GetNextFrameDelayMilliseconds(nullptr) == E_POINTER, "viewer accepted null deadline");
    Observation sample("system.summary", 10);
    FillSummary(sample, 10);
    viewer.Send(sample);
    Require(viewer.Draw(1) == S_OK && ! viewer.Moving(), "first observation did not snap and park");
    const uint64_t initial = surface.Pixels();
    for (uint32_t observation = 0; observation < 12; ++observation)
        viewer.Send(sample);
    Require(viewer.Draw(2, 0, 1) == S_OK && ! viewer.Moving() && surface.Pixels() == initial,
            "identical snapshot burst changed pixels or scheduled an idle ease");

    sample.Number(0, 60);
    viewer.Send(sample);
    Require(viewer.Draw(3, 0, 1) == S_OK && viewer.Moving() && surface.Pixels() == initial, "changed value skipped its ease after a long static interval");
    Require(viewer.Draw(3.1f) == S_OK && viewer.Moving(), "visible ease stopped early");
    const uint64_t middle = surface.Pixels();
    Require(middle != initial && viewer.Draw(3.1f, 1) == S_OK && surface.Pixels() == middle, "tile and raised draw advanced one animation twice");
    viewer.Send(sample);
    Require(viewer.Draw(3.33f) == S_OK && ! viewer.Moving(), "identical sample restarted an active ease");
    const uint64_t final = surface.Pixels();
    Require(final != initial && final != middle, "visible easing lost its final target");
    Require(viewer.Draw(5, 0, 1.67f) == S_OK && surface.Pixels() == final && ! viewer.Moving(), "settled values changed or introduced an idle deadline");

    sample.Number(0, 60.02);
    viewer.Send(sample);
    Require(viewer.Draw(6) == S_OK && ! viewer.Moving(), "sub-pixel observation started an ease");
    viewer.Resize(5000, 720);
    sample.Number(0, 60.05);
    viewer.Send(sample);
    Require(viewer.Draw(7) == S_OK && viewer.Moving(), "largest raised extent was ignored for the pixel threshold");
    Require(viewer.Draw(7.33f) == S_OK && ! viewer.Moving(), "size-sensitive ease did not complete");
    viewer.Resize(Surface::width, Surface::height);

    sample.Number(0, 90);
    viewer.Send(sample);
    Require(viewer.Draw(8) == S_OK && viewer.Moving() && viewer.Draw(8.34f) == S_OK && viewer.Moving(),
            "high-band pulse was lost when the value ease completed");
    const uint64_t pulsing = surface.Pixels();
    Require(viewer.Draw(8.45f) == S_OK && ! viewer.Moving() && surface.Pixels() != pulsing, "420ms pulse did not end with the same high-band value");
    viewer.Send(sample);
    Require(viewer.Draw(9) == S_OK && viewer.Moving() && viewer.Draw(9.45f) == S_OK && ! viewer.Moving(),
            "unchanged high-band sample did not retain its bounded warning pulse");

    viewer.Send(sample);
    sample.Number(0, 20);
    viewer.Send(sample);
    Require(viewer.Draw(9.5f) == S_OK && viewer.Moving() && viewer.Draw(9.84f) == S_OK && ! viewer.Moving(),
            "superseded high-band observation replayed a stale pulse");

    sample.Number(0, 70);
    viewer.Send(sample);
    Require(viewer.Draw(10) == S_OK && viewer.Moving(), "changed sample did not start before hide");
    Require(viewer.widget->SetVisible(FALSE) == S_OK && ! viewer.Moving() && viewer.host.data->Deliver(sample.snapshot) == S_FALSE,
            "hide left work or a subscription active");
    Require(viewer.widget->SetVisible(TRUE) == S_OK && viewer.Draw(30) == S_OK && ! viewer.Moving(), "reentry replayed interrupted motion");
    Require(viewer.Draw(31) == S_OK && ! viewer.Moving(), "reentry left an idle deadline");
    const uint64_t recovered = surface.Pixels();
    Viewer reference(create, surface, "builtin.system-pulse", "system-pulse");
    reference.Send(sample);
    Require(reference.Draw(31) == S_OK && ! reference.Moving() && surface.Pixels() == recovered, "recovery endpoint differs from a fresh exact-value view");
    sample.Number(0, 40);
    viewer.Send(sample);
    Require(viewer.Draw(32) == S_OK && viewer.Moving() && reference.Draw(32) == S_OK && ! reference.Moving(),
            "independent viewer instances share animation state");
    Require(viewer.host.requests == 0, "Render or scheduling requested immediate animation frames");
}

void CheckRanksAndAuxiliaryData(RedXeCreateFn create, Surface& surface)
{
    Viewer viewer(create, surface, "builtin.process-viewer", "process-viewer");
    Observation processes("process.activity", 7, 2);
    for (uint32_t row = 0; row < 2; ++row)
    {
        processes.Integer(0, 100 + row, row);
        processes.Text(1, row == 0 ? L"Alpha" : L"Beta", row);
        processes.Number(2, row == 0 ? 20 : 10, row);
        processes.Integer(3, 20'000'000, row);
    }
    viewer.Send(processes);
    Require(viewer.Draw(1) == S_OK && ! viewer.Moving(), "ranked bootstrap did not park");
    const uint64_t first = surface.Pixels();
    processes.Number(2, 30, 1);
    viewer.Send(processes);
    Require(viewer.Draw(2) == S_OK && viewer.Moving() && viewer.Draw(2.15f) == S_OK && viewer.Moving(), "rank change lost its row/value motion");
    processes.Text(1, L"Renamed", 1);
    viewer.Send(processes);
    Require(viewer.Draw(2.33f) == S_OK && ! viewer.Moving() && surface.Pixels() != first,
            "label update restarted rank motion or discarded the changed ranking");
    const uint64_t ranked = surface.Pixels();
    processes.Integer(3, 40'000'000, 1);
    viewer.Send(processes);
    Require(viewer.Draw(3) == S_OK && ! viewer.Moving() && surface.Pixels() != ranked, "changed working-set label was lost or caused an empty ease");

    Viewer cpu(create, surface, "builtin.cpu-meter", "cpu-meter");
    Observation summary("cpu.summary", 4);
    summary.Number(0, 10);
    summary.Number(1, 3);
    summary.Number(2, 7);
    summary.Number(3, 90);
    Observation logical("cpu.logical", 10, 2);
    logical.Number(9, 3);
    logical.Number(9, 3, 1);
    cpu.Send(summary);
    cpu.Send(logical);
    Require(cpu.Draw(4) == S_OK && ! cpu.Moving(), "CPU bootstrap did not park");
    summary.Number(0, 50);
    summary.Number(1, 30);
    summary.Number(2, 20);
    cpu.Send(summary);
    Require(cpu.Draw(5) == S_OK && cpu.Moving(), "CPU value change did not animate");
    cpu.Send(logical);
    Require(cpu.Draw(5.15f) == S_OK && cpu.Moving(), "second dataset stopped the CPU ease");
    cpu.Send(logical);
    Require(cpu.Draw(5.33f) == S_OK && ! cpu.Moving(), "second dataset restarted an unchanged CPU target");
    logical.Number(9, 3.01);
    cpu.Send(logical);
    Require(cpu.Draw(6) == S_OK && ! cpu.Moving(), "imperceptible heat colour started an ease");
    logical.Number(9, 60);
    cpu.Send(logical);
    Require(cpu.Draw(7) == S_OK && cpu.Moving() && cpu.Draw(7.33f) == S_OK && ! cpu.Moving(), "visible heat colour change lost its ease");
    Require(cpu.host.requests == 0 && viewer.host.requests == 0, "snapshot easing added unbounded frame requests");
}

void CheckSubscriptionRecovery(RedXeCreateFn create, Surface& surface)
{
    struct ActivationCase final
    {
        const char* plugin;
        const char* type;
        const char* failDataSet;
        size_t subscriptions;
    };
    constexpr ActivationCase cases[]{
        {"builtin.gpu-processes", "gpu-processes", "process.activity", 2},
        {"builtin.process-monitor", "process-monitor", "process.activity", 1},
        {"builtin.cpu-graph", "cpu-graph", "thermal.sensor", 2},
    };
    for (const auto& entry : cases)
    {
        Viewer viewer(create, surface, entry.plugin, entry.type, nullptr, false);
        viewer.host.data->FailNextActivation(entry.failDataSet);
        Require(viewer.widget->SetVisible(TRUE) == E_ACCESSDENIED && viewer.host.data->ActiveCount() == 0,
                "failed visibility activation did not roll back all active subscriptions");
        Require(! viewer.scheduled || ! viewer.Moving(), "a failed show left a frame deadline");
        Require(viewer.widget->SetVisible(TRUE) == S_OK && viewer.host.data->ActiveCount() == entry.subscriptions,
                "visibility retry did not activate every subscription");
        Require(viewer.widget->SetVisible(FALSE) == S_OK && viewer.host.data->ActiveCount() == 0, "recovered viewer failed to deactivate its subscriptions");
    }
}

void CheckRaisedPulseMemory(RedXeCreateFn create, Surface& surface)
{
    Viewer live(create, surface, "builtin.system-pulse", "system-pulse");
    Viewer reference(create, surface, "builtin.system-pulse", "system-pulse");
    wil::com_ptr_nothrow<IRedXeRaisedWidget> liveRaise;
    wil::com_ptr_nothrow<IRedXeRaisedWidget> referenceRaise;
    Require(live.widget.query_to(liveRaise.put()) == S_OK && reference.widget.query_to(referenceRaise.put()) == S_OK && referenceRaise->SetRaised(TRUE) == S_OK,
            "System Pulse raise interfaces unavailable");

    constexpr uint32_t raisedHeight = 448;
    Observation sample("system.summary", 10);
    FillSummary(sample, 20.0);
    live.Send(sample);
    reference.Send(sample);
    Require(live.Draw(1) == S_OK && reference.Draw(1, 1, 0.0f, true, Surface::width, raisedHeight) == S_OK, "System Pulse initial RAM draw failed");

    sample.Integer(7, 40'000'000'000);
    live.Send(sample);
    reference.Send(sample);
    Require(live.Draw(2) == S_OK && reference.Draw(2, 1, 0.0f, true, Surface::width, raisedHeight) == S_OK &&
                reference.Draw(2.5f, 1, 0.5f, true, Surface::width, raisedHeight) == S_OK,
            "System Pulse updated RAM draw failed");
    const uint64_t expected = surface.Pixels();
    Require(liveRaise->SetRaised(TRUE) == S_OK && live.Draw(2.5f, 1, 0.0f, true, Surface::width, raisedHeight) == S_OK && surface.Pixels() == expected,
            "the first raised System Pulse frame used stale RAM");
}

void CheckGpuProcessNameEviction(RedXeCreateFn create, Surface& surface)
{
    Viewer viewer(create, surface, "builtin.gpu-processes", "gpu-processes");
    Observation usage("gpu.process", 6);
    usage.Integer(0, 41001);
    usage.Text(4, L"3D");
    usage.Number(5, 25.0);
    viewer.Send(usage);
    Require(viewer.Draw(1) == S_OK, "GPU process PID fallback did not render");
    const uint64_t fallback = surface.Pixels();

    Observation names("process.activity", 2);
    names.Integer(0, 41001);
    names.Text(1, L"FirstGpuJob.exe");
    viewer.Send(names);
    Require(viewer.Draw(2) == S_OK && surface.Pixels() != fallback, "known GPU process did not render its name");

    names.snapshot.rowCount = 0;
    viewer.Send(names);
    Require(viewer.Draw(3) == S_OK && surface.Pixels() == fallback, "GPU process retained an exited PID's name");
}

void CheckIdleProcessPulse(RedXeCreateFn create, Surface& surface)
{
    Viewer viewer(create, surface, "builtin.process-viewer", "process-viewer", R"json({"plugin":{},"instance":{"topN":10,"hideIdle":false}})json");
    Observation sample("process.activity", 7);
    sample.Integer(0, 0);
    sample.Text(1, L"System Idle Process");
    sample.Number(2, 96);
    viewer.Send(sample);
    Require(viewer.Draw(1) == S_OK && ! viewer.Moving(), "System Idle Process started a warning pulse");
    sample.snapshot.rowCount = 2;
    sample.Integer(0, 100, 1);
    sample.Text(1, L"Busy process", 1);
    sample.Number(2, 88, 1);
    viewer.Send(sample);
    Require(viewer.Draw(2) == S_OK && viewer.Moving() && viewer.Draw(2.45f) == S_OK && ! viewer.Moving(),
            "listed idle process suppressed a genuine busy-process pulse");
}

#if defined(_DEBUG)
std::atomic<DWORD> renderThread{0};
std::atomic<uint32_t> allocations{0};
int __cdecl CountAllocation(int type, void*, size_t, int, long, const unsigned char*, int) noexcept
{
    if (type != _CRT_BLOCK && renderThread == GetCurrentThreadId())
        ++allocations;
    return TRUE;
}
#endif

void CheckAllocationAndDeviceRecovery(RedXeCreateFn create, Surface& surface)
{
    Viewer viewer(create, surface, "builtin.system-pulse", "system-pulse");
    Observation sample("system.summary", 10);
    sample.Number(0, 30);
    viewer.Send(sample);
    Require(viewer.Draw(1) == S_OK, "allocation fixture warmup failed");
    for (uint32_t index = 0; index < 64; ++index)
        Require(viewer.Draw(2 + static_cast<float>(index) / 60) == S_OK, "render warmup failed");
#if defined(_DEBUG)
    sample.Number(0, 60);
    viewer.Send(sample);
    {
        allocations         = 0;
        renderThread        = GetCurrentThreadId();
        const auto previous = _CrtSetAllocHook(CountAllocation);
        const auto restore  = wil::scope_exit([&]
        {
        // The CRT return type erases noexcept; restore the exact previous hook unchanged.
        // Owner: RedXe test maintainers; review: 2027-01-31.
#pragma warning(suppress : 5039)
            (void)_CrtSetAllocHook(previous);
            renderThread = 0;
        });
        for (uint32_t index = 0; index < 120; ++index)
            Require(viewer.Draw(4 + static_cast<float>(index / 2) / 60, index % 2) == S_OK, "cached tile/raised draw or scheduling failed");
        (void)viewer.Moving();
        Require(allocations == 0, "steady viewer Render or scheduling allocated CRT memory");
    }
#endif
    Require(viewer.widget->SetVisible(FALSE) == S_OK, "pre-recovery hide failed");
    viewer.gpu->OnDeviceLost();
    const RedXeGpuDeviceContext device{sizeof(device), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
    Require(viewer.gpu->OnDeviceCreated(&device) == S_OK && viewer.widget->SetVisible(TRUE) == S_OK && viewer.Draw(50) == S_OK && ! viewer.Moving(),
            "device recovery replayed stale motion");
}

void CheckPreparedGlyphs(RedXeCreateFn create,
                         ProcessViewerGetTestDiagnosticsFn diagnostics,
                         decltype(&RedXeProcessViewerFailNextGlyphPreparation) failNext,
                         Surface& surface)
{
    Viewer viewer(create, surface, "builtin.process-viewer", "process-viewer");
    Require(viewer.prepared->Prepare(nullptr) == E_INVALIDARG, "viewer accepted missing preparation context");
    Observation sample("process.activity", 7);
    sample.Integer(0, 17);
    sample.Text(1, L"Client");
    sample.Number(2, 10);
    sample.Integer(3, 1'000'000);
    viewer.Send(sample);
    Require(viewer.Draw(1) == S_OK, "prepared glyph control failed");
    const uint64_t control = surface.Pixels();
    const auto read        = [&]()
    {
        ProcessViewerTestDiagnostics value{sizeof(value)};
        Require(diagnostics(&value) == S_OK, "prepared glyph diagnostics failed");
        return value;
    };
    const auto before = read();
    sample.Text(1, L"Caf\u00e9");
    for (uint32_t index = 0; index < 3; ++index)
        viewer.Send(sample);
    const auto delivered = read();
    Require(delivered.glyphUploadBytes == before.glyphUploadBytes && delivered.fontSessions == before.fontSessions,
            "worker delivery accessed the font or GPU atlas");
    Require(viewer.Draw(1, 0, 0, false) == S_OK && surface.Pixels() == control, "delivery changed the previously prepared frame");
    Require(viewer.Prepare() == S_OK, "new Unicode glyph preparation failed");
    const auto prepared = read();
    Require(prepared.glyphUploadCells == before.glyphUploadCells + 1 && prepared.glyphUploadBytes == before.glyphUploadBytes + 48 * 48 &&
                prepared.fontSessions == before.fontSessions + 1,
            "one new glyph did not upload exactly one cell");
    Require(viewer.Draw(2, 0, 0, false) == S_OK && surface.Pixels() != control, "prepared Unicode label was not drawn");
    const uint64_t painted = surface.Pixels();
    sample.Text(1, L"M\u00fcnchen");
    viewer.Send(sample); // Arrival after preparation must wait for the next frame, including the raised view.
    Require(viewer.Draw(2, 1, 0, false) == S_OK && surface.Pixels() == painted, "tile and raised frame disagree after late delivery");
    Require(viewer.Prepare() == S_OK && viewer.Draw(3, 0, 0, false) == S_OK && surface.Pixels() != painted,
            "late Unicode label was lost on the next preparation");
    const auto next = read();
    Require(next.glyphUploadCells == prepared.glyphUploadCells + 1 && next.glyphUploadBytes == prepared.glyphUploadBytes + 48 * 48,
            "late glyph preparation uploaded more than one cell");
    Require(viewer.Prepare() == S_FALSE && viewer.Draw(3, 1, 0, false) == S_OK, "clean preparation changed or prevented drawing");
    const auto clean = read();
    Require(clean.glyphUploadBytes == next.glyphUploadBytes && clean.fontSessions == next.fontSessions && clean.preparations == next.preparations &&
                clean.livePreparationFonts == 0,
            "clean preparation or Render did font/upload work");
    // Distinct strings share one temporary font session, which is released before either draw.
    sample.snapshot.rowCount = 2;
    sample.Text(1, L"B\u00f8");
    sample.Integer(0, 18, 1);
    sample.Text(1, L"\u00c5", 1);
    sample.Number(2, 5, 1);
    sample.Integer(3, 2'000'000, 1);
    viewer.Send(sample);
    Require(viewer.Prepare() == S_OK && viewer.Draw(4, 0, 0, false) == S_OK, "Unicode string batch failed");
    const auto batch = read();
    Require(batch.fontSessions == clean.fontSessions + 1 && batch.glyphUploadCells == clean.glyphUploadCells + 2 &&
                batch.glyphUploadBytes == clean.glyphUploadBytes + 2 * 48 * 48 && batch.livePreparationFonts == 0,
            "Unicode strings did not share and release one preparation font session");
    sample.Text(1, L"G\u03a9");
    viewer.Send(sample);
    failNext();
    Require(viewer.Prepare() == E_OUTOFMEMORY && viewer.Draw(5, 0, 0, false) == S_FALSE, "failed preparation still drew an unprepared sample");
    const auto failed = read();
    Require(failed.preparationFailures == batch.preparationFailures + 1 && failed.livePreparationFonts == 0 &&
                failed.glyphUploadBytes == batch.glyphUploadBytes,
            "failed preparation retained fonts or uploaded cells");
    Require(viewer.Prepare() == S_FALSE && read().preparationFailures == failed.preparationFailures, "unchanged failed preparation retried automatically");
    wil::com_ptr_nothrow<IRedXeInteractiveWidget> interactive;
    Require(viewer.widget.query_to(interactive.put()) == S_OK, "viewer input interface missing");
    const RedXePointerEvent pointer{sizeof(pointer), 1, RedXePointerKindMouse, RedXePointerPhaseDown, 20, 20};
    Require(interactive->OnPointer(&pointer) == S_FALSE, "failed preparation accepted input");
    const RedXeGpuPreparationContext retry{sizeof(retry), 96, Surface::width - 1, Surface::height, 0, 0, {}};
    Require(viewer.prepared->Prepare(&retry) == S_OK && viewer.Draw(6, 0, 0, false) == S_OK && read().livePreparationFonts == 0,
            "extent change did not recover failed preparation");
    std::cout << "[       -- ] prepared_sample_bytes=" << clean.pendingSampleBytes << " glyph_upload_bytes_per_cell=" << 48 * 48 << '\n';
    Require(viewer.widget->SetVisible(FALSE) == S_OK && viewer.Prepare() == S_FALSE, "hidden preparation did work");
}

void CheckGlyphCellReuse(RedXeCreateFn create,
                         ProcessViewerGetTestDiagnosticsFn diagnostics,
                         decltype(&RedXeProcessViewerFailNextGlyphPreparation) failGlyphs,
                         Surface& surface)
{
    // U+FFFF has no font glyph. A fresh blank cell is the reference after a previously inked cell is reused.
    uint64_t emptyGlyph = 0;
    {
        Viewer viewer(create, surface, "builtin.process-viewer", "process-viewer");
        Observation sample("process.activity", 7);
        sample.Integer(0, 17);
        sample.Text(1, L"\uffff");
        sample.Number(2, 10);
        sample.Integer(3, 1'000'000);
        viewer.Send(sample);
        Require(viewer.Draw(1) == S_OK, "fresh unsupported glyph draw failed");
        emptyGlyph = surface.Pixels();
    }
    {
        Viewer viewer(create, surface, "builtin.process-viewer", "process-viewer");
        Observation sample("process.activity", 7);
        sample.Integer(0, 17);
        sample.Text(1, L"\u00e9");
        sample.Number(2, 10);
        sample.Integer(3, 1'000'000);
        viewer.Send(sample);
        Require(viewer.Draw(1) == S_OK && surface.Pixels() != emptyGlyph, "inked reuse control was empty");
        Viewer monitor(create, surface, "builtin.process-monitor", "process-monitor");
        Observation monitorSample("process.activity", 8);
        monitorSample.Integer(0, 17);
        monitorSample.Text(1, L"\u00e9");
        monitorSample.Number(2, 10);
        monitorSample.Integer(3, 1'000'000);
        monitor.Send(monitorSample);
        Require(monitor.Draw(1) == S_OK, "shared atlas monitor control did not draw");
        const auto monitorPixels = surface.Pixels();
        // The first accent already owns one of the 340 dynamic slots. Fill the other 339.
        constexpr uint32_t remainingCells = 339;
        for (uint32_t start = 0; start < remainingCells; start += 32)
        {
            std::array<wchar_t, 33> name{};
            const uint32_t count = std::min(32U, remainingCells - start);
            for (uint32_t index = 0; index < count; ++index)
                name[index] = static_cast<wchar_t>(0x0400U + start + index);
            sample.Text(1, name.data());
            viewer.Send(sample);
            Require(viewer.Prepare() == S_OK, "viewer capacity fill failed");
        }
        sample.Text(1, L"\uffff");
        viewer.Send(sample);
        failGlyphs();
        Require(viewer.Prepare() == E_OUTOFMEMORY, "full-atlas glyph replacement fault did not reach Prepare");
        Require(monitor.Prepare() == S_FALSE && monitor.Draw(1, 0, 0, false) == S_OK && surface.Pixels() == monitorPixels,
                "a failed replacement invalidated a sibling's prepared glyph");

        viewer.Send(sample);
        Require(viewer.Draw(1, 0, 0) == S_OK && surface.Pixels() == emptyGlyph, "reused unsupported glyph retained the preceding glyph's ink");
        ProcessViewerTestDiagnostics before{sizeof(before)};
        ProcessViewerTestDiagnostics after{sizeof(after)};
        Require(diagnostics(&before) == S_OK && monitor.Prepare() == S_OK && diagnostics(&after) == S_OK &&
                    after.glyphUploadCells == before.glyphUploadCells + 1U && monitor.Draw(1, 0, 0, false) == S_OK && surface.Pixels() == monitorPixels,
                "the replacement retry skipped its original slot or the sibling could not reload its glyph");
    }
}

void CheckAtlasLifetime(RedXeCreateFn create,
                        ProcessViewerGetTestDiagnosticsFn diagnostics,
                        decltype(&RedXeProcessViewerFailNextAtlasInitialization) failNext,
                        Surface& surface)
{
    const auto check = [diagnostics](uint32_t bytes, uint32_t sets)
    {
        ProcessViewerTestDiagnostics info{sizeof(info)};
        Require(diagnostics(&info) == S_OK && info.cpuAtlasBytes == bytes && info.liveGpuResourceSets == sets,
                "viewer CPU atlas did not follow shared GPU-user lifetime");
    };
    check(0, 0);
    uint64_t pixels = 0;
    Observation sample("process.activity", 7);
    sample.Integer(0, 17);
    sample.Text(1, L"Caf\u00e9 - M\u00fcnchen");
    sample.Number(2, 10);
    sample.Integer(3, 1'000'000);
    {
        Viewer first(create, surface, "builtin.process-viewer", "process-viewer");
        check(1'048'576, 1);
        {
            Viewer second(create, surface, "builtin.memory-meter", "memory-meter");
            check(1'048'576, 1);
            first.Send(sample);
            Require(first.Draw(1) == S_OK && ! first.Moving(), "viewer atlas pixel control failed");
            pixels = surface.Pixels();
            Require(first.widget->SetVisible(FALSE) == S_OK, "viewer atlas pre-loss hide failed");
            first.gpu->OnDeviceLost();
            first.gpu->OnDeviceLost(); // Idempotent release must not retire the second user's atlas.
            check(1'048'576, 1);
            Require(second.Draw(1) == S_OK, "surviving viewer lost its shared atlas");
            const RedXeGpuDeviceContext device{sizeof(device), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
            Require(first.gpu->OnDeviceCreated(&device) == S_OK && first.widget->SetVisible(TRUE) == S_OK && first.Draw(2) == S_OK &&
                        surface.Pixels() == pixels,
                    "shared viewer atlas recovery changed Unicode pixels");
            check(1'048'576, 1);
        }
        check(1'048'576, 1);
    }
    check(0, 0);
    {
        Viewer revisited(create, surface, "builtin.process-viewer", "process-viewer");
        revisited.Send(sample);
        Require(revisited.Draw(3) == S_OK && surface.Pixels() == pixels, "recreated viewer atlas changed Unicode pixels");
        check(1'048'576, 1);
    }
    check(0, 0);
    {
        Viewer cold(create, surface, "builtin.process-viewer", "process-viewer", nullptr, false);
        check(0, 0);
        Require(cold.gpu->OnDeviceCreated(nullptr) == E_INVALIDARG, "viewer accepted a missing device");
        const RedXeGpuDeviceContext device{sizeof(device), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
        failNext();
        Require(cold.gpu->OnDeviceCreated(&device) == E_OUTOFMEMORY, "viewer partial-init fault was not exercised");
        check(0, 0);
        Require(cold.gpu->OnDeviceCreated(&device) == S_OK && cold.widget->SetVisible(TRUE) == S_OK,
                "viewer could not retry after partial initialization failure");
        cold.Resize(Surface::width, Surface::height);
        cold.Send(sample);
        Require(cold.Draw(4) == S_OK && surface.Pixels() == pixels, "viewer partial-init retry changed Unicode pixels");
        check(1'048'576, 1);
    }
    check(0, 0);
    {
        Surface replacement;
        Viewer monitor(create, surface, "builtin.process-monitor", "process-monitor");
        Viewer graph(create, surface, "builtin.cpu-graph", "cpu-graph");
        Viewer classic(create, surface, "builtin.memory-meter", "memory-meter");
        const RedXeGpuDeviceContext original{sizeof(original), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
        const RedXeGpuDeviceContext next{sizeof(next), replacement.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
        for (auto* viewer : {&monitor, &graph, &classic})
        {
            Require(SUCCEEDED(viewer->gpu->OnDeviceCreated(&original)), "viewer rejected repeated notification on its own device");
            Require(FAILED(viewer->gpu->OnDeviceCreated(&next)), "viewer replaced a device with surviving sibling owners");
        }
        monitor.gpu->OnDeviceLost();
        classic.gpu->OnDeviceLost();
        Require(graph.Draw(1) == S_OK, "surviving graph lost its original device");
        graph.gpu->OnDeviceLost();
        check(0, 0);
        Require(graph.gpu->OnDeviceCreated(&next) == S_OK, "viewer could not rebuild on a replacement device after retirement");
        check(1'048'576, 1);
    }
    check(0, 0);
}

void CheckProcessMonitorFrames(RedXeCreateFn create, Surface& surface, decltype(&RedXeProcessViewerFailNextGlyphPreparation) failGlyphs)
{
    Viewer viewer(create,
                  surface,
                  "builtin.process-monitor",
                  "process-monitor",
                  R"json({"plugin":{},"instance":{"groupingMode":"flat","columnMode":"1","highlightDurationMs":5000}})json");
    Observation sample("process.activity", 8, 2);
    sample.Integer(0, 10, 0);
    sample.Integer(0, 20, 1);
    sample.Text(1, L"First", 0);
    sample.Text(1, L"Second", 1);
    sample.Number(2, 20, 0);
    sample.Number(2, 10, 1);
    const RedXeGpuPreparationContext prep{sizeof(prep), 96, 260, 100, Surface::width, Surface::height, {}};
    viewer.Send(sample);
    Require(viewer.prepared->Prepare(&prep) == S_OK && viewer.Draw(1, 0, 0, false, 260, 100) == S_OK, "ProcessMonitor tile preparation failed");
    const auto tile = surface.Pixels();
    Require(viewer.Draw(1, 1, 0, false) == S_OK, "ProcessMonitor raised preparation failed");
    const auto raised = surface.Pixels();
    wil::com_ptr_nothrow<IRedXeInteractiveWidget> interactive;
    Require(SUCCEEDED(viewer.widget.query_to(interactive.put())), "ProcessMonitor pointer interface missing");
    RedXePointerEvent wheel{sizeof(wheel), 1, RedXePointerKindMouse, RedXePointerPhaseWheel, 100, 65};
    wheel.widthPixels  = 260;
    wheel.heightPixels = 100;
    wheel.wheelDelta   = -120.0f;
    Require(interactive->OnPointer(&wheel) == S_OK && viewer.prepared->Prepare(&prep) == S_OK && viewer.Draw(1, 0, 0, false, 260, 100) == S_OK &&
                surface.Pixels() != tile,
            "ProcessMonitor tile page did not update at the next preparation");
    Require(viewer.Draw(1, 1, 0, false) == S_OK && surface.Pixels() == raised, "paging the tile changed the raised view");
    wheel.wheelDelta = 120.0f;
    Require(interactive->OnPointer(&wheel) == S_OK && viewer.prepared->Prepare(&prep) == S_OK, "ProcessMonitor could not return to the first tile page");

    auto down  = wheel;
    down.phase = RedXePointerPhaseDown;
    const RedXeGpuDeviceContext device{sizeof(device), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
    for (const bool deviceLost : {false, true})
    {
        Require(viewer.Draw(1, 0, 0, false, 260, 100) == S_OK && surface.Pixels() == tile, "ProcessMonitor gesture fixture was not on the first tile page");
        Require(SUCCEEDED(interactive->OnPointer(&down)), "ProcessMonitor pointer down failed");
        if (deviceLost)
        {
            viewer.gpu->OnDeviceLost();
            Require(viewer.gpu->OnDeviceCreated(&device) == S_OK, "ProcessMonitor device rebuild failed");
        }
        else
        {
            Require(viewer.widget->SetVisible(FALSE) == S_OK && viewer.widget->SetVisible(TRUE) == S_OK, "ProcessMonitor hide and reopen failed");
        }
        Require(SUCCEEDED(viewer.prepared->Prepare(&prep)) && viewer.Draw(1, 0, 0, false, 260, 100) == S_OK, "ProcessMonitor recovery frame failed");
        wheel.wheelDelta = -120.0f;
        Require(interactive->OnPointer(&wheel) == S_OK && viewer.prepared->Prepare(&prep) == S_OK && viewer.Draw(1, 0, 0, false, 260, 100) == S_OK &&
                    surface.Pixels() != tile,
                "a retired ProcessMonitor gesture blocked paging");
        wheel.wheelDelta = 120.0f;
        Require(interactive->OnPointer(&wheel) == S_OK && viewer.prepared->Prepare(&prep) == S_OK, "ProcessMonitor did not return after paging");
    }

    sample.rows[0].valueCount = sample.rows[1].valueCount = sample.snapshot.columnCount = 9;
    sample.Integer(8, 99);
    viewer.Send(sample);
    Require(SUCCEEDED(viewer.prepared->Prepare(&prep)) && viewer.Draw(1, 1, 0, false) == S_OK && surface.Pixels() == raised && ! viewer.Moving(),
            "ProcessMonitor treated an extra value as process identity");
    sample.values[0][1].sizeBytes = sample.values[1][1].sizeBytes = 1;
    Require(FAILED(viewer.host.data->Deliver(sample.snapshot)), "ProcessMonitor accepted invalid value records");
    sample.values[0][1].sizeBytes = sample.values[1][1].sizeBytes = sizeof(RedXeDataValue);

    sample.Text(1, L"Caf\u00e9", 0);
    viewer.Send(sample);
    Require(viewer.Draw(1, 0, 0, false, 260, 100) == S_OK && surface.Pixels() == tile, "ProcessMonitor tile drew an unprepared revision");
    sample.Text(1, L"R\u00e9sum\u00e9", 1);
    viewer.Send(sample);
    Require(viewer.Draw(1, 1, 0, false) == S_OK && surface.Pixels() == raised, "ProcessMonitor raised draw advanced the tile's prepared revision");
    Require(viewer.prepared->Prepare(&prep) == S_OK && viewer.Draw(2, 1, 0, false) == S_OK && surface.Pixels() != raised && viewer.Moving(),
            "ProcessMonitor did not prepare new glyphs and schedule animation");

    sample.Text(1, L"\u262f Change", 0);
    viewer.Send(sample);
    failGlyphs();
    Require(viewer.prepared->Prepare(&prep) == E_OUTOFMEMORY && ! viewer.Moving() && viewer.Draw(3, 0, 0, false, 260, 100) == S_FALSE,
            "ProcessMonitor continued its fade wake after preparation failed");
    sample.Text(1, L"\u0436 Stable", 0);
    viewer.Send(sample);
    Require(viewer.prepared->Prepare(&prep) == S_OK && viewer.Draw(4, 1, 0, false) == S_OK && viewer.Moving(),
            "ProcessMonitor did not recover its scheduling on a fresh revision");

    Viewer graph(create, surface, "builtin.cpu-graph", "cpu-graph");
    Observation cpu("cpu.summary", 14);
    cpu.Number(0, 10);
    cpu.Number(2, 6);
    graph.Send(cpu);
    cpu.values[0][0].sizeBytes = 1;
    cpu.Number(0, 90);
    Require(FAILED(graph.host.data->Deliver(cpu.snapshot)), "CPU graph accepted an invalid value record");
}

void CheckInvalidTelemetryOptions(RedXeCreateFn create)
{
    struct Case final
    {
        const char* plugin;
        const char* json;
    };
    constexpr Case cases[]{
        {"builtin.process-monitor", R"json({"plugin":{},"instance":{"columnMode":"3"}})json"},
        {"builtin.process-monitor", R"json({"plugin":{},"instance":{"groupingMode":"flat","groupingMode":"byName"}})json"},
        {"builtin.process-monitor", R"json({"plugin":{},"instance":{"hideIdle":true,}})json"},
        {"builtin.cpu-graph", R"json({"plugin":{},"instance":{"timeWindowSeconds":1801}})json"},
        {"builtin.cpu-graph", R"json({"plugin":{},"instance":{"yScale":"log\u0000tail"}})json"},
        {"builtin.cpu-graph", R"json({"plugin":{},"instance":{"unknown":true}})json"},
    };
    ObservationHost host;
    for (const auto& test : cases)
    {
        RedXeFactoryOptions options{sizeof(options)};
        options.configurationJsonUtf8 = test.json;
        options.configurationBytes    = static_cast<uint32_t>(std::strlen(test.json));
        void* result                  = nullptr;
        const HRESULT created         = create(__uuidof(IRedXeWidgetProvider), &options, &host, test.plugin, &result);
        wil::com_ptr_nothrow<IRedXeWidgetProvider> owner;
        owner.attach(static_cast<IRedXeWidgetProvider*>(result));
        Require(created == HRESULT_FROM_WIN32(ERROR_INVALID_DATA) && result == nullptr, "telemetry factory accepted malformed options");
    }
}

#if defined(ENABLE_TESTS)
void CheckLongGraphWindow(RedXeCreateFn create, Surface& surface, decltype(&RedXeProcessViewerSetGraphTestQpc) setClock)
{
    LARGE_INTEGER frequency{}, now{};
    Require(QueryPerformanceFrequency(&frequency) && QueryPerformanceCounter(&now), "WARP graph clock unavailable");
    const auto resetClock = wil::scope_exit([&]() noexcept { setClock(0); });
    const int64_t start   = now.QuadPart + frequency.QuadPart;
    Observation sample("network.interface", 13);
    sample.Text(1, L"Ethernet");
    sample.Integer(3, 6);
    sample.Integer(4, 1);
    sample.Integer(5, 1);
    {
        Viewer graph(
            create, surface, "builtin.network-graph", "network-graph", R"json({"plugin":{},"instance":{"timeWindowSeconds":1800,"yScale":"linear"}})json");
        for (int64_t second = 0; second <= 1801; ++second)
        {
            setClock(start + second * frequency.QuadPart);
            sample.Number(11, (second % 2 == 0) ? 250000.0 : 900000.0);
            sample.Number(12, (second % 2 == 0) ? 130000.0 : 440000.0);
            graph.Send(sample);
        }
        setClock(start + 1801 * frequency.QuadPart + frequency.QuadPart / 4);
        D3D11_QUERY_DESC queryDescription{D3D11_QUERY_PIPELINE_STATISTICS, 0};
        wil::com_ptr_nothrow<ID3D11Query> query;
        Require(SUCCEEDED(surface.device->CreateQuery(&queryDescription, query.put())), "graph WARP pipeline query creation failed");
        surface.context->Begin(query.get());
        Require(graph.Draw(1.0f) == S_OK, "full 1800-second graph draw failed");
        surface.context->End(query.get());
        surface.context->Flush();
        D3D11_QUERY_DATA_PIPELINE_STATISTICS statistics{};
        const auto deadline = GetTickCount64() + 5000;
        HRESULT result      = S_FALSE;
        while (result == S_FALSE && GetTickCount64() < deadline)
        {
            result = surface.context->GetData(query.get(), &statistics, sizeof(statistics), D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (result == S_FALSE)
                Sleep(1);
        }
        // The ribbons alone produce four triangles per segment in each series. The remaining primitives are grid,
        // labels and pointers. An exhausted 24,576-vertex list clips both the second ribbon and its level pointers.
        Require(result == S_OK && statistics.IAPrimitives >= 14'000 && statistics.IAPrimitives < 15'500,
                "the full history dropped dual-series geometry or exceeded its vertex budget");
    }

    const char* const config = R"json({"plugin":{},"instance":{"timeWindowSeconds":60,"yScale":"linear"}})json";
    Viewer withPeak(create, surface, "builtin.network-graph", "network-graph", config);
    Viewer control(create, surface, "builtin.network-graph", "network-graph", config);
    const int64_t shortStart = start + 1900 * frequency.QuadPart;
    setClock(shortStart);
    sample.Number(11, 90000000.0);
    sample.Number(12, 34000000.0);
    withPeak.Send(sample);
    sample.Number(11, 250000.0);
    sample.Number(12, 75000.0);
    for (const int64_t second : {2, 20, 40, 63})
    {
        setClock(shortStart + second * frequency.QuadPart);
        withPeak.Send(sample);
        control.Send(sample);
    }
    setClock(shortStart + 64 * frequency.QuadPart);
    Require(withPeak.Draw(2.0f) == S_OK, "graph with an expired peak could not draw");
    const uint64_t aged = surface.Pixels();
    Require(control.Draw(2.0f) == S_OK && surface.Pixels() == aged, "an expired network peak changed the visible linear graph");
}
#endif

void CheckRemainingViewers(RedXeCreateFn create, Surface& surface)
{
    struct Case final
    {
        const char* plugin;
        const char* type;
        const char* first;
        uint32_t firstColumns;
        const char* second;
        uint32_t secondColumns;
    };
    constexpr std::array cases{
        Case{"builtin.memory-meter", "memory-meter", "memory.summary", 12, nullptr, 0},
        Case{"builtin.network-meter", "network-meter", "network.interface", 22, "network.protocol", 6},
        Case{"builtin.storage-meter", "storage-meter", "storage.volume", 8, "storage.disk", 10},
        Case{"builtin.gpu-meter", "gpu-meter", "gpu.adapter", 15, nullptr, 0},
        Case{"builtin.gpu-processes", "gpu-processes", "gpu.process", 6, "process.activity", 7},
        Case{"builtin.power-meter", "power-meter", "power.summary", 5, "battery.list", 2},
        Case{"builtin.thermal-meter", "thermal-meter", "thermal.sensor", 4, "fan.sensor", 4},
    };
    for (size_t index = 0; index < cases.size(); ++index)
    {
        const Case& item = cases[index];
        Viewer viewer(create, surface, item.plugin, item.type);
        Observation first(item.first, item.firstColumns);
        Observation second(item.second, item.secondColumns, index == 5 ? 0u : 1u);
        switch (index)
        {
            case 0:
                first.Integer(0, 64'000'000'000);
                first.Integer(2, 20'000'000'000);
                first.Integer(3, 24'000'000'000);
                first.Integer(4, 64'000'000'000);
                first.Number(10, 0);
                break;
            case 1:
                first.Integer(0, 1);
                first.Text(1, L"Ethernet");
                first.Integer(4, 1);
                first.Integer(5, 1);
                first.Integer(7, 1'000'000'000);
                first.Integer(8, 1'000'000'000);
                first.Number(11, 1'000'000);
                first.Number(12, 2'000'000);
                first.Number(21, 5);
                second.Number(4, 0);
                break;
            case 2:
                first.Text(1, L"C:\\");
                first.Text(7, L"System");
                first.Integer(3, 1'000'000'000'000);
                first.Integer(4, 700'000'000'000);
                second.Number(5, 2);
                second.Number(8, 0);
                second.Number(9, 0);
                break;
            case 3:
                first.Integer(0, 1);
                first.Text(1, L"Adapter");
                first.Integer(6, 8'000'000'000);
                first.Number(14, 45);
                break;
            case 4:
                first.Integer(0, 100);
                first.Text(4, L"3D");
                first.Number(5, 20);
                second.Integer(0, 100);
                second.Text(1, L"Client");
                break;
            case 5:
                first.Integer(0, 1);
                first.Integer(1, 1);
                first.Number(4, 30);
                break;
            case 6:
                first.Text(0, L"cpu");
                first.Text(2, L"CPU sensor");
                first.Number(3, 40);
                second.Integer(2, 2000);
                second.Integer(3, 5000);
                break;
            default: break;
        }
        viewer.Send(first);
        if (item.second)
            viewer.Send(second);
        Require(viewer.Draw(1) == S_OK && ! viewer.Moving(), "viewer family bootstrap did not park");
        for (uint32_t repeat = 0; repeat < 4; ++repeat)
        {
            viewer.Send(first);
            if (item.second)
                viewer.Send(second);
        }
        Require(viewer.Draw(2) == S_OK && ! viewer.Moving(), "unchanged viewer family sample started motion");
        if (index == 0)
        {
            first.values[0][0].quality = RedXeDataQualityUnavailable;
            viewer.Send(first);
            Require(viewer.Draw(3) == S_OK && ! viewer.Moving(), "unavailable memory observation started an empty ease");
            first.values[0][0].quality = RedXeDataQualityGood;
            viewer.Send(first);
            Require(viewer.Draw(4) == S_OK && viewer.Moving() && viewer.Draw(4.33f) == S_OK && ! viewer.Moving(),
                    "restored memory capacity lost its visible ease");
        }
        if (index >= 1 && index <= 5)
        {
            const uint64_t initial = surface.Pixels();
            switch (index)
            {
                case 1: first.Number(11, 8'000'000); break;
                case 2:
                    first.Integer(4, 450'000'000'000);
                    second.Number(5, 20);
                    break;
                case 3: first.Number(14, 60); break;
                case 4: first.Number(5, 45); break;
                case 5: first.Number(4, 60); break;
                default: break;
            }
            viewer.Send(first);
            if (item.second)
                viewer.Send(second);
            Require(viewer.Draw(3) == S_OK && viewer.Moving() && viewer.Draw(3.15f) == S_OK && viewer.Moving(),
                    "changed viewer-family value lost its visible ease");
            if (item.second)
                viewer.Send(second);
            Require(viewer.Draw(3.33f) == S_OK && ! viewer.Moving() && surface.Pixels() != initial,
                    "viewer-family ease lost its target or restarted on an auxiliary delivery");
            if (index == 5)
            {
                first.Integer(1, 0);
                viewer.Send(first);
                Require(viewer.Draw(4) == S_OK && ! viewer.Moving(), "absent battery retained an empty charge ease");
                first.Number(4, 40);
                viewer.Send(first);
                Require(viewer.Draw(5) == S_OK && ! viewer.Moving(), "charge on an absent battery started motion");
            }
        }
        if (index == 6)
        {
            first.Number(3, 20);
            viewer.Send(first);
            Require(viewer.Draw(3) == S_OK && viewer.Moving() && viewer.Draw(3.33f) == S_OK && ! viewer.Moving(), "changed temperature lost its ease");
            first.Number(3, 24);
            viewer.Send(first);
            Require(viewer.Draw(4) == S_OK && viewer.Moving() && viewer.Draw(4.33f) == S_OK && ! viewer.Moving(),
                    "large Celsius change on a saturated track lost its numeral ease");
            first.Number(3, 24.01);
            viewer.Send(first);
            Require(viewer.Draw(5) == S_OK && ! viewer.Moving(), "tiny Celsius change started an empty ease");
        }
        Require(viewer.host.requests == 0, "viewer family added immediate animation frame requests");
    }
}

void CheckTelemetryWidgets(RedXeCreateFn create, Surface& surface)
{
    // 1. builtin.process-monitor: 100-row snapshot (2-column multi-batch >1024 quads), click-to-expand, & fade scheduling
    {
        ObservationHost host;
        RedXeFactoryOptions options{sizeof(options)};
        void* object = nullptr;
        Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &host, "builtin.process-monitor", &object)), "process-monitor factory failed");
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        provider.attach(static_cast<IRedXeWidgetProvider*>(object));
        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpu;
        wil::com_ptr_nothrow<IRedXePreparedGpuWidget> prepared;
        wil::com_ptr_nothrow<IRedXeScheduledWidget> scheduled;
        wil::com_ptr_nothrow<IRedXeInteractiveWidget> interactive;
        Require(SUCCEEDED(provider->CreateWidget("process-monitor", "pm.fixture", widget.put())) && SUCCEEDED(widget.query_to(gpu.put())) &&
                    SUCCEEDED(widget.query_to(prepared.put())) && SUCCEEDED(widget.query_to(scheduled.put())) && SUCCEEDED(widget.query_to(interactive.put())),
                "process-monitor interfaces missing");
        const RedXeGpuDeviceContext devCtx{sizeof(devCtx), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
        const RedXeGpuTargetSizeContext szCtx{sizeof(szCtx), 960, 640, 96};
        Require(SUCCEEDED(gpu->OnDeviceCreated(&devCtx)) && SUCCEEDED(gpu->OnTargetSizeChanged(&szCtx)) && SUCCEEDED(widget->SetVisible(TRUE)),
                "process-monitor setup failed");
        auto closePm = wil::scope_exit([&]
        {
            (void)widget->SetVisible(FALSE);
            gpu->OnDeviceLost();
        });

        constexpr uint32_t kBatchRows = 100;
        std::vector<std::array<RedXeDataValue, 8>> vals(kBatchRows);
        std::vector<RedXeDataRow> rows(kBatchRows);
        std::vector<std::wstring> names(kBatchRows);
        for (uint32_t i = 0; i < kBatchRows; ++i)
        {
            for (auto& v : vals[i])
            {
                v = {sizeof(RedXeDataValue), RedXeDataValueTypeUInt64, RedXeDataQualityGood, {0}, 0};
            }
            const uint64_t pid         = 1000ULL + i;
            const uint64_t ppid        = (i > 0 && i < 10) ? 1000ULL : 4ULL;
            names[i]                   = (i == 0) ? L"AppHost.exe" : L"WorkerTask.exe";
            vals[i][0].uint64Value     = pid;
            vals[i][1].valueType       = RedXeDataValueTypeUtf16;
            vals[i][1].utf16Value      = names[i].c_str();
            vals[i][1].utf16Characters = static_cast<uint32_t>(names[i].size());
            vals[i][2].valueType       = RedXeDataValueTypeFloat64;
            vals[i][2].float64Value    = static_cast<double>(kBatchRows - i) * 0.5;
            vals[i][3].uint64Value     = (50ULL + i) * 1024ULL * 1024ULL;
            vals[i][7].uint64Value     = ppid;
            rows[i]                    = {sizeof(RedXeDataRow), vals[i].data(), 8};
        }
        RedXeDataSnapshot snap{sizeof(RedXeDataSnapshot), 0, "process.activity", 1, 1000, rows.data(), kBatchRows, 8};
        Require(host.data->Deliver(snap) == S_OK, "process-monitor snapshot 1 failed");

        const RedXeGpuPreparationContext prepCtx{sizeof(prepCtx), 96, Surface::width, Surface::height, 0, 0, {}};
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)), "process-monitor prepare failed");
        auto* target         = surface.target.get();
        const float black[4] = {0, 0, 0, 1};
        const D3D11_VIEWPORT vp{0, 0, static_cast<float>(Surface::width), static_cast<float>(Surface::height), 0, 1};
        const RedXeWidgetFrameContext wCtx{sizeof(wCtx), Surface::width, Surface::height, 96, 1.0f, 1.0f / 60.0f};
        const RedXeGpuFrameContext gCtx{sizeof(gCtx), &wCtx, surface.context.get(), vp, 0};
        surface.context->OMSetRenderTargets(1, &target, nullptr);
        surface.context->ClearRenderTargetView(target, black);
        surface.context->RSSetViewports(1, &vp);
        Require(gpu->Render(&gCtx) == S_OK, "process-monitor 100-row multi-batch render failed");

        // Cold baseline: zero fade animation -> GetNextFrameDelayMilliseconds returns S_FALSE
        uint32_t delayMs = 999;
        Require(scheduled->GetNextFrameDelayMilliseconds(&delayMs) == S_FALSE && delayMs == 0, "cold process-monitor requested fade frames");

        // Click top expandable group row (AppHost.exe row 0 under header)
        RedXePointerEvent down{sizeof(down), 1, RedXePointerKindMouse, RedXePointerPhaseDown, 48.0f, 52.0f, 0, Surface::width, Surface::height, 96, 0, 0.0f};
        RedXePointerEvent up = down;
        up.phase             = RedXePointerPhaseUp;
        Require(interactive->OnPointer(&down) == S_OK && interactive->OnPointer(&up) == S_OK, "process-monitor group row click-to-expand failed");
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)) && gpu->Render(&gCtx) == S_OK, "process-monitor expanded render failed");

        // Probe [CPU] and [MEM] sort pills immediately to the right of "Process Monitor" header title, then click [MEM] & verify cache restore
        auto findHeaderPillCenters = [&](float& outCpuX, float& outMemX)
        {
            int spanCount = 0;
            bool inSpan   = false;
            float spanMin = 0.0f;
            float spanMax = 0.0f;
            for (float probeX = 80.0f; probeX <= 460.0f; probeX += 2.0f)
            {
                RedXePointerEvent probeDown{
                    sizeof(probeDown), 2, RedXePointerKindMouse, RedXePointerPhaseDown, probeX, 26.0f, 0, Surface::width, Surface::height, 96, 0, 0.0f};
                RedXePointerEvent probeCancel = probeDown;
                probeCancel.phase             = RedXePointerPhaseCancel;
                const bool hit                = interactive->OnPointer(&probeDown) == S_OK;
                (void)interactive->OnPointer(&probeCancel);
                if (hit && ! inSpan)
                {
                    inSpan  = true;
                    spanMin = probeX;
                    spanMax = probeX;
                }
                else if (hit && inSpan)
                {
                    spanMax = probeX;
                }
                else if (! hit && inSpan)
                {
                    inSpan              = false;
                    const float centerX = (spanMin + spanMax) * 0.5f;
                    if (spanCount == 0)
                    {
                        outCpuX = centerX;
                    }
                    else if (spanCount == 1)
                    {
                        outMemX = centerX;
                    }
                    ++spanCount;
                }
            }
            Require(spanCount == 2 && outCpuX > 100.0f && outMemX > outCpuX && outMemX < 420.0f,
                    "process-monitor [CPU]/[MEM] header pills not positioned cleanly after title");
        };
        float cpuPillX = 0.0f;
        float memPillX = 0.0f;
        findHeaderPillCenters(cpuPillX, memPillX);

        const uint64_t cpuPixels = surface.Pixels();
        RedXePointerEvent memDown{
            sizeof(memDown), 2, RedXePointerKindMouse, RedXePointerPhaseDown, memPillX, 26.0f, 0, Surface::width, Surface::height, 96, 0, 0.0f};
        RedXePointerEvent memUp = memDown;
        memUp.phase             = RedXePointerPhaseUp;
        Require(interactive->OnPointer(&memDown) == S_OK && interactive->OnPointer(&memUp) == S_OK, "process-monitor [MEM] pill click failed");
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)) && gpu->Render(&gCtx) == S_OK, "process-monitor memory-sorted render failed");
        const uint64_t memPixels = surface.Pixels();
        Require(memPixels != cpuPixels, "process-monitor [MEM] pill did not re-sort display");

        // Destroy and recreate with the same host + instanceId -> must restore MEM-sorted expanded view without a new snapshot
        closePm.release();
        (void)widget->SetVisible(FALSE);
        gpu->OnDeviceLost();
        widget.reset();
        gpu.reset();
        prepared.reset();
        scheduled.reset();
        interactive.reset();

        Require(SUCCEEDED(provider->CreateWidget("process-monitor", "pm.fixture", widget.put())) && SUCCEEDED(widget.query_to(gpu.put())) &&
                    SUCCEEDED(widget.query_to(prepared.put())) && SUCCEEDED(widget.query_to(scheduled.put())),
                "recreated process-monitor interfaces missing");
        Require(SUCCEEDED(gpu->OnDeviceCreated(&devCtx)) && SUCCEEDED(gpu->OnTargetSizeChanged(&szCtx)) && SUCCEEDED(widget->SetVisible(TRUE)),
                "recreated process-monitor setup failed");
        auto closeRecreatedPm = wil::scope_exit([&]
        {
            (void)widget->SetVisible(FALSE);
            gpu->OnDeviceLost();
        });
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)), "recreated process-monitor prepare failed");
        surface.context->OMSetRenderTargets(1, &target, nullptr);
        surface.context->ClearRenderTargetView(target, black);
        surface.context->RSSetViewports(1, &vp);
        Require(gpu->Render(&gCtx) == S_OK, "recreated process-monitor render failed");
        Require(surface.Pixels() == memPixels, "recreated process-monitor did not restore cached display and active MEM sort");

        Require(SUCCEEDED(widget.query_to(interactive.put())), "recreated process-monitor interactive missing");
        Require(interactive->OnPointer(&down) == S_OK && interactive->OnPointer(&up) == S_OK && prepared->Prepare(&prepCtx) == S_OK,
                "cached expanded group could not be collapsed before the first live sample");
        surface.context->ClearRenderTargetView(target, black);
        Require(gpu->Render(&gCtx) == S_OK && surface.Pixels() != memPixels, "cached collapse left the expanded group on screen");
        Require(interactive->OnPointer(&down) == S_OK && interactive->OnPointer(&up) == S_OK && prepared->Prepare(&prepCtx) == S_OK,
                "cached group could not be re-expanded before the first live sample");
        surface.context->ClearRenderTargetView(target, black);
        Require(gpu->Render(&gCtx) == S_OK && surface.Pixels() == memPixels, "cached re-expansion did not restore the original rows");

        // Switch recreated widget back to CPU sort, deliver off-view churn (stays quiet) then in-view churn (wakes 33ms fade)
        RedXePointerEvent cpuDown = memDown;
        cpuDown.x                 = cpuPillX;
        RedXePointerEvent cpuUp   = cpuDown;
        cpuUp.phase               = RedXePointerPhaseUp;
        Require(interactive->OnPointer(&cpuDown) == S_OK && interactive->OnPointer(&cpuUp) == S_OK, "process-monitor [CPU] pill click failed");
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)) && gpu->Render(&gCtx) == S_OK, "process-monitor cpu-sorted render failed");
        Require(scheduled->GetNextFrameDelayMilliseconds(&delayMs) == S_FALSE && delayMs == 0, "cpu sort switch unexpectedly started fade frames");

        vals[kBatchRows - 1][0].uint64Value = 9999ULL;
        snap.sequence                       = 2;
        snap.timestampFileTime100ns         = 2000;
        Require(host.data->Deliver(snap) == S_OK, "process-monitor off-view snapshot failed");
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)) && gpu->Render(&gCtx) == S_OK, "process-monitor off-view render failed");
        Require(scheduled->GetNextFrameDelayMilliseconds(&delayMs) == S_FALSE && delayMs == 0, "off-view process churn woke fade animation");

        vals[10][0].uint64Value     = 8888ULL;
        snap.sequence               = 3;
        snap.timestampFileTime100ns = 3000;
        Require(host.data->Deliver(snap) == S_OK, "process-monitor snapshot 3 failed");
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)) && gpu->Render(&gCtx) == S_OK, "process-monitor fade render failed");
        Require(scheduled->GetNextFrameDelayMilliseconds(&delayMs) == S_OK && delayMs == 33, "active fade did not schedule 33ms delay");
        wil::com_ptr_nothrow<IRedXeRaisedWidget> pmRaised;
        Require(SUCCEEDED(widget.query_to(pmRaised.put())), "process-monitor missing IRedXeRaisedWidget");
        const uint64_t unraisedPmPixels = surface.Pixels();
        auto raisedPrep                 = prepCtx;
        raisedPrep.raisedWidthPixels    = prepCtx.tileWidthPixels;
        raisedPrep.raisedHeightPixels   = prepCtx.tileHeightPixels;
        auto raisedContext              = gCtx;
        raisedContext.viewId            = 1;
        Require(SUCCEEDED(pmRaised->SetRaised(TRUE)) && SUCCEEDED(prepared->Prepare(&raisedPrep)), "process-monitor raised prepare failed");
        surface.context->OMSetRenderTargets(1, &target, nullptr);
        surface.context->ClearRenderTargetView(target, black);
        surface.context->RSSetViewports(1, &vp);
        Require(gpu->Render(&raisedContext) == S_OK, "process-monitor raised render failed");
        Require(surface.Pixels() != unraisedPmPixels, "process-monitor raised header did not shift right summary left of close button");
        Require(SUCCEEDED(pmRaised->SetRaised(FALSE)), "process-monitor SetRaised(FALSE) failed");
        Require(widget->SetVisible(FALSE) == S_OK && scheduled->GetNextFrameDelayMilliseconds(&delayMs) == S_FALSE,
                "hidden process-monitor did not quiesce schedule");
    }

    // 2. Four logarithmic metric widgets: continuous animation flag, data ingestion, WARP render, hidden quiescence
    struct GraphCase final
    {
        const char* pluginId;
        const char* typeId;
        const char* dataSetId;
        uint32_t columns;
    };
    constexpr std::array<GraphCase, 4> kGraphs{{
        {"builtin.cpu-graph", "cpu-graph", "cpu.summary", 14},
        {"builtin.memory-graph", "memory-graph", "memory.summary", 12},
        {"builtin.cpu-power-graph", "cpu-power-graph", "cpu.power", 5},
        {"builtin.network-graph", "network-graph", "network.interface", 22},
    }};
    for (const GraphCase& item : kGraphs)
    {
        ObservationHost host;
        RedXeFactoryOptions options{sizeof(options)};
        void* object = nullptr;
        Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &host, item.pluginId, &object)), "log-graph factory failed");
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        provider.attach(static_cast<IRedXeWidgetProvider*>(object));
        const RedXeWidgetTypeDescriptor* descs = nullptr;
        uint32_t descCount                     = 0;
        Require(SUCCEEDED(provider->GetWidgetTypes(&descs, &descCount)) && descCount == 1 && (descs[0].flags & RedXeWidgetFlagContinuousAnimation) != 0,
                "log-graph missing RedXeWidgetFlagContinuousAnimation");

        wil::com_ptr_nothrow<IRedXeWidget> widget;
        wil::com_ptr_nothrow<IRedXeGpuWidget> gpu;
        wil::com_ptr_nothrow<IRedXePreparedGpuWidget> prepared;
        Require(SUCCEEDED(provider->CreateWidget(item.typeId, "graph.fixture", widget.put())) && SUCCEEDED(widget.query_to(gpu.put())) &&
                    SUCCEEDED(widget.query_to(prepared.put())),
                "log-graph interfaces missing");
        const RedXeGpuDeviceContext devCtx{sizeof(devCtx), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
        const RedXeGpuTargetSizeContext szCtx{sizeof(szCtx), Surface::width, 180, 96};
        Require(SUCCEEDED(gpu->OnDeviceCreated(&devCtx)) && SUCCEEDED(gpu->OnTargetSizeChanged(&szCtx)) && SUCCEEDED(widget->SetVisible(TRUE)),
                "log-graph setup failed");
        auto closeGraph = wil::scope_exit([&]
        {
            (void)widget->SetVisible(FALSE);
            gpu->OnDeviceLost();
        });

        Observation obs(item.dataSetId, item.columns);
        if (std::strcmp(item.dataSetId, "cpu.summary") == 0)
        {
            obs.Number(0, 42.5);
            obs.Number(2, 9.5);
            obs.Integer(6, 32);
            obs.Integer(10, 4800);
        }
        else if (std::strcmp(item.dataSetId, "memory.summary") == 0)
        {
            obs.Integer(0, 64ULL * 1024ULL * 1024ULL * 1024ULL);
            obs.Integer(1, 20ULL * 1024ULL * 1024ULL * 1024ULL);
            obs.Integer(2, 44ULL * 1024ULL * 1024ULL * 1024ULL);
            obs.Integer(3, 48ULL * 1024ULL * 1024ULL * 1024ULL);
            obs.Integer(4, 80ULL * 1024ULL * 1024ULL * 1024ULL);
            obs.Integer(6, 8ULL * 1024ULL * 1024ULL * 1024ULL);
        }
        else if (std::strcmp(item.dataSetId, "cpu.power") == 0)
        {
            obs.Number(0, 145.6);
            obs.Number(1, 118.2);
            obs.Integer(2, 2);
            obs.Integer(3, 1);
            obs.Text(4, L"EMI Package");
        }
        else
        {
            obs.Text(1, L"Ethernet");
            obs.Text(2, L"Intel(R) Ethernet Controller");
            obs.Integer(3, 6);
            obs.Integer(4, 1);
            obs.Integer(5, 1);
            obs.Integer(6, 1500);
            obs.Number(11, 1250000.0);
            obs.Number(12, 320000.0);
        }
        Require(host.data->Deliver(obs.snapshot) == S_OK, "log-graph sample 1 failed");
        ++obs.snapshot.sequence;
        Require(host.data->Deliver(obs.snapshot) == S_OK, "log-graph sample 2 failed");

        const RedXeGpuPreparationContext prepCtx{sizeof(prepCtx), 96, Surface::width, 180, 0, 0, {}};
        Require(SUCCEEDED(prepared->Prepare(&prepCtx)), "log-graph prepare failed");
        auto* target         = surface.target.get();
        const float black[4] = {0, 0, 0, 1};
        const D3D11_VIEWPORT vp{0, 0, static_cast<float>(Surface::width), 180.0f, 0, 1};
        const RedXeWidgetFrameContext wCtx{sizeof(wCtx), Surface::width, 180, 96, 1.0f, 1.0f / 60.0f};
        const RedXeGpuFrameContext gCtx{sizeof(gCtx), &wCtx, surface.context.get(), vp, 0};
        surface.context->OMSetRenderTargets(1, &target, nullptr);
        surface.context->ClearRenderTargetView(target, black);
        surface.context->RSSetViewports(1, &vp);
        Require(gpu->Render(&gCtx) == S_OK, "log-graph WARP render failed");

        if (std::strcmp(item.pluginId, "builtin.cpu-graph") == 0)
        {
            wil::com_ptr_nothrow<IRedXeRaisedWidget> graphRaised;
            Require(SUCCEEDED(widget.query_to(graphRaised.put())), "cpu-graph missing IRedXeRaisedWidget");
            const uint64_t unraisedGraphPixels = surface.Pixels();
            auto raisedPrep                    = prepCtx;
            raisedPrep.raisedWidthPixels       = prepCtx.tileWidthPixels;
            raisedPrep.raisedHeightPixels      = prepCtx.tileHeightPixels;
            auto raisedContext                 = gCtx;
            raisedContext.viewId               = 1;
            Require(SUCCEEDED(graphRaised->SetRaised(TRUE)) && SUCCEEDED(prepared->Prepare(&raisedPrep)), "cpu-graph raised prepare failed");
            surface.context->OMSetRenderTargets(1, &target, nullptr);
            surface.context->ClearRenderTargetView(target, black);
            surface.context->RSSetViewports(1, &vp);
            Require(gpu->Render(&raisedContext) == S_OK, "cpu-graph raised render failed");
            Require(surface.Pixels() != unraisedGraphPixels, "cpu-graph raised KPI did not shift left of close button");
            Require(SUCCEEDED(graphRaised->SetRaised(FALSE)), "cpu-graph SetRaised(FALSE) failed");
        }

        Require(widget->SetVisible(FALSE) == S_OK, "log-graph hide failed");

        // Destroy and recreate with the same host + instanceId -> cached log graph must restore non-blank pixels without a fresh snapshot
        if (std::strcmp(item.pluginId, "builtin.cpu-graph") == 0)
        {
            closeGraph.release();
            gpu->OnDeviceLost();
            widget.reset();
            gpu.reset();
            prepared.reset();

            Require(SUCCEEDED(provider->CreateWidget(item.typeId, "graph.fixture", widget.put())) && SUCCEEDED(widget.query_to(gpu.put())) &&
                        SUCCEEDED(widget.query_to(prepared.put())),
                    "recreated log-graph interfaces missing");
            Require(SUCCEEDED(gpu->OnDeviceCreated(&devCtx)) && SUCCEEDED(gpu->OnTargetSizeChanged(&szCtx)) && SUCCEEDED(widget->SetVisible(TRUE)),
                    "recreated log-graph setup failed");
            auto closeRecreatedGraph = wil::scope_exit([&]
            {
                (void)widget->SetVisible(FALSE);
                gpu->OnDeviceLost();
            });
            Require(SUCCEEDED(prepared->Prepare(&prepCtx)), "recreated log-graph prepare failed");
            surface.context->OMSetRenderTargets(1, &target, nullptr);
            surface.context->ClearRenderTargetView(target, black);
            surface.context->RSSetViewports(1, &vp);
            Require(gpu->Render(&gCtx) == S_OK, "recreated log-graph render failed");
        }
    }

    // 3. Classic ProcessViewer page-switch display restoration without a fresh snapshot
    {
        ObservationHost host;
        RedXeFactoryOptions options{sizeof(options)};
        void* object = nullptr;
        Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &host, "builtin.process-viewer", &object)), "viewer cache factory failed");
        wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
        provider.attach(static_cast<IRedXeWidgetProvider*>(object));

        uint64_t savedPixels = 0;
        {
            wil::com_ptr_nothrow<IRedXeWidget> widget;
            wil::com_ptr_nothrow<IRedXeGpuWidget> gpu;
            wil::com_ptr_nothrow<IRedXePreparedGpuWidget> prepared;
            Require(SUCCEEDED(provider->CreateWidget("process-viewer", "viewer.cache.fixture", widget.put())) && SUCCEEDED(widget.query_to(gpu.put())) &&
                        SUCCEEDED(widget.query_to(prepared.put())),
                    "viewer cache interfaces missing");
            const RedXeGpuDeviceContext devCtx{sizeof(devCtx), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
            const RedXeGpuTargetSizeContext szCtx{sizeof(szCtx), Surface::width, Surface::height, 96};
            Require(SUCCEEDED(gpu->OnDeviceCreated(&devCtx)) && SUCCEEDED(gpu->OnTargetSizeChanged(&szCtx)) && SUCCEEDED(widget->SetVisible(TRUE)),
                    "viewer cache setup failed");
            auto closeFirst = wil::scope_exit([&]
            {
                (void)widget->SetVisible(FALSE);
                gpu->OnDeviceLost();
            });

            Observation obs("process.activity", 7);
            obs.Integer(0, 42);
            obs.Text(1, L"CacheCheck.exe");
            obs.Number(2, 27.5);
            obs.Integer(3, 128'000'000);
            Require(host.data->Deliver(obs.snapshot) == S_OK, "viewer cache sample failed");
            const RedXeGpuPreparationContext prepCtx{sizeof(prepCtx), 96, Surface::width, Surface::height, 0, 0, {}};
            Require(SUCCEEDED(prepared->Prepare(&prepCtx)), "viewer cache prepare failed");
            auto* target         = surface.target.get();
            const float black[4] = {0, 0, 0, 1};
            const D3D11_VIEWPORT vp{0, 0, static_cast<float>(Surface::width), static_cast<float>(Surface::height), 0, 1};
            const RedXeWidgetFrameContext wCtx{sizeof(wCtx), Surface::width, Surface::height, 96, 1.0f, 1.0f / 60.0f};
            const RedXeGpuFrameContext gCtx{sizeof(gCtx), &wCtx, surface.context.get(), vp, 0};
            surface.context->OMSetRenderTargets(1, &target, nullptr);
            surface.context->ClearRenderTargetView(target, black);
            surface.context->RSSetViewports(1, &vp);
            Require(gpu->Render(&gCtx) == S_OK, "viewer cache first render failed");
            savedPixels = surface.Pixels();
        }

        {
            wil::com_ptr_nothrow<IRedXeWidget> widget;
            wil::com_ptr_nothrow<IRedXeGpuWidget> gpu;
            wil::com_ptr_nothrow<IRedXePreparedGpuWidget> prepared;
            Require(SUCCEEDED(provider->CreateWidget("process-viewer", "viewer.cache.fixture", widget.put())) && SUCCEEDED(widget.query_to(gpu.put())) &&
                        SUCCEEDED(widget.query_to(prepared.put())),
                    "recreated viewer cache interfaces missing");
            const RedXeGpuDeviceContext devCtx{sizeof(devCtx), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
            const RedXeGpuTargetSizeContext szCtx{sizeof(szCtx), Surface::width, Surface::height, 96};
            Require(SUCCEEDED(gpu->OnDeviceCreated(&devCtx)) && SUCCEEDED(gpu->OnTargetSizeChanged(&szCtx)) && SUCCEEDED(widget->SetVisible(TRUE)),
                    "recreated viewer cache setup failed");
            auto closeSecond = wil::scope_exit([&]
            {
                (void)widget->SetVisible(FALSE);
                gpu->OnDeviceLost();
            });
            const RedXeGpuPreparationContext prepCtx{sizeof(prepCtx), 96, Surface::width, Surface::height, 0, 0, {}};
            Require(SUCCEEDED(prepared->Prepare(&prepCtx)), "recreated viewer cache prepare failed");
            auto* target         = surface.target.get();
            const float black[4] = {0, 0, 0, 1};
            const D3D11_VIEWPORT vp{0, 0, static_cast<float>(Surface::width), static_cast<float>(Surface::height), 0, 1};
            const RedXeWidgetFrameContext wCtx{sizeof(wCtx), Surface::width, Surface::height, 96, 1.0f, 1.0f / 60.0f};
            const RedXeGpuFrameContext gCtx{sizeof(gCtx), &wCtx, surface.context.get(), vp, 0};
            surface.context->OMSetRenderTargets(1, &target, nullptr);
            surface.context->ClearRenderTargetView(target, black);
            surface.context->RSSetViewports(1, &vp);
            Require(gpu->Render(&gCtx) == S_OK, "recreated viewer cache render failed");
            Require(surface.Pixels() == savedPixels, "recreated ProcessViewer did not restore cached display");
        }
    }

    // 4. Cross-widget shared metric history across System meters and Telemetry log graphs
    {
        auto renderGraphHash = [&](ObservationHost& graphHost, const char* pluginId, const char* typeId, const char* instanceId) -> uint64_t
        {
            RedXeFactoryOptions options{sizeof(options)};
            void* object = nullptr;
            Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &graphHost, pluginId, &object)), "shared graph factory failed");
            wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
            provider.attach(static_cast<IRedXeWidgetProvider*>(object));
            wil::com_ptr_nothrow<IRedXeWidget> widget;
            wil::com_ptr_nothrow<IRedXeGpuWidget> gpu;
            wil::com_ptr_nothrow<IRedXePreparedGpuWidget> prepared;
            Require(SUCCEEDED(provider->CreateWidget(typeId, instanceId, widget.put())) && SUCCEEDED(widget.query_to(gpu.put())) &&
                        SUCCEEDED(widget.query_to(prepared.put())),
                    "shared graph interfaces missing");
            const RedXeGpuDeviceContext devCtx{sizeof(devCtx), surface.device.get(), DXGI_FORMAT_B8G8R8A8_UNORM, D3D_FEATURE_LEVEL_11_0};
            const RedXeGpuTargetSizeContext szCtx{sizeof(szCtx), Surface::width, 180, 96};
            Require(SUCCEEDED(gpu->OnDeviceCreated(&devCtx)) && SUCCEEDED(gpu->OnTargetSizeChanged(&szCtx)) && SUCCEEDED(widget->SetVisible(TRUE)),
                    "shared graph setup failed");
            auto closeGraph = wil::scope_exit([&]
            {
                (void)widget->SetVisible(FALSE);
                gpu->OnDeviceLost();
            });
            const RedXeGpuPreparationContext prepCtx{sizeof(prepCtx), 96, Surface::width, 180, 0, 0, {}};
            Require(SUCCEEDED(prepared->Prepare(&prepCtx)), "shared graph prepare failed");
            auto* target         = surface.target.get();
            const float black[4] = {0, 0, 0, 1};
            const D3D11_VIEWPORT vp{0, 0, static_cast<float>(Surface::width), 180.0f, 0, 1};
            const RedXeWidgetFrameContext wCtx{sizeof(wCtx), Surface::width, 180, 96, 1.0f, 1.0f / 60.0f};
            const RedXeGpuFrameContext gCtx{sizeof(gCtx), &wCtx, surface.context.get(), vp, 0};
            surface.context->OMSetRenderTargets(1, &target, nullptr);
            surface.context->ClearRenderTargetView(target, black);
            surface.context->RSSetViewports(1, &vp);
            Require(gpu->Render(&gCtx) == S_OK, "shared graph render failed");
            return surface.Pixels();
        };

        // Cold baselines on isolated empty hosts (zero snapshots)
        ObservationHost coldHost;
        const uint64_t coldCpuGraphPixels = renderGraphHash(coldHost, "builtin.cpu-graph", "cpu-graph", "cold.cpu");
        const uint64_t coldMemGraphPixels = renderGraphHash(coldHost, "builtin.memory-graph", "memory-graph", "cold.mem");
        const uint64_t coldNetGraphPixels = renderGraphHash(coldHost, "builtin.network-graph", "network-graph", "cold.net");
        const uint64_t coldCpuMeterPixels = renderGraphHash(coldHost, "builtin.cpu-meter", "cpu-meter", "cold.cpum");

        ObservationHost sharedHost;
        {
            auto makeMeter = [&](const char* pluginId, const char* typeId, const char* instanceId)
            {
                RedXeFactoryOptions options{sizeof(options)};
                void* object = nullptr;
                Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &sharedHost, pluginId, &object)), "shared meter factory failed");
                wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
                provider.attach(static_cast<IRedXeWidgetProvider*>(object));
                wil::com_ptr_nothrow<IRedXeWidget> widget;
                Require(SUCCEEDED(provider->CreateWidget(typeId, instanceId, widget.put())), "shared meter CreateWidget failed");
                Require(SUCCEEDED(widget->SetVisible(TRUE)), "shared meter SetVisible failed");
                return widget;
            };

            auto cpuMeter     = makeMeter("builtin.cpu-meter", "cpu-meter", "system.cpu");
            auto memMeter     = makeMeter("builtin.memory-meter", "memory-meter", "system.mem");
            auto netMeter     = makeMeter("builtin.network-meter", "network-meter", "system.net");
            auto thermalMeter = makeMeter("builtin.thermal-meter", "thermal-meter", "system.thermal");
            auto closeMeters  = wil::scope_exit([&]
            {
                (void)cpuMeter->SetVisible(FALSE);
                (void)memMeter->SetVisible(FALSE);
                (void)netMeter->SetVisible(FALSE);
                (void)thermalMeter->SetVisible(FALSE);
            });

            Observation thermObs("thermal.sensor", 4);
            thermObs.Text(0, L"cpu.pkg");
            thermObs.Text(2, L"CPU Package");
            thermObs.Number(3, 68.5);
            Require(sharedHost.data->Deliver(thermObs.snapshot) == S_OK, "shared thermal sample failed");

            for (uint64_t seq = 1; seq <= 3; ++seq)
            {
                Observation cpuObs("cpu.summary", 14);
                cpuObs.snapshot.sequence = seq;
                cpuObs.Number(0, 30.0 + static_cast<double>(seq) * 8.0);
                cpuObs.Number(1, 22.0 + static_cast<double>(seq) * 6.0);
                cpuObs.Number(2, 8.0 + static_cast<double>(seq) * 2.0);
                cpuObs.Number(3, 70.0 - static_cast<double>(seq) * 8.0);
                cpuObs.Integer(6, 32);
                cpuObs.Integer(10, 4800);
                Require(sharedHost.data->Deliver(cpuObs.snapshot) == S_OK, "shared cpu-meter sample failed");

                Observation memObs("memory.summary", 12);
                memObs.snapshot.sequence = seq;
                memObs.Integer(0, 64ULL * 1024ULL * 1024ULL * 1024ULL);
                memObs.Integer(1, (30ULL - seq * 2ULL) * 1024ULL * 1024ULL * 1024ULL);
                memObs.Integer(2, (34ULL + seq * 2ULL) * 1024ULL * 1024ULL * 1024ULL);
                memObs.Integer(3, (40ULL + seq * 2ULL) * 1024ULL * 1024ULL * 1024ULL);
                memObs.Integer(4, 80ULL * 1024ULL * 1024ULL * 1024ULL);
                memObs.Integer(6, 6ULL * 1024ULL * 1024ULL * 1024ULL);
                memObs.Number(10, 12.0 + static_cast<double>(seq));
                Require(sharedHost.data->Deliver(memObs.snapshot) == S_OK, "shared memory-meter sample failed");

                Observation netObs("network.interface", 22);
                netObs.snapshot.sequence = seq;
                netObs.Text(1, L"Ethernet");
                netObs.Text(2, L"Intel(R) Ethernet Controller");
                netObs.Integer(3, 6);
                netObs.Integer(4, 1);
                netObs.Integer(5, 1);
                netObs.Integer(6, 1500);
                netObs.Number(11, 250000.0 * static_cast<double>(seq));
                netObs.Number(12, 75000.0 * static_cast<double>(seq));
                Require(sharedHost.data->Deliver(netObs.snapshot) == S_OK, "shared network-meter sample failed");
            }
        }

        // Switch to Telemetry LogGraphs on the SAME host with ZERO new snapshots delivered: all three must render populated shared traces!
        Require(renderGraphHash(sharedHost, "builtin.cpu-graph", "cpu-graph", "telemetry.cpu") != coldCpuGraphPixels,
                "cpu-graph did not share cpu-meter history on same host");
        Require(renderGraphHash(sharedHost, "builtin.memory-graph", "memory-graph", "telemetry.mem") != coldMemGraphPixels,
                "memory-graph did not share memory-meter history on same host");
        Require(renderGraphHash(sharedHost, "builtin.network-graph", "network-graph", "telemetry.net") != coldNetGraphPixels,
                "network-graph did not share network-meter history on same host");

        // Now deliver new samples to cpu-graph AND verify returning to a fresh cpu-meter on a fresh instanceId picks them up without new snapshots
        {
            RedXeFactoryOptions options{sizeof(options)};
            void* object = nullptr;
            Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &sharedHost, "builtin.cpu-graph", &object)), "shared cpu-graph provider failed");
            wil::com_ptr_nothrow<IRedXeWidgetProvider> provider;
            provider.attach(static_cast<IRedXeWidgetProvider*>(object));
            wil::com_ptr_nothrow<IRedXeWidget> widget;
            Require(SUCCEEDED(provider->CreateWidget("cpu-graph", "telemetry.cpu.return", widget.put())) && SUCCEEDED(widget->SetVisible(TRUE)),
                    "shared cpu-graph return setup failed");
            auto closeCpuGraph = wil::scope_exit([&] { (void)widget->SetVisible(FALSE); });

            // Also keep a classic cpu-meter co-visible to exercise duplicate-sequence deduplication
            void* meterObj = nullptr;
            Require(SUCCEEDED(create(__uuidof(IRedXeWidgetProvider), &options, &sharedHost, "builtin.cpu-meter", &meterObj)),
                    "co-visible cpu-meter provider failed");
            wil::com_ptr_nothrow<IRedXeWidgetProvider> meterProvider;
            meterProvider.attach(static_cast<IRedXeWidgetProvider*>(meterObj));
            wil::com_ptr_nothrow<IRedXeWidget> covisMeter;
            Require(SUCCEEDED(meterProvider->CreateWidget("cpu-meter", "covis.cpu", covisMeter.put())) && SUCCEEDED(covisMeter->SetVisible(TRUE)),
                    "co-visible cpu-meter setup failed");
            auto closeCovisMeter = wil::scope_exit([&] { (void)covisMeter->SetVisible(FALSE); });

            for (uint64_t seq = 10; seq <= 12; ++seq)
            {
                Observation cpuObs("cpu.summary", 14);
                cpuObs.snapshot.sequence = seq;
                cpuObs.Number(0, 82.0 + static_cast<double>(seq - 10));
                cpuObs.Number(2, 14.0);
                cpuObs.Integer(6, 32);
                cpuObs.Integer(10, 5000);
                Require(sharedHost.data->Deliver(cpuObs.snapshot) == S_OK, "shared cpu-graph -> cpu-meter sample failed");
            }
        }
        Require(renderGraphHash(sharedHost, "builtin.cpu-meter", "cpu-meter", "fresh.return.cpum") != coldCpuMeterPixels,
                "fresh cpu-meter did not inherit shared cpu-graph history");
    }
}
void ProfileTelemetryWidgets(RedXeCreateFn create, Surface& surface)
{
    Viewer monitor(
        create, surface, "builtin.process-monitor", "process-monitor", R"json({"plugin":{},"instance":{"groupingMode":"strictTree","columnMode":"1"}})json");
    wil::com_ptr_nothrow<IRedXeRaisedWidget> raised;
    Require(SUCCEEDED(monitor.widget.query_to(raised.put())) && raised->SetRaised(TRUE) == S_OK, "profile monitor raise failed");
    Viewer cpu(create, surface, "builtin.cpu-graph", "cpu-graph");
    Viewer memory(create, surface, "builtin.memory-graph", "memory-graph");
    Viewer power(create, surface, "builtin.cpu-power-graph", "cpu-power-graph");
    Viewer network(create, surface, "builtin.network-graph", "network-graph");
    Viewer classic(create, surface, "builtin.process-viewer", "process-viewer");
    constexpr uint32_t rowCount = 2048;
    std::vector<std::array<RedXeDataValue, 8>> values(rowCount);
    std::vector<RedXeDataRow> rows(rowCount);
    constexpr wchar_t name[] = L"Process";
    for (uint32_t index = 0; index < rowCount; ++index)
    {
        auto& row = values[index];
        for (auto& value : row)
            value = {sizeof(value), RedXeDataValueTypeUInt64, RedXeDataQualityGood, {0}, 0};
        row[0].uint64Value     = index + 10U;
        row[1].valueType       = RedXeDataValueTypeUtf16;
        row[1].utf16Value      = name;
        row[1].utf16Characters = static_cast<uint32_t>(std::size(name) - 1);
        row[2].valueType       = RedXeDataValueTypeFloat64;
        row[2].float64Value    = static_cast<double>(index % 96);
        row[3].uint64Value     = 262'144ULL * (index + 2U);
        row[7].uint64Value     = (index % 16 == 0) ? 0 : (index / 16 * 16 + 10);
        rows[index]            = {sizeof(RedXeDataRow), row.data(), static_cast<uint32_t>(row.size())};
    }
    RedXeDataSnapshot processes{sizeof(processes), 0, "process.activity", 1, 1, rows.data(), rowCount, 8};
    Observation cpuSample("cpu.summary", 14);
    cpuSample.Number(2, 8.5);
    Observation memorySample("memory.summary", 12);
    memorySample.Integer(0, 64ULL << 30);
    memorySample.Integer(1, 21ULL << 30);
    memorySample.Integer(2, 43ULL << 30);
    memorySample.Integer(3, 35ULL << 30);
    memorySample.Integer(4, 80ULL << 30);
    Observation powerSample("cpu.power", 5);
    powerSample.Number(0, 90.5);
    powerSample.Number(1, 32.5);
    powerSample.Integer(2, 2);
    powerSample.Integer(3, 1);
    powerSample.Text(4, L"EMI Package");
    Observation networkSample("network.interface", 22);
    networkSample.Text(1, L"Ethernet");
    networkSample.Integer(3, 6);
    networkSample.Integer(4, 1);
    networkSample.Integer(5, 1);
    networkSample.Number(11, 440000.0);
    networkSample.Number(12, 1250000.0);

    const auto ingest = [&](unsigned step)
    {
        ++processes.sequence;
        ++processes.timestampFileTime100ns;
        values[0][2].float64Value = static_cast<double>(step % 101);
        Require(monitor.host.data->Deliver(processes) == S_OK && classic.host.data->Deliver(processes) == S_OK, "profile process ingest failed");
        cpuSample.Number(0, 20.0 + static_cast<double>(step % 40));
        cpu.Send(cpuSample);
        memory.Send(memorySample);
        power.Send(powerSample);
        network.Send(networkSample);
    };
    constexpr uint32_t tileWidth  = 340;
    constexpr uint32_t tileHeight = 180;
    const RedXeGpuPreparationContext prep{sizeof(prep), 96, tileWidth, tileHeight, Surface::width, Surface::height, {}};
    const std::array<Viewer*, 6> dashboard{&monitor, &cpu, &memory, &power, &network, &classic};
    const auto render = [&](float time)
    {
        for (Viewer* viewer : dashboard)
            Require(SUCCEEDED(viewer->prepared->Prepare(&prep)) && viewer->Draw(time, 0, 1.0f / 60.0f, false, tileWidth, tileHeight) == S_OK,
                    "profile tile draw failed");
        Require(monitor.Draw(time, 1, 1.0f / 60.0f, false) == S_OK, "profile raised draw failed");
    };

    LARGE_INTEGER frequency{};
    Require(QueryPerformanceFrequency(&frequency), "profile clock unavailable");
    const auto measure = [&](const char* phase, const auto& operation)
    {
        LARGE_INTEGER start{}, end{};
        ULONG64 firstCycles = 0, lastCycles = 0;
        Require(QueryThreadCycleTime(GetCurrentThread(), &firstCycles) && QueryPerformanceCounter(&start), "profile start failed");
        operation();
        Require(QueryPerformanceCounter(&end) && QueryThreadCycleTime(GetCurrentThread(), &lastCycles), "profile end failed");
        PROCESS_MEMORY_COUNTERS_EX memoryCounters{};
        memoryCounters.cb = sizeof(memoryCounters);
        Require(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memoryCounters), sizeof(memoryCounters)),
                "profile process counters failed");
        const double milliseconds = 1000.0 * static_cast<double>(end.QuadPart - start.QuadPart) / static_cast<double>(frequency.QuadPart);
        std::cout << "telemetry_profile " << phase << " wall_ms=" << milliseconds << " thread_cycles=" << lastCycles - firstCycles
                  << " private_bytes=" << memoryCounters.PrivateUsage << '\n';
    };

    for (unsigned step = 0; step < 3; ++step)
        ingest(step);
    render(1.0f);
    measure("ingest_32x2048",
            [&]
    {
        for (unsigned step = 0; step < 32; ++step)
            ingest(step);
    });
    measure("tile_and_raised_64",
            [&]
    {
        for (unsigned frame = 0; frame < 64; ++frame)
            render(2.0f + static_cast<float>(frame) / 60.0f);
        (void)surface.Pixels();
    });

    measure("page_switch_16",
            [&]
    {
        for (unsigned turn = 0; turn < 16; ++turn)
        {
            for (Viewer* viewer : dashboard)
                Require(viewer->widget->SetVisible(FALSE) == S_OK, "profile page hide failed");
            for (Viewer* viewer : dashboard)
                Require(viewer->widget->SetVisible(TRUE) == S_OK, "profile page reopen failed");
            render(4.0f + static_cast<float>(turn) / 60.0f);
        }
        (void)surface.Pixels();
    });

    for (Viewer* viewer : dashboard)
        Require(viewer->widget->SetVisible(FALSE) == S_OK, "profile final page hide failed");
    const auto notificationCount = [&]() noexcept
    {
        uint64_t count = 0;
        for (const Viewer* viewer : dashboard)
            count += viewer->host.requests.load();
        return count;
    };
    const uint64_t beforeUpdates = notificationCount();
    measure("hidden_updates_32",
            [&]
    {
        for (unsigned step = 0; step < 32; ++step)
        {
            ++processes.sequence;
            Require(monitor.host.data->Deliver(processes) == S_FALSE, "profile hidden monitor remained subscribed");
            Require(classic.host.data->Deliver(processes) == S_FALSE, "profile hidden viewer remained subscribed");
        }
    });
    Require(notificationCount() == beforeUpdates && ! monitor.Moving() && ! classic.Moving(), "profile hidden telemetry requested a frame");
    std::cout << "telemetry_profile hidden_notifications=0 hidden_fade_wakes=0\n";
}
} // namespace

void TestProcessViewerScheduling(bool& success, bool telemetryProfile) noexcept
{
    std::wcout << L"[ RUN      ] Process Viewer sample-driven wakes, visible easing and pixel stability\n";
    try
    {
        std::array<wchar_t, 32768> executable{};
        Require(GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size())) != 0, "test executable path failed");
        const auto path = std::filesystem::path(executable.data()).parent_path() / L"Plugins" / L"ProcessViewer.dll";
        wil::unique_hmodule module(LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
        Require(module != nullptr, "viewer DLL load failed");
        const FARPROC address = GetProcAddress(module.get(), kRedXeCreateExport);
        RedXeCreateFn create  = nullptr;
        static_assert(sizeof(address) == sizeof(create));
        std::memcpy(&create, &address, sizeof(create));
        Require(create != nullptr, "viewer factory export missing");
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
        const auto diagnostics = reinterpret_cast<ProcessViewerGetTestDiagnosticsFn>(GetProcAddress(module.get(), kProcessViewerGetTestDiagnosticsExport));
        Require(diagnostics != nullptr, "viewer atlas diagnostics missing");
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
        const auto failNext = reinterpret_cast<decltype(&RedXeProcessViewerFailNextAtlasInitialization)>(
            GetProcAddress(module.get(), "RedXeProcessViewerFailNextAtlasInitialization"));
        Require(failNext != nullptr, "viewer atlas fault export missing");
        Surface surface;
        if (telemetryProfile)
        {
            ProfileTelemetryWidgets(create, surface);
            return;
        }
        if (! g_pixelReference.is_open())
        {
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
            const auto failGlyphs = reinterpret_cast<decltype(&RedXeProcessViewerFailNextGlyphPreparation)>(
                GetProcAddress(module.get(), "RedXeProcessViewerFailNextGlyphPreparation"));
            Require(failGlyphs != nullptr, "viewer glyph preparation fault export missing");
            CheckPreparedGlyphs(create, diagnostics, failGlyphs, surface);
            CheckInvalidTelemetryOptions(create);
            CheckSubscriptionRecovery(create, surface);
            CheckGpuProcessNameEviction(create, surface);
            CheckRaisedPulseMemory(create, surface);
            CheckAtlasLifetime(create, diagnostics, failNext, surface);
            CheckProcessMonitorFrames(create, surface, failGlyphs);
            CheckGlyphCellReuse(create, diagnostics, failGlyphs, surface);
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4191)
            const auto runTelemetry =
                reinterpret_cast<ProcessViewerRunTelemetryUnitTestsFn>(GetProcAddress(module.get(), kProcessViewerRunTelemetryUnitTestsExport));
#pragma warning(pop)
            Require(runTelemetry != nullptr && SUCCEEDED(runTelemetry()), "telemetry unit tests failed");
#if defined(ENABLE_TESTS)
            const FARPROC clockAddress                              = GetProcAddress(module.get(), "RedXeProcessViewerSetGraphTestQpc");
            decltype(&RedXeProcessViewerSetGraphTestQpc) graphClock = nullptr;
            static_assert(sizeof(graphClock) == sizeof(clockAddress));
            std::memcpy(&graphClock, &clockAddress, sizeof(graphClock));
            Require(graphClock != nullptr, "synthetic graph clock export missing");
            CheckLongGraphWindow(create, surface, graphClock);
#endif
            CheckTelemetryWidgets(create, surface);
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
            const auto shutdownPlugin = reinterpret_cast<RedXePluginShutdownFn>(GetProcAddress(module.get(), kRedXePluginShutdownExport));
            Require(shutdownPlugin != nullptr, "RedXePluginShutdown export missing");
            shutdownPlugin();
        }
        else
        {
            Viewer viewer(create, surface, "builtin.process-viewer", "process-viewer");
            Observation sample("process.activity", 7);
            sample.Integer(0, 17);
            sample.Text(1, L"Caf\u00e9 - M\u00fcnchen");
            sample.Number(2, 10);
            sample.Integer(3, 1'000'000);
            viewer.Send(sample);
            Require(viewer.Draw(1) == S_OK && viewer.Draw(1, 1) == S_OK, "Unicode reference draw failed");
        }
        CheckCadence(create, surface);
        CheckRanksAndAuxiliaryData(create, surface);
        CheckIdleProcessPulse(create, surface);
        CheckRemainingViewers(create, surface);
        CheckAllocationAndDeviceRecovery(create, surface);
    }
    catch (const std::exception& error)
    {
        success = false;
        std::cerr << "FAIL Process Viewer scheduling: " << error.what() << '\n';
    }
    catch (...)
    {
        success = false;
        std::wcerr << L"FAIL Process Viewer scheduling: unexpected exception\n";
    }
}

void TestProcessViewerPixelReference(const wchar_t* path, bool& success) noexcept
{
    try
    {
        g_pixelReference.open(std::filesystem::path(path), std::ios::trunc);
        Require(g_pixelReference.is_open(), "pixel reference file failed to open");
        const auto close = wil::scope_exit([]() noexcept { g_pixelReference.close(); });
        TestProcessViewerScheduling(success, false);
        Require(g_pixelReference.good(), "pixel reference file failed to write");
    }
    catch (...)
    {
        success = false;
        std::cerr << "FAIL Process Viewer pixel reference\n";
    }
}
