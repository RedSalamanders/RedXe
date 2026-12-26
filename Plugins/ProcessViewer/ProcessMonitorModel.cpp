#include "ProcessMonitorModel.h"

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace
{
constexpr uint64_t kByNameKeyFlag = 0x8000000000000000ULL;

[[nodiscard]] bool MetricBefore(ProcessSortBy sort, double cpuA, uint64_t memA, uint64_t pidA, double cpuB, uint64_t memB, uint64_t pidB) noexcept
{
    if (sort == ProcessSortBy::Memory && memA != memB)
        return memA > memB;
    if (cpuA != cpuB)
        return cpuA > cpuB;
    if (memA != memB)
        return memA > memB;
    return pidA < pidB;
}

[[nodiscard]] wchar_t FoldLower(wchar_t ch) noexcept
{
    if (ch >= L'A' && ch <= L'Z')
    {
        return static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return ch;
}

[[nodiscard]] bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i)
    {
        if (FoldLower(a[i]) != FoldLower(b[i]))
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] uint64_t HashNameLower(const wchar_t* text, uint32_t count) noexcept
{
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint16_t ch = static_cast<uint16_t>(FoldLower(text[i]));
        hash ^= (ch & 0xFFU);
        hash *= 1099511628211ULL;
        hash ^= (ch >> 8U);
        hash *= 1099511628211ULL;
    }
    return hash;
}

[[nodiscard]] uint64_t MixIdentityKey(uint64_t pid, uint64_t nameHash, uint64_t parentPid, uint64_t createTime) noexcept
{
    uint64_t hash = 14695981039346656037ULL;
    auto mix64    = [&](uint64_t v) noexcept
    {
        for (uint32_t byte = 0; byte < 8; ++byte)
        {
            hash ^= (v & 0xFFULL);
            hash *= 1099511628211ULL;
            v >>= 8U;
        }
    };
    mix64(pid);
    mix64(nameHash);
    mix64(createTime != 0 ? createTime : parentPid);
    return (hash & ~kByNameKeyFlag) | 1ULL;
}

void CopyTruncatedName(std::array<wchar_t, ProcessDisplayRow::kMaxNameCharacters + 1>& dst, uint32_t& dstLen, const wchar_t* src, uint32_t srcLen) noexcept
{
    if (! src || srcLen == 0)
    {
        dst[0] = L'\0';
        dstLen = 0;
        return;
    }
    const uint32_t clamped = std::min(srcLen, ProcessDisplayRow::kMaxNameCharacters);
    std::wmemcpy(dst.data(), src, clamped);
    dst[clamped] = L'\0';
    dstLen       = clamped;
}

[[nodiscard]] float FadeAlpha(uint64_t startMs, uint64_t nowMs, uint32_t durationMs) noexcept
{
    if (durationMs == 0 || nowMs <= startMs)
    {
        return 1.0f;
    }
    const uint64_t elapsed = nowMs - startMs;
    if (elapsed >= durationMs)
    {
        return 0.0f;
    }
    const float t = static_cast<float>(elapsed) / static_cast<float>(durationMs);
    return 1.0f - t;
}
} // namespace

bool ProcessMonitorIsBarrierName(std::wstring_view name) noexcept
{
    constexpr std::array<std::wstring_view, 9> kBarriers = {
        L"System",
        L"smss.exe",
        L"csrss.exe",
        L"wininit.exe",
        L"services.exe",
        L"svchost.exe",
        L"winlogon.exe",
        L"explorer.exe",
        L"sihost.exe",
    };
    for (const auto barrier : kBarriers)
    {
        if (EqualsIgnoreCase(name, barrier))
        {
            return true;
        }
    }
    return false;
}

void ProcessMonitorModel::SetOptions(const ProcessMonitorOptions& options) noexcept
{
    ProcessMonitorOptions clamped = options;
    clamped.highlightDurationMs   = std::clamp(clamped.highlightDurationMs, 300U, 5000U);
    if (clamped.groupingMode != _options.groupingMode || clamped.hideIdle != _options.hideIdle)
    {
        _options = clamped;
        ResetBaseline();
        return;
    }
    _options = clamped;
}

void ProcessMonitorModel::ResetBaseline() noexcept
{
    _hasBaseline         = false;
    _hasActiveAnimations = false;
    _prevLiveKeyCount    = 0;
    _prevVisibleCount    = 0;
    _viewportKeyCount    = 0;
    for (auto& entry : _appear)
    {
        entry.active = false;
    }
    for (auto& exitSlot : _exiting)
    {
        exitSlot.active = false;
    }
    for (auto& childSlot : _childHistory)
    {
        childSlot = {};
    }
}

void ProcessMonitorModel::SetViewportWindow(uint32_t visibleStart, uint32_t visibleCapacity, std::span<const uint32_t> cachedOrder) noexcept
{
    _viewportStart          = visibleStart;
    _viewportCapacity       = visibleCapacity;
    _viewportKeyCount       = 0;
    const uint32_t rowCount = cachedOrder.empty() ? _displayCount : static_cast<uint32_t>(cachedOrder.size());
    if (rowCount == 0 || _viewportCapacity == 0)
    {
        return;
    }
    const uint32_t start = std::min(_viewportStart, rowCount);
    const uint32_t limit = (_viewportCapacity == UINT32_MAX) ? (rowCount - start) : std::min(rowCount - start, std::min(_viewportCapacity, kMaxViewportKeys));
    for (uint32_t i = 0; i < limit; ++i)
    {
        const uint32_t ordinal       = start + i;
        const ProcessDisplayRow& row = _displayRows[cachedOrder.empty() ? ordinal : cachedOrder[ordinal]];
        if (! row.isExiting && _viewportKeyCount < kMaxViewportKeys)
        {
            _viewportKeys[_viewportKeyCount++] = row.key;
        }
    }
}

