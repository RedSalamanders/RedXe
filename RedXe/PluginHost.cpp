#include "PluginHost.h"
#include "MonitorDiagnostics.h"

#include "Actions/ActionTargets.h"
#if defined(ENABLE_TESTS)
#include "FailureReports.h"
#endif
#include "HostActionCatalog.h"
#include "HostActions.h"
#include "PlugInterfaces/FactoryImpl.h"
#include "Resources.h"
#include "Settings.h"
#include "resource.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <exception>
#include <memory>
#include <new>
#include <objbase.h>
#include <shlobj.h>
#include <strsafe.h>
#include <utility>

namespace
{
constexpr size_t kInitialPathCapacity = 512;
constexpr size_t kMaximumPathCapacity = 32768;

template <typename Function> [[nodiscard]] Function ResolveFunction(HMODULE module, const char* name) noexcept
{
    const FARPROC procedure = GetProcAddress(module, name);
    Function function       = nullptr;
    static_assert(sizeof(function) == sizeof(procedure));
    std::memcpy(&function, &procedure, sizeof(function));
    return function;
}

[[nodiscard]] size_t FindBundledPluginIndex(const char* pluginId) noexcept
{
    if (! RedXeIsValidMachineId(pluginId))
    {
        return kRedXeBundledPlugins.size();
    }
    for (size_t index = 0; index < kRedXeBundledPlugins.size(); ++index)
    {
        const RedXeBundledPluginSpec& candidate = kRedXeBundledPlugins[index];
        if (RedXeAsciiEqualsIgnoreCase(candidate.pluginId, pluginId))
        {
            return index;
        }
    }
    return kRedXeBundledPlugins.size();
}

[[nodiscard]] HRESULT BuildPluginPath(const wchar_t* moduleName, wchar_t* path, size_t capacity) noexcept
{
    if (! moduleName || moduleName[0] == L'\0' || ! path || capacity == 0 || capacity > static_cast<size_t>(MAXDWORD))
    {
        return E_INVALIDARG;
    }

    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(capacity));
    if (length == 0)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (length >= capacity - 1)
    {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    wchar_t* separator = std::wcsrchr(path, L'\\');
    if (! separator)
    {
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    }
    const size_t prefixLength = static_cast<size_t>(separator - path) + 1;
    HRESULT result            = StringCchCopyW(separator + 1, capacity - prefixLength, L"Plugins\\");
    if (FAILED(result))
    {
        return result;
    }
    return StringCchCatW(separator + 1, capacity - prefixLength, moduleName);
}

[[nodiscard]] const char* LogLevelName(uint32_t level) noexcept
{
    switch (level)
    {
        case RedXeLogLevelError: return "error";
        case RedXeLogLevelWarning: return "warning";
        case RedXeLogLevelInfo: return "info";
        case RedXeLogLevelDebug: return "debug";
        default: return nullptr;
    }
}

[[nodiscard]] bool IsValidLogEventId(const char* eventId) noexcept
{
    if (! eventId || eventId[0] == '\0')
    {
        return false;
    }
    uint32_t length = 0;
    while (eventId[length] != '\0')
    {
        const unsigned char character = static_cast<unsigned char>(eventId[length]);
        if (length >= kRedXeMaximumLogEventBytes)
        {
            return false;
        }
        const bool allowed = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') ||
                             character == '-' || character == '.';
        if (! allowed)
        {
            return false;
        }
        ++length;
    }
    return true;
}

size_t AppendLogText(char* destination, size_t capacity, size_t used, const char* text) noexcept
{
    if (! text)
    {
        return used;
    }
    while (*text != '\0' && used + 1 < capacity)
    {
        destination[used++] = *text++;
    }
    if (used < capacity)
    {
        destination[used] = '\0';
    }
    return used;
}

size_t AppendLogEscaped(char* destination, size_t capacity, size_t used, const char* text, uint32_t maxCharacters) noexcept
{
    uint32_t copied = 0;
    while (text && copied < maxCharacters && *text != '\0')
    {
        const unsigned char character = static_cast<unsigned char>(*text);
        if (character == '"' || character == '\\')
        {
            if (used + 2 >= capacity)
            {
                break;
            }
            destination[used++] = '\\';
            destination[used++] = static_cast<char>(character);
            ++text;
            ++copied;
            continue;
        }
        if (character < 0x20)
        {
            if (used + 6 >= capacity)
            {
                break;
            }
            destination[used++]   = '\\';
            destination[used++]   = 'u';
            destination[used++]   = '0';
            destination[used++]   = '0';
            constexpr char kHex[] = "0123456789abcdef";
            destination[used++]   = kHex[(character >> 4) & 0x0f];
            destination[used++]   = kHex[character & 0x0f];
            ++text;
            ++copied;
            continue;
        }
        // Copy complete UTF-8 code points, including at the input and escaped-output limits. Invalid input is
        // replaced with one ASCII '?' so a diagnostic can never corrupt the JSONL stream.
        uint32_t bytes = character < 0x80                         ? 1U
                         : character >= 0xC2 && character <= 0xDF ? 2U
                         : character >= 0xE0 && character <= 0xEF ? 3U
                         : character >= 0xF0 && character <= 0xF4 ? 4U
                                                                  : 0U;
        if (bytes > maxCharacters - copied)
        {
            break;
        }
        bool valid = bytes != 0;
        for (uint32_t index = 1; valid && index < bytes; ++index)
        {
            const unsigned char next = static_cast<unsigned char>(text[index]);
            valid                    = next >= 0x80 && next <= 0xBF;
            if (index == 1)
            {
                valid = valid && ! (character == 0xE0 && next < 0xA0) && ! (character == 0xED && next >= 0xA0) && ! (character == 0xF0 && next < 0x90) &&
                        ! (character == 0xF4 && next >= 0x90);
            }
        }
        if (! valid)
        {
            if (used + 1 >= capacity)
                break;
            destination[used++] = '?';
            ++text;
            ++copied;
            continue;
        }
        if (used + bytes >= capacity)
        {
            break;
        }
        std::memcpy(destination + used, text, bytes);
        used += bytes;
        copied += bytes;
        text += bytes;
    }
    if (used < capacity)
    {
        destination[used] = '\0';
    }
    return used;
}

[[nodiscard]] uint32_t FormatLogLine(const RedXeLogRecord& record, char* destination, size_t capacity) noexcept
{
    if (! destination || capacity < 512)
    {
        return 0;
    }
    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    char timestamp[32]{};
    if (sprintf_s(timestamp, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond, utc.wMilliseconds) <
        0)
    {
        return 0;
    }
    const char* level = LogLevelName(record.level);
    if (! level)
    {
        return 0;
    }

    size_t used = 0;
    used        = AppendLogText(destination, capacity, used, "{\"ts\":\"");
    used        = AppendLogText(destination, capacity, used, timestamp);
    used        = AppendLogText(destination, capacity, used, "\",\"level\":\"");
    used        = AppendLogText(destination, capacity, used, level);
    used        = AppendLogText(destination, capacity, used, "\"");
    if (record.pluginId && record.pluginId[0] != '\0')
    {
        used = AppendLogText(destination, capacity, used, ",\"plugin\":\"");
        used = AppendLogEscaped(destination, std::min(capacity, used + 129), used, record.pluginId, 128);
        used = AppendLogText(destination, capacity, used, "\"");
    }
    if (record.instanceId && record.instanceId[0] != '\0')
    {
        used = AppendLogText(destination, capacity, used, ",\"instance\":\"");
        used = AppendLogEscaped(destination, std::min(capacity, used + 129), used, record.instanceId, 128);
        used = AppendLogText(destination, capacity, used, "\"");
    }
    used = AppendLogText(destination, capacity, used, ",\"event\":\"");
    used = AppendLogEscaped(destination, capacity, used, record.eventId, kRedXeMaximumLogEventBytes);
    used = AppendLogText(destination, capacity, used, "\",\"message\":\"");
    // Reserve the closing quote, optional HRESULT, closing brace, newline, and terminator before truncating text.
    used = AppendLogEscaped(destination, capacity - 32, used, record.messageUtf8, kRedXeMaximumLogMessageBytes);
    used = AppendLogText(destination, capacity, used, "\"");
    if (record.code != S_OK)
    {
        char code[16]{};
        if (sprintf_s(code, "0x%08X", static_cast<unsigned int>(record.code)) >= 0)
        {
            used = AppendLogText(destination, capacity, used, ",\"hr\":\"");
            used = AppendLogText(destination, capacity, used, code);
            used = AppendLogText(destination, capacity, used, "\"");
        }
    }
    used = AppendLogText(destination, capacity, used, "}\n");
    return used > 1 && used < capacity ? static_cast<uint32_t>(used) : 0;
}

[[nodiscard]] HRESULT EnsureLogDirectory(const wchar_t* directory) noexcept
{
    const int result = SHCreateDirectoryExW(nullptr, directory, nullptr);
    if (result == ERROR_SUCCESS || result == ERROR_ALREADY_EXISTS || result == ERROR_FILE_EXISTS)
    {
        return S_OK;
    }
    return HRESULT_FROM_WIN32(static_cast<DWORD>(result));
}

[[nodiscard]] HRESULT ValidateMetadata(const RedXePluginMetadata* metadata, uint32_t count, const char* expectedPluginId, uint32_t& capabilities) noexcept
{
    capabilities = RedXePluginCapabilityNone;
    if (! metadata || count == 0 || count > 256 || ! RedXeIsValidMachineId(expectedPluginId))
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    bool selected = false;
    for (uint32_t index = 0; index < count; ++index)
    {
        const RedXePluginMetadata& candidate = metadata[index];
        if (candidate.sizeBytes != sizeof(RedXePluginMetadata) || ! RedXeIsValidMachineId(candidate.id) || ! candidate.displayName || ! candidate.description ||
            ! candidate.author || ! candidate.version ||
            (candidate.capabilities &
             ~(RedXePluginCapabilityWidgetProvider | RedXePluginCapabilityDataSource | RedXePluginCapabilityService | RedXePluginCapabilityActions)) != 0)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        for (uint32_t previous = 0; previous < index; ++previous)
        {
            if (RedXeAsciiEqualsIgnoreCase(metadata[previous].id, candidate.id))
            {
                return HRESULT_FROM_WIN32(ERROR_DUP_NAME);
            }
        }
        if (RedXeAsciiEqualsIgnoreCase(candidate.id, expectedPluginId))
        {
            capabilities = candidate.capabilities;
            selected     = true;
        }
    }
    return selected ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

[[nodiscard]] int CompareDueDataSetIds(const char* left, const char* right) noexcept
{
    const bool leftStatus  = left != nullptr && RedXeAsciiEqualsIgnoreCase(left, "source.status");
    const bool rightStatus = right != nullptr && RedXeAsciiEqualsIgnoreCase(right, "source.status");
    if (leftStatus != rightStatus)
    {
        return leftStatus ? 1 : -1;
    }
    if (! left)
    {
        return right ? -1 : 0;
    }
    if (! right)
    {
        return 1;
    }
    while (*left != '\0' && *right != '\0')
    {
        unsigned char leftValue  = static_cast<unsigned char>(*left);
        unsigned char rightValue = static_cast<unsigned char>(*right);
        if (leftValue >= 'A' && leftValue <= 'Z')
        {
            leftValue = static_cast<unsigned char>(leftValue - 'A' + 'a');
        }
        if (rightValue >= 'A' && rightValue <= 'Z')
        {
            rightValue = static_cast<unsigned char>(rightValue - 'A' + 'a');
        }
        if (leftValue != rightValue)
        {
            return leftValue < rightValue ? -1 : 1;
        }
        ++left;
        ++right;
    }
    if (*left == *right)
    {
        return 0;
    }
    return *left == '\0' ? -1 : 1;
}

void SortDueDataSets(std::array<const char*, RedXeDataCollectMaximumDataSets>& ids,
                     std::array<uint32_t, RedXeDataCollectMaximumDataSets>& indices,
                     uint32_t count) noexcept
{
    for (uint32_t index = 1; index < count; ++index)
    {
        const char* id              = ids[index];
        const uint32_t dataSetIndex = indices[index];
        uint32_t insert             = index;
        while (insert > 0 && CompareDueDataSetIds(ids[insert - 1], id) > 0)
        {
            ids[insert]     = ids[insert - 1];
            indices[insert] = indices[insert - 1];
            --insert;
        }
        ids[insert]     = id;
        indices[insert] = dataSetIndex;
    }
}

[[nodiscard]] bool CollectResultMatchesRequest(const RedXeDataCollectRequest& request, const RedXeDataCollectResult* result) noexcept
{
    if (! result || result->sizeBytes != sizeof(RedXeDataCollectResult) || result->snapshotCount != request.dataSetCount || ! result->snapshots)
    {
        return false;
    }
    for (uint32_t index = 0; index < request.dataSetCount; ++index)
    {
        const RedXeDataSnapshot* snapshot = result->snapshots[index];
        if (! snapshot || snapshot->sizeBytes != sizeof(RedXeDataSnapshot) || ! snapshot->dataSetId ||
            ! RedXeAsciiEqualsIgnoreCase(snapshot->dataSetId, request.dataSetIds[index]))
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] DWORD WaitMilliseconds(uint64_t now, uint64_t due) noexcept
{
    if (due <= now)
    {
        return 0;
    }
    return static_cast<DWORD>(std::min<uint64_t>(due - now, MAXDWORD - 1ULL));
}
} // namespace

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
class PluginHost::DataProvider final : public RedXeComObject<PluginHost::DataProvider, IRedXeDataProvider>
{
public:
    DataProvider(PluginHost& host, size_t providerIndex) noexcept : _host(&host), _providerIndex(providerIndex)
    {
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override
    {
        PluginHost* host      = _host;
        const ULONG remaining = RedXeComObject<DataProvider, IRedXeDataProvider>::Release();
        // Release may have deleted this; use only the saved host pointer and returned count afterwards.
        if (remaining == 1 && host)
            host->RequestDataSourceTrim();
        return remaining;
    }

    [[nodiscard]] bool HasOnlyHostReference() const noexcept
    {
        return HasSingleReference();
    }

    HRESULT STDMETHODCALLTYPE GetDataSets(const RedXeDataSetDescriptor** descriptors, uint32_t* count) noexcept override
    {
        return _host ? _host->GetDataSets(_providerIndex, descriptors, count) : E_UNEXPECTED;
    }

    HRESULT STDMETHODCALLTYPE Subscribe(const RedXeDataSubscriptionOptions* options,
                                        IRedXeDataSink* sink,
                                        IRedXeDataSubscription** subscription) noexcept override
    {
        return _host ? _host->Subscribe(_providerIndex, options, sink, subscription) : E_UNEXPECTED;
    }

private:
    PluginHost* _host;
    size_t _providerIndex;
};
#pragma warning(pop)

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
class PluginHost::Subscription final : public RedXeComObject<PluginHost::Subscription, IRedXeDataSubscription>
{
public:
    Subscription(PluginHost& host, size_t index, uint64_t token) noexcept : _host(&host), _index(index), _token(token)
    {
    }

    ~Subscription()
    {
        if (_host)
        {
            _host->RemoveSubscription(_index, _token);
        }
    }

    HRESULT STDMETHODCALLTYPE SetActive(BOOL active) noexcept override
    {
        return _host ? _host->SetSubscriptionActive(_index, _token, active != FALSE) : E_UNEXPECTED;
    }

private:
    PluginHost* _host;
    size_t _index;
    uint64_t _token;
};
#pragma warning(pop)

PluginHost::~PluginHost()
{
    Shutdown();
    // Private test hosts may be stack-owned. Their storage cannot go away while a late lane still borrows a slot
    // and this host, so destruction joins it even after the UI-thread drain budget has expired.
    for (ServiceSlot& slot : _services)
    {
        if (slot.lane.joinable())
        {
            slot.lane.join();
        }
    }
    _constructionWork.Join();
    Shutdown();
    // Destroying the owner while a checked detach is BUSY would release the image under outstanding DLL callbacks.
    if (FAILED(RetireDxUiModules()))
        std::terminate();
}

PluginHost& PluginHost::Instance() noexcept
{
    struct ProcessRuntimeDeleter final
    {
        void operator()(PluginHost* runtime) const noexcept
        {
            if (! runtime)
            {
                return;
            }
            runtime->Shutdown();
            if (runtime->RunningDeviceWorkerCount() == 0 && ! runtime->LaunchWorkerRunning() && ! runtime->ConstructionWorkerRunning())
            {
                delete runtime;
            }
            // A stuck driver or a launch still in the shell borrows this host. Keep it and its modules until process
            // exit.
        }
    };
    static std::unique_ptr<PluginHost, ProcessRuntimeDeleter> instance{new PluginHost};
    return *instance;
}

void PluginHost::ShutdownProcessRuntime() noexcept
{
    Instance().Shutdown();
}

void PluginHost::SetDxUiHostServices(RedXeDxUiHostServices services) noexcept
{
    _dxUiHostServices = services;
}

void PluginHost::ResumeRetainedShutdown() noexcept
{
    if (! _shutdown || (RunningDeviceWorkerCount() == 0 && ! ConstructionWorkerRunning()))
        return;

    // A worker stays joinable after returning. Reap only ready workers here so provider-only retries and
    // workers still blocked in native calls do not restart the ordinary shutdown waits.
    StopServices(0);
    StopConstruction(0);
    if (RunningDeviceWorkerCount() == 0 && ! ConstructionWorkerRunning())
        Shutdown();
}

HRESULT PluginHost::RetireDxUiModules() noexcept
{
    HRESULT result = S_OK;
    // A worker still borrowing a module cannot be raced by retirement. The process owner retains its reporter
    // along with the runtime if ordinary shutdown exhausted its wait budget.
    const bool running = RunningDeviceWorkerCount() || ConstructionWorkerRunning();
    for (auto& slot : _modules)
    {
        if (! slot.detachDxUi)
            continue;
        if (running)
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        if (slot.create)
            return HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
        const HRESULT detached = slot.detachDxUi();
        if (FAILED(detached))
        {
            if (SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_BUSY))
                result = detached;
            continue;
        }
        slot.detachDxUi = nullptr;
        slot.module.reset();
    }
    return result;
}

void PluginHost::Shutdown() noexcept
{
    SetUiInvalidateTarget(nullptr);
    // Services go first: a stopped service releases its device lane and any provider subscription before the
    // acquisition worker and providers below are torn down.
    StopServices();
    // Queued launches are dropped, also when a stuck device lane ends this shutdown early below; this host's post
    // target, which a launch still in the shell keeps, is already cleared.
    StopLaunches();
    StopConstruction();
    bool retainRuntime = ConstructionWorkerRunning();
    for (const ServiceSlot& slot : _services)
    {
        if (slot.lane.joinable())
        {
            retainRuntime = true;
        }
    }
    if (retainRuntime)
    {
        // The lane still borrows this host and its module. The process singleton is intentionally retained,
        // and a private host's destructor joins before it releases this storage.
        HostActions::ReleaseHeld();
        const bool first = ! _shutdown;
        _shutdown        = true;
        // The writer and its events stay alive because the lane may still log, but process exit would discard
        // the queue, device-lane-drain-timeout and launch-stop-timeout included, so it is written out now within
        // a bound. Only the first such call waits: the process runtime is shut down again by its deleter at
        // static destruction.
        if (first && FAILED(FlushLog(_shutdownLogFlushMilliseconds)))
        {
            OutputDebugStringW(L"RedXe: the log writer did not drain at shutdown; its last lines may be lost.\n");
        }
        return;
    }
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_hostActionLock);
        for (HostActionSlot& slot : _hostActions)
            slot = HostActionSlot{};
        _hostActionHead  = 0;
        _hostActionCount = 0;
        _pendingHostActionPost.store(0, std::memory_order_release);
    }
    _controlWork.Stop();
    // Executors go after the control lane has drained so no deferred action can still reference a pack object.
    ReleaseActionExecutors();
    HostActions::ReleaseHeld();
    StopNetworkService();
    AcquireSRWLockExclusive(&_widgetStatusLock);
    for (WidgetStatusSlot& slot : _widgetStatus)
    {
        ResetWidgetStatusSlot(slot);
    }
    ReleaseSRWLockExclusive(&_widgetStatusLock);
    StopDataService();
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_pendingSettingsLock);
        for (auto& pending : _pendingSettings)
            pending.reset();
        _hasPendingSettings.store(false, std::memory_order_release);
    }
    ShutdownModules();
    (void)RetireDxUiModules();
    StopLogService();
    _shutdown = true;
}

