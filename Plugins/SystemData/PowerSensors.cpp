#include "PowerSensors.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cwchar>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <utility>

// clang-format off
#include <initguid.h>
#include <poclass.h>
#include <emi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <powrprof.h>
#include <setupapi.h>
#include <winioctl.h>
// clang-format on

namespace
{
constexpr size_t kInterfaceDetailBytes    = 1024;
constexpr double kAbsoluteZeroC           = -273.15;
constexpr double kMinimumPlausibleC       = -40.0;
constexpr double kMaximumPlausibleC       = 150.0;
constexpr double kMaximumPlausibleW       = 5000.0;
constexpr ULONGLONG kEmiRetryMilliseconds = 30'000;
constexpr ULONGLONG kPdhRetryMilliseconds = 30'000;

void CopyWide(wchar_t* destination, size_t destinationCount, const wchar_t* source) noexcept;
void CopyWideBounded(wchar_t* destination, size_t destinationCount, const wchar_t* source, size_t sourceMaxCharacters) noexcept;
[[nodiscard]] bool GetInterfacePath(HDEVINFO set, SP_DEVICE_INTERFACE_DATA& data, wchar_t* path, size_t pathCount) noexcept;

[[nodiscard]] bool ContainsWideIgnoreCase(const wchar_t* haystack, const wchar_t* needle) noexcept
{
    if (! haystack || ! needle || needle[0] == L'\0')
    {
        return false;
    }
    const size_t haystackLength = wcslen(haystack);
    const size_t needleLength   = wcslen(needle);
    if (needleLength > haystackLength)
    {
        return false;
    }
    for (size_t offset = 0; offset + needleLength <= haystackLength; ++offset)
    {
        if (CompareStringOrdinal(haystack + offset, static_cast<int>(needleLength), needle, static_cast<int>(needleLength), TRUE) == CSTR_EQUAL)
        {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool EndsWithWideIgnoreCase(const wchar_t* text, const wchar_t* suffix) noexcept
{
    const size_t textLength   = wcslen(text);
    const size_t suffixLength = wcslen(suffix);
    return textLength >= suffixLength &&
           CompareStringOrdinal(text + textLength - suffixLength, static_cast<int>(suffixLength), suffix, static_cast<int>(suffixLength), TRUE) == CSTR_EQUAL;
}

[[nodiscard]] bool ReadEmiV2Channel(std::span<const std::byte>& bytes, EMI_MEASUREMENT_UNIT& unit, wchar_t (&name)[kRedXePowerNameCharacters]) noexcept
{
    constexpr size_t nameOffset     = offsetof(EMI_CHANNEL_V2, ChannelName);
    constexpr size_t nameSizeOffset = offsetof(EMI_CHANNEL_V2, ChannelNameSize);
    if (bytes.size() < nameOffset)
        return false;
    USHORT nameSize = 0;
    std::memcpy(&unit, bytes.data(), sizeof(unit));
    std::memcpy(&nameSize, bytes.data() + nameSizeOffset, sizeof(nameSize));
    if (nameSize > bytes.size() - nameOffset || nameSize % sizeof(wchar_t) != 0)
        return false;
    const size_t nameBytes = std::min<size_t>(nameSize, sizeof(name) - sizeof(wchar_t));
    std::memcpy(name, bytes.data() + nameOffset, nameBytes);
    name[nameBytes / sizeof(wchar_t)] = L'\0';
    bytes                             = bytes.subspan(nameOffset + nameSize);
    return true;
}

template <typename Visitor> [[nodiscard]] bool ReadEmiV2Channels(std::span<const std::byte> bytes, uint16_t channels, Visitor visit) noexcept
{
    if (channels == 0 || channels > kRedXeMaximumEmiChannels)
        return false;
    for (uint16_t channel = 0; channel < channels; ++channel)
    {
        wchar_t name[kRedXePowerNameCharacters]{};
        EMI_MEASUREMENT_UNIT unit{};
        if (! ReadEmiV2Channel(bytes, unit, name))
            return false;
        visit(channel, unit, name);
    }
    return true;
}

[[nodiscard]] bool ReadEmiV1Metadata(std::span<const std::byte> bytes,
                                     wchar_t (&sensorName)[kRedXePowerNameCharacters],
                                     wchar_t (&meteredName)[kRedXePowerNameCharacters]) noexcept
{
    constexpr size_t nameOffset = offsetof(EMI_METADATA_V1, MeteredHardwareName);
    if (bytes.size() < nameOffset)
        return false;
    EMI_METADATA_V1 metadata{};
    std::memcpy(&metadata, bytes.data(), nameOffset);
    if (metadata.MeasurementUnit != EmiMeasurementUnitPicowattHours || metadata.MeteredHardwareNameSize > bytes.size() - nameOffset ||
        metadata.MeteredHardwareNameSize % sizeof(wchar_t) != 0)
        return false;
    CopyWideBounded(sensorName, std::size(sensorName), metadata.HardwareModel, EMI_NAME_MAX);
    const size_t nameBytes = std::min<size_t>(metadata.MeteredHardwareNameSize, sizeof(meteredName) - sizeof(wchar_t));
    std::memcpy(meteredName, bytes.data() + nameOffset, nameBytes);
    meteredName[nameBytes / sizeof(wchar_t)] = L'\0';
    return true;
}

class EmiDeviceSelection final
{
public:
    explicit EmiDeviceSelection(RedXePowerState& state) noexcept : _state(state)
    {
    }
    EmiDeviceSelection(const EmiDeviceSelection&)            = delete;
    EmiDeviceSelection& operator=(const EmiDeviceSelection&) = delete;

    void Consider(RedXeEmiDevice&& candidate, const wchar_t* name, bool hasPackage, bool hasCore, int32_t totalChannel, bool unnamedSingleChannel) noexcept
    {
        if (hasPackage && _state.emiDeviceCount < _state.emiDevices.size())
        {
            _state.emiDevices[_state.emiDeviceCount++] = std::move(candidate);
            if (_state.emiSensorName[0] == L'\0')
                CopyWide(_state.emiSensorName, std::size(_state.emiSensorName), name);
            return;
        }
        if (! hasPackage && ! _fallback.handle && (totalChannel >= 0 || unnamedSingleChannel))
        {
            const size_t chosen                = totalChannel >= 0 ? static_cast<size_t>(totalChannel) : 0U;
            candidate.channelIsPackage[chosen] = true;
            _fallback                          = std::move(candidate);
            _fallbackHasCore                   = hasCore;
            CopyWide(_fallbackName, std::size(_fallbackName), name);
            return;
        }
        _skippedCore |= hasCore;
    }

    void Finish() noexcept
    {
        if (_state.emiDeviceCount == 0 && _fallback.handle)
        {
            _state.emiDevices[0]  = std::move(_fallback);
            _state.emiDeviceCount = 1;
            CopyWide(_state.emiSensorName, std::size(_state.emiSensorName), _fallbackName);
        }
        else
            _skippedCore |= _fallbackHasCore;
        _state.emiPartialCoreSkipped = _skippedCore;
    }

private:
    RedXePowerState& _state;
    RedXeEmiDevice _fallback;
    wchar_t _fallbackName[kRedXePowerNameCharacters]{};
    bool _fallbackHasCore = false;
    bool _skippedCore     = false;
};

void ResetEmiDevices(RedXePowerState& state, ULONGLONG now) noexcept
{
    for (auto& device : state.emiDevices)
    {
        device.handle.reset();
        device.channelCount = 0;
        device.channelIsPackage.fill(false);
        device.channelIsCore.fill(false);
        device.prevEnergy.fill(0);
        device.prevTime.fill(0);
    }
    state.emiDeviceCount        = 0;
    state.emiHasPrev            = false;
    state.emiPartialCoreSkipped = false;
    state.emiSensorName[0]      = L'\0';
    ++state.emiGeneration;
    state.emiRetryAfter = now + kEmiRetryMilliseconds;
}

[[nodiscard]] bool EnsureEmiReady(RedXePowerState& state, ULONGLONG now) noexcept
{
    if (state.emiDeviceCount > 0)
    {
        return true;
    }
    if (state.emiUnavailable || now < state.emiRetryAfter)
    {
        return false;
    }
    const HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVICE_ENERGY_METER, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
    {
        state.emiUnavailable = true;
        return false;
    }
    auto destroy = wil::scope_exit([&] { (void)SetupDiDestroyDeviceInfoList(set); });

    EmiDeviceSelection selection(state);

    for (DWORD index = 0; index < 256; ++index)
    {
        SP_DEVICE_INTERFACE_DATA data{};
        data.cbSize = static_cast<DWORD>(sizeof(data));
        if (SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVICE_ENERGY_METER, index, &data) == FALSE)
        {
            break;
        }
        wchar_t path[kRedXeBatteryPathCharacters]{};
        if (! GetInterfacePath(set, data, path, std::size(path)))
        {
            continue;
        }
        wil::unique_hfile handle{CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr)};
        if (! handle)
        {
            continue;
        }
        EMI_VERSION version{};
        DWORD returned = 0;
        if (! state.deviceIo.Query(handle, IOCTL_EMI_GET_VERSION, nullptr, 0, state.emiIoBuffer.data(), sizeof(EMI_VERSION), &returned) ||
            returned < sizeof(EMI_VERSION))
        {
            continue;
        }
        std::memcpy(&version, state.emiIoBuffer.data(), sizeof(version));
        if (version.EmiVersion != EMI_VERSION_V1 && version.EmiVersion != EMI_VERSION_V2)
        {
            continue;
        }
        EMI_METADATA_SIZE metaSize{};
        if (! state.deviceIo.Query(handle, IOCTL_EMI_GET_METADATA_SIZE, nullptr, 0, state.emiIoBuffer.data(), sizeof(EMI_METADATA_SIZE), &returned) ||
            returned < sizeof(EMI_METADATA_SIZE))
        {
            continue;
        }
        std::memcpy(&metaSize, state.emiIoBuffer.data(), sizeof(metaSize));
        if (metaSize.MetadataSize == 0 || metaSize.MetadataSize > state.emiIoBuffer.size())
        {
            continue;
        }
        if (! state.deviceIo.Query(handle, IOCTL_EMI_GET_METADATA, nullptr, 0, state.emiIoBuffer.data(), metaSize.MetadataSize, &returned) ||
            returned < metaSize.MetadataSize)
        {
            continue;
        }

        RedXeEmiDevice candidate{};
        wchar_t sensorName[kRedXePowerNameCharacters]{};
        bool hasPackage           = false;
        bool hasCore              = false;
        int32_t totalChannel      = -1;
        bool unnamedSingleChannel = false;

        if (version.EmiVersion == EMI_VERSION_V1)
        {
            wchar_t meteredName[kRedXePowerNameCharacters]{};
            if (! ReadEmiV1Metadata({state.emiIoBuffer.data(), returned}, sensorName, meteredName))
                continue;
            candidate.channelCount              = 1;
            const RedXeCpuPowerChannelRole role = RedXeClassifyCpuPowerChannel(meteredName);
            if (role == RedXeCpuPowerChannelRole::Package)
            {
                candidate.channelIsPackage[0] = true;
                hasPackage                    = true;
            }
            else if (role == RedXeCpuPowerChannelRole::Core)
            {
                candidate.channelIsCore[0] = true;
                hasCore                    = true;
            }
            else if (role == RedXeCpuPowerChannelRole::Total)
            {
                totalChannel = 0;
            }
            else if (meteredName[0] == L'\0')
            {
                unnamedSingleChannel = true;
            }
        }
        else
        {
            if (returned < FIELD_OFFSET(EMI_METADATA_V2, Channels))
            {
                continue;
            }
            const auto* metaV2      = reinterpret_cast<const EMI_METADATA_V2*>(state.emiIoBuffer.data());
            const uint16_t channels = metaV2->ChannelCount;
            if (channels == 0 || channels > kRedXeMaximumEmiChannels ||
                static_cast<size_t>(channels) * sizeof(EMI_CHANNEL_MEASUREMENT_DATA) > state.emiIoBuffer.size())
            {
                continue;
            }
            CopyWideBounded(sensorName, std::size(sensorName), metaV2->HardwareModel, EMI_NAME_MAX);
            auto records = std::span<const std::byte>{state.emiIoBuffer.data(), returned}.subspan(offsetof(EMI_METADATA_V2, Channels));
            wchar_t firstChannelName[kRedXePowerNameCharacters]{};
            const bool valid = ReadEmiV2Channels(records,
                                                 channels,
                                                 [&](uint16_t channel, EMI_MEASUREMENT_UNIT unit, const wchar_t* channelName) noexcept
            {
                if (channel == 0)
                {
                    CopyWide(firstChannelName, std::size(firstChannelName), channelName);
                }
                if (unit == EmiMeasurementUnitPicowattHours)
                {
                    const RedXeCpuPowerChannelRole role = RedXeClassifyCpuPowerChannel(channelName);
                    if (role == RedXeCpuPowerChannelRole::Package)
                    {
                        candidate.channelIsPackage[channel] = true;
                        hasPackage                          = true;
                    }
                    else if (role == RedXeCpuPowerChannelRole::Core)
                    {
                        candidate.channelIsCore[channel] = true;
                        hasCore                          = true;
                    }
                    else if (role == RedXeCpuPowerChannelRole::Total && totalChannel < 0)
                    {
                        totalChannel = static_cast<int32_t>(channel);
                    }
                }
            });
            if (! valid)
                continue;
            candidate.channelCount = channels;
            if (! hasPackage && ! hasCore && totalChannel < 0 && candidate.channelCount == 1 && firstChannelName[0] == L'\0')
            {
                unnamedSingleChannel = true;
            }
        }

        candidate.handle = std::move(handle);
        selection.Consider(std::move(candidate), sensorName, hasPackage, hasCore, totalChannel, unnamedSingleChannel);
    }

    selection.Finish();
    if (state.emiDeviceCount == 0)
    {
        state.emiUnavailable = true;
        return false;
    }
    state.emiHasPrev = false;
    ++state.emiGeneration;
    return true;
}

[[nodiscard]] bool SampleCpuPowerEmi(RedXePowerState& state, ULONGLONG now) noexcept
{
    if (! EnsureEmiReady(state, now))
    {
        return false;
    }

    const bool priming     = ! state.emiHasPrev;
    double pkgWatts        = 0.0;
    bool hasPkg            = false;
    double coreWatts       = 0.0;
    bool hasCore           = false;
    uint64_t totalChannels = 0;

    for (uint32_t d = 0; d < state.emiDeviceCount; ++d)
    {
        RedXeEmiDevice& dev = state.emiDevices[d];
        const DWORD needed  = static_cast<DWORD>(static_cast<size_t>(dev.channelCount) * sizeof(EMI_CHANNEL_MEASUREMENT_DATA));
        if (needed == 0 || needed > state.emiIoBuffer.size())
        {
            ResetEmiDevices(state, now);
            return false;
        }
        DWORD returned = 0;
        if (! state.deviceIo.Query(dev.handle, IOCTL_EMI_GET_MEASUREMENT, nullptr, 0, state.emiIoBuffer.data(), needed, &returned) || returned < needed)
        {
            ResetEmiDevices(state, now);
            return false;
        }
        const auto* data = reinterpret_cast<const EMI_CHANNEL_MEASUREMENT_DATA*>(state.emiIoBuffer.data());
        for (uint16_t channel = 0; channel < dev.channelCount; ++channel)
        {
            if (! priming)
            {
                if (dev.channelIsPackage[channel])
                {
                    double chWatts = 0.0;
                    if (RedXeComputeEmiWatts(dev.prevEnergy[channel], data[channel].AbsoluteEnergy, dev.prevTime[channel], data[channel].AbsoluteTime, chWatts))
                    {
                        pkgWatts += chWatts;
                        hasPkg = true;
                    }
                }
                else if (dev.channelIsCore[channel] && ! state.emiPartialCoreSkipped)
                {
                    double chWatts = 0.0;
                    if (RedXeComputeEmiWatts(dev.prevEnergy[channel], data[channel].AbsoluteEnergy, dev.prevTime[channel], data[channel].AbsoluteTime, chWatts))
                    {
                        coreWatts += chWatts;
                        hasCore = true;
                    }
                }
            }
            dev.prevEnergy[channel] = data[channel].AbsoluteEnergy;
            dev.prevTime[channel]   = data[channel].AbsoluteTime;
        }
        totalChannels += dev.channelCount;
    }

    state.cpuPower.channelCount = totalChannels;
    state.cpuPower.sourceKind   = kRedXeCpuPowerSourceEmi;
    CopyWide(state.cpuPower.sensorName, std::size(state.cpuPower.sensorName), state.emiSensorName);
    if (priming)
    {
        state.emiHasPrev = true;
        return true;
    }
    state.cpuPower.packageWatts    = hasPkg ? pkgWatts : 0.0;
    state.cpuPower.hasPackageWatts = hasPkg;
    state.cpuPower.coreWatts       = hasCore ? coreWatts : 0.0;
    state.cpuPower.hasCoreWatts    = hasCore;
    return true;
}

template <typename Collect, typename Read> [[nodiscard]] bool CollectCpuPowerPdh(RedXePowerState& state, ULONGLONG now, Collect collect, Read read) noexcept
{
    ++state.cpuPowerPdhCollections;
    if (collect() != ERROR_SUCCESS)
    {
        state.cpuPowerPdhHasPriorCollect = false;
        state.cpuPowerPdhRetryAfter      = now + kPdhRetryMilliseconds;
        return false;
    }
    if (! std::exchange(state.cpuPowerPdhHasPriorCollect, true))
        return false;
    DWORD bufferBytes       = static_cast<DWORD>(state.cpuPowerPdhBuffer.size());
    DWORD itemCount         = 0;
    auto* items             = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(state.cpuPowerPdhBuffer.data());
    const PDH_STATUS status = read(&bufferBytes, &itemCount, items);
    if (status == PDH_MORE_DATA)
    {
        // A fixed-size collector cannot accept this counter set. Avoid retrying the same oversized response each sample.
        state.cpuPowerPdhUnavailable     = true;
        state.cpuPowerPdhHasPriorCollect = false;
        state.cpuPowerPdhCounter         = nullptr;
        state.cpuPowerPdhQuery.reset();
        return false;
    }
    if (status != ERROR_SUCCESS || itemCount == 0 || itemCount > state.cpuPowerPdhBuffer.size() / sizeof(PDH_FMT_COUNTERVALUE_ITEM_W))
    {
        state.cpuPowerPdhHasPriorCollect = false;
        state.cpuPowerPdhRetryAfter      = now + kPdhRetryMilliseconds;
        return false;
    }
    double pkgWatts   = 0.0;
    bool hasPkg       = false;
    double coreWatts  = 0.0;
    bool hasCore      = false;
    double totalWatts = 0.0;
    bool hasTotal     = false;
    for (DWORD index = 0; index < itemCount; ++index)
    {
        if (items[index].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && items[index].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
        {
            continue;
        }
        const double mw    = items[index].FmtValue.doubleValue;
        const double watts = mw / 1000.0;
        if (! std::isfinite(watts) || watts < 0.0 || watts > kMaximumPlausibleW)
        {
            continue;
        }
        switch (RedXeClassifyCpuPowerChannel(items[index].szName))
        {
            case RedXeCpuPowerChannelRole::Package:
                pkgWatts += watts;
                hasPkg = true;
                break;
            case RedXeCpuPowerChannelRole::Core:
                coreWatts += watts;
                hasCore = true;
                break;
            case RedXeCpuPowerChannelRole::Total:
                if (watts > 0.0)
                {
                    totalWatts = watts;
                    hasTotal   = true;
                }
                break;
            case RedXeCpuPowerChannelRole::Other:
            default: break;
        }
    }
    if (! hasPkg && hasTotal)
    {
        pkgWatts = totalWatts;
        hasPkg   = true;
    }
    state.cpuPower.channelCount = itemCount;
    state.cpuPower.sourceKind   = kRedXeCpuPowerSourcePdh;
    CopyWide(state.cpuPower.sensorName, std::size(state.cpuPower.sensorName), L"Energy Meter");
    state.cpuPower.packageWatts    = hasPkg ? pkgWatts : 0.0;
    state.cpuPower.hasPackageWatts = hasPkg;
    state.cpuPower.coreWatts       = hasCore ? coreWatts : 0.0;
    state.cpuPower.hasCoreWatts    = hasCore;
    return hasPkg || hasCore;
}
[[nodiscard]] bool SampleCpuPowerPdh(RedXePowerState& state, ULONGLONG now) noexcept
{
    if (state.cpuPowerPdhUnavailable || now < state.cpuPowerPdhRetryAfter)
    {
        return false;
    }
    if (! state.cpuPowerPdhQuery)
    {
        RedXePdhQuery query;
        PDH_HCOUNTER counter = nullptr;
        if (PdhOpenQueryW(nullptr, 0, query.put()) != ERROR_SUCCESS || ! query)
        {
            state.cpuPowerPdhUnavailable = true;
            return false;
        }
        if (PdhAddEnglishCounterW(query.get(), L"\\Energy Meter(*)\\Power", 0, &counter) != ERROR_SUCCESS || ! counter)
        {
            state.cpuPowerPdhUnavailable = true;
            return false;
        }
        state.cpuPowerPdhQuery   = std::move(query);
        state.cpuPowerPdhCounter = counter;
    }
    return CollectCpuPowerPdh(state, now, [&]() noexcept {
        return PdhCollectQueryData(state.cpuPowerPdhQuery.get());
    }, [&](DWORD* bytes, DWORD* count, PDH_FMT_COUNTERVALUE_ITEM_W* items) noexcept {
        return PdhGetFormattedCounterArrayW(state.cpuPowerPdhCounter, PDH_FMT_DOUBLE, bytes, count, items);
    });
}

void CopyWide(wchar_t* destination, size_t destinationCount, const wchar_t* source) noexcept
{
    if (! destination || destinationCount == 0)
    {
        return;
    }
    destination[0] = L'\0';
    if (! source)
    {
        return;
    }
    size_t index = 0;
    while (index + 1 < destinationCount && source[index] != L'\0')
    {
        destination[index] = source[index];
        ++index;
    }
    destination[index] = L'\0';
}

void CopyWideBounded(wchar_t* destination, size_t destinationCount, const wchar_t* source, size_t sourceMaxCharacters) noexcept
{
    if (! destination || destinationCount == 0)
    {
        return;
    }
    destination[0] = L'\0';
    if (! source || sourceMaxCharacters == 0)
    {
        return;
    }
    size_t index = 0;
    while (index + 1 < destinationCount && index < sourceMaxCharacters && source[index] != L'\0')
    {
        destination[index] = source[index];
        ++index;
    }
    destination[index] = L'\0';
}

[[nodiscard]] bool WideEquals(const wchar_t* left, const wchar_t* right) noexcept
{
    if (! left || ! right)
    {
        return left == right;
    }
    while (*left != L'\0' && *right != L'\0')
    {
        if (*left != *right)
        {
            return false;
        }
        ++left;
        ++right;
    }
    return *left == *right;
}

[[nodiscard]] bool TenthsKelvinToCelsius(ULONG tenthsKelvin, double& celsius) noexcept
{
    if (tenthsKelvin == 0)
    {
        return false;
    }
    celsius = (static_cast<double>(tenthsKelvin) / 10.0) + kAbsoluteZeroC;
    return celsius >= kMinimumPlausibleC && celsius <= kMaximumPlausibleC;
}

[[nodiscard]] uint32_t CountDeviceInterfaces(const GUID& guid) noexcept
{
    const HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
    {
        return 0;
    }
    auto destroy   = wil::scope_exit([&] { (void)SetupDiDestroyDeviceInfoList(set); });
    uint32_t count = 0;
    for (;;)
    {
        SP_DEVICE_INTERFACE_DATA data{};
        data.cbSize = static_cast<DWORD>(sizeof(data));
        if (SetupDiEnumDeviceInterfaces(set, nullptr, &guid, count, &data) == FALSE)
        {
            break;
        }
        ++count;
        if (count >= 128)
        {
            break;
        }
    }
    return count;
}

[[nodiscard]] bool GetInterfacePath(HDEVINFO set, SP_DEVICE_INTERFACE_DATA& data, wchar_t* path, size_t pathCount) noexcept
{
    if (! path || pathCount == 0)
    {
        return false;
    }
    path[0]      = L'\0';
    DWORD needed = 0;
    SetupDiGetDeviceInterfaceDetailW(set, &data, nullptr, 0, &needed, nullptr);
    if (needed < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) || needed > kInterfaceDetailBytes)
    {
        return false;
    }
    alignas(SP_DEVICE_INTERFACE_DETAIL_DATA_W) std::array<std::byte, kInterfaceDetailBytes> detailBytes{};
    auto* detail   = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detailBytes.data());
    detail->cbSize = static_cast<DWORD>(sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W));
    if (SetupDiGetDeviceInterfaceDetailW(set, &data, detail, needed, nullptr, nullptr) == FALSE)
    {
        return false;
    }
    CopyWide(path, pathCount, detail->DevicePath);
    return path[0] != L'\0';
}