bool ProcessMonitorModel::IsInLastViewport(uint64_t key) const noexcept
{
    if (_viewportCapacity == UINT32_MAX)
    {
        return true;
    }
    for (uint32_t i = 0; i < _viewportKeyCount; ++i)
    {
        if (_viewportKeys[i] == key)
        {
            return true;
        }
    }
    return false;
}

bool ProcessMonitorModel::ContainsLiveKey(uint64_t key) const noexcept
{
    for (uint32_t i = 0; i < _liveKeyCount; ++i)
    {
        if (_liveKeys[i] == key)
        {
            return true;
        }
    }
    return false;
}

bool ProcessMonitorModel::ContainsPrevLiveKey(uint64_t key) const noexcept
{
    for (uint32_t i = 0; i < _prevLiveKeyCount; ++i)
    {
        if (_prevLiveKeys[i] == key)
        {
            return true;
        }
    }
    return false;
}

void ProcessMonitorModel::RecordAppear(uint64_t key, uint64_t nowMs) noexcept
{
    uint32_t oldestIdx = 0;
    uint64_t oldestMs  = UINT64_MAX;
    for (uint32_t i = 0; i < kMaxLifecycle; ++i)
    {
        if (_appear[i].active && _appear[i].key == key)
        {
            return;
        }
        if (! _appear[i].active)
        {
            _appear[i] = AppearEntry{key, nowMs, true};
            return;
        }
        if (_appear[i].startMs < oldestMs)
        {
            oldestMs  = _appear[i].startMs;
            oldestIdx = i;
        }
    }
    _appear[oldestIdx] = AppearEntry{key, nowMs, true};
}

float ProcessMonitorModel::QueryAppearAlpha(uint64_t key, uint64_t nowMs) const noexcept
{
    for (const auto& entry : _appear)
    {
        if (entry.active && entry.key == key)
        {
            return FadeAlpha(entry.startMs, nowMs, _options.highlightDurationMs);
        }
    }
    return 0.0f;
}

void ProcessMonitorModel::UpdateChildTrend(uint64_t groupKey, uint32_t childCount, uint64_t nowMs, int32_t& trendOut, float& alphaOut) noexcept
{
    trendOut = 0;
    alphaOut = 0.0f;
    if (_options.groupingMode == ProcessGroupingMode::Flat)
    {
        return;
    }
    for (auto& entry : _childHistory)
    {
        if (entry.groupKey == groupKey)
        {
            entry.seenThisTick = true;
            if (childCount > entry.count)
            {
                entry.trend    = 1;
                entry.startMs  = nowMs;
                entry.hasTrend = true;
            }
            else if (childCount < entry.count)
            {
                entry.trend    = -1;
                entry.startMs  = nowMs;
                entry.hasTrend = true;
            }
            entry.count = childCount;
            if (entry.hasTrend)
            {
                const float alpha = FadeAlpha(entry.startMs, nowMs, _options.highlightDurationMs);
                if (alpha > 0.0f)
                {
                    trendOut = entry.trend;
                    alphaOut = alpha;
                }
                else
                {
                    entry.hasTrend = false;
                }
            }
            return;
        }
    }
    uint32_t emptySlot = kMaxChildHistory;
    for (uint32_t i = 0; i < kMaxChildHistory; ++i)
    {
        if (_childHistory[i].groupKey == 0)
        {
            emptySlot = i;
            break;
        }
    }
    if (emptySlot == kMaxChildHistory)
    {
        for (uint32_t i = 0; i < kMaxChildHistory; ++i)
        {
            if (! _childHistory[i].seenThisTick)
            {
                emptySlot = i;
                break;
            }
        }
    }
    if (emptySlot < kMaxChildHistory)
    {
        _childHistory[emptySlot] = ChildTrendEntry{groupKey, childCount, 0, nowMs, false, true};
    }
}

void ProcessMonitorModel::RemoveExiting(uint64_t key) noexcept
{
    for (auto& slot : _exiting)
    {
        if (slot.active && slot.row.key == key)
        {
            slot.active = false;
        }
    }
}

void ProcessMonitorModel::AddExiting(const VisibleSnapshotRow& previous, uint64_t nowMs) noexcept
{
    RemoveExiting(previous.identityKey);
    uint32_t emptySlot = kMaxExitingRows;
    uint32_t oldestIdx = 0;
    uint64_t oldestMs  = UINT64_MAX;
    for (uint32_t i = 0; i < kMaxExitingRows; ++i)
    {
        if (! _exiting[i].active)
        {
            emptySlot = i;
            break;
        }
        if (_exiting[i].startMs < oldestMs)
        {
            oldestMs  = _exiting[i].startMs;
            oldestIdx = i;
        }
    }
    const uint32_t slotIndex   = emptySlot < kMaxExitingRows ? emptySlot : oldestIdx;
    ExitingEntry& entry        = _exiting[slotIndex];
    entry.active               = true;
    entry.startMs              = nowMs;
    entry.row                  = ProcessDisplayRow{};
    entry.row.key              = previous.identityKey;
    entry.row.groupKey         = previous.groupKey;
    entry.row.processId        = previous.processId;
    entry.row.workingSetBytes  = previous.workingSetBytes;
    entry.row.cpuPercent       = previous.cpuPercent;
    entry.row.appearAlpha      = 0.0f;
    entry.row.exitAlpha        = 1.0f;
    entry.row.childCount       = previous.childCount;
    entry.row.isExiting        = true;
    entry.row.isGroupAggregate = previous.isGroupAggregate;
    entry.row.cpuAvailable     = previous.cpuAvailable;
    entry.row.memoryAvailable  = previous.memoryAvailable;
    entry.row.nameCharacters   = previous.nameCharacters;
    entry.row.name             = previous.name;
}