void PluginHost::StopLaunches(uint32_t timeoutMilliseconds) noexcept
{
    // One launch blocked in the shell (an offline share) gets a bounded wait, once (LaunchWorker::Stop); after that it
    // keeps only the launch worker's own slots. Only the first wait that runs out on it reports it: a later stop
    // (Shutdown after a session end, or the deleter's second shutdown) finds the same launch still stuck. An idle
    // worker that a zero wait (a spent session-end deadline) gave no time to exit is no launch and is not reported.
    if (_launches.Stop(timeoutMilliseconds) == LaunchWorker::StopResult::LaunchInProgress && ! _launchStopReported)
    {
        _launchStopReported = true;
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "launch-stop-timeout",
                           "a launch was still in progress when RedXe stopped; RedXe exits without waiting for it.");
    }
}

void PluginHost::StopConstruction(uint32_t timeoutMilliseconds) noexcept
{
    if (_constructionWork.Stop(timeoutMilliseconds) == ConstructionWorkQueue::StopResult::WorkInProgress && ! _constructionStopReported)
    {
        _constructionStopReported = true;
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelWarning,
                           nullptr,
                           nullptr,
                           "construction-stop-timeout",
                           "native construction was still in progress when RedXe stopped; its runtime is retained.");
    }
}

IRedXeHost* PluginHost::Interface() noexcept
{
    return static_cast<IRedXeHost*>(this);
}

// PluginHost is owned by the process singleton, so it does not use RedXeComObject: its reference count
// is advisory and Release never destroys it. The optional settings queue shares its controlling IUnknown.
// Plugins borrow IRedXeHost for the lifetime of the runtime and must not outlive it.
HRESULT PluginHost::QueryInterface(REFIID interfaceId, void** result) noexcept
{
    if (! result)
    {
        return E_POINTER;
    }
    *result = nullptr;
    if (interfaceId == __uuidof(IUnknown) || interfaceId == __uuidof(IRedXeHost))
    {
        *result = static_cast<IRedXeHost*>(this);
    }
    else if (interfaceId == __uuidof(IRedXeSettingsQueue))
        *result = static_cast<IRedXeSettingsQueue*>(this);
    else
    {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

ULONG PluginHost::AddRef() noexcept
{
    return ++_references;
}

ULONG PluginHost::Release() noexcept
{
    return --_references;
}

void PluginHost::SetSettingsPersistHandler(SettingsPersistHandler handler, void* context) noexcept
{
    _settingsPersistHandler = handler;
    _settingsPersistContext = context;
}

HRESULT PluginHost::PersistWidgetSettings(const char* instanceId, const char* settingsJsonUtf8, uint32_t settingsBytes) noexcept
{
    if (! instanceId || instanceId[0] == '\0' || ! settingsJsonUtf8 || settingsBytes == 0 || settingsBytes > kPrivateConfigurationCapacity)
    {
        return E_INVALIDARG;
    }
    if (! _settingsPersistHandler)
    {
        return E_UNEXPECTED;
    }
    // Apply an older queued discovery before a newer interactive edit, preserving unrelated members and order.
    std::unique_ptr<PendingSettings> earlier;
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_pendingSettingsLock);
        for (auto& pending : _pendingSettings)
        {
            if (pending && RedXeAsciiEqualsIgnoreCase(pending->instanceId.data(), instanceId))
            {
                earlier = std::move(pending);
                break;
            }
        }
    }
    if (earlier)
    {
        const HRESULT result = _settingsPersistHandler(_settingsPersistContext, instanceId, earlier->json.data(), earlier->bytes);
        if (FAILED(result))
            (void)RedXeHostLog(Interface(),
                               RedXeLogLevelWarning,
                               "host",
                               instanceId,
                               "settings-queue-failed",
                               "Queued settings could not be committed before the interactive edit.",
                               result);
    }
    return _settingsPersistHandler(_settingsPersistContext, instanceId, settingsJsonUtf8, settingsBytes);
}

HRESULT PluginHost::QueueWidgetSettings(const char* instanceId, const char* jsonUtf8, uint32_t bytes) noexcept
{
    if (! instanceId || ! instanceId[0] || strnlen_s(instanceId, 128) >= 128 || ! jsonUtf8 || bytes == 0 || bytes > 4096)
        return E_INVALIDARG;
    std::unique_ptr<PendingSettings> pending{new (std::nothrow) PendingSettings};
    if (! pending)
        return E_OUTOFMEMORY;
    strcpy_s(pending->instanceId.data(), pending->instanceId.size(), instanceId);
    std::memcpy(pending->json.data(), jsonUtf8, bytes);
    pending->bytes = bytes;
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_pendingSettingsLock);
        size_t selected  = _pendingSettings.size();
        for (size_t index = 0; index < _pendingSettings.size(); ++index)
        {
            if (_pendingSettings[index] && RedXeAsciiEqualsIgnoreCase(_pendingSettings[index]->instanceId.data(), instanceId))
            {
                selected = index;
                break;
            }
            if (! _pendingSettings[index] && selected == _pendingSettings.size())
                selected = index;
        }
        if (selected == _pendingSettings.size())
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        _pendingSettings[selected] = std::move(pending);
        _hasPendingSettings.store(true, std::memory_order_release);
    }
    RequestUiInvalidate();
    return S_OK;
}

HRESULT PluginHost::Log(const RedXeLogRecord* record) noexcept
{
    if (! record)
    {
        return E_POINTER;
    }
    if (record->sizeBytes != sizeof(RedXeLogRecord) || ! IsValidLogEventId(record->eventId) || ! record->messageUtf8 || record->messageUtf8[0] == '\0' ||
        ! LogLevelName(record->level))
    {
        return E_INVALIDARG;
    }
#if ! defined(_DEBUG)
    if (record->level == RedXeLogLevelDebug)
    {
        return S_OK;
    }
#endif
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }

    std::array<char, kLogLineCapacity> line{};
    const uint32_t bytes = FormatLogLine(*record, line.data(), line.size());
    if (bytes == 0)
    {
        return E_FAIL;
    }
#if defined(ENABLE_TESTS)
    if ((record->level == RedXeLogLevelError || record->level == RedXeLogLevelWarning) && _standardErrorLog.load(std::memory_order_acquire))
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_standardErrorLock);
        RedXeFailureReports::WriteUtf8ToStandardError(line.data(), bytes);
    }
#endif
    // Forward the already bounded synchronous copy, even when the file queue is full.
    // No borrowed plugin text, provider owner or ETW handle crosses the ABI.
    MonitorDiagnostics::WriteUtf8(static_cast<RedXeLogLevel>(record->level), {line.data(), bytes});
    return EnqueueLogLine(line.data(), bytes);
}

HRESULT PluginHost::LogRuntimeProbe(const RuntimeProbeSample& sample) noexcept
{
    if (_shutdown)
        return E_UNEXPECTED;
    static_assert(kRuntimeProbeLineCapacity == kLogLineCapacity);
    std::array<char, kRuntimeProbeLineCapacity> line{};
    const uint32_t bytes = FormatRuntimeProbeLine(sample, line.data(), line.size());
    return bytes != 0 ? EnqueueLogLine(line.data(), bytes) : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
}

HRESULT PluginHost::LogRuntimePageStage(const RuntimePageStageSample& sample) noexcept
{
    if (_shutdown)
        return E_UNEXPECTED;
    static_assert(kRuntimeProbeLineCapacity == kLogLineCapacity);
    std::array<char, kRuntimeProbeLineCapacity> line{};
    const uint32_t bytes = FormatRuntimePageStageLine(sample, line.data(), line.size());
    return bytes != 0 ? EnqueueLogLine(line.data(), bytes, true) : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
}

HRESULT PluginHost::LogRuntimePageCallback(const RuntimePageCallbackSample& sample) noexcept
{
    return LogRuntimePageCallbacks(&sample, 1);
}

HRESULT PluginHost::LogRuntimePageCallbacks(const RuntimePageCallbackSample* samples, uint32_t count) noexcept
{
    if (_shutdown)
        return E_UNEXPECTED;
    std::array<char, kRuntimeProbeLineCapacity> line{};
    const uint32_t bytes = FormatRuntimePageCallbackBatch(samples, count, line.data(), line.size());
    return bytes != 0 ? EnqueueLogLine(line.data(), bytes, true) : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
}

HRESULT PluginHost::LogRuntimePagePreparation(const RuntimePagePreparationSample& sample) noexcept
{
    if (_shutdown)
        return E_UNEXPECTED;
    std::array<char, kRuntimeProbeLineCapacity> line{};
    const uint32_t bytes = FormatRuntimePagePreparationLine(sample, line.data(), line.size());
    return bytes != 0 ? EnqueueLogLine(line.data(), bytes, true) : HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
}

HRESULT PluginHost::QueryAvProbeStatistics(AVControl::ProbeStatistics& statistics) noexcept
{
    statistics = {};
    if (_shutdown)
        return E_UNEXPECTED;
    const size_t index = FindBundledPluginIndex("builtin.av-control");
    if (index >= _modules.size() || ! _modules[index].module)
        return S_FALSE;
// Named export is bound to its declared Windows/plugin ABI; GetProcAddress erases that type.
// Owner: RedXe maintainers; review: 2027-01-31.
#pragma warning(suppress : 4191)
    const auto query = reinterpret_cast<AVControl::QueryProbeStatisticsFn>(GetProcAddress(_modules[index].module.get(), "RedXeAVControlQueryProbeStatistics"));
    return query ? query(&statistics) : E_NOINTERFACE;
}

#if defined(ENABLE_TESTS)
void PluginHost::SetStandardErrorLog(bool enabled) noexcept
{
    _standardErrorLog.store(enabled, std::memory_order_release);
}
#endif

HRESULT PluginHost::SetLogDirectory(const wchar_t* directory) noexcept
{
    if (! directory || directory[0] == L'\0')
    {
        return E_INVALIDARG;
    }
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }

    _logDirectory = directory;
    _logFile.reset();
    _logFilePath.clear();
    _logFileUtcDate         = {};
    _logPurgedRetentionDays = 0;

    HRESULT result = EnsureLogDirectory(_logDirectory.c_str());
    if (FAILED(result))
    {
        return result;
    }
    result = EnsureLogWorker();
    if (FAILED(result))
    {
        return result;
    }
    const RedXeLogRecord opened{sizeof(RedXeLogRecord), RedXeLogLevelInfo, nullptr, nullptr, "log-open", "host JSONL log opened.", S_OK};
    return Log(&opened);
}

HRESULT PluginHost::SetLogRetentionDays(uint32_t days) noexcept
{
    if (days < kRedXeMinimumLogRetentionDays || days > kRedXeMaximumLogRetentionDays)
    {
        return E_INVALIDARG;
    }
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_logLock);
        if (_logRetentionDays.exchange(days, std::memory_order_acq_rel) == days)
        {
            return S_OK;
        }
        // FlushLog must also wait for a policy change when there are no queued records.
        if (_logIdleEvent)
        {
            ResetEvent(_logIdleEvent.get());
        }
    }
    if (_logWakeEvent)
    {
        SetEvent(_logWakeEvent.get());
    }
    return S_OK;
}

