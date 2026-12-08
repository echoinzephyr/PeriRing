#include "hid_adapters.h"

namespace pr {
namespace {

// Darmoshark M3 traces: github.com/Barba2k2/darmoshark-m3-configurator/blob/main/PROTOCOL.md
constexpr uint8_t feature_id = 0x51;
constexpr size_t feature_size = 20;

int word(Frame r, size_t at) { return r[at] | r[at + 1] << 8; }

bool linked(Frame r, const CatalogRule& rule) {
    return r.size() >= 12 && r[0] == feature_id && r[1] == 3 &&
           word(r, 3) == rule.vendor && word(r, 5) == rule.peer_product && r[7] != 0;
}

std::vector<RawDevice> read_telink(const HidDescriptor& d, const CatalogRule& rule,
                                   std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    bool offline = false;
    const auto query = [&](uint8_t opcode) -> std::optional<Report> {
        uint8_t request[feature_size]{feature_id, opcode};
        if (signaled(stop) || !session->set_feature(request)) return {};
        const auto deadline = GetTickCount64() + 500;
        for (int i = 0; i < 24 && !signaled(stop) && GetTickCount64() < deadline; ++i) {
            const auto input = session->read(20);
            if (input && input->size() >= 3 && (*input)[0] == 0x54 && (*input)[1] == 0xe4 && (*input)[2] == 2) {
                offline = true;
                return {};
            }
            auto reply = session->get_feature(feature_id, feature_size);
            if (reply && reply->size() >= 12 && (*reply)[0] == feature_id && (*reply)[1] == opcode) return reply;
        }
        return {};
    };

    for (int attempt = 0; attempt < 2 && !offline && !signaled(stop); ++attempt) {
        const auto bond = query(3);
        if (!bond) continue;
        if (!linked(*bond, rule)) break;
        const auto identity = query(6);
        if (identity)
            if (auto reading = wire::telink(*identity, d, rule)) return readings(reading);
    }
    return {};
}

} // namespace

Reading wire::telink(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (r.size() < 12 || r[0] != feature_id || r[1] != 6 || r[2] != 1 ||
        word(r, 4) != rule.vendor || word(r, 6) != rule.peer_product || !valid_level(r[11])) return {};
    return hid_reading(d, rule, "Telink HID", r[11]);
}

const HidProtocol telink_mouse{"telink", "Telink HID", [](const auto& d, const auto& r) {
    return r.peer_product && d.usage_page == 0x008c && d.usage == 1 && contains_path(d, "&mi_01") &&
           d.feature_length >= feature_size && d.input_length >= 4;
}, read_telink};

} // namespace pr
