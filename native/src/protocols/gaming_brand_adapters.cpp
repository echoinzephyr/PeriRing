#include "hid_adapters.h"

#include <algorithm>
#include <atomic>

namespace pr {
namespace {

std::vector<RawDevice> read_asus(const HidDescriptor& d, const CatalogRule& rule,
                                 std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    const uint8_t request[]{static_cast<uint8_t>(rule.report), 0x12, 7};
    if (!session || !session->write(request, 1000)) return {};
    return readings(read_until(*session, stop, 6, 100, [&](Frame r) { return wire::asus(r, d, rule); }, true));
}

std::vector<RawDevice> read_steelseries(const HidDescriptor& d, const CatalogRule& rule,
                                        std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    uint8_t request[]{0, 0xb0};
    switch (rule.parameter) {
    case 5: request[0] = 6; request[1] = 0x12; break;
    case 6: request[0] = 6; request[1] = 0x18; break;
    case 7: request[0] = 6; break;
    case 8: request[0] = 1; break;
    }
    if (!session || !session->write(request, 1000)) return {};
    return readings(read_until(*session, stop, 6, 120, [&](Frame r) { return wire::steelseries(r, d, rule); }, true));
}

std::vector<RawDevice> read_hyperx(const HidDescriptor& d, const CatalogRule& rule,
                                   std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    const auto query = [&](uint8_t command, uint8_t reply, auto parse) -> std::optional<int> {
        const uint8_t request[62]{0x66, command};
        const bool sent = d.output_length >= sizeof(request) && session->write(request, 700);
        if (!sent && !(d.output_length >= sizeof(request) && session->set_output_report(request)) &&
            !session->set_feature(request)) return {};
        return read_until(*session, stop, 6, 150, [&](Frame r) -> std::optional<int> {
            if (r.size() < 3 || r[0] != 0x66 || (r[1] != command && r[1] != reply)) return {};
            return parse(r);
        });
    };
    const auto level = query(0x89, 0x0d, wire::hyperx);
    if (!level || signaled(stop)) return {};
    const auto charging = query(0x8a, 0x0c, [](Frame r) { return (r[2] == 1 || r[2] == 2) ? 1 : 0; });
    return readings(hid_reading(d, rule, "HyperX HID", *level, charging.value_or(0) != 0));
}

std::vector<RawDevice> read_keychron(const HidDescriptor& d, const CatalogRule& rule,
                                     std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (rule.parameter == 1) {
        Report query(d.feature_length);
        query[0] = 0x51;
        query[1] = 6;
        if (!session || !session->set_feature(query)) return {};
        for (int attempt = 0; attempt < 5 && wait_for_retry(stop, 40); ++attempt) {
            const auto frame = session->get_feature(0x51, query.size());
            if (!frame || frame->size() < 13) continue;
            const auto& r = *frame;
            if (r[0] != 0x51 || r[1] != 6 || r[2] != 1 || r[4] != 0x34 || r[5] != 0x34 ||
                r[7] != 0xd0 || r[11] > 100) continue;
            std::string_view name = "Keychron M-series mouse";
            switch (r[6]) {
            case 0x32: case 0x33: name = "Keychron M3"; break;
            case 0x35: name = "Keychron M1"; break;
            case 0x36: case 0x3e: name = "Keychron M3 Mini"; break;
            case 0x3b: name = "Keychron M2"; break;
            case 0x3d: name = "Keychron M2 Mini"; break;
            case 0x3f: name = "Keychron M6"; break;
            case 0x44: name = "Keychron M7"; break;
            }
            return readings(hid_reading(d, rule, "Keychron Link HID", r[11], r[12] == 1,
                                        rule.custom ? std::string_view{} : name));
        }
        return {};
    }

    constexpr uint8_t request[64]{0xb3, 6};
    if (!session || !session->set_feature(request)) return {};
    return readings(read_until(*session, stop, 5, 100, [&](Frame r) -> Reading {
        if (r.size() <= 20 || r[0] != 0xb4 || r[1] != 6 || (r[20] & 0x7f) > 100) return {};
        return hid_reading(d, rule, "Keychron Mouse HID", r[20] & 0x7f, (r[20] & 0x80) != 0);
    }));
}

std::vector<RawDevice> read_slipstream(const HidDescriptor& d, const CatalogRule& rule,
                                       std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    const uint8_t request[]{0, static_cast<uint8_t>(rule.parameter == 1 ? 8 : 9), 2, 0x0f};
    std::optional<int> last;
    for (int attempt = 0; attempt < 3 && !signaled(stop); ++attempt) {
        if (!session->write(request, 1000)) break;
        const auto value = read_until(*session, stop, 4, 100, [&](Frame r) -> std::optional<int> {
            if (rule.parameter != 1) return wire::corsair(r);
            // The direct device uses source 0. Keep the Windows report ID separate.
            if (r.size() < 6 || r[0] || r[1] || r[2] != 2 || r[3]) return {};
            const int power = r[4] | r[5] << 8;
            if (power == 0 || power > 1000) return {};
            return power;
        });
        if (!value) continue;
        if (last == value) {
            // Legacy Math.Round uses the nearest even integer at the midpoint.
            const int units = *value / 10;
            const int remainder = *value % 10;
            const int percent = units + (remainder > 5 || (remainder == 5 && units % 2));
            return readings(hid_reading(d, rule, "Corsair Slipstream HID", percent));
        }
        last = value;
    }
    return {};
}

bool sonix_wired(const HidDescriptor& d, const CatalogRule& rule) {
    return !rule.descriptor_names.empty() && d.usage_page == 0xff13 && d.feature_length >= 65 &&
           contains_path(d, "&mi_02") &&
           (d.name == "Valkyrie 75" || d.name == "Valkyrie-99" || d.name == "Valkyrie-99pro" || d.name == "VK87");
}

bool sonix_receiver(const HidDescriptor& d, const CatalogRule& rule) {
    if (d.usage_page != 0xff60 || d.usage != 0x61 || d.input_length != 33 || d.output_length != 33) return false;
    if (rule.parameter == 1) return true;
    if (rule.descriptor_names.empty() || !contains_path(d, "&mi_03")) return false;
    return d.name == "VK 75 Wireless Receiver" || d.name == "VK99Pro Wireless Receiver" ||
           d.name == "2.4G Wireless Receiver" || d.name == "2.4G Dongle";
}

std::vector<RawDevice> read_sonix(const HidDescriptor& d, const CatalogRule& rule,
                                  std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    if (sonix_wired(d, rule)) {
        auto device = hid_reading(d, rule, "SONiX HID");
        device.transport = PR_TRANSPORT_USB_WIRED;
        copy_text(device.note, "Battery is available through the wireless receiver");
        return readings(device);
    }
    auto session = open(d, false);
    if (!session) return {};
    uint8_t request[33]{0, 0x20, 1};
    request[32] = 0x21;
    for (int attempt = 0; attempt < 2 && !signaled(stop); ++attempt) {
        if (!session->write(request, 500)) continue;
        const auto level = read_until(*session, stop, 20, 50, wire::sonix);
        if (!level) continue;
        std::string_view name;
        if (!rule.custom && d.name == "VK 75 Wireless Receiver") name = "Valkyrie 75";
        if (!rule.custom && d.name == "VK99Pro Wireless Receiver") name = "Valkyrie VK99 Pro";
        return readings(hid_reading(d, rule, "SONiX HID", *level, false, name));
    }
    return {};
}

std::vector<RawDevice> read_atk(const HidDescriptor& d, const CatalogRule& rule,
                                std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    static std::atomic<uint32_t> sequence{};
    const auto seq = static_cast<uint16_t>(((sequence.fetch_add(1, std::memory_order_relaxed) + 1) & 0x7fff) + 1);
    const uint8_t request[32]{4, static_cast<uint8_t>(seq), static_cast<uint8_t>(seq >> 8), 0x1a};
    auto session = open(d, false);
    if (!session || !session->write(request, 1000)) return {};
    return readings(read_until(*session, stop, 6, 150, [&](Frame r) { return wire::atk(r, d, rule, seq); }));
}

} // namespace

Reading wire::asus(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (r.size() >= 3 && r[0] == rule.report && r[1] == 0x12 && r[2] == 7) r = r.subspan(1);
    if (r.size() < 2 || r.size() <= static_cast<size_t>(std::max(rule.offset, rule.charge_offset)) ||
        r[0] != 0x12 || r[1] != 7) return {};
    const int level = r[rule.offset] * rule.scale;
    if (!valid_level(level)) return {};
    auto reading = hid_reading(d, rule, "ASUS HID", rule.scale == 1 ? level : -1, r[rule.charge_offset] != 0);
    if (rule.scale != 1) set_gauge(reading, level, "About " + std::to_string(level) + "%", "Device reports battery tiers");
    return reading;
}

Reading wire::steelseries(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (rule.parameter == 5 || rule.parameter == 6) {
        if (r.size() < 3 || r[0] != 6 || r[1] != (rule.parameter == 5 ? 0x12 : 0x18)) return {};
        if (rule.parameter == 5 && (r.size() < 4 || r[2] == 1)) return {};
        const int level = r[rule.parameter == 5 ? 3 : 2];
        if (!valid_level(level) || (rule.parameter == 6 && !level)) return {};
        return hid_reading(d, rule, "SteelSeries HID", level);
    }
    if (rule.parameter == 7 || rule.parameter == 8) {
        const bool omni = rule.parameter == 8;
        if (r.size() < 16 || r[0] != (omni ? 1 : 6) || r[1] != 0xb0 || r[15] == 1 ||
            (omni && r[14] != 8) || r[6] > (omni ? 100 : 8)) return {};
        auto reading = hid_reading(d, rule, "SteelSeries HID", omni ? r[6] : -1, r[15] == 2);
        if (!omni) set_gauge(reading, r[6] * 100 / 8, "Battery tiers", "Headset reports eight battery tiers");
        return reading;
    }
    if (!r.empty() && r[0] == 0) r = r.subspan(1);
    if (r.size() < 4 || r[0] != 0xb0) return {};
    int level{};
    bool charging{};
    const bool discrete = rule.parameter == 1 || rule.parameter == 3;
    switch (rule.parameter) {
    case 0:
    case 1:
        if (r[1] != 3 || r[3] == 0) return {};
        level = r[2];
        charging = r[3] == 1 || r[3] == 2;
        break;
    case 2:
        if (r.size() < 5 || r[1] == 2) return {};
        level = r[3];
        charging = r[4] == 1;
        break;
    case 3:
        if (r[1] == 1) return {};
        level = r[2];
        charging = r[3] == 1;
        break;
    case 4:
        if (r.size() < 7 || (r[3] != 3 && r[4] != 3)) return {};
        if ((r[3] == 3 && r[5] > 100) || (r[4] == 3 && r[6] > 100)) return {};
        level = r[3] == 3 ? r[5] : r[6];
        if (r[4] == 3) level = std::min(level, static_cast<int>(r[6]));
        break;
    default:
        return {};
    }
    if (level > (discrete ? 4 : 100)) return {};
    auto reading = hid_reading(d, rule, "SteelSeries HID", discrete ? -1 : level, charging);
    if (discrete) set_gauge(reading, level * 25, "About " + std::to_string(level * 25) + "%", "Device reports battery tiers");
    return reading;
}

std::optional<int> wire::hyperx(Frame r) {
    if (r.size() < 5 || r[0] != 0x66 || (r[1] != 0x89 && r[1] != 0x0d) ||
        !(r[2] || r[3]) || r[4] > 100) return {};
    return r[4];
}

std::optional<int> wire::corsair(Frame r) {
    if (!r.empty() && r[0] == 0) r = r.subspan(1);
    if (r.size() < 5 || r[0] != 1 || r[1] != 2 || r[2] != 0) return {};
    const int value = r[3] | r[4] << 8;
    if (!value || value > 1000) return {};
    return value;
}

std::optional<int> wire::sonix(Frame r) {
    if (r.size() != 33 || r[0] || r[1] != 0x20 || r[2] != 1 || r[3] || !r[4] || r[4] > 100) return {};
    return r[4];
}

Reading wire::atk(Frame r, const HidDescriptor& d, const CatalogRule& rule, uint16_t sequence) {
    if (r.size() < 10 || r[0] != 4 || (r[1] | r[2] << 8) != sequence || r[3] != 0x1a ||
        r[5] || r[6] || r[8] > 100 || r[9] > 2) return {};
    return hid_reading(d, rule, "ATK Keyboard HID", r[8], r[9] != 0);
}

const HidProtocol asus_mouse{"asus", "ASUS HID", [](const auto& d, const auto& r) {
    return r.interface_number >= 0 && r.report_size >= 3 && d.output_length >= r.report_size;
}, read_asus};
const HidProtocol steelseries_headset{"steelseries", "SteelSeries Headset HID", [](const auto& d, const auto& rule) {
    if (d.output_length < 2 || d.input_length < 3) return false;
    if (rule.parameter == 5 || rule.parameter == 6) return d.usage_page == 0xff43 && d.usage == 0x0202;
    if (rule.parameter == 7) return rule.interface_number >= 0 && vendor_page(d);
    return rule.parameter <= 8 && d.usage_page == 0xffc0;
}, read_steelseries};
const HidProtocol hyperx_headset{"hyperx", "HyperX HID", [](const auto& d, const auto&) {
    return d.usage_page == 0xff13 && d.usage == 1;
}, read_hyperx};
const HidProtocol keychron_mouse{"keychron-mouse", "Keychron Mouse HID", [](const auto& d, const auto& rule) {
    if (rule.parameter == 1) return d.usage_page == 0x008c && d.usage == 1 && d.feature_length >= 16 && d.feature_length <= 4096;
    return vendor_page(d) && d.feature_length >= 64;
}, read_keychron};
const HidProtocol corsair_slipstream{"corsair", "Corsair Slipstream HID", [](const auto& d, const auto&) {
    return d.usage_page == 0xff42 && d.output_length >= 64;
}, read_slipstream};
const HidProtocol sonix_keyboard{"sonix", "SONiX HID", [](const auto& d, const auto& r) {
    return sonix_wired(d, r) || sonix_receiver(d, r);
}, read_sonix};
const HidProtocol atk_keyboard{"atk-keyboard", "ATK Keyboard HID", [](const auto& d, const auto& r) {
    return !r.descriptor_names.empty() && d.usage_page == 0xff1c && d.usage == 0x92 &&
           d.input_length >= 10 && d.output_length >= 32;
}, read_atk};

} // namespace pr