HRESULT PluginHost::FlushLog(uint32_t timeoutMilliseconds) noexcept
{
    if (! _logWorker.joinable())
    {
        return S_OK;
    }
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (_logWriterGate)
    {
        SetEvent(_logWriterGate.get());
    }
#endif
    if (_logWakeEvent)
    {
        SetEvent(_logWakeEvent.get());
    }
    if (! _logIdleEvent)
    {
        return E_UNEXPECTED;
    }
    const DWORD wait = WaitForSingleObject(_logIdleEvent.get(), timeoutMilliseconds);
    if (wait == WAIT_OBJECT_0)
    {
        return _logQueued.load(std::memory_order_acquire) == 0 ? S_OK : HRESULT_FROM_WIN32(ERROR_IO_PENDING);
    }
    if (wait == WAIT_TIMEOUT)
    {
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    return HRESULT_FROM_WIN32(GetLastError());
}

HRESULT PluginHost::EnqueueLogLine(const char* line, uint32_t bytes, bool reportLoss) noexcept
{
    if (! line || bytes == 0 || bytes >= kLogLineCapacity)
    {
        return E_INVALIDARG;
    }
    if (_logDirectory.empty())
    {
        return reportLoss ? S_FALSE : S_OK;
    }

    AcquireSRWLockExclusive(&_logLock);
    if (_logCount == kLogRingSlots)
    {
        if (reportLoss)
        {
            ReleaseSRWLockExclusive(&_logLock);
            return S_FALSE;
        }
        _logTail = (_logTail + 1) % kLogRingSlots;
        --_logCount;
        _logQueued.store(static_cast<uint32_t>(_logCount), std::memory_order_release);
    }
    LogLineSlot& slot = _logRing[_logHead];
    std::memcpy(slot.line.data(), line, bytes);
    slot.bytes = bytes;
    _logHead   = (_logHead + 1) % kLogRingSlots;
    ++_logCount;
    _logQueued.store(static_cast<uint32_t>(_logCount), std::memory_order_release);
    if (_logIdleEvent)
    {
        ResetEvent(_logIdleEvent.get());
    }
    ReleaseSRWLockExclusive(&_logLock);
    if (_logWakeEvent)
    {
        SetEvent(_logWakeEvent.get());
    }
    return S_OK;
}

HRESULT PluginHost::EnsureCurrentLogFile() noexcept
{
    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    return EnsureLogFileForDate(utc);
}

HRESULT PluginHost::EnsureLogFileForDate(const SYSTEMTIME& utc) noexcept
{
    if (_logDirectory.empty())
    {
        return E_UNEXPECTED;
    }
    const uint32_t retention = _logRetentionDays.load(std::memory_order_acquire);
    if (_logFile && _logFileUtcDate.wYear == utc.wYear && _logFileUtcDate.wMonth == utc.wMonth && _logFileUtcDate.wDay == utc.wDay)
    {
        if (_logPurgedRetentionDays != retention)
        {
            PurgeExpiredLogs(utc, retention);
        }
        return S_OK;
    }
    wchar_t name[kRedXeLogFileNameCapacity]{};
    if (! RedXeFormatLogFileName(name, kRedXeLogFileNameCapacity, utc))
    {
        return E_FAIL;
    }
    std::wstring path = _logDirectory;
    if (! path.empty() && path.back() != L'\\' && path.back() != L'/')
    {
        path.push_back(L'\\');
    }
    path.append(name);
    _logFile.reset();
    _logFilePath = std::move(path);
    _logFile.reset(CreateFileW(_logFilePath.c_str(),
                               FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr,
                               OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL,
                               nullptr));
    if (! _logFile)
    {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    _logFileUtcDate = utc;
    PurgeExpiredLogs(utc, retention);
    return S_OK;
}

void PluginHost::PurgeExpiredLogs(const SYSTEMTIME& today, uint32_t retention) noexcept
{
    if (_logDirectory.empty())
    {
        return;
    }

    auto purgeWildcard = [&](const wchar_t* wildcard) noexcept
    {
        std::wstring pattern = _logDirectory;
        if (! pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/')
        {
            pattern.push_back(L'\\');
        }
        pattern.append(wildcard);
        WIN32_FIND_DATAW found{};
        wil::unique_hfind handle{FindFirstFileW(pattern.c_str(), &found)};
        if (! handle)
        {
            return;
        }
        do
        {
            if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            {
                continue;
            }
            SYSTEMTIME fileDate{};
            const bool dated  = RedXeTryParseLogFileDate(found.cFileName, fileDate);
            const bool legacy = RedXeIsLegacyLogFileName(found.cFileName);
            if (! dated && ! legacy)
            {
                continue;
            }
            const bool expired = legacy || RedXeUtcDateDayDifference(fileDate, today) >= retention;
            if (! expired)
            {
                continue;
            }
            std::wstring path = _logDirectory;
            if (! path.empty() && path.back() != L'\\' && path.back() != L'/')
            {
                path.push_back(L'\\');
            }
            path.append(found.cFileName);
            DeleteFileW(path.c_str());
        } while (FindNextFileW(handle.get(), &found) != FALSE);
    };

    purgeWildcard(L"*.jsonl");
    purgeWildcard(L"*.jsonl.1");
    _logPurgedRetentionDays = retention;
}

HRESULT PluginHost::EnsureLogWorker() noexcept
{
    if (_logWorker.joinable())
    {
        return S_OK;
    }
    _logStopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    _logWakeEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    _logIdleEvent.reset(CreateEventW(nullptr, TRUE, TRUE, nullptr));
    if (! _logStopEvent || ! _logWakeEvent || ! _logIdleEvent)
    {
        const DWORD error = GetLastError();
        _logIdleEvent.reset();
        _logWakeEvent.reset();
        _logStopEvent.reset();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    try
    {
        _logWorker = std::jthread([this](std::stop_token) noexcept { LogWorker(); });
    }
    catch (const std::bad_alloc&)
    {
        _logIdleEvent.reset();
        _logWakeEvent.reset();
        _logStopEvent.reset();
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        _logIdleEvent.reset();
        _logWakeEvent.reset();
        _logStopEvent.reset();
        return E_FAIL;
    }
    return S_OK;
}

void PluginHost::LogWorker() noexcept
{
    HANDLE handles[] = {_logStopEvent.get(), _logWakeEvent.get()};
    for (;;)
    {
        const DWORD waitResult = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        const bool stopping    = waitResult == WAIT_OBJECT_0;
        if (waitResult != WAIT_OBJECT_0 && waitResult != WAIT_OBJECT_0 + 1)
        {
            return;
        }

        (void)EnsureCurrentLogFile();

        for (;;)
        {
#if defined(REDXE_HOST_PLUGIN_TESTS)
            if (_logWriterGate)
            {
                (void)WaitForSingleObject(_logWriterGate.get(), INFINITE);
            }
#endif
            LogLineSlot slot{};
            AcquireSRWLockExclusive(&_logLock);
            if (_logCount == 0)
            {
                ReleaseSRWLockExclusive(&_logLock);
                break;
            }
            slot     = _logRing[_logTail];
            _logTail = (_logTail + 1) % kLogRingSlots;
            --_logCount;
            _logQueued.store(static_cast<uint32_t>(_logCount), std::memory_order_release);
            ReleaseSRWLockExclusive(&_logLock);

            if (FAILED(EnsureCurrentLogFile()))
            {
                continue;
            }
            if (_logFile && slot.bytes > 0)
            {
                DWORD written = 0;
                (void)WriteFile(_logFile.get(), slot.line.data(), slot.bytes, &written, nullptr);
            }
        }
        if (_logFile)
        {
            (void)FlushFileBuffers(_logFile.get());
        }

        // Pair the idle transition with EnqueueLogLine's reset under the same lock. Otherwise a producer can
        // enqueue/reset between the empty check and SetEvent, making FlushLog observe a stale idle signal.
        AcquireSRWLockExclusive(&_logLock);
        if (_logIdleEvent && _logCount == 0 && (_logPurgedRetentionDays == _logRetentionDays.load(std::memory_order_acquire) || ! _logFile))
        {
            SetEvent(_logIdleEvent.get());
        }
        ReleaseSRWLockExclusive(&_logLock);
        if (stopping)
        {
            return;
        }
    }
}

void PluginHost::StopLogService() noexcept
{
    if (_logStopEvent)
    {
        SetEvent(_logStopEvent.get());
    }
    if (_logWakeEvent)
    {
        SetEvent(_logWakeEvent.get());
    }
    if (_logWorker.joinable())
    {
        _logWorker.join();
    }
    _logWorker = std::jthread{};
    _logFile.reset();
    _logIdleEvent.reset();
    _logWakeEvent.reset();
    _logStopEvent.reset();
    AcquireSRWLockExclusive(&_logLock);
    _logHead  = 0;
    _logTail  = 0;
    _logCount = 0;
    _logQueued.store(0, std::memory_order_release);
    ReleaseSRWLockExclusive(&_logLock);
}

HRESULT PluginHost::LoadModule(const RedXeBundledPluginSpec& spec, ModuleSlot& slot) noexcept
{
    if (slot.module || slot.create || slot.enumerate || slot.getSettingsContract || slot.shutdown)
    {
        return E_UNEXPECTED;
    }

    std::array<wchar_t, kInitialPathCapacity> shortPath{};
    std::unique_ptr<wchar_t[]> longPath;
    wchar_t* pluginPath = shortPath.data();
    size_t pathCapacity = shortPath.size();
    HRESULT result      = BuildPluginPath(spec.moduleName, pluginPath, pathCapacity);
    if (result == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER))
    {
        longPath.reset(new (std::nothrow) wchar_t[kMaximumPathCapacity]);
        if (! longPath)
        {
            return E_OUTOFMEMORY;
        }
        pluginPath   = longPath.get();
        pathCapacity = kMaximumPathCapacity;
        result       = BuildPluginPath(spec.moduleName, pluginPath, pathCapacity);
    }
    if (FAILED(result))
    {
        return result;
    }

    wil::unique_hmodule module{LoadLibraryExW(pluginPath, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)};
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

    const RedXePluginMetadata* metadata = nullptr;
    uint32_t metadataCount              = 0;
    result                              = enumerate(&metadata, &metadataCount);
    uint32_t capabilities               = RedXePluginCapabilityNone;
    if (SUCCEEDED(result))
    {
        result = ValidateMetadata(metadata, metadataCount, spec.pluginId, capabilities);
    }
    if (FAILED(result))
    {
        return result;
    }

    const auto attachDxUi = ResolveFunction<RedXeAttachDxUiFn>(module.get(), kRedXeAttachDxUiExport);
    const auto detachDxUi = ResolveFunction<RedXeDetachDxUiFn>(module.get(), kRedXeDetachDxUiExport);
    if ((attachDxUi == nullptr) != (detachDxUi == nullptr) || (! attachDxUi && RedXeAsciiEqualsIgnoreCase(spec.pluginId, "builtin.av-control")))
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    if (attachDxUi)
    {
        if (! _dxUiHostServices.services)
            return HRESULT_FROM_WIN32(ERROR_INVALID_STATE);
        RETURN_IF_FAILED(attachDxUi(&_dxUiHostServices));
    }

    slot.create              = create;
    slot.enumerate           = enumerate;
    slot.detachDxUi          = detachDxUi;
    slot.getSettingsContract = ResolveFunction<RedXeGetPluginSettingsContractFn>(module.get(), kRedXeGetPluginSettingsContractExport);
    slot.getActionContract   = ResolveFunction<RedXeGetActionContractFn>(module.get(), kRedXeGetActionContractExport);
    slot.shutdown            = ResolveFunction<RedXePluginShutdownFn>(module.get(), kRedXePluginShutdownExport);
    slot.capabilities        = capabilities;
    slot.module              = std::move(module);
    ReadActionContract(slot, spec.pluginId);
    return S_OK;
}

HRESULT PluginHost::AttachSharedModule(const ModuleSlot& owner, const char* pluginId, ModuleSlot& slot) noexcept
{
    if (! owner.enumerate || ! owner.create || slot.module || slot.create)
    {
        return E_UNEXPECTED;
    }

    const RedXePluginMetadata* metadata = nullptr;
    uint32_t metadataCount              = 0;
    HRESULT result                      = owner.enumerate(&metadata, &metadataCount);
    uint32_t capabilities               = RedXePluginCapabilityNone;
    if (SUCCEEDED(result))
    {
        result = ValidateMetadata(metadata, metadataCount, pluginId, capabilities);
    }
    if (FAILED(result))
    {
        return result;
    }

    slot.create              = owner.create;
    slot.enumerate           = owner.enumerate;
    slot.getSettingsContract = owner.getSettingsContract;
    slot.getActionContract   = owner.getActionContract;
    slot.shutdown            = owner.shutdown;
    slot.capabilities        = capabilities;
    ReadActionContract(slot, pluginId);
    return S_OK;
}

HRESULT PluginHost::BindModule(const RedXeBundledPluginSpec& spec, ModuleSlot& slot) noexcept
{
    if (slot.create)
    {
        return S_OK;
    }
    for (size_t index = 0; index < kRedXeBundledPlugins.size(); ++index)
    {
        const ModuleSlot& candidate = _modules[index];
        if (! candidate.module || ! candidate.create || ! candidate.enumerate)
        {
            continue;
        }
        if (std::wcscmp(kRedXeBundledPlugins[index].moduleName, spec.moduleName) != 0)
        {
            continue;
        }
        return AttachSharedModule(candidate, spec.pluginId, slot);
    }
    return LoadModule(spec, slot);
}

void PluginHost::SetUiInvalidateTarget(HWND window) noexcept
{
    _uiWindow.store(window, std::memory_order_release);
    if (! window)
    {
        _pendingInvalidate.store(0, std::memory_order_release);
    }
}

void PluginHost::AcknowledgeUiInvalidate() noexcept
{
    _pendingInvalidate.store(0, std::memory_order_release);
    _controlWork.DrainCompletions();
    _constructionWork.DrainCompletions();
    if (! _hasPendingSettings.load(std::memory_order_acquire))
        return;
    decltype(_pendingSettings) pending;
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_pendingSettingsLock);
        pending.swap(_pendingSettings);
        _hasPendingSettings.store(false, std::memory_order_release);
    }
    for (const auto& item : pending)
    {
        if (! item)
            continue;
        // This batch was detached before newer worker submissions; never drain those ahead of the older batch.
        const HRESULT result =
            _settingsPersistHandler ? _settingsPersistHandler(_settingsPersistContext, item->instanceId.data(), item->json.data(), item->bytes) : E_UNEXPECTED;
        if (FAILED(result))
            (void)RedXeHostLog(
                Interface(), RedXeLogLevelWarning, "host", item->instanceId.data(), "settings-queue-failed", "Queued settings could not be committed.", result);
    }
}

HRESULT PluginHost::QueueControlWork(IRedXeControlWork* work) noexcept
{
    if (! work)
        return E_POINTER;
    if (! _controlAccessEnabled)
        return E_ACCESSDENIED;
    const HRESULT started = _controlWork.Start([](void* context) noexcept { static_cast<PluginHost*>(context)->RequestUiInvalidate(); }, this);
    return FAILED(started) ? started : _controlWork.Enqueue(work);
}

HRESULT PluginHost::QueueConstructionWork(IRedXeConstructionWork* work) noexcept
{
    if (! work)
        return E_POINTER;
    if (_shutdown)
        return E_UNEXPECTED;
    if (! _constructionAccessEnabled)
        return E_ACCESSDENIED;
    const HRESULT started = _constructionWork.Start([](void* context) noexcept { static_cast<PluginHost*>(context)->RequestUiInvalidate(); }, this);
    return FAILED(started) ? started : _constructionWork.Enqueue(work);
}

void PluginHost::RequestUiInvalidate() noexcept
{
    const HWND window = _uiWindow.load(std::memory_order_acquire);
    if (! window)
    {
        return;
    }
    if (_pendingInvalidate.exchange(1, std::memory_order_acq_rel) != 0)
    {
        return;
    }
    if (! PostMessageW(window, kDataSnapshotInvalidateMessage, 0, 0))
    {
        _pendingInvalidate.store(0, std::memory_order_release);
    }
}

HRESULT PluginHost::GetPluginModule(const char* pluginId, uint32_t requiredCapabilities, ModuleView* module) noexcept
{
    if (module)
    {
        *module = ModuleView{};
    }
    if (! module)
    {
        return E_POINTER;
    }
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }
    const size_t pluginIndex = FindBundledPluginIndex(pluginId);
    if (pluginIndex >= kRedXeBundledPlugins.size())
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    const RedXeBundledPluginSpec& spec = kRedXeBundledPlugins[pluginIndex];
    ModuleSlot& slot                   = _modules[pluginIndex];
    HRESULT result                     = S_OK;
    if (! slot.create)
    {
        result = BindModule(spec, slot);
    }
    if (FAILED(result))
    {
        return result;
    }
    if ((slot.capabilities & requiredCapabilities) != requiredCapabilities)
    {
        return E_NOINTERFACE;
    }
    module->create              = slot.create;
    module->getSettingsContract = slot.getSettingsContract;
    return S_OK;
}

