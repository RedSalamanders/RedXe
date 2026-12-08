#pragma once

#include "DockPlacement.h"
#include "FrameScheduler.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

inline constexpr uint32_t kRedXeSettingsVersionMajor = 5;
// Minor 1 added the optional additive `services` root member (headless service plugins such as Logicon); minor 2
// added the optional additive `dock` root member (the screen-edge bar); minor 3 added the optional additive `trayIcon`
// root member (the notification-area icon), the `secondary` monitor selector, and `dock.animationMilliseconds`.
// Minor 4 adds optional continuousFrameRate, default display pacing; minor 5 adds optional additive
// `isolateXeneonDisplay` (keep the mouse cursor off the XENEON display while allowing touch input).
inline constexpr uint32_t kRedXeSettingsVersionMinor = 5;
// The minor a document needs for `dock` (PatchDockThickness, PatchFirstRunDock), for the `secondary` selector, and for
// `dock.animationMilliseconds`.
inline constexpr uint32_t kRedXeSettingsDockMinor             = 2;
inline constexpr uint32_t kRedXeSettingsSecondaryMonitorMinor = 3;
inline constexpr uint32_t kRedXeSettingsDockAnimationMinor    = 3;
// Removed with the v3 parser; retained temporarily so the transition remains buildable between slices.
inline constexpr wchar_t kRedXeDebugSettingsFileName[]   = L"RedXe-debug.settings.json";
inline constexpr wchar_t kRedXeReleaseSettingsFileName[] = L"RedXe.settings.json";
inline constexpr wchar_t kRedXeSettingsSchemaFileName[]  = L"SettingsStore.schema.json";
inline constexpr wchar_t kRedXeLegacySchemaFileName[]    = L"RedXe.settings.schema.json";
inline constexpr wchar_t kRedXeLogsDirectoryName[]       = L"Logs";
inline constexpr uint32_t kRedXeDefaultLogRetentionDays  = 15;
inline constexpr uint32_t kRedXeMinimumLogRetentionDays  = 1;
inline constexpr uint32_t kRedXeMaximumLogRetentionDays  = 365;
inline constexpr size_t kRedXeLogFileNameCapacity        = 64;
// Document-level dashboard background when the file omits backgroundColor, as 0xRRGGBB.
inline constexpr uint32_t kRedXeDefaultBackgroundRgb = 0x000000;
#if defined(_DEBUG)
inline constexpr wchar_t kRedXeLogFileNamePrefix[] = L"RedXe-debug-";
// The notification-area icon when the document omits trayIcon: hidden by Debug, shown by Release.
inline constexpr bool kRedXeDefaultTrayIcon = false;
// Isolate the XENEON display from physical mouse entry (WH_MOUSE_LL fence + AppBar + tool window) while allowing touch.
inline constexpr bool kRedXeDefaultIsolateXeneonDisplay = false;
#else
inline constexpr wchar_t kRedXeLogFileNamePrefix[]      = L"RedXe-";
inline constexpr bool kRedXeDefaultTrayIcon             = true;
inline constexpr bool kRedXeDefaultIsolateXeneonDisplay = true;
#endif

[[nodiscard]] inline bool RedXeFormatLogFileName(wchar_t* buffer, size_t capacity, const SYSTEMTIME& utcDate) noexcept
{
    if (! buffer)
    {
        return false;
    }
    return swprintf_s(buffer, capacity, L"%s%04u-%02u-%02u.jsonl", kRedXeLogFileNamePrefix, utcDate.wYear, utcDate.wMonth, utcDate.wDay) > 0;
}

