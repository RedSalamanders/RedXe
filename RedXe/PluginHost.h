#pragma once

#include "BundledPlugins.h"
#include "ConstructionWorkQueue.h"
#include "ControlWorkQueue.h"
#include "LaunchWorker.h"
#include "PlugInterfaces/Factory.h"
#include "PlugInterfaces/Host.h"
#include "PlugInterfaces/Service.h"
#include "PlugInterfaces/Widget.h"
#include "RuntimeProbe.h"
#include "Settings.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/com.h>
#include <wil/resource.h>
#pragma warning(pop)

// One process-scoped plugin runtime. It owns every mapped plugin module, every host data provider and plugin data
// source, the single local acquisition worker, the optional serial network worker, the lazy launch worker, the JSONL
// diagnostic writer, and subscription drain lifetime. PluginManager instances borrow it through Instance() so that
// staging an adjacent dashboard page reuses the already-mapped modules, the already-created data sources, and the
// already-running workers instead of building a second runtime beside them.
class PluginHost final : public IRedXeHost, public IRedXeSettingsQueue
{
public:
    struct ModuleView final
    {
        RedXeCreateFn create                                 = nullptr;
        RedXeGetPluginSettingsContractFn getSettingsContract = nullptr;
    };

    PluginHost() = default;
    ~PluginHost();

    // The process runtime. Every PluginManager in the application borrows this instance; tests may still construct a
    // private PluginHost when they need an isolated runtime.
    [[nodiscard]] static PluginHost& Instance() noexcept;

    // Releases the process runtime. The caller MUST have destroyed every PluginManager, widget, provider, and
    // subscription first. Modules stay mapped, and optional RedXePluginShutdown runs exactly once per module here.
    static void ShutdownProcessRuntime() noexcept;

    void SetDxUiHostServices(RedXeDxUiHostServices services) noexcept;
    // Poll workers retained by Shutdown before retrying DxUi detach on the UI thread.
    void ResumeRetainedShutdown() noexcept;
    // Retry lifecycle detach after the EXE has disconnected outstanding UIA providers. A failed detach keeps
    // both the registration and image live. No new module entry is allowed from this point.
    [[nodiscard]] HRESULT RetireDxUiModules() noexcept;

    // Idempotent teardown of this runtime's worker, providers, sources, and module bindings.
    void Shutdown() noexcept;
    // UI-thread validation evidence must not outlive terminal module shutdown.
    [[nodiscard]] bool IsShutdown() const noexcept
    {
        return _shutdown;
    }

    PluginHost(const PluginHost&)            = delete;
    PluginHost& operator=(const PluginHost&) = delete;
    PluginHost(PluginHost&&)                 = delete;
    PluginHost& operator=(PluginHost&&)      = delete;

    static constexpr UINT kDataSnapshotInvalidateMessage = WM_APP + 3;
    // Posted once per batch of queued host actions or finished launches; the UI thread drains both with
    // DrainHostActions.
    static constexpr UINT kHostActionMessage = WM_APP + 5;
    // A queued action that injects input (RedXeActionFlagInjectsInput) and waited longer than this for the UI thread
    // is dropped instead of landing in whatever window is foreground by then; a keys.up or mouse.up that ends a hold
    // RedXe tracks (HostActions::ReleasesTrackedHold) is exempt.
    static constexpr ULONGLONG kMaximumQueuedInputAgeMilliseconds = 1000;
    // Posted when a device lane whose stop overran the drain budget finally returns. The UI thread answers with
    // ApplyServiceSettings for the current document, which reaps the slot and starts the service again if the
    // document still configures it.
    static constexpr UINT kServiceLaneMessage = WM_APP + 9;

    [[nodiscard]] IRedXeHost* Interface() noexcept;
    // UI-thread diagnostics use the existing 32x1024 logger ring. AV queries never map an absent module.
    [[nodiscard]] HRESULT LogRuntimeProbe(const RuntimeProbeSample& sample) noexcept;
    [[nodiscard]] HRESULT LogRuntimePageStage(const RuntimePageStageSample& sample) noexcept;
    [[nodiscard]] HRESULT LogRuntimePageCallback(const RuntimePageCallbackSample& sample) noexcept;
    [[nodiscard]] HRESULT LogRuntimePageCallbacks(const RuntimePageCallbackSample* samples, uint32_t count) noexcept;
    [[nodiscard]] HRESULT LogRuntimePagePreparation(const RuntimePagePreparationSample& sample) noexcept;
    [[nodiscard]] HRESULT QueryAvProbeStatistics(AVControl::ProbeStatistics& statistics) noexcept;
    [[nodiscard]] HRESULT GetPluginModule(const char* pluginId, uint32_t requiredCapabilities, ModuleView* module) noexcept;
    void SetUiInvalidateTarget(HWND window) noexcept;
    void AcknowledgeUiInvalidate() noexcept;

