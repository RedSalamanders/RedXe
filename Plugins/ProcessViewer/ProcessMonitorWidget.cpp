#define REDXE_PLUGIN_EXPORTS
#include "ProcessMonitorWidget.h"

#include "PageIndicator.h"
#include "PlugInterfaces/Data.h"
#include "PlugInterfaces/FactoryImpl.h"
#include "ProcessViewerHistoryCache.h"
#include "ViewerData.h"
#include "ViewerGpu.h"
#include "WheelDetent.h"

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
constexpr char kProcessActivityDataSetId[]     = "process.activity";
constexpr uint32_t kProcessActivityIntervalMs  = 2000;
constexpr uint32_t kAnimationFrameMilliseconds = 33;
constexpr uint32_t kMaxHitRows                 = 256;
constexpr float kPanelInset                    = 4.0f;
constexpr float kPadFloorPx                    = 12.0f;
constexpr float kTitleFloorPx                  = 24.0f;
constexpr float kTextR                         = 0.92f;
constexpr float kTextG                         = 0.92f;
constexpr float kTextB                         = 0.94f;
constexpr float kMuted                         = 0.62f;
constexpr float kHairline                      = 0.22f;
constexpr float kOkR                           = 0.22f;
constexpr float kOkG                           = 0.82f;
constexpr float kOkB                           = 0.64f;
constexpr float kWarnR                         = 1.0f;
constexpr float kWarnG                         = 0.62f;
constexpr float kWarnB                         = 0.18f;
constexpr float kAccentR                       = 1.0f;
constexpr float kAccentG                       = 0.16f;
constexpr float kAccentB                       = 0.18f;
constexpr wchar_t kUpTriangle[]                = L"\u25B2";
constexpr wchar_t kDownTriangle[]              = L"\u25BC";
constexpr wchar_t kRightChevron[]              = L"\u25B8";
constexpr wchar_t kDownChevron[]               = L"\u25BE";
constexpr wchar_t kMiddleDot[]                 = L"\u00B7";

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