[[nodiscard]] inline bool RedXeTryParseLogFileDate(const wchar_t* fileName, SYSTEMTIME& utcDate) noexcept
{
    if (! fileName)
    {
        return false;
    }
    const wchar_t* prefixes[] = {L"RedXe-debug-", L"RedXe-"};
    for (const wchar_t* prefix : prefixes)
    {
        const size_t prefixLength = std::wcslen(prefix);
        if (std::wcsncmp(fileName, prefix, prefixLength) != 0)
        {
            continue;
        }
        unsigned year  = 0;
        unsigned month = 0;
        unsigned day   = 0;
        wchar_t extra  = 0;
        if (swscanf_s(fileName + prefixLength, L"%4u-%2u-%2u.jsonl%c", &year, &month, &day, &extra, 1) != 3 || year < 2000 || year > 9999 || month < 1 ||
            month > 12 || day < 1 || day > 31)
        {
            continue;
        }
        utcDate        = {};
        utcDate.wYear  = static_cast<WORD>(year);
        utcDate.wMonth = static_cast<WORD>(month);
        utcDate.wDay   = static_cast<WORD>(day);
        return true;
    }
    return false;
}

[[nodiscard]] inline bool RedXeIsLegacyLogFileName(const wchar_t* fileName) noexcept
{
    return fileName && (std::wcscmp(fileName, L"RedXe.jsonl") == 0 || std::wcscmp(fileName, L"RedXe-debug.jsonl") == 0 ||
                        std::wcscmp(fileName, L"RedXe.jsonl.1") == 0 || std::wcscmp(fileName, L"RedXe-debug.jsonl.1") == 0);
}

[[nodiscard]] inline uint32_t RedXeUtcDateDayDifference(const SYSTEMTIME& earlier, const SYSTEMTIME& later) noexcept
{
    SYSTEMTIME start    = earlier;
    SYSTEMTIME end      = later;
    start.wHour         = 0;
    start.wMinute       = 0;
    start.wSecond       = 0;
    start.wMilliseconds = 0;
    end.wHour           = 0;
    end.wMinute         = 0;
    end.wSecond         = 0;
    end.wMilliseconds   = 0;
    FILETIME startFile{};
    FILETIME endFile{};
    if (! SystemTimeToFileTime(&start, &startFile) || ! SystemTimeToFileTime(&end, &endFile))
    {
        return 0;
    }
    ULARGE_INTEGER startTicks{};
    ULARGE_INTEGER endTicks{};
    startTicks.LowPart  = startFile.dwLowDateTime;
    startTicks.HighPart = startFile.dwHighDateTime;
    endTicks.LowPart    = endFile.dwLowDateTime;
    endTicks.HighPart   = endFile.dwHighDateTime;
    if (endTicks.QuadPart < startTicks.QuadPart)
    {
        return 0;
    }
    constexpr uint64_t kDay = 86'400ULL * 10'000'000ULL;
    const uint64_t days     = (endTicks.QuadPart - startTicks.QuadPart) / kDay;
    return days > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(days);
}

inline constexpr size_t kMaximumSettingsPlugins          = 64;
inline constexpr size_t kMaximumSettingsServices         = 8;
inline constexpr size_t kMaximumDashboardPages           = 16;
inline constexpr size_t kMaximumWidgetsPerPage           = 32;
inline constexpr size_t kMaximumSettingsDeclarations     = 128;
inline constexpr size_t kMaximumLayoutDepth              = 8;
inline constexpr size_t kMaximumLayoutAreasPerPage       = 127;
inline constexpr size_t kMaximumSettingsTextBytes        = 512;
inline constexpr size_t kPrivateConfigurationCapacity    = 4096;
inline constexpr size_t kFactoryConfigurationCapacity    = 8192;
inline constexpr uint32_t kMaximumDashboardGridDimension = 64;

// Bounded UTF-8 text. `==` compares the whole buffer, not only `bytes`, so the bytes past the text are part of the
// value and every producer MUST leave them zero: fill a value-initialized SettingsText, and never shorten `bytes` over
// text that was already there. The parser does, and the comparisons of settings (`AppSettings::operator==`,
// RuntimeSettingsEqual, the check of an installed first-run dock) rely on it.
struct SettingsText final
{
    std::array<char, kMaximumSettingsTextBytes + 1> utf8{};
    uint32_t bytes = 0;

    [[nodiscard]] std::string_view View() const noexcept
    {
        return std::string_view(utf8.data(), bytes);
    }

