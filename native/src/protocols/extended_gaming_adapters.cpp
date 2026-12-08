#include "hid_adapters.h"

#include <algorithm>

namespace pr {
namespace {

// SteelSeries battery requests are described in the rivalcfg device profiles.
std::vector<RawDevice> read_steel_peripheral(const HidDescriptor& d, const CatalogRule& rule,
                                             std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    if (rule.parameter == 3) {
        auto session = open(d, true);
        if (!session) return {};
        const auto frame = session->get_input_report(0);
        const auto parse = [&](Frame r) -> Reading {
            if (r.size() < 3 || r[0] != 0 || r[1] != 0x12) return {};
            const auto level = r[2] & 0x7f;
            if (level == 0 || level > 21) return {};
            auto reading = hid_reading(d, rule, "SteelSeries Keyboard HID", -1, (r[2] & 0x80) != 0);
            set_gauge(reading, (level - 1) * 5, "5% steps", "Device reports battery tiers");
            return reading;
        };
        if (frame)
            if (auto reading = parse(*frame)) return readings(reading);
        return readings(read_until(*session, stop, 4, 100, parse));
    }

    auto session = open(d, false);
    if (!session) return {};
    for (int i = 0; i < 8 && !signaled(stop) && session->read(1); ++i) {}
    if (rule.parameter == 2) {
        constexpr uint8_t request[]{0, 0xaa, 1};
        if (!session->write(request, 500)) return {};
        return readings(read_until(*session, stop, 5, 100, [&](Frame r) -> Reading {
            if (r.size() < 3 || r[0] > 100 || r[2] > 1 || (r[0] == 0 && r[1] == 0 && r[2] == 0)) return {};
            return hid_reading(d, rule, "SteelSeries Mouse HID", r[0], r[2] != 0);
        }));
    }

    const auto command = static_cast<uint8_t>(rule.transport == PR_TRANSPORT_USB_WIRED ? 0x92 : 0xd2);
    const uint8_t request[]{0, command};
    for (int attempt = 0; attempt < 5 && !signaled(stop); ++attempt) {
        if (!session->write(request, 500)) break;
        const auto result = read_until(*session, stop, 3, 100, [&](Frame r) -> Reading {
            if (r.size() < 2 || r[0] != command) return {};
            if (rule.parameter == 1) {
                if (r.size() < 3 || r[1] > 2 || r[2] > 100 ||
                    (!r[1] && !r[2] && rule.transport != PR_TRANSPORT_USB_WIRED)) return {};
                return hid_reading(d, rule, "SteelSeries Mouse HID", r[2], r[1] != 0);
            }
            const auto level = r[1] & 0x7f;
            if (level == 0 || level > 21) return {};
            auto reading = hid_reading(d, rule, "SteelSeries Mouse HID", -1, (r[1] & 0x80) != 0);
            set_gauge(reading, (level - 1) * 5, "5% steps", "Device reports battery tiers");
            return reading;
        }, true);
        if (result) return readings(result);
    }
    return {};
}

std::vector<RawDevice> read_keychron_keyboard(const HidDescriptor& d, const CatalogRule& rule,
                                              std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    // VIA custom-value reads are device-specific. A4 is the Keychron firmware extension.
    const uint8_t via[33]{0, 8, 0, 7};
    const uint8_t qmk[33]{0, 0xa4};
    const bool custom_via = rule.parameter == 1;
    if (!session->write(custom_via ? Frame(via) : Frame(qmk), 500)) return {};
    return readings(read_until(*session, stop, 6, 100, [&](Frame r) -> Reading {
        if (!r.empty() && !r.front()) r = r.subspan(1);
        if (custom_via) {
            if (r.size() < 4 || r[0] != 8 || r[1] || r[2] != 7 || r[3] > 100) return {};
            return hid_reading(d, rule, "VIA Keyboard HID", r[3]);
        }
        if (r.size() < 5 || r[0] != 0xa4 || r[1] > 100 || !(r[2] || r[3]) || r[4] > 2) return {};
        return hid_reading(d, rule, "Keychron Keyboard HID", r[1], r[4] == 1);
    }));
}

std::vector<RawDevice> read_hyperx_extra(const HidDescriptor& d, const CatalogRule& rule,
                                        std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    if (rule.parameter == 1) {
        const auto get = [&](uint8_t property) -> std::optional<int> {
            const uint8_t request[31]{0x21, 0xbb, property};
            if (signaled(stop) || !session->write(request, 600)) return {};
            return read_until(*session, stop, 6, 150, [&](Frame r) -> std::optional<int> {
                if (r.size() < 4 || r[0] != 0x21 || r[1] != 0xbb || r[2] != property) return {};
                return r[3];
            });
        };
        if (get(3) != 0) return {};
        const auto charge = get(0x0c);
        if (charge == 1) return readings(hid_reading(d, rule, "HyperX Headset HID", -1, true));
        const auto level = get(0x0b);
        if (!level || !valid_level(*level)) return {};
        return readings(hid_reading(d, rule, "HyperX Headset HID", *level));
    }
    if (rule.parameter == 2) {
        constexpr uint8_t request[20]{0x21, 0xff, 5};
        if (!session->write(request, 600)) return {};
        return readings(read_until(*session, stop, 8, 150, [&](Frame r) -> Reading {
            if (r.size() < 5 || r[1] != 0xff || r[2] != 5) return {};
            if (r[3] == 0x10 || r[3] == 0x11)
                return hid_reading(d, rule, "HyperX Headset HID", r[4] < 20 ? 100 : -1, r[4] >= 20);
            if (r[3] != 0x0e && r[3] != 0x0f) return {};
            constexpr int low[]{90, 120, 149, 160, 170, 180, 190, 200, 210, 220, 240};
            constexpr int high[]{20, 50, 70, 100, 120, 130};
            const auto limits = r[3] == 0x0e ? std::span<const int>(low) : std::span<const int>(high);
            const int level = (r[3] == 0x0e ? 10 : 70) +
                static_cast<int>(std::upper_bound(limits.begin(), limits.end(), r[4]) - limits.begin()) * 5;
            auto reading = hid_reading(d, rule, "HyperX Headset HID");
            set_gauge(reading, level, "5% steps", "Estimated from battery voltage");
            reading.is_estimated = true;
            return reading;
        }));
    }
    if (rule.parameter == 3) {
        constexpr uint8_t request[]{0, 0x51, 0};
        if (!session->write(request, 600)) return {};
        return readings(read_until(*session, stop, 6, 100, [&](Frame r) -> Reading {
            if (!r.empty() && !r.front()) r = r.subspan(1);
            if (r.size() < 6 || r[0] != 0x51 || !r[4] || r[4] > 100 || r[5] > 2) return {};
            return hid_reading(d, rule, "HyperX Mouse HID", r[4], r[5] == 1);
        }));
    }
    constexpr uint8_t request[64]{0x50, 2};
    if (!session->write(request, 600)) return {};
    return readings(read_until(*session, stop, 6, 100, [&](Frame r) -> Reading {
        if (r.size() < 8 || r[0] != 0x51 || r[1] != 2 || r[2] > 100 || r[3] > 3 || !(r[6] || r[7])) return {};
        return hid_reading(d, rule, "HyperX NGENUITY HID", r[2], r[3] == 1);
    }));
}

std::vector<RawDevice> read_wacom_bt(const HidDescriptor& d, const CatalogRule& rule,
                                     std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, true);
    if (!session) return {};
    return readings(read_until(*session, stop, 10, 350, [&](Frame r) {
        return wire::wacom_bt(r, d, rule);
    }));
}

} // namespace