    // Interactive RedXe leaves network access enabled. `--self-test` and HostPluginTests disable it before any widget
    // is created so RunNetworkWork is never invoked and the network worker is never started.
    void SetNetworkAccessEnabled(bool enabled) noexcept;
    [[nodiscard]] bool NetworkAccessEnabled() const noexcept;
    [[nodiscard]] bool NetworkWorkerRunning() const noexcept;
    [[nodiscard]] HRESULT RegisterNetworkWidget(IRedXeNetworkWidget* widget) noexcept;
    void UnregisterNetworkWidget(IRedXeNetworkWidget* widget) noexcept;
    void SetNetworkWidgetActive(IRedXeNetworkWidget* widget, bool active) noexcept;

    using SettingsPersistHandler = HRESULT (*)(void* context, const char* instanceId, const char* settingsJsonUtf8, uint32_t settingsBytes) noexcept;
    void SetSettingsPersistHandler(SettingsPersistHandler handler, void* context) noexcept;

    // Named actions (Action.h). Application registers the handler that executes the page, widget, and redxe
    // namespaces itself; PluginHost executes the other default namespaces (HostActions) and every published one.
    // The handler runs on the UI thread from DrainHostActions or ExecuteAction; strings are bounded copies valid
    // for the call only. `completed` runs after every drained action (executed or dropped) so Application can
    // publish host state once.
    using HostActionHandler   = HRESULT (*)(void* context, const char* actionUtf8, const char* targetUtf8) noexcept;
    using HostActionCompleted = void (*)(void* context) noexcept;
    void SetHostActionHandler(HostActionHandler handler, HostActionCompleted completed, void* context) noexcept;
    // UI thread: logs every finished launch, then executes every queued action in submission order, outside any lock.
    // An expired input action is dropped (kMaximumQueuedInputAgeMilliseconds) and one action-expired Warning per
    // drain counts the drops.
    void DrainHostActions() noexcept;
    [[nodiscard]] uint32_t PendingHostActionCount() const noexcept;
    // UI thread: hands one launch to the host's launch worker (LaunchWorker.h), which performs it off the UI thread;
    // the next drain logs its result. S_OK when queued, ERROR_BUSY when its slots are full, E_UNEXPECTED after
    // shutdown. System actions reach the same worker through HostActions.
    [[nodiscard]] HRESULT QueueLaunch(const LaunchWorker::Request& request) noexcept;
    // True while the launch worker's thread exists, including one still finishing a launch after shutdown.
    [[nodiscard]] bool LaunchWorkerRunning() const noexcept;
    // UI thread: drops queued launches and waits once, at most timeoutMilliseconds, for one still in the shell; the
    // first wait that runs out while a launch is in progress logs launch-stop-timeout (an idle worker that a zero wait
    // gave no time to exit logs nothing). Shutdown calls it after StopServices with
    // LaunchWorker::kStopMilliseconds, and a session end calls it before its log flush (Application::OnEndSession) with
    // what is left of its deadline, never more than that bound, because Windows may end the process before Shutdown
    // runs.
    void StopLaunches(uint32_t timeoutMilliseconds = LaunchWorker::kStopMilliseconds) noexcept;
    // Drops construction jobs and suppresses completion; retains runtime/module storage for a late native Shell
    // call. Session end shares its one deadline with the other lanes and log flush.
    void StopConstruction(uint32_t timeoutMilliseconds = ConstructionWorkQueue::StopMilliseconds) noexcept;
    [[nodiscard]] bool ConstructionWorkerRunning() const noexcept
    {
        return _constructionWork.Running();
    }
    // One blocking stage of a teardown bounded by one deadline (Application::OnEndSession): the smaller of the stage's
    // own bound and the time left at nowTick before deadlineTick less reserveMilliseconds, which the stages after it
    // keep; 0 once that point has passed. Ticks are GetTickCount64 values.
    [[nodiscard]] static constexpr uint32_t TeardownStageMilliseconds(ULONGLONG nowTick,
                                                                      ULONGLONG deadlineTick,
                                                                      uint32_t reserveMilliseconds,
                                                                      uint32_t boundMilliseconds) noexcept
    {
        const ULONGLONG end  = deadlineTick > reserveMilliseconds ? deadlineTick - reserveMilliseconds : 0;
        const ULONGLONG left = end > nowTick ? end - nowTick : 0;
        return left < boundMilliseconds ? static_cast<uint32_t>(left) : boundMilliseconds;
    }

