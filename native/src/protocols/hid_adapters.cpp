#include "hid_adapters.h"
#include "hid_transport.h"

namespace pr {

PrDevice hid_reading(const HidDescriptor& d, const CatalogRule& rule, std::string_view source,
                     int level, bool charging, std::string_view name) {
    const auto link = rule.transport == PR_TRANSPORT_UNKNOWN
        ? (d.transport == PR_TRANSPORT_UNKNOWN ? PR_TRANSPORT_USB_24G : d.transport) : rule.transport;
    if (name.empty()) name = rule.name.empty() ? std::string_view(d.name) : std::string_view(rule.name);
    auto device = make_device(d.id, name, source, link);
    if (rule.icon != PR_ICON_AUTO) device.auto_icon = rule.icon;
    device.battery = level;
    device.charging = charging;
    device.connected = true;
    return device;
}

void set_gauge(PrDevice& d, int level, std::string_view label, std::string_view note) {
    d.gauge = level;
    copy_text(d.level_description, label);
    copy_text(d.note, note);
}

bool wait_for_retry(HANDLE stop, DWORD duration) {
    if (stop) return WaitForSingleObject(stop, duration) == WAIT_TIMEOUT;
    Sleep(duration);
    return true;
}

bool vendor_page(const HidDescriptor& d) { return d.usage_page >= 0xff00; }

bool contains_path(const HidDescriptor& d, std::string_view fragment) {
    return upper(d.path).find(upper(widen(fragment))) != std::wstring::npos;
}

} // namespace pr