HRESULT PluginHost::ValidateDataSets(ProviderRuntime& runtime) noexcept
{
    if (! runtime.descriptors || runtime.descriptorCount == 0 || runtime.descriptorCount > kMaximumDataSetsPerProvider)
    {
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }

    for (uint32_t index = 0; index < runtime.descriptorCount; ++index)
    {
        const RedXeDataSetDescriptor& descriptor = runtime.descriptors[index];
        if (descriptor.sizeBytes != sizeof(RedXeDataSetDescriptor) || ! RedXeIsValidMachineId(descriptor.dataSetId) || ! descriptor.displayName ||
            ! descriptor.description || ! descriptor.columns || descriptor.columnCount == 0 || descriptor.columnCount > 256 || descriptor.maximumRows == 0 ||
            descriptor.recommendedIntervalMilliseconds == 0 || descriptor.recommendedIntervalMilliseconds > kMaximumSubscriptionIntervalMilliseconds)
        {
            return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        for (uint32_t previous = 0; previous < index; ++previous)
        {
            if (RedXeAsciiEqualsIgnoreCase(runtime.descriptors[previous].dataSetId, descriptor.dataSetId))
            {
                return HRESULT_FROM_WIN32(ERROR_DUP_NAME);
            }
        }
        for (uint32_t columnIndex = 0; columnIndex < descriptor.columnCount; ++columnIndex)
        {
            const RedXeDataColumnDescriptor& column = descriptor.columns[columnIndex];
            if (column.sizeBytes != sizeof(RedXeDataColumnDescriptor) || ! RedXeIsValidMachineId(column.columnId) || ! column.displayName ||
                column.valueType <= RedXeDataValueTypeInvalid || column.valueType > RedXeDataValueTypeUtf16)
            {
                return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            }
            for (uint32_t previous = 0; previous < columnIndex; ++previous)
            {
                if (RedXeAsciiEqualsIgnoreCase(descriptor.columns[previous].columnId, column.columnId))
                {
                    return HRESULT_FROM_WIN32(ERROR_DUP_NAME);
                }
            }
        }
    }
#if defined(REDXE_HOST_PLUGIN_TESTS)
    if (_failDataSetAllocationForTesting.exchange(false, std::memory_order_relaxed))
        return E_OUTOFMEMORY;
#endif
    std::unique_ptr<DataSetRuntime[]> dataSets{new (std::nothrow) DataSetRuntime[runtime.descriptorCount]};
    if (! dataSets)
        return E_OUTOFMEMORY;
    for (uint32_t index = 0; index < runtime.descriptorCount; ++index)
        dataSets[index].descriptor = &runtime.descriptors[index];
    runtime.dataSets = std::move(dataSets);
    return S_OK;
}

HRESULT PluginHost::EnsureProvider(const char* providerId, IRedXeDataProvider** providerOutput) noexcept
{
    if (! RedXeIsValidMachineId(providerId))
    {
        return E_INVALIDARG;
    }

    size_t providerIndex = _providers.size();
    {
        const auto guard = wil::AcquireSRWLockShared(&_subscriptionLock);
        if (_dataServiceStopping)
            return E_UNEXPECTED;
        for (size_t index = 0; index < _providerCount; ++index)
        {
            auto& runtime = _providers[index];
            if (RedXeAsciiEqualsIgnoreCase(runtime.providerId, providerId))
            {
                if (runtime.source)
                    return runtime.provider->QueryInterface(__uuidof(IRedXeDataProvider), reinterpret_cast<void**>(providerOutput));
                providerIndex = index;
                break;
            }
        }
        if (providerIndex == _providers.size() && _providerCount >= _providers.size())
            return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
    }

    ModuleView module{};
    HRESULT result = GetPluginModule(providerId, RedXePluginCapabilityDataSource, &module);
    if (FAILED(result))
    {
        return result;
    }

    ProviderRuntime runtime{};
    void* sourceObject = nullptr;
    result             = module.create(__uuidof(IRedXeDataSource), nullptr, Interface(), providerId, &sourceObject);
    if (FAILED(result) || ! sourceObject)
    {
        return FAILED(result) ? result : E_UNEXPECTED;
    }
    runtime.source.attach(static_cast<IRedXeDataSource*>(sourceObject));
    const size_t pluginIndex = FindBundledPluginIndex(providerId);
    runtime.providerId       = kRedXeBundledPlugins[pluginIndex].pluginId;
    result                   = runtime.source->GetDataSets(&runtime.descriptors, &runtime.descriptorCount);
    if (SUCCEEDED(result))
    {
        result = ValidateDataSets(runtime);
    }
    if (FAILED(result))
    {
        return result;
    }

    const auto guard = wil::AcquireSRWLockExclusive(&_subscriptionLock);
    if (_dataServiceStopping)
        return E_UNEXPECTED;
    providerIndex = _providerCount;
    for (size_t index = 0; index < _providerCount; ++index)
    {
        if (RedXeAsciiEqualsIgnoreCase(_providers[index].providerId, providerId))
        {
            providerIndex = index;
            if (_providers[index].source)
                return _providers[index].provider->QueryInterface(__uuidof(IRedXeDataProvider), reinterpret_cast<void**>(providerOutput));
            break;
        }
    }
    if (providerIndex >= _providers.size())
    {
        return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
    }
    if (providerIndex < _providerCount)
        runtime.provider = std::move(_providers[providerIndex].provider);
    else
    {
        auto* provider = new (std::nothrow) DataProvider(*this, providerIndex);
        if (! provider)
            return E_OUTOFMEMORY;
        runtime.provider.attach(provider);
        ++_providerCount;
    }
    _providers[providerIndex] = std::move(runtime);
    // Publish the external lease while still locked, before a pending trim can inspect the facade's refcount.
    return _providers[providerIndex].provider->QueryInterface(__uuidof(IRedXeDataProvider), reinterpret_cast<void**>(providerOutput));
}

HRESULT PluginHost::GetDataProvider(const char* providerId, IRedXeDataProvider** provider) noexcept
{
    if (provider)
    {
        *provider = nullptr;
    }
    if (! provider)
    {
        return E_POINTER;
    }

    return EnsureProvider(providerId, provider);
}

HRESULT PluginHost::RequestFrame() noexcept
{
    // Thread-safe, allocation-free, and coalescing. It never forces a frame: the UI thread's frame policy still
    // decides whether a blocked or occluded host renders.
    RequestUiInvalidate();
    return S_OK;
}

void PluginHost::SetHostActionHandler(HostActionHandler handler, HostActionCompleted completed, void* context) noexcept
{
    _hostActionHandler   = handler;
    _hostActionCompleted = completed;
    _hostActionContext   = context;
}

namespace
{
// Bounds and grammar shared by RequestAction, ExecuteAction, and ValidateAction. Returns the action and target
// lengths through the outputs.
[[nodiscard]] HRESULT CheckActionRequest(const RedXeActionRequest* request, size_t& actionBytes, size_t& targetBytes) noexcept
{
    actionBytes = 0;
    targetBytes = 0;
    if (! request)
    {
        return E_POINTER;
    }
    if (request->sizeBytes != sizeof(RedXeActionRequest) || ! request->actionUtf8 || ! RedXeIsActionNameSyntax(request->actionUtf8))
    {
        return E_INVALIDARG;
    }
    actionBytes = strnlen_s(request->actionUtf8, kRedXeMaximumActionNameBytes + 1);
    if (request->targetUtf8)
    {
        targetBytes = strnlen_s(request->targetUtf8, kRedXeMaximumActionTargetBytes + 1);
        if (targetBytes > kRedXeMaximumActionTargetBytes)
        {
            return E_INVALIDARG;
        }
    }
    return S_OK;
}

[[nodiscard]] bool IsRegisteredNamespace(std::string_view actionNamespace) noexcept
{
    for (const RedXeBundledActionNamespaceSpec& entry : kRedXeBundledActionNamespaces)
    {
        if (actionNamespace == entry.actionNamespace)
        {
            return true;
        }
    }
    return false;
}

void FormatNotice(wchar_t* text, size_t capacity, UINT stringId, const char* first, const char* second) noexcept
{
    std::array<wchar_t, 129> wideFirst{};
    std::array<wchar_t, 129> wideSecond{};
    (void)MultiByteToWideChar(CP_UTF8, 0, first ? first : "", -1, wideFirst.data(), static_cast<int>(wideFirst.size()));
    (void)MultiByteToWideChar(CP_UTF8, 0, second ? second : "", -1, wideSecond.data(), static_cast<int>(wideSecond.size()));
    const auto pattern = RedXeResources::LoadEmbeddedStringResourceView(nullptr, stringId);
    if (pattern.empty())
        return;

    try
    {
        const std::wstring_view actionNamespace{wideFirst.data()};
        const std::wstring_view publisher{wideSecond.data()};
        const auto message = std::vformat(pattern, std::make_wformat_args(actionNamespace, publisher));
        (void)StringCchCopyW(text, capacity, message.c_str());
    }
    catch (...)
    {
        (void)StringCchCopyNW(text, capacity, pattern.data(), pattern.size());
    }
}
} // namespace

PluginHost::PublisherSlot* PluginHost::FindPublisher(std::string_view actionNamespace) noexcept
{
    for (size_t index = 0; index < kRedXeBundledActionNamespaces.size(); ++index)
    {
        if (actionNamespace == kRedXeBundledActionNamespaces[index].actionNamespace)
        {
            PublisherSlot& slot = _publishers[index];
            slot.spec           = &kRedXeBundledActionNamespaces[index];
            return &slot;
        }
    }
    return nullptr;
}

void PluginHost::AddActionNotice(const wchar_t* text) noexcept
{
    if (! text || text[0] == L'\0')
    {
        return;
    }
    for (ActionNotice& notice : _actionNotices)
    {
        if (notice.used && wcscmp(notice.text.data(), text) == 0)
        {
            return;
        }
    }
    for (ActionNotice& notice : _actionNotices)
    {
        if (! notice.used)
        {
            wcsncpy_s(notice.text.data(), notice.text.size(), text, _TRUNCATE);
            notice.used = true;
            ++_actionNoticeGeneration;
            return;
        }
    }
}

uint32_t PluginHost::CopyActionNotices(wchar_t* text, size_t capacity) const noexcept
{
    if (text && capacity != 0)
    {
        text[0] = L'\0';
    }
    uint32_t count = 0;
    for (const ActionNotice& notice : _actionNotices)
    {
        if (! notice.used)
        {
            continue;
        }
        if (text && capacity != 0)
        {
            if (count != 0)
            {
                (void)StringCchCatW(text, capacity, L"\n");
            }
            (void)StringCchCatW(text, capacity, notice.text.data());
        }
        ++count;
    }
    return count;
}

uint32_t PluginHost::ActionNoticeGeneration() const noexcept
{
    return _actionNoticeGeneration;
}

void PluginHost::ResetActionPublishers() noexcept
{
    for (PublisherSlot& slot : _publishers)
    {
        if (slot.state == ActionPublisherState::Unavailable)
        {
            slot.state       = ActionPublisherState::Unresolved;
            slot.noticeShown = false;
        }
    }
    bool cleared = false;
    for (ActionNotice& notice : _actionNotices)
    {
        cleared = cleared || notice.used;
        notice  = ActionNotice{};
    }
    if (cleared)
    {
        ++_actionNoticeGeneration;
    }
}

PluginHost::ActionPublisherState PluginHost::ActionPublisherStateOf(const char* actionNamespace) const noexcept
{
    for (size_t index = 0; index < kRedXeBundledActionNamespaces.size(); ++index)
    {
        if (actionNamespace && std::strcmp(actionNamespace, kRedXeBundledActionNamespaces[index].actionNamespace) == 0)
        {
            return _publishers[index].state;
        }
    }
    return ActionPublisherState::Unresolved;
}

void PluginHost::ReadActionContract(ModuleSlot& slot, const char* pluginId) noexcept
{
    if ((slot.capabilities & RedXePluginCapabilityActions) == 0)
    {
        // A registered plugin id without the capability cannot provide its namespace.
        for (PublisherSlot& publisher : _publishers)
        {
            const size_t index                          = static_cast<size_t>(&publisher - _publishers.data());
            const RedXeBundledActionNamespaceSpec& spec = kRedXeBundledActionNamespaces[index];
            if (RedXeAsciiEqualsIgnoreCase(spec.pluginId, pluginId) && publisher.state != ActionPublisherState::Missing)
            {
                publisher.spec  = &spec;
                publisher.state = ActionPublisherState::Missing;
                std::array<wchar_t, kActionNoticeCharacters> text{};
                FormatNotice(text.data(), text.size(), IDS_ACTION_NAMESPACE_MISSING, spec.actionNamespace, pluginId);
                AddActionNotice(text.data());
                (void)RedXeHostLog(Interface(),
                                   RedXeLogLevelError,
                                   pluginId,
                                   nullptr,
                                   "action-namespace-missing",
                                   "the registered plugin does not advertise the actions capability.");
            }
        }
        return;
    }
    const RedXeActionContract* contract = nullptr;
    const HRESULT result                = slot.getActionContract ? slot.getActionContract(pluginId, &contract) : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    bool valid = SUCCEEDED(result) && contract && contract->sizeBytes == sizeof(RedXeActionContract) && contract->namespaceCount >= 1 &&
                 contract->namespaceCount <= kRedXeMaximumActionNamespacesPerPlugin && contract->namespaces;
    for (uint32_t space = 0; valid && space < contract->namespaceCount; ++space)
    {
        const RedXeActionNamespace& entry = contract->namespaces[space];
        valid = entry.sizeBytes == sizeof(RedXeActionNamespace) && entry.name && entry.name[0] >= 'a' && entry.name[0] <= 'z' &&
                strnlen_s(entry.name, kRedXeMaximumActionNamespaceBytes + 1) <= kRedXeMaximumActionNamespaceBytes && entry.actionCount >= 1 &&
                entry.actionCount <= kRedXeMaximumActionsPerNamespace && entry.actions;
        for (uint32_t index = 0; valid && index < entry.actionCount; ++index)
        {
            const RedXeActionDescriptor& descriptor = entry.actions[index];
            valid = descriptor.sizeBytes == sizeof(RedXeActionDescriptor) && descriptor.name && RedXeIsActionNameSyntax(descriptor.name) &&
                    RedXeActionInNamespace(descriptor.name, entry.name) && descriptor.displayName && descriptor.targetSyntax &&
                    descriptor.targetKind <= RedXeActionTargetNowOrSeconds && (descriptor.targetKind != RedXeActionTargetEnum || descriptor.targetOptions) &&
                    descriptor.targetMinimum <= descriptor.targetMaximum;
            for (uint32_t previous = 0; valid && previous < index; ++previous)
            {
                valid = std::strcmp(entry.actions[previous].name, descriptor.name) != 0;
            }
        }
    }
    if (! valid)
    {
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelError,
                           pluginId,
                           nullptr,
                           "action-contract-invalid",
                           "the module's action contract is malformed; its namespaces are unavailable.",
                           FAILED(result) ? result : HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
        for (size_t index = 0; index < kRedXeBundledActionNamespaces.size(); ++index)
        {
            const RedXeBundledActionNamespaceSpec& spec = kRedXeBundledActionNamespaces[index];
            if (RedXeAsciiEqualsIgnoreCase(spec.pluginId, pluginId))
            {
                _publishers[index].spec  = &spec;
                _publishers[index].state = ActionPublisherState::Unavailable;
                std::array<wchar_t, kActionNoticeCharacters> text{};
                FormatNotice(text.data(), text.size(), IDS_ACTION_INVALID_CONTRACT, spec.actionNamespace, pluginId);
                AddActionNotice(text.data());
            }
        }
        return;
    }
    for (uint32_t space = 0; space < contract->namespaceCount; ++space)
    {
        const RedXeActionNamespace& entry = contract->namespaces[space];
        std::array<wchar_t, kActionNoticeCharacters> text{};
        if (HostActionCatalog::IsDefaultNamespace(entry.name))
        {
            FormatNotice(text.data(), text.size(), IDS_ACTION_BUILTIN_COLLISION, entry.name, pluginId);
            AddActionNotice(text.data());
            (void)RedXeHostLog(Interface(),
                               RedXeLogLevelError,
                               pluginId,
                               nullptr,
                               "action-namespace-collision",
                               "the module publishes a default namespace; the publication is refused.");
            continue;
        }
        PublisherSlot* publisher = FindPublisher(entry.name);
        if (! publisher)
        {
            FormatNotice(text.data(), text.size(), IDS_ACTION_NAMESPACE_UNKNOWN, entry.name, pluginId);
            AddActionNotice(text.data());
            (void)RedXeHostLog(Interface(),
                               RedXeLogLevelError,
                               pluginId,
                               nullptr,
                               "action-namespace-unregistered",
                               "the module publishes a namespace the catalog does not register.");
            continue;
        }
        if (! RedXeAsciiEqualsIgnoreCase(publisher->spec->pluginId, pluginId))
        {
            FormatNotice(text.data(), text.size(), IDS_ACTION_PUBLISHER_COLLISION, entry.name, pluginId);
            AddActionNotice(text.data());
            (void)RedXeHostLog(Interface(),
                               RedXeLogLevelError,
                               pluginId,
                               nullptr,
                               "action-namespace-collision",
                               "the module publishes a namespace registered to another plugin id.");
            continue;
        }
        publisher->contract = &entry;
        publisher->state    = ActionPublisherState::Ready;
    }
    for (size_t index = 0; index < kRedXeBundledActionNamespaces.size(); ++index)
    {
        const RedXeBundledActionNamespaceSpec& spec = kRedXeBundledActionNamespaces[index];
        PublisherSlot& publisher                    = _publishers[index];
        if (RedXeAsciiEqualsIgnoreCase(spec.pluginId, pluginId) && publisher.state != ActionPublisherState::Ready)
        {
            publisher.spec  = &spec;
            publisher.state = ActionPublisherState::Missing;
            std::array<wchar_t, kActionNoticeCharacters> text{};
            FormatNotice(text.data(), text.size(), IDS_ACTION_NAMESPACE_MISSING, spec.actionNamespace, pluginId);
            AddActionNotice(text.data());
            (void)RedXeHostLog(Interface(),
                               RedXeLogLevelError,
                               pluginId,
                               nullptr,
                               "action-namespace-missing",
                               "the registered plugin's contract does not publish its namespace.");
        }
    }
    (void)RedXeHostLog(Interface(), RedXeLogLevelInfo, pluginId, nullptr, "action-contract-loaded", "action contract read and registered.");
}

HRESULT PluginHost::EnsurePublisherContract(PublisherSlot& slot) noexcept
{
    switch (slot.state)
    {
        case ActionPublisherState::Ready: return S_OK;
        case ActionPublisherState::Missing: return HRESULT_FROM_WIN32(ERROR_NOT_READY);
        case ActionPublisherState::Unavailable: return HRESULT_FROM_WIN32(ERROR_NOT_READY);
        case ::PluginHost::ActionPublisherState::Unresolved:
        default: break;
    }
    ModuleView module{};
    const HRESULT mapped = GetPluginModule(slot.spec->pluginId, RedXePluginCapabilityNone, &module);
    if (FAILED(mapped))
    {
        slot.state = ActionPublisherState::Unavailable;
        std::array<wchar_t, kActionNoticeCharacters> text{};
        FormatNotice(text.data(), text.size(), IDS_ACTION_MODULE_LOAD_FAILED, slot.spec->actionNamespace, slot.spec->pluginId);
        AddActionNotice(text.data());
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelError,
                           slot.spec->pluginId,
                           nullptr,
                           "action-publisher-unavailable",
                           "the publishing module could not be mapped.",
                           mapped);
        return HRESULT_FROM_WIN32(ERROR_NOT_READY);
    }
    // Mapping read the contract; the slot is Ready, Missing, or Unavailable now.
    return slot.state == ActionPublisherState::Ready ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_READY);
}

