#include "PowerSensors.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cwchar>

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
constexpr DWORD kDeviceIoctlTimeoutMs  = 100;
constexpr DWORD kCancelDrainMs         = 1000;
constexpr size_t kInterfaceDetailBytes = 1024;
constexpr double kAbsoluteZeroC        = -273.15;
constexpr double kMinimumPlausibleC    = -40.0;
constexpr double kMaximumPlausibleC    = 150.0;
constexpr double kMaximumPlausibleW    = 5000.0;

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

[[nodiscard]] bool DeviceIoctlStateBuffer(
    RedXePowerState& state, HANDLE device, DWORD controlCode, void* input, DWORD inputBytes, void* output, DWORD outputBytes, DWORD* returned) noexcept
{
    if (returned)
    {
        *returned = 0;
    }
    if (! state.ioctlEvent || ! device || device == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    if (ResetEvent(state.ioctlEvent.get()) == FALSE)
    {
        return false;
    }
    state.emiOverlapped        = OVERLAPPED{};
    state.emiOverlapped.hEvent = state.ioctlEvent.get();
    const BOOL issued          = DeviceIoControl(device, controlCode, input, inputBytes, output, outputBytes, nullptr, &state.emiOverlapped);
    if (issued != FALSE)
    {
        DWORD bytes = 0;
        if (GetOverlappedResult(device, &state.emiOverlapped, &bytes, FALSE) == FALSE)
        {
            return false;
        }
        if (returned)
        {
            *returned = bytes;
        }
        return true;
    }
    if (GetLastError() != ERROR_IO_PENDING)
    {
        return false;
    }
    const DWORD wait = WaitForSingleObject(state.ioctlEvent.get(), kDeviceIoctlTimeoutMs);
    if (wait == WAIT_TIMEOUT)
    {
        (void)CancelIoEx(device, &state.emiOverlapped);
        (void)WaitForSingleObject(state.ioctlEvent.get(), kCancelDrainMs);
        return false;
    }
    if (wait != WAIT_OBJECT_0)
    {
        return false;
    }
    DWORD bytes = 0;
    if (GetOverlappedResult(device, &state.emiOverlapped, &bytes, FALSE) == FALSE)
    {
        return false;
    }
    if (returned)
    {
        *returned = bytes;
    }
    return true;
}

void ResetEmiDevices(RedXePowerState& state) noexcept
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
}