bool ProcessMonitorModel::IsExpanded(uint64_t groupKey) const noexcept
{
    for (uint32_t i = 0; i < _expandedCount; ++i)
    {
        if (_expanded[i] == groupKey)
        {
            return true;
        }
    }
    return false;
}

bool ProcessMonitorModel::ToggleExpand(uint64_t groupKey) noexcept
{
    if (groupKey == 0)
    {
        return false;
    }
    for (uint32_t i = 0; i < _expandedCount; ++i)
    {
        if (_expanded[i] == groupKey)
        {
            _expanded[i] = _expanded[_expandedCount - 1];
            --_expandedCount;
            if (_bucketCount > 0)
            {
                RebuildDisplayRows(0);
            }
            return true;
        }
    }
    if (_expandedCount < kMaxExpanded)
    {
        _expanded[_expandedCount++] = groupKey;
    }
    else
    {
        _expanded[0] = groupKey;
    }
    if (_bucketCount > 0)
    {
        RebuildDisplayRows(0);
    }
    return true;
}

void ProcessMonitorModel::Resort(uint64_t nowMs) noexcept
{
    if (_bucketCount > 0)
    {
        RebuildDisplayRows(nowMs);
        return;
    }
    if (_displayCount <= 1)
    {
        return;
    }
    // Cached display rows before first live snapshot: sort groups while keeping expanded child rows attached under their parent.
    struct CachedOrderKey final
    {
        double rootCpu    = 0.0;
        uint64_t rootMem  = 0;
        uint64_t rootPid  = 0;
        uint64_t groupKey = 0;
        uint32_t rowIdx   = 0;
    };
    constexpr uint32_t kMaxCachedSortRows = 128;
    std::array<CachedOrderKey, kMaxCachedSortRows> keys{};
    const uint32_t count = std::min(_displayCount, kMaxCachedSortRows);
    std::array<ProcessDisplayRow, kMaxCachedSortRows> sortedCopy{};
    for (uint32_t i = 0; i < count; ++i)
    {
        const ProcessDisplayRow& r = _displayRows[i];
        double rCpu                = r.cpuPercent;
        uint64_t rMem              = r.workingSetBytes;
        uint64_t rPid              = r.processId;
        if (r.indentLevel > 0)
        {
            for (uint32_t p = i; p > 0; --p)
            {
                if (_displayRows[p - 1].indentLevel == 0 && _displayRows[p - 1].groupKey == r.groupKey)
                {
                    rCpu = _displayRows[p - 1].cpuPercent;
                    rMem = _displayRows[p - 1].workingSetBytes;
                    rPid = _displayRows[p - 1].processId;
                    break;
                }
            }
        }
        keys[i]       = CachedOrderKey{rCpu, rMem, rPid, r.groupKey, i};
        sortedCopy[i] = r;
    }
    std::sort(keys.begin(),
              keys.begin() + count,
              [&](const CachedOrderKey& ka, const CachedOrderKey& kb) noexcept
    {
        if (ka.groupKey != kb.groupKey)
        {
            if (ka.rootCpu == kb.rootCpu && ka.rootMem == kb.rootMem && ka.rootPid == kb.rootPid)
                return ka.groupKey < kb.groupKey;
            return MetricBefore(_options.sortBy, ka.rootCpu, ka.rootMem, ka.rootPid, kb.rootCpu, kb.rootMem, kb.rootPid);
        }
        const ProcessDisplayRow& a = sortedCopy[ka.rowIdx];
        const ProcessDisplayRow& b = sortedCopy[kb.rowIdx];
        if (a.indentLevel != b.indentLevel)
        {
            return a.indentLevel < b.indentLevel;
        }
        return MetricBefore(_options.sortBy, a.cpuPercent, a.workingSetBytes, a.processId, b.cpuPercent, b.workingSetBytes, b.processId);
    });
    for (uint32_t i = 0; i < count; ++i)
    {
        _displayRows[i] = sortedCopy[keys[i].rowIdx];
    }
}

