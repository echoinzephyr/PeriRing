#pragma once

#include "protocol_types.h"

#include <setupapi.h>
#include <cfgmgr32.h>

namespace pr {

struct DeviceInterface {
    std::wstring path;
    std::wstring instance;
    std::wstring name;
    GUID container{};
    DEVINST devinst{};
};

std::wstring upper(std::wstring value);
std::string physical_hid_group(std::wstring_view path);
std::wstring device_instance(HDEVINFO set, SP_DEVINFO_DATA& device);
std::wstring device_name(HDEVINFO set, SP_DEVINFO_DATA& device);
GUID device_container(HDEVINFO set, SP_DEVINFO_DATA& device);
std::vector<DeviceInterface> enumerate_interfaces(const GUID& guid, HANDLE stop);
std::vector<HidDescriptor> enumerate_hid(HANDLE stop);
std::unique_ptr<IHidSession> open_hid(const HidDescriptor& descriptor, bool read_only, HANDLE stop);
bool overlapped_wait(HANDLE file, OVERLAPPED& operation, bool immediate, DWORD timeout_ms, HANDLE stop, DWORD& count);
std::vector<RawDevice> probe_hid(std::span<const HidDescriptor> all, std::span<const IHidAdapter* const> adapters,
                                 const HidSessionFactory& open, HANDLE stop);

} // namespace pr
