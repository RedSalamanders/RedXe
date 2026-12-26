#include "ProcessViewerHistoryCache.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <wil/resource.h>
#include <windows.h>

namespace ProcessViewerCache
{
namespace
{
struct LogGraphCacheSlot final
{
    CachedLogGraphSnapshot snapshot{};
    uintptr_t hostKey     = 0;
    uint64_t lastSequence = 0;
    int64_t lastQpcTicks  = 0;
    uint8_t lastPriority  = 0;
    bool hasSequence      = false;
    bool populated        = false;
    uint8_t reserved[5]{};
};

struct ClassicWidgetCacheSlot final
{
    std::array<uint8_t, kClassicSampleMaxBytes> sampleBytes{};
    uintptr_t hostKey        = 0;
    uint64_t instanceHash    = 0;
    uint64_t configHash      = 0;
    int64_t lastSampleQpc    = 0;
    uint32_t overflowPage    = 0;
    uint32_t viewerKindIndex = 0;
    uint32_t sampleSize      = 0;
    bool populated           = false;

    [[nodiscard]] bool Matches(uint32_t kind, uintptr_t host, uint64_t instance, uint64_t config) const noexcept
    {
        return populated && viewerKindIndex == kind && hostKey == host && instanceHash == instance && configHash == config;
    }
};

struct ProcessMonitorCacheSlot final
{
    CachedProcessMonitorSnapshot snapshot{};
    uintptr_t hostKey     = 0;
    uint64_t instanceHash = 0;
    uint64_t configHash   = 0;
    bool populated        = false;
    uint8_t reserved[7]{};
};

struct TelemetryHistoryCacheStore final
{
    std::array<LogGraphCacheSlot, kLogGraphCount> logGraphs{};
    std::array<ClassicWidgetCacheSlot, kClassicWidgetKindCount> classicWidgets{};
    ProcessMonitorCacheSlot processMonitor{};
    size_t nextClassicSlot = 0;
};

static_assert(sizeof(TelemetryHistoryCacheStore::logGraphs) <= kLogGraphCapBytes, "LogGraph page-switch cache exceeds compile-time byte budget");
static_assert(sizeof(TelemetryHistoryCacheStore::classicWidgets) <= kClassicWidgetCapBytes,
              "Classic widget page-switch cache exceeds compile-time byte budget");
static_assert(sizeof(TelemetryHistoryCacheStore::processMonitor) <= kProcessMonitorCapBytes,
              "ProcessMonitor page-switch cache exceeds compile-time byte budget");
static_assert(sizeof(TelemetryHistoryCacheStore) <= kTotalCacheCapBytes, "Total ProcessViewer page-switch cache exceeds compile-time 288 KiB budget");

SRWLOCK g_cacheLock = SRWLOCK_INIT;
TelemetryHistoryCacheStore g_cacheStore{};

[[nodiscard]] int64_t QueryQpcFreqCached() noexcept
{
    static const int64_t kFreq = []() noexcept
    {
        LARGE_INTEGER freq{};
        return (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) ? freq.QuadPart : 10'000'000LL;
    }();
    return kFreq;
}

void ApplySharedMetadata(CachedLogGraphSnapshot& dst, const SharedMetricSample& sample, double tertiary, bool tertiaryValid) noexcept
{
    dst.primaryCurr    = sample.primary;
    dst.primaryValid   = sample.primaryValid;
    dst.secondaryCurr  = sample.secondary;
    dst.secondaryValid = sample.secondaryValid;
    dst.tertiaryCurr   = tertiary;
    dst.tertiaryValid  = tertiaryValid;
    dst.edgeStartQpc   = sample.qpcTicks;
    if (sample.hasLogicalCores)
    {
        dst.logicalCores = sample.logicalCores;
    }
    if (sample.hasFreqMhz)
    {
        dst.freqMhz = sample.freqMhz;
    }
    if (sample.hasMemoryBytes)
    {
        dst.memUsedBytes      = sample.memUsedBytes;
        dst.memTotalBytes     = sample.memTotalBytes;
        dst.memAvailableBytes = sample.memAvailableBytes;
        dst.memCachedBytes    = sample.memCachedBytes;
    }
    if (sample.hasCommitPercent)
    {
        dst.commitPercent = sample.commitPercent;
        dst.commitValid   = true;
    }
    if (sample.hasActiveInterfaces)
    {
        dst.activeInterfaces = sample.activeInterfaces;
    }
    if (sample.hasPowerSourceKind)
    {
        dst.powerSourceKind = sample.powerSourceKind;
    }
}

[[nodiscard]] uint64_t MixHashBytes(uint64_t hash, const uint8_t* bytes, size_t count) noexcept
{
    constexpr uint64_t kFnvPrime = 1099511628211ULL;
    for (size_t i = 0; i < count; ++i)
    {
        hash ^= bytes[i];
        hash *= kFnvPrime;
    }
    return hash;
}
} // namespace

uint64_t HashString(const char* text) noexcept
{
    constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
    if (! text)
    {
        return kFnvOffsetBasis;
    }
    return MixHashBytes(kFnvOffsetBasis, reinterpret_cast<const uint8_t*>(text), std::strlen(text));
}

uint64_t HashBytes(const void* data, size_t sizeBytes) noexcept
{
    constexpr uint64_t kFnvOffsetBasis = 14695981039346656037ULL;
    if (! data || sizeBytes == 0)
    {
        return kFnvOffsetBasis;
    }
    return MixHashBytes(kFnvOffsetBasis, static_cast<const uint8_t*>(data), sizeBytes);
}

void ResetAll() noexcept
{
    AcquireSRWLockExclusive(&g_cacheLock);
    std::destroy_at(&g_cacheStore);
    std::construct_at(&g_cacheStore);
    ReleaseSRWLockExclusive(&g_cacheLock);
}

HistoryCacheMetrics QueryMetrics() noexcept
{
    HistoryCacheMetrics metrics{};
    metrics.logGraphBytes       = sizeof(TelemetryHistoryCacheStore::logGraphs);
    metrics.classicBytes        = sizeof(TelemetryHistoryCacheStore::classicWidgets);
    metrics.processMonitorBytes = sizeof(TelemetryHistoryCacheStore::processMonitor);
    metrics.totalBytes          = sizeof(TelemetryHistoryCacheStore);
    metrics.capBytes            = kTotalCacheCapBytes;

    AcquireSRWLockShared(&g_cacheLock);
    for (const auto& slot : g_cacheStore.logGraphs)
    {
        if (slot.populated)
        {
            ++metrics.populatedSlots;
        }
    }
    for (const auto& slot : g_cacheStore.classicWidgets)
    {
        if (slot.populated)
        {
            ++metrics.populatedSlots;
        }
    }
    if (g_cacheStore.processMonitor.populated)
    {
        ++metrics.populatedSlots;
    }
    ReleaseSRWLockShared(&g_cacheLock);
    return metrics;
}

void AppendSharedMetricSample(LogGraphKind kind, uintptr_t hostKey, const SharedMetricSample& sample) noexcept
{
    const uint32_t idx = static_cast<uint32_t>(kind);
    if (idx >= kLogGraphCount || hostKey == 0)
    {
        return;
    }

    const int64_t secondQpc = QueryQpcFreqCached();
    const auto lock         = wil::AcquireSRWLockExclusive(&g_cacheLock);
    LogGraphCacheSlot& slot = g_cacheStore.logGraphs[idx];
    if (slot.hostKey != hostKey)
    {
        slot         = LogGraphCacheSlot{};
        slot.hostKey = hostKey;
    }

    CachedLogGraphSnapshot& dst = slot.snapshot;
    const bool tValid           = sample.tertiaryValid || (kind == LogGraphKind::CpuGraph && dst.tertiaryValid);
    const double tVal           = sample.tertiaryValid ? sample.tertiary : dst.tertiaryCurr;
    const CachedTracePoint point{sample.qpcTicks,
                                 sample.primaryValid ? static_cast<float>(sample.primary) : CachedTracePoint::kUnavailable,
                                 sample.secondaryValid ? static_cast<float>(sample.secondary) : CachedTracePoint::kUnavailable};

    if (slot.populated && dst.count > 0)
    {
        if (sample.qpcTicks < slot.lastQpcTicks ||
            (sample.priority == slot.lastPriority && sample.sequence != 0 && slot.hasSequence && slot.lastSequence == sample.sequence))
            return;
        const auto elapsed = sample.qpcTicks - slot.lastQpcTicks;
        if (sample.priority < slot.lastPriority && elapsed <= secondQpc)
            return;
        if (sample.priority > slot.lastPriority && elapsed < secondQpc / 2)
        {
            const uint32_t latestIdx = (dst.head + dst.count - 1U) % kLogGraphMaxSamples;
            dst.ring[latestIdx]      = point;
            ApplySharedMetadata(dst, sample, tVal, tValid);
            slot.lastSequence = sample.sequence;
            slot.hasSequence  = (sample.sequence != 0);
            slot.lastQpcTicks = sample.qpcTicks;
            slot.lastPriority = sample.priority;
            return;
        }
    }

    const uint32_t writeIdx = (dst.head + dst.count) % kLogGraphMaxSamples;
    dst.ring[writeIdx]      = point;
    if (dst.count < kLogGraphMaxSamples)
    {
        ++dst.count;
    }
    else
    {
        dst.head = (dst.head + 1U) % kLogGraphMaxSamples;
    }

    dst.primaryEdgeStart   = dst.primaryValid ? dst.primaryCurr : sample.primary;
    dst.secondaryEdgeStart = dst.secondaryValid ? dst.secondaryCurr : sample.secondary;
    ApplySharedMetadata(dst, sample, tVal, tValid);

    slot.lastSequence = sample.sequence;
    slot.hasSequence  = (sample.sequence != 0);
    slot.lastQpcTicks = sample.qpcTicks;
    slot.lastPriority = sample.priority;
    slot.populated    = true;
}

void UpdateSharedCpuThermal(uintptr_t hostKey, double maxTempC) noexcept
{
    if (hostKey == 0 || maxTempC <= 0.0 || maxTempC >= 150.0)
    {
        return;
    }
    AcquireSRWLockExclusive(&g_cacheLock);
    LogGraphCacheSlot& slot = g_cacheStore.logGraphs[static_cast<uint32_t>(LogGraphKind::CpuGraph)];
    if (slot.hostKey != hostKey)
    {
        slot         = LogGraphCacheSlot{};
        slot.hostKey = hostKey;
    }
    slot.snapshot.tertiaryCurr  = maxTempC;
    slot.snapshot.tertiaryValid = true;
    ReleaseSRWLockExclusive(&g_cacheLock);
}

int64_t GetSharedMetricLatestQpc(LogGraphKind kind, uintptr_t hostKey) noexcept
{
    const uint32_t idx = static_cast<uint32_t>(kind);
    if (idx >= kLogGraphCount || hostKey == 0)
    {
        return 0;
    }
    AcquireSRWLockShared(&g_cacheLock);
    const LogGraphCacheSlot& slot = g_cacheStore.logGraphs[idx];
    const int64_t latest          = (slot.populated && slot.hostKey == hostKey && slot.snapshot.count > 0) ? slot.lastQpcTicks : 0;
    ReleaseSRWLockShared(&g_cacheLock);
    return latest;
}

bool ReadRecentSharedMetricSamples(LogGraphKind kind,
                                   uintptr_t hostKey,
                                   int64_t afterQpcTicks,
                                   bool sumPrimaryAndSecondary,
                                   float* outValues,
                                   uint32_t maxValues,
                                   SharedMetricTail& outTail) noexcept
{
    outTail            = SharedMetricTail{};
    const uint32_t idx = static_cast<uint32_t>(kind);
    if (idx >= kLogGraphCount || hostKey == 0)
    {
        return false;
    }
    AcquireSRWLockShared(&g_cacheLock);
    const LogGraphCacheSlot& slot = g_cacheStore.logGraphs[idx];
    const bool hit                = slot.populated && slot.hostKey == hostKey && slot.snapshot.count > 0;
    if (! hit)
    {
        ReleaseSRWLockShared(&g_cacheLock);
        return false;
    }

    const CachedLogGraphSnapshot& src = slot.snapshot;
    outTail.latestQpcTicks            = slot.lastQpcTicks;
    outTail.primaryCurr               = src.primaryCurr;
    outTail.secondaryCurr             = src.secondaryCurr;
    outTail.tertiaryCurr              = src.tertiaryCurr;
    outTail.memUsedBytes              = src.memUsedBytes;
    outTail.memTotalBytes             = src.memTotalBytes;
    outTail.memAvailableBytes         = src.memAvailableBytes;
    outTail.memCachedBytes            = src.memCachedBytes;
    outTail.commitPercent             = src.commitPercent;
    outTail.primaryValid              = src.primaryValid;
    outTail.secondaryValid            = src.secondaryValid;
    outTail.tertiaryValid             = src.tertiaryValid;
    outTail.commitValid               = src.commitValid;

    if (outValues && maxValues > 0)
    {
        const uint32_t count = std::min(src.count, kLogGraphMaxSamples);
        uint32_t collected   = 0;
        for (uint32_t rev = 0; rev < count && collected < maxValues; ++rev)
        {
            const uint32_t ringIdx    = (src.head + count - 1U - rev) % kLogGraphMaxSamples;
            const CachedTracePoint pt = src.ring[ringIdx];
            if (pt.qpcTicks <= afterQpcTicks)
            {
                break;
            }
            if (sumPrimaryAndSecondary)
            {
                if (! pt.PrimaryValid() && ! pt.SecondaryValid())
                {
                    continue;
                }
                const float rx         = pt.PrimaryValid() ? std::max(0.0f, pt.primary) : 0.0f;
                const float tx         = pt.SecondaryValid() ? std::max(0.0f, pt.secondary) : 0.0f;
                outValues[collected++] = rx + tx;
            }
            else
            {
                if (! pt.PrimaryValid())
                {
                    continue;
                }
                outValues[collected++] = pt.primary;
            }
        }
        std::reverse(outValues, outValues + collected);
        outTail.sampleCount = collected;
    }

    ReleaseSRWLockShared(&g_cacheLock);
    return true;
}

bool ReadSharedMetricHistory(LogGraphKind kind, uintptr_t hostKey, CachedLogGraphSnapshot& snapshot) noexcept
{
    const uint32_t idx = static_cast<uint32_t>(kind);
    if (idx >= kLogGraphCount)
    {
        return false;
    }
    AcquireSRWLockShared(&g_cacheLock);
    const LogGraphCacheSlot& slot = g_cacheStore.logGraphs[idx];
    const bool hit                = slot.populated && slot.hostKey == hostKey && slot.snapshot.count > 0;
    if (hit)
    {
        snapshot = slot.snapshot;
    }
    ReleaseSRWLockShared(&g_cacheLock);
    return hit;
}

void SaveClassicWidget(uint32_t viewerKindIndex,
                       uintptr_t hostKey,
                       uint64_t instanceHash,
                       uint64_t configHash,
                       const void* sampleBytes,
                       size_t sampleSize,
                       uint32_t overflowPage,
                       int64_t lastSampleQpc) noexcept
{
    if (viewerKindIndex >= kClassicWidgetKindCount || ! sampleBytes || sampleSize == 0 || sampleSize > kClassicSampleMaxBytes)
    {
        return;
    }
    AcquireSRWLockExclusive(&g_cacheLock);
    auto& slots = g_cacheStore.classicWidgets;
    auto slot   = std::find_if(slots.begin(), slots.end(), [&](const ClassicWidgetCacheSlot& entry) noexcept {
        return entry.Matches(viewerKindIndex, hostKey, instanceHash, configHash);
    });
    if (slot == slots.end())
    {
        slot                         = slots.begin() + static_cast<std::ptrdiff_t>(g_cacheStore.nextClassicSlot);
        g_cacheStore.nextClassicSlot = (g_cacheStore.nextClassicSlot + 1U) % slots.size();
    }
    std::memcpy(slot->sampleBytes.data(), sampleBytes, sampleSize);
    slot->viewerKindIndex = viewerKindIndex;
    slot->sampleSize      = static_cast<uint32_t>(sampleSize);
    slot->hostKey         = hostKey;
    slot->instanceHash    = instanceHash;
    slot->configHash      = configHash;
    slot->lastSampleQpc   = lastSampleQpc;
    slot->overflowPage    = overflowPage;
    slot->populated       = true;
    ReleaseSRWLockExclusive(&g_cacheLock);
}

bool LoadClassicWidget(uint32_t viewerKindIndex,
                       uintptr_t hostKey,
                       uint64_t instanceHash,
                       uint64_t configHash,
                       void* sampleBytes,
                       size_t sampleSize,
                       uint32_t& overflowPageOut,
                       int64_t* lastSampleQpcOut) noexcept
{
    if (viewerKindIndex >= kClassicWidgetKindCount || ! sampleBytes || sampleSize == 0 || sampleSize > kClassicSampleMaxBytes)
    {
        return false;
    }
    AcquireSRWLockShared(&g_cacheLock);
    const auto& slots = g_cacheStore.classicWidgets;
    const auto slot   = std::find_if(slots.begin(), slots.end(), [&](const ClassicWidgetCacheSlot& entry) noexcept {
        return entry.Matches(viewerKindIndex, hostKey, instanceHash, configHash) && entry.sampleSize == sampleSize;
    });
    const bool hit    = slot != slots.end();
    if (hit)
    {
        std::memcpy(sampleBytes, slot->sampleBytes.data(), sampleSize);
        overflowPageOut = slot->overflowPage;
        if (lastSampleQpcOut)
        {
            *lastSampleQpcOut = slot->lastSampleQpc;
        }
    }
    ReleaseSRWLockShared(&g_cacheLock);
    return hit;
}

void SaveProcessMonitor(uintptr_t hostKey, uint64_t instanceHash, uint64_t configHash, const CachedProcessMonitorSnapshot& snapshot) noexcept
{
    AcquireSRWLockExclusive(&g_cacheLock);
    ProcessMonitorCacheSlot& slot = g_cacheStore.processMonitor;
    slot.snapshot                 = snapshot;
    slot.hostKey                  = hostKey;
    slot.instanceHash             = instanceHash;
    slot.configHash               = configHash;
    slot.populated                = true;
    ReleaseSRWLockExclusive(&g_cacheLock);
}

bool LoadProcessMonitor(uintptr_t hostKey, uint64_t instanceHash, uint64_t configHash, CachedProcessMonitorSnapshot& snapshot) noexcept
{
    AcquireSRWLockShared(&g_cacheLock);
    const ProcessMonitorCacheSlot& slot = g_cacheStore.processMonitor;
    const bool hit                      = slot.populated && slot.hostKey == hostKey && slot.instanceHash == instanceHash && slot.configHash == configHash;
    if (hit)
    {
        snapshot = slot.snapshot;
    }
    ReleaseSRWLockShared(&g_cacheLock);
    return hit;
}
} // namespace ProcessViewerCache