const RedXeActionDescriptor* PluginHost::FindPublishedAction(const PublisherSlot& slot, std::string_view actionName) const noexcept
{
    if (! slot.contract)
    {
        return nullptr;
    }
    for (uint32_t index = 0; index < slot.contract->actionCount; ++index)
    {
        if (actionName == slot.contract->actions[index].name)
        {
            return &slot.contract->actions[index];
        }
    }
    return nullptr;
}

HRESULT PluginHost::EnsurePublisherExecutor(PublisherSlot& slot, IRedXeActionPack** executor) noexcept
{
    *executor              = nullptr;
    const HRESULT contract = EnsurePublisherContract(slot);
    if (FAILED(contract))
    {
        return contract;
    }
    // A service publisher executes on its started service object; it is never retained here so a stopped service
    // cannot be executed through a stale reference.
    for (const RedXeBundledServiceSpec& service : kRedXeBundledServices)
    {
        if (RedXeAsciiEqualsIgnoreCase(service.pluginId, slot.spec->pluginId))
        {
            IRedXeService* started = ServiceFor(slot.spec->pluginId);
            if (! started)
            {
                return HRESULT_FROM_WIN32(ERROR_NOT_READY);
            }
            wil::com_ptr_nothrow<IRedXeActionPack> pack;
            const HRESULT queried = started->QueryInterface(__uuidof(IRedXeActionPack), pack.put_void());
            if (FAILED(queried) || ! pack)
            {
                return E_NOINTERFACE;
            }
            *executor = pack.detach();
            return S_OK;
        }
    }
    if (! slot.executor)
    {
        ModuleView module{};
        const HRESULT mapped = GetPluginModule(slot.spec->pluginId, RedXePluginCapabilityActions, &module);
        if (FAILED(mapped))
        {
            return mapped;
        }
        static constexpr char kEnvelope[] = R"({"plugin":{},"instance":{}})";
        RedXeFactoryOptions options{};
        options.sizeBytes = sizeof(options);
#if defined(_DEBUG)
        options.debugLevel = 1;
#endif
        options.configurationJsonUtf8 = kEnvelope;
        options.configurationBytes    = static_cast<uint32_t>(sizeof(kEnvelope) - 1);
        options.backgroundColor       = kRedXeDefaultBackgroundColor;
        void* object                  = nullptr;
        const HRESULT created         = module.create(__uuidof(IRedXeActionPack), &options, Interface(), slot.spec->pluginId, &object);
        if (FAILED(created) || ! object)
        {
            slot.state = ActionPublisherState::Unavailable;
            std::array<wchar_t, kActionNoticeCharacters> text{};
            FormatNotice(text.data(), text.size(), IDS_ACTION_EXECUTOR_FAILED, slot.spec->actionNamespace, slot.spec->pluginId);
            AddActionNotice(text.data());
            (void)RedXeHostLog(Interface(),
                               RedXeLogLevelError,
                               slot.spec->pluginId,
                               nullptr,
                               "action-publisher-unavailable",
                               "IRedXeActionPack creation failed.",
                               FAILED(created) ? created : E_UNEXPECTED);
            return HRESULT_FROM_WIN32(ERROR_NOT_READY);
        }
        slot.executor.attach(static_cast<IRedXeActionPack*>(object));
    }
    slot.executor.copy_to(executor);
    return S_OK;
}

void PluginHost::ReleaseActionExecutors() noexcept
{
    for (PublisherSlot& slot : _publishers)
    {
        slot.executor.reset();
        slot.contract    = nullptr;
        slot.state       = ActionPublisherState::Unresolved;
        slot.noticeShown = false;
    }
}

HRESULT PluginHost::ValidateAction(const RedXeActionRequest* request, const RedXeActionDescriptor** descriptor) noexcept
{
    if (descriptor)
    {
        *descriptor = nullptr;
    }
    size_t actionBytes    = 0;
    size_t targetBytes    = 0;
    const HRESULT checked = CheckActionRequest(request, actionBytes, targetBytes);
    if (FAILED(checked))
    {
        return checked;
    }
    const std::string_view action{request->actionUtf8, actionBytes};
    const std::string_view target      = request->targetUtf8 ? std::string_view{request->targetUtf8, targetBytes} : std::string_view{};
    const std::string_view space       = HostActionCatalog::NamespaceOf(action);
    const RedXeActionDescriptor* found = nullptr;
    if (HostActionCatalog::IsDefaultNamespace(space))
    {
        found = HostActionCatalog::Find(action);
    }
    else
    {
        PublisherSlot* publisher = FindPublisher(space);
        if (! publisher)
        {
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        const HRESULT contract = EnsurePublisherContract(*publisher);
        if (FAILED(contract))
        {
            return contract;
        }
        found = FindPublishedAction(*publisher, action);
    }
    if (! found)
    {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    HRESULT result = RedXeActions::ValidateTarget(*found, target);
    if (SUCCEEDED(result) && HostActionCatalog::IsDefaultNamespace(space))
    {
        result = HostActions::ValidateExtra(*found, target);
    }
    if (descriptor)
    {
        *descriptor = found;
    }
    return result;
}

HRESULT PluginHost::RequestAction(const RedXeActionRequest* request) noexcept
{
    size_t actionBytes    = 0;
    size_t targetBytes    = 0;
    const HRESULT checked = CheckActionRequest(request, actionBytes, targetBytes);
    if (FAILED(checked))
    {
        return checked;
    }
    const std::string_view space = HostActionCatalog::NamespaceOf(std::string_view{request->actionUtf8, actionBytes});
    if (! HostActionCatalog::IsDefaultNamespace(space) && ! IsRegisteredNamespace(space))
    {
        return E_INVALIDARG;
    }
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }

    {
        const auto guard = wil::AcquireSRWLockExclusive(&_hostActionLock);
        // Coalesce an identical pending request: a key held down or a repeated dial tick must not stack up. The slot
        // then carries the newest request's time, so a fresh press is not dropped as an old one.
        const ULONGLONG now = GetTickCount64();
        for (size_t offset = 0; offset < _hostActionCount; ++offset)
        {
            HostActionSlot& pending = _hostActions[(_hostActionHead + offset) % kHostActionRingSlots];
            if (pending.used && std::strncmp(pending.action.data(), request->actionUtf8, pending.action.size()) == 0 &&
                strnlen_s(pending.target.data(), pending.target.size()) == targetBytes &&
                (targetBytes == 0 || std::memcmp(pending.target.data(), request->targetUtf8, targetBytes) == 0))
            {
                pending.queued = now;
                return S_FALSE;
            }
        }
        if (_hostActionCount >= kHostActionRingSlots)
        {
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        }
        HostActionSlot& slot = _hostActions[(_hostActionHead + _hostActionCount) % kHostActionRingSlots];
        slot                 = HostActionSlot{};
        std::memcpy(slot.action.data(), request->actionUtf8, actionBytes);
        if (targetBytes != 0)
        {
            std::memcpy(slot.target.data(), request->targetUtf8, targetBytes);
        }
        slot.queued = now;
        slot.used   = true;
        ++_hostActionCount;
    }
    RequestHostActionDrain();
    return S_OK;
}

HRESULT PluginHost::ExecuteAction(const RedXeActionRequest* request) noexcept
{
    size_t actionBytes    = 0;
    size_t targetBytes    = 0;
    const HRESULT checked = CheckActionRequest(request, actionBytes, targetBytes);
    if (FAILED(checked))
    {
        return checked;
    }
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }
    std::array<char, kRedXeMaximumActionNameBytes + 1> action{};
    std::array<char, kRedXeMaximumActionTargetBytes + 1> target{};
    std::memcpy(action.data(), request->actionUtf8, actionBytes);
    if (targetBytes != 0)
    {
        std::memcpy(target.data(), request->targetUtf8, targetBytes);
    }
    return ExecuteNow(action.data(), target.data());
}

HRESULT PluginHost::ExecuteNow(const char* actionUtf8, const char* targetUtf8) noexcept
{
    const std::string_view action{actionUtf8};
    const std::string_view target{targetUtf8 ? targetUtf8 : ""};
    const std::string_view space = HostActionCatalog::NamespaceOf(action);
    HRESULT result               = S_OK;
    if (HostActionCatalog::IsApplicationNamespace(action))
    {
        result = _hostActionHandler ? _hostActionHandler(_hostActionContext, actionUtf8, target.data()) : E_NOT_VALID_STATE;
    }
    else if (HostActionCatalog::IsDefaultNamespace(space))
    {
        const RedXeActionDescriptor* descriptor = HostActionCatalog::Find(action);
        result                                  = descriptor ? RedXeActions::ValidateTarget(*descriptor, target) : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        if (SUCCEEDED(result))
        {
            result = HostActions::ValidateExtra(*descriptor, target);
        }
        if (SUCCEEDED(result))
        {
            result = HostActions::Execute(*descriptor, target, DeviceAccessEnabled(), &_launches);
        }
    }
    else
    {
        PublisherSlot* publisher = FindPublisher(space);
        if (! publisher)
        {
            result = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        }
        else
        {
            wil::com_ptr_nothrow<IRedXeActionPack> executor;
            result = EnsurePublisherExecutor(*publisher, executor.put());
            if (SUCCEEDED(result))
            {
                const RedXeActionDescriptor* descriptor = FindPublishedAction(*publisher, action);
                result                                  = descriptor ? RedXeActions::ValidateTarget(*descriptor, target) : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
                if (SUCCEEDED(result))
                {
                    RedXeActionRequest request{};
                    request.sizeBytes  = sizeof(request);
                    request.flags      = DeviceAccessEnabled() ? RedXeActionRequestFlagNone : RedXeActionRequestFlagDeviceAccessDisabled;
                    request.actionUtf8 = actionUtf8;
                    request.targetUtf8 = target.empty() ? nullptr : target.data();
                    result             = executor->Execute(&request);
                }
            }
        }
    }
    if (FAILED(result))
    {
        std::array<char, kRedXeMaximumLogMessageBytes> message{};
        (void)StringCchPrintfA(message.data(), message.size(), "action \"%s\" was not performed.", actionUtf8);
        (void)RedXeHostLog(Interface(), RedXeLogLevelDebug, "host", nullptr, "action-failed", message.data(), result);
    }
    return result;
}

void PluginHost::RequestHostActionDrain() noexcept
{
    const HWND window = _uiWindow.load(std::memory_order_acquire);
    if (! window)
    {
        return;
    }
    if (_pendingHostActionPost.exchange(1, std::memory_order_acq_rel) != 0)
    {
        return;
    }
    if (! PostMessageW(window, kHostActionMessage, 0, 0))
    {
        _pendingHostActionPost.store(0, std::memory_order_release);
    }
}

uint32_t PluginHost::PendingHostActionCount() const noexcept
{
    const auto guard = wil::AcquireSRWLockShared(&_hostActionLock);
    return static_cast<uint32_t>(_hostActionCount);
}

HRESULT PluginHost::QueueLaunch(const LaunchWorker::Request& request) noexcept
{
    return _shutdown ? E_UNEXPECTED : _launches.Enqueue(request);
}

bool PluginHost::LaunchWorkerRunning() const noexcept
{
    return _launches.Running();
}

void PluginHost::NotifyLaunchFinished(void* context) noexcept
{
    static_cast<PluginHost*>(context)->RequestHostActionDrain();
}

bool PluginHost::IsExpiredInput(const HostActionSlot& slot, ULONGLONG now) noexcept
{
    if (now - slot.queued <= kMaximumQueuedInputAgeMilliseconds)
    {
        return false;
    }
    const std::string_view action{slot.action.data()};
    // An aged up that ends a hold RedXe tracks lifts only what RedXe pressed (or nothing, after the deadline). Any
    // other aged up, including one whose down was dropped for age, would release whatever the user holds now.
    if (HostActions::ReleasesTrackedHold(action, slot.target.data()))
    {
        return false;
    }
    const std::string_view space            = HostActionCatalog::NamespaceOf(action);
    const RedXeActionDescriptor* descriptor = nullptr;
    if (HostActionCatalog::IsDefaultNamespace(space))
    {
        descriptor = HostActionCatalog::Find(action);
    }
    else if (const PublisherSlot* publisher = FindPublisher(space))
    {
        // Binding validation reads a publisher's contract; an action whose contract is still unread is not dropped.
        descriptor = FindPublishedAction(*publisher, action);
    }
    return descriptor && (descriptor->flags & RedXeActionFlagInjectsInput) != 0;
}

void PluginHost::DrainHostActions() noexcept
{
    _pendingHostActionPost.store(0, std::memory_order_release);
    _launches.DrainCompletions(Interface());
    uint32_t expired = 0;
    std::array<char, kRedXeMaximumActionNameBytes + 1> firstExpired{};
    for (;;)
    {
        HostActionSlot action{};
        {
            const auto guard = wil::AcquireSRWLockExclusive(&_hostActionLock);
            if (_hostActionCount == 0)
            {
                break;
            }
            action                        = _hostActions[_hostActionHead];
            _hostActions[_hostActionHead] = HostActionSlot{};
            _hostActionHead               = (_hostActionHead + 1) % kHostActionRingSlots;
            --_hostActionCount;
        }
        if (action.used)
        {
            // Input requested before a stall would land in whatever window is foreground now, not the one the user
            // pressed it for.
            if (IsExpiredInput(action, GetTickCount64()))
            {
                if (expired++ == 0)
                {
                    firstExpired = action.action;
                }
            }
            else
            {
                (void)ExecuteNow(action.action.data(), action.target.data());
            }
            if (_hostActionCompleted)
            {
                _hostActionCompleted(_hostActionContext);
            }
        }
    }
    if (expired != 0)
    {
        std::array<char, kRedXeMaximumLogMessageBytes> message{};
        (void)StringCchPrintfA(message.data(),
                               message.size(),
                               "%u queued input action(s) waited more than %llu ms and were dropped (first \"%s\").",
                               expired,
                               kMaximumQueuedInputAgeMilliseconds,
                               firstExpired.data());
        (void)RedXeHostLog(Interface(), RedXeLogLevelWarning, nullptr, nullptr, "action-expired", message.data());
    }
}

void PluginHost::SetDeviceAccessEnabled(bool enabled) noexcept
{
    _deviceAccessEnabled.store(enabled, std::memory_order_release);
}

bool PluginHost::DeviceAccessEnabled() const noexcept
{
    return _deviceAccessEnabled.load(std::memory_order_acquire);
}

uint32_t PluginHost::StartedServiceCount() const noexcept
{
    uint32_t count = 0;
    for (const ServiceSlot& slot : _services)
    {
        count += slot.state == ServiceSlotState::Started ? 1U : 0U;
    }
    return count;
}

uint32_t PluginHost::RunningDeviceWorkerCount() const noexcept
{
    uint32_t count = 0;
    for (const ServiceSlot& slot : _services)
    {
        count += slot.lane.joinable() ? 1U : 0U;
    }
    return count;
}

IRedXeService* PluginHost::ServiceFor(const char* pluginId) const noexcept
{
    if (! RedXeIsValidMachineId(pluginId))
    {
        return nullptr;
    }
    for (const ServiceSlot& slot : _services)
    {
        if (slot.spec && slot.state == ServiceSlotState::Started && RedXeAsciiEqualsIgnoreCase(slot.spec->pluginId, pluginId))
        {
            return slot.service.get();
        }
    }
    return nullptr;
}

HRESULT PluginHost::CreateService(ServiceSlot& slot, const ServiceSettings& settings) noexcept
{
    if (! slot.spec || slot.service)
    {
        return E_UNEXPECTED;
    }
    ModuleView module{};
    HRESULT result = GetPluginModule(slot.spec->pluginId, RedXePluginCapabilityService, &module);
    if (FAILED(result))
    {
        (void)RedXeHostLog(
            Interface(), RedXeLogLevelError, slot.spec->pluginId, nullptr, "module-map-failed", "catalogued service DLL could not be mapped.", result);
        return result;
    }

    std::array<char, kFactoryConfigurationCapacity> configuration{};
    uint32_t configurationBytes = 0;
    result                      = SerializeServiceConfigurationJson(settings, configuration, configurationBytes);
    if (FAILED(result))
    {
        return result;
    }
    RedXeFactoryOptions options{};
    options.sizeBytes = sizeof(options);
#if defined(_DEBUG)
    options.debugLevel = 1;
#endif
    options.configurationJsonUtf8 = configuration.data();
    options.configurationBytes    = configurationBytes;
    options.backgroundColor       = kRedXeDefaultBackgroundColor;

    void* serviceObject = nullptr;
    result              = module.create(__uuidof(IRedXeService), &options, Interface(), slot.spec->pluginId, &serviceObject);
    if (FAILED(result) || ! serviceObject)
    {
        return FAILED(result) ? result : E_UNEXPECTED;
    }
    slot.service.attach(static_cast<IRedXeService*>(serviceObject));
    (void)slot.service.query_to(slot.worker.put());
    slot.settings = settings.privateConfiguration;
    slot.state    = ServiceSlotState::CreatedStopped;
    return S_OK;
}