    bool operator==(const SettingsText&) const noexcept = default;
};

// Immutable bounded bytes. The default borrows static "{}"; non-default values share one exact-sized buffer.
// Parsing and plugin-contract validation remain cold operations. Copies cannot mutate an existing owner.
class JsonObjectSettings final
{
public:
    [[nodiscard]] HRESULT Assign(std::string_view utf8) noexcept;
    [[nodiscard]] const char* Data() const noexcept
    {
        return _utf8 ? _utf8.get() : "{}";
    }
    [[nodiscard]] uint32_t Bytes() const noexcept
    {
        return _utf8 ? _bytes : 2;
    }
    [[nodiscard]] uint32_t OwnedPayloadBytes() const noexcept
    {
        return _utf8 ? _bytes + 1 : 0;
    }
    [[nodiscard]] std::string_view View() const noexcept
    {
        return {Data(), Bytes()};
    }
    bool operator==(const JsonObjectSettings& other) const noexcept
    {
        return _utf8 == other._utf8 || View() == other.View();
    }

private:
#if defined(REDXE_SETTINGS_TESTS)
    friend struct JsonObjectSettingsTestAccess;
#endif
    std::shared_ptr<const char[]> _utf8;
    uint32_t _bytes = 2;
};
static_assert(sizeof(JsonObjectSettings) == 24);
#if defined(ENABLE_TESTS) && (defined(REDXE_SETTINGS_TESTS) || defined(REDXE_HOST_PLUGIN_TESTS))
// Thread-local one-shot faults at payload (1) and shared-owner (2) allocation. Absent from production builds.
void FailJsonObjectAllocationForTesting(uint32_t phase) noexcept;
#endif

struct PluginSettings final
{
    SettingsText id;
    bool enabled = false;
    JsonObjectSettings privateConfiguration;

    bool operator==(const PluginSettings&) const noexcept = default;
};

struct WidgetGridPlacement final
{
    uint32_t column     = 0;
    uint32_t row        = 0;
    uint32_t columnSpan = 1;
    uint32_t rowSpan    = 1;

    bool operator==(const WidgetGridPlacement&) const noexcept = default;
};

enum class LayoutAxis : std::uint8_t
{
    LongSide,
    ShortSide,
};

struct LayoutSplitStep final
{
    LayoutAxis axis         = LayoutAxis::LongSide;
    uint32_t precedingRatio = 0;
    uint32_t sizeRatio      = 1;
    uint32_t totalRatio     = 1;

    bool operator==(const LayoutSplitStep&) const noexcept = default;
};

struct AdaptiveWidgetPlacement final
{
    std::array<LayoutSplitStep, kMaximumLayoutDepth> steps{};
    uint32_t depth = 0;

    bool operator==(const AdaptiveWidgetPlacement&) const noexcept = default;
};

struct WidgetInstanceSettings final
{
    SettingsText id;
    SettingsText pluginId;
    SettingsText typeId;
    WidgetGridPlacement placement;
    AdaptiveWidgetPlacement adaptivePlacement;
    bool usesAdaptivePlacement = false;
    // Host-reserved widget key: this instance paints backgroundRgb instead of the document background. It is never
    // part of privateConfiguration, so plugin persist cannot copy the document color into the instance.
    bool overridesBackground = false;
    uint32_t backgroundRgb   = kRedXeDefaultBackgroundRgb;
    JsonObjectSettings privateConfiguration;

    bool operator==(const WidgetInstanceSettings&) const noexcept = default;
};

struct DashboardPageSettings final
{
    SettingsText id;
    SettingsText name;
    std::vector<WidgetInstanceSettings> widgets;
    uint32_t widgetCount = 0;

    bool operator==(const DashboardPageSettings&) const noexcept = default;
};

struct DashboardSettings final
{
    uint32_t gridColumns = 32;
    uint32_t gridRows    = 9;
    SettingsText activePageId;
    std::vector<DashboardPageSettings> pages;
    uint32_t pageCount       = 0;
    uint32_t activePageIndex = 0;
    bool wrapPages           = false;

