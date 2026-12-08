#include "controller_provider.h"

#include "hid_adapters.h"
#include "storage/paths.h"

#include <xinput.h>

#include <algorithm>

namespace pr {
namespace {

bool is_sony_collection(const HidDescriptor& d, const CatalogRule& rule) {
    return d.usage_page == 1 && (d.usage == 4 || d.usage == 5) && rule.parameter <= 3;
}

Reading parse_sony(Frame report, const HidDescriptor& d, const CatalogRule& rule) {
    if (report.empty()) return {};
    const bool dualsense = rule.parameter == 1 || rule.parameter == 2;
    const bool receiver = rule.parameter == 3;
    const uint8_t wireless_report = dualsense ? 0x31 : 0x11;
    const bool bluetooth = report[0] == wireless_report;
    if (!bluetooth && report[0] != 1) return {};
    const size_t offset = dualsense ? (bluetooth ? 54 : 53) : (bluetooth ? 32 : 30);
    if (report.size() <= offset || (receiver && report.size() > 31 && (report[31] & 4))) return {};
    const auto status = report[offset];
    const auto bins = status & 0x0f;
    if (bins > 11) return {};

    const bool charging = dualsense ? (status >> 4) == 1 || (status >> 4) == 2 : (status & 0x10) != 0;
    auto device = hid_reading(d, rule, "Sony HID", -1, charging);
    if (rule.transport == PR_TRANSPORT_UNKNOWN)
        device.transport = bluetooth ? PR_TRANSPORT_BLUETOOTH : receiver ? PR_TRANSPORT_USB_24G : PR_TRANSPORT_USB_WIRED;
    device.auto_icon = rule.icon == PR_ICON_AUTO ? PR_ICON_CONTROLLER : rule.icon;
    const auto level = std::min(bins, 10) * 10;
    set_gauge(device, level, "About " + std::to_string(level) + "%", "Controller reports 10% steps");
    return device;
}

std::vector<RawDevice> read_sony(const HidDescriptor& d, const CatalogRule& rule, std::span<const HidDescriptor>,
                                  const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, true);
    if (!session) return {};
    const auto deadline = GetTickCount64() + 650;
    for (int i = 0; i < 64 && !signaled(stop); ++i) {
        const auto now = GetTickCount64();
        if (now >= deadline) break;
        const auto report = session->read(static_cast<DWORD>(std::min<ULONGLONG>(100, deadline - now)));
        if (report)
            if (auto device = parse_sony(*report, d, rule)) return readings(device);
    }
    return {};
}

} // namespace

const HidProtocol sony_hid{"sony", "Sony HID", is_sony_collection, read_sony};

Reading parse_sony_report(Frame report, const HidDescriptor& d) {
    static const auto catalog = Catalog::load();
    const auto* rule = catalog.find(d, "sony");
    if (!rule || !is_sony_collection(d, *rule)) return {};
    return parse_sony(report, d, *rule);
}

std::optional<PrDevice> from_xinput(unsigned slot, uint8_t type, uint8_t level) {
    if (slot >= XUSER_MAX_COUNT || type == BATTERY_TYPE_DISCONNECTED) return std::nullopt;
    auto device = make_device("xinput:" + std::to_string(slot), "XInput controller " + std::to_string(slot + 1),
                              "Windows XInput", PR_TRANSPORT_CONTROLLER);
    device.connected = true;
    if ((type == BATTERY_TYPE_ALKALINE || type == BATTERY_TYPE_NIMH) && level <= BATTERY_LEVEL_FULL) {
        constexpr const char* names[]{"Empty", "Low", "Medium", "Full"};
        device.gauge = level * 100 / 3;
        copy_text(device.level_description, names[level]);
        copy_text(device.note, "Controller reports battery tiers");
    } else copy_text(device.note, type == BATTERY_TYPE_WIRED ? "Wired controller" : "Battery level unavailable");
    return device;
}

PrProviderInfo ControllerProvider::info() const {
    return provider_info("Windows controllers", "Xbox and XInput-compatible controllers", "Windows XInput");
}

std::vector<RawDevice> ControllerProvider::scan(HANDLE stop) {
    std::vector<RawDevice> result;
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT && !signaled(stop); ++slot) {
        XINPUT_BATTERY_INFORMATION battery{};
        if (XInputGetBatteryInformation(slot, BATTERY_DEVTYPE_GAMEPAD, &battery) != ERROR_SUCCESS) continue;
        if (auto reading = from_xinput(slot, battery.BatteryType, battery.BatteryLevel)) result.push_back({*reading, {}});
    }
    return result;
}

} // namespace pr