namespace wire {

// Wacom Bluetooth Classic HID tablets (Intuos Gen 3 BT / Intuos Pro Gen 2 BT, Linux wacom_wac.c):
// - Report 0x81 (Intuos Gen 3 BT, e.g. CTL-4100WL / CTL-6100WL): data[45] bit 7 = charging, bits 6:0 = 0..100%.
// - Report 0x80 (Intuos Pro Gen 2 BT, e.g. PTH-460/660/860): data[284] bit 7 = charging, bits 6:0 = 0..100%.
Reading wacom_bt(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (r.size() < 46) return {};
    uint8_t raw = 0;
    if (r[0] == 0x81) {
        raw = r[45];
    } else if (r[0] == 0x80) {
        if (r.size() >= 285 && r[284] != 0 && (r[284] & 0x7f) <= 100) raw = r[284];
        else raw = r[45];
    } else {
        return {};
    }
    const int level = raw & 0x7f;
    if (raw == 0 || level > 100) return {};
    const bool charging = (raw & 0x80) != 0;
    auto reading = hid_reading(d, rule, "Wacom Bluetooth HID", level, charging);
    reading.transport = PR_TRANSPORT_BLUETOOTH;
    return reading;
}

} // namespace wire

const HidProtocol wacom_bt{"wacom-bt", "Wacom Bluetooth HID", [](const auto& d, const auto&) {
    return d.vendor == 0x056a && d.usage_page == 0xff0d && d.input_length >= 46;
}, read_wacom_bt};

const HidProtocol steelseries_peripheral{"steelseries-peripheral", "SteelSeries Peripheral HID", [](const auto& d, const auto& r) {
    if (r.parameter == 3) return d.usage_page == 0xffc1 && d.usage == 1 && d.input_length >= 3;
    return r.parameter < 3 && r.interface_number >= 0 && vendor_page(d) && d.input_length >= 3 && d.output_length >= 3;
}, read_steel_peripheral};

const HidProtocol keychron_keyboard{"keychron-keyboard", "Keychron / VIA Keyboard HID", [](const auto& d, const auto&) {
    return d.usage_page == 0xff60 && d.usage == 0x61 && d.input_length == 33 && d.output_length == 33;
}, read_keychron_keyboard};

const HidProtocol hyperx_extra{"hyperx-extra", "HyperX Wireless HID", [](const auto& d, const auto& r) {
    if (r.parameter == 1) return vendor_page(d) && d.input_length == 31 && d.output_length == 31;
    if (r.parameter == 2) return vendor_page(d) && d.usage == 0x0303 && d.input_length == 20 && d.output_length == 20;
    if (r.parameter == 3) return d.usage_page == 0xff00 && d.usage == 1 && d.input_length == 65 && d.output_length == 65;
    return r.parameter == 4 && d.usage_page == 0xff00 && d.usage == 1 && d.input_length >= 8 && d.output_length >= 64;
}, read_hyperx_extra};

} // namespace pr
