#pragma once

#include <windows.h>

#pragma warning(push)
#pragma warning(disable : 4625 4626 5026 5027 28182)
#include <wil/resource.h>
#pragma warning(pop)

struct RedXeDeviceIoApi final
{
    decltype(&DeviceIoControl) issue      = &DeviceIoControl;
    decltype(&WaitForSingleObject) wait   = &WaitForSingleObject;
    decltype(&CancelIoEx) cancel          = &CancelIoEx;
    decltype(&GetOverlappedResult) result = &GetOverlappedResult;
};

struct RedXeDeviceIoSlot;

// One serialized request per acquisition owner, with storage independent of the source and caller's buffers.
class RedXeDeviceIo final
{
public:
    explicit RedXeDeviceIo(const RedXeDeviceIoApi* api = nullptr) noexcept;
    ~RedXeDeviceIo() noexcept;
    RedXeDeviceIo(const RedXeDeviceIo&)            = delete;
    RedXeDeviceIo& operator=(const RedXeDeviceIo&) = delete;

    [[nodiscard]] bool Query(
        wil::unique_hfile& device, DWORD controlCode, const void* input, DWORD inputBytes, void* output, DWORD outputBytes, DWORD* returned) noexcept;

private:
    void CancelAndRetain(wil::unique_hfile& device) noexcept;

    const RedXeDeviceIoApi* _api;
    RedXeDeviceIoSlot* _slot = nullptr;
};
