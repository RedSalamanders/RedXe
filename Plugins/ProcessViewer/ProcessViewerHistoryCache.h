#pragma once

#include "LogGraphWidget.h"
#include "ProcessMonitorModel.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace ProcessViewerCache
{
inline constexpr uint32_t kLogGraphCount                 = static_cast<uint32_t>(LogGraphKind::Count);
inline constexpr uint32_t kLogGraphMaxSamples            = 1024;
inline constexpr uint32_t kClassicWidgetKindCount        = 10;
inline constexpr uint32_t kClassicSampleMaxBytes         = 12000;
inline constexpr uint32_t kProcessMonitorMaxCachedRows   = 128;
inline constexpr uint32_t kProcessMonitorMaxBaselineKeys = 1024;

inline constexpr size_t kLogGraphCapBytes       = 112ULL * 1024ULL;
inline constexpr size_t kClassicWidgetCapBytes  = 128ULL * 1024ULL;
inline constexpr size_t kProcessMonitorCapBytes = 40ULL * 1024ULL;
inline constexpr size_t kTotalCacheCapBytes     = 288ULL * 1024ULL;

struct CachedTracePoint final
{
    static constexpr uint8_t kPrimaryValid   = 1U << 0U;
    static constexpr uint8_t kSecondaryValid = 1U << 1U;
    static constexpr uint8_t kTertiaryValid  = 1U << 2U;

    int64_t qpcTicks  = 0;
    float primary     = 0.0f;
    float secondary   = 0.0f;
    float tertiary    = 0.0f;
    uint8_t validMask = 0;
    uint8_t reserved[3]{};

    [[nodiscard]] bool PrimaryValid() const noexcept
    {
        return (validMask & kPrimaryValid) != 0U;
    }
    [[nodiscard]] bool SecondaryValid() const noexcept
    {
        return (validMask & kSecondaryValid) != 0U;
    }
    [[nodiscard]] bool TertiaryValid() const noexcept
    {
        return (validMask & kTertiaryValid) != 0U;
    }
};
static_assert(sizeof(CachedTracePoint) == 24);

struct CachedLogGraphSnapshot final
{
    std::array<CachedTracePoint, kLogGraphMaxSamples> ring{};
    uint32_t head              = 0;
    uint32_t count             = 0;
    uint32_t activeInterfaces  = 0;
    uint32_t reserved0         = 0;
    double primaryCurr         = 0.0;
    double primaryEdgeStart    = 0.0;
    int64_t edgeStartQpc       = 0;
    double secondaryCurr       = 0.0;
    double secondaryEdgeStart  = 0.0;
    double tertiaryCurr        = 0.0;
    uint64_t logicalCores      = 0;
    uint64_t freqMhz           = 0;
    uint64_t memUsedBytes      = 0;
    uint64_t memTotalBytes     = 0;
    uint64_t memAvailableBytes = 0;
    uint64_t memCachedBytes    = 0;
    double commitPercent       = 0.0;
    double observedPeak        = 0.0;
    uint64_t powerSourceKind   = 0;
    bool primaryValid          = false;
    bool secondaryValid        = false;
    bool tertiaryValid         = false;
    bool commitValid           = false;
    uint8_t reserved1[4]{};
};

struct CachedProcessMonitorSnapshot final
{
    ProcessSortBy activeSortBy = ProcessSortBy::Cpu;
    uint32_t overflowPage      = 0;
    uint32_t rowCount          = 0;
    uint32_t activeProcesses   = 0;
    uint32_t groupCount        = 0;
    uint32_t expandedCount     = 0;
    uint32_t baselineKeyCount  = 0;
    uint32_t reserved0         = 0;
    std::array<uint64_t, ProcessMonitorModel::kMaxExpanded> expandedKeys{};
    std::array<ProcessDisplayRow, kProcessMonitorMaxCachedRows> rows{};
    std::array<uint64_t, kProcessMonitorMaxBaselineKeys> baselineKeys{};
};

inline constexpr uint8_t kMetricPrioritySummary = 1; // Coarse machine summary (System Pulse fallback)
inline constexpr uint8_t kMetricPriorityDirect  = 2; // Direct metric dataset (CPU/Memory/Network/Power/Thermal)

struct SharedMetricSample final
{
    int64_t qpcTicks           = 0;
    uint64_t sequence          = 0;
    double primary             = 0.0;
    double secondary           = 0.0;
    double tertiary            = 0.0;
    uint64_t logicalCores      = 0;
    uint64_t freqMhz           = 0;
    uint64_t memUsedBytes      = 0;
    uint64_t memTotalBytes     = 0;
    uint64_t memAvailableBytes = 0;
    uint64_t memCachedBytes    = 0;
    double commitPercent       = 0.0;
    uint64_t powerSourceKind   = 0;
    uint32_t activeInterfaces  = 0;
    uint8_t priority           = kMetricPriorityDirect;
    bool primaryValid          = false;
    bool secondaryValid        = false;
    bool tertiaryValid         = false;
    bool hasLogicalCores       = false;
    bool hasFreqMhz            = false;
    bool hasMemoryBytes        = false;
    bool hasCommitPercent      = false;
    bool hasActiveInterfaces   = false;
    bool hasPowerSourceKind    = false;
    uint8_t reserved[2]{};
};

struct SharedMetricTail final
{
    int64_t latestQpcTicks     = 0;
    double primaryCurr         = 0.0;
    double secondaryCurr       = 0.0;
    double tertiaryCurr        = 0.0;
    uint64_t memUsedBytes      = 0;
    uint64_t memTotalBytes     = 0;
    uint64_t memAvailableBytes = 0;
    uint64_t memCachedBytes    = 0;
    double commitPercent       = 0.0;
    uint32_t sampleCount       = 0;
    bool primaryValid          = false;
    bool secondaryValid        = false;
    bool tertiaryValid         = false;
    bool commitValid           = false;
};

struct HistoryCacheMetrics final
{
    size_t logGraphBytes       = 0;
    size_t classicBytes        = 0;
    size_t processMonitorBytes = 0;
    size_t totalBytes          = 0;
    size_t capBytes            = kTotalCacheCapBytes;
    uint32_t populatedSlots    = 0;
};

[[nodiscard]] uint64_t HashString(const char* text) noexcept;
[[nodiscard]] uint64_t HashBytes(const void* data, size_t sizeBytes) noexcept;

void ResetAll() noexcept;
[[nodiscard]] HistoryCacheMetrics QueryMetrics() noexcept;

void AppendSharedMetricSample(LogGraphKind kind, uintptr_t hostKey, const SharedMetricSample& sample) noexcept;
void UpdateSharedCpuThermal(uintptr_t hostKey, double maxTempC) noexcept;
[[nodiscard]] int64_t GetSharedMetricLatestQpc(LogGraphKind kind, uintptr_t hostKey) noexcept;
[[nodiscard]] bool ReadRecentSharedMetricSamples(LogGraphKind kind,
                                                 uintptr_t hostKey,
                                                 int64_t afterQpcTicks,
                                                 bool sumPrimaryAndSecondary,
                                                 float* outValues,
                                                 uint32_t maxValues,
                                                 SharedMetricTail& outTail) noexcept;

void SaveLogGraph(LogGraphKind kind, uintptr_t hostKey, uint64_t instanceHash, const CachedLogGraphSnapshot& snapshot) noexcept;
[[nodiscard]] bool LoadLogGraph(LogGraphKind kind, uintptr_t hostKey, uint64_t instanceHash, CachedLogGraphSnapshot& snapshot) noexcept;

void SaveClassicWidget(uint32_t viewerKindIndex,
                       uintptr_t hostKey,
                       uint64_t instanceHash,
                       uint64_t configHash,
                       const void* sampleBytes,
                       size_t sampleSize,
                       uint32_t overflowPage,
                       int64_t lastSampleQpc = 0) noexcept;
[[nodiscard]] bool LoadClassicWidget(uint32_t viewerKindIndex,
                                     uintptr_t hostKey,
                                     uint64_t instanceHash,
                                     uint64_t configHash,
                                     void* sampleBytes,
                                     size_t sampleSize,
                                     uint32_t& overflowPageOut,
                                     int64_t* lastSampleQpcOut = nullptr) noexcept;

void SaveProcessMonitor(uintptr_t hostKey, uint64_t instanceHash, uint64_t configHash, const CachedProcessMonitorSnapshot& snapshot) noexcept;
[[nodiscard]] bool LoadProcessMonitor(uintptr_t hostKey, uint64_t instanceHash, uint64_t configHash, CachedProcessMonitorSnapshot& snapshot) noexcept;
} // namespace ProcessViewerCache