    // Action publishers (Action.h): the namespace registry in BundledPlugins.h resolved against the contracts of
    // mapped modules. A collision, an unregistered namespace, a registered plugin that does not publish its
    // namespace, or a publisher that cannot be loaded produces one Error log line and one bounded notice line;
    // Application shows the notices in its settings-error dialog. UI thread only.
    static constexpr size_t kMaximumActionNotices   = 8;
    static constexpr size_t kActionNoticeCharacters = 256;
    // Copies every current notice line (newline separated) into text; returns the number of lines.
    [[nodiscard]] uint32_t CopyActionNotices(wchar_t* text, size_t capacity) const noexcept;
    // Increments whenever a notice is added or cleared, so callers can detect new notices cheaply.
    [[nodiscard]] uint32_t ActionNoticeGeneration() const noexcept;
    // Clears the "unavailable" mark of every publisher so a repaired deployment retries once (settings apply).
    void ResetActionPublishers() noexcept;
    // Test surface: the state of one registered namespace.
    enum class ActionPublisherState : uint8_t
    {
        Unresolved = 0,
        Ready,
        Missing,
        Unavailable,
    };
    [[nodiscard]] ActionPublisherState ActionPublisherStateOf(const char* actionNamespace) const noexcept;

    // Headless services (Service.h). All calls run on the UI thread. StartServices creates and starts every
    // service the document configures; ApplyServiceSettings starts, stops, or re-applies services after a live
    // reload; PublishHostState fans one state record out to started services; StopServices signals every device
    // lane before it waits for the first, so they drain together, then waits at most
    // kRedXeDeviceWorkerDrainMilliseconds per lane, and with a budget other than INFINITE (a session end's remaining
    // deadline) at most that long for all lanes together. A late lane retains its service and host runtime until it
    // returns; Stop runs only after that return, and a document that configures the service meanwhile gets
    // ERROR_BUSY (service-start-deferred, logged once) until kServiceLaneMessage. Interactive RedXe leaves device
    // access enabled; --self-test and host tests disable it before StartServices.
    [[nodiscard]] HRESULT StartServices(const AppSettings& settings) noexcept;
    [[nodiscard]] HRESULT ApplyServiceSettings(const AppSettings& settings) noexcept;
    // One service-retired-settings-ignored Warning per retired `services` entry of a document (Core_Settings.md
    // "Services"). Application calls it once per document load: after the startup load and after each applied live
    // reload, never from StartServices or ApplyServiceSettings, which also run for in-process changes.
    void LogRetiredServiceSettings(const AppSettings& settings) noexcept;
    void PublishHostState(const RedXeHostState& state) noexcept;
    void StopServices(uint32_t budgetMilliseconds = INFINITE) noexcept;
    void SetDeviceAccessEnabled(bool enabled) noexcept;
    [[nodiscard]] bool DeviceAccessEnabled() const noexcept;
    [[nodiscard]] uint32_t StartedServiceCount() const noexcept;
    [[nodiscard]] uint32_t RunningDeviceWorkerCount() const noexcept;
    // The started service for one catalogued plugin ID, or null. Borrowed; UI thread only.
    [[nodiscard]] IRedXeService* ServiceFor(const char* pluginId) const noexcept;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID interfaceId, void** result) noexcept override;
    ULONG STDMETHODCALLTYPE AddRef() noexcept override;
    ULONG STDMETHODCALLTYPE Release() noexcept override;
    HRESULT STDMETHODCALLTYPE GetDataProvider(const char* providerId, IRedXeDataProvider** provider) noexcept override;
    HRESULT STDMETHODCALLTYPE RequestFrame() noexcept override;
    HRESULT STDMETHODCALLTYPE ReportWidgetStatus(const char* instanceId, const RedXeWidgetStatusReport* report) noexcept override;
    HRESULT STDMETHODCALLTYPE PersistWidgetSettings(const char* instanceId, const char* settingsJsonUtf8, uint32_t settingsBytes) noexcept override;
    HRESULT STDMETHODCALLTYPE Log(const RedXeLogRecord* record) noexcept override;
    HRESULT STDMETHODCALLTYPE QueueControlWork(IRedXeControlWork* work) noexcept override;
    HRESULT STDMETHODCALLTYPE QueueConstructionWork(IRedXeConstructionWork* work) noexcept override;
    void SetConstructionAccessEnabled(bool enabled) noexcept
    {
        _constructionAccessEnabled = enabled;
    }
    [[nodiscard]] bool ConstructionAccessEnabled() const noexcept
    {
        return _constructionAccessEnabled;
    }
    HRESULT STDMETHODCALLTYPE RequestAction(const RedXeActionRequest* request) noexcept override;
    HRESULT STDMETHODCALLTYPE ExecuteAction(const RedXeActionRequest* request) noexcept override;
    HRESULT STDMETHODCALLTYPE ValidateAction(const RedXeActionRequest* request, const RedXeActionDescriptor** descriptor) noexcept override;
    void SetControlAccessEnabled(bool enabled) noexcept
    {
        _controlAccessEnabled = enabled;
    }
    HRESULT STDMETHODCALLTYPE QueueWidgetSettings(const char* instanceId, const char* jsonUtf8, uint32_t bytes) noexcept override;

    // Opens `%LocalAppData%\RedXe\Logs` (or a test directory) and starts the event-blocked writer. `--self-test`
    // must not call this. Until it succeeds, Log returns S_OK and drops the line. A null or empty directory returns
    // E_INVALIDARG. The writer uses a UTC-dated JSONL file and deletes older dated logs according to retention.
    [[nodiscard]] HRESULT SetLogDirectory(const wchar_t* directory) noexcept;
    // 1 through 365 days. Omitted settings use 15. Changing retention wakes the writer to delete expired files.
    [[nodiscard]] HRESULT SetLogRetentionDays(uint32_t days) noexcept;
    // Blocks until queued lines are on disk, or the timeout elapses. Tests use this, and so does a shutdown that must
    // keep the writer alive for a device lane that is still running; an ordinary shutdown joins the writer instead.
    [[nodiscard]] HRESULT FlushLog(uint32_t timeoutMilliseconds) noexcept;
    // `--self-test`, which opens no log directory: Log also writes each Warning and Error record, as its JSONL line, to
    // stderr, where test.ps1 keeps it beside the failed check it explains (the plugin whose module could not be mapped,
    // the widget whose GPU setup failed). The copy is synchronous and under a lock, from the formatted line on the
    // caller's stack: one write per line to a pipe or a file, 256-byte chunks to a console
    // (RedXeFailureReports::WriteUtf8ToStandardError); it allocates nothing.
