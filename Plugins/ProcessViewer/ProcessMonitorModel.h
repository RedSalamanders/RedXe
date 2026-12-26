#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

enum class ProcessGroupingMode : uint32_t
{
    AppTree = 0,
    StrictTree,
    Flat,
    ByName,
};

enum class ProcessSortBy : uint32_t
{
    Cpu = 0,
    Memory,
};

enum class ProcessColumnsMode : uint32_t
{
    Auto = 0,
    One,
    Two,
};

struct ProcessMonitorOptions final
{
    ProcessGroupingMode groupingMode = ProcessGroupingMode::AppTree;
    bool hideIdle                    = true;
    uint32_t highlightDurationMs     = 1400;
    ProcessSortBy sortBy             = ProcessSortBy::Cpu;
    ProcessColumnsMode columns       = ProcessColumnsMode::Auto;
};

struct ProcessSampleInput final
{
    uint64_t processId       = 0;
    uint64_t parentProcessId = 0;
    uint64_t workingSetBytes = 0;
    uint64_t createTime100ns = 0;
    double cpuPercent        = 0.0;
    const wchar_t* name      = nullptr;
    uint32_t nameCharacters  = 0;
    bool cpuAvailable        = false;
    bool memoryAvailable     = false;
};

struct ProcessDisplayRow final
{
    static constexpr uint32_t kMaxNameCharacters = 63;

    uint64_t key             = 0;
    uint64_t groupKey        = 0;
    uint64_t processId       = 0;
    uint64_t workingSetBytes = 0;
    float cpuPercent         = 0.0f;
    float appearAlpha        = 0.0f;
    float exitAlpha          = 0.0f;
    float childTrendAlpha    = 0.0f;
    int32_t childTrend       = 0; // +1 up, -1 down, 0 none
    uint32_t childCount      = 0;
    uint32_t indentLevel     = 0;
    bool expanded            = false;
    bool expandable          = false;
    bool isExiting           = false;
    bool isGroupAggregate    = false;
    bool cpuAvailable        = false;
    bool memoryAvailable     = false;
    uint32_t nameCharacters  = 0;
    std::array<wchar_t, kMaxNameCharacters + 1> name{};
};

class ProcessMonitorModel final
{
public:
    static constexpr uint32_t kMaxRawProcesses = 2048;
    static constexpr uint32_t kMaxDisplayRows  = 2048;
    static constexpr uint32_t kMaxExitingRows  = 128;
    static constexpr uint32_t kMaxExpanded     = 64;
    static constexpr uint32_t kMaxLifecycle    = 512;
    static constexpr uint32_t kMaxChildHistory = 1024;
    static constexpr uint32_t kMaxViewportKeys = 256;

    ProcessMonitorModel() noexcept = default;

    void SetOptions(const ProcessMonitorOptions& options) noexcept;
    [[nodiscard]] const ProcessMonitorOptions& Options() const noexcept
    {
        return _options;
    }

    void ResetBaseline() noexcept;
    [[nodiscard]] bool HasBaseline() const noexcept
    {
        return _hasBaseline;
    }
    void SetViewportWindow(uint32_t visibleStart, uint32_t visibleCapacity, std::span<const uint32_t> cachedOrder = {}) noexcept;
    void IngestSnapshot(const ProcessSampleInput* inputs, uint32_t inputCount, uint64_t nowMs) noexcept;
    void Resort(uint64_t nowMs) noexcept;
    [[nodiscard]] bool Tick(uint64_t nowMs) noexcept;
    [[nodiscard]] bool ToggleExpand(uint64_t groupKey) noexcept;
    [[nodiscard]] bool IsExpanded(uint64_t groupKey) const noexcept;

    void ExportCacheData(ProcessDisplayRow* rowsOut,
                         uint32_t maxRows,
                         uint32_t& rowCountOut,
                         uint64_t* baselineKeysOut,
                         uint32_t maxBaselineKeys,
                         uint32_t& baselineKeyCountOut,
                         uint64_t* expandedOut,
                         uint32_t maxExpanded,
                         uint32_t& expandedCountOut) const noexcept;
    void RestoreCacheData(const ProcessDisplayRow* rowsIn,
                          uint32_t rowCountIn,
                          const uint64_t* baselineKeysIn,
                          uint32_t baselineKeyCountIn,
                          const uint64_t* expandedIn,
                          uint32_t expandedCountIn,
                          uint32_t activeProcessCount,
                          uint32_t groupCount) noexcept;
    [[nodiscard]] bool HasActiveAnimations() const noexcept
    {
        return _hasActiveAnimations;
    }

    [[nodiscard]] bool UsesCachedDisplay() const noexcept
    {
        return _cachedDisplay;
    }

    [[nodiscard]] uint32_t RowCount() const noexcept
    {
        return _displayCount;
    }
    [[nodiscard]] const ProcessDisplayRow* Rows() const noexcept
    {
        return _displayRows.data();
    }
    [[nodiscard]] uint32_t ActiveProcessCount() const noexcept
    {
        return _activeProcessCount;
    }
    [[nodiscard]] uint32_t GroupCount() const noexcept
    {
        return _groupCount;
    }

private:
    struct RawNode final
    {
        uint64_t processId       = 0;
        uint64_t parentProcessId = 0;
        uint64_t workingSetBytes = 0;
        uint64_t createTime100ns = 0;
        uint64_t identityKey     = 0;
        uint64_t nameHash        = 0;
        double cpuPercent        = 0.0;
        uint32_t rootIndex       = 0;
        int32_t parentIndex      = -1;
        bool isBarrier           = false;
        bool isIdleProcess       = false;
        bool cpuAvailable        = false;
        bool memoryAvailable     = false;
        uint32_t nameCharacters  = 0;
        std::array<wchar_t, ProcessDisplayRow::kMaxNameCharacters + 1> name{};
    };