[[nodiscard]] bool EnsureEmiReady(RedXePowerState& state) noexcept
{
    if (state.emiDeviceCount > 0)
    {
        return true;
    }
    if (state.emiUnavailable)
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

    bool sawSkippedCoreDevice = false;
    RedXeEmiDevice fallbackDevice{};
    wchar_t fallbackName[kRedXePowerNameCharacters]{};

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
        if (! DeviceIoctlStateBuffer(state, handle.get(), IOCTL_EMI_GET_VERSION, nullptr, 0, state.emiIoBuffer.data(), sizeof(EMI_VERSION), &returned) ||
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
        if (! DeviceIoctlStateBuffer(
                state, handle.get(), IOCTL_EMI_GET_METADATA_SIZE, nullptr, 0, state.emiIoBuffer.data(), sizeof(EMI_METADATA_SIZE), &returned) ||
            returned < sizeof(EMI_METADATA_SIZE))
        {
            continue;
        }
        std::memcpy(&metaSize, state.emiIoBuffer.data(), sizeof(metaSize));
        if (metaSize.MetadataSize == 0 || metaSize.MetadataSize > state.emiIoBuffer.size())
        {
            continue;
        }
        if (! DeviceIoctlStateBuffer(state, handle.get(), IOCTL_EMI_GET_METADATA, nullptr, 0, state.emiIoBuffer.data(), metaSize.MetadataSize, &returned) ||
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
            if (returned < FIELD_OFFSET(EMI_METADATA_V1, MeteredHardwareName))
            {
                continue;
            }
            const auto* metaV1 = reinterpret_cast<const EMI_METADATA_V1*>(state.emiIoBuffer.data());
            if (metaV1->MeasurementUnit != EmiMeasurementUnitPicowattHours)
            {
                continue;
            }
            candidate.channelCount = 1;
            CopyWideBounded(sensorName, std::size(sensorName), metaV1->HardwareModel, EMI_NAME_MAX);
            wchar_t meteredName[kRedXePowerNameCharacters]{};
            const size_t availableBytes = returned - FIELD_OFFSET(EMI_METADATA_V1, MeteredHardwareName);
            const size_t boundedBytes   = std::min<size_t>(metaV1->MeteredHardwareNameSize, availableBytes);
            const size_t wcharCount     = std::min<size_t>(boundedBytes / sizeof(wchar_t), std::size(meteredName) - 1);
            if (wcharCount > 0)
            {
                std::wmemcpy(meteredName, metaV1->MeteredHardwareName, wcharCount);
                meteredName[wcharCount] = L'\0';
            }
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
            const uint16_t channels = static_cast<uint16_t>(std::min<size_t>(metaV2->ChannelCount, kRedXeMaximumEmiChannels));
            if (channels == 0)
            {
                continue;
            }
            CopyWideBounded(sensorName, std::size(sensorName), metaV2->HardwareModel, EMI_NAME_MAX);
            const std::byte* cursor = state.emiIoBuffer.data() + FIELD_OFFSET(EMI_METADATA_V2, Channels);
            const std::byte* end    = state.emiIoBuffer.data() + returned;
            wchar_t firstChannelName[kRedXePowerNameCharacters]{};
            for (uint16_t channel = 0; channel < channels; ++channel)
            {
                if (cursor + FIELD_OFFSET(EMI_CHANNEL_V2, ChannelName) > end)
                {
                    break;
                }
                const auto* ch       = reinterpret_cast<const EMI_CHANNEL_V2*>(cursor);
                const LONG rawLength = EMI_CHANNEL_V2_LENGTH(ch->ChannelNameSize);
                if (rawLength <= 0)
                {
                    break;
                }
                const size_t stepSize = static_cast<size_t>(rawLength);
                if (cursor + stepSize > end)
                {
                    break;
                }
                wchar_t channelName[kRedXePowerNameCharacters]{};
                const size_t wcharCount = std::min<size_t>(ch->ChannelNameSize / sizeof(wchar_t), std::size(channelName) - 1);
                if (wcharCount > 0)
                {
                    std::wmemcpy(channelName, ch->ChannelName, wcharCount);
                    channelName[wcharCount] = L'\0';
                }
                if (channel == 0)
                {
                    CopyWide(firstChannelName, std::size(firstChannelName), channelName);
                }
                if (ch->MeasurementUnit == EmiMeasurementUnitPicowattHours)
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
                ++candidate.channelCount;
                cursor += stepSize;
            }
            if (! hasPackage && ! hasCore && totalChannel < 0 && candidate.channelCount == 1 && firstChannelName[0] == L'\0')
            {
                unnamedSingleChannel = true;
            }
        }

        if (candidate.channelCount == 0)
        {
            continue;
        }
        if (hasPackage)
        {
            if (state.emiDeviceCount < kRedXeMaximumEmiDevices)
            {
                candidate.handle                       = std::move(handle);
                state.emiDevices[state.emiDeviceCount] = std::move(candidate);
                ++state.emiDeviceCount;
                if (state.emiSensorName[0] == L'\0')
                {
                    CopyWide(state.emiSensorName, std::size(state.emiSensorName), sensorName);
                }
            }
        }
        else
        {
            if (hasCore)
            {
                sawSkippedCoreDevice = true;
            }
            if (! fallbackDevice.handle && (totalChannel >= 0 || unnamedSingleChannel))
            {
                const uint16_t chosen              = totalChannel >= 0 ? static_cast<uint16_t>(totalChannel) : 0U;
                candidate.channelIsPackage[chosen] = true;
                candidate.handle                   = std::move(handle);
                fallbackDevice                     = std::move(candidate);
                CopyWide(fallbackName, std::size(fallbackName), sensorName);
            }
        }
    }

    if (state.emiDeviceCount == 0 && fallbackDevice.handle)
    {
        state.emiDevices[0]  = std::move(fallbackDevice);
        state.emiDeviceCount = 1;
        CopyWide(state.emiSensorName, std::size(state.emiSensorName), fallbackName);
    }
    if (state.emiDeviceCount == 0)
    {
        state.emiUnavailable = true;
        return false;
    }
    state.emiPartialCoreSkipped = sawSkippedCoreDevice;
    state.emiHasPrev            = false;
    return true;
}