void ProcessMonitorModel::ExportCacheData(ProcessDisplayRow* rowsOut,
                                          uint32_t maxRows,
                                          uint32_t& rowCountOut,
                                          uint64_t* baselineKeysOut,
                                          uint32_t maxBaselineKeys,
                                          uint32_t& baselineKeyCountOut,
                                          uint64_t* expandedOut,
                                          uint32_t maxExpanded,
                                          uint32_t& expandedCountOut) const noexcept
{
    rowCountOut         = 0;
    baselineKeyCountOut = 0;
    expandedCountOut    = 0;
    if (rowsOut && maxRows > 0)
    {
        for (uint32_t i = 0; i < _displayCount && rowCountOut < maxRows; ++i)
        {
            if (_displayRows[i].isExiting)
            {
                continue;
            }
            ProcessDisplayRow copy = _displayRows[i];
            copy.appearAlpha       = 0.0f;
            copy.exitAlpha         = 0.0f;
            copy.childTrendAlpha   = 0.0f;
            copy.childTrend        = 0;
            rowsOut[rowCountOut++] = copy;
        }
    }
    if (baselineKeysOut && maxBaselineKeys > 0)
    {
        const uint32_t copyKeys = std::min(_prevLiveKeyCount, maxBaselineKeys);
        for (uint32_t i = 0; i < copyKeys; ++i)
        {
            baselineKeysOut[i] = _prevLiveKeys[i];
        }
        baselineKeyCountOut = copyKeys;
    }
    if (expandedOut && maxExpanded > 0)
    {
        const uint32_t copyExp = std::min(_expandedCount, maxExpanded);
        for (uint32_t i = 0; i < copyExp; ++i)
        {
            expandedOut[i] = _expanded[i];
        }
        expandedCountOut = copyExp;
    }
}

void ProcessMonitorModel::RestoreCacheData(const ProcessDisplayRow* rowsIn,
                                           uint32_t rowCountIn,
                                           const uint64_t* baselineKeysIn,
                                           uint32_t baselineKeyCountIn,
                                           const uint64_t* expandedIn,
                                           uint32_t expandedCountIn,
                                           uint32_t activeProcessCount,
                                           uint32_t groupCount) noexcept
{
    ResetBaseline();
    _bucketCount        = 0;
    _rawCount           = 0;
    _activeProcessCount = activeProcessCount;
    _groupCount         = groupCount;

    const uint32_t copyRows = (rowsIn && rowCountIn > 0) ? std::min(rowCountIn, kMaxDisplayRows) : 0U;
    for (uint32_t i = 0; i < copyRows; ++i)
    {
        _displayRows[i]             = rowsIn[i];
        _displayRows[i].appearAlpha = 0.0f;
        _displayRows[i].exitAlpha   = 0.0f;
        _displayRows[i].isExiting   = false;
    }
    _displayCount  = copyRows;
    _cachedDisplay = copyRows != 0;

    const uint32_t copyKeys = (baselineKeysIn && baselineKeyCountIn > 0) ? std::min(baselineKeyCountIn, kMaxRawProcesses) : 0U;
    for (uint32_t i = 0; i < copyKeys; ++i)
    {
        _prevLiveKeys[i] = baselineKeysIn[i];
    }
    _prevLiveKeyCount = copyKeys;

    const uint32_t copyExp = (expandedIn && expandedCountIn > 0) ? std::min(expandedCountIn, kMaxExpanded) : 0U;
    for (uint32_t i = 0; i < copyExp; ++i)
    {
        _expanded[i] = expandedIn[i];
    }
    _expandedCount = copyExp;

    _prevVisibleCount = 0;
    for (uint32_t i = 0; i < copyRows && _prevVisibleCount < kMaxRawProcesses; ++i)
    {
        const ProcessDisplayRow& r = _displayRows[i];
        if (r.indentLevel != 0)
        {
            continue;
        }
        VisibleSnapshotRow& snap = _prevVisible[_prevVisibleCount++];
        snap.identityKey         = r.key;
        snap.groupKey            = r.groupKey;
        snap.processId           = r.processId;
        snap.workingSetBytes     = r.workingSetBytes;
        snap.cpuPercent          = r.cpuPercent;
        snap.childCount          = r.childCount;
        snap.cpuAvailable        = r.cpuAvailable;
        snap.memoryAvailable     = r.memoryAvailable;
        snap.isGroupAggregate    = r.isGroupAggregate;
        snap.nameCharacters      = r.nameCharacters;
        snap.name                = r.name;
    }
    _hasBaseline = (_prevLiveKeyCount > 0 || copyRows > 0);
    SetViewportWindow(_viewportStart, _viewportCapacity);
}