HRESULT PluginHost::StartService(ServiceSlot& slot) noexcept
{
    if (! slot.service || slot.state == ServiceSlotState::Empty)
    {
        return E_UNEXPECTED;
    }
    if (slot.state == ServiceSlotState::Started)
    {
        return S_OK;
    }
    if (slot.state == ServiceSlotState::DrainingTombstone || slot.lane.joinable())
    {
        return HRESULT_FROM_WIN32(ERROR_BUSY);
    }
    RedXeServiceStartContext context{};
    context.sizeBytes     = sizeof(context);
    context.flags         = DeviceAccessEnabled() ? RedXeServiceFlagNone : RedXeServiceFlagDeviceAccessDisabled;
    const HRESULT started = slot.service->Start(&context);
    if (FAILED(started))
    {
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelError,
                           slot.spec->pluginId,
                           nullptr,
                           "service-start-failed",
                           "service Start failed; it stays created for a later settings apply.",
                           started);
        return started;
    }
    slot.state = ServiceSlotState::Started;
    (void)RedXeHostLog(Interface(), RedXeLogLevelInfo, slot.spec->pluginId, nullptr, "service-started", "service started.");
    const HRESULT lane = StartDeviceLane(slot);
    if (FAILED(lane))
    {
        (void)RedXeHostLog(
            Interface(), RedXeLogLevelWarning, slot.spec->pluginId, nullptr, "device-lane-failed", "service device lane could not be started.", lane);
    }
    return S_OK;
}

void PluginHost::StopService(ServiceSlot& slot, uint32_t drainMilliseconds) noexcept
{
    const bool wasStarted = slot.state == ServiceSlotState::Started || slot.state == ServiceSlotState::DrainingTombstone;
    if (! StopDeviceLane(slot, drainMilliseconds))
    {
        slot.state = wasStarted ? ServiceSlotState::DrainingTombstone : ServiceSlotState::Empty;
        return;
    }
    if (slot.service && wasStarted)
    {
        const HRESULT stopped = slot.service->Stop();
        (void)RedXeHostLog(Interface(),
                           FAILED(stopped) ? RedXeLogLevelWarning : RedXeLogLevelInfo,
                           slot.spec ? slot.spec->pluginId : nullptr,
                           nullptr,
                           "service-stopped",
                           "service stopped.",
                           stopped);
    }
    slot.state         = ServiceSlotState::Empty;
    slot.startDeferred = false;
    slot.worker.reset();
    slot.service.reset();
    slot.settings = JsonObjectSettings{};
}

HRESULT PluginHost::StartDeviceLane(ServiceSlot& slot) noexcept
{
    if (! slot.worker || slot.lane.joinable())
    {
        return S_FALSE;
    }
    uint32_t running = 0;
    for (const ServiceSlot& candidate : _services)
    {
        running += candidate.lane.joinable() ? 1U : 0U;
    }
    if (running >= kRedXeMaximumDeviceWorkers)
    {
        return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
    }
    slot.stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    slot.wakeEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (! slot.stopEvent || ! slot.wakeEvent)
    {
        const DWORD error = GetLastError();
        slot.wakeEvent.reset();
        slot.stopEvent.reset();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    try
    {
        slot.laneState.store(0, std::memory_order_relaxed);
        slot.lane = std::jthread([this, &slot](std::stop_token) noexcept { DeviceLane(slot); });
    }
    catch (const std::bad_alloc&)
    {
        slot.wakeEvent.reset();
        slot.stopEvent.reset();
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        slot.wakeEvent.reset();
        slot.stopEvent.reset();
        return E_FAIL;
    }
    return S_OK;
}

void PluginHost::DeviceLane(ServiceSlot& slot) noexcept
{
    // WIC, CfgMgr32 notifications, and any other COM the service uses on this lane need an MTA apartment.
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
    const HRESULT result    = slot.worker->RunDeviceWork(slot.stopEvent.get(), slot.wakeEvent.get());
    if (FAILED(result))
    {
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelWarning,
                           slot.spec ? slot.spec->pluginId : nullptr,
                           nullptr,
                           "device-lane-failed",
                           "RunDeviceWork returned a failure.",
                           result);
    }
    if (SUCCEEDED(apartment))
    {
        CoUninitialize();
    }
    // A lane StopDeviceLane gave up on tells the UI thread that the slot can be reaped and the service started again.
    if ((slot.laneState.fetch_or(kLaneReturned, std::memory_order_acq_rel) & kLaneAbandoned) != 0)
    {
        const HWND window = _uiWindow.load(std::memory_order_acquire);
        if (window)
        {
            (void)PostMessageW(window, kServiceLaneMessage, 0, 0);
        }
    }
}

bool PluginHost::StopDeviceLane(ServiceSlot& slot, uint32_t drainMilliseconds) noexcept
{
    if (! slot.lane.joinable())
    {
        slot.wakeEvent.reset();
        slot.stopEvent.reset();
        return true;
    }
    if (slot.stopEvent)
    {
        SetEvent(slot.stopEvent.get());
    }
    const bool alreadyTombstoned = slot.state == ServiceSlotState::DrainingTombstone;
    const DWORD waited           = WaitForSingleObject(slot.lane.native_handle(), alreadyTombstoned ? 0U : drainMilliseconds);
    // A lane that already left RunDeviceWork has only its thread exit left, so joining it does not wait on the
    // plugin; otherwise the same exchange tells it to post kServiceLaneMessage when it returns.
    if (waited == WAIT_OBJECT_0 || (slot.laneState.fetch_or(kLaneAbandoned, std::memory_order_acq_rel) & kLaneReturned) != 0)
    {
        slot.lane.join();
        slot.lane = std::jthread{};
        slot.wakeEvent.reset();
        slot.stopEvent.reset();
        if (alreadyTombstoned)
        {
            slot.state = ServiceSlotState::CreatedStopped;
        }
        slot.laneState.store(0, std::memory_order_release);
        return true;
    }
    if (! alreadyTombstoned)
    {
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelError,
                           slot.spec ? slot.spec->pluginId : nullptr,
                           nullptr,
                           "device-lane-drain-timeout",
                           "device lane did not return within the drain budget.");
        slot.state = ServiceSlotState::DrainingTombstone;
    }
    return false;
}

void PluginHost::LogDeferredStart(ServiceSlot& slot, const AppSettings& settings) noexcept
{
    if (slot.startDeferred || ! FindServiceSettings(settings, slot.spec->pluginId))
    {
        return;
    }
    slot.startDeferred = true;
    (void)RedXeHostLog(Interface(),
                       RedXeLogLevelWarning,
                       slot.spec->pluginId,
                       nullptr,
                       "service-start-deferred",
                       "service starts when its previous device lane returns.",
                       HRESULT_FROM_WIN32(ERROR_BUSY));
}

bool PluginHost::PrepareServiceSlot(size_t index, const AppSettings& settings, HRESULT& first) noexcept
{
    ServiceSlot& slot = _services[index];
    if (! slot.spec)
    {
        slot.spec = &kRedXeBundledServices[index];
    }
    if (slot.state == ServiceSlotState::DrainingTombstone)
    {
        StopService(slot);
        if (slot.state == ServiceSlotState::DrainingTombstone)
        {
            LogDeferredStart(slot, settings);
            if (SUCCEEDED(first))
            {
                first = HRESULT_FROM_WIN32(ERROR_BUSY);
            }
            return false;
        }
    }
    return true;
}

HRESULT PluginHost::StartServices(const AppSettings& settings) noexcept
{
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }
    HRESULT first = S_OK;
    for (size_t index = 0; index < _services.size(); ++index)
    {
        if (! PrepareServiceSlot(index, settings, first))
        {
            continue;
        }
        ServiceSlot& slot                 = _services[index];
        const ServiceSettings* configured = FindServiceSettings(settings, slot.spec->pluginId);
        if (! configured)
        {
            continue;
        }
        HRESULT result = slot.service ? S_OK : CreateService(slot, *configured);
        if (SUCCEEDED(result))
        {
            result = StartService(slot);
        }
        if (FAILED(result) && SUCCEEDED(first))
        {
            first = result;
        }
    }
    return first;
}

HRESULT PluginHost::ApplyServiceSettings(const AppSettings& settings) noexcept
{
    if (_shutdown)
    {
        return E_UNEXPECTED;
    }
    HRESULT first = S_OK;
    for (size_t index = 0; index < _services.size(); ++index)
    {
        if (! PrepareServiceSlot(index, settings, first))
        {
            continue;
        }
        ServiceSlot& slot                 = _services[index];
        const ServiceSettings* configured = FindServiceSettings(settings, slot.spec->pluginId);
        if (! configured)
        {
            if (slot.service)
            {
                StopService(slot);
            }
            continue;
        }
        if (! slot.service)
        {
            HRESULT result = CreateService(slot, *configured);
            if (SUCCEEDED(result))
            {
                result = StartService(slot);
            }
            if (FAILED(result) && SUCCEEDED(first))
            {
                first = result;
            }
            continue;
        }
        if (configured->privateConfiguration == slot.settings && slot.state == ServiceSlotState::Started)
        {
            continue;
        }
        slot.settings  = configured->privateConfiguration;
        HRESULT result = slot.service->ApplySettings(slot.settings.Data(), slot.settings.Bytes());
        if (FAILED(result))
        {
            (void)RedXeHostLog(Interface(),
                               RedXeLogLevelWarning,
                               slot.spec->pluginId,
                               nullptr,
                               "service-settings-rejected",
                               "service rejected its effective settings.",
                               result);
        }
        if (slot.state != ServiceSlotState::Started)
        {
            const HRESULT started = StartService(slot);
            if (SUCCEEDED(result))
            {
                result = started;
            }
        }
        if (FAILED(result) && SUCCEEDED(first))
        {
            first = result;
        }
    }
    return first;
}

void PluginHost::LogRetiredServiceSettings(const AppSettings& settings) noexcept
{
    // A retired service (today builtin.zoom, with or without its v1.0.102 members) still loads; its entry is ignored.
    for (const SettingsText& pluginId : settings.retiredServices)
    {
        (void)RedXeHostLog(Interface(),
                           RedXeLogLevelWarning,
                           pluginId.utf8.data(),
                           nullptr,
                           "service-retired-settings-ignored",
                           "This services entry is no longer needed: the plugin is not a service any more, so the "
                           "entry is ignored and can be deleted.");
    }
}

void PluginHost::PublishHostState(const RedXeHostState& state) noexcept
{
    if (state.sizeBytes != sizeof(RedXeHostState))
    {
        return;
    }
    for (ServiceSlot& slot : _services)
    {
        if (slot.service && slot.state == ServiceSlotState::Started)
        {
            (void)slot.service->OnHostState(&state);
        }
    }
}

void PluginHost::StopServices(uint32_t budgetMilliseconds) noexcept
{
    // Every lane is signalled before the first wait, so the lanes drain together: a lane stuck past its bound never
    // holds back the stop signal of a responsive lane after it. Each lane's wait then gets its own drain bound; a
    // budget (a session end's remaining deadline) also bounds the waits together, so a lane after one that used the
    // budget is waited for only with what is left, by when a responsive lane has already returned.
    for (ServiceSlot& slot : _services)
    {
        if (slot.lane.joinable() && slot.stopEvent)
        {
            SetEvent(slot.stopEvent.get());
        }
    }
    const bool budgeted      = budgetMilliseconds != INFINITE;
    const ULONGLONG deadline = budgeted ? GetTickCount64() + budgetMilliseconds : 0;
    for (size_t index = _services.size(); index > 0; --index)
    {
        StopService(_services[index - 1],
                    budgeted ? TeardownStageMilliseconds(GetTickCount64(), deadline, 0, kRedXeDeviceWorkerDrainMilliseconds)
                             : kRedXeDeviceWorkerDrainMilliseconds);
    }
}

PluginHost::WidgetStatusBinding::~WidgetStatusBinding() noexcept
{
    Reset();
}

PluginHost::WidgetStatusBinding::WidgetStatusBinding(WidgetStatusBinding&& other) noexcept
    : _host(std::exchange(other._host, nullptr)),
      _key(std::exchange(other._key, 0))
{
}

PluginHost::WidgetStatusBinding& PluginHost::WidgetStatusBinding::operator=(WidgetStatusBinding&& other) noexcept
{
    if (this != &other)
    {
        Reset();
        _host = std::exchange(other._host, nullptr);
        _key  = std::exchange(other._key, 0);
    }
    return *this;
}

uint32_t PluginHost::WidgetStatusBinding::Status() const noexcept
{
    return _host ? _host->BoundWidgetStatus(_key) : RedXeWidgetStatusOk;
}

void PluginHost::WidgetStatusBinding::Reset() noexcept
{
    if (_host)
        _host->ReleaseWidgetStatusBinding(_key);
    _host = nullptr;
    _key  = 0;
}

void PluginHost::ResetWidgetStatusSlot(WidgetStatusSlot& slot) noexcept
{
    const uint64_t generation = slot.statusAndGeneration.load(std::memory_order_relaxed) >> 32;
    // Retire at the generation ceiling, rather than allowing an old key to become valid through wraparound.
    slot.statusAndGeneration.store(((std::min)(generation + 1, uint64_t{UINT32_MAX}) << 32) | RedXeWidgetStatusOk, std::memory_order_release);
    slot.instanceId.fill('\0');
    slot.reason.fill(L'\0');
    slot.bindings = 0;
    slot.used     = false;
}

HRESULT PluginHost::BindWidgetStatus(const char* instanceId, WidgetStatusBinding& binding) noexcept
{
    if (_shutdown)
        return E_UNEXPECTED;
    if (! RedXeIsValidMachineId(instanceId))
        return E_INVALIDARG;
    binding.Reset();
    const auto guard = wil::AcquireSRWLockExclusive(&_widgetStatusLock);
    size_t slotIndex = _widgetStatus.size();
    size_t freeIndex = _widgetStatus.size();
    for (size_t index = 0; index < _widgetStatus.size(); ++index)
    {
        auto& slot = _widgetStatus[index];
        if (slot.used && RedXeAsciiEqualsIgnoreCase(slot.instanceId.data(), instanceId))
        {
            slotIndex = index;
            break;
        }
        if (! slot.used && freeIndex == _widgetStatus.size() && (slot.statusAndGeneration.load(std::memory_order_relaxed) >> 32) != UINT32_MAX)
            freeIndex = index;
    }
    if (slotIndex == _widgetStatus.size())
    {
        slotIndex = freeIndex;
        if (slotIndex == _widgetStatus.size())
            return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
        auto& slot = _widgetStatus[slotIndex];
        ResetWidgetStatusSlot(slot);
        slot.used = true;
        (void)StringCchCopyNA(slot.instanceId.data(), slot.instanceId.size(), instanceId, slot.instanceId.size() - 1);
    }
    auto& slot = _widgetStatus[slotIndex];
    if (slot.bindings == UINT32_MAX)
        return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
    ++slot.bindings;
    binding._host = this;
    binding._key  = (slot.statusAndGeneration.load(std::memory_order_relaxed) & 0xFFFFFFFF00000000ULL) | static_cast<uint32_t>(slotIndex + 1);
    return S_OK;
}

uint32_t PluginHost::BoundWidgetStatus(uint64_t key) const noexcept
{
    const uint32_t encodedIndex = static_cast<uint32_t>(key);
    if (encodedIndex == 0 || encodedIndex > _widgetStatus.size())
        return RedXeWidgetStatusOk;
    const uint64_t state = _widgetStatus[encodedIndex - 1].statusAndGeneration.load(std::memory_order_acquire);
    return (state >> 32) == (key >> 32) ? static_cast<uint32_t>(state) : RedXeWidgetStatusOk;
}

void PluginHost::ReleaseWidgetStatusBinding(uint64_t key) noexcept
{
    std::array<char, kMaximumWidgetStatusIdBytes> releasedId{};
    {
        const auto guard            = wil::AcquireSRWLockExclusive(&_widgetStatusLock);
        const uint32_t encodedIndex = static_cast<uint32_t>(key);
        if (encodedIndex == 0 || encodedIndex > _widgetStatus.size())
            return;
        auto& slot = _widgetStatus[encodedIndex - 1];
        if ((slot.statusAndGeneration.load(std::memory_order_relaxed) >> 32) != (key >> 32) || slot.bindings == 0)
            return;
        if (--slot.bindings == 0)
            releasedId = slot.instanceId;
    }
    if (releasedId[0] != '\0')
        ClearWidgetStatus(releasedId.data());
}