RedXeBatteryCache* FindBatteryCache(RedXePowerState& state, const wchar_t* path) noexcept
{
    for (RedXeBatteryCache& cache : state.batteryCache)
    {
        if (cache.open && WideEquals(cache.devicePath, path))
        {
            return &cache;
        }
    }
    return nullptr;
}

RedXeBatteryCache* AllocateBatteryCache(RedXePowerState& state) noexcept
{
    for (RedXeBatteryCache& cache : state.batteryCache)
    {
        if (! cache.open)
        {
            return &cache;
        }
    }
    return nullptr;
}

void CloseBatteryCache(RedXeBatteryCache& cache) noexcept
{
    cache.handle.reset();
    cache.devicePath[0] = L'\0';
    cache.tag           = 0;
    cache.open          = false;
    cache.tagValid      = false;
    cache.used          = false;
}

bool RefreshBatteryTag(RedXePowerState& state, RedXeBatteryCache& cache) noexcept
{
    ULONG timeout  = 0;
    ULONG tag      = 0;
    DWORD returned = 0;
    if (! state.deviceIo.Query(
            cache.handle, IOCTL_BATTERY_QUERY_TAG, &timeout, static_cast<DWORD>(sizeof(timeout)), &tag, static_cast<DWORD>(sizeof(tag)), &returned) ||
        returned < sizeof(tag) || tag == BATTERY_TAG_INVALID)
    {
        cache.tagValid = false;
        cache.tag      = 0;
        return false;
    }
    cache.tag      = tag;
    cache.tagValid = true;
    return true;
}

