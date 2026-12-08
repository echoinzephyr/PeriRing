#include "hid_adapters.h"

namespace pr {
namespace {

// ATK HUB's battery-only HID command, documented in BrimDeck's AtkOfficial.cs.
// Report 04/05 selects a separate vendor collection from keyboard and mouse input.
std::vector<RawDevice> read_nearlink(const HidDescriptor& d, const CatalogRule& rule,
                                     std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    const bool passive = rule.parameter == 1;
    auto session = open(d, passive);
    if (!session) return {};
    if (passive) {
        return readings(read_until(*session, stop, 6, 100, [&](Frame r) { return wire::nearlink(r, d, rule); }));
    }
    if (rule.parameter == 2) {
        constexpr uint8_t request[]{6, 5};
        if (!session->set_output_report(request)) return {};
        return readings(read_until(*session, stop, 5, 100, [&](Frame r) { return wire::nearlink(r, d, rule); }));
    }
    for (const uint8_t id : {5, 4}) {
        if (signaled(stop)) break;
        const uint8_t request[]{id, 0, 0, 0x1a};
        if (!session->write(request, 500)) continue;
        const auto result = read_until(*session, stop, 6, 100, [&](Frame r) -> Reading {
            if (r.empty() || r[0] != id) return {};
            return wire::nearlink(r, d, rule);
        });
        if (result) return readings(result);
    }
    return {};
}

} // namespace

Reading wire::nearlink(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (rule.parameter == 2) {
        if (r.size() < 14 || r[0] != 6 || r[1] != 5 || r[2] != 0x26 || r[13] > 100) return {};
        auto reading = hid_reading(d, rule, "NearLink HID", r[13]);
        reading.transport = PR_TRANSPORT_NEARLINK;
        return reading;
    }
    if (r.size() < 10 || (r[0] != 4 && r[0] != 5) || r[3] != 0x1a ||
        r[8] == 0 || r[8] > 100) return {};
    auto reading = hid_reading(d, rule, "NearLink HID", r[8], r[9] != 0);
    if (rule.transport != PR_TRANSPORT_USB_WIRED) reading.transport = PR_TRANSPORT_NEARLINK;
    return reading;
}

const HidProtocol nearlink{"nearlink", "NearLink HID", [](const auto& d, const auto& rule) {
    if (rule.parameter == 2 && (d.input_length != 64 || d.output_length != 64)) return false;
    return rule.parameter <= 2 && d.usage_page == 0xffb2 && d.usage == 1 && d.input_length >= 10 &&
           (rule.parameter == 1 || d.output_length >= 10);
}, read_nearlink};

} // namespace pr
