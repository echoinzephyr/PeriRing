#include "protocol_registry.h"

#include "hid_transport.h"

#include <algorithm>

namespace pr {

std::span<const HidProtocol* const> get_all_hid_protocols() {
    static constexpr const HidProtocol* protocols[]{
        &nearlink, &realtek_mouse, &mchose_keyboard, &mchose_headset, &sinowealth_mouse, &compx_mouse,
        &nordic_mouse, &telink_mouse, &nzxt_mouse, &logitech_headset, &logitech, &razer_headset, &razer,
        &sony_hid, &wacom_bt, &steelseries_headset, &steelseries_peripheral, &asus_mouse, &hyperx_headset, &hyperx_extra,
        &keychron_mouse, &keychron_keyboard, &corsair_headset, &corsair_slipstream, &sonix_keyboard, &atk_keyboard
    };
    return protocols;
}

bool known_protocol(std::string_view protocol) {
    return protocol == "identify" || std::ranges::any_of(get_all_hid_protocols(), [&](const auto* p) {
        return p->key == protocol;
    });
}

const CatalogRule* CatalogHidAdapter::rule_for(const HidDescriptor& d) const {
    if (const auto* rule = catalog_.find(d, protocol_.key)) return rule;
    if (protocol_.key == wacom_bt.key && d.vendor == 0x056a) {
        static const CatalogRule wacom_default{};
        return &wacom_default;
    }
    // HID++ collections advertise their protocol explicitly. Keep discovery of uncataloged
    // Logitech hardware, but use the selected rule for cataloged identities.
    if (protocol_.key != logitech.key || d.vendor != 0x046d) return nullptr;
    const auto entry = catalog_.rules().lower_bound({d.vendor, d.product, {}});
    if (entry != catalog_.rules().end() && std::get<0>(entry->first) == d.vendor &&
        std::get<1>(entry->first) == d.product) return nullptr;
    static const CatalogRule hidpp_default{};
    return &hidpp_default;
}

bool CatalogHidAdapter::matches(const HidDescriptor& d) const {
    const auto* rule = rule_for(d);
    return rule && rule->matches_collection(d) && protocol_.matches(d, *rule);
}

PrDevice CatalogHidAdapter::unavailable(const HidDescriptor& d) const {
    const auto* rule = rule_for(d);
    if (!rule) return IHidAdapter::unavailable(d);
    auto result = hid_reading(d, *rule, name());
    result.connected = false;
    copy_text(result.note, "Waiting for a battery report");
    return result;
}

std::vector<RawDevice> CatalogHidAdapter::read(const HidDescriptor& d, std::span<const HidDescriptor> all,
                                              const HidSessionFactory& open, HANDLE stop) const {
    const auto* rule = rule_for(d);
    if (!rule || !rule->matches_collection(d) || !protocol_.matches(d, *rule) || signaled(stop)) return {};
    return protocol_.read(d, *rule, all, session_ ? session_ : open, stop);
}

PrProviderInfo UsbProvider::info() const {
    return provider_info("HID peripherals", "Gaming mice, keyboards, headsets, controllers and NearLink receivers",
                         "Catalog-selected native Windows HID battery reports");
}

std::vector<RawDevice> UsbProvider::scan(HANDLE stop) {
    inventory_ = enumerate_hid(stop);
    const HidSessionFactory open = [stop](const HidDescriptor& descriptor, bool read_only) {
        return open_hid(descriptor, read_only, stop);
    };
    std::vector<CatalogHidAdapter> adapters;
    adapters.reserve(get_all_hid_protocols().size());
    for (const auto* protocol : get_all_hid_protocols()) adapters.emplace_back(catalog_, *protocol, open);
    std::vector<const IHidAdapter*> active;
    for (const auto& adapter : adapters) active.push_back(&adapter);
    return probe_hid(inventory_, active, open, stop);
}

} // namespace pr
