#define REDXE_PLUGIN_EXPORTS
#include "LogGraphWidget.h"

#include "LogTraceGpu.h"
#include "PlugInterfaces/Data.h"
#include "PlugInterfaces/FactoryImpl.h"
#include "ProcessViewerHistoryCache.h"
#include "ViewerGpu.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <new>
#include <string_view>
#include <utility>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

namespace
{
constexpr char kSystemDataPluginId[]           = "builtin.system-data";
constexpr uint32_t kRingCapacity               = ProcessViewerCache::kLogGraphMaxSamples;
constexpr uint32_t kMaxSplinePoints            = 1024;
constexpr float kPanelInset                    = 4.0f;
constexpr float kPadFloorPx                    = 10.0f;
constexpr float kHairline                      = 0.22f;
constexpr float kMuted                         = 0.62f;
constexpr float kTextR                         = 0.92f;
constexpr float kTextG                         = 0.92f;
constexpr float kTextB                         = 0.94f;
constexpr double kLogKneeSeconds               = kLogTraceDefaultKneeSeconds;
constexpr double kEdgeEaseSeconds              = 0.25;
constexpr double kNetLogFloorBytes             = 1024.0;
constexpr uint64_t kIfOperStatusUp             = 1;
constexpr uint64_t kMediaConnectStateConnected = 1;
constexpr uint64_t kIfTypeSoftwareLoopback     = 24;

struct PanelColor final
{
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

[[nodiscard]] PanelColor PanelColorFromOptions(const RedXeFactoryOptions* options) noexcept
{
    const uint32_t rgb = RedXeBackgroundRgb(options);
    return {static_cast<float>((rgb >> 16U) & 0xFFU) / 255.0f, static_cast<float>((rgb >> 8U) & 0xFFU) / 255.0f, static_cast<float>(rgb & 0xFFU) / 255.0f};
}

[[nodiscard]] bool ParseQuotedString(std::string_view value, std::string_view& out) noexcept
{
    if (value.size() < 2 || value.front() != '"' || value.back() != '"')
    {
        return false;
    }
    out = value.substr(1, value.size() - 2);
    return true;
}

[[nodiscard]] int64_t QueryQpcNow() noexcept
{
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

[[nodiscard]] double QueryQpcFrequency() noexcept
{
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    return freq.QuadPart > 0 ? static_cast<double>(freq.QuadPart) : 10000000.0;
}

[[nodiscard]] float SmootherStep(float t) noexcept
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

[[nodiscard]] bool TakeU64(const RedXeDataValue& value, uint64_t& out) noexcept
{
    if (value.valueType != RedXeDataValueTypeUInt64 || value.quality != RedXeDataQualityGood)
    {
        return false;
    }
    out = value.uint64Value;
    return true;
}

[[nodiscard]] bool TakeF64(const RedXeDataValue& value, double& out) noexcept
{
    if (value.valueType != RedXeDataValueTypeFloat64 || value.quality != RedXeDataQualityGood || ! std::isfinite(value.float64Value))
    {
        return false;
    }
    out = value.float64Value;
    return true;
}

[[nodiscard]] bool ContainsInsensitive(const wchar_t* text, uint32_t characters, const wchar_t* needle) noexcept
{
    if (! text || ! needle || needle[0] == L'\0')
    {
        return false;
    }
    const size_t nLen = wcslen(needle);
    if (nLen == 0 || characters < nLen)
    {
        return false;
    }
    for (size_t i = 0; i + nLen <= characters; ++i)
    {
        if (CompareStringOrdinal(text + i, static_cast<int>(nLen), needle, static_cast<int>(nLen), TRUE) == CSTR_EQUAL)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool IsFilterAdapterName(const wchar_t* text, uint32_t characters) noexcept
{
    return ContainsInsensitive(text, characters, L"WFP") || ContainsInsensitive(text, characters, L"QoS Packet") ||
           ContainsInsensitive(text, characters, L"Native MAC") || ContainsInsensitive(text, characters, L"Lightweight Filter") ||
           ContainsInsensitive(text, characters, L"LightWeight Filter") || ContainsInsensitive(text, characters, L"Kernel Debug");
}

void FormatBitsPerSecond(wchar_t* buffer, uint32_t capacity, double bytesPerSec, bool available) noexcept
{
    if (! available || ! std::isfinite(bytesPerSec))
    {
        (void)swprintf_s(buffer, capacity, L"--");
        return;
    }
    const double bits = std::max(0.0, bytesPerSec * 8.0);
    if (bits >= 1000000000.0)
    {
        (void)swprintf_s(buffer, capacity, L"%.2f Gbps", bits / 1000000000.0);
    }
    else if (bits >= 1000000.0)
    {
        (void)swprintf_s(buffer, capacity, L"%.1f Mbps", bits / 1000000.0);
    }
    else if (bits >= 1000.0)
    {
        (void)swprintf_s(buffer, capacity, L"%.0f Kbps", bits / 1000.0);
    }
    else
    {
        (void)swprintf_s(buffer, capacity, L"%.0f bps", bits);
    }
}

void FormatLogAgeLabel(wchar_t* buffer, uint32_t capacity, double ageSeconds) noexcept
{
    if (! std::isfinite(ageSeconds) || ageSeconds <= 0.5)
    {
        (void)swprintf_s(buffer, capacity, L"now");
        return;
    }
    if (ageSeconds < 60.0)
    {
        (void)swprintf_s(buffer, capacity, L"%.0fs", ageSeconds);
        return;
    }
    const double rem = std::fmod(ageSeconds, 60.0);
    if (rem < 0.5 || rem > 59.5)
    {
        (void)swprintf_s(buffer, capacity, L"%.0fm", std::round(ageSeconds / 60.0));
        return;
    }
    (void)swprintf_s(buffer, capacity, L"%.0fs", ageSeconds);
}

struct TracePointSample final
{
    int64_t qpcTicks    = 0;
    double primary      = 0.0;
    double secondary    = 0.0;
    double tertiary     = 0.0;
    bool primaryValid   = false;
    bool secondaryValid = false;
    bool tertiaryValid  = false;
};

struct GraphState final
{
    std::array<TracePointSample, kRingCapacity> ring{};
    uint32_t head  = 0;
    uint32_t count = 0;

    // Live metadata for headers & footers
    double primaryCurr         = 0.0;
    double primaryEdgeStart    = 0.0;
    int64_t edgeStartQpc       = 0;
    bool primaryValid          = false;
    double secondaryCurr       = 0.0;
    double secondaryEdgeStart  = 0.0;
    bool secondaryValid        = false;
    double tertiaryCurr        = 0.0;
    bool tertiaryValid         = false;
    uint64_t logicalCores      = 0;
    uint64_t freqMhz           = 0;
    uint64_t memUsedBytes      = 0;
    uint64_t memTotalBytes     = 0;
    uint64_t memAvailableBytes = 0;
    uint64_t memCachedBytes    = 0;
    double commitPercent       = 0.0;
    bool commitValid           = false;
    double observedPeak        = 0.0;
    uint32_t activeInterfaces  = 0;
    uint64_t powerSourceKind   = 0;
};

struct LogGraphScratch final
{
    std::array<float, kRingCapacity + 2U> rawX{};
    std::array<float, kRingCapacity + 2U> rawY{};
    std::array<float, kRingCapacity + 2U> tangents{};
    std::array<float, kMaxSplinePoints> evalX{};
    std::array<float, kMaxSplinePoints> evalY{};
};

class LogGraphWidget;

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class LogGraphSink final : public RedXeComObject<LogGraphSink, IRedXeDataSink>
{
public:
    LogGraphSink(LogGraphWidget& widget, uint32_t slotIndex) noexcept : _widget(&widget), _slotIndex(slotIndex)
    {
    }

    HRESULT STDMETHODCALLTYPE OnDataSnapshot(const RedXeDataSnapshot* snapshot) noexcept override;

    void Detach() noexcept
    {
        _widget = nullptr;
    }

private:
    LogGraphWidget* _widget = nullptr;
    uint32_t _slotIndex     = 0;
};
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class LogGraphWidget final
    : public RedXeComObject<LogGraphWidget, IRedXeWidget, IRedXeGpuWidget, IRedXeRaisedWidget, IRedXeInteractiveWidget, IRedXePreparedGpuWidget>
{
public:
    LogGraphWidget(wil::com_ptr_nothrow<IRedXeWidgetProvider>&& providerOwner,
                   LogGraphKind kind,
                   const LogGraphOptions& options,
                   PanelColor panelColor,
                   IRedXeHost* host,
                   uint64_t instanceHash) noexcept
        : _providerOwner(std::move(providerOwner)),
          _kind(kind),
          _options(options),
          _panelColor(panelColor),
          _host(host),
          _instanceHash(instanceHash),
          _qpcFreq(QueryQpcFrequency())
    {
    }

    ~LogGraphWidget()
    {
        for (uint32_t i = 0; i < _subCount; ++i)
        {
            _subscriptions[i].reset();
        }
        for (auto& sink : _sinks)
        {
            if (sink)
            {
                static_cast<LogGraphSink*>(sink.get())->Detach();
                sink.reset();
            }
        }
        if (_gpuHeld.exchange(false, std::memory_order_acq_rel))
        {
            LogTraceGpuRelease();
            ViewerGpuRelease();
        }
    }

    [[nodiscard]] HRESULT Initialize(IRedXeDataProvider& provider) noexcept
    {
        _state     = std::make_unique<GraphState>();
        _quadList  = std::make_unique<ViewerDrawList>();
        _traceList = std::make_unique<TraceDrawList>();
        _scratch   = std::make_unique<LogGraphScratch>();
        if (! _state || ! _quadList || ! _traceList || ! _scratch)
        {
            return E_OUTOFMEMORY;
        }
        LoadCacheLocked();

        const char* dataSets[2]{};
        uint32_t intervals[2]{};
        switch (_kind)
        {
            case LogGraphKind::CpuGraph:
                dataSets[0]  = "cpu.summary";
                intervals[0] = 1000;
                dataSets[1]  = "thermal.sensor";
                intervals[1] = 5000;
                break;
            case LogGraphKind::MemoryGraph:
                dataSets[0]  = "memory.summary";
                intervals[0] = 1000;
                break;
            case LogGraphKind::CpuPowerGraph:
                dataSets[0]  = "cpu.power";
                intervals[0] = 1000;
                break;
            case LogGraphKind::NetworkGraph:
                dataSets[0]  = "network.interface";
                intervals[0] = 1000;
                break;
            case LogGraphKind::Count:
            default: return E_UNEXPECTED;
        }

        for (uint32_t i = 0; i < 2; ++i)
        {
            if (! dataSets[i])
            {
                continue;
            }
            auto* sink = new (std::nothrow) LogGraphSink(*this, i);
            if (! sink)
            {
                return E_OUTOFMEMORY;
            }
            _sinks[i].attach(sink);
            const RedXeDataSubscriptionOptions opts{sizeof(RedXeDataSubscriptionOptions), dataSets[i], intervals[i]};
            const HRESULT res = provider.Subscribe(&opts, _sinks[i].get(), _subscriptions[i].put());
            if (FAILED(res))
            {
                _sinks[i].reset();
                return res;
            }
            ++_subCount;
        }
        return S_OK;
    }

    HRESULT Ingest(uint32_t slotIndex, const RedXeDataSnapshot* snapshot) noexcept
    {
        if (! snapshot || snapshot->sizeBytes != sizeof(RedXeDataSnapshot) || ! snapshot->dataSetId || (snapshot->rowCount > 0 && ! snapshot->rows))
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }

        const int64_t nowQpc = QueryQpcNow();
        AcquireSRWLockExclusive(&_lock);
        const HRESULT res = [&]() noexcept
        {
            switch (_kind)
            {
                case LogGraphKind::CpuGraph: return (slotIndex == 0) ? IngestCpu(snapshot, nowQpc) : IngestThermal(snapshot);
                case LogGraphKind::MemoryGraph: return IngestMemory(snapshot, nowQpc);
                case LogGraphKind::CpuPowerGraph: return IngestCpuPower(snapshot, nowQpc);
                case LogGraphKind::NetworkGraph: return IngestNetwork(snapshot, nowQpc);
                case LogGraphKind::Count:
                default: return E_UNEXPECTED;
            }
        }();
        ReleaseSRWLockExclusive(&_lock);
        return res;
    }

    HRESULT STDMETHODCALLTYPE SetVisible(BOOL visible) noexcept override
    {
        const bool show     = visible != FALSE;
        const bool previous = _visible.exchange(show, std::memory_order_acq_rel);
        if (previous == show)
        {
            return S_OK;
        }
        if (show)
        {
            AcquireSRWLockExclusive(&_lock);
            if (_state && ProcessViewerCache::GetSharedMetricLatestQpc(_kind, reinterpret_cast<uintptr_t>(_host)) > _state->edgeStartQpc)
            {
                LoadCacheLocked();
            }
            ReleaseSRWLockExclusive(&_lock);
        }
        for (uint32_t i = 0; i < _subCount; ++i)
        {
            if (_subscriptions[i])
            {
                const HRESULT res = _subscriptions[i]->SetActive(show ? TRUE : FALSE);
                if (FAILED(res))
                {
                    return res;
                }
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CollectPersistentSettings(char* jsonUtf8, uint32_t capacityBytes, uint32_t* writtenBytes) noexcept override
    {
        return RedXeCollectNoPersistentSettings(jsonUtf8, capacityBytes, writtenBytes);
    }

    HRESULT STDMETHODCALLTYPE GetRaisedExtent(RedXeRaisedExtent* extent) noexcept override
    {
        if (! extent)
        {
            return E_POINTER;
        }
        *extent = RedXeRaisedExtentHalf;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetRaised(BOOL raised) noexcept override
    {
        _raised = raised != FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPointer(const RedXePointerEvent* event) noexcept override
    {
        if (! event)
        {
            return E_POINTER;
        }
        if (event->sizeBytes != sizeof(RedXePointerEvent))
        {
            return E_INVALIDARG;
        }
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE OnDragOver(float, float) noexcept override
    {
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE OnDragLeave() noexcept override
    {
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE OnDrop(const RedXeDropEvent*) noexcept override
    {
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceCreated(const RedXeGpuDeviceContext* context) noexcept override
    {
        if (! context || context->sizeBytes != sizeof(RedXeGpuDeviceContext) || ! context->device)
        {
            return E_INVALIDARG;
        }
        if (context->featureLevel < D3D_FEATURE_LEVEL_11_0)
        {
            return E_NOTIMPL;
        }
        HRESULT result = ViewerGpuAcquire(context->device);
        if (SUCCEEDED(result))
        {
            result = LogTraceGpuAcquire(context->device);
            if (FAILED(result))
            {
                ViewerGpuRelease();
                return result;
            }
            _gpuHeld.store(true, std::memory_order_release);
            _staticGlyphsPrepared = false;
        }
        return result;
    }

    void STDMETHODCALLTYPE OnDeviceLost() noexcept override
    {
        if (_gpuHeld.exchange(false, std::memory_order_acq_rel))
        {
            LogTraceGpuRelease();
            ViewerGpuRelease();
        }
        _staticGlyphsPrepared = false;
    }

    HRESULT STDMETHODCALLTYPE OnTargetSizeChanged(const RedXeGpuTargetSizeContext* context) noexcept override
    {
        if (! context || context->sizeBytes != sizeof(RedXeGpuTargetSizeContext))
        {
            return E_INVALIDARG;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Prepare(const RedXeGpuPreparationContext* context) noexcept override
    {
        if (! context || context->sizeBytes != sizeof(RedXeGpuPreparationContext))
        {
            return E_INVALIDARG;
        }
        if (! _visible.load(std::memory_order_acquire))
        {
            return S_FALSE;
        }
        if (! _gpuHeld.load(std::memory_order_acquire))
        {
            return E_UNEXPECTED;
        }
        if (_staticGlyphsPrepared)
        {
            return S_FALSE;
        }
        ViewerGpuResources* resources = ViewerGpuGet();
        if (! resources)
        {
            return E_UNEXPECTED;
        }
        const auto releaseFonts           = wil::scope_exit([resources]() noexcept { resources->ReleasePreparationFonts(); });
        constexpr wchar_t kCommonGlyphs[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.,:/%-\u00B0\u00B7 ";
        HRESULT res                       = resources->EnsureGlyphs(kCommonGlyphs, static_cast<uint32_t>(wcslen(kCommonGlyphs)));
        if (FAILED(res))
        {
            return res;
        }
        resources->UploadDirtyGlyphs();
        _staticGlyphsPrepared = true;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Render(const RedXeGpuFrameContext* context) noexcept override
    {
        if (! context || context->sizeBytes != sizeof(RedXeGpuFrameContext) || ! context->widget || ! context->deviceContext)
        {
            return E_INVALIDARG;
        }
        const RedXeWidgetFrameContext& frame = *context->widget;
        if (frame.sizeBytes != sizeof(RedXeWidgetFrameContext))
        {
            return E_INVALIDARG;
        }
        if (frame.widthPixels == 0 || frame.heightPixels == 0)
        {
            return S_OK;
        }
        ViewerGpuResources* viewerGpu = ViewerGpuGet();
        if (! viewerGpu)
        {
            return E_UNEXPECTED;
        }

        const float width    = static_cast<float>(frame.widthPixels);
        const float height   = static_cast<float>(frame.heightPixels);
        const int64_t nowQpc = QueryQpcNow();

        _quadList->Reset();
        _traceList->Reset();

        AcquireSRWLockShared(&_lock);
        BuildFrame(*viewerGpu, *_quadList, *_traceList, width, height, frame.dpi, nowQpc);
        ReleaseSRWLockShared(&_lock);

        // Draw chrome + typography first, then overlay logarithmic traces & grid inside plot box
        HRESULT res = viewerGpu->Render(context->deviceContext, width, height, *_quadList);
        if (SUCCEEDED(res) && _traceList->Count() >= 3)
        {
            res = LogTraceGpuRender(context->deviceContext, width, height, *_traceList);
        }
        return res;
    }

private:
    void LoadCacheLocked() noexcept
    {
        if (! _state)
        {
            return;
        }
        auto cacheScratch = std::make_unique<ProcessViewerCache::CachedLogGraphSnapshot>();
        if (! cacheScratch)
        {
            return;
        }
        ProcessViewerCache::CachedLogGraphSnapshot& src = *cacheScratch;
        if (! ProcessViewerCache::LoadLogGraph(_kind, reinterpret_cast<uintptr_t>(_host), _instanceHash, src) || src.count == 0)
        {
            return;
        }
        GraphState& st        = *_state;
        st                    = GraphState{};
        st.count              = std::min(src.count, kRingCapacity);
        st.head               = src.head % kRingCapacity;
        st.primaryCurr        = src.primaryCurr;
        st.primaryEdgeStart   = src.primaryEdgeStart;
        st.edgeStartQpc       = src.edgeStartQpc;
        st.primaryValid       = src.primaryValid;
        st.secondaryCurr      = src.secondaryCurr;
        st.secondaryEdgeStart = src.secondaryEdgeStart;
        st.secondaryValid     = src.secondaryValid;
        st.tertiaryCurr       = src.tertiaryCurr;
        st.tertiaryValid      = src.tertiaryValid;
        st.logicalCores       = src.logicalCores;
        st.freqMhz            = src.freqMhz;
        st.memUsedBytes       = src.memUsedBytes;
        st.memTotalBytes      = src.memTotalBytes;
        st.memAvailableBytes  = src.memAvailableBytes;
        st.memCachedBytes     = src.memCachedBytes;
        st.commitPercent      = src.commitPercent;
        st.commitValid        = src.commitValid;
        st.observedPeak       = src.observedPeak;
        st.activeInterfaces   = src.activeInterfaces;
        st.powerSourceKind    = src.powerSourceKind;
        for (uint32_t i = 0; i < kRingCapacity; ++i)
        {
            const ProcessViewerCache::CachedTracePoint& pt = src.ring[i];
            st.ring[i]                                     = TracePointSample{
                pt.qpcTicks,
                static_cast<double>(pt.primary),
                static_cast<double>(pt.secondary),
                static_cast<double>(pt.tertiary),
                pt.PrimaryValid(),
                pt.SecondaryValid(),
                pt.TertiaryValid(),
            };
        }
    }

    void PushSample(double primary, bool pOk, double secondary, bool sOk, double tertiary, bool tOk, int64_t nowQpc) noexcept
    {
        GraphState& st     = *_state;
        const uint32_t idx = (st.head + st.count) % kRingCapacity;
        st.ring[idx]       = TracePointSample{nowQpc, primary, secondary, tertiary, pOk, sOk, tOk};
        if (st.count < kRingCapacity)
        {
            ++st.count;
        }
        else
        {
            st.head = (st.head + 1U) % kRingCapacity;
        }
        st.primaryEdgeStart   = st.primaryValid ? st.primaryCurr : primary;
        st.secondaryEdgeStart = st.secondaryValid ? st.secondaryCurr : secondary;
        st.primaryCurr        = primary;
        st.primaryValid       = pOk;
        st.secondaryCurr      = secondary;
        st.secondaryValid     = sOk;
        st.tertiaryCurr       = tertiary;
        st.tertiaryValid      = tOk;
        st.edgeStartQpc       = nowQpc;
        if (pOk)
        {
            st.observedPeak = std::max(st.observedPeak, primary);
        }
        if (sOk && _kind == LogGraphKind::NetworkGraph)
        {
            st.observedPeak = std::max(st.observedPeak, secondary);
        }
    }

    [[nodiscard]] HRESULT IngestCpu(const RedXeDataSnapshot* snapshot, int64_t nowQpc) noexcept
    {
        if (! RedXeAsciiEqualsIgnoreCase(snapshot->dataSetId, "cpu.summary") || snapshot->columnCount < 14 || snapshot->rowCount == 0)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        const RedXeDataRow& row = snapshot->rows[0];
        if (row.sizeBytes != sizeof(RedXeDataRow) || ! row.values || row.valueCount < 11)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        double total        = 0.0;
        double kernel       = 0.0;
        const bool pOk      = TakeF64(row.values[0], total);
        const bool kOk      = TakeF64(row.values[2], kernel);
        uint64_t cores      = 0;
        uint64_t mhz        = 0;
        const bool hasCores = TakeU64(row.values[6], cores);
        if (hasCores)
        {
            _state->logicalCores = cores;
        }
        const bool hasMhz = TakeU64(row.values[10], mhz);
        if (hasMhz)
        {
            _state->freqMhz = mhz;
        }
        const double clampedTotal  = std::clamp(total, 0.0, 100.0);
        const double clampedKernel = std::clamp(kernel, 0.0, 100.0);
        PushSample(clampedTotal, pOk, clampedKernel, kOk, _state->tertiaryCurr, _state->tertiaryValid, nowQpc);

        ProcessViewerCache::SharedMetricSample shared{};
        shared.qpcTicks        = nowQpc;
        shared.sequence        = snapshot->sequence;
        shared.primary         = clampedTotal;
        shared.primaryValid    = pOk;
        shared.secondary       = clampedKernel;
        shared.secondaryValid  = kOk;
        shared.tertiary        = _state->tertiaryCurr;
        shared.tertiaryValid   = _state->tertiaryValid;
        shared.logicalCores    = cores;
        shared.hasLogicalCores = hasCores;
        shared.freqMhz         = mhz;
        shared.hasFreqMhz      = hasMhz;
        shared.priority        = ProcessViewerCache::kMetricPriorityDirect;
        ProcessViewerCache::AppendSharedMetricSample(LogGraphKind::CpuGraph, reinterpret_cast<uintptr_t>(_host), shared);
        return S_OK;
    }

    [[nodiscard]] HRESULT IngestThermal(const RedXeDataSnapshot* snapshot) noexcept
    {
        if (! RedXeAsciiEqualsIgnoreCase(snapshot->dataSetId, "thermal.sensor") || snapshot->columnCount < 4)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        double maxTemp = 0.0;
        bool hasTemp   = false;
        for (uint32_t i = 0; i < snapshot->rowCount; ++i)
        {
            const RedXeDataRow& r = snapshot->rows[i];
            if (r.sizeBytes == sizeof(RedXeDataRow) && r.values && r.valueCount >= 4)
            {
                double t = 0.0;
                if (TakeF64(r.values[3], t) && t > 0.0 && t < 150.0)
                {
                    maxTemp = hasTemp ? std::max(maxTemp, t) : t;
                    hasTemp = true;
                }
            }
        }
        if (hasTemp)
        {
            _state->tertiaryCurr  = maxTemp;
            _state->tertiaryValid = true;
            ProcessViewerCache::UpdateSharedCpuThermal(reinterpret_cast<uintptr_t>(_host), maxTemp);
        }
        return S_OK;
    }

    [[nodiscard]] HRESULT IngestMemory(const RedXeDataSnapshot* snapshot, int64_t nowQpc) noexcept
    {
        if (! RedXeAsciiEqualsIgnoreCase(snapshot->dataSetId, "memory.summary") || snapshot->columnCount < 8 || snapshot->rowCount == 0)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        const RedXeDataRow& row = snapshot->rows[0];
        if (row.sizeBytes != sizeof(RedXeDataRow) || ! row.values || row.valueCount < 8)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        uint64_t totalB  = 0;
        uint64_t availB  = 0;
        uint64_t usedB   = 0;
        uint64_t cLimitB = 0;
        uint64_t cUsedB  = 0;
        uint64_t cachedB = 0;
        const bool okTot = TakeU64(row.values[0], totalB);
        const bool okAvl = TakeU64(row.values[1], availB);
        const bool okUse = TakeU64(row.values[2], usedB);
        (void)TakeU64(row.values[3], cUsedB);
        (void)TakeU64(row.values[4], cLimitB);
        (void)TakeU64(row.values[6], cachedB);

        if (okTot && totalB > 0)
        {
            const uint64_t u          = okUse ? usedB : (okAvl && totalB >= availB ? totalB - availB : 0);
            const double pct          = std::clamp(100.0 * static_cast<double>(u) / static_cast<double>(totalB), 0.0, 100.0);
            const double cPct         = (cLimitB > 0) ? 100.0 * static_cast<double>(cUsedB) / static_cast<double>(cLimitB) : 0.0;
            _state->memTotalBytes     = totalB;
            _state->memUsedBytes      = u;
            _state->memAvailableBytes = okAvl ? availB : (totalB >= u ? totalB - u : 0);
            _state->memCachedBytes    = cachedB;
            _state->commitPercent     = std::clamp(cPct, 0.0, 100.0);
            _state->commitValid       = cLimitB > 0;
            PushSample(pct, true, _state->commitPercent, cLimitB > 0, 0.0, false, nowQpc);

            ProcessViewerCache::SharedMetricSample shared{};
            shared.qpcTicks          = nowQpc;
            shared.sequence          = snapshot->sequence;
            shared.primary           = pct;
            shared.primaryValid      = true;
            shared.secondary         = _state->commitPercent;
            shared.secondaryValid    = (cLimitB > 0);
            shared.memUsedBytes      = _state->memUsedBytes;
            shared.memTotalBytes     = _state->memTotalBytes;
            shared.memAvailableBytes = _state->memAvailableBytes;
            shared.memCachedBytes    = _state->memCachedBytes;
            shared.hasMemoryBytes    = true;
            shared.commitPercent     = _state->commitPercent;
            shared.hasCommitPercent  = (cLimitB > 0);
            shared.priority          = ProcessViewerCache::kMetricPriorityDirect;
            ProcessViewerCache::AppendSharedMetricSample(LogGraphKind::MemoryGraph, reinterpret_cast<uintptr_t>(_host), shared);
        }
        return S_OK;
    }

    [[nodiscard]] HRESULT IngestCpuPower(const RedXeDataSnapshot* snapshot, int64_t nowQpc) noexcept
    {
        if (! RedXeAsciiEqualsIgnoreCase(snapshot->dataSetId, "cpu.power") || snapshot->columnCount < 5 || snapshot->rowCount == 0)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        const RedXeDataRow& row = snapshot->rows[0];
        if (row.sizeBytes != sizeof(RedXeDataRow) || ! row.values || row.valueCount < 5)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        double pkgW    = 0.0;
        double corW    = 0.0;
        uint64_t sk    = 0;
        const bool pOk = TakeF64(row.values[0], pkgW);
        const bool cOk = TakeF64(row.values[1], corW);
        (void)TakeU64(row.values[3], sk);
        _state->powerSourceKind = sk;
        const double clampedPkg = std::max(0.0, pkgW);
        const double clampedCor = std::max(0.0, corW);
        PushSample(clampedPkg, pOk, clampedCor, cOk, 0.0, false, nowQpc);

        ProcessViewerCache::SharedMetricSample shared{};
        shared.qpcTicks           = nowQpc;
        shared.sequence           = snapshot->sequence;
        shared.primary            = clampedPkg;
        shared.primaryValid       = pOk;
        shared.secondary          = clampedCor;
        shared.secondaryValid     = cOk;
        shared.powerSourceKind    = sk;
        shared.hasPowerSourceKind = true;
        shared.priority           = ProcessViewerCache::kMetricPriorityDirect;
        ProcessViewerCache::AppendSharedMetricSample(LogGraphKind::CpuPowerGraph, reinterpret_cast<uintptr_t>(_host), shared);
        return S_OK;
    }

    [[nodiscard]] HRESULT IngestNetwork(const RedXeDataSnapshot* snapshot, int64_t nowQpc) noexcept
    {
        if (! RedXeAsciiEqualsIgnoreCase(snapshot->dataSetId, "network.interface") || snapshot->columnCount < 13)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        double rxRateSum  = 0.0;
        double txRateSum  = 0.0;
        uint32_t upCount  = 0;
        bool anyAvailable = false;
        for (uint32_t i = 0; i < snapshot->rowCount; ++i)
        {
            const RedXeDataRow& r = snapshot->rows[i];
            if (r.sizeBytes != sizeof(RedXeDataRow) || ! r.values || r.valueCount < 13)
            {
                continue;
            }
            if ((r.values[1].valueType == RedXeDataValueTypeUtf16 && r.values[1].quality == RedXeDataQualityGood &&
                 IsFilterAdapterName(r.values[1].utf16Value, r.values[1].utf16Characters)) ||
                (r.values[2].valueType == RedXeDataValueTypeUtf16 && r.values[2].quality == RedXeDataQualityGood &&
                 IsFilterAdapterName(r.values[2].utf16Value, r.values[2].utf16Characters)))
            {
                continue;
            }
            uint64_t ifType = 0;
            if (TakeU64(r.values[3], ifType) && ifType == kIfTypeSoftwareLoopback)
            {
                continue;
            }
            uint64_t operStatus = 0;
            if (! TakeU64(r.values[4], operStatus) || operStatus != kIfOperStatusUp)
            {
                continue;
            }
            uint64_t media     = 0;
            const bool mediaOk = TakeU64(r.values[5], media);
            if (mediaOk && media != 0 && media != kMediaConnectStateConnected)
            {
                continue;
            }
            ++upCount;
            double rx       = 0.0;
            double tx       = 0.0;
            const bool rxOk = TakeF64(r.values[11], rx);
            const bool txOk = TakeF64(r.values[12], tx);
            if (rxOk || txOk)
            {
                rxRateSum += std::max(0.0, rx);
                txRateSum += std::max(0.0, tx);
                anyAvailable = true;
            }
        }
        _state->activeInterfaces = upCount;
        PushSample(rxRateSum, anyAvailable, txRateSum, anyAvailable, 0.0, false, nowQpc);

        ProcessViewerCache::SharedMetricSample shared{};
        shared.qpcTicks            = nowQpc;
        shared.sequence            = snapshot->sequence;
        shared.primary             = rxRateSum;
        shared.primaryValid        = anyAvailable;
        shared.secondary           = txRateSum;
        shared.secondaryValid      = anyAvailable;
        shared.activeInterfaces    = upCount;
        shared.hasActiveInterfaces = true;
        shared.priority            = ProcessViewerCache::kMetricPriorityDirect;
        ProcessViewerCache::AppendSharedMetricSample(LogGraphKind::NetworkGraph, reinterpret_cast<uintptr_t>(_host), shared);
        return S_OK;
    }

    [[nodiscard]] bool UseLogY() const noexcept
    {
        if (_options.yScale == LogGraphYScale::Log)
        {
            return true;
        }
        if (_options.yScale == LogGraphYScale::Linear)
        {
            return false;
        }
        return _kind == LogGraphKind::NetworkGraph;
    }

    [[nodiscard]] double ComputeCeiling() const noexcept
    {
        const GraphState& st = *_state;
        switch (_kind)
        {
            case LogGraphKind::CpuGraph:
            case LogGraphKind::MemoryGraph: return 100.0;
            case LogGraphKind::CpuPowerGraph:
            {
                const double peak = std::max(st.observedPeak, 45.0);
                if (peak <= 65.0)
                    return 65.0;
                if (peak <= 125.0)
                    return 125.0;
                if (peak <= 250.0)
                    return 250.0;
                return std::ceil(peak / 50.0) * 50.0;
            }
            case LogGraphKind::NetworkGraph:
            {
                const double peak = std::max(st.observedPeak, 128000.0); // min 1 Mbps scale
                double decade     = 10000.0;
                while (decade < peak && decade < 1.0e11)
                {
                    decade *= 10.0;
                }
                return decade;
            }
            case LogGraphKind::Count:
            default: return 100.0;
        }
    }

    [[nodiscard]] float ValueToNormalizedY(double value, double ceiling) const noexcept
    {
        if (UseLogY())
        {
            const double floorV   = (_kind == LogGraphKind::NetworkGraph) ? kNetLogFloorBytes : 1.0;
            const double safeCeil = std::max(ceiling, floorV * 10.0);
            const double clamped  = std::max(value, floorV);
            const float norm      = static_cast<float>(std::log10(clamped / floorV) / std::log10(safeCeil / floorV));
            return std::clamp(norm, 0.0f, 1.0f);
        }
        const double safeCeil = std::max(ceiling, 1.0);
        return std::clamp(static_cast<float>(value / safeCeil), 0.0f, 1.0f);
    }

    void AccentColor(float& r, float& g, float& b) const noexcept
    {
        switch (_kind)
        {
            case LogGraphKind::CpuGraph:
                r = 0.22f;
                g = 0.82f;
                b = 0.64f;
                break; // Teal/Mint
            case LogGraphKind::MemoryGraph:
                r = 0.66f;
                g = 0.39f;
                b = 0.96f;
                break; // Violet
            case LogGraphKind::CpuPowerGraph:
                r = 0.95f;
                g = 0.71f;
                b = 0.25f;
                break; // Warm Amber
            case LogGraphKind::NetworkGraph:
                r = 0.30f;
                g = 0.72f;
                b = 1.00f;
                break; // Ice Blue
            case LogGraphKind::Count:
            default:
                r = 0.82f;
                g = 0.84f;
                b = 0.88f;
                break;
        }
    }

    [[nodiscard]] bool SecondarySeriesStyle(float& r, float& g, float& b, float& lineA, float& fillA, float& halfStrokeW, float& dartA) const noexcept
    {
        switch (_kind)
        {
            case LogGraphKind::CpuGraph:
                r           = 0.88f;
                g           = 0.36f;
                b           = 0.32f;
                lineA       = 0.80f;
                fillA       = 0.06f;
                halfStrokeW = 1.15f;
                dartA       = 0.88f;
                return true;
            case LogGraphKind::MemoryGraph:
                r           = 0.90f;
                g           = 0.66f;
                b           = 0.23f;
                lineA       = 0.62f;
                fillA       = 0.0f;
                halfStrokeW = 1.05f;
                dartA       = 0.88f;
                return true;
            case LogGraphKind::NetworkGraph:
                r           = 0.96f;
                g           = 0.58f;
                b           = 0.26f;
                lineA       = 0.82f;
                fillA       = 0.05f;
                halfStrokeW = 1.25f;
                dartA       = 0.90f;
                return true;
            case LogGraphKind::CpuPowerGraph:
            case LogGraphKind::Count:
            default:
                r           = 0.0f;
                g           = 0.0f;
                b           = 0.0f;
                lineA       = 0.0f;
                fillA       = 0.0f;
                halfStrokeW = 0.0f;
                dartA       = 0.0f;
                return false;
        }
    }

    void SeriesLegendLabels(const wchar_t*& primaryLabel, const wchar_t*& secondaryLabel) const noexcept
    {
        switch (_kind)
        {
            case LogGraphKind::CpuGraph:
                primaryLabel   = L"Total";
                secondaryLabel = L"Kernel";
                break;
            case LogGraphKind::MemoryGraph:
                primaryLabel   = L"RAM";
                secondaryLabel = L"Commit";
                break;
            case LogGraphKind::CpuPowerGraph:
                primaryLabel   = L"Package";
                secondaryLabel = nullptr;
                break;
            case LogGraphKind::NetworkGraph:
                primaryLabel   = L"RX";
                secondaryLabel = L"TX";
                break;
            case LogGraphKind::Count:
            default:
                primaryLabel   = nullptr;
                secondaryLabel = nullptr;
                break;
        }
    }

    void EmitSeriesSpline(TraceDrawList& trace,
                          float plotX,
                          float plotY,
                          float plotW,
                          float plotH,
                          int64_t nowQpc,
                          double ceiling,
                          bool isPrimary,
                          float lineR,
                          float lineG,
                          float lineB,
                          float lineA,
                          float fillA,
                          float halfStrokeW) const noexcept
    {
        const GraphState& st = *_state;
        if (st.count == 0 || ! _scratch)
        {
            return;
        }

        const double winSec = static_cast<double>(_options.timeWindowSeconds);
        const float edgeT   = SmootherStep(static_cast<float>(std::max(0.0, static_cast<double>(nowQpc - st.edgeStartQpc) / _qpcFreq) / kEdgeEaseSeconds));
        const float minY    = plotY + 1.5f;
        const float maxY    = plotY + plotH - 1.5f;

        float* rawX       = _scratch->rawX.data();
        float* rawY       = _scratch->rawY.data();
        uint32_t rawCount = 0;

        bool hasPrevOut   = false;
        double prevOutAge = 0.0;
        double prevOutVal = 0.0;

        for (uint32_t i = 0; i < st.count; ++i)
        {
            const TracePointSample& smp = st.ring[(st.head + i) % kRingCapacity];
            const bool valid            = isPrimary ? smp.primaryValid : smp.secondaryValid;
            if (! valid)
            {
                continue;
            }
            const double ageSec = std::max(0.0, static_cast<double>(nowQpc - smp.qpcTicks) / _qpcFreq);
            double v            = isPrimary ? smp.primary : smp.secondary;
            if (i + 1 == st.count)
            {
                const double edgeStart = isPrimary ? st.primaryEdgeStart : st.secondaryEdgeStart;
                v                      = edgeStart + (v - edgeStart) * static_cast<double>(edgeT);
            }
            if (ageSec > winSec)
            {
                hasPrevOut = true;
                prevOutAge = ageSec;
                prevOutVal = v;
                continue;
            }
            if (rawCount == 0 && hasPrevOut && prevOutAge > ageSec)
            {
                // Interpolate exact value crossing the left plot border (age == winSec) so points scroll cleanly out without cliffing.
                const double span   = prevOutAge - ageSec;
                const double frac   = (span > 1e-6) ? std::clamp((winSec - ageSec) / span, 0.0, 1.0) : 0.0;
                const double vBound = v + (prevOutVal - v) * frac;
                const float normB   = ValueToNormalizedY(vBound, ceiling);
                rawX[rawCount]      = plotX;
                rawY[rawCount]      = std::clamp(plotY + plotH - normB * plotH, minY, maxY);
                ++rawCount;
                hasPrevOut = false;
            }

            const float normX = LogTraceTimeNormalizedX(ageSec, winSec, kLogKneeSeconds);
            float px          = plotX + normX * plotW;
            if (rawCount > 0)
            {
                px = std::max(px, rawX[rawCount - 1]);
            }
            const float normY = ValueToNormalizedY(v, ceiling);
            rawX[rawCount]    = px;
            rawY[rawCount]    = std::clamp(plotY + plotH - normY * plotH, minY, maxY);
            ++rawCount;
        }

        if (rawCount < 2)
        {
            if (rawCount == 1)
            {
                const float xs[2]{plotX, plotX + plotW};
                const float ys[2]{rawY[0], rawY[0]};
                trace.AddLineRibbonAndFill(xs, ys, 2, plotY + plotH, halfStrokeW, lineR, lineG, lineB, lineA, lineR, lineG, lineB, fillA, fillA > 0.0f);
            }
            return;
        }

        // Extend live rightmost sample smoothly to the right edge at t=0
        if (rawX[rawCount - 1] < plotX + plotW - 0.5f)
        {
            rawX[rawCount] = plotX + plotW;
            rawY[rawCount] = rawY[rawCount - 1];
            ++rawCount;
        }

        const uint32_t evalCount = EvaluateStableLogSpline(
            rawX, rawY, rawCount, minY, maxY, _scratch->tangents.data(), _scratch->evalX.data(), _scratch->evalY.data(), kMaxSplinePoints);
        if (evalCount >= 2)
        {
            trace.AddLineRibbonAndFill(_scratch->evalX.data(),
                                       _scratch->evalY.data(),
                                       evalCount,
                                       plotY + plotH,
                                       halfStrokeW,
                                       lineR,
                                       lineG,
                                       lineB,
                                       lineA,
                                       lineR,
                                       lineG,
                                       lineB,
                                       fillA,
                                       fillA > 0.002f);
        }
    }

    void BuildFrame(
        ViewerGpuResources& viewerGpu, ViewerDrawList& quads, TraceDrawList& trace, float width, float height, uint32_t dpi, int64_t nowQpc) const noexcept
    {
        const GraphState& st = *_state;
        const float pad      = std::clamp(std::min(width, height) * 0.045f, kPadFloorPx, 16.0f);
        const float dpiScale = std::clamp(static_cast<float>(dpi == 0 ? 96U : dpi) / 96.0f, 1.0f, 2.5f);
        const float chromeW  = std::max(1.0f, width - kPanelInset * 2.0f);
        const float chromeH  = std::max(1.0f, height - kPanelInset * 2.0f);
        (void)quads.AddFill(kPanelInset, kPanelInset, chromeW, chromeH, _panelColor.r, _panelColor.g, _panelColor.b, 1.0f, 6.0f);
        (void)quads.AddStroke(kPanelInset + 0.5f, kPanelInset + 0.5f, chromeW - 1.0f, chromeH - 1.0f, kHairline, kHairline, kHairline, 0.9f, 6.0f, 1.0f);

        float acR = 0.5f;
        float acG = 0.8f;
        float acB = 0.7f;
        AccentColor(acR, acG, acB);

        const LogGraphCatalogEntry& meta = kLogGraphCatalog[static_cast<size_t>(_kind)];
        const float innerW               = std::max(16.0f, width - pad * 2.0f);
        const float titlePx              = std::clamp(height * 0.13f, 16.0f, 26.0f);
        const float subPx                = std::clamp(titlePx * 0.66f, 11.0f, 17.0f);
        const bool showSubtitle          = height >= 115.0f;
        const float titleW               = viewerGpu.MeasureText(meta.typeName, static_cast<uint32_t>(wcslen(meta.typeName)), titlePx);

        // Compact colored accent pill on left of header title
        (void)quads.AddFill(pad, pad + titlePx * 0.18f, 3.5f, titlePx * 0.68f, acR, acG, acB, 0.95f, 1.5f);
        (void)viewerGpu.AppendText(quads, pad + 8.0f, pad, titlePx, 0.88f, 0.88f, 0.90f, 1.0f, meta.typeName, static_cast<uint32_t>(wcslen(meta.typeName)));

        wchar_t hero[48]{};
        wchar_t subtitle[96]{};
        const double ceiling = ComputeCeiling();
        const float edgeT =
            st.count > 0 ? SmootherStep(static_cast<float>(std::max(0.0, static_cast<double>(nowQpc - st.edgeStartQpc) / _qpcFreq) / kEdgeEaseSeconds)) : 1.0f;
        const double shownPrimary = st.primaryValid ? (st.primaryEdgeStart + (st.primaryCurr - st.primaryEdgeStart) * static_cast<double>(edgeT)) : 0.0;
        const double shownSecondary =
            st.secondaryValid ? (st.secondaryEdgeStart + (st.secondaryCurr - st.secondaryEdgeStart) * static_cast<double>(edgeT)) : 0.0;

        switch (_kind)
        {
            case LogGraphKind::CpuGraph:
            {
                if (st.primaryValid)
                {
                    (void)swprintf_s(hero, 48, L"%.1f%%", shownPrimary);
                }
                else
                {
                    (void)swprintf_s(hero, 48, L"--");
                }
                if (st.logicalCores > 0)
                {
                    const double ghz = static_cast<double>(st.freqMhz) / 1000.0;
                    if (st.tertiaryValid)
                    {
                        (void)swprintf_s(subtitle, 96, L"%llu logical \u00B7 %.2f GHz \u00B7 %.0f\u00B0C", st.logicalCores, ghz, st.tertiaryCurr);
                    }
                    else
                    {
                        (void)swprintf_s(subtitle, 96, L"%llu logical \u00B7 %.2f GHz", st.logicalCores, ghz);
                    }
                }
                break;
            }
            case LogGraphKind::MemoryGraph:
            {
                constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
                if (st.primaryValid && st.memTotalBytes > 0)
                {
                    (void)swprintf_s(hero,
                                     48,
                                     L"%.1f / %.1f GB (%.0f%%)",
                                     static_cast<double>(st.memUsedBytes) / kGiB,
                                     static_cast<double>(st.memTotalBytes) / kGiB,
                                     shownPrimary);
                    (void)swprintf_s(subtitle,
                                     96,
                                     L"Avail %.1f GB \u00B7 Cached %.1f GB",
                                     static_cast<double>(st.memAvailableBytes) / kGiB,
                                     static_cast<double>(st.memCachedBytes) / kGiB);
                }
                else
                {
                    (void)swprintf_s(hero, 48, L"--");
                }
                break;
            }
            case LogGraphKind::CpuPowerGraph:
            {
                if (st.primaryValid)
                {
                    (void)swprintf_s(hero, 48, L"%.1f W", shownPrimary);
                    (void)swprintf_s(subtitle, 96, L"%s \u00B7 Peak %.0f W", st.powerSourceKind == 1 ? L"EMI" : L"Energy Meter", st.observedPeak);
                }
                else
                {
                    (void)swprintf_s(hero, 48, L"--");
                    (void)swprintf_s(subtitle, 96, L"CPU energy telemetry unavailable");
                }
                break;
            }
            case LogGraphKind::NetworkGraph:
            {
                const double totalRate = (st.primaryValid ? shownPrimary : 0.0) + (st.secondaryValid ? shownSecondary : 0.0);
                FormatBitsPerSecond(hero, 48, totalRate, st.primaryValid || st.secondaryValid);
                wchar_t rxBuf[24]{};
                wchar_t txBuf[24]{};
                FormatBitsPerSecond(rxBuf, 24, shownPrimary, st.primaryValid);
                FormatBitsPerSecond(txBuf, 24, shownSecondary, st.secondaryValid);
                (void)swprintf_s(subtitle, 96, L"%u up \u00B7 RX %s \u00B7 TX %s \u00B7 Log Y", st.activeInterfaces, rxBuf, txBuf);
                break;
            }
            case LogGraphKind::Count:
            default: break;
        }

        // Reserve clear space on the top-right when raised so the host overlay '×' button never overlaps the KPI readout.
        const float raisedRightReserve = _raised ? (36.0f * dpiScale) : 0.0f;
        const uint32_t heroLen         = static_cast<uint32_t>(wcsnlen(hero, 48));
        const float heroW              = viewerGpu.MeasureText(hero, heroLen, titlePx);
        const float heroX              = std::max(pad + 8.0f + titleW + 10.0f, pad + innerW - raisedRightReserve - heroW);
        if (heroX + heroW <= pad + innerW - raisedRightReserve + 2.0f)
        {
            (void)viewerGpu.AppendText(quads, heroX, pad, titlePx, acR, acG, acB, 1.0f, hero, heroLen);
        }

        // Compact color-matched series legend in header bar (drawn whenever horizontal room before hero KPI allows)
        float secR                  = 0.0f;
        float secG                  = 0.0f;
        float secB                  = 0.0f;
        float secLineA              = 0.0f;
        float secFillA              = 0.0f;
        float secHalfW              = 0.0f;
        float secDartA              = 0.0f;
        const bool hasSecondaryLine = SecondarySeriesStyle(secR, secG, secB, secLineA, secFillA, secHalfW, secDartA);

        const wchar_t* primLegend = nullptr;
        const wchar_t* secLegend  = nullptr;
        SeriesLegendLabels(primLegend, secLegend);
        if (primLegend)
        {
            const float legendStartX  = pad + 8.0f + titleW + 14.0f;
            const float legendPx      = std::clamp(titlePx * 0.56f, 11.0f, 15.0f);
            constexpr float swatchW   = 10.0f;
            constexpr float swatchH   = 2.5f;
            constexpr float swatchGap = 4.0f;
            constexpr float itemGap   = 12.0f;
            const uint32_t pLen       = static_cast<uint32_t>(wcslen(primLegend));
            const float pW            = viewerGpu.MeasureText(primLegend, pLen, legendPx);
            const bool showSecLegend  = hasSecondaryLine && secLegend != nullptr;
            const uint32_t sLen       = showSecLegend ? static_cast<uint32_t>(wcslen(secLegend)) : 0U;
            const float sW            = showSecLegend ? viewerGpu.MeasureText(secLegend, sLen, legendPx) : 0.0f;
            const float totalLegendW  = swatchW + swatchGap + pW + (showSecLegend ? (itemGap + swatchW + swatchGap + sW) : 0.0f);
            if (legendStartX + totalLegendW <= heroX - 12.0f)
            {
                const float textY   = pad + (titlePx - legendPx) * 0.62f;
                const float swatchY = textY + legendPx * 0.52f - swatchH * 0.5f;
                (void)quads.AddFill(legendStartX, swatchY, swatchW, swatchH, acR, acG, acB, 0.96f, 1.0f);
                (void)viewerGpu.AppendText(quads, legendStartX + swatchW + swatchGap, textY, legendPx, acR, acG, acB, 0.94f, primLegend, pLen);
                if (showSecLegend)
                {
                    const float sx = legendStartX + swatchW + swatchGap + pW + itemGap;
                    (void)quads.AddFill(sx, swatchY, swatchW, swatchH, secR, secG, secB, std::max(0.85f, secLineA), 1.0f);
                    (void)viewerGpu.AppendText(quads, sx + swatchW + swatchGap, textY, legendPx, secR, secG, secB, 0.92f, secLegend, sLen);
                }
            }
        }

        float contentTop = pad + titlePx + 4.0f;
        if (showSubtitle && subtitle[0] != L'\0')
        {
            const uint32_t subLen = static_cast<uint32_t>(wcsnlen(subtitle, 96));
            (void)viewerGpu.AppendText(quads, pad, contentTop, subPx, kMuted, kMuted, kMuted, 0.9f, subtitle, subLen);
            contentTop += subPx + 5.0f;
        }

        const bool showAxis        = height >= 120.0f;
        const float axisPx         = std::clamp(height * 0.068f, 10.5f, 13.5f);
        const float axisStripH     = showAxis ? (axisPx + 4.0f) : 0.0f;
        const float plotX          = pad;
        const float plotY          = contentTop;
        const float plotH          = std::max(12.0f, height - pad - plotY - axisStripH);
        const float pointerGutterW = std::clamp(plotH * 0.088f, 8.5f, 12.0f);
        const float plotW          = std::max(24.0f, innerW - pointerGutterW);
        if (plotH < 14.0f || plotW < 24.0f)
        {
            return;
        }

        // Recessed dark plot interior & subtle hairline border
        (void)quads.AddFill(plotX, plotY, plotW, plotH, 0.035f, 0.035f, 0.042f, 1.0f, 3.0f);
        (void)quads.AddStroke(plotX, plotY, plotW, plotH, kHairline, kHairline, kHairline, 0.55f, 3.0f, 1.0f);

        // Base-10 logarithmic vertical gridlines (major decades 1/10/100s + subtle 60s landmark + minor 2..9 subdivisions)
        const double winSec = static_cast<double>(_options.timeWindowSeconds);
        std::array<double, 64> tickAges{};
        std::array<bool, 64> tickMajor{};
        const uint32_t tickCount = BuildLogTimeGridTicks(winSec, tickAges.data(), tickMajor.data(), static_cast<uint32_t>(tickAges.size()));
        float lastDrawnX         = plotX + plotW + 10.0f;
        float lastMajorX         = plotX + plotW + 10.0f;
        for (uint32_t i = 0; i < tickCount; ++i)
        {
            const float gx    = plotX + LogTraceTimeNormalizedX(tickAges[i], winSec, kLogKneeSeconds) * plotW;
            const bool major  = tickMajor[i];
            const bool oneMin = std::fabs(tickAges[i] - 60.0) < 0.01;
            if (major)
            {
                if (lastMajorX - gx < 2.0f)
                {
                    continue;
                }
                lastMajorX = gx;
                lastDrawnX = gx;
                trace.AddQuad(gx, plotY + 1.0f, 1.0f, plotH - 2.0f, 0.36f, 0.38f, 0.44f, 0.40f);
            }
            else if (oneMin)
            {
                if (lastDrawnX - gx < 2.0f)
                {
                    continue;
                }
                lastDrawnX = gx;
                trace.AddQuad(gx, plotY + 1.0f, 1.0f, plotH - 2.0f, 0.33f, 0.35f, 0.41f, 0.30f);
            }
            else
            {
                if (lastDrawnX - gx < 3.0f)
                {
                    continue;
                }
                lastDrawnX = gx;
                trace.AddQuad(gx, plotY + 1.0f, 1.0f, plotH - 2.0f, 0.28f, 0.30f, 0.35f, 0.19f);
            }
        }
        for (uint32_t rowLine = 1; rowLine <= 3; ++rowLine)
        {
            const float gy = plotY + plotH * (static_cast<float>(rowLine) * 0.25f);
            trace.AddQuad(plotX + 1.0f, gy, plotW - 2.0f, 1.0f, 0.24f, 0.24f, 0.28f, 0.30f);
        }

        // Subtle time landmarks along bottom of the logarithmic time axis
        if (showAxis)
        {
            const float axisY = plotY + plotH + 2.5f;
            wchar_t winLabel[16]{};
            FormatLogAgeLabel(winLabel, 16, winSec);
            const uint32_t winLen = static_cast<uint32_t>(wcsnlen(winLabel, 16));
            const float winW      = viewerGpu.MeasureText(winLabel, winLen, axisPx);
            const float nowW      = viewerGpu.MeasureText(L"now", 3, axisPx);
            float leftLimit       = plotX + winW + 8.0f;
            float rightLimit      = plotX + plotW - nowW - 8.0f;
            (void)viewerGpu.AppendText(quads, plotX, axisY, axisPx, kMuted, kMuted, kMuted, 0.65f, winLabel, winLen);
            if (rightLimit >= plotX + winW)
            {
                (void)viewerGpu.AppendText(quads, plotX + plotW - nowW, axisY, axisPx, kMuted, kMuted, kMuted, 0.65f, L"now", 3);
            }

            constexpr std::array<double, 5> kLandmarks{1.0, 10.0, 60.0, 300.0, 600.0};
            for (double lmAge : kLandmarks)
            {
                if (lmAge >= winSec - 0.5)
                {
                    continue;
                }
                wchar_t buf[16]{};
                FormatLogAgeLabel(buf, 16, lmAge);
                const uint32_t len = static_cast<uint32_t>(wcsnlen(buf, 16));
                const float tw     = viewerGpu.MeasureText(buf, len, axisPx);
                const float cx     = plotX + LogTraceTimeNormalizedX(lmAge, winSec, kLogKneeSeconds) * plotW;
                const float lx     = cx - tw * 0.5f;
                if (lx >= leftLimit && lx + tw <= rightLimit)
                {
                    (void)viewerGpu.AppendText(quads, lx, axisY, axisPx, kMuted, kMuted, kMuted, 0.68f, buf, len);
                    rightLimit = lx - 8.0f;
                }
            }
        }

        // Draw secondary trace(s) first, then primary trace with soft translucent fill
        if (hasSecondaryLine)
        {
            EmitSeriesSpline(trace, plotX, plotY, plotW, plotH, nowQpc, ceiling, false, secR, secG, secB, secLineA, secFillA, secHalfW);
        }
        EmitSeriesSpline(trace, plotX, plotY, plotW, plotH, nowQpc, ceiling, true, acR, acG, acB, 0.96f, 0.22f, 1.65f);

        // Sleek notched level pointer dart on the right border for EVERY live series line
        const float minY = plotY + 1.5f;
        const float maxY = plotY + plotH - 1.5f;
        const float tipX = plotX + plotW - 0.5f;
        if (hasSecondaryLine && st.count > 0 && st.secondaryValid)
        {
            const float secY   = std::clamp(plotY + plotH - ValueToNormalizedY(shownSecondary, ceiling) * plotH, minY, maxY);
            const float sHalfH = std::clamp(plotH * 0.048f, 4.0f, 6.2f);
            trace.AddLevelPointer(tipX, secY, pointerGutterW - 1.0f, sHalfH, secR, secG, secB, secDartA);
        }
        if (st.count > 0 && st.primaryValid)
        {
            const float primY  = std::clamp(plotY + plotH - ValueToNormalizedY(shownPrimary, ceiling) * plotH, minY, maxY);
            const float pHalfH = std::clamp(plotH * 0.056f, 4.5f, 7.2f);
            trace.AddLevelPointer(tipX, primY, pointerGutterW, pHalfH, acR, acG, acB, 0.98f);
        }

        (void)kTextR;
        (void)kTextG;
        (void)kTextB;
    }

    wil::com_ptr_nothrow<IRedXeWidgetProvider> _providerOwner;
    LogGraphKind _kind{};
    LogGraphOptions _options{};
    PanelColor _panelColor{};
    IRedXeHost* _host      = nullptr;
    uint64_t _instanceHash = 0;
    double _qpcFreq        = 10000000.0;
    std::array<wil::com_ptr_nothrow<IRedXeDataSink>, 2> _sinks;
    std::array<wil::com_ptr_nothrow<IRedXeDataSubscription>, 2> _subscriptions;
    uint32_t _subCount = 0;
    SRWLOCK _lock      = SRWLOCK_INIT;
    std::unique_ptr<GraphState> _state;
    std::unique_ptr<ViewerDrawList> _quadList;
    std::unique_ptr<TraceDrawList> _traceList;
    std::unique_ptr<LogGraphScratch> _scratch;
    std::atomic<bool> _visible{false};
    std::atomic<bool> _gpuHeld{false};
    bool _staticGlyphsPrepared = false;
    bool _raised               = false;
};
#pragma warning(pop)

HRESULT LogGraphSink::OnDataSnapshot(const RedXeDataSnapshot* snapshot) noexcept
{
    return _widget ? _widget->Ingest(_slotIndex, snapshot) : E_UNEXPECTED;
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class LogGraphProvider final : public RedXeComObject<LogGraphProvider, IRedXeWidgetProvider>
{
public:
    LogGraphProvider(wil::com_ptr_nothrow<IRedXeDataProvider>&& dataProvider,
                     LogGraphKind kind,
                     const LogGraphOptions& options,
                     PanelColor panelColor,
                     IRedXeHost* host) noexcept
        : _dataProvider(std::move(dataProvider)),
          _kind(kind),
          _options(options),
          _panelColor(panelColor),
          _host(host)
    {
        const LogGraphCatalogEntry& meta = kLogGraphCatalog[static_cast<size_t>(kind)];
        _types[0]                        = RedXeWidgetTypeDescriptor{
            sizeof(RedXeWidgetTypeDescriptor),
            meta.typeId,
            meta.typeName,
            meta.typeDescription,
            640,
            180,
            240,
            100,
            RedXeWidgetFlagContinuousAnimation,
        };
    }

    HRESULT STDMETHODCALLTYPE GetWidgetTypes(const RedXeWidgetTypeDescriptor** descriptors, uint32_t* count) noexcept override
    {
        if (descriptors)
        {
            *descriptors = nullptr;
        }
        if (count)
        {
            *count = 0;
        }
        if (! descriptors || ! count)
        {
            return E_POINTER;
        }
        *descriptors = _types.data();
        *count       = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CreateWidget(const char* typeId, const char* instanceId, IRedXeWidget** widget) noexcept override
    {
        if (widget)
        {
            *widget = nullptr;
        }
        if (! widget)
        {
            return E_POINTER;
        }
        if (! typeId || ! instanceId || instanceId[0] == '\0')
        {
            return E_INVALIDARG;
        }
        if (! RedXeAsciiEqualsIgnoreCase(typeId, kLogGraphCatalog[static_cast<size_t>(_kind)].typeId))
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        wil::com_ptr_nothrow<IRedXeWidgetProvider> providerOwner;
        HRESULT res = QueryInterface(__uuidof(IRedXeWidgetProvider), reinterpret_cast<void**>(providerOwner.put()));
        if (FAILED(res))
        {
            return res;
        }
        auto* created =
            new (std::nothrow) LogGraphWidget(std::move(providerOwner), _kind, _options, _panelColor, _host, ProcessViewerCache::HashString(instanceId));
        if (! created)
        {
            return E_OUTOFMEMORY;
        }
        res = created->Initialize(*_dataProvider);
        if (FAILED(res))
        {
            delete created;
            return res;
        }
        *widget = static_cast<IRedXeWidget*>(created);
        return S_OK;
    }

private:
    wil::com_ptr_nothrow<IRedXeDataProvider> _dataProvider;
    LogGraphKind _kind{};
    LogGraphOptions _options{};
    PanelColor _panelColor{};
    IRedXeHost* _host = nullptr;
    std::array<RedXeWidgetTypeDescriptor, 1> _types{};
};
#pragma warning(pop)
} // namespace

HRESULT ParseLogGraphOptions(const RedXeFactoryOptions* options, LogGraphOptions& parsed) noexcept
{
    parsed = LogGraphOptions{};
    if (! options)
    {
        return S_OK;
    }
    if (options->sizeBytes != sizeof(RedXeFactoryOptions))
    {
        return E_INVALIDARG;
    }
    if (! options->configurationJsonUtf8 && options->configurationBytes == 0)
    {
        return S_OK;
    }
    if (! options->configurationJsonUtf8 || options->configurationBytes == 0 || options->configurationBytes > kRedXeMaximumFactoryConfigurationBytes)
    {
        return E_INVALIDARG;
    }

    constexpr std::string_view prefix = R"json({"plugin":{},"instance":{)json";
    constexpr std::string_view suffix = "}}";
    const std::string_view json(options->configurationJsonUtf8, options->configurationBytes);
    if (! json.starts_with(prefix) || ! json.ends_with(suffix) || json.size() < prefix.size() + suffix.size())
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    std::string_view members  = json.substr(prefix.size(), json.size() - prefix.size() - suffix.size());
    constexpr HRESULT invalid = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    bool sawWindow            = false;
    bool sawYScale            = false;

    while (! members.empty())
    {
        const size_t comma            = members.find(',');
        const std::string_view member = members.substr(0, comma);
        members                       = (comma == std::string_view::npos) ? std::string_view{} : members.substr(comma + 1);
        const size_t colon            = member.find(':');
        if (colon == std::string_view::npos)
        {
            return invalid;
        }
        const std::string_view key   = member.substr(0, colon);
        const std::string_view value = member.substr(colon + 1);

        if (key == R"json("timeWindowSeconds")json" && ! sawWindow)
        {
            uint32_t sec   = 0;
            const auto res = std::from_chars(value.data(), value.data() + value.size(), sec);
            if (value.empty() || res.ec != std::errc{} || res.ptr != value.data() + value.size() || sec < 60U || sec > 1800U)
            {
                return invalid;
            }
            parsed.timeWindowSeconds = sec;
            sawWindow                = true;
            continue;
        }
        if (key == R"json("yScale")json" && ! sawYScale)
        {
            std::string_view text;
            if (! ParseQuotedString(value, text))
            {
                return invalid;
            }
            if (text == "auto")
            {
                parsed.yScale = LogGraphYScale::Auto;
            }
            else if (text == "linear")
            {
                parsed.yScale = LogGraphYScale::Linear;
            }
            else if (text == "log")
            {
                parsed.yScale = LogGraphYScale::Log;
            }
            else
            {
                return invalid;
            }
            sawYScale = true;
            continue;
        }
        return invalid;
    }
    return S_OK;
}

HRESULT CreateLogGraphProviderFor(LogGraphKind kind, REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, void** result) noexcept
{
    if (! result)
    {
        return E_POINTER;
    }
    *result = nullptr;
    if (interfaceId != __uuidof(IRedXeWidgetProvider))
    {
        return E_NOINTERFACE;
    }
    if (! host)
    {
        return E_POINTER;
    }
    LogGraphOptions parsed{};
    HRESULT configurationResult = ParseLogGraphOptions(options, parsed);
    if (FAILED(configurationResult))
    {
        return configurationResult;
    }
    wil::com_ptr_nothrow<IRedXeDataProvider> dataProvider;
    configurationResult = host->GetDataProvider(kSystemDataPluginId, dataProvider.put());
    if (FAILED(configurationResult))
    {
        return configurationResult;
    }
    auto* provider = new (std::nothrow) LogGraphProvider(std::move(dataProvider), kind, parsed, PanelColorFromOptions(options), host);
    if (! provider)
    {
        return E_OUTOFMEMORY;
    }
    *result = static_cast<IRedXeWidgetProvider*>(provider);
    return S_OK;
}