    bool operator==(const DashboardSettings&) const noexcept = default;
};

// One configured headless service from the `services` root: the authored member name, the catalogued service plugin,
// and its complete effective settings object (defaults merged, validated, compact).
struct ServiceSettings final
{
    SettingsText name;
    SettingsText pluginId;
    JsonObjectSettings privateConfiguration;

    bool operator==(const ServiceSettings&) const noexcept = default;
};

// The `dock` root member (Core_Settings.md): RedXe as a bar on one edge of one monitor. Defaults are merged by the
// parser, so an omitted object and `{ "edge": "none" }` are the same value. The window kind follows the effective
// dock (this object with the --dock* command-line overrides applied) at startup and on every live reload.
struct DockSettings final
{
    DockEdge edge = DockEdge::None;
    // Monitor selector text: primary, secondary, xeneon, <n>, or name:<substring> (never all).
    SettingsText monitor;
    uint32_t thicknessDips           = kDockDefaultThicknessDips;
    DockMode mode                    = DockMode::Fixed;
    bool reserveWorkArea             = true;
    uint32_t peekPixels              = kDockDefaultPeekPixels;
    uint32_t revealDelayMilliseconds = kDockDefaultRevealDelayMilliseconds;
    uint32_t hideDelayMilliseconds   = kDockDefaultHideDelayMilliseconds;
    // Autohide slide duration (minor 3); 0 reveals and hides in one step.
    uint32_t animationMilliseconds = kDockDefaultAnimationMilliseconds;

    bool operator==(const DockSettings&) const noexcept = default;
};

[[nodiscard]] inline DockSettings DefaultDockSettings() noexcept
{
    DockSettings dock{};
    dock.monitor.bytes = static_cast<uint32_t>(kDockDefaultMonitor.size());
    kDockDefaultMonitor.copy(dock.monitor.utf8.data(), kDockDefaultMonitor.size());
    return dock;
}

struct AppSettings final
{
    uint32_t versionMajor     = kRedXeSettingsVersionMajor;
    uint32_t versionMinor     = kRedXeSettingsVersionMinor;
    uint32_t logRetentionDays = kRedXeDefaultLogRetentionDays;
    uint32_t backgroundRgb    = kRedXeDefaultBackgroundRgb;
    DockSettings dock         = DefaultDockSettings();
    // The `trayIcon` root member (minor 3): the notification-area icon of an interactive run.
    bool trayIcon = kRedXeDefaultTrayIcon;
    // The `isolateXeneonDisplay` root member (minor 5): fence physical mouse out of XENEON while preserving touch.
    bool isolateXeneonDisplay               = kRedXeDefaultIsolateXeneonDisplay;
    ContinuousFrameRate continuousFrameRate = ContinuousFrameRate::Display;
    std::string sourceDocument;
    std::vector<PluginSettings> plugins;
    uint32_t pluginCount = 0;
    std::vector<ServiceSettings> services;
    uint32_t serviceCount = 0;
    // Plugin ids of the `services` entries that name a retired service (kRedXeRetiredServices, today builtin.zoom):
    // accepted and never started; the host logs one service-retired-settings-ignored warning for each per load or
    // live apply.
    std::vector<SettingsText> retiredServices;
    DashboardSettings dashboard;

    bool operator==(const AppSettings&) const noexcept = default;
};

inline constexpr size_t kMaximumAppSettingsStorageBytes = 64U * 1024U;
static_assert(sizeof(AppSettings) <= kMaximumAppSettingsStorageBytes);

struct SettingsFileStamp final
{
    std::array<uint8_t, 16> fileId{};
    uint64_t volumeSerialNumber = 0;
    uint64_t lastWriteTime      = 0;
    uint64_t fileSize           = 0;
    bool hasExtendedIdentity    = false;

    bool operator==(const SettingsFileStamp&) const noexcept = default;
};

struct SettingsParseDiagnostic final
{
    uint64_t byteOffset = 0;
    uint32_t line       = 1;
    uint32_t column     = 1;
    bool hasLocation    = false;
    bool malformedJson  = false;
    std::string path    = "$";
    std::string message;
};