void ProcessMonitorModel::IngestSnapshot(const ProcessSampleInput* inputs, uint32_t inputCount, uint64_t nowMs) noexcept
{
    _cachedDisplay              = false;
    _rawCount                   = 0;
    _liveKeyCount               = 0;
    const uint32_t clampedCount = std::min(inputCount, kMaxRawProcesses);
    for (uint32_t i = 0; i < clampedCount; ++i)
    {
        const ProcessSampleInput& src = inputs[i];
        RawNode& dst                  = _raw[_rawCount];
        dst                           = RawNode{};
        dst.processId                 = src.processId;
        dst.parentProcessId           = src.parentProcessId;
        dst.workingSetBytes           = src.workingSetBytes;
        dst.createTime100ns           = src.createTime100ns;
        dst.cpuPercent                = (src.cpuAvailable && std::isfinite(src.cpuPercent)) ? std::max(0.0, src.cpuPercent) : 0.0;
        dst.cpuAvailable              = src.cpuAvailable;
        dst.memoryAvailable           = src.memoryAvailable;
        CopyTruncatedName(dst.name, dst.nameCharacters, src.name, src.nameCharacters);
        dst.nameHash    = HashNameLower(dst.name.data(), dst.nameCharacters);
        dst.identityKey = MixIdentityKey(dst.processId, dst.nameHash, dst.parentProcessId, dst.createTime100ns);
        const std::wstring_view nameView(dst.name.data(), dst.nameCharacters);
        dst.isIdleProcess          = (dst.processId == 0) || EqualsIgnoreCase(nameView, L"System Idle Process");
        dst.isBarrier              = dst.isIdleProcess || ProcessMonitorIsBarrierName(nameView);
        _liveKeys[_liveKeyCount++] = dst.identityKey;
        ++_rawCount;
    }

    // Track previous in-viewport rows that actually disappeared from the OS process list.
    if (_hasBaseline)
    {
        for (uint32_t i = 0; i < _prevVisibleCount; ++i)
        {
            const VisibleSnapshotRow& prev = _prevVisible[i];
            if (! prev.isGroupAggregate && ! ContainsLiveKey(prev.identityKey) && IsInLastViewport(prev.identityKey))
            {
                AddExiting(prev, nowMs);
            }
        }
    }

    // Index by PID once so a full SystemData batch need not scan every row for each parent.
    const bool treeMode = _options.groupingMode == ProcessGroupingMode::AppTree || _options.groupingMode == ProcessGroupingMode::StrictTree;
    std::array<uint32_t, kMaxRawProcesses> pidIndex;
    const auto pidEnd = pidIndex.begin() + _rawCount;
    if (treeMode)
    {
        for (uint32_t i = 0; i < _rawCount; ++i)
            pidIndex[i] = i;
        std::sort(pidIndex.begin(), pidEnd, [&](uint32_t a, uint32_t b) noexcept {
            return _raw[a].processId != _raw[b].processId ? _raw[a].processId < _raw[b].processId : a < b;
        });
    }
    for (uint32_t i = 0; i < _rawCount; ++i)
    {
        RawNode& node    = _raw[i];
        node.parentIndex = -1;
        node.rootIndex   = i;
        if (! treeMode)
        {
            continue;
        }
        if (node.parentProcessId == 0 || node.parentProcessId == node.processId || node.isIdleProcess)
        {
            continue;
        }
        auto match = std::lower_bound(
            pidIndex.begin(), pidEnd, node.parentProcessId, [&](uint32_t index, uint64_t pid) noexcept { return _raw[index].processId < pid; });
        for (; match != pidEnd && _raw[*match].processId == node.parentProcessId; ++match)
        {
            const RawNode& parent = _raw[*match];
            if (_options.groupingMode == ProcessGroupingMode::AppTree && parent.isBarrier)
                continue;
            if (node.createTime100ns != 0 && parent.createTime100ns > node.createTime100ns)
                continue;
            node.parentIndex = static_cast<int32_t>(*match);
            break;
        }
    }

    // Resolve each parent chain once. A recycled PID can form a cycle in process.activity.
    // Make the lowest PID in the cycle the root independently of delivery order.
    std::array<uint32_t, kMaxRawProcesses> visited{};
    std::array<uint32_t, kMaxRawProcesses> path;
    for (uint32_t i = 0; i < _rawCount; ++i)
    {
        if (visited[i] != 0)
            continue;
        const uint32_t walk = i + 1U;
        uint32_t cursor     = i;
        uint32_t length     = 0;
        while (visited[cursor] == 0)
        {
            visited[cursor]      = walk;
            path[length++]       = cursor;
            const int32_t parent = _raw[cursor].parentIndex;
            if (parent < 0)
                break;
            cursor = static_cast<uint32_t>(parent);
        }
        uint32_t root = _raw[cursor].rootIndex;
        if (visited[cursor] == walk && _raw[cursor].parentIndex >= 0)
        {
            uint32_t member = static_cast<uint32_t>(_raw[cursor].parentIndex);
            while (member != cursor)
            {
                if (_raw[member].processId < _raw[root].processId ||
                    (_raw[member].processId == _raw[root].processId && _raw[member].identityKey < _raw[root].identityKey))
                    root = member;
                member = static_cast<uint32_t>(_raw[member].parentIndex);
            }
            _raw[root].parentIndex = -1;
        }
        for (uint32_t j = 0; j < length; ++j)
            _raw[path[j]].rootIndex = root;
    }

    // Mark child history entries unseen before scanning current groups.
    for (auto& entry : _childHistory)
    {
        entry.seenThisTick = false;
    }

    _bucketCount        = 0;
    _activeProcessCount = 0;
    if (_options.groupingMode == ProcessGroupingMode::ByName)
    {
        for (uint32_t i = 0; i < _rawCount; ++i)
        {
            const RawNode& node = _raw[i];
            if (_options.hideIdle && node.isIdleProcess)
            {
                continue;
            }
            ++_activeProcessCount;
            const uint64_t groupKey = (node.nameHash | kByNameKeyFlag);
            uint32_t bucketIdx      = _bucketCount;
            for (uint32_t b = 0; b < _bucketCount; ++b)
            {
                if (_buckets[b].groupKey == groupKey)
                {
                    bucketIdx = b;
                    break;
                }
            }
            if (bucketIdx == _bucketCount)
            {
                GroupBucket& bucket      = _buckets[_bucketCount++];
                bucket                   = GroupBucket{};
                bucket.groupKey          = groupKey;
                bucket.primaryProcessId  = node.processId;
                bucket.leadRawIndex      = i;
                bucket.name              = node.name;
                bucket.nameCharacters    = node.nameCharacters;
                bucket.isByNameAggregate = true;
                RemoveExiting(groupKey);
            }
            GroupBucket& bucket = _buckets[bucketIdx];
            bucket.workingSetBytes += node.workingSetBytes;
            bucket.cpuPercent += node.cpuPercent;
            bucket.cpuAvailable    = bucket.cpuAvailable || node.cpuAvailable;
            bucket.memoryAvailable = bucket.memoryAvailable || node.memoryAvailable;
            ++bucket.childCount;
            if (_hasBaseline && ! ContainsPrevLiveKey(node.identityKey))
                RecordAppear(node.identityKey, nowMs);
            if (node.cpuPercent > _raw[bucket.leadRawIndex].cpuPercent)
            {
                bucket.primaryProcessId = node.processId;
                bucket.leadRawIndex     = i;
            }
        }
        for (uint32_t b = 0; b < _bucketCount; ++b)
        {
            GroupBucket& bucket = _buckets[b];
            if (bucket.childCount <= 1)
            {
                bucket.childCount        = 0;
                bucket.isByNameAggregate = false;
                bucket.groupKey          = _raw[bucket.leadRawIndex].identityKey;
            }
            if (_hasBaseline && _raw[bucket.leadRawIndex].identityKey != 0 && ! ContainsPrevLiveKey(_raw[bucket.leadRawIndex].identityKey))
            {
                RecordAppear(bucket.groupKey, nowMs);
            }
            RemoveExiting(bucket.groupKey);
        }
    }
    else
    {
        for (uint32_t i = 0; i < _rawCount; ++i)
        {
            const RawNode& node = _raw[i];
            if (_options.hideIdle && node.isIdleProcess)
            {
                continue;
            }
            ++_activeProcessCount;
            const uint32_t rIdx     = node.rootIndex;
            const RawNode& root     = _raw[rIdx];
            const uint64_t groupKey = root.identityKey;
            uint32_t bucketIdx      = _bucketCount;
            for (uint32_t b = 0; b < _bucketCount; ++b)
            {
                if (_buckets[b].groupKey == groupKey)
                {
                    bucketIdx = b;
                    break;
                }
            }
            if (bucketIdx == _bucketCount)
            {
                GroupBucket& bucket     = _buckets[_bucketCount++];
                bucket                  = GroupBucket{};
                bucket.groupKey         = groupKey;
                bucket.primaryProcessId = root.processId;
                bucket.leadRawIndex     = rIdx;
                bucket.name             = root.name;
                bucket.nameCharacters   = root.nameCharacters;
                RemoveExiting(groupKey);
            }
            GroupBucket& bucket = _buckets[bucketIdx];
            bucket.workingSetBytes += node.workingSetBytes;
            bucket.cpuPercent += node.cpuPercent;
            bucket.cpuAvailable    = bucket.cpuAvailable || node.cpuAvailable;
            bucket.memoryAvailable = bucket.memoryAvailable || node.memoryAvailable;
            if (i != rIdx)
            {
                ++bucket.childCount;
            }
            if (_hasBaseline && ! ContainsPrevLiveKey(node.identityKey))
            {
                RecordAppear(node.identityKey, nowMs);
                if (i != rIdx)
                {
                    RecordAppear(groupKey, nowMs);
                }
            }
        }
    }

    // Update lifecycle trends & appear alphas.
    for (uint32_t b = 0; b < _bucketCount; ++b)
    {
        GroupBucket& bucket = _buckets[b];
        bucket.expanded     = IsExpanded(bucket.groupKey);
        bucket.appearAlpha  = _hasBaseline ? QueryAppearAlpha(bucket.groupKey, nowMs) : 0.0f;
        UpdateChildTrend(bucket.groupKey, bucket.childCount, nowMs, bucket.childTrend, bucket.childTrendAlpha);
        if (! _hasBaseline)
        {
            bucket.childTrend      = 0;
            bucket.childTrendAlpha = 0.0f;
        }
    }

    // Check any previously visible ByName aggregate that disappeared completely while in the viewport.
    if (_hasBaseline && _options.groupingMode == ProcessGroupingMode::ByName)
    {
        for (uint32_t i = 0; i < _prevVisibleCount; ++i)
        {
            const VisibleSnapshotRow& prev = _prevVisible[i];
            if (! prev.isGroupAggregate || ! IsInLastViewport(prev.identityKey))
            {
                continue;
            }
            bool stillPresent = false;
            for (uint32_t b = 0; b < _bucketCount; ++b)
            {
                if ((_raw[_buckets[b].leadRawIndex].nameHash | kByNameKeyFlag) == prev.identityKey)
                {
                    stillPresent = true;
                    break;
                }
            }
            if (! stillPresent)
            {
                AddExiting(prev, nowMs);
            }
        }
    }

    // Snapshot visible roots for next delta & update prevLiveKeys.
    _currentVisibleCount = 0;
    for (uint32_t b = 0; b < _bucketCount && _currentVisibleCount < kMaxRawProcesses; ++b)
    {
        const GroupBucket& bucket = _buckets[b];
        VisibleSnapshotRow& snap  = _currentVisible[_currentVisibleCount++];
        snap.identityKey          = bucket.groupKey;
        snap.groupKey             = bucket.groupKey;
        snap.processId            = bucket.primaryProcessId;
        snap.workingSetBytes      = bucket.workingSetBytes;
        snap.cpuPercent           = static_cast<float>(bucket.cpuPercent);
        snap.childCount           = bucket.childCount;
        snap.cpuAvailable         = bucket.cpuAvailable;
        snap.memoryAvailable      = bucket.memoryAvailable;
        snap.isGroupAggregate     = bucket.isByNameAggregate;
        snap.nameCharacters       = bucket.nameCharacters;
        snap.name                 = bucket.name;
    }
    _prevVisibleCount = _currentVisibleCount;
    for (uint32_t i = 0; i < _currentVisibleCount; ++i)
    {
        _prevVisible[i] = _currentVisible[i];
    }
    _prevLiveKeyCount = _liveKeyCount;
    for (uint32_t i = 0; i < _liveKeyCount; ++i)
    {
        _prevLiveKeys[i] = _liveKeys[i];
    }
    _hasBaseline = true;
    _groupCount  = _bucketCount;
    RebuildDisplayRows(nowMs);
}

