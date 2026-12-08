#include "standard_battery_provider.h"

#include "core/win32_support.h"
#include "hid_transport.h"
#include "storage/paths.h"

#include <cfgmgr32.h>
#include <winioctl.h>
#include <poclass.h>

namespace pr {
namespace {

constexpr GUID battery_class{0x72631e54, 0x78a4, 0x11d0, {0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a}};

bool peripheral(const DeviceInterface& item) {
    auto id = upper(item.instance);
    DEVINST node = item.devinst;
    for (unsigned depth = 0; depth < 16; ++depth) {
        if (id.starts_with(L"HID\\") || id.starts_with(L"USB\\")) return true;
        if (id.starts_with(L"ACPI\\") || id.starts_with(L"BTH")) return false;
        DEVINST parent{};
        if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS) break;
        wchar_t buffer[1024]{};
        if (CM_Get_Device_IDW(parent, buffer, static_cast<ULONG>(std::size(buffer)), 0) != CR_SUCCESS) break;
        id = upper(buffer);
        node = parent;
    }
    return false;
}

template<typename In, typename Out>
bool query(HANDLE handle, DWORD code, In input, Out& output, HANDLE stop) {
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) return false;
    OVERLAPPED operation{};
    operation.hEvent = event.get();
    DWORD count{};
    const bool immediate = DeviceIoControl(handle, code, &input, sizeof(input), &output, sizeof(output),
                                           &count, &operation) != 0;
    return overlapped_wait(handle, operation, immediate, 750, stop, count) && count >= sizeof(output);
}

} // namespace

int battery_capacity_percent(uint32_t remaining, uint32_t full) {
    if (!full || remaining > full || full == BATTERY_UNKNOWN_CAPACITY || remaining == BATTERY_UNKNOWN_CAPACITY) return -1;
    return static_cast<int>((100ULL * remaining + full / 2) / full);
}

PrProviderInfo StandardBatteryProvider::info() const {
    return provider_info("Standard peripheral battery", "USB and HID battery-class interfaces", "Windows battery driver");
}

std::vector<RawDevice> StandardBatteryProvider::scan(HANDLE stop) {
    std::vector<RawDevice> result;
    for (const auto& item : enumerate_interfaces(battery_class, stop)) {
        if (signaled(stop)) break;
        if (!peripheral(item)) continue;
        Handle handle(CreateFileW(item.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
        ULONG tag{};
        if (!handle || !query(handle.get(), IOCTL_BATTERY_QUERY_TAG, ULONG{0}, tag, stop) || !tag) continue;
        BATTERY_INFORMATION info{};
        if (!query(handle.get(), IOCTL_BATTERY_QUERY_INFORMATION, BATTERY_QUERY_INFORMATION{tag, BatteryInformation, 0},
                   info, stop) || (info.Capabilities & BATTERY_SYSTEM_BATTERY)) continue;
        BATTERY_WAIT_STATUS wait{};
        wait.BatteryTag = tag;
        BATTERY_STATUS status{};
        if (!query(handle.get(), IOCTL_BATTERY_QUERY_STATUS, wait, status, stop)) continue;
        const auto name = item.name.empty() ? std::string("USB peripheral") : narrow(item.name);
        auto device = make_device("battery:" + narrow(upper(item.path)), name, "Windows battery class", PR_TRANSPORT_USB_WIRED);
        device.battery = battery_capacity_percent(status.Capacity, info.FullChargedCapacity);
        device.connected = true;
        device.charging = (status.PowerState & BATTERY_CHARGING) != 0;
        result.push_back({device, {}});
    }
    return result;
}

} // namespace pr