enum class SettingsReloadStatus : std::uint8_t
{
    Unchanged,
    Loaded,
    Missing,
    Invalid,
};

[[nodiscard]] bool SettingsIdEquals(std::string_view left, std::string_view right) noexcept;
[[nodiscard]] const PluginSettings* FindPluginSettings(const AppSettings& settings, std::string_view pluginId) noexcept;
[[nodiscard]] PluginSettings* FindPluginSettings(AppSettings& settings, std::string_view pluginId) noexcept;
[[nodiscard]] const DashboardPageSettings* FindDashboardPage(const AppSettings& settings, std::string_view pageId) noexcept;
[[nodiscard]] DashboardPageSettings* FindDashboardPage(AppSettings& settings, std::string_view pageId) noexcept;
[[nodiscard]] const DashboardPageSettings* FindActiveDashboardPage(const AppSettings& settings) noexcept;
[[nodiscard]] DashboardPageSettings* FindActiveDashboardPage(AppSettings& settings) noexcept;
[[nodiscard]] HRESULT MoveDashboardPage(AppSettings& settings, int direction) noexcept;
[[nodiscard]] HRESULT ResolveAdjacentDashboardPage(const AppSettings& settings, int direction, uint32_t& selected) noexcept;
[[nodiscard]] HRESULT PreserveActiveDashboardPage(const AppSettings& previous, AppSettings& candidate) noexcept;
[[nodiscard]] bool ActiveDashboardRuntimeEquals(const AppSettings& left, const AppSettings& right) noexcept;
// True when the two differ at most in the retained source text and the retired services entries: a live reload of such
// a candidate only becomes the retained source (Core_Settings.md "Live reload and diagnostics").
[[nodiscard]] bool RuntimeSettingsEqual(const AppSettings& left, const AppSettings& right) noexcept;
// The 0xRRGGBB background one widget instance paints: its own override, else the document background.
[[nodiscard]] inline uint32_t EffectiveWidgetBackgroundRgb(const AppSettings& settings, const WidgetInstanceSettings& widget) noexcept
{
    return widget.overridesBackground ? widget.backgroundRgb : settings.backgroundRgb;
}
[[nodiscard]] HRESULT SetJsonObjectSettings(std::string_view json, JsonObjectSettings& settings) noexcept;
[[nodiscard]] HRESULT ValidateAppSettings(const AppSettings& settings) noexcept;
[[nodiscard]] HRESULT ParseAppSettingsJson(std::string_view json, AppSettings& settings) noexcept;
[[nodiscard]] HRESULT ParseAppSettingsJsonV4(std::string_view json,
                                             std::unique_ptr<AppSettings>& settings,
                                             SettingsParseDiagnostic* diagnostic = nullptr) noexcept;
[[nodiscard]] HRESULT ParseAppSettingsJsonV5(std::string_view json,
                                             std::unique_ptr<AppSettings>& settings,
                                             SettingsParseDiagnostic* diagnostic = nullptr,
                                             bool* usesLegacySchema              = nullptr) noexcept;
