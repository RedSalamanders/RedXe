#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <windows.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

enum class SettingsReloadPhase : uint8_t
{
    Idle = 0,
    DeferredInSizeMove,
    DeferredMinimized,
};

struct SettingsReloadStamp final
{
    std::array<uint8_t, 16> fileId{};
    uint64_t volumeSerialNumber = 0;
    uint64_t lastWriteTime      = 0;
    uint64_t fileSize           = 0;
    bool hasExtendedIdentity    = false;

    bool operator==(const SettingsReloadStamp&) const noexcept = default;
};

class SettingsReloadState final
{
public:
    [[nodiscard]] constexpr SettingsReloadPhase Phase() const noexcept
    {
        return _phase;
    }

    [[nodiscard]] constexpr bool IsDeferred() const noexcept
    {
        return _phase != SettingsReloadPhase::Idle;
    }

    constexpr void DeferInSizeMove() noexcept
    {
        _phase = SettingsReloadPhase::DeferredInSizeMove;
        _deferredStamp.reset();
    }

    constexpr void DeferMinimized(const SettingsReloadStamp& stamp) noexcept
    {
        _phase         = SettingsReloadPhase::DeferredMinimized;
        _deferredStamp = stamp;
    }

    [[nodiscard]] constexpr bool MatchesDeferredMinimized(const SettingsReloadStamp& stamp) const noexcept
    {
        return _phase == SettingsReloadPhase::DeferredMinimized && _deferredStamp && *_deferredStamp == stamp;
    }

    constexpr void Clear() noexcept
    {
        _phase = SettingsReloadPhase::Idle;
        _deferredStamp.reset();
    }

private:
    SettingsReloadPhase _phase = SettingsReloadPhase::Idle;
    std::optional<SettingsReloadStamp> _deferredStamp;
};

class SettingsWatcher final
{
public:
    static constexpr UINT kSettingsChangedMessage = WM_APP + 2;

    SettingsWatcher() = default;
    ~SettingsWatcher();

    SettingsWatcher(const SettingsWatcher&)            = delete;
    SettingsWatcher& operator=(const SettingsWatcher&) = delete;
    SettingsWatcher(SettingsWatcher&&)                 = delete;
    SettingsWatcher& operator=(SettingsWatcher&&)      = delete;

    [[nodiscard]] HRESULT Start(HWND targetWindow, std::wstring_view settingsDirectory) noexcept;
    void AcknowledgeNotification() noexcept;
    void Stop() noexcept;

private:
    void WatchThread() noexcept;
    void PostSettingsChanged() noexcept;

    HWND _targetWindow = nullptr;
    std::wstring _settingsDirectory;
    wil::unique_event_nothrow _stopEvent;
    std::jthread _thread;
    std::atomic_bool _notificationPending = false;
};