bool QueryBatteryInformation(
    RedXePowerState& state, RedXeBatteryCache& cache, BATTERY_QUERY_INFORMATION_LEVEL level, void* output, DWORD outputBytes, DWORD* returned) noexcept
{
    BATTERY_QUERY_INFORMATION query{};
    query.BatteryTag       = cache.tag;
    query.InformationLevel = level;
    query.AtRate           = 0;
    return state.deviceIo.Query(cache.handle, IOCTL_BATTERY_QUERY_INFORMATION, &query, static_cast<DWORD>(sizeof(query)), output, outputBytes, returned);
}

void FillBatteryRow(RedXePowerState& state, RedXeBatteryCache& cache, RedXeBatteryRow& row) noexcept
{
    row = {};
    CopyWide(row.deviceId, std::size(row.deviceId), cache.devicePath);
    row.tag = cache.tag;

    BATTERY_INFORMATION information{};
    DWORD returned = 0;
    if (QueryBatteryInformation(state, cache, BatteryInformation, &information, static_cast<DWORD>(sizeof(information)), &returned) &&
        returned >= sizeof(information))
    {
        row.relativeCapacity = (information.Capabilities & BATTERY_CAPACITY_RELATIVE) != 0 ? 1 : 0;
        row.hasRelative      = true;
        if (information.DesignedCapacity != BATTERY_UNKNOWN_CAPACITY)
        {
            row.designedCapacity = information.DesignedCapacity;
            row.hasDesigned      = true;
        }
        if (information.FullChargedCapacity != BATTERY_UNKNOWN_CAPACITY)
        {
            row.fullChargedCapacity = information.FullChargedCapacity;
            row.hasFullCharged      = true;
        }
        if (information.CycleCount != 0)
        {
            row.cycleCount    = information.CycleCount;
            row.hasCycleCount = true;
        }
        wchar_t chemistry[kRedXeChemistryCharacters]{};
        for (size_t index = 0; index < 4 && index + 1 < std::size(chemistry); ++index)
        {
            const char character = static_cast<char>(information.Chemistry[index]);
            if (character == '\0')
            {
                break;
            }
            chemistry[index] = static_cast<wchar_t>(character);
        }
        if (chemistry[0] != L'\0')
        {
            CopyWide(row.chemistry, std::size(row.chemistry), chemistry);
        }
    }

    wchar_t name[MAX_BATTERY_STRING_SIZE / sizeof(wchar_t)]{};
    if (QueryBatteryInformation(state, cache, BatteryDeviceName, name, static_cast<DWORD>(sizeof(name)), &returned) && returned >= sizeof(wchar_t) &&
        name[0] != L'\0')
    {
        CopyWide(row.deviceName, std::size(row.deviceName), name);
    }

    ULONG temperature = 0;
    if (QueryBatteryInformation(state, cache, BatteryTemperature, &temperature, static_cast<DWORD>(sizeof(temperature)), &returned) &&
        returned >= sizeof(temperature))
    {
        double celsius = 0.0;
        if (TenthsKelvinToCelsius(temperature, celsius))
        {
            row.temperatureC   = celsius;
            row.hasTemperature = true;
        }
    }

    ULONG estimated = 0;
    if (QueryBatteryInformation(state, cache, BatteryEstimatedTime, &estimated, static_cast<DWORD>(sizeof(estimated)), &returned) &&
        returned >= sizeof(estimated) && estimated != BATTERY_UNKNOWN_TIME)
    {
        row.estimatedTimeSeconds = estimated;
        row.hasEstimatedTime     = true;
    }

    BATTERY_WAIT_STATUS wait{};
    wait.BatteryTag   = cache.tag;
    wait.Timeout      = 0;
    wait.LowCapacity  = 0;
    wait.HighCapacity = BATTERY_UNKNOWN_CAPACITY;
    BATTERY_STATUS status{};
    if (state.deviceIo.Query(
            cache.handle, IOCTL_BATTERY_QUERY_STATUS, &wait, static_cast<DWORD>(sizeof(wait)), &status, static_cast<DWORD>(sizeof(status)), &returned) &&
        returned >= sizeof(status))
    {
        row.powerState    = status.PowerState;
        row.hasPowerState = true;
        if (status.Capacity != BATTERY_UNKNOWN_CAPACITY)
        {
            row.currentCapacity = status.Capacity;
            row.hasCurrent      = true;
        }
        if (status.Voltage != BATTERY_UNKNOWN_VOLTAGE)
        {
            row.voltageMv  = status.Voltage;
            row.hasVoltage = true;
        }
        if (status.Rate != static_cast<LONG>(BATTERY_UNKNOWN_RATE))
        {
            row.rateMw  = static_cast<double>(status.Rate);
            row.hasRate = true;
        }
    }
}
} // namespace