    struct GroupBucket final
    {
        uint64_t groupKey         = 0;
        uint64_t primaryProcessId = 0;
        uint64_t workingSetBytes  = 0;
        double cpuPercent         = 0.0;
        uint32_t leadRawIndex     = 0;
        uint32_t childCount       = 0;
        bool cpuAvailable         = false;
        bool memoryAvailable      = false;
        bool isByNameAggregate    = false;
        bool expanded             = false;
        int32_t childTrend        = 0;
        float appearAlpha         = 0.0f;
        float childTrendAlpha     = 0.0f;
        uint32_t nameCharacters   = 0;
        std::array<wchar_t, ProcessDisplayRow::kMaxNameCharacters + 1> name{};
    };

    struct AppearEntry final
    {
        uint64_t key     = 0;
        uint64_t startMs = 0;
        bool active      = false;
    };

    struct ChildTrendEntry final
    {
        uint64_t groupKey = 0;
        uint32_t count    = 0;
        int32_t trend     = 0;
        uint64_t startMs  = 0;
        bool hasTrend     = false;
        bool seenThisTick = false;
    };

    struct ExitingEntry final
    {
        ProcessDisplayRow row{};
        uint64_t startMs = 0;
        bool active      = false;
    };

    struct VisibleSnapshotRow final
    {
        uint64_t identityKey     = 0;
        uint64_t groupKey        = 0;
        uint64_t processId       = 0;
        uint64_t workingSetBytes = 0;
        float cpuPercent         = 0.0f;
        uint32_t childCount      = 0;
        bool cpuAvailable        = false;
        bool memoryAvailable     = false;
        bool isGroupAggregate    = false;
        uint32_t nameCharacters  = 0;
        std::array<wchar_t, ProcessDisplayRow::kMaxNameCharacters + 1> name{};
    };

    [[nodiscard]] bool ContainsLiveKey(uint64_t key) const noexcept;
    [[nodiscard]] bool ContainsPrevLiveKey(uint64_t key) const noexcept;
    [[nodiscard]] bool IsInLastViewport(uint64_t key) const noexcept;
    void RecordAppear(uint64_t key, uint64_t nowMs) noexcept;
    [[nodiscard]] float QueryAppearAlpha(uint64_t key, uint64_t nowMs) const noexcept;
    void UpdateChildTrend(uint64_t groupKey, uint32_t childCount, uint64_t nowMs, int32_t& trendOut, float& alphaOut) noexcept;
    void RemoveExiting(uint64_t key) noexcept;
    void AddExiting(const VisibleSnapshotRow& previous, uint64_t nowMs) noexcept;
    void RebuildDisplayRows(uint64_t nowMs) noexcept;

    ProcessMonitorOptions _options{};
    bool _hasBaseline            = false;
    bool _hasActiveAnimations    = false;
    bool _cachedDisplay          = false;
    uint32_t _rawCount           = 0;
    uint32_t _bucketCount        = 0;
    uint32_t _displayCount       = 0;
    uint32_t _activeProcessCount = 0;
    uint32_t _groupCount         = 0;
    uint32_t _liveKeyCount       = 0;
    uint32_t _prevLiveKeyCount   = 0;
    uint32_t _prevVisibleCount   = 0;
    uint32_t _expandedCount      = 0;
    uint32_t _viewportStart      = 0;
    uint32_t _viewportCapacity   = UINT32_MAX;
    uint32_t _viewportKeyCount   = 0;
    std::array<uint64_t, kMaxViewportKeys> _viewportKeys{};
    std::array<RawNode, kMaxRawProcesses> _raw{};
    std::array<uint64_t, kMaxRawProcesses> _liveKeys{};
    std::array<uint64_t, kMaxRawProcesses> _prevLiveKeys{};
    std::array<VisibleSnapshotRow, kMaxRawProcesses> _prevVisible{};
    std::array<VisibleSnapshotRow, kMaxRawProcesses> _currentVisible{};
    uint32_t _currentVisibleCount = 0;
    std::array<GroupBucket, kMaxRawProcesses> _buckets{};
    std::array<uint32_t, kMaxRawProcesses> _bucketOrder{};
    std::array<uint32_t, kMaxRawProcesses> _childScratch{};
    std::array<ProcessDisplayRow, kMaxDisplayRows> _displayRows{};
    std::array<uint64_t, kMaxExpanded> _expanded{};
    std::array<AppearEntry, kMaxLifecycle> _appear{};
    std::array<ChildTrendEntry, kMaxChildHistory> _childHistory{};
    std::array<ExitingEntry, kMaxExitingRows> _exiting{};
};

[[nodiscard]] bool ProcessMonitorIsBarrierName(std::wstring_view name) noexcept;