#if defined(ENABLE_TESTS)
    void SetStandardErrorLog(bool enabled) noexcept;
#endif

    // UI-thread cold-path registration pins a slot across construction/drawing/teardown. The host outlives the binding.
    class WidgetStatusBinding final
    {
    public:
        WidgetStatusBinding() noexcept = default;
        ~WidgetStatusBinding() noexcept;
        WidgetStatusBinding(WidgetStatusBinding&& other) noexcept;
        WidgetStatusBinding& operator=(WidgetStatusBinding&& other) noexcept;
        WidgetStatusBinding(const WidgetStatusBinding&)            = delete;
        WidgetStatusBinding& operator=(const WidgetStatusBinding&) = delete;
        [[nodiscard]] uint32_t Status() const noexcept;
        void Reset() noexcept;

    private:
        friend class PluginHost;
        PluginHost* _host = nullptr;
        uint64_t _key     = 0;
    };
    static_assert(sizeof(WidgetStatusBinding) == 16);
    [[nodiscard]] HRESULT BindWidgetStatus(const char* instanceId, WidgetStatusBinding& binding) noexcept;

    // Latest status reported by one widget instance. Unknown instances read back as RedXeWidgetStatusOk so a widget
    // that never reports is never drawn as a placeholder.
    [[nodiscard]] uint32_t WidgetStatus(const char* instanceId) const noexcept;
    // Copies the latest reason text for one instance into caller storage. Returns false when there is none.
    [[nodiscard]] bool WidgetStatusReason(const char* instanceId, wchar_t* text, size_t capacity) const noexcept;
    void ClearWidgetStatus(const char* instanceId) noexcept;

private:
#if defined(REDXE_HOST_PLUGIN_TESTS)
    friend struct PluginHostTestAccess;
    friend struct PluginHostDataSourceTestAccess;
    friend struct PluginHostConstructionTestAccess;
    std::atomic<bool> _failDataSetAllocationForTesting{false};