RedXePowerState::RedXePowerState() noexcept  = default;
RedXePowerState::~RedXePowerState() noexcept = default;

#if defined(REDXE_SYSTEMDATA_TEST_API)
extern "C" __declspec(dllexport) BOOL WINAPI RedXeSystemDataTestReadEmiV2(
    const void* data, uint32_t bytes, uint32_t* consumedBytes, uint32_t* measurementUnit, wchar_t* name, uint32_t nameCapacity) noexcept
{
    if (! data || ! consumedBytes || ! measurementUnit || ! name || nameCapacity == 0)
        return FALSE;
    std::span<const std::byte> remaining{static_cast<const std::byte*>(data), bytes};
    EMI_MEASUREMENT_UNIT unit{};
    wchar_t decoded[kRedXePowerNameCharacters]{};
    if (! ReadEmiV2Channel(remaining, unit, decoded))
        return FALSE;
    *consumedBytes   = bytes - static_cast<uint32_t>(remaining.size());
    *measurementUnit = static_cast<uint32_t>(unit);
    CopyWide(name, nameCapacity, decoded);
    return TRUE;
}

extern "C" __declspec(dllexport) BOOL WINAPI RedXeSystemDataTestEmiV2Channels(const void* data, uint32_t bytes, uint16_t channels) noexcept
{
    return data && ReadEmiV2Channels({static_cast<const std::byte*>(data), bytes}, channels, [](uint16_t, EMI_MEASUREMENT_UNIT, const wchar_t*) noexcept {});
}

