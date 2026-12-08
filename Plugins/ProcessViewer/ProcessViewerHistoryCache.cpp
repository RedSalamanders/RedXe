#include "ProcessViewerHistoryCache.h"

#include <cstring>
#include <windows.h>

namespace ProcessViewerCache
{
namespace
{
struct LogGraphCacheSlot final
{
    CachedLogGraphSnapshot snapshot{};
    uintptr_t hostKey     = 0;
    uint64_t instanceHash = 0;
    bool populated        = false;
    uint8_t reserved[7]{};
};

struct ClassicWidgetCacheSlot final
{
    std::array<uint8_t, kClassicSampleMaxBytes> sampleBytes{};
    uintptr_t hostKey     = 0;
    uint64_t instanceHash = 0;
    uint64_t configHash   = 0;
    uint32_t overflowPage = 0;
    bool populated        = false;
    uint8_t reserved[3]{};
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
};

static_assert(sizeof(TelemetryHistoryCacheStore::logGraphs) <= kLogGraphCapBytes, "LogGraph page-switch cache exceeds compile-time byte budget");
static_assert(sizeof(TelemetryHistoryCacheStore::classicWidgets) <= kClassicWidgetCapBytes,
              "Classic widget page-switch cache exceeds compile-time byte budget");
static_assert(sizeof(TelemetryHistoryCacheStore::processMonitor) <= kProcessMonitorCapBytes,
              "ProcessMonitor page-switch cache exceeds compile-time byte budget");
static_assert(sizeof(TelemetryHistoryCacheStore) <= kTotalCacheCapBytes, "Total ProcessViewer page-switch cache exceeds compile-time 288 KiB budget");

SRWLOCK g_cacheLock = SRWLOCK_INIT;
TelemetryHistoryCacheStore g_cacheStore{};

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
    g_cacheStore = TelemetryHistoryCacheStore{};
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

void SaveLogGraph(LogGraphKind kind, uintptr_t hostKey, uint64_t instanceHash, const CachedLogGraphSnapshot& snapshot) noexcept
{
    const uint32_t idx = static_cast<uint32_t>(kind);
    if (idx >= kLogGraphCount || snapshot.count == 0)
    {
        return;
    }
    AcquireSRWLockExclusive(&g_cacheLock);
    LogGraphCacheSlot& slot = g_cacheStore.logGraphs[idx];
    slot.snapshot           = snapshot;
    slot.hostKey            = hostKey;
    slot.instanceHash       = instanceHash;
    slot.populated          = true;
    ReleaseSRWLockExclusive(&g_cacheLock);
}

bool LoadLogGraph(LogGraphKind kind, uintptr_t hostKey, uint64_t instanceHash, CachedLogGraphSnapshot& snapshot) noexcept
{
    const uint32_t idx = static_cast<uint32_t>(kind);
    if (idx >= kLogGraphCount)
    {
        return false;
    }
    AcquireSRWLockShared(&g_cacheLock);
    const LogGraphCacheSlot& slot = g_cacheStore.logGraphs[idx];
    const bool hit                = slot.populated && slot.hostKey == hostKey && slot.instanceHash == instanceHash;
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
                       uint32_t overflowPage) noexcept
{
    if (viewerKindIndex >= kClassicWidgetKindCount || ! sampleBytes || sampleSize == 0 || sampleSize > kClassicSampleMaxBytes)
    {
        return;
    }
    AcquireSRWLockExclusive(&g_cacheLock);
    ClassicWidgetCacheSlot& slot = g_cacheStore.classicWidgets[viewerKindIndex];
    std::memcpy(slot.sampleBytes.data(), sampleBytes, sampleSize);
    slot.hostKey      = hostKey;
    slot.instanceHash = instanceHash;
    slot.configHash   = configHash;
    slot.overflowPage = overflowPage;
    slot.populated    = true;
    ReleaseSRWLockExclusive(&g_cacheLock);
}

bool LoadClassicWidget(uint32_t viewerKindIndex,
                       uintptr_t hostKey,
                       uint64_t instanceHash,
                       uint64_t configHash,
                       void* sampleBytes,
                       size_t sampleSize,
                       uint32_t& overflowPageOut) noexcept
{
    if (viewerKindIndex >= kClassicWidgetKindCount || ! sampleBytes || sampleSize == 0 || sampleSize > kClassicSampleMaxBytes)
    {
        return false;
    }
    AcquireSRWLockShared(&g_cacheLock);
    const ClassicWidgetCacheSlot& slot = g_cacheStore.classicWidgets[viewerKindIndex];
    const bool hit                     = slot.populated && slot.hostKey == hostKey && slot.instanceHash == instanceHash && slot.configHash == configHash;
    if (hit)
    {
        std::memcpy(sampleBytes, slot.sampleBytes.data(), sampleSize);
        overflowPageOut = slot.overflowPage;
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