#endif
    ControlWorkQueue _controlWork;
    ConstructionWorkQueue _constructionWork;
    bool _constructionStopReported                                     = false;
    bool _constructionAccessEnabled                                    = false;
    bool _controlAccessEnabled                                         = true;
    static constexpr size_t kMaximumDataSetsPerProvider                = 256;
    static constexpr size_t kMaximumSubscriptions                      = 32;
    static constexpr uint32_t kMaximumSubscriptionIntervalMilliseconds = 60'000;
    // One slot per widget instance the host can compose at once: the current page plus its staged neighbour.
    static constexpr size_t kMaximumWidgetStatusSlots            = 64;
    static constexpr size_t kMaximumWidgetStatusIdBytes          = 128;
    static constexpr size_t kMaximumWidgetStatusReasonCharacters = 96;
    static constexpr size_t kMaximumNetworkWidgets               = 8;
    static constexpr size_t kLogRingSlots                        = 32;
    static constexpr size_t kLogLineCapacity                     = 1024;
    // The longest the first shutdown with a device lane still running waits for the log writer to empty its queue.
    static constexpr uint32_t kShutdownLogFlushMilliseconds = 1000;
    static constexpr size_t kHostActionRingSlots            = 16;
    // ServiceSlot::laneState bits.
    static constexpr uint32_t kLaneReturned  = 1;
    static constexpr uint32_t kLaneAbandoned = 2;

    class DataProvider;
    class Subscription;

    struct PendingSettings final
    {
        std::array<char, 128> instanceId{};
        std::array<char, 4097> json{};
        uint32_t bytes = 0;
    };
    std::array<std::unique_ptr<PendingSettings>, 8> _pendingSettings{};
    SRWLOCK _pendingSettingsLock = SRWLOCK_INIT;
    std::atomic<bool> _hasPendingSettings{false};

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
    struct ModuleSlot final
    {
        wil::unique_hmodule module;
        RedXeCreateFn create                                 = nullptr;
        RedXeEnumeratePluginsFn enumerate                    = nullptr;
        RedXeGetPluginSettingsContractFn getSettingsContract = nullptr;
        RedXeGetActionContractFn getActionContract           = nullptr;
        RedXePluginShutdownFn shutdown                       = nullptr;
        RedXeDetachDxUiFn detachDxUi                         = nullptr;
        uint32_t capabilities                                = RedXePluginCapabilityNone;
    };
#pragma warning(pop)

    // One registered action namespace (kRedXeBundledActionNamespaces) and what the host learned about it.
    struct PublisherSlot final
    {
        const RedXeBundledActionNamespaceSpec* spec = nullptr;
        // Borrowed from the publishing module; valid while it stays mapped (modules never unmap before teardown).
        const RedXeActionNamespace* contract = nullptr;
        // Executor for a dedicated action DLL or a widget provider. A service publisher's executor is queried on
        // its started service object instead and never retained here.
        wil::com_ptr_nothrow<IRedXeActionPack> executor;
        ActionPublisherState state = ActionPublisherState::Unresolved;
        bool noticeShown           = false;
    };

    struct ActionNotice final
    {
        std::array<wchar_t, kActionNoticeCharacters> text{};
        bool used = false;
    };

    struct DataSetRuntime final
    {
        const RedXeDataSetDescriptor* descriptor = nullptr;
        uint64_t due                             = 0;
        uint32_t activeIntervalMilliseconds      = kMaximumSubscriptionIntervalMilliseconds;
        bool active                              = false;
    };
    static_assert(sizeof(DataSetRuntime) == 24);

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626)
    struct ProviderRuntime final
    {
        const char* providerId = nullptr;
        wil::com_ptr_nothrow<IRedXeDataSource> source;
        wil::com_ptr_nothrow<IRedXeDataProvider> provider;
        const RedXeDataSetDescriptor* descriptors = nullptr;
        uint32_t descriptorCount                  = 0;
        // Cold publication allocates exactly descriptorCount records. The acquisition worker reuses them until
        // the source's external/subscription leases and borrowed collection/callback storage are quiescent.
        std::unique_ptr<DataSetRuntime[]> dataSets;
    };
#pragma warning(pop)

    static_assert(sizeof(ProviderRuntime) == 48);

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
    struct WidgetStatusSlot final
    {
        std::array<char, kMaximumWidgetStatusIdBytes> instanceId{};
        std::array<wchar_t, kMaximumWidgetStatusReasonCharacters> reason{};
        std::atomic<uint64_t> statusAndGeneration{RedXeWidgetStatusOk};
        uint32_t bindings = 0;
        bool used         = false;
    };
