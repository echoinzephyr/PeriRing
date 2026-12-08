#include "hid_adapters.h"

#include <algorithm>
#include <array>

namespace pr {
namespace {

bool v9_reports(const HidDescriptor& d) { return d.input_length == 64 && d.output_length == 64; }

std::vector<RawDevice> read_realtek(const HidDescriptor& d, const CatalogRule& rule,
                                   std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    const std::pair<uint8_t, size_t> requests[]{{0x11, 21}, {0x11, d.feature_length}, {0x12, d.feature_length}};
    for (size_t i = 0; i < std::size(requests) && !signaled(stop); ++i) {
        const auto [id, length] = requests[i];
        if ((i == 1 && length == 21) || (i == 2 && (rule.transport != PR_TRANSPORT_USB_WIRED || length < 65))) continue;
        Report request(length, 0xff);
        request[0] = id;
        request[1] = 0xf9;
        if (!session->set_feature(request)) continue;
        for (int attempt = 0; attempt < 4 && wait_for_retry(stop, 40); ++attempt) {
            if (const auto frame = session->get_feature(id, length))
                if (auto reading = wire::realtek(*frame, d, rule, id)) return readings(reading);
        }
    }
    return {};
}

std::vector<RawDevice> read_g87(const HidDescriptor& d, const CatalogRule& rule,
                               std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, true);
    if (!session) return {};
    for (int attempt = 0; attempt < 2 && !signaled(stop); ++attempt) {
        if (attempt && !wait_for_retry(stop, 30)) break;
        if (const auto r = session->get_feature(0x06, 8))
            if (auto reading = wire::mchose_g87(*r, d, rule)) return readings(reading);
    }
    return {};
}

std::vector<RawDevice> read_v9(const HidDescriptor& d, const CatalogRule& rule,
                              std::span<const HidDescriptor> all, const HidSessionFactory& open, HANDLE stop) {
    const HidDescriptor* selected = &d;
    if (!v9_reports(d)) {
        const auto sibling = std::ranges::find_if(all, [&](const auto& candidate) {
            return candidate.group == d.group && candidate.vendor == d.vendor && candidate.product == d.product &&
                   rule.matches_collection(candidate) && vendor_page(candidate) && v9_reports(candidate);
        });
        if (sibling == all.end()) {
            auto offline = hid_reading(d, rule, "MCHOSE V9 HID");
            offline.connected = false;
            copy_text(offline.note, "Unsupported HID report format (input " + std::to_string(d.input_length) +
                      ", output " + std::to_string(d.output_length) + ")");
            return readings(offline);
        }
        selected = &*sibling;
    }
    auto session = open(*selected, false);
    if (!session) return {};
    constexpr uint8_t request[]{0x55, 0x65, 0x01};
    for (int attempt = 0; attempt < 3 && !signaled(stop); ++attempt) {
        const auto deadline = GetTickCount64() + 1000;
        if (!session->write(request, 1000)) continue;
        for (int i = 0; i < 32 && !signaled(stop); ++i) {
            const auto now = GetTickCount64();
            if (now >= deadline) break;
            const auto frame = session->read(static_cast<DWORD>(deadline - now));
            if (!frame || signaled(stop)) break;
            if (auto reading = wire::mchose_v9(*frame, *selected, rule)) return readings(reading);
            if (frame->size() >= 4 && (*frame)[0] == 0x55 && (*frame)[1] == 0x65 && (*frame)[3] == 0x1a) return {};
        }
    }
    return {};
}

} // namespace

int wire::mchose_vendor_display(int level) {
    return std::clamp((level + 5) / 10 * 10, 10, 100);
}

Reading wire::realtek(Frame r, const HidDescriptor& d, const CatalogRule& rule, uint8_t id) {
    if (r.size() < 13 || r[0] != id || r[1] != 0xf9) return {};
    const auto word = [&](size_t offset) { return (r[offset] ^ 0xff) | (r[offset + 1] ^ 0xff) << 8; };
    const int vendor = word(2);
    const int model = word(4);
    const int level = r[11] ^ 0xff;
    const bool wired = rule.transport == PR_TRANSPORT_USB_WIRED;
    if ((vendor != 0x5253 && vendor != 0x3837) || !model || !valid_level(level) ||
        (wired ? model != d.product : ((r[10] ^ 0xff) & 8) == 0)) return {};

    std::string_view name;
    if (model == 0x0031) name = "MCHOSE M7 Ultra";
    if (model == 0x00b0) name = "MCHOSE L7 Pro";
    if (rule.custom && !rule.name.empty()) name = rule.name;
    auto reading = hid_reading(d, rule, "MCHOSE Realtek", level, (r[12] ^ 0xff) == 1, name);
    reading.vendor_display = mchose_vendor_display(level);
    return reading;
}

Reading wire::mchose_v9(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (!rule.matches_collection(d) || !vendor_page(d) || !v9_reports(d) ||
        r.size() < 4 || r.size() > 64 || r[0] != 0x55 || r[1] != 0x65 || r[2] > 100 ||
        r[3] < 2 || r[3] > 4) return {};
    return hid_reading(d, rule, "MCHOSE V9 HID", r[2], r[3] == 3);
}

Reading wire::mchose_g87(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (r.size() < 4 || r[0] != 0x06 || r[3] == 0 || r[3] > 100) return {};
    return hid_reading(d, rule, "MCHOSE Keyboard HID", r[3]);
}

const HidProtocol realtek_mouse{"realtek", "MCHOSE Realtek", [](const auto& d, const auto& r) {
    return d.usage_page == 0xff01 && d.feature_length >= 21 && d.feature_length <= 4096 &&
           (r.transport != PR_TRANSPORT_USB_WIRED || d.usage == 1);
}, read_realtek};
const HidProtocol mchose_headset{"mchose-headset", "MCHOSE V9 HID", [](const auto& d, const auto&) {
    return vendor_page(d) && contains_path(d, "&mi_00");
}, read_v9};
const HidProtocol mchose_keyboard{"mchose-keyboard", "MCHOSE Keyboard HID", [](const auto& d, const auto&) {
    return d.usage_page == 0xff04 && d.usage == 2 && !d.input_length && !d.output_length && d.feature_length == 8;
}, read_g87};

} // namespace pr