bool ProcessMonitorModel::Tick(uint64_t nowMs) noexcept
{
    if (! _hasActiveAnimations)
    {
        return false;
    }
    RebuildDisplayRows(nowMs);
    return _hasActiveAnimations;
}

void ProcessMonitorModel::RebuildDisplayRows(uint64_t nowMs) noexcept
{
    bool anyActive = false;

    for (uint32_t b = 0; b < _bucketCount; ++b)
    {
        _bucketOrder[b] = b;
        if (nowMs > 0)
        {
            _buckets[b].appearAlpha = QueryAppearAlpha(_buckets[b].groupKey, nowMs);
            for (auto& entry : _childHistory)
            {
                if (entry.groupKey == _buckets[b].groupKey && entry.hasTrend)
                {
                    _buckets[b].childTrendAlpha = FadeAlpha(entry.startMs, nowMs, _options.highlightDurationMs);
                    if (_buckets[b].childTrendAlpha <= 0.0f)
                    {
                        entry.hasTrend         = false;
                        _buckets[b].childTrend = 0;
                    }
                    break;
                }
            }
        }
        _buckets[b].expanded = IsExpanded(_buckets[b].groupKey);
        if (_buckets[b].appearAlpha > 0.0f || _buckets[b].childTrendAlpha > 0.0f)
        {
            anyActive = true;
        }
    }

    if (nowMs > 0)
    {
        for (auto& entry : _appear)
        {
            if (entry.active && FadeAlpha(entry.startMs, nowMs, _options.highlightDurationMs) <= 0.0f)
            {
                entry.active = false;
            }
        }
    }

    std::sort(_bucketOrder.begin(),
              _bucketOrder.begin() + _bucketCount,
              [&](uint32_t aIdx, uint32_t bIdx) noexcept
    {
        const GroupBucket& a = _buckets[aIdx];
        const GroupBucket& b = _buckets[bIdx];
        return MetricBefore(_options.sortBy, a.cpuPercent, a.workingSetBytes, a.primaryProcessId, b.cpuPercent, b.workingSetBytes, b.primaryProcessId);
    });

    // Update exiting entries & purge expired ones.
    std::array<uint32_t, kMaxExitingRows> exitOrder{};
    uint32_t exitCount = 0;
    for (uint32_t i = 0; i < kMaxExitingRows; ++i)
    {
        ExitingEntry& exitSlot = _exiting[i];
        if (! exitSlot.active)
        {
            continue;
        }
        if (nowMs > 0)
        {
            exitSlot.row.exitAlpha = FadeAlpha(exitSlot.startMs, nowMs, _options.highlightDurationMs);
        }
        if (exitSlot.row.exitAlpha <= 0.0f)
        {
            exitSlot.active = false;
        }
        else
        {
            exitOrder[exitCount++] = i;
        }
    }

    std::sort(exitOrder.begin(),
              exitOrder.begin() + exitCount,
              [&](uint32_t aIdx, uint32_t bIdx) noexcept
    {
        const ProcessDisplayRow& a = _exiting[aIdx].row;
        const ProcessDisplayRow& b = _exiting[bIdx].row;
        return MetricBefore(_options.sortBy, a.cpuPercent, a.workingSetBytes, a.processId, b.cpuPercent, b.workingSetBytes, b.processId);
    });

    _displayCount = 0;
    auto pushRow  = [&](const ProcessDisplayRow& row) noexcept
    {
        if (_displayCount < kMaxDisplayRows)
        {
            _displayRows[_displayCount++] = row;
        }
    };

    auto pushLiveBucketAndChildren = [&](const GroupBucket& bucket) noexcept
    {
        ProcessDisplayRow row{};
        row.key              = bucket.groupKey;
        row.groupKey         = bucket.groupKey;
        row.processId        = bucket.primaryProcessId;
        row.workingSetBytes  = bucket.workingSetBytes;
        row.cpuPercent       = static_cast<float>(bucket.cpuPercent);
        row.appearAlpha      = bucket.appearAlpha;
        row.exitAlpha        = 0.0f;
        row.childTrendAlpha  = bucket.childTrendAlpha;
        row.childTrend       = bucket.childTrend;
        row.childCount       = bucket.childCount;
        row.indentLevel      = 0;
        row.expanded         = bucket.expanded;
        row.expandable       = (bucket.childCount > 0) && (_options.groupingMode != ProcessGroupingMode::Flat);
        row.isExiting        = false;
        row.isGroupAggregate = bucket.isByNameAggregate;
        row.cpuAvailable     = bucket.cpuAvailable;
        row.memoryAvailable  = bucket.memoryAvailable;
        row.nameCharacters   = bucket.nameCharacters;
        row.name             = bucket.name;
        pushRow(row);

        if (row.expanded && row.expandable)
        {
            uint32_t childLen = 0;
            for (uint32_t r = 0; r < _rawCount && childLen < kMaxRawProcesses; ++r)
            {
                const RawNode& node = _raw[r];
                if (_options.hideIdle && node.isIdleProcess)
                {
                    continue;
                }
                bool matches = false;
                if (_options.groupingMode == ProcessGroupingMode::ByName)
                {
                    matches = (node.nameHash | kByNameKeyFlag) == bucket.groupKey;
                }
                else
                {
                    matches = (r != bucket.leadRawIndex) && (_raw[node.rootIndex].identityKey == bucket.groupKey);
                }
                if (matches)
                {
                    _childScratch[childLen++] = r;
                }
            }
            std::sort(_childScratch.begin(),
                      _childScratch.begin() + childLen,
                      [&](uint32_t lhs, uint32_t rhs) noexcept
            {
                const RawNode& a = _raw[lhs];
                const RawNode& b = _raw[rhs];
                return MetricBefore(_options.sortBy, a.cpuPercent, a.workingSetBytes, a.processId, b.cpuPercent, b.workingSetBytes, b.processId);
            });
            for (uint32_t c = 0; c < childLen && _displayCount < kMaxDisplayRows; ++c)
            {
                const RawNode& childNode = _raw[_childScratch[c]];
                ProcessDisplayRow childRow{};
                childRow.key             = childNode.identityKey;
                childRow.groupKey        = bucket.groupKey;
                childRow.processId       = childNode.processId;
                childRow.workingSetBytes = childNode.workingSetBytes;
                childRow.cpuPercent      = static_cast<float>(childNode.cpuPercent);
                childRow.appearAlpha     = nowMs > 0 ? QueryAppearAlpha(childNode.identityKey, nowMs) : 0.0f;
                childRow.indentLevel     = 1;
                childRow.cpuAvailable    = childNode.cpuAvailable;
                childRow.memoryAvailable = childNode.memoryAvailable;
                childRow.nameCharacters  = childNode.nameCharacters;
                childRow.name            = childNode.name;
                pushRow(childRow);
            }
        }
    };

    // Merge live groups and exiting rows in exact active sort order so low-metric exits never jump to row #1.
    uint32_t ordCursor  = 0;
    uint32_t exitCursor = 0;
    while ((ordCursor < _bucketCount || exitCursor < exitCount) && _displayCount < kMaxDisplayRows)
    {
        bool takeExit = false;
        if (exitCursor < exitCount && ordCursor < _bucketCount)
        {
            const ProcessDisplayRow& ex = _exiting[exitOrder[exitCursor]].row;
            const GroupBucket& bkt      = _buckets[_bucketOrder[ordCursor]];
            takeExit =
                MetricBefore(_options.sortBy, ex.cpuPercent, ex.workingSetBytes, ex.processId, bkt.cpuPercent, bkt.workingSetBytes, bkt.primaryProcessId);
        }
        else if (exitCursor < exitCount)
        {
            takeExit = true;
        }

        if (takeExit)
        {
            pushRow(_exiting[exitOrder[exitCursor++]].row);
        }
        else
        {
            pushLiveBucketAndChildren(_buckets[_bucketOrder[ordCursor++]]);
        }
    }

    // Clamp animations strictly to the active viewport under the current sort order and cache viewport keys.
    const uint32_t viewStart = (_viewportCapacity == UINT32_MAX) ? 0U : std::min(_viewportStart, _displayCount);
    const uint32_t viewEnd =
        (_viewportCapacity == UINT32_MAX) ? _displayCount : std::min(_displayCount, viewStart + std::min(_viewportCapacity, kMaxViewportKeys));
    anyActive         = false;
    _viewportKeyCount = 0;
    for (uint32_t idx = 0; idx < _displayCount; ++idx)
    {
        ProcessDisplayRow& row = _displayRows[idx];
        const bool inView      = (idx >= viewStart && idx < viewEnd);
        if (! inView)
        {
            row.appearAlpha     = 0.0f;
            row.childTrendAlpha = 0.0f;
            if (row.isExiting)
            {
                RemoveExiting(row.key);
                row.exitAlpha = 0.0f;
            }
        }
        else
        {
            if (! row.isExiting && _viewportKeyCount < kMaxViewportKeys)
            {
                _viewportKeys[_viewportKeyCount++] = row.key;
            }
            if (row.appearAlpha > 0.0f || row.exitAlpha > 0.0f || row.childTrendAlpha > 0.0f)
            {
                anyActive = true;
            }
        }
    }

    // Expire appear timers for live keys that landed outside the viewport so they do not pop green later.
    if (_viewportCapacity != UINT32_MAX)
    {
        for (auto& entry : _appear)
        {
            if (! entry.active)
            {
                continue;
            }
            bool seenInView = false;
            for (uint32_t k = 0; k < _viewportKeyCount; ++k)
            {
                if (_viewportKeys[k] == entry.key)
                {
                    seenInView = true;
                    break;
                }
            }
            if (! seenInView && ContainsLiveKey(entry.key))
            {
                entry.active = false;
            }
        }
    }

    _hasActiveAnimations = anyActive;
}