#pragma warning(pop)

    static_assert(sizeof(WidgetStatusSlot) <= 336);
    [[nodiscard]] uint32_t BoundWidgetStatus(uint64_t key) const noexcept;
    void ReleaseWidgetStatusBinding(uint64_t key) noexcept;
    static void ResetWidgetStatusSlot(WidgetStatusSlot& slot) noexcept;

    struct SubscriptionSlot final
    {
        wil::com_ptr_nothrow<IRedXeDataSink> sink;
        uint64_t token                = 0;
        size_t providerIndex          = 0;
        size_t dataSetIndex           = 0;
        uint32_t intervalMilliseconds = 0;
        bool active                   = false;
        bool removing                 = false;
        uint32_t inFlight             = 0;
    };

    enum class NetworkSlotState : uint8_t
    {
        Empty = 0,
        Inactive,
        Scheduled,
        InFlight,
        Cancelling,
    };

    struct NetworkSlot final
    {
        wil::com_ptr_nothrow<IRedXeNetworkWidget> widget;
        uint64_t due           = 0;
        NetworkSlotState state = NetworkSlotState::Empty;
    };

    struct LogLineSlot final
    {
        std::array<char, kLogLineCapacity> line{};
        uint32_t bytes = 0;
    };

    struct HostActionSlot final
    {
        std::array<char, kRedXeMaximumActionNameBytes + 1> action{};
        std::array<char, kRedXeMaximumActionTargetBytes + 1> target{};
        // GetTickCount64 of the latest request, refreshed when an identical request coalesces into this slot.
        ULONGLONG queued = 0;
        bool used        = false;
    };

    enum class ServiceSlotState : uint8_t
    {
        Empty = 0,
        CreatedStopped,
        Started,
        DrainingTombstone,
    };

// Existing identity/RAII/reference traits intentionally delete these implicit operations.
// Preserve aggregate and overload behavior. Owner: repository maintainers; review: 2027-01-31.
#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027)
    struct ServiceSlot final
    {
        const RedXeBundledServiceSpec* spec = nullptr;
        wil::com_ptr_nothrow<IRedXeService> service;
        wil::com_ptr_nothrow<IRedXeDeviceWorker> worker;
        std::jthread lane;
        wil::unique_event_nothrow stopEvent;
        wil::unique_event_nothrow wakeEvent;
        // The effective compact settings object the service was last given, so a live reload re-applies only when
        // the object actually changed.
        JsonObjectSettings settings;
        // The lane sets kLaneReturned when RunDeviceWork returns; StopDeviceLane sets kLaneAbandoned when the drain
        // budget runs out. Each reads the other's bit in the same exchange, so exactly one acts: the UI thread joins
        // a lane that already returned, or the lane posts kServiceLaneMessage when it returns later.
        std::atomic<uint32_t> laneState{0};
        ServiceSlotState state = ServiceSlotState::Empty;
        // service-start-deferred was logged for the current tombstone.
        bool startDeferred = false;
    };