[[nodiscard]] HRESULT ParseAppSettingsJsonDetailed(std::string_view json, AppSettings& settings, SettingsParseDiagnostic& diagnostic) noexcept;
[[nodiscard]] HRESULT LoadAppSettingsFile(std::wstring_view path, AppSettings& settings) noexcept;
// S_FALSE when the file is missing; the stamp is then unchanged.
[[nodiscard]] HRESULT QuerySettingsFileStamp(std::wstring_view path, SettingsFileStamp& stamp) noexcept;
#if defined(REDXE_SETTINGS_TESTS)
// SettingsTests seam for the document writer (Core_Settings.md "Plugin persist"). `writeFile` stands in for the
// WriteFile call that fills a document's temporary file. `checkpoint` runs inside a guarded persist replacement: at
// Flushed once the temporary is flushed, while the guard on the target is held and before the last identity check and
// the rename; at GuardReleased, without POSIX rename only, after the guard is released and before the classic rename;
// at Renamed after the rename, before the new stamp is read, and at ClassicHandleClosed before reopening the path.
// A failing `posixRenameFailure` stands in for the POSIX rename result.
enum class SettingsWritePhase : uint8_t
{
    Flushed,
    GuardReleased,
    Renamed,
    ClassicHandleClosed,
    BeforeRecoveryBackup,
    AfterRecoveryBackup,
};
struct SettingsWriteSeam final
{
    BOOL (*writeFile)(HANDLE file, const void* bytes, DWORD size, DWORD* written) noexcept = nullptr;
    void (*checkpoint)(SettingsWritePhase phase, void* context) noexcept                   = nullptr;
    void* context                                                                          = nullptr;
    HRESULT posixRenameFailure                                                             = S_OK;
};
void SetSettingsWriteSeamForTesting(const SettingsWriteSeam& seam) noexcept;
#endif
[[nodiscard]] HRESULT SerializeFactoryConfigurationJson(const PluginSettings& plugin,
                                                        const WidgetInstanceSettings& instance,
                                                        std::array<char, kFactoryConfigurationCapacity>& json,
                                                        uint32_t& jsonBytes) noexcept;
// The same compact {"plugin":{},"instance":<effective-settings>} envelope for a configured service.
[[nodiscard]] HRESULT SerializeServiceConfigurationJson(const ServiceSettings& service,
                                                        std::array<char, kFactoryConfigurationCapacity>& json,
                                                        uint32_t& jsonBytes) noexcept;
[[nodiscard]] const ServiceSettings* FindServiceSettings(const AppSettings& settings, std::string_view pluginId) noexcept;
// S_FALSE when the merge leaves the stored instance object unchanged: typed settings and the source are not touched.
[[nodiscard]] HRESULT PatchWidgetInstanceSettings(AppSettings& settings, std::string_view instanceId, std::string_view settingsJson) noexcept;
// Sets `dock.thickness` in the typed settings and the retained source document (creating `dock` on its own line after
// `version`, and raising `version.minor` to 2 when lower, typed minor included); a dragged bar edge persists through
// this. A source edit, not the widget persist's rewrite: comments, spacing, line breaks, and every other member stay
// (Core_Settings.md "Dock"), and the patched source must parse back to the running dock with the new thickness and to
// the same document otherwise, or nothing changes. S_FALSE when the typed thickness already is `thicknessDips`: typed
// settings and the source are not touched.
[[nodiscard]] HRESULT PatchDockThickness(AppSettings& settings, uint32_t thicknessDips) noexcept;
// Writes `dock` into a template's source for the first start without a XENEON (Core_Settings.md "Cold load and
// recovery"): a new member on its own line after `version`, with a comment naming why and how to turn it off, or the
// value of an existing `dock`. The commented-out `dock` example and the comment lines introducing it are removed, so
// the result defines the dock once; other comments and every other member stay. `version.minor` rises to 2 when lower,
// or to 3 when the dock names the `secondary` monitor or sets a non-default `animationMilliseconds`.
[[nodiscard]] HRESULT PatchFirstRunDock(std::string& source, const DockSettings& dock) noexcept;

// The first-run dock for SettingsStore::Initialize, made only when the store installs the default file because it is
// missing, so a start that finds the file measures no display for it. `make` fills `dock` and returns true, or false to
// install the plain template; it runs at most once per Initialize, on the calling thread. A null `make` offers no dock.
// The installed file is checked against the made dock as a whole value, so `make` MUST set every member and leave the
// bytes of `dock.monitor` past its text zero (SettingsText), as the parser does.
struct FirstRunDockProvider final
{
    bool (*make)(void* context, DockSettings& dock) noexcept = nullptr;
    void* context                                            = nullptr;
};