[[nodiscard]] bool SampleCpuPowerEmi(RedXePowerState& state) noexcept
{
    if (! EnsureEmiReady(state))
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
            ResetEmiDevices(state);
            return false;
        }
        DWORD returned = 0;
        if (! DeviceIoctlStateBuffer(state, dev.handle.get(), IOCTL_EMI_GET_MEASUREMENT, nullptr, 0, state.emiIoBuffer.data(), needed, &returned) ||
            returned < needed)
        {
            ResetEmiDevices(state);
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

[[nodiscard]] bool SampleCpuPowerPdh(RedXePowerState& state) noexcept
{
    if (state.cpuPowerPdhUnavailable)
    {
        return false;
    }
    if (! state.cpuPowerPdhReady)
    {
        PDH_HQUERY query     = nullptr;
        PDH_HCOUNTER counter = nullptr;
        if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS || ! query)
        {
            state.cpuPowerPdhUnavailable = true;
            return false;
        }
        if (PdhAddEnglishCounterW(query, L"\\Energy Meter(*)\\Power", 0, &counter) != ERROR_SUCCESS || ! counter)
        {
            (void)PdhCloseQuery(query);
            state.cpuPowerPdhUnavailable = true;
            return false;
        }
        state.cpuPowerPdhQuery   = static_cast<HANDLE>(query);
        state.cpuPowerPdhCounter = static_cast<HANDLE>(counter);
        state.cpuPowerPdhReady   = true;
        // Prime first sample; Energy Meter Power is cooked immediately or on second collect.
        (void)PdhCollectQueryData(query);
    }
    const auto query   = static_cast<PDH_HQUERY>(state.cpuPowerPdhQuery);
    const auto counter = static_cast<PDH_HCOUNTER>(state.cpuPowerPdhCounter);
    if (PdhCollectQueryData(query) != ERROR_SUCCESS)
    {
        return false;
    }
    DWORD bufferBytes       = static_cast<DWORD>(state.cpuPowerPdhBuffer.size());
    DWORD itemCount         = 0;
    const PDH_STATUS status = PdhGetFormattedCounterArrayW(
        counter, PDH_FMT_DOUBLE, &bufferBytes, &itemCount, reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(state.cpuPowerPdhBuffer.data()));
    if (status != ERROR_SUCCESS || itemCount == 0)
    {
        return false;
    }
    const auto* items = reinterpret_cast<const PDH_FMT_COUNTERVALUE_ITEM_W*>(state.cpuPowerPdhBuffer.data());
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
        if (watts < 0.0 || watts > kMaximumPlausibleW)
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

[[nodiscard]] bool DeviceIoctl(
    RedXePowerState& state, HANDLE device, DWORD controlCode, void* input, DWORD inputBytes, void* output, DWORD outputBytes, DWORD* returned) noexcept
{
    if (returned)
    {
        *returned = 0;
    }
    if (! state.ioctlEvent || ! device || device == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    if (ResetEvent(state.ioctlEvent.get()) == FALSE)
    {
        return false;
    }
    OVERLAPPED overlapped{};
    overlapped.hEvent = state.ioctlEvent.get();
    const BOOL issued = DeviceIoControl(device, controlCode, input, inputBytes, output, outputBytes, nullptr, &overlapped);
    if (issued != FALSE)
    {
        DWORD bytes = 0;
        if (GetOverlappedResult(device, &overlapped, &bytes, FALSE) == FALSE)
        {
            return false;
        }
        if (returned)
        {
            *returned = bytes;
        }
        return true;
    }
    if (GetLastError() != ERROR_IO_PENDING)
    {
        return false;
    }
    const DWORD wait = WaitForSingleObject(state.ioctlEvent.get(), kDeviceIoctlTimeoutMs);
    if (wait == WAIT_TIMEOUT)
    {
        (void)CancelIoEx(device, &overlapped);
        (void)WaitForSingleObject(state.ioctlEvent.get(), kCancelDrainMs);
        return false;
    }
    if (wait != WAIT_OBJECT_0)
    {
        return false;
    }
    DWORD bytes = 0;
    if (GetOverlappedResult(device, &overlapped, &bytes, FALSE) == FALSE)
    {
        return false;
    }
    if (returned)
    {
        *returned = bytes;
    }
    return true;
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
    std::array<std::byte, kInterfaceDetailBytes> detailBytes{};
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
    if (! DeviceIoctl(state,
                      cache.handle.get(),
                      IOCTL_BATTERY_QUERY_TAG,
                      &timeout,
                      static_cast<DWORD>(sizeof(timeout)),
                      &tag,
                      static_cast<DWORD>(sizeof(tag)),
                      &returned) ||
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
    return DeviceIoctl(state, cache.handle.get(), IOCTL_BATTERY_QUERY_INFORMATION, &query, static_cast<DWORD>(sizeof(query)), output, outputBytes, returned);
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
    if (DeviceIoctl(state,
                    cache.handle.get(),
                    IOCTL_BATTERY_QUERY_STATUS,
                    &wait,
                    static_cast<DWORD>(sizeof(wait)),
                    &status,
                    static_cast<DWORD>(sizeof(status)),
                    &returned) &&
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

RedXePowerState::RedXePowerState() noexcept
{
    ioctlEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
}

RedXePowerState::~RedXePowerState() noexcept
{
    if (cpuPowerPdhQuery)
    {
        (void)PdhCloseQuery(static_cast<PDH_HQUERY>(cpuPowerPdhQuery));
        cpuPowerPdhQuery   = nullptr;
        cpuPowerPdhCounter = nullptr;
    }
}

RedXeCpuPowerChannelRole RedXeClassifyCpuPowerChannel(const wchar_t* channelName) noexcept
{
    if (! channelName || channelName[0] == L'\0')
    {
        return RedXeCpuPowerChannelRole::Other;
    }
    if (ContainsWideIgnoreCase(channelName, L"_Total"))
    {
        return RedXeCpuPowerChannelRole::Total;
    }
    // Check explicit CPU sub-domains before package substrings because Windows RAPL names look like
    // "RAPL_Package0_Core0_CORE" or "RAPL_Package0_DRAM".
    if (ContainsWideIgnoreCase(channelName, L"_CORE") || ContainsWideIgnoreCase(channelName, L"_PP0"))
    {
        return RedXeCpuPowerChannelRole::Core;
    }
    if (ContainsWideIgnoreCase(channelName, L"_DRAM") || ContainsWideIgnoreCase(channelName, L"_PP1") || ContainsWideIgnoreCase(channelName, L"_GPU") ||
        ContainsWideIgnoreCase(channelName, L"_IGPU") || ContainsWideIgnoreCase(channelName, L"_UNCORE") || ContainsWideIgnoreCase(channelName, L"_PSYS") ||
        ContainsWideIgnoreCase(channelName, L"_GT"))
    {
        return RedXeCpuPowerChannelRole::Other;
    }
    if (ContainsWideIgnoreCase(channelName, L"_PKG") || ContainsWideIgnoreCase(channelName, L"PKG"))
    {
        return RedXeCpuPowerChannelRole::Package;
    }
    if (ContainsWideIgnoreCase(channelName, L"Package") && ! ContainsWideIgnoreCase(channelName, L"Core"))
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
        if (! DeviceIoctl(state,
                          zone.get(),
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
        if (DeviceIoctl(state, zone.get(), IOCTL_THERMAL_QUERY_INFORMATION, nullptr, 0, &information, static_cast<DWORD>(sizeof(information)), &returned) &&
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
    state.cpuPower = {};
    if (SampleCpuPowerEmi(state))
    {
        return;
    }
    (void)SampleCpuPowerPdh(state);
}