extern "C" __declspec(dllexport) HRESULT WINAPI RedXeSystemDataTestEmiSelection() noexcept
{
    constexpr wchar_t metered[] = L"CPU Package";
    constexpr size_t headerSize = offsetof(EMI_METADATA_V1, MeteredHardwareName);
    EMI_METADATA_V1 header{};
    header.MeasurementUnit         = EmiMeasurementUnitPicowattHours;
    header.MeteredHardwareNameSize = static_cast<USHORT>(sizeof(metered));
    header.HardwareModel[0]        = L'A';
    std::array<std::byte, headerSize + sizeof(metered)> bytes{};
    std::memcpy(bytes.data(), &header, headerSize);
    std::memcpy(bytes.data() + headerSize, metered, sizeof(metered));
    wchar_t sensorName[kRedXePowerNameCharacters]{};
    wchar_t meteredName[kRedXePowerNameCharacters]{};
    if (! ReadEmiV1Metadata(bytes, sensorName, meteredName) || wcscmp(sensorName, L"A") != 0 || wcscmp(meteredName, metered) != 0 ||
        ReadEmiV1Metadata(std::span<const std::byte>{bytes}.first(bytes.size() - 1), sensorName, meteredName))
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);

    const auto candidate = [](bool core) noexcept
    {
        RedXeEmiDevice result{};
        result.handle.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        result.channelCount     = 2;
        result.channelIsCore[1] = core;
        return result;
    };
    const std::unique_ptr<RedXePowerState> state{new (std::nothrow) RedXePowerState};
    if (! state)
        return E_OUTOFMEMORY;
    {
        EmiDeviceSelection selection(*state);
        auto fallback = candidate(true);
        if (! fallback.handle)
            return HRESULT_FROM_WIN32(GetLastError());
        selection.Consider(std::move(fallback), L"fallback", false, true, 0, false);
        selection.Finish();
    }
    if (state->emiDeviceCount != 1 || state->emiPartialCoreSkipped || ! state->emiDevices[0].channelIsPackage[0] || ! state->emiDevices[0].channelIsCore[1])
        return E_UNEXPECTED;
    // Force measurement failure before the OS call, then verify the next sample does not enter discovery.
    state->emiDevices[0].handle.reset();
    constexpr ULONGLONG now = 100;
    if (SampleCpuPowerEmi(*state, now) || state->emiDeviceCount != 0 || state->emiHasPrev || state->emiRetryAfter != now + kEmiRetryMilliseconds ||
        SampleCpuPowerEmi(*state, now + 1) || state->emiGeneration != 1)
        return HRESULT_FROM_WIN32(ERROR_RETRY);

    EmiDeviceSelection selection(*state);
    for (size_t index = 0; index < kRedXeMaximumEmiDevices + 1; ++index)
    {
        const bool extraDevice = index == kRedXeMaximumEmiDevices;
        auto package           = candidate(extraDevice);
        if (! package.handle)
            return HRESULT_FROM_WIN32(GetLastError());
        package.channelIsPackage[0] = true;
        selection.Consider(std::move(package), L"package", true, extraDevice, -1, false);
    }
    selection.Finish();
    return state->emiDeviceCount == kRedXeMaximumEmiDevices && state->emiPartialCoreSkipped ? S_OK : E_UNEXPECTED;
}

