#include "hid_adapters.h"

#include <numeric>

namespace pr {
namespace {

std::vector<RawDevice> read_compx(const HidDescriptor& d, const CatalogRule& rule,
                                 std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    Report request(17);
    request[0] = 8;
    request[1] = 4;
    request[16] = 0x49;
    if (!session || !session->write(request, 1000)) return {};
    return readings(read_until(*session, stop, 5, 150, [&](Frame r) { return wire::compx(r, d, rule); }, true));
}

std::vector<RawDevice> read_sinowealth(const HidDescriptor& d, const CatalogRule& rule,
                                      std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    Report request(d.feature_length == 64 ? 64 : 65);
    request[3] = request[4] = 2;
    request[6] = 0x83;
    if (!session || !session->set_feature(request)) return {};
    for (int attempt = 0; attempt < 6 && wait_for_retry(stop, 50); ++attempt) {
        const auto response = session->get_feature(0, request.size());
        if (response)
            if (auto reading = wire::sinowealth(*response, d, rule)) return readings(reading);
    }
    return {};
}

std::vector<RawDevice> read_nordic(const HidDescriptor& d, const CatalogRule& rule,
                                   std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    const bool cable = rule.parameter == 1 && rule.transport == PR_TRANSPORT_USB_WIRED;
    const uint8_t request[64]{0x08, 0x7d, 0x72, 0x02, 0, static_cast<uint8_t>(!cable), 0x07, 0x01};
    for (int attempt = 0; attempt < 5 && !signaled(stop); ++attempt) {
        if (attempt && !wait_for_retry(stop, 150)) break;
        for (int i = 0; i < 20 && !signaled(stop) && session->read(1); ++i) {}
        if (signaled(stop) || !session->write(request, 1000)) continue;
        if (auto reading = read_until(*session, stop, 6, 120, [&](Frame r) { return wire::nordic(r, d, rule); }))
            return readings(reading);
    }
    return {};
}

std::vector<RawDevice> read_nzxt(const HidDescriptor& d, const CatalogRule& rule,
                                 std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    constexpr uint8_t request[64]{0x4e, 0x02, 0x81, 0, 0xb0};
    for (int i = 0; i < 3 && !signaled(stop) && session->read(1); ++i) {}
    if (signaled(stop) || !session->write(request, 1000)) return {};
    return readings(read_until(*session, stop, 10, 150, [&](Frame r) { return wire::nzxt(r, d, rule); }));
}

} // namespace

Reading wire::compx(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (r.size() < 17 || r[0] != 8 || r[1] != 4 || r[6] > 100 ||
        (std::accumulate(r.begin(), r.begin() + 17, 0) & 255) != 0x55) return {};
    return hid_reading(d, rule, "CompX HID", r[6], r[7] != 0);
}

Reading wire::sinowealth(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    for (size_t i = 5; i + 2 < r.size(); ++i) {
        if (r[i] == 0x83 && r[i - 1] == 0 && r[i - 2] == 2 && r[i - 3] == 2 &&
            r[i - 4] == 0 && r[i - 5] == 0xa1 && r[i + 2] <= 100)
            return hid_reading(d, rule, "Sinowealth HID", r[i + 2], r[i + 1] != 0);
    }
    return {};
}

Reading wire::nordic(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (rule.parameter == 1) {
        if (r.size() < 8 || r[0] != 8 || r[1] != 0x72 || r[2] || r[5] != 7 || r[6] != 1 || !r[7] || r[7] > 100)
            return {};
        return hid_reading(d, rule, "Nordic HID", r[7]);
    }
    if (r.size() < 10 || r[0] != 8 || r[1] != 0x72 || r[5] != 7 || r[7] > 100 ||
        !(r[7] || r[8] || r[9])) return {};
    return hid_reading(d, rule, "Nordic HID", r[7]);
}

Reading wire::nzxt(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (r.size() < 27 || r[0] != 0x4e || r[1] != 2 || r[2] != 0x97) return {};
    const int level = r[17] | r[18] << 8;
    if (!valid_level(level)) return {};
    return hid_reading(d, rule, "NZXT HID", level, (r[22] & 1) != 0);
}

const HidProtocol compx_mouse{"compx", "CompX HID", [](const auto& d, const auto&) {
    return d.usage_page == 0xff02 && d.usage == 2 && d.input_length >= 17 && d.output_length >= 17;
}, read_compx};
const HidProtocol sinowealth_mouse{"sinowealth", "Sinowealth HID", [](const auto& d, const auto&) {
    return vendor_page(d) && d.feature_length >= 64;
}, read_sinowealth};
const HidProtocol nordic_mouse{"nordic", "Nordic HID", [](const auto& d, const auto&) {
    return d.usage_page == 0xff05 && d.usage == 1 && d.input_length >= 64 && d.output_length >= 64;
}, read_nordic};
const HidProtocol nzxt_mouse{"nzxt", "NZXT HID", [](const auto& d, const auto&) {
    return d.usage_page == 0xffca && d.usage == 1 && d.input_length >= 27 && d.output_length >= 64;
}, read_nzxt};

} // namespace pr