class SettingsStore final
{
public:
    // firstRunDock: when the default file is installed because it is missing, the template is written with the dock it
    // makes (PatchFirstRunDock); the recovery of an invalid file reinstalls the plain template. The caller offers it
    // only when XENEON discovery found no display; a `--settings` file and the self-test never install or call it.
    [[nodiscard]] HRESULT Initialize(bool selfTest,
                                     std::wstring_view selectedPath,
                                     std::unique_ptr<AppSettings>& settings,
                                     std::wstring_view localAppDataOverride = {},
                                     FirstRunDockProvider firstRunDock      = {}) noexcept;
    [[nodiscard]] HRESULT TryLoadChanged(std::unique_ptr<AppSettings>& settings, SettingsFileStamp& stamp, SettingsReloadStatus& status) noexcept;
    void MarkApplied(const SettingsFileStamp& stamp) noexcept;
    void MarkRejected(const SettingsFileStamp& stamp) noexcept;
    // Forgets the applied and rejected stamps so the next TryLoadChanged re-reads the file even when it did not
    // change (redxe.settings.reload).
    void ForgetStamps() noexcept;
    void SuppressDocumentWrites(bool suppress) noexcept;

    [[nodiscard]] const std::wstring& SettingsPath() const noexcept;
    [[nodiscard]] const std::wstring& SettingsDirectory() const noexcept;
    [[nodiscard]] const std::wstring& LogsDirectory() const noexcept;
    [[nodiscard]] const std::wstring& SchemaPath() const noexcept;
    [[nodiscard]] bool UsedInitialFallback() const noexcept;
    // True when Initialize installed the template with the first-run dock.
    [[nodiscard]] bool InstalledFirstRunDock() const noexcept;
    [[nodiscard]] const std::wstring& InitialNotice() const noexcept;
    [[nodiscard]] const std::wstring& LastDiagnosticText() const noexcept;
    // Writes the source document only over the file last applied: its stamp must equal the applied stamp, checked on a
    // guard that keeps every other writer out until the replacement commits, and the stamp then recorded is the
    // renamed file's own. S_FALSE otherwise (a rejected, replaced, deleted, or unreadable file, a file another program
    // holds open with write access or without FILE_SHARE_DELETE, a `--settings` fallback, or a save the watcher has
    // not processed yet): nothing is written, and the patched typed and source state stays in memory until a later
    // persist finds the file free or the next applied load replaces it.
    [[nodiscard]] HRESULT PersistPatchedDocument(const AppSettings& settings) noexcept;
    // PatchWidgetInstanceSettings plus the document write; rolls both back on failure. S_FALSE: nothing changed and
    // nothing deferred is waiting, or the write was deferred and the merge is kept, so the widget keeps its state.
    [[nodiscard]] HRESULT PersistWidgetSettings(AppSettings& settings, std::string_view instanceId, std::string_view settingsJson) noexcept;
    // PatchDockThickness plus the atomic document write; rolls both back on failure. S_FALSE: the thickness is
    // unchanged and nothing deferred is waiting, or the write was deferred and the new thickness is kept in memory.
    [[nodiscard]] HRESULT PersistDockThickness(AppSettings& settings, uint32_t thicknessDips) noexcept;
    // True once for each distinct on-disk state that deferred a write since the last write or applied load; the
    // caller then logs `settings-persist-deferred`.
    [[nodiscard]] bool TakeDeferredPersistNotice() noexcept;

private:
    std::wstring _settingsPath;
    std::wstring _settingsDirectory;
    std::wstring _logsDirectory;
    std::wstring _schemaPath;
    std::optional<SettingsFileStamp> _lastAppliedStamp;
    std::optional<SettingsFileStamp> _lastRejectedStamp;
    // The on-disk state of the last deferred write (zero for a missing or unreadable file) and whether it is
    // unreported. Set while deferred changes are held in memory; a write or an applied load clears both.
    std::optional<SettingsFileStamp> _deferredStamp;
    bool _deferredNoticePending  = false;
    bool _missingObserved        = false;
    bool _usedInitialFallback    = false;
    bool _installedFirstRunDock  = false;
    bool _selfTest               = false;
    bool _suppressDocumentWrites = false;
    std::wstring _lastDiagnosticText;
    std::wstring _initialNotice;
};
