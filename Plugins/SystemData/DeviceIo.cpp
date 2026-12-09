#include "DeviceIo.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

struct RedXeDeviceIoSlot final
{
    RedXeDeviceIoSlot() noexcept                           = default;
    RedXeDeviceIoSlot(const RedXeDeviceIoSlot&)            = delete;
    RedXeDeviceIoSlot& operator=(const RedXeDeviceIoSlot&) = delete;

    [[nodiscard]] bool ReleaseCompletedRequest() noexcept
    {
        if (retiredDevice && ! HasOverlappedIoCompleted(&overlapped))
            return false;
        retiredDevice.reset();
        return true;
    }

    wil::unique_handle event;
    wil::unique_hfile retiredDevice;
    OVERLAPPED overlapped{};
    alignas(std::max_align_t) std::array<std::byte, 64> input{};
    alignas(std::max_align_t) std::array<std::byte, 8192> output{};
    bool assigned = false;
};

namespace
{
constexpr DWORD kDeviceWaitMilliseconds = 100;
constexpr DWORD kCancelWaitMilliseconds = 1000;
constexpr size_t kMaximumDeviceIoSlots  = 8;
const RedXeDeviceIoApi kNativeApi{};

struct DeviceIoPool final
{
    DeviceIoPool() noexcept                      = default;
    DeviceIoPool(const DeviceIoPool&)            = delete;
    DeviceIoPool& operator=(const DeviceIoPool&) = delete;
    ~DeviceIoPool() noexcept
    {
        for (auto& slot : slots)
        {
            // A driver can outlive the source and the DLL. Keep its nonterminal storage and handles until process exit.
            if (slot && ! slot->ReleaseCompletedRequest())
                (void)slot.release();
        }
    }

    SRWLOCK lock = SRWLOCK_INIT;
    std::array<std::unique_ptr<RedXeDeviceIoSlot>, kMaximumDeviceIoSlots> slots{};
};

DeviceIoPool g_deviceIoPool;

[[nodiscard]] RedXeDeviceIoSlot* AcquireSlot() noexcept
{
    const auto guard = wil::AcquireSRWLockExclusive(&g_deviceIoPool.lock);
    for (auto& slot : g_deviceIoPool.slots)
    {
        if (slot && ! slot->assigned && slot->ReleaseCompletedRequest())
            slot.reset();
    }
    for (auto& slot : g_deviceIoPool.slots)
    {
        if (slot)
            continue;
        auto candidate = std::unique_ptr<RedXeDeviceIoSlot>{new (std::nothrow) RedXeDeviceIoSlot};
        if (! candidate)
            return nullptr;
        candidate->event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (! candidate->event)
            return nullptr;
        candidate->assigned = true;
        slot                = std::move(candidate);
        return slot.get();
    }
    return nullptr;
}
} // namespace

RedXeDeviceIo::RedXeDeviceIo(const RedXeDeviceIoApi* api) noexcept : _api(api ? api : &kNativeApi)
{
}

RedXeDeviceIo::~RedXeDeviceIo() noexcept
{
    if (! _slot)
        return;
    const auto guard = wil::AcquireSRWLockExclusive(&g_deviceIoPool.lock);
    for (auto& slot : g_deviceIoPool.slots)
    {
        if (slot.get() != _slot)
            continue;
        if (slot->ReleaseCompletedRequest())
            slot.reset();
        else
            slot->assigned = false;
        return;
    }
}

void RedXeDeviceIo::CancelAndRetain(wil::unique_hfile& device) noexcept
{
    (void)_api->cancel(device.get(), &_slot->overlapped);
    (void)_api->wait(_slot->event.get(), kCancelWaitMilliseconds);
    if (! HasOverlappedIoCompleted(&_slot->overlapped))
        _slot->retiredDevice = std::move(device);
}

bool RedXeDeviceIo::Query(
    wil::unique_hfile& device, DWORD controlCode, const void* input, DWORD inputBytes, void* output, DWORD outputBytes, DWORD* returned) noexcept
{
    if (returned)
        *returned = 0;
    if (! device || (inputBytes != 0 && ! input) || (outputBytes != 0 && ! output))
        return false;
    if (! _slot)
        _slot = AcquireSlot();
    if (! _slot || inputBytes > _slot->input.size() || outputBytes > _slot->output.size() || ! _slot->ReleaseCompletedRequest() ||
        ResetEvent(_slot->event.get()) == FALSE)
        return false;

    if (inputBytes != 0)
        std::memcpy(_slot->input.data(), input, inputBytes);
    if (outputBytes != 0)
        std::memset(_slot->output.data(), 0, outputBytes);
    _slot->overlapped        = {};
    _slot->overlapped.hEvent = _slot->event.get();
    const BOOL issued        = _api->issue(device.get(),
                                           controlCode,
                                           inputBytes != 0 ? _slot->input.data() : nullptr,
                                           inputBytes,
                                           outputBytes != 0 ? _slot->output.data() : nullptr,
                                           outputBytes,
                                           nullptr,
                                           &_slot->overlapped);
    if (! issued)
    {
        if (GetLastError() != ERROR_IO_PENDING)
            return false;
        if (_api->wait(_slot->event.get(), kDeviceWaitMilliseconds) != WAIT_OBJECT_0)
        {
            CancelAndRetain(device);
            return false;
        }
    }

    DWORD bytes = 0;
    if (! _api->result(device.get(), &_slot->overlapped, &bytes, FALSE))
    {
        if (! HasOverlappedIoCompleted(&_slot->overlapped))
            CancelAndRetain(device);
        return false;
    }
    if (bytes > outputBytes)
        return false;
    if (bytes != 0)
        std::memcpy(output, _slot->output.data(), bytes);
    if (returned)
        *returned = bytes;
    return true;
}