extern "C" __declspec(dllexport) HRESULT WINAPI RedXeSystemDataTestPdhPower() noexcept
{
    const std::unique_ptr<RedXePowerState> state{new (std::nothrow) RedXePowerState};
    if (! state)
        return E_OUTOFMEMORY;
    constexpr ULONGLONG now = 100;
    uint32_t reads          = 0;
    wchar_t package[]       = L"CPU Package";
    wchar_t core[]          = L"RAPL_Package0_Core0_CORE";
    const auto collect      = []() noexcept { return static_cast<PDH_STATUS>(ERROR_SUCCESS); };
    const auto read         = [&](DWORD*, DWORD* count, PDH_FMT_COUNTERVALUE_ITEM_W* values) noexcept
    {
        ++reads;
        *count                         = 2;
        values[0].szName               = package;
        values[0].FmtValue.CStatus     = PDH_CSTATUS_VALID_DATA;
        values[0].FmtValue.doubleValue = std::numeric_limits<double>::quiet_NaN();
        values[1].szName               = core;
        values[1].FmtValue.CStatus     = PDH_CSTATUS_NEW_DATA;
        values[1].FmtValue.doubleValue = 94'000.0;
        return static_cast<PDH_STATUS>(ERROR_SUCCESS);
    };
    if (CollectCpuPowerPdh(*state, now, collect, read) || state->cpuPowerPdhCollections != 1 || reads != 0)
        return E_UNEXPECTED;
    if (! CollectCpuPowerPdh(*state, now + 1, collect, read) || state->cpuPowerPdhCollections != 2 || reads != 1 || state->cpuPower.hasPackageWatts ||
        ! state->cpuPower.hasCoreWatts || state->cpuPower.coreWatts != 94.0)
        return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    const auto tooLarge = [](DWORD*, DWORD*, PDH_FMT_COUNTERVALUE_ITEM_W*) noexcept { return static_cast<PDH_STATUS>(PDH_MORE_DATA); };
    if (CollectCpuPowerPdh(*state, now + 2, collect, tooLarge) || ! state->cpuPowerPdhUnavailable || state->cpuPowerPdhHasPriorCollect)
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    for (ULONGLONG tick = now + 3; tick < now + 8; ++tick)
    {
        if (SampleCpuPowerPdh(*state, tick) || state->cpuPowerPdhCollections != 3)
            return HRESULT_FROM_WIN32(ERROR_RETRY);
    }
    return S_OK;
}
#endif