#pragma warning(pop)

    [[nodiscard]] HRESULT LoadModule(const RedXeBundledPluginSpec& spec, ModuleSlot& slot) noexcept;
    [[nodiscard]] HRESULT BindModule(const RedXeBundledPluginSpec& spec, ModuleSlot& slot) noexcept;
    [[nodiscard]] HRESULT AttachSharedModule(const ModuleSlot& owner, const char* pluginId, ModuleSlot& slot) noexcept;
    void RequestUiInvalidate() noexcept;
    [[nodiscard]] HRESULT EnsureProvider(const char* providerId, IRedXeDataProvider** provider) noexcept;
    [[nodiscard]] HRESULT ValidateDataSets(ProviderRuntime& runtime) noexcept;
    [[nodiscard]] HRESULT EnsureWorker() noexcept;
    [[nodiscard]] HRESULT GetDataSets(size_t providerIndex, const RedXeDataSetDescriptor** descriptors, uint32_t* count) noexcept;
    [[nodiscard]] HRESULT Subscribe(size_t providerIndex,
                                    const RedXeDataSubscriptionOptions* options,
                                    IRedXeDataSink* sink,
                                    IRedXeDataSubscription** subscription) noexcept;
    [[nodiscard]] HRESULT SetSubscriptionActive(size_t index, uint64_t token, bool active) noexcept;
    void RemoveSubscription(size_t index, uint64_t token) noexcept;
    void RequestDataSourceTrim() noexcept;
    void TrimIdleDataSources(bool onAcquisitionWorker = false) noexcept;
    void Deliver(size_t providerIndex, size_t dataSetIndex, const RedXeDataSnapshot* snapshot) noexcept;
    void Worker() noexcept;
    void StopDataService() noexcept;
    [[nodiscard]] HRESULT EnsureNetworkWorker() noexcept;
    void NetworkWorker() noexcept;
    void JoinNetworkWorker() noexcept;
    void StopNetworkService() noexcept;
    void ShutdownModules() noexcept;
    [[nodiscard]] HRESULT EnsureLogWorker() noexcept;
    void LogWorker() noexcept;
    void StopLogService() noexcept;
    [[nodiscard]] HRESULT EnsureCurrentLogFile() noexcept;
    [[nodiscard]] HRESULT EnsureLogFileForDate(const SYSTEMTIME& utc) noexcept;
    void PurgeExpiredLogs(const SYSTEMTIME& today, uint32_t retention) noexcept;
    [[nodiscard]] HRESULT EnqueueLogLine(const char* line, uint32_t bytes, bool reportLoss = false) noexcept;
    void RequestHostActionDrain() noexcept;
    // The launch worker's completion callback (any thread): posts the coalesced host-action message.
    static void NotifyLaunchFinished(void* context) noexcept;
    // True when a queued slot is older than kMaximumQueuedInputAgeMilliseconds at `now` and its action injects input,
    // unless it is the up of a tracked hold.
    [[nodiscard]] bool IsExpiredInput(const HostActionSlot& slot, ULONGLONG now) noexcept;
    // Executes one action now on the UI thread: application namespaces through the handler, system/keys/mouse
    // through HostActions, published namespaces through their executor. Logs a Debug line on failure.
    [[nodiscard]] HRESULT ExecuteNow(const char* actionUtf8, const char* targetUtf8) noexcept;
    // Reads and registers the action contract of one plugin id whose module just mapped.
    void ReadActionContract(ModuleSlot& slot, const char* pluginId) noexcept;
    [[nodiscard]] PublisherSlot* FindPublisher(std::string_view actionNamespace) noexcept;
    // Maps the publisher's module if needed so its contract is known; sets the slot state.
    [[nodiscard]] HRESULT EnsurePublisherContract(PublisherSlot& slot) noexcept;
    // The executor for a publisher: the started service object, or a created (retained) pack object.
    [[nodiscard]] HRESULT EnsurePublisherExecutor(PublisherSlot& slot, IRedXeActionPack** executor) noexcept;
    [[nodiscard]] const RedXeActionDescriptor* FindPublishedAction(const PublisherSlot& slot, std::string_view actionName) const noexcept;
    void AddActionNotice(const wchar_t* text) noexcept;
    void ReleaseActionExecutors() noexcept;
    [[nodiscard]] HRESULT CreateService(ServiceSlot& slot, const ServiceSettings& settings) noexcept;
    [[nodiscard]] HRESULT StartService(ServiceSlot& slot) noexcept;
    // drainMilliseconds: how long a lane that has not returned yet is waited for before it is tombstoned.
    void StopService(ServiceSlot& slot, uint32_t drainMilliseconds = kRedXeDeviceWorkerDrainMilliseconds) noexcept;
    [[nodiscard]] HRESULT StartDeviceLane(ServiceSlot& slot) noexcept;
    [[nodiscard]] bool StopDeviceLane(ServiceSlot& slot, uint32_t drainMilliseconds) noexcept;
    void DeviceLane(ServiceSlot& slot) noexcept;
    // Logs service-start-deferred once per tombstone when the document configures the slot's service.
    void LogDeferredStart(ServiceSlot& slot, const AppSettings& settings) noexcept;
    // The first step of StartServices and ApplyServiceSettings for the slot of kRedXeBundledServices[index]: binds its
    // spec and retries a stop whose device lane had not returned. False while that lane is still out: the slot is
    // skipped, its start deferred (LogDeferredStart), and ERROR_BUSY becomes `first` unless a failure came before.
    [[nodiscard]] bool PrepareServiceSlot(size_t index, const AppSettings& settings, HRESULT& first) noexcept;

    std::atomic<ULONG> _references{1};
    RedXeDxUiHostServices _dxUiHostServices{};
    std::array<ModuleSlot, kRedXeBundledPlugins.size()> _modules;
    std::array<ProviderRuntime, kRedXeBundledPlugins.size()> _providers;
    size_t _providerCount = 0;
    // Subscription lock protected. Facade indices/identities survive source reclamation until shutdown.
    bool _dataSourcesNeedTrim = false;
    bool _dataServiceStopping = false;
    std::array<SubscriptionSlot, kMaximumSubscriptions> _subscriptions;
    SRWLOCK _subscriptionLock               = SRWLOCK_INIT;
    CONDITION_VARIABLE _subscriptionDrained = CONDITION_VARIABLE_INIT;
    std::array<WidgetStatusSlot, kMaximumWidgetStatusSlots> _widgetStatus;
    mutable SRWLOCK _widgetStatusLock = SRWLOCK_INIT;
    wil::unique_event_nothrow _stopEvent;
    wil::unique_event_nothrow _changeEvent;
    std::jthread _worker;
    std::array<NetworkSlot, kMaximumNetworkWidgets> _networkSlots;
    SRWLOCK _networkLock              = SRWLOCK_INIT;
    CONDITION_VARIABLE _networkIdleCv = CONDITION_VARIABLE_INIT;
    wil::unique_event_nothrow _networkStopEvent;
    wil::unique_event_nothrow _networkWakeEvent;
    wil::unique_event_nothrow _networkCancelEvent;
    std::jthread _networkWorker;
    std::atomic<bool> _networkAccessEnabled{true};
    uint64_t _nextToken = 1;
    std::atomic<HWND> _uiWindow{nullptr};
    std::atomic<uint32_t> _pendingInvalidate{0};
    SettingsPersistHandler _settingsPersistHandler = nullptr;
    void* _settingsPersistContext                  = nullptr;
    std::wstring _logDirectory;
    std::wstring _logFilePath;
    wil::unique_hfile _logFile;
    wil::unique_event_nothrow _logStopEvent;
    wil::unique_event_nothrow _logWakeEvent;
    wil::unique_event_nothrow _logIdleEvent;
    std::jthread _logWorker;
    std::array<LogLineSlot, kLogRingSlots> _logRing{};
    size_t _logHead  = 0;
    size_t _logTail  = 0;
    size_t _logCount = 0;
    SRWLOCK _logLock = SRWLOCK_INIT;
    std::atomic<uint32_t> _logQueued{0};
    std::atomic<uint32_t> _logRetentionDays{kRedXeDefaultLogRetentionDays};
    // Writer-owned cache: ordinary lines neither allocate a path nor enumerate the directory.
    SYSTEMTIME _logFileUtcDate{};
    uint32_t _logPurgedRetentionDays = 0;
    // kShutdownLogFlushMilliseconds; tests raise it so a loaded runner cannot miss the bound.
    uint32_t _shutdownLogFlushMilliseconds = kShutdownLogFlushMilliseconds;