HRESULT PluginHost::ReportWidgetStatus(const char* instanceId, const RedXeWidgetStatusReport* report) noexcept
{
    if (! RedXeIsValidMachineId(instanceId) || ! report || report->sizeBytes != sizeof(RedXeWidgetStatusReport) ||
        report->status > RedXeWidgetStatusUnavailable)
    {
        return E_INVALIDARG;
    }

    std::array<wchar_t, kMaximumWidgetStatusReasonCharacters> reason{};
    if (report->reason)
    {
        // The reason pointer is borrowed only for this call, so copy it into bounded host storage before returning.
        (void)StringCchCopyNW(reason.data(), reason.size(), report->reason, reason.size() - 1);
    }

    bool changed = false;
    AcquireSRWLockExclusive(&_widgetStatusLock);
    WidgetStatusSlot* slot = nullptr;
    WidgetStatusSlot* free = nullptr;
    for (WidgetStatusSlot& candidate : _widgetStatus)
    {
        if (candidate.used && RedXeAsciiEqualsIgnoreCase(candidate.instanceId.data(), instanceId))
        {
            slot = &candidate;
            break;
        }
        if (! candidate.used && ! free && (candidate.statusAndGeneration.load(std::memory_order_relaxed) >> 32) != UINT32_MAX)
        {
            free = &candidate;
        }
    }
    if (! slot)
    {
        slot = free;
        if (slot)
        {
            ResetWidgetStatusSlot(*slot);
            slot->used = true;
            (void)StringCchCopyNA(slot->instanceId.data(), slot->instanceId.size(), instanceId, slot->instanceId.size() - 1);
        }
    }
    if (slot)
    {
        const uint64_t state = slot->statusAndGeneration.load(std::memory_order_relaxed);
        changed              = static_cast<uint32_t>(state) != report->status || std::wcsncmp(slot->reason.data(), reason.data(), reason.size()) != 0;
        slot->statusAndGeneration.store((state & 0xFFFFFFFF00000000ULL) | report->status, std::memory_order_release);
        slot->reason = reason;
    }
    ReleaseSRWLockExclusive(&_widgetStatusLock);

    if (! slot)
    {
        return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
    }
    if (changed)
    {
        RequestUiInvalidate();
    }
    return S_OK;
}

uint32_t PluginHost::WidgetStatus(const char* instanceId) const noexcept
{
    if (! instanceId || instanceId[0] == '\0')
    {
        return RedXeWidgetStatusOk;
    }
    uint32_t status = RedXeWidgetStatusOk;
    AcquireSRWLockShared(&_widgetStatusLock);
    for (const WidgetStatusSlot& candidate : _widgetStatus)
    {
        if (candidate.used && RedXeAsciiEqualsIgnoreCase(candidate.instanceId.data(), instanceId))
        {
            status = static_cast<uint32_t>(candidate.statusAndGeneration.load(std::memory_order_relaxed));
            break;
        }
    }
    ReleaseSRWLockShared(&_widgetStatusLock);
    return status;
}

bool PluginHost::WidgetStatusReason(const char* instanceId, wchar_t* text, size_t capacity) const noexcept
{
    if (! instanceId || instanceId[0] == '\0' || ! text || capacity == 0)
    {
        return false;
    }
    text[0]    = L'\0';
    bool found = false;
    AcquireSRWLockShared(&_widgetStatusLock);
    for (const WidgetStatusSlot& candidate : _widgetStatus)
    {
        if (candidate.used && RedXeAsciiEqualsIgnoreCase(candidate.instanceId.data(), instanceId))
        {
            found = candidate.reason[0] != L'\0' && SUCCEEDED(StringCchCopyNW(text, capacity, candidate.reason.data(), capacity - 1));
            break;
        }
    }
    ReleaseSRWLockShared(&_widgetStatusLock);
    return found;
}

void PluginHost::ClearWidgetStatus(const char* instanceId) noexcept
{
    if (! instanceId || instanceId[0] == '\0')
    {
        return;
    }
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_widgetStatusLock);
        for (WidgetStatusSlot& candidate : _widgetStatus)
        {
            if (candidate.used && RedXeAsciiEqualsIgnoreCase(candidate.instanceId.data(), instanceId))
            {
                // A replacement widget with this ID is already staged; its status and queued settings survive.
                if (candidate.bindings != 0)
                    return;
                ResetWidgetStatusSlot(candidate);
                break;
            }
        }
    }
    const auto guard = wil::AcquireSRWLockExclusive(&_pendingSettingsLock);
    for (auto& pending : _pendingSettings)
        if (pending && RedXeAsciiEqualsIgnoreCase(pending->instanceId.data(), instanceId))
            pending.reset();
}

HRESULT PluginHost::GetDataSets(size_t providerIndex, const RedXeDataSetDescriptor** descriptors, uint32_t* count) noexcept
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
    const auto guard = wil::AcquireSRWLockShared(&_subscriptionLock);
    if (_dataServiceStopping || providerIndex >= _providerCount || ! _providers[providerIndex].source)
    {
        return E_UNEXPECTED;
    }
    *descriptors = _providers[providerIndex].descriptors;
    *count       = _providers[providerIndex].descriptorCount;
    return S_OK;
}

HRESULT PluginHost::EnsureWorker() noexcept
{
    const auto guard = wil::AcquireSRWLockExclusive(&_subscriptionLock);
    if (_dataServiceStopping)
        return E_UNEXPECTED;
    if (_worker.joinable())
    {
        return S_OK;
    }

    _stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    _changeEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (! _stopEvent || ! _changeEvent)
    {
        const DWORD error = GetLastError();
        _changeEvent.reset();
        _stopEvent.reset();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    try
    {
        _worker = std::jthread([this](std::stop_token) noexcept { Worker(); });
    }
    catch (const std::bad_alloc&)
    {
        _changeEvent.reset();
        _stopEvent.reset();
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        _changeEvent.reset();
        _stopEvent.reset();
        return E_FAIL;
    }
    return S_OK;
}

HRESULT PluginHost::Subscribe(size_t providerIndex,
                              const RedXeDataSubscriptionOptions* options,
                              IRedXeDataSink* sink,
                              IRedXeDataSubscription** subscription) noexcept
{
    if (subscription)
    {
        *subscription = nullptr;
    }
    if (! subscription || ! sink)
    {
        return E_POINTER;
    }
    if (! options || options->sizeBytes != sizeof(RedXeDataSubscriptionOptions) || ! RedXeIsValidMachineId(options->dataSetId) ||
        options->requestedIntervalMilliseconds == 0 || options->requestedIntervalMilliseconds > kMaximumSubscriptionIntervalMilliseconds)
    {
        return E_INVALIDARG;
    }

    size_t dataSetIndex           = 0;
    uint32_t intervalMilliseconds = 0;
    {
        const auto guard = wil::AcquireSRWLockShared(&_subscriptionLock);
        if (_dataServiceStopping)
            return E_UNEXPECTED;
        if (providerIndex >= _providerCount || ! _providers[providerIndex].source)
            return E_INVALIDARG;
        const ProviderRuntime& runtime = _providers[providerIndex];
        dataSetIndex                   = runtime.descriptorCount;
        for (size_t index = 0; index < runtime.descriptorCount; ++index)
        {
            if (RedXeAsciiEqualsIgnoreCase(runtime.descriptors[index].dataSetId, options->dataSetId))
            {
                dataSetIndex         = index;
                intervalMilliseconds = std::max(options->requestedIntervalMilliseconds, runtime.descriptors[index].recommendedIntervalMilliseconds);
                break;
            }
        }
        if (dataSetIndex == runtime.descriptorCount)
            return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    HRESULT result = EnsureWorker();
    if (FAILED(result))
    {
        return result;
    }

    wil::com_ptr_nothrow<IRedXeDataSink> sinkOwner;
    result = sink->QueryInterface(__uuidof(IRedXeDataSink), reinterpret_cast<void**>(sinkOwner.put()));
    if (FAILED(result))
    {
        return result;
    }

    AcquireSRWLockExclusive(&_subscriptionLock);
    if (_dataServiceStopping || providerIndex >= _providerCount || ! _providers[providerIndex].source ||
        dataSetIndex >= _providers[providerIndex].descriptorCount)
    {
        ReleaseSRWLockExclusive(&_subscriptionLock);
        return E_UNEXPECTED;
    }
    size_t index = _subscriptions.size();
    for (size_t candidate = 0; candidate < _subscriptions.size(); ++candidate)
    {
        if (! _subscriptions[candidate].sink)
        {
            index = candidate;
            break;
        }
    }
    if (index == _subscriptions.size())
    {
        ReleaseSRWLockExclusive(&_subscriptionLock);
        return HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
    }

    uint64_t token = _nextToken++;
    if (token == 0)
    {
        token = _nextToken++;
    }
    auto* created = new (std::nothrow) Subscription(*this, index, token);
    if (! created)
    {
        ReleaseSRWLockExclusive(&_subscriptionLock);
        return E_OUTOFMEMORY;
    }

    SubscriptionSlot& slot    = _subscriptions[index];
    slot.sink                 = std::move(sinkOwner);
    slot.token                = token;
    slot.providerIndex        = providerIndex;
    slot.dataSetIndex         = dataSetIndex;
    slot.intervalMilliseconds = intervalMilliseconds;
    slot.active               = false;
    SetEvent(_changeEvent.get());
    ReleaseSRWLockExclusive(&_subscriptionLock);

    *subscription = static_cast<IRedXeDataSubscription*>(created);
    return S_OK;
}

HRESULT PluginHost::SetSubscriptionActive(size_t index, uint64_t token, bool active) noexcept
{
    AcquireSRWLockExclusive(&_subscriptionLock);
    if (_dataServiceStopping || index >= _subscriptions.size() || ! _subscriptions[index].sink || _subscriptions[index].token != token ||
        _subscriptions[index].removing)
    {
        ReleaseSRWLockExclusive(&_subscriptionLock);
        return E_UNEXPECTED;
    }
    const bool changed           = _subscriptions[index].active != active;
    _subscriptions[index].active = active;
    while (! active && _subscriptions[index].token == token && _subscriptions[index].inFlight != 0)
    {
        SleepConditionVariableSRW(&_subscriptionDrained, &_subscriptionLock, INFINITE, 0);
    }
    if (changed && _changeEvent)
    {
        SetEvent(_changeEvent.get());
    }
    ReleaseSRWLockExclusive(&_subscriptionLock);
    return S_OK;
}

void PluginHost::RemoveSubscription(size_t index, uint64_t token) noexcept
{
    wil::com_ptr_nothrow<IRedXeDataSink> sink;
    AcquireSRWLockExclusive(&_subscriptionLock);
    if (index < _subscriptions.size() && _subscriptions[index].token == token)
    {
        _subscriptions[index].active   = false;
        _subscriptions[index].removing = true;
        while (_subscriptions[index].inFlight != 0)
        {
            SleepConditionVariableSRW(&_subscriptionDrained, &_subscriptionLock, INFINITE, 0);
        }
        sink                  = std::move(_subscriptions[index].sink);
        _subscriptions[index] = SubscriptionSlot{};
    }
    ReleaseSRWLockExclusive(&_subscriptionLock);
    sink.reset();
    RequestDataSourceTrim();
}

void PluginHost::Deliver(size_t providerIndex, size_t dataSetIndex, const RedXeDataSnapshot* snapshot) noexcept
{
    if (! snapshot)
    {
        return;
    }
    // Reserve deliveries under the lock so deactivation/release also drains callbacks already copied out but not
    // yet entered. Slot reuse is forbidden until every reserved reference has been released.
    std::array<wil::com_ptr_nothrow<IRedXeDataSink>, kMaximumSubscriptions> sinks{};
    std::array<size_t, kMaximumSubscriptions> slots{};
    size_t sinkCount = 0;
    AcquireSRWLockExclusive(&_subscriptionLock);
    for (size_t slotIndex = 0; slotIndex < _subscriptions.size(); ++slotIndex)
    {
        SubscriptionSlot& slot = _subscriptions[slotIndex];
        if (slot.sink && slot.active && slot.providerIndex == providerIndex && slot.dataSetIndex == dataSetIndex && sinkCount < sinks.size())
        {
            sinks[sinkCount] = slot.sink;
            slots[sinkCount] = slotIndex;
            ++slot.inFlight;
            ++sinkCount;
        }
    }
    ReleaseSRWLockExclusive(&_subscriptionLock);

    bool delivered = false;
    for (size_t index = 0; index < sinkCount; ++index)
    {
        if (sinks[index])
        {
            (void)sinks[index]->OnDataSnapshot(snapshot);
            sinks[index].reset();
            AcquireSRWLockExclusive(&_subscriptionLock);
            --_subscriptions[slots[index]].inFlight;
            WakeAllConditionVariable(&_subscriptionDrained);
            ReleaseSRWLockExclusive(&_subscriptionLock);
            delivered = true;
        }
    }
    if (delivered)
    {
        RequestUiInvalidate();
    }
}

void PluginHost::RequestDataSourceTrim() noexcept
{
    bool trimHere = false;
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_subscriptionLock);
        if (_dataServiceStopping)
            return;
        _dataSourcesNeedTrim = true;
        if (_changeEvent)
            SetEvent(_changeEvent.get());
        else
            trimHere = true;
    }
    // Before the first subscription/worker there can be no collection or borrowed callback storage.
    if (trimHere)
        TrimIdleDataSources();
}

void PluginHost::TrimIdleDataSources(bool onAcquisitionWorker) noexcept
{
    {
        const auto guard = wil::AcquireSRWLockExclusive(&_subscriptionLock);
        if (_dataServiceStopping || ! _dataSourcesNeedTrim)
            return;
        // EnsureWorker may have started between the request and this lock. Only that worker may then reclaim.
        if (! onAcquisitionWorker && _changeEvent)
        {
            SetEvent(_changeEvent.get());
            return;
        }
        _dataSourcesNeedTrim = false;
    }
    for (size_t index = 0; index < _providers.size(); ++index)
    {
        wil::com_ptr_nothrow<IRedXeDataSource> retired;
        std::unique_ptr<DataSetRuntime[]> retiredDataSets;
        {
            const auto guard = wil::AcquireSRWLockExclusive(&_subscriptionLock);
            if (index >= _providerCount)
                break;
            auto& runtime = _providers[index];
            if (! runtime.source || ! runtime.provider || ! static_cast<DataProvider*>(runtime.provider.get())->HasOnlyHostReference())
                continue;
            const bool subscribed = std::any_of(_subscriptions.begin(), _subscriptions.end(), [index](const SubscriptionSlot& slot) noexcept {
                return slot.sink && slot.providerIndex == index;
            });
            // Inactive and removing subscriptions are leases too. A removing slot keeps its sink until every
            // reserved callback has drained. Worker reclamation runs only after its collection/delivery pass.
            if (subscribed)
                continue;
            retired                 = std::move(runtime.source);
            runtime.descriptors     = nullptr;
            runtime.descriptorCount = 0;
            retiredDataSets         = std::move(runtime.dataSets);
        }
        // Source cleanup (PDH, IP Helper, device handles) may drain its own native callbacks. Never hold the registry
        // lock during that cleanup. The fixed facade and module image remain, so a revisit preserves COM identity.
        retiredDataSets.reset();
        retired.reset();
    }
}