RedXeCpuPowerChannelRole RedXeClassifyCpuPowerChannel(const wchar_t* channelName) noexcept
{
    if (! channelName || channelName[0] == L'\0')
    {
        return RedXeCpuPowerChannelRole::Other;
    }
    if (EndsWithWideIgnoreCase(channelName, L"_Total"))
    {
        return RedXeCpuPowerChannelRole::Total;
    }
    // Check explicit CPU sub-domains before package substrings because Windows RAPL names look like
    // "RAPL_Package0_Core0_CORE" or "RAPL_Package0_DRAM".
    if (EndsWithWideIgnoreCase(channelName, L"_CORE") || EndsWithWideIgnoreCase(channelName, L"_PP0"))
    {
        return RedXeCpuPowerChannelRole::Core;
    }
    if (ContainsWideIgnoreCase(channelName, L"_DRAM") || ContainsWideIgnoreCase(channelName, L"_PP1") || ContainsWideIgnoreCase(channelName, L"_GPU") ||
        ContainsWideIgnoreCase(channelName, L"_IGPU") || ContainsWideIgnoreCase(channelName, L"_UNCORE") || ContainsWideIgnoreCase(channelName, L"_PSYS") ||
        ContainsWideIgnoreCase(channelName, L"_GT"))
    {
        return RedXeCpuPowerChannelRole::Other;
    }
    if (EndsWithWideIgnoreCase(channelName, L"_PKG") || EndsWithWideIgnoreCase(channelName, L"Package") ||
        CompareStringOrdinal(channelName, -1, L"PKG", -1, TRUE) == CSTR_EQUAL)
    {
        return RedXeCpuPowerChannelRole::Package;
    }
    return RedXeCpuPowerChannelRole::Other;
}

bool RedXeComputeEmiWatts(uint64_t previousEnergyPWh, uint64_t currentEnergyPWh, uint64_t previousTime100ns, uint64_t currentTime100ns, double& watts) noexcept
{
    watts = 0.0;
    if (currentTime100ns <= previousTime100ns || currentEnergyPWh < previousEnergyPWh)
    {
        return false;
    }
    const uint64_t deltaEnergyPWh = currentEnergyPWh - previousEnergyPWh;
    const uint64_t deltaTime100ns = currentTime100ns - previousTime100ns;
    // 1 pWh = 3.6e-9 J, 100 ns = 1e-7 s => W = (dPWh * 3.6e-9) / (d100ns * 1e-7) = (dPWh * 0.036) / d100ns.
    const double computed = (static_cast<double>(deltaEnergyPWh) * 0.036) / static_cast<double>(deltaTime100ns);
    if (! std::isfinite(computed) || computed < 0.0 || computed > kMaximumPlausibleW)
    {
        return false;
    }
    watts = computed;
    return true;
}

void RedXePowerSampleSummary(RedXePowerState& state) noexcept
{
    state.summary = {};
    SYSTEM_POWER_STATUS power{};
    if (GetSystemPowerStatus(&power) != FALSE)
    {
        if (power.ACLineStatus == 0 || power.ACLineStatus == 1)
        {
            state.summary.acOnline = power.ACLineStatus;
            state.summary.hasAc    = true;
        }
        if (power.BatteryFlag != 255)
        {
            state.summary.batteryPresent    = (power.BatteryFlag & 128) == 0 ? 1 : 0;
            state.summary.hasBatteryPresent = true;
            state.summary.charging          = (power.BatteryFlag & 8) != 0 ? 1 : 0;
            state.summary.hasCharging       = true;
        }
        state.summary.batterySaver = (power.SystemStatusFlag & 1) != 0 ? 1 : 0;
        state.summary.hasSaver     = true;
        if (power.BatteryLifePercent != 255)
        {
            state.summary.chargePercent    = std::clamp(static_cast<double>(power.BatteryLifePercent), 0.0, 100.0);
            state.summary.hasChargePercent = true;
        }
        if (power.BatteryLifeTime != BATTERY_UNKNOWN_TIME)
        {
            state.summary.remainingSeconds = power.BatteryLifeTime;
            state.summary.hasRemaining     = true;
        }
        if (power.BatteryFullLifeTime != BATTERY_UNKNOWN_TIME)
        {
            state.summary.fullLifeSeconds = power.BatteryFullLifeTime;
            state.summary.hasFullLife     = true;
        }
    }

    SYSTEM_POWER_CAPABILITIES capabilities{};
    if (GetPwrCapabilities(&capabilities) != FALSE)
    {
        state.summary.systemS3         = capabilities.SystemS3 ? 1 : 0;
        state.summary.systemS4         = capabilities.SystemS4 ? 1 : 0;
        state.summary.hiberFilePresent = capabilities.HiberFilePresent ? 1 : 0;
        state.summary.thermalControl   = capabilities.ThermalControl ? 1 : 0;
        // Modern standby (S0 low-power idle). Without it a machine that reports SystemS3 == 0 looks unable to
        // sleep at all, which is wrong for most current laptops.
        state.summary.modernStandby          = capabilities.AoAc ? 1 : 0;
        state.summary.modernStandbyConnected = capabilities.AoAcConnectivitySupported ? 1 : 0;
        state.summary.hasCapabilities        = true;
    }
}