#if defined(ENABLE_TESTS)
    // SetStandardErrorLog; the lock keeps the lines of concurrent callers whole.
    std::atomic<bool> _standardErrorLog{false};
    SRWLOCK _standardErrorLock = SRWLOCK_INIT;
#endif
#if defined(REDXE_HOST_PLUGIN_TESTS)
    // Test seam, set before the writer starts: while this manual-reset event is reset, the writer waits before it
    // takes each queued line. FlushLog sets it, so a test sees exactly which lines a flush wrote.
    wil::unique_event_nothrow _logWriterGate;
#endif
    std::array<HostActionSlot, kHostActionRingSlots> _hostActions{};
    size_t _hostActionHead          = 0;
    size_t _hostActionCount         = 0;
    mutable SRWLOCK _hostActionLock = SRWLOCK_INIT;
    std::atomic<uint32_t> _pendingHostActionPost{0};
    HostActionHandler _hostActionHandler     = nullptr;
    HostActionCompleted _hostActionCompleted = nullptr;
    void* _hostActionContext                 = nullptr;
    // Declared after the members its completion callback posts through, so it is destroyed (joined) before them.
    LaunchWorker _launches{&PluginHost::NotifyLaunchFinished, this};
    // StopLaunches logged launch-stop-timeout; a later stop finds the same launch and logs nothing.
    bool _launchStopReported = false;
    std::array<PublisherSlot, kRedXeBundledActionNamespaces.size()> _publishers;
    std::array<ActionNotice, kMaximumActionNotices> _actionNotices{};
    uint32_t _actionNoticeGeneration = 0;
    std::array<ServiceSlot, kRedXeBundledServices.size()> _services;
    std::atomic<bool> _deviceAccessEnabled{true};
    bool _shutdown = false;
};