void PluginHost::Worker() noexcept
{
    HANDLE handles[] = {_stopEvent.get(), _changeEvent.get()};
    for (;;)
    {
        AcquireSRWLockExclusive(&_subscriptionLock);
        const size_t providerCount = _providerCount;
        for (size_t providerIndex = 0; providerIndex < providerCount; ++providerIndex)
        {
            ProviderRuntime& provider = _providers[providerIndex];
            for (size_t dataSetIndex = 0; dataSetIndex < provider.descriptorCount; ++dataSetIndex)
            {
                provider.dataSets[dataSetIndex].active                     = false;
                provider.dataSets[dataSetIndex].activeIntervalMilliseconds = kMaximumSubscriptionIntervalMilliseconds;
            }
        }
        for (const SubscriptionSlot& slot : _subscriptions)
        {
            if (! slot.sink || ! slot.active || slot.providerIndex >= providerCount || slot.dataSetIndex >= _providers[slot.providerIndex].descriptorCount)
            {
                continue;
            }
            DataSetRuntime& dataSet            = _providers[slot.providerIndex].dataSets[slot.dataSetIndex];
            dataSet.active                     = true;
            dataSet.activeIntervalMilliseconds = std::min(dataSet.activeIntervalMilliseconds, slot.intervalMilliseconds);
        }
        ReleaseSRWLockExclusive(&_subscriptionLock);

        const uint64_t now = GetTickCount64();
        for (size_t providerIndex = 0; providerIndex < providerCount; ++providerIndex)
        {
            ProviderRuntime& provider = _providers[providerIndex];
            std::array<const char*, RedXeDataCollectMaximumDataSets> dueIds{};
            std::array<uint32_t, RedXeDataCollectMaximumDataSets> dueIndices{};
            std::array<uint32_t, RedXeDataCollectMaximumDataSets> dueIntervals{};
            wil::com_ptr_nothrow<IRedXeDataSource> source;
            uint32_t dueCount = 0;
            {
                const auto guard = wil::AcquireSRWLockExclusive(&_subscriptionLock);
                for (size_t dataSetIndex = 0; dataSetIndex < provider.descriptorCount; ++dataSetIndex)
                {
                    DataSetRuntime& dataSet = provider.dataSets[dataSetIndex];
                    if (! dataSet.active)
                    {
                        dataSet.due = 0;
                        continue;
                    }
                    if ((dataSet.due == 0 || now >= dataSet.due) && dueCount < RedXeDataCollectMaximumDataSets && dataSet.descriptor &&
                        dataSet.descriptor->dataSetId)
                    {
                        dueIds[dueCount]     = dataSet.descriptor->dataSetId;
                        dueIndices[dueCount] = static_cast<uint32_t>(dataSetIndex);
                        ++dueCount;
                    }
                }
                if (dueCount != 0)
                    source = provider.source;
            }
            if (dueCount == 0)
            {
                continue;
            }
            SortDueDataSets(dueIds, dueIndices, dueCount);
            {
                const auto guard = wil::AcquireSRWLockShared(&_subscriptionLock);
                for (uint32_t index = 0; index < dueCount; ++index)
                    dueIntervals[index] = provider.dataSets[dueIndices[index]].activeIntervalMilliseconds;
            }
            const RedXeDataCollectRequest request{
                sizeof(RedXeDataCollectRequest),
                dueIds.data(),
                dueCount,
            };
            const RedXeDataCollectResult* collectResult = nullptr;
            if (source && SUCCEEDED(source->CollectSnapshots(&request, &collectResult)) && CollectResultMatchesRequest(request, collectResult))
            {
                for (uint32_t index = 0; index < dueCount; ++index)
                {
                    Deliver(providerIndex, dueIndices[index], collectResult->snapshots[index]);
                }
            }
            const uint64_t afterCollection = GetTickCount64();
            {
                const auto guard = wil::AcquireSRWLockExclusive(&_subscriptionLock);
                for (uint32_t index = 0; index < dueCount; ++index)
                    provider.dataSets[dueIndices[index]].due = afterCollection + dueIntervals[index];
            }
        }

        DWORD timeout                  = INFINITE;
        const uint64_t afterCollection = GetTickCount64();
        {
            const auto guard = wil::AcquireSRWLockShared(&_subscriptionLock);
            for (size_t providerIndex = 0; providerIndex < providerCount; ++providerIndex)
            {
                ProviderRuntime& provider = _providers[providerIndex];
                for (size_t dataSetIndex = 0; dataSetIndex < provider.descriptorCount; ++dataSetIndex)
                {
                    const DataSetRuntime& dataSet = provider.dataSets[dataSetIndex];
                    if (dataSet.active)
                        timeout = std::min(timeout, WaitMilliseconds(afterCollection, dataSet.due));
                }
            }
        }

        TrimIdleDataSources(true);

        const DWORD waitResult = WaitForMultipleObjects(2, handles, FALSE, timeout);
        if (waitResult == WAIT_OBJECT_0)
        {
            return;
        }
        if (waitResult == WAIT_OBJECT_0 + 1)
        {
            AcquireSRWLockExclusive(&_subscriptionLock);
            for (size_t providerIndex = 0; providerIndex < _providerCount; ++providerIndex)
            {
                ProviderRuntime& provider = _providers[providerIndex];
                for (size_t dataSetIndex = 0; dataSetIndex < provider.descriptorCount; ++dataSetIndex)
                {
                    provider.dataSets[dataSetIndex].due = 0;
                }
            }
            ReleaseSRWLockExclusive(&_subscriptionLock);
            continue;
        }
        if (waitResult != WAIT_TIMEOUT)
        {
            return;
        }
    }
}

void PluginHost::StopDataService() noexcept
{
    {
        const auto guard     = wil::AcquireSRWLockExclusive(&_subscriptionLock);
        _dataServiceStopping = true;
        if (_stopEvent)
            SetEvent(_stopEvent.get());
    }
    if (_worker.joinable())
    {
        _worker.join();
    }
    _worker = std::jthread{};

    for (size_t index = 0; index < _subscriptions.size(); ++index)
    {
        wil::com_ptr_nothrow<IRedXeDataSink> sink;
        {
            const auto guard      = wil::AcquireSRWLockExclusive(&_subscriptionLock);
            sink                  = std::move(_subscriptions[index].sink);
            _subscriptions[index] = SubscriptionSlot{};
        }
        sink.reset();
    }
    for (size_t index = _providerCount; index > 0; --index)
    {
        ProviderRuntime retired{};
        {
            const auto guard      = wil::AcquireSRWLockExclusive(&_subscriptionLock);
            retired               = std::move(_providers[index - 1]);
            _providers[index - 1] = ProviderRuntime{};
        }
        retired.provider.reset();
        retired.source.reset();
    }
    const auto guard     = wil::AcquireSRWLockExclusive(&_subscriptionLock);
    _providerCount       = 0;
    _dataSourcesNeedTrim = false;
    _changeEvent.reset();
    _stopEvent.reset();
}

void PluginHost::SetNetworkAccessEnabled(bool enabled) noexcept
{
    _networkAccessEnabled.store(enabled, std::memory_order_release);
    if (enabled)
    {
        return;
    }

    AcquireSRWLockExclusive(&_networkLock);
    bool anyInFlight = false;
    for (NetworkSlot& slot : _networkSlots)
    {
        slot.due = 0;
        if (slot.state == NetworkSlotState::Scheduled)
        {
            slot.state = NetworkSlotState::Inactive;
        }
        else if (slot.state == NetworkSlotState::InFlight || slot.state == NetworkSlotState::Cancelling)
        {
            slot.state  = NetworkSlotState::Cancelling;
            anyInFlight = true;
        }
    }
    if (anyInFlight && _networkCancelEvent)
    {
        SetEvent(_networkCancelEvent.get());
    }
    const auto isBusy = [this]() noexcept
    {
        for (const NetworkSlot& slot : _networkSlots)
        {
            if (slot.state == NetworkSlotState::InFlight || slot.state == NetworkSlotState::Cancelling)
            {
                return true;
            }
        }
        return false;
    };
    while (isBusy())
    {
        (void)SleepConditionVariableSRW(&_networkIdleCv, &_networkLock, INFINITE, 0);
    }
    ReleaseSRWLockExclusive(&_networkLock);
    JoinNetworkWorker();
}

bool PluginHost::NetworkAccessEnabled() const noexcept
{
    return _networkAccessEnabled.load(std::memory_order_acquire);
}

bool PluginHost::NetworkWorkerRunning() const noexcept
{
    return _networkWorker.joinable();
}

HRESULT PluginHost::RegisterNetworkWidget(IRedXeNetworkWidget* widget) noexcept
{
    if (! widget)
    {
        return E_POINTER;
    }

    AcquireSRWLockExclusive(&_networkLock);
    size_t empty = kMaximumNetworkWidgets;
    for (size_t index = 0; index < kMaximumNetworkWidgets; ++index)
    {
        NetworkSlot& slot = _networkSlots[index];
        if (slot.widget.get() == widget)
        {
            ReleaseSRWLockExclusive(&_networkLock);
            return S_OK;
        }
        if (slot.state == NetworkSlotState::Empty && empty == kMaximumNetworkWidgets)
        {
            empty = index;
        }
    }
    if (empty == kMaximumNetworkWidgets)
    {
        ReleaseSRWLockExclusive(&_networkLock);
        return HRESULT_FROM_WIN32(ERROR_BUSY);
    }
    _networkSlots[empty].widget = widget;
    _networkSlots[empty].due    = 0;
    _networkSlots[empty].state  = NetworkSlotState::Inactive;
    ReleaseSRWLockExclusive(&_networkLock);
    return S_OK;
}

void PluginHost::UnregisterNetworkWidget(IRedXeNetworkWidget* widget) noexcept
{
    if (! widget)
    {
        return;
    }
    SetNetworkWidgetActive(widget, false);
    wil::com_ptr_nothrow<IRedXeNetworkWidget> retired;
    AcquireSRWLockExclusive(&_networkLock);
    for (NetworkSlot& slot : _networkSlots)
    {
        if (slot.widget.get() == widget)
        {
            retired = std::move(slot.widget);
            slot    = NetworkSlot{};
            break;
        }
    }
    ReleaseSRWLockExclusive(&_networkLock);
}

void PluginHost::SetNetworkWidgetActive(IRedXeNetworkWidget* widget, bool active) noexcept
{
    if (! widget)
    {
        return;
    }

    AcquireSRWLockExclusive(&_networkLock);
    NetworkSlot* selected = nullptr;
    for (NetworkSlot& slot : _networkSlots)
    {
        if (slot.widget.get() == widget)
        {
            selected = &slot;
            break;
        }
    }
    if (! selected)
    {
        ReleaseSRWLockExclusive(&_networkLock);
        return;
    }

    if (active)
    {
        const bool allow = _networkAccessEnabled.load(std::memory_order_acquire);
        selected->due    = 0;
        if (selected->state == NetworkSlotState::InFlight || selected->state == NetworkSlotState::Cancelling)
        {
            selected->state = allow ? NetworkSlotState::InFlight : NetworkSlotState::Cancelling;
        }
        else
        {
            selected->state = allow ? NetworkSlotState::Scheduled : NetworkSlotState::Inactive;
        }
        ReleaseSRWLockExclusive(&_networkLock);
        if (allow && SUCCEEDED(EnsureNetworkWorker()) && _networkWakeEvent)
        {
            SetEvent(_networkWakeEvent.get());
        }
        return;
    }

    selected->due = 0;
    if (selected->state == NetworkSlotState::Scheduled)
    {
        selected->state = NetworkSlotState::Inactive;
    }
    else if (selected->state == NetworkSlotState::InFlight || selected->state == NetworkSlotState::Cancelling)
    {
        selected->state = NetworkSlotState::Cancelling;
        if (_networkCancelEvent)
        {
            SetEvent(_networkCancelEvent.get());
        }
        while (selected->state == NetworkSlotState::InFlight || selected->state == NetworkSlotState::Cancelling)
        {
            (void)SleepConditionVariableSRW(&_networkIdleCv, &_networkLock, INFINITE, 0);
        }
    }
    ReleaseSRWLockExclusive(&_networkLock);
}

HRESULT PluginHost::EnsureNetworkWorker() noexcept
{
    if (! _networkAccessEnabled.load(std::memory_order_acquire))
    {
        return HRESULT_FROM_WIN32(ERROR_NETWORK_UNREACHABLE);
    }
    if (_networkWorker.joinable())
    {
        return S_OK;
    }

    _networkStopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    _networkWakeEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    _networkCancelEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (! _networkStopEvent || ! _networkWakeEvent || ! _networkCancelEvent)
    {
        const DWORD error = GetLastError();
        _networkCancelEvent.reset();
        _networkWakeEvent.reset();
        _networkStopEvent.reset();
        return error != ERROR_SUCCESS ? HRESULT_FROM_WIN32(error) : E_FAIL;
    }
    try
    {
        _networkWorker = std::jthread([this](std::stop_token) noexcept { NetworkWorker(); });
    }
    catch (const std::bad_alloc&)
    {
        _networkCancelEvent.reset();
        _networkWakeEvent.reset();
        _networkStopEvent.reset();
        return E_OUTOFMEMORY;
    }
    catch (...)
    {
        _networkCancelEvent.reset();
        _networkWakeEvent.reset();
        _networkStopEvent.reset();
        return E_FAIL;
    }
    return S_OK;
}

void PluginHost::NetworkWorker() noexcept
{
    HANDLE handles[] = {_networkStopEvent.get(), _networkWakeEvent.get()};
    for (;;)
    {
        DWORD timeout      = INFINITE;
        const uint64_t now = GetTickCount64();
        AcquireSRWLockExclusive(&_networkLock);
        for (const NetworkSlot& slot : _networkSlots)
        {
            if (slot.widget && slot.state == NetworkSlotState::Scheduled)
            {
                timeout = std::min(timeout, WaitMilliseconds(now, slot.due));
            }
        }
        ReleaseSRWLockExclusive(&_networkLock);

        const DWORD waitResult = WaitForMultipleObjects(2, handles, FALSE, timeout);
        if (waitResult == WAIT_OBJECT_0)
        {
            return;
        }
        if (waitResult != WAIT_OBJECT_0 + 1 && waitResult != WAIT_TIMEOUT)
        {
            return;
        }

        AcquireSRWLockExclusive(&_networkLock);
        if (_networkStopEvent && WaitForSingleObject(_networkStopEvent.get(), 0) == WAIT_OBJECT_0)
        {
            ReleaseSRWLockExclusive(&_networkLock);
            return;
        }
        const uint64_t afterWait      = GetTickCount64();
        NetworkSlot* dueSlot          = nullptr;
        IRedXeNetworkWidget* borrowed = nullptr;
        for (NetworkSlot& slot : _networkSlots)
        {
            if (! slot.widget || slot.state != NetworkSlotState::Scheduled)
            {
                continue;
            }
            if (slot.due == 0 || afterWait >= slot.due)
            {
                dueSlot = &slot;
                break;
            }
        }
        if (dueSlot)
        {
            dueSlot->state = NetworkSlotState::InFlight;
            borrowed       = dueSlot->widget.get();
            if (_networkCancelEvent)
            {
                ResetEvent(_networkCancelEvent.get());
            }
        }
        ReleaseSRWLockExclusive(&_networkLock);
        if (! borrowed)
        {
            continue;
        }

        uint32_t delayMilliseconds = 0;
        const HRESULT result       = borrowed->RunNetworkWork(_networkCancelEvent.get(), &delayMilliseconds);
        AcquireSRWLockExclusive(&_networkLock);
        if (dueSlot->state == NetworkSlotState::Cancelling || ! _networkAccessEnabled.load(std::memory_order_acquire) || result == S_FALSE)
        {
            dueSlot->state = NetworkSlotState::Inactive;
            dueSlot->due   = 0;
        }
        else if (result == S_OK && delayMilliseconds >= 1 && delayMilliseconds <= kRedXeMaximumScheduledFrameDelayMilliseconds)
        {
            dueSlot->state = NetworkSlotState::Scheduled;
            dueSlot->due   = GetTickCount64() + delayMilliseconds;
        }
        else
        {
            dueSlot->state = NetworkSlotState::Scheduled;
            dueSlot->due   = GetTickCount64() + 60'000ULL;
        }
        WakeAllConditionVariable(&_networkIdleCv);
        ReleaseSRWLockExclusive(&_networkLock);
    }
}

void PluginHost::JoinNetworkWorker() noexcept
{
    if (_networkStopEvent)
    {
        SetEvent(_networkStopEvent.get());
    }
    if (_networkWorker.joinable())
    {
        _networkWorker.join();
    }
    _networkWorker = std::jthread{};
    AcquireSRWLockExclusive(&_networkLock);
    for (NetworkSlot& slot : _networkSlots)
    {
        if (slot.state == NetworkSlotState::InFlight || slot.state == NetworkSlotState::Cancelling)
        {
            slot.state = NetworkSlotState::Inactive;
        }
    }
    WakeAllConditionVariable(&_networkIdleCv);
    ReleaseSRWLockExclusive(&_networkLock);
    _networkCancelEvent.reset();
    _networkWakeEvent.reset();
    _networkStopEvent.reset();
}

void PluginHost::StopNetworkService() noexcept
{
    AcquireSRWLockExclusive(&_networkLock);
    bool anyInFlight = false;
    for (NetworkSlot& slot : _networkSlots)
    {
        if (slot.state == NetworkSlotState::Scheduled)
        {
            slot.state = NetworkSlotState::Inactive;
        }
        else if (slot.state == NetworkSlotState::InFlight || slot.state == NetworkSlotState::Cancelling)
        {
            slot.state  = NetworkSlotState::Cancelling;
            anyInFlight = true;
        }
    }
    if (anyInFlight && _networkCancelEvent)
    {
        SetEvent(_networkCancelEvent.get());
    }
    const auto isBusy = [this]() noexcept
    {
        for (const NetworkSlot& slot : _networkSlots)
        {
            if (slot.state == NetworkSlotState::InFlight || slot.state == NetworkSlotState::Cancelling)
            {
                return true;
            }
        }
        return false;
    };
    while (isBusy())
    {
        (void)SleepConditionVariableSRW(&_networkIdleCv, &_networkLock, INFINITE, 0);
    }
    ReleaseSRWLockExclusive(&_networkLock);
    JoinNetworkWorker();

    std::array<wil::com_ptr_nothrow<IRedXeNetworkWidget>, kMaximumNetworkWidgets> retired;
    AcquireSRWLockExclusive(&_networkLock);
    for (size_t index = 0; index < _networkSlots.size(); ++index)
    {
        retired[index]       = std::move(_networkSlots[index].widget);
        _networkSlots[index] = NetworkSlot{};
    }
    ReleaseSRWLockExclusive(&_networkLock);
}

void PluginHost::ShutdownModules() noexcept
{
    for (size_t index = _modules.size(); index > 0; --index)
    {
        ModuleSlot& slot = _modules[index - 1];
        if (slot.module && slot.shutdown)
        {
            slot.shutdown();
        }
        slot.shutdown            = nullptr;
        slot.getSettingsContract = nullptr;
        slot.getActionContract   = nullptr;
        slot.enumerate           = nullptr;
        slot.create              = nullptr;
        slot.capabilities        = RedXePluginCapabilityNone;
        if (slot.module && ! slot.detachDxUi)
        {
            (void)slot.module.release();
        }
    }
}