void RedXePowerSampleBatteries(RedXePowerState& state) noexcept
{
    for (RedXeBatteryCache& cache : state.batteryCache)
    {
        cache.used = false;
    }
    state.batteryCount       = 0;
    state.batteriesTruncated = false;

    const HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVICE_BATTERY, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
    {
        for (RedXeBatteryCache& cache : state.batteryCache)
        {
            if (cache.open && ! cache.used)
            {
                CloseBatteryCache(cache);
            }
        }
        return;
    }
    auto destroy = wil::scope_exit([&] { (void)SetupDiDestroyDeviceInfoList(set); });

    for (DWORD index = 0; index < kRedXeMaximumBatteries; ++index)
    {
        SP_DEVICE_INTERFACE_DATA data{};
        data.cbSize = static_cast<DWORD>(sizeof(data));
        if (SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVICE_BATTERY, index, &data) == FALSE)
        {
            break;
        }
        wchar_t path[kRedXeBatteryPathCharacters]{};
        if (! GetInterfacePath(set, data, path, std::size(path)))
        {
            continue;
        }
        RedXeBatteryCache* cache = FindBatteryCache(state, path);
        if (! cache)
        {
            cache = AllocateBatteryCache(state);
            if (! cache)
            {
                state.batteriesTruncated = true;
                break;
            }
            cache->handle.reset(CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
            if (! cache->handle)
            {
                CloseBatteryCache(*cache);
                continue;
            }
            CopyWide(cache->devicePath, std::size(cache->devicePath), path);
            cache->open     = true;
            cache->tagValid = false;
        }
        cache->used = true;
        if (! cache->tagValid && ! RefreshBatteryTag(state, *cache))
        {
            continue;
        }
        FillBatteryRow(state, *cache, state.batteries[state.batteryCount]);
        if (! state.batteries[state.batteryCount].hasPowerState && cache->tagValid)
        {
            cache->tagValid = false;
            if (RefreshBatteryTag(state, *cache))
            {
                FillBatteryRow(state, *cache, state.batteries[state.batteryCount]);
            }
        }
        ++state.batteryCount;
    }

    SP_DEVICE_INTERFACE_DATA extra{};
    extra.cbSize = static_cast<DWORD>(sizeof(extra));
    if (SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVICE_BATTERY, kRedXeMaximumBatteries, &extra) != FALSE)
    {
        state.batteriesTruncated = true;
    }

    for (RedXeBatteryCache& cache : state.batteryCache)
    {
        if (cache.open && ! cache.used)
        {
            CloseBatteryCache(cache);
        }
    }
}

void RedXePowerSampleAcpiThermals(RedXePowerState& state) noexcept
{
    state.acpiThermalCount      = 0;
    state.acpiThermalsTruncated = false;
    const HDEVINFO set          = SetupDiGetClassDevsW(&GUID_DEVICE_THERMAL_ZONE, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
    {
        return;
    }
    auto destroy = wil::scope_exit([&] { (void)SetupDiDestroyDeviceInfoList(set); });
    for (DWORD index = 0;; ++index)
    {
        SP_DEVICE_INTERFACE_DATA data{};
        data.cbSize = static_cast<DWORD>(sizeof(data));
        if (SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVICE_THERMAL_ZONE, index, &data) == FALSE)
        {
            break;
        }
        if (state.acpiThermalCount >= kRedXeMaximumAcpiThermals)
        {
            state.acpiThermalsTruncated = true;
            break;
        }
        wchar_t path[kRedXeBatteryPathCharacters]{};
        if (! GetInterfacePath(set, data, path, std::size(path)))
        {
            continue;
        }
        wil::unique_hfile zone{CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr)};
        if (! zone)
        {
            continue;
        }
        THERMAL_WAIT_READ wait{};
        wait.Timeout       = THERMAL_WAIT_READ_TIMEOUT_IMMEDIATE;
        ULONG tenthsKelvin = 0;
        DWORD returned     = 0;
        if (! state.deviceIo.Query(zone,
                                   IOCTL_THERMAL_READ_TEMPERATURE,
                                   &wait,
                                   static_cast<DWORD>(sizeof(wait)),
                                   &tenthsKelvin,
                                   static_cast<DWORD>(sizeof(tenthsKelvin)),
                                   &returned) ||
            returned < sizeof(tenthsKelvin))
        {
            continue;
        }
        double celsius = 0.0;
        if (! TenthsKelvinToCelsius(tenthsKelvin, celsius))
        {
            continue;
        }
        RedXeAcpiThermalRow& row = state.acpiThermals[state.acpiThermalCount];
        row                      = {};
        CopyWide(row.sensorId, std::size(row.sensorId), path);
        CopyWide(row.displayName, std::size(row.displayName), L"ACPI thermal zone");
        row.temperatureC = celsius;
        THERMAL_INFORMATION information{};
        if (state.deviceIo.Query(zone, IOCTL_THERMAL_QUERY_INFORMATION, nullptr, 0, &information, static_cast<DWORD>(sizeof(information)), &returned) &&
            returned >= sizeof(information))
        {
            double warning  = 0.0;
            double critical = 0.0;
            if (TenthsKelvinToCelsius(information.PassiveTripPoint, warning))
            {
                row.warningTemperatureC = warning;
                row.hasWarning          = true;
            }
            if (TenthsKelvinToCelsius(information.CriticalTripPoint, critical))
            {
                row.criticalTemperatureC = critical;
                row.hasCritical          = true;
            }
        }
        ++state.acpiThermalCount;
    }
}

void RedXePowerSampleFanPresence(RedXePowerState& state) noexcept
{
    state.fanInterfaceCount = CountDeviceInterfaces(GUID_DEVICE_FAN);
}

void RedXePowerSampleCpuPower(RedXePowerState& state) noexcept
{
    state.cpuPower      = {};
    const ULONGLONG now = GetTickCount64();
    if (SampleCpuPowerEmi(state, now))
    {
        return;
    }
    (void)SampleCpuPowerPdh(state, now);
}