[[nodiscard]] bool ParseBoolLiteral(std::string_view value, bool& out) noexcept
{
    if (value == "true")
    {
        out = true;
        return true;
    }
    if (value == "false")
    {
        out = false;
        return true;
    }
    return false;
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

void AppendClippedText(ViewerGpuResources& resources,
                       ViewerDrawList& list,
                       float x,
                       float y,
                       float height,
                       float maxWidth,
                       float red,
                       float green,
                       float blue,
                       float alpha,
                       const wchar_t* text,
                       uint32_t characters) noexcept
{
    if (! text || characters == 0 || maxWidth <= 2.0f)
    {
        return;
    }
    if (resources.MeasureText(text, characters, height) <= maxWidth)
    {
        (void)resources.AppendText(list, x, y, height, red, green, blue, alpha, text, characters);
        return;
    }
    const float ellipsisW = resources.MeasureText(L"...", 3, height);
    const float budget    = std::max(0.0f, maxWidth - ellipsisW);
    uint32_t fit          = 0;
    while (fit < characters && resources.MeasureText(text, fit + 1, height) <= budget)
    {
        ++fit;
    }
    if (fit > 0)
    {
        (void)resources.AppendText(list, x, y, height, red, green, blue, alpha, text, fit);
    }
    const float usedW = fit > 0 ? resources.MeasureText(text, fit, height) : 0.0f;
    if (ellipsisW <= maxWidth)
    {
        (void)resources.AppendText(list, x + usedW, y, height, red, green, blue, alpha, L"...", 3);
    }
}

void FormatBytesCompact(wchar_t* buffer, uint32_t capacity, uint64_t bytes, bool available) noexcept
{
    if (! available)
    {
        (void)swprintf_s(buffer, capacity, L"--");
        return;
    }
    const double val = static_cast<double>(bytes);
    if (val >= 1024.0 * 1024.0 * 1024.0)
    {
        (void)swprintf_s(buffer, capacity, L"%.1fG", val / (1024.0 * 1024.0 * 1024.0));
        return;
    }
    if (val >= 1024.0 * 1024.0)
    {
        (void)swprintf_s(buffer, capacity, L"%.0fM", val / (1024.0 * 1024.0));
        return;
    }
    if (val >= 1024.0)
    {
        (void)swprintf_s(buffer, capacity, L"%.0fK", val / 1024.0);
        return;
    }
    (void)swprintf_s(buffer, capacity, L"%lluB", bytes);
}

void FormatPercentCompact(wchar_t* buffer, uint32_t capacity, float percent, bool available) noexcept
{
    if (! available || ! std::isfinite(percent))
    {
        (void)swprintf_s(buffer, capacity, L"--");
        return;
    }
    if (percent >= 99.95f)
    {
        (void)swprintf_s(buffer, capacity, L"%.0f%%", percent);
    }
    else if (percent >= 9.95f)
    {
        (void)swprintf_s(buffer, capacity, L"%.0f%%", percent);
    }
    else
    {
        (void)swprintf_s(buffer, capacity, L"%.1f%%", std::max(0.0f, percent));
    }
}

void CpuIntentColor(float percent, bool available, bool exiting, float exitAlpha, float& red, float& green, float& blue) noexcept
{
    if (exiting)
    {
        red   = 0.96f;
        green = 0.42f + (1.0f - exitAlpha) * 0.2f;
        blue  = 0.42f + (1.0f - exitAlpha) * 0.2f;
        return;
    }
    if (! available)
    {
        red   = kMuted;
        green = kMuted;
        blue  = kMuted;
        return;
    }
    if (percent >= 85.0f)
    {
        red   = kAccentR;
        green = kAccentG;
        blue  = kAccentB;
    }
    else if (percent >= 50.0f)
    {
        red   = kWarnR;
        green = kWarnG;
        blue  = kWarnB;
    }
    else if (percent >= 5.0f)
    {
        red   = kOkR;
        green = kOkG;
        blue  = kOkB;
    }
    else
    {
        red   = 0.72f;
        green = 0.74f;
        blue  = 0.78f;
    }
}

struct HitRowRect final
{
    float x           = 0.0f;
    float y           = 0.0f;
    float width       = 0.0f;
    float height      = 0.0f;
    uint64_t groupKey = 0;
};

struct HitButtonRect final
{
    float x      = 0.0f;
    float y      = 0.0f;
    float width  = 0.0f;
    float height = 0.0f;

    [[nodiscard]] bool Contains(float px, float py) const noexcept
    {
        return width > 0.0f && height > 0.0f && px >= x && px < x + width && py >= y && py < y + height;
    }
};

struct MonitorView final
{
    MonitorView() noexcept                     = default;
    MonitorView(const MonitorView&)            = delete;
    MonitorView& operator=(const MonitorView&) = delete;

    std::atomic<uint32_t> page{0};
    uint32_t pageCount = 1;
    std::array<HitRowRect, kMaxHitRows> hitRows{};
    uint32_t hitRowCount = 0;
    HitButtonRect cpuSortRect{};
    HitButtonRect memSortRect{};
    RedXePageIndicatorLayout dots{};
    RedXeWheelDetent wheelDetent{};
    bool hitReady = false;
};

struct MonitorGridLayout final
{
    float pad           = 12.0f;
    float pageStripPx   = 18.0f;
    float scale         = 1.0f;
    float titlePx       = 24.0f;
    bool showTitle      = true;
    float contentTop    = 42.0f;
    float innerW        = 0.0f;
    float innerH        = 0.0f;
    uint32_t colCount   = 1;
    float colGap        = 14.0f;
    float colW          = 0.0f;
    uint32_t rowsPerCol = 1;
    uint32_t perPage    = 1;
    bool needsPaging    = false;
    float availListH    = 0.0f;
    uint32_t pageCount  = 1;
    uint32_t pageIndex  = 0;
    float rowH          = 30.0f;
    float textPx        = 18.0f;
    float badgePx       = 15.0f;
    float chevPx        = 19.0f;
    uint32_t startIdx   = 0;
    uint32_t endIdx     = 0;
};

[[nodiscard]] MonitorGridLayout ComputeMonitorGridLayout(
    float width, float height, uint32_t dpi, uint32_t rowCount, ProcessColumnsMode columnsMode, uint32_t requestedPage) noexcept
{
    MonitorGridLayout g{};
    const uint32_t safeDpi = dpi == 0 ? 96U : dpi;
    const float dpiScale   = std::clamp(static_cast<float>(safeDpi) / 96.0f, 1.0f, 2.5f);
    g.pad                  = std::clamp(std::min(width, height) * 0.03f, kPadFloorPx, 16.0f);
    g.pageStripPx          = RedXePageIndicatorHeightPixels(safeDpi);
    g.scale                = std::clamp(std::min(width, height) / 280.0f, 0.9f, 1.45f);
    g.titlePx              = std::clamp(kTitleFloorPx * g.scale, 20.0f, 32.0f);
    g.showTitle            = height >= 56.0f;
    g.contentTop           = g.pad + (g.showTitle ? g.titlePx + 6.0f : 0.0f);
    g.innerW               = std::max(8.0f, width - g.pad * 2.0f);
    g.innerH               = std::max(0.0f, height - g.contentTop - g.pad);

    g.colGap = 14.0f * dpiScale;
    if (columnsMode == ProcessColumnsMode::One)
    {
        g.colCount = 1;
    }
    else if (columnsMode == ProcessColumnsMode::Two)
    {
        g.colCount = g.innerW >= 360.0f * dpiScale ? 2U : 1U;
    }
    else
    {
        const float minColW = std::clamp(298.0f * dpiScale, 260.0f, 400.0f);
        g.colCount          = std::clamp(static_cast<uint32_t>(std::floor((g.innerW + g.colGap) / (minColW + g.colGap))), 1U, 6U);
    }
    if (g.colCount <= 1U)
    {
        g.colGap = 0.0f;
    }
    g.colW = std::max(80.0f, (g.innerW - g.colGap * static_cast<float>(g.colCount - 1U)) / static_cast<float>(g.colCount));

    if (rowCount == 0 || g.innerH < 18.0f)
    {
        g.pageCount = 1;
        g.pageIndex = 0;
        g.startIdx  = 0;
        g.endIdx    = 0;
        return g;
    }

    const float targetRowH  = std::clamp(31.0f * g.scale, 26.0f, 40.0f);
    const uint32_t fullRows = std::max(1U, static_cast<uint32_t>(std::floor(g.innerH / targetRowH)));
    g.rowsPerCol            = fullRows;
    g.perPage               = g.rowsPerCol * g.colCount;
    g.needsPaging           = rowCount > g.perPage;
    g.availListH            = g.innerH;
    if (g.needsPaging && g.innerH > g.pageStripPx + targetRowH)
    {
        g.availListH = g.innerH - g.pageStripPx;
        g.rowsPerCol = std::max(1U, static_cast<uint32_t>(std::floor(g.availListH / targetRowH)));
        g.perPage    = g.rowsPerCol * g.colCount;
    }
    g.pageCount = std::max(1U, (rowCount + g.perPage - 1U) / g.perPage);
    g.pageIndex = (requestedPage < g.pageCount) ? requestedPage : (g.pageCount - 1U);
    g.rowH      = g.availListH / static_cast<float>(g.rowsPerCol);
    g.textPx    = std::clamp(g.rowH * 0.68f, 16.0f, 24.0f);
    g.badgePx   = std::clamp(g.textPx * 0.88f, 14.0f, 21.0f);
    g.chevPx    = std::clamp(g.textPx * 1.05f, 16.0f, 25.0f);
    g.startIdx  = g.pageIndex * g.perPage;
    g.endIdx    = std::min(rowCount, g.startIdx + g.perPage);
    return g;
}

class ProcessMonitorWidget;

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class ProcessMonitorSink final : public RedXeComObject<ProcessMonitorSink, IRedXeDataSink>
{
public:
    explicit ProcessMonitorSink(ProcessMonitorWidget& widget) noexcept : _widget(&widget)
    {
    }

    HRESULT STDMETHODCALLTYPE OnDataSnapshot(const RedXeDataSnapshot* snapshot) noexcept override;

    void Detach() noexcept
    {
        _widget = nullptr;
    }

private:
    ProcessMonitorWidget* _widget = nullptr;
};
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class ProcessMonitorWidget final : public RedXeComObject<ProcessMonitorWidget,
                                                         IRedXeWidget,
                                                         IRedXeGpuWidget,
                                                         IRedXeScheduledWidget,
                                                         IRedXeRaisedWidget,
                                                         IRedXeInteractiveWidget,
                                                         IRedXePreparedGpuWidget>
{
public:
    ProcessMonitorWidget(wil::com_ptr_nothrow<IRedXeWidgetProvider>&& providerOwner,
                         const ProcessMonitorOptions& options,
                         PanelColor panelColor,
                         IRedXeHost* host,
                         uint64_t instanceHash,
                         uint64_t configHash) noexcept
        : _providerOwner(std::move(providerOwner)),
          _options(options),
          _panelColor(panelColor),
          _host(host),
          _instanceHash(instanceHash),
          _configHash(configHash)
    {
    }

    ~ProcessMonitorWidget()
    {
        _subscription.reset();
        if (_sink)
        {
            static_cast<ProcessMonitorSink*>(_sink.get())->Detach();
            _sink.reset();
        }
        AcquireSRWLockExclusive(&_lock);
        SaveCacheLocked();
        ReleaseSRWLockExclusive(&_lock);
        if (_gpuHeld.exchange(false, std::memory_order_acq_rel))
        {
            ViewerGpuRelease();
        }
    }

    [[nodiscard]] HRESULT Initialize(IRedXeDataProvider& provider) noexcept
    {
        _model.reset(new (std::nothrow) ProcessMonitorModel);
        _drawList.reset(new (std::nothrow) ViewerDrawList);
        _ingestScratch.reset(new (std::nothrow) std::array<ProcessSampleInput, ProcessMonitorModel::kMaxRawProcesses>);
        _preparedRows.reset(new (std::nothrow) std::array<ProcessDisplayRow, ProcessMonitorModel::kMaxDisplayRows>);
        _cacheScratch.reset(new (std::nothrow) ProcessViewerCache::CachedProcessMonitorSnapshot);
        if (! _model || ! _drawList || ! _ingestScratch || ! _preparedRows || ! _cacheScratch)
        {
            return E_OUTOFMEMORY;
        }
        _model->SetOptions(_options);
        LoadCacheLocked();

        auto* sink = new (std::nothrow) ProcessMonitorSink(*this);
        if (! sink)
        {
            return E_OUTOFMEMORY;
        }
        _sink.attach(sink);
        const RedXeDataSubscriptionOptions subOptions{
            sizeof(RedXeDataSubscriptionOptions),
            kProcessActivityDataSetId,
            kProcessActivityIntervalMs,
        };
        const HRESULT result = provider.Subscribe(&subOptions, _sink.get(), _subscription.put());
        if (FAILED(result))
        {
            _sink.reset();
            return result;
        }
        return S_OK;
    }

    HRESULT IngestSnapshot(const RedXeDataSnapshot* snapshot) noexcept
    {
        if (! snapshot || snapshot->sizeBytes != sizeof(RedXeDataSnapshot) || ! snapshot->dataSetId ||
            ! RedXeAsciiEqualsIgnoreCase(snapshot->dataSetId, kProcessActivityDataSetId) || snapshot->columnCount < 8 ||
            (snapshot->rowCount > 0 && ! snapshot->rows))
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }

        const uint64_t nowMs  = GetTickCount64();
        const uint32_t rawMax = std::min(snapshot->rowCount, ProcessMonitorModel::kMaxRawProcesses);
        uint32_t parsedCount  = 0;
        auto& scratch         = *_ingestScratch;

        for (uint32_t i = 0; i < rawMax; ++i)
        {
            const RedXeDataValue* vals = ProcessViewerData::RowValues(snapshot->rows[i], 8);
            if (! vals)
            {
                continue;
            }
            ProcessSampleInput& dst = scratch[parsedCount];
            dst                     = ProcessSampleInput{};
            (void)ProcessViewerData::TakeU64(vals[0], dst.processId);
            if (vals[1].valueType == RedXeDataValueTypeUtf16 && vals[1].quality == RedXeDataQualityGood && vals[1].utf16Value && vals[1].utf16Characters > 0)
            {
                dst.name           = vals[1].utf16Value;
                dst.nameCharacters = vals[1].utf16Characters;
            }
            else
            {
                dst.name           = L"Process";
                dst.nameCharacters = 7;
            }
            dst.cpuAvailable    = ProcessViewerData::TakeF64(vals[2], dst.cpuPercent);
            dst.memoryAvailable = ProcessViewerData::TakeU64(vals[3], dst.workingSetBytes);
            (void)ProcessViewerData::TakeU64(vals[7], dst.parentProcessId);
            ++parsedCount;
        }
        if (rawMax != 0 && parsedCount == 0)
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);

        AcquireSRWLockExclusive(&_lock);
        _model->IngestSnapshot(scratch.data(), parsedCount, nowMs);
        SaveCacheLocked();
        _modelDirty = true;
        ++_modelRevision;
        ReleaseSRWLockExclusive(&_lock);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetVisible(BOOL visible) noexcept override
    {
        const bool show     = visible != FALSE;
        const bool previous = _visible.exchange(show, std::memory_order_acq_rel);
        if (previous == show)
        {
            return S_OK;
        }
        AcquireSRWLockExclusive(&_lock);
        if (show)
        {
            if (! _model->HasBaseline())
            {
                _model->ResetBaseline();
            }
        }
        else
        {
            SaveCacheLocked();
        }
        ReleaseSRWLockExclusive(&_lock);
        _animationScheduled = false;
        for (auto& view : _views)
            view.hitReady = false;
        if (_subscription)
        {
            const HRESULT result = _subscription->SetActive(show ? TRUE : FALSE);
            if (FAILED(result))
            {
                return result;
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
        *extent = RedXeRaisedExtentFull;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetRaised(BOOL raised) noexcept override
    {
        if (_raised != (raised != FALSE))
        {
            _pointerDown = false;
            _pagePan     = false;
        }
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
        MonitorView& view        = _views[event->viewId == 1 ? 1U : 0U];
        const uint32_t pageCount = view.pageCount;
        if (event->phase == RedXePointerPhaseCancel)
        {
            _pointerDown = false;
            _pagePan     = false;
            return S_FALSE;
        }
        if (! _paintReady || ! view.hitReady)
        {
            return S_FALSE;
        }
        if (event->phase == RedXePointerPhaseWheel)
        {
            const uint32_t page = std::min(view.page.load(std::memory_order_relaxed), pageCount - 1U);
            const bool forward  = event->wheelDelta < 0.0f;
            if (pageCount <= 1 || ! std::isfinite(event->wheelDelta) || event->wheelDelta == 0.0f)
            {
                view.wheelDetent.Clear();
                return S_FALSE;
            }
            if (_pointerDown || (forward && page + 1 >= pageCount) || (! forward && page == 0))
            {
                view.wheelDetent.Clear();
                return S_OK;
            }
            if (view.wheelDetent.Accumulate(event->wheelDelta) != 0)
            {
                view.page.store(forward ? page + 1 : page - 1, std::memory_order_relaxed);
                if (_host)
                {
                    (void)_host->RequestFrame();
                }
            }
            return S_OK;
        }
        if (event->phase == RedXePointerPhaseHorizontalWheel)
        {
            return S_FALSE;
        }
        if (event->phase == RedXePointerPhaseDown)
        {
            _pointerDown   = true;
            _pagePan       = false;
            _pointerStartX = event->x;
            _pointerStartY = event->y;
            if (view.cpuSortRect.Contains(event->x, event->y) || view.memSortRect.Contains(event->x, event->y))
            {
                return S_OK;
            }
            return HitExpandableRow(view, event->x, event->y) != 0 ? S_OK : S_FALSE;
        }
        if (event->phase == RedXePointerPhaseMove)
        {
            if (! _pointerDown || pageCount <= 1)
            {
                return S_FALSE;
            }
            const float threshold = 48.0f * static_cast<float>(event->dpi ? event->dpi : 96) / 96.0f;
            const float dx        = event->x - _pointerStartX;
            const float dy        = event->y - _pointerStartY;
            if (! _pagePan && (std::fabs(dx) >= threshold || std::fabs(dy) >= threshold))
            {
                _pagePan = true;
            }
            return _pagePan ? S_OK : S_FALSE;
        }
        if (event->phase == RedXePointerPhaseUp)
        {
            const bool panned  = _pagePan;
            const bool wasDown = _pointerDown;
            const float dx     = event->x - _pointerStartX;
            const float dy     = event->y - _pointerStartY;
            _pointerDown       = false;
            _pagePan           = false;
            if (! panned && wasDown)
            {
                const bool clickCpu = view.cpuSortRect.Contains(event->x, event->y) && view.cpuSortRect.Contains(_pointerStartX, _pointerStartY);
                const bool clickMem = view.memSortRect.Contains(event->x, event->y) && view.memSortRect.Contains(_pointerStartX, _pointerStartY);
                if (clickCpu || clickMem)
                {
                    const ProcessSortBy nextSort = clickMem ? ProcessSortBy::Memory : ProcessSortBy::Cpu;
                    bool changed                 = false;
                    AcquireSRWLockExclusive(&_lock);
                    if (_options.sortBy != nextSort)
                    {
                        _options.sortBy = nextSort;
                        _model->SetOptions(_options);
                        view.page.store(0, std::memory_order_relaxed);
                        _model->Resort(GetTickCount64());
                        SaveCacheLocked();
                        _modelDirty = true;
                        ++_modelRevision;
                        changed = true;
                    }
                    ReleaseSRWLockExclusive(&_lock);
                    if (changed && _host)
                    {
                        (void)_host->RequestFrame();
                    }
                    return S_OK;
                }
                if (pageCount > 1)
                {
                    const uint32_t dot = RedXePageIndicatorHit(view.dots, event->x, event->y);
                    if (dot != UINT32_MAX && RedXePageIndicatorHit(view.dots, _pointerStartX, _pointerStartY) == dot)
                    {
                        view.page.store(dot, std::memory_order_relaxed);
                        AcquireSRWLockExclusive(&_lock);
                        SaveCacheLocked();
                        ReleaseSRWLockExclusive(&_lock);
                        if (_host)
                        {
                            (void)_host->RequestFrame();
                        }
                        return S_OK;
                    }
                }
                const uint64_t upGroup   = HitExpandableRow(view, event->x, event->y);
                const uint64_t downGroup = HitExpandableRow(view, _pointerStartX, _pointerStartY);
                if (upGroup != 0 && upGroup == downGroup)
                {
                    AcquireSRWLockExclusive(&_lock);
                    const bool toggled = _model->ToggleExpand(upGroup);
                    if (toggled)
                    {
                        SaveCacheLocked();
                        _modelDirty = true;
                        ++_modelRevision;
                    }
                    ReleaseSRWLockExclusive(&_lock);
                    if (toggled && _host)
                    {
                        (void)_host->RequestFrame();
                    }
                    return S_OK;
                }
            }
            if (! panned || pageCount <= 1)
            {
                return S_FALSE;
            }
            const uint32_t page   = std::min(view.page.load(std::memory_order_relaxed), pageCount - 1U);
            const bool horizontal = std::fabs(dx) >= std::fabs(dy);
            const float delta     = horizontal ? dx : dy;
            if (delta < 0.0f && page + 1 < pageCount)
            {
                view.page.store(page + 1, std::memory_order_relaxed);
            }
            else if (delta > 0.0f && page > 0)
            {
                view.page.store(page - 1, std::memory_order_relaxed);
            }
            if (_host)
            {
                (void)_host->RequestFrame();
            }
            return S_OK;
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
        const HRESULT result = ViewerGpuAcquire(context->device, _gpuHeld.load(std::memory_order_acquire));
        if (result == S_OK)
        {
            _gpuHeld.store(true, std::memory_order_release);
            _paintReady        = false;
            _preparationFailed = false;
        }
        return result;
    }

    void STDMETHODCALLTYPE OnDeviceLost() noexcept override
    {
        if (_gpuHeld.exchange(false, std::memory_order_acq_rel))
        {
            ViewerGpuRelease();
        }
        _animationScheduled = false;
        _paintReady         = false;
        _preparationFailed  = false;
        for (auto& view : _views)
            view.hitReady = false;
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
        ViewerGpuResources* resources = ViewerGpuGet();
        if (! resources)
        {
            return E_UNEXPECTED;
        }
        const std::array<uint32_t, 5> extents{
            context->dpi, context->tileWidthPixels, context->tileHeightPixels, context->raisedWidthPixels, context->raisedHeightPixels};
        uint64_t revision = 0;
        {
            const auto guard = wil::AcquireSRWLockExclusive(&_lock);
            revision         = _modelRevision;
            if (_preparationFailed && _failedRevision == revision && _failedExtents == extents)
                return S_FALSE;
            const bool animationChanged = _model->HasActiveAnimations();
            if (animationChanged)
                (void)_model->Tick(GetTickCount64());

            const bool raised = context->raisedWidthPixels != 0 && context->raisedHeightPixels != 0;
            const auto grid   = ComputeMonitorGridLayout(static_cast<float>(raised ? context->raisedWidthPixels : context->tileWidthPixels),
                                                         static_cast<float>(raised ? context->raisedHeightPixels : context->tileHeightPixels),
                                                         context->dpi,
                                                         _model->RowCount(),
                                                         _options.columns,
                                                         _views[raised ? 1U : 0U].page.load(std::memory_order_relaxed));
            _model->SetViewportWindow(grid.startIdx, grid.endIdx - grid.startIdx);
            if (_paintReady && ! _modelDirty && ! animationChanged)
                return S_FALSE;

            _preparedCount = _model->RowCount();
            std::copy_n(_model->Rows(), _preparedCount, _preparedRows->begin());
            _preparedProcesses = _model->ActiveProcessCount();
            _preparedGroups    = _model->GroupCount();
            _preparedSortBy    = _options.sortBy;
            _preparedAnimation = _model->HasActiveAnimations();
            _modelDirty        = false;
        }

        _paintReady             = false;
        const auto releaseFonts = wil::scope_exit([resources]() noexcept { resources->ReleasePreparationFonts(); });
        HRESULT result          = resources->EnsureGlyphs(kProcessMonitorTypeName, static_cast<uint32_t>(wcslen(kProcessMonitorTypeName)));
        if (SUCCEEDED(result))
        {
            constexpr wchar_t kMonitorStaticGlyphs[] = L"0123456789.%KMGB grp proc CPUMEM\u25B2\u25BC\u25B8\u25BE\u00B7";
            result                                   = resources->EnsureGlyphs(kMonitorStaticGlyphs, static_cast<uint32_t>(wcslen(kMonitorStaticGlyphs)));
        }
        for (uint32_t i = 0; i < _preparedCount && SUCCEEDED(result); ++i)
        {
            const ProcessDisplayRow& row = (*_preparedRows)[i];
            if (row.nameCharacters > 0)
            {
                result = resources->EnsureGlyphs(row.name.data(), row.nameCharacters);
            }
        }
        if (FAILED(result))
        {
            _animationScheduled = false;
            _preparationFailed  = true;
            _failedRevision     = revision;
            _failedExtents      = extents;
            return result;
        }
        resources->UploadDirtyGlyphs();
        _paintReady        = true;
        _preparationFailed = false;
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
        if (! _paintReady)
        {
            return S_FALSE;
        }
        ViewerGpuResources* resources = ViewerGpuGet();
        if (! resources)
        {
            return E_UNEXPECTED;
        }

        const bool raised      = context->viewId == 1;
        MonitorView& view      = _views[raised ? 1U : 0U];
        const float width      = static_cast<float>(frame.widthPixels);
        const float height     = static_cast<float>(frame.heightPixels);
        const uint32_t reqPage = view.page.load(std::memory_order_relaxed);
        const auto grid        = ComputeMonitorGridLayout(width, height, frame.dpi, _preparedCount, _options.columns, reqPage);
        _drawList->Reset();
        BuildScene(*resources, *_drawList, view, grid, raised, width, height, frame.dpi);
        const HRESULT result = resources->Render(context->deviceContext, width, height, *_drawList);
        view.hitReady        = SUCCEEDED(result);
        if (view.hitReady)
            view.pageCount = grid.pageCount;
        _animationScheduled = SUCCEEDED(result) && _preparedAnimation;
        return result;
    }

    HRESULT STDMETHODCALLTYPE GetNextFrameDelayMilliseconds(uint32_t* delayMilliseconds) noexcept override
    {
        if (delayMilliseconds)
        {
            *delayMilliseconds = 0;
        }
        if (! delayMilliseconds)
        {
            return E_POINTER;
        }
        if (! _visible.load(std::memory_order_acquire) || ! _animationScheduled)
        {
            return S_FALSE;
        }
        *delayMilliseconds = kAnimationFrameMilliseconds;
        return S_OK;
    }

private:
    void SaveCacheLocked() noexcept
    {
        if (! _model || ! _cacheScratch)
        {
            return;
        }
        ProcessViewerCache::CachedProcessMonitorSnapshot& dst = *_cacheScratch;
        dst                                                   = ProcessViewerCache::CachedProcessMonitorSnapshot{};
        dst.activeSortBy                                      = _options.sortBy;
        dst.overflowPage                                      = _views[0].page.load(std::memory_order_relaxed);
        dst.raisedOverflowPage                                = _views[1].page.load(std::memory_order_relaxed);
        dst.activeProcesses                                   = _model->ActiveProcessCount();
        dst.groupCount                                        = _model->GroupCount();
        _model->ExportCacheData(dst.rows.data(),
                                ProcessViewerCache::kProcessMonitorMaxCachedRows,
                                dst.rowCount,
                                dst.baselineKeys.data(),
                                ProcessViewerCache::kProcessMonitorMaxBaselineKeys,
                                dst.baselineKeyCount,
                                dst.expandedKeys.data(),
                                ProcessMonitorModel::kMaxExpanded,
                                dst.expandedCount);
        if (dst.rowCount == 0 && dst.baselineKeyCount == 0)
        {
            return;
        }
        ProcessViewerCache::SaveProcessMonitor(reinterpret_cast<uintptr_t>(_host), _instanceHash, _configHash, dst);
    }

    void LoadCacheLocked() noexcept
    {
        if (! _model || ! _cacheScratch)
        {
            return;
        }
        ProcessViewerCache::CachedProcessMonitorSnapshot& src = *_cacheScratch;
        if (! ProcessViewerCache::LoadProcessMonitor(reinterpret_cast<uintptr_t>(_host), _instanceHash, _configHash, src))
        {
            return;
        }
        _options.sortBy = src.activeSortBy;
        _model->SetOptions(_options);
        _model->RestoreCacheData(src.rows.data(),
                                 src.rowCount,
                                 src.baselineKeys.data(),
                                 src.baselineKeyCount,
                                 src.expandedKeys.data(),
                                 src.expandedCount,
                                 src.activeProcesses,
                                 src.groupCount);
        _views[0].page.store(src.overflowPage, std::memory_order_relaxed);
        _views[1].page.store(src.raisedOverflowPage, std::memory_order_relaxed);
        _modelDirty = true;
        ++_modelRevision;
    }

    [[nodiscard]] static uint64_t HitExpandableRow(const MonitorView& view, float x, float y) noexcept
    {
        for (uint32_t i = 0; i < view.hitRowCount; ++i)
        {
            const HitRowRect& rect = view.hitRows[i];
            if (x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height)
            {
                return rect.groupKey;
            }
        }
        return 0;
    }

    void BuildScene(ViewerGpuResources& resources,
                    ViewerDrawList& list,
                    MonitorView& view,
                    const MonitorGridLayout& g,
                    bool raised,
                    float width,
                    float height,
                    uint32_t dpi) noexcept
    {
        const uint32_t rowCount    = _preparedCount;
        const uint32_t procCount   = _preparedProcesses;
        const uint32_t grpCount    = _preparedGroups;
        const ProcessSortBy sortBy = _preparedSortBy;
        view.hitRowCount           = 0;
        view.cpuSortRect           = HitButtonRect{};
        view.memSortRect           = HitButtonRect{};
        view.dots                  = RedXePageIndicatorLayout{};

        const uint32_t safeDpi = dpi == 0 ? 96U : dpi;
        const float radius     = 6.0f;
        const float chromeW    = std::max(1.0f, width - kPanelInset * 2.0f);
        const float chromeH    = std::max(1.0f, height - kPanelInset * 2.0f);
        (void)list.AddFill(kPanelInset, kPanelInset, chromeW, chromeH, _panelColor.r, _panelColor.g, _panelColor.b, 1.0f, radius);
        (void)list.AddStroke(kPanelInset + 0.5f, kPanelInset + 0.5f, chromeW - 1.0f, chromeH - 1.0f, kHairline, kHairline, kHairline, 0.9f, radius, 1.0f);

        if (g.showTitle)
        {
            const float titleLenW = resources.MeasureText(kProcessMonitorTypeName, static_cast<uint32_t>(wcslen(kProcessMonitorTypeName)), g.titlePx);
            (void)resources.AppendText(
                list, g.pad, g.pad, g.titlePx, 0.90f, 0.91f, 0.93f, 1.0f, kProcessMonitorTypeName, static_cast<uint32_t>(wcslen(kProcessMonitorTypeName)));

            // Sort toggle pills [CPU] [MEM] immediately after "Process Monitor" title; right summary stays clear of raised close 'x'
            const float dpiScale           = std::clamp(static_cast<float>(safeDpi) / 96.0f, 1.0f, 2.5f);
            const float raisedRightReserve = raised ? (36.0f * dpiScale) : 0.0f;
            const float rightReservedX     = g.pad + g.innerW - raisedRightReserve;
            const float pillH              = std::clamp(g.titlePx * 0.90f, 19.0f, 28.0f);
            const float pillPx             = std::clamp(pillH * 0.62f, 12.0f, 17.0f);
            const float pillPadX           = std::clamp(pillH * 0.44f, 8.0f, 14.0f);
            const float pillGap            = 6.0f;
            const float cpuTW              = resources.MeasureText(L"CPU", 3, pillPx);
            const float memTW              = resources.MeasureText(L"MEM", 3, pillPx);
            const float cpuW               = cpuTW + pillPadX * 2.0f;
            const float memW               = memTW + pillPadX * 2.0f;
            const float cpuX               = g.pad + titleLenW + 14.0f;
            const float memX               = cpuX + cpuW + pillGap;
            const float pillY              = g.pad + (g.titlePx - pillH) * 0.50f;
            float leftHeaderEndX           = g.pad + titleLenW;

            if (memX + memW <= rightReservedX)
            {
                view.cpuSortRect = HitButtonRect{cpuX, pillY, cpuW, pillH};
                view.memSortRect = HitButtonRect{memX, pillY, memW, pillH};
                leftHeaderEndX   = memX + memW;

                auto drawSortPill = [&](const HitButtonRect& r, const wchar_t* label, float labelW, bool active, float ar, float ag, float ab) noexcept
                {
                    const float fillA   = active ? 0.22f : 0.65f;
                    const float fillR   = active ? ar : 0.055f;
                    const float fillG   = active ? ag : 0.058f;
                    const float fillB   = active ? ab : 0.068f;
                    const float borderR = active ? ar : kHairline;
                    const float borderG = active ? ag : kHairline;
                    const float borderB = active ? ab : kHairline;
                    const float borderA = active ? 0.92f : 0.65f;
                    const float txtR    = active ? 0.96f : kMuted;
                    const float txtG    = active ? 0.97f : kMuted;
                    const float txtB    = active ? 0.99f : kMuted;
                    (void)list.AddFill(r.x, r.y, r.width, r.height, fillR, fillG, fillB, fillA, 4.0f);
                    (void)list.AddStroke(r.x + 0.5f, r.y + 0.5f, r.width - 1.0f, r.height - 1.0f, borderR, borderG, borderB, borderA, 4.0f, 1.0f);
                    (void)resources.AppendText(
                        list, r.x + (r.width - labelW) * 0.5f, r.y + (r.height - pillPx) * 0.45f, pillPx, txtR, txtG, txtB, 1.0f, label, 3);
                };
                drawSortPill(view.cpuSortRect, L"CPU", cpuTW, sortBy == ProcessSortBy::Cpu, 0.22f, 0.82f, 0.64f);
                drawSortPill(view.memSortRect, L"MEM", memTW, sortBy == ProcessSortBy::Memory, 0.66f, 0.39f, 0.96f);
            }

            wchar_t summary[48]{};
            if (_options.groupingMode != ProcessGroupingMode::Flat)
            {
                (void)swprintf_s(summary, 48, L"%u grp %s %u proc", grpCount, kMiddleDot, procCount);
            }
            else
            {
                (void)swprintf_s(summary, 48, L"%u proc", procCount);
            }
            const float subPx   = std::clamp(g.titlePx * 0.62f, 14.0f, 19.0f);
            const uint32_t sLen = static_cast<uint32_t>(wcsnlen(summary, 48));
            const float sumW    = resources.MeasureText(summary, sLen, subPx);
            if (rightReservedX - (leftHeaderEndX + 12.0f) >= sumW)
            {
                (void)resources.AppendText(
                    list, rightReservedX - sumW, g.pad + (g.titlePx - subPx) * 0.58f, subPx, kMuted, kMuted, kMuted, 0.95f, summary, sLen);
            }
            (void)list.AddFill(g.pad, g.contentTop - 3.0f, g.innerW, 1.0f, kHairline, kHairline, kHairline, 0.7f, 0.0f);
        }

        if (rowCount == 0 || g.innerH < 18.0f)
        {
            if (g.innerH >= 18.0f)
            {
                (void)resources.AppendText(list, g.pad, g.contentTop + 4.0f, 18.0f, kMuted, kMuted, kMuted, 1.0f, L"--", 2);
            }
            return;
        }

        for (uint32_t c = 1; c < g.colCount; ++c)
        {
            const float divX = g.pad + static_cast<float>(c) * g.colW + (static_cast<float>(c) - 0.5f) * g.colGap;
            (void)list.AddFill(divX, g.contentTop + 2.0f, 1.0f, g.availListH - 4.0f, kHairline, kHairline, kHairline, 0.50f, 0.0f);
        }

        const bool sortByMem = (sortBy == ProcessSortBy::Memory);
        const float cpuTextH = sortByMem ? g.badgePx : g.textPx;
        const float memTextH = sortByMem ? g.textPx : g.badgePx;
        const float cpuColW  = std::max(resources.MeasureText(L"100%", 4, cpuTextH), resources.MeasureText(L"9.9%", 4, cpuTextH)) + 2.0f;
        const float memColW  = resources.MeasureText(L"99.9G", 5, memTextH) + 2.0f;

        uint64_t peakVisibleMemBytes = 1024ULL * 1024ULL * 1024ULL;
        if (sortByMem)
        {
            for (uint32_t idx = g.startIdx; idx < g.endIdx; ++idx)
            {
                peakVisibleMemBytes = std::max(peakVisibleMemBytes, (*_preparedRows)[idx].workingSetBytes);
            }
        }

        for (uint32_t idx = g.startIdx; idx < g.endIdx; ++idx)
        {
            const ProcessDisplayRow& row = (*_preparedRows)[idx];
            const uint32_t local         = idx - g.startIdx;
            const uint32_t col           = local / g.rowsPerCol;
            const uint32_t rInCol        = local % g.rowsPerCol;
            const float rx               = g.pad + static_cast<float>(col) * (g.colW + g.colGap);
            const float ry               = g.contentTop + static_cast<float>(rInCol) * g.rowH;

            if (row.expandable && view.hitRowCount < kMaxHitRows)
            {
                view.hitRows[view.hitRowCount++] = HitRowRect{rx, ry, g.colW, g.rowH, row.groupKey};
            }

            if (row.appearAlpha > 0.01f && ! row.isExiting)
            {
                (void)list.AddFill(rx + 1.0f, ry + 1.0f, g.colW - 2.0f, g.rowH - 2.0f, 0.14f, 0.72f, 0.34f, 0.38f * row.appearAlpha, 3.0f);
            }
            else if (row.exitAlpha > 0.01f || row.isExiting)
            {
                (void)list.AddFill(rx + 1.0f, ry + 1.0f, g.colW - 2.0f, g.rowH - 2.0f, 0.84f, 0.18f, 0.20f, 0.42f * row.exitAlpha, 3.0f);
            }

            const float textOpacity = row.isExiting ? std::clamp(0.35f + row.exitAlpha * 0.65f, 0.2f, 1.0f) : 1.0f;
            float cursorX           = rx + 4.0f;
            const float textY       = ry + (g.rowH - g.textPx) * 0.42f;

            if (row.indentLevel > 0)
            {
                (void)list.AddFill(rx + 8.0f, ry + 2.0f, 1.5f, g.rowH - 4.0f, kHairline * 1.4f, kHairline * 1.4f, kHairline * 1.6f, 0.75f, 0.0f);
                cursorX += 14.0f;
            }
            else if (row.expandable)
            {
                const wchar_t* chev = row.expanded ? kDownChevron : kRightChevron;
                const float chevY   = ry + (g.rowH - g.chevPx) * 0.42f;
                (void)resources.AppendText(list, cursorX, chevY, g.chevPx, kOkR, kOkG, kOkB, 0.96f * textOpacity, chev, 1);
                cursorX += resources.MeasureText(chev, 1, g.chevPx) + 5.0f;
            }

            wchar_t cpuBuf[16]{};
            FormatPercentCompact(cpuBuf, 16, row.cpuPercent, row.cpuAvailable);
            const uint32_t cpuLen = static_cast<uint32_t>(wcsnlen(cpuBuf, 16));
            const float cpuW      = resources.MeasureText(cpuBuf, cpuLen, cpuTextH);

            wchar_t memBuf[16]{};
            FormatBytesCompact(memBuf, 16, row.workingSetBytes, row.memoryAvailable);
            const uint32_t memLen = static_cast<uint32_t>(wcsnlen(memBuf, 16));
            const float memW      = resources.MeasureText(memBuf, memLen, memTextH);

            const float rightEdgeX = rx + g.colW - 4.0f;
            const float colSpacer  = 10.0f;
            const float cpuX       = rightEdgeX - cpuW;
            const float memSlotR   = rightEdgeX - cpuColW - colSpacer;
            const float memX       = memSlotR - memW;
            const float metricLeft = rightEdgeX - cpuColW - colSpacer - memColW;

            float ir = kTextR;
            float ig = kTextG;
            float ib = kTextB;
            CpuIntentColor(row.cpuPercent, row.cpuAvailable, row.isExiting, row.exitAlpha, ir, ig, ib);
            const float cpuY = ry + (g.rowH - cpuTextH) * (sortByMem ? 0.48f : 0.42f);
            const float memY = ry + (g.rowH - memTextH) * (sortByMem ? 0.42f : 0.48f);
            if (sortByMem)
            {
                (void)resources.AppendText(list, cpuX, cpuY, cpuTextH, kMuted, kMuted, kMuted, 0.92f * textOpacity, cpuBuf, cpuLen);
                (void)resources.AppendText(list, memX, memY, memTextH, 0.84f, 0.72f, 0.98f, textOpacity, memBuf, memLen);
            }
            else
            {
                (void)resources.AppendText(list, cpuX, cpuY, cpuTextH, ir, ig, ib, textOpacity, cpuBuf, cpuLen);
                (void)resources.AppendText(list, memX, memY, memTextH, 0.76f, 0.78f, 0.82f, 0.92f * textOpacity, memBuf, memLen);
            }

            // Subtle child count + upward/downward arrow badge next to name
            float badgeReserve = 0.0f;
            wchar_t cntBuf[20]{};
            uint32_t cntLen = 0;
            if (row.childCount > 0 && _options.groupingMode != ProcessGroupingMode::Flat)
            {
                (void)swprintf_s(cntBuf, 20, L" %s%u", kMiddleDot, row.childCount);
                cntLen       = static_cast<uint32_t>(wcsnlen(cntBuf, 20));
                badgeReserve = resources.MeasureText(cntBuf, cntLen, g.badgePx);
                if (row.childTrend != 0 && row.childTrendAlpha > 0.02f)
                {
                    badgeReserve += resources.MeasureText(kUpTriangle, 1, g.badgePx) + 4.0f;
                }
            }

            const float maxNameW = std::max(24.0f, metricLeft - cursorX - badgeReserve - 8.0f);
            AppendClippedText(resources,
                              list,
                              cursorX,
                              textY,
                              g.textPx,
                              maxNameW,
                              row.indentLevel > 0 ? 0.82f : kTextR,
                              row.indentLevel > 0 ? 0.84f : kTextG,
                              row.indentLevel > 0 ? 0.88f : kTextB,
                              textOpacity,
                              row.name.data(),
                              row.nameCharacters);

            if (cntLen > 0)
            {
                const float renderedNameW = std::min(maxNameW, resources.MeasureText(row.name.data(), row.nameCharacters, g.textPx));
                float bx                  = cursorX + renderedNameW;
                const float by            = ry + (g.rowH - g.badgePx) * 0.46f;
                (void)resources.AppendText(list, bx, by, g.badgePx, 0.72f, 0.74f, 0.78f, 0.88f * textOpacity, cntBuf, cntLen);
                bx += resources.MeasureText(cntBuf, cntLen, g.badgePx) + 2.0f;
                if (row.childTrend != 0 && row.childTrendAlpha > 0.02f)
                {
                    const bool up = row.childTrend > 0;
                    (void)resources.AppendText(list,
                                               bx,
                                               by,
                                               g.badgePx,
                                               up ? 0.28f : 0.94f,
                                               up ? 0.86f : 0.38f,
                                               up ? 0.56f : 0.38f,
                                               std::clamp(row.childTrendAlpha * 0.95f, 0.0f, 1.0f),
                                               up ? kUpTriangle : kDownTriangle,
                                               1);
                }
            }

            // Slim 1.5px bottom active-metric progress hairline
            const float barFrac =
                sortByMem
                    ? (row.memoryAvailable ? std::clamp(static_cast<float>(row.workingSetBytes) / static_cast<float>(peakVisibleMemBytes), 0.0f, 1.0f) : 0.0f)
                    : (row.cpuAvailable ? std::clamp(row.cpuPercent / 100.0f, 0.0f, 1.0f) : 0.0f);
            if (barFrac > 0.005f)
            {
                const float bw = std::max(2.0f, (g.colW - 8.0f) * barFrac);
                const float br = sortByMem ? 0.66f : ir;
                const float bg = sortByMem ? 0.39f : ig;
                const float bb = sortByMem ? 0.96f : ib;
                (void)list.AddFill(rx + 4.0f, ry + g.rowH - 2.0f, bw, 1.5f, br, bg, bb, 0.58f * textOpacity, 0.0f);
            }
        }

        if (g.pageCount > 1 && g.needsPaging)
        {
            view.dots = RedXePageIndicatorInStrip(
                g.pad, g.contentTop + g.availListH, g.innerW, g.pageStripPx, safeDpi, g.pageCount, g.pageIndex, RedXePageIndicatorAlign::Center);
            for (uint32_t i = 0; i < view.dots.pageCount; ++i)
            {
                const bool selected = i == view.dots.selected;
                const float r       = selected ? view.dots.selectedRadius : view.dots.radius;
                (void)list.AddFill(view.dots.CenterX(i) - r,
                                   view.dots.centerY - r,
                                   r * 2.0f,
                                   r * 2.0f,
                                   selected ? kRedXePageIndicatorSelectedRed : kRedXePageIndicatorDotRed,
                                   selected ? kRedXePageIndicatorSelectedGreen : kRedXePageIndicatorDotGreen,
                                   selected ? kRedXePageIndicatorSelectedBlue : kRedXePageIndicatorDotBlue,
                                   1.0f,
                                   r);
            }
        }
    }

    wil::com_ptr_nothrow<IRedXeWidgetProvider> _providerOwner;
    ProcessMonitorOptions _options{};
    PanelColor _panelColor{};
    IRedXeHost* _host      = nullptr;
    uint64_t _instanceHash = 0;
    uint64_t _configHash   = 0;
    wil::com_ptr_nothrow<IRedXeDataSink> _sink;
    wil::com_ptr_nothrow<IRedXeDataSubscription> _subscription;
    SRWLOCK _lock = SRWLOCK_INIT;
    std::unique_ptr<ProcessMonitorModel> _model;
    std::unique_ptr<ViewerDrawList> _drawList;
    std::unique_ptr<std::array<ProcessSampleInput, ProcessMonitorModel::kMaxRawProcesses>> _ingestScratch;
    std::unique_ptr<std::array<ProcessDisplayRow, ProcessMonitorModel::kMaxDisplayRows>> _preparedRows;
    std::unique_ptr<ProcessViewerCache::CachedProcessMonitorSnapshot> _cacheScratch;
    std::array<MonitorView, 2> _views{};
    uint32_t _preparedCount       = 0;
    uint32_t _preparedProcesses   = 0;
    uint32_t _preparedGroups      = 0;
    ProcessSortBy _preparedSortBy = ProcessSortBy::Cpu;
    bool _preparedAnimation       = false;
    std::atomic<bool> _visible{false};
    std::atomic<bool> _gpuHeld{false};
    bool _paintReady         = false;
    bool _preparationFailed  = false;
    bool _modelDirty         = false;
    bool _animationScheduled = false;
    bool _raised             = false;
    bool _pointerDown        = false;
    bool _pagePan            = false;
    float _pointerStartX     = 0.0f;
    float _pointerStartY     = 0.0f;
    uint64_t _modelRevision  = 0;
    uint64_t _failedRevision = 0;
    std::array<uint32_t, 5> _failedExtents{};
};
#pragma warning(pop)

HRESULT ProcessMonitorSink::OnDataSnapshot(const RedXeDataSnapshot* snapshot) noexcept
{
    return _widget ? _widget->IngestSnapshot(snapshot) : E_UNEXPECTED;
}

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class ProcessMonitorProvider final : public RedXeComObject<ProcessMonitorProvider, IRedXeWidgetProvider>
{
public:
    ProcessMonitorProvider(wil::com_ptr_nothrow<IRedXeDataProvider>&& dataProvider,
                           const ProcessMonitorOptions& options,
                           PanelColor panelColor,
                           IRedXeHost* host,
                           uint64_t configHash) noexcept
        : _dataProvider(std::move(dataProvider)),
          _options(options),
          _panelColor(panelColor),
          _host(host),
          _configHash(configHash)
    {
        _types[0] = RedXeWidgetTypeDescriptor{
            sizeof(RedXeWidgetTypeDescriptor),
            kProcessMonitorTypeId,
            kProcessMonitorTypeName,
            kProcessMonitorTypeDesc,
            820,
            640,
            260,
            200,
            RedXeWidgetFlagNone,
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
        if (! RedXeAsciiEqualsIgnoreCase(typeId, kProcessMonitorTypeId))
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        wil::com_ptr_nothrow<IRedXeWidgetProvider> providerOwner;
        HRESULT result = QueryInterface(__uuidof(IRedXeWidgetProvider), reinterpret_cast<void**>(providerOwner.put()));
        if (FAILED(result))
        {
            return result;
        }
        auto* created = new (std::nothrow)
            ProcessMonitorWidget(std::move(providerOwner), _options, _panelColor, _host, ProcessViewerCache::HashString(instanceId), _configHash);
        if (! created)
        {
            return E_OUTOFMEMORY;
        }
        result = created->Initialize(*_dataProvider);
        if (FAILED(result))
        {
            delete created;
            return result;
        }
        *widget = static_cast<IRedXeWidget*>(created);
        return S_OK;
    }

private:
    wil::com_ptr_nothrow<IRedXeDataProvider> _dataProvider;
    ProcessMonitorOptions _options{};
    PanelColor _panelColor{};
    IRedXeHost* _host    = nullptr;
    uint64_t _configHash = 0;
    std::array<RedXeWidgetTypeDescriptor, 1> _types{};
};
#pragma warning(pop)
} // namespace

HRESULT ParseProcessMonitorOptions(const RedXeFactoryOptions* options, ProcessMonitorOptions& parsed) noexcept
{
    parsed = ProcessMonitorOptions{};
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
    bool sawGrouping          = false;
    bool sawHideIdle          = false;
    bool sawDuration          = false;
    bool sawSortBy            = false;
    bool sawColumns           = false;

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

        if (key == R"json("groupingMode")json" && ! sawGrouping)
        {
            std::string_view text;
            if (! ParseQuotedString(value, text))
            {
                return invalid;
            }
            if (text == "appTree")
            {
                parsed.groupingMode = ProcessGroupingMode::AppTree;
            }
            else if (text == "strictTree")
            {
                parsed.groupingMode = ProcessGroupingMode::StrictTree;
            }
            else if (text == "flat")
            {
                parsed.groupingMode = ProcessGroupingMode::Flat;
            }
            else if (text == "byName")
            {
                parsed.groupingMode = ProcessGroupingMode::ByName;
            }
            else
            {
                return invalid;
            }
            sawGrouping = true;
            continue;
        }
        if (key == R"json("hideIdle")json" && ! sawHideIdle)
        {
            if (! ParseBoolLiteral(value, parsed.hideIdle))
            {
                return invalid;
            }
            sawHideIdle = true;
            continue;
        }
        if (key == R"json("highlightDurationMs")json" && ! sawDuration)
        {
            uint32_t ms    = 0;
            const auto res = std::from_chars(value.data(), value.data() + value.size(), ms);
            if (value.empty() || res.ec != std::errc{} || res.ptr != value.data() + value.size() || ms < 300U || ms > 5000U)
            {
                return invalid;
            }
            parsed.highlightDurationMs = ms;
            sawDuration                = true;
            continue;
        }
        if (key == R"json("sortBy")json" && ! sawSortBy)
        {
            std::string_view text;
            if (! ParseQuotedString(value, text))
            {
                return invalid;
            }
            if (text == "cpu")
            {
                parsed.sortBy = ProcessSortBy::Cpu;
            }
            else if (text == "memory")
            {
                parsed.sortBy = ProcessSortBy::Memory;
            }
            else
            {
                return invalid;
            }
            sawSortBy = true;
            continue;
        }
        if (key == R"json("columnMode")json" && ! sawColumns)
        {
            std::string_view text;
            if (! ParseQuotedString(value, text))
            {
                return invalid;
            }
            if (text == "auto")
            {
                parsed.columns = ProcessColumnsMode::Auto;
            }
            else if (text == "1")
            {
                parsed.columns = ProcessColumnsMode::One;
            }
            else if (text == "2")
            {
                parsed.columns = ProcessColumnsMode::Two;
            }
            else
            {
                return invalid;
            }
            sawColumns = true;
            continue;
        }
        return invalid;
    }
    return S_OK;
}

HRESULT CreateProcessMonitorProvider(REFIID interfaceId, const RedXeFactoryOptions* options, IRedXeHost* host, void** result) noexcept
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
    ProcessMonitorOptions parsed{};
    HRESULT configurationResult = ParseProcessMonitorOptions(options, parsed);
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
    const uint32_t configData[]{static_cast<uint32_t>(parsed.groupingMode),
                                static_cast<uint32_t>(parsed.hideIdle),
                                parsed.highlightDurationMs,
                                static_cast<uint32_t>(parsed.sortBy),
                                static_cast<uint32_t>(parsed.columns)};
    const uint64_t configHash = ProcessViewerCache::HashBytes(configData, sizeof(configData));
    auto* provider            = new (std::nothrow) ProcessMonitorProvider(std::move(dataProvider), parsed, PanelColorFromOptions(options), host, configHash);
    if (! provider)
    {
        return E_OUTOFMEMORY;
    }
    *result = static_cast<IRedXeWidgetProvider*>(provider);
    return S_OK;
}
